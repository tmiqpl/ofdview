# ofdview

[English](README.md) | [中文](README.zh-CN.md)

An embeddable OFD document viewer for Windows (C++20). One `ofdview.dll` carries a
platform-independent parsing and layout library, a render backend of your choice (Direct2D with
DirectWrite, or GDI+), and two C APIs over it: a Win32 child-window control with a header-only C++
wrapper, and a windowless document API shaped like pdfium's. A host creates the control as a child
of its own window, hands it an OFD package, and gets a scrolling, zoomable, DPI-aware page view;
exporting a page to a bitmap or a PNG is one more call. A host with no window -- a converter, a
service, a test rig -- opens the package with the document API and draws a page into a buffer it
owns.

## Contents

- [At a glance](#at-a-glance)
- [Requirements](#requirements)
- [Dependencies](#dependencies)
- [Build and test](#build-and-test)
- [Using the control](#using-the-control)
- [The document API (headless)](#the-document-api-headless)
- [The demo](#the-demo)
- [What the viewer reads](#what-the-viewer-reads)
- [Known limitations](#known-limitations)
- [The code](#the-code)
- [Conventions](#conventions)

## At a glance

**What you get**

- One DLL, no runtime to install: the C runtime is linked in (`/MT`) and the binaries load on
  Windows XP through [YY-Thunks](#dependencies).
- Two C APIs in one binary: a child-window control (`ofdview.h`, plus `ofdview.hpp` as an RAII C++
  value) and a headless document API modelled on pdfium (`ofd_doc.h`).
- A page view with scrolling, zoom (10-800%), fit-width/fit-page, page navigation, an outline, and
  per-monitor DPI awareness -- all of it a child window the host sizes like any other.
- Offscreen export to premultiplied BGRA with the DPI it was rasterised at, and a PNG writer that
  records that density.
- One parser and one layout pass behind both APIs, so a control and a converter lay a page out with
  the same code.
- A render layer that a third rasteriser can be added to without touching the document model: see
  [A third rasteriser](#a-third-rasteriser).

**What it is not**

- Not an editor, not a signer, not a printer driver: nothing is saved, verified or spooled. See
  [Known limitations](#known-limitations).
- Not a text extractor: there is no text API, because the display list draws glyphs and keeps no
  characters.
- Not a pixel-identical pair of backends: Direct2D and GDI+ agree on geometry and layout, not on
  every pixel value.

## Requirements

- Windows XP or newer, x86 (Win32). The binaries are linked for XP -- subsystem 5.01 -- and the
  entry points XP does not have are thunked by YY-Thunks, so they load there. Pictures and the PNG
  export need WIC, which is Vista and newer: a page of paths and text shows on XP, one with an
  image does not.
- No runtime to install: the default build links the C runtime into `ofdview.dll` (`/MT`).
- Visual Studio 2026 (MSVC toolset v145) with the Windows SDK.
- CMake 3.28 or newer (`cmake` must be on `PATH`).

## Dependencies

Vendored as git submodules, pinned to a release tag:

| Path | Version | CMake target |
| --- | --- | --- |
| `third_party/zlib` | 1.3.1 | `ofd_zlib` (STATIC) |
| `third_party/pugixml` | 1.14 | `ofd_pugixml` (STATIC) |

Both are compiled as our own static targets instead of through `add_subdirectory`, so their CMake
options, install rules and shared-library targets never leak into this build and the CRT choice
stays ours. Their warnings are off (`/W0`) and their include directories are `SYSTEM`
(`/external:I`), so `/W4 /WX` applies to this project's code only. No package manager and no
network access are needed for those two: a fresh checkout needs
`git submodule update --init --recursive` once.

One dependency is not vendored. [YY-Thunks](https://github.com/Chuyu-Team/YY-Thunks) 1.2.3 answers
for the entry points a Windows 10 SDK build imports that Windows XP never had -- `GetDpiForWindow`,
`InitializeCriticalSectionEx`, the SRW lock and condition-variable calls the static CRT makes,
`GetSystemTimePreciseAsFileTime`, `CreateFile2`, and the rest of that gap. It comes from NuGet,
which is what upstream recommends and the artifact that links here: `Directory.Build.props` beside
`CMakeLists.txt` carries the `PackageReference` and the oldest system
(`WindowsTargetPlatformMinVersion` 5.1.2600), and since the projects CMake generates are `.vcxproj`
files it reaches all of them -- the DLL, the demo and the tests alike. It also gives each generated
project its own NuGet assets directory, because CMake points them all at one `obj/` where their
restore files would otherwise overwrite each other.

That is the one thing this project takes from the network, and only while a build directory is new:
the restore leaves the package in the local NuGet cache, and the next section has the one command
that runs it.

## Build and test

```bash
cmake --preset vs2026-x86
cmake --build build-x86 --config Debug --parallel
ctest --test-dir build-x86 -C Debug --output-on-failure
```

The preset configures a multi-config Visual Studio build for 32-bit Windows in `./build-x86`.
Artifacts land in `build-x86/Debug` (or `build-x86/Release`) as `ofdview.dll`, the import library
`ofdview.lib` a host links, `ofdview_tests.exe` and `ofdview_demo.exe`. Nothing is installed: the
DLL, its import library, the headers and one PDB per binary are the whole deliverable. The build
also makes `ofdview_static.lib`, the same code as a static library; the test suite links that one,
because it reaches the parser, the layout pass and both backends directly, which the DLL
deliberately does not export.

### A build directory's one-time NuGet restore

A build directory needs the NuGet restore once, and it has to lie inside the source tree: the
thunks are declared in `Directory.Build.props`, which MSBuild finds by walking up from the project
CMake generates, so a build directory elsewhere is built without them. The trailing `-- -r` is
MSBuild's restore passed through CMake, and the three targets named are the ones that link:

```bash
cmake --preset vs2026-x86
cmake --build build-x86 --config Debug --target ofdview ofdview_demo ofdview_tests -- -r
```

After that the package sits in the local NuGet cache and a plain build needs nothing. A directory
that skips the restore -- or one outside the source tree -- still builds and still links, and the
DLL it makes names today's entry points instead of the thunks'. That is a DLL Windows XP cannot
load, and it is only `tests/test_no_d3d_imports.cpp`'s
`the_dll_asks_windows_xp_for_nothing_it_never_had` that turns it into a failing test instead of a
surprise on the machine that still runs XP.

### The CRT

The CRT is selected once for every target, the vendored ones included. The default is the static
runtime (`/MT`, `/MTd` in Debug): `ofdview.dll` carries its own C runtime and names no DLL from the
VC++ redistributable in its import table, so a host ships the DLL and the headers and installs
nothing. That is sound for a DLL here because no CRT-owned memory crosses the public boundary -- a
surface's and a bitmap's pixels are the caller's or `CoTaskMemAlloc`'s, and a failure's text stays
inside the DLL until the next call -- and `tests/test_no_d3d_imports.cpp` fails the build's tests
if a runtime DLL ever appears in the import table again.

`-DOFDVIEW_STATIC_RUNTIME=OFF` links the DLL runtime (`/MD`) instead, which makes for a smaller DLL
and leaves the redistributable to the host:

```bash
cmake --preset vs2026-x86 -DOFDVIEW_STATIC_RUNTIME=OFF
cmake --build build --config Release --parallel
```

### Running the suite

`ctest` runs the test suite twice, once under each render backend: `ofdview_tests_direct2d` and
`ofdview_tests_gdiplus` are the same executable with `OFDVIEW_BACKEND` naming the backend, and both
have to pass. The cases that assert on Direct2D's own objects are marked as needing it and are
skipped in the GDI+ run, which ends with how many it skipped.

Run the test executable directly to see individual cases, and use `--filter <substring>` to run
only the cases whose name contains the substring, or `--skip-backend <direct2d|gdiplus>` to run the
suite the way one of the two entries does:

```bash
./build-x86/Debug/ofdview_tests.exe
./build-x86/Debug/ofdview_tests.exe --filter export_
./build-x86/Debug/ofdview_tests.exe --skip-backend direct2d
```

The last line of the output is always `N tests, M failures`; the process exit code is non-zero if
any check failed (2 if the command line itself was invalid). A run that skipped the cases of
another backend adds a line after it saying how many.

## Using the control

### Three calls

Link the `ofdview` target in CMake and include `ofdview/ofdview.h`. It builds `ofdview.dll`, so the
host ships that DLL beside its executable (the import library is what the link uses):

```cmake
add_subdirectory(ofdview)                       # or point at the built ofdview.lib
target_link_libraries(my_app PRIVATE ofdview)
```

Then the whole integration is three calls: create, open, destroy.

```cpp
ofd_view* view = nullptr;
ofd_view_create(hwnd, nullptr, &view);          // a child of your window, at 0 by 0
ofd_view_open(view, L"C:\\docs\\sample.ofd");   // a UTF-16 path; the status says what failed
MoveWindow(ofd_view_hwnd(view), 0, 0, width, height, TRUE);
...
ofd_view_destroy(view);                         // before your frame window is destroyed
```

The control paints itself and reads only its own messages (`WM_PAINT`, `WM_SIZE`,
`WM_MOUSEWHEEL`, `WM_KEYDOWN`, and `WM_DPICHANGED_AFTERPARENT`, which Windows sends to the child
itself when the monitor's scale changes): the host sizes and places it like any other child, and
forwards the wheel if it wants that to reach the pages. It never pumps messages, never creates a
thread and never destroys itself.

Behind it is the document API's model: the package, its resources, its seals, the laid-out pages
and the outline are read once when the document opens, and the control adds what is a window's --
its device, the scroll position, the zoom, the fit -- and paints those pages with its own
rasteriser. The two faces therefore lay a page out with one piece of code, and neither owns the
other's device.

Every call belongs to the thread that owns the control's window. Nothing throws: a failure comes
back as an `ofd_status` (`OFD_OK` is 0, every failure is positive) and the readable text of the
most recent one is `ofd_view_last_error()`, in UTF-8.

### Options, and which backend paints

The pages are painted by one of two rasterisers: Direct2D (with DirectWrite for text) or GDI+.
Which one is settled when the control is created and never changes, because the fonts, the decoded
images and the window surface all belong to the backend that made them.

```c
ofd_view_options options = {0};
options.struct_size = sizeof options;
options.backend = OFD_BACKEND_AUTO;            // the default, and what a zeroed struct means
ofd_view_create(hwnd, &options, &view);
ofd_backend selected = ofd_view_backend(view); // OFD_BACKEND_DIRECT2D or OFD_BACKEND_GDIPLUS
```

`background_argb` is the paper colour: OFD gives a page no paper colour of its own (a Background
template in the document paints over this, and is drawn whether or not a host sets it), so the
unpainted part of a page and the space around it are what the host asks for here. That `{0}` leaves
it at 0, which is not a colour the control can paint -- the surface is opaque, so alpha 0 has
nothing to mean -- and 0 therefore asks for the default, opaque white; black is `0xFF000000`.
`page_gap_dip` is not like that: 0 is the pages touching, so a zeroed structure asks for that rather
than for the default 12.

`OFD_BACKEND_AUTO` lets the control choose: Direct2D where it can be made, GDI+ otherwise. It is
also what a host that zeroes the structure, passes no options at all, or was built against an
`ofd_view_options` that predates the field asks for. `OFD_BACKEND_DIRECT2D` and
`OFD_BACKEND_GDIPLUS` name one backend and get exactly that one: `ofd_view_create` answers
`OFD_E_BACKEND_UNAVAILABLE` rather than handing back the other backend, because a host that named
one may be required to run it. The one exception is a machine that does not have the backend at
all -- `d2d1.dll` or `DWrite.dll` missing -- because there is nothing to refuse there: the document
is shown through GDI+ and the control reports that, so a host that named Direct2D reads
`OFD_BACKEND_GDIPLUS` back instead of failing to open.

`ofd_view_backend()` never fails: a live control answers the backend fixed when it was created and
never `OFD_BACKEND_AUTO`, while a null handle has no control behind it and answers
`OFD_BACKEND_AUTO` -- the answer a query with nothing to report gives, not a signal -- and passing
a handle that has been destroyed is undefined. `ofd_view_open()` raises
`OFD_EVENT_BACKEND_SELECTED` before `OFD_EVENT_DOC_OPENED` on every open -- `message` is
`"direct2d"` or `"gdiplus"` and `page_index` is -1 -- so a host that registers its callback after
creating the control still hears which backend paints its pages. The `OFDVIEW_BACKEND` environment
variable (`direct2d` or `gdiplus`) replaces the choice for AUTO only, for a test run or a diagnosis
in the field; it is not a switch either, since it is read when the control is created.

A backend that fails for good -- the surface is gone and cannot be rebuilt, or it cannot be made
again -- is reported like any other failure that has no status to return it from: an
`OFD_EVENT_ERROR`. There is no way to move a control to the other backend, and that is deliberate:
the answer is to destroy the control and create another one that names the backend to use instead.

```c
// The frames keep failing on the backend this control was made with.
ofd_view_destroy(view);
options.backend = OFD_BACKEND_GDIPLUS;
ofd_view_create(hwnd, &options, &view);   // reopened from there
```

#### How Direct2D is reached

The Direct2D side is written against the 1.0 render targets: the window is an
`ID2D1HwndRenderTarget`, a page is exported through an `ID2D1WicBitmapRenderTarget` over a WIC
bitmap, and nothing in this project creates a Direct3D device or a DXGI swap chain. So
`ofdview.dll`, `ofdview_demo.exe` and `ofdview_tests.exe` import neither `d3d11.dll` nor `dxgi.dll` --
the test suite asserts that against their own import tables, the DLL's included, because that is the
image a host ships. What `d2d1.dll` does inside itself is Microsoft's business; the requirement here
is that this project does not depend on Direct3D.

`d2d1.dll` and `DWrite.dll` are not imported either. The two entry points this library needs,
`D2D1CreateFactory` and `DWriteCreateFactory`, are resolved through `LoadLibrary` the first time a
run actually builds that backend, so a host that paints through GDI+ never maps `d2d1.dll` at all --
`tests/test_no_d3d_imports.cpp` reads the DLL's and both executables' import tables, and the demo
reports what a run really loaded with `--report-modules`. GDI+ pulls `DWrite.dll` in by itself as
soon as it creates a font family (measured on Windows 11), so a page with text has that DLL in the
process whichever backend drew it; what this project guarantees is that it does not ask for it. A
machine without Direct2D is not a document that cannot be shown: a run that named
`OFD_BACKEND_DIRECT2D` gets GDI+ anyway, and reads that backend back from `ofd_view_backend()` and
the `OFD_EVENT_BACKEND_SELECTED` message. A Direct2D that is installed but cannot be made -- a
factory that refuses to start, a surface that cannot be built -- keeps its refusal and stays
`OFD_E_BACKEND_UNAVAILABLE`, because that is a machine that has the rasteriser and failed to give it,
not one that has none.

#### What the two backends do differently

Both backends draw the same document, but not the same pixels: GDI+ draws text one glyph at a time
and its antialiasing differs from Direct2D's, so the two agree on geometry and layout, not on every
pixel value. They also resolve a run's font differently when the family the document named cannot
draw its characters: GDI+ walks its own chain (embedded file, installed family of that name, a
coverage check, then a CJK-capable fallback), while Direct2D asks
`IDWriteFontFallback::MapCharacters`. GDI+ settles on one face per character; Direct2D shapes the
run in stretches, one per face the chain names, so a character the document's own font lacks is
drawn by a face that has it rather than becoming a box.

An embedded face is identified by the file a run names, never by its family name: a document may
ship several subsets of one face, each holding a different slice of the alphabet, and a subset that
cannot be used is replaced by a system face rather than by a same-named sibling that would draw
blanks where it has no outline. A document that hands its glyphs over (`CGTransform`, 11.4) is
drawn with exactly those indices, addressed at the file it names and needing no character map at
all: a subset that lost its `cmap` still draws its own outlines, its own weight and its own
advances, so a Medium face stays Medium and a narrow `@` does not grow into the character after it.
Either way the advances and offsets the document itself wrote are still honoured, so a document that
positions its own characters keeps its layout in either backend. A family that is not installed and
whose name declares a style gets the system face of that style first -- SimSun for a Song, KaiTi for
a Kai, FangSong for a FangSong, Microsoft YaHei for a Hei -- because the generic chain answers every
one of those names with the same sans face and would set a 宋体 title in a 黑体 one.

### What the DLL exports

Every function in the two C headers has the `__stdcall` calling convention, spelled `OFD_API` and
defined once in `include/ofdview/ofd_status.h`: nothing on x64, where there is one convention, and
`__stdcall` on x86, where caller and library have to agree. A host that declares the functions
itself, or builds an import library from these headers, gets the convention from the header. The
event callback `ofd_event_cb` is a caller's own function and keeps the default convention.

What the DLL exports, on the other hand, is undecorated on both architectures: `src/api/ofdview.def`
lists the C API by the names the headers declare, so `GetProcAddress(L"ofdview.dll",
L"ofd_view_open")` answers on a 32-bit build too, where the linker finds the `_ofd_view_open@8`
symbol behind the plain entry itself. The import library still carries the decorated name a caller
built against the headers links against, so a host needs no `dllimport` and no hand-made
declaration. Nothing else is exported: no C++ symbol of the parser, the layout pass or the backends
leaves the DLL.

### The C++ wrapper

`include/ofdview/ofdview.hpp` is the same control as a C++ value: `ofd::View` is move-only, destroys
the window with its lifetime, throws `ofd::Error` (a `std::runtime_error` carrying the `ofd_status`)
and writes a page to a PNG file:

```cpp
ofd::View view(hwnd);                           // creates the control
view.open(L"C:\\docs\\sample.ofd");
view.fit(OFD_FIT_WIDTH);
view.render_to_png(L"C:\\docs\\page-1.png");    // the page on show, as WIC encodes it
```

The exported bitmap is the page at the control's DPI as well as its zoom, and it says which:
`width / dpi * 25.4` is the page width in millimetres. `render_to_png` writes that density into the
PNG's `pHYs` chunk, so a page exported on a 150% display prints at A4 and not at 150% of it. A host
that prints the C bitmap itself should hand `dpi` to the print API the same way.

### The API at a glance

| Function | What it does |
| --- | --- |
| `ofd_view_create` | creates the control as a child of the caller's window; the options struct is optional and versioned by its `struct_size` |
| `ofd_view_destroy` | destroys the control and its window; the handle survives a window the host destroyed first, and must still be freed here |
| `ofd_view_hwnd` | the control's window, for sizing, placing and showing |
| `ofd_view_backend` | the backend the control paints with, fixed since it was created |
| `ofd_view_open` / `ofd_view_close` | opens an OFD package from a UTF-16 path, or closes the open one |
| `ofd_view_page_count` / `ofd_view_current_page` / `ofd_view_go_to_page` | the pages, counted from 0 |
| `ofd_view_outline_count` / `ofd_view_outline_first` / `ofd_view_outline_at` | the document's outline as the same linked nodes the document API hands out -- title, page, destination, parent, child and next |
| `ofd_view_set_zoom` / `ofd_view_zoom` | the zoom, 1.0 meaning 100%, clamped to 0.1 through 8.0 |
| `ofd_view_fit` | fits the width, fits the page, or returns to actual size |
| `ofd_view_last_error` | the text of the most recent failure, in UTF-8 |
| `ofd_view_set_event_callback` | the backend selected, document opened, page changed, zoom changed, error - synchronous, on the thread that raised it |
| `ofd_view_render_to_bitmap` / `ofd_view_free_bitmap` | renders one page offscreen into a premultiplied 32bpp BGRA buffer over white, reporting the DPI it was rasterised at; the buffer is freed with `CoTaskMemFree` underneath |
| `ofd::View` / `ofd::Error` | the RAII wrapper and its exception, in `ofdview.hpp`; `render_to_png` is the WIC PNG encoder over the export |

The header documents each call's contract in full, including which failure classes each `ofd_status`
covers and what the exported pixels are.

## The document API (headless)

`include/ofdview/ofd_doc.h` is the same pages with no window anywhere. Its shape is pdfium's
document API -- initialise, load, ask the pages, render into your own buffer, close -- because that
is the sequence a host and its bindings already know, and because none of it needs a window, a
message pump or the thread that has one.

```c
ofd_init_options options = {0};
options.struct_size = sizeof options;
options.backend = OFD_BACKEND_AUTO;              // the default; a zeroed struct asks for it too
ofd_init(&options);                              // once per thread that will open a document

ofd_doc* document = NULL;
ofd_doc_open(L"C:\\docs\\sample.ofd", &document);

double width_pt = 0.0;
double height_pt = 0.0;
ofd_doc_page_size(document, 0, &width_pt, &height_pt);   // points: 1/72 inch, like pdfium

ofd_page* page = NULL;
ofd_page_open(document, 0, &page);

ofd_surface flat = {0};
ofd_surface_alloc(&flat, (int)(width_pt * 2.0), (int)(height_pt * 2.0));
ofd_page_render(page, &flat, 0, 0, (int)flat.width, (int)flat.height, 0);

ofd_page_close(page);                            // a page before its document
ofd_doc_close(document);
ofd_surface_free(&flat);
ofd_shutdown();
```

Every call answers an `ofd_status`, `OFD_OK` and 0 on success and a positive failure otherwise, and
nothing throws. The reason behind the most recent failure is `ofd_last_error_message()`, in UTF-8,
and its status is `ofd_last_error()`; both are per thread, and a successful call clears them. A
document that could not be read at all is `OFD_E_OPEN_FAILED` and bytes that were read and are not a
package are `OFD_E_PARSE_FAILED`, the way the control's `ofd_view_open` reports the two.

`ofd_page_render` draws the page into a box of your surface -- `left`, `top`, `width`, `height`, in
pixels -- and scales it uniformly to fit that box, so the tighter of the two axes decides and a box
of the wrong shape leaves paper on one side rather than stretching the page. `rotate` turns it
clockwise by 0, 90, 180 or 270 degrees, and the box then holds the page the way it is drawn. Pixels
are 32bpp premultiplied BGRA with the caller's stride, the same layout `ofd_bitmap` uses: the page's
paper comes back opaque white with its ink on top, and everything the paper does not cover -- the
surface's padding included -- is left exactly as it was, so pages can be tiled into one bitmap.

The document's outline -- the `ofd:Outlines` tree `Document.xml` carries -- is read once when the
document opens and handed out as the document's own nodes: every `ofd_outline_info` links to the
rest of the tree by `child`, `next` and `parent`, so a sidebar is one walk and no bookkeeping.

```c
for (const ofd_outline_info* n = ofd_doc_outline_first(doc); n != NULL; n = n->next) {
  puts(n->title);                             /* UTF-8, valid until the document is closed */
  if (n->page_index >= 0) { show_page(n->page_index); }
  for (const ofd_outline_info* c = n->child; c != NULL; c = c->next) { /* ... */ }
}
```

The nodes point into the document, so they live until it is closed and nothing has to be freed --
`ofd_doc_outline_count` and `ofd_doc_outline_at` are the same nodes numbered in document order
(pre-order: an entry, then everything under it) for a host whose bindings would rather walk an
array. `page_index` is the page an entry jumps to, or -1 when it names none -- a heading, a URI, or a
page or bookmark this document does not have -- and each node also says what activating the entry
does: the jump's `Dest@Type` (one of `OFD_DEST_XYZ`, `OFD_DEST_FIT`, `OFD_DEST_FITH`, `OFD_DEST_FITV`,
`OFD_DEST_FITR`), the box that type gives meaning to (`left`, `top`, `right`, `bottom`, in points, 0
where the document wrote none, which is what 表54 defaults them to), the `zoom` (1.0 is 100%, and 0
means "keep the zoom the reader has"), and the `uri` an entry opens instead of jumping.

The control answers the same nodes for the document it is showing -- `ofd_view_outline_count`,
`ofd_view_outline_first` and `ofd_view_outline_at`, with the same lifetime, the same document order
and the same -1 for an entry that jumps nowhere -- because an outline is the document's and not the
window's. A host that draws its own pages and one that shows a control therefore write one sidebar:
the demo's is that one walk over `ofd_view_outline_first`.

The page drawn is the page the control shows: the same parser and layout pass, the same template and
seal handling, and on the same backend the same pixels -- the suite asserts a byte-for-byte match
against `ofd_view_render_to_bitmap`. The two backends still differ from each other, exactly as they
do for the control. The control's [Known limitations](#known-limitations) are this API's too: text is
drawn and cannot be extracted, nothing is edited or saved, and a seal is drawn and not verified.

The rasteriser is the thread's, settled by its first `ofd_init` and answerable per document with
`ofd_doc_backend`; `OFD_BACKEND_AUTO` reads `OFDVIEW_BACKEND` the way the control does. It belongs
to the document handle, which makes it when the document opens and draws every page through it: the
document model itself lays pages out without one, so a package still parses and lays out on a
machine whose rasterisers cannot be made. A document and its pages belong to the thread that opened
them, several documents may be open at once, and nothing is shared between threads but the package
format.

| Function group | What it does |
| --- | --- |
| `ofd_init` / `ofd_shutdown` / `ofd_init_backend` | initialises the calling thread and settles its backend, which `ofd_init_backend` answers; the reference is counted per thread |
| `ofd_doc_open` / `ofd_doc_open_memory` / `ofd_doc_close` | opens a package from a UTF-16 path or from bytes, and closes it |
| `ofd_doc_page_count` / `ofd_doc_page_size` / `ofd_doc_backend` | the pages, a page's size in points, and the rasteriser drawing them |
| `ofd_doc_outline_first` / `ofd_doc_outline_count` / `ofd_doc_outline_at` | the document's outline as linked nodes -- title, page, destination, parent, child and next -- or numbered in document order |
| `ofd_page_open` / `ofd_page_close` / `ofd_page_size` | one page, holding its own layout for every render through the handle |
| `ofd_page_report` | what the page has that was not read as the standard writes it, in the control's wording |
| `ofd_page_render` | draws the page into a caller's surface, into a box, turned and clipped |
| `ofd_surface_init` / `ofd_surface_alloc` / `ofd_surface_free` | the caller's own buffer, or one the library allocates |
| `ofd_last_error` / `ofd_last_error_message` | the calling thread's most recent failure, status and text |

## The demo

`build-x86/Debug/ofdview_demo.exe` is a plain Win32 host: a toolbar with Open, Prev, Next, a zoom
combo (50/75/100/150/200%, fit width, fit page), a page list to jump straight to any page, and an
indicator that says how many pages the document has and which backend is painting them, with the
control filling the rest of the window. When the document declares an outline, a tree pane on the
left shows it, collapsed where the document says so; activating an entry jumps to its page, and a
document with no outline hides the pane. It opens a package from the file dialog, from a path on its
command line, or from a file dropped on the window, and it is per-monitor DPI aware.

`--backend auto|direct2d|gdiplus` picks the rasteriser for the run (`auto`, the default, lets the
control choose). The choice is made once, when the control is created -- there is no switching one
for another afterwards -- so comparing the two is two runs:

```bash
./build-x86/Debug/ofdview_demo.exe --backend direct2d sample.ofd
./build-x86/Debug/ofdview_demo.exe --backend gdiplus  sample.ofd
```

It also runs headless, which is what the smoke test drives:

```bash
./build-x86/Debug/ofdview_demo.exe --backend gdiplus --export-png sample.ofd page-1.png
```

That opens the package, renders its first page to a PNG and exits with 0 (1 when the page cannot be
opened or written, 2 for a command line it cannot read), without showing a window or a message box.
It reports the backend it ended up with on stderr -- `ofdview_demo: backend gdiplus` -- so a wrapped
or refused request is visible rather than silent. Adding `--report-modules` lists which system DLLs
the run really mapped, when the backend was built and again after the page was drawn
(`ofdview_demo: rendered, d2d1.dll not loaded`), which is what the module guard in the suite reads.

## What the viewer reads

The standard leaves a lot of room, and this viewer makes a decision for each of the places below.
The decisions that *lose* something are in [Known limitations](#known-limitations); everything here
is read and drawn.

### Text, fonts and writing direction

- A `TextCode` is read the way 表 45 and 表 46 write it: an `X` or a `Y` it leaves out is the one the
  code before it carried, `\` plus four hexadecimal digits is the character they name (and a space is
  written that way too), and a `DeltaX` of 0 is a glyph on top of the one before it. The layout gives
  every character an advance of its own -- the written ones as written, the rest 0 -- so the run is
  the document's own placement and nothing is measured from the face.
- `Weight` (100..900) is handed to DirectWrite as written, so a family with a Light or Black face
  answers with it; GDI+ has only regular and bold and takes the 600 threshold. `Italic` is asked for,
  and a family with no italic face is slanted -- DirectWrite as its simulated oblique, GDI+ with its
  own synthesis. A font resource's `Serif` and `FixedWidth` are what a stand-in is matched against
  when the family is not installed: a fixed-width amount column falls back to a monospaced face and a
  serifed title to a serif one.
- Vertical writing is what the document says and no more. `ReadDirection` is 表 47's clockwise
  angle: 0 reads left to right, 90 one character a row down the page, 180 right to left (the pen
  steps an em to the left when the document wrote no `DeltaX`) and 270 one a row upwards; `1` is
  read as the 90 the generators that write it mean. `CharDirection` turns each character on its row
  (0/90/180/270, clockwise) about its own drawn point, including when the document left the advances
  to the face. OFD's column labels -- a `TextCode` with `DeltaY` and no `DeltaX` -- are the same
  machinery, as are the run-length `g <count> <value>` forms of `DeltaX` and `DeltaY` that real
  invoices use.
- Text is painted by its two CT_Text switches: `Fill="false" Stroke="true"` is a hollow title, its
  letters drawn as the outline `LineWidth` wide in the `StrokeColor` the object or its draw parameter
  names -- the same pens a path strokes with, dash pattern, caps, joins and miter limit included
  (表 34), and the same glyphs the fill would have drawn, so the outline sits exactly where the solid
  letters would. A `StrokeColor` the object leaves out is 表 45's transparent default, so an object
  that says `Stroke="true"` and names no pen colour anywhere paints nothing. The outline is asked of
  the face the run was shaped with, so the two never disagree glyph for glyph.
- `CGTransform` is read as 11.4 defines it: each entry counts from the first character of the
  `TextCode` the schema groups it before (表 48), `CodeCount` and `GlyphCount` default to 1, and a
  range may name fewer glyphs than characters (a ligature) or more (a decomposed character) -- the
  glyphs carry the advance of the characters they draw. The entries have to cover a code's characters
  exactly once to be used; a code covered only in part is mapped through the character map instead,
  and so is a run whose face is not the file it names.

### Paths, strokes and paints

- A path's two switches are 表 35's, defaults included. `Fill` defaults to false, so a path is filled
  only when it says `Fill="true"` -- every shape the standard's own samples fill says so -- and its
  fill colour defaults to transparent. `Stroke` defaults to true and its colour to black, which is
  the ink a path with no colour of its own is drawn in: the circled symbol before a capital amount an
  e-invoice carries is one such path, and dropping it leaves a gap in the line. An object that names
  a paint of its own is drawn in that paint instead of an unnamed pen, so a `FillColor` without
  `Fill="true"` is a colour the file wrote and did not ask to show. A `PathObject` that names no
  colour is stroked in the default black ink, which is what readers show and what a real invoice's
  circled amount symbol relies on; `Stroke="false"` still suppresses it.
- The stroke and fill of a graphic unit follow the standard: `Cap` keeps `Square` distinct from
  `Butt`, `Join` keeps `Bevel` distinct from `Miter`, and `LineWidth`, `MiterLimit`, `DashPattern`
  and `DashOffset` come from the unit, then from the draw parameter it names -- and that parameter's
  `Relative` chain -- and only then from the OFD default (表 34, 8.2).
- A graphic unit's `Alpha` (0-255) multiplies into its own paints: text, path fills and strokes,
  gradients and pictures alike, so a watermark is as translucent as it says.
- An object's `Clips` are applied: each `ofd:Clip` cuts the object down to its path, several of them
  nest, and a clip path is drawn at its own coordinates, in the object's frame -- the `Area`'s `CTM`
  and then the object's `Boundary` origin place it -- which is what makes a square clipped to a
  circle the circle on a timeline. Both spellings of the area's geometry are read, the standard's
  `PathObject` and the older bare `Path`, and 8.4's rule that a clip is the union of its areas is
  honoured: every `Area` of a `Clip` adds its contours to one region, and an `Area` written as a
  `Text` contributes the outline of its glyphs. Several `Clip` elements still nest, which is 8.4's
  intersection.
- A `Boundary` places a unit and states how large it is; it does not cut the ink off at its edge,
  although 表 34's wording -- "the unit is clipped where it draws outside the rectangle" -- reads that
  way. Documents write the two cases that make a literal reading wrong. A stroke along a path's own
  bounding rectangle has half its width outside it by construction, which is how a pen is written
  rather than a mistake; trimming it halves every stroked box. And a sample's four groups are one
  figure turned 120 degrees about its own centre, whose corner markers straddle the box: they coincide
  only if the ink that overhangs survives, and a clip turns a round marker into a different dome on
  every turn. So the box is honoured for what it does say clearly: a box with no width or no height
  has nowhere to show anything, and the unit inside one paints nothing even though its coordinates
  are sound -- a trap a sample sets on purpose, and one that a reader placing text by its `TextCode`s
  alone walks into. The attribute is optional, and a unit the file left it off draws to its own edge,
  which is how a synthetic page of one rectangle behaves. The page's own box and a page block's
  boundary still clip: those are the page's edges, not a unit's description of itself.

### Gradients and colour

- Gradient paints are drawn: `AxialShd` and `RadialShd`, on text and on paths, with the ramp's stops
  in the object's own frame (page millimetres from its `Boundary` origin) and `Extend` mapped to each
  rasteriser's own modes. A stop with no `Position` is distributed the way 8.3.4.2 says -- the first
  0, the last 1.0, the ones between spread evenly -- and an absent `Extend` pads, which is what the
  reference reader shows.
- A radial ramp is read as its two circles: the start circle the first stop fills and the end circle
  the last, with the cone through them parameterising the space between -- the model a PDF or SVG
  reader uses, and what an eccentric pair (two circles with different centres) means. A concentric
  ramp is what both rasterisers' own radial brushes draw, with the inner radius as a shift of the
  stops in Direct2D and a focus scale in GDI+. An eccentric one, or a degenerate pair whose start
  circle is not inside the end one, is computed by `src/render/gradient_raster.cpp` into a bitmap the
  shape is filled with: neither native brush draws that cone -- Direct2D pads the last stop on the
  near side where PDF pads the first, and GDI+'s path gradient runs along the spokes from an offset
  centre -- and the two backends then show the same picture. Past the end circle the last stop
  carries on, which is "pad".
- A colour is decoded the way 表 26/27 describe: the `ColorSpace` a colour names supplies
  `BitsPerComponent`, so a channel is an integer in `[0, 2^BPC-1]`, and `Index` selects an entry from
  that space's `Palette`; `Alpha` is the colour's opacity. Which model the channels are -- gray, RGB
  or CMYK -- is decided by how many components the colour writes, not by the space's declared `Type`:
  that string is modelled, but it does not overrule the component count. A colour that names no
  colour space keeps the same rule and falls back to what its components imply -- one is gray, three
  RGB, four CMYK, a value above 1 is on the 8-bit scale, and a component may be written as hex
  (`#ee #20 #25`, `#0`). The document's `DefaultCS` is not threaded into that fallback, and no ICC
  `Profile` is applied.

### Images

- An image is placed by the pair its `CTM` and `Boundary` make, and the two real readings of that
  pair are told apart by the matrix's determinant -- the area it multiplies. A CTM that scales
  (`20 0 0 20 0 0`, what an e-invoice writes for its 20 mm QR code) sizes the unit square the picture
  is drawn into: the scale *is* the picture's size. A CTM that changes no area (`-1 0 0 1 58 0`, what
  a sample writes to mirror a 58 mm picture) cannot be a size -- there is nothing to size with -- so
  it turns the object's own box, translation and all. Documents from generators write the first;
  documents written to test a reader write the second, and reading one as the other leaves either a
  1 mm speck in the corner or a picture 20 times too big.
- An image's `ImageMask` is read: the 二值图 it names is decoded through the same cache and cuts the
  picture out, a light mask pixel showing the picture's and a dark one hiding it (表 43) -- so a
  picture with its right half masked away shows its left half and the page beyond it. A mask of
  another size than its picture is sampled nearest-neighbour, so a cut falls on the mask's own edge
  rather than fading across the pixels around it, and a mask that cannot be read leaves the picture
  whole rather than blank.

### Groups, layers and page order

- A `CompositeObject` is read in both forms the documents use: its content is either the objects
  nested inside it -- what generators emit -- or the `CompositeGraphicUnit` its `ResourceID` names
  (第 13 章, 表 49/50), which is the standard's own shape. Its `Boundary`, `CTM` and `Clips` bracket
  the objects, whose coordinates are the group's own, and a group may hold groups. A group's `Alpha`
  applies once to the flattened group rather than once per child, so two overlapping children darken
  once where they meet and a translucent mask over a picture keeps the picture beneath it;
  `Alpha="0"` paints nothing at all. Direct2D draws the group as a layer pushed with that opacity,
  while GDI+ draws it into a layer bitmap the size of the visible clip, reuses that bitmap across
  groups, and blends it over the page once.
- Layers and templates paint in the order GB/T 33190-2016 gives them (图16): a Background template,
  then the Background layers, a Body template, the Body layers, a Foreground template and finally the
  Foreground layers. `Layer/@Type` decides the slot (`Custom` paints with `Body`), and a
  `Template`'s `ZOrder` decides its own; a page may carry any number of each.
- Every `PublicRes` and `DocumentRes` document the document declares is read, in the order it was
  written; an entry in a later one replaces an earlier one with the same ID.
- Both OFD namespace revisions are accepted -- `http://www.ofdspec.org/2016` (GB/T 33190-2016) and
  `http://www.ofdspec.org` (OFD 1.0, what Foxit and older generators write) -- but a document that
  declares no namespace at all is rejected rather than guessed at.

### Diagnostics

A page the parser had to fall back on -- a value it could not read, or a required attribute the
document left out -- is reported once per page through `OFD_EVENT_ERROR`, naming the first element
that is a problem. A compatibility spelling (a comma in an array, `DrawParamID`, `Data`, an attribute
colour, `ZOrder="Body"`) is not a problem and is not reported that way: it carries a `Legacy`
diagnostic instead, which the page report does not count or name.

## Known limitations

These are deliberate for this version, not gaps to be discovered later.

**What is not implemented**

- No text selection, copy, search, annotations other than seals, form fields, signature
  verification, multimedia or 3D. A signature's seal is drawn where its `StampAnnot` places it and
  cut to the `Clip` slice that stamp declares, which is how a 骑缝章 shows one narrow strip of the
  same impression on every page of a stack; the impression is read however the document carries it: a
  small OFD package embedded in the signed value, or a picture the DER wraps instead -- PNG, JPEG or
  the BMP a `SES_Seal` names (what iOFD and e-invoice signing software write). A picture that carries
  no alpha channel of its own has its near-white pixels keyed out, because a stamp's paper is not
  part of the stamp and must not lay a white box over the page. The signature itself is never
  verified, so a seal on screen says nothing about the document.
- No text extraction, search or selection anywhere -- the display list draws glyphs and keeps no
  characters to hand back -- so the document API has no text API either, and none is planned here: a
  host that needs the characters reads the page's `Content.xml` itself.
- No editing and no saving of documents, and no print dialog: printing is the host's, from the bitmap
  `ofd_view_render_to_bitmap` exports and the DPI it reports.
- No complex OpenType features beyond what the document names itself (`CGTransform`), and no colour
  fonts; an embedded font subset that cannot be used falls back to a system font and is reported as
  an `OFD_EVENT_ERROR`. A bare CFF subset (a CFF table with no sfnt wrapper at all) is not loadable
  by either backend and is always substituted.
- `GouraudShd`, `LaGourandShd` and a `Pattern` are not drawn: they fall back to the plain colour the
  element carries, and an element with no such colour paints nothing.
- An image's `Border` is modelled with its width, corner radii, dash pattern and colour, and not
  drawn; its `Substitution` is modelled and never chosen.
- Annotations, attachments, custom tags, extensions, bookmarks, actions, patterns, Gouraud shading
  and the version list are modelled from the schema but not drawn by this viewer. The outline is read
  and handed to the host, and the demo draws it in a sidebar; which entries a reader left open is not
  written back, and `VPreferences/PageMode=UseOutlines` is not applied.
- A page laid out the way a typesetter would set it -- punctuation moved into the top-right of its
  cell, ruby, mixed columns -- is not.
- The control has no UI of its own beyond the pages: no toolbar, menu or scrollbars; the wheel, the
  page keys and the host's own controls are the navigation.

**Constraints**

- Windows only, and the control is single-threaded: every call belongs to the thread that owns its
  window.
- The backend is fixed when the control is created: there is no switching one for another
  afterwards, and the two do not paint identical pixels (see
  [What the two backends do differently](#what-the-two-backends-do-differently)).
- GDI+ assembles text one glyph at a time, which is exact and more calls than DirectWrite. Measured
  before the canvas-layer rewrite, on the machine this was developed on (Release, twenty runs of
  `ofdview_demo.exe --backend <kind> --export-png fapiao.ofd <out.png>`): a GDI+ export took a median
  of 107 ms per run and a Direct2D one 159 ms. Both numbers include process start, backend creation
  and PNG encoding, so they say more about start-up than about the page. Direct2D's export is the
  slower one because it is software rendering by construction: a page is rasterised into a WIC
  bitmap, which is also what makes it readable without a staging copy. Drawing to the window is still
  hardware-accelerated wherever Direct2D finds a device for the window target.

## The code

### Repository layout

```
include/ofdview/    the public C API (ofdview.h, ofd_doc.h, ofd_outline.h) and the C++ wrapper
src/ofd/schema/     the standard's object model: one header per schema document, and its parsers
src/ofd/            platform-independent OFD model, ZIP/DEFLATE, XML, discovery, layout, and the
                    display list plus the translator that paints it (paint_page.cpp)
src/doc/            the document model (package, resources, seals, laid-out pages, outline) and
                    the document API's implementation -- no rasteriser of its own
src/render/         the rasteriser seam (canvas.hpp, fonts.hpp, images.hpp, device.hpp) and the
                    two sinks: d2d/ and gdiplus/
src/view/           the control: its window, input, scrolling and painting, over a document model
src/api/            the C API implementation: the exception-free boundary
demo/               the Win32 demo host
tests/              test harness, test cases and the synthetic OFD fixtures
third_party/        vendored dependencies (submodules)
```

The render layer is one seam and two implementations: a page is walked once by
`src/ofd/paint_page.cpp`, which resolves every piece of OFD vocabulary (a unit's CTM, `HScale`, a
turned glyph, a clip written as text, a binary mask, a ramp that sweeps the page) and issues
`Canvas` calls; a backend implements `Canvas`, `FontLibrary` and `Images` and never reads a display
list. `CMakeLists.txt` enforces that at configure time, and the rule is written at the top of
`src/render/canvas.hpp`.

### A third rasteriser

Another rasteriser is a sink and nothing more, which is what the render layer was rewritten to cost:
it implements the three interfaces in `src/render/` -- `Canvas`, `FontLibrary` and `Images` -- and,
when it has a window of its own to present to, a `Backend` and a device. Every piece of OFD
vocabulary is resolved for it by `src/ofd/paint_page.cpp`, which is the only place a display list is
read. Nothing beyond those interfaces exists here, and PDF output, printing, Skia and Cairo are
reserved, not built: each would be a sink, and each is a separate piece of work rather than a hook to
be turned on.

### Tests

Test cases are plain functions registered by name:

```cpp
#include "test_framework.hpp"

TEST(my_case) {
  CHECK(condition);
  REQUIRE(must_hold_or_skip_the_rest);
  CHECK_EQ(actual, expected);
}
```

A case that asserts on Direct2D's own render target or font library -- things the `Backend`
interface deliberately does not expose -- is declared with `TEST_REQUIRES_BACKEND(Direct2D, name)`
instead: it runs in the Direct2D entry and is skipped, and counted, in the GDI+ one. Everything else
runs under both, so a new case should reach the control through the `Backend` interface unless it is
genuinely about what lies behind it.

## Conventions

- C++20, MSVC `/std:c++20 /permissive- /W4 /WX`.
- Internal text encoding is UTF-8; Win32 boundaries are UTF-16.
- Nothing under `src/ofd` may include Windows headers, and nothing under `src/render` may name the
  display list outside the surface files `CMakeLists.txt` lists.
- Schema types live in `namespace ofd::schema`, keep the XSD names (`CT_Text`, `Page`, `TextObject`),
  and never include a render header. They say what the document wrote; `layout*.cpp`,
  `resources.cpp`, `package.cpp` and `signature.cpp` say what the viewer draws.
- Sources are ASCII.
