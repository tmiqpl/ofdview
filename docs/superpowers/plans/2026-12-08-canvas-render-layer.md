# The render layer becomes a Canvas -- implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Move every OFD semantic out of the render layer into one business-side translator, so a
backend only implements drawing primitives (`Canvas`), fonts (`FontLibrary`) and images (`Images`).

**Architecture:** `src/ofd/paint_page.{hpp,cpp}` walks a `DisplayList` and issues `Canvas` calls;
`Canvas`/`FontLibrary`/`Images` are platform-free interfaces bundled by a `Device`. Direct2D and GDI+
each become a `*Device` + `*Canvas` + `*FontLibrary` + `*Images`; `D2dRenderer`/`GdiPlusRenderer`,
`FontProvider::shape`, `ImageCache` and `gdiplus_images`' mask/white-key code are deleted. PDF,
printing, Skia and Cairo are a reservation only (spec §10): no code, no dependency, no CMake option.

**Tech Stack:** C++20 (`/W4 /WX /permissive- /utf-8`, MSVC v145), CMake 3.28, Win32 x86 with
YY-Thunks for XP, Direct2D 1.0 + DirectWrite, GDI+, WIC, the in-repo test harness.

**Spec:** `docs/superpowers/specs/2026-12-08-canvas-render-layer-design.md`

## Global Constraints

- `src/ofd/**` must not include any Windows header. `src/render/**` must not include
  `ofd/display_list.hpp`, and after Task 8 contains no OFD field identifier spelled as code does:
  `hscale`, `CGTransform`, `mm_to_dip`, `white_is_transparent`, `embedded_font` (prose in a comment
  may say "an embedded font"; the identifier form is what the check greps for).
- Exempt from the include rule: `render/backend.hpp`, `render/backend.cpp`, `render/d2d_device.*`,
  `render/gdiplus/gdiplus_device.*` -- the surface seam that hands a `DisplayList` to `paint_page`.
- `canvas.hpp`, `fonts.hpp`, `images.hpp`, `device.hpp` and everything under `src/ofd/` are
  platform-free: no `windows.h`, no `d2d1.h`, no `gdiplus.h`.
- Public C ABI unchanged: no new export, no changed struct, no changed status code.
- The XP build stays: subsystem 5.01, x86, `/MT`, `ofdview.dll` with no runtime dependency.
- Both test entries stay green: `ctest -C Debug --output-on-failure` in `build-x86` runs every case
  under `OFDVIEW_BACKEND=direct2d` and again with `--skip-backend direct2d`.
- Pixel tests keep their assertions; a case that fails only on tolerance may change the tolerance and
  must say why in a comment beside it.
- Commit style is the repo's: `feat(render): ...`, `refactor(render): ...`, `test(render): ...`.
- Build: `cmake --build build-x86 --config Debug --parallel`; one case:
  `build-x86/Debug/ofdview_tests.exe --filter <name>`.

## Review Focus

- **A clip that is never popped, or popped twice.** The list is unbalanced; the page must draw as if
  the clip were the innermost one nearest the end, the extra pop must do nothing, and nothing may
  leak into the next page. Pinned in Task 2.
- **An `OpacityGroup` whose `item_count` runs past the end, and a path with a non-finite
  coordinate.** The layer still closes and unwinds at the end of the list; no NaN reaches a
  rasteriser and the rest of the page still paints. Pinned in Task 2.
- **A non-finite advance, or an `advances_dip` shorter than the characters.** The glyph is dropped
  and the run goes on from the next one. Pinned in Task 4.
- **An object whose CTM mirrors or shears (negative or skewed determinant), and a run that is both
  mirrored and `HScale`d.** Clip winding, stroke width (`sqrt(|det|)`) and dash lengths stay right,
  and the squeeze stays a squeeze rather than flipping a second time. Pinned in Tasks 2 and 4.
- **An embedded font that cannot be parsed, and a run that names it by index.** Text falls back to a
  system face and is counted as degraded; it does not draw boxes and it does not vanish. Pinned in
  Task 4.
- **An `ImageItem` whose `mask_index` names a picture the package does not ship.** The picture draws
  unmasked, and the mask is never painted as if it were the picture. Pinned in Task 3.

---

### Task 1: The primitives -- `Matrix` and `Path`

**Files:**
- Create: `src/render/canvas.hpp`, `src/render/canvas.cpp`
- Test: `tests/test_canvas_path.cpp` (new)
- Modify: `CMakeLists.txt` (add `src/render/canvas.cpp` to `ofdview_objects`, `tests/test_canvas_path.cpp` to `ofdview_tests`)

**Interfaces:**
- Produces, in `ofd::render`: `Matrix` (`a b c d e f`, SVG order; `operator*` composes as
  "this first, rhs second"; `determinant()`; `transform_point(float,float,float&,float&)`),
  `Rect`, `FillRule{NonZero,EvenOdd}`, `Spread{Pad,Repeat,Reflect}`, `GradientStop{position,bgra}`,
  `Shader` (`Kind{Solid,Axial,Radial}`, `color`, `stops`, `x0,y0,x1,y1,r0,r1`, `spread`), `Paint`
  (`shader`, `opacity`, `stroke_width`, `dash`, `dash_offset`, `cap`, `join`, `miter_limit`),
  `Path` (`Segment{Kind,x[6]}`, `move_to`, `line_to`, `cubic_to`, `close`, `set_fill_rule`,
  `empty`, `segments()`, `fill_rule()`), `GlyphPlacement` (6 floats, same order as `Matrix`),
  forward declarations `Typeface`/`Image`, and `Canvas` with exactly these pure virtuals:
  `save()`, `restore()`, `set_matrix(const Matrix&)`, `concat(const Matrix&)`,
  `clip_path(const Path&)`, `draw_path(const Path& path, const Paint* fill, const Paint* stroke)` --
  either paint may be null, so a stroke-only path hands over no invisible fill,
  `draw_image(const Image&, const Rect& dest, float opacity)`, `draw_glyphs(const Typeface&,
  float em_dip, std::span<const std::uint16_t>, std::span<const GlyphPlacement>, const Paint&)`,
  `save_layer(float alpha)`, `restore_layer()`. `CapStyle`/`JoinStyle` come from `ofd/types.hpp`.
- Consumes: `ofd/types.hpp` only.

- [ ] **Step 1: Write the failing test**

The harness has no `CHECK_NEAR`: both test files use the local helper the suite already uses
elsewhere, `bool near(float actual, float expected, float tolerance)` (copy it from
`tests/test_gradient_raster.cpp`).

```cpp
// tests/test_canvas_path.cpp
#include "render/canvas.hpp"
#include "test_framework.hpp"

using ofd::render::FillRule;
using ofd::render::Matrix;
using ofd::render::Path;

TEST(matrix_composes_in_draw_order_and_places_points) {
  const Matrix m = Matrix{1, 0, 0, 1, 10, 0} * Matrix{2, 0, 0, 3, 0, 0};  // translate after scale
  float x = 0, y = 0;
  m.transform_point(1.0f, 1.0f, x, y);
  CHECK(near(x, 12.0f, 1e-5f));
  CHECK(near(y, 3.0f, 1e-5f));
}

TEST(matrix_determinant_is_the_area_scale) {
  CHECK(near((Matrix{2, 0, 0, 3, 0, 0}.determinant()), 6.0f, 1e-5f));
  CHECK(near((Matrix{0, 1, -1, 0, 0, 0}.determinant()), 1.0f, 1e-5f));   // a quarter turn
  CHECK(near((Matrix{-1, 0, 0, 1, 0, 0}.determinant()), -1.0f, 1e-5f));  // a mirror
}

TEST(a_path_records_its_segments_in_order) {
  Path path;
  CHECK(path.empty());
  path.move_to(1, 2);
  path.line_to(3, 4);
  path.cubic_to(1, 2, 3, 4, 5, 6);
  path.close();
  REQUIRE(path.segments().size() == 4);
  CHECK(path.segments()[2].kind == Path::Segment::Kind::CubicTo);
  CHECK(near(path.segments()[2].x[4], 5.0f, 1e-6f));
  CHECK(path.segments()[3].kind == Path::Segment::Kind::Close);
  CHECK(!path.empty());
}

TEST(a_path_carries_its_own_fill_rule) {
  Path path;
  CHECK(path.fill_rule() == FillRule::NonZero);
  path.set_fill_rule(FillRule::EvenOdd);
  CHECK(path.fill_rule() == FillRule::EvenOdd);
}
```

- [ ] **Step 2: Run it to make sure it fails**

Run: `build-x86/Debug/ofdview_tests.exe --filter matrix_composes`
Expected: build failure -- `render/canvas.hpp` does not exist.

- [ ] **Step 3: Write `src/render/canvas.hpp` and `src/render/canvas.cpp`**

Declare everything the Interfaces block lists. `Path::cubic_to(float x1,float y1,float x2,float y2,float x,float y)`
stores the six numbers in `x[0..5]`; `close()` appends `Kind::Close`. `Matrix::operator*` returns the
column-vector product
`{a1*a2 + c1*b2, b1*a2 + d1*b2, a1*c2 + c1*d2, b1*c2 + d1*d2, a1*e2 + c1*f2 + e1, b1*e2 + d1*f2 + f1}`,
where rhs is applied first. Header keeps the type definitions and the `Canvas` declaration;
`canvas.cpp` holds `Matrix`'s three methods and `Path`'s methods so the header stays readable.

- [ ] **Step 4: Run the test to make sure it passes**

Run: `build-x86/Debug/ofdview_tests.exe --filter matrix_` and `--filter a_path_`
Expected: PASS for all six cases.

- [ ] **Step 5: Commit**

```bash
git add src/render/canvas.hpp src/render/canvas.cpp tests/test_canvas_path.cpp CMakeLists.txt
git commit -m "feat(render): a platform-free canvas interface and a value-semantic path"
```

---

### Task 2: `paint_page` -- the page matrix, paths, clips and opacity groups

**Files:**
- Create: `src/render/fonts.hpp`, `src/render/images.hpp`, `src/render/device.hpp`,
  `src/ofd/paint_page.hpp`, `src/ofd/paint_page.cpp`
- Create: `tests/fake_device.hpp` (a recording `Device`), `tests/test_paint_page.cpp`
- Modify: `CMakeLists.txt` (add `src/ofd/paint_page.cpp`, `tests/test_paint_page.cpp`)

**Interfaces:**
- Produces `ofd::render::FontMetrics{em,ascent,descent}`; `FontRequest{family,bold,italic,weight,serif,fixed_width}`;
  `Typeface` (every member `const`: `family() const noexcept`, `has_glyph(uint32_t) const`,
  `glyph_id(uint32_t) const -> uint16_t`, `metrics(float em_dip) const -> FontMetrics`,
  `advance(float em_dip, uint16_t) const -> float`, `glyph_outline(float em_dip, uint16_t, Path&) const`); `FontLibrary` (`from_memory(span<const byte>,
  string_view name, size_t index) -> const Typeface*`, `match(const FontRequest&) -> const Typeface*`,
  `fallback_for(uint32_t codepoint, const FontRequest&) -> const Typeface*`,
  `embedded(std::size_t index, const FontRequest&) const -> const Typeface*` (the face registered
  for a `DisplayList::embedded_fonts` position, resolved with the run's own weight and italic so a
  subset without an italic face is slanted as DirectWrite would, nullptr when nothing is there),
  `reset()`).
- Produces `ofd::render::DecodeOptions{key_near_white}`; `Image` (`width()`, `height()`); `Images`
  (`decode(string_view id, span<const byte>, DecodeOptions) -> const Image*`,
  `masked(const Image& base, const Image& mask) -> const Image*`, `reset()`).
- Produces `ofd::render::Device` with `canvas() -> Canvas&`, `fonts() -> FontLibrary&`,
  `images() -> Images&`, `pixels_per_dip() const -> float`.
- Produces `ofd::PagePlacement{const DisplayList* list; float x_dip, y_dip, scale;}` and
  `std::size_t ofd::paint_page(const DisplayList&, render::Device&, const PagePlacement&)`, which
  returns the number of items it skipped.
- Consumes: Task 1's `Canvas`, `Matrix`, `Path`, `Paint`, `FillRule`, `Shader`, `GradientStop`.

- [ ] **Step 1: Write the failing test**

`tests/fake_device.hpp` holds a `RecordingCanvas : ofd::render::Canvas` that appends one `Event`
per call (`Kind::SetMatrix`, `Save`, `Restore`, `Concat`, `ClipPath`, `DrawPath`, `SaveLayer`,
`RestoreLayer`, `DrawImage`, `DrawGlyphs`, each carrying the numbers it was handed), plus a
`RecordingDevice : ofd::render::Device` with a public `RecordingCanvas canvas_;` and settable
`float pixels_per_dip_{2.0f};`, whose `fonts()`/`images()` are stubs. Then, in
`tests/test_paint_page.cpp`:

```cpp
TEST(paint_page_sets_one_matrix_for_the_page_placement) {
  RecordingDevice device;                     // pixels_per_dip_ == 2
  ofd::PagePlacement placement; placement.x_dip = 5; placement.y_dip = 7; placement.scale = 3;
  ofd::paint_page(page_of({}), device, placement);
  REQUIRE(!device.canvas_.events.empty());
  const auto& first = device.canvas_.events.front();
  CHECK(first.kind == RecordingCanvas::Kind::SetMatrix);
  CHECK(near(first.matrix.a, 6.0f, 1e-5f));    // placement.scale * pixels_per_dip
  CHECK(near(first.matrix.d, 6.0f, 1e-5f));
  CHECK(near(first.matrix.e, 30.0f, 1e-5f));   // the offset is scaled with the page (5*6)
  CHECK(near(first.matrix.f, 42.0f, 1e-5f));   // (7*6), as both backends do it today
}

TEST(a_path_arrives_with_its_object_matrix_baked_into_the_points) {
  // PathItem: transform = scale(2,2) then translate(10,20); one LineTo(1,2).
  ofd::PathItem item; item.transform[0] = 2; item.transform[3] = 2;
  item.transform[4] = 10; item.transform[5] = 20;
  item.segs.push_back({ofd::PathSeg::Kind::LineTo, {1.0f, 2.0f}});
  item.fill = 0xFF000000u;
  RecordingDevice device;
  ofd::paint_page(page_of({item}), device, placement_of(0, 0, 1));
  const auto& drawn = only_event_of(device, RecordingCanvas::Kind::DrawPath);
  REQUIRE(drawn.path.segments().size() == 1);
  CHECK(near(drawn.path.segments()[0].x[0], 12.0f, 1e-5f));
  CHECK(near(drawn.path.segments()[0].x[1], 24.0f, 1e-5f));
}

TEST(a_scaled_path_scales_its_stroke_and_dash_by_the_root_of_its_determinant) {
  // transform = scale(2,3) -> sqrt(|det|) == 2.4494897; width 1 -> 2.4494897;
  // dash {4,2} -> {9.797959, 4.898979}; dash_offset 1 -> 2.4494897.
  CHECK(near(drawn.fill_or_stroke().stroke_width, 2.4494897f, 1e-4f));
  CHECK(near(drawn.stroke.dash[0], 9.797959f, 1e-4f));
  CHECK(near(drawn.stroke.dash[1], 4.898979f, 1e-4f));
  CHECK(near(drawn.stroke.dash_offset, 2.4494897f, 1e-4f));
}

TEST(a_path_with_a_non_finite_coordinate_draws_nothing) {
  // One segment carries a NaN; no DrawPath event for it, and the next item still draws.
}

TEST(a_clip_is_popped_and_an_unbalanced_list_is_closed_at_the_end) {
  // ClipItem, one path, no ClipPopItem: exactly one ClipPath and exactly one Restore.
  // A stray ClipPopItem after that pops nothing: still one Restore, no underflow.
  CHECK(count_of(device, RecordingCanvas::Kind::ClipPath) == 1);
  CHECK(count_of(device, RecordingCanvas::Kind::Restore) == 1);
}

TEST(a_mirroring_matrix_keeps_the_stroke_width_positive) {
  // transform = mirror on x (a = -1, d = 1): sqrt(|det|) == 1, so width 3 stays 3.
  CHECK(near(stroke_width, 3.0f, 1e-5f));
}

TEST(an_opacity_group_layers_its_own_items_and_no_more) {
  // OpacityGroup{0.5, 2} + 2 paths + 1 path:
  // SaveLayer(0.5), 2 x DrawPath, RestoreLayer, 1 x DrawPath -- in that order.
}

TEST(an_opacity_group_that_runs_past_the_list_still_closes) {
  // OpacityGroup{0.5, 9} + one path: one SaveLayer and one RestoreLayer at the end, so the next
  // page does not inherit the layer.
  CHECK(count_of(device, RecordingCanvas::Kind::SaveLayer) == 1);
  CHECK(count_of(device, RecordingCanvas::Kind::RestoreLayer) == 1);
}
```

The comments in the remaining bodies are the assertions to write: `only_event_of`, `count_of`,
`draw`, and `page_of({...})` (a `DisplayList` from the given variants) are local helpers in the test
file. Keep the numbers exactly as written in the comments.

- [ ] **Step 2: Run it to make sure it fails**

Run: `build-x86/Debug/ofdview_tests.exe --filter paint_page_`
Expected: build failure -- `ofd/paint_page.hpp` does not exist.

- [ ] **Step 3: Write the headers**

`src/render/fonts.hpp`, `src/render/images.hpp`, `src/render/device.hpp` exactly as the Interfaces
block declares them; each includes `canvas.hpp` (or `canvas.hpp` plus `<span>`) and nothing else.
`src/ofd/paint_page.hpp` holds `PagePlacement`, `Frame{std::span<const PagePlacement> pages;
std::uint32_t background_bgra;}` and `paint_page` -- the first two move out of `render/backend.hpp`
here, and Task 7 removes them from there.

- [ ] **Step 4: Write `paint_page.cpp` for paths, clips and groups**

Order of operations for one call: `canvas.set_matrix(page_to_device)` where the matrix is
`scale(scale * pixels_per_dip) * translate(x_dip,y_dip)` -- the displacement first, so the page's
offset is zoomed and DPI-scaled exactly as both backends do it today; then walk `items` and translate:

- `PathItem` -- skip when `segs` empty, `!fill && !stroke`, or any coordinate/transform is not
  finite. A stroke is painted only when its scaled width is finite and `> 0` (a zero width, or a
  degenerate CTM, is no stroke at all -- what both backends already do). Build a `Path` with the item's `transform` folded into every point
  (`Matrix::transform_point`), `fill_rule` from `even_odd`; `stroke_width` is
  `stroke_width_dip * sqrt(|det|)`, every `dash` entry and `dash_offset_dip` multiplied by the same
  factor; `fill`/`stroke` become `Paint`s whose `Shader` is Solid `*item.fill` / `*item.stroke`
  (gradients are Task 3). Then `canvas.draw_path(path, fill ? &fill : nullptr,
  stroke ? &stroke : nullptr)` -- only the halves the item actually paints.
- `ClipItem` -- build the `Path` from `segs` (its own matrix is identity: clip areas are already
  page DIP) and `canvas.clip_path(path)`; keep a depth counter. `ClipItem::texts` is Task 4's; for
  now a clip that carries texts clips only its `segs`.
- `ClipPopItem` -- if the depth is above zero, `canvas.restore()` and decrement; otherwise ignore.
- `OpacityGroup` -- `canvas.save_layer(opacity)` and remember `i + 1 + item_count` as a close point;
  when the walk reaches it, `canvas.restore_layer()`. After the walk, close any group still open,
  then pop any clip still open -- in that order, so the page cannot leak state.
- Anything else -- skipped for now (Task 3 and Task 4 add images, gradients and text); count it in
  the returned total.

- [ ] **Step 5: Run the test to make sure it passes**

Run: `build-x86/Debug/ofdview_tests.exe --filter paint_page_` and `--filter a_path_` and
`--filter a_clip_` and `--filter an_opacity_`
Expected: PASS.

- [ ] **Step 6: Run the whole suite, then commit**

Run: `ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: unchanged from before this task (nothing calls `paint_page` yet).

```bash
git add src/render/fonts.hpp src/render/images.hpp src/render/device.hpp \
        src/ofd/paint_page.hpp src/ofd/paint_page.cpp tests/fake_device.hpp \
        tests/test_paint_page.cpp CMakeLists.txt
git commit -m "feat(ofd): one business-side translator from a display list to canvas primitives"
```

---

### Task 3: `paint_page` -- images and gradients

**Files:**
- Modify: `src/ofd/paint_page.cpp` (image and gradient branches)
- Modify: `tests/test_paint_page.cpp` (new cases), `tests/fake_device.hpp` (a recording `Images`)

**Interfaces:**
- Consumes: Task 1's `Shader`/`GradientStop`/`Spread`; Task 2's `Images::decode`/`masked`.
- Produces: a `Shader` for every gradient an item names (`DisplayList::gradients[index]`), with
  `spread` set from OFD's `extend`; `gradient_raster`'s retarget from `GradientItem` to `Shader`
  moves to Task 5, where `D2dCanvas` becomes its one caller and both old renderers are deleted —
  retargeting it here would mean touching two renderers that die two tasks later (ledger Ruling 8).

- [ ] **Step 1: Write the failing test**

```cpp
TEST(an_image_is_decoded_then_masked_then_drawn_under_its_matrix) {
  // ImageItem{image_index=0, mask_index=1, dest=..., transform=mirror};
  // RecordingImages saw decode("img-0"), decode("img-1"), masked(base, mask);
  // canvas events are Save, Concat(mirror), DrawImage(dest, opacity), Restore -- in that order.
}

TEST(a_seal_asks_for_the_near_white_key_and_nothing_else_does) {
  // ImageRequest{white_is_transparent=true} -> decode(..., DecodeOptions{key_near_white=true}).
}

TEST(an_image_whose_bytes_are_missing_draws_nothing) {
  // ImageRequest with empty bytes: no decode, no DrawImage, and the item after it still draws.
}

TEST(an_image_whose_mask_is_missing_draws_unmasked) {
  // mask_index names a request whose bytes are empty: masked() is never called and the picture is
  // drawn exactly once, on its own.
  CHECK(images.calls == std::vector<std::string>{"decode:img-0"});
  CHECK(count_of(device, RecordingCanvas::Kind::DrawImage) == 1);
}

TEST(a_gradient_item_becomes_a_shader_with_its_spread_rule) {
  // GradientItem::extend 0 and 1 -> Spread::Pad; 2 -> Repeat; 3 -> Reflect; a kind maps 1:1.
}

TEST(an_unknown_extend_value_pads) {
  // extend 7 -> Spread::Pad.
}
```

- [ ] **Step 2: Run it to make sure it fails**

Run: `build-x86/Debug/ofdview_tests.exe --filter an_image_is_decoded`
Expected: FAIL -- no `DrawImage` event was recorded.

- [ ] **Step 3: Map an item's gradient to a `Shader`**

A local helper in `paint_page.cpp`: `render::Shader shader_from(const ofd::GradientItem&)` copying
`kind`, `stops` (already `{position,0xAARRGGBB}` in the list), the four coordinates and the two radii
verbatim -- they are page DIP already -- and mapping `extend` 2 -> `Repeat`, 3 -> `Reflect`,
everything else -> `Pad`. `gradient_raster` is not touched by this task (ledger Ruling 8).

- [ ] **Step 4: Implement the two branches in `paint_page.cpp`**

- `ImageItem` -- skip when `image_index` is out of range or the request's `bytes` are empty. Otherwise
  `const Image* base = device.images().decode(request.resource_id, request.bytes,
  DecodeOptions{request.white_is_transparent})`; when `mask_index` is in range and its request has
  bytes, `base = device.images().masked(*base, *mask)`; skip if either answers null. Then
  `canvas.save()`, `canvas.concat(MatrixFromItemTransform)`, `canvas.draw_image(*base,
  Rect{dest_x, dest_y, dest_w, dest_h}, opacity)`, `canvas.restore()`.
- Gradient fill/stroke -- build a `Shader` from `DisplayList::gradients[index]`: `kind` maps
  `Axial`/`Radial` one to one, `stops` verbatim, coordinates verbatim (they are page DIP already),
  `extend` 2 -> `Repeat`, 3 -> `Reflect`, everything else -> `Pad`. A gradient index of -1 keeps the
  solid colour, exactly as today.

- [ ] **Step 5: Run the new cases, then the whole suite**

Run: `build-x86/Debug/ofdview_tests.exe --filter an_image_`, `--filter a_seal_`,
`--filter a_gradient_`, `--filter an_image_whose_mask_`, `--filter an_unknown_extend`
Then: `ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: PASS, and the suite unchanged (no backend is using `paint_page` yet).

- [ ] **Step 6: Commit**

```bash
git add src/ofd/paint_page.cpp tests/test_paint_page.cpp tests/fake_device.hpp
git commit -m "feat(ofd): images, masks and gradients move into the page translator"
```

---

### Task 4: `paint_page` -- text, and the shaper that feeds it

**Files:**
- Create: `src/ofd/text_shape.hpp`, `src/ofd/text_shape.cpp`, `tests/test_text_shape.cpp`
- Modify: `src/ofd/paint_page.cpp` (glyph runs and `ClipItem::texts`)
- Modify: `tests/fake_device.hpp` (a recording `FontLibrary` with hand-built typefaces)
- Modify: `CMakeLists.txt`

**Interfaces:**
- Produces `ofd::ShapedSegment{const render::Typeface* face; std::vector<std::uint16_t> glyphs;
  std::vector<float> advances_dip, offsets_x_dip, offsets_y_dip; float em_dip, ascent_dip,
  descent_dip, advance_dip;}`; `ofd::ShapedRun{std::vector<ShapedSegment> segments; float em_dip,
  ascent_dip, descent_dip, advance_total; int degraded;}`; and
  `ShapedRun ofd::shape_run(const GlyphRunItem&, render::FontLibrary&)`.
- Consumes: Task 2's `FontLibrary`/`Typeface`; Task 1's `Path` and `GlyphPlacement`.

- [ ] **Step 1: Write the failing test**

```cpp
TEST(a_run_the_face_can_draw_becomes_one_segment) {
  // A fake typeface whose cmap answers glyph ids 1..n for 'a'..'z':
  // shape_run() -> one segment, one glyph per character, advances from the item.
}

TEST(a_character_the_face_cannot_draw_is_taken_from_the_fallback_chain) {
  // 'A' has no glyph in the named face, the fallback face has it:
  // two segments, the second on the fallback face, and compute the pen crossing correctly.
}

TEST(explicit_glyph_ids_address_the_named_file_and_are_not_remapped) {
  // run.glyph_ids = {7, 8} with glyph_at = {0, 1}: the glyphs come through unchanged even though
  // the face has no cmap entry for the characters.
}

TEST(a_missing_embedded_file_falls_back_and_is_counted_degraded) {
  // run.embedded_font = 0 but FontLibrary::from_memory never registered it: one segment on the
  // system face and run.degraded >= 1.
}

TEST(absolute_advances_are_never_measured) {
  // run.advances_are_absolute with advances {3, 0}: the zero stays zero (the next glyph starts
  // there); the face's own advance is not consulted.
}

TEST(a_non_finite_advance_drops_the_glyph_and_keeps_the_run) {
  // advances_dip {1, NaN, 1}: two glyphs drawn, run.degraded >= 1, no NaN in any advance.
}
```

and, in `tests/test_paint_page.cpp`:

```cpp
TEST(an_hscale_of_two_narrows_the_glyphs_and_keeps_the_advances) {
  // GlyphRunItem with hscale 2, one character, advance 4: the placement's `a` is 2 (times the run
  // transform), and the next glyph starts 4 DIP on -- not 8.
}

TEST(a_turn_of_ninety_degrees_rotates_each_glyph_about_its_own_pen) {
  // turn=90: each placement is translate(pen) * rotate90; the placement's e/f are the pen position.
}

TEST(a_sideways_run_lifts_the_glyph_by_its_em) {
  // sideways: placement e/f move the glyph up by the segment's em_dip from the baseline.
}

TEST(an_hscale_on_a_mirrored_run_still_squeezes) {
  // the run's transform[0] is -1 (a mirror in x) and hscale is 2: the placement's `a` is -2 and
  // `d` is 1 -- the squeeze is applied once, not flipped by the composition order.
  CHECK(near(placement.a, -2.0f, 1e-5f));
  CHECK(near(placement.d, 1.0f, 1e-5f));
}

TEST(a_text_area_clips_to_its_glyph_outlines_and_to_its_own_contours) {
  // ClipItem{segs, texts}: one ClipPath whose segments are the rectangle's four corners followed by
  // the fake typeface's outline for each glyph.
}
```

- [ ] **Step 2: Run them to make sure they fail**

Run: `build-x86/Debug/ofdview_tests.exe --filter a_run_the_face_`
Expected: build failure -- `ofd/text_shape.hpp` does not exist.

- [ ] **Step 3: Implement `src/ofd/text_shape.{hpp,cpp}`**

Lift the rules out of today's `FontProvider::shape` (`src/render/font_provider.cpp`), keeping them
identical and dropping the DirectWrite types: embedded file first (only when the run's glyphs can be
addressed through it), then `match(FontRequest)`, then per character `fallback_for`, then a
"Segoe UI" last resort; split a run into stretches by the face that answers; a stretch's advances
are the item's own where it carries them and the face's `advance()` where it does not; `glyph_at`
decides which character each glyph draws; `advances_are_absolute` forbids measuring; a `glyph_ids`
run addresses the file directly and is never remapped. Count every degradation in `ShapedRun::degraded`.

- [ ] **Step 4: Implement the glyph branch and clip texts in `paint_page.cpp`**

For each segment, walk its glyphs, accumulate the pen, and emit one `GlyphPlacement` per glyph. The
placement is the composition the two renderers write out today, in one place:

```cpp
// pen += advances[g]; origin = (run.origin_x + pen_before + offsets_x[g],
//                              run.origin_y + offsets_y[g] - (sideways ? em_dip : 0));
// offsets_y_dip is downward, so it is added: a DeltaY row sits below the run's origin.
// placement = translate(origin) * rotate(turn in degrees) * scale(hscale, 1) * run.transform
const render::Matrix local = translate(origin)
                           * rotate_deg(item.turn)
                           * scale(item.hscale, 1.0f)
                           * matrix_from(item.transform);
```

`hscale` is clamped to `(0, 8]`, a non-finite one is 1. Then one `draw_glyphs` call per segment with
the segment's `face`, `em_dip`, glyphs and placements, and a `Paint` from the run's colour/gradient
(the Task 3 `Shader` helper). `stroke_text` adds, per glyph, `face->glyph_outline(em_dip, glyph,
path)`, a `save`, the same `local` translation, and a `draw_path(path, nullptr, &stroke)` -- no fill, since a
hollow run paints only its outline -- with the stroke `Paint` and a
translated width (`stroke_width_dip * sqrt(|det(local)|)`), then `restore`.
`ClipItem::texts` appends the same outlines -- positioned exactly as the fill would be -- to the clip
path before `clip_path`.

- [ ] **Step 5: Run the cases**

Run: `build-x86/Debug/ofdview_tests.exe --filter a_run_the_face_`, `--filter a_character_the_face_`,
`--filter explicit_glyph_ids_`, `--filter a_missing_embedded_`, `--filter absolute_advances_`,
`--filter a_non_finite_advance_`, `--filter an_hscale_`, `--filter a_turn_of_`, `--filter a_sideways_`,
`--filter an_hscale_on_a_mirrored_`, `--filter a_text_area_`
Expected: PASS.

- [ ] **Step 6: Run the whole suite, then commit**

`ctest` as before; expected unchanged.

```bash
git add src/ofd/text_shape.hpp src/ofd/text_shape.cpp src/ofd/paint_page.cpp \
        tests/test_text_shape.cpp tests/test_paint_page.cpp tests/fake_device.hpp CMakeLists.txt
git commit -m "feat(ofd): shaping and glyph placement are business logic, not renderer logic"
```

---

### Task 5: Direct2D becomes a `Canvas` implementation

**Files:**
- Create: `src/render/d2d_canvas.hpp`, `src/render/d2d_canvas.cpp`
- Modify: `src/render/gradient_raster.hpp`, `src/render/gradient_raster.cpp` (all four functions take
  `const Shader&`; include `render/canvas.hpp` instead of `ofd/display_list.hpp`),
  `tests/test_gradient_raster.cpp` (build a `Shader`, keep every assertion)
- Create: `src/render/d2d_device.hpp`, `src/render/d2d_device.cpp`
- Rename+rewrite: `src/render/font_provider.hpp/.cpp` -> `src/render/d2d_fonts.hpp/.cpp`
  (`class D2dFontLibrary : public render::FontLibrary`)
- Rename+rewrite: `src/render/image_cache.hpp/.cpp` -> `src/render/d2d_images.hpp/.cpp`
  (`class D2dImages : public render::Images`)
- Delete: `src/render/d2d_renderer.hpp`, `src/render/d2d_renderer.cpp`
- Modify: `src/render/d2d_backend.cpp` (draw through `paint_page`), `CMakeLists.txt`
- Test: `tests/test_d2d_canvas.cpp` (new); `tests/test_font_provider.cpp` -> `tests/test_d2d_fonts.cpp`;
  `tests/test_image_cache.cpp` -> `tests/test_d2d_images.cpp`

**Interfaces:**
- Produces `ofd::render::D2dCanvas : Canvas` (constructed from an `ID2D1RenderTarget*`, an
  `ID2D1Factory*`, a `D2dFontLibrary*` and a `D2dImages*`), `D2dDevice : Device` (a small value
  object: the three references plus `pixels_per_dip`), `D2dFontLibrary`, `D2dImages`.
- Consumes: Tasks 1-4; the Direct2D/WIC code already in the tree.

- [ ] **Step 1: Write the failing test for the canvas primitives**

`tests/test_d2d_canvas.cpp` draws through a `D2dCanvas` into the WIC target `tests/pixel.cpp` already
makes, and reads ink back:

```cpp
TEST(a_filled_path_puts_ink_where_the_points_say)          // rect (10,10)-(40,40) black: the centre is black
TEST(a_clip_path_keeps_ink_outside_its_region)             // clip to the left half, fill the whole page
TEST(save_and_restore_put_the_matrix_back)                 // concat(translate) inside save(); the ink after restore is unmoved
TEST(a_layer_at_half_alpha_blends_once)                    // two overlapping opaque rects in one save_layer(0.5)
TEST(a_glyph_run_lands_at_its_placement)                   // one glyph at (20,30) with an em of 40 has ink near (20,30)
TEST(a_gradient_shader_paints_between_its_stops)           // axial ramp black->white: the left is dark, the right is light
```

- [ ] **Step 2: Run it to make sure it fails**

Run: `build-x86/Debug/ofdview_tests.exe --filter a_filled_path_puts_ink`
Expected: build failure -- `render/d2d_canvas.hpp` does not exist.

- [ ] **Step 3: Implement `D2dCanvas`**

Move the drawing code out of `d2d_renderer.cpp` into the ten methods: `build_geometry` becomes
private helpers that append `Path` segments through `add_figures`, stroke styles and gradient brushes
stay as they are (now reading `Paint`/`Shader`), `push_clip` becomes `clip_path`, `save_layer`/
`restore_layer` become `PushLayer`/`PopLayer` with a layer stack, `draw_glyphs` sets the per-glyph
`placement * page_matrix` and issues one `DrawGlyphRun` per glyph positioned at (0,0) -- the matrix
carries the position -- and `draw_image` draws the image's `ID2D1Bitmap` into `dest`.

Run: `build-x86/Debug/ofdview_tests.exe --filter a_filled_path_puts_ink`, `--filter a_clip_path_`,
`--filter save_and_restore_`, `--filter a_layer_at_half_alpha`, `--filter a_glyph_run_lands`,
`--filter a_gradient_shader_`
Expected: PASS.

- [ ] **Step 4: Turn the font provider and the image cache into a `FontLibrary` and an `Images`**

`D2dFontLibrary`: keep `FontProvider`'s DirectWrite factory, embedded-file registration (idempotent by
name+size), font collection lookup and the fallback queries, exposed as `from_memory`/`match`/
`fallback_for`/`reset`; the `Typeface` it hands out wraps an `IDWriteFontFace` and answers
`has_glyph`/`glyph_id`/`metrics`/`advance`/`glyph_outline` (the last one via
`GetGlyphRunOutline` into a `Path`). Delete `shape()` and `ShapedRun` from this file -- Task 4 owns
them now. `D2dImages`: keep the WIC decode, the budget and the per-target `ID2D1Bitmap`; expose
`decode`/`masked`/`reset`; `masked` runs the shared `render::binary_mask` (`image_mask.hpp`) over the
masked copy and caches by (base id, mask id).

Rename the two test files and their cases' setup accordingly; every assertion stays.

Run: `build-x86/Debug/ofdview_tests.exe --filter d2d_fonts` and `--filter d2d_images`
Expected: PASS.

- [ ] **Step 5: Wire it in and delete the old renderer**

`D2dBackend` keeps its window surface and owns a `D2dFontLibrary` and a `D2dImages` (as it owns
`fonts_`/`images_` today). `paint()` becomes: build a `D2dCanvas` over the target and a `D2dDevice`
over it, `BeginDraw`/`Clear` as today, then for each page `ofd::paint_page(*page.list, device,
PagePlacement{..., page.scale})` -- the page's offset and scale now travel in the placement, so the
target's transform is no longer touched -- then catch, `EndDraw`, present, and map the status as
today. `render_page()` does the same over the WIC target with `pixels_per_dip = scale`.
Delete `d2d_renderer.{hpp,cpp}` and the `renderer_` member.

- [ ] **Step 6: Run the Direct2D half of the suite, then the whole suite**

Run: `build-x86/Debug/ofdview_tests.exe --filter render_`, `--filter a_path_`, `--filter an_image_`,
`--filter a_gradient_`, `--filter backend_`, `--filter export_`
Then: `ctest --test-dir build-x86 -C Debug --output-on-failure` (the GDI+ entry still runs the old
GDI+ renderer, which is untouched).
Expected: PASS. `render_text_hscale_narrows_the_glyph` and `render_image_*` must pass unmodified.

- [ ] **Step 7: Commit**

```bash
git add -A src/render tests CMakeLists.txt
git commit -m "refactor(render): Direct2D paints canvas primitives and knows no display list"
```

---

### Task 6: GDI+ becomes a `Canvas` implementation

**Files:**
- Create: `src/render/gdiplus/gdiplus_canvas.hpp`, `src/render/gdiplus/gdiplus_canvas.cpp`
- Create: `src/render/gdiplus/gdiplus_device.hpp`, `src/render/gdiplus/gdiplus_device.cpp`
- Rewrite: `src/render/gdiplus/gdiplus_fonts.{hpp,cpp}` (`class GdiPlusFontLibrary : FontLibrary`)
- Rewrite: `src/render/gdiplus/gdiplus_images.{hpp,cpp}` (`class GdiPlusImages : Images`)
- Delete: `src/render/gdiplus/gdiplus_renderer.hpp`, `src/render/gdiplus/gdiplus_renderer.cpp`
- Modify: `src/render/gdiplus/gdiplus_backend.cpp`, `CMakeLists.txt`
- Test: `tests/test_gdiplus_canvas.cpp` (new)

**Interfaces:**
- Produces `D2D`-parallel types: `ofd::render::GdiPlusCanvas : Canvas` (over a `Gdiplus::Graphics`
  whose transform is the page matrix, page unit `UnitPixel`), `GdiPlusDevice : Device`,
  `GdiPlusFontLibrary` (a `Typeface` over the GDI face: `GetGlyphIndicesW` for `glyph_id`,
  `GetTextExtentPoint32W`/GDI advances for `advance`, `GetGlyphOutline` for `glyph_outline`),
  `GdiPlusImages`.
- Consumes: Tasks 1-4, Task 5's shape of the work as the template.

- [ ] **Step 1: Write the failing test**

`tests/test_gdiplus_canvas.cpp`, the GDI+ mirror of Task 5's six cases, carrying
`TEST_REQUIRES_BACKEND(GdiPlus, ...)`:

```cpp
TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_fills_the_points_it_is_given)
TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_clips_to_its_region)
TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_mirrors_an_image)
TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_layers_a_group_once)
TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_places_a_glyph_run)
TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_paints_a_radial_shader)
```

- [ ] **Step 2: Run it to make sure it fails**

Run: `build-x86/Debug/ofdview_tests.exe --filter a_gdiplus_canvas_fills`
Expected: build failure -- `render/gdiplus/gdiplus_canvas.hpp` does not exist.

- [ ] **Step 3: Implement `GdiPlusCanvas`, `GdiPlusDevice`, the font library and the images**

Same moves as Task 5, using `gdiplus_renderer.cpp` as the source: `build_path` builds a
`Gdiplus::GraphicsPath` from `Path`, `invert()`/`apply_stroke_style` stay, the focal-ramp bitmap
fallback calls `render::radial_position`/`ramp_colour` over the now-normalised `Shader`, `draw_glyphs`
uses `DrawDriverString` with the placement folded into `Graphics::SetTransform` per glyph (as the
current code does for turned runs), `save_layer` keeps the `PixelFormat32bppPARGB` layer but reuses
one scratch bitmap per canvas (the `TODO.md` debt), `masked` uses the shared `binary_mask`, and the
white key moves into `GdiPlusImages::decode` as a decode-time pixel pass.

- [ ] **Step 4: Wire it in and delete the old renderer**

`GdiPlusBackend::paint` becomes the Task 5 shape: `GdiPlusCanvas` + `GdiPlusDevice` +
`ofd::paint_page` per page, with `pixels_per_dip = dpi_scale()`. Delete `gdiplus_renderer.{hpp,cpp}`.

- [ ] **Step 5: Run the GDI+ entry and the whole suite**

Run: `build-x86/Debug/ofdview_tests.exe --skip-backend direct2d --filter gdiplus_`
Then: `ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: PASS. `gdiplus_text_hscale_narrows_the_glyph`, `gdiplus_image_*` and
`gdiplus_path_*` pass unmodified.

- [ ] **Step 6: Commit**

```bash
git add -A src/render tests CMakeLists.txt
git commit -m "refactor(render): GDI+ paints canvas primitives and knows no display list"
```

---

### Task 7: The surface seam -- `begin_frame`/`end_frame`, and the layering guard

**Files:**
- Modify: `src/render/backend.hpp` (drop `Frame`, replace `paint` with `begin_frame`/`end_frame`,
  keep `render_page`), `src/render/backend.cpp` (nothing beyond comments)
- Modify: `src/render/d2d_backend.{hpp,cpp}`, `src/render/gdiplus/gdiplus_backend.{hpp,cpp}`
- Modify: `src/view/view.cpp` (`on_paint`), `src/ofd/paint_page.hpp` (where `Frame` now lives)
- Modify: `tests/test_backend.cpp` (a local `paint_frame` helper), `tests/pixel.cpp` if it needs it
- Modify: `CMakeLists.txt` (the layering check), `TODO.md`

**Interfaces:**
- Produces `render::Device* Backend::begin_frame(int width_px, int height_px, unsigned dpi,
  std::uint32_t background)` (null = nothing to present, and that is a success) and
  `std::int32_t Backend::end_frame()` (same status meaning as today's `paint`).
- Consumes: `ofd::paint_page`, `ofd::Frame`, `ofd::PagePlacement`.

- [ ] **Step 1: Write the failing test**

In `tests/test_backend.cpp`, add:

```cpp
TEST(a_frame_needs_no_surface_and_says_so_without_failing) {
  // A backend whose control has no window: begin_frame answers null, end_frame answers 0.
}

TEST(end_frame_reports_a_frame_that_was_drawn) {
  // begin_frame, paint_page one page, end_frame: 0, and the exported page shows the ink.
}

TEST(a_frame_that_ends_twice_is_not_a_crash_and_the_second_answer_is_the_surface's) {
  // end_frame after a successful pair answers the state of a surface with nothing left to present;
  // the contract is "once per begin_frame", and the backend must not be left in a broken state by
  // a caller that breaks it -- the next pair still paints.
}
```

- [ ] **Step 2: Run it to make sure it fails**

Run: `build-x86/Debug/ofdview_tests.exe --filter a_frame_needs_no_surface`
Expected: build failure -- `begin_frame` does not exist.

- [ ] **Step 3: Implement the seam in both backends**

`begin_frame` does what `paint()`'s first half does today (no window / empty client area -> null;
make the target if needed; `BeginDraw`; `Clear(background)`; return a `*Device`), and `end_frame`
does the second half (`EndDraw`, status mapping, `lost()` semantics unchanged). Each backend keeps
its own device object; `attach`/`detach`/`resize`/`recover`/`reset_document`/`render_page` keep their
signatures. The window `Device`'s `pixels_per_dip()` is `dpi_scale()`.

- [ ] **Step 4: Move the control's paint path onto it**

In `ViewCore::on_paint`, replace the `backend->paint(render::Frame{...})` call with
`render::Device* device = backend->begin_frame(w, h, dpi, options.background_argb)`, then, when it is
not null, for each collected page `ofd::paint_page(*list, *device, ofd::PagePlacement{...})` inside a
`try`, then `backend->end_frame()` unconditionally, reporting the first error it saw. `tests/pixel.cpp`
keeps using `render_page`; `tests/test_backend.cpp` gains a `paint_frame(Backend&, const Frame&)`
helper that does the three steps so its cases read as before.

- [ ] **Step 5: Add the layering check to CMake**

After the `ofdview_objects` target is defined, `file(GLOB_RECURSE render_sources ...)` over
`src/render/*.cpp/*.hpp`, skip the four whitelisted surface files, and `message(FATAL_ERROR ...)`
when a remaining file's text matches `ofd/display_list.hpp`, or when any file under `src/render/`
contains `hscale`, `CGTransform`, `mm_to_dip` or `white_is_transparent`. Say in the message which
file and which word.

- [ ] **Step 6: Run everything under both entries**

Run: `ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: PASS twice (Direct2D, GDI+), including `test_doc_api.cpp`'s
`doc_render_matches_the_control_export` -- if the `PushAxisAlignedClip` change from `TODO.md` is
still open, leave the clip implementation as it is and record that in `TODO.md` instead of fixing the
test here.

- [ ] **Step 7: Commit**

```bash
git add -A src tests CMakeLists.txt TODO.md
git commit -m "refactor(render): a frame is a device, a painter and an end -- the surface keeps the rest"
```

---

### Task 8: Cleanup, and the reservation written down

**Files:**
- Delete: any file left unreferenced by Tasks 5-7 (expect `src/render/d2d_renderer.*`,
  `src/render/gdiplus/gdiplus_renderer.*`, `src/render/font_provider.*`, `src/render/image_cache.*`)
- Modify: `README.md` (one paragraph under "Known limitations": what a new sink costs, and that PDF,
  printing, Skia and Cairo are reserved and not built), `TODO.md` (the two debts this work paid, and
  what is left), `docs/superpowers/specs/2026-12-08-canvas-render-layer-design.md` (状态: 已实施)
- Modify: `CMakeLists.txt` only if a deleted file is still listed

**Interfaces:**
- Consumes: unchanged.

- [ ] **Step 1: Confirm nothing is left**

Run: `git grep -l "D2dRenderer\|GdiPlusRenderer\|FontProvider\|ImageCache" -- src tests`
Expected: no output.

- [ ] **Step 2: Write the codebase rule where the next person will look**

In `src/render/canvas.hpp`'s header comment, one paragraph: a sink implements `Canvas` +
`FontLibrary` + `Images` and nothing OFD-shaped; `src/ofd/paint_page.cpp` is the only place a
`DisplayList` is read; the CMake check in `CMakeLists.txt` enforces it.

- [ ] **Step 3: Run the whole suite one last time**

Run: `ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: PASS under both entries, no skipped case beyond the ones tests already mark.

- [ ] **Step 4: Commit**

```bash
git add -A
git commit -m "docs(render): the canvas layer's rule, and what a future sink would cost"
```

---

## Self-review notes (checked before handing over)

- Spec §1-§9 map to Tasks 1-8; §10 (reservation) is Task 8's README paragraph; §2's anti-goal
  "no PDF/print/Cairo/Skia code" is checked by Task 8's `git grep` and by there being no such task.
- Spec §6.5's resource lifetime is Task 5/6's "backend owns the font library and the images, the
  device is a value object".
- Spec §13's masked-image and hscale parity clauses are the gates of Task 5 and Task 6.
