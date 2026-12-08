#include "render/d2d_renderer.hpp"

#include <d2d1_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <variant>
#include <vector>

#include "render/font_provider.hpp"
#include "render/gradient_raster.hpp"
#include "render/image_cache.hpp"

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

[[noreturn]] void throw_hresult(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  throw RenderError(std::string(what) + " failed (HRESULT " + code + ')');
}

void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    throw_hresult(what, hr);
  }
}

// The display list carries 0xAARRGGBB: alpha in the top byte, then red, green and blue.
// Direct2D wants the four components separately, so the word is taken apart rather than
// reinterpreted as a byte sequence.
D2D1_COLOR_F color_from_word(std::uint32_t word) {
  return D2D1_COLOR_F{static_cast<float>((word >> 16) & 0xFFu) / 255.0f,
                      static_cast<float>((word >> 8) & 0xFFu) / 255.0f,
                      static_cast<float>(word & 0xFFu) / 255.0f,
                      static_cast<float>((word >> 24) & 0xFFu) / 255.0f};
}

// A path's transform is the object CTM with its translation already in DIP, so it is the
// SVG matrix (a b c d e f) and maps straight onto Direct2D's (m11 m12 m21 m22 dx dy).
D2D1::Matrix3x2F matrix_from(const float transform[6]) {
  return D2D1::Matrix3x2F(transform[0], transform[1], transform[2], transform[3], transform[4],
                          transform[5]);
}

// Malformed input from a damaged document can parse to coordinates no rasteriser should
// see; such an item is dropped rather than fed to Direct2D.
bool all_finite(const std::vector<PathSeg>& segs) {
  for (const PathSeg& seg : segs) {
    for (const float coordinate : seg.x) {
      if (!std::isfinite(coordinate)) {
        return false;
      }
    }
  }
  return true;
}

// The CTM is part of the same guard: a non-finite matrix turns every point it touches into
// a NaN, and the stroke width and dash lengths are derived from its determinant.
bool all_finite(const float (&transform)[6]) {
  for (const float value : transform) {
    if (!std::isfinite(value)) {
      return false;
    }
  }
  return true;
}

D2D1_POINT_2F point_at(const PathSeg& seg, int index, const D2D1::Matrix3x2F& transform) {
  return transform.TransformPoint(D2D1::Point2F(seg.x[index], seg.x[index + 1]));
}

// Appends the item's segments to `sink`, with `transform` folded into the points so they are
// already in page DIP. Figures that the item leaves open stay open -- the fill rule closes them
// implicitly when filled, and a stroke correctly leaves them open.
void add_figures(ID2D1GeometrySink* sink, const std::vector<PathSeg>& segs,
                 const D2D1::Matrix3x2F& transform) {
  bool figure_open = false;
  for (const PathSeg& seg : segs) {
    switch (seg.kind) {
      case PathSeg::Kind::MoveTo:
        if (figure_open) {
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
        }
        sink->BeginFigure(point_at(seg, 0, transform), D2D1_FIGURE_BEGIN_FILLED);
        figure_open = true;
        break;
      case PathSeg::Kind::LineTo: {
        const D2D1_POINT_2F end = point_at(seg, 0, transform);
        if (figure_open) {
          sink->AddLine(end);
        } else {
          sink->BeginFigure(end, D2D1_FIGURE_BEGIN_FILLED);
          figure_open = true;
        }
        break;
      }
      case PathSeg::Kind::CubicTo: {
        const D2D1_POINT_2F control1 = point_at(seg, 0, transform);
        const D2D1_POINT_2F control2 = point_at(seg, 2, transform);
        const D2D1_POINT_2F end = point_at(seg, 4, transform);
        if (!figure_open) {
          sink->BeginFigure(control1, D2D1_FIGURE_BEGIN_FILLED);
          figure_open = true;
        }
        sink->AddBezier(D2D1::BezierSegment(control1, control2, end));
        break;
      }
      case PathSeg::Kind::Close:
        if (figure_open) {
          sink->EndFigure(D2D1_FIGURE_END_CLOSED);
          figure_open = false;
        }
        break;
    }
  }
  if (figure_open) {
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
  }
}

// Builds the item's segments as one geometry, in page DIP.
ComPtr<ID2D1PathGeometry> build_geometry(ID2D1Factory* factory,
                                         const std::vector<PathSeg>& segs,
                                         const D2D1::Matrix3x2F& transform, bool even_odd) {
  ComPtr<ID2D1PathGeometry> geometry;
  check(factory->CreatePathGeometry(geometry.GetAddressOf()),
        "ID2D1Factory::CreatePathGeometry");
  ComPtr<ID2D1GeometrySink> sink;
  check(geometry->Open(&sink), "ID2D1PathGeometry::Open");
  sink->SetFillMode(even_odd ? D2D1_FILL_MODE_ALTERNATE : D2D1_FILL_MODE_WINDING);
  add_figures(sink.Get(), segs, transform);
  check(sink->Close(), "ID2D1GeometrySink::Close");
  return geometry;
}

ComPtr<ID2D1SolidColorBrush> make_brush(ID2D1RenderTarget* target, std::uint32_t word) {
  ComPtr<ID2D1SolidColorBrush> brush;
  check(target->CreateSolidColorBrush(color_from_word(word), brush.GetAddressOf()),
        "ID2D1RenderTarget::CreateSolidColorBrush");
  return brush;
}

// OFD's Extend says how the ramp continues past its ends; Direct2D has a mode for each of the
// four, and padding is what a reader shows for `none` and `pad` alike.
D2D1_EXTEND_MODE extend_mode(int extend) {
  switch (extend) {
    case 2:
      return D2D1_EXTEND_MODE_WRAP;
    case 3:
      return D2D1_EXTEND_MODE_MIRROR;
    default:
      return D2D1_EXTEND_MODE_CLAMP;
  }
}

// The brush one paint draws with: the ramp the item points at, or its solid colour when it
// points at none. A gradient that cannot be made -- a document that wrote no usable stop --
// falls back to the colour, so the object still paints.
ComPtr<ID2D1Brush> make_paint_brush(ID2D1RenderTarget* target, const DisplayList& list,
                                    int gradient, std::uint32_t word) {
  if (gradient < 0 || static_cast<std::size_t>(gradient) >= list.gradients.size()) {
    return make_brush(target, word);
  }
  const GradientItem& item = list.gradients[static_cast<std::size_t>(gradient)];
  if (item.stops.size() < std::size_t{2}) {
    return make_brush(target, word);
  }
  // A radial ramp is a circle at its end point with its origin wherever the document put the start
  // point: Direct2D takes the origin as an offset from the circle's centre, so an eccentric ramp is
  // an offset rather than another shape. That ramp runs from a radius of zero at the origin, while
  // the document's starts at `r0`, so a radial ramp's stops are shifted out: the first one sits at
  // r0/r1 of the way to the circle, which is where the inner circle is.
  const float radius = item.r1 > 0.0f ? item.r1 : 1.0f;
  const bool radial = item.kind == GradientItem::Kind::Radial;
  const float inner = radial ? std::clamp(item.r0 / radius, 0.0f, 0.9f) : 0.0f;
  std::vector<D2D1_GRADIENT_STOP> stops;
  stops.reserve(item.stops.size());
  for (const GradientStopItem& stop : item.stops) {
    const float position = std::clamp(stop.position, 0.0f, 1.0f);
    stops.push_back(D2D1_GRADIENT_STOP{inner + position * (1.0f - inner),
                                       color_from_word(stop.bgra)});
  }
  ComPtr<ID2D1GradientStopCollection> collection;
  if (FAILED(target->CreateGradientStopCollection(stops.data(),
                                                  static_cast<UINT32>(stops.size()),
                                                  D2D1_GAMMA_2_2, extend_mode(item.extend),
                                                  collection.GetAddressOf()))) {
    return make_brush(target, word);
  }
  if (!radial) {
    ComPtr<ID2D1LinearGradientBrush> brush;
    const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES properties =
        D2D1::LinearGradientBrushProperties(D2D1::Point2F(item.x0, item.y0),
                                            D2D1::Point2F(item.x1, item.y1));
    if (FAILED(target->CreateLinearGradientBrush(properties, collection.Get(),
                                                 brush.GetAddressOf()))) {
      return make_brush(target, word);
    }
    return brush;
  }
  ComPtr<ID2D1RadialGradientBrush> brush;
  const D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES properties = D2D1::RadialGradientBrushProperties(
      D2D1::Point2F(item.x1, item.y1),
      D2D1::Point2F(item.x0 - item.x1, item.y0 - item.y1), radius, radius);
  if (FAILED(target->CreateRadialGradientBrush(properties, collection.Get(),
                                               brush.GetAddressOf()))) {
    return make_brush(target, word);
  }
  return brush;
}

// A dash pattern the stroke style accepts: Direct2D rejects zero and non-finite lengths, and
// a damaged document can write either.
bool dash_is_usable(const std::vector<float>& dash) {
  for (const float length : dash) {
    if (!std::isfinite(length) || length <= 0.0f) {
      return false;
    }
  }
  return true;
}

// One dash offset in the unit Direct2D measures it in -- multiples of the stroke width -- folded
// into one pattern period, so a document that writes an offset longer than its pattern (or a
// negative one) still starts the dashes somewhere. `total` is the pattern length in the same
// multiples; 0 leaves the offset at the start.
float dash_offset_in_widths(float offset_dip, float width_dip, float total_widths) {
  if (!(width_dip > 0.0f) || !std::isfinite(offset_dip) || !std::isfinite(width_dip)) {
    return 0.0f;
  }
  float offset = offset_dip / width_dip;
  if (!(total_widths > 0.0f) || !std::isfinite(total_widths)) {
    return (std::max)(0.0f, offset);
  }
  offset = std::fmod(offset, total_widths);
  return offset < 0.0f ? offset + total_widths : offset;
}

// Direct2D's custom dash lengths are multiples of the width the geometry is stroked with,
// not DIP. The display list's `dash` is in object DIP, so the CTM scales each entry into
// `length * ctm_scale` page DIP, and dividing that by the DIP width itself
// (`stroke_width_dip * ctm_scale`) leaves the multiple Direct2D wants. Dividing by the
// unscaled width instead would leave the dashes unscaled while the width grows.
ComPtr<ID2D1StrokeStyle> build_stroke_style(ID2D1Factory* factory, CapStyle cap, JoinStyle join,
                                            float miter_limit, const std::vector<float>& dash,
                                            float dash_offset_dip, float width_dip,
                                            float ctm_scale) {
  D2D1_STROKE_STYLE_PROPERTIES properties = D2D1::StrokeStyleProperties();
  properties.startCap = cap == CapStyle::Round    ? D2D1_CAP_STYLE_ROUND
                        : cap == CapStyle::Square ? D2D1_CAP_STYLE_SQUARE
                                                  : D2D1_CAP_STYLE_FLAT;
  properties.endCap = properties.startCap;
  properties.dashCap = properties.startCap;
  properties.lineJoin = join == JoinStyle::Round   ? D2D1_LINE_JOIN_ROUND
                        : join == JoinStyle::Bevel ? D2D1_LINE_JOIN_BEVEL
                                                   : D2D1_LINE_JOIN_MITER;
  // OFD's default is 4.234; Direct2D refuses a limit below 1.
  properties.miterLimit = std::isfinite(miter_limit) ? (std::max)(1.0f, miter_limit) : 4.234f;
  properties.dashOffset = 0.0f;

  // Direct2D measures a dash and its offset in multiples of the width the geometry is stroked
  // with. The display list writes both against the width in the object's own DIP, so the dash array
  // is divided by that same width -- the scaled one the geometry is stroked with, divided back out
  // of the scale the geometry carries.
  std::vector<float> dashes;
  const float pen_width =
      ctm_scale > 0.0f && std::isfinite(ctm_scale) ? width_dip / ctm_scale : width_dip;
  if (!dash.empty() && dash_is_usable(dash) && pen_width > 0.0f) {
    dashes.reserve(dash.size() * 2);
    for (const float length : dash) {
      dashes.push_back(length / pen_width);
    }
    // A custom dash array alternates dash and gap, and Direct2D wants an even count: a short one
    // leaves a length with no gap to pair with, which a stricter implementation answers with
    // E_INVALIDARG for the whole draw. An odd list is a cycle, though -- `4 2 1` is a period of
    // seven, the way SVG, PDF and OFD read it -- so appending the whole array to itself is what
    // keeps Direct2D painting that cycle: after two periods the pairing is back where it started,
    // because the appended copy begins with a dash again.
    if (dashes.size() % 2 != 0) {
      const std::size_t count = dashes.size();
      for (std::size_t index = 0; index < count; ++index) {
        dashes.push_back(dashes[index]);
      }
    }
  }
  properties.dashStyle = dashes.empty() ? D2D1_DASH_STYLE_SOLID : D2D1_DASH_STYLE_CUSTOM;
  if (!dashes.empty()) {
    float total = 0.0f;
    for (const float length : dashes) {
      total += length;
    }
    properties.dashOffset = dash_offset_in_widths(dash_offset_dip, pen_width, total);
  }

  ComPtr<ID2D1StrokeStyle> style;
  check(factory->CreateStrokeStyle(properties, dashes.empty() ? nullptr : dashes.data(),
                                   static_cast<UINT32>(dashes.size()), style.GetAddressOf()),
        "ID2D1Factory::CreateStrokeStyle");
  return style;
}

// The ramp one display-list item carries, as the canvas spells it: the same two circles, the same
// stops and the same spread rule. The software radial raster is computed from a Shader now, and this
// renderer keeps its display list until it goes; the adapter goes with it.
Shader shader_from(const GradientItem& item) {
  Shader ramp;
  ramp.kind =
      item.kind == GradientItem::Kind::Radial ? Shader::Kind::Radial : Shader::Kind::Axial;
  ramp.stops.reserve(item.stops.size());
  for (const GradientStopItem& stop : item.stops) {
    ramp.stops.push_back(GradientStop{stop.position, stop.bgra});
  }
  ramp.x0 = item.x0;
  ramp.y0 = item.y0;
  ramp.x1 = item.x1;
  ramp.y1 = item.y1;
  ramp.r0 = item.r0;
  ramp.r1 = item.r1;
  ramp.spread = item.extend == 2   ? Spread::Repeat
                : item.extend == 3 ? Spread::Reflect
                                   : Spread::Pad;
  return ramp;
}

// Fills `geometry` with a ramp Direct2D's own radial brush cannot draw -- an eccentric pair of
// circles, or a degenerate one where the brush pads the last stop on the near side and PDF's extend
// rules pad the first. The ramp is computed into a bitmap placed over the geometry's own bounds,
// which are already in page DIP because the item's matrix was folded into the points.
bool fill_with_software_ramp(ID2D1RenderTarget* target, const DisplayList& list, int gradient,
                             ID2D1Geometry* geometry) {
  if (gradient < 0 || static_cast<std::size_t>(gradient) >= list.gradients.size()) {
    return false;
  }
  const Shader ramp = shader_from(list.gradients[static_cast<std::size_t>(gradient)]);
  if (!needs_software_ramp(ramp) || geometry == nullptr) {
    return false;
  }
  D2D1_RECT_F extent{};
  if (FAILED(geometry->GetBounds(nullptr, &extent))) {
    return false;
  }
  const RampBounds bounds{extent.left, extent.top, extent.right - extent.left,
                          extent.bottom - extent.top};
  // The geometry is in page DIP, so the samples are already where the ramp is written: the identity
  // carries them to the page. The raster is sized by how many device pixels a DIP is.
  D2D1_MATRIX_3X2_F page_transform = D2D1::Matrix3x2F::Identity();
  target->GetTransform(&page_transform);
  const float device_per_dip =
      std::sqrt(std::fabs(page_transform._11 * page_transform._22 -
                          page_transform._12 * page_transform._21));
  if (!std::isfinite(device_per_dip) || !(device_per_dip > 0.0f)) {
    return false;
  }
  const float to_page[6] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
  int width = 0;
  int height = 0;
  std::vector<std::uint32_t> pixels;
  if (!rasterise_ramp(ramp, bounds, to_page, device_per_dip, width, height, pixels)) {
    return false;
  }
  const D2D1_BITMAP_PROPERTIES bitmap_properties = D2D1::BitmapProperties(
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
  ComPtr<ID2D1Bitmap> bitmap;
  if (FAILED(target->CreateBitmap(
          D2D1::SizeU(static_cast<UINT32>(width), static_cast<UINT32>(height)), pixels.data(),
          static_cast<UINT32>(width) * 4u, bitmap_properties, bitmap.GetAddressOf()))) {
    return false;
  }
  const D2D1_BITMAP_BRUSH_PROPERTIES bitmap_brush_properties = D2D1::BitmapBrushProperties(
      D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
  const float scale = static_cast<float>(width) / bounds.width;
  const D2D1_BRUSH_PROPERTIES brush_properties = D2D1::BrushProperties(
      1.0f, D2D1::Matrix3x2F::Scale(1.0f / scale, 1.0f / scale) *
                D2D1::Matrix3x2F::Translation(bounds.x, bounds.y));
  ComPtr<ID2D1BitmapBrush> brush;
  if (FAILED(target->CreateBitmapBrush(bitmap.Get(), bitmap_brush_properties, brush_properties,
                                       brush.GetAddressOf()))) {
    return false;
  }
  target->FillGeometry(geometry, brush.Get());
  return true;
}

void draw_path(ID2D1RenderTarget* target, ID2D1Factory* factory, const DisplayList& list,
               const PathItem& item) {
  if (item.segs.empty() || !all_finite(item.segs) || !all_finite(item.transform) ||
      (!item.fill && !item.stroke)) {
    return;
  }

  const D2D1::Matrix3x2F transform = matrix_from(item.transform);
  // The CTM scales the stroke width and the dash lengths with the geometry. For a
  // similarity sqrt(|det|) is exactly the scale; it also gives a sane answer for a skewed
  // CTM, where no single width is right anyway.
  const float stroke_scale = std::sqrt(std::fabs(transform.Determinant()));
  const ComPtr<ID2D1PathGeometry> geometry =
      build_geometry(factory, item.segs, transform, item.even_odd);

  if (item.fill && !fill_with_software_ramp(target, list, item.fill_gradient, geometry.Get())) {
    const ComPtr<ID2D1Brush> brush =
        make_paint_brush(target, list, item.fill_gradient, *item.fill);
    target->FillGeometry(geometry.Get(), brush.Get());
  }

  const float width_dip = item.stroke_width_dip * stroke_scale;
  // A huge but finite CTM can make the determinant -- and with it the stroke scale -- infinite,
  // which is not a width any rasteriser accepts: the stroke is dropped rather than losing the
  // frame that draws everything else.
  if (item.stroke && std::isfinite(width_dip) && width_dip > 0.0f) {
    const ComPtr<ID2D1Brush> brush =
        make_paint_brush(target, list, item.stroke_gradient, *item.stroke);
    const ComPtr<ID2D1StrokeStyle> style =
        build_stroke_style(factory, item.cap, item.join, item.miter_limit, item.dash,
                           item.dash_offset_dip, width_dip, stroke_scale);
    target->DrawGeometry(geometry.Get(), brush.Get(), width_dip, style.Get());
  }
}

// A geometry sink that moves every point through `transform` and hands it on. Direct2D has no
// transform on a sink and a glyph run's outline arrives as figures, so this is what places one
// area's ink where the text would be drawn.
class PlacingSink final : public ID2D1SimplifiedGeometrySink {
 public:
  PlacingSink(ID2D1SimplifiedGeometrySink* target, const D2D1_MATRIX_3X2_F& transform)
      : target_(target), transform_(transform) {
    target_->AddRef();
  }
  PlacingSink(const PlacingSink&) = delete;
  PlacingSink& operator=(const PlacingSink&) = delete;

  void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
  void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
  void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F point, D2D1_FIGURE_BEGIN fill) override {
    target_->BeginFigure(Place(point), fill);
  }
  void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* points, UINT32 count) override {
    std::vector<D2D1_POINT_2F> placed(count);
    for (UINT32 index = 0; index < count; ++index) {
      placed[index] = Place(points[index]);
    }
    target_->AddLines(placed.data(), count);
  }
  void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* beziers, UINT32 count) override {
    std::vector<D2D1_BEZIER_SEGMENT> placed(count);
    for (UINT32 index = 0; index < count; ++index) {
      placed[index].point1 = Place(beziers[index].point1);
      placed[index].point2 = Place(beziers[index].point2);
      placed[index].point3 = Place(beziers[index].point3);
    }
    target_->AddBeziers(placed.data(), count);
  }
  void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END end) override { target_->EndFigure(end); }
  HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (out == nullptr) {
      return E_POINTER;
    }
    if (iid == __uuidof(IUnknown) || iid == __uuidof(ID2D1SimplifiedGeometrySink)) {
      *out = static_cast<ID2D1SimplifiedGeometrySink*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG left = --references_;
    if (left == 0) {
      delete this;
    }
    return left;
  }

 private:
  D2D1_POINT_2F Place(D2D1_POINT_2F point) const noexcept {
    return D2D1::Point2F(point.x * transform_._11 + point.y * transform_._21 + transform_._31,
                         point.x * transform_._12 + point.y * transform_._22 + transform_._32);
  }

  ID2D1SimplifiedGeometrySink* target_;
  D2D1_MATRIX_3X2_F transform_;
  ULONG references_{1};
};

// The glyph outlines of one text area, in page DIP: 8.4 lets an `Area` be a text object, and the
// region it makes is the ink of its letters. Each glyph is asked for on its own so that the run's
// advances, offsets and residual transform place it exactly where the painted text would be.
void append_text_outline(ID2D1SimplifiedGeometrySink* sink, FontProvider& fonts,
                         const GlyphRunItem& run) {
  if (run.utf8.empty() || !(run.size_dip > 0.0f)) {
    return;
  }
  float hscale = std::isfinite(run.hscale) && run.hscale > 0.0f ? run.hscale : 1.0f;
  if (hscale > 8.0f) {
    hscale = 8.0f;
  }
  const D2D1::Matrix3x2F place =
      D2D1::Matrix3x2F::Translation(-run.origin_x, -run.origin_y) *
      D2D1::Matrix3x2F::Scale(hscale, 1.0f) * matrix_from(run.transform) *
      D2D1::Matrix3x2F::Translation(run.origin_x, run.origin_y);
  const ShapedRun shaped = fonts.shape(run);
  const DWRITE_GLYPH_OFFSET no_offset{0.0f, 0.0f};
  for (const ShapedSegment& segment : shaped.segments) {
    if (segment.face == nullptr || segment.glyph_indices.empty() ||
        segment.glyph_advances.size() != segment.glyph_indices.size()) {
      continue;
    }
    float pen = 0.0f;
    for (std::size_t glyph = 0; glyph < segment.glyph_indices.size(); ++glyph) {
      const DWRITE_GLYPH_OFFSET offset =
          glyph < segment.glyph_offsets.size() ? segment.glyph_offsets[glyph] : no_offset;
      const float glyph_x = run.origin_x + pen + offset.advanceOffset;
      const float glyph_y = run.origin_y - offset.ascenderOffset;
      const float advance = segment.glyph_advances[glyph];
      PlacingSink placed(sink, D2D1::Matrix3x2F::Translation(glyph_x, glyph_y) * place);
      static_cast<void>(segment.face->GetGlyphRunOutline(
          segment.em_dip, segment.glyph_indices.data() + glyph, &advance, &no_offset, 1, FALSE,
          FALSE, &placed));
      pen += advance;
    }
  }
}

// Pushes one clip as a layer masked by the item's geometry, which is what lets a clip be any
// shape rather than a rectangle. Records the layer so a later pop, or the end of the list,
// can pop it again. The layout pushes one item per `Clip`, every area of it in that item, so
// separate `Clip`s arrive as separate clips; a text area's glyph outlines join the paths of the
// same item, and the item's rule fills those contours as their union -- unless the areas agreed on
// `Rule="Even-Odd"`.
void push_clip(ID2D1RenderTarget* target, ID2D1Factory* factory, const ClipItem& item,
               FontProvider& fonts, std::vector<ComPtr<ID2D1Layer>>& layers) {
  ComPtr<ID2D1Layer> layer;
  check(target->CreateLayer(layer.GetAddressOf()), "ID2D1RenderTarget::CreateLayer");

  // A clip is the boundary its content must stay inside, so a clip whose geometry cannot be built --
  // empty, or carrying a coordinate no rasteriser should see -- becomes an empty mask that paints
  // nothing. A null geometricMask would do the opposite: the layer would show the content
  // unclipped, which is the one answer a clip must never give.
  const bool paths_usable = !item.segs.empty() && all_finite(item.segs);
  ComPtr<ID2D1PathGeometry> mask_geometry;
  ComPtr<ID2D1GeometrySink> sink;
  if (SUCCEEDED(factory->CreatePathGeometry(mask_geometry.GetAddressOf())) &&
      SUCCEEDED(mask_geometry->Open(sink.GetAddressOf()))) {
    // A union of contours is what a winding rule fills; an even-odd region would punch out the
    // overlap between two of the item's own contours, which is not a union.
    sink->SetFillMode(item.even_odd ? D2D1_FILL_MODE_ALTERNATE : D2D1_FILL_MODE_WINDING);
    if (paths_usable) {
      add_figures(sink.Get(), item.segs, D2D1::Matrix3x2F::Identity());
    }
    for (const GlyphRunItem& run : item.texts) {
      append_text_outline(sink.Get(), fonts, run);
    }
    if (FAILED(sink->Close())) {
      mask_geometry.Reset();
    }
  } else {
    mask_geometry.Reset();
  }

  D2D1_LAYER_PARAMETERS parameters = D2D1::LayerParameters();
  parameters.geometricMask = mask_geometry.Get();
  parameters.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
  parameters.opacity = 1.0f;
  // PushLayer reports nothing, so a failure here surfaces at the EndDraw the caller owns.
  target->PushLayer(parameters, layer.Get());
  layers.push_back(layer);
}

// One glyph at a time, each turned `item.turn` degrees clockwise about its own pen position. The
// layout hands the turn over when it could not split the run: where a character starts is what the
// face measures, so only the renderer knows it. A sideways glyph turns about the top of its box,
// exactly as a run the layout did split does.
void draw_turned_glyphs(ID2D1RenderTarget* target, ID2D1Factory* factory, const GlyphRunItem& item,
                        const ShapedSegment& segment, const DWRITE_GLYPH_RUN& glyphs,
                        const std::vector<float>& advances,
                        const std::vector<DWRITE_GLYPH_OFFSET>& offsets, float origin_x,
                        float origin_y, const D2D1_MATRIX_3X2_F& about_origin,
                        const D2D1_MATRIX_3X2_F& page_transform, ID2D1Brush* brush,
                        ID2D1Brush* stroke_brush, ID2D1StrokeStyle* stroke_style) {
  if (glyphs.glyphCount == 0) {
    return;
  }
  const bool sideways = item.turn == 90 || item.turn == 270;
  // The rotation the turn names, written out rather than asked of `Matrix3x2F::Rotation`: that
  // helper calls `D2D1MakeRotateMatrix` in d2d1.dll, and an import for a 2x2 matrix is a DLL this
  // library only loads when a run really paints through Direct2D.
  const float radians = static_cast<float>(item.turn) * 3.14159265358979323846f / 180.0f;
  const float cos_turn = std::cos(radians);
  const float sin_turn = std::sin(radians);
  const D2D1::Matrix3x2F rotation(cos_turn, sin_turn, -sin_turn, cos_turn, 0.0f, 0.0f);
  const DWRITE_GLYPH_OFFSET no_offset{0.0f, 0.0f};
  float pen = 0.0f;
  for (UINT32 glyph = 0; glyph < glyphs.glyphCount; ++glyph) {
    const DWRITE_GLYPH_OFFSET offset = offsets.empty() ? no_offset : offsets[glyph];
    // Where the whole-run path puts the baseline, plus this glyph's own offset: down the page for a
    // positive DeltaY, which is the negative of the ascender offset the run carries.
    const float glyph_x = origin_x + pen + offset.advanceOffset;
    const float glyph_y =
        origin_y - offset.ascenderOffset - (sideways ? segment.em_dip : 0.0f);
    const D2D1::Matrix3x2F about_glyph = D2D1::Matrix3x2F::Translation(-glyph_x, -glyph_y) *
                                         rotation *
                                         D2D1::Matrix3x2F::Translation(glyph_x, glyph_y);

    DWRITE_GLYPH_RUN one = glyphs;
    one.glyphCount = 1;
    one.glyphIndices = glyphs.glyphIndices + glyph;
    one.glyphAdvances = advances.data() + glyph;
    one.glyphOffsets = &no_offset;

    target->SetTransform(about_glyph * about_origin * page_transform);
    if (item.fill_text) {
      target->DrawGlyphRun(D2D1::Point2F(glyph_x, glyph_y), &one, brush,
                           DWRITE_MEASURING_MODE_NATURAL);
    }
    if (stroke_brush != nullptr && factory != nullptr) {
      ComPtr<ID2D1PathGeometry> geometry;
      ComPtr<ID2D1GeometrySink> sink;
      if (SUCCEEDED(factory->CreatePathGeometry(geometry.GetAddressOf())) &&
          SUCCEEDED(geometry->Open(sink.GetAddressOf()))) {
        if (SUCCEEDED(segment.face->GetGlyphRunOutline(segment.em_dip, one.glyphIndices,
                                                       one.glyphAdvances, &no_offset, 1, FALSE,
                                                       FALSE, sink.Get())) &&
            SUCCEEDED(sink->Close())) {
          target->SetTransform(D2D1::Matrix3x2F::Translation(glyph_x, glyph_y) * about_glyph *
                               about_origin * page_transform);
          target->DrawGeometry(geometry.Get(), stroke_brush, item.stroke_width_dip,
                               stroke_style);
        }
      }
    }
    pen += advances[glyph];
  }
  target->SetTransform(about_origin * page_transform);
}

// A text run is drawn at its own origin: origin_x/origin_y and size_dip already carry the
// object CTM's translation and scale, so only the residual linear part -- a rotation or a
// shear, identity in the common case -- is applied here, about the run origin, before the
// page scale.
void draw_text(ID2D1RenderTarget* target, FontProvider& fonts, const DisplayList& list,
               const GlyphRunItem& item) {
  if (item.utf8.empty() || !std::isfinite(item.origin_x) || !std::isfinite(item.origin_y) ||
      !std::isfinite(item.size_dip) || !(item.size_dip > 0.0f) || !all_finite(item.transform)) {
    return;
  }

  // Shaping decides which font can draw the characters, and how many fonts it takes: a run the
  // document's own face cannot draw whole comes back as stretches, each with the face the system
  // fallback chain named for it.
  const ShapedRun shaped = fonts.shape(item);
  if (shaped.segments.empty()) {
    return;
  }

  const ComPtr<ID2D1Brush> brush =
      make_paint_brush(target, list, item.gradient, item.color_bgra);
  // A hollow run is stroked instead of filled: the pen is a paint of its own, and the letters are
  // their outline -- `GetGlyphRunOutline` on the same shaped stretch the fill would draw, so the
  // two agree glyph for glyph.
  const bool stroke = item.stroke_text && item.stroke_width_dip > 0.0f;
  ComPtr<ID2D1Brush> stroke_brush;
  ComPtr<ID2D1Factory> factory;
  ComPtr<ID2D1StrokeStyle> stroke_style;
  if (stroke) {
    stroke_brush = make_paint_brush(target, list, item.stroke_gradient, item.stroke_bgra);
    target->GetFactory(factory.GetAddressOf());
    if (factory == nullptr) {
      return;
    }
    // 表 34's pen: the run carries the dash pattern, caps, joins and miter limit in its own page
    // DIP, so no CTM scale is left to apply -- the run's size and stroke width already carry it.
    stroke_style = build_stroke_style(factory.Get(), item.cap, item.join, item.miter_limit,
                                      item.dash, item.dash_offset_dip, item.stroke_width_dip,
                                      1.0f);
  }
  const D2D1::Matrix3x2F residual = matrix_from(item.transform);
  float hscale = std::isfinite(item.hscale) && item.hscale > 0.0f ? item.hscale : 1.0f;
  if (hscale > 8.0f) {
    hscale = 8.0f;
  }

  D2D1_MATRIX_3X2_F page_transform = D2D1::Matrix3x2F::Identity();
  target->GetTransform(&page_transform);

  // Each stretch is drawn where the ones before it left the pen, so the run reads as one line
  // however many faces it took. `HScale` squeezes the glyphs about the run's own origin: the
  // advances handed to DirectWrite are divided by it, so after the transform the pen still
  // moves the distance the document wrote.
  float pen_x = 0.0f;
  for (const ShapedSegment& segment : shaped.segments) {
    if (segment.face == nullptr || segment.glyph_indices.empty()) {
      pen_x += segment.advance_dip;
      continue;
    }
    // A DWRITE_GLYPH_RUN names one advance and one offset per glyph index, so two vectors of
    // different lengths would have DirectWrite read past the shorter one. shape() always fills
    // them together, so a mismatch is a stretch that cannot be drawn: it is counted and dropped
    // rather than handed on, and the rest of the run still paints.
    if (segment.glyph_advances.size() != segment.glyph_indices.size() ||
        (!segment.glyph_offsets.empty() &&
         segment.glyph_offsets.size() != segment.glyph_indices.size())) {
      fonts.note_degraded_run();
      pen_x += segment.advance_dip;
      continue;
    }

    const float origin_x = item.origin_x + pen_x;
    // A character lying on its side is turned about the top of its box, so the box -- one em tall
    // -- is what fills the row; leaving it on the baseline would hang the body below the row.
    const float origin_y = item.sideways ? item.origin_y - segment.em_dip : item.origin_y;
    const D2D1::Matrix3x2F about_origin =
        D2D1::Matrix3x2F::Translation(-origin_x, -origin_y) *
        D2D1::Matrix3x2F::Scale(hscale, 1.0f) * residual *
        D2D1::Matrix3x2F::Translation(origin_x, origin_y);

    // The squeezes divides the advances and the glyphs' own x offsets; the y offsets are the
    // rows of a column label and are not touched.
    std::vector<float> advances = segment.glyph_advances;
    std::vector<DWRITE_GLYPH_OFFSET> offsets = segment.glyph_offsets;
    if (hscale != 1.0f) {
      for (float& advance : advances) {
        advance /= hscale;
      }
      for (DWRITE_GLYPH_OFFSET& offset : offsets) {
        offset.advanceOffset /= hscale;
      }
    }

    DWRITE_GLYPH_RUN glyphs{};
    glyphs.fontFace = segment.face.Get();
    glyphs.fontEmSize = segment.em_dip;
    glyphs.glyphCount = static_cast<UINT32>(segment.glyph_indices.size());
    glyphs.glyphIndices = segment.glyph_indices.data();
    glyphs.glyphAdvances = advances.data();
    glyphs.glyphOffsets = offsets.empty() ? nullptr : offsets.data();
    glyphs.isSideways = FALSE;
    glyphs.bidiLevel = 0;

    if (item.turn != 0) {
      // `CharDirection` on a run whose advances only the face knows: every glyph is turned about
      // its own pen position, and the pen walks the advances the run carries.
      draw_turned_glyphs(target, factory.Get(), item, segment, glyphs, advances, offsets, origin_x,
                         origin_y, about_origin, page_transform, brush.Get(),
                         stroke ? stroke_brush.Get() : nullptr, stroke_style.Get());
      pen_x += segment.advance_dip;
      continue;
    }

    target->SetTransform(about_origin * page_transform);
    if (item.fill_text) {
      target->DrawGlyphRun(D2D1::Point2F(origin_x, origin_y), &glyphs, brush.Get(),
                           DWRITE_MEASURING_MODE_NATURAL);
    }
    if (stroke) {
      // The outline is asked for in the same em cell, at the same advances and offsets, so the pen
      // follows the glyph the fill would have drawn. Its geometry is in the run's own space -- the
      // baseline origin at (0, 0), which `DrawGlyphRun` is handed separately -- so the run origin
      // is prepended to the matrix the run draws under.
      ComPtr<ID2D1PathGeometry> geometry;
      ComPtr<ID2D1GeometrySink> sink;
      if (SUCCEEDED(factory->CreatePathGeometry(geometry.GetAddressOf())) &&
          SUCCEEDED(geometry->Open(sink.GetAddressOf()))) {
        if (SUCCEEDED(segment.face->GetGlyphRunOutline(
                segment.em_dip, glyphs.glyphIndices, glyphs.glyphAdvances, glyphs.glyphOffsets,
                glyphs.glyphCount, FALSE, FALSE, sink.Get())) &&
            SUCCEEDED(sink->Close())) {
          target->SetTransform(D2D1::Matrix3x2F::Translation(origin_x, origin_y) * about_origin *
                               page_transform);
          target->DrawGeometry(geometry.Get(), stroke_brush.Get(), item.stroke_width_dip,
                               stroke_style.Get());
          target->SetTransform(about_origin * page_transform);
        }
      }
    }
    pen_x += segment.advance_dip;
  }
  target->SetTransform(page_transform);
}

// One picture, stretched over its boundary and turned by the object CTM. Direct2D has no
// source rectangle on a bitmap brush, so the brush's transform is what maps the bitmap's
// own rectangle -- its whole surface, with clamp extend modes so nothing outside it ever
// shows -- onto the destination: no tiling, no cropping, and an image that is smaller than
// its box is scaled up rather than repeated.
void draw_image(ID2D1RenderTarget* target, ImageCache& images, const DisplayList& list,
                const ImageItem& item) {
  if (!all_finite(item.transform) || !std::isfinite(item.dest_x) ||
      !std::isfinite(item.dest_y) || !std::isfinite(item.dest_w) ||
      !std::isfinite(item.dest_h)) {
    return;
  }
  if (item.image_index < 0 ||
      static_cast<std::size_t>(item.image_index) >= list.images.size()) {
    return;
  }
  // A boundary with no area paints nothing, and so does a picture the cache could not
  // decode: the page keeps the rest of its content either way.
  if (item.dest_w == 0.0f || item.dest_h == 0.0f) {
    return;
  }

  const ImageRequest& request = list.images[static_cast<std::size_t>(item.image_index)];
  // The mask the object names is a picture request of its own, decoded by the same cache.
  std::string_view mask_id;
  std::span<const std::byte> mask_bytes;
  if (item.mask_index >= 0 && static_cast<std::size_t>(item.mask_index) < list.images.size()) {
    const ImageRequest& mask = list.images[static_cast<std::size_t>(item.mask_index)];
    mask_id = mask.resource_id;
    mask_bytes = mask.bytes;
  }
  ID2D1Bitmap* const bitmap = images.get(request.resource_id, request.bytes,
                                         request.white_is_transparent, mask_id, mask_bytes);
  if (bitmap == nullptr) {
    return;
  }

  // A Boundary is a corner and two lengths, and a damaged document can write a negative
  // one; folding the two corners into left/top/right/bottom keeps the rectangle drawable
  // without moving it. The picture's own mirroring comes from its CTM, never from the sign
  // of the boundary.
  const float other_x = item.dest_x + item.dest_w;
  const float other_y = item.dest_y + item.dest_h;
  const float left = item.dest_w < 0.0f ? other_x : item.dest_x;
  const float top = item.dest_h < 0.0f ? other_y : item.dest_y;
  const float right = item.dest_w < 0.0f ? item.dest_x : other_x;
  const float bottom = item.dest_h < 0.0f ? item.dest_y : other_y;
  const D2D1_SIZE_F bitmap_size = bitmap->GetSize();
  if (!(bitmap_size.width > 0.0f) || !(bitmap_size.height > 0.0f)) {
    return;
  }

  // The brush pattern lives in the same space as the rectangle it fills, so the pattern is
  // scaled from bitmap pixels to the boundary and then moved to its corner: the bitmap's
  // own rectangle lands exactly on the destination rectangle.
  const D2D1_BITMAP_BRUSH_PROPERTIES bitmap_properties = D2D1::BitmapBrushProperties(
      D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
  const D2D1_BRUSH_PROPERTIES brush_properties = D2D1::BrushProperties(
      std::clamp(item.opacity, 0.0f, 1.0f),
      D2D1::Matrix3x2F::Scale((right - left) / bitmap_size.width,
                              (bottom - top) / bitmap_size.height) *
          D2D1::Matrix3x2F::Translation(left, top));
  ComPtr<ID2D1BitmapBrush> brush;
  check(target->CreateBitmapBrush(bitmap, bitmap_properties, brush_properties,
                                  brush.GetAddressOf()),
        "ID2D1RenderTarget::CreateBitmapBrush");

  D2D1_MATRIX_3X2_F page_transform = D2D1::Matrix3x2F::Identity();
  target->GetTransform(&page_transform);
  target->SetTransform(matrix_from(item.transform) * page_transform);
  target->FillRectangle(D2D1::RectF(left, top, right, bottom), brush.Get());
  target->SetTransform(page_transform);
}

}  // namespace

D2dRenderer::D2dRenderer(ID2D1Factory& factory, FontProvider* fonts, ImageCache* images)
    : factory_(factory), fonts_(fonts), images_(images) {}

void D2dRenderer::draw(const DisplayList& list, ID2D1RenderTarget* target, float scale) {
  if (target == nullptr) {
    throw RenderError("draw: no render target");
  }
  if (!(scale > 0.0f) || !std::isfinite(scale)) {
    throw RenderError("draw: scale must be positive and finite");
  }

  ID2D1Factory* const factory = &factory_;

  // The page's own fonts go in before any of its text: a run that names an embedded font has
  // to find it ahead of whatever the system happens to have. GlyphRunItem::embedded_font is the
  // position in this list, so the index is passed along: a document can ship several subsets of
  // one family, and only the file a run names holds the glyphs it needs. add_embedded_font()
  // recognises a font it already has by family name and file size, so repainting the same page
  // pays a comparison rather than a re-parse.
  if (fonts_ != nullptr) {
    for (std::size_t index = 0; index < list.embedded_fonts.size(); ++index) {
      const EmbeddedFont& font = list.embedded_fonts[index];
      fonts_->add_embedded_font(font.family_name, font.bytes, index);
    }
  }

  D2D1_MATRIX_3X2_F caller_transform = D2D1::Matrix3x2F::Identity();
  target->GetTransform(&caller_transform);
  // The caller's transform comes first and the DIP-to-pixel scale after it, so a caller that
  // pre-translated the target -- a control placing a page below the one above it -- keeps
  // that placement and still gets its DIPs scaled.
  target->SetTransform(caller_transform * D2D1::Matrix3x2F::Scale(scale, scale));

  // Grayscale keeps a glyph's coverage independent of the subpixel grid of whatever monitor
  // the page is on, so the same page reads back the same values -- which is what the pixel
  // tests, and a page exported to a bitmap, need.
  const D2D1_TEXT_ANTIALIAS_MODE caller_text_mode = target->GetTextAntialiasMode();
  target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

  // The open clip layers, innermost last. Popping is driven by this stack rather than by the
  // item stream alone, so a ClipPopItem with nothing to pop is ignored and a clip left open
  // at the end is still popped before the caller ends the draw session.
  std::vector<ComPtr<ID2D1Layer>> layers;
  std::vector<std::size_t> group_ends;
  for (std::size_t i = 0; i < list.items.size(); ++i) {
    while (!group_ends.empty() && group_ends.back() == i) {
      target->PopLayer();
      layers.pop_back();
      group_ends.pop_back();
    }
    const auto& item = list.items[i];
    if (const auto* path = std::get_if<PathItem>(&item)) {
      draw_path(target, factory, list, *path);
    } else if (const auto* run = std::get_if<GlyphRunItem>(&item)) {
      if (fonts_ != nullptr) {
        draw_text(target, *fonts_, list, *run);
      }
    } else if (const auto* clip = std::get_if<ClipItem>(&item)) {
      push_clip(target, factory, *clip, *fonts_, layers);
    } else if (const auto* group = std::get_if<OpacityGroup>(&item)) {
      ComPtr<ID2D1Layer> layer;
      check(target->CreateLayer(layer.GetAddressOf()), "ID2D1RenderTarget::CreateLayer");
      auto parameters = D2D1::LayerParameters();
      parameters.opacity = group->opacity;
      layers.push_back(std::move(layer));
      group_ends.push_back(i + 1 + group->item_count);
      target->PushLayer(parameters, layers.back().Get());
    } else if (const auto* image = std::get_if<ImageItem>(&item)) {
      if (images_ != nullptr) {
        draw_image(target, *images_, list, *image);
      }
    } else if (std::holds_alternative<ClipPopItem>(item)) {
      if (!layers.empty()) {
        target->PopLayer();
        layers.pop_back();
      }
    }
  }
  while (!layers.empty()) {
    target->PopLayer();
    layers.pop_back();
  }

  target->SetTextAntialiasMode(caller_text_mode);
  target->SetTransform(caller_transform);
}

}  // namespace ofd::render
