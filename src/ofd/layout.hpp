#pragma once

// The layout pass: the schema's page model in millimetres plus the resource tables become the
// platform-independent display list in DIPs that a renderer draws.
//
// Everything a page draws is laid out here: each OFD TextCode becomes one glyph run at its
// transformed origin with its font resolved and its embedded file loaded, each PathObject
// becomes a path item with its `AbbreviatedData` parsed into segments, each ImageObject a placed
// destination rectangle whose image file is read out of the package, and a layer that a
// PageBlock clips is bracketed by a ClipItem/ClipPopItem pair -- as is a unit's own Boundary and
// the page's own `Area`. Colours are packed, dash and stroke lengths converted, and every image
// resource the page references collected once into DisplayList::images.
//
// Matrices: only object CTMs exist in the model. An OFD 1.x PageBlock carries a Boundary
// (the clip, modelled as Layer::block_boundary) and a Layer carries no transform at all, so a
// text object's own CTM is the only matrix composed here. A text run folds that CTM's
// translation and uniform scale into its origin and size and leaves only the residual
// rotation or shear in GlyphRunItem::transform; a path's points stay in the object's own
// space, so PathItem::transform carries the whole CTM, its translation converted to DIP.
// An object's Boundary is the translation that places it on the page and the box it is shown
// in: a text code's coordinates and a path's points are measured from it, and what the unit
// draws beyond it is cut. A unit that wrote no box is unbounded, and one whose box has no area
// draws nothing. An image is the one object whose
// Boundary can also carry its size -- when the CTM's linear part is the identity the
// picture fills the Boundary -- while a scaled CTM draws the object's unit square instead.
// See ImageItem for the pair of placements.

#include <cstddef>
#include <functional>
#include <string_view>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd/resources.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"

namespace ofd {

// One of a page's template pages, and the slot it paints in. `ZOrder` decides the slot, and
// templates of one slot paint in the order the page references them.
struct TemplatePage {
  const schema::Page* content{nullptr};
  PaintOrder slot{PaintOrder::Background};
  const ResourceSet* resources{nullptr};
};

// 表 12's `ZOrder` as the slot it paints in. `Background` is the default for an absent attribute,
// so a reference the schema read without one paints under the page.
PaintOrder paint_order_of(schema::TemplateOrder order);

// Everything layout_page() reads. `content` is the page's parsed Content.xml; `templates` are its
// template pages in the document order the `Template` references appear, each painting directly
// under the layers of the same slot -- GB/T 33190-2016's 图16 order: background template,
// background layers, body template, body layers, foreground template, foreground layers. The page
// size is the page's own `Area/PhysicalBox`, else the first template in document order that
// writes one (per dimension), else `page`'s Document.xml PageArea. A null `content` lays out an
// empty page, and a null `page` costs only that last fallback. `res` resolves Font, MultiMedia and
// DrawParam references and may be null when the document declares no resources. `fetch_entry`
// reads one package entry by name -- Package::read_entry_cached in the control, which keeps the
// bytes for the next layout of the same page -- to load each embedded font and each image file the
// page references.
struct LayoutInput {
  const schema::Page* content{nullptr};
  std::vector<TemplatePage> templates;
  const PageInfo* page{nullptr};
  const ResourceSet* res{nullptr};
  std::function<std::vector<std::byte>(std::string_view)> fetch_entry;
};

// Lays out one page. Never throws: an unresolvable font resource, an embedded font file
// the package does not ship, an image file it does not ship, and an exception of any kind
// from `fetch_entry` all degrade the affected item -- text falls back to a system font and
// is counted in DisplayList::degraded_font_count, an image request keeps empty bytes --
// and the rest of the page still lays out.
DisplayList layout_page(const LayoutInput& in);

}  // namespace ofd
