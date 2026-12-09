# The render layer's tidy-up -- implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Every "one thing" under `src/render` has exactly one definition, in the layer it belongs to, with no change in behaviour -- except the Direct2D software-ramp premultiplication bug, which is fixed and pinned by a pixel test.

**Architecture:** The seam vocabulary (`matrix_of`, `dash_is_usable`, `Matrix::length_scale`) moves into `canvas.hpp`; what both backends share (`kBaseDpi`, `page_pixels`, `prepare_page_export`, `copy_bitmap_rows`) into `backend.hpp`; Direct2D's HRESULT and colour helpers into a new `d2d/d2d_support.hpp`; the two image stores' LRU policy into a new header-only `image_store.hpp`; and the font candidate order into `font_style.hpp`. Each backend keeps its native lookups and its existing stopping rules.

**Tech Stack:** C++20, MSVC `/W4 /WX /permissive-`, the project's `tests/test_framework.hpp`, CTest with the suite run once per backend.

**Spec:** `docs/superpowers/specs/2026-12-09-render-tidy-design.md`

## Global Constraints

- Only `src/render/**`, `tests/**` and `docs/**` change. `src/ofd`, `src/view`, `src/doc`, `src/api`, `include` and `CMakeLists.txt`'s source lists do not.
- No new `.cpp` in the library's source list: every new file is header-only.
- `src/render` may not name `ofd/display_list.hpp` (four surface files excepted) or the OFD words the configure-time check lists (`hscale`, `CGTransform`, `mm_to_dip`, `white_is_transparent`, `embedded_font`).
- `canvas.hpp`, `fonts.hpp`, `images.hpp`, `device.hpp` stay platform-free.
- Headers use `#pragma once`.
- Behaviour is unchanged except §5.6 of the spec: error strings, failure branches, and pixels are otherwise byte-for-byte what they are today.
- Build and test, from the repo root:

```
cmake --build build-x86 --config Debug --parallel
ctest --test-dir build-x86 -C Debug --output-on-failure
```

## Review Focus

- A page matrix that is degenerate (zoom 0, NaN): `Matrix::length_scale()` answers 0, no software ramp is sampled, and no NaN reaches a bitmap. Pinned by Task 1's test and Task 5's adoption.
- A dash pattern with a zero, negative or NaN entry: both canvases still stroke solid instead of failing the draw. Pinned by Task 1's test.
- A cache whose pinned entry is also the oldest and over budget: it survives the decode, the next oldest goes, and a stale key at the tail cannot spin. Pinned by the existing eviction and pin tests in `test_d2d_images.cpp` and `test_gdiplus_image.cpp` (Task 6 must leave them green).
- A font request naming an installed family whose face cannot be created: Direct2D still stops at that family, GDI+ still walks on to the stand-in. Task 7 preserves each stopping rule.
- A software radial ramp with a translucent stop: Direct2D's pixel matches GDI+'s premultiplied blend rather than being twice as opaque. Pinned by Task 9's pixel test. The sixth input class -- `render_page` with a null bitmap, a zero scale or a NaN scale -- is pinned by Task 2's test, which asserts the exact messages.

---

### Task 1: The seam helpers

**Files:**
- Modify: `src/render/canvas.hpp` (declare), `src/render/canvas.cpp` (define)
- Test: `tests/test_canvas_path.cpp`

**Interfaces:**
- Produces:
  ```cpp
  namespace ofd::render {
  float Matrix::length_scale() const noexcept;          // sqrt(|det|), 0 when det is not finite
  Matrix matrix_of(const GlyphPlacement& placement) noexcept;
  bool dash_is_usable(std::span<const float> dash) noexcept;
  }
  ```

**As built:** both canvases also lost their file-local `matrix_of`, which the seam's same-named
declaration made ambiguous; the seam's definition answers the same six numbers.

- [ ] **Step 1: Write the failing tests**

Append to `tests/test_canvas_path.cpp` (it already has `near`, and `using ofd::render::Matrix;`):

```cpp
TEST(matrix_length_scale_is_the_lengths_scale_and_zero_when_it_has_none) {
  CHECK(near((Matrix{2, 0, 0, 3, 0, 0}).length_scale(), std::sqrt(6.0f), 1e-5f));
  CHECK(near((Matrix{0, 1, -1, 0, 0, 0}).length_scale(), 1.0f, 1e-5f));   // a quarter turn
  CHECK(near((Matrix{-1, 0, 0, 1, 0, 0}).length_scale(), 1.0f, 1e-5f));  // a mirror
  CHECK(near((Matrix{0, 0, 0, 0, 0, 0}).length_scale(), 0.0f, 1e-6f));
  CHECK(near((Matrix{std::nanf(""), 0, 0, 1, 0, 0}).length_scale(), 0.0f, 1e-6f));
}

TEST(matrix_of_copies_a_glyph_placement_into_a_matrix) {
  const ofd::render::GlyphPlacement placement{2, 3, 5, 7, 11, 13};
  const Matrix m = ofd::render::matrix_of(placement);
  CHECK(near(m.a, 2.0f, 1e-6f));
  CHECK(near(m.b, 3.0f, 1e-6f));
  CHECK(near(m.c, 5.0f, 1e-6f));
  CHECK(near(m.d, 7.0f, 1e-6f));
  CHECK(near(m.e, 11.0f, 1e-6f));
  CHECK(near(m.f, 13.0f, 1e-6f));
}

TEST(dash_is_usable_refuses_a_pattern_no_rasteriser_can_lay_down) {
  CHECK(ofd::render::dash_is_usable(std::vector<float>{}));
  CHECK(ofd::render::dash_is_usable(std::vector<float>{4.0f, 2.0f}));
  CHECK(!ofd::render::dash_is_usable(std::vector<float>{4.0f, 0.0f}));
  CHECK(!ofd::render::dash_is_usable(std::vector<float>{-1.0f}));
  CHECK(!ofd::render::dash_is_usable(std::vector<float>{std::nanf("")}));
}
```

Add `#include <vector>` to that file's includes.

- [ ] **Step 2: Run to verify it fails**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests --parallel`
Expected: compile error, `length_scale`/`matrix_of`/`dash_is_usable` are not members of `ofd::render`.

- [ ] **Step 3: Implement**

In `canvas.hpp`, beside `Matrix::determinant()`:

```cpp
// How much lengths grow under this matrix: sqrt(|det|), which is the scale of a similarity and a
// sane answer for a skew, where no single width is right anyway. It stays positive for a mirror,
// whose negative determinant is a side of the area and not a length. 0 when the determinant is not
// a finite number, which is a matrix with no length scale at all.
float length_scale() const noexcept;
```

beside `GlyphPlacement`: `Matrix matrix_of(const GlyphPlacement& placement) noexcept;` with a one-line comment that the six numbers are the same six; and beside `Paint`:

```cpp
// Whether a dash pattern is one a rasteriser can lay down: every length finite and positive. An
// empty pattern is a solid stroke, which is usable.
bool dash_is_usable(std::span<const float> dash) noexcept;
```

In `canvas.cpp`:

```cpp
float Matrix::length_scale() const noexcept {
  const float det = determinant();
  return std::isfinite(det) ? std::sqrt(std::fabs(det)) : 0.0f;
}
Matrix matrix_of(const GlyphPlacement& placement) noexcept {
  return Matrix{placement.a, placement.b, placement.c, placement.d, placement.e, placement.f};
}
bool dash_is_usable(std::span<const float> dash) noexcept {
  for (const float length : dash) {
    if (!std::isfinite(length) || length <= 0.0f) {
      return false;
    }
  }
  return true;
}
```

Add `#include <cmath>` to `canvas.cpp`. It needs nothing else: `std::span` arrives through the header, so no `<cstddef>`.

- [ ] **Step 4: Run to verify it passes**

Run: `cmake --build build-x86 --config Debug --parallel && ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 0 failures in both CTest runs, with the three new cases listed as `OK`.

- [ ] **Step 5: Commit**

```bash
git add src/render/canvas.hpp src/render/canvas.cpp tests/test_canvas_path.cpp
git commit -m "refactor(render): the seam's own helpers, one definition each"
```

---

### Task 2: What both backends share

**Files:**
- Modify: `src/render/backend.hpp`, `src/render/backend.cpp`
- Test: `tests/test_backend.cpp`

**Interfaces:**
- Produces:
  ```cpp
  namespace ofd::render {
  inline constexpr unsigned kBaseDpi = 96;
  int page_pixels(float dip, float scale) noexcept;
  bool prepare_page_export(float scale, Bitmap* out, std::string* error);
  bool copy_bitmap_rows(const std::uint8_t* source, std::ptrdiff_t source_stride, int width,
                        int height, Bitmap* out);
  }
  ```

**As built:** both backends also lost their private `kBaseDpi`, for the same reason: the header
declares it, and a second spelling of the same 96 is one too many. A follow-up commit also gave
`page_pixels` the guard the code below lacks: a product too large for an `int` is answered 1 rather
than handed to `std::lround` (spec §5.2).

- [ ] **Step 1: Write the failing tests**

Append to `tests/test_backend.cpp` (add `using ofd::render::Bitmap;` is already there):

```cpp
TEST(page_pixels_never_answers_a_page_of_no_pixels) {
  CHECK_EQ(ofd::render::page_pixels(100.0f, 1.0f), 100);
  CHECK_EQ(ofd::render::page_pixels(100.0f, 2.0f), 200);
  CHECK_EQ(ofd::render::page_pixels(0.0f, 1.0f), 1);
  CHECK_EQ(ofd::render::page_pixels(100.0f, 0.0f), 1);
  CHECK_EQ(ofd::render::page_pixels(0.4f, 1.0f), 1);   // rounds to 0, and a page needs a pixel
  CHECK_EQ(ofd::render::page_pixels(2.5f, 1.0f), 3);   // lround rounds half away from zero
}

TEST(prepare_page_export_checks_the_request_both_backends_share) {
  Bitmap out;
  out.width = 7;
  std::string error = "stale";
  CHECK(ofd::render::prepare_page_export(1.0f, &out, &error));
  CHECK_EQ(out.width, 0);
  CHECK(error.empty());

  out.width = 7;
  error = "stale";
  CHECK(!ofd::render::prepare_page_export(0.0f, &out, &error));
  CHECK_EQ(error, std::string("render_page: scale must be positive and finite"));
  CHECK_EQ(out.width, 0);

  out.width = 7;
  error.clear();
  CHECK(!ofd::render::prepare_page_export(std::nanf(""), &out, &error));
  CHECK_EQ(error, std::string("render_page: scale must be positive and finite"));

  CHECK(!ofd::render::prepare_page_export(1.0f, nullptr, nullptr));
}

TEST(copy_bitmap_rows_packs_rows_into_a_bitmap) {
  // Two rows of two BGRA pixels, with four bytes of padding after each row.
  const std::uint8_t source[] = {
      1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 0, 0,
      9, 10, 11, 12, 13, 14, 15, 16, 0, 0, 0, 0,
  };
  Bitmap out;
  REQUIRE(ofd::render::copy_bitmap_rows(source, 12, 2, 2, &out));
  CHECK_EQ(out.width, 2);
  CHECK_EQ(out.height, 2);
  CHECK_EQ(out.stride, 8);
  REQUIRE(out.pixels.size() == 16u);
  CHECK_EQ(out.pixels[0], 1);
  CHECK_EQ(out.pixels[8], 9);  // the second row starts at its own row, not after the padding

  Bitmap failed;
  CHECK(!ofd::render::copy_bitmap_rows(source, 4, 2, 2, &failed));  // stride shorter than a row
  CHECK(failed.pixels.empty());
}

TEST(the_export_error_messages_are_the_ones_the_backends_answer) {
  Bitmap out;
  std::string error;
  CHECK(!ofd::render::prepare_page_export(1.0f, nullptr, &error));
  CHECK_EQ(error, std::string("render_page: no bitmap to fill"));
  CHECK(!ofd::render::copy_bitmap_rows(nullptr, 8, 2, 2, &out));
  CHECK(out.pixels.empty());
}
```

- [ ] **Step 2: Run to verify it fails**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests --parallel`
Expected: compile error, the four names do not exist.

- [ ] **Step 3: Implement**

In `backend.hpp`, after `Bitmap`, declare the four names with the comments from spec §5.2. In `backend.cpp`, define them:

```cpp
int page_pixels(float dip, float scale) noexcept {
  const int pixels = static_cast<int>(std::lround(dip * scale));
  return pixels > 0 ? pixels : 1;
}

bool prepare_page_export(float scale, Bitmap* out, std::string* error) {
  if (error != nullptr) {
    error->clear();
  }
  if (out == nullptr) {
    if (error != nullptr) {
      *error = "render_page: no bitmap to fill";
    }
    return false;
  }
  *out = Bitmap{};
  if (!(scale > 0.0f) || !std::isfinite(scale)) {
    if (error != nullptr) {
      *error = "render_page: scale must be positive and finite";
    }
    return false;
  }
  return true;
}

bool copy_bitmap_rows(const std::uint8_t* source, std::ptrdiff_t source_stride, int width,
                      int height, Bitmap* out) {
  if (out == nullptr) {
    return false;
  }
  *out = Bitmap{};
  if (source == nullptr || width <= 0 || height <= 0) {
    return false;
  }
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4u;
  if (source_stride < static_cast<std::ptrdiff_t>(row_bytes)) {
    return false;
  }
  out->pixels.resize(row_bytes * static_cast<std::size_t>(height));
  for (int row = 0; row < height; ++row) {
    std::memcpy(out->pixels.data() + static_cast<std::size_t>(row) * row_bytes,
                source + static_cast<std::ptrdiff_t>(row) * source_stride, row_bytes);
  }
  out->width = width;
  out->height = height;
  out->stride = static_cast<int>(row_bytes);
  return true;
}
```

`kBaseDpi` is the inline constexpr in the header. Add `#include <cmath>`, `#include <cstring>`, `#include <cstddef>` to `backend.cpp`.

- [ ] **Step 4: Run to verify it passes**

Run: `cmake --build build-x86 --config Debug --parallel && ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 0 failures in both CTest runs, with the four new cases listed as `OK`.

- [ ] **Step 5: Commit**

```bash
git add src/render/backend.hpp src/render/backend.cpp tests/test_backend.cpp
git commit -m "refactor(render): the backend entry points both sinks share"
```

---

### Task 3: Direct2D's own helpers

**Files:**
- Create: `src/render/d2d/d2d_support.hpp`
- Modify: `src/render/d2d/d2d_canvas.cpp`, `src/render/d2d/d2d_backend.cpp`

**Interfaces:**
- Produces (header-only, `namespace ofd::render`): `throw_hresult`, `check`, `color_from_word`.
- Consumed by Tasks 4 and 5.

**As built:** the survey had missed two more copies, in `d2d_factory.cpp` and `d2d_fonts.cpp`, so a
follow-up commit folded those in as well; all four Direct2D translation units include the header.

- [ ] **Step 1: Create the header**

Move the three definitions verbatim out of `d2d_canvas.cpp` (they are identical in `d2d_backend.cpp`), mark them `inline`/`[[noreturn]] inline`, and keep the existing comments. The header's own comment: it is the two Direct2D translation units' shared spelling of a failed HRESULT and a packed 0xAARRGGBB colour, and nothing GDI+ may include.

- [ ] **Step 2: Delete the duplicates and include the header**

In both `d2d_canvas.cpp` and `d2d_backend.cpp`: delete their local `throw_hresult`/`check`/`color_from_word`, and add `#include "render/d2d/d2d_support.hpp"` after the matching header. Leave `status_of`, `frame_status`, `to_d2d` where they are.

- [ ] **Step 3: Build and run the suite**

Run: `cmake --build build-x86 --config Debug --parallel && ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 0 failures in both CTest runs. A pure move has no new test; the whole suite is the check that the definitions did not change.

- [ ] **Step 4: Commit**

```bash
git add src/render/d2d/d2d_support.hpp src/render/d2d/d2d_canvas.cpp src/render/d2d/d2d_backend.cpp
git commit -m "refactor(render): Direct2D's HRESULT and colour helpers, once"
```

---

### Task 4: Both backends call the shared entry points

**Files:**
- Modify: `src/render/d2d/d2d_backend.cpp`, `src/render/gdiplus/gdiplus_backend.cpp`

**Interfaces:**
- Consumes: Task 2's `kBaseDpi`, `page_pixels`, `prepare_page_export`, `copy_bitmap_rows`; Task 3's `check`.
- Produces: no new interface; the two `render_page`s now share their argument checks and row copy.

- [ ] **Step 1: Replace the local copies**

In both files:
- delete the local `constexpr unsigned kBaseDpi = 96;` and use `kBaseDpi` from `backend.hpp` (already included);
- delete the local `canvas_pixels` and call `page_pixels`;
- in `render_page`, replace the shared validation with `if (!prepare_page_export(scale, out, error)) return false;` (keep Direct2D's extra `factory_/fonts_/images_` check after it);
- replace the hand-rolled row loop with `copy_bitmap_rows`. Direct2D: `if (!copy_bitmap_rows(data, stride, width, height, out)) throw RenderError("the locked bitmap has a stride smaller than its width");`. GDI+: `const bool copied = copy_bitmap_rows(static_cast<const std::uint8_t*>(data.Scan0), data.Stride, width, height, out);` then unlock, and `if (!copied) *out = Bitmap{};`;
- write the ignored parameter as `unsigned /*dpi*/` and delete `static_cast<void>(dpi);`.

- [ ] **Step 2: Build and run the suite**

Run: `cmake --build build-x86 --config Debug --parallel && ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 0 failures in both CTest runs. `backend_render_page_*` and `gdiplus_export_empty_list_is_white` are the cases that exercise the moved code.

- [ ] **Step 3: Commit**

```bash
git add src/render/d2d/d2d_backend.cpp src/render/gdiplus/gdiplus_backend.cpp
git commit -m "refactor(render): the two render_pages share their checks and readback"
```

---

### Task 5: Both canvases call the seam helpers

**Files:**
- Modify: `src/render/d2d/d2d_canvas.cpp`, `src/render/gdiplus/gdiplus_canvas.cpp`

**Interfaces:**
- Consumes: Task 1's `matrix_of`, `dash_is_usable`, `Matrix::length_scale`.

- [ ] **Step 1: Replace the local copies**

In both files:
- delete the file-local `matrix_of` and call `ofd::render::matrix_of` (unqualified inside the namespace);
- delete the file-local `dash_is_usable` and call the seam's;
- in `fill_with_software_ramp`, replace the determinant expression with `const float device_per_dip = matrix_.length_scale();`, keeping the existing `if (!(device_per_dip > 0.0f)) return false;`.

- [ ] **Step 2: Build and run the suite**

Run: `cmake --build build-x86 --config Debug --parallel && ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 0 failures in both CTest runs. The dash and glyph cases of `test_d2d_canvas.cpp` / `test_gdiplus_canvas.cpp` and the eccentric-ramp cases of `test_backend.cpp` cover the moved expressions.

- [ ] **Step 3: Commit**

```bash
git add src/render/d2d/d2d_canvas.cpp src/render/gdiplus/gdiplus_canvas.cpp
git commit -m "refactor(render): the canvases use the seam's helpers"
```

---

### Task 6: The image stores share one cache policy

**Files:**
- Create: `src/render/image_store.hpp`
- Modify: `src/render/d2d/d2d_images.hpp`, `src/render/d2d/d2d_images.cpp`, `src/render/gdiplus/gdiplus_images.hpp`, `src/render/gdiplus/gdiplus_images.cpp`

**Interfaces:**
- Produces:
  ```cpp
  namespace ofd::render {
  inline constexpr std::uint8_t kPaperThreshold = 245;
  inline constexpr std::size_t kMaxEncodedBytes = 0xFFFFFFFFu;
  std::string image_cache_key(std::string_view resource_id, bool key_near_white,
                              std::string_view mask_key);
  template <class Picture>
  class ImageStore {
   public:
    explicit ImageStore(std::size_t budget_bytes = 64u * 1024u * 1024u) noexcept;
    std::size_t used_bytes() const noexcept;
    void reset() noexcept;
   protected:
    struct Entry {
      std::unique_ptr<Picture> picture;
      typename std::list<std::string>::iterator order;
    };
    const Picture* find(const std::string& key);
    const Picture* add(std::string key, std::unique_ptr<Picture> picture);
    template <class Fn> void for_each_picture(Fn&& fn) const;
   private:
    void evict_to_budget();
    void evict_oldest();
  };
  }
  ```
- Consumes: `Picture::bytes()` and (for Direct2D) `Picture::drop_bitmap() const`.

- [ ] **Step 1: Write the header**

Move the LRU policy from the two stores into the template, verbatim in behaviour: push-front on add, splice-to-front on hit, soft budget, never evict the pinned key or the entry just added, and `evict_oldest` pops a tail name the map no longer holds. Move `cache_key`/`kPaperThreshold`/`kMaxStreamBytes` in as the three free names above.

- [ ] **Step 2: Rewrite the two stores**

- `D2dImages`: derive from `ImageStore<D2dImage>`; delete `remember`, `evict_oldest`, `reset`, `entries_`, `lru_`, `used_bytes_`, `pinned_key_`, `budget_bytes_`; `decode`/`masked` call `find`/`add`; `reset()` overrides to call the base's and clear `current_target_`; `drop_bitmaps` becomes `for_each_picture([](const D2dImage& picture) { picture.drop_bitmap(); });`.
- `GdiPlusImages`: same derivation; delete the same members and methods; `decode`/`masked` call `find`/`add`.
- Both classes keep a `void reset() override` that calls `ImageStore::reset()` -- the base's `reset` is not virtual and would otherwise not override `Images::reset`; Direct2D's also clears `current_target_`.
- Both use `image_cache_key`, `kPaperThreshold`, `kMaxEncodedBytes`.

- [ ] **Step 3: Build and run the suite**

Run: `cmake --build build-x86 --config Debug --parallel && ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 0 failures in both CTest runs. `d2d_images_evicts_over_budget`, `d2d_images_keeps_the_picture_its_mask_is_decoded_against`, `gdiplus_image_cache_evicts_over_budget`, `gdiplus_image_cache_keeps_the_picture_its_mask_is_decoded_against` and `gdiplus_image_cache_evicts_the_least_recently_used` are the policy's tests.

- [ ] **Step 4: Commit**

```bash
git add src/render/image_store.hpp src/render/d2d/d2d_images.hpp src/render/d2d/d2d_images.cpp \
        src/render/gdiplus/gdiplus_images.hpp src/render/gdiplus/gdiplus_images.cpp
git commit -m "refactor(render): one cache policy for the two picture stores"
```

---

### Task 7: One font candidate order

**Files:**
- Modify: `src/render/font_style.hpp`, `src/render/font_style.cpp`
- Modify: `src/render/d2d/d2d_fonts.cpp` (`Provider::named_face`)
- Modify: `src/render/gdiplus/gdiplus_fonts.cpp` (`match`, `fallback_for`)
- Test: `tests/test_d2d_fonts.cpp`

**Interfaces:**
- Produces:
  ```cpp
  namespace ofd::render {
  std::vector<std::string> style_candidates(std::string_view requested, bool fixed_width,
                                            bool serif);
  }
  ```

- [ ] **Step 1: Write the failing test**

Append to `tests/test_d2d_fonts.cpp`, beside `font_style_stand_in_reads_the_style_a_name_declares` (`#include <vector>` is already there):

```cpp
TEST(style_candidates_names_the_family_then_the_stand_in_then_the_shape) {
  using ofd::render::style_candidates;
  CHECK(style_candidates("", false, false).empty());

  const std::vector<std::string> song =
      style_candidates("\xE5\xAE\x8B\xE4\xBD\x93", false, false);  // 宋体
  REQUIRE(song.size() == 2);
  CHECK_EQ(song[0], std::string("\xE5\xAE\x8B\xE4\xBD\x93"));
  CHECK_EQ(song[1], std::string("SimSun"));

  // Fixed width wins over serif, and a substitute that names the family itself is not repeated.
  const std::vector<std::string> fixed = style_candidates("Arial", true, true);
  REQUIRE(fixed.size() == 4);
  CHECK_EQ(fixed[0], std::string("Arial"));
  CHECK_EQ(fixed[1], std::string("Consolas"));
  CHECK_EQ(fixed[2], std::string("Courier New"));
  CHECK_EQ(fixed[3], std::string("Lucida Console"));
}
```

- [ ] **Step 2: Run to verify it fails**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests --parallel`
Expected: compile error, `style_candidates` is not a member of `ofd::render`.

- [ ] **Step 3: Implement and adopt**

In `font_style.cpp`, implement with `style_stand_in` and `style_substitutes`, skipping an empty requested name and skipping a duplicate of a name already listed. In `d2d_fonts.cpp`'s `Provider::named_face`, keep the embedded-file lookup on the requested family exactly where it is, then replace the three installed-family blocks with:

```cpp
for (const std::string& candidate : style_candidates(family, fixed_width, serif)) {
  if (!family_in(system_.Get(), candidate)) {
    continue;
  }
  answer.face = find_face(system_.Get(), candidate, weight, italic);
  if (answer.face != nullptr) {
    answer.family = candidate;
  }
  return answer;  // the first installed family answers, face or no face, as before
}
```

In `gdiplus_fonts.cpp`, `match` keeps its embedded lookup first, then loops `style_candidates` calling `installed_face(widen(candidate), style)` and returns the first non-null; `fallback_for` starts its candidate vector from `style_candidates` and appends `kFallbackFamilies` as it does today.

- [ ] **Step 4: Run to verify it passes**

Run: `cmake --build build-x86 --config Debug --parallel && ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 0 failures in both CTest runs. The installed-family tests in `test_d2d_fonts.cpp` and `test_gdiplus_text.cpp` are the regression check for the two stopping rules.

- [ ] **Step 5: Commit**

```bash
git add src/render/font_style.hpp src/render/font_style.cpp src/render/d2d/d2d_fonts.cpp \
        src/render/gdiplus/gdiplus_fonts.cpp tests/test_d2d_fonts.cpp
git commit -m "refactor(render): the font candidate order, one list"
```

---

### Task 8: `rasterise_ramp` samples the page it is given

**Files:**
- Modify: `src/render/gradient_raster.hpp`, `src/render/gradient_raster.cpp`
- Modify: `src/render/d2d/d2d_canvas.cpp`, `src/render/gdiplus/gdiplus_canvas.cpp`
- Test: `tests/test_gradient_raster.cpp`

**Interfaces:**
- Produces: `bool rasterise_ramp(const Shader& ramp, const RampBounds& bounds, float scale, int& width, int& height, std::vector<std::uint32_t>& pixels);` (the `to_page` parameter is gone).
- Consumes: Task 5's `Matrix::length_scale`.

**As built:** the test was strengthened after review -- the bounds are offset, `{10, 5, 40, 20}`,
and the capped ramp's height is checked too (`CHECK_EQ(height, 6)`) -- because the original bounds
sat at the page origin and its cap case pinned only the width, so a sampler that dropped the origin
or the scale still passed.

- [ ] **Step 1: Write the failing test**

Append to `tests/test_gradient_raster.cpp` (it already has `using ofd::render::radial_position;` and `ramp_colour`):

```cpp
TEST(rasterise_ramp_samples_its_bounds_at_the_scale_it_is_given) {
  Shader ramp;
  ramp.kind = Shader::Kind::Radial;
  ramp.x0 = 20.0f;
  ramp.y0 = 20.0f;
  ramp.x1 = 20.0f;
  ramp.y1 = 20.0f;
  ramp.r0 = 0.0f;
  ramp.r1 = 10.0f;
  ramp.stops.push_back(ofd::render::GradientStop{0.0f, 0xFF000000u});
  ramp.stops.push_back(ofd::render::GradientStop{1.0f, 0xFFFFFFFFu});

  const ofd::render::RampBounds bounds{0.0f, 0.0f, 40.0f, 20.0f};
  int width = 0;
  int height = 0;
  std::vector<std::uint32_t> pixels;
  REQUIRE(ofd::render::rasterise_ramp(ramp, bounds, 2.0f, width, height, pixels));
  CHECK_EQ(width, 80);
  CHECK_EQ(height, 40);
  REQUIRE(pixels.size() == 3200u);
  // The first sample is the ramp at the centre of the first source pixel.
  CHECK_EQ(pixels.front(), ofd::render::ramp_colour(ramp, ofd::render::radial_position(ramp, 0.25f, 0.25f)));

  // A ramp wider than the cap is sampled at the cap, so a wrongly written boundary cannot cost a
  // gigabyte of pixels.
  const ofd::render::RampBounds wide{0.0f, 0.0f, 4000.0f, 10.0f};
  REQUIRE(ofd::render::rasterise_ramp(ramp, wide, 8.0f, width, height, pixels));
  CHECK_EQ(width, ofd::render::kMaxSideRamp);

  const ofd::render::RampBounds empty{0.0f, 0.0f, 0.0f, 20.0f};
  CHECK(!ofd::render::rasterise_ramp(ramp, empty, 2.0f, width, height, pixels));
}
```

- [ ] **Step 2: Run to verify it fails**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests --parallel`
Expected: compile error, no overload of `rasterise_ramp` takes six arguments.

- [ ] **Step 3: Implement and adopt**

In `gradient_raster.cpp`, remove the `to_page` parameter and the two transform lines: the sample point is `bounds.x + ...`, `bounds.y + ...` already in page DIP, which is the space the shader is written in. Update the header's comment to say so. In both canvases, drop the identity `to_page[6]` array and call `rasterise_ramp(ramp, bounds, device_per_dip, width, height, pixels)`.

- [ ] **Step 4: Run to verify it passes**

Run: `cmake --build build-x86 --config Debug --parallel && ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 0 failures in both CTest runs, including the eccentric-ramp pixel cases in `test_backend.cpp` and `test_gdiplus_canvas.cpp`.

- [ ] **Step 5: Commit**

```bash
git add src/render/gradient_raster.hpp src/render/gradient_raster.cpp \
        src/render/d2d/d2d_canvas.cpp src/render/gdiplus/gdiplus_canvas.cpp \
        tests/test_gradient_raster.cpp
git commit -m "refactor(render): a ramp is sampled in the page's own space"
```

---

### Task 9: A software ramp is premultiplied before Direct2D sees it

**Files:**
- Modify: `src/render/d2d/d2d_canvas.cpp` (`fill_with_software_ramp`)
- Test: `tests/test_d2d_canvas.cpp`

**Interfaces:**
- Consumes: the existing `rasterise_ramp`; no new name.

- [ ] **Step 1: Write the failing test**

Append to `tests/test_d2d_canvas.cpp` (it has `drawn`, `rect_path`, `close_to`, and `TEST_REQUIRES_BACKEND`):

```cpp
TEST_REQUIRES_BACKEND(Direct2D, a_software_ramp_lays_its_colour_down_at_its_alpha) {
  // A focal (eccentric) radial ramp is the one both backends compute in software. Every stop here is
  // the same half-transparent colour, so whatever the sampler answers the pixel must be that colour
  // at 0x80 over white. 0x80C86432 is A=128, R=200, G=100, B=50: at half alpha over white the blue
  // channel is 50*0.502 + 127 = 152. An unmultiplied upload -- which Direct2D reads as already
  // premultiplied -- lays the plain colour down and answers 50 + 127 = 177.
  Shader ramp;
  ramp.kind = Shader::Kind::Radial;
  ramp.x0 = 40.0f;
  ramp.y0 = 60.0f;
  ramp.x1 = 100.0f;
  ramp.y1 = 60.0f;
  ramp.r0 = 10.0f;
  ramp.r1 = 40.0f;
  ramp.stops.push_back(ofd::render::GradientStop{0.0f, 0x80C86432u});
  ramp.stops.push_back(ofd::render::GradientStop{1.0f, 0x80C86432u});
  Paint fill;
  fill.shader = ramp;
  const ofd::test::Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.draw_path(rect_path(30, 30, 130, 90), &fill, nullptr);
  });
  const std::uint8_t* const pixel = bitmap.at(80, 60);
  REQUIRE(pixel != nullptr);
  CHECK(close_to(pixel[0], 152, 2));  // blue
  CHECK(close_to(pixel[1], 177, 2));  // green
  CHECK(close_to(pixel[2], 227, 2));  // red
}
```

- [ ] **Step 2: Run to verify it fails**

Run: `cmake --build build-x86 --config Debug --parallel && build-x86/Debug/ofdview_tests.exe`
Expected: FAIL, blue reads about 177 instead of 152 (red about 255 instead of 227).

- [ ] **Step 3: Implement**

In `D2dCanvas::fill_with_software_ramp`, after `rasterise_ramp` succeeds and before `CreateBitmap`:

```cpp
// The samples are 0xAARRGGBB with straight alpha -- the seam's own order -- and the bitmap is
// declared premultiplied because that is the one Direct2D blends. Premultiply them here, as the
// GDI+ canvas does, so a translucent ramp is the same picture on both backends.
for (std::uint32_t& word : pixels) {
  const std::uint32_t alpha = word >> 24;
  if (alpha == 0xFFu) {
    continue;
  }
  const auto blend = [alpha](std::uint32_t channel) {
    return (channel * alpha + 127u) / 255u;
  };
  word = (alpha << 24) | (blend((word >> 16) & 0xFFu) << 16) |
         (blend((word >> 8) & 0xFFu) << 8) | blend(word & 0xFFu);
}
```

- [ ] **Step 4: Run to verify it passes**

Run: `cmake --build build-x86 --config Debug --parallel && ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 0 failures in both CTest runs; the new case is `OK` and the GDI+ round is unchanged.

- [ ] **Step 5: Commit**

```bash
git add src/render/d2d/d2d_canvas.cpp tests/test_d2d_canvas.cpp
git commit -m "fix(render): a software ramp reaches Direct2D premultiplied"
```

---

### Task 10: The leftover tidying

**Files:**
- Modify: `src/render/image_mask.cpp` (`row_step` into the anonymous namespace), `src/render/gradient_raster.hpp`, `src/render/image_mask.hpp` (`#pragma once`), `src/render/backend.cpp` (include order)

- [ ] **Step 1: Make `row_step` internal**

Move `row_step` from `namespace ofd::render` into the file's anonymous namespace above it, keeping its comment. It has no declaration in a header, so nothing else can name it.

- [ ] **Step 2: One include-guard style**

Replace `#ifndef OFDVIEW_RENDER_GRADIENT_RASTER_HPP / #define ... / #endif` in `gradient_raster.hpp` and `#ifndef OFDVIEW_RENDER_IMAGE_MASK_HPP / ...` in `image_mask.hpp` with `#pragma once`, keeping the leading comment above it.

- [ ] **Step 3: Include order**

In `backend.cpp`, sort the project includes alphabetically, which puts `"ofdview/ofd_status.h"` before the `"render/..."` ones.

- [ ] **Step 4: Build and run the suite**

Run: `cmake --build build-x86 --config Debug --parallel && ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 0 failures in both CTest runs.

- [ ] **Step 5: Commit**

```bash
git add src/render/image_mask.cpp src/render/gradient_raster.hpp src/render/image_mask.hpp src/render/backend.cpp
git commit -m "refactor(render): the last of the housekeeping"
```

---

### Task 11: The record

**Files:**
- Modify: `docs/superpowers/specs/2026-12-09-render-tidy-design.md` (status line)
- Modify: `TODO.md` only if a line already there no longer holds (the two performance debts still hold, so this task normally changes no entry)

- [ ] **Step 1: Mark the design implemented**

Change the status line to `状态：已实施（2026-12-09）` and add the commit range below it.

- [ ] **Step 2: Verify nothing outside the agreed surface moved**

Run: `git diff --stat <first-commit>^..HEAD`
Expected: only `src/render/**`, `tests/**`, `docs/**`.

- [ ] **Step 3: Commit**

```bash
git add docs/superpowers/specs/2026-12-09-render-tidy-design.md
git commit -m "docs(render): the tidy-up is implemented"
```
