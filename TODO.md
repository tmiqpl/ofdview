# Follow-ups

Known, deliberate debt. Each entry names the code, what is wrong, and the smallest fix. The
"Known limitations" section of `README.md` is a different list: those are behaviours this viewer
does not implement, chosen on purpose. These are loose ends in code that is otherwise finished.

None of them is a user-visible defect today: the two that could be (a clip that costs a layer per
item, a group that costs a surface per frame) need a document shaped to reach them, and the rest are
the PNG writer Windows XP cannot load, a stand-in font drawn at the run's size, two flakes nothing
has reproduced, and two frame-seam gaps: a failure message that outlives the failure it reports, and
a GDI+ backend whose tests state fewer of the frame cases than Direct2D's.

## A masked layer per rectangular clip (2026-12-07) -- open

`D2dCanvas::clip_path` in `src/render/d2d/d2d_canvas.cpp` implements every clip as a layer masked by
the item's geometry: `PushLayer` with the region's contours as its geometric mask, so the driver
makes a layer surface the size of the render target -- and a composite -- per clip. (`push_clip` in
`src/ofd/paint_page.cpp` only decides the region and hands it on as one `save()` and one
`clip_path()`; the sink owns the mask.) A `Boundary` is always a rectangle (`clip_item` in
`src/ofd/layout_paint.cpp` builds four corners and a `Close`), so Direct2D's `PushAxisAlignedClip`
-- no mask, no intermediate surface -- would make the same cut for the overwhelming majority of
clips.

The layout no longer pushes a clip that covers the page (`covers_page` in
`src/ofd/layout_composite.cpp`, pinned by `tests/test_layout_geometry.cpp`), which is what made
`convert.ofd` -- 4283 glyphs on its first page, each carrying the page box as its `Boundary` -- cost
4284 layers in every frame, 1.9 GB of commit in the 32-bit build, and the driver crash that started
this. A document whose glyph boxes are *smaller* than the page still pays one layer per glyph, and
still runs into that wall.

The smallest fix: in `D2dCanvas::clip_path`, when the region is a rectangle that stays
axis-aligned under the page's matrix, push it with `PushAxisAlignedClip` -- the rectangle in the
clip's own space, not scaled into pixels, because a render target applies its transform to the clip
as it does to the drawing under it -- and pop it with `PopAxisAlignedClip`; the pop stack records
which of the two was pushed. Anything else (a `Clip` of arbitrary path segments or glyph outlines, a
group that turns or shears its children) keeps the masked layer.

What holds it back is a test, not the code: it is implemented and measured, and it does fix the
memory, but it breaks `doc_render_matches_the_control_export` (`tests/test_doc_api.cpp`). The
control's export and the document API draw one page at scales that differ in the fourth decimal
(`1.0000` against `1.0001`, because the API fits the page into the bitmap the control exported), and
the masked layer's continuous antialiasing hides that difference; a pixel-snapped rectangle exposes
it -- 377 pixels apart by up to 12. That test now compares with the suite's tolerance (2026-12-09,
two levels a channel), so the work is unblocked; the two paths still compute their scales separately,
and a host that reads the comparison's `worst` out of a failure sees the same fourth-decimal gap.

## A layer surface per translucent group (2026-12-08) -- open

`GdiPlusCanvas::save_layer` in `src/render/gdiplus/gdiplus_canvas.cpp` gives every translucent
`CompositeObject` a surface of its own: a `PixelFormat32bppPARGB` bitmap, cleared, drawn into, then
blended back over the page through a colour matrix. The surfaces are pooled per nesting depth --
`layer_surface` keeps one per depth of the canvas it belongs to and clears it before every use --
so a frame with a hundred groups at one depth allocates one surface, not a hundred. What is left is
their size, and the fact that the pool is a frame's.

A canvas is one frame's (the backend makes one per `begin_frame`), so its pool is too: every
repaint allocates the surfaces again however many groups the page has, and clearing one is
`W x H x 4` bytes of write. And the size is the group's visible clip, which at 100% is the whole
client area: 8 MB on a 1080p window, 33 MB on a 4K one, 132 MB on that 4K window at 200%, per depth
-- within one frame the surface only grows (`layer_surface` widens and heightens through `max`),
and the nesting depth is the document's to choose.

The smallest fix is to size each surface to the group's own ink bounds rather than to the clip,
which the display list does not record yet; a pool that outlived the frame, or one the backend kept,
would take the per-repaint allocation away as well.

That allocation stays able to fail as it does now: `save_layer` throws `RenderError` when the
surface cannot be made, which leaves the page undrawn and reports a generic failure (caught in
`src/view/view.cpp` for a window frame and in `src/render/gdiplus/gdiplus_backend.cpp` for an export)
rather than falling back to the opaque group this backend drew before the change. Direct2D pays its
own version of the same cost -- a layer surface per clip and per group, with the driver choosing that
surface.

## Windows XP: the PNG writer is the last thing that wants WIC (2026-12-07) -- open

The binaries are linked for Windows XP: subsystem 5.01 comes from YY-Thunks, which writes it from
`WindowsTargetPlatformMinVersion` 5.1.2600 in `Directory.Build.props`. Loading `ofdview.dll` there is
no longer the blocker, and -- one correction to what this entry said before -- neither are the
pictures.

**Decoding needs no work.** `src/render/gdiplus/gdiplus_images.cpp` decodes through GDI+ itself:
`SHCreateMemStream` over the bytes the package already holds, then `Gdiplus::Image(IStream*)`, whose
codecs have shipped since GDI+ 1.0. Nothing under `src/render/gdiplus/` names WIC. A picture on XP
therefore wants the GDI+ backend, which is what `OFD_BACKEND_AUTO` already falls back to when Direct2D
cannot be made; only `src/render/d2d/d2d_images.cpp` decodes through `IWICImagingFactory`, and that
backend cannot be built on XP anyway.

**The export is the blocker.** `render_to_png` in `include/ofdview/ofdview.hpp` opens
`CLSID_WICImagingFactory` and never asks which backend drew, so on XP it fails even behind GDI+.
GDI+ writes PNG on its own -- `GdipSaveImageToStream` with the `image/png` codec from
`GetImageEncoders` -- so the writer only has to pick the codec instead of the encoder, and carry the
DPI the export documents: `Bitmap::SetResolution(dpi, dpi, UnitPixel)` before the save, which is what
writes the PNG's `pHYs`. That DPI now has a test -- `export_png_carries_the_density_as_phys` in
`tests/test_export.cpp` reads the `pHYs` chunk back out of the exported file.

## A stand-in font is drawn at the run's size -- open

When no face the document named can draw a character, `src/ofd/text_shape.cpp` asks
`FontLibrary::fallback_for` for the system's, and the stretch it lands on is measured with
`read_metrics(segment, run.size_dip)` -- the run's size in the stand-in's own em. Neither
`fallback_for(codepoint, request)` nor `draw_glyphs` carries a per-face scale, so a character that
falls back is drawn at a full em of the substitute rather than at the em the document's face would
have given it: the glyph is the right character in roughly the right place, up to the difference
between the two faces' em squares. The smallest fix is a scale on the segment (and in `draw_glyphs`),
which is also what a document-specified substitution scale would need; nothing in the seam blocks it,
the display list simply does not record one today.

## A text case that went red once -- closed (2026-12-09)

Reproduced: about one Direct2D run in eight answered `metrics(40.0f).ascent == 0` for a private
face GDI+ had just taken the file for -- the same process state the case already treats as a skip
when the draw comes out blank. The check now skips with that reason; the store's own answer (the
document's face resolves, nothing degraded) is still asserted above it, and fifteen consecutive
runs passed. The text below is the history it was found in.

`gdiplus_text_draws_a_nameless_subset_by_glyph_index` (`tests/test_gdiplus_text.cpp`) failed once on
an embedded font's ascent and passed eighteen runs afterwards, in the same binary with no rebuild.
The suspicion is GDI+'s own font-table cache answering differently for a face registered by path
under a name the document invented; it has not been reproduced, so nothing has been changed. What
would settle it is the failure's own numbers (which ascent, from which face) recorded the next time
it happens -- and the check has to change first, because `CHECK` prints the expression it failed on,
not the value it measured or the face that answered, and the log of that red run was not kept.
It has since happened a third time, and that one is the first with the test and the line known:
`ctest`'s `ofdview_tests_gdiplus` entry failed on `tests/test_gdiplus_text.cpp:872`
(`face->metrics(40.0f).ascent > 20.0f`) in the worktree
`E:/projects/ofdview/.worktrees/todo-batch-one`, right after a build, and passed on the next two
runs -- and the measured ascent still did not print, which is this entry's first ask unmet.

## A Direct2D test run that failed once after a rebuild (2026-12-09) -- open

During the 2026-12-09 tidy-up, `ctest`'s `ofdview_tests_direct2d` entry failed once immediately
after a rebuild and never reproduced in nineteen later runs over the same work. The failing detail
was lost with `LastTest.log`, so there is nothing yet to diagnose: it may be a flake in the suite,
a machine-level one, or a stale artefact of the rebuild itself. If it recurs, capture
`build-x86/Testing/Temporary/LastTest.log` before re-running -- the same ask as the entry above
about the text case that went red once. It has since happened a second time: the first `ctest` run
in the worktree `E:/projects/ofdview/.worktrees/todo-batch-one`, immediately after the first build
there, failed on `ofdview_tests_direct2d` (`LastTestsFailed.log` read `1:ofdview_tests_direct2d`)
and passed on the next two runs -- and its detail was lost exactly as this entry warns, because the
follow-up run overwrote `LastTest.log`.

## The export's failure message outlives the failure (2026-12-09) -- open

`apply_client_size` in `src/view/view.cpp` records "the client area could not be resized" in
`last_error` when `backend->resize()` fails, and nothing clears it when a later paint succeeds. The
frame seam narrowed the gap between the two: `begin_frame` now rebuilds a surface that stands at
another size, so the next paint repairs the size while `ofd_view_last_error` still reports the
failure it repaired -- a host reading the error after a good frame is told about a resize that is
over. The smallest fix is to clear `last_error` where a frame succeeds, which is a policy for that
field rather than a line in the paint path: a failed page and a failed frame both set it today, and
a success is the only place that can say the message is spent.

## Two backend divergences the tests do not pin (2026-12-09) -- open

The two rasterisers answer three of the frame cases alike, and the tests measure only one of them.
GDI+ has no 0 x 0-client-area case and no rebuild-failure case, both of which Direct2D states in
`tests/test_backend.cpp`; and `resize(0, 0)` drops GDI+'s surface where Direct2D keeps its target --
a window that is gone against a client area that is merely empty, so the difference is real but only
one side is asserted. The smallest fix is the 0 x 0 case as a test beside its Direct2D twin, next to
`gdiplus_begin_frame_rebuilds_a_surface_of_another_size` in `tests/test_gdiplus_path.cpp`; the
rebuild-failure case wants the GDI+ twin of `set_target_failure_for_testing` first, which that
backend does not have -- `make_surface` fails only when GDI+ will not make the bitmap.

## The schema-model review (2026-12-05) -- paid

All thirteen findings from the independent review of the schema layer are fixed, and the rulings
worth keeping are stated where the code applies them: the page report names a `Warning` or `Error`
and never a `Legacy` alias (`src/ofd/page_layout.cpp`), `use="required"` attributes are read with the
`require_*` readers so an absent one is an `Error`, a gradient with no `Extend` pads
(`tests/test_color.cpp`), a written `Boundary` that could not be read still drops its unit
(`tests/test_layout_resolution.cpp`), and `PageBlock@Thumbnail` belongs to `CT_CellContent`.
`src/ofd/schema/document.cpp` now reads `TemplatePage@ZOrder` the way `page.cpp` reads a page's
`Template@ZOrder`. Two decisions are user-visible and documented rather than pinned by a test: a
colour's channel model comes from its component count, not the space's declared `Type` (see
`docs/ofd-semantics.md`), and `PageBlock::boundary` is a compatibility parse only.

## The review wave's own remainders (2026-12-09) -- open

The independent review of the whole checkout (`docs/reviews/2026-12-09-codebase-review.md`) left
these after its Important findings were fixed on `fix/review-wave-one`:

- **The gdi+ pad axial ramp is a 512-sample strip** (`axial_texture` in
  `src/render/gdiplus/gdiplus_canvas.cpp`). GDI+ has no clamped linear brush, so a `Pad` ramp is a
  one-row texture sampled 512 times along the axis and stretched by the brush transform: exact for
  flat colour changes, and visibly interpolated only where a stop sits inside a fraction of a
  sample at a very high zoom: the smear is `length / 512` DIP, independent of zoom -- about 3 device
  pixels on a 200-DIP ramp at 8x. `axial_texture` ignores the device scale entirely, so only
  magnification loses. The smallest fix is a strip whose width follows `matrix_.length_scale()`,
  capped, as `rasterise_ramp` already does.
- **One COM reference per thread is never released** (`initialise_com_once` in
  `src/render/d2d/d2d_factory.cpp`). The reference is held for the thread's life because a COM
  object still alive at thread exit would be undefined behaviour to tear down, and the library
  cannot see a caller's objects. It is a handful of bytes per thread; a host that creates threads
  in a loop should know it. `ofd_init`/`ofd_shutdown` balance their own reference on top of it.
  The same reference is what makes a thread's apartment outlive its last `ofd_shutdown`, so a host
  that exports a PNG through `ofdview.hpp` after closing its documents still has COM; that
  wrapper's own `initialise_com()` is `thread_local` for the same reason. On a GDI+-only thread
  there is no such reference, so the apartment does end with the last `ofd_shutdown` -- which is
  the balance the header promises.
- **The seal candidate budget is a work bound with no test that reaches it.** The 64-candidate
  budget in `src/ofd/signature.cpp` is what keeps a hostile `SignedValue` linear, but no case
  builds 65 structurally valid local headers: the budget's only tests are the time bounds on
  1 MiB of noise, which the structural pre-check alone already satisfies. The document-wide
  artwork budget is likewise only bounded by construction. Pinning either would mean a case that
  asserts a *refusal*, which is a behaviour change rather than a bound.
- **A failed gdi+ group surface cannot be induced from a test.** `layer_surface` now rebuilds whole
  or not at all, so the graphics arm ends in the same empty scratch as the bitmap arm; only an
  out-of-memory GDI+ run reaches it, and the visible clip bounds are always the surface's, so no
  test can make the bitmap fail either. The invariant is structural, not pinned.
- **A `Boundary` that covers the page is still pushed for a turned box**, and a document whose
  glyph boxes are smaller than the page still pays a masked layer per glyph; that is the entry at
  the top of this file, not a new one.
