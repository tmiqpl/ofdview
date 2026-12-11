#include "render/d2d/d2d_canvas.hpp"
#include "render/d2d/d2d_support.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "render/d2d/d2d_fonts.hpp"
#include "render/d2d/d2d_images.hpp"
#include "render/gradient_raster.hpp"
#include "render/render_error.hpp"

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

// The seam's six numbers and Direct2D's six numbers are the same transform: a point is
// (a*x + c*y + e, b*x + d*y + f) either way, so the values are handed on and never rearranged.
D2D1::Matrix3x2F to_d2d(const Matrix& matrix) noexcept {
  return D2D1::Matrix3x2F(matrix.a, matrix.b, matrix.c, matrix.d, matrix.e, matrix.f);
}

// A single closed rectangle whose four edges are horizontal/vertical, and whose current
// transform preserves that property. Never use an AABB as a substitute for a general quad.
bool axis_clip_rect(const Path& path, const Matrix& matrix, D2D1_RECT_F& rect) noexcept {
  const auto segments = path.segments();
  if (segments.size() != 5 || segments[0].kind != Path::Segment::Kind::MoveTo ||
      segments[4].kind != Path::Segment::Kind::Close ||
      !((matrix.b == 0.0f && matrix.c == 0.0f) || (matrix.a == 0.0f && matrix.d == 0.0f))) {
    return false;
  }
  rect = D2D1::RectF(segments[0].x[0], segments[0].x[1], segments[0].x[0], segments[0].x[1]);
  for (std::size_t i = 0; i < 4; ++i) {
    const auto& point = segments[i];
    const auto& next = segments[(i + 1) % 4];
    if ((i != 0 && point.kind != Path::Segment::Kind::LineTo) ||
        !std::isfinite(point.x[0]) || !std::isfinite(point.x[1]) ||
        ((point.x[0] == next.x[0]) == (point.x[1] == next.x[1]))) {
      return false;
    }
    rect.left = (std::min)(rect.left, point.x[0]);
    rect.top = (std::min)(rect.top, point.x[1]);
    rect.right = (std::max)(rect.right, point.x[0]);
    rect.bottom = (std::max)(rect.bottom, point.x[1]);
  }
  bool seen[2][2] = {};
  for (std::size_t i = 0; i < 4; ++i) {
    const auto& point = segments[i];
    if ((point.x[0] != rect.left && point.x[0] != rect.right) ||
        (point.x[1] != rect.top && point.x[1] != rect.bottom)) {
      return false;
    }
    bool& corner = seen[point.x[1] == rect.bottom][point.x[0] == rect.right];
    if (corner) return false;
    corner = true;
  }
  return rect.right > rect.left && rect.bottom > rect.top;
}

// Appends the path's segments to `sink`. The points are page DIP already -- the translator folded
// each item's own matrix into them -- so nothing is transformed here. Figures the path leaves open
// stay open: the fill rule closes them implicitly when filled, and a stroke correctly leaves them
// open.
void add_figures(ID2D1GeometrySink* sink, const Path& path) {
  bool figure_open = false;
  for (const Path::Segment& segment : path.segments()) {
    switch (segment.kind) {
      case Path::Segment::Kind::MoveTo:
        if (figure_open) {
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
        }
        sink->BeginFigure(D2D1::Point2F(segment.x[0], segment.x[1]), D2D1_FIGURE_BEGIN_FILLED);
        figure_open = true;
        break;
      case Path::Segment::Kind::LineTo: {
        const D2D1_POINT_2F end = D2D1::Point2F(segment.x[0], segment.x[1]);
        if (figure_open) {
          sink->AddLine(end);
        } else {
          sink->BeginFigure(end, D2D1_FIGURE_BEGIN_FILLED);
          figure_open = true;
        }
        break;
      }
      case Path::Segment::Kind::CubicTo: {
        const D2D1_POINT_2F control1 = D2D1::Point2F(segment.x[0], segment.x[1]);
        const D2D1_POINT_2F control2 = D2D1::Point2F(segment.x[2], segment.x[3]);
        const D2D1_POINT_2F end = D2D1::Point2F(segment.x[4], segment.x[5]);
        if (!figure_open) {
          sink->BeginFigure(control1, D2D1_FIGURE_BEGIN_FILLED);
          figure_open = true;
        }
        sink->AddBezier(D2D1::BezierSegment(control1, control2, end));
        break;
      }
      case Path::Segment::Kind::Close:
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

// Builds the path as one Direct2D geometry, in page DIP. An empty path is an empty geometry, which
// is what a clip with no contours means: a region that keeps nothing in it.
ComPtr<ID2D1PathGeometry> build_geometry(ID2D1Factory& factory, const Path& path) {
  ComPtr<ID2D1PathGeometry> geometry;
  check(factory.CreatePathGeometry(geometry.GetAddressOf()),
        "ID2D1Factory::CreatePathGeometry");
  ComPtr<ID2D1GeometrySink> sink;
  check(geometry->Open(&sink), "ID2D1PathGeometry::Open");
  sink->SetFillMode(path.fill_rule() == FillRule::EvenOdd ? D2D1_FILL_MODE_ALTERNATE
                                                         : D2D1_FILL_MODE_WINDING);
  add_figures(sink.Get(), path);
  check(sink->Close(), "ID2D1GeometrySink::Close");
  return geometry;
}

// The spread a ramp asks for, as the mode Direct2D continues it past its ends with.
D2D1_EXTEND_MODE extend_mode(Spread spread) noexcept {
  switch (spread) {
    case Spread::Repeat:
      return D2D1_EXTEND_MODE_WRAP;
    case Spread::Reflect:
      return D2D1_EXTEND_MODE_MIRROR;
    case Spread::Pad:
      break;
  }
  return D2D1_EXTEND_MODE_CLAMP;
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

// The stroke style one painted pen asks for. Direct2D measures a dash and its offset in multiples of
// the width the geometry is stroked with, and the seam writes both in DIP, so the pattern is divided
// by that width here.
ComPtr<ID2D1StrokeStyle> build_stroke_style(ID2D1Factory& factory, const Paint& paint) {
  D2D1_STROKE_STYLE_PROPERTIES properties = D2D1::StrokeStyleProperties();
  properties.startCap = paint.cap == CapStyle::Round    ? D2D1_CAP_STYLE_ROUND
                        : paint.cap == CapStyle::Square ? D2D1_CAP_STYLE_SQUARE
                                                        : D2D1_CAP_STYLE_FLAT;
  properties.endCap = properties.startCap;
  properties.dashCap = properties.startCap;
  properties.lineJoin = paint.join == JoinStyle::Round   ? D2D1_LINE_JOIN_ROUND
                        : paint.join == JoinStyle::Bevel ? D2D1_LINE_JOIN_BEVEL
                                                         : D2D1_LINE_JOIN_MITER;
  // OFD's default is 4.234; Direct2D refuses a limit below 1.
  properties.miterLimit =
      std::isfinite(paint.miter_limit) ? (std::max)(1.0f, paint.miter_limit) : 4.234f;
  properties.dashOffset = 0.0f;

  std::vector<float> dashes;
  if (!paint.dash.empty() && dash_is_usable(paint.dash) && paint.stroke_width > 0.0f) {
    dashes.reserve(paint.dash.size() * 2);
    for (const float length : paint.dash) {
      dashes.push_back(length / paint.stroke_width);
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
    properties.dashOffset = dash_offset_in_widths(paint.dash_offset, paint.stroke_width, total);
  }

  ComPtr<ID2D1StrokeStyle> style;
  check(factory.CreateStrokeStyle(properties, dashes.empty() ? nullptr : dashes.data(),
                                  static_cast<UINT32>(dashes.size()), style.GetAddressOf()),
        "ID2D1Factory::CreateStrokeStyle");
  return style;
}

}  // namespace

D2dCanvas::D2dCanvas(ID2D1RenderTarget* target, ID2D1Factory* factory, D2dFontLibrary* fonts,
                     D2dImages* images)
    : target_(target), factory_(factory), fonts_(fonts), images_(images) {
  if (target_ == nullptr) {
    throw RenderError("D2dCanvas: no render target");
  }
  if (factory_ == nullptr) {
    throw RenderError("D2dCanvas: no Direct2D factory");
  }
  // The page's matrix starts at the identity rather than at whatever the target was left holding:
  // the first set_matrix() replaces it, and a canvas that is drawn on without one lays the page out
  // in device pixels.
  apply_transform();
}

D2dCanvas::~D2dCanvas() {
  // The layer stack is the target's, not this view's: a group or a clip the page never closed is
  // still open here, and leaving it would poison the target for every frame drawn after this one.
  while (!layers_.empty()) {
    pop_clip_or_layer();
  }
}

void D2dCanvas::pop_clip_or_layer() noexcept {
  if (layers_.back()) {
    target_->PopLayer();
  } else {
    target_->PopAxisAlignedClip();
  }
  layers_.pop_back();
}

void D2dCanvas::apply_transform() { target_->SetTransform(to_d2d(matrix_)); }

void D2dCanvas::save() { saved_.push_back(State{matrix_, layers_.size()}); }

void D2dCanvas::restore() {
  if (saved_.empty()) {
    // A restore with nothing saved: the layer stack and the matrix are the caller's, and a page that
    // unbalanced its saves must not take the frame's own state with it.
    return;
  }
  const State state = saved_.back();
  saved_.pop_back();
  // The clip this save opened, and any layer a group opened inside it, go with it.
  while (layers_.size() > state.layers) {
    pop_clip_or_layer();
  }
  matrix_ = state.matrix;
  apply_transform();
}

void D2dCanvas::set_matrix(const Matrix& page_to_device) {
  // Replaced rather than composed: the page's transform is one value, so a frame cannot inherit the
  // last one's.
  matrix_ = page_to_device;
  apply_transform();
}

void D2dCanvas::concat(const Matrix& local_to_current) {
  // `local_to_current` is applied first, so it is the right-hand factor: the point goes through it
  // and then through the page's own matrix.
  matrix_ = matrix_ * local_to_current;
  apply_transform();
}

void D2dCanvas::clip_path(const Path& region) {
  D2D1_RECT_F rect{};
  if (axis_clip_rect(region, matrix_, rect)) {
    // Track the push before changing Direct2D state: allocation failure leaves no untracked clip.
    layers_.emplace_back();
    target_->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    return;
  }
  const ComPtr<ID2D1PathGeometry> mask = build_geometry(*factory_, region);
  ComPtr<ID2D1Layer> layer;
  check(target_->CreateLayer(layer.GetAddressOf()), "ID2D1RenderTarget::CreateLayer");
  D2D1_LAYER_PARAMETERS parameters = D2D1::LayerParameters();
  // A clip is the boundary its content must stay inside, so the mask is always a geometry: one the
  // region's contours fill, and an empty one when they fill nothing -- which keeps everything out,
  // the one answer a clip may never get wrong. A null mask would show the content unclipped.
  parameters.geometricMask = mask.Get();
  parameters.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
  parameters.opacity = 1.0f;
  // Allocate bookkeeping before pushing. PushLayer itself reports failure at EndDraw.
  layers_.push_back(std::move(layer));
  target_->PushLayer(parameters, layers_.back().Get());
}

ComPtr<ID2D1Brush> D2dCanvas::brush_for(const Paint& paint) {
  const Shader& shader = paint.shader;
  ComPtr<ID2D1Brush> brush;
  // A flat colour is a Shader of kind Solid, and a gradient that cannot be made -- fewer than two
  // stops -- falls back to its colour, so the object still paints.
  const bool gradient = shader.kind != Shader::Kind::Solid && shader.stops.size() >= 2;
  if (!gradient) {
    ComPtr<ID2D1SolidColorBrush> solid;
    check(target_->CreateSolidColorBrush(color_from_word(shader.color),
                                        solid.GetAddressOf()),
          "ID2D1RenderTarget::CreateSolidColorBrush");
    brush = solid;
  } else {
    // A radial ramp is a circle at its end point with its origin wherever the document put the start
    // point: Direct2D takes the origin as an offset from the circle's centre, so an eccentric ramp
    // is an offset rather than another shape. That ramp runs from a radius of zero at the origin,
    // while the document's starts at `r0`, so a radial ramp's stops are shifted out: the first one
    // sits at r0/r1 of the way to the circle, which is where the inner circle is.
    const float radius = shader.r1 > 0.0f ? shader.r1 : 1.0f;
    const bool radial = shader.kind == Shader::Kind::Radial;
    const float inner = radial ? std::clamp(shader.r0 / radius, 0.0f, 1.0f) : 0.0f;
    std::vector<D2D1_GRADIENT_STOP> stops;
    stops.reserve(shader.stops.size());
    for (const GradientStop& stop : shader.stops) {
      const float position = std::clamp(stop.position, 0.0f, 1.0f);
      stops.push_back(D2D1_GRADIENT_STOP{inner + position * (1.0f - inner),
                                         color_from_word(stop.bgra)});
    }
    ComPtr<ID2D1GradientStopCollection> collection;
    if (FAILED(target_->CreateGradientStopCollection(stops.data(),
                                                     static_cast<UINT32>(stops.size()),
                                                     D2D1_GAMMA_2_2, extend_mode(shader.spread),
                                                     collection.GetAddressOf()))) {
      ComPtr<ID2D1SolidColorBrush> solid;
      check(target_->CreateSolidColorBrush(color_from_word(shader.color),
                                          solid.GetAddressOf()),
            "ID2D1RenderTarget::CreateSolidColorBrush");
      brush = solid;
    } else if (!radial) {
      ComPtr<ID2D1LinearGradientBrush> linear;
      const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES properties =
          D2D1::LinearGradientBrushProperties(D2D1::Point2F(shader.x0, shader.y0),
                                              D2D1::Point2F(shader.x1, shader.y1));
      check(target_->CreateLinearGradientBrush(properties, collection.Get(),
                                               linear.GetAddressOf()),
            "ID2D1RenderTarget::CreateLinearGradientBrush");
      brush = linear;
    } else {
      ComPtr<ID2D1RadialGradientBrush> radial_brush;
      const D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES properties =
          D2D1::RadialGradientBrushProperties(
              D2D1::Point2F(shader.x1, shader.y1),
              D2D1::Point2F(shader.x0 - shader.x1, shader.y0 - shader.y1), radius, radius);
      check(target_->CreateRadialGradientBrush(properties, collection.Get(),
                                               radial_brush.GetAddressOf()),
            "ID2D1RenderTarget::CreateRadialGradientBrush");
      brush = radial_brush;
    }
  }
  // The paint's own alpha, on top of whatever the shader's colours carry.
  const float opacity = std::isfinite(paint.opacity) ? std::clamp(paint.opacity, 0.0f, 1.0f) : 1.0f;
  if (opacity != 1.0f) {
    brush->SetOpacity(opacity);
  }
  return brush;
}

ComPtr<ID2D1BitmapBrush> D2dCanvas::software_ramp_brush(const Shader& ramp, float opacity,
                                                          const D2D1_RECT_F& extent,
                                                          ComPtr<ID2D1Bitmap>& holder) {
  if (!needs_software_ramp(ramp)) {
    return nullptr;
  }
  const RampBounds bounds{extent.left, extent.top, extent.right - extent.left,
                          extent.bottom - extent.top};
  // The geometry is in page DIP, which is the space the ramp is written in, so the samples are the
  // ramp's own. The raster is sized by how many device pixels a DIP is.
  const float device_per_dip = matrix_.length_scale();
  if (!(device_per_dip > 0.0f)) {
    return nullptr;
  }
  int width = 0;
  int height = 0;
  std::vector<std::uint32_t> pixels;
  if (!rasterise_ramp(ramp, bounds, device_per_dip, width, height, pixels)) {
    return nullptr;
  }
  // The samples are 0xAARRGGBB with straight alpha -- the seam's own order -- and the bitmap is
  // declared premultiplied because that is the one Direct2D blends. Premultiply them here, folding
  // the paint's own opacity in as the GDI+ canvas does: a bitmap brush has no opacity of its own,
  // so both backends lay down the same sample.
  for (std::uint32_t& word : pixels) {
    word = premultiplied(word, opacity);
  }
  const D2D1_BITMAP_PROPERTIES bitmap_properties = D2D1::BitmapProperties(
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
  ComPtr<ID2D1Bitmap> bitmap;
  if (FAILED(target_->CreateBitmap(
          D2D1::SizeU(static_cast<UINT32>(width), static_cast<UINT32>(height)), pixels.data(),
          static_cast<UINT32>(width) * 4u, bitmap_properties, bitmap.GetAddressOf()))) {
    return nullptr;
  }
  const D2D1_BITMAP_BRUSH_PROPERTIES bitmap_brush_properties = D2D1::BitmapBrushProperties(
      D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
  const float scale = static_cast<float>(width) / bounds.width;
  const D2D1_BRUSH_PROPERTIES brush_properties = D2D1::BrushProperties(
      1.0f, D2D1::Matrix3x2F::Scale(1.0f / scale, 1.0f / scale) *
                D2D1::Matrix3x2F::Translation(bounds.x, bounds.y));
  ComPtr<ID2D1BitmapBrush> brush;
  if (FAILED(target_->CreateBitmapBrush(bitmap.Get(), bitmap_brush_properties, brush_properties,
                                        brush.GetAddressOf()))) {
    return nullptr;
  }
  holder = std::move(bitmap);
  return brush;
}

bool D2dCanvas::fill_with_software_ramp(const Shader& ramp, float opacity,
                                        ID2D1Geometry* geometry) {
  if (geometry == nullptr) {
    return false;
  }
  D2D1_RECT_F extent{};
  if (FAILED(geometry->GetBounds(nullptr, &extent))) {
    return false;
  }
  ComPtr<ID2D1Bitmap> bitmap;
  const ComPtr<ID2D1BitmapBrush> brush = software_ramp_brush(ramp, opacity, extent, bitmap);
  if (brush == nullptr) {
    return false;
  }
  target_->FillGeometry(geometry, brush.Get());
  return true;
}

bool D2dCanvas::stroke_with_software_ramp(const Shader& ramp, float opacity, const Paint& stroke,
                                          ID2D1Geometry* geometry) {
  if (geometry == nullptr || !needs_software_ramp(ramp)) {
    return false;
  }
  // The raster has to cover the ink, not just the path: a stroke along a straight line has no
  // height of its own.
  D2D1_RECT_F extent{};
  if (FAILED(geometry->GetBounds(nullptr, &extent))) {
    return true;
  }
  const float half = std::isfinite(stroke.stroke_width) ? stroke.stroke_width * 0.5f : 0.0f;
  // A mitre reaches past the corner by the limit's multiple of the width, and the bitmap brush
  // clamps at its edge: the raster has to cover the ink or a sharp corner shows the edge sample.
  const float reach =
      stroke.join == JoinStyle::Miter && std::isfinite(stroke.miter_limit)
          ? half * (std::max)(1.0f, stroke.miter_limit)
          : half;
  extent.left -= reach;
  extent.top -= reach;
  extent.right += reach;
  extent.bottom += reach;
  ComPtr<ID2D1Bitmap> bitmap;
  const ComPtr<ID2D1BitmapBrush> brush = software_ramp_brush(ramp, opacity, extent, bitmap);
  if (brush == nullptr) {
    return false;
  }
  const ComPtr<ID2D1StrokeStyle> style = build_stroke_style(*factory_, stroke);
  target_->DrawGeometry(geometry, brush.Get(), stroke.stroke_width, style.Get());
  return true;
}

void D2dCanvas::draw_path(const Path& path, const Paint* fill, const Paint* stroke) {
  if (path.empty() || (fill == nullptr && stroke == nullptr)) {
    return;
  }
  const ComPtr<ID2D1PathGeometry> geometry = build_geometry(*factory_, path);
  if (fill != nullptr && !fill_with_software_ramp(fill->shader, fill->opacity, geometry.Get())) {
    const ComPtr<ID2D1Brush> brush = brush_for(*fill);
    target_->FillGeometry(geometry.Get(), brush.Get());
  }
  // A pen with no width paints nothing: the translator drops such a stroke, and a width that is not
  // a number is no width at all.
  if (stroke != nullptr && std::isfinite(stroke->stroke_width) && stroke->stroke_width > 0.0f) {
    if (!stroke_with_software_ramp(stroke->shader, stroke->opacity, *stroke, geometry.Get())) {
      const ComPtr<ID2D1Brush> brush = brush_for(*stroke);
      const ComPtr<ID2D1StrokeStyle> style = build_stroke_style(*factory_, *stroke);
      target_->DrawGeometry(geometry.Get(), brush.Get(), stroke->stroke_width, style.Get());
    }
  }
}

void D2dCanvas::draw_image(const Image& image, const Rect& dest, float opacity) {
  if (images_ == nullptr) {
    throw RenderError("draw_image: this canvas has no picture store");
  }
  const auto* const picture = dynamic_cast<const D2dImage*>(&image);
  if (picture == nullptr) {
    // A picture this backend did not decode cannot be drawn by its target: the two belong together,
    // and a frame drawn with the wrong pair is a device-level mistake rather than a document oddity.
    throw RenderError("draw_image: the picture was not decoded by this device");
  }
  ID2D1Bitmap* const bitmap = picture->bitmap(target_);
  if (bitmap == nullptr) {
    // A picture the target refused is one the page does without.
    return;
  }
  if (!(dest.w > 0.0f) || !(dest.h > 0.0f)) {
    return;
  }
  const D2D1_SIZE_F bitmap_size = bitmap->GetSize();
  if (!(bitmap_size.width > 0.0f) || !(bitmap_size.height > 0.0f)) {
    return;
  }
  const float left = dest.x;
  const float top = dest.y;
  const float right = dest.x + dest.w;
  const float bottom = dest.y + dest.h;

  // Direct2D has no source rectangle on a bitmap brush, so the brush's transform is what maps the
  // bitmap's own rectangle -- its whole surface, with clamp extend modes so nothing outside it ever
  // shows -- onto the destination: no tiling, no cropping, and a picture smaller than its box is
  // scaled up rather than repeated.
  const D2D1_BITMAP_BRUSH_PROPERTIES bitmap_properties = D2D1::BitmapBrushProperties(
      D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
  // A non-finite opacity reads as 1 here, as it does for a brush and a group layer: the seam filters
  // non-finite input, so this is only the local convention, and letting the object show is the safer
  // half of it.
  const D2D1_BRUSH_PROPERTIES brush_properties = D2D1::BrushProperties(
      std::isfinite(opacity) ? std::clamp(opacity, 0.0f, 1.0f) : 1.0f,
      D2D1::Matrix3x2F::Scale((right - left) / bitmap_size.width,
                              (bottom - top) / bitmap_size.height) *
          D2D1::Matrix3x2F::Translation(left, top));
  ComPtr<ID2D1BitmapBrush> brush;
  check(target_->CreateBitmapBrush(bitmap, bitmap_properties, brush_properties,
                                   brush.GetAddressOf()),
        "ID2D1RenderTarget::CreateBitmapBrush");
  target_->FillRectangle(D2D1::RectF(left, top, right, bottom), brush.Get());
}

void D2dCanvas::draw_glyphs(const Typeface& typeface, float em_dip,
                            std::span<const std::uint16_t> glyphs,
                            std::span<const GlyphPlacement> placements, const Paint& paint) {
  if (fonts_ == nullptr) {
    throw RenderError("draw_glyphs: this canvas has no font library");
  }
  const auto* const face = dynamic_cast<const D2dTypeface*>(&typeface);
  if (face == nullptr) {
    throw RenderError("draw_glyphs: the face was not made by this device");
  }
  if (glyphs.empty() || placements.size() != glyphs.size() || !(em_dip > 0.0f) ||
      !std::isfinite(em_dip)) {
    return;
  }
  const ComPtr<ID2D1Brush> brush = brush_for(paint);

  // Grayscale keeps a glyph's coverage independent of whatever subpixel grid the monitor the page is
  // shown on has, so the same page reads back the same values -- which is what an exported bitmap
  // and a pixel test need. The caller's own mode goes back afterwards.
  const D2D1_TEXT_ANTIALIAS_MODE caller_mode = target_->GetTextAntialiasMode();
  target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

  const float advance = 0.0f;
  const DWRITE_GLYPH_OFFSET no_offset{0.0f, 0.0f};
  for (std::size_t index = 0; index < glyphs.size(); ++index) {
    DWRITE_GLYPH_RUN one{};
    one.fontFace = face->font_face();
    one.fontEmSize = em_dip;
    one.glyphCount = 1;
    one.glyphIndices = glyphs.data() + index;
    one.glyphAdvances = &advance;
    one.glyphOffsets = &no_offset;
    one.isSideways = FALSE;
    one.bidiLevel = 0;
    // The glyph is drawn at the origin and its own matrix carries it -- the pen, a turn, a sideways
    // lift and a squeeze are all resolved before the call, and the page's matrix is what turns page
    // DIP into pixels.
    const Matrix placed = matrix_ * matrix_of(placements[index]);
    target_->SetTransform(to_d2d(placed));
    target_->DrawGlyphRun(D2D1::Point2F(0.0f, 0.0f), &one, brush.Get(),
                          DWRITE_MEASURING_MODE_NATURAL);
  }

  target_->SetTextAntialiasMode(caller_mode);
  apply_transform();
}

void D2dCanvas::save_layer(float alpha) {
  ComPtr<ID2D1Layer> layer;
  check(target_->CreateLayer(layer.GetAddressOf()), "ID2D1RenderTarget::CreateLayer");
  D2D1_LAYER_PARAMETERS parameters = D2D1::LayerParameters();
  // The group's alpha applies once to everything drawn into the layer, which is what an OFD
  // composite object means; nested groups save layers inside layers.
  parameters.opacity = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 1.0f;
  layers_.push_back(std::move(layer));
  target_->PushLayer(parameters, layers_.back().Get());
}

void D2dCanvas::restore_layer() {
  if (layers_.empty()) {
    return;
  }
  pop_clip_or_layer();
}

}  // namespace ofd::render
