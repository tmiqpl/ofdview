#ifndef OFDVIEW_OFD_STATUS_H
#define OFDVIEW_OFD_STATUS_H

// The two enums both public headers speak: the status every call answers and the rasteriser a
// document is painted by. They live here rather than in ofdview.h so the document API can include
// them without <windows.h> and without the control.
//
// Nothing in this header is Windows- or control-specific: a status is what a call that fails
// returns, and a backend is which of the two rasterisers draws.

#include <stdint.h>

// The calling convention of every function in the two public C headers: __stdcall, written once
// here and spelled out on each of them as OFD_API.
//
// It matters only on a 32-bit target. There the two conventions produce different machine code
// -- who pops the arguments -- and different decorated names -- `_ofd_view_open@8` rather than
// `_ofd_view_open` -- so a caller that builds an import library or declares these functions
// itself has to agree with the library, and __stdcall is what a Win32 host or a non-Microsoft
// compiler's default expects. On x64 there is one convention per platform and this expands to
// nothing, which is also what Windows' own WINAPI does.
//
// A host may define OFD_API before including these headers to override it, as it may for WINAPI.
#if !defined(OFD_API)
#if defined(_WIN32) && (defined(_M_IX86) || defined(__i386__))
#define OFD_API __stdcall
#else
#define OFD_API
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Everything the API can fail at. OFD_OK is 0 and every failure is positive, so a caller
// may test the result as a boolean.
typedef enum ofd_status {
  OFD_OK = 0,
  OFD_E_INVALID_ARG,
  OFD_E_OPEN_FAILED,
  OFD_E_PARSE_FAILED,
  OFD_E_UNSUPPORTED,
  OFD_E_NO_MEMORY,
  OFD_E_RENDER_FAILED,
  // The graphics backend the caller asked for could not be made on this machine:
  // ofd_view_create() and ofd_doc_open() say so instead of quietly handing back the other one. For
  // the control's create it leaves nothing behind -- no view, and so no last error to ask -- while
  // the document API's open records the reason like every other failure of a document call.
  OFD_E_BACKEND_UNAVAILABLE
} ofd_status;

// Which rasteriser pages are painted with.
//
// The choice is fixed when the control or the document is created and never changes: the fonts, the
// decoded images and the surface all belong to the backend that made them, so a backend that has
// stopped working is answered by creating another view or document, not by switching this one.
//
// OFD_BACKEND_AUTO lets the library decide: Direct2D where it can be made, GDI+ otherwise. The no-
// API path -- a test run, a diagnosis in the field -- may name the backend instead, with the
// environment variable OFDVIEW_BACKEND=direct2d or OFDVIEW_BACKEND=gdiplus, which is read only
// when the request is AUTO.
typedef enum ofd_backend {
  OFD_BACKEND_AUTO = 0,      // the library chooses; Direct2D, with GDI+ if it cannot be made
  OFD_BACKEND_DIRECT2D = 1,  // Direct2D; see the exception below, then a failure
  OFD_BACKEND_GDIPLUS = 2    // GDI+, or a failure
} ofd_backend;

// Naming a backend asks for that one, and a request that cannot be served is refused rather than
// quietly answered with the other -- the thing asked for may be what a host is required to run.
// One exception: a machine without d2d1.dll or DWrite.dll has no Direct2D to give anyone, and a
// named OFD_BACKEND_DIRECT2D is shown through GDI+ there, because the alternative is showing
// nothing. ofd_view_backend() and ofd_doc_backend() answer what a control or document got.

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // OFDVIEW_OFD_STATUS_H
