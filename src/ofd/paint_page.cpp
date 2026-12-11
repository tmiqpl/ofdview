#include "ofd/paint_page.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "ofd/text_shape.hpp"
#include "render/canvas.hpp"
#include "render/fonts.hpp"
#include "render/images.hpp"

namespace ofd {
namespace {

// The display list's six floats are already an SVG-order matrix, so handing them on is a copy and
// never a translation of six numbers.
render::Matrix matrix_from(const float transform[6]) {
  return render::Matrix{transform[0], transform[1], transform[2],
                        transform[3], transform[4], transform[5]};
}

// OFD's `Extend` as the rule a Shader carries: 2 starts the ramp again and 3 runs it backwards.
// Everything else -- the 1 a document writes for "pad", the 0 it writes for "none", and any value
// no reader defines -- holds the end colours still, which is what every reader shows for the common
// case and is the answer a sink with no mode for it can always paint.
render::Spread spread_of(int extend) {
  switch (extend) {
    case 2:
      return render::Spread::Repeat;
    case 3:
      return render::Spread::Reflect;
    default:
      return render::Spread::Pad;
  }
}

// The shader one half of an item paints with: the ramp its index names, or the flat colour the item
// carries. The index is -1 when the item paints a colour, and also when the document asked for a
// gradient this build could not read -- the layout leaves the colour in place so the item still
// paints. A ramp needs two stops to sweep between, which is what a Shader documents, so one that
// carries fewer paints the item's colour instead of a ramp with nothing in it; its stops are sorted
// by position and each position clamped to [0,1] because a Shader documents both and that interval
// is the whole domain a ramp is defined on -- the layout guarantees both, a damaged document does
// not, and a position that is not finite is stored as 0 so the sort below still has a strict weak
// ordering to sort by. A ramp whose own geometry is not finite paints the item's colour as well: a
// centre or a radius no sink can read is no ramp, and that is the same degradation an index naming
// no ramp takes. The geometry is otherwise copied verbatim: it is page DIP already, because OFD's
// object frame makes the ramp sweep the page while the objects it paints stay where their Boundary
// puts them, so nothing here transforms it.
render::Shader shader_of(const DisplayList& list, int gradient, std::uint32_t solid) {
  render::Shader shader;
  if (gradient < 0 || static_cast<std::size_t>(gradient) >= list.gradients.size()) {
    shader.color = solid;
    return shader;
  }
  const GradientItem& ramp = list.gradients[static_cast<std::size_t>(gradient)];
  if (ramp.stops.size() < std::size_t{2}) {
    shader.color = solid;
    return shader;
  }
  // A centre or a radius travels to the sink as directly as a path's points do, and every pixel a
  // sink maps through a non-finite one comes out NaN: such a ramp paints the item's colour.
  if (!std::isfinite(ramp.x0) || !std::isfinite(ramp.y0) || !std::isfinite(ramp.x1) ||
      !std::isfinite(ramp.y1) || !std::isfinite(ramp.r0) || !std::isfinite(ramp.r1)) {
    shader.color = solid;
    return shader;
  }
  shader.kind = ramp.kind == GradientItem::Kind::Radial ? render::Shader::Kind::Radial
                                                        : render::Shader::Kind::Axial;
  // The paint's colour is the ramp's first stop, which is what a sink paints when it cannot build
  // the ramp: the layout already sorted the stops, so `front()` is the colour the ramp starts at.
  shader.color = ramp.stops.front().bgra;
  shader.stops.reserve(ramp.stops.size());
  for (const GradientStopItem& stop : ramp.stops) {
    // `std::clamp` passes a NaN through unchanged, and the sort below compares with `<`, which is
    // not a strict weak ordering once a NaN is among the stops -- formally undefined behaviour, and
    // in practice a ramp neither sorted nor inside [0,1] reaching a sink. A position that is not a
    // number becomes 0, so every stored position is finite and the ramp starts where it can.
    const float position =
        std::isfinite(stop.position) ? std::clamp(stop.position, 0.0f, 1.0f) : 0.0f;
    shader.stops.push_back(render::GradientStop{position, stop.bgra});
  }
  // Sorted stably, so two stops the document puts at one position keep the order it wrote them in:
  // a ramp reads from the first circle to the last, and a sink that sweeps the stops in the order
  // it finds them would otherwise paint a document's stops backwards.
  std::stable_sort(shader.stops.begin(), shader.stops.end(),
                   [](const render::GradientStop& lhs, const render::GradientStop& rhs) {
                     return lhs.position < rhs.position;
                   });
  shader.x0 = ramp.x0;
  shader.y0 = ramp.y0;
  shader.x1 = ramp.x1;
  shader.y1 = ramp.y1;
  shader.r0 = ramp.r0;
  shader.r1 = ramp.r1;
  shader.spread = spread_of(ramp.extend);
  return shader;
}

// Malformed input from a damaged document can parse to coordinates no rasteriser should see, so
// such an item is dropped here rather than handed on. The guard is on this side because a Canvas
// only fails for a device-level reason and has no way to skip a single call.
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

// The CTM belongs to the same guard: a non-finite entry turns every point it touches into a NaN,
// and the stroke width and the dash lengths are derived from its determinant.
bool all_finite(const float (&transform)[6]) {
  for (const float value : transform) {
    if (!std::isfinite(value)) {
      return false;
    }
  }
  return true;
}

// Appends `segments` to `path` with `transform` folded into every point, so the path's coordinates
// are page DIP by the time a sink sees them. A path item's own segments and a glyph outline -- built
// by its face at the glyph's own origin -- arrive here, and figures left open stay open: the fill
// rule closes them implicitly when filled, and a stroke draws exactly the outline the document
// wrote. The display list's segments and a built path's share their four kinds, so one walk appends
// either.
template <typename Segments>
void add_transformed(const Segments& segments, const render::Matrix& transform,
                     render::Path& path) {
  for (const auto& segment : segments) {
    using Kind = decltype(segment.kind);
    switch (segment.kind) {
      case Kind::MoveTo: {
        float x = 0.0f;
        float y = 0.0f;
        transform.transform_point(segment.x[0], segment.x[1], x, y);
        path.move_to(x, y);
        break;
      }
      case Kind::LineTo: {
        float x = 0.0f;
        float y = 0.0f;
        transform.transform_point(segment.x[0], segment.x[1], x, y);
        path.line_to(x, y);
        break;
      }
      case Kind::CubicTo: {
        float x1 = 0.0f;
        float y1 = 0.0f;
        float x2 = 0.0f;
        float y2 = 0.0f;
        float x = 0.0f;
        float y = 0.0f;
        transform.transform_point(segment.x[0], segment.x[1], x1, y1);
        transform.transform_point(segment.x[2], segment.x[3], x2, y2);
        transform.transform_point(segment.x[4], segment.x[5], x, y);
        path.cubic_to(x1, y1, x2, y2, x, y);
        break;
      }
      case Kind::Close:
        path.close();
        break;
    }
  }
}

// Hands one path item to the canvas: its points with the object's CTM folded in, its stroke and
// dash pattern scaled by that same CTM, and one Paint per half the item paints with. An item that
// paints nothing -- no segments, a coordinate or matrix no rasteriser should see, or neither half
// paintable -- is skipped instead of being drawn empty, and the answer says so because the caller
// counts what it skipped.
bool draw_path_item(render::Canvas& canvas, const DisplayList& list, const PathItem& item) {
  if (item.segs.empty() || !all_finite(item.segs) || !all_finite(item.transform)) {
    return false;
  }

  const render::Matrix transform = matrix_from(item.transform);

  // The CTM scales the stroke width and the dash lengths with the geometry. For a similarity
  // sqrt(|det|) is exactly the scale; it is also a sane answer for a skewed CTM, where no single
  // width is right anyway, and it stays positive for a mirroring one -- a negative determinant is
  // a side of the area, not a length.
  const float stroke_scale = std::sqrt(std::fabs(transform.determinant()));
  const float stroke_width = item.stroke_width_dip * stroke_scale;

  // A stroke is only painted when its scaled width is one a rasteriser can lay down. A pen the
  // document gave no width -- which is the default -- and a CTM so degenerate that a length on it
  // collapses to zero both scale to 0, and a width that overflows to infinity is the same answer
  // no sink accepts. A path with such a stroke is its fill alone, or nothing at all.
  const bool paints_stroke = item.stroke && std::isfinite(stroke_width) && stroke_width > 0.0f;
  if (!item.fill && !paints_stroke) {
    return false;
  }

  render::Path path;
  path.set_fill_rule(item.even_odd ? render::FillRule::EvenOdd : render::FillRule::NonZero);
  add_transformed(item.segs, transform, path);

  // A flat colour is a Shader of kind Solid carrying the item's own 0xAARRGGBB word, whose alpha
  // is what a translucent fill rides in; a ramp replaces that word with its stops.
  render::Paint fill;
  if (item.fill) {
    fill.shader = shader_of(list, item.fill_gradient, *item.fill);
  }
  render::Paint stroke;
  if (paints_stroke) {
    stroke.shader = shader_of(list, item.stroke_gradient, *item.stroke);
    stroke.stroke_width = stroke_width;
    stroke.dash.reserve(item.dash.size());
    for (const float length : item.dash) {
      stroke.dash.push_back(length * stroke_scale);
    }
    stroke.dash_offset = item.dash_offset_dip * stroke_scale;
    stroke.cap = item.cap;
    stroke.join = item.join;
    stroke.miter_limit = item.miter_limit;
  }

  // Only the halves the item paints: a stroke-only outline hands over no fill at all, where a
  // transparent one would make every sink paint an invisible layer for nothing.
  canvas.draw_path(path, item.fill ? &fill : nullptr, paints_stroke ? &stroke : nullptr);
  return true;
}

// The request at `index`, or null when it is not one this page carries or names no bytes: a
// resource the tables know but the package does not ship cannot be decoded, so the cache is not
// asked for it at all.
const ImageRequest* request_at(const DisplayList& list, int index) {
  if (index < 0 || static_cast<std::size_t>(index) >= list.images.size()) {
    return nullptr;
  }
  const ImageRequest& request = list.images[static_cast<std::size_t>(index)];
  return request.bytes.empty() ? nullptr : &request;
}

// Hands one image item to the canvas: the picture decoded through the device's own cache, cut out
// by its mask when it has one, and drawn inside the save() that gives the item's own matrix the
// scope of one picture -- an image's mirror or turn cannot be baked into a Rect, so it is composed
// onto the canvas instead. An item that shows no picture -- no resource, bytes no sink can read, a
// boundary with no area, or a number no rasteriser should see -- is skipped, which the caller
// counts; a mask that cannot be applied costs the cut-out, never the picture.
bool draw_image_item(render::Canvas& canvas, render::Images& images, const DisplayList& list,
                     const ImageItem& item) {
  // A damaged document can parse to numbers no rasteriser should see, and the item's matrix, box
  // and alpha travel to the sink as directly as a path's points do, so the whole item is dropped
  // here rather than handed on.
  if (!all_finite(item.transform) || !std::isfinite(item.dest_x) || !std::isfinite(item.dest_y) ||
      !std::isfinite(item.dest_w) || !std::isfinite(item.dest_h) ||
      !std::isfinite(item.opacity)) {
    return false;
  }

  // A Boundary is a corner and two lengths, and a damaged document can write a negative one:
  // folding the two corners into a positive rectangle keeps the picture drawable without moving it,
  // and a box with no area paints nothing. The picture's own mirroring comes from its matrix, never
  // from the sign of the boundary.
  const render::Rect dest{std::min(item.dest_x, item.dest_x + item.dest_w),
                          std::min(item.dest_y, item.dest_y + item.dest_h),
                          std::fabs(item.dest_w), std::fabs(item.dest_h)};
  if (!(dest.w > 0.0f) || !(dest.h > 0.0f)) {
    return false;
  }

  // The alpha the picture is laid down with, clamped once here rather than in every sink that
  // follows: alpha is defined on [0,1], and a damaged document can write a value outside it. Both
  // renderers this seam replaces clamp it themselves, so clamping is what a sink already assumes.
  const float opacity = std::clamp(item.opacity, 0.0f, 1.0f);

  const ImageRequest* request = request_at(list, item.image_index);
  if (request == nullptr) {
    return false;
  }
  // A seal impression's paper is keyed out at decode time rather than painted over, so the option
  // travels with the request and never with the call site.
  const render::Image* base = images.decode(
      request->cache_key.empty() ? request->resource_id : request->cache_key, request->bytes,
      render::DecodeOptions{request->white_is_transparent});
  if (base == nullptr) {
    return false;
  }

  if (const ImageRequest* mask = request_at(list, item.mask_index)) {
    // A mask is a binary picture, decoded exactly as it is stored: keying its near-white pixels out
    // would eat the very pixels that say "cut here", and the picture would lose the wrong shape.
    const render::Image* cut =
        images.decode(mask->cache_key.empty() ? mask->resource_id : mask->cache_key,
                      mask->bytes, render::DecodeOptions{});
    if (cut != nullptr) {
      // A mask the cache cannot apply is no mask, exactly like one the package does not ship: the
      // picture is drawn whole rather than lost with it.
      if (const render::Image* cut_out = images.masked(*base, *cut)) {
        base = cut_out;
      }
    }
  }

  canvas.save();
  canvas.concat(matrix_from(item.transform));
  canvas.draw_image(*base, dest, opacity);
  canvas.restore();
  return true;
}

// The guard both a painted run and a text area's outlines take before a run is shaped: a damaged
// document can parse to an origin, a size or a matrix no rasteriser should see, and those travel to
// the sink as directly as a path's points do. A clip draws the same text the fill would, so the two
// must agree on which runs are drawable, and they ask one thing rather than spell it twice.
bool run_is_usable(const GlyphRunItem& run) {
  return !run.utf8.empty() && std::isfinite(run.origin_x) && std::isfinite(run.origin_y) &&
         std::isfinite(run.size_dip) && run.size_dip > 0.0f && all_finite(run.transform);
}

// The horizontal squeeze a run asks for, as the scale a rasteriser can lay down: a value that is not
// a number, and one that is zero or less, is no squeeze at all, and one past 8 is more than any glyph
// face was drawn to carry. Both renderers this seam replaces clamp it exactly here.
float hscale_of(float hscale) {
  if (!std::isfinite(hscale) || !(hscale > 0.0f)) {
    return 1.0f;
  }
  return std::min(hscale, 8.0f);
}

// One glyph of a stretch where it is drawn: which glyph, and the matrix that carries it from its own
// origin into page DIP.
struct PlacedGlyph {
  std::uint16_t glyph{0};
  render::Matrix local;
};

// The glyphs of one stretch, each with its own matrix into page DIP, where `pen_x` is how far into
// the run the pen already is. The pen walks the stretch's advances -- the ones the document wrote or
// the face measured, settled by the shaper -- and every glyph is drawn at its own pen, so a turn
// spins it about that point rather than about the run's origin, and the squeeze narrows it about the
// same point while the pen keeps the distance the document wrote. A run lying on its side is one em
// up from its baseline, because such a glyph is placed by its box: the box is what fills the row, and
// a body left on the baseline would hang below it. `item.sideways` is what the layout says for a run
// it could split into one run per character; a run it could not carries the quarter turn itself,
// which is the same box.
std::vector<PlacedGlyph> place_glyphs(const GlyphRunItem& item, const ShapedSegment& segment,
                                      float hscale, float pen_x) {
  std::vector<PlacedGlyph> placed;
  placed.reserve(segment.glyphs.size());
  const bool sideways = item.sideways || item.turn == 90 || item.turn == 270;
  const render::Matrix residual = matrix_from(item.transform);
  const float radians = static_cast<float>(item.turn) * 3.14159265358979323846f / 180.0f;
  const render::Matrix turn{std::cos(radians), std::sin(radians),
                            -std::sin(radians), std::cos(radians), 0.0f, 0.0f};
  const render::Matrix squeeze{hscale, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
  float pen = pen_x;
  for (std::size_t glyph = 0; glyph < segment.glyphs.size(); ++glyph) {
    const float offset_x =
        glyph < segment.offsets_x_dip.size() ? segment.offsets_x_dip[glyph] : 0.0f;
    const float offset_y =
        glyph < segment.offsets_y_dip.size() ? segment.offsets_y_dip[glyph] : 0.0f;
    const float origin_x = item.origin_x + pen + offset_x;
    // `offsets_y_dip` is the document's downward DeltaY, so it moves the glyph down from the run's
    // baseline; the sideways lift is the other way and moves it up by its em.
    const float origin_y = item.origin_y + offset_y - (sideways ? segment.em_dip : 0.0f);
    const render::Matrix translate{1.0f, 0.0f, 0.0f, 1.0f, origin_x, origin_y};
    placed.push_back(PlacedGlyph{segment.glyphs[glyph], translate * turn * squeeze * residual});
    if (glyph < segment.advances_dip.size()) {
      pen += segment.advances_dip[glyph];
    }
  }
  return placed;
}

// One stretch of a shaped run with its glyphs placed, and the face that draws them.
struct PlacedStretch {
  const ShapedSegment* segment{nullptr};
  std::vector<PlacedGlyph> glyphs;
};

// Every stretch of a shaped run with its glyphs placed. The pen starts at the run's origin and moves
// on by each stretch's own width, so the second face of a run the shaper split starts one stretch
// further on -- never back at the origin the first one started at, which would draw it over the
// first. A stretch nothing can be drawn with still moves the pen, so the ones after it keep their
// place.
std::vector<PlacedStretch> place_stretches(const GlyphRunItem& item, const ShapedRun& shaped,
                                           float hscale) {
  std::vector<PlacedStretch> stretches;
  float pen_x = 0.0f;
  for (const ShapedSegment& segment : shaped.segments) {
    if (segment.face != nullptr && !segment.glyphs.empty()) {
      stretches.push_back(PlacedStretch{&segment, place_glyphs(item, segment, hscale, pen_x)});
    }
    pen_x += segment.advance_dip;
  }
  return stretches;
}

// Hands one glyph run to the canvas. The shaper settles which face draws which character and how far
// the pen walks; this places every glyph of every stretch and hands the stretch over as one
// draw_glyphs, so a sink that can keep text as text keeps it. A hollow run paints its outlines
// instead -- each glyph's outline placed by the same matrix the fill would have used, with a pen and
// no fill, because the inside of a hollow run is not painted. A run nothing can draw is skipped,
// which the caller counts.
bool draw_text_item(render::Canvas& canvas, render::FontLibrary& fonts, const DisplayList& list,
                    const GlyphRunItem& item) {
  if (!run_is_usable(item)) {
    return false;
  }
  const bool paints_stroke = item.stroke_text;
  if (!item.fill_text && !paints_stroke) {
    return false;
  }

  const ShapedRun shaped = shape_run(item, fonts);
  if (shaped.segments.empty()) {
    return false;
  }

  render::Paint fill;
  if (item.fill_text) {
    fill.shader = shader_of(list, item.gradient, item.color_bgra);
  }
  // The pen's paint and pattern are the run's; its width is per glyph, because the matrix each glyph
  // is drawn under scales it.
  render::Paint stroke;
  if (paints_stroke) {
    stroke.shader = shader_of(list, item.stroke_gradient, item.stroke_bgra);
    stroke.cap = item.cap;
    stroke.join = item.join;
    stroke.miter_limit = item.miter_limit;
  }

  const float hscale = hscale_of(item.hscale);
  bool drew = false;
  for (const PlacedStretch& stretch : place_stretches(item, shaped, hscale)) {
    const ShapedSegment& segment = *stretch.segment;
    if (item.fill_text) {
      std::vector<render::GlyphPlacement> placements;
      std::vector<std::uint16_t> native_glyphs;
      render::Path gradient_ink;
      gradient_ink.set_fill_rule(render::FillRule::NonZero);
      const bool gradient_fill = fill.shader.kind != render::Shader::Kind::Solid;
      placements.reserve(stretch.glyphs.size());
      native_glyphs.reserve(stretch.glyphs.size());
      for (const PlacedGlyph& glyph : stretch.glyphs) {
        if (gradient_fill) {
          render::Path outline;
          segment.face->glyph_outline(segment.em_dip, glyph.glyph, outline);
          if (!outline.empty()) {
            add_transformed(outline.segments(), glyph.local, gradient_ink);
            continue;
          }
        }
        native_glyphs.push_back(glyph.glyph);
        placements.push_back(render::GlyphPlacement{glyph.local.a, glyph.local.b, glyph.local.c,
                                                    glyph.local.d, glyph.local.e, glyph.local.f});
      }
      // The shader is already in page space; outline fills share that space and also use the
      // software ramps when a backend has no native brush. A font with no available outline can
      // still draw its glyphs in the fallback color, without displacing the rest of the run.
      if (!gradient_ink.empty()) {
        canvas.draw_path(gradient_ink, &fill, nullptr);
        drew = true;
      }
      if (!native_glyphs.empty()) {
        render::Paint native_fill = fill;
        if (gradient_fill) {
          native_fill.shader.kind = render::Shader::Kind::Solid;
          native_fill.shader.stops.clear();
        }
        canvas.draw_glyphs(*segment.face, segment.em_dip, native_glyphs, placements, native_fill);
        drew = true;
      }
    }
    if (!paints_stroke) {
      continue;
    }
    for (const PlacedGlyph& glyph : stretch.glyphs) {
      // The pen travels with the glyph, so its width and its dash lengths are scaled by the glyph's
      // own matrix exactly as a path item's are: sqrt(|det|) is the length scale of a similarity, is
      // a sane answer for anything else, and stays positive for a mirroring one.
      const float pen_scale = std::sqrt(std::fabs(glyph.local.determinant()));
      const float width = item.stroke_width_dip * pen_scale;
      if (!std::isfinite(width) || !(width > 0.0f)) {
        continue;
      }
      render::Path outline;
      segment.face->glyph_outline(segment.em_dip, glyph.glyph, outline);
      if (outline.empty()) {
        continue;
      }
      render::Paint pen = stroke;
      pen.stroke_width = width;
      pen.dash.reserve(item.dash.size());
      for (const float length : item.dash) {
        pen.dash.push_back(length * pen_scale);
      }
      pen.dash_offset = item.dash_offset_dip * pen_scale;
      // The outline is built at the glyph's own origin, so the glyph's matrix is folded into its
      // points rather than pushed onto the canvas: a sink is handed paths in page DIP, and concat()
      // is for what cannot be baked. No fill: a hollow run paints its outline, and a transparent
      // fill would make every sink paint an invisible surface for nothing.
      render::Path placed;
      add_transformed(outline.segments(), glyph.local, placed);
      canvas.draw_path(placed, nullptr, &pen);
      drew = true;
    }
  }
  return drew;
}

// The outlines of the areas a document wrote as text objects, appended to `region` where the fill
// would have drawn them: 8.4 lets an `Area` be a text object, and the region it makes is the ink of
// its letters.
void append_text_outlines(std::span<const GlyphRunItem> texts, render::FontLibrary& fonts,
                          render::Path& region) {
  for (const GlyphRunItem& run : texts) {
    // The same guard the painted run takes: a glyph outline built from numbers no rasteriser should
    // see must not reach a clip, where it would decide what the page shows.
    if (!run_is_usable(run)) {
      continue;
    }
    const ShapedRun shaped = shape_run(run, fonts);
    const float hscale = hscale_of(run.hscale);
    for (const PlacedStretch& stretch : place_stretches(run, shaped, hscale)) {
      const ShapedSegment& segment = *stretch.segment;
      for (const PlacedGlyph& glyph : stretch.glyphs) {
        render::Path outline;
        segment.face->glyph_outline(segment.em_dip, glyph.glyph, outline);
        add_transformed(outline.segments(), glyph.local, region);
      }
    }
  }
}

// A conservative page-space ink bound for a flattened group of paths/images. Curves stay
// within the hull of their control points, while strokes get a conservative cap/miter margin.
// Text metrics depend on the resolved font, so a group with text falls back to the visible clip.
std::optional<render::Rect> group_ink_bounds(const DisplayList& list, std::size_t first,
                                             std::size_t end) {
  float left = 0, top = 0, right = 0, bottom = 0;
  bool any = false;
  const auto add = [&](const render::Matrix& matrix, float x, float y, float reach) {
    float px = 0.0f, py = 0.0f;
    matrix.transform_point(x, y, px, py);
    if (!std::isfinite(px - reach) || !std::isfinite(px + reach) ||
        !std::isfinite(py - reach) || !std::isfinite(py + reach)) {
      return false;
    }
    left = any ? (std::min)(left, px - reach) : px - reach;
    top = any ? (std::min)(top, py - reach) : py - reach;
    right = any ? (std::max)(right, px + reach) : px + reach;
    bottom = any ? (std::max)(bottom, py + reach) : py + reach;
    any = true;
    return true;
  };
  for (std::size_t i = first; i < end; ++i) {
    const auto& item = list.items[i];
    if (std::holds_alternative<GlyphRunItem>(item)) {
      return std::nullopt;
    }
    if (const auto* path = std::get_if<PathItem>(&item)) {
      const auto matrix = matrix_from(path->transform);
      float reach = 0.0f;
      if (path->stroke) {
        const float miter = std::isfinite(path->miter_limit) ? (std::max)(2.0f, path->miter_limit) : 10.0f;
        reach = std::fabs(path->stroke_width_dip) * matrix.length_scale() * miter;
      }
      for (const PathSeg& segment : path->segs) {
        const int count = segment.kind == PathSeg::Kind::Close ? 0 :
                          (segment.kind == PathSeg::Kind::CubicTo ? 3 : 1);
        for (int point = 0; point < count; ++point) {
          if (!add(matrix, segment.x[2 * point], segment.x[2 * point + 1], reach)) return std::nullopt;
        }
      }
    } else if (const auto* image = std::get_if<ImageItem>(&item)) {
      const auto matrix = matrix_from(image->transform);
      for (int point = 0; point < 4; ++point) {
        if (!add(matrix, image->dest_x + ((point & 1) ? image->dest_w : 0.0f),
                 image->dest_y + ((point & 2) ? image->dest_h : 0.0f), 0.0f)) return std::nullopt;
      }
    }
  }
  if (!any || !std::isfinite(right - left) || !std::isfinite(bottom - top)) return std::nullopt;
  return render::Rect{left, top, right - left, bottom - top};
}

// Pushes one clip, inside the save() that gives its pop something to put back. The item's areas are
// already page DIP, so its own matrix is the identity; the rule is the item's, because a text area's
// glyph contours have to fill as the union of the same item's rectangles. Its own contours come
// first and the outlines of the areas it wrote as text after them -- both under one rule, the way
// both renderers this seam replaces built the mask -- so a clip made only of text is the ink of its
// letters rather than the empty region it would otherwise be. A clip whose contours are unusable
// goes on clipping: to what could be built, and to nothing when nothing could, because showing
// content a boundary was meant to keep out is the one answer a clip must never give.
void push_clip(render::Canvas& canvas, render::FontLibrary& fonts, const ClipItem& item) {
  render::Path region;
  region.set_fill_rule(item.even_odd ? render::FillRule::EvenOdd : render::FillRule::NonZero);
  if (all_finite(item.segs)) {
    add_transformed(item.segs, render::Matrix{}, region);
  }
  append_text_outlines(item.texts, fonts, region);
  canvas.save();
  canvas.clip_path(region);
}

void register_page_fonts(const DisplayList& list, render::FontLibrary& fonts) {
  for (std::size_t i = 0; i < list.embedded_fonts.size(); ++i) {
    const EmbeddedFont& font = list.embedded_fonts[i];
    static_cast<void>(fonts.register_embedded_font(font.bytes, font.family_name, i));
  }
}

}  // namespace

int count_degraded_text_runs(const DisplayList& list, render::FontLibrary& fonts) {
  register_page_fonts(list, fonts);
  int degraded = 0;
  const auto count = [&](const GlyphRunItem& run) {
    if (run_is_usable(run) && shape_run(run, fonts).degraded > 0) ++degraded;
  };
  for (const auto& item : list.items) {
    if (const auto* run = std::get_if<GlyphRunItem>(&item)) {
      count(*run);
    } else if (const auto* clip = std::get_if<ClipItem>(&item)) {
      for (const auto& clip_run : clip->texts) count(clip_run);
    }
  }
  return degraded;
}

std::size_t paint_page(const DisplayList& list, render::Device& device,
                       const PagePlacement& placement) {
  render::Canvas& canvas = device.canvas();

  // The page's one transform: the placement in document DIP, then the DIP-to-device-pixel scale.
  // The displacement is applied first, so the offset is zoomed with the page and lands at
  // `x_dip * scale * pixels_per_dip` device pixels, exactly as both backends place a page today.
  // It is set rather than composed onto whatever the target had, so one frame cannot inherit the
  // previous one's -- which is what a resized window and an offscreen export both rely on.
  const float scale = placement.scale * device.pixels_per_dip();
  const render::Matrix translate{1.0f, 0.0f, 0.0f, 1.0f, placement.x_dip, placement.y_dip};
  const render::Matrix device_scale{scale, 0.0f, 0.0f, scale, 0.0f, 0.0f};
  canvas.set_matrix(device_scale * translate);

  // The state the list leaves open, counted so an unbalanced list cannot leak into the next page.
  // A clip is undone with restore() and a layer with restore_layer(), so they are counted apart:
  // `group_ends` holds the index each open layer closes at, and an item_count that runs past the
  // end simply never reaches its index and is closed after the walk.
  std::size_t clip_depth = 0;
  std::vector<std::size_t> group_ends;
  std::size_t skipped = 0;

  // A page's own font files go in before any of its text: a run names one by its position in this
  // list, and the library is idempotent, so a repaint recognises the file it already holds instead
  // of parsing it again. A file no sink can read is remembered as unreadable there, which is what a
  // run naming it falls back from -- and counts.
  render::FontLibrary& fonts = device.fonts();
  register_page_fonts(list, fonts);

  for (std::size_t i = 0; i < list.items.size(); ++i) {
    while (!group_ends.empty() && group_ends.back() == i) {
      canvas.restore_layer();
      group_ends.pop_back();
    }

    const auto& item = list.items[i];
    if (const auto* run = std::get_if<GlyphRunItem>(&item)) {
      if (!draw_text_item(canvas, fonts, list, *run)) {
        ++skipped;
      }
    } else if (const auto* path = std::get_if<PathItem>(&item)) {
      if (!draw_path_item(canvas, list, *path)) {
        ++skipped;
      }
    } else if (const auto* picture = std::get_if<ImageItem>(&item)) {
      if (!draw_image_item(canvas, device.images(), list, *picture)) {
        ++skipped;
      }
    } else if (const auto* clip = std::get_if<ClipItem>(&item)) {
      push_clip(canvas, fonts, *clip);
      ++clip_depth;
    } else if (std::holds_alternative<ClipPopItem>(item)) {
      // A pop with nothing to pop is ignored rather than restoring past the page's own state.
      if (clip_depth > 0) {
        canvas.restore();
        --clip_depth;
      }
    } else if (const auto* group = std::get_if<OpacityGroup>(&item)) {
      // The group's alpha applies once to everything drawn into the layer, which is what an OFD
      // composite object means; the layer closes before the item its count ends at.
      const std::size_t end = i + 1 + (std::min)(group->item_count, list.items.size() - i - 1);
      const auto bounds = canvas.wants_layer_bounds() ? group_ink_bounds(list, i + 1, end) : std::nullopt;
      if (bounds) {
        canvas.save_layer(group->opacity, *bounds);
      } else {
        canvas.save_layer(group->opacity);
      }
      group_ends.push_back(end);
    }
  }

  // Hand the canvas back in the state the call found it, layers first and clips after, so neither
  // a layer nor a clip outlives the page that opened it.
  while (!group_ends.empty()) {
    canvas.restore_layer();
    group_ends.pop_back();
  }
  while (clip_depth > 0) {
    canvas.restore();
    --clip_depth;
  }
  return skipped;
}

}  // namespace ofd
