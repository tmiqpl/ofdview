#pragma once

// The control's own model: one ViewCore per window, reached through the window's
// GWLP_USERDATA and handed out as the opaque ofd_view the C API exposes.
//
// The window class, the message handling and the painting live in view.cpp; the C API in
// src/api/ofdview_api.cpp is only the exception-free surface over this. Tests reach in here
// as well, because the parts that cannot be provoked from outside -- a device reset, a DPI
// change without a monitor that has one -- are the parts worth pinning.

// The control measures in pixels and does its own DPI scaling (zoom times DPI over 96), so
// windows.h's min/max macros must not shadow std::min/std::max in the sources that include
// this header. The public header is included after them for the same reason.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <windows.h>

#include "doc/outline.hpp"
#include "ofd/display_list.hpp"
#include "ofd/package.hpp"
#include "ofd/page_layout.hpp"
#include "ofd/resources.hpp"
#include "ofdview/ofdview.h"
#include "render/backend.hpp"

namespace ofd::ui {

// The zoom the control works in. ofd_view_set_zoom() clamps to this pair, and the export keeps to
// it too: one range, because a bitmap at a zoom the control cannot show is not a page it renders.
constexpr float kMinZoom = 0.1f;
constexpr float kMaxZoom = 8.0f;

// The file behind a document could not be read at all -- absent, not a file, unreadable,
// truncated on the way in. Kept apart from the OFD layer's own errors, which mean the bytes
// were read and are not a package: the C API reports the two with different statuses.
struct OpenError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// The backend the control was created with could not be made. The C API reports it as
// OFD_E_BACKEND_UNAVAILABLE, and it is a different answer from a control that could not be built
// at all: a host that named Direct2D is told it cannot have it, not handed the other one.
struct BackendUnavailable : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// How the control was configured, without the C API's struct_size compatibility field.
struct ViewOptions {
  std::uint32_t background_argb{0xFFFFFFFFu};
  float page_gap_dip{12.0f};
  // The rasteriser to make, and whether the other one will do when it cannot be: what the API
  // resolved the host's ofd_backend request -- its AUTO included -- into. The control has no
  // opinion about which backend it got, and no way to change it afterwards.
  render::BackendKind backend_kind{render::BackendKind::Direct2D};
  bool allow_backend_fallback{true};
};

// One laid-out page, kept so a repaint does not lay out again.
struct CachedPage {
  int index{-1};
  ofd::DisplayList list;
};

struct ViewCore {
  // What WM_SIZE leaves the zoom at: Manual means the host set the zoom itself and a resize
  // must not change it.
  enum class FitMode { Manual, Width, Page };

  HWND hwnd{nullptr};
  ViewOptions options;
  // The open document. Optional because Package is move-only with no empty state, and "no
  // document" is what a control that was created but not opened holds.
  std::optional<ofd::Package> package;
  // The document's outline, read once when the document opened: the nodes the host is handed by
  // address, which is why they are built here, before anything can lay a page out, and why the
  // package they were read from is the one whose lifetime they share.
  std::optional<ofd::doc::Outline> outline;
  ofd::ResourceSet resources;

  int current_page{0};
  float zoom{1.0f};
  // The document row, in DIP, that the top of the client area shows. The paint loop reads it and
  // the wheel and the keys move it.
  float scroll_y_dip{0.0f};
  FitMode fit_mode{FitMode::Width};
  UINT dpi{96};
  int client_width{0};
  int client_height{0};
  // Top of each page in DIP, from the sizes Document.xml declares for them, so the paint loop
  // can place a page without laying out every page before it.
  std::vector<float> page_tops_dip;

  // Everything the control draws with, and everything device-bound it holds: the window surface,
  // the fonts the pages are shaped with, the decoded images, and the recovery behind a device that
  // leaves. The control itself knows none of it -- it says which pages go where on one frame and
  // the backend does the rest -- so a second rasteriser is a second backend and not a second
  // control.
  std::unique_ptr<render::Backend> backend;

  std::string last_error;
  // The host's callback, and the pointer it asked to be given back with every event.
  ofd_event_cb event_callback{nullptr};
  void* event_user{nullptr};
  // The failure reports an open in progress has raised, held in the order they arrived until the
  // host has been told the document opened: a report that arrives before OFD_EVENT_DOC_OPENED
  // describes a document the host has not heard of yet. `holding_reports` says whether they are
  // being held; the two are only non-empty and true while open() is laying the document out.
  std::vector<std::string> held_reports;
  bool holding_reports{false};
  // The three most recently laid-out pages, newest last.
  std::vector<CachedPage> page_cache;

  // The document's electronic seals: each signature's StampAnnot and the little OFD package it is
  // stored as, laid out once when the document opens and appended to the pages they belong to. The
  // reading and the placing are shared with the windowless document API (ofd/page_layout.hpp);
  // what is the control's here is only when it happens.
  ofd::SealSet seals;

  // Test seam: the next on_paint() reports this result before it paints anything, so a frame
  // that fails -- a real device reset ends one with D2DERR_RECREATE_TARGET, a surface that
  // cannot be made ends one with E_FAIL -- can be provoked. Cleared as it is read. The recovery
  // and the retry it drives are the real ones.
  HRESULT inject_paint_failure{S_OK};
  // A frame that failed for a reason other than device loss has asked for one more frame.
  // `paint_retry_requested` is that request, which the window procedure fulfils after EndPaint
  // (the only point where an invalidation survives); `paint_retry_pending` says a failure
  // episode is still in progress, so a failure that never clears cannot spin the message loop.
  bool paint_retry_requested{false};
  bool paint_retry_pending{false};

  // Makes a control as a child of `parent`, with its backend and the window around it. Throws
  // BackendUnavailable when the backend it was configured for cannot be made, and std::runtime_error
  // when Windows refuses the window. The returned core is the caller's to delete exactly once, after
  // its window is gone; the window does not delete it, because a host may destroy the control's
  // window by destroying its own.
  static ViewCore* create(HWND parent, const ViewOptions& options);

  ViewCore() = default;
  ViewCore(const ViewCore&) = delete;
  ViewCore& operator=(const ViewCore&) = delete;
  ~ViewCore() = default;

  int page_count() const noexcept;
  // The outline of the document on show, as ofdview.h hands it out: 0 and null when no document
  // is open, and when the open one declares no outline.
  int outline_count() const noexcept;
  const ofd_outline_info* outline_first() const noexcept;
  const ofd_outline_info* outline_at(int index) const noexcept;
  float dpi_scale() const noexcept { return static_cast<float>(dpi) / 96.0f; }
  // The pixels per inch a page rendered at `zoom_factor` is rasterised at: the control's DPI the
  // page is scaled by, times the zoom, so `width / dpi * 25.4` is the page's width in millimetres
  // whatever display the export was made on. Never below one, so a caller has a value to divide
  // by. What the export reports as ofd_bitmap::dpi, and what the PNG writer puts into the file.
  std::uint32_t raster_dpi(float zoom_factor) const noexcept {
    const float scaled = static_cast<float>(dpi) * zoom_factor;
    const auto rounded = static_cast<std::uint32_t>(std::lround(scaled));
    return rounded > 0 ? rounded : 1u;
  }

  // Opens `path` as the document. Throws OpenError when the file cannot be read at all, and
  // the OFD layer's PackageError or SchemaError when it was read and is not a valid package.
  void open(const std::wstring& path);
  void close();
  void go_to_page(int index);
  void set_zoom(float value);
  void fit(ofd_fit_mode mode);

  // Hands `type` to the registered callback, with the state the change has already left behind.
  // `message` is the UTF-8 text the event carries: the reason behind an OFD_EVENT_ERROR, and the
  // backend's name behind an OFD_EVENT_BACKEND_SELECTED -- which is where a failure with no status to
  // return it from is reported. It has to outlive the call. Never throws: a C++ callback that does
  // must not reach the C boundary.
  void emit(ofd_event_type type, const char* message = nullptr) noexcept;

  // Registers the host's callback, or removes it when `callback` is null. It stays registered
  // across documents until it is replaced.
  void set_event_callback(ofd_event_cb callback, void* user) noexcept;

  // Repaints the client area: the visible pages are collected into one frame and handed to the
  // backend, which paints and presents it. A lost device is recovered and the frame painted again
  // once; any other failure is recorded in last_error rather than thrown, because this runs inside
  // WM_PAINT, and asks for one more frame -- the client of a failed frame is stale, and BeginPaint
  // has already validated it.
  void on_paint();
  void on_size(int width, int height);
  // `new_dpi` is what WM_DPICHANGED carried; the client size is the one the control now has.
  void on_dpi_changed(UINT new_dpi, int width, int height);

  // Moves the view. `scroll_y_dip` is the document row the client area starts at, so a larger
  // value shows a later part of the same page, and it is clamped to what the document has.
  void scroll_to(float y);
  void scroll_by(float dy);

  // One WM_MOUSEWHEEL: `delta` is its wheel delta and `client_y` the pointer's row in client
  // pixels -- turning the message's screen coordinates into that is the window's job. With
  // `control_down` the wheel zooms about the pointer instead of scrolling.
  void on_wheel(int delta, int client_y, bool control_down);

  // One WM_KEYDOWN. Returns whether the control used the key, so a key it does not answer is
  // left to the host and to the system.
  bool on_key(int virtual_key);

  // Recomputes the page tops and, while a fit mode is on, the zoom.
  void relayout();

  // One page laid out, from the cache when it is there. The reference is valid until the next
  // call. Throws PackageError when the page cannot be read.
  const ofd::DisplayList& page_list(int index);

  // One page rasterised offscreen through the backend the control paints with, at the control's
  // own DPI: `zoom_factor` is the caller's, not the view's, so the bitmap is what the control would
  // show at that zoom. This is what the export API wraps and what the control's tests read pixels
  // back through. Returns false, with `out` zeroed and empty, when there is no document or no
  // backend, the page is out of range, or the backend fails; a page that reached the backend and
  // came back without a bitmap says why in last_error.
  bool render_page_bitmap(int page0, float zoom_factor, render::Bitmap* out);

  // Called from WM_NCDESTROY, whichever way the window is going: `hwnd` becomes null and the
  // backend gives the window back, with everything that was built for it. The core itself
  // survives -- the API's handle points at it, and the host may still call the accessors -- and is
  // deleted by ofd_view_destroy.
  void on_window_destroyed() noexcept;

 private:
  // One call through the callback, as the event `type` carrying `message`. Returns false when the
  // callback threw; the exception is the caller's to turn into a report.
  bool notify(ofd_event_type type, const char* message) noexcept;

  // Reports a failure the host has to hear about: OFD_EVENT_ERROR now, or held in `held_reports`
  // while a document is being opened, for open() to flush once it has announced the document.
  void report_error(std::string message) noexcept;
  // Stops holding reports and hands the ones that were held to the callback, oldest first.
  void flush_held_reports() noexcept;

  // The document's height in DIP: the top of the last page plus that page, both measured the way
  // the pages are painted.
  float content_height_dip() const noexcept;
  // The furthest `scroll_y_dip` may go. The client area shows `client height / zoom` DIP of the
  // document, so a zoomed-in view scrolls further down the same document.
  float max_scroll_dip() const noexcept;
  // Zooms to `value` about `anchor_client_y_dip`: the document row under that row of the client
  // area stays where it is.
  void zoom_about(float value, float anchor_client_y_dip);

  void apply_client_size(int width, int height);
  void apply_fit();
  // The laid-out page `index`, or null when it is not in the cache.
  const ofd::DisplayList* cached_page(int index) const noexcept;
  // Lays `index` out and puts it in the cache, newest last, without reporting anything about it.
  // The reference is valid until the next page is laid out. Throws PackageError when the page
  // cannot be read.
  const ofd::DisplayList& lay_out_page(int index);

  // The page's size in DIP: the box its laid-out content was measured with when it has been laid
  // out, and the box Document.xml declares for it otherwise.
  float page_width_dip(int index) const;
  float page_height_dip(int index) const;
  void invalidate() const;

  // Device-bound objects: the backend is made once, before the window, so a machine that cannot
  // draw at all is told about before there is a window to paint. Throws BackendUnavailable when the
  // backend the control was configured for cannot be made.
  void ensure_backend();

  // Whether `status` means the device behind the surface is gone: the backend recovers and the
  // frame is painted again. A control with no backend has nothing to be lost from, so it answers
  // false.
  bool lost(std::int32_t status) const noexcept;

  // Collects the pages the client area shows into one frame, laying out the pages it has to, and
  // hands it to the backend. Returns the backend's status.
  std::int32_t paint_frame();
};

// The control object behind the opaque handle. The C API hands the core itself out, so the two
// are the same address.
inline ViewCore* core_of(ofd_view* handle) noexcept {
  return reinterpret_cast<ViewCore*>(handle);
}

}  // namespace ofd::ui
