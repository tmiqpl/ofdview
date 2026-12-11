#include "doc/doc_core.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string_view>
#include <utility>

#include "ofd/file_io.hpp"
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
  const auto right = static_cast<std::int64_t>(left) + page.width;
  const auto bottom = static_cast<std::int64_t>(top) + page.height;
  const int last_x = static_cast<int>((std::min)(static_cast<std::int64_t>(surface.width), right));
  const int last_y = static_cast<int>((std::min)(static_cast<std::int64_t>(surface.height), bottom));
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
      outline_(package_) {
  page_boxes_.reserve(package_.pages().size());
  for (const PageInfo& page : package_.pages()) {
    page_boxes_.emplace_back(mm_to_dip(page.width_mm), mm_to_dip(page.height_mm));
  }
}

const ofd_outline_info* DocCore::outline_at(int index) const noexcept {
  return outline_.at(index);
}

DocCore::~DocCore() = default;

std::unique_ptr<DocCore> DocCore::open_path(const std::wstring& path) {
  return open_memory(detail::read_file_bytes<DocOpenError>(std::filesystem::path(path)));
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
  const auto& box = page_boxes_[static_cast<std::size_t>(index0)];
  *width_dip = box.first;
  *height_dip = box.second;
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

const DisplayList& DocCore::borrow_page_display_list(int index0, std::string* report,
                                                     bool* laid_out_now) {
  return *retain_page_display_list(index0, report, laid_out_now);
}

std::shared_ptr<const DisplayList> DocCore::retain_page_display_list(
    int index0, std::string* report, bool* laid_out_now) {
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
  auto& box = page_boxes_[static_cast<std::size_t>(index0)];
  if (std::isfinite(list.width_dip) && list.width_dip > 0.0f) {
    box.first = list.width_dip;
  }
  if (std::isfinite(list.height_dip) && list.height_dip > 0.0f) {
    box.second = list.height_dip;
  }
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
  cache_.push_back(CachedPage{index0, std::move(message),
                              std::make_shared<const DisplayList>(std::move(list))});
  if (report != nullptr) {
    *report = cache_.back().report;
  }
  if (laid_out_now != nullptr) {
    *laid_out_now = true;
  }
  return cache_.back().list;
}

const DisplayList& display_list_for_page(DocCore& document, const PageCore& page) {
  return page.list ? *page.list : document.borrow_page_display_list(page.index0);
}

void DocCore::page_size_pt(int index0, double* width_pt, double* height_pt) {
  const DisplayList& list = borrow_page_display_list(index0);
  if (width_pt != nullptr) {
    *width_pt = static_cast<double>(dip_to_pt(list.width_dip));
  }
  if (height_pt != nullptr) {
    *height_pt = static_cast<double>(dip_to_pt(list.height_dip));
  }
}

RenderResult render_page_to_surface(render::Backend& backend, DocCore& document,
                                    const PageCore& page, const Surface& surface, int left, int top,
                                    int width, int height, int rotate, std::string* error) {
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
  const auto row_bytes = static_cast<std::uint64_t>(surface.width) * 4u;
  if (surface.stride <= 0 || static_cast<std::uint64_t>(surface.stride) < row_bytes) {
    return fail("the surface stride is shorter than a row");
  }
  if (static_cast<std::uint64_t>(surface.stride) * static_cast<std::uint64_t>(surface.height) >
      (std::numeric_limits<std::size_t>::max)()) {
    return fail("the surface is larger than the addressable buffer size");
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
  const DisplayList& list = display_list_for_page(document, page);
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
  float scale_dip = static_cast<float>(scale_pt * kPtPerDip);
  const double density = scale_pt * 72.0;
  if (!std::isfinite(scale_dip) || !(scale_dip > 0.0f) || !std::isfinite(density) ||
      density > (std::numeric_limits<unsigned>::max)()) {
    return fail("the page scale cannot be represented");
  }
  const auto dpi = static_cast<unsigned>((std::max)(1.0, std::round(density)));
  // A control export rounds its dimensions to pixels first. When an integral DPI produces
  // exactly these same rounded dimensions, use that canonical scale rather than a slightly
  // different fit ratio that shifts antialiased edges. Arbitrary boxes keep their fit scale.
  const float canonical = static_cast<float>(dpi) / 96.0f;
  if (std::fabs(canonical - scale_dip) <= scale_dip * 0.0005f &&
      render::page_pixels(list.width_dip, canonical) == render::page_pixels(list.width_dip, scale_dip) &&
      render::page_pixels(list.height_dip, canonical) == render::page_pixels(list.height_dip, scale_dip)) {
    scale_dip = canonical;
  }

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
