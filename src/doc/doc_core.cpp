#include "doc/doc_core.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <utility>

#include "ofd/path.hpp"
#include "ofd/units.hpp"

namespace ofd::doc {
namespace {

// The page cache's bound, the same three the control keeps: enough that drawing the page on show
// and asking its size afterwards pays for one layout, small enough that a document is not held
// open in display lists.
constexpr std::size_t kPageCacheLimit = 3;

// A box larger than this in either direction is refused rather than rendered: both backends size the
// page's pixel bitmap from the fit scale in an int, so a box no rasteriser can measure is a
// question about an overflow, not about a picture.
constexpr int kMaxBoxSide = 1 << 16;

// The document's bytes, because Package::open_file reports "cannot read the file" and "read it, and
// it is not a package" with the same exception and the two are different answers to a caller.
std::vector<std::byte> read_document(const std::wstring& path) {
  const std::filesystem::path file_path(path);
  // UTF-8 in the message, like the C API's last error: the ANSI conversion
  // std::filesystem::path::string() does throws for a name outside the host's code page, and a
  // message about a file that could not be read is no place to throw.
  const std::string name = detail::utf8_path(file_path);
  std::ifstream file(file_path, std::ios::binary);
  if (!file) {
    throw DocOpenError("the document could not be opened: \"" + name + '"');
  }
  file.seekg(0, std::ios::end);
  const std::streamoff size = file.tellg();
  if (size < 0) {
    throw DocOpenError("the size of the document could not be determined: \"" + name + '"');
  }
  file.seekg(0, std::ios::beg);

  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  if (size > 0) {
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    if (!file) {
      throw DocOpenError("the document could not be read: \"" + name + '"');
    }
  }
  return bytes;
}

// One page's pixels turned clockwise through `quarters` quarter turns, whole pixels onto whole
// pixels: a quarter turn is a permutation of the buffer, so nothing is interpolated and no pixel is
// lost. The page bitmap is `source`'s own, which is what makes a turned page exactly the page.
render::Bitmap turn_quarters(const render::Bitmap& source, int quarters) {
  if (quarters == 0) {
    return source;
  }
  const bool turned = quarters % 2 == 1;
  render::Bitmap out;
  out.width = turned ? source.height : source.width;
  out.height = turned ? source.width : source.height;
  out.stride = out.width * 4;
  out.pixels.assign(static_cast<std::size_t>(out.stride) * static_cast<std::size_t>(out.height),
                    0);
  for (int y = 0; y < out.height; ++y) {
    std::uint8_t* const row =
        out.pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(out.stride);
    for (int x = 0; x < out.width; ++x) {
      // Where the destination pixel came from: clockwise, so the page's top edge ends up on the
      // right after one quarter turn.
      int sx = x;
      int sy = y;
      switch (quarters) {
        case 1:
          sx = y;
          sy = source.height - 1 - x;
          break;
        case 2:
          sx = source.width - 1 - x;
          sy = source.height - 1 - y;
          break;
        default:
          sx = source.width - 1 - y;
          sy = x;
          break;
      }
      std::memcpy(row + static_cast<std::size_t>(x) * 4,
                  source.pixels.data() + static_cast<std::size_t>(sy) *
                                             static_cast<std::size_t>(source.stride) +
                      static_cast<std::size_t>(sx) * 4,
                  4);
    }
  }
  return out;
}

// Copies the page's pixels into the caller's surface at (`left`, `top`), one row at a time, and
// only where the two overlap: a box that runs off the surface draws what fits, and the surface's
// own padding is never touched.
void copy_into(const render::Bitmap& page, const Surface& surface, int left, int top) {
  const int first_x = std::max(0, left);
  const int first_y = std::max(0, top);
  const int last_x = std::min(surface.width, left + page.width);
  const int last_y = std::min(surface.height, top + page.height);
  if (last_x <= first_x || last_y <= first_y) {
    return;
  }
  const auto bytes = static_cast<std::size_t>(last_x - first_x) * 4;
  for (int y = first_y; y < last_y; ++y) {
    const std::uint8_t* const source =
        page.pixels.data() + static_cast<std::size_t>(y - top) *
                                 static_cast<std::size_t>(page.stride) +
        static_cast<std::size_t>(first_x - left) * 4;
    std::uint8_t* const destination =
        surface.pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(surface.stride) +
        static_cast<std::size_t>(first_x) * 4;
    std::memcpy(destination, source, bytes);
  }
}

}  // namespace

DocCore::DocCore(Package package, ResourceSet resources, SealSet seals)
    : package_(std::move(package)),
      resources_(std::move(resources)),
      seals_(std::move(seals)),
      // The outline is the document's own data, read once: it names pages by `Page@ID`, which the
      // package resolves here rather than per call, and nothing about it changes while the document
      // is open. Built after `package_` because that is what it reads.
      outline_(package_) {}

const ofd_outline_info* DocCore::outline_at(int index) const noexcept {
  return outline_.at(index);
}

DocCore::~DocCore() = default;

std::unique_ptr<DocCore> DocCore::open_path(const std::wstring& path) {
  return open_memory(read_document(path));
}

std::unique_ptr<DocCore> DocCore::open_memory(std::vector<std::byte> bytes) {
  Package package = Package::open_bytes(std::move(bytes));
  ResourceSet resources = load_resources(package);
  SealSet seals = load_seals(package);
  // Nothing is made here that a package does not need: no rasteriser, so a machine that cannot make
  // either backend still has documents that parse and lay out. The handle that hands the document
  // out is what makes the backend, and reports that failure in its own place.
  return std::unique_ptr<DocCore>(
      new DocCore(std::move(package), std::move(resources), std::move(seals)));
}

int DocCore::page_count() const noexcept { return static_cast<int>(package_.pages().size()); }

void DocCore::page_box_dip(int index0, float* width_dip, float* height_dip) const {
  if (index0 < 0 || index0 >= page_count()) {
    throw std::out_of_range("page index out of range");
  }
  // The box the page's own content declares beats the one Document.xml does, dimension by
  // dimension: it is the box the paint fills, so a fit or a page offset measured against the other
  // one would disagree with what the client shows. A dimension the content did not measure falls
  // back to the declared one -- the declared box until the page is laid out at all, because a fit
  // that read through a layout would make opening a long document lay all of it out.
  const PageInfo& page = package_.pages()[static_cast<std::size_t>(index0)];
  const float declared_width = mm_to_dip(page.width_mm);
  const float declared_height = mm_to_dip(page.height_mm);
  const CachedPage* const cached = cached_page(index0);
  const bool measured = cached != nullptr && cached->list.width_dip > 0.0f &&
                        cached->list.height_dip > 0.0f;
  *width_dip = measured ? cached->list.width_dip : declared_width;
  *height_dip = measured ? cached->list.height_dip : declared_height;
}

bool DocCore::holds_layout(int index0) const noexcept { return cached_page(index0) != nullptr; }

void DocCore::drop_cached_layouts() noexcept { cache_.clear(); }

const DocCore::CachedPage* DocCore::cached_page(int index0) const noexcept {
  for (const CachedPage& cached : cache_) {
    if (cached.index == index0) {
      return &cached;
    }
  }
  return nullptr;
}

const DisplayList& DocCore::page_list(int index0, std::string* report, bool* laid_out_now) {
  if (report != nullptr) {
    report->clear();
  }
  if (laid_out_now != nullptr) {
    *laid_out_now = false;
  }
  if (index0 < 0 || index0 >= page_count()) {
    throw std::out_of_range("page index out of range");
  }
  if (const CachedPage* const cached = cached_page(index0)) {
    if (report != nullptr) {
      *report = cached->report;
    }
    return cached->list;
  }

  std::string message;
  DisplayList list = lay_out_page(package_, resources_, seals_, index0, &message);
  ++layout_count_;
  // A page's message is every sentence the control would raise for it, in its own words: the
  // elements it could not read as the standard writes them, and the text it had to draw with a
  // system font. A host that logs the page's report logs what the control's callback would say.
  const std::string fallback = font_fallback_report(index0, list.degraded_font_count);
  if (!fallback.empty()) {
    if (!message.empty()) {
      message += ' ';
    }
    message += fallback;
  }
  if (cache_.size() >= kPageCacheLimit) {
    cache_.erase(cache_.begin());
  }
  cache_.push_back(CachedPage{index0, std::move(message), std::move(list)});
  if (report != nullptr) {
    *report = cache_.back().report;
  }
  if (laid_out_now != nullptr) {
    *laid_out_now = true;
  }
  return cache_.back().list;
}

const DisplayList& page_display_list(DocCore& document, const PageCore& page) {
  return page.list.has_value() ? *page.list : document.page_list(page.index0);
}

void DocCore::page_size_pt(int index0, double* width_pt, double* height_pt) {
  const DisplayList& list = page_list(index0);
  if (width_pt != nullptr) {
    *width_pt = static_cast<double>(dip_to_pt(list.width_dip));
  }
  if (height_pt != nullptr) {
    *height_pt = static_cast<double>(dip_to_pt(list.height_dip));
  }
}

RenderResult render_surface(render::Backend& backend, DocCore& document, const PageCore& page,
                            const Surface& surface, int left, int top, int width, int height,
                            int rotate, std::string* error) {
  const auto fail = [error](std::string why) {
    if (error != nullptr) {
      *error = std::move(why);
    }
    return RenderResult::InvalidArgument;
  };
  if (error != nullptr) {
    error->clear();
  }
  if (surface.pixels == nullptr) {
    return fail("the surface has no pixels");
  }
  if (surface.width <= 0 || surface.height <= 0) {
    return fail("the surface has no area");
  }
  if (surface.stride < surface.width * 4) {
    return fail("the surface stride is shorter than a row");
  }
  if (width <= 0 || height <= 0) {
    return fail("the box has no area");
  }
  if (width > kMaxBoxSide || height > kMaxBoxSide) {
    return fail("the box is larger than 65536 pixels either way");
  }
  if (rotate < 0 || rotate > 270 || rotate % 90 != 0) {
    return fail("rotate must be 0, 90, 180 or 270");
  }
  if (page.document != &document) {
    return fail("the page belongs to another document");
  }
  if (page.index0 < 0 || page.index0 >= document.page_count()) {
    return fail("page index out of range");
  }

  // The page's own layout, which is also where its size comes from: asking the document for the
  // size would lay the page out again, and a page handle is what a caller opens so that does not
  // happen.
  const DisplayList& list = page_display_list(document, page);
  const double page_w_pt = static_cast<double>(dip_to_pt(list.width_dip));
  const double page_h_pt = static_cast<double>(dip_to_pt(list.height_dip));
  if (!(page_w_pt > 0.0) || !(page_h_pt > 0.0)) {
    return fail("the page has no area");
  }

  // The box holds the page turned the way it is drawn, so a quarter turn fits the page's height
  // into the box's width. One factor for both axes keeps the page's shape.
  const bool turned = rotate == 90 || rotate == 270;
  const double fit_width = turned ? page_h_pt : page_w_pt;
  const double fit_height = turned ? page_w_pt : page_h_pt;
  const double scale_pt = std::min(width / fit_width, height / fit_height);
  // The backend works in DIP -- the unit the display list is in -- so the scale it is handed is
  // the caller's pixels per point times points per DIP. It rounds the page's pixel size itself.
  const auto scale_dip = static_cast<float>(scale_pt * kPtPerDip);
  const auto dpi = static_cast<unsigned>(std::max<long long>(
      1, std::llround(scale_pt * 72.0)));

  render::Bitmap bitmap;
  std::string reason;
  if (!backend.render_page(list, scale_dip, dpi, &bitmap, &reason)) {
    if (error != nullptr) {
      *error = reason.empty() ? "the page could not be rendered" : reason;
    }
    return RenderResult::BackendFailed;
  }
  if (rotate == 0) {
    copy_into(bitmap, surface, left, top);
    return RenderResult::Drawn;
  }
  copy_into(turn_quarters(bitmap, rotate / 90), surface, left, top);
  return RenderResult::Drawn;
}

}  // namespace ofd::doc
