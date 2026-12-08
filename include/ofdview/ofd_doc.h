#ifndef OFDVIEW_OFD_DOC_H
#define OFDVIEW_OFD_DOC_H

// The document API: an OFD package opened, read and drawn with no window anywhere.
//
// This is the half of the viewer a converter, an archiving service or a test rig wants. It has the
// shape pdfium's document API has -- initialise a library, load a document, ask how many pages it
// has and how big one is, render that page into a buffer you own, close -- because that is the
// sequence a host and its bindings already know, and because nothing here needs a window, a
// message pump or a thread that has one.
//
// The pages are the control's pages: the same parser, the same layout pass and the same seals, and
// on the same backend the same pixels. So the control's "Known limitations" are this API's too --
// text is drawn and not extractable, nothing is edited or saved, a seal is drawn and not verified.
//
// Threading: ofd_init() is called once per thread that will use this API, because it is the thread
// the rasteriser's COM apartment is made on. A document, and every page of a document, belong to
// the thread that opened it: every call on them must come from that thread. Several documents may
// be open at once, on one thread or on several, and they do not share state. A page must be closed
// before the document it came from.
//
// No function here throws: a failure comes back as an ofd_status (or as a null handle, a 0 count or
// an empty string where the return type cannot carry one), and the status and text of the calling
// thread's most recent failure are ofd_last_error() and ofd_last_error_message().

#include <stddef.h>
#include <stdint.h>

#include "ofdview/ofd_status.h"

#ifdef __cplusplus
extern "C" {
#endif

// One open document; one open page of one. Opaque to the caller.
typedef struct ofd_doc ofd_doc;
typedef struct ofd_page ofd_page;

// How ofd_init() is configured.
//
// `struct_size` is sizeof(ofd_init_options) as the caller's copy of this header knows it: a field
// that lies past it keeps its default instead of being read, so a caller built against an older
// header stays compatible.
//
// `backend` is an ofd_backend, and 0 -- the default a zeroed structure gets -- is
// OFD_BACKEND_AUTO: Direct2D where it can be made, GDI+ otherwise. Naming one asks for that one or
// for an open that fails with OFD_E_BACKEND_UNAVAILABLE, never for the other. A value this build
// does not know behaves as AUTO, so a caller built against a header that added a backend still
// gets a document.
//
// The choice is per thread and is settled by the thread's first successful ofd_init(): a later
// call on the same thread may repeat it or ask for AUTO, but naming a different backend is
// OFD_E_INVALID_ARG. It is read when a document is opened, so a caller that settles it first and
// opens second is the shape the API is written for.
typedef struct ofd_init_options {
  uint32_t struct_size;
  uint32_t backend;
} ofd_init_options;

// One page drawn into: `height` rows of `width` pixels, four bytes each, rows `stride` bytes
// apart.
//
// A pixel is four bytes in premultiplied blue, green, red, alpha order -- the byte order a
// 0xAARRGGBB word stores, and the layout of a 32bppPBGRA surface -- so a word read as one 32-bit
// little-endian value is 0xAARRGGBB again. The page is the document's paper: the pixels it covers
// end opaque white behind the page's ink, whatever they held before.
//
// The pixels belong to the caller. ofd_surface_init() takes a buffer the caller already has, of
// any stride at least `width * 4`; ofd_surface_alloc() makes one, which ofd_surface_free() then
// releases. Freeing a surface that ofd_surface_init() filled is not the allocator's job and is not
// what ofd_surface_free() does.
typedef struct ofd_surface {
  uint8_t* pixels;
  int32_t width;
  int32_t height;
  int32_t stride;  // bytes from one row to the next; 0 in ofd_surface_init means width * 4
} ofd_surface;

// Initialises the library for the calling thread and settles its backend; see ofd_init_options.
// Every thread that will open a document calls it once, and ofd_shutdown() as many times when it
// is done: the reference is counted per thread, and the thread is uninitialised when its last one
// goes. `options` may be null, which asks for AUTO.
//
// Fails with OFD_E_INVALID_ARG when a backend is named that the thread has already settled
// differently, and nothing is initialised by the failed call. Whether the backend can be made on
// this machine is not asked here -- there is nothing to draw yet -- so a machine with neither
// rasteriser answers at the first ofd_doc_open() with OFD_E_BACKEND_UNAVAILABLE instead.
ofd_status OFD_API ofd_init(const ofd_init_options* options);

// Drops one reference the calling thread holds. Calling it on a thread that was never initialised,
// or more times than it initialised, does nothing.
void OFD_API ofd_shutdown(void);

// The backend the calling thread settled on: OFD_BACKEND_DIRECT2D or OFD_BACKEND_GDIPLUS once
// ofd_init() has succeeded on it, and OFD_BACKEND_AUTO before that -- the answer of a query with
// nothing to report, not a signal. Which rasteriser a document actually got is ofd_doc_backend()'s,
// because a machine forced a fallback the request did not expect.
ofd_backend OFD_API ofd_init_backend(void);

// Opens the OFD package at `utf16_path`, or the one `bytes` of `length` hold, as a document. On
// success `*out` is the new document; on failure it is null. Each failure class has its own status:
//
//   * OFD_E_INVALID_ARG -- a null pointer, or a thread that never called ofd_init().
//   * OFD_E_OPEN_FAILED -- the file could not be read at all: absent, not a file, no access.
//   * OFD_E_PARSE_FAILED -- the bytes were read and are not a valid OFD package.
//   * OFD_E_NO_MEMORY -- reading or laying out the document ran out of memory.
//   * OFD_E_BACKEND_UNAVAILABLE -- the package is fine and this thread's backend could not be
//     made, which is the answer ofd_init() did not have to give because it does not draw.
//
// The bytes are copied, so a caller may free its own copy when the call returns.
ofd_status OFD_API ofd_doc_open(const wchar_t* utf16_path, ofd_doc** out);
ofd_status OFD_API ofd_doc_open_memory(const void* bytes, size_t length, ofd_doc** out);

// Closes the document and everything it holds: its pages, fonts and images. Every page of it must
// have been closed first -- a page handle whose document is closed answers OFD_E_INVALID_ARG and
// nothing more, which is checked and not assumed. Closing the same handle again does nothing.
//
// The handle itself stays allocated, a few dozen bytes per closed document: that is what makes a
// second close a no-op and a page that outlived its document answerable. Passing null does nothing.
void OFD_API ofd_doc_close(ofd_doc* doc);

// How many pages the document has; 0 for a null handle.
int OFD_API ofd_doc_page_count(const ofd_doc* doc);

// The size of page `index0`, counted from 0, in points: 1/72 inch, the unit pdfium reports a page
// in, so a page 210 mm wide is 595.28 points and an existing pipeline's arithmetic carries over.
// A page's own box beats the `PageArea` the document declares, which is the box the control fits
// its pages against too.
//
// Fails with OFD_E_INVALID_ARG for a null handle or output pointer and an index that is not a page
// of this document, and with OFD_E_PARSE_FAILED for a page that cannot be read.
ofd_status OFD_API ofd_doc_page_size(const ofd_doc* doc, int index0, double* width_pt,
                                     double* height_pt);

// One entry of a document's outline (its bookmarks tree), as ofd_doc_outline_info() reports it.
//
// The outline is the `ofd:Outlines` tree Document.xml declares, read depth first: the entries come
// back in document order, which is pre-order, so an entry's own children are not the entries that
// immediately follow it -- a child's children come between it and its next sibling. `parent` is
// what rebuilds the tree a host draws: an entry whose `parent` is -1 is a top-level heading, and
// the children of an entry are the entries naming its index, in order. `child_count` is how many
// there are, so a host can size a subtree without counting first.
//
// `page_index` is the page the entry jumps to, counted from 0 like every other index here: it is
// the page its `Goto` names -- through `Dest@PageID` or through one of the document's named
// destinations -- and -1 when the entry names no page of this document. An entry that jumps
// nowhere is not a failure: a heading with no `Goto`, one that only opens a URI, and one whose
// page or bookmark is missing all come back with -1, and the entry is still part of the outline.
//
// `title` is UTF-8 and points at the document's own copy, so it stays valid until the document is
// closed and is never null -- "" for an entry the document wrote without one. `expanded` is the
// entry's `Expanded` as 1 or 0, which is what a host opens its tree with; the schema defaults it
// to true, so only a document that says otherwise answers 0.
//
// Unlike ofd_view_options and like ofd_bitmap this structure carries no `struct_size`: it has no
// field to give away, and a later one that needs another field adds a function for it rather than
// extending this one.
typedef struct ofd_outline_info {
  const char* title;
  int page_index;
  int parent;
  int child_count;
  int expanded;
} ofd_outline_info;

// How many entries the document's outline has, all levels of it; 0 for a null or closed document
// and for a document that declares no outline.
int OFD_API ofd_doc_outline_count(const ofd_doc* doc);

// Reads outline entry `index`, counted from 0 in document order, into *out. The whole structure is
// written on success, so a caller may read every field without testing it first, and `title`
// outlives the call.
//
// Reading the outline does not lay any page out: it is the document's own data, and it is read the
// way the document wrote it whatever the backend is and whatever state the pages are in.
//
// Fails with OFD_E_INVALID_ARG, and writes nothing, for a null or closed document, a null `out`,
// and an index that is not an entry of this document's outline.
ofd_status OFD_API ofd_doc_outline_info(const ofd_doc* doc, int index, ofd_outline_info* out);

// How the target of a jump describes the part of the page to show (表54).
//
// A `Goto` names a page and, by this type, says which of its four coordinates place the view in it:
// `OFD_DEST_XYZ` uses `left`, `top` and `zoom`; `OFD_DEST_FIT` frames the whole page;
// `OFD_DEST_FITH` the page's width and only `top`; `OFD_DEST_FITV` its height and only `left`;
// `OFD_DEST_FITR` the box the four coordinates make. `OFD_DEST_NONE` means the entry's action is
// not a `Goto` at all -- it opens a URI, or the entry is a plain heading -- or that it names a type
// this build does not know, in which case the page is still the page and only the box is unknown.
typedef enum ofd_dest_type {
  OFD_DEST_NONE = 0,
  OFD_DEST_XYZ,
  OFD_DEST_FIT,
  OFD_DEST_FITH,
  OFD_DEST_FITV,
  OFD_DEST_FITR
} ofd_dest_type;

// What activating an outline entry does (CT_Action, 表51): either a jump inside this document, or
// the URI the entry opens. `ofd_doc_outline_action()` fills it.
//
// A jump's box is in points -- 1/72 inch, the unit `ofd_doc_page_size` answers a page in -- taken
// from the page's own space, so `left` and `top` are where the page's top-left corner moves to and
// can be compared with the page's size as it is reported here. A coordinate the document did not
// write is 0, which is what 表54 defaults it to; which of the four a `dest_type` gives meaning to
// is 表54's business. `zoom` is 1.0 for 100%, and 0 -- the standard's "absent" -- means the view
// keeps the zoom it has.
//
// `uri` is the address a `URI` action opens, in UTF-8, pointing at the document's own copy: valid
// until the document is closed, and "" for every entry that does not open one.
typedef struct ofd_action {
  ofd_dest_type dest_type;
  int page_index;
  double left;
  double top;
  double right;
  double bottom;
  double zoom;
  const char* uri;
} ofd_action;

// Reads what activating outline entry `index` does into *out: the page it jumps to and the box and
// zoom it lands with, or the URI it opens. `page_index` is the same value ofd_doc_outline_info()
// reports, -1 when the entry names no page of this document.
//
// Fails with OFD_E_INVALID_ARG, and writes nothing, for a null or closed document, a null `out`,
// and an index that is not an entry of this document's outline.
ofd_status OFD_API ofd_doc_outline_action(const ofd_doc* doc, int index, ofd_action* out);

// The rasteriser this document's pages are drawn with: OFD_BACKEND_DIRECT2D or OFD_BACKEND_GDIPLUS,
// never OFD_BACKEND_AUTO. A null handle has no document behind it and answers OFD_BACKEND_AUTO --
// the answer of a query with nothing to report, not a signal -- and a handle that has been closed
// is undefined.
ofd_backend OFD_API ofd_doc_backend(const ofd_doc* doc);

// Opens page `index0` of `doc`. The page holds the layout of that page -- its own copy, taken here
// -- so every render through the handle reuses it, whatever else the document lays out in between,
// and a page the package cannot read is refused at this call rather than at the first render. It
// does not extend the document's own life: it must be closed before its document.
ofd_status OFD_API ofd_page_open(ofd_doc* doc, int index0, ofd_page** out);
void OFD_API ofd_page_close(ofd_page* page);

// The page's size in points, as ofd_doc_page_size() answers it.
ofd_status OFD_API ofd_page_size(const ofd_page* page, double* width_pt, double* height_pt);

// What this page has that was not read as the standard writes it -- an attribute that fell back to
// a default, a required one the document left out, text that had to be drawn with a system font --
// in the wording of the control's OFD_EVENT_ERROR for the same page: one sentence per finding, and
// "" when the page is as the document wrote it. It is the same message the control raises, so a host
// that reads both reads one thing. The pointer is valid until the page's next call, and a page whose
// document is closed answers "" with OFD_E_INVALID_ARG as the thread's last error.
const char* OFD_API ofd_page_report(const ofd_page* page);

// Draws the page into `surface`: the page's paper and its ink, scaled uniformly -- one factor for
// both axes -- to fit the `width` x `height` box whose top-left pixel is (`left`, `top`), rotated
// clockwise by `rotate` degrees, and clipped to the surface.
//
// `rotate` is 0, 90, 180 or 270. The box holds the page the way it is drawn, so a quarter turn fits
// the page's height into the box's width. The fit leaves no ink outside the box and never distorts
// the page: the tighter of the two axes decides, and a box of the wrong shape simply has paper on
// one side. A box that runs off the surface draws what fits and is not a failure, and the rest of
// the surface -- everything the page's paper does not cover, the padding a stride leaves included
// -- is left exactly as it was, so a caller may tile several pages into one buffer.
//
// Every pixel the page covers ends opaque: the paper is cleared to opaque white before the page is
// drawn on it.
//
// Fails with OFD_E_INVALID_ARG -- and draws nothing -- for a null handle, a page whose document is
// closed, a surface with no pixels or no area, a stride shorter than a row, a box with no area or a
// box larger than a page is ever rasterised at (65536 pixels either way), a rotation that is not a
// quarter turn; with OFD_E_PARSE_FAILED for a page that cannot be read; and with OFD_E_RENDER_FAILED
// when the backend could not draw it, an allocation failure inside the backend's own rasterising
// included -- the backends report a failure they cannot name as one status, which is the one this
// call has for them.
ofd_status OFD_API ofd_page_render(ofd_page* page, ofd_surface* surface, int left, int top,
                                   int width, int height, int rotate);

// Points `surface` at `pixels` -- the caller's own buffer -- as `width` x `height` pixels with rows
// `stride` bytes apart; a `stride` of 0 means `width * 4`, and any stride of at least that is
// accepted, padded rows included. Fails with OFD_E_INVALID_ARG for a null pointer, an area that is
// not positive, or a stride shorter than a row -- and leaves the surface as it was.
ofd_status OFD_API ofd_surface_init(ofd_surface* surface, void* pixels, int width, int height,
                                    int stride);

// Makes a `width` x `height` surface, tightly packed, the pixels of the calling thread's COM heap
// (CoTaskMemAlloc, so a host that keeps them in a COM object of its own can take them over). Fails
// with OFD_E_NO_MEMORY when they cannot be allocated, leaving the surface zeroed.
ofd_status OFD_API ofd_surface_alloc(ofd_surface* surface, int width, int height);

// Releases the pixels ofd_surface_alloc() made and zeroes the structure. A surface ofd_surface_init()
// pointed at a caller's own buffer is not this function's to free: it zeroes the structure and
// leaves the buffer alone, because the memory it was given is the caller's. Either way calling it on
// a zeroed structure, or twice, does nothing.
void OFD_API ofd_surface_free(ofd_surface* surface);

// The status of the calling thread's most recent failed call, OFD_OK when nothing has failed since
// the thread started or since it was last successful, and the UTF-8 text of the reason -- "" when
// there is none. Both are per thread, and the text stays valid until the next call on the thread.
ofd_status OFD_API ofd_last_error(void);
const char* OFD_API ofd_last_error_message(void);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // OFDVIEW_OFD_DOC_H
