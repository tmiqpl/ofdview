#include "ofd/layout_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ofd/color.hpp"
#include "ofd/display_list.hpp"
#include "ofd/numbers.hpp"
#include "ofd/paint.hpp"
#include "ofd/path_data.hpp"
#include "ofd/resources.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"

namespace ofd {
namespace {

// The chain a document can write is short; the bound is what keeps two parameters that name each
// other from spinning.
constexpr int kMaxDrawParamHops = 32;

// One field along a draw parameter's `Relative` chain: the parameter's own value, then the one it
// stands on, and so on.
template <typename T>
std::optional<T> inherited_pen(const DrawParamRes* param, const ResourceSet* resources,
                               const std::optional<T> DrawParamRes::*field) {
  for (int hop = 0; param != nullptr && hop < kMaxDrawParamHops; ++hop) {
    if (const std::optional<T>& value = param->*field; value) {
      return value;
    }
    if (param->relative.empty() || resources == nullptr) {
      return std::nullopt;
    }
    const auto found = resources->draw_params.find(param->relative);
    param = found == resources->draw_params.end() ? nullptr : &found->second;
  }
  return std::nullopt;
}

// One of the two colours a paint parameter carries, following `Relative` to the parameter it
// stands on: a document that shares one colour between several pens writes the colour once, in
// the base.
std::optional<Paint> draw_param_paint(const DrawParamRes* param, const ResourceSet* resources,
                                      bool fill) {
  for (int hop = 0; param != nullptr && hop < kMaxDrawParamHops; ++hop) {
    const std::optional<Paint>& color = fill ? param->fill_color : param->stroke_color;
    if (color) {
      return color;
    }
    if (param->relative.empty() || resources == nullptr) {
      return std::nullopt;
    }
    const auto found = resources->draw_params.find(param->relative);
    param = found == resources->draw_params.end() ? nullptr : &found->second;
  }
  return std::nullopt;
}

// One CT_Color as a paint, in the colour space its `ColorSpace` names (表 26, 表 27). A colour
// space the tables do not hold is the colour's own scale, which is what a document that names
// none gets.
std::optional<Paint> paint_of(const std::optional<schema::CT_Color>& color,
                              const ResourceSet* resources) {
  if (!color) {
    return std::nullopt;
  }
  const ColorSpaceRes* const space =
      resources != nullptr && color->color_space ? resources->color_space(*color->color_space)
                                                 : nullptr;
  return paint_from_color(*color, space);
}

// A `DashPattern` a draw parameter carries, as the lengths it names in millimetres: the model
// keeps that one as the text of 表 34's attribute, while a unit's own pattern is already a list.
// A token that is not a number is skipped, so a damaged list still dashes the stroke with the
// lengths that parsed.
std::vector<float> dash_pattern_mm(std::string_view pattern) {
  std::vector<float> lengths;
  std::size_t index = 0;
  while (index < pattern.size()) {
    if (numbers::is_space(pattern[index]) || pattern[index] == ',') {
      ++index;
      continue;
    }
    std::size_t end = index;
    while (end < pattern.size() && !numbers::is_space(pattern[end]) && pattern[end] != ',') {
      ++end;
    }
    float value = 0.0f;
    if (parse_real(pattern.substr(index, end - index), value)) {
      lengths.push_back(value);
    }
    index = end;
  }
  return lengths;
}

}  // namespace

const DrawParamRes* object_draw_param(const std::optional<std::string>& id,
                                      const ResourceSet* resources,
                                      const DrawParamRes* inherited) {
  if (!id) {
    return inherited;
  }
  if (resources == nullptr) {
    return nullptr;
  }
  const auto found = resources->draw_params.find(*id);
  return found == resources->draw_params.end() ? nullptr : &found->second;
}

// 表 34's pen: the width, cap, join, miter limit, dash pattern and where it starts -- each from the
// object's own attribute, then from the draw parameter it names (along that parameter's `Relative`
// chain), then from the OFD default. The two colours are the object's own, else the parameter's,
// and unset when neither names one: whether the object paints with them at all is the object's own
// `Fill`/`Stroke`, and the ink of a unit that names no colour is the painter's own rule.
ResolvedPen resolved_pen(const schema::CT_GraphicUnit& unit,
                         const std::optional<schema::CT_Color>& stroke_color,
                         const std::optional<schema::CT_Color>& fill_color,
                         const DrawParamRes* inherited, const ResourceSet* resources) {
  const DrawParamRes* const param = object_draw_param(unit.draw_param, resources, inherited);
  ResolvedPen pen;
  pen.line_width_mm = unit.line_width.value_or(
      inherited_pen(param, resources, &DrawParamRes::line_width_mm).value_or(0.353f));
  pen.cap = unit.cap.value_or(
      inherited_pen(param, resources, &DrawParamRes::cap).value_or(CapStyle::Butt));
  pen.join = unit.join.value_or(
      inherited_pen(param, resources, &DrawParamRes::join).value_or(JoinStyle::Miter));
  pen.miter_limit = unit.miter_limit.value_or(
      inherited_pen(param, resources, &DrawParamRes::miter_limit).value_or(4.234f));
  pen.dash_offset_mm = unit.dash_offset.value_or(
      inherited_pen(param, resources, &DrawParamRes::dash_offset_mm).value_or(0.0f));
  if (unit.dash_pattern) {
    pen.dash_mm = *unit.dash_pattern;
  } else if (const std::optional<std::string> inherited_pattern =
                 inherited_pen(param, resources, &DrawParamRes::dash_pattern)) {
    pen.dash_mm = dash_pattern_mm(*inherited_pattern);
  }
  const std::optional<Paint> own_stroke = paint_of(stroke_color, resources);
  const std::optional<Paint> own_fill = paint_of(fill_color, resources);
  pen.stroke = own_stroke ? own_stroke : draw_param_paint(param, resources, false);
  pen.fill = own_fill ? own_fill : draw_param_paint(param, resources, true);
  return pen;
}

// The same product for a paint an object strokes or fills with, and for an image's opacity.
// `Alpha` belongs to the graphic unit, not to the colour: 表34 gives every unit the attribute.
std::uint32_t paint_word(const Paint& paint, int alpha) {
  Color color = paint.color;
  color.alpha *= static_cast<float>(alpha) / 255.0f;
  return to_bgra(color);
}

float object_opacity(int alpha) {
  return std::clamp(static_cast<float>(alpha) / 255.0f, 0.0f, 1.0f);
}

// One paint as the display list stores it: a solid colour, plus the index of the ramp it also
// carries in DisplayList::gradients (-1 when it is only the colour). The gradient's geometry
// is the object's own frame -- page millimetres from the object's Boundary origin -- so the
// Boundary is added and the CTM is not: a document writes a ramp that sweeps across the page,
// and every object painted with it takes its own slice of that one ramp.
//
// `alpha` is the object's own 0..1 `Alpha`, multiplied into the colour and into every stop of
// the ramp: a foreground watermark is the same paint, laid down this transparent.
int append_paint(DisplayList& list, const Paint& paint, const BBox& boundary, float alpha,
                 const Frame& frame) {
  if (!paint.gradient) {
    return -1;
  }
  const Gradient& source = *paint.gradient;
  GradientItem item;
  item.kind = source.kind == Gradient::Kind::Radial ? GradientItem::Kind::Radial
                                                   : GradientItem::Kind::Axial;
  // The ramp is written in the object's own millimetres, so the container's frame places it: a
  // composite that turns its children turns their ramps with them, and a scaled frame scales the
  // radii the same way it scales the picture.
  item.x0 = mm_to_dip(transform_x(frame, boundary.x + source.start_x, boundary.y + source.start_y));
  item.y0 = mm_to_dip(transform_y(frame, boundary.x + source.start_x, boundary.y + source.start_y));
  item.x1 = mm_to_dip(transform_x(frame, boundary.x + source.end_x, boundary.y + source.end_y));
  item.y1 = mm_to_dip(transform_y(frame, boundary.x + source.end_x, boundary.y + source.end_y));
  const float radius_scale = ctm_scale(frame);
  item.r0 = mm_to_dip(source.start_radius * radius_scale);
  item.r1 = mm_to_dip(source.end_radius * radius_scale);
  item.extend = source.extend;
  for (const GradientStop& stop : source.stops) {
    Color color = stop.color;
    color.alpha *= alpha;
    // A position that is not a number becomes 0 here, as the translator stores it, so the sort
    // below compares finite positions and stays a strict weak ordering.
    const float position = std::isfinite(stop.position) ? stop.position : 0.0f;
    item.stops.push_back(GradientStopItem{position, to_bgra(color)});
  }
  // Both rasterisers want the stops in order, and neither takes the same position twice: the
  // last stop written at a position wins, which keeps the reading a document's own order gives.
  std::stable_sort(item.stops.begin(), item.stops.end(),
                   [](const GradientStopItem& a, const GradientStopItem& b) {
                     return a.position < b.position;
                   });
  std::vector<GradientStopItem> collapsed;
  for (const GradientStopItem& stop : item.stops) {
    if (!collapsed.empty() && collapsed.back().position == stop.position) {
      collapsed.back() = stop;
      continue;
    }
    collapsed.push_back(stop);
  }
  item.stops = std::move(collapsed);
  list.gradients.push_back(std::move(item));
  return static_cast<int>(list.gradients.size()) - 1;
}

// The region a Boundary clips to, as segments in DIP: a rectangle in the container's own space, put
// on the page by `frame`. Inside a composite that turns its children the rectangle turns with
// them, which is why it is built as four corners rather than as two ranges. A page block's box is
// written in the page's own space, so the default frame -- the identity -- is what it asks for.
ClipItem clip_item(const BBox& box, const Frame& frame) {
  // A box is not normalised, so an inverted rectangle (negative width or height) is folded the
  // right way round here -- as the image placement does -- instead of clipping everything away.
  const float left = std::min(box.x, box.x + box.w);
  const float top = std::min(box.y, box.y + box.h);
  const float right = std::max(box.x, box.x + box.w);
  const float bottom = std::max(box.y, box.y + box.h);
  ClipItem clip;
  const float corners[4][2] = {{left, top}, {right, top}, {right, bottom}, {left, bottom}};
  for (int index = 0; index < 4; ++index) {
    const float x = transform_x(frame, corners[index][0], corners[index][1]);
    const float y = transform_y(frame, corners[index][0], corners[index][1]);
    clip.segs.push_back(PathSeg{index == 0 ? PathSeg::Kind::MoveTo : PathSeg::Kind::LineTo,
                                {mm_to_dip(x), mm_to_dip(y)}});
  }
  clip.segs.push_back(PathSeg{PathSeg::Kind::Close, {}});
  return clip;
}

// The geometry one area of an `ofd:Clip` adds to its clip's region, in page DIP: a path area's path,
// or a text area's glyph outlines. `paint_clip` merges every area of a clip into one item, so one
// winding rule fills all of them -- the union, unless the area wrote `Rule="Even-Odd"`.
std::optional<ClipItem> PagePainter::clip_area_item(const schema::ClipArea& area,
                                                    const Frame& frame) {
  ClipItem clip;
  bool even_odd = true;
  // A `Clip`'s area is a graphic unit like any other, so one the document marks invisible cuts
  // nothing: the region is the union of the areas that are visible. This is the same `Visible` the
  // painters honour for an object, applied to the area's own path or text.
  if (const auto* path = std::get_if<schema::PathObject>(&area.content)) {
    if (!path->visible) {
      return std::nullopt;
    }
  } else if (const auto* text = std::get_if<schema::CT_Text>(&area.content)) {
    if (!text->visible) {
      return std::nullopt;
    }
  }
  if (const auto* path = std::get_if<schema::PathObject>(&area.content)) {
    std::vector<PathSeg> segs = parse_path_data(path->abbreviated_data);
    if (!segs.empty()) {
      // The path is drawn where its own numbers put it: a clip is authored inside the object it
      // cuts, in the area's own millimetres, and its Boundary is the extent those numbers
      // describe -- not a box to stretch them into. Scaling the geometry into the Boundary turned
      // a 43 mm ellipse written across an 80 mm area into the whole area, which is what a clipped
      // picture looked like next to a reader that draws it as written.
      //
      // Its Boundary's corner is another matter: 8.1.4 has every unit placed by its own Boundary,
      // so the corner moves the numbers and the box's size still does not scale them. A converter
      // writes the page box as a 907 x 680 rectangle whose corner is the line's first x, and relies
      // on that move; without it the region sat a page's width to the left of what it cuts.
      //
      // The `Path` an area holds is a graphic unit like any other (表 35 extends 表 34), so its own
      // CTM turns its numbers inside the area. The area's own CTM then places the area, which is
      // the frame `paint_clip` hands down -- one turn each, not two of the same one.
      const Matrix area_ctm = path->ctm.value_or(Matrix{});
      const float origin_x = path->has_boundary ? path->boundary.x : 0.0f;
      const float origin_y = path->has_boundary ? path->boundary.y : 0.0f;
      even_odd = even_odd && path->rule == schema::FillRule::EvenOdd;
      for (PathSeg seg : segs) {
        // Close carries no coordinates; the other segments carry one point or, for a cubic, its
        // two control points and its end point.
        const std::size_t values = seg.kind == PathSeg::Kind::CubicTo  ? std::size_t{6}
                                   : seg.kind == PathSeg::Kind::Close ? std::size_t{0}
                                                                      : std::size_t{2};
        for (std::size_t index = 0; index + 1 < values; index += 2) {
          const float placed_x =
              transform_x(area_ctm, seg.x[index], seg.x[index + 1]) + origin_x;
          const float placed_y =
              transform_y(area_ctm, seg.x[index], seg.x[index + 1]) + origin_y;
          // What is left is the area's place: its own CTM (the one `paint_clip` chose for it) and
          // the Boundary that put it in the object's space, carried by `frame`. A turned group
          // turns its clip with it.
          seg.x[index] = mm_to_dip(transform_x(frame, placed_x, placed_y));
          seg.x[index + 1] = mm_to_dip(transform_y(frame, placed_x, placed_y));
        }
        clip.segs.push_back(seg);
      }
    }
  } else if (const auto* text = std::get_if<schema::CT_Text>(&area.content)) {
    // A text area is a text object whose glyph outlines are the region: it is laid out exactly as
    // painted text is, so the outline cuts where the letters are. Its size, scale and directions
    // are the raw values the document wrote -- a text clip with no `Size` is a zero-size region --
    // where painted text takes the standard's defaults, and it strokes and fills with nothing: a
    // region is never painted, and the pen a clip area declares is not the one that cuts it.
    DisplayList runs;
    add_text_runs(*text,
                  TextNorm{text->size, text->hscale, text->char_direction},
                  ResolvedPen{}, fonts_, runs, frame);
    for (auto& item : runs.items) {
      if (auto* run = std::get_if<GlyphRunItem>(&item)) {
        clip.texts.push_back(std::move(*run));
      }
    }
  }
  if (clip.segs.empty() && clip.texts.empty()) {
    return std::nullopt;
  }
  // A union of overlapping contours is what a winding rule fills; even-odd would punch the overlap
  // out, which is the shape a document writes for a ring, so one path area keeps its own rule.
  clip.even_odd = even_odd && clip.texts.empty() && clip.segs.size() > 0;
  return clip;
}

// 8.4: the areas of one `ofd:Clip` are one region, so every area's geometry joins the one item the
// object is cut to. Pushing an item per area would make the renderers intersect the nested clips
// instead, and two areas that do not overlap would then clip the object away entirely. One winding
// rule fills all the contours as their union, except that an even-odd area keeps its rule only when
// every area agrees -- what the deleted `clips_of` computed. A page block's Boundary is a
// `ClipItem` of its own, pushed by `paint_page`.
void PagePainter::paint_clip(const schema::CT_Clip& clip, const Frame& container,
                             const BBox& boundary, const std::optional<Matrix>& object_ctm) {
  std::optional<ClipItem> region;
  for (const schema::ClipArea& area : clip.areas) {
    // 8.1.4 and 表 33: the clip's data is in the object's space already, and an area's CTM is a
    // further turn of the numbers the area holds -- the object's CTM turns the object's own content
    // and has no business with the region it is cut to. Stacked, a document whose area CTM carries
    // the same points-to-millimetres factor its objects do gets its region shrunk by that factor
    // twice over, and moved off what it cuts.
    //
    // A generator that writes no area CTM is one whose area numbers live in the same space as the
    // object's own numbers -- the reading those clips were authored under, which the object's CTM
    // is what places. That fallback is compatibility, not the standard's own reading.
    const Frame frame =
        compose(container, object_frame(boundary, area.ctm ? area.ctm : object_ctm));
    std::optional<ClipItem> item = clip_area_item(area, frame);
    if (!item) {
      continue;
    }
    if (!region) {
      region = std::move(*item);
      continue;
    }
    region->even_odd = region->even_odd && item->even_odd;
    region->segs.insert(region->segs.end(), std::make_move_iterator(item->segs.begin()),
                        std::make_move_iterator(item->segs.end()));
    region->texts.insert(region->texts.end(), std::make_move_iterator(item->texts.begin()),
                         std::make_move_iterator(item->texts.end()));
  }
  if (region) {
    list_.items.push_back(std::move(*region));
  }
}

}  // namespace ofd
