#include "ofd/layout.hpp"
#include "ofd/layout_internal.hpp"

#include <optional>

#include "ofd/display_list.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"

namespace ofd {
namespace {

// `Layer/@Type` decides the slot. `Custom` has no order of its own in the schema, so it paints
// where a Body layer would, in document order among them.
PaintOrder paint_order_of(schema::LayerType type) {
  switch (type) {
    case schema::LayerType::Background:
      return PaintOrder::Background;
    case schema::LayerType::Foreground:
      return PaintOrder::Foreground;
    case schema::LayerType::Body:
    case schema::LayerType::Custom:
      break;
  }
  return PaintOrder::Body;
}

}  // namespace

PaintOrder paint_order_of(schema::TemplateOrder order) {
  switch (order) {
    case schema::TemplateOrder::Background:
      return PaintOrder::Background;
    case schema::TemplateOrder::Foreground:
      return PaintOrder::Foreground;
    case schema::TemplateOrder::Body:
      break;
  }
  return PaintOrder::Body;
}

PagePainter::PagePainter(const LayoutInput& in, DisplayList& list)
    : fonts_(in, list), images_(in, list), list_(list), in_(in) {}

// Appends one page's layers in paint order, bracketing a clipped layer with its clip pair.
// `slot` selects the layers of one `Type`; no slot paints every layer in document order, which is
// what a template page's own content asks for (its layers keep their internal order).
void PagePainter::paint_page(const schema::Page& page, std::optional<PaintOrder> slot) {
  for (const schema::Layer& layer : page.layers) {
    if (slot && paint_order_of(layer.type) != *slot) {
      continue;
    }
    // A layer whose PageBlock carried a Boundary is bracketed by a clip pair, so a page
    // of several blocks nests them in paint order: the pop always follows the items the
    // push covers. A page block's box is written in the page's own space, so its frame is the
    // identity however deep the layers nest.
    if (layer.block_boundary) {
      list_.items.push_back(clip_item(*layer.block_boundary));
    }
    // A layer's own `DrawParam` is what its objects stroke and fill with when they name no pen
    // field of their own.
    paint_objects(layer.objects, Frame{}, object_draw_param(layer.draw_param, in_.res, nullptr), 0);
    if (layer.block_boundary) {
      list_.items.push_back(ClipPopItem{});
    }
  }
}

DisplayList layout_page(const LayoutInput& in) {
  DisplayList list;
  if (in.content == nullptr) {
    return list;
  }

  // 表 12: Content.xml states the page size in its own PhysicalBox; a page that writes none takes
  // its template's, and only when no template writes one does the size Document.xml declares
  // answer. Width and height are decided independently, and the first template in document order
  // with a positive entry for a dimension supplies that one.
  float width_mm = 0.0f;
  float height_mm = 0.0f;
  if (in.content->area) {
    width_mm = in.content->area->physical_box.w;
    height_mm = in.content->area->physical_box.h;
  }
  for (const TemplatePage& page : in.templates) {
    if (page.content == nullptr || !page.content->area) {
      continue;
    }
    if (!(width_mm > 0.0f)) {
      width_mm = page.content->area->physical_box.w;
    }
    if (!(height_mm > 0.0f)) {
      height_mm = page.content->area->physical_box.h;
    }
  }
  if (!(width_mm > 0.0f) && in.page != nullptr) {
    width_mm = in.page->width_mm;
  }
  if (!(height_mm > 0.0f) && in.page != nullptr) {
    height_mm = in.page->height_mm;
  }
  list.width_dip = mm_to_dip(width_mm);
  list.height_dip = mm_to_dip(height_mm);

  PagePainter painter(in, list);
  // A page is the area its `Area` declares: everything it draws -- every template and every layer --
  // is bracketed by that box, so a consumer that paints onto a surface larger than the page still
  // cuts at the page edge. A page whose box is not known pushes nothing: a malformed document must
  // not come out blank.
  const bool page_box_known = width_mm > 0.0f && height_mm > 0.0f;
  if (page_box_known) {
    list.items.push_back(clip_item(BBox{0.0f, 0.0f, width_mm, height_mm}, Frame{}));
  }
  // GB/T 33190-2016 图16: each slot is painted bottom to top -- the templates of the slot, then
  // the page's own layers of it. Background first, Foreground last, so a foreground template (a
  // stamp) or a foreground layer stays over the body however the document orders it.
  for (const PaintOrder slot : {PaintOrder::Background, PaintOrder::Body, PaintOrder::Foreground}) {
    for (const TemplatePage& template_page : in.templates) {
      if (template_page.slot != slot || template_page.content == nullptr) {
        continue;
      }
      if (template_page.resources != nullptr && template_page.resources != in.res) {
        LayoutInput scoped;
        scoped.res = template_page.resources;
        scoped.fetch_entry = in.fetch_entry;
        PagePainter template_painter(scoped, list);
        template_painter.paint_page(*template_page.content, std::nullopt);
      } else {
        painter.paint_page(*template_page.content, std::nullopt);
      }
    }
    painter.paint_page(*in.content, slot);
  }
  if (page_box_known) {
    list.items.push_back(ClipPopItem{});
  }
  return list;
}

}  // namespace ofd
