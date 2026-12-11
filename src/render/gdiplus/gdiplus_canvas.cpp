#include "render/gdiplus/gdiplus_canvas.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "render/gdiplus/gdiplus_fonts.hpp"
#include "render/gdiplus/gdiplus_images.hpp"
#include "render/gradient_raster.hpp"
#include "render/render_error.hpp"

namespace ofd::render {
namespace {

// The colours the canvas is handed are 0xAARRGGBB: alpha in the top byte, then red, green and blue.
// GDI+'s colour takes the four components separately, and its brush has no opacity of its own, so
// the paint's own alpha is folded into the colour's here.
Gdiplus::Color color_from_word(std::uint32_t word, float opacity = 1.0f) noexcept {
  const float scale = std::isfinite(opacity) ? std::clamp(opacity, 0.0f, 1.0f) : 1.0f;
  const auto alpha = static_cast<BYTE>(std::lround(static_cast<float>(word >> 24) * scale));
  return Gdiplus::Color(alpha, static_cast<BYTE>(word >> 16), static_cast<BYTE>(word >> 8),
                        static_cast<BYTE>(word));
}

// The seam's six numbers and GDI+'s six numbers are the same transform: a point is
// (a*x + c*y + e, b*x + d*y + f) either way, and GDI+ spells those the same letters' order.
Gdiplus::Matrix to_gdi(const Matrix& matrix) noexcept {
  return Gdiplus::Matrix(matrix.a, matrix.b, matrix.c, matrix.d, matrix.e, matrix.f);
}

// The quality settings every surface this canvas draws on is given: one DIP is one pixel, so the
// page's matrix is what scales it, and a page reads back the same whatever the monitor or the file
// says. The text hint is grayscale antialiasing for the same reason: a glyph's coverage must not
// depend on the subpixel grid the page happens to be shown on, which is what a pixel test and an
// exported bitmap need.
void configure(Gdiplus::Graphics& graphics) noexcept {
  graphics.SetPageUnit(Gdiplus::UnitPixel);
  graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
  graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
  graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
  graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
}

// Builds the path as one GDI+ path, in page DIP. A figure starts where the path first puts a point
// and a figure the path leaves open stays open -- the fill rule closes it implicitly when filled,
// and a stroke correctly leaves it open. GDI+ has no "move to": a figure begins with the first point
// added to it, and CloseFigure is only asked of a figure that holds one, which GDI+ refuses.
bool build_path(const Path& path, Gdiplus::GraphicsPath* out) {
  out->SetFillMode(path.fill_rule() == FillRule::EvenOdd ? Gdiplus::FillModeAlternate
                                                        : Gdiplus::FillModeWinding);
  Gdiplus::PointF current;
  bool figure_open = false;
  bool figure_has_points = false;
  for (const Path::Segment& segment : path.segments()) {
    switch (segment.kind) {
      case Path::Segment::Kind::MoveTo:
        out->StartFigure();
        current = Gdiplus::PointF(segment.x[0], segment.x[1]);
        figure_open = true;
        figure_has_points = false;
        break;
      case Path::Segment::Kind::LineTo: {
        const Gdiplus::PointF end(segment.x[0], segment.x[1]);
        if (figure_open) {
          out->AddLine(current, end);
          figure_has_points = true;
        } else {
          out->StartFigure();
          figure_open = true;
          figure_has_points = false;
        }
        current = end;
        break;
      }
      case Path::Segment::Kind::CubicTo: {
        const Gdiplus::PointF control1(segment.x[0], segment.x[1]);
        const Gdiplus::PointF control2(segment.x[2], segment.x[3]);
        const Gdiplus::PointF end(segment.x[4], segment.x[5]);
        if (!figure_open) {
          out->StartFigure();
          figure_open = true;
          current = control1;
        }
        out->AddBezier(current, control1, control2, end);
        current = end;
        figure_has_points = true;
        break;
      }
      case Path::Segment::Kind::Close:
        if (figure_open && figure_has_points) {
          out->CloseFigure();
        }
        figure_open = false;
        figure_has_points = false;
        break;
    }
  }
  return out->GetLastStatus() == Gdiplus::Ok;
}

// One dash offset in the unit a rasteriser measures it in -- multiples of the stroke width --
// folded into a single pattern period, so a document that writes an offset longer than its pattern
// (or a negative one) still starts the dashes somewhere. `total` is the pattern's length in the
// same multiples; 0 leaves the offset at the start.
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

// The stroke's caps, joins and dash pattern. GDI+'s custom dash lengths are multiples of the pen
// width, not DIP, and the paint's `dash` is in the same page DIP as that width -- so the multiple is
// the ratio of the two. The cap and join keep their OFD spelling: Square and Bevel are not rounded
// off to Butt and Miter. The caller has already established that the width is finite and positive.
// False means the pen carries no stroke the paint asked for.
bool apply_stroke_style(Gdiplus::Pen& pen, const Paint& paint) {
  const Gdiplus::LineCap cap = paint.cap == CapStyle::Round   ? Gdiplus::LineCapRound
                              : paint.cap == CapStyle::Square ? Gdiplus::LineCapSquare
                                                             : Gdiplus::LineCapFlat;
  // GDI+ has no square dash cap; a square-ended dash is drawn flat, which differs only by the half
  // width a square end adds to a dash a document rarely asks for.
  const Gdiplus::DashCap dash_cap =
      paint.cap == CapStyle::Round ? Gdiplus::DashCapRound : Gdiplus::DashCapFlat;
  pen.SetLineCap(cap, cap, dash_cap);
  pen.SetLineJoin(paint.join == JoinStyle::Round   ? Gdiplus::LineJoinRound
                  : paint.join == JoinStyle::Bevel ? Gdiplus::LineJoinBevel
                                                   : Gdiplus::LineJoinMiter);
  // GDI+ refuses a miter limit below 1; OFD's default is 4.234 and its prose states 3.528.
  static_cast<void>(
      pen.SetMiterLimit(std::isfinite(paint.miter_limit) ? (std::max)(1.0f, paint.miter_limit)
                                                         : 4.234f));

  if (paint.dash.empty() || !dash_is_usable(paint.dash)) {
    return true;
  }
  std::vector<Gdiplus::REAL> dashes;
  dashes.reserve(paint.dash.size() * 2);
  for (const float length : paint.dash) {
    // A width small enough to be a denormal turns the ratio into an infinity, which is not a dash
    // length any rasteriser accepts: the paint keeps its fill and loses its stroke.
    const float multiple = length / paint.stroke_width;
    if (!std::isfinite(multiple)) {
      return false;
    }
    dashes.push_back(multiple);
  }
  // A dash array alternates dash and gap, so an odd list is a cycle of its whole length --
  // `4 2 1` is on 4, off 2, on 1, and then from the top again. Repeating the array inside itself
  // keeps that cycle whatever pairing is read into it.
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
      dash_offset_in_widths(paint.dash_offset, paint.stroke_width, total)));
  return true;
}

// The colour a radial ramp pads with outside its circle -- the last stop -- which GDI+ does not
// paint: a path gradient fills only inside its own path, and the circle is smaller than the shape
// whenever the document wrote a ramp that does not reach the object's corners. Only a ramp that pads
// carries a colour outward; a repeat or a reflect is not something a single fill underneath can
// stand in for, so those are left to the ramp's own edges.
// How a linear brush continues its ramp past its ends: GDI+'s own mode for each spread. The
// constructor starts the brush in WrapModeTile, so a ramp that pads has to say so or it repeats.
Gdiplus::WrapMode wrap_mode(Spread spread) noexcept {
  switch (spread) {
    case Spread::Repeat:
      return Gdiplus::WrapModeTile;
    case Spread::Reflect:
      return Gdiplus::WrapModeTileFlipX;
    case Spread::Pad:
      break;
  }
  return Gdiplus::WrapModeClamp;
}

bool pad_colour(const Shader& ramp, std::uint32_t& colour) noexcept {
  if (ramp.kind != Shader::Kind::Radial || ramp.spread != Spread::Pad || ramp.stops.size() < 2) {
    return false;
  }
  const std::uint32_t last = ramp.stops.back().bgra;
  if ((last >> 24) == 0) {
    // Nothing to lay down: a fully transparent pad is the page as it was.
    return false;
  }
  colour = last;
  return true;
}

}  // namespace

GdiPlusCanvas::GdiPlusCanvas(Gdiplus::Graphics& graphics, GdiPlusFontLibrary* fonts,
                             LayerPool* pool)
    : graphics_(&graphics), fonts_(fonts), pool_(pool != nullptr ? pool : &local_pool_) {
  if (graphics_ == nullptr) {
    throw RenderError("GdiPlusCanvas: no graphics to draw on");
  }
  configure(*graphics_);
  // The page's matrix starts at the identity rather than at whatever the surface was left holding:
  // the first set_matrix() replaces it, and a canvas drawn on without one lays the page out in
  // pixels.
  apply_transform();
}

GdiPlusCanvas::~GdiPlusCanvas() {
  // The groups are this canvas's own surfaces, and a page that left one open is blended and its
  // graphics state put back here. Drawing after the canvas is gone would draw into a surface nobody
  // will blend.
  while (!layers_.empty()) {
    close_layer();
  }
  // Then the saves the page never restored: a clip it pushed is on the graphics the caller lent,
  // which the next frame draws on, so leaving it would clip everything drawn after this page. A
  // state saved on a group's surface goes with the surface, which is this canvas's own.
  while (!saved_.empty()) {
    const State state = saved_.back();
    saved_.pop_back();
    if (state.surface == graphics_) {
      static_cast<void>(graphics_->Restore(state.graphics_state));
    }
  }
}

Gdiplus::Graphics* GdiPlusCanvas::current() noexcept {
  // A group an empty clip left unopened has no surface of its own, and the group around it does:
  // the innermost open layer is the answer, and only a page with none draws on the graphics it was
  // given. Falling straight to the page would put a nested group's ink outside its parent's clip
  // and its alpha, which is the one answer a clip must never give.
  for (auto layer = layers_.rbegin(); layer != layers_.rend(); ++layer) {
    if (layer->graphics != nullptr) {
      return layer->graphics;
    }
  }
  return graphics_;
}

Matrix GdiPlusCanvas::current_transform() const noexcept {
  // A group's surface holds its content at the page's own coordinates, moved up and left by the
  // corner the group's visible clip starts at: save_layer appended that shift to the matrix it
  // found, and a group inside it appended its own after that. So the transform the current surface
  // draws under is the page matrix plus the negated origins of every open group, outermost inward;
  // with no group open the sum is zero and the transform is the page's alone. Dropping the shift
  // would put every item drawn after a save or a concat back at the page origin's distance from
  // the group, which is not where the surface's (0, 0) is blended from.
  float origin_x = 0.0f;
  float origin_y = 0.0f;
  for (const Layer& layer : layers_) {
    if (layer.opened) {
      origin_x += static_cast<float>(layer.bounds.X);
      origin_y += static_cast<float>(layer.bounds.Y);
    }
  }
  Matrix transform = matrix_;
  transform.e -= origin_x;
  transform.f -= origin_y;
  return transform;
}

void GdiPlusCanvas::apply_transform() {
  // Set rather than composed: however many items a page drew after the last call, the surface's
  // transform is one value, and current_transform() is the page's place on it. The helper is what
  // keeps a group's shift from being added twice, here and in draw_glyphs.
  const Gdiplus::Matrix transform = to_gdi(current_transform());
  static_cast<void>(current()->SetTransform(&transform));
}

void GdiPlusCanvas::save() {
  saved_.push_back(State{matrix_, layers_.size(), current()->Save(), current()});
}

void GdiPlusCanvas::restore() {
  if (saved_.empty()) {
    // A restore with nothing saved: the state is the caller's, and a page that unbalanced its saves
    // must not take the frame's own with it.
    return;
  }
  const State state = saved_.back();
  saved_.pop_back();
  // The clip this save opened, and any group a page opened inside it, go with it.
  while (layers_.size() > state.layers) {
    close_layer();
  }
  // A save made inside a group whose surface has already gone back has no state left to put back:
  // the clip it carried went with the group.
  if (layers_.size() == state.layers) {
    static_cast<void>(current()->Restore(state.graphics_state));
  }
  matrix_ = state.matrix;
  apply_transform();
}

void GdiPlusCanvas::set_matrix(const Matrix& page_to_device) {
  // Replaced rather than composed: the page's transform is one value, so a frame cannot inherit the
  // last one's.
  matrix_ = page_to_device;
  apply_transform();
}

void GdiPlusCanvas::concat(const Matrix& local_to_current) {
  // `local_to_current` is applied first, so it is the right-hand factor: the point goes through it
  // and then through the page's own matrix.
  matrix_ = matrix_ * local_to_current;
  apply_transform();
}

void GdiPlusCanvas::clip_path(const Path& region) {
  Gdiplus::GraphicsPath mask;
  const bool built = build_path(region, &mask) && mask.GetPointCount() > 0;
  // A clip is the boundary its content must stay inside, so one whose region cannot be built
  // becomes an empty region that keeps everything out. Leaving the content unclipped would show it
  // outside the boundary, which is the one answer a clip must never give.
  if (built && current()->SetClip(&mask, Gdiplus::CombineModeIntersect) == Gdiplus::Ok) {
    return;
  }
  const Gdiplus::RectF empty_region(0.0f, 0.0f, 0.0f, 0.0f);
  static_cast<void>(current()->SetClip(empty_region, Gdiplus::CombineModeIntersect));
}

std::unique_ptr<Gdiplus::Brush> GdiPlusCanvas::axial_texture(const Shader& shader, float opacity,
                                                            float length, float cosine,
                                                            float sine) const {
  // GDI+'s linear brushes tile or mirror and cannot pad, and its two-point constructor leaves the
  // brush tiling even where a clamp is asked for. So a pad is a texture of the ramp, one row
  // sampled along the axis, wrapped with the one mode that holds its ends still.
  // Follow the projected axis length while keeping a useful minimum and a bounded texture.
  // Include both exact endpoints: a clamped texture must hold the real end colours even when
  // a stop changes before the first interior sample.
  const double estimate = static_cast<double>(length) * matrix_.length_scale();
  const int samples = static_cast<int>(std::clamp(std::ceil(estimate), 512.0, 4096.0));
  auto pixels = std::make_unique<Gdiplus::Bitmap>(samples, 1, PixelFormat32bppPARGB);
  if (pixels->GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  Gdiplus::Rect box(0, 0, samples, 1);
  Gdiplus::BitmapData data{};
  if (pixels->LockBits(&box, Gdiplus::ImageLockModeWrite, PixelFormat32bppPARGB, &data) !=
      Gdiplus::Ok) {
    return nullptr;
  }
  auto* const row = static_cast<std::uint8_t*>(data.Scan0);
  for (int column = 0; column < samples; ++column) {
    const float position = static_cast<float>(column) / static_cast<float>(samples - 1);
    const std::uint32_t laid_down = premultiplied(ramp_colour(shader, position), opacity);
    std::uint8_t* const pixel = row + static_cast<std::ptrdiff_t>(column) * 4;
    pixel[0] = static_cast<std::uint8_t>(laid_down & 0xFFu);
    pixel[1] = static_cast<std::uint8_t>((laid_down >> 8) & 0xFFu);
    pixel[2] = static_cast<std::uint8_t>((laid_down >> 16) & 0xFFu);
    pixel[3] = static_cast<std::uint8_t>((laid_down >> 24) & 0xFFu);
  }
  static_cast<void>(pixels->UnlockBits(&data));

  // The bitmap a texture brush samples is its caller's, and this one belongs to the canvas until
  // the next brush replaces it: every caller draws with its brush before asking for another.
  texture_pixels_ = std::move(pixels);
  auto brush = std::make_unique<Gdiplus::TextureBrush>(texture_pixels_.get(),
                                                       Gdiplus::WrapModeClamp);
  if (brush->GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  // Texture space is one column per sample along the axis and one unit across it; the same
  // placement the native strips use, so a ramp lands where its axis says.
  const float along = length / static_cast<float>(samples - 1);
  // The first and last pixel centres, not their edges, coincide with the axis endpoints.
  const Gdiplus::Matrix placement(cosine * along, sine * along, -sine, cosine,
                                  shader.x0 - 0.5f * cosine * along,
                                  shader.y0 - 0.5f * sine * along);
  if (brush->SetTransform(&placement) != Gdiplus::Ok) {
    return nullptr;
  }
  return brush;
}

std::unique_ptr<Gdiplus::Brush> GdiPlusCanvas::brush_for(const Paint& paint) const {
  const Shader& shader = paint.shader;
  const float opacity = std::isfinite(paint.opacity) ? std::clamp(paint.opacity, 0.0f, 1.0f) : 1.0f;
  // A flat colour is a Shader of kind Solid, and a gradient that cannot be made -- fewer than two
  // stops -- falls back to its colour, so the object still paints.
  if (shader.kind == Shader::Kind::Solid || shader.stops.size() < 2) {
    return std::make_unique<Gdiplus::SolidBrush>(color_from_word(shader.color, opacity));
  }
  std::vector<Gdiplus::Color> colors;
  std::vector<Gdiplus::REAL> positions;
  colors.reserve(shader.stops.size());
  positions.reserve(shader.stops.size());
  for (const GradientStop& stop : shader.stops) {
    colors.push_back(color_from_word(stop.bgra, opacity));
    positions.push_back(std::clamp(stop.position, 0.0f, 1.0f));
  }
  if (shader.kind == Shader::Kind::Axial) {
    // The ramp is built in its own space -- a strip one unit tall from the first axis point to the
    // second -- and placed by a matrix that turns the strip onto the axis. The two-point
    // constructor cannot do this: it leaves the brush in WrapModeTile, and a clamp on it paints the
    // first stop everywhere because its gradient area has no height.
    const float dx = shader.x1 - shader.x0;
    const float dy = shader.y1 - shader.y0;
    const float length = std::sqrt(dx * dx + dy * dy);
    if (!(length > 0.0f) || !std::isfinite(length)) {
      return std::make_unique<Gdiplus::SolidBrush>(color_from_word(shader.color, opacity));
    }
    const float cosine = dx / length;
    const float sine = dy / length;
    if (shader.spread == Spread::Pad) {
      // The one spread GDI+'s linear brushes cannot express: they tile or mirror, and a clamp on
      // one is refused outright. `axial_texture` samples the pad into a clamped texture instead.
      if (auto texture = axial_texture(shader, opacity, length, cosine, sine)) {
        return texture;
      }
      return std::make_unique<Gdiplus::SolidBrush>(color_from_word(shader.color, opacity));
    }
    const Gdiplus::RectF strip(0.0f, -4096.0f, length, 8192.0f);
    auto brush = std::make_unique<Gdiplus::LinearGradientBrush>(strip, colors.front(),
                                                               colors.back(), 0.0f);
    if (brush->GetLastStatus() != Gdiplus::Ok ||
        brush->SetWrapMode(wrap_mode(shader.spread)) != Gdiplus::Ok ||
        brush->SetInterpolationColors(colors.data(), positions.data(),
                                      static_cast<INT>(colors.size())) != Gdiplus::Ok) {
      return std::make_unique<Gdiplus::SolidBrush>(color_from_word(shader.color, opacity));
    }
    // Brush space -> page space: x' = x cos - y sin + x0, y' = x sin + y cos + y0.
    const Gdiplus::Matrix placement(cosine, sine, -sine, cosine, shader.x0, shader.y0);
    if (brush->SetTransform(&placement) != Gdiplus::Ok) {
      return std::make_unique<Gdiplus::SolidBrush>(color_from_word(shader.color, opacity));
    }
    return brush;
  }
  const Gdiplus::PointF centre(shader.x1, shader.y1);
  const Gdiplus::REAL radius = shader.r1 > 0.0f ? shader.r1 : 1.0f;
  Gdiplus::GraphicsPath ellipse;
  ellipse.AddEllipse(centre.X - radius, centre.Y - radius, radius * 2.0f, radius * 2.0f);
  // A path gradient runs from its *boundary* inwards, so the ramp's own order is reversed: the last
  // stop is the one at the edge of the circle and the first is the one at the centre.
  std::vector<Gdiplus::Color> inward(colors.rbegin(), colors.rend());
  std::vector<Gdiplus::REAL> inward_positions(positions.rbegin(), positions.rend());
  for (std::size_t index = 0; index < inward_positions.size(); ++index) {
    inward_positions[index] = 1.0f - inward_positions[index];
  }
  auto brush = std::make_unique<Gdiplus::PathGradientBrush>(&ellipse);
  if (brush->GetLastStatus() != Gdiplus::Ok ||
      brush->SetInterpolationColors(inward.data(), inward_positions.data(),
                                    static_cast<INT>(inward.size())) != Gdiplus::Ok) {
    return std::make_unique<Gdiplus::SolidBrush>(color_from_word(shader.color, opacity));
  }
  // The ramp's own starting point is the brush's centre, which a document that moves it off the end
  // circle's centre uses for an eccentric ramp, and `r0` is how much of the circle the first stop
  // fills -- GDI+'s focus scales.
  static_cast<void>(brush->SetCenterPoint(Gdiplus::PointF(shader.x0, shader.y0)));
  if (shader.r0 > 0.0f && shader.r1 > 0.0f) {
    const Gdiplus::REAL focus = std::clamp(shader.r0 / shader.r1, 0.0f, 1.0f);
    static_cast<void>(brush->SetFocusScales(focus, focus));
  }
  return brush;
}

std::unique_ptr<Gdiplus::TextureBrush> GdiPlusCanvas::software_ramp_brush(
    const Shader& ramp, float opacity, const Gdiplus::RectF& extent,
    std::unique_ptr<Gdiplus::Bitmap>& bitmap) const {
  // A focal ramp -- two circles that do not share a centre -- is not a picture GDI+'s path gradient
  // can make: that brush runs its colours inward from the path and parameterises an offset centre
  // along its spokes, where Direct2D, PDF and SVG parameterise it along the cone through the two
  // circles. So such a ramp is computed here into a bitmap the path is filled with -- the same cone
  // every other reader draws -- and the two backends show the same picture.
  if (!(extent.Width > 0.0f) || !(extent.Height > 0.0f) || !std::isfinite(extent.Width) ||
      !std::isfinite(extent.Height)) {
    return nullptr;
  }
  // The path is in page DIP and the page's matrix is what carries it to pixels: its scale is how
  // many device pixels one page DIP is, and the ramp -- written in page DIP itself -- is sampled at
  // that.
  const float device_per_dip = matrix_.length_scale();
  if (!(device_per_dip > 0.0f)) {
    return nullptr;
  }
  const RampBounds bounds{extent.X, extent.Y, extent.Width, extent.Height};
  int width = 0;
  int height = 0;
  std::vector<std::uint32_t> pixels;
  if (!rasterise_ramp(ramp, bounds, device_per_dip, width, height, pixels)) {
    return nullptr;
  }
  bitmap = std::make_unique<Gdiplus::Bitmap>(width, height, PixelFormat32bppPARGB);
  if (bitmap->GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  Gdiplus::Rect whole(0, 0, width, height);
  Gdiplus::BitmapData data{};
  if (bitmap->LockBits(&whole, Gdiplus::ImageLockModeWrite, PixelFormat32bppPARGB, &data) !=
      Gdiplus::Ok) {
    return nullptr;
  }
  for (int row = 0; row < height; ++row) {
    auto* const line = static_cast<std::uint8_t*>(data.Scan0) +
                       static_cast<std::ptrdiff_t>(row) * data.Stride;
    for (int column = 0; column < width; ++column) {
      const std::uint32_t word =
          pixels[static_cast<std::size_t>(row) * static_cast<std::size_t>(width) +
                 static_cast<std::size_t>(column)];
      // Premultiplied, because the bitmap is drawn with GDI+'s own blending, and the paint's alpha
      // folded in here because a texture brush has no opacity of its own: the one spelling of that
      // arithmetic, shared with the Direct2D canvas.
      const std::uint32_t laid_down = premultiplied(word, opacity);
      std::uint8_t* const pixel = line + static_cast<std::ptrdiff_t>(column) * 4;
      pixel[0] = static_cast<std::uint8_t>(laid_down & 0xFFu);
      pixel[1] = static_cast<std::uint8_t>((laid_down >> 8) & 0xFFu);
      pixel[2] = static_cast<std::uint8_t>((laid_down >> 16) & 0xFFu);
      pixel[3] = static_cast<std::uint8_t>((laid_down >> 24) & 0xFFu);
    }
  }
  static_cast<void>(bitmap->UnlockBits(&data));

  auto brush = std::make_unique<Gdiplus::TextureBrush>(bitmap.get(), Gdiplus::WrapModeClamp);
  if (brush->GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  // GDI+ maps a brush's own pattern space onto the world with this matrix, so it is the inverse of
  // the one a bitmap pixel's position implies: page -> bitmap is what the sampling above did, and
  // the brush needs bitmap -> page.
  const float pixel_scale = static_cast<float>(width) / bounds.width;
  const Gdiplus::Matrix placement(1.0f / pixel_scale, 0.0f, 0.0f, 1.0f / pixel_scale, bounds.x,
                                  bounds.y);
  if (brush->SetTransform(&placement) != Gdiplus::Ok) {
    return nullptr;
  }
  return brush;
}

bool GdiPlusCanvas::fill_with_software_ramp(const Shader& ramp, float opacity,
                                            const Gdiplus::GraphicsPath& geometry) {
  if (!needs_software_ramp(ramp) &&
      !(ramp.kind == Shader::Kind::Axial && ramp.spread == Spread::Pad && ramp.stops.size() >= 2)) {
    return false;
  }
  Gdiplus::RectF extent;
  if (geometry.GetBounds(&extent) != Gdiplus::Ok) {
    return false;
  }
  std::unique_ptr<Gdiplus::Bitmap> bitmap;
  const std::unique_ptr<Gdiplus::TextureBrush> brush =
      software_ramp_brush(ramp, opacity, extent, bitmap);
  if (brush == nullptr) {
    return false;
  }
  return current()->FillPath(brush.get(), &geometry) == Gdiplus::Ok;
}

bool GdiPlusCanvas::stroke_with_software_ramp(const Shader& ramp, float opacity,
                                              const Paint& stroke,
                                              const Gdiplus::GraphicsPath& geometry) {
  if (!needs_software_ramp(ramp) &&
      !(ramp.kind == Shader::Kind::Axial && ramp.spread == Spread::Pad && ramp.stops.size() >= 2)) {
    return false;
  }
  // The raster has to cover the ink, not just the path: a stroke that runs along a straight line
  // has no height at all, and a ramp sampled over that would be one pixel tall.
  Gdiplus::RectF extent;
  if (geometry.GetBounds(&extent) != Gdiplus::Ok) {
    return true;
  }
  const float half = std::isfinite(stroke.stroke_width) ? stroke.stroke_width * 0.5f : 0.0f;
  // A mitre reaches past the corner by the limit's multiple of the width, and the texture clamps
  // at its edge: the raster has to cover the ink or a sharp corner shows the edge sample.
  const float reach =
      stroke.join == JoinStyle::Miter && std::isfinite(stroke.miter_limit)
          ? half * (std::max)(1.0f, stroke.miter_limit)
          : half;
  extent.Inflate(reach, reach);
  std::unique_ptr<Gdiplus::Bitmap> bitmap;
  const std::unique_ptr<Gdiplus::TextureBrush> brush =
      software_ramp_brush(ramp, opacity, extent, bitmap);
  if (brush == nullptr) {
    return false;
  }
  Gdiplus::Pen pen(brush.get(), stroke.stroke_width);
  if (pen.GetLastStatus() != Gdiplus::Ok || !apply_stroke_style(pen, stroke)) {
    // A pen GDI+ will not make is one no stroke can be laid down with; the page keeps its other
    // items, as it does for a native brush that cannot be made.
    return true;
  }
  static_cast<void>(current()->DrawPath(&pen, &geometry));
  return true;
}

void GdiPlusCanvas::draw_path(const Path& path, const Paint* fill, const Paint* stroke) {
  if (path.empty() || (fill == nullptr && stroke == nullptr)) {
    return;
  }
  Gdiplus::GraphicsPath geometry;
  if (!build_path(path, &geometry)) {
    return;
  }
  Gdiplus::Graphics& graphics = *current();
  if (fill != nullptr) {
    if (!fill_with_software_ramp(fill->shader, fill->opacity, geometry)) {
      // A radial ramp paints nothing outside its own circle, so a shape larger than the ramp is
      // filled with the ramp's last stop first and the ramp laid over it -- which is what "pad"
      // means, and what both rasterisers' extend modes do.
      if (std::uint32_t pad = 0; pad_colour(fill->shader, pad)) {
        Gdiplus::SolidBrush under(color_from_word(pad, fill->opacity));
        static_cast<void>(graphics.FillPath(&under, &geometry));
      }
      const std::unique_ptr<Gdiplus::Brush> brush = brush_for(*fill);
      if (brush != nullptr && brush->GetLastStatus() == Gdiplus::Ok) {
        static_cast<void>(graphics.FillPath(brush.get(), &geometry));
      }
    }
  }
  // A pen with no width paints nothing: the translator drops such a stroke, and a width that is not
  // a number is no width at all.
  if (stroke != nullptr && std::isfinite(stroke->stroke_width) && stroke->stroke_width > 0.0f) {
    if (!stroke_with_software_ramp(stroke->shader, stroke->opacity, *stroke, geometry)) {
      const std::unique_ptr<Gdiplus::Brush> brush = brush_for(*stroke);
      if (brush == nullptr || brush->GetLastStatus() != Gdiplus::Ok) {
        return;
      }
      Gdiplus::Pen pen(brush.get(), stroke->stroke_width);
      if (pen.GetLastStatus() == Gdiplus::Ok && apply_stroke_style(pen, *stroke)) {
        static_cast<void>(graphics.DrawPath(&pen, &geometry));
      }
    }
  }
}

void GdiPlusCanvas::draw_image(const Image& image, const Rect& dest, float opacity) {
  const auto* const picture = dynamic_cast<const GdiPlusImage*>(&image);
  if (picture == nullptr) {
    // A picture this backend did not decode is not one its graphics can draw: the two belong
    // together, and a frame drawn with the wrong pair is a device-level mistake rather than a
    // document oddity.
    throw RenderError("draw_image: the picture was not decoded by this device");
  }
  Gdiplus::Image* const source = picture->image();
  if (source == nullptr || !(dest.w > 0.0f) || !(dest.h > 0.0f)) {
    return;
  }
  // A non-finite opacity reads as 1 here, as it does for a brush and a group: the seam filters
  // non-finite input, so this is only the local convention, and letting the object show is the
  // safer half of it.
  const float alpha = std::isfinite(opacity) ? std::clamp(opacity, 0.0f, 1.0f) : 1.0f;
  // A Boundary is a corner and two lengths, which the translator has already folded into a
  // positive box; the whole picture is mapped onto it, so one smaller than its box is scaled up
  // rather than tiled, and nothing of it is cropped.
  const Gdiplus::RectF destination(dest.x, dest.y, dest.w, dest.h);
  Gdiplus::Graphics& graphics = *current();
  if (alpha >= 1.0f) {
    static_cast<void>(graphics.DrawImage(source, destination));
    return;
  }
  // `Alpha` is laid over the whole picture with one colour matrix, which leaves the pixels and
  // their own alpha alone and only scales how much of them reaches the page.
  Gdiplus::ImageAttributes attributes;
  Gdiplus::ColorMatrix matrix = {};
  matrix.m[0][0] = 1.0f;
  matrix.m[1][1] = 1.0f;
  matrix.m[2][2] = 1.0f;
  matrix.m[3][3] = alpha;
  matrix.m[4][4] = 1.0f;
  if (attributes.SetColorMatrix(&matrix, Gdiplus::ColorMatrixFlagsDefault,
                                Gdiplus::ColorAdjustTypeBitmap) == Gdiplus::Ok) {
    static_cast<void>(graphics.DrawImage(source, destination, 0.0f, 0.0f,
                                         static_cast<Gdiplus::REAL>(source->GetWidth()),
                                         static_cast<Gdiplus::REAL>(source->GetHeight()),
                                         Gdiplus::UnitPixel, &attributes));
  }
}

void GdiPlusCanvas::draw_glyphs(const Typeface& typeface, float em_dip,
                                std::span<const std::uint16_t> glyphs,
                                std::span<const GlyphPlacement> placements, const Paint& paint) {
  if (fonts_ == nullptr) {
    throw RenderError("draw_glyphs: this canvas has no font library");
  }
  const auto* const face = dynamic_cast<const GdiPlusTypeface*>(&typeface);
  if (face == nullptr) {
    throw RenderError("draw_glyphs: the face was not made by this device");
  }
  if (glyphs.empty() || placements.size() != glyphs.size() || !(em_dip > 0.0f) ||
      !std::isfinite(em_dip)) {
    return;
  }
  Gdiplus::Font* const font = face->font_at(em_dip);
  if (font == nullptr) {
    // A size GDI+ will not make a font at is one no glyph can be laid down at; the page keeps its
    // other items.
    return;
  }
  const std::unique_ptr<Gdiplus::Brush> brush = brush_for(paint);
  if (brush == nullptr || brush->GetLastStatus() != Gdiplus::Ok) {
    return;
  }
  Gdiplus::Graphics& graphics = *current();
  // Grayscale keeps a glyph's coverage independent of whatever subpixel grid the monitor the page is
  // shown on has, so the same page reads back the same values -- which is what an exported bitmap
  // and a pixel test need. The caller's own hint goes back afterwards.
  const Gdiplus::TextRenderingHint caller_hint = graphics.GetTextRenderingHint();
  graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
  const Gdiplus::GraphicsState state = graphics.Save();
  const Gdiplus::PointF origin(0.0f, 0.0f);
  const INT flags = 0;  // the array holds glyph indices, and each of them is an origin
  for (std::size_t index = 0; index < glyphs.size(); ++index) {
    // The glyph is drawn at the origin and its own matrix carries it -- the pen, a turn, a sideways
    // lift and a squeeze are all resolved before the call, and the page's matrix is what turns page
    // DIP into pixels. That transform is the surface's, so it is composed with the shift of every
    // open group, the same one apply_transform() puts on the surface: this call sets the transform
    // itself and must therefore ask the same question.
    const Matrix placed = current_transform() * matrix_of(placements[index]);
    const Gdiplus::Matrix glyph_transform = to_gdi(placed);
    static_cast<void>(graphics.SetTransform(&glyph_transform));
    static_cast<void>(graphics.DrawDriverString(glyphs.data() + index, 1, font, brush.get(), &origin,
                                                flags, nullptr));
  }
  static_cast<void>(graphics.Restore(state));
  graphics.SetTextRenderingHint(caller_hint);
  apply_transform();
}

Gdiplus::Graphics* GdiPlusCanvas::layer_surface(std::size_t depth, const Gdiplus::Rect& bounds) {
  auto& scratch = pool_->surfaces;
  if (scratch.size() <= depth) {
    scratch.resize(depth + 1);
  }
  Scratch& surface = scratch[depth];
  if (surface.bitmap == nullptr || surface.width < bounds.Width || surface.height < bounds.Height) {
    // Grown, never shrunk: a group's clip is what it can reach on the page, which changes with the
    // zoom but rarely shrinks between two groups of one document, and the surface is cleared before
    // every use so nothing of the group before it survives.
    //
    // The surface is rebuilt whole or not at all. A bitmap that was made and a graphics over it
    // that was not used to leave the bitmap and its size behind, so the next group saw a surface
    // that looked ready and drew into a null graphics. Both failures now end in the same empty
    // scratch, and the next group makes its own.
    const int width = (std::max)(surface.width, bounds.Width);
    const int height = (std::max)(surface.height, bounds.Height);
    const std::uint64_t budget = pool_->byte_budget;
    // The parent layers are still live. Drop only unused deeper entries before refusing a
    // surface that cannot fit the aggregate allocation budget.
    std::uint64_t bytes = static_cast<std::uint64_t>(width) * height * 4u;
    if (bytes > budget) {
      return nullptr;
    }
    for (std::size_t i = 0; i < depth; ++i) {
      const auto cost = static_cast<std::uint64_t>(scratch[i].width) * scratch[i].height * 4u;
      if (cost > budget - bytes) {
        return nullptr;
      }
      bytes += cost;
    }
    for (std::size_t i = depth + 1; i < scratch.size(); ++i) {
      const auto cost = static_cast<std::uint64_t>(scratch[i].width) * scratch[i].height * 4u;
      if (cost > budget - bytes) {
        scratch[i] = Scratch{};
      } else {
        bytes += cost;
      }
    }
    // Free the old graphics before its backing bitmap and before allocating the replacement.
    surface = Scratch{};
    Scratch rebuilt;
    if (width > 0 && height > 0) {
      rebuilt.bitmap = std::make_unique<Gdiplus::Bitmap>(width, height, PixelFormat32bppPARGB);
      if (rebuilt.bitmap->GetLastStatus() == Gdiplus::Ok) {
        rebuilt.graphics = std::make_unique<Gdiplus::Graphics>(rebuilt.bitmap.get());
        if (rebuilt.graphics->GetLastStatus() == Gdiplus::Ok) {
          rebuilt.width = width;
          rebuilt.height = height;
        } else {
          rebuilt = Scratch{};
        }
      } else {
        rebuilt = Scratch{};
      }
    }
    if (rebuilt.bitmap == nullptr) {
      surface = Scratch{};
      return nullptr;
    }
    configure(*rebuilt.graphics);
    surface = std::move(rebuilt);
  }
  // The surface is one group's, and the next group's content starts from a transparent page: the
  // clip a group pushed and left open does not reach the group after it, and neither does its ink.
  Gdiplus::Graphics& graphics = *surface.graphics;
  const Gdiplus::Matrix identity;
  static_cast<void>(graphics.ResetClip());
  static_cast<void>(graphics.SetTransform(&identity));
  static_cast<void>(graphics.Clear(Gdiplus::Color(0, 0, 0, 0)));
  return &graphics;
}

void GdiPlusCanvas::save_layer(float alpha) { open_layer(alpha, nullptr); }

void GdiPlusCanvas::save_layer(float alpha, const Rect& bounds) { open_layer(alpha, &bounds); }

void GdiPlusCanvas::open_layer(float alpha, const Rect* ink_bounds) {
  Gdiplus::Graphics* const parent = current();
  Layer layer;
  layer.parent = parent;
  layer.alpha = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 1.0f;
  // The group's content is drawn in device coordinates on a transparent surface the size of what it
  // can reach on the page, and the surface is blended back once. GetVisibleClipBounds answers in
  // the page's units, so the page's matrix is taken off first: under a zoom the answer would
  // otherwise be the page's reach divided by that zoom, and the surface and the shift appended to
  // the group's transform would both be that much too small. With the identity the answer is device
  // pixels, and putting the matrix back is a no-op for a page that had none.
  const Gdiplus::GraphicsState parent_state = parent->Save();
  Gdiplus::Rect bounds;
  const Gdiplus::GraphicsState query_state = parent->Save();
  static_cast<void>(parent->ResetTransform());
  const Gdiplus::Status status = parent->GetVisibleClipBounds(&bounds);
  static_cast<void>(parent->Restore(query_state));
  if (status == Gdiplus::Ok && ink_bounds != nullptr && bounds.Width > 0 && bounds.Height > 0) {
    const Matrix transform = current_transform();
    float min_x = 0, min_y = 0, max_x = 0, max_y = 0;
    bool finite = true;
    for (int i = 0; i < 4; ++i) {
      float x = 0.0f, y = 0.0f;
      transform.transform_point(ink_bounds->x + ((i & 1) ? ink_bounds->w : 0.0f),
                                ink_bounds->y + ((i & 2) ? ink_bounds->h : 0.0f), x, y);
      finite = finite && std::isfinite(x) && std::isfinite(y);
      min_x = i == 0 ? x : (std::min)(min_x, x);
      min_y = i == 0 ? y : (std::min)(min_y, y);
      max_x = i == 0 ? x : (std::max)(max_x, x);
      max_y = i == 0 ? y : (std::max)(max_y, y);
    }
    if (finite) {
      // Include two device pixels for antialias fringes and clamp before integer conversion.
      const double left = (std::max)(static_cast<double>(bounds.X), std::floor(min_x - 2.0));
      const double top = (std::max)(static_cast<double>(bounds.Y), std::floor(min_y - 2.0));
      const double right = (std::min)(static_cast<double>(bounds.X) + bounds.Width, std::ceil(max_x + 2.0));
      const double bottom = (std::min)(static_cast<double>(bounds.Y) + bounds.Height, std::ceil(max_y + 2.0));
      if (right > left && bottom > top) {
        bounds = Gdiplus::Rect(static_cast<INT>(left), static_cast<INT>(top),
                               static_cast<INT>(right - left), static_cast<INT>(bottom - top));
      }
      // If disjoint, keep the parent clip: an unopened layer means drawing through to the parent.
    }
  }
  if (status != Gdiplus::Ok || bounds.Width <= 0 || bounds.Height <= 0) {
    // Nothing of the group could show: the clip keeps all of it out, so no surface is made and the
    // page draws through the layer.
    static_cast<void>(parent->Restore(parent_state));
    layers_.push_back(std::move(layer));
    return;
  }
  Gdiplus::Matrix transform;
  if (parent->GetTransform(&transform) != Gdiplus::Ok) {
    static_cast<void>(parent->Restore(parent_state));
    layers_.push_back(std::move(layer));
    return;
  }
  Gdiplus::Graphics* const surface = layer_surface(layers_.size(), bounds);
  if (surface == nullptr) {
    static_cast<void>(parent->Restore(parent_state));
    throw RenderError("save_layer: the group's surface could not be made");
  }
  // The surface holds the group at the page's own coordinates, moved up and left by the corner the
  // visible clip starts at: what lands on device pixel (bounds.X, bounds.Y) is the surface's
  // (0, 0), which is where the blend below reads it from. Appending to the parent's transform --
  // which already carries the shift of every group around this one -- leaves the surface's transform
  // the page matrix plus all the open groups' negated origins.
  transform.Translate(-static_cast<Gdiplus::REAL>(bounds.X), -static_cast<Gdiplus::REAL>(bounds.Y),
                      Gdiplus::MatrixOrderAppend);
  static_cast<void>(surface->SetTransform(&transform));
  layer.opened = true;
  layer.parent_state = parent_state;
  layer.graphics = surface;
  layer.surface = pool_->surfaces[layers_.size()].bitmap.get();
  layer.bounds = bounds;
  layers_.push_back(std::move(layer));
}

void GdiPlusCanvas::blend(const Layer& layer) {
  Gdiplus::Graphics* const parent = layer.parent;
  // The group's alpha applies once to everything drawn into the layer, which is what an OFD
  // composite object means.
  Gdiplus::ColorMatrix matrix = {};
  matrix.m[0][0] = 1.0f;
  matrix.m[1][1] = 1.0f;
  matrix.m[2][2] = 1.0f;
  matrix.m[3][3] = layer.alpha;
  matrix.m[4][4] = 1.0f;
  Gdiplus::ImageAttributes attributes;
  if (attributes.SetColorMatrix(&matrix) != Gdiplus::Ok) {
    return;
  }
  const Gdiplus::GraphicsState state = parent->Save();
  const Gdiplus::Matrix identity;
  static_cast<void>(parent->SetTransform(&identity));
  // A layer is made of whole pixels: the surface is blended where it was drawn, not resampled onto
  // the page.
  const Gdiplus::InterpolationMode interpolation = parent->GetInterpolationMode();
  parent->SetInterpolationMode(Gdiplus::InterpolationModeNearestNeighbor);
  static_cast<void>(parent->DrawImage(layer.surface, layer.bounds, 0, 0, layer.bounds.Width,
                                      layer.bounds.Height, Gdiplus::UnitPixel, &attributes));
  parent->SetInterpolationMode(interpolation);
  static_cast<void>(parent->Restore(state));
}

void GdiPlusCanvas::close_layer() {
  if (layers_.empty()) {
    return;
  }
  const Layer layer = std::move(layers_.back());
  layers_.pop_back();
  if (!layer.opened) {
    return;
  }
  blend(layer);
  // The group's own draws took the surface out of the state the page left it in; putting the
  // parent's back is what keeps the next draw -- and a clip the page pushed before the group --
  // where they were.
  static_cast<void>(layer.parent->Restore(layer.parent_state));
}

void GdiPlusCanvas::restore_layer() {
  close_layer();
  apply_transform();
}

}  // namespace ofd::render
