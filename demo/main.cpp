// The demo host: a frame window with a toolbar-ish row of controls above the viewer, which is
// all a host of this control has to write. It opens a package from a file dialog, from the
// command line or from a file dropped on it, and hands the page keys and the wheel to the
// control, which owns them.
//
// When the document declares an outline, a tree pane on the left shows it, indented by level and
// collapsed where the document says so; activating an entry jumps to the page it names. A
// document with no outline hides the pane, so the pages get the whole width.
//
// The export mode is what the smoke test drives:
//
//   ofdview_demo.exe [--backend auto|direct2d|gdiplus] [<file.ofd>]
//   ofdview_demo.exe [--backend ...] [--report-modules] --export-png <in.ofd> <out.png> [page]
//   (page is 1-based; without it the first page is exported; the run prints the backend it used,
//    and with --report-modules what it actually loaded -- a GDI+ run must have loaded neither
//    d2d1.dll nor DWrite.dll, which this library resolves at run time rather than imports)
//
// opens the package, renders its first page to a PNG and exits without showing a window or a
// message box. That runs the whole chain -- the control's window and device, the package, the
// offscreen render and the WIC encoder -- in a real process, without a desktop to look at.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// The demo calls the wide-character entry points only, so the text macros have to expand to them
// too: IDC_ARROW and IDI_APPLICATION are the two that reach for a parameter of their own.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <cmath>
#include <cstdio>
#include <cstddef>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ofdview/ofdview.h"
#include "ofdview/ofdview.hpp"

namespace {

constexpr wchar_t kFrameClassName[] = L"OfdViewDemoFrame";
constexpr wchar_t kHostClassName[] = L"OfdViewDemoHost";
constexpr wchar_t kWindowTitle[] = L"OFD Viewer";

constexpr int kIdOpen = 1001;
constexpr int kIdPrev = 1002;
constexpr int kIdNext = 1003;
constexpr int kIdZoom = 1004;
constexpr int kIdPage = 1005;
constexpr int kIdPageCombo = 1006;
constexpr int kIdOutline = 1007;

// The toolbar's metrics in DIP, scaled to the window's DPI when it is laid out.
constexpr int kMargin = 8;
constexpr int kToolbarHeight = 40;
constexpr int kButtonWidth = 72;
constexpr int kZoomWidth = 140;
constexpr int kPageWidth = 200;
constexpr int kPageComboWidth = 90;
constexpr int kOutlineWidth = 220;

// How the zoom combo maps a label to the control: a percentage is a zoom, the two fit entries are
// the control's own fit modes.
struct ZoomChoice {
  const wchar_t* label;
  float zoom;
  ofd_fit_mode fit;
};

constexpr ZoomChoice kZoomChoices[] = {
    {L"50%", 0.5f, OFD_FIT_ACTUAL},  {L"75%", 0.75f, OFD_FIT_ACTUAL},
    {L"100%", 1.0f, OFD_FIT_ACTUAL}, {L"150%", 1.5f, OFD_FIT_ACTUAL},
    {L"200%", 2.0f, OFD_FIT_ACTUAL}, {L"Fit width", 0.0f, OFD_FIT_WIDTH},
    {L"Fit page", 0.0f, OFD_FIT_PAGE}};

// "Fit width", which is the mode a freshly opened document starts in.
constexpr WPARAM kInitialZoomChoice = 5;

// The backend a run asks for. AUTO -- the default -- lets the control choose; the two named ones
// are exactly what the run gets or the control refuses to be made.
std::optional<ofd_backend> parse_backend(std::wstring_view name) {
  if (name == L"auto") {
    return OFD_BACKEND_AUTO;
  }
  if (name == L"direct2d" || name == L"d2d") {
    return OFD_BACKEND_DIRECT2D;
  }
  if (name == L"gdiplus" || name == L"gdi+") {
    return OFD_BACKEND_GDIPLUS;
  }
  return std::nullopt;
}

// How the backend is named on screen and in a run's report.
const wchar_t* backend_label(ofd_backend backend) {
  switch (backend) {
    case OFD_BACKEND_DIRECT2D:
      return L"Direct2D";
    case OFD_BACKEND_GDIPLUS:
      return L"GDI+";
    default:
      return L"auto";
  }
}

// Parses a positive, one-based CLI page number and returns its zero-based index.
std::optional<int> parse_export_page_index(std::wstring_view argument) noexcept {
  int value = 0;
  for (wchar_t ch : argument) {
    if (ch < L'0' || ch > L'9') return std::nullopt;
    const int digit = static_cast<int>(ch - L'0');
    if (value > ((std::numeric_limits<int>::max)() - digit) / 10) return std::nullopt;
    value = value * 10 + digit;
  }
  return value > 0 ? std::optional<int>(value - 1) : std::nullopt;
}

// The same names the API's event carries, so a script can match the run's report.
const char* backend_name(ofd_backend backend) {
  switch (backend) {
    case OFD_BACKEND_DIRECT2D:
      return "direct2d";
    case OFD_BACKEND_GDIPLUS:
      return "gdiplus";
    default:
      return "auto";
  }
}

// UTF-8 -- the encoding of everything the API says about a failure -- to the UTF-16 Win32 wants.
std::wstring widen(const char* utf8) {
  if (utf8 == nullptr || *utf8 == '\0') {
    return {};
  }
  const int length = ::MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
  if (length <= 1) {
    return {};
  }
  std::wstring wide(static_cast<std::size_t>(length - 1), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide.data(), length);
  return wide;
}

// The command line split into arguments, the way the C runtime would: `WinMain`'s own lpCmdLine is
// the ANSI copy, which mangles a path that is not in the ANSI code page, and an OFD file may live
// anywhere. Index 0 is the program and is not returned separately.
std::vector<std::wstring> split_command_line(const wchar_t* command_line) {
  std::vector<std::wstring> arguments;
  const wchar_t* cursor = command_line;
  while (cursor != nullptr && *cursor != L'\0') {
    while (*cursor == L' ' || *cursor == L'\t') {
      ++cursor;
    }
    if (*cursor == L'\0') {
      break;
    }
    std::wstring argument;
    bool quoted = false;
    while (*cursor != L'\0' && (quoted || (*cursor != L' ' && *cursor != L'\t'))) {
      if (*cursor == L'"') {
        quoted = !quoted;
      } else {
        argument.push_back(*cursor);
      }
      ++cursor;
    }
    arguments.push_back(std::move(argument));
  }
  return arguments;
}

// A child of `parent` with an integer id, using the dialog font so the demo does not look like a
// tool window from 1995.
HWND create_child(HWND parent, const wchar_t* class_name, const wchar_t* text, DWORD style, int id,
                  HINSTANCE instance) {
  HWND child = ::CreateWindowExW(0, class_name, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
                                 parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                 instance, nullptr);
  if (child != nullptr) {
    ::SendMessageW(child, WM_SETFONT,
                   reinterpret_cast<WPARAM>(::GetStockObject(DEFAULT_GUI_FONT)), TRUE);
  }
  return child;
}

// The relation the tree view's `TVM_GETNEXTITEM` asks for, as a typed item handle.
HTREEITEM related_tree_item(HWND tree, HTREEITEM item, WPARAM relation) {
  return reinterpret_cast<HTREEITEM>(
      ::SendMessageW(tree, TVM_GETNEXTITEM, relation, reinterpret_cast<LPARAM>(item)));
}

// The page an item jumps to, or -1 when it names none: `lParam` holds `page_index + 1` so that a
// zeroed `lParam` -- a heading -- is distinguishable from a page. False when the item is gone.
bool read_outline_item_page(HWND tree, HTREEITEM item, int* page) {
  TVITEMW info{};
  info.mask = TVIF_PARAM;
  info.hItem = item;
  if (::SendMessageW(tree, TVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&info)) == FALSE) {
    return false;
  }
  *page = static_cast<int>(info.lParam) - 1;
  return true;
}

// Inserts `entry` and its siblings under `parent`, in document order: each node goes below its
// own parent, and its children go below it before the next sibling is placed. The document says
// whether an entry starts open, and a parent arrives collapsed whatever the document wrote, so the
// state it declares is set rather than left to the control.
void insert_outline(HWND tree, HTREEITEM parent, const ofd_outline_info* entry) {
  for (const ofd_outline_info* node = entry; node != nullptr; node = node->next) {
    TVINSERTSTRUCTW insert{};
    insert.hParent = parent;
    insert.hInsertAfter = TVI_LAST;
    insert.item.mask = TVIF_TEXT | TVIF_PARAM;
    const std::wstring title = widen(node->title);
    insert.item.pszText = const_cast<wchar_t*>(title.c_str());
    insert.item.lParam = static_cast<LPARAM>(node->page_index + 1);
    const HTREEITEM item = reinterpret_cast<HTREEITEM>(
        ::SendMessageW(tree, TVM_INSERTITEM, 0, reinterpret_cast<LPARAM>(&insert)));
    insert_outline(tree, item, node->child);
    if (item != nullptr && node->child != nullptr) {
      ::SendMessageW(tree, TVM_EXPAND, node->expanded != 0 ? TVE_EXPAND : TVE_COLLAPSE,
                     reinterpret_cast<LPARAM>(item));
    }
  }
}

// The first item, in the tree's own order, that jumps to `page`; null when no entry names it.
HTREEITEM find_outline_item_for_page(HWND tree, HTREEITEM item, int page) {
  for (; item != nullptr; item = related_tree_item(tree, item, TVGN_NEXT)) {
    int named = -1;
    if (read_outline_item_page(tree, item, &named) && named == page) {
      return item;
    }
    if (const HTREEITEM child = related_tree_item(tree, item, TVGN_CHILD)) {
      if (const HTREEITEM found = find_outline_item_for_page(tree, child, page)) {
        return found;
      }
    }
  }
  return nullptr;
}

// A window for the control to be a child of while nothing is shown: what the export mode needs
// and nothing more.
class MessageHost {
 public:
  MessageHost() {
    if (!register_class()) {
      return;
    }
    hwnd_ = ::CreateWindowExW(0, kHostClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                              ::GetModuleHandleW(nullptr), nullptr);
  }

  ~MessageHost() {
    if (hwnd_ != nullptr) {
      ::DestroyWindow(hwnd_);
    }
  }

  MessageHost(const MessageHost&) = delete;
  MessageHost& operator=(const MessageHost&) = delete;

  HWND get() const noexcept { return hwnd_; }

 private:
  static bool register_class() {
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof window_class;
    window_class.lpfnWndProc = ::DefWindowProcW;
    window_class.hInstance = ::GetModuleHandleW(nullptr);
    window_class.lpszClassName = kHostClassName;
    return ::RegisterClassExW(&window_class) != 0 ||
           ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
  }

  HWND hwnd_{nullptr};
};

// The frame window and everything in it: the toolbar children, the page indicator and the control
// itself.
class DemoApp {
 public:
  explicit DemoApp(HINSTANCE instance, ofd_backend backend)
      : instance_(instance), requested_backend_(backend) {}

  DemoApp(const DemoApp&) = delete;
  DemoApp& operator=(const DemoApp&) = delete;

  // Creates the frame and its children, without showing them: a host opens the document first,
  // so the window appears with the document already on it. False when Windows refuses to make the
  // window, or when the control could not be created in it -- the control is what the demo is for,
  // so a frame without one is not a window worth showing.
  bool create();

  // Shows the frame the way the system asked for, once the document is open or has failed to open.
  void show(int show_command);

  // Opens `path`, or reports why it could not be opened and keeps the document that was open.
  void open_file(const wchar_t* path);

  int run();

 private:
  static LRESULT CALLBACK frame_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
  static void view_event(void* user, const ofd_event* event);

  LRESULT handle_window_message(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
  bool create_children(HWND frame);
  void layout(int width, int height);
  void handle_control_command(int id, int notification);
  void apply_zoom_choice(int index);
  void step_page(int delta);
  void open_file_dialog();
  void drop_files(HDROP drop);
  void update_page_text();
  // Fills the page list with the open document's pages and selects the one on show. A document
  // with a different page count -- or none -- rebuilds the list; the same document only moves the
  // selection, so scrolling with the wheel does not rewrite it.
  void sync_page_combo();
  void set_page_text(const std::wstring& text);
  // Rebuilds the outline pane from the document on show: empty and hidden when there is nothing
  // to outline, otherwise one item per entry with its page in `lParam`. Rebuilds when the entry
  // count changed -- and after every open, which the count alone cannot see -- so a page change
  // costs a walk of the tree, not a walk of the document.
  void sync_outline();
  // Moves the tree's selection to the first entry that names `page`, leaving it where it is when
  // no entry does.
  void select_outline_page(int page);
  // Jumps to the page `item` names; an entry that names none -- a heading -- does nothing.
  void activate_outline_item(HTREEITEM item);
  // Jumps to the entry a press landed on: `point` is the press's own client coordinate, and only
  // the entry's label or icon activates, so the expand button and the rest of the row -- which
  // the tree still uses to select and to expand -- jump nowhere.
  void activate_outline_at(LPARAM point);
  // The pane's window procedure, in front of the control's own: the tree tells its parent about
  // a click without saying where it landed, and this host has to know to follow the pointer.
  static LRESULT CALLBACK outline_proc(HWND tree, UINT message, WPARAM wparam, LPARAM lparam);
  void handle_outline_notification(const NMHDR* header);
  // Places the pane and the control inside the client area, after the pane was shown or hidden.
  void relayout();
  void show_error(const wchar_t* what, const ofd::Error& error);

  HINSTANCE instance_{nullptr};
  // What the command line asked for; the control resolves AUTO when it is made.
  ofd_backend requested_backend_{OFD_BACKEND_AUTO};
  HWND frame_{nullptr};
  HWND open_button_{nullptr};
  HWND prev_button_{nullptr};
  HWND next_button_{nullptr};
  HWND zoom_combo_{nullptr};
  HWND page_combo_{nullptr};
  HWND page_label_{nullptr};
  HWND outline_tree_{nullptr};
  // The pane's own window procedure, which `outline_proc` stands in front of.
  WNDPROC outline_default_proc_{nullptr};
  // Whether the pane is on screen: what `layout()` reads, and what `sync_outline()` keeps true to
  // what the document declares.
  bool outline_shown_{false};
  // How many entries the pane currently lists, so a page change does not rebuild it.
  int outline_entries_{0};
  // How many pages the page combo currently lists: the count it was last built for, so a repaint
  // or a scroll does not rebuild it.
  int combo_pages_{0};
  // The control. Optional because a view has no empty state of its own -- it is created with its
  // window -- and because the host has to destroy it before the frame it sits in.
  std::optional<ofd::View> view_;
};

bool DemoApp::create() {
  WNDCLASSEXW window_class{};
  window_class.cbSize = sizeof window_class;
  window_class.lpfnWndProc = &DemoApp::frame_proc;
  window_class.hInstance = instance_;
  window_class.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
  window_class.hIcon = ::LoadIconW(nullptr, IDI_APPLICATION);
  window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
  window_class.lpszClassName = kFrameClassName;
  if (::RegisterClassExW(&window_class) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    return false;
  }

  // The window's size is asked for in DIP and multiplied by the system DPI: a per-monitor-aware
  // process is given physical pixels, so the same size would be two thirds of the window it is on
  // a 100% monitor.
  const int system_dpi = static_cast<int>(::GetDpiForSystem());
  frame_ = ::CreateWindowExW(0, kFrameClassName, kWindowTitle, WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT, CW_USEDEFAULT, ::MulDiv(1100, system_dpi, 96),
                             ::MulDiv(800, system_dpi, 96), nullptr, nullptr, instance_, this);
  return frame_ != nullptr;
}

void DemoApp::show(int show_command) {
  if (frame_ == nullptr) {
    return;
  }
  ::ShowWindow(frame_, show_command);
  ::UpdateWindow(frame_);
}

LRESULT CALLBACK DemoApp::frame_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  // The instance pointer travels through the create structure: a window procedure is a free
  // function and has nowhere else to find the object it belongs to.
  DemoApp* app = reinterpret_cast<DemoApp*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (message == WM_NCCREATE) {
    const auto* const create_struct = reinterpret_cast<const CREATESTRUCTW*>(lparam);
    app = static_cast<DemoApp*>(create_struct->lpCreateParams);
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    if (app != nullptr) {
      app->frame_ = hwnd;
    }
  }
  if (app == nullptr) {
    return ::DefWindowProcW(hwnd, message, wparam, lparam);
  }
  return app->handle_window_message(hwnd, message, wparam, lparam);
}

LRESULT DemoApp::handle_window_message(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_CREATE:
      // A frame whose control could not be made is not a demo: refusing the window is the one
      // way to say so to WinMain.
      return create_children(hwnd) ? 0 : -1;
    case WM_SIZE:
      layout(static_cast<int>(LOWORD(lparam)), static_cast<int>(HIWORD(lparam)));
      return 0;
    case WM_COMMAND:
      handle_control_command(static_cast<int>(LOWORD(wparam)), static_cast<int>(HIWORD(wparam)));
      return 0;
    case WM_NOTIFY:
      handle_outline_notification(reinterpret_cast<const NMHDR*>(lparam));
      return 0;
    case WM_DPICHANGED: {
      // The rectangle is the one the system suggests for this frame at the new scale; the
      // control is a child of it and is sent WM_DPICHANGED_AFTERPARENT by Windows, so nothing
      // here has to pass the change on.
      const auto* const suggested = reinterpret_cast<const RECT*>(lparam);
      if (suggested != nullptr) {
        ::SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                       suggested->right - suggested->left,
                       suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
      }
      return 0;
    }
    case WM_DROPFILES:
      drop_files(reinterpret_cast<HDROP>(wparam));
      return 0;
    case WM_CLOSE:
      // The control's contract: the host destroys it with ofd_view_destroy, and does that before
      // the frame window it is a child of goes away.
      view_.reset();
      ::DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      ::PostQuitMessage(0);
      return 0;
    default:
      return ::DefWindowProcW(hwnd, message, wparam, lparam);
  }
}

bool DemoApp::create_children(HWND frame) {
  // The tree view is a common control: its class is registered by this call, before the window
  // that uses it exists.
  INITCOMMONCONTROLSEX controls{};
  controls.dwSize = sizeof controls;
  controls.dwICC = ICC_TREEVIEW_CLASSES;
  ::InitCommonControlsEx(&controls);

  open_button_ = create_child(frame, L"BUTTON", L"Open", BS_PUSHBUTTON, kIdOpen, instance_);
  prev_button_ = create_child(frame, L"BUTTON", L"Prev", BS_PUSHBUTTON, kIdPrev, instance_);
  next_button_ = create_child(frame, L"BUTTON", L"Next", BS_PUSHBUTTON, kIdNext, instance_);
  zoom_combo_ = create_child(frame, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, kIdZoom,
                             instance_);
  page_combo_ = create_child(frame, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL,
                             kIdPageCombo, instance_);
  page_label_ = create_child(frame, L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE, kIdPage,
                             instance_);
  outline_tree_ = create_child(frame, WC_TREEVIEWW, L"",
                               WS_TABSTOP | TVS_HASBUTTONS | TVS_HASLINES | TVS_LINESATROOT |
                                   TVS_SHOWSELALWAYS,
                               kIdOutline, instance_);
  if (open_button_ == nullptr || prev_button_ == nullptr || next_button_ == nullptr ||
      zoom_combo_ == nullptr || page_combo_ == nullptr || page_label_ == nullptr ||
      outline_tree_ == nullptr) {
    return false;
  }
  // A pane with nothing to show is not a pane: it stays out of the way until a document declares
  // an outline, and `layout()` gives its width back to the pages.
  ::ShowWindow(outline_tree_, SW_HIDE);
  // The pane's presses are read before the control turns one into a selection: the control's own
  // click notification carries no point, and without one there is nothing to jump from.
  outline_default_proc_ = reinterpret_cast<WNDPROC>(::SetWindowLongPtrW(
      outline_tree_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&DemoApp::outline_proc)));

  for (const ZoomChoice& choice : kZoomChoices) {
    ::SendMessageW(zoom_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(choice.label));
  }
  ::SendMessageW(zoom_combo_, CB_SETCURSEL, kInitialZoomChoice, 0);

  // The frame takes dropped files; the control is a child and would not hear about a drop itself.
  ::DragAcceptFiles(frame, TRUE);

  try {
    ofd_view_options options{};
    options.struct_size = sizeof options;
    options.backend = static_cast<std::uint32_t>(requested_backend_);
    view_.emplace(frame, &options);
  } catch (const ofd::Error& error) {
    show_error(L"The viewer control could not be created.", error);
    return false;
  }
  ofd_view_set_event_callback(view_->handle(), &DemoApp::view_event, this);
  // A control with no document yet: the label says so and the page list starts out empty and
  // disabled, rather than as a box that does nothing until a file is opened.
  update_page_text();
  return true;
}

void DemoApp::layout(int width, int height) {
  const UINT dpi = ::GetDpiForWindow(frame_);
  const int base = dpi != 0 ? static_cast<int>(dpi) : 96;
  const int margin = ::MulDiv(kMargin, base, 96);
  const int toolbar = ::MulDiv(kToolbarHeight, base, 96);
  const int button_width = ::MulDiv(kButtonWidth, base, 96);
  const int zoom_width = ::MulDiv(kZoomWidth, base, 96);
  const int page_width = ::MulDiv(kPageWidth, base, 96);
  const int page_combo_width = ::MulDiv(kPageComboWidth, base, 96);
  const int control_height = toolbar - margin;
  // A combo box's window height is the closed box plus the list it drops down, and only the
  // closed box is visible until it is opened: it is sized to show every zoom choice.
  const int item_height = ::MulDiv(20, base, 96);
  const int combo_height =
      control_height + item_height * static_cast<int>(std::size(kZoomChoices));
  // The page list is as long as the document, so the box shows a handful of entries and scrolls
  // the rest rather than hanging a 3000-pixel list off the toolbar.
  const int page_combo_height = control_height + item_height * 12;
  const int top = margin / 2;

  int x = margin;
  ::MoveWindow(open_button_, x, top, button_width, control_height, TRUE);
  x += button_width + margin;
  ::MoveWindow(prev_button_, x, top, button_width, control_height, TRUE);
  x += button_width + margin;
  ::MoveWindow(next_button_, x, top, button_width, control_height, TRUE);
  x += button_width + margin;
  ::MoveWindow(zoom_combo_, x, top, zoom_width, combo_height, TRUE);
  x += zoom_width + margin;
  ::MoveWindow(page_combo_, x, top, page_combo_width, page_combo_height, TRUE);
  x += page_combo_width + margin;
  // The label gets whatever the toolbar has left, so a narrow window clips the text it cannot show
  // instead of hiding the whole label past the edge.
  const int remaining = width - x - margin;
  const int label_width = remaining < page_width ? remaining : page_width;
  ::MoveWindow(page_label_, x, top, label_width > 0 ? label_width : 0, control_height, TRUE);

  const int viewer_height = height > toolbar ? height - toolbar : 0;
  const int pane_width = ::MulDiv(kOutlineWidth, base, 96);
  if (outline_shown_) {
    ::MoveWindow(outline_tree_, 0, toolbar, pane_width, viewer_height, TRUE);
  }
  if (view_.has_value()) {
    // The pane sits flush against the left edge, so the viewer starts after it and the gutter
    // between them; with the pane hidden the viewer keeps the whole width.
    const int viewer_x = outline_shown_ ? pane_width + margin : 0;
    const int viewer_width = width > viewer_x ? width - viewer_x : 0;
    ::MoveWindow(view_->hwnd(), viewer_x, toolbar, viewer_width, viewer_height, TRUE);
  }
}

void DemoApp::handle_control_command(int id, int notification) {
  switch (id) {
    case kIdOpen:
      if (notification == BN_CLICKED) {
        open_file_dialog();
      }
      return;
    case kIdPrev:
      if (notification == BN_CLICKED) {
        step_page(-1);
      }
      return;
    case kIdNext:
      if (notification == BN_CLICKED) {
        step_page(1);
      }
      return;
    case kIdZoom:
      if (notification == CBN_SELCHANGE) {
        apply_zoom_choice(
            static_cast<int>(::SendMessageW(zoom_combo_, CB_GETCURSEL, 0, 0)));
      }
      return;
    case kIdPageCombo:
      if (notification == CBN_SELCHANGE && view_.has_value()) {
        // The list is the document's pages in order, so the selection is the page index.
        const int page = static_cast<int>(::SendMessageW(page_combo_, CB_GETCURSEL, 0, 0));
        if (page >= 0 && page < view_->page_count()) {
          try {
            view_->go_to_page(page);
          } catch (const ofd::Error& error) {
            // A page the package cannot lay out leaves the control where it was, with the reason
            // on show; the list follows the control rather than the click.
            set_page_text(widen(error.what()));
          }
          update_page_text();
        }
      }
      return;
    default:
      return;
  }
}

void DemoApp::apply_zoom_choice(int index) {
  if (!view_.has_value() || index < 0 ||
      index >= static_cast<int>(std::size(kZoomChoices))) {
    return;
  }
  const ZoomChoice& choice = kZoomChoices[index];
  try {
    if (choice.fit == OFD_FIT_ACTUAL) {
      view_->set_zoom(choice.zoom);
    } else {
      view_->fit(choice.fit);
    }
  } catch (const ofd::Error& error) {
    show_error(L"The zoom could not be set.", error);
  }
}

void DemoApp::step_page(int delta) {
  if (!view_.has_value()) {
    return;
  }
  const int target = view_->current_page() + delta;
  if (target < 0 || target >= view_->page_count()) {
    return;
  }
  try {
    view_->go_to_page(target);
  } catch (const ofd::Error& error) {
    // A page the package cannot lay out is left where it was, with the reason on show.
    set_page_text(widen(error.what()));
  }
  update_page_text();
}

void DemoApp::open_file(const wchar_t* path) {
  if (!view_.has_value() || path == nullptr) {
    return;
  }
  try {
    view_->open(path);
  } catch (const ofd::Error& error) {
    // The control is left showing the previous document, so the demo does too.
    show_error(L"The document could not be opened.", error);
  }
  // Whatever the document is now, its outline is not the tree that is up: even a document with
  // as many entries as the last one has its own titles and its own pages.
  outline_entries_ = -1;
  update_page_text();
}

void DemoApp::open_file_dialog() {
  wchar_t path[32768] = {};
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof dialog;
  dialog.hwndOwner = frame_;
  dialog.lpstrFilter = L"OFD documents (*.ofd)\0*.ofd\0All files (*.*)\0*.*\0";
  dialog.lpstrFile = path;
  dialog.nMaxFile = static_cast<DWORD>(std::size(path));
  dialog.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
  if (::GetOpenFileNameW(&dialog) != FALSE) {
    open_file(path);
  }
}

void DemoApp::drop_files(HDROP drop) {
  const UINT length = ::DragQueryFileW(drop, 0, nullptr, 0);
  if (length > 0) {
    std::wstring path(static_cast<std::size_t>(length) + 1, L'\0');
    if (::DragQueryFileW(drop, 0, path.data(), length + 1) == length) {
      path.resize(length);
      open_file(path.c_str());
    }
  }
  ::DragFinish(drop);
}

void DemoApp::view_event(void* user, const ofd_event* event) {
  auto* const app = static_cast<DemoApp*>(user);
  if (app == nullptr || event == nullptr) {
    return;
  }
  if (event->type == OFD_EVENT_ERROR && event->message != nullptr) {
    // The control keeps painting; a report is its only way to say that a page is not on show the
    // way the document wrote it.
    app->set_page_text(widen(event->message));
    return;
  }
  app->update_page_text();
}

void DemoApp::update_page_text() {
  if (!view_.has_value()) {
    return;
  }
  const int pages = view_->page_count();
  if (pages == 0) {
    set_page_text(L"no document");
  } else {
    // The page number is the combo's business now, so the label says how many there are, which
    // backend is painting and at what zoom.
    const int percent = static_cast<int>(std::lround(view_->zoom() * 100.0f));
    set_page_text(L"of " + std::to_wstring(pages) + L"    " +
                  backend_label(view_->backend()) + L"    " + std::to_wstring(percent) + L"%");
  }
  sync_page_combo();
  sync_outline();
  select_outline_page(view_->current_page());
}

void DemoApp::sync_page_combo() {
  if (page_combo_ == nullptr || !view_.has_value()) {
    return;
  }
  const int pages = view_->page_count();
  if (pages != combo_pages_) {
    combo_pages_ = pages;
    ::SendMessageW(page_combo_, CB_RESETCONTENT, 0, 0);
    for (int page = 1; page <= pages; ++page) {
      const std::wstring label = std::to_wstring(page);
      ::SendMessageW(page_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
  }
  if (pages == 0) {
    ::SendMessageW(page_combo_, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
    ::EnableWindow(page_combo_, FALSE);
    return;
  }
  ::EnableWindow(page_combo_, TRUE);
  ::SendMessageW(page_combo_, CB_SETCURSEL, static_cast<WPARAM>(view_->current_page()), 0);
}

void DemoApp::set_page_text(const std::wstring& text) {
  if (page_label_ != nullptr) {
    ::SetWindowTextW(page_label_, text.c_str());
  }
}

void DemoApp::sync_outline() {
  if (outline_tree_ == nullptr) {
    return;
  }
  const int entries = view_.has_value() ? view_->outline_count() : 0;
  if (entries == outline_entries_ && outline_shown_ == (entries > 0)) {
    return;
  }
  outline_entries_ = entries;
  ::SendMessageW(outline_tree_, TVM_DELETEITEM, 0, reinterpret_cast<LPARAM>(TVI_ROOT));
  if (entries > 0) {
    insert_outline(outline_tree_, TVI_ROOT, view_->outline_first());
  }
  const bool shown = entries > 0;
  if (shown != outline_shown_) {
    outline_shown_ = shown;
    ::ShowWindow(outline_tree_, shown ? SW_SHOW : SW_HIDE);
    relayout();
  }
}

void DemoApp::select_outline_page(int page) {
  if (outline_tree_ == nullptr || !outline_shown_) {
    return;
  }
  const HTREEITEM match = find_outline_item_for_page(
      outline_tree_, related_tree_item(outline_tree_, nullptr, TVGN_ROOT), page);
  if (match == nullptr) {
    return;
  }
  if (related_tree_item(outline_tree_, nullptr, TVGN_CARET) != match) {
    ::SendMessageW(outline_tree_, TVM_SELECTITEM, TVGN_CARET, reinterpret_cast<LPARAM>(match));
  }
}

void DemoApp::activate_outline_item(HTREEITEM item) {
  if (!view_.has_value() || outline_tree_ == nullptr) {
    return;
  }
  int page = -1;
  if (item == nullptr || !read_outline_item_page(outline_tree_, item, &page) || page < 0) {
    // A heading is part of the outline and jumps nowhere: the click finds no page to go to, which
    // is not a failure to report.
    return;
  }
  try {
    view_->go_to_page(page);
  } catch (const ofd::Error& error) {
    // A page the package cannot lay out leaves the control where it was, with the reason on show.
    set_page_text(widen(error.what()));
  }
  update_page_text();
}

void DemoApp::activate_outline_at(LPARAM point) {
  if (!view_.has_value() || outline_tree_ == nullptr) {
    return;
  }
  TVHITTESTINFO hit{};
  hit.pt.x = static_cast<LONG>(static_cast<short>(LOWORD(point)));
  hit.pt.y = static_cast<LONG>(static_cast<short>(HIWORD(point)));
  ::SendMessageW(outline_tree_, TVM_HITTEST, 0, reinterpret_cast<LPARAM>(&hit));
  if (hit.hItem == nullptr || (hit.flags & (TVHT_ONITEMLABEL | TVHT_ONITEMICON)) == 0) {
    // The expand button, the indentation before the label and the empty part of the row are the
    // control's own: a press there selects or expands, and jumps nowhere.
    return;
  }
  activate_outline_item(hit.hItem);
}

LRESULT CALLBACK DemoApp::outline_proc(HWND tree, UINT message, WPARAM wparam, LPARAM lparam) {
  // The frame carries the host's pointer -- a window procedure is a free function -- and the pane
  // is its child, so the press arrives here with nowhere else to find the object it belongs to.
  auto* const app = reinterpret_cast<DemoApp*>(
      ::GetWindowLongPtrW(::GetParent(tree), GWLP_USERDATA));
  if (app == nullptr || app->outline_default_proc_ == nullptr) {
    return ::DefWindowProcW(tree, message, wparam, lparam);
  }
  if (message == WM_LBUTTONDOWN) {
    // Before the control acts on the press, so the jump follows the pointer rather than the
    // selection the control is about to make.
    app->activate_outline_at(lparam);
  }
  return ::CallWindowProcW(app->outline_default_proc_, tree, message, wparam, lparam);
}

void DemoApp::handle_outline_notification(const NMHDR* header) {
  if (header == nullptr || outline_tree_ == nullptr || header->hwndFrom != outline_tree_) {
    return;
  }
  // The keyboard's way into the pane: Enter on the selected entry is what a reader presses, and
  // every other key -- the arrows that move the selection, the ones that expand -- is the
  // control's business. The mouse reaches the pane through `outline_proc`, which is where a
  // click's own point is, so there is nothing to do for it here.
  if (header->code == TVN_KEYDOWN) {
    const auto* const key = reinterpret_cast<const NMTVKEYDOWN*>(header);
    if (key->wVKey == VK_RETURN) {
      activate_outline_item(related_tree_item(outline_tree_, nullptr, TVGN_CARET));
    }
  }
}

void DemoApp::relayout() {
  RECT client{};
  if (::GetClientRect(frame_, &client) == FALSE) {
    return;
  }
  layout(client.right - client.left, client.bottom - client.top);
}

void DemoApp::show_error(const wchar_t* what, const ofd::Error& error) {
  const std::wstring message = std::wstring(what) + L"\n\n" + widen(error.what());
  ::MessageBoxW(frame_, message.c_str(), kWindowTitle, MB_ICONERROR | MB_OK);
}

int DemoApp::run() {
  MSG message{};
  BOOL result = 0;
  while ((result = ::GetMessageW(&message, nullptr, 0, 0)) != 0) {
    if (result == -1) {
      return 1;
    }
    ::TranslateMessage(&message);
    ::DispatchMessageW(&message);
  }
  return static_cast<int>(message.wParam);
}

// What the process has mapped so far, on stderr: the guard the module test reads. The two system
// DLLs this library reaches through `LoadLibrary` (d2d1.dll, DWrite.dll) are printed beside GDI+,
// which is linked the ordinary way -- so the report says both which rasteriser was built and which
// DLLs the run actually pulled in.
void report_loaded_modules(const wchar_t* when) {
  const wchar_t* const modules[] = {L"d2d1.dll", L"DWrite.dll", L"gdiplus.dll"};
  for (const wchar_t* module : modules) {
    ::fwprintf(stderr, L"ofdview_demo: %ls %ls %ls\n", when, module,
               ::GetModuleHandleW(module) != nullptr ? L"loaded" : L"not loaded");
  }
}

// Opens `input`, renders its first page to `output` as a PNG and says whether it worked. Nothing
// is shown and nothing is asked: this is the mode a script drives, and a modal box here would be
// a process that never exits.
int export_png(const std::wstring& input, const std::wstring& output, int page0,
               ofd_backend requested, bool report_modules) {
  MessageHost host;
  if (host.get() == nullptr) {
    return 1;
  }
  try {
    ofd_view_options options{};
    options.struct_size = sizeof options;
    options.backend = static_cast<std::uint32_t>(requested);
    ofd::View view(host.get(), &options);
    // Which rasteriser drew the file, on the run's own report: a flag that asked for one backend
    // and got another is the thing this mode exists to show.
    ::fwprintf(stderr, L"ofdview_demo: backend %hs\n", backend_name(view.backend()));
    if (report_modules) {
      report_loaded_modules(L"built,");
    }
    view.open(input.c_str());
    if (page0 > 0) {
      view.go_to_page(page0);
    }
    // 100%: the export is the page, not the window a host happened to open it in.
    view.fit(OFD_FIT_ACTUAL);
    view.render_to_png(output.c_str());
    // What the run really mapped, for the guard that reads it: the library reaches Direct2D
    // through LoadLibrary, so a run that painted through GDI+ never maps it. (DirectWrite can
    // arrive inside GDI+ itself: creating a `Gdiplus::FontFamily` loads it, measured here on
    // Windows 11, so only its *static* import is a property of this library.)
    if (report_modules) {
      report_loaded_modules(L"rendered,");
    }
  } catch (const std::exception& error) {
    // A command-line run has no window to put the reason in, and a demo that exits 1 in
    // silence is useless for exactly the case it is used for: a document that will not open.
    const std::wstring reason = L"ofdview_demo: " + widen(error.what()) + L"\n";
    ::OutputDebugStringW(reason.c_str());
    ::fwprintf(stderr, L"%ls", reason.c_str());
    return 1;
  }
  return 0;
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int show_command) {
  // Per-monitor DPI, so the control is told the monitor's scale and paints its pages at it. A
  // process that is not aware would be given 96 forever and the pages would be rescaled by the
  // system, which is exactly the blur the control exists to avoid.
  ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  // `WinMain`'s lpCmdLine is the ANSI copy of the command line; the UTF-16 one is read here so a
  // path outside the ANSI code page survives.
  const std::vector<std::wstring> arguments = split_command_line(::GetCommandLineW());

  std::wstring input;
  std::wstring output;
  int export_page0 = 0;
  bool export_mode = false;
  bool report_modules = false;
  ofd_backend requested = OFD_BACKEND_AUTO;
  for (std::size_t index = 1; index < arguments.size(); ++index) {
    if (arguments[index] == L"--backend") {
      if (index + 1 >= arguments.size()) {
        ::fwprintf(stderr, L"ofdview_demo: --backend takes auto, direct2d or gdiplus\n");
        return 2;
      }
      const std::optional<ofd_backend> parsed = parse_backend(arguments[index + 1]);
      if (!parsed) {
        ::fwprintf(stderr, L"ofdview_demo: --backend takes auto, direct2d or gdiplus\n");
        return 2;
      }
      requested = *parsed;
      ++index;
    } else if (arguments[index] == L"--report-modules") {
      report_modules = true;
    } else if (arguments[index] == L"--export-png") {
      if (index + 2 >= arguments.size()) {
        return 2;
      }
      export_mode = true;
      input = arguments[index + 1];
      output = arguments[index + 2];
      index += 2;
      // An optional 1-based page number, so any page of a long document can be inspected.
      if (index + 1 < arguments.size() && !arguments[index + 1].starts_with(L"--")) {
        const auto page = parse_export_page_index(arguments[index + 1]);
        if (!page) {
          ::fwprintf(stderr, L"ofdview_demo: --export-png page must be a positive integer\n");
          return 2;
        }
        export_page0 = *page;
        ++index;
      }
    } else if (input.empty()) {
      input = arguments[index];
    }
  }

  if (export_mode) {
    if (input.empty() || output.empty()) {
      return 2;
    }
    return export_png(input, output, export_page0, requested, report_modules);
  }

  DemoApp app(instance, requested);
  if (!app.create()) {
    return 1;
  }
  if (!input.empty()) {
    app.open_file(input.c_str());
  }
  // Shown after the open, so the window never flashes empty and a test that reads the pane reads
  // it with the document already in it.
  app.show(show_command);
  return app.run();
}
