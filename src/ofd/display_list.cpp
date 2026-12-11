#include "ofd/display_list.hpp"

#include <utility>
#include <variant>

namespace ofd {
namespace {

// The matrix a page's seal is placed with: scale about the origin, then translate. Row
// vectors, so composing it on the right of an item's matrix applies the item's own
// transform first and this one after it -- exactly "draw the seal, then move it onto the
// stamp".
struct Placement {
  float scale{1.0f};
  float dx{0.0f};
  float dy{0.0f};

  float map_x(float x) const { return scale * x + dx; }
  float map_y(float y) const { return scale * y + dy; }

  // `m` maps the item's own space to the page; the result maps it to the placed page.
  void compose(float m[6]) const {
    m[0] = scale * m[0];
    m[1] = scale * m[1];
    m[2] = scale * m[2];
    m[3] = scale * m[3];
    m[4] = map_x(m[4]);
    m[5] = map_y(m[5]);
  }
};

// Moves one run onto the page the caller is appending to, including the indexes it carries into
// the target's own font and ramp tables.
void place_run(GlyphRunItem& run, const Placement& place, int font_base, int gradient_base) {
  run.origin_x = place.map_x(run.origin_x);
  run.origin_y = place.map_y(run.origin_y);
  run.size_dip *= place.scale;
  // Glyph transforms retain the original residual linear transform; the new scale is in the
  // em size and placement, so the pen lengths must grow with it as well.
  run.stroke_width_dip *= place.scale;
  for (float& length : run.dash) {
    length *= place.scale;
  }
  run.dash_offset_dip *= place.scale;
  for (float& advance : run.advances_dip) {
    advance *= place.scale;
  }
  for (float& offset : run.offsets_y_dip) {
    offset *= place.scale;
  }
  if (run.embedded_font >= 0) {
    run.embedded_font += font_base;
  }
  if (run.gradient >= 0) {
    run.gradient += gradient_base;
  }
}

void append_glyphs(DisplayList& target, GlyphRunItem run, const Placement& place,
                   int font_base, int gradient_base) {
  place_run(run, place, font_base, gradient_base);
  target.items.emplace_back(std::move(run));
}

void append_path(DisplayList& target, PathItem path, const Placement& place, int gradient_base) {
  // The painter scales the local pen lengths by this composed transform, so do not scale
  // the same lengths here as well.
  place.compose(path.transform);
  if (path.fill_gradient >= 0) {
    path.fill_gradient += gradient_base;
  }
  if (path.stroke_gradient >= 0) {
    path.stroke_gradient += gradient_base;
  }
  target.items.emplace_back(std::move(path));
}

// A ramp a placed page brought with it: its geometry is page DIP like everything else the
// display list holds, so the placement scales it like a coordinate.
GradientItem placed_gradient(GradientItem gradient, const Placement& place) {
  gradient.x0 = place.map_x(gradient.x0);
  gradient.y0 = place.map_y(gradient.y0);
  gradient.x1 = place.map_x(gradient.x1);
  gradient.y1 = place.map_y(gradient.y1);
  gradient.r0 *= place.scale;
  gradient.r1 *= place.scale;
  return gradient;
}

void append_image(DisplayList& target, ImageItem image, const Placement& place, int image_base) {
  // The renderer draws the destination rectangle under the item's matrix, so the placement goes
  // into that matrix and the rectangle is left alone: mapping both would move the picture twice,
  // once in the rectangle and once through the matrix.
  place.compose(image.transform);
  if (image.image_index >= 0) {
    image.image_index += image_base;
  }
  if (image.mask_index >= 0) {
    image.mask_index += image_base;
  }
  target.items.emplace_back(std::move(image));
}

void append_clip(DisplayList& target, ClipItem clip, const Placement& place, int font_base,
                 int gradient_base) {
  for (PathSeg& seg : clip.segs) {
    // Close carries no coordinates; the other segments carry one point or, for a cubic, its
    // two control points and its end point.
    const std::size_t values = seg.kind == PathSeg::Kind::CubicTo  ? std::size_t{6}
                               : seg.kind == PathSeg::Kind::Close ? std::size_t{0}
                                                                  : std::size_t{2};
    for (std::size_t index = 0; index + 1 < values; index += 2) {
      seg.x[index] = place.map_x(seg.x[index]);
      seg.x[index + 1] = place.map_y(seg.x[index + 1]);
    }
  }
  // A text area's glyphs are placed like any other run: its origin, size and advances move with the
  // page it came from.
  for (GlyphRunItem& run : clip.texts) {
    place_run(run, place, font_base, gradient_base);
  }
  target.items.emplace_back(std::move(clip));
}

}  // namespace

void append_transformed(DisplayList& target, const DisplayList& source, float scale, float dx_dip,
                        float dy_dip) {
  const Placement place{scale, dx_dip, dy_dip};
  const auto font_base = static_cast<int>(target.embedded_fonts.size());
  const auto image_base = static_cast<int>(target.images.size());
  const auto gradient_base = static_cast<int>(target.gradients.size());

  // The appended items reference the images, fonts and gradients they brought with them, so
  // those are copied across first, before any item that indexes them.
  target.images.insert(target.images.end(), source.images.begin(), source.images.end());
  target.embedded_fonts.insert(target.embedded_fonts.end(), source.embedded_fonts.begin(),
                               source.embedded_fonts.end());
  for (const GradientItem& gradient : source.gradients) {
    target.gradients.push_back(placed_gradient(gradient, place));
  }
  target.degraded_font_count += source.degraded_font_count;
  target.resource_limit_reached = target.resource_limit_reached || source.resource_limit_reached;

  for (const auto& item : source.items) {
    if (const auto* run = std::get_if<GlyphRunItem>(&item)) {
      append_glyphs(target, *run, place, font_base, gradient_base);
    } else if (const auto* path = std::get_if<PathItem>(&item)) {
      append_path(target, *path, place, gradient_base);
    } else if (const auto* image = std::get_if<ImageItem>(&item)) {
      append_image(target, *image, place, image_base);
    } else if (const auto* clip = std::get_if<ClipItem>(&item)) {
      append_clip(target, *clip, place, font_base, gradient_base);
    } else if (const auto* group = std::get_if<OpacityGroup>(&item)) {
      target.items.emplace_back(*group);
    } else {
      target.items.emplace_back(ClipPopItem{});
    }
  }
}

}  // namespace ofd
