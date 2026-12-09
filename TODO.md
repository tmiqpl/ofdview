# Follow-ups

Known, deliberate debt. Each entry names the code, what is wrong, and the smallest fix. The
"Known limitations" section of `README.md` is a different list: those are behaviours this viewer
does not implement, chosen on purpose. These are loose ends in code that is otherwise finished.

## The schema-model review (2026-12-05) -- paid

All thirteen findings from the independent review of the schema layer are fixed. The rulings worth
keeping are now stated where the code applies them, not here:

- A page report names the first `Warning` or `Error` entry, never a `Legacy` alias.
  (`src/view/view.cpp`, pinned by `tests/test_view_input.cpp`.)
- Attributes the schema marks `use="required"` are read with the `require_*` readers, so an absent
  one is an `Error` with the attribute's path. (`src/ofd/schema/read.cpp`, `page.cpp`,
  `document.cpp`, `signature.cpp`; pinned by `tests/test_schema_*.cpp`.)
- A gradient with no `Extend` pads (`extend == 1`), as the reference reader does, although
  `Page.xsd` defaults it to 0. Pinned by `tests/test_color.cpp` so a change here is a failing test.
- A `Boundary` the document wrote but this layer could not read keeps `has_boundary` set and an
  empty box, so the layout pass drops the unit rather than drawing it at the origin. The presence
  bit is stated in `src/ofd/schema/page.hpp` (the `has_boundary` comment) and the drop in
  `src/ofd/layout_composite.cpp` (`object_has_boundary` and the zero-box early return in
  `paint_object`); pinned by `tests/test_layout_resolution.cpp`'s
  `resolution_tells_a_written_boundary_from_a_missing_one` and
  `resolution_keeps_a_written_boundary_it_could_not_read`.
- A colour's channel model comes from its component count; the colour space's declared `Type` is
  modelled and tested but does not overrule it. Stated in `README.md`.
- `PageBlock@Thumbnail` belongs to `CellContent` (`CT_CellContent`), not to `Pattern`.
- `PageBlock::boundary` is a compatibility parse only: a block inside a layer's object list merely
  groups, and a block that wraps layers hands its Boundary to each layer's `block_boundary`.

`src/ofd/schema/document.cpp` now reads `TemplatePage@ZOrder` the way `page.cpp` reads a page's
`Template@ZOrder`: `Body` and an unknown slot are `Legacy` diagnostics, and an unknown slot is read
as `Background`.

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
paths agreeing on one scale first. The canvas render layer left it exactly there: the clip is still
a masked layer, and neither the test nor the implementation changed.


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
`src/render/gdiplus/gdiplus_backend.cpp`) rather than falling back to the opaque group this backend
drew before the change. Direct2D pays its own version of the same cost -- a layer surface per clip
and per group, with the driver choosing that surface.


## Windows XP needs an image path that does not want WIC (2026-12-07) -- open

The binaries are linked for Windows XP now: subsystem 5.01 on x86 and 5.02 on x64, and YY-Thunks
(NuGet, `Directory.Build.props`) stands in for the entry points a Windows 10 SDK build imports that
XP never had. Loading `ofdview.dll` there is no longer the blocker; the pictures are.

`src/render/gdiplus/gdiplus_images.cpp` and `include/ofdview/ofdview.hpp`'s PNG writer decode and
encode through WIC (`IWICImagingFactory`, `windowscodecs.dll`), which is Windows Vista and newer. On
XP `CoCreateInstance(CLSID_WICImagingFactory)` answers nothing, so a page with a picture draws
without it and an export to PNG fails.

The smallest fix is two paths, and neither needs new code in a format:

- Decoding: `src/render/gdiplus/gdiplus_images.cpp` already decodes with `GdipLoadImageFromStream`
  over a memory stream -- GDI+ 1.0 carries its own PNG, JPEG, BMP, GIF and TIFF codecs and Windows
  XP ships it -- so the GDI+ backend needs no WIC at all. Only `src/render/d2d/d2d_images.cpp`, the
  Direct2D backend's, does. A picture on XP therefore wants the GDI+ backend, which is what
  OFD_BACKEND_AUTO already falls back to when Direct2D cannot be made.
- Encoding: `include/ofdview/ofdview.hpp`'s `render_to_png` opens `CLSID_WICImagingFactory` itself
  and never asks which backend drew, so it fails on XP even behind GDI+. GDI+ can write PNG on its
  own -- `GdipSaveImageToStream` with the `image/png` codec from `GetImageEncoders`, present since
  GDI+ 1.0 -- so the writer only has to pick the codec, and carry the DPI the export documents by
  setting the `pHYs` chunk on the image before saving it.

Neither is started: none of this has been run on a machine with XP, and the DPI and font paths
have not been exercised there either.
