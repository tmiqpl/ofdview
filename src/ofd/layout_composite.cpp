#include "ofd/layout_internal.hpp"

#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd/resources.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"

namespace ofd {
namespace {

// One object's clips and its own box, whichever kind it is -- a composite included, since a group is
// a graphic unit like any other and 表 34 gives it the same three attributes. A page block is the
// one object that is not a unit: it only groups, so it answers none of them.
const std::vector<schema::CT_Clip>& object_clips(const schema::PageObject& object) {
  static const std::vector<schema::CT_Clip> kNone;
  if (const auto* text = std::get_if<schema::TextObject>(&object)) {
    return text->clips;
  }
  if (const auto* path = std::get_if<schema::PathObject>(&object)) {
    return path->clips;
  }
  if (const auto* image = std::get_if<schema::ImageObject>(&object)) {
    return image->clips;
  }
  if (const auto* composite = std::get_if<std::shared_ptr<schema::CompositeObject>>(&object)) {
    return *composite == nullptr ? kNone : (*composite)->clips;
  }
  return kNone;
}

const BBox& object_boundary(const schema::PageObject& object) {
  static const BBox kNone;
  if (const auto* text = std::get_if<schema::TextObject>(&object)) {
    return text->boundary;
  }
  if (const auto* path = std::get_if<schema::PathObject>(&object)) {
    return path->boundary;
  }
  if (const auto* image = std::get_if<schema::ImageObject>(&object)) {
    return image->boundary;
  }
  if (const auto* composite = std::get_if<std::shared_ptr<schema::CompositeObject>>(&object)) {
    return *composite == nullptr ? kNone : (*composite)->boundary;
  }
  return kNone;
}

std::optional<Matrix> object_ctm(const schema::PageObject& object) {
  if (const auto* text = std::get_if<schema::TextObject>(&object)) {
    return text->ctm;
  }
  if (const auto* path = std::get_if<schema::PathObject>(&object)) {
    return path->ctm;
  }
  if (const auto* image = std::get_if<schema::ImageObject>(&object)) {
    return image->ctm;
  }
  if (const auto* composite = std::get_if<std::shared_ptr<schema::CompositeObject>>(&object)) {
    return *composite == nullptr ? std::nullopt : (*composite)->ctm;
  }
  return std::nullopt;
}

bool object_has_boundary(const schema::PageObject& object) {
  if (const auto* text = std::get_if<schema::TextObject>(&object)) {
    return text->has_boundary;
  }
  if (const auto* path = std::get_if<schema::PathObject>(&object)) {
    return path->has_boundary;
  }
  if (const auto* image = std::get_if<schema::ImageObject>(&object)) {
    return image->has_boundary;
  }
  if (const auto* composite = std::get_if<std::shared_ptr<schema::CompositeObject>>(&object)) {
    return *composite != nullptr && (*composite)->has_boundary;
  }
  return false;
}

// `Visible` (表 34) is the document's own "do not show this": a unit that writes it false costs
// nothing. A page block has no such attribute and always groups.
bool object_visible(const schema::PageObject& object) {
  if (const auto* text = std::get_if<schema::TextObject>(&object)) {
    return text->visible;
  }
  if (const auto* path = std::get_if<schema::PathObject>(&object)) {
    return path->visible;
  }
  if (const auto* image = std::get_if<schema::ImageObject>(&object)) {
    return image->visible;
  }
  if (const auto* composite = std::get_if<std::shared_ptr<schema::CompositeObject>>(&object)) {
    return *composite != nullptr && (*composite)->visible;
  }
  return true;
}

// Whether a clip region covers the page: a Boundary that does is the page's own box written
// again, and the page's bracket already cuts there. Only a region that is still an axis-aligned
// rectangle on the page can be judged by its corners -- a box a composite turned is a quad, and
// the rectangle that holds it can cover the page while the region itself does not -- and a page
// whose box is not known pushes no bracket at all, so nothing is skipped for one.
bool covers_page(const DisplayList& list, const ClipItem& clip) {
  if (!(list.width_dip > 0.0f) || !(list.height_dip > 0.0f) || !clip.texts.empty()) {
    return false;
  }
  float x[4] = {};
  float y[4] = {};
  std::size_t corners = 0;
  for (const PathSeg& seg : clip.segs) {
    if (seg.kind == PathSeg::Kind::Close) {
      continue;
    }
    if ((seg.kind != PathSeg::Kind::MoveTo && seg.kind != PathSeg::Kind::LineTo) || corners == 4 ||
        !std::isfinite(seg.x[0]) || !std::isfinite(seg.x[1])) {
      return false;
    }
    x[corners] = seg.x[0];
    y[corners] = seg.x[1];
    ++corners;
  }
  if (corners != 4) {
    return false;
  }
  float left = x[0];
  float right = x[0];
  float top = y[0];
  float bottom = y[0];
  for (std::size_t index = 1; index < 4; ++index) {
    left = x[index] < left ? x[index] : left;
    right = x[index] > right ? x[index] : right;
    top = y[index] < top ? y[index] : top;
    bottom = y[index] > bottom ? y[index] : bottom;
  }
  if (!(right > left) || !(bottom > top)) {
    return false;
  }
  bool corner_seen[2][2] = {};
  for (std::size_t index = 0; index < 4; ++index) {
    if ((x[index] != left && x[index] != right) || (y[index] != top && y[index] != bottom)) {
      return false;  // off the box: a turned or sheared region, not a rectangle
    }
    const bool at_right = x[index] == right;
    const bool at_bottom = y[index] == bottom;
    if (corner_seen[at_bottom ? 1 : 0][at_right ? 1 : 0]) {
      return false;
    }
    corner_seen[at_bottom ? 1 : 0][at_right ? 1 : 0] = true;
  }
  return left <= 0.0f && top <= 0.0f && right >= list.width_dip && bottom >= list.height_dip;
}

}  // namespace

void PagePainter::paint_objects(const std::vector<schema::PageObject>& objects, const Frame& frame,
                                const DrawParamRes* inherited, int depth) {
  constexpr std::size_t kMaxObjectVisits = 250000;
  for (const schema::PageObject& object : objects) {
    if (list_.resource_limit_reached || visited_objects_ >= kMaxObjectVisits) {
      list_.resource_limit_reached = true;
      break;
    }
    ++visited_objects_;
    paint_object(object, frame, inherited, depth);
  }
}

// Paints one object in the frame of the container that holds it: its own box and clips bracket it,
// and its coordinates are read in that container's space. A page block recurses into the objects it
// groups, in the same frame; a composite paints its children in the frame its own Boundary and CTM
// make, which is how a group of groups composes.
void PagePainter::paint_object(const schema::PageObject& object, const Frame& frame,
                               const DrawParamRes* inherited, int depth) {
  if (!object_visible(object)) {
    return;
  }
  const BBox& boundary = object_boundary(object);
  // A Boundary is the area a unit is shown in: what the unit draws beyond its own box is not part of
  // it, so the unit is bracketed by one clip over that box. The box is written in the container's
  // space, which is what places the clip; the unit's own `Clips` then nest inside it, in the unit's
  // space, and the two regions intersect.
  //
  // The cut is deliberate, and it costs what a cut costs: a stroke drawn along a path's own bounding
  // rectangle loses the half of its width that lies outside, and a figure whose parts straddle its
  // box loses them at the edge.
  //
  // A box with no width or no height is the one box that shows nothing at all: a sample carries such
  // a text object as a trap for readers that place it by its TextCode alone, and the reference render
  // of that page has no ink there. The attribute is optional, and a unit the file left it off draws
  // to its own edge.
  if (object_has_boundary(object) && (boundary.w <= 0.0f || boundary.h <= 0.0f)) {
    return;
  }
  const std::size_t first_item = list_.items.size();
  if (object_has_boundary(object)) {
    ClipItem box = clip_item(boundary, frame);
    // A box that covers the page cuts nothing: every item on a page is already inside the page's
    // own bracket, so this cut can only be a no-op -- and it is not free. A converted page writes
    // its page box as the Boundary of every glyph on it, and a backend that clips with a layer pays
    // a mask the size of the page for each one, which is what drove a 4300-glyph page past the
    // address space of a 32-bit process.
    if (!covers_page(list_, box)) {
      list_.items.push_back(std::move(box));
    }
  }
  // An object's own `Clips` are written in its own space, and each area's own CTM turns the numbers
  // that area holds -- the object's CTM is no part of that, so the two are handed down separately
  // (8.1.4, 表 33). Each clip is one region (8.4), so it reaches the list as one push, and every
  // push is popped after the object.
  const std::optional<Matrix> ctm = object_ctm(object);
  for (const schema::CT_Clip& clip : object_clips(object)) {
    paint_clip(clip, frame, boundary, ctm);
  }
  const std::size_t pushed = list_.items.size() - first_item;
  if (const auto* text = std::get_if<schema::TextObject>(&object)) {
    paint_text(*text, frame, inherited);
  } else if (const auto* path = std::get_if<schema::PathObject>(&object)) {
    paint_path(*path, frame, inherited);
  } else if (const auto* image = std::get_if<schema::ImageObject>(&object)) {
    paint_image(*image, frame);
  } else if (const auto* block = std::get_if<std::shared_ptr<schema::PageBlock>>(&object)) {
    // CT_Layer extends CT_PageBlock: a block inside a layer holds the layer's own objects, in
    // document order. A block only groups -- it clips nothing.
    if (*block != nullptr && before_limit(depth)) {
      paint_objects((*block)->objects, frame, inherited, depth + 1);
    }
  } else if (const auto* composite =
                 std::get_if<std::shared_ptr<schema::CompositeObject>>(&object)) {
    if (*composite != nullptr) {
      paint_composite(**composite, frame, inherited, depth);
    }
  }
  for (std::size_t pop = 0; pop < pushed; ++pop) {
    list_.items.push_back(ClipPopItem{});
  }
}

// A group's content: the objects it holds inline when the document wrote them, and otherwise the
// objects of the `CompositeGraphicUnit` its `ResourceID` names (表 49). The children's coordinates
// are the group's own, so they are painted in the frame its Boundary and CTM make; the group's own
// `DrawParam` is what they stroke and fill with when they name no pen field.
void PagePainter::paint_composite(const schema::CompositeObject& composite, const Frame& frame,
                                  const DrawParamRes* inherited, int depth) {
  if (composite.alpha == 0 || !before_limit(depth)) {
    return;
  }
  const std::size_t first = list_.items.size();
  if (composite.alpha < 255) {
    list_.items.emplace_back(OpacityGroup{object_opacity(composite.alpha), 0});
  }
  const Frame inner = compose(frame, object_frame(composite.boundary, composite.ctm));
  const DrawParamRes* const child_inherited =
      object_draw_param(composite.draw_param, in_.res, inherited);
  if (!composite.inline_objects.empty()) {
    paint_objects(composite.inline_objects, inner, child_inherited, depth + 1);
  } else if (composite.resource_id && in_.res != nullptr) {
    if (const CompositeUnitRes* const unit = in_.res->composite_unit(*composite.resource_id)) {
      paint_objects(unit->objects, inner, child_inherited, depth + 1);
    }
  }
  if (composite.alpha < 255) {
    std::get<OpacityGroup>(list_.items[first]).item_count = list_.items.size() - first - 1;
  }
}

}  // namespace ofd
