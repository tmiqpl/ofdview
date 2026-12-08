#include "render/gdiplus/gdiplus_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "render/gdiplus/gdiplus_fonts.hpp"
#include "render/gdiplus/gdiplus_images.hpp"
#include "render/gradient_raster.hpp"

namespace ofd::render {
namespace {

// The display list carries 0xAARRGGBB -- alpha in the top byte, then red, green and blue -- and
// GDI+'s colour takes the four components separately.
Gdiplus::Color color_from_word(std::uint32_t word) noexcept {
  return Gdiplus::Color(static_cast<BYTE>(word >> 24), static_cast<BYTE>(word >> 16),
                        static_cast<BYTE>(word >> 8), static_cast<BYTE>(word));
}

// An affine matrix and its inverse, for the space a gradient is expressed in. False when the
// matrix cannot be inverted -- a degenerate CTM -- which leaves the paint to its solid colour.
bool invert(const float (&m)[6], float (&out)[6]) {
  const double determinant = static_cast<double>(m[0]) * m[3] - static_cast<double>(m[1]) * m[2];
  if (!std::isfinite(determinant) || determinant == 0.0) {
    return false;
  }
  const double a = m[3] / determinant;
  const double b = -static_cast<double>(m[1]) / determinant;
  const double c = -static_cast<double>(m[2]) / determinant;
  const double d = m[0] / determinant;
  out[0] = static_cast<float>(a);
  out[1] = static_cast<float>(b);
  out[2] = static_cast<float>(c);
  out[3] = static_cast<float>(d);
  out[4] = static_cast<float>(-(a * m[4] + c * m[5]));
  out[5] = static_cast<float>(-(b * m[4] + d * m[5]));
  return true;
}

// Malformed input from a damaged document can parse to coordinates no rasteriser should see; such
// an item is dropped rather than fed to GDI+.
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

// The CTM is part of the same guard: a non-finite matrix turns every point it touches into a NaN.
bool all_finite(const float (&transform)[6]) {
  for (const float value : transform) {
    if (!std::isfinite(value)) {
      return false;
    }
  }
  return true;
}

// A dash pattern GDI+ accepts: it refuses zero, negative and non-finite lengths, and a damaged
// document can write any of them. An unusable pattern leaves the stroke solid.
bool dash_is_usable(const std::vector<float>& dash) {
  for (const float length : dash) {
    if (!std::isfinite(length) || length <= 0.0f) {
      return false;
    }
  }
  return true;
}

// Builds the item's segments as one path, the way the Direct2D renderer builds the same input: a
// figure starts where the list first puts a point, and a figure the item leaves open stays open --
// the fill rule closes it implicitly when filled, and a stroke correctly leaves it open. A segment
// that arrives outside any figure starts one at its own first point.
bool build_path(const std::vector<PathSeg>& segs, bool even_odd, Gdiplus::GraphicsPath* path) {
  path->SetFillMode(even_odd ? Gdiplus::FillModeAlternate : Gdiplus::FillModeWinding);

  Gdiplus::PointF current;
  bool figure_open = false;
  // GDI+ has no "move to": a figure begins with the first point added to it. The flag is what
  // keeps CloseFigure off a figure that holds no point, which GDI+ refuses -- and a path stamped
  // with one failure would take the whole item with it.
  bool figure_has_points = false;

  for (const PathSeg& seg : segs) {
    switch (seg.kind) {
      case PathSeg::Kind::MoveTo:
        path->StartFigure();
        current = Gdiplus::PointF(seg.x[0], seg.x[1]);
        figure_open = true;
        figure_has_points = false;
        break;
      case PathSeg::Kind::LineTo: {
        const Gdiplus::PointF end(seg.x[0], seg.x[1]);
        if (figure_open) {
          path->AddLine(current, end);
          figure_has_points = true;
        } else {
          path->StartFigure();
          figure_open = true;
          figure_has_points = false;
        }
        current = end;
        break;
      }
      case PathSeg::Kind::CubicTo: {
        const Gdiplus::PointF control1(seg.x[0], seg.x[1]);
        const Gdiplus::PointF control2(seg.x[2], seg.x[3]);
        const Gdiplus::PointF end(seg.x[4], seg.x[5]);
        if (!figure_open) {
          path->StartFigure();
          figure_open = true;
          current = control1;
        }
        path->AddBezier(current, control1, control2, end);
        current = end;
        figure_has_points = true;
        break;
      }
      case PathSeg::Kind::Close:
        if (figure_open && figure_has_points) {
          path->CloseFigure();
        }
        figure_open = false;
        figure_has_points = false;
        break;
    }
  }
  return path->GetLastStatus() == Gdiplus::Ok;
}

// One dash offset in the unit a rasteriser measures it in -- multiples of the stroke width --
// folded into a single pattern period, so a document that writes an offset longer than its
// pattern (or a negative one) still starts the dashes somewhere. `total` is the pattern's length
// in the same multiples; 0 leaves the offset at the start.
float dash_offset_in_widths(float offset_dip, float width_dip, float total_widths) {
  if (!(width_dip > 0.0f) || !std::isfinite(offset_dip) || !std::isfinite(width_dip)) {
    return 0.0f;
  }
  float offset = offset_dip / width_dip;
  if (!(total_widths > 0.0f) || !std::isfinite(total_widths)) {
    return std::max(0.0f, offset);
  }
  offset = std::fmod(offset, total_widths);
  return offset < 0.0f ? offset + total_widths : offset;
}

// The stroke's caps, joins and dash pattern. GDI+'s custom dash lengths are multiples of the pen
// width, not DIP, and the display list's `dash` is in the same object DIP as that width -- so the
// multiple is the ratio of the two. The item's matrix scales the geometry, the pen width and the
// dashes together, which is what keeps a dash as long relative to the line as the document wrote
// it, however the object is scaled. The cap and join keep their OFD spelling: Square and Bevel
// are not rounded off to Butt and Miter. The caller has already established that the width is
// finite and positive. False means the pen carries no stroke the item asked for.
bool apply_stroke_style(Gdiplus::Pen& pen, CapStyle item_cap, JoinStyle item_join,
                        float item_miter_limit, const std::vector<float>& item_dash,
                        float item_dash_offset_dip, float item_stroke_width_dip) {
  const Gdiplus::LineCap cap = item_cap == CapStyle::Round   ? Gdiplus::LineCapRound
                              : item_cap == CapStyle::Square ? Gdiplus::LineCapSquare
                                                             : Gdiplus::LineCapFlat;
  // GDI+ has no square dash cap; a square-ended dash is drawn flat, which differs only by the
  // half width a square end adds to a dash a document rarely asks for.
  const Gdiplus::DashCap dash_cap =
      item_cap == CapStyle::Round ? Gdiplus::DashCapRound : Gdiplus::DashCapFlat;
  pen.SetLineCap(cap, cap, dash_cap);
  pen.SetLineJoin(item_join == JoinStyle::Round   ? Gdiplus::LineJoinRound
                  : item_join == JoinStyle::Bevel ? Gdiplus::LineJoinBevel
                                                  : Gdiplus::LineJoinMiter);
  // GDI+ refuses a miter limit below 1; OFD's default is 4.234 and its prose states 3.528.
  static_cast<void>(
      pen.SetMiterLimit(std::isfinite(item_miter_limit) ? std::max(1.0f, item_miter_limit)
                                                        : 4.234f));

  if (item_dash.empty() || !dash_is_usable(item_dash)) {
    return true;
  }
  std::vector<Gdiplus::REAL> dashes;
  dashes.reserve(item_dash.size() * 2);
  for (const float length : item_dash) {
    // A width small enough to be a denormal turns the ratio into an infinity, which is not a dash
    // length any rasteriser accepts. The Direct2D renderer drops the same stroke when its own
    // width overflows, so an item that cannot be stroked as written leaves its fill and no stroke
    // rather than whatever GDI+ would draw with a pattern it refused.
    const float multiple = length / item_stroke_width_dip;
    if (!std::isfinite(multiple)) {
      return false;
    }
    dashes.push_back(multiple);
  }
  // A dash array alternates dash and gap, so an odd list is a cycle of its whole length --
  // `4 2 1` is on 4, off 2, on 1, and then from the top again. Repeating the array inside itself
  // keeps that cycle whatever pairing is read into it, and is what the Direct2D renderer does with
  // the same list.
  if (dashes.size() % 2 != 0) {
    const std::size_t count = dashes.size();
    for (std::size_t index = 0; index < count; ++index) {
      dashes.push_back(dashes[index]);
    }
  }
  if (pen.SetDashPattern(dashes.data(), static_cast<INT>(dashes.size())) != Gdiplus::Ok) {
    return false;
  }
  float total = 0.0f;
  for (const Gdiplus::REAL length : dashes) {
    total += length;
  }
  static_cast<void>(pen.SetDashOffset(
      dash_offset_in_widths(item_dash_offset_dip, item_stroke_width_dip, total)));
  return true;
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

// A focal ramp -- two circles that do not share a centre -- is not a picture GDI+'s path gradient can
// make: that brush runs its colours inward from the path and parameterises an offset centre along
// its spokes, where Direct2D, PDF and SVG parameterise it along the cone through the two circles. So
// such a ramp is computed here into a bitmap the path is filled with -- the same cone Direct2D
// draws -- and the two backends show the same picture.
//
// `space` maps page DIP to the object space the path is drawn in. The bitmap is laid over the
// path's own bounds, sampled at the scale the page is being drawn at, so the ramp is as smooth as
// the geometry beside it.
bool fill_with_focal_ramp(Gdiplus::Graphics& graphics, const DisplayList& list, int gradient,
                          const Gdiplus::GraphicsPath& path, const float (&space)[6]) {
  if (gradient < 0 || static_cast<std::size_t>(gradient) >= list.gradients.size()) {
    return false;
  }
  const Shader ramp = shader_from(list.gradients[static_cast<std::size_t>(gradient)]);
  if (!needs_software_ramp(ramp)) {
    return false;
  }
  Gdiplus::RectF extent;
  if (path.GetBounds(&extent) != Gdiplus::Ok || !(extent.Width > 0.0f) || !(extent.Height > 0.0f) ||
      !std::isfinite(extent.Width) || !std::isfinite(extent.Height)) {
    return false;
  }
  // The page is drawn under a transform this graphics already holds: its scale is how many device
  // pixels one object unit is, and the ramp is sampled at that.
  Gdiplus::Matrix transform;
  if (graphics.GetTransform(&transform) != Gdiplus::Ok) {
    return false;
  }
  Gdiplus::REAL elements[6] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
  transform.GetElements(elements);
  const float device_per_unit =
      std::sqrt(std::fabs(elements[0] * elements[3] - elements[1] * elements[2]));
  if (!std::isfinite(device_per_unit) || !(device_per_unit > 0.0f)) {
    return false;
  }
  // `space` sends a page point into the object space the bitmap covers; its inverse sends a sample
  // back to the page point the ramp is written in.
  float to_page[6];
  if (!invert(space, to_page)) {
    return false;
  }
  int width = 0;
  int height = 0;
  std::vector<std::uint32_t> ramp_pixels;
  const RampBounds bounds{extent.X, extent.Y, extent.Width, extent.Height};
  if (!rasterise_ramp(ramp, bounds, to_page, device_per_unit, width, height, ramp_pixels)) {
    return false;
  }
  const float scale = static_cast<float>(width) / bounds.width;

  Gdiplus::Bitmap bitmap(width, height, PixelFormat32bppPARGB);
  if (bitmap.GetLastStatus() != Gdiplus::Ok) {
    return false;
  }
  Gdiplus::Rect whole(0, 0, width, height);
  Gdiplus::BitmapData pixels{};
  if (bitmap.LockBits(&whole, Gdiplus::ImageLockModeWrite, PixelFormat32bppPARGB, &pixels) !=
      Gdiplus::Ok) {
    return false;
  }
  for (int row = 0; row < height; ++row) {
    auto* const line = reinterpret_cast<std::uint8_t*>(static_cast<std::uint8_t*>(pixels.Scan0) +
                                                      static_cast<std::ptrdiff_t>(row) * pixels.Stride);
    for (int column = 0; column < width; ++column) {
      const std::uint32_t word =
          ramp_pixels[static_cast<std::size_t>(row) * static_cast<std::size_t>(width) +
                      static_cast<std::size_t>(column)];
      // Premultiplied, because the bitmap is drawn with GDI+'s own blending.
      const double alpha = static_cast<double>((word >> 24) & 0xFFu) / 255.0;
      std::uint8_t* const pixel = line + static_cast<std::ptrdiff_t>(column) * 4;
      pixel[0] = static_cast<std::uint8_t>(std::lround(((word >> 0) & 0xFFu) * alpha));
      pixel[1] = static_cast<std::uint8_t>(std::lround(((word >> 8) & 0xFFu) * alpha));
      pixel[2] = static_cast<std::uint8_t>(std::lround(((word >> 16) & 0xFFu) * alpha));
      pixel[3] = static_cast<std::uint8_t>((word >> 24) & 0xFFu);
    }
  }
  bitmap.UnlockBits(&pixels);

  Gdiplus::TextureBrush brush(&bitmap, Gdiplus::WrapModeClamp);
  if (brush.GetLastStatus() != Gdiplus::Ok) {
    return false;
  }
  // GDI+ maps a brush's own pattern space onto the world with this matrix, so it is the inverse of
  // the one a bitmap pixel's position implies: object -> bitmap is what the sampling above did, and
  // the brush needs bitmap -> object.
  const Gdiplus::Matrix placement(1.0f / scale, 0.0f, 0.0f, 1.0f / scale, bounds.x, bounds.y);
  if (brush.SetTransform(&placement) != Gdiplus::Ok) {
    return false;
  }
  return graphics.FillPath(&brush, &path) == Gdiplus::Ok;
}

// The colour a radial ramp pads with outside its circle -- the last stop -- or 0 when the ramp is
// not a radial one that pads. GDI+ paints a path gradient only inside its own path, so the caller
// lays this colour under the ramp.
std::uint32_t pad_colour(const DisplayList& list, int gradient) {
  if (gradient < 0 || static_cast<std::size_t>(gradient) >= list.gradients.size()) {
    return 0;
  }
  const GradientItem& item = list.gradients[static_cast<std::size_t>(gradient)];
  if (item.kind != GradientItem::Kind::Radial || item.stops.size() < std::size_t{2}) {
    return 0;
  }
  // `extend`: 0 none, 1 pad, 2 repeat, 3 reflect. Only pad carries a colour outward; a repeat or a
  // reflect is not something a single fill underneath can stand in for, and those are left to the
  // ramp's own edges.
  if (item.extend == 2 || item.extend == 3) {
    return 0;
  }
  return item.stops.back().bgra;
}

// One paint as a GDI+ brush: the ramp the item points at, or its solid colour. The gradient's
// points arrive in page DIP; `space` re-expresses them in whatever space the caller draws in --
// the object's own for a path, whose geometry is still local, and the page for text, whose
// characters are already placed in DIP.
std::unique_ptr<Gdiplus::Brush> make_paint_brush(const DisplayList& list, int gradient,
                                                 std::uint32_t word, const float (&space)[6]) {
  if (gradient < 0 || static_cast<std::size_t>(gradient) >= list.gradients.size()) {
    return std::make_unique<Gdiplus::SolidBrush>(color_from_word(word));
  }
  const GradientItem& item = list.gradients[static_cast<std::size_t>(gradient)];
  if (item.stops.size() < std::size_t{2}) {
    return std::make_unique<Gdiplus::SolidBrush>(color_from_word(word));
  }
  auto place = [&space](float x, float y) {
    return Gdiplus::PointF(space[0] * x + space[2] * y + space[4], space[1] * x + space[3] * y + space[5]);
  };
  std::vector<Gdiplus::Color> colors;
  std::vector<Gdiplus::REAL> positions;
  colors.reserve(item.stops.size());
  positions.reserve(item.stops.size());
  for (const GradientStopItem& stop : item.stops) {
    colors.push_back(color_from_word(stop.bgra));
    positions.push_back(std::clamp(stop.position, 0.0f, 1.0f));
  }
  if (item.kind == GradientItem::Kind::Axial) {
    const Gdiplus::PointF start = place(item.x0, item.y0);
    const Gdiplus::PointF end = place(item.x1, item.y1);
    auto brush = std::make_unique<Gdiplus::LinearGradientBrush>(
        start, end, colors.front(), colors.back());
    if (brush->GetLastStatus() != Gdiplus::Ok ||
        brush->SetInterpolationColors(colors.data(), positions.data(),
                                      static_cast<INT>(colors.size())) != Gdiplus::Ok) {
      return std::make_unique<Gdiplus::SolidBrush>(color_from_word(word));
    }
    return brush;
  }
  const Gdiplus::PointF centre = place(item.x1, item.y1);
  const Gdiplus::REAL radius = item.r1 > 0.0f ? item.r1 : 1.0f;
  Gdiplus::GraphicsPath ellipse;
  ellipse.AddEllipse(centre.X - radius, centre.Y - radius, radius * 2.0f, radius * 2.0f);
  // A path gradient runs from its *boundary* inwards, so the ramp's own order is reversed: the last
  // stop is the one at the edge of the circle and the first is the one at the centre. GDI+ also
  // leaves everything outside its own path unpainted, which for a shape larger than the ramp is the
  // box's corners -- "pad" is what both rasterisers' extend modes mean, so the caller paints the pad
  // colour under the ramp (see draw_path).
  std::vector<Gdiplus::Color> inward(colors.rbegin(), colors.rend());
  std::vector<Gdiplus::REAL> inward_positions(positions.rbegin(), positions.rend());
  for (std::size_t index = 0; index < inward_positions.size(); ++index) {
    inward_positions[index] = 1.0f - inward_positions[index];
  }
  auto brush = std::make_unique<Gdiplus::PathGradientBrush>(&ellipse);
  if (brush->GetLastStatus() != Gdiplus::Ok ||
      brush->SetInterpolationColors(inward.data(), inward_positions.data(),
                                    static_cast<INT>(inward.size())) != Gdiplus::Ok) {
    return std::make_unique<Gdiplus::SolidBrush>(color_from_word(word));
  }
  // The ramp's own starting point is the brush's centre, which a document that moves it off the
  // end circle's centre uses for an eccentric ramp, and `r0` is how much of the circle the first
  // stop fills -- GDI+'s focus scales.
  static_cast<void>(brush->SetCenterPoint(place(item.x0, item.y0)));
  if (item.r0 > 0.0f && item.r1 > 0.0f) {
    const Gdiplus::REAL focus = std::clamp(item.r0 / item.r1, 0.0f, 1.0f);
    static_cast<void>(brush->SetFocusScales(focus, focus));
  }
  return brush;
}

void draw_path(Gdiplus::Graphics& graphics, const DisplayList& list, const PathItem& item) {
  if (item.segs.empty() || !all_finite(item.segs) || !all_finite(item.transform) ||
      (!item.fill && !item.stroke)) {
    return;
  }

  // A pen of no width is a hairline in GDI+: one pixel whatever the page's scale, and any dash
  // length would be a division by zero. A stroke with no usable width still leaves the fill.
  const bool stroke =
      item.stroke && std::isfinite(item.stroke_width_dip) && item.stroke_width_dip > 0.0f;

  Gdiplus::GraphicsPath path;
  if (!build_path(item.segs, item.even_odd, &path)) {
    return;
  }

  // The item's matrix is the SVG (a b c d e f), which is GDI+'s (m11 m12 m21 m22 dx dy): points
  // stay in the object's own space and the matrix carries them, the stroke width and the dashes
  // into the page DIP the caller's transform expects. Prepending it puts the item inside the
  // caller's page placement rather than replacing it.
  Gdiplus::Matrix previous;
  if (graphics.GetTransform(&previous) != Gdiplus::Ok) {
    return;
  }
  const Gdiplus::Matrix transform(item.transform[0], item.transform[1], item.transform[2],
                                  item.transform[3], item.transform[4], item.transform[5]);
  if (graphics.MultiplyTransform(&transform, Gdiplus::MatrixOrderPrepend) != Gdiplus::Ok) {
    return;
  }

  // The item's matrix maps its own space onto the page, so a page-DIP gradient is carried back
  // into that space before it is handed to GDI+, whose brush is drawn under the same matrix as
  // the geometry it fills.
  float inverse[6] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
  if (!invert(item.transform, inverse)) {
    inverse[0] = 1.0f;
    inverse[1] = 0.0f;
    inverse[2] = 0.0f;
    inverse[3] = 1.0f;
    inverse[4] = 0.0f;
    inverse[5] = 0.0f;
  }

  if (item.fill) {
    // A focal ramp is drawn from a bitmap this renderer fills itself, because GDI+'s path gradient
    // parameterises it differently from every other reader; the concentric case is the brush's.
    if (!fill_with_focal_ramp(graphics, list, item.fill_gradient, path, inverse)) {
      // A radial ramp pads past its own circle, and GDI+ paints nothing outside a path gradient's
      // path: the shape is filled with the ramp's last stop first, and the ramp laid over it. That
      // is what "pad" means -- the last colour carries on -- and it is why a box larger than the
      // ramp shows the ramp inside its circle and the last colour everywhere else.
      if (const std::uint32_t pad = pad_colour(list, item.fill_gradient)) {
        Gdiplus::SolidBrush under(color_from_word(pad));
        static_cast<void>(graphics.FillPath(&under, &path));
      }
      const std::unique_ptr<Gdiplus::Brush> brush =
          make_paint_brush(list, item.fill_gradient, *item.fill, inverse);
      if (brush->GetLastStatus() == Gdiplus::Ok) {
        static_cast<void>(graphics.FillPath(brush.get(), &path));
      }
    }
  }
  if (stroke) {
    const std::unique_ptr<Gdiplus::Brush> brush =
        make_paint_brush(list, item.stroke_gradient, *item.stroke, inverse);
    if (brush->GetLastStatus() == Gdiplus::Ok) {
      Gdiplus::Pen pen(brush.get(), item.stroke_width_dip);
      if (pen.GetLastStatus() == Gdiplus::Ok &&
          apply_stroke_style(pen, item.cap, item.join, item.miter_limit, item.dash,
                             item.dash_offset_dip, item.stroke_width_dip)) {
        static_cast<void>(graphics.DrawPath(&pen, &path));
      }
    }
  }

  // The item's matrix belongs to this item alone: the next one composes its own onto the page.
  static_cast<void>(graphics.SetTransform(&previous));
}

// One picture, stretched over its boundary and turned by the object CTM, the way the Direct2D
// renderer draws the same item: the whole decoded picture is mapped onto the destination
// rectangle, so one smaller than its box is scaled up rather than tiled, and nothing of it is
// cropped.
void draw_image(Gdiplus::Graphics& graphics, GdiPlusImages& images, const DisplayList& list,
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
  // A boundary with no area paints nothing, and so does a picture the cache could not decode: the
  // page keeps the rest of its content either way.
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
  Gdiplus::Image* const image = images.get(request.resource_id, request.bytes,
                                           request.white_is_transparent, mask_id, mask_bytes);
  if (image == nullptr) {
    return;
  }

  // A Boundary is a corner and two lengths, and a damaged document can write a negative one;
  // folding the two corners into left/top/right/bottom keeps the rectangle drawable without moving
  // it. The picture's own mirroring comes from its CTM, never from the sign of the boundary.
  const float other_x = item.dest_x + item.dest_w;
  const float other_y = item.dest_y + item.dest_h;
  const float left = item.dest_w < 0.0f ? other_x : item.dest_x;
  const float top = item.dest_h < 0.0f ? other_y : item.dest_y;
  const float right = item.dest_w < 0.0f ? item.dest_x : other_x;
  const float bottom = item.dest_h < 0.0f ? item.dest_y : other_y;
  if (!(right > left) || !(bottom > top)) {
    return;
  }

  // The item's matrix goes inside the caller's page placement rather than replacing it, exactly as
  // it does for a path: the rectangle stays in the list's own DIP space and the matrix carries it
  // onto the page.
  Gdiplus::Matrix previous;
  if (graphics.GetTransform(&previous) != Gdiplus::Ok) {
    return;
  }
  const Gdiplus::Matrix transform(item.transform[0], item.transform[1], item.transform[2],
                                  item.transform[3], item.transform[4], item.transform[5]);
  if (graphics.MultiplyTransform(&transform, Gdiplus::MatrixOrderPrepend) != Gdiplus::Ok) {
    static_cast<void>(graphics.SetTransform(&previous));
    return;
  }

  // A picture GDI+ refuses costs this item alone: the items after it still draw. `Alpha` is laid
  // over the whole picture with one colour matrix, which leaves the pixels and their own alpha
  // alone and only scales how much of them reaches the page.
  const Gdiplus::RectF destination(left, top, right - left, bottom - top);
  if (item.opacity < 1.0f) {
    Gdiplus::ImageAttributes attributes;
    Gdiplus::ColorMatrix matrix = {};
    matrix.m[0][0] = 1.0f;
    matrix.m[1][1] = 1.0f;
    matrix.m[2][2] = 1.0f;
    matrix.m[3][3] = std::clamp(item.opacity, 0.0f, 1.0f);
    matrix.m[4][4] = 1.0f;
    if (attributes.SetColorMatrix(&matrix, Gdiplus::ColorMatrixFlagsDefault,
                                  Gdiplus::ColorAdjustTypeBitmap) == Gdiplus::Ok) {
      static_cast<void>(graphics.DrawImage(
          image, destination, 0.0f, 0.0f, static_cast<Gdiplus::REAL>(image->GetWidth()),
          static_cast<Gdiplus::REAL>(image->GetHeight()), Gdiplus::UnitPixel, &attributes));
    }
  } else {
    static_cast<void>(graphics.DrawImage(image, destination));
  }

  // The item's matrix belongs to this item alone: the next one composes its own onto the page.
  static_cast<void>(graphics.SetTransform(&previous));
}

// The glyph outlines of one text area, appended to `path`: 8.4 lets an `Area` be a text object, and
// the region it makes is the ink of its letters. GDI+ gives a path's outlines only by family and
// text, so the letters are laid out the way `DrawString` lays them and then turned by the run's own
// matrix -- the same outline the hollow-text path draws.
void append_text_outline(Gdiplus::GraphicsPath& path, GdiPlusFonts& fonts,
                         const GlyphRunItem& run) {
  if (run.utf8.empty() || !(run.size_dip > 0.0f)) {
    return;
  }
  const RunText text = decode_run_text(run.utf8);
  if (text.starts.size() < 2) {
    return;
  }
  bool fell_back = false;
  Gdiplus::Font* const font = fonts.face_for(run, run.utf8, &fell_back);
  const Gdiplus::FontFamily* const family = fonts.family_of(font);
  const float ascent = fonts.ascent_dip(font);
  if (font == nullptr || family == nullptr || !(ascent > 0.0f)) {
    return;
  }
  Gdiplus::GraphicsPath outline;
  const Gdiplus::PointF at(run.origin_x, run.origin_y - ascent);
  if (outline.AddString(text.text.c_str(), static_cast<INT>(text.text.size()), family,
                        font->GetStyle(), font->GetSize(), at,
                        Gdiplus::StringFormat::GenericTypographic()) != Gdiplus::Ok) {
    return;
  }
  // `HScale` and the residual of the object's CTM turn the outline with the run, exactly as they
  // turn the painted text.
  float hscale = std::isfinite(run.hscale) && run.hscale > 0.0f ? run.hscale : 1.0f;
  if (hscale > 8.0f) {
    hscale = 8.0f;
  }
  const float a = run.transform[0] * hscale;
  const float b = run.transform[1];
  const float c = run.transform[2] * hscale;
  const float d = run.transform[3];
  const Gdiplus::Matrix about(a, b, c, d,
                              run.origin_x - (a * run.origin_x + c * run.origin_y),
                              run.origin_y - (b * run.origin_x + d * run.origin_y));
  if (outline.Transform(&about) != Gdiplus::Ok) {
    return;
  }
  path.AddPath(&outline, false);
}

// Pushes one clip region, recording the state it was saved in so a later pop -- or the end of the
// list -- can restore it. A clip's segments are page DIP like every other figure here, so they are
// clipped under the caller's transform.
void push_clip(Gdiplus::Graphics& graphics, const ClipItem& item, GdiPlusFonts& fonts,
               std::vector<Gdiplus::GraphicsState>& clips) {
  const Gdiplus::GraphicsState state = graphics.Save();

  // A clip is the boundary its content must stay inside, so a clip whose geometry cannot be built
  // -- empty, or carrying a coordinate no rasteriser should see -- becomes an empty region that
  // paints nothing. Leaving the content unclipped would show it outside the boundary, which is the
  // one answer a clip must never give.
  Gdiplus::GraphicsPath path;
  path.SetFillMode(item.even_odd ? Gdiplus::FillModeAlternate : Gdiplus::FillModeWinding);
  // The layout pushes one item per `Clip`, every area of it in that item, so this item's paths are
  // the region the object is cut to; a text area's letters join them.
  for (const GlyphRunItem& run : item.texts) {
    append_text_outline(path, fonts, run);
  }
  bool usable = !item.segs.empty() && all_finite(item.segs);
  if (usable) {
    Gdiplus::GraphicsPath paths;
    usable = build_path(item.segs, item.even_odd, &paths) && paths.GetPointCount() > 0;
    if (usable) {
      path.AddPath(&paths, false);
    }
  }
  usable = path.GetPointCount() > 0;
  const Gdiplus::RectF empty_region(0.0f, 0.0f, 0.0f, 0.0f);
  // A clip that could not be pushed masks everything as well, for the same reason: the content it
  // was meant to bound must not appear unclipped.
  if (!usable || graphics.SetClip(&path, Gdiplus::CombineModeIntersect) != Gdiplus::Ok) {
    static_cast<void>(graphics.SetClip(empty_region, Gdiplus::CombineModeIntersect));
  }
  clips.push_back(state);
}

// One character's advance as the font measures it. The typographic format measures a character's own
// advance without the padding the layout formats add around it, but it trims a trailing space -- which
// a column of text is full of -- so a character that measures nothing is measured again with a letter
// after it, and the difference between the two is that character's advance.
float measured_advance(Gdiplus::Graphics& graphics, Gdiplus::Font* font,
                       const Gdiplus::StringFormat* format, const wchar_t* glyph, INT length) {
  Gdiplus::RectF box;
  if (graphics.MeasureString(glyph, length, font, Gdiplus::PointF(0.0f, 0.0f), format, &box) !=
      Gdiplus::Ok) {
    return 0.0f;
  }
  if (box.Width > 0.0f) {
    return box.Width;
  }
  Gdiplus::RectF letter;
  if (graphics.MeasureString(L"H", 1, font, Gdiplus::PointF(0.0f, 0.0f), format, &letter) !=
      Gdiplus::Ok) {
    return 0.0f;
  }
  std::wstring pair(glyph, glyph + length);
  pair.push_back(L'H');
  Gdiplus::RectF pair_box;
  if (graphics.MeasureString(pair.c_str(), static_cast<INT>(pair.size()), font,
                             Gdiplus::PointF(0.0f, 0.0f), format, &pair_box) != Gdiplus::Ok) {
    return 0.0f;
  }
  const float width = pair_box.Width - letter.Width;
  return width > 0.0f ? width : 0.0f;
}

// One text run, drawn a character at a time from the display list's own advances and vertical offsets.
//
// origin_x/origin_y and size_dip already carry the object CTM's translation and scale, so only the
// residual linear part -- a rotation or a shear, the identity in the common case -- is applied here,
// about the run origin, before the page transform: A = T(-origin) . L . T(origin), the matrix the
// Direct2D renderer composes for the same input.
//
// GDI+ draws a string from the top of the box it lays it out in, not from its baseline, and that box
// is inset by a sixth of the em on each side -- the padding MeasureString reports and DrawString
// honours. Both come off the face rather than being assumed, so a run sits on the display list's
// baseline and starts at its origin whatever font answered for it, and neither error accumulates along
// the run.
void draw_text(Gdiplus::Graphics& graphics, GdiPlusFonts& fonts, const DisplayList& list,
               const GlyphRunItem& item) {
  if (item.utf8.empty() || !std::isfinite(item.origin_x) || !std::isfinite(item.origin_y) ||
      !std::isfinite(item.size_dip) || !(item.size_dip > 0.0f) || !all_finite(item.transform)) {
    return;
  }

  const RunText text = decode_run_text(item.utf8);
  if (text.starts.size() < 2) {
    return;
  }
  // The document may hand the glyphs over itself (`CGTransform`, 11.4). They address the face's own
  // table, which is what no `cmap` is needed for -- so the run's outlines and weight are the ones it
  // shipped even when the subset lost the table. Glyph indices mean nothing to another face, so this
  // needs the file the run names; the face resolution below says whether it got it.
  const std::size_t characters = text.starts.size() - 1;
  // 11.4.3-11.4.5: the glyphs a document names need not be as many as its characters -- a ligature
  // is two characters and one glyph -- and `glyph_at` says which character each glyph draws. A
  // list of one index per character says nothing and is read in order.
  const bool by_index = item.glyph_at.empty() ? item.glyph_ids.size() == characters
                                              : item.glyph_at.size() == item.glyph_ids.size();

  // Resolving the face decides which font can draw the characters, so a run whose requested font is
  // missing or incomplete still paints instead of vanishing.
  bool fell_back = false;
  bool exact_file = false;
  Gdiplus::Font* const font =
      fonts.face_for(item, item.utf8, &fell_back, by_index, &exact_file);
  if (font == nullptr) {
    return;
  }

  // The baseline and the inset come off the face rather than being assumed, so a run sits on the
  // display list's baseline whatever font answered for it. A face the store cannot place is one it did
  // not make, which no run can be drawn with.
  const float ascent = fonts.ascent_dip(font);
  const float em = font->GetSize();
  // A glyph outline is asked for by family and style, which is what the face was made from -- kept
  // by the store beside the font, so an embedded file's outlines are its own design. A face the
  // store does not know has no family to ask, and the pen is skipped rather than guessed at.
  const Gdiplus::FontFamily* const family = fonts.family_of(font);
  if (!(ascent > 0.0f)) {
    return;
  }
  // A glyph laid out by GDI+ is inset by a sixth of the em -- the same padding MeasureString inflates
  // its box by on each side -- so a character drawn at its own pen position has to be moved back by
  // that much to land where the run put it.
  const float inset = em / 6.0f;

  // The run's characters are placed in page DIP, so a ramp is used exactly where the display
  // list wrote it: the run's own matrix turns it with the run.
  const float page_space[6] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
  const std::unique_ptr<Gdiplus::Brush> brush =
      make_paint_brush(list, item.gradient, item.color_bgra, page_space);
  if (brush->GetLastStatus() != Gdiplus::Ok) {
    return;
  }
  // A hollow run is stroked instead of filled: the letters are their outline, and the pen is a
  // paint of its own -- the same brush machinery a path's stroke uses.
  const bool stroke = item.stroke_text && item.stroke_width_dip > 0.0f;
  std::unique_ptr<Gdiplus::Brush> stroke_brush;
  std::unique_ptr<Gdiplus::Pen> outline_pen;
  if (stroke) {
    stroke_brush = make_paint_brush(list, item.stroke_gradient, item.stroke_bgra, page_space);
    if (stroke_brush->GetLastStatus() != Gdiplus::Ok) {
      return;
    }
    outline_pen = std::make_unique<Gdiplus::Pen>(stroke_brush.get(), item.stroke_width_dip);
    // 表 34's pen: the run carries the dash pattern, caps, joins and miter limit in its own page
    // DIP, the same pen a path strokes with.
    if (outline_pen->GetLastStatus() != Gdiplus::Ok ||
        !apply_stroke_style(*outline_pen, item.cap, item.join, item.miter_limit, item.dash,
                            item.dash_offset_dip, item.stroke_width_dip)) {
      return;
    }
  }
  // NoClip: the run is placed by its own characters, not clipped to a layout rectangle nobody asked
  // for. MeasureTrailingSpaces: a space is part of the text's width, and a run of them must not
  // collapse.
  Gdiplus::StringFormat format(Gdiplus::StringFormatFlagsNoClip |
                               Gdiplus::StringFormatFlagsMeasureTrailingSpaces);
  const Gdiplus::StringFormat* const typographic = Gdiplus::StringFormat::GenericTypographic();

  // The run's own matrix goes inside the page placement rather than replacing it, as it does for a
  // path: the characters stay in the display list's DIP space and the caller's transform maps that to
  // pixels.
  Gdiplus::Matrix previous;
  if (graphics.GetTransform(&previous) != Gdiplus::Ok) {
    return;
  }
  float hscale = std::isfinite(item.hscale) && item.hscale > 0.0f ? item.hscale : 1.0f;
  if (hscale > 8.0f) {
    hscale = 8.0f;
  }
  // `HScale` squeezes the glyphs and nothing else: the scale goes inside the run's own matrix,
  // and each character is placed at the position divided back out of it, so the pen still walks
  // the advances the document wrote.
  const float a = item.transform[0] * hscale;
  const float b = item.transform[1];
  const float c = item.transform[2] * hscale;
  const float d = item.transform[3];
  // A character lying on its side is placed by its box, one em up from its baseline: the row it
  // sits in is one em tall, and that is what puts the body inside the row instead of hanging it
  // below. The same shift moves the rotation centre and the glyph, so the pair stays the geometry
  // the Direct2D renderer draws.
  const float sideways_shift = item.sideways ? em : 0.0f;
  const float centre_y = item.origin_y - sideways_shift;
  const Gdiplus::Matrix about(a, b, c, d, item.origin_x - (a * item.origin_x + c * centre_y),
                              centre_y - (b * item.origin_x + d * centre_y));
  if (graphics.MultiplyTransform(&about, Gdiplus::MatrixOrderPrepend) != Gdiplus::Ok) {
    static_cast<void>(graphics.SetTransform(&previous));
    return;
  }

  // `CharDirection` on a run the layout could not split into one run per character: where each
  // character starts is what the face measures, so the run carries the turn and every character is
  // turned here about its own drawn point -- the same quarter turn the layout's own runs carry.
  const bool turn = item.turn != 0;
  const bool turns_sideways = item.turn == 90 || item.turn == 270;
  const double turn_radians =
      static_cast<double>(item.turn) * 3.14159265358979323846 / 180.0;
  const float turn_cos = static_cast<float>(std::cos(turn_radians));
  const float turn_sin = static_cast<float>(std::sin(turn_radians));

  // The glyphs the document named, drawn from its own file. GDI+ places a driver string by the
  // glyph positions handed to it, so the pen walks the advances the document wrote (or the ones the
  // face measures where it wrote none) and each glyph lands where its own character would have.
  // Nothing here is inset: a driver string is placed by its glyph origins, not by the padded box
  // DrawString lays a string out in.
  // A stroked run is laid out from its characters rather than its glyph indices: a path is asked
  // for by family and text, and the document's glyph indices mean nothing to that call. Hollow text
  // written with `CGTransform` is rare, and drawing it from the characters is what keeps it visible.
  if (by_index && exact_file && !stroke && item.turn == 0) {
    const std::size_t glyphs = item.glyph_ids.size();
    const bool per_glyph = item.glyph_at.size() == glyphs;
    const auto character_of = [&](std::size_t glyph) {
      // Clamped so a damaged list cannot index past the run's own characters.
      const std::size_t at = per_glyph ? item.glyph_at[glyph] : glyph;
      return at < characters ? at : characters - 1;
    };
    std::vector<Gdiplus::PointF> positions(glyphs);
    float pen = 0.0f;
    for (std::size_t glyph = 0; glyph < glyphs; ++glyph) {
      const std::size_t at = character_of(glyph);
      const float offset_y = at < item.offsets_y_dip.size() &&
                                     std::isfinite(item.offsets_y_dip[at])
                                 ? item.offsets_y_dip[at]
                                 : 0.0f;
      positions[glyph] = Gdiplus::PointF(item.origin_x + pen / hscale,
                                         item.origin_y + offset_y - sideways_shift);
      const bool starts = !per_glyph || glyph == 0 || at != character_of(glyph - 1);
      if (!starts) {
        // A glyph that continues the character before it takes no advance of its own.
        continue;
      }
      // A written advance -- 0 included -- is the offset the document wrote; only an entry it
      // never wrote is measured from the face. A glyph that draws several characters carries all
      // of their advances, and one that draws part of a character measures the character.
      std::size_t end = at + 1;
      for (std::size_t later = glyph + 1; later < glyphs; ++later) {
        if (character_of(later) != at) {
          end = character_of(later);
          break;
        }
        end = at + 1;
      }
      if (!per_glyph) {
        end = at + 1;
      }
      float written = 0.0f;
      bool measured = false;
      for (std::size_t character = at; character < end; ++character) {
        const float value =
            character < item.advances_dip.size() ? item.advances_dip[character] : 0.0f;
        if (character < item.advances_dip.size() && std::isfinite(value)) {
          written += value;
          measured = true;
        }
      }
      pen += measured ? written
                      : measured_advance(graphics, font, typographic,
                                         text.text.c_str() + text.starts[at],
                                         static_cast<INT>(text.starts[at + 1] - text.starts[at]));
    }
    // Flags leave `CmapLookup` off, which is what tells GDI+ that the array holds glyph indices;
    // DriverStringOptionsRealizedAdvance would read the positions as advances instead of origins.
    static_cast<void>(graphics.DrawDriverString(
        item.glyph_ids.data(), static_cast<INT>(glyphs), font, brush.get(), positions.data(), 0,
        nullptr));
    static_cast<void>(graphics.SetTransform(&previous));
    return;
  }

  // Where the next character starts, in DIP from the run origin.
  float pen_x = 0.0f;
  for (std::size_t index = 0; index + 1 < text.starts.size(); ++index) {
    const wchar_t* const glyph = text.text.c_str() + text.starts[index];
    const INT glyph_length = static_cast<INT>(text.starts[index + 1] - text.starts[index]);
    const float offset_y = index < item.offsets_y_dip.size() &&
                                   std::isfinite(item.offsets_y_dip[index])
                               ? item.offsets_y_dip[index]
                               : 0.0f;
    // A GDI+ call that refuses one character costs that character alone: the pen still moves by its
    // advance, so the rest of the run lands where it belongs.
    // A glyph the run turns is placed one em up, exactly as a character the layout did split is:
    // the turn moves it about that point, so the box fills the row instead of hanging below.
    const float turn_shift = turns_sideways ? em : 0.0f;
    const float placed_x = item.origin_x + (pen_x - inset) / hscale;
    const Gdiplus::PointF at(placed_x, item.origin_y + offset_y - ascent - sideways_shift -
                                          turn_shift);
    Gdiplus::GraphicsState turn_state = 0;
    if (turn) {
      turn_state = graphics.Save();
      const float pivot_x = item.origin_x + pen_x / hscale;
      const float pivot_y = item.origin_y + offset_y - turn_shift;
      const Gdiplus::Matrix turned(turn_cos, turn_sin, -turn_sin, turn_cos,
                                   pivot_x - (turn_cos * pivot_x - turn_sin * pivot_y),
                                   pivot_y - (turn_sin * pivot_x + turn_cos * pivot_y));
      static_cast<void>(graphics.MultiplyTransform(&turned, Gdiplus::MatrixOrderPrepend));
    }
    if (item.fill_text) {
      static_cast<void>(graphics.DrawString(glyph, glyph_length, font, at, &format, brush.get()));
    }
    if (stroke) {
      // The outline of the same character, so the pen follows the glyph the fill would have drawn.
      // A path is laid out from the string's own origin, without the sixth-of-an-em padding
      // `DrawString` adds to the box it lays a string out in, so the pen position is the run's
      // own -- the fill's minus that padding.
      Gdiplus::GraphicsPath outline;
      const Gdiplus::PointF outline_at(item.origin_x + pen_x / hscale, at.Y);
      if (family != nullptr &&
          outline.AddString(glyph, glyph_length, family, font->GetStyle(), em, outline_at,
                            typographic) == Gdiplus::Ok) {
        static_cast<void>(graphics.DrawPath(outline_pen.get(), &outline));
      }
    }

    if (turn) {
      static_cast<void>(graphics.Restore(turn_state));
    }

    // A written advance places the next character -- 0 included, which stacks the next character on
    // this one; only an entry the document never wrote is measured from the face. A damaged document
    // can write a value no rasteriser should see, which is read as "ask the font" the same way.
    const float written = index < item.advances_dip.size() ? item.advances_dip[index] : 0.0f;
    const bool use_written = index < item.advances_dip.size() && std::isfinite(written);
    pen_x += use_written ? written
                         : measured_advance(graphics, font, typographic, glyph, glyph_length);
  }

  // The run's matrix belongs to this run alone: the next item composes its own onto the page.
  static_cast<void>(graphics.SetTransform(&previous));
}

using Items = std::span<const decltype(DisplayList::items)::value_type>;

void draw_items(Gdiplus::Graphics& graphics, const DisplayList& list, Items items,
                GdiPlusImages& images, GdiPlusFonts& fonts);

// Draw the group onto transparent pixels in device coordinates, then apply its alpha once.
// The parent clip is applied to the finished layer; clips inside the group stay on the layer.
void draw_group(Gdiplus::Graphics& parent, const DisplayList& list, Items items, float opacity,
                GdiPlusImages& images, GdiPlusFonts& fonts) {
  if (items.empty()) return;
  Gdiplus::Matrix transform;
  parent.GetTransform(&transform);
  const auto state = parent.Save();
  parent.ResetTransform();
  Gdiplus::Rect bounds;
  const auto status = parent.GetVisibleClipBounds(&bounds);
  parent.Restore(state);
  if (status != Gdiplus::Ok || bounds.Width <= 0 || bounds.Height <= 0) return;

  Gdiplus::Bitmap bitmap(bounds.Width, bounds.Height, PixelFormat32bppPARGB);
  if (bitmap.GetLastStatus() != Gdiplus::Ok) throw std::runtime_error("cannot allocate opacity layer");
  {
    Gdiplus::Graphics layer(&bitmap);
    layer.SetPageUnit(Gdiplus::UnitPixel);
    layer.SetSmoothingMode(parent.GetSmoothingMode());
    layer.SetInterpolationMode(parent.GetInterpolationMode());
    layer.SetPixelOffsetMode(parent.GetPixelOffsetMode());
    layer.SetTextRenderingHint(parent.GetTextRenderingHint());
    layer.Clear(Gdiplus::Color(0, 0, 0, 0));
    transform.Translate(-static_cast<float>(bounds.X), -static_cast<float>(bounds.Y),
                        Gdiplus::MatrixOrderAppend);
    layer.SetTransform(&transform);
    draw_items(layer, list, items, images, fonts);
  }
  Gdiplus::ColorMatrix alpha{};
  alpha.m[0][0] = alpha.m[1][1] = alpha.m[2][2] = alpha.m[4][4] = 1.0f;
  alpha.m[3][3] = opacity;
  Gdiplus::ImageAttributes attributes;
  attributes.SetColorMatrix(&alpha);
  const auto saved = parent.Save();
  parent.ResetTransform();
  parent.SetInterpolationMode(Gdiplus::InterpolationModeNearestNeighbor);
  parent.DrawImage(&bitmap, bounds, 0, 0, bounds.Width, bounds.Height, Gdiplus::UnitPixel, &attributes);
  parent.Restore(saved);
}

void draw_items(Gdiplus::Graphics& graphics, const DisplayList& list, Items items,
                GdiPlusImages& images, GdiPlusFonts& fonts) {
  // The open clips, innermost last. Popping is driven by this stack rather than by the item stream
  // alone, so a ClipPopItem with nothing to pop is ignored and a clip left open at the end of the
  // list is still closed before the caller draws anything else.
  std::vector<Gdiplus::GraphicsState> clips;
  for (std::size_t i = 0; i < items.size(); ++i) {
    const auto& item = items[i];
    if (const auto* path = std::get_if<PathItem>(&item)) {
      draw_path(graphics, list, *path);
    } else if (const auto* run = std::get_if<GlyphRunItem>(&item)) {
      draw_text(graphics, fonts, list, *run);
    } else if (const auto* image = std::get_if<ImageItem>(&item)) {
      draw_image(graphics, images, list, *image);
    } else if (const auto* clip = std::get_if<ClipItem>(&item)) {
      push_clip(graphics, *clip, fonts, clips);
    } else if (const auto* group = std::get_if<OpacityGroup>(&item)) {
      draw_group(graphics, list, items.subspan(i + 1, group->item_count), group->opacity, images, fonts);
      i += group->item_count;
    } else if (std::holds_alternative<ClipPopItem>(item)) {
      if (!clips.empty()) {
        static_cast<void>(graphics.Restore(clips.back()));
        clips.pop_back();
      }
    }
  }
  while (!clips.empty()) {
    static_cast<void>(graphics.Restore(clips.back()));
    clips.pop_back();
  }
}

}  // namespace

void draw_list(Gdiplus::Graphics& graphics, const ofd::DisplayList& list, float scale,
               GdiPlusImages& images, GdiPlusFonts& fonts) {
  // Paths, clips and pictures are laid out in DIP and the caller's transform already maps that to
  // pixels, so this half of the renderer has nothing of its own to scale.
  static_cast<void>(scale);

  // The page's own fonts go in before any of its text: a run that names an embedded font has to find
  // it ahead of whatever the system happens to have. GlyphRunItem::embedded_font indexes these
  // entries, and a run shares the family name its entry carries, so the name is all a lookup needs.
  // add_embedded() recognises a font it already holds by family name and file size, so repainting the
  // same page pays a comparison rather than a re-parse.
  for (std::size_t index = 0; index < list.embedded_fonts.size(); ++index) {
    const EmbeddedFont& font = list.embedded_fonts[index];
    fonts.add_embedded(font.family_name, font.bytes, index);
  }

  draw_items(graphics, list, list.items, images, fonts);
}

}  // namespace ofd::render
