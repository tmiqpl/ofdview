#ifndef OFDVIEW_OFDVIEW_H
#define OFDVIEW_OFDVIEW_H

// The OFD viewer control: a Win32 child window that paints the pages of an open OFD
// document, and keeps the page index, the zoom and the fit mode the host asked for.
//
// The control is an ordinary child window of the host's own window. It never pumps
// messages, never creates a thread and never destroys itself: the host destroys it with
// ofd_view_destroy. Everything it needs it reads from its own messages (WM_PAINT, WM_SIZE,
// WM_MOUSEWHEEL, WM_KEYDOWN, and WM_DPICHANGED_AFTERPARENT for a monitor change, which
// Windows sends to the child itself), so a host that forwards nothing still gets a working
// control.
//
// A view outlives its window. If the host destroys the control's window some other way -- by
// destroying its parent, which destroys the child with it -- the handle stays valid and keeps
// answering (a null hwnd, and the page count, page and zoom of the document that was open),
// and still has to be freed with ofd_view_destroy.
//
// Threading: the control is single-threaded, like every Win32 window it is. Every function
// here must be called on the thread that owns the control's window -- the thread that created
// the host's window, in practice -- because the state they write is the state the paint path
// reads and the window itself belongs to that thread. Calling from another thread is undefined
// behaviour; the mutating functions assert it in debug builds. ofd_view_destroy needs that
// thread too, because DestroyWindow refuses to destroy another thread's window.
//
// Input: the control scrolls on WM_MOUSEWHEEL, zooms about the pointer while Ctrl is held,
// and answers VK_NEXT, VK_PRIOR, VK_HOME, VK_END and the up and down arrows on WM_KEYDOWN. A
// click gives it the focus, which is what makes those keys reach it; a wheel message arrives
// at whatever window is under the pointer, so a host that wants the wheel to scroll the pages
// forwards WM_MOUSEWHEEL to the control.
//
// No function here throws: a failure comes back as an ofd_status, and the readable text of
// the most recent one is ofd_view_last_error. Paths are UTF-16.

#include <stdint.h>
#include <windows.h>

#include "ofdview/ofd_outline.h"
#include "ofdview/ofd_status.h"

#ifdef __cplusplus
extern "C" {
#endif

// The control. One handle per window, opaque to the caller.
typedef struct ofd_view ofd_view;

// How ofd_view_fit() sizes the current page.
typedef enum ofd_fit_mode {
  OFD_FIT_WIDTH = 0,  // the page fills the control's width
  OFD_FIT_PAGE,       // the whole page fits inside the control
  OFD_FIT_ACTUAL      // 100%, one DIP per pixel at 96 DPI
} ofd_fit_mode;

// How a control is configured when it is created.
//
// `struct_size` is sizeof(ofd_view_options) as the caller's copy of this header knows it. A
// field that lies past it keeps its default instead of being read, so a caller built against
// an older header stays compatible, and a newer one may append fields.
//
// `background_argb` is the paper colour the pages sit on, 0xAARRGGBB; the default is opaque
// white. OFD gives a page no paper colour of its own -- a page is a box and the content on it, and
// a Background template the document does carry is drawn over this -- so the unpainted part of a
// page, and everything around it, is this. It is the viewer's choice, not the document's. Its
// alpha is not used -- both backends present an opaque surface -- and 0 is therefore not a colour
// a caller can mean: 0 asks for the default, which is what a zeroed structure gets. Black is
// 0xFF000000.
// `page_gap_dip` is the space between two pages, in DIP; the default is 12. Unlike the colour, 0
// is a value a caller can mean -- the pages touching -- so it is taken as given, and a zeroed
// structure asks for that rather than for 12.
//
// `backend` is an ofd_backend, and 0 -- the default a caller that zeroes the structure gets -- is
// OFD_BACKEND_AUTO. A value this build does not know behaves as AUTO too: a caller built against a
// header that added a backend still gets a control rather than a refusal.
typedef struct ofd_view_options {
  uint32_t struct_size;
  uint32_t background_argb;
  uint32_t page_gap_dip;
  uint32_t backend;
} ofd_view_options;

// What a control tells its host about, through the callback of ofd_view_set_event_callback().
typedef enum ofd_event_type {
  OFD_EVENT_DOC_OPENED,    // a document was opened
  OFD_EVENT_PAGE_CHANGED,  // the page on show changed
  OFD_EVENT_ZOOM_CHANGED,  // the zoom changed
  OFD_EVENT_ERROR,         // a frame failed, or a page is not shown as the document wrote it
  // The rasteriser the control paints with, raised by ofd_view_open() before OFD_EVENT_DOC_OPENED:
  // the backend was chosen when the control was created, but a host only has a callback afterwards,
  // so every open says which one it is. `message` is "direct2d" or "gdiplus" and `page_index` is
  // -1, because the backend belongs to the control and not to a page. The backend never changes, so
  // hearing it again only means another document was opened.
  OFD_EVENT_BACKEND_SELECTED
} ofd_event_type;

// One event. It describes the state the change has already left behind: `page_index` and `zoom`
// are the control's values at the moment of the call, except in an OFD_EVENT_BACKEND_SELECTED,
// whose `page_index` is -1. `message` is the UTF-8 reason behind an OFD_EVENT_ERROR and the
// backend's name behind an OFD_EVENT_BACKEND_SELECTED, and null for every other type; like the
// rest of the event it is valid only until the callback returns.
typedef struct ofd_event {
  ofd_event_type type;
  int page_index;
  float zoom;
  const char* message;
} ofd_event;

// Receives the control's events. `user` is the pointer handed to ofd_view_set_event_callback().
typedef void (*ofd_event_cb)(void* user, const ofd_event* event);

// Creates the control as a child of `parent`, at 0 by 0 in its client area: the host sizes and
// places it like any other child. `options` may be null, which means the defaults. On success
// *out is the new view; on failure it is null.
//
// The backend is made here, before there is a window to paint: a control whose backend cannot be
// made is no control at all. A request for OFD_BACKEND_DIRECT2D or OFD_BACKEND_GDIPLUS that cannot
// be served is OFD_E_BACKEND_UNAVAILABLE, not the other backend -- except on a machine without
// d2d1.dll or DWrite.dll, which has no Direct2D at all and shows a named OFD_BACKEND_DIRECT2D
// through GDI+. ofd_view_backend() answers what the control got. OFD_BACKEND_AUTO decides for
// itself and is OFD_E_BACKEND_UNAVAILABLE only when neither backend can be made.
ofd_status OFD_API ofd_view_create(HWND parent, const ofd_view_options* options, ofd_view** out);

// Destroys the control and its window. Passing null does nothing. Any pointer previously
// returned for this view, ofd_view_hwnd() included, is invalid afterwards. A view whose
// window is already gone (the host destroyed the parent) is still freed here, and its
// window is not touched.
void OFD_API ofd_view_destroy(ofd_view* view);

// The control's window, so the host can size, place and show it. Null once the window is
// gone, which is what a host that destroyed its own window sees.
HWND OFD_API ofd_view_hwnd(ofd_view* view);

// The rasteriser this control paints with: OFD_BACKEND_DIRECT2D or OFD_BACKEND_GDIPLUS, the value
// the control was created with, for as long as it lives -- a backend that has stopped working is
// replaced by creating another control with an explicit backend. Never fails: a live control
// answers the backend fixed when it was created and never OFD_BACKEND_AUTO, while a null handle
// has no control behind it and answers OFD_BACKEND_AUTO -- the answer a query with nothing to
// report gives, not a signal -- and passing a handle that has been destroyed is undefined.
ofd_backend OFD_API ofd_view_backend(ofd_view* view);

// Opens the OFD package at `utf16_path`, replacing whatever document was open. Each failure
// class has its own status:
//
//   * OFD_E_OPEN_FAILED -- the file could not be read at all: absent, not a file, no access.
//   * OFD_E_PARSE_FAILED -- the file was read and is not a valid OFD package: not a ZIP
//     container, a missing, malformed or structurally invalid OFD.xml or Document.xml, a bad
//     PhysicalBox, a page without a BaseLoc.
//   * OFD_E_NO_MEMORY -- reading or laying out the document ran out of memory.
//   * OFD_E_RENDER_FAILED -- the package is fine and the graphics objects the control needs to
//     paint it could not be made.
//
// Either way the control is left as it was and the reason is in ofd_view_last_error(). Pages
// are laid out when they are first shown, so a page whose content is unreadable or malformed
// later is reported through ofd_view_last_error() alone -- painting carries no status.
//
// Opening is not re-entrant with itself: the reports an open holds back until the document has
// been announced live in one buffer per view, so an open a callback starts from inside another
// would hand the first document's reports to the second. A callback that reacts to
// OFD_EVENT_DOC_OPENED should let the open it is hearing about finish before it opens or closes
// anything; changing the document from a report that arrived later is what the API expects.
ofd_status OFD_API ofd_view_open(ofd_view* view, const wchar_t* utf16_path);

// Closes the open document, freeing its pages, fonts and images, and returns the zoom to 1.0
// and the fit mode to OFD_FIT_WIDTH: a control with no document has no page size to fit, so it
// starts over and the next document is fitted the way the first one was. The control stays
// usable and reports no pages until another document is opened.
void OFD_API ofd_view_close(ofd_view* view);

// How many pages the open document has; 0 when none is open.
int OFD_API ofd_view_page_count(ofd_view* view);

// The document's outline: the `ofd:Outlines` tree Document.xml declares, flattened into document
// order with every entry's page resolved, read once when the document opened.
//
// The nodes are the document's own, exactly as ofd_doc_outline_* hands them out: the same shape,
// the same order and the same lifetime -- `ofd_outline_info` and the strings it points at stay
// valid until the document is closed, and nothing moves while it is open. A host that shows pages
// through this control and one that draws its own pages write one sidebar, not two.
//
// How many entries the outline has, all levels of it; 0 for a null view, for a view with no
// document open, and for a document that declares no outline.
int OFD_API ofd_view_outline_count(ofd_view* view);

// The first top-level entry, or null when there is nothing to show. Finding the outline is a
// success and clears the view's last error, the way ofd_doc_outline_first() clears the thread's.
const ofd_outline_info* OFD_API ofd_view_outline_first(ofd_view* view);

// The entry `index` in document order -- the numbering ofd_view_outline_count uses -- for a host
// that walks an array rather than the pointers. Null, with the view's last error set, for an index
// outside [0, ofd_view_outline_count()) and for a null view, which has no error to read.
const ofd_outline_info* OFD_API ofd_view_outline_at(ofd_view* view, int index);

// Shows page `index0`, counted from 0. An index outside the document is OFD_E_INVALID_ARG and
// leaves the current page alone.
ofd_status OFD_API ofd_view_go_to_page(ofd_view* view, int index0);

// The current page, counted from 0; 0 when no document is open. Scrolling selects the
// page at the viewport's top (or the next page in a gap); explicit navigation selects its
// requested page even when the viewport cannot scroll that page's top all the way up.
int OFD_API ofd_view_current_page(ofd_view* view);

// Sets the zoom, 1.0 meaning 100%. The value is clamped to [0.1, 8.0], and setting it stops
// any fit mode from resizing the page again on the next WM_SIZE.
void OFD_API ofd_view_set_zoom(ofd_view* view, float zoom);

// The zoom the control paints with, 1.0 meaning 100%.
float OFD_API ofd_view_zoom(ofd_view* view);

// Sizes the page the way `mode` says and keeps it that way across resizes. OFD_FIT_ACTUAL
// clears that behaviour and returns the zoom to 1.0. An unknown mode is OFD_E_INVALID_ARG.
ofd_status OFD_API ofd_view_fit(ofd_view* view, ofd_fit_mode mode);

// The readable text of the most recent failure, in UTF-8, or "" when nothing has failed. It
// stays valid until the next call that fails on this view.
const char* OFD_API ofd_view_last_error(ofd_view* view);

// Registers `callback` -- or removes it, when it is null -- to be called for every event the
// control raises: on the thread that raised it, inside the call that changed the state, and
// with the change already in effect, so a callback that calls back into the control reads the
// new values.
//
//   * OFD_EVENT_BACKEND_SELECTED, then OFD_EVENT_DOC_OPENED and an OFD_EVENT_PAGE_CHANGED for the
//     first page, from ofd_view_open(); the backend was chosen when the control was created and is
//     announced on every open, because a host registers its callback after creating the control;
//   * OFD_EVENT_PAGE_CHANGED when navigation or scrolling selects another current page.
//     Going to the page already selected raises no page-change event;
//   * OFD_EVENT_ZOOM_CHANGED when the zoom changes: ofd_view_set_zoom(), ofd_view_fit(), the
//     ctrl+wheel zoom;
//   * OFD_EVENT_ERROR when a frame could not be painted, when a page could not be laid out or
//     its text had to fall back to a system font, and when the callback itself threw.
//
// A callback must not destroy the view. It may call back into the API, and an exception thrown
// by a C++ callback never reaches the caller of the API: the view is left consistent and the
// failure is reported by ofd_view_last_error(). The callback stays registered, across documents,
// until it is replaced or the view is destroyed.
void OFD_API ofd_view_set_event_callback(ofd_view* view, ofd_event_cb callback, void* user);

// One page as ofd_view_render_to_bitmap() hands it over: what a host saves, prints or hands to
// its own imaging code.
//
// `pixels` holds `height` rows of `width` pixels. A pixel is four bytes in premultiplied blue,
// green, red, alpha order -- the byte order a 0xAARRGGBB word stores, and the layout of a
// 32bppPBGRA surface -- so a word read as one 32-bit little-endian value is 0xAARRGGBB again.
// `stride` is the distance from one row to the next in bytes, and the rows are tightly packed:
// it is always `width * 4`, with no padding after a row's last pixel.
//
// `dpi` is the effective DPI the page was rasterised at, in pixels per inch, so
// `width / dpi * 25.4` is the page's width in millimetres and a host that prints the bitmap at
// `dpi` gets the page at its real size. It carries both the control's DPI scaling and the zoom
// the export was asked for: the same page exported at half the zoom is half as many pixels per
// inch, and the millimetre size the two imply is unchanged.
//
// The buffer belongs to the caller from the moment ofd_view_render_to_bitmap() answers OFD_OK,
// and is released with ofd_view_free_bitmap(), which is CoTaskMemFree underneath: a host that
// keeps the pixels in a COM object of its own can take the buffer over as it stands.
//
// Unlike ofd_view_options this structure carries no `struct_size`, so it cannot grow the way
// that one does: a field could only be added by taking space the structure already holds as
// padding, and it holds none. A later version that needs another field adds a function for it
// rather than extending this one, so a host may rely on the five below.
typedef struct ofd_bitmap {
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  uint32_t dpi;
  uint8_t* pixels;
} ofd_bitmap;

// Renders page `index0`, counted from 0, into *out: the pixels the control would show for that
// page at `zoom`, where 1.0 is 100%. The view's DPI scaling applies on top of `zoom` the way it
// does on screen, and the bitmap is cleared to opaque white before the page is drawn, so what a
// host prints does not depend on the background colour the control was created with. `out->dpi`
// reports the DPI that produced the pixel count -- zoom and the control's DPI both -- so the
// printed page keeps its real size whatever display the export was made on.
//
// The bitmap is `width * height * 4` bytes, which is 3.5 MB for an A4 page at 96 DPI and 228 MB
// for the same page at 800%: a main-memory buffer that grows with the square of the zoom. Peak
// memory is about three times that while the page is drawn: the render target the page goes on
// and the CPU-readable copy it is read back from are that size each.
//
// Called on the control's thread, like every other function here, because the render goes
// through the control's own backend -- a WIC render target on Direct2D, the GDI+ state the
// control made on GDI+ -- with the fonts and decoded images that backend owns.
//
// Fails with OFD_E_INVALID_ARG -- *out zeroed -- when `view` or `out` is null, no document is
// open, `index0` is not a page of it, or `zoom` is outside [0.1, 8.0], the range
// ofd_view_set_zoom() keeps the control to; with OFD_E_NO_MEMORY when the buffer cannot be
// allocated; and with OFD_E_RENDER_FAILED when the page could not be drawn. A failed call
// leaves *out zeroed, so there is nothing to free, and the reason is in
// ofd_view_last_error().
ofd_status OFD_API ofd_view_render_to_bitmap(ofd_view* view, int index0, float zoom,
                                             ofd_bitmap* out);

// Frees the pixels of a bitmap ofd_view_render_to_bitmap() filled, and zeroes the structure so
// the same one may be rendered into again. Passing null, or a bitmap that holds no pixels, does
// nothing.
void OFD_API ofd_view_free_bitmap(ofd_bitmap* bitmap);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // OFDVIEW_OFDVIEW_H
