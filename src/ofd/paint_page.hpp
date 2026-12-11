#pragma once

// The one place a display list becomes drawing calls. Everything OFD means -- a path's CTM baked
// into its points, a stroke width and a dash pattern scaled by the square root of a determinant, a
// clip that may be left open, a composite object's alpha applied to its children once -- is
// resolved here, so the render layer below only ever sees a Canvas, a Device and page DIP.
//
// This is the seam the whole layer exists for: src/ofd stays free of Windows headers and keeps the
// business rules, src/render stays free of OFD vocabulary. A new sink is a Device and nothing else.

#include <cstddef>

#include "ofd/display_list.hpp"
#include "render/device.hpp"

namespace ofd {

// One page of a frame: where its top-left goes and how much it is scaled.
//
// It lives here, beside the translator, because it is a business placement -- a page of the
// document at a zoom -- and not a property of any rasteriser. It moves out of render/backend.hpp,
// so the control, the export and (later) printing place pages the same way.
struct PagePlacement {
  // The laid-out page. A null list paints nothing, so a caller may keep a slot for a page it
  // failed to lay out and still paint the pages around it.
  const DisplayList* list{nullptr};
  // Where the page's top-left goes, in the document's DIP: the units `scale` is a ratio of, so it
  // is drawn at `x_dip * scale * pixels_per_dip` device pixels -- the same transform the page's
  // own coordinates get -- and pages keep their relative placement at every DPI.
  float x_dip{0.0f};
  float y_dip{0.0f};
  // The page's zoom in DIP-to-DIP terms; the device supplies the DIP-to-pixel part.
  float scale{1.0f};
};

// Paints one page into `device`: sets the page's matrix once, then walks the list's items in paint
// order and hands each one to the canvas as primitives in page DIP. The page's embedded font files
// are registered with the device's font library first, so a run can name one by its position.
//
// The returned count is how many items this translator drew nothing for -- a glyph run no face can
// draw, a path that paints nothing, an image whose bytes or mask the sink cannot use, or a
// coordinate or matrix no rasteriser should see -- which is a diagnosis, not a failure: a document
// oddity never costs the page. Only the sink's own device-level failure is thrown (RenderError).
//
// `placement.list` is not read; it is the frame's slot, and the caller passes the same page here
// because a layout that produced a placement may still have produced no list.
std::size_t paint_page(const DisplayList& list, render::Device& device,
                       const PagePlacement& placement);

// Resolve the page's fonts without drawing so its API report describes actual substitutes.
int count_degraded_text_runs(const DisplayList& list, render::FontLibrary& fonts);

}  // namespace ofd
