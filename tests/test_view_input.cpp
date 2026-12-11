// Tests for what the control does with input and what it tells its host: the wheel, the keys,
// the pointer that gives it the focus, and the event callback. Headless like the rest of the
// view tests -- the control is a child of a WS_POPUP window that is never shown -- so every
// message is sent to the control's own window and every assertion is on the state the API
// reports or on a callback's own record.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include "ofd_fixture.hpp"
#include "ofdview/ofdview.h"
#include "render/d2d/d2d_backend.hpp"
#include "test_framework.hpp"
#include "view/view_core.hpp"
#include "window_host.hpp"

namespace {

using ofd::test::MessageWindow;
using ofd::ui::ViewCore;

// A package written to a temporary file, because ofd_view_open takes a path: the bytes a test
// builds have to reach the disk. Removed again when the test ends.
class TemporaryPackage {
 public:
  explicit TemporaryPackage(std::vector<std::byte> bytes) {
    static int counter = 0;
    std::error_code error;
    path_ = std::filesystem::temp_directory_path(error) /
            ("ofdview_input_" + std::to_string(::GetCurrentProcessId()) + "_" +
             std::to_string(++counter) + ".ofd");
    wide_path_ = path_.wstring();
    std::ofstream file(path_, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  }

  ~TemporaryPackage() {
    std::error_code error;
    std::filesystem::remove(path_, error);
  }

  TemporaryPackage(const TemporaryPackage&) = delete;
  TemporaryPackage& operator=(const TemporaryPackage&) = delete;

  const wchar_t* path() const noexcept { return wide_path_.c_str(); }

 private:
  std::filesystem::path path_;
  std::wstring wide_path_;
};

// The control, destroyed with the test that made it.
class View {
 public:
  explicit View(HWND parent) {
    static_cast<void>(ofd_view_create(parent, nullptr, &view_));
  }

  ~View() { ofd_view_destroy(view_); }

  View(const View&) = delete;
  View& operator=(const View&) = delete;

  ofd_view* get() const noexcept { return view_; }
  ViewCore* core() const noexcept { return ofd::ui::core_of(view_); }
  HWND hwnd() const noexcept { return ofd_view_hwnd(view_); }

  // Sizes the control the way a host would, which is what makes WM_SIZE arrive.
  void resize(int width, int height) { ::MoveWindow(hwnd(), 0, 0, width, height, FALSE); }

  // Pins the DPI and the client size, so a test measures in DIP with one DIP per pixel.
  void use_96_dpi(int width, int height) { core()->on_dpi_changed(96, width, height); }

 private:
  ofd_view* view_{nullptr};
};

// Page sizes are written as the shortest decimal that round-trips, so the package layer reads
// back exactly the value the test passed in.
std::string format_mm(float value) {
  char buffer[32];
  std::snprintf(buffer, sizeof buffer, "%g", static_cast<double>(value));
  return buffer;
}

// A package of `content_children` pages whose Document.xml PageArea says doc_w_mm x doc_h_mm and
// whose own Content.xml files say content_w_mm x content_h_mm. The two boxes are allowed to
// disagree, which is what a document laid out at a page size other than the one it declares
// looks like; each page's `content_children` is the XML inside its `ofd:Content`, so an empty
// string is a blank page.
std::vector<std::byte> make_pages_ofd(const std::vector<std::string>& content_children,
                                      float doc_w_mm, float doc_h_mm, float content_w_mm,
                                      float content_h_mm) {
  if (content_children.empty()) {
    throw std::invalid_argument("test make_pages_ofd: a package needs a page");
  }
  const std::string doc_box =
      "0 0 " + format_mm(doc_w_mm) + " " + format_mm(doc_h_mm);
  const std::string content_box =
      "0 0 " + format_mm(content_w_mm) + " " + format_mm(content_h_mm);

  ofd::test::ZipWriter writer;
  writer.add("OFD.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
             "<ofd:OFD xmlns:ofd=\"http://www.ofdspec.org/2016\" DocType=\"OFD\" Version=\"1.0\">"
             "<ofd:DocBody><ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody>"
             "</ofd:OFD>");

  std::string document = "<ofd:Document xmlns:ofd=\"http://www.ofdspec.org/2016\">"
                         "<ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>" +
                         doc_box + "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData>"
                                   "<ofd:Pages>";
  for (std::size_t index = 0; index < content_children.size(); ++index) {
    document += "<ofd:Page ID=\"" + std::to_string(index + 1) + "\" BaseLoc=\"Pages/Page_" +
                std::to_string(index) + "/Content.xml\"/>";
  }
  document += "</ofd:Pages></ofd:Document>";
  writer.add("Doc_0/Document.xml", document);

  for (std::size_t index = 0; index < content_children.size(); ++index) {
    writer.add("Doc_0/Pages/Page_" + std::to_string(index) + "/Content.xml",
               "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
               "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
               "<ofd:Area><ofd:PhysicalBox>" +
                   content_box +
                   "</ofd:PhysicalBox></ofd:Area><ofd:Content>" + content_children[index] +
                   "</ofd:Content></ofd:Page>");
  }
  return writer.finish();
}

// The same, with every page's own box the size Document.xml declares.
std::vector<std::byte> make_pages_ofd(const std::vector<std::string>& content_children) {
  return make_pages_ofd(content_children, 210.0f, 297.0f, 210.0f, 297.0f);
}

// A one-page package whose page draws text in a font the package itself ships, so laying that
// page out reads a file out of the archive besides the page's own XML.
std::vector<std::byte> make_embedded_font_ofd() {
  ofd::test::ZipWriter writer;
  writer.add("OFD.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
             "<ofd:OFD xmlns:ofd=\"http://www.ofdspec.org/2016\" DocType=\"OFD\" "
             "Version=\"1.0\"><ofd:DocBody><ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot>"
             "</ofd:DocBody></ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
             "<ofd:Document xmlns:ofd=\"http://www.ofdspec.org/2016\">"
             "<ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 297</ofd:PhysicalBox>"
             "</ofd:PageArea><ofd:PublicRes BaseLoc=\"Res\">PublicRes.xml</ofd:PublicRes>"
             "</ofd:CommonData><ofd:Pages>"
             "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
             "</ofd:Pages></ofd:Document>");
  writer.add("Doc_0/Res/PublicRes.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
             "<ofd:Res xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Fonts>"
             "<ofd:Font ID=\"10\" FontName=\"Embedded\" FamilyName=\"Embedded\" "
             "BaseLoc=\"font.ttf\"/></ofd:Fonts></ofd:Res>");
  // The layout only reads the file; whether its bytes are a font is the renderer's business.
  writer.add("Doc_0/Res/font.ttf", "not really a font");
  writer.add("Doc_0/Pages/Page_0/Content.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
             "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
             "<ofd:Area><ofd:PhysicalBox>0 0 210 297</ofd:PhysicalBox></ofd:Area>"
             "<ofd:Content><ofd:Layer>"
             "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"4\" Boundary=\"10 10 100 10\">"
             "<ofd:TextCode X=\"0\" Y=\"0\">Cached</ofd:TextCode>"
             "</ofd:TextObject></ofd:Layer></ofd:Content></ofd:Page>");
  return writer.finish();
}

// Text that names a font the package does not ship: the layout still lays it out, with the runs
// falling back to a system font and counted in DisplayList::degraded_font_count.
constexpr char kUnresolvedFontText[] =
    "<ofd:Layer>"
    "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"4\" Boundary=\"10 10 100 10\">"
    "<ofd:TextCode X=\"0\" Y=\"0\">Hello</ofd:TextCode>"
    "</ofd:TextObject>"
    "</ofd:Layer>";

// Everything the control reported, in the order it reported it.
struct EventLog;

// The callback itself: a free function, because the event API takes a plain function pointer.
void record_event(void* user, const ofd_event* event);

// A host that changes the page from inside an error report, which is re-entering the control from
// the callback it is running.
struct PageJump;

void jump_on_error(void* user, const ofd_event* event);

// A host that replaces the document from inside an error report: closing it, or opening another
// one, while the layout that raised the report is still running.
struct DocumentChange;

void close_on_error(void* user, const ofd_event* event);
void open_on_error(void* user, const ofd_event* event);

struct EventLog {
  struct Entry {
    ofd_event_type type{OFD_EVENT_DOC_OPENED};
    int page_index{0};
    float zoom{0.0f};
    bool has_message{false};
    std::string message;
  };

  std::vector<Entry> entries;
  // Set to make the callback throw, which is a thing a host's own C++ callback may do.
  bool throw_on_page_changed{false};

  void install(ofd_view* view) { ofd_view_set_event_callback(view, &record_event, this); }
};

void record_event(void* user, const ofd_event* event) {
  auto* const log = static_cast<EventLog*>(user);
  EventLog::Entry entry;
  entry.type = event->type;
  entry.page_index = event->page_index;
  entry.zoom = event->zoom;
  entry.has_message = event->message != nullptr;
  entry.message = event->message != nullptr ? event->message : "";
  log->entries.push_back(entry);
  if (log->throw_on_page_changed && event->type == OFD_EVENT_PAGE_CHANGED) {
    throw std::runtime_error("the test callback refused the event");
  }
}

struct PageJump {
  ofd_view* view{nullptr};
  int page{0};
  int jumps{0};
};

// Jumps to another page the first time the control reports an error: the jump lays pages out, so
// it happens in the middle of the layout that raised the report.
void jump_on_error(void* user, const ofd_event* event) {
  auto* const jump = static_cast<PageJump*>(user);
  if (event->type == OFD_EVENT_ERROR && jump->jumps == 0) {
    ++jump->jumps;
    static_cast<void>(ofd_view_go_to_page(jump->view, jump->page));
  }
}

struct DocumentChange {
  ofd_view* view{nullptr};
  // The package a re-entrant open opens; unused by the closing callback.
  const wchar_t* path{nullptr};
  int changes{0};
};

// Acts once, the way a host reacting to one error would: a callback that reacted to every report
// would recurse through the layouts of the documents it opened.
void close_on_error(void* user, const ofd_event* event) {
  auto* const change = static_cast<DocumentChange*>(user);
  if (event->type == OFD_EVENT_ERROR && change->changes == 0) {
    ++change->changes;
    ofd_view_close(change->view);
  }
}

void open_on_error(void* user, const ofd_event* event) {
  auto* const change = static_cast<DocumentChange*>(user);
  if (event->type == OFD_EVENT_ERROR && change->changes == 0) {
    ++change->changes;
    static_cast<void>(ofd_view_open(change->view, change->path));
  }
}

// Sends WM_MOUSEWHEEL the way the system does: the pointer in screen coordinates in the lparam --
// the control turns those back into a client position -- the key state in the high word of the
// wparam, and the wheel delta in the low one.
void send_wheel(HWND control, int delta, int client_x, int client_y, bool control_down) {
  POINT pointer{client_x, client_y};
  ::ClientToScreen(control, &pointer);
  const WPARAM keys = control_down ? MK_CONTROL : 0;
  ::SendMessage(control, WM_MOUSEWHEEL, MAKEWPARAM(keys, static_cast<WORD>(delta)),
                MAKELPARAM(pointer.x, pointer.y));
}

void send_key(HWND control, int virtual_key) {
  ::SendMessage(control, WM_KEYDOWN, static_cast<WPARAM>(virtual_key), 0);
}

// One rendered page, with the same byte layout ViewCore::render_page_bitmap reports.
struct PageBitmap {
  int width{0};
  int height{0};
  int stride{0};
  std::vector<std::uint8_t> pixels;
};

// Renders one page of the control offscreen, reporting whether it produced a bitmap at all.
bool render_page(const View& view, int page, float zoom, PageBitmap* out) {
  ofd::render::Bitmap bitmap;
  if (!view.core()->render_page_bitmap(page, zoom, &bitmap)) {
    *out = PageBitmap{};
    return false;
  }
  out->width = bitmap.width;
  out->height = bitmap.height;
  out->stride = bitmap.stride;
  out->pixels = std::move(bitmap.pixels);
  return true;
}

// The control's backend as the Direct2D one it is, or null when it is not. The cases that call this
// are marked as needing Direct2D, so they run in the entry where a control created with AUTO paints
// through it.
ofd::render::D2dBackend* d2d_backend_of(ofd_view* handle) {
  ofd::render::Backend* const backend = ofd::ui::core_of(handle)->backend.get();
  if (backend == nullptr || backend->kind() != ofd::render::BackendKind::Direct2D) {
    return nullptr;
  }
  return static_cast<ofd::render::D2dBackend*>(backend);
}

}  // namespace

TEST(view_events_fire_in_order) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  EventLog log;
  log.install(view.get());

  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  // Opening decides three things: which backend the control paints with, that there is a document,
  // and that it shows its first page. The backend was settled when the control was created -- it is
  // announced here because a host registers its callback afterwards -- and it describes no page.
  REQUIRE(log.entries.size() == std::size_t{3});
  CHECK(log.entries[0].type == OFD_EVENT_BACKEND_SELECTED);
  CHECK_EQ(log.entries[0].page_index, -1);
  CHECK(log.entries[0].has_message);
  CHECK_EQ(log.entries[0].message,
           std::string(ofd::render::to_string(view.core()->backend->kind())));
  CHECK(log.entries[1].type == OFD_EVENT_DOC_OPENED);
  CHECK_EQ(log.entries[1].page_index, 0);
  CHECK(log.entries[2].type == OFD_EVENT_PAGE_CHANGED);
  CHECK_EQ(log.entries[2].page_index, 0);
  // An event describes the state after the change, and only an error and the backend announcement
  // carry a message.
  CHECK_EQ(log.entries[2].zoom, ofd_view_zoom(view.get()));
  CHECK(!log.entries[1].has_message);
  CHECK(!log.entries[2].has_message);

  REQUIRE(ofd_view_go_to_page(view.get(), 1) == OFD_OK);
  REQUIRE(log.entries.size() == std::size_t{4});
  CHECK(log.entries[3].type == OFD_EVENT_PAGE_CHANGED);
  CHECK_EQ(log.entries[3].page_index, 1);

  // Going to the page already on show changes nothing, so it raises nothing.
  REQUIRE(ofd_view_go_to_page(view.get(), 1) == OFD_OK);
  CHECK_EQ(log.entries.size(), std::size_t{4});

  // A zoom is the third kind of change the host is told about.
  ofd_view_set_zoom(view.get(), 2.0f);
  REQUIRE(log.entries.size() == std::size_t{5});
  CHECK(log.entries[4].type == OFD_EVENT_ZOOM_CHANGED);
  CHECK_EQ(log.entries[4].zoom, 2.0f);
  CHECK(!log.entries[4].has_message);
}

TEST(view_event_callback_exception_is_contained) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  EventLog log;
  log.throw_on_page_changed = true;
  log.install(view.get());

  // A callback that throws must not reach the caller of the API: the open still happened.
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  CHECK_EQ(ofd_view_page_count(view.get()), 3);
  REQUIRE(ofd_view_go_to_page(view.get(), 1) == OFD_OK);
  CHECK_EQ(ofd_view_current_page(view.get()), 1);

  // The throw is reported, and it comes back to the callback as the event that says so.
  REQUIRE(std::strlen(ofd_view_last_error(view.get())) > 0);
  REQUIRE(!log.entries.empty());
  CHECK(log.entries.back().type == OFD_EVENT_ERROR);
  CHECK(log.entries.back().has_message);
  CHECK(std::strlen(log.entries.back().message.c_str()) > 0);

  // And the view is still the one the events described: nothing was rolled back.
  ofd_view_set_zoom(view.get(), 2.0f);
  CHECK_EQ(ofd_view_zoom(view.get()), 2.0f);
  REQUIRE(ofd_view_go_to_page(view.get(), 2) == OFD_OK);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);
}

TEST(view_degraded_fonts_are_reported_per_page) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  // Two pages, the second one's text naming a font the package does not ship. The display list
  // counts that page's degraded runs, so the report is that page's own rather than a total of every
  // page's.
  const TemporaryPackage package(make_pages_ofd({"", kUnresolvedFontText}));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);

  EventLog log;
  log.install(view.get());
  REQUIRE(ofd_view_go_to_page(view.get(), 1) == OFD_OK);
  // Laying a page out is what reports it, and a frame is what lays out whatever nothing has yet.
  ::SendMessage(view.hwnd(), WM_PAINT, 0, 0);

  int errors = 0;
  std::string message;
  for (const EventLog::Entry& entry : log.entries) {
    if (entry.type == OFD_EVENT_ERROR) {
      ++errors;
      message = entry.message;
    }
  }
  CHECK_EQ(errors, 1);
  CHECK(message.find("page 2") != std::string::npos);
  CHECK(view.core()->borrow_page_display_list(1).degraded_font_count > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, view_destroy_during_no_paint_is_safe) {
  // A control that was created, opened and sized but never painted: no surface, no target and
  // no laid-out frame behind it, and destroying it has to be as safe as destroying one that has
  // been on screen.
  MessageWindow host;
  ofd_view* view = nullptr;
  REQUIRE(ofd_view_create(host.get(), nullptr, &view) == OFD_OK);
  REQUIRE(view != nullptr);
  const HWND control = ofd_view_hwnd(view);
  REQUIRE(control != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view, package.path()) == OFD_OK);
  ::MoveWindow(control, 0, 0, 400, 400, FALSE);
  ofd_view_set_zoom(view, 2.0f);
  const ofd::render::D2dBackend* const backend = d2d_backend_of(view);
  REQUIRE(backend != nullptr);
  CHECK(!backend->has_surface_for_testing());

  ofd_view_destroy(view);
  CHECK(IsWindow(control) == FALSE);
}

TEST(view_wheel_scrolls_down) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);
  ofd_view_set_zoom(view.get(), 1.0f);
  CHECK_EQ(view.core()->scroll_y_dip, 0.0f);

  // A notch towards the user scrolls the document down by more than nothing and by no more than
  // the client area: how much a notch is worth is the system's setting, and WHEEL_PAGESCROLL --
  // what a touchpad or a "scroll a screen at a time" mouse reports -- makes it the whole page.
  send_wheel(view.hwnd(), -WHEEL_DELTA, 400, 300, false);
  const float one_notch = view.core()->scroll_y_dip;
  CHECK(one_notch > 0.0f);
  CHECK(one_notch <= 600.0f);

  // The step follows the delta, so whatever the system says a notch is worth cancels out.
  REQUIRE(ofd_view_go_to_page(view.get(), 0) == OFD_OK);
  CHECK_EQ(view.core()->scroll_y_dip, 0.0f);
  send_wheel(view.hwnd(), -2 * WHEEL_DELTA, 400, 300, false);
  CHECK(std::abs(view.core()->scroll_y_dip - 2.0f * one_notch) < 0.01f);

  // And a notch away from the user scrolls back up by the same step.
  const float scrolled = view.core()->scroll_y_dip;
  send_wheel(view.hwnd(), WHEEL_DELTA, 400, 300, false);
  CHECK(std::abs(view.core()->scroll_y_dip - (scrolled - one_notch)) < 0.01f);

  // The top of the document is as far up as it goes.
  send_wheel(view.hwnd(), WHEEL_DELTA, 400, 300, false);
  CHECK_EQ(view.core()->scroll_y_dip, 0.0f);
}

TEST(view_wheel_at_bottom_does_not_overscroll) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);
  ofd_view_set_zoom(view.get(), 1.0f);

  // The limit is the document's own height less the client area: at 96 DPI and 100% one DIP is
  // one pixel, so the client shows exactly its height in document DIP.
  const ofd::DisplayList& last = view.core()->borrow_page_display_list(2);
  const float content_height = view.core()->page_tops_dip[2] + last.height_dip;
  const float limit = content_height - 600.0f;
  CHECK(limit > 0.0f);

  for (int notch = 0; notch < 200; ++notch) {
    send_wheel(view.hwnd(), -WHEEL_DELTA, 400, 300, false);
  }
  CHECK(std::abs(view.core()->scroll_y_dip - limit) < 0.5f);

  // One more notch at the bottom changes nothing: the view does not scroll past the document.
  send_wheel(view.hwnd(), -WHEEL_DELTA, 400, 300, false);
  CHECK(std::abs(view.core()->scroll_y_dip - limit) < 0.5f);

  // Up from the bottom moves again, so it is the end of the document that stopped it.
  send_wheel(view.hwnd(), WHEEL_DELTA, 400, 300, false);
  CHECK(view.core()->scroll_y_dip < limit);
}

TEST(view_ctrl_wheel_zooms_around_cursor) {
  // A shown host, because the last assertion reads the update region and Windows only accumulates
  // one for a window it considers visible.
  MessageWindow host(true);
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_WIDTH) == OFD_OK);
  CHECK(view.core()->fit_mode == ViewCore::FitMode::Width);

  // Scrolled away from the top, so the anchor has something to hold on to.
  send_wheel(view.hwnd(), -WHEEL_DELTA, 400, 300, false);
  const float zoom_before = ofd_view_zoom(view.get());
  REQUIRE(view.core()->scroll_y_dip > 0.0f);

  // The document point under the pointer: client row = (document - scroll) * zoom.
  constexpr int kAnchorRow = 300;
  const float document_row =
      view.core()->scroll_y_dip + static_cast<float>(kAnchorRow) / zoom_before;

  send_wheel(view.hwnd(), WHEEL_DELTA, 400, kAnchorRow, true);
  const float zoomed = ofd_view_zoom(view.get());
  CHECK(zoomed > zoom_before);
  // The same document row is still under the pointer, which is what an anchored zoom means.
  const float row_after =
      (document_row - view.core()->scroll_y_dip) * zoomed;
  CHECK(std::abs(row_after - static_cast<float>(kAnchorRow)) < 0.01f);
  // A zoom the reader made is their own decision: a resize must not undo it.
  CHECK(view.core()->fit_mode == ViewCore::FitMode::Manual);

  // Zooming out at the top of the document moves nothing: the anchored scroll clamps to the 0 it
  // was already at, so the new zoom alone is the reason the client is stale.
  REQUIRE(ofd_view_go_to_page(view.get(), 0) == OFD_OK);
  CHECK_EQ(view.core()->scroll_y_dip, 0.0f);
  ::ValidateRect(view.hwnd(), nullptr);
  send_wheel(view.hwnd(), -WHEEL_DELTA, 400, kAnchorRow, true);
  CHECK(ofd_view_zoom(view.get()) < zoomed);
  RECT dirty{};
  CHECK(::GetUpdateRect(view.hwnd(), &dirty, FALSE) != FALSE);
}

TEST(view_paint_cull_follows_the_zoom) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);
  // Fitting the whole page zooms out below 100%, so the client shows more document rows than it
  // has pixels.
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_PAGE) == OFD_OK);
  const float zoom = ofd_view_zoom(view.get());
  REQUIRE(zoom < 1.0f);

  // Scrolled so the second page's top is 500 client pixels below the client's top: on screen, with
  // the top 100 pixels of the page showing, and yet past a client height of document rows -- the
  // band a cull measured in screen rows instead of document rows skips.
  const float second_top = view.core()->page_tops_dip[1];
  view.core()->scroll_to(second_top - 500.0f / zoom);
  REQUIRE(view.core()->scroll_y_dip < second_top);
  REQUIRE(second_top - view.core()->scroll_y_dip > 600.0f);

  // The frame is what has to lay the page out: a resize lays out only the page on show.
  view.core()->document->drop_cached_layouts();
  ::SendMessage(view.hwnd(), WM_PAINT, 0, 0);
  CHECK(view.core()->last_error.empty());
  // The first page is partly on screen too, and the third is two pages down and is not.
  // The frame laid out the two pages it painted, and only them: the third is two pages down.
  REQUIRE(view.core()->document->holds_layout(0));
  REQUIRE(view.core()->document->holds_layout(1));
  CHECK(!view.core()->document->holds_layout(2));
}

TEST(view_open_is_reported_before_a_page_failure) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  // The first page's text names a font the package does not ship, so laying it out -- which the
  // open does to measure the fit -- already has something to report. The host hears which backend it
  // is talking to, then about the document, and only then that the document has a problem with it.
  const TemporaryPackage package(make_pages_ofd({kUnresolvedFontText, ""}));
  EventLog log;
  log.install(view.get());
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  REQUIRE(log.entries.size() == std::size_t{4});
  CHECK(log.entries[0].type == OFD_EVENT_BACKEND_SELECTED);
  CHECK(log.entries[1].type == OFD_EVENT_DOC_OPENED);
  CHECK(log.entries[2].type == OFD_EVENT_PAGE_CHANGED);
  CHECK(log.entries[3].type == OFD_EVENT_ERROR);
  CHECK(log.entries[3].message.find("page 1") != std::string::npos);
}

TEST(view_page_list_answers_with_the_page_it_was_asked_for) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(make_pages_ofd({kUnresolvedFontText, ""}));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);

  PageJump jump;
  jump.view = view.get();
  jump.page = 1;
  ofd_view_set_event_callback(view.get(), &jump_on_error, &jump);

  // Laid out from scratch, so the report comes out of the layout itself: the callback jumps to the
  // second page, which lays that page out too, in the middle of the call asking for the first.
  view.core()->document->drop_cached_layouts();
  const ofd::DisplayList& first = view.core()->borrow_page_display_list(0);
  CHECK_EQ(jump.jumps, 1);
  CHECK_EQ(ofd_view_current_page(view.get()), 1);
  // The page that comes back is the one that was asked for, not whatever the callback left newest
  // in the cache -- the paint loop draws it at the first page's offset.
  CHECK(first.degraded_font_count > 0);
}

TEST(view_close_from_a_callback_during_layout_is_safe) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  // Two pages, the second one's text naming a font the package does not ship, so laying that
  // page out reports an error in the middle of the layout go_to_page() asked for.
  const TemporaryPackage package(make_pages_ofd({"", kUnresolvedFontText}));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);

  DocumentChange closer;
  closer.view = view.get();
  ofd_view_set_event_callback(view.get(), &close_on_error, &closer);

  // The callback closes the document under the layout that is still measuring its pages. The
  // layout has to notice that its document is gone instead of reading it afterwards.
  REQUIRE(ofd_view_go_to_page(view.get(), 1) == OFD_OK);
  CHECK_EQ(closer.changes, 1);

  // And the view is the one a close leaves behind, which is what the API documents for it.
  CHECK_EQ(ofd_view_page_count(view.get()), 0);
  CHECK_EQ(ofd_view_current_page(view.get()), 0);
  CHECK_EQ(ofd_view_zoom(view.get()), 1.0f);
  CHECK(view.core()->fit_mode == ViewCore::FitMode::Width);
  CHECK(view.core()->page_tops_dip.empty());

  // The control is still usable: a closed document leaves nothing behind to paint.
  ::SendMessage(view.hwnd(), WM_PAINT, 0, 0);
  CHECK(view.core()->last_error.empty());
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  CHECK_EQ(ofd_view_page_count(view.get()), 2);
}

TEST(view_open_from_a_callback_during_layout_is_safe) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(make_pages_ofd({"", kUnresolvedFontText}));
  // A one-page document: shorter than the one whose second page raises the report, so the layout
  // that raised it would walk off the end of the package it started with.
  const TemporaryPackage one_page(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);

  DocumentChange opener;
  opener.view = view.get();
  opener.path = one_page.path();
  ofd_view_set_event_callback(view.get(), &open_on_error, &opener);

  REQUIRE(ofd_view_go_to_page(view.get(), 1) == OFD_OK);
  CHECK_EQ(opener.changes, 1);

  // The document on show is the one the callback opened, laid out as an open leaves it.
  CHECK_EQ(ofd_view_page_count(view.get()), 1);
  CHECK_EQ(ofd_view_current_page(view.get()), 0);
  REQUIRE(view.core()->document != nullptr);
  CHECK_EQ(view.core()->page_tops_dip.size(), std::size_t{1});
  CHECK_EQ(view.core()->page_tops_dip[0], 0.0f);
  ::SendMessage(view.hwnd(), WM_PAINT, 0, 0);
  CHECK(view.core()->last_error.empty());
}

TEST(view_relaying_a_page_reads_no_entry_again) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(make_embedded_font_ofd());
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);
  REQUIRE(view.core()->document != nullptr);
  // The open laid the first page out to measure the fit, which inflated the font's file.
  const int after_open = view.core()->document->package().extract_count();
  CHECK(after_open > 0);

  // Laying the same page out again -- which is what a zoom, a resize and a page change all do --
  // goes through the package's entry cache: neither the page's XML nor its font is inflated a
  // second time.
  view.core()->document->drop_cached_layouts();
  const ofd::DisplayList& list = view.core()->borrow_page_display_list(0);
  CHECK_EQ(list.embedded_fonts.size(), std::size_t{1});
  CHECK_EQ(view.core()->document->package().extract_count(), after_open);
}

TEST(view_keyboard_pagedown_advances_page) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);
  ofd_view_set_zoom(view.get(), 1.0f);

  send_key(view.hwnd(), VK_NEXT);
  CHECK_EQ(ofd_view_current_page(view.get()), 1);
  CHECK(std::abs(view.core()->scroll_y_dip - view.core()->page_tops_dip[1]) < 0.5f);

  send_key(view.hwnd(), VK_NEXT);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);

  // A page key at the end of the document stays there instead of failing.
  send_key(view.hwnd(), VK_NEXT);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);
  CHECK(std::strlen(ofd_view_last_error(view.get())) == 0);

  send_key(view.hwnd(), VK_PRIOR);
  CHECK_EQ(ofd_view_current_page(view.get()), 1);
}

TEST(view_keyboard_home_end_jump_first_last) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);
  ofd_view_set_zoom(view.get(), 1.0f);
  REQUIRE(ofd_view_go_to_page(view.get(), 1) == OFD_OK);

  send_key(view.hwnd(), VK_END);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);
  CHECK(std::abs(view.core()->scroll_y_dip - view.core()->page_tops_dip[2]) < 0.5f);

  send_key(view.hwnd(), VK_HOME);
  CHECK_EQ(ofd_view_current_page(view.get()), 0);
  CHECK_EQ(view.core()->scroll_y_dip, 0.0f);

  // The arrows scroll a line at a time instead of changing the page.
  send_key(view.hwnd(), VK_DOWN);
  CHECK(view.core()->scroll_y_dip > 0.0f);
  CHECK_EQ(ofd_view_current_page(view.get()), 0);
  send_key(view.hwnd(), VK_UP);
  CHECK_EQ(view.core()->scroll_y_dip, 0.0f);
}

TEST(view_go_to_page_updates_current_and_scrolls) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);
  ofd_view_set_zoom(view.get(), 1.0f);

  REQUIRE(ofd_view_go_to_page(view.get(), 2) == OFD_OK);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);
  CHECK(view.core()->scroll_y_dip > 0.0f);
  CHECK(std::abs(view.core()->scroll_y_dip - view.core()->page_tops_dip[2]) < 0.5f);

  // A page the document does not have moves neither the page nor the view.
  const float scrolled = view.core()->scroll_y_dip;
  CHECK_EQ(ofd_view_go_to_page(view.get(), 3), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);
  CHECK_EQ(view.core()->scroll_y_dip, scrolled);

  // The first page is the top of the document.
  REQUIRE(ofd_view_go_to_page(view.get(), 0) == OFD_OK);
  CHECK_EQ(view.core()->scroll_y_dip, 0.0f);
}

TEST(view_fit_page_fits_entire_height) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_PAGE) == OFD_OK);

  // The whole page is in the client area: its height reaches the limit and its width does not.
  PageBitmap painted;
  REQUIRE(render_page(view, 0, ofd_view_zoom(view.get()), &painted));
  CHECK(painted.height <= 600);
  CHECK(painted.height >= 599);
  CHECK(painted.width < 800);
}

TEST(view_zoom_clamps_to_range) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);

  ofd_view_set_zoom(view.get(), 50.0f);
  CHECK_EQ(ofd_view_zoom(view.get()), 8.0f);
  ofd_view_set_zoom(view.get(), 0.0001f);
  CHECK_EQ(ofd_view_zoom(view.get()), 0.1f);

  // The wheel stops at the same two ends.
  for (int notch = 0; notch < 40; ++notch) {
    send_wheel(view.hwnd(), WHEEL_DELTA, 400, 300, true);
  }
  CHECK_EQ(ofd_view_zoom(view.get()), 8.0f);
  for (int notch = 0; notch < 80; ++notch) {
    send_wheel(view.hwnd(), -WHEEL_DELTA, 400, 300, true);
  }
  CHECK_EQ(ofd_view_zoom(view.get()), 0.1f);
}

TEST(view_fit_uses_the_content_box) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  // Document.xml declares 210 x 297 mm for every page; the pages' own Content.xml declares
  // 100 x 200. The paint fills the box the content declares, so the fit, the page offsets and the
  // scroll limit have to be measured against that one.
  const TemporaryPackage package(make_pages_ofd({"", ""}, 210.0f, 297.0f, 100.0f, 200.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_WIDTH) == OFD_OK);

  PageBitmap painted;
  REQUIRE(render_page(view, 0, ofd_view_zoom(view.get()), &painted));
  // Fitting the width makes the page as wide as the client, whichever box it was measured by.
  CHECK(std::abs(painted.width - 800) <= 1);

  // The second page starts one gap below the first page as it is painted, not below the height
  // Document.xml claims for it.
  const float first_height = view.core()->borrow_page_display_list(0).height_dip;
  CHECK(std::abs(view.core()->page_tops_dip[1] - (first_height + 12.0f)) < 0.01f);

  // Fitting the whole page fits the content's height, which is what the client shows.
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_PAGE) == OFD_OK);
  REQUIRE(render_page(view, 0, ofd_view_zoom(view.get()), &painted));
  CHECK(painted.height <= 600);
  CHECK(painted.height >= 599);
  CHECK(painted.width < 800);
}

TEST(view_scroll_tracks_the_page_at_the_top_of_the_view) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);
  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.use_96_dpi(800, 600);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_ACTUAL) == OFD_OK);
  EventLog log;
  log.install(view.get());
  view.core()->scroll_to(view.core()->page_tops_dip[1] + 20.0f);
  CHECK_EQ(ofd_view_current_page(view.get()), 1);
  REQUIRE(log.entries.size() == 1u);
  CHECK(log.entries[0].type == OFD_EVENT_PAGE_CHANGED);
  view.core()->scroll_by(10.0f);
  CHECK_EQ(log.entries.size(), 1u);
}

TEST(view_page_offsets_update_when_another_page_is_measured) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);
  const TemporaryPackage package(make_pages_ofd({"", "", "", ""}, 210.0f, 297.0f, 210.0f, 200.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  static_cast<void>(view.core()->borrow_page_display_list(1));
  CHECK(std::fabs(view.core()->page_tops_dip[2] - 1535.811f) < 0.02f);
  static_cast<void>(view.core()->borrow_page_display_list(2));
  static_cast<void>(view.core()->borrow_page_display_list(3));
  view.core()->relayout();
  CHECK(std::fabs(view.core()->page_tops_dip[3] - 2303.717f) < 0.02f);
}

TEST(view_close_returns_to_fit_width) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);
  ofd_view_set_zoom(view.get(), 3.0f);
  CHECK(view.core()->fit_mode == ViewCore::FitMode::Manual);

  // Closing leaves nothing of the old document behind: neither its zoom nor the fact that a host
  // had set one, which would otherwise stop a resize from fitting the next document.
  ofd_view_close(view.get());
  CHECK_EQ(ofd_view_zoom(view.get()), 1.0f);
  CHECK(view.core()->fit_mode == ViewCore::FitMode::Width);

  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 300);
  const float expected = 400.0f / view.core()->borrow_page_display_list(0).width_dip;
  CHECK(std::abs(ofd_view_zoom(view.get()) - expected) < 0.001f);
}

TEST(view_claims_navigation_keys_from_dialog_hosts) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);
  const LRESULT flags = ::SendMessageW(view.hwnd(), WM_GETDLGCODE, VK_DOWN, 0);
  CHECK((flags & DLGC_WANTARROWS) != 0);
  CHECK((::SendMessageW(view.hwnd(), WM_GETDLGCODE, VK_NEXT, 0) & DLGC_WANTMESSAGE) != 0);
  CHECK((::SendMessageW(view.hwnd(), WM_GETDLGCODE, VK_TAB, 0) & DLGC_WANTTAB) == 0);
}

TEST(view_click_takes_the_focus) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  view.use_96_dpi(800, 600);

  // A plain child window gets the focus from nothing but a click, and the page keys are only sent
  // to the window that has it.
  ::SendMessage(view.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 10));
  CHECK_EQ(::GetFocus(), view.hwnd());

  // With the focus there, the keys the control answers arrive and do their work.
  ::SendMessage(view.hwnd(), WM_KEYDOWN, VK_NEXT, 0);
  CHECK_EQ(ofd_view_current_page(view.get()), 1);
}

TEST(view_reports_a_page_it_read_with_defaults) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  EventLog log;
  log.install(view.get());

  // A page whose only wrong attribute is a path's Cap: the schema layer falls back to "not
  // written" and the control reports the page once, naming the element.
  const TemporaryPackage package(ofd::test::make_page_ofd(
      "<ofd:Layer><ofd:PathObject ID=\"1\" Boundary=\"10 10 40 40\" Fill=\"true\""
      " FillColor=\"#FF0000\" Cap=\"Triangle\" Data=\"M 0 0 L 40 0 L 40 40 L 0 40 Z\"/>"
      "</ofd:Layer>"));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);
  ::SendMessage(view.hwnd(), WM_PAINT, 0, 0);

  int errors = 0;
  std::string message;
  for (const EventLog::Entry& entry : log.entries) {
    if (entry.type == OFD_EVENT_ERROR) {
      ++errors;
      message = entry.message;
    }
  }
  CHECK_EQ(errors, 1);
  CHECK(message.find("page 1:") != std::string::npos);
  CHECK(message.find("Cap") != std::string::npos);
}

TEST(view_reports_the_unread_attribute_and_not_the_alias_before_it) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  EventLog log;
  log.install(view.get());

  // The document writes a compatibility spelling first (`DrawParamID`, read as `DrawParam` and
  // reported only as Legacy) and an unreadable attribute after it (`Cap`). The page's one report
  // must name the attribute that was not read, not the alias that is acceptable.
  const TemporaryPackage package(ofd::test::make_page_ofd(
      "<ofd:Layer><ofd:PathObject ID=\"1\" Boundary=\"10 10 40 40\" Fill=\"true\""
      " FillColor=\"#FF0000\" DrawParamID=\"10\" Cap=\"Triangle\""
      " Data=\"M 0 0 L 40 0 L 40 40 L 0 40 Z\"/>"
      "</ofd:Layer>"));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);
  ::SendMessage(view.hwnd(), WM_PAINT, 0, 0);

  int errors = 0;
  std::string message;
  for (const EventLog::Entry& entry : log.entries) {
    if (entry.type == OFD_EVENT_ERROR) {
      ++errors;
      message = entry.message;
    }
  }
  CHECK_EQ(errors, 1);
  CHECK(message.find("page 1:") != std::string::npos);
  CHECK(message.find("Cap") != std::string::npos);
  CHECK(message.find("DrawParamID") == std::string::npos);
}
