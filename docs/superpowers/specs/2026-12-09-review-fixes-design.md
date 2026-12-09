# The review wave's important fixes -- design

Date: 2026-12-09
Source: `docs/reviews/2026-12-09-codebase-review.md`, findings I-1 … I-13.

## Intent

Close every Important finding the review raised, in the review's §7 order, without touching the
§5 minor list or the two open `TODO.md` optimisations (a masked layer per clip, a surface per
translucent group). The finishes are the ones the review named; this document records the
decisions the review left open and the constraints the fixes must respect.

## Non-goals

- No behaviour change beyond what each finding names.
- No public ABI change: `include/ofdview/*.h` structs keep their layout and versioning rules;
  `SealStamp`/`SealSet` are internal C++ and may change.
- No Windows XP, packaging or dependency work.
- The mask-layer and per-group-surface optimisations stay in `TODO.md`; I-13 only removes the
  test that blocks the first of them.

## Constraints

- MSVC C++20, `/W4 /WX /permissive-`; Windows x86 is the shipped target, so 32-bit sizes matter.
- `src/render` may not include `ofd/display_list.hpp` (except the four surface files) and may not
  name the OFD words `CMakeLists.txt:88-110` lists.
- Both ctest entries must stay green: `ofdview_tests_direct2d` (772 cases today) and
  `ofdview_tests_gdiplus` (652 + 120 skipped).
- Tests use the project harness (`tests/test_framework.hpp`), real fixtures from
  `tests/ofd_fixture.cpp`, no mocks beyond `fake_device.hpp`'s recording canvas.

## Decisions the review left open

### I-4 -- the cut stays; the prose is wrong

`git show 3ae400d` and `docs/superpowers/specs/2026-12-06-clipping-to-the-page-and-the-unit-boundary-design.md`
record that cutting a unit to its `Boundary` was an explicit request, with both consequences
accepted (a stroke loses its outer half; a turned figure loses what crosses its box). The code and
the layout tests implement that. `docs/ofd-semantics.md:71-83` still argues the earlier decision,
and `docs/ofd-semantics.zh-CN.md` mirrors it. **Fix: rewrite both paragraphs** to state the cut,
what it costs, and why the zero-area rule remains. No code change.

### I-5 -- COM belongs to `ofd_init`, per thread

`ofd_doc.h:16-18` promises `ofd_init` is the thread the rasteriser's COM apartment is made on.
Today `CoInitializeEx` runs once per process (`d2d_factory.cpp:19-26`, `ofdview.hpp:74-86`).
**Fix: `ofd_init` calls `CoInitializeEx(COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE)` on the
calling thread**, remembers whether this thread created the apartment (`S_OK`/`S_FALSE`; ignore
`RPC_E_CHANGED_MODE` because an apartment of either model is usable), and `ofd_shutdown` calls
`CoUninitialize` when the thread's last reference goes and this thread created it. The control API
stays process-once: it is documented single-threaded.

### I-8 -- non-Pad radials go through the software ramp

GDI+'s `PathGradientBrush` paints only inside its ellipse, so a `Repeat`/`Reflect` radial has no
native spelling that agrees with Direct2D. **Fix: fold the spread into `radial_position`
(Pad→clamp, Repeat→fract, Reflect→mirror), report `needs_software_ramp` true for any radial whose
spread is not `Pad`, and route both fill and stroke through the software ramp.** The stroke path
needs a texture/bitmap brush in each backend; `Pad` radials keep today's native brushes and their
`pad_colour` underlay.

## Per-finding approach

| # | Approach | Touches |
| --- | --- | --- |
| I-1 | Bound the seal scans: a candidate budget per signed value (64 local headers, 64 picture signatures) and a cheap structural pre-check before the backward EOCD scan. A valid DER holds one artwork, so the budget cannot refuse a real document. | `src/ofd/signature.cpp`, `tests/test_signature.cpp` |
| I-2 | One artwork per signature: `SealStamp` shares the blob (`shared_ptr<const vector<byte>>`), `fill_seal_lists` opens and lays out each distinct blob once and reuses its list for the stamps that share it, and stamp count is capped (256). | `signature.hpp`, `page_layout.cpp`, `page_layout.hpp` |
| I-3 | The row-width guard `ofd_surface_init` has, in `ofd_surface_alloc`. | `src/api/ofd_doc_api.cpp`, `tests/test_doc_api.cpp` |
| I-10 | Build `ofdview` with the tests; a missing DLL fails the six import-table cases instead of skipping silently. | `CMakeLists.txt`, `tests/test_no_d3d_imports.cpp` |
| I-11 | One PID-suffixed temp-file helper (`tests/temp_file.hpp`) used by the three fixed-name sites. | `tests/temp_file.hpp`, `tests/test_doc_api.cpp` |
| I-12 | `SKIP("why")` throws `SkipTest`; the harness counts runtime skips separately, prints `[ SKIP ]`, and reports the total. The five `note_skip` copies become `SKIP`. | `tests/test_framework.hpp`, five test files |
| I-13 | The doc-API/control pixel comparison takes the tolerance the rest of the suite uses (>2 per channel), with the reason in a comment. | `tests/test_doc_api.cpp` |
| I-7 | `SetWrapMode` after the linear brush: Pad→`WrapModeClamp`, Repeat→`WrapModeTile`, Reflect→`WrapModeTileFlipX`. | `src/render/gdiplus/gdiplus_canvas.cpp`, `tests/test_gdiplus_canvas.cpp` |
| I-9 | A failed `Graphics` construction clears the scratch's bitmap and size, so the next group rebuilds. | `src/render/gdiplus/gdiplus_canvas.cpp`, `tests/test_gdiplus_canvas.cpp` |
| I-5 | See above. | `src/api/ofd_doc_api.cpp`, `tests/test_doc_api.cpp`, `include/ofdview/ofd_doc.h` |
| I-6 | The three headers say what `backend.cpp:191-207` does: a machine without `d2d1.dll`/`DWrite.dll` gets GDI+ even when Direct2D was named, and `ofd_view_backend`/`ofd_doc_backend` is the truth. | `include/ofdview/ofd_status.h`, `ofdview.h`, `ofd_doc.h` |

## What the fixes must not break

- Seal pixels: `test_view.cpp` and `test_paint_page.cpp` cases that draw a stamp must keep the same
  geometry; the shared-artwork change must not move, scale or drop a stamp.
- Direct2D pixels: nothing in I-8 may change a `Pad` radial's pixels; only non-Pad ramps move to
  the software path.
- Named-backend behaviour: I-6 is prose only; `OFD_BACKEND_AUTO` and the environment variable keep
  resolving exactly as today.
- The GDI+ run's skip count stays honest: after I-12 the summary must report runtime skips, and the
  cases that used to print `(skipped: …)` and report `[ OK ]` must now report `[ SKIP ]`.

## Risks

- **I-2 is the only structural change.** `SealSet` is used by `doc_core` and `view`; the dedupe
  keeps `SealSet.lists` indexed by stamp so `append_seals` is unchanged. If a stamp's artwork fails
  to open, the list is empty and the stamp draws nothing, as today.
- **I-5 changes thread state.** A test runs `ofd_init` on a second thread and opens a Direct2D
  document there; today that answers `OFD_E_BACKEND_UNAVAILABLE`, after the fix it must succeed and
  also survive `ofd_shutdown` without breaking the first thread.
- **I-8's stroke path** is the largest rendering change; it is pinned by a stroked-ring pixel test on
  both backends before the native branch is removed for non-Pad ramps.
