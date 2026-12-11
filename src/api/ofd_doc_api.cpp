// The public document API: the only entry points a caller without a window has into the viewer.
//
// This file holds no policy of its own. It reads the caller's options, calls the DocCore and turns
// an exception into an ofd_status -- the boundary is exception-free on purpose, because a C caller
// has nowhere to catch one. Every exported function is wrapped that way, including the ones whose
// return type cannot carry a status: they answer 0, null or an empty string.

#include <objbase.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "doc/doc_core.hpp"
#include "ofd/units.hpp"
#include "ofd/file_io.hpp"
#include "ofd/paint_page.hpp"
#include "ofd/schema/xml_reader.hpp"
#include "ofdview/ofd_doc.h"
#include "render/backend.hpp"

namespace {

using ofd::doc::DocCore;
using ofd::doc::PageCore;
using ofd::doc::Surface;

// One thread's library state: the references ofd_init() keeps, the backend it settled, and the last
// failure. Thread-local because the backend is -- the COM apartment a rasteriser is made on is the
// calling thread's -- and because two threads' documents share nothing but the package format.
struct ThreadState {
  int references{0};
  // Whether this thread's COM apartment is one this thread's ofd_init() made and ofd_shutdown()
  // must leave. False when the host had already made one (either model is usable here).
  bool com_initialised{false};
  ofd::render::BackendKind backend_kind{ofd::render::BackendKind::Direct2D};
  bool allow_backend_fallback{true};
  ofd_status last_status{OFD_OK};
  std::string last_message;
};

thread_local ThreadState g_thread;

// A document's liveness: the flag its handle and every page handle it gave out read. Closing the
// document clears it and frees the document, so a page that outlived its document is refused even
// where an allocator has since put another document at the same address. It is a flag and not a
// registry, so nothing is locked on the render path and threads do not queue behind each other's
// lookups.
struct Liveness {
  std::atomic<bool> open{true};
};

// A document handle. It is heap-allocated and deliberately never freed: it is a few dozen bytes,
// and keeping it is what makes closing a document twice a no-op instead of a read of freed memory.
struct DocHandle {
  DocCore* document{nullptr};  // null once the document is closed
  std::shared_ptr<Liveness> liveness;
  // The rasteriser every page of this document draws with. The document does not own one: the
  // device state it brings is the drawing half's, and `render_page_to_surface` is handed this one.
  std::unique_ptr<ofd::render::Backend> backend;
};

// A page handle: which page of which document, and the page's own layout.
struct PageHandle {
  std::shared_ptr<Liveness> liveness;
  PageCore page;
  // The document handle's backend, borrowed: the handle makes one when the document opens, owns it
  // until the document closes, and never re-seats it, so this cannot dangle while the page is valid.
  ofd::render::Backend* backend{nullptr};
};

// The pixels ofd_surface_alloc() made, so that ofd_surface_free() can tell its own allocation from
// a caller's buffer and never hands a caller's memory to CoTaskMemFree. Only allocation and release
// touch it; a render never does.
std::mutex& allocated_mutex() {
  static std::mutex guard;
  return guard;
}

std::unordered_set<const void*>& allocated_pixels() {
  static std::unordered_set<const void*> allocated;
  return allocated;
}

void remember_pixels(const void* pixels) {
  const std::lock_guard<std::mutex> lock(allocated_mutex());
  allocated_pixels().insert(pixels);
}

bool forget_pixels(const void* pixels) {
  const std::lock_guard<std::mutex> lock(allocated_mutex());
  return allocated_pixels().erase(pixels) != 0;
}

// Records a failure the way the API reports one: the status goes into the thread's last error and
// the text into its message. Never throws -- a message that cannot be allocated leaves the thread's
// previous one alone -- because it runs while an exception is being handled.
ofd_status failure(ofd_status status, const char* text) noexcept {
  g_thread.last_status = status;
  try {
    g_thread.last_message = text != nullptr ? text : "";
  } catch (...) {
  }
  return status;
}

ofd_status failure(ofd_status status, std::string text) noexcept {
  g_thread.last_status = status;
  try {
    g_thread.last_message = std::move(text);
  } catch (...) {
  }
  return status;
}

// A call that succeeded, which is also what clears the thread's last error: the pair describes the
// most recent call, not the most recent call that happened to fail.
ofd_status success() noexcept {
  g_thread.last_status = OFD_OK;
  g_thread.last_message.clear();
  return OFD_OK;
}

// Runs `body` and turns whatever escapes it into a status. `fallback` is the status of an exception
// this layer does not name -- a backend's own failure, for instance -- and every status the body
// returns is the body's own.
template <typename Body>
ofd_status guard(ofd_status fallback, Body&& body) noexcept {
  try {
    return body();
  } catch (const std::bad_alloc&) {
    return failure(OFD_E_NO_MEMORY, "out of memory");
  } catch (const ofd::doc::DocOpenError& error) {
    // The file could not be read at all.
    return failure(OFD_E_OPEN_FAILED, error.what());
  } catch (const ofd::PackageError& error) {
    // It was read, and it is not an OFD package.
    return failure(OFD_E_PARSE_FAILED, error.what());
  } catch (const ofd::schema::SchemaError& error) {
    return failure(OFD_E_PARSE_FAILED, error.what());
  } catch (const std::out_of_range& error) {
    // An index the document does not have: the caller's to fix, whichever call reached the layer
    // below without checking it first.
    return failure(OFD_E_INVALID_ARG, error.what());
  } catch (const std::invalid_argument& error) {
    return failure(OFD_E_INVALID_ARG, error.what());
  } catch (const std::exception& error) {
    return failure(fallback, error.what());
  } catch (...) {
    return failure(fallback, "unknown failure");
  }
}

// The request the caller's ofd_init_options names: AUTO -- and any value this build does not know
// -- when the structure is absent or older than its `backend` field.
std::uint32_t requested_backend(const ofd_init_options* options) noexcept {
  if (options == nullptr) {
    return static_cast<std::uint32_t>(OFD_BACKEND_AUTO);
  }
  if (options->struct_size < offsetof(ofd_init_options, backend) + sizeof(std::uint32_t)) {
    return static_cast<std::uint32_t>(OFD_BACKEND_AUTO);
  }
  return options->backend;
}

ofd_backend public_backend(ofd::render::BackendKind kind) noexcept {
  return kind == ofd::render::BackendKind::GdiPlus ? OFD_BACKEND_GDIPLUS : OFD_BACKEND_DIRECT2D;
}

// The open document `handle` names, or null: a closed handle and a handle of a thread that never
// initialised the library have no document behind them.
DocHandle* doc_handle_of(ofd_doc* handle) noexcept {
  auto* const doc = reinterpret_cast<DocHandle*>(handle);
  if (doc == nullptr || doc->document == nullptr || !doc->liveness->open.load()) {
    return nullptr;
  }
  return doc;
}

// The open page `handle` names, or null: one whose document closed is a handle, not a page.
PageHandle* page_handle_of(ofd_page* handle) noexcept {
  auto* const page = reinterpret_cast<PageHandle*>(handle);
  if (page == nullptr || !page->liveness->open.load()) {
    return nullptr;
  }
  return page;
}

Surface surface_of(const ofd_surface& surface) noexcept {
  return Surface{surface.pixels, surface.width, surface.height, surface.stride};
}

// Opens a document and makes the rasteriser it will draw with. `open` is called first, so a file
// that cannot be read or is not a package fails for that reason; only then is a backend made, and a
// machine that can make neither answers the rasteriser's own failure.
template <class OpenDocument>
ofd_status open_document(OpenDocument&& open, ofd_doc** out) {
  if (out == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no place to put the document");
  }
  *out = nullptr;
  if (g_thread.references <= 0) {
    return failure(OFD_E_INVALID_ARG, "ofd_init() has not been called on this thread");
  }
  std::unique_ptr<DocCore> document = open();
  std::string error;
  std::unique_ptr<ofd::render::Backend> backend =
      ofd::render::create_backend(g_thread.backend_kind, g_thread.allow_backend_fallback, &error);
  if (backend == nullptr) {
    return failure(OFD_E_BACKEND_UNAVAILABLE,
                   error.empty() ? "no graphics backend is available" : error);
  }
  std::unique_ptr<DocHandle> handle = std::make_unique<DocHandle>();
  handle->liveness = std::make_shared<Liveness>();
  handle->document = document.release();
  handle->backend = std::move(backend);
  *out = reinterpret_cast<ofd_doc*>(handle.release());
  return success();
}

}  // namespace

extern "C" {

ofd_status OFD_API ofd_init(const ofd_init_options* options) {
  const std::uint32_t requested = requested_backend(options);
  const ofd::render::BackendChoice choice = ofd::render::choose_backend(requested);
  const bool named = requested == static_cast<std::uint32_t>(OFD_BACKEND_DIRECT2D) ||
                     requested == static_cast<std::uint32_t>(OFD_BACKEND_GDIPLUS);
  if (g_thread.references > 0) {
    // The backend is settled by the thread's first init: what draws the documents it already has
    // cannot change under them. Repeating the request, or asking for AUTO -- which means "whatever
    // this thread settled" -- is the shape a caller that inits twice has.
    if (named && choice.kind != g_thread.backend_kind) {
      return failure(OFD_E_INVALID_ARG,
                     "the backend of this thread is already settled, and a document cannot change "
                     "the rasteriser it is drawn with");
    }
  } else {
    // The first init on a thread is what makes its COM apartment. WIC and the Direct2D factory are
    // COM objects, and an apartment belongs to the thread that made it: a second thread that never
    // initialised COM cannot create either, whatever this process's first thread did. S_OK and
    // S_FALSE both leave this call holding a reference that the last ofd_shutdown() releases;
    // RPC_E_CHANGED_MODE means the thread already has an apartment of the other model, which both
    // rasterisers work in, and nothing here made it.
    const HRESULT com =
        ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
      return failure(OFD_E_BACKEND_UNAVAILABLE,
                     "the calling thread has no COM apartment to make a rasteriser on");
    }
    g_thread.com_initialised = SUCCEEDED(com);
    g_thread.backend_kind = choice.kind;
    g_thread.allow_backend_fallback = choice.allow_fallback;
  }
  ++g_thread.references;
  return success();
}

void OFD_API ofd_shutdown(void) {
  if (g_thread.references > 0) {
    --g_thread.references;
    if (g_thread.references == 0 && g_thread.com_initialised) {
      g_thread.com_initialised = false;
      ::CoUninitialize();
    }
  }
  success();
}

ofd_backend OFD_API ofd_init_backend(void) {
  success();
  if (g_thread.references <= 0) {
    return OFD_BACKEND_AUTO;
  }
  return public_backend(g_thread.backend_kind);
}

ofd_status OFD_API ofd_doc_open(const wchar_t* utf16_path, ofd_doc** out) {
  if (out == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no place to put the document");
  }
  *out = nullptr;
  if (utf16_path == nullptr) {
    return failure(OFD_E_INVALID_ARG, "the document path is null");
  }
  if (g_thread.references <= 0) {
    return failure(OFD_E_INVALID_ARG, "ofd_init() has not been called on this thread");
  }
  return guard(OFD_E_OPEN_FAILED, [utf16_path, out] {
    return open_document([utf16_path] { return DocCore::open_path(utf16_path); }, out);
  });
}

ofd_status OFD_API ofd_doc_open_memory(const void* bytes, size_t length, ofd_doc** out) {
  if (out == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no place to put the document");
  }
  *out = nullptr;
  if (bytes == nullptr) {
    return failure(OFD_E_INVALID_ARG, "the document bytes are null");
  }
  if (length > ofd::detail::kMaxDocumentBytes) {
    return failure(OFD_E_OPEN_FAILED, "the document exceeds the supported byte budget");
  }
  if (g_thread.references <= 0) {
    return failure(OFD_E_INVALID_ARG, "ofd_init() has not been called on this thread");
  }
  return guard(OFD_E_OPEN_FAILED, [bytes, length, out] {
    const auto* const first = static_cast<const std::byte*>(bytes);
    return open_document(
        [first, length] {
          return DocCore::open_memory(std::vector<std::byte>(first, first + length));
        },
        out);
  });
}

void OFD_API ofd_doc_close(ofd_doc* doc) {
  auto* const handle = reinterpret_cast<DocHandle*>(doc);
  success();
  if (handle == nullptr) {
    return;
  }
  // Whoever clears the flag first owns the document; a second close of the same handle finds it
  // clear and does nothing, which is what the header promises.
  if (!handle->liveness->open.exchange(false)) {
    return;
  }
  delete handle->document;
  handle->document = nullptr;
  // The rasteriser goes with the document it was made for, after it: a page handle still points at
  // it, and a page of a closed document is already refused as such.
  handle->backend.reset();
}

int OFD_API ofd_doc_page_count(const ofd_doc* doc) {
  DocHandle* const handle = doc_handle_of(const_cast<ofd_doc*>(doc));
  success();
  return handle != nullptr ? handle->document->page_count() : 0;
}

ofd_status OFD_API ofd_doc_page_size(const ofd_doc* doc, int index0, double* width_pt,
                                     double* height_pt) {
  DocHandle* const handle = doc_handle_of(const_cast<ofd_doc*>(doc));
  if (handle == nullptr || width_pt == nullptr || height_pt == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no document, or no place to put the size");
  }
  DocCore* const document = handle->document;
  if (index0 < 0 || index0 >= document->page_count()) {
    return failure(OFD_E_INVALID_ARG, "page index out of range");
  }
  return guard(OFD_E_PARSE_FAILED, [document, index0, width_pt, height_pt] {
    document->page_size_pt(index0, width_pt, height_pt);
    return success();
  });
}

int OFD_API ofd_doc_outline_count(const ofd_doc* doc) {
  DocHandle* const handle = doc_handle_of(const_cast<ofd_doc*>(doc));
  success();
  return handle != nullptr ? handle->document->outline_count() : 0;
}

const ofd_outline_info* OFD_API ofd_doc_outline_first(const ofd_doc* doc) {
  DocHandle* const handle = doc_handle_of(const_cast<ofd_doc*>(doc));
  if (handle == nullptr) {
    failure(OFD_E_INVALID_ARG, "no document to read an outline from");
    return nullptr;
  }
  // An outline the document does not declare is no failure: it is an outline with nothing in it,
  // and the null this answers is how that is said.
  success();
  return handle->document->outline_first();
}

const ofd_outline_info* OFD_API ofd_doc_outline_at(const ofd_doc* doc, int index) {
  DocHandle* const handle = doc_handle_of(const_cast<ofd_doc*>(doc));
  if (handle == nullptr) {
    failure(OFD_E_INVALID_ARG, "no document to read an outline from");
    return nullptr;
  }
  const ofd_outline_info* const entry = handle->document->outline_at(index);
  if (entry == nullptr) {
    failure(OFD_E_INVALID_ARG, "outline index out of range");
    return nullptr;
  }
  success();
  return entry;
}

ofd_backend OFD_API ofd_doc_backend(const ofd_doc* doc) {
  DocHandle* const handle = doc_handle_of(const_cast<ofd_doc*>(doc));
  success();
  if (handle == nullptr) {
    return OFD_BACKEND_AUTO;
  }
  return public_backend(handle->backend->kind());
}

ofd_status OFD_API ofd_page_open(ofd_doc* doc, int index0, ofd_page** out) {
  if (out == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no place to put the page");
  }
  *out = nullptr;
  DocHandle* const handle = doc_handle_of(doc);
  if (handle == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no document to take a page from");
  }
  DocCore* const document = handle->document;
  if (index0 < 0 || index0 >= document->page_count()) {
    return failure(OFD_E_INVALID_ARG, "page index out of range");
  }
  return guard(OFD_E_PARSE_FAILED, [handle, document, index0, out] {
    auto page = std::make_unique<PageHandle>();
    page->liveness = handle->liveness;
    page->page.document = document;
    page->page.index0 = index0;
    // The page's own layout and message, taken here: a page the package cannot read is refused at
    // the open rather than at the first render, and every render through the handle reuses what it
    // holds instead of asking the document again.
    page->page.list = document->retain_page_display_list(index0, &page->page.report);
    page->backend = handle->backend.get();
    if (auto* fonts = page->backend->font_library()) {
      ofd::merge_font_fallback_report(page->page.report, index0, page->page.list->degraded_font_count,
                                      ofd::count_degraded_text_runs(*page->page.list, *fonts));
    }
    *out = reinterpret_cast<ofd_page*>(page.release());
    return success();
  });
}

void OFD_API ofd_page_close(ofd_page* page) {
  delete reinterpret_cast<PageHandle*>(page);
  success();
}

ofd_status OFD_API ofd_page_size(const ofd_page* page, double* width_pt, double* height_pt) {
  PageHandle* const opened = page_handle_of(const_cast<ofd_page*>(page));
  if (opened == nullptr || width_pt == nullptr || height_pt == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no page, or no place to put the size");
  }
  const ofd::DisplayList& list = ofd::doc::display_list_for_page(*opened->page.document, opened->page);
  *width_pt = static_cast<double>(ofd::dip_to_pt(list.width_dip));
  *height_pt = static_cast<double>(ofd::dip_to_pt(list.height_dip));
  return success();
}

const char* OFD_API ofd_page_report(const ofd_page* page) {
  PageHandle* const opened = page_handle_of(const_cast<ofd_page*>(page));
  if (opened == nullptr) {
    // A page whose document closed has nothing to say about how it was read, and saying so is the
    // answer the rest of the API would give: a status and a message, not a silent "".
    failure(OFD_E_INVALID_ARG, "the page's document is closed");
    return "";
  }
  success();
  return opened->page.report.c_str();
}

ofd_status OFD_API ofd_page_render(ofd_page* page, ofd_surface* surface, int left, int top,
                                   int width, int height, int rotate) {
  PageHandle* const opened = page_handle_of(page);
  if (opened == nullptr || surface == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no page, or no surface to draw on");
  }
  return guard(OFD_E_RENDER_FAILED, [opened, surface, left, top, width, height, rotate] {
    std::string error;
    const ofd::doc::RenderResult drawn = ofd::doc::render_page_to_surface(
        *opened->backend, *opened->page.document, opened->page, surface_of(*surface), left, top,
        width, height, rotate, &error);
    switch (drawn) {
      case ofd::doc::RenderResult::Drawn:
        return success();
      case ofd::doc::RenderResult::InvalidArgument:
        return failure(OFD_E_INVALID_ARG, error);
      case ofd::doc::RenderResult::BackendFailed:
        break;
    }
    return failure(OFD_E_RENDER_FAILED, error.empty() ? "the page could not be rendered" : error);
  });
}

ofd_status OFD_API ofd_surface_init(ofd_surface* surface, void* pixels, int width, int height,
                                    int stride) {
  if (surface == nullptr || pixels == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no surface, or no pixels to point it at");
  }
  if (width <= 0 || height <= 0) {
    return failure(OFD_E_INVALID_ARG, "the surface has no area");
  }
  // Four bytes a pixel, in 64-bit arithmetic: a width whose row does not fit an int is answered
  // here rather than wrapped into a shorter stride the render would then walk past.
  const std::uint64_t row_bytes = static_cast<std::uint64_t>(width) * 4u;
  if (row_bytes > static_cast<std::uint64_t>((std::numeric_limits<int>::max)())) {
    return failure(OFD_E_INVALID_ARG, "the surface row is longer than an int can measure");
  }
  if (stride < 0 || (stride > 0 && static_cast<std::uint64_t>(stride) < row_bytes)) {
    return failure(OFD_E_INVALID_ARG, "the surface stride is shorter than a row");
  }
  const int effective_stride = stride > 0 ? stride : static_cast<int>(row_bytes);
  if (static_cast<std::uint64_t>(effective_stride) * static_cast<std::uint64_t>(height) >
      (std::numeric_limits<std::size_t>::max)()) {
    return failure(OFD_E_INVALID_ARG, "the surface is larger than the addressable buffer size");
  }
  surface->pixels = static_cast<std::uint8_t*>(pixels);
  surface->width = width;
  surface->height = height;
  surface->stride = effective_stride;
  return success();
}

ofd_status OFD_API ofd_surface_alloc(ofd_surface* surface, int width, int height) {
  if (surface == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no surface to fill");
  }
  *surface = ofd_surface{};
  if (width <= 0 || height <= 0) {
    return failure(OFD_E_INVALID_ARG, "the surface has no area");
  }
  // The stride written below is four bytes a pixel in an int, so a width whose row does not fit
  // an int is refused here rather than wrapped into a negative stride the render would walk
  // backwards through. The same guard `ofd_surface_init` makes for a caller's own buffer.
  if (static_cast<std::uint64_t>(width) * 4u >
      static_cast<std::uint64_t>((std::numeric_limits<int>::max)())) {
    return failure(OFD_E_INVALID_ARG, "the surface row is longer than an int can measure");
  }
  const auto bytes = static_cast<std::uint64_t>(width) * 4u * static_cast<std::uint64_t>(height);
  if (bytes > static_cast<std::uint64_t>((std::numeric_limits<size_t>::max)())) {
    return failure(OFD_E_NO_MEMORY, "the surface is larger than this process can address");
  }
  void* const pixels = ::CoTaskMemAlloc(static_cast<SIZE_T>(bytes));
  if (pixels == nullptr) {
    return failure(OFD_E_NO_MEMORY, "out of memory for the surface's pixels");
  }
  try {
    remember_pixels(pixels);
  } catch (...) {
    // The registry is the only thing that knows these pixels are this library's to free, so a
    // surface it cannot remember is released here rather than handed out unowned.
    ::CoTaskMemFree(pixels);
    return failure(OFD_E_NO_MEMORY, "out of memory for the surface's pixels");
  }
  surface->pixels = static_cast<std::uint8_t*>(pixels);
  surface->width = width;
  surface->height = height;
  surface->stride = width * 4;
  return success();
}

void OFD_API ofd_surface_free(ofd_surface* surface) {
  if (surface == nullptr) {
    success();
    return;
  }
  // Only the allocator's own pixels are released. Keep the original surface if the registry
  // unexpectedly cannot be accessed, and never let an exception escape the C boundary.
  try {
    if (surface->pixels != nullptr && forget_pixels(surface->pixels)) {
      ::CoTaskMemFree(surface->pixels);
    }
    *surface = ofd_surface{};
    success();
  } catch (...) {
    failure(OFD_E_RENDER_FAILED, "the surface could not be released");
  }
}

ofd_status OFD_API ofd_last_error(void) { return g_thread.last_status; }

const char* OFD_API ofd_last_error_message(void) { return g_thread.last_message.c_str(); }

}  // extern "C"
