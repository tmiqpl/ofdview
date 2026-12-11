#pragma once

// One open document with no window behind it: the package, the resources and the seals read from
// it, the rasteriser its pages are drawn with, and the pages laid out so far.
//
// This is what the document API hands out as ofd_doc. The control keeps its own model
// (src/view/view_core.hpp) because a window, a scroll position, a fit mode and a zoom are a
// control's and none of them is a document's; what the two share is the page path, in
// ofd/page_layout.hpp, so a page laid out here is the page the control lays out.

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "doc/outline_index.hpp"
#include "ofd/page_layout.hpp"
#include "ofd/package.hpp"
#include "ofd/resources.hpp"
#include "render/backend.hpp"
#include "ofdview/ofd_doc.h"

namespace ofd::doc {

// The file could not be read at all -- absent, not a file, no access, truncated on the way in.
// Kept apart from PackageError, which means the bytes were read and are not a package, because the
// C API reports the two with different statuses.
struct DocOpenError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// One page drawn into: `height` rows of `width` pixels, four bytes each, rows `stride` bytes
// apart. The caller owns the pixels.
struct Surface {
  std::uint8_t* pixels{nullptr};
  int width{0};
  int height{0};
  int stride{0};
};

// One open document: its package, resources, seals, laid-out pages and outline. It belongs to the
// thread that made it, and so do its pages.
//
// It owns no rasteriser. Laying a page out needs none -- a display list is the model's product --
// and the device state a rasteriser brings belongs to whoever draws: the C API's document handle on
// one side, the control on the other. `render_page_to_surface` therefore takes the backend it draws with.
class DocCore {
 public:
  // `path` is UTF-16. Throws DocOpenError when the file cannot be read and PackageError when it is
  // not a package.
  static std::unique_ptr<DocCore> open_path(const std::wstring& path);
  // The bytes are the whole file. Throws the same two failures a package can be.
  static std::unique_ptr<DocCore> open_memory(std::vector<std::byte> bytes);

  DocCore(const DocCore&) = delete;
  DocCore& operator=(const DocCore&) = delete;
  ~DocCore();

  int page_count() const noexcept;
  // The package the document was read from. Handed out for what only a test reads of it -- the
  // entry cache and what it extracted -- and never parsed through again.
  const Package& package() const noexcept { return package_; }
  // How many pages this document has laid out since it opened. Nothing draws differently for it: it
  // is the one number that says whether a page handle reused the layout it opened with instead of
  // asking the document for the page again.
  int layout_count() const noexcept { return layout_count_; }

  // The document's outline, read once when the document opened: one linked node per entry, in
  // document order, with every entry's page and destination resolved. Nothing lays a page out for
  // it and nothing about it changes afterwards, which is why the C API hands out pointers into it
  // rather than copies -- they are valid until the document is closed.
  int outline_count() const noexcept { return outline_.count(); }
  const ofd_outline_info* outline_first() const noexcept { return outline_.first(); }
  // The entry `index` in document order, or null when there is no such entry.
  const ofd_outline_info* outline_at(int index) const noexcept;

  // The page's laid-out size in points, 1/72 inch: the box its own content was measured with,
  // which beats the `PageArea` Document.xml declares. Lays the page out if it is not laid out
  // yet. Throws PackageError when the page cannot be read.
  void page_size_pt(int index0, double* width_pt, double* height_pt);

  // The laid-out page, from the cache when it is there. `report`, when it is not null, receives
  // the page's one message -- what the control raises as an OFD_EVENT_ERROR for it -- and an empty
  // string when there is nothing to say. The reference is valid until the next page is laid out.
  // The report is the page's whole message: what the schema layer could not read as the standard
  // writes it, and the text that fell back to a system font, in the words the control raises for
  // the same page.
  // `laid_out_now`, when it is not null, says whether this call laid the page out (true) or
  // answered from the cache (false): the control raises a page's report only for a fresh layout,
  // which is what makes it one report per page rather than one per frame.
  const DisplayList& borrow_page_display_list(int index0, std::string* report = nullptr,
                                              bool* laid_out_now = nullptr);
  // A stable immutable page for a frame or open page handle, independent of cache eviction.
  std::shared_ptr<const DisplayList> retain_page_display_list(int index0,
                                                             std::string* report = nullptr,
                                                             bool* laid_out_now = nullptr);

  // The page's box in DIP without laying anything out: measured dimensions survive layout
  // eviction; unmeasured dimensions use Document.xml. Throws std::out_of_range for an invalid page.
  void page_box_dip(int index0, float* width_dip, float* height_dip) const;

  // Whether the page is among the ones laid out and kept (the cache holds the last three).
  bool holds_layout(int index0) const noexcept;
  // Forgets every laid-out page: a test's "lay it out again", with the same store the model uses.
  void drop_cached_layouts() noexcept;

 private:
  DocCore(Package package, ResourceSet resources, SealSet seals);

  struct CachedPage {
    int index{-1};
    std::string report;
    std::shared_ptr<const DisplayList> list;
  };
  // A borrowed page display list can refer to this entry's layout.
  const CachedPage* cached_page(int index0) const noexcept;

  Package package_;
  ResourceSet resources_;
  SealSet seals_;
  Outline outline_;
  int layout_count_{0};
  // Geometry metadata is document-wide, not part of the evictable layout cache.
  std::vector<std::pair<float, float>> page_boxes_;
  // The last few laid-out pages, newest last, the way the control keeps them: a host that renders
  // one page many times, or asks its size after drawing it, pays for the layout once.
  std::vector<CachedPage> cache_;
};

// One open page: which page of which document. It retains the display list without copying it,
// so two handles for one page can share a layout. A page must be closed before its document.
struct PageCore {
  DocCore* document{nullptr};
  int index0{0};
  // The immutable layout taken when the handle opened; other handles and the cache can share it.
  // Cache eviction does not invalidate a page handle.
  std::shared_ptr<const DisplayList> list;
  // The page's one message, kept here so the C API can answer a pointer that outlives the call.
  std::string report;
};

// The layout `page` draws from: its own when it holds one, and the document's cache otherwise (a
// handle a caller built itself, which the C API never does).
const DisplayList& display_list_for_page(DocCore& document, const PageCore& page);

// What render_page_to_surface() did. The two failures are kept apart because the C API reports them with
// different statuses: an argument the caller can fix, and a rasteriser that could not draw.
enum class RenderResult { Drawn, InvalidArgument, BackendFailed };

// Draws `page` into `surface`: the page's paper and its ink, scaled uniformly -- one factor for
// both axes -- to fit the `width` x `height` box whose top-left pixel is (`left`, `top`), rotated
// clockwise by `rotate` degrees (0, 90, 180 or 270), and clipped to the surface. The pixels the
// page covers are opaque white paper with the page's content on top; the rest of the surface is
// left exactly as it was, so a caller may tile several pages into one buffer.
//
// The drawing is the caller's rasteriser: `backend` is the one the document handle made and owns,
// or the control's own. The document answers what belongs to it -- which document the page is,
// its index, its layout -- and nothing about the device.
//
// RenderResult::InvalidArgument, with `*error` set, when the page cannot be drawn for a reason the
// caller can fix -- a box or a surface with no area, a box larger than a rasteriser can measure, a
// stride shorter than a row, a rotation that is not a quarter turn, a page of another document --
// and RenderResult::BackendFailed when the rasteriser itself could not draw the page. Throws
// PackageError when the page cannot be read at all.
RenderResult render_page_to_surface(render::Backend& backend, DocCore& document,
                                    const PageCore& page, const Surface& surface, int left, int top,
                                    int width, int height, int rotate, std::string* error);

}  // namespace ofd::doc
