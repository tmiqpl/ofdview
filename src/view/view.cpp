#include "view/view_internal.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ofd/layout.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/schema/read.hpp"
#include "ofd/signature.hpp"
#include "ofd/path.hpp"
#include "ofd/units.hpp"

namespace ofd::ui {
namespace {

constexpr wchar_t kWindowClassName[] = L"OfdViewControl";
constexpr std::size_t kPageCacheLimit = 3;
// What a window without a usable DPI is measured at. The control keeps its own DPI in DIP and
// hands it to the backend, so the backend's surface and the control's layout agree on it.
constexpr UINT kBaseDpi = 96;
// How far one line of scroll is, in DIP. The control has no text size of its own to measure, so
// the line the system's wheel setting counts in is the nominal one every document viewer picks.
constexpr float kScrollLineDip = 16.0f;
// One wheel notch when the system asks for no line count at all -- no wheel settings read, or a
// line count of zero, which a mouse driver that scrolls nothing reports.
constexpr float kScrollNotchDip = 120.0f;
// One notch of the ctrl+wheel: enough of a step to see, small enough to stay on the same part of
// the page.
constexpr float kZoomPerNotch = 1.2f;

// A failed frame's status, spelled the one way that is honest for both backends: Direct2D answers with
// HRESULTs, GDI+ with a Gdiplus::Status whose 1 is GenericError and not S_FALSE, so the code is
// reported as a number and not named after a type only one of the two speaks.
std::string status_text(const char* what, std::int32_t status) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(status));
  return std::string(what) + " failed (status " + code + ')';
}

UINT dpi_of(HWND hwnd) noexcept {
  const UINT dpi = hwnd != nullptr ? ::GetDpiForWindow(hwnd) : 0;
  return dpi != 0 ? dpi : kBaseDpi;
}

// The state these functions write is what the paint path reads, and a Win32 window belongs to
// the thread that created it, so the control is single-threaded like the window is. A view
// whose window is already gone has no thread left to check against.
void debug_assert_ui_thread(HWND hwnd) noexcept {
  assert(hwnd == nullptr || ::GetWindowThreadProcessId(hwnd, nullptr) == ::GetCurrentThreadId());
  static_cast<void>(hwnd);
}

float clamp_zoom(float value) noexcept {
  if (!std::isfinite(value)) {
    return 1.0f;
  }
  return std::clamp(value, kMinZoom, kMaxZoom);
}

// How far one wheel notch scrolls, in DIP: the number of lines the system asks a notch to be worth
// -- WHEEL_PAGESCROLL when it is worth a page -- or the fixed notch of a system that does not say.
float notch_scroll_dip(float client_dip_height) noexcept {
  UINT lines = 0;
  if (::SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0)) {
    if (lines == WHEEL_PAGESCROLL) {
      return client_dip_height > 0.0f ? client_dip_height : kScrollNotchDip;
    }
    if (lines > 0) {
      return static_cast<float>(lines) * kScrollLineDip;
    }
  }
  return kScrollNotchDip;
}

LRESULT CALLBACK view_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

bool register_window_class() {
  // A second view of the same process finds the class already registered, which is not a
  // failure: the class is the process's, not the view's.
  static const bool registered = [] {
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof window_class;
    // CS_HREDRAW and CS_VREDRAW repaint the whole client on a resize, and CS_DBLCLKS has the
    // system report double clicks, which page selection will need.
    window_class.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    window_class.lpfnWndProc = &view_window_proc;
    window_class.hInstance = ::GetModuleHandleW(nullptr);
    // No class cursor: the host's own cursor shows over the pages until the control starts
    // managing one of its own.
    window_class.hCursor = nullptr;
    // Every pixel comes from the paint handler, which erases with the background colour itself.
    window_class.hbrBackground = nullptr;
    window_class.lpszClassName = kWindowClassName;
    return ::RegisterClassExW(&window_class) != 0 ||
           ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
  }();
  return registered;
}

ViewCore* core_of_window(HWND hwnd) noexcept {
  return reinterpret_cast<ViewCore*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

// The document's bytes, because Package::open_file reports "cannot read the file" and "read
// it, and it is not a package" with the same exception, and the C API reports those two with
// different statuses. The bytes read here are exactly the bytes parsed.
std::vector<std::byte> read_document(const std::wstring& path) {
  const std::filesystem::path file_path(path);
  // The path in the message is UTF-8, like the C API's last error: the ANSI conversion
  // std::filesystem::path::string() does throws for a name outside the host's code page, and a
  // message about a file that could not be read is no place to throw.
  const std::string name = ofd::detail::utf8_path(file_path);
  std::ifstream file(file_path, std::ios::binary);
  if (!file) {
    throw OpenError("the document could not be opened: \"" + name + '"');
  }
  file.seekg(0, std::ios::end);
  const std::streamoff size = file.tellg();
  if (size < 0) {
    throw OpenError("the size of the document could not be determined: \"" + name + '"');
  }
  file.seekg(0, std::ios::beg);

  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  if (size > 0) {
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    if (!file) {
      throw OpenError("the document could not be read: \"" + name + '"');
    }
  }
  return bytes;
}

}  // namespace

int ViewCore::outline_count() const noexcept {
  return outline.has_value() ? outline->count() : 0;
}

const ofd_outline_info* ViewCore::outline_first() const noexcept {
  return outline.has_value() ? outline->first() : nullptr;
}

const ofd_outline_info* ViewCore::outline_at(int index) const noexcept {
  return outline.has_value() ? outline->at(index) : nullptr;
}

int ViewCore::page_count() const noexcept {
  return package ? static_cast<int>(package->pages().size()) : 0;
}

bool ViewCore::notify(ofd_event_type type, const char* message) noexcept {
  if (event_callback == nullptr) {
    return true;
  }
  ofd_event event{};
  event.type = type;
  event.page_index = current_page;
  event.zoom = zoom;
  // Two events carry words: the reason behind a failure, and the name of the backend the control
  // paints with. A backend announcement belongs to the control and not to a page, which is what the
  // -1 index says.
  if (type == OFD_EVENT_BACKEND_SELECTED) {
    event.page_index = -1;
  }
  event.message =
      type == OFD_EVENT_ERROR || type == OFD_EVENT_BACKEND_SELECTED ? message : nullptr;
  try {
    event_callback(event_user, &event);
    return true;
  } catch (...) {
    return false;
  }
}

void ViewCore::set_event_callback(ofd_event_cb callback, void* user) noexcept {
  debug_assert_ui_thread(hwnd);
  event_callback = callback;
  event_user = callback != nullptr ? user : nullptr;
}

void ViewCore::emit(ofd_event_type type, const char* message) noexcept {
  if (notify(type, message)) {
    return;
  }
  // A C++ callback that throws must not reach the C boundary, and the change it was shown is
  // already in effect, so there is nothing to roll back. The throw itself is what the callback
  // hears about next; a throw from that one is dropped, because by then there is nowhere left to
  // report it and the alternative would be to report it forever.
  try {
    last_error = "the event callback threw an exception";
  } catch (...) {
  }
  static_cast<void>(notify(OFD_EVENT_ERROR, last_error.c_str()));
}

void ViewCore::report_error(std::string message) noexcept {
  if (holding_reports) {
    try {
      held_reports.push_back(std::move(message));
    } catch (...) {
      // A report that cannot be held cannot be delivered either; the open it belongs to is
      // already the answer the host got.
    }
    return;
  }
  emit(OFD_EVENT_ERROR, message.c_str());
}

void ViewCore::flush_held_reports() noexcept {
  holding_reports = false;
  // Swapped out before the first callback runs, so a report raised by a re-entrant call is
  // reported as it happens instead of appending to the list being walked.
  std::vector<std::string> held;
  held.swap(held_reports);
  for (const std::string& message : held) {
    emit(OFD_EVENT_ERROR, message.c_str());
  }
}

const ofd::DisplayList* ViewCore::cached_page(int index) const noexcept {
  for (const CachedPage& cached : page_cache) {
    if (cached.index == index) {
      return &cached.list;
    }
  }
  return nullptr;
}

float ViewCore::page_width_dip(int index) const {
  // Whatever the caller asks about -- a callback may have closed the document or opened a
  // smaller one under a layout that is still running -- a page the open document does not have
  // is 0 DIP wide, not a read past the end of it.
  if (!package || index < 0 || index >= page_count()) {
    return 0.0f;
  }
  // The box the page's own content declares beats the one Document.xml does, because it is the box
  // the paint fills: a fit or a page offset measured against the other one disagrees with what the
  // client shows.
  const ofd::DisplayList* const list = cached_page(index);
  if (list != nullptr && list->width_dip > 0.0f) {
    return list->width_dip;
  }
  return ofd::mm_to_dip(package->pages()[static_cast<std::size_t>(index)].width_mm);
}

float ViewCore::page_height_dip(int index) const {
  if (!package || index < 0 || index >= page_count()) {
    return 0.0f;
  }
  const ofd::DisplayList* const list = cached_page(index);
  if (list != nullptr && list->height_dip > 0.0f) {
    return list->height_dip;
  }
  return ofd::mm_to_dip(package->pages()[static_cast<std::size_t>(index)].height_mm);
}

void ViewCore::invalidate() const {
  if (hwnd != nullptr) {
    ::InvalidateRect(hwnd, nullptr, FALSE);
  }
}

float ViewCore::content_height_dip() const noexcept {
  if (!package || page_count() == 0) {
    return 0.0f;
  }
  const auto last = static_cast<std::size_t>(page_count() - 1);
  const float top = last < page_tops_dip.size() ? page_tops_dip[last] : 0.0f;
  return top + page_height_dip(static_cast<int>(last));
}

float ViewCore::max_scroll_dip() const noexcept {
  if (client_height <= 0 || !(zoom > 0.0f)) {
    return 0.0f;
  }
  const float visible_dip =
      static_cast<float>(client_height) / dpi_scale() / zoom;
  const float furthest = content_height_dip() - visible_dip;
  return furthest > 0.0f ? furthest : 0.0f;
}

void ViewCore::scroll_to(float y) {
  const float clamped = std::clamp(y, 0.0f, max_scroll_dip());
  if (clamped == scroll_y_dip) {
    return;
  }
  scroll_y_dip = clamped;
  invalidate();
}

void ViewCore::scroll_by(float dy) { scroll_to(scroll_y_dip + dy); }

void ViewCore::zoom_about(float value, float anchor_client_y_dip) {
  const float clamped = clamp_zoom(value);
  if (clamped == zoom) {
    return;
  }
  // client row = (document row - scroll) * zoom, so keeping the document row under the anchor
  // under it means moving the scroll by what the new zoom took away.
  const float anchor_document_dip = scroll_y_dip + anchor_client_y_dip / zoom;
  zoom = clamped;
  // A zoom the reader made with the wheel is their own decision, like one a host sets: a resize
  // must not undo it.
  fit_mode = FitMode::Manual;
  scroll_to(anchor_document_dip - anchor_client_y_dip / zoom);
  // The scroll may land where it already was -- zooming out at the top of the document clamps to
  // the 0 it was at -- so the new zoom alone is the reason the client has to be painted again.
  invalidate();
  emit(OFD_EVENT_ZOOM_CHANGED);
}

void ViewCore::on_wheel(int delta, int client_y, bool control_down) {
  debug_assert_ui_thread(hwnd);
  if (!package || delta == 0) {
    return;
  }
  const float notches = static_cast<float>(delta) / static_cast<float>(WHEEL_DELTA);
  if (control_down) {
    zoom_about(zoom * std::pow(kZoomPerNotch, notches),
               static_cast<float>(client_y) / dpi_scale());
    return;
  }
  // A delta towards the user is negative and scrolls down the document, which is a later row.
  scroll_by(-notches * notch_scroll_dip(static_cast<float>(client_height) / dpi_scale()));
}

bool ViewCore::on_key(int virtual_key) {
  debug_assert_ui_thread(hwnd);
  if (!package || page_count() == 0) {
    return false;
  }
  switch (virtual_key) {
    case VK_NEXT:
      // The page keys walk the document and stop at its ends, so a key held down at the last page
      // changes nothing instead of failing.
      if (current_page + 1 < page_count()) {
        go_to_page(current_page + 1);
      }
      return true;
    case VK_PRIOR:
      if (current_page > 0) {
        go_to_page(current_page - 1);
      }
      return true;
    case VK_HOME:
      go_to_page(0);
      return true;
    case VK_END:
      go_to_page(page_count() - 1);
      return true;
    case VK_UP:
      scroll_by(-kScrollLineDip);
      return true;
    case VK_DOWN:
      scroll_by(kScrollLineDip);
      return true;
    default:
      return false;
  }
}

ViewCore* ViewCore::create(HWND parent, const ViewOptions& options) {
  if (!register_window_class()) {
    throw std::runtime_error("the control's window class could not be registered");
  }

  auto core = std::make_unique<ViewCore>();
  core->options = options;
  // A control inherits the DPI of the monitor its parent is on; WM_DPICHANGED corrects this
  // as soon as either moves to another one.
  core->dpi = dpi_of(parent);
  // The backend is made before the window: a machine that cannot draw at all is told about before
  // there is a window to paint, and a backend that cannot be attached afterwards takes the window
  // with it rather than leaving one behind.
  core->ensure_backend();

  const HWND hwnd = ::CreateWindowExW(0, kWindowClassName, L"", WS_CHILD | WS_VISIBLE, 0, 0, 0,
                                     0, parent, nullptr, ::GetModuleHandleW(nullptr), core.get());
  if (hwnd == nullptr) {
    throw std::runtime_error("the control window could not be created");
  }
  core->hwnd = hwnd;
  if (!core->backend->attach(hwnd, core->client_width, core->client_height, core->dpi)) {
    // The window is the core's now, and the core is about to be deleted: a window left holding a
    // pointer to it would be worse than the failure itself.
    ::DestroyWindow(hwnd);
    throw std::runtime_error("the graphics backend could not be attached to the control");
  }
  return core.release();
}

void ViewCore::open(const std::wstring& path) {
  debug_assert_ui_thread(hwnd);
  ofd::Package opened = ofd::Package::open_bytes(read_document(path));
  ofd::ResourceSet opened_resources = ofd::load_resources(opened);
  // Neither table survives a document change (see the backend's reset_document), and the previous
  // document's laid-out pages are stale the moment the package is replaced. Both are rebuilt
  // before the new document is committed, so nothing half-opened is left behind.
  backend->reset_document();
  package = std::move(opened);
  resources = std::move(opened_resources);
  // Before the first relayout(), so that an outline the host is handed always describes the
  // package that is open now: nothing about it is laid out or reported.
  outline.emplace(*package);

  current_page = 0;
  scroll_y_dip = 0.0f;
  page_cache.clear();
  // The stamps are laid out once, from the signatures the package carries, so the page that
  // shows a seal does not pay for parsing the seal's own package on every repaint.
  seals = ofd::load_seals(*package);
  // Read before the reports start being held, where the backend is fixed and non-null: a string
  // that cannot be allocated must not leave holding_reports true and swallow later reports.
  const std::string backend_name(render::to_string(backend->kind()));
  // Laying the page on show out to measure the fit is what finds a page whose text degraded, and
  // an OFD_EVENT_ERROR that arrived before OFD_EVENT_DOC_OPENED would describe a document the
  // host has not been told about yet. Those reports wait until the open has been announced.
  holding_reports = true;
  try {
    relayout();
  } catch (...) {
    // A layout that threw did not get as far as an open the host hears about, so there is nothing
    // left to hold the reports for.
    holding_reports = false;
    held_reports.clear();
    throw;
  }
  invalidate();
  // The backend was chosen when the control was created and never changes, but a host only has a
  // callback once it has created the control: announcing it on every open is how a host that
  // registered late -- or that is opening its second document -- hears which rasteriser paints its
  // pages. It goes before the document because it describes the control, not the document.
  emit(OFD_EVENT_BACKEND_SELECTED, backend_name.c_str());
  // The state is the new document's now, which is what the two events describe: there is a
  // document, and it shows its first page.
  emit(OFD_EVENT_DOC_OPENED);
  emit(OFD_EVENT_PAGE_CHANGED);
  flush_held_reports();
}

void ViewCore::close() {
  debug_assert_ui_thread(hwnd);
  package.reset();
  outline.reset();
  resources = ofd::ResourceSet{};
  page_cache.clear();
  seals = ofd::SealSet{};
  page_tops_dip.clear();
  current_page = 0;
  scroll_y_dip = 0.0f;
  zoom = 1.0f;
  // A control with no document has no page to fit, so it starts over the way it was created: the
  // zoom a host set, and with it the mode that stopped a resize from fitting, do not outlive the
  // document they were set for.
  fit_mode = FitMode::Width;
  backend->reset_document();
  invalidate();
}

void ViewCore::go_to_page(int index) {
  debug_assert_ui_thread(hwnd);
  if (!package) {
    throw std::invalid_argument("no document is open");
  }
  if (index < 0 || index >= page_count()) {
    throw std::out_of_range("page index out of range");
  }
  const bool changed = current_page != index;
  current_page = index;
  // Furthest change first: another page is another width, and a fit mode has to follow it. The
  // page's top is only known once the pages before it have been laid out.
  relayout();
  scroll_to(index < static_cast<int>(page_tops_dip.size())
                ? page_tops_dip[static_cast<std::size_t>(index)]
                : 0.0f);
  invalidate();
  // Only another page is a change; showing the one already on show leaves the host's picture of
  // the view right, and a page key held down at an end must not flood the callback.
  if (changed) {
    emit(OFD_EVENT_PAGE_CHANGED);
  }
}

void ViewCore::set_zoom(float value) {
  debug_assert_ui_thread(hwnd);
  const float previous = zoom;
  zoom = clamp_zoom(value);
  // A host that sets the zoom has said what it wants the page to be; a resize must not undo it.
  fit_mode = FitMode::Manual;
  // Zooming out fits more of the page into the client area, which may leave the view scrolled
  // past the new end.
  scroll_to(scroll_y_dip);
  invalidate();
  if (zoom != previous) {
    emit(OFD_EVENT_ZOOM_CHANGED);
  }
}

void ViewCore::fit(ofd_fit_mode mode) {
  debug_assert_ui_thread(hwnd);
  const float previous = zoom;
  switch (mode) {
    case OFD_FIT_WIDTH:
      fit_mode = FitMode::Width;
      relayout();
      break;
    case OFD_FIT_PAGE:
      fit_mode = FitMode::Page;
      relayout();
      break;
    case OFD_FIT_ACTUAL:
      fit_mode = FitMode::Manual;
      zoom = 1.0f;
      break;
    default:
      throw std::invalid_argument("unknown fit mode");
  }
  // The fit the mode just chose shows a different amount of the page, so the old scroll may be
  // past the new end.
  scroll_to(scroll_y_dip);
  invalidate();
  // A fit is the host asking for another zoom, so it is one change whichever way it arrived.
  if (zoom != previous) {
    emit(OFD_EVENT_ZOOM_CHANGED);
  }
}

void ViewCore::relayout() {
  page_tops_dip.clear();
  if (package) {
    const int count = page_count();
    if (count > 0) {
      // The page on show is laid out first, so the fit below is measured against the box that page
      // will paint at. A page the package cannot lay out costs the fallback size, not the layout.
      try {
        static_cast<void>(page_list(std::clamp(current_page, 0, count - 1)));
      } catch (const std::exception&) {
      }
      // Laying that page out is what reports a page whose text fell back to a system font, and
      // that report is the host's callback running: it may close the document, or open another
      // one and have it laid out itself. Nothing captured before the callback describes the view
      // any more once it has, so the document is read again here -- page_height_dip() answers 0
      // for an index the document no longer has, which is what keeps a shorter document to wrong
      // offsets instead of a read past its end -- and the offsets are collected in a vector of
      // their own, because the one the nested layout filled describes that document and not this
      // pass over it.
      if (!package) {
        // A closed document has cleared the offsets, the zoom and the scroll itself.
        return;
      }
      std::vector<float> tops;
      tops.reserve(package->pages().size());
      float top = 0.0f;
      for (int index = 0; index < page_count(); ++index) {
        tops.push_back(top);
        top += page_height_dip(index) + options.page_gap_dip;
      }
      page_tops_dip = std::move(tops);
    }
  }
  apply_fit();
  // A smaller client area, or a zoom that fits more of the page into one, can leave the view
  // scrolled past the end of the document.
  scroll_to(scroll_y_dip);
}

void ViewCore::apply_fit() {
  if (!package || page_count() == 0 || fit_mode == FitMode::Manual) {
    return;
  }
  if (client_width <= 0 || client_height <= 0) {
    return;
  }

  const int index = std::clamp(current_page, 0, page_count() - 1);
  const float width_dip = page_width_dip(index);
  if (!(width_dip > 0.0f)) {
    return;
  }
  // The fit is measured against the client area in DIP, so the zoom it produces is the same at
  // every DPI and the page still fills the window after a monitor change.
  const float client_dip_width = static_cast<float>(client_width) / dpi_scale();
  float value = client_dip_width / width_dip;
  const float height_dip = page_height_dip(index);
  if (fit_mode == FitMode::Page && height_dip > 0.0f) {
    const float client_dip_height = static_cast<float>(client_height) / dpi_scale();
    value = std::min(value, client_dip_height / height_dip);
  }
  zoom = clamp_zoom(value);
}

const ofd::DisplayList& ViewCore::lay_out_page(int index) {
  if (!package) {
    throw std::logic_error("no document is open");
  }
  if (index < 0 || index >= page_count()) {
    throw std::out_of_range("page index out of range");
  }

  // The page -- its content, its template pages, its resources and the seals that belong to it --
  // is laid out by the shared page path, which is what a windowless caller draws through too: one
  // page path, so the control cannot show a page this API draws any other way.
  std::string report;
  ofd::DisplayList laid_out = ofd::lay_out_page(*package, resources, seals, index, &report);
  // A page's one report is raised where the layout found it, and it is the host's callback
  // running: it may close the document or jump pages, so nothing collected before it describes
  // the view any more. The page is committed afterwards, and the reference returned is to what was
  // just pushed.
  if (!report.empty()) {
    report_error(std::move(report));
  }
  if (page_cache.size() >= kPageCacheLimit) {
    page_cache.erase(page_cache.begin());
  }
  page_cache.push_back(CachedPage{index, std::move(laid_out)});
  return page_cache.back().list;
}

const ofd::DisplayList& ViewCore::page_list(int index) {
  if (const ofd::DisplayList* const cached = cached_page(index)) {
    return *cached;
  }
  const ofd::DisplayList& laid_out = lay_out_page(index);
  // Text that fell back to another font is not the document as written, and the count the display
  // list carries is the one for this page: the font provider only keeps a running total for the
  // whole document, which says nothing about where the fallback is.
  const std::string reason = ofd::font_fallback_report(index, laid_out.degraded_font_count);
  if (reason.empty()) {
    return laid_out;
  }
  report_error(reason);
  // The host's callback may have re-entered the control -- jumped pages, resized it -- and every
  // layout goes into a three-page cache, so the page just laid out may be gone and the reference
  // to it stale. The page asked for is what comes back, laid out again if the re-entrant call
  // evicted it; that second layout reports nothing, so a callback that re-enters on every error
  // cannot recurse forever.
  if (const ofd::DisplayList* const still = cached_page(index)) {
    return *still;
  }
  return lay_out_page(index);
}

void ViewCore::ensure_backend() {
  if (backend != nullptr) {
    return;
  }
  // Direct2D unless the host asked for something else, and the fallback only where the host let the
  // control decide -- both resolved from its options by the API, so the choice here is one call. A
  // backend is fixed for the life of the control: the fonts, the decoded images and the surface all
  // belong to it, so this is the one place one is made, and nothing replaces it afterwards.
  std::string error;
  backend = render::create(options.backend_kind, options.allow_backend_fallback, &error);
  if (backend == nullptr) {
    throw BackendUnavailable(error.empty() ? "no graphics backend is available" : error);
  }
}

bool ViewCore::lost(std::int32_t status) const noexcept {
  return backend != nullptr && backend->lost(status);
}

void ViewCore::on_window_destroyed() noexcept {
  hwnd = nullptr;
  // The backend's surface presents to the window and everything it holds was built for painting
  // it, so it gives the window back here. The core outlives both, so the first thing that has to
  // stop happening is the paint path reaching for a window that is gone.
  if (backend != nullptr) {
    backend->detach();
  }
}

void ViewCore::apply_client_size(int width, int height) {
  client_width = width > 0 ? width : 0;
  client_height = height > 0 ? height : 0;

  if (backend != nullptr) {
    // The backend answers false only for a surface it could not resize: a lost device is not one,
    // it is what lost() and recover() are for, and the next paint handles it. Anything the backend
    // does report is worth reporting here, because the window shows the old size until it is
    // fixed.
    if (!backend->resize(client_width, client_height, dpi) && last_error.empty()) {
      last_error = "the client area could not be resized";
    }
  }
  relayout();
  invalidate();
}

void ViewCore::on_size(int width, int height) { apply_client_size(width, height); }

void ViewCore::on_dpi_changed(UINT new_dpi, int width, int height) {
  dpi = new_dpi != 0 ? new_dpi : kBaseDpi;
  // The pages are painted at `zoom * dpi / 96`, and the backend does the `dpi / 96`: telling it
  // the new DPI is what keeps the surface and the control's own layout at the same scale. The
  // client area may not have changed at all, so this re-lays out and resizes what needs it.
  apply_client_size(width, height);
}

void ViewCore::on_paint() {
  std::int32_t status = paint_frame();
  // A device reset ends the frame with D2DERR_RECREATE_TARGET, or takes the whole device with it.
  // The backend knows which of its statuses those are, rebuilds everything that belonged to the
  // device -- the font provider and the image cache included -- and the frame is painted once
  // more on the new one.
  if (lost(status)) {
    backend->recover();
    status = paint_frame();
  }
  // The interface promises 0 for a frame that painted -- every success code a backend's presenter
  // has, a positive one included -- and a failure code otherwise. A backend whose rasteriser has
  // no HRESULT maps its own success to 0 as well, so 0 is what a frame that painted came back
  // with.
  if (status == 0) {
    paint_retry_pending = false;
    return;
  }
  if (last_error.empty()) {
    last_error = status_text("painting the control", status);
  }
  // A frame that failed is a failure the host has no status to see: nothing was called that could
  // return one.
  emit(OFD_EVENT_ERROR, last_error.c_str());
  // The region this frame was for is already validated -- BeginPaint did that before the
  // pointer ever reached here -- so a failed frame would show as a blank client until
  // something else invalidated it. Anything but device loss (which just repainted above) asks
  // for one more frame, and one only: a failure that never clears must not spin the message
  // loop. The request is a flag rather than an InvalidateRect here, because EndPaint
  // validates the region again on the way out; the window procedure honours the flag after it.
  if (!lost(status) && !paint_retry_pending) {
    paint_retry_pending = true;
    paint_retry_requested = true;
  }
}

std::int32_t ViewCore::paint_frame() {
  if (hwnd == nullptr || client_width <= 0 || client_height <= 0) {
    return S_OK;
  }
  if (inject_paint_failure != S_OK) {
    const HRESULT injected = inject_paint_failure;
    inject_paint_failure = S_OK;
    return injected;
  }
  try {
    ensure_backend();
  } catch (const std::exception& error) {
    last_error = std::string("the graphics backend could not be created: ") + error.what();
    return E_FAIL;
  }

  // Only the pages the client area shows are laid out: a document with a thousand pages must not
  // cost a thousand layouts to paint one. The client shows in document DIP what it has in pixels
  // divided by the scale the pages are painted at -- a zoomed-out page puts more of the document
  // on screen than the client has rows, so the band cannot be measured in client DIP.
  const float scale = zoom * dpi_scale();
  const float view_top = scroll_y_dip;
  const float view_bottom = view_top + static_cast<float>(client_height) / scale;
  std::vector<render::PagePlacement> pages;
  // The frame's pages are owned here rather than borrowed from the page cache: laying out one page
  // reallocates the cache, and a cache at its limit drops the oldest page and moves the rest down,
  // so a reference taken for an earlier page is freed -- or points at another page's list -- by the
  // time the frame is handed to the backend. reserve() keeps the addresses of the pages already
  // collected stable, which is what the placements below point at.
  std::vector<ofd::DisplayList> frame_pages;
  bool page_failed = false;
  try {
    // Read once: laying a page out can re-enter the host -- a callback that opens a larger
    // document -- and a count that grew between the reservations and the loop would push
    // frame_pages past what was reserved, moving the placements already collected with it.
    const int count = page_count();
    frame_pages.reserve(static_cast<std::size_t>(count));
    pages.reserve(static_cast<std::size_t>(count));
    for (int index = 0; index < count; ++index) {
      const float top = index < static_cast<int>(page_tops_dip.size())
                            ? page_tops_dip[static_cast<std::size_t>(index)]
                            : 0.0f;
      if (top + page_height_dip(index) <= view_top || top >= view_bottom) {
        continue;
      }

      try {
        // A copy, because of the reallocation above; the page's layout is the expensive part and
        // it stays cached, so the frame's copy is the cost of the visible pages and nothing more.
        frame_pages.push_back(page_list(index));
      } catch (const std::exception& error) {
        // One page the package cannot read must not cost the pages around it.
        last_error = "page " + std::to_string(index + 1) + ": " + error.what();
        page_failed = true;
        continue;
      }
      // The scale is the zoom itself, in DIP: the backend multiplies it by its surface's
      // dpi / 96, so handing it `zoom * dpi_scale()` here would scale a 150% display's pages
      // twice. The offset is passed in document DIP, and the backend scales it with the page's own
      // coordinates -- the control does not pre-scale it.
      pages.push_back(render::PagePlacement{&frame_pages.back(), 0.0f, top - view_top, zoom});
    }
  } catch (const std::exception& error) {
    // Collecting the pages failed -- a layout that could not lay the document out at all, or the
    // frame's own list that could not be made. There is no frame to hand the backend.
    last_error = error.what();
    return E_FAIL;
  }

  // The frame is one span of the pages just collected, and the colour behind them is the one the
  // host created the control with.
  const std::int32_t status = backend->paint(render::Frame{pages, options.background_argb});
  if (page_failed) {
    // Reported once the frame is done with, so the callback cannot be handed a frame that is half
    // drawn.
    emit(OFD_EVENT_ERROR, last_error.c_str());
  }
  return status;
}

bool ViewCore::render_page_bitmap(int page0, float zoom_factor, render::Bitmap* out) {
  if (out == nullptr) {
    return false;
  }
  *out = render::Bitmap{};
  debug_assert_ui_thread(hwnd);
  if (backend == nullptr || !package) {
    return false;
  }
  if (page0 < 0 || page0 >= page_count() || !(zoom_factor > 0.0f) ||
      !std::isfinite(zoom_factor)) {
    return false;
  }
  // The backend says why it could not make the bitmap -- there is no device, or the rasteriser
  // refused the page -- and that reason is the one the host is told, the way a page that could not
  // be laid out says which page and what was wrong with it.
  std::string reason;
  try {
    const ofd::DisplayList& list = page_list(page0);
    // The control's DPI is folded into the scale here, because the backend rasterises at the scale
    // it is given: `dpi` only says what that scale was measured at, so a backend working in DIP
    // knows what to report and none of them scales a second time.
    if (backend->render_page(list, zoom_factor * dpi_scale(), dpi, out, &reason)) {
      return true;
    }
  } catch (const std::exception& error) {
    // A page the document cannot lay out is not a page there is a bitmap of.
    reason = error.what();
  }
  *out = render::Bitmap{};
  last_error = "page " + std::to_string(page0 + 1) + ": " +
               (reason.empty() ? "the page could not be rendered" : reason);
  return false;
}

namespace {

LRESULT CALLBACK view_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_NCCREATE) {
    const auto* const create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
  }
  ViewCore* const core = core_of_window(hwnd);

  // Nothing may cross back into user32: an exception unwinding into the message loop has no
  // handler on the other side of it. The message is lost, so the failure is only recorded.
  try {
    switch (message) {
      case WM_NCCREATE:
        // A control window without a core is not a control: refuse it rather than create one
        // whose messages have nowhere to go.
        return core != nullptr ? TRUE : FALSE;
      case WM_PAINT: {
        PAINTSTRUCT paint{};
        ::BeginPaint(hwnd, &paint);
        if (core != nullptr) {
          core->on_paint();
        }
        ::EndPaint(hwnd, &paint);
        // EndPaint validates the region the frame was handed, and with it any invalidation the
        // frame itself made, so a failed frame can only be asked for again from here.
        if (core != nullptr && core->paint_retry_requested) {
          core->paint_retry_requested = false;
          ::InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
      }
      case WM_ERASEBKGND:
        // The paint handler clears the whole client; letting Windows erase first would only
        // flicker.
        return 1;
      case WM_MOUSEWHEEL:
        if (core != nullptr) {
          // A wheel message carries the pointer in screen coordinates; the zoom is anchored to a
          // client row, so the pointer has to be converted first.
          POINT pointer{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))};
          ::ScreenToClient(hwnd, &pointer);
          core->on_wheel(GET_WHEEL_DELTA_WPARAM(wparam), pointer.y,
                         (GET_KEYSTATE_WPARAM(wparam) & MK_CONTROL) != 0);
        }
        return 0;
      case WM_KEYDOWN:
        // A key the control does not answer is left to the system, so a host that gave it the
        // focus keeps its own keyboard handling.
        if (core != nullptr && core->on_key(static_cast<int>(wparam))) {
          return 0;
        }
        break;
      case WM_LBUTTONDOWN:
        // A click is how the control gets the focus, and with it the page keys.
        ::SetFocus(hwnd);
        return 0;
      case WM_SIZE:
        if (core != nullptr) {
          core->on_size(LOWORD(lparam), HIWORD(lparam));
        }
        return 0;
      case WM_DPICHANGED:
        // A host forwards this message to the control when it wants the new DPI to arrive at
        // once. Its lparam is the rectangle the system suggests for the window the message was
        // meant for -- the host's own frame -- so a control that moved itself onto it would jump
        // out of the layout its host gave it. Only the DPI is taken here; the system tells the
        // child about the change itself through WM_DPICHANGED_AFTERPARENT.
        if (core != nullptr) {
          RECT client{};
          ::GetClientRect(hwnd, &client);
          core->on_dpi_changed(HIWORD(wparam), client.right, client.bottom);
        }
        return 0;
      case WM_DPICHANGED_AFTERPARENT:
        // Sent to every child whose parent moved to a monitor of another DPI, so the control
        // picks the new scale up without the host forwarding anything. The message carries no
        // DPI of its own: the window's is asked for.
        if (core != nullptr) {
          RECT client{};
          ::GetClientRect(hwnd, &client);
          core->on_dpi_changed(dpi_of(hwnd), client.right, client.bottom);
        }
        return 0;
      case WM_NCDESTROY:
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        // The core is not deleted here: the host may have destroyed this window by
        // destroying its own, without ever calling ofd_view_destroy, and the handle it holds
        // must still be readable afterwards. ofd_view_destroy owns the delete.
        if (core != nullptr) {
          core->on_window_destroyed();
        }
        return 0;
      default:
        break;
    }
  } catch (...) {
    if (core != nullptr) {
      try {
        core->last_error = "an exception escaped the control's window procedure";
      } catch (...) {
      }
    }
    return 0;
  }
  return ::DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace

}  // namespace ofd::ui
