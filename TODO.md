# Follow-ups

Known, deliberate debt. Each entry names the code, what is wrong, and the smallest fix. The
"Known limitations" section of `README.md` is a different list: those are behaviours this viewer
does not implement, chosen on purpose. These are loose ends in code that is otherwise finished.

None of them is a user-visible defect today: the two that could be (a clip that costs a layer per
item, a group that costs a surface per frame) need a document shaped to reach them, and the rest are
gaps in what the tests and the headers promise.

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
it -- 377 pixels apart by up to 12. So the work is either that test learning a tolerance, or the two
paths agreeing on one scale first.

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
writes the PNG's `pHYs`. That DPI has no test today; see the entry below, which that work would close.

## The exported PNG's density has no test -- open

`render_to_png` documents that the file carries the DPI the page was rasterised at
(`frame->SetResolution` in `include/ofdview/ofdview.hpp`, which the WIC PNG encoder turns into a
`pHYs` chunk), and a host that prints the file depends on it -- a page exported on a 150% display
prints at A4 rather than at 150% of it. No case in `tests/` reads that chunk back. The smallest fix
is one test: export a page at a known DPI, walk the PNG's chunk list for `pHYs`, and check its
pixels-per-metre against `round(dpi / 0.0254)`. It belongs with the XP work above, since a GDI+
writer would have to write the same chunk by hand.

## Nothing asserts the XP subsystem version -- open

`tests/test_no_d3d_imports.cpp` proves the import tables name nothing XP lacks, which is what a
skipped NuGet restore breaks. It does not prove the image header says 5.01: that number is written by
`WindowsTargetPlatformMinVersion` through YY-Thunks, and a property changed -- or a thunks package
upgraded to one that guesses differently -- would leave every import test green and the DLL
unloadable on XP. The smallest fix is the same test reading the PE optional header's
`MajorSubsystemVersion`/`MinorSubsystemVersion` and asserting 5.01. (The file above used to claim
"5.01 on x86 and 5.02 on x64"; there is no x64 configuration -- `CMakePresets.json` has one preset,
`vs2026-x86`, `Win32` -- so that half was speculation, and this test is what would settle it.)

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

## `ofd::Frame` has no producer -- open

`src/ofd/paint_page.hpp` still declares `Frame` (a span of `PagePlacement`s and the colour behind
them), and its own comment says "no production code builds one today -- the control builds a
`vector<PagePlacement>` and calls `begin_frame`/`paint_page` directly". Only
`tests/test_backend.cpp` and `tests/test_gdiplus_path.cpp` name that struct -- the name is not free:
`src/ofd/layout_internal.hpp` also declares `ofd::Frame`, an alias for `Matrix`, which every
`layout_*.cpp` uses. It is kept for a print or export loop that will want one container, which is a
reservation and not a use: either delete it until that loop exists, or say in the header that it is a
shape the tests hold open. (`PagePlacement` itself is live -- it is what the control and the export
pass to `paint_page`.)

## `begin_frame` does not resize a standing surface -- open

`D2dBackend::begin_frame` and `GdiPlusBackend::begin_frame` record the frame's width and height and
build the surface only when there is none (`if (!target_)` / `if (surface_ == nullptr)`), so a frame
at a new size paints into the previous bitmap -- clipped on Direct2D, with the rest of the window left
as the last frame left it, and stretched to the new size on GDI+, whose `end_frame` draws the old
bitmap into the new client rectangle. Unreachable today because the control rebuilds on `WM_SIZE` and
the export builds its own target, and `end_frame` would present the stale surface as a success. The
smallest fix is to compare the recorded size with the surface's and rebuild when they differ, or to
state the precondition in `src/render/device.hpp`; until one of the two is done, the seam's contract is
narrower than its signature suggests.

## A text case that went red once -- open

`gdiplus_text_draws_a_nameless_subset_by_glyph_index` (`tests/test_gdiplus_text.cpp`) failed once on
an embedded font's ascent and passed eighteen runs afterwards, in the same binary with no rebuild.
The suspicion is GDI+'s own font-table cache answering differently for a face registered by path
under a name the document invented; it has not been reproduced, so nothing has been changed. What
would settle it is the failure's own numbers (which ascent, from which face) recorded the next time
it happens -- and the check has to change first, because `CHECK` prints the expression it failed on,
not the value it measured or the face that answered, and the log of that red run was not kept.

## A software ramp's paint opacity belongs to one backend (2026-12-09) -- open

`GdiPlusCanvas::fill_with_software_ramp` folds the paint's opacity into the bitmap it builds --
every channel premultiplied by `(A / 255) * scale` (`src/render/gdiplus/gdiplus_canvas.cpp`) --
while `D2dCanvas::fill_with_software_ramp` has no opacity to spend and premultiplies by the ramp's
own alpha alone (`src/render/d2d/d2d_canvas.cpp`), so a focal (eccentric) radial ramp drawn at
`Paint::opacity != 1` is one picture on GDI+ and a brighter one on Direct2D.

Unreachable today: nothing in `src/ofd` sets `Paint::opacity`, so it is always the default 1. An
object's `Alpha` is already folded into the ramp's stops (`object_opacity` in
`src/ofd/layout_paint.cpp`), an image carries its opacity on the item (`ImageItem::opacity`), and a
translucent group becomes a layer. The smallest fix is one premultiply-with-opacity helper in
`src/render/gradient_raster.hpp` -- the loop both canvases write out by hand today -- called from
each `fill_with_software_ramp`, so the two bitmaps are the same bytes for every opacity.

## A Direct2D test run that failed once after a rebuild (2026-12-09) -- open

During the 2026-12-09 tidy-up, `ctest`'s `ofdview_tests_direct2d` entry failed once immediately
after a rebuild and never reproduced in nineteen later runs over the same work. The failing detail
was lost with `LastTest.log`, so there is nothing yet to diagnose: it may be a flake in the suite,
a machine-level one, or a stale artefact of the rebuild itself. If it recurs, capture
`build-x86/Testing/Temporary/LastTest.log` before re-running -- the same ask as the entry above
about the text case that went red once.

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
