# ofdview

[English](README.md) | [中文](README.zh-CN.md)

An embeddable OFD document viewer for Windows (C++20). One `ofdview.dll` carries a
platform-independent parsing and layout library, a render backend of your choice (Direct2D with
DirectWrite, or GDI+), and two C APIs over it: a Win32 child-window control with a header-only C++
wrapper (`ofdview.h`, `ofdview.hpp`), and a windowless document API shaped like pdfium's
(`ofd_doc.h`). A host creates the control as a child of its own window, hands it an OFD package, and
gets a scrolling, zoomable, DPI-aware page view; exporting a page to a bitmap or a PNG is one more
call. A host with no window -- a converter, a service, a test rig -- draws pages into a buffer it
owns.

**What you get:** one DLL with no runtime to install (`/MT`, and it loads on Windows XP through
YY-Thunks); a page view with scrolling, zoom (10-800%), fit-width/fit-page, paging, an outline and
per-monitor DPI awareness; offscreen BGRA and PNG export that records its own density; one parser and
one layout pass behind both APIs; and a render layer a third rasteriser can be added to without
touching the document model.

**What it is not:** not an editor, a signer or a printer driver; not a text extractor; and not a pair
of backends that agree on every pixel. See [Known limitations](#known-limitations).

## Requirements

- Windows XP or newer, x86 (Win32). The binaries are linked for XP -- subsystem 5.01 -- and the
  entry points XP does not have are thunked by YY-Thunks. The GDI+ backend decodes images without
  WIC. PNG export uses WIC when available and the GDI+ encoder otherwise. The build checks the XP
  load contract in the PE headers and imports; these checks are not an XP runtime test.
- No runtime to install: the C runtime is linked in (`/MT`).
- Visual Studio 2026 (MSVC toolset v145) with the Windows SDK, and CMake 3.28 or newer.

## Dependencies

Vendored as git submodules, pinned to a release tag, and compiled as our own static targets so their
CMake options, install rules and CRT choice never leak into this build:

| Path | Version | CMake target |
| --- | --- | --- |
| `third_party/zlib` | 1.3.1 | `ofd_zlib` (STATIC) |
| `third_party/pugixml` | 1.14 | `ofd_pugixml` (STATIC) |

A fresh checkout needs `git submodule update --init --recursive` once; neither needs a package
manager or the network.

The one non-vendored dependency is [YY-Thunks](https://github.com/Chuyu-Team/YY-Thunks) 1.2.3, which
answers for the entry points a Windows 10 SDK build imports that XP never had. It comes from NuGet,
declared in `Directory.Build.props` beside `CMakeLists.txt` (which also sets
`WindowsTargetPlatformMinVersion` 5.1.2600), so it reaches every project CMake generates. It is the
only thing this project takes from the network, and only while a build directory is new.

## Build and test

```bash
cmake --preset vs2026-x86
cmake --build build-x86 --config Debug --parallel
ctest --test-dir build-x86 -C Debug --output-on-failure
```

The preset configures a multi-config Visual Studio build for 32-bit Windows in `./build-x86`, and the
artifacts land in `build-x86/Debug`: `ofdview.dll`, the import library `ofdview.lib`, `ofdview_tests.exe`,
`ofdview_demo.exe`, and `ofdview_static.lib` (the same code as a static library, which the test suite
links because it reaches the parser, the layout pass and both backends directly). Nothing is
installed: the DLL, its import library, the headers and one PDB per binary are the whole deliverable.

Three things about this build are worth knowing before the first one:

- **A new build directory needs one NuGet restore**, and it has to lie inside the source tree --
  MSBuild finds `Directory.Build.props` by walking up. The trailing `-- -r` is MSBuild's restore
  passed through CMake:
  `cmake --build build-x86 --config Debug --target ofdview ofdview_demo ofdview_tests -- -r`. Skip it
  and the build still succeeds, but the DLL names today's entry points instead of the thunks' -- a
  DLL XP cannot load, which `tests/test_pe_compatibility.cpp` turns into a failing test.
- **The CRT is chosen once for every target**, vendored ones included. The default is the static
  runtime (`/MT`): the DLL carries its own and names no redistributable DLL, which is sound here
  because no CRT-owned memory crosses the public boundary. `-DOFDVIEW_STATIC_RUNTIME=OFF` links
  `/MD` instead and leaves the redistributable to the host.
- **`ctest` runs the suite twice**, once per backend: `ofdview_tests_direct2d` and
  `ofdview_tests_gdiplus` are one executable with `OFDVIEW_BACKEND` naming the backend, and both have
  to pass. Cases that assert on Direct2D's own objects are marked as needing it and are skipped --
  and counted -- in the GDI+ run.

Run the executable directly to see cases, `--filter <substring>` to select them by name, and
`--skip-backend <direct2d|gdiplus>` to run one entry's set:

```bash
./build-x86/Debug/ofdview_tests.exe --filter export_
```

The run ends with `N tests, M failures`, followed by how many cases a `--skip-backend` run skipped,
and the exit code is non-zero if any check failed (2 for a command line it cannot read).

## Using the control

Link the `ofdview` target and include `ofdview/ofdview.h`; the host ships `ofdview.dll` beside its
executable. The whole integration is three calls -- create, open, destroy:

```cmake
add_subdirectory(ofdview)
target_link_libraries(my_app PRIVATE ofdview)
```

```cpp
ofd_view* view = nullptr;
ofd_view_create(hwnd, nullptr, &view);          // a child of your window
ofd_view_open(view, L"C:\\docs\\sample.ofd");   // the status says what failed
MoveWindow(ofd_view_hwnd(view), 0, 0, width, height, TRUE);
...
ofd_view_destroy(view);                         // before your frame window is destroyed
```

The control paints itself and reads only its own messages (`WM_PAINT`, `WM_SIZE`,
`WM_MOUSEWHEEL`, `WM_KEYDOWN`, `WM_DPICHANGED_AFTERPARENT`): the host sizes and places it like any
other child and forwards the wheel if it wants that to reach the pages. It never pumps messages,
never creates a thread and never destroys itself. Every call belongs to the thread that owns its
window, and nothing throws: a failure comes back as an `ofd_status` (`OFD_OK` is 0, every failure is
positive), with the text in `ofd_view_last_error()`, in UTF-8.

### Options, and which backend paints

```c
ofd_view_options options = {0};
options.struct_size = sizeof options;
options.backend = OFD_BACKEND_AUTO;            // the default; a zeroed struct asks for it
ofd_view_create(hwnd, &options, &view);
ofd_backend selected = ofd_view_backend(view); // OFD_BACKEND_DIRECT2D or OFD_BACKEND_GDIPLUS
```

`OFD_BACKEND_AUTO` takes Direct2D where it can be made and GDI+ otherwise. A named backend gets
exactly that one -- `OFD_E_BACKEND_UNAVAILABLE` rather than a silent substitute -- except on a
machine with no Direct2D at all (its own DLLs are missing), where even a request that named it is
shown through GDI+ and `ofd_view_backend()` and the `OFD_EVENT_BACKEND_SELECTED` message say so.
`background_argb` is the paper colour (0 asks for the default opaque white, since an opaque surface
has no use for alpha 0), and `page_gap_dip` is the gap between pages (0 is pages touching, not the
default 12). The choice is settled when the control is created and never changes: the fonts, the
decoded images and the surface all belong to the backend that made them, and a backend that fails
for good is reported as an `OFD_EVENT_ERROR` -- the answer is to destroy the control and create one
that names the other backend.

`OFDVIEW_BACKEND` (`direct2d` or `gdiplus`) replaces the choice for AUTO only, for a test run or a
diagnosis in the field. Direct2D is reached through `LoadLibrary` the first time a run builds it, so
a GDI+ host never maps `d2d1.dll`; nothing here imports `d3d11.dll` or `dxgi.dll` either, because the
Direct2D side is written against 1.0 render targets. The two backends agree on geometry and layout,
not on pixels. GDI+ uses its own font fallback candidates. Direct2D uses DirectWrite's system fallback
(`IDWriteFontFallback` when available, a base DirectWrite text layout otherwise). Both honour the
advances and glyph indices the document wrote. See [`docs/ofd-semantics.md`](docs/ofd-semantics.md).

The Direct2D compatibility baseline is **Windows 7 SP1 without KB2670838**. Initialization and
embedded fonts require only the original `IDWriteFactory`. Tests on newer Windows can hide the
newer factory interfaces and check window rendering and PNG output, but they do not replace a
Windows 7 run. To check a release on Windows 7, open the document with `--backend direct2d` and
check the rendered window; then run the command below and require the report `backend direct2d`
and a valid PNG. Successful export alone can also mean GDI+ was used.

```cmd
ofdview_demo.exe --backend direct2d --report-modules --export-png fapiao.ofd win7.png
```

### The API at a glance

| Function | What it does |
| --- | --- |
| `ofd_view_create` / `ofd_view_destroy` | creates the control as a child of the caller's window (options optional, versioned by `struct_size`), and destroys it |
| `ofd_view_hwnd` / `ofd_view_backend` | the control's window, and the backend it paints with, fixed since creation |
| `ofd_view_open` / `ofd_view_close` | opens an OFD package from a UTF-16 path, or closes the open one |
| `ofd_view_page_count` / `ofd_view_current_page` / `ofd_view_go_to_page` | the pages, counted from 0 |
| `ofd_view_outline_count` / `ofd_view_outline_first` / `ofd_view_outline_at` | the document's outline as linked nodes -- title, page, destination, parent, child, next |
| `ofd_view_set_zoom` / `ofd_view_zoom` / `ofd_view_fit` | the zoom (1.0 is 100%, clamped to 0.1-8.0), and fit-width / fit-page / actual size |
| `ofd_view_last_error` | the text of the most recent failure, in UTF-8 |
| `ofd_view_set_event_callback` | backend selected, document opened, page changed, zoom changed, error -- synchronous, on the thread that raised it |
| `ofd_view_render_to_bitmap` / `ofd_view_free_bitmap` | renders one page offscreen to premultiplied 32bpp BGRA over white, reporting the DPI; the buffer is freed with `CoTaskMemFree` underneath |
| `ofd::View` / `ofd::Error` | the RAII wrapper and its exception in `ofdview.hpp`; `render_to_png` encodes that export through WIC or GDI+ |

The header documents each call in full, including the failure classes of every `ofd_status` and what
the exported pixels are.

### The C++ wrapper

`include/ofdview/ofdview.hpp` is the same control as a move-only C++ value that destroys the window
with its lifetime and throws `ofd::Error` (a `std::runtime_error` carrying the `ofd_status`):

```cpp
ofd::View view(hwnd);
view.open(L"C:\\docs\\sample.ofd");
view.fit(OFD_FIT_WIDTH);
view.render_to_png(L"C:\\docs\\page-1.png");    // the page on show, at the control's DPI and zoom
```

The export carries its density in the PNG's `pHYs` chunk, so `width / dpi * 25.4` is the page width in
millimetres and a page exported on a 150% display prints at A4, not at 150% of it. A host that prints
the C bitmap itself should hand `dpi` to the print API the same way.

### What the DLL exports

Every function is `OFD_API`-declared in the headers -- `__stdcall` on x86, nothing on x64 -- but the
exports are undecorated on both: `src/api/ofdview.def` lists them by the names the headers declare, so
`GetProcAddress(GetModuleHandleW(L"ofdview.dll"), "ofd_view_open")` answers on a 32-bit build too --
a module handle and an ANSI name, which is what `GetProcAddress` takes. Nothing else leaves the DLL:
no C++ symbol of the parser, the layout pass or the backends.

## The document API (headless)

`include/ofdview/ofd_doc.h` is the same pages with no window anywhere, in pdfium's shape --
initialise, load, ask the pages, render into your own buffer, close:

```c
ofd_init_options options = {0};
options.struct_size = sizeof options;
options.backend = OFD_BACKEND_AUTO;
ofd_init(&options);                              // once per thread that will open a document

ofd_doc* document = NULL;
ofd_doc_open(L"C:\\docs\\sample.ofd", &document);

double width_pt = 0.0, height_pt = 0.0;
ofd_doc_page_size(document, 0, &width_pt, &height_pt);   // points: 1/72 inch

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

Every call answers an `ofd_status` and nothing throws; the calling thread's most recent failure is
`ofd_last_error()` with its text in `ofd_last_error_message()`, and a successful call clears both.
`ofd_page_render` scales the page uniformly into your box, turns it by 0/90/180/270, and writes 32bpp
premultiplied BGRA over opaque white paper, leaving everything the paper does not cover untouched so
pages can be tiled.

The page drawn is the page the control shows -- same parser, same layout, and on the same backend the
same pixels, which the suite asserts byte for byte. The outline (`ofd_doc_outline_first` and friends)
is the document's own linked nodes, valid until it is closed, and the control hands out the same nodes
for the document it shows.

| Function group | What it does |
| --- | --- |
| `ofd_init` / `ofd_shutdown` / `ofd_init_backend` | initialises the calling thread and settles its backend, which `ofd_init_backend` answers; the reference is counted per thread |
| `ofd_doc_open` / `ofd_doc_open_memory` / `ofd_doc_close` | opens a package from a UTF-16 path or from bytes, and closes it |
| `ofd_doc_page_count` / `ofd_doc_page_size` / `ofd_doc_backend` | the pages, a page's size in points, and the rasteriser drawing them |
| `ofd_doc_outline_first` / `ofd_doc_outline_count` / `ofd_doc_outline_at` | the document's outline as linked nodes, or numbered in document order |
| `ofd_page_open` / `ofd_page_close` / `ofd_page_size` | one page, retaining a shared immutable layout for every render through the handle |
| `ofd_page_report` | what the page has that was not read as the standard writes it |
| `ofd_page_render` | draws the page into a caller's surface, into a box, turned and clipped |
| `ofd_surface_init` / `ofd_surface_alloc` / `ofd_surface_free` | the caller's own buffer, or one the library allocates |
| `ofd_last_error` / `ofd_last_error_message` | the calling thread's most recent failure, status and text |

## The demo

`ofdview_demo.exe` is a plain Win32 host: a toolbar (Open, Prev, Next, a zoom combo with fit-width and
fit-page), a page list, and an indicator saying how many pages the document has and which backend is
painting them, with the control filling the rest of the window; a tree pane on the left shows the
outline when the document has one, and activating an entry jumps to its page. It opens a package from
the file dialog, from the command line or by drag and drop, and it is per-monitor DPI aware.

`--backend auto|direct2d|gdiplus` picks the rasteriser for the run (the choice is made once, so
comparing the two is two runs), and `--export-png <in.ofd> <out.png>` renders page one and exits
without a window or a message box, which is what the smoke test drives. `--report-modules` lists which
system DLLs the run really mapped, before and after the first page.

## Known limitations

Nothing here is a bug waiting to be found; each is a decision for this version.

- No text selection, copy, search, form fields, signature verification, multimedia or 3D, and no
  annotations other than seals. A seal is drawn where its `StampAnnot` places it, cut to the `Clip`
  slice that stamp declares -- which is how a 骑缝章 shows one narrow strip of the same impression on
  every page -- and a seal's picture without an alpha channel has its near-white pixels keyed out. The
  impression is read however the document carries it: a small OFD package embedded in the signed
  value, or a picture the DER wraps instead -- PNG, JPEG or the BMP a `SES_Seal` names (what iOFD and
  e-invoice signing software write). The signature itself is never verified, so a seal on screen says
  nothing about the document.
- No text API anywhere: the display list draws glyphs and keeps no characters. A host that needs the
  characters reads the page's `Content.xml` itself.
- No editing, no saving, no print dialog: printing is the host's, from `ofd_view_render_to_bitmap` and
  the DPI it reports.
- No complex OpenType beyond what the document names itself (`CGTransform`), and no colour fonts. A
  bare CFF subset (no sfnt wrapper) is not loadable by either backend and is always substituted.
- `GouraudShd`, `LaGourandShd` and `Pattern` are not drawn: they fall back to the plain colour the
  element carries. An image's `Border` and `Substitution` are modelled, not drawn or chosen.
  Annotations, attachments, extensions, bookmarks and actions are modelled from the schema but not
  drawn; which outline entries a reader left open is not written back.
- Vertical writing is what the document says and no more: `CharDirection` is honoured, while
  `ReadDirection` is read and kept as written but supplies no step of its own; a typographically set
  page (punctuation moved into its cell, ruby, mixed columns) is not.
- Windows only, and the control is single-threaded: every call belongs to the thread that owns its
  window. The backend is fixed at creation, and the two do not paint identical pixels -- GDI+ draws
  text one glyph at a time, which is exact and more calls than DirectWrite.
- No UI beyond the pages: no toolbar, menu or scrollbars; the wheel, the page keys and the host's own
  controls are the navigation.

## The code

```
include/ofdview/    the public C API (ofdview.h, ofd_doc.h, ofd_outline.h) and the C++ wrapper
src/ofd/schema/     the standard's object model: one header per schema document, and its parsers
src/ofd/            platform-independent model, ZIP/DEFLATE, XML, layout, and paint_page.cpp --
                    the translator that reads a display list and issues canvas calls
src/doc/            the document model (package, resources, seals, pages, outline) and the
                    document API's implementation -- no rasteriser of its own
src/render/         the rasteriser seam (canvas.hpp, fonts.hpp, images.hpp, device.hpp) and the
                    two sinks: d2d/ and gdiplus/
src/view/           the control: its window, input, scrolling and painting, over a document model
src/api/            the C API implementation: the exception-free boundary
demo/               the Win32 demo host
tests/              test harness, test cases and the synthetic OFD fixtures
third_party/        vendored dependencies (submodules)
```

A page is walked once, by `src/ofd/paint_page.cpp`, which resolves every piece of OFD vocabulary (a
unit's CTM, `HScale`, a turned glyph, a clip written as text, a binary mask, a ramp that sweeps the
page) and issues `Canvas` calls; a backend implements `Canvas`, `FontLibrary` and `Images` and never
reads a display list. `CMakeLists.txt` enforces that at configure time, and the rule is written at the
top of `src/render/canvas.hpp`. Another rasteriser is therefore a sink and nothing more -- PDF output,
printing, Skia and Cairo are reserved, not built.

Test cases are plain functions registered by name:

```cpp
#include "test_framework.hpp"

TEST(my_case) {
  CHECK(condition);
  REQUIRE(must_hold_or_skip_the_rest);
  CHECK_EQ(actual, expected);
}
```

A case that asserts on Direct2D's own render target or font library -- things the `Backend` interface
deliberately does not expose -- is declared `TEST_REQUIRES_BACKEND(Direct2D, name)` instead: it runs in
the Direct2D entry and is skipped, and counted, in the GDI+ one.

## Conventions

- C++20, MSVC `/std:c++20 /permissive- /W4 /WX`.
- Internal text encoding is UTF-8; Win32 boundaries are UTF-16.
- Nothing under `src/ofd` may include Windows headers, and nothing under `src/render` may name the
  display list outside the surface files `CMakeLists.txt` lists.
- Schema types live in `namespace ofd::schema`, keep the XSD names (`CT_Text`, `Page`, `TextObject`),
  and never include a render header: they say what the document wrote, while `layout*.cpp`,
  `resources.cpp`, `package.cpp` and `signature.cpp` say what the viewer draws.
- Sources are UTF-8 and compiled with `/utf-8`; the non-ASCII in them is comments and the test
  fixtures' string literals.

## Where the detail lives

- **[`docs/ofd-semantics.md`](docs/ofd-semantics.md)** -- how this viewer reads each place the OFD
  standard leaves open: text, fonts and writing direction; paths, strokes and paints; gradients and
  colour; images; groups, layers and page order; diagnostics.
- **[`docs/superpowers/specs/`](docs/superpowers/specs)** -- the design documents, one per feature.
- **[`TODO.md`](TODO.md)** -- known, deliberate debt in code that is otherwise finished.
