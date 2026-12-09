# TODO Batch One Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Close the four self-contained entries of `TODO.md` that need no design decision beyond
the one already made: the XP subsystem-version guard, the `begin_frame` surface rebuild, the
producer-less `ofd::Frame`, and a test for the PNG's `pHYs` chunk.

**Architecture:** Three of the four are test-only (§1, §4) or a deletion (§3); only §2 changes
product code, in the two backends' `begin_frame`. Each backend already owns the pieces the fix
needs — `D2dBackend::make_target()` releases the old target before building, `GdiPlusBackend::
rebuild_surface()` rebuilds at the recorded size — so the change is a size comparison in front of
the existing build call, not new machinery.

**Tech Stack:** C++20, MSVC `/W4 /WX /permissive-`, CMake preset `vs2026-x86`, Direct2D 1.0 and
GDI+, CTest (two entries: `ofdview_tests_direct2d`, `ofdview_tests_gdiplus`), WIC for PNG output,
YY-Thunks for the XP image headers.

**Spec:** `docs/superpowers/specs/2026-12-09-todo-batch-one-design.md`

## Global Constraints

- C++20, `/W4 /WX /permissive-`, `/utf-8`; no new warnings.
- Both CTest entries must pass: `ctest --test-dir build-x86 -C Debug --output-on-failure`.
- Build: `cmake --build build-x86 --config Debug --parallel`. (A *new* build directory needs
  `-- -r` on its first build, or YY-Thunks is not restored and the import tests fail; `build-x86`
  already exists, so no `-r` is needed.)
- Behaviour, pixels and error strings stay byte-identical except where a task's own test says
  otherwise. Task 2 changes exactly one behaviour on purpose: a frame at a new size is now painted
  into a surface of that size.
- No public header (`include/ofdview/*`) changes, no C ABI change, no new dependency.
- Product code carries no test-only knowledge beyond the `*_for_testing()` hooks that already
  exist; Task 2 adds none (it uses `target_for_testing()` and `surface_bitmap_for_testing()`).
- Comments are prose that says what the code promises and why, in the voice of the surrounding
  file; no ticket numbers, no "TODO", no restating the code.
- One commit per task; the message form of the repository (`fix(render): …`, `test(export): …`).

## Review Focus

Inputs and conditions the spec implies but no step of its own covers; each is pinned by a test in
the task named.

1. A frame that *grows* (320×240 → 400×300) must rebuild — the size the fix compares is the
   frame's, not the surface's. Task 2.
2. A frame that *shrinks* (400×300 → 200×150) must rebuild too; a comparison written as `>` would
   pass a grow-only test. Task 2.
3. `begin_frame(0, 0)` after a standing surface: the early return leaves the surface alone, and the
   next real frame must still rebuild it. Task 2.
4. A density that does not divide by 0.0254 exactly: 96 DPI truncates to 3779 px/m, where a
   writer that rounded would say 3780 — the case still tells the two apart. Task 4.
5. A PNG written for a bitmap at the default 96 DPI must still carry `pHYs`; the writer asks WIC
   for the resolution every time. Task 4.

---

### Task 1: The image headers ask Windows XP

**Files:**
- Modify: `tests/test_no_d3d_imports.cpp` (helper beside `imported_names()`; test at the end)

**Interfaces:**
- Consumes: `read_file()`, `load_at<T>()`, `current_executable()` — all already in that file's
  anonymous namespace.
- Produces: nothing other tasks use.

- [ ] **Step 1: Write the helper and the failing-to-exist test**

Add after `imported_names()`'s definition, inside the same anonymous namespace:

```cpp
// The version the loader reads before it maps the image. YY-Thunks writes it from
// `WindowsTargetPlatformMinVersion`, so a property changed -- or a thunks package that guesses
// differently -- leaves every import test green and the DLL unloadable on XP, which is the one
// thing the import tables cannot show.
std::pair<WORD, WORD> subsystem_version(const std::filesystem::path& image) {
  const Bytes bytes = read_file(image);
  const IMAGE_DOS_HEADER dos = load_at<IMAGE_DOS_HEADER>(bytes, 0);
  if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) {
    throw std::runtime_error(image.string() + " is not a PE image");
  }
  const std::size_t nt = static_cast<std::size_t>(dos.e_lfanew);
  if (load_at<DWORD>(bytes, nt) != IMAGE_NT_SIGNATURE) {
    throw std::runtime_error(image.string() + " has no NT headers");
  }
  const std::size_t optional = nt + 4 + sizeof(IMAGE_FILE_HEADER);
  const WORD magic = load_at<WORD>(bytes, optional);
  if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    const IMAGE_OPTIONAL_HEADER64 header = load_at<IMAGE_OPTIONAL_HEADER64>(bytes, optional);
    return {header.MajorSubsystemVersion, header.MinorSubsystemVersion};
  }
  if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
    const IMAGE_OPTIONAL_HEADER32 header = load_at<IMAGE_OPTIONAL_HEADER32>(bytes, optional);
    return {header.MajorSubsystemVersion, header.MinorSubsystemVersion};
  }
  throw std::runtime_error(image.string() + " is not a PE32 or PE32+ image");
}
```

and, as the last test in the file:

```cpp
// Every image a host can deploy asks for 5.01 and no newer system, which is what makes it start
// on XP at all: the thunks above make the entry points exist, and this is the number the loader
// checks before it runs any of them.
TEST(the_images_ask_windows_xp) {
  std::vector<std::filesystem::path> images{current_executable()};
  const std::filesystem::path beside = current_executable().parent_path();
  if (std::filesystem::exists(beside / "ofdview_demo.exe")) {
    images.push_back(beside / "ofdview_demo.exe");
  }
  if (std::filesystem::exists(beside / "ofdview.dll")) {
    images.push_back(beside / "ofdview.dll");
  }
  REQUIRE(!images.empty());
  for (const std::filesystem::path& image : images) {
    const std::pair<WORD, WORD> version = subsystem_version(image);
    CHECK_EQ(version.first, WORD{5});
    CHECK_EQ(version.second, WORD{1});
  }
}
```

Add `#include <utility>` if `std::pair` is not already reachable.

- [ ] **Step 2: Build and run it**

```bash
cmake --build build-x86 --config Debug --parallel
./build-x86/Debug/ofdview_tests.exe --filter the_images_ask_windows_xp
```

Expected: PASS, 1 test, 0 failures. This guard is written green — the three images are 5.01 today.

- [ ] **Step 3: Prove the guard has teeth (mutation, local only, not committed)**

```bash
# 1. A global MSBuild property outranks every .props assignment, so the file need not change:
cmake --build build-x86 --config Debug --parallel -- -p:WindowsTargetPlatformMinVersion=6.2
# 2. The images now say 6.00 -- a 6.2 request links as 6.00, not 6.02:
./build-x86/Debug/ofdview_tests.exe --filter the_images_ask_windows_xp
# 3. Rebuild without the switch to restore 5.01, and re-run: PASS.
```

Expected: FAIL on `version.first == 5` — the linker writes 6.00, which is what a 6.2 request
becomes. `Directory.Build.props` is never edited, so `git diff` stays empty for it; the last build
above drops the property and the re-run passes. Record both runs' output lines in the task report.

- [ ] **Step 4: Full suite, then commit**

```bash
ctest --test-dir build-x86 -C Debug --output-on-failure
git add tests/test_no_d3d_imports.cpp
git commit -m "test(build): the image headers ask Windows XP for 5.01"
```

---

### Task 2: `begin_frame` rebuilds a surface of another size

**Files:**
- Modify: `src/render/d2d/d2d_backend.cpp` (`begin_frame`, around line 155)
- Modify: `src/render/gdiplus/gdiplus_backend.cpp` (`begin_frame`, around line 169)
- Modify: `src/render/backend.hpp` (`begin_frame`'s contract comment)
- Test: `tests/test_backend.cpp` (Direct2D case, beside `backend_attach_with_empty_client_is_not_a_failure`)
- Test: `tests/test_gdiplus_path.cpp` (GDI+ case, beside `gdiplus_paint_scales_the_page_by_the_window_dpi`)

**Interfaces:**
- Consumes: `D2dBackend::release_target()` + `make_target()` (private), `GdiPlusBackend::rebuild_surface()`
  (private), the existing hooks `D2dBackend::target_for_testing()` (`ID2D1HwndRenderTarget*`) and
  `GdiPlusBackend::surface_bitmap_for_testing(ofd::render::Bitmap*)`.
- Produces: no signature changes. `begin_frame` now guarantees: the surface it paints into is
  `width_px` by `height_px`.

- [ ] **Step 1: Write the two failing tests**

In `tests/test_backend.cpp`, after `backend_attach_with_empty_client_is_not_a_failure`:

```cpp
TEST_REQUIRES_BACKEND(Direct2D, backend_begin_frame_rebuilds_a_surface_of_another_size) {
  // The control resizes on WM_SIZE, but begin_frame is the call that owns the frame's surface, and
  // a surface at the old size presents a clipped picture as a success. Each frame is asked for at
  // the size it will present.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  D2dBackend backend;
  REQUIRE(backend.attach(host.get(), 320, 240, 96));

  const DisplayList list = ink_page();
  PagePlacement placement;
  const Frame frame = one_page_frame(list, &placement);
  CHECK_EQ(paint_frame(backend, frame, 320, 240), S_OK);
  REQUIRE(backend.target_for_testing() != nullptr);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().width, 320u);

  // A frame that grows, asked for without resize(): the surface follows the frame.
  CHECK_EQ(paint_frame(backend, frame, 400, 300), S_OK);
  REQUIRE(backend.target_for_testing() != nullptr);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().width, 400u);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().height, 300u);

  // And one that shrinks: a comparison written only as "bigger" would pass the check above.
  CHECK_EQ(paint_frame(backend, frame, 200, 150), S_OK);
  REQUIRE(backend.target_for_testing() != nullptr);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().width, 200u);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().height, 150u);

  // An empty client area is not a frame, and it must not leave a smaller surface behind for the
  // next one: a 0 x 0 client area answers null and the surface it left is still the last real one.
  const Frame empty_host_frame{std::span<const PagePlacement>(), 0xFFFFFFFFu};
  CHECK_EQ(paint_frame(backend, empty_host_frame, 0, 0), S_OK);
  CHECK_EQ(paint_frame(backend, frame, 640, 480), S_OK);
  REQUIRE(backend.target_for_testing() != nullptr);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().width, 640u);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().height, 480u);
}
```

Delete the two unused locals (`placed` above is not needed — keep only what the test uses; the
empty-host frame needs no placement).

In `tests/test_gdiplus_path.cpp`, after `gdiplus_paint_scales_the_page_by_the_window_dpi`:

```cpp
TEST(gdiplus_begin_frame_rebuilds_a_surface_of_another_size) {
  // The same contract on the other backend: the surface a frame paints into is the frame's size,
  // however the caller got there. GDI+ stretches the old surface into the new client rectangle at
  // end_frame(), so a stale one is a page drawn at the wrong scale rather than a clipped one.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  DisplayList page = canvas();
  page.items.push_back(filled_rect(0, 0, 10, 10, kRed));
  const PagePlacement placed{&page, 0.0f, 0.0f, 1.0f};
  const Frame frame{std::span<const PagePlacement>(&placed, 1), kGreen};

  GdiPlusBackend backend;
  REQUIRE(backend.attach(host.get(), 200, 150, 96));
  CHECK_EQ(paint_frame(backend, frame, 200, 150, 96), 0);

  CHECK_EQ(paint_frame(backend, frame, 320, 240, 96), 0);
  ofd::render::Bitmap surface;
  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  CHECK_EQ(surface.width, 320);
  CHECK_EQ(surface.height, 240);

  CHECK_EQ(paint_frame(backend, frame, 96, 80, 96), 0);
  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  CHECK_EQ(surface.width, 96);
  CHECK_EQ(surface.height, 80);
}
```

- [ ] **Step 2: Run both to verify they fail**

```bash
cmake --build build-x86 --config Debug --parallel
./build-x86/Debug/ofdview_tests.exe --filter begin_frame_rebuilds
```

Expected: both FAIL on the second size (the surface still reports the first one). Note in the report
which assertion failed first for each.

- [ ] **Step 3: Fix the Direct2D backend**

In `D2dBackend::begin_frame`, between recording the size/DPI and `if (!target_ && !make_target())`:

```cpp
  // A surface standing at another size is the one this frame would paint into, and a frame
  // painted into it is clipped by the presentation that follows. It goes before the frame begins:
  // making the target again is what a first frame does, and a failure is the same failure.
  if (target_ != nullptr) {
    const D2D1_SIZE_U current = target_->GetPixelSize();
    if (current.width != static_cast<UINT32>(width_) ||
        current.height != static_cast<UINT32>(height_)) {
      release_target();
    }
  }
```

`make_target()` already releases first, so nothing else changes; the existing
`if (!target_ && !make_target())` branch now covers the rebuilt case and keeps its failure path.

- [ ] **Step 4: Fix the GDI+ backend**

In `GdiPlusBackend::begin_frame`, replace the `if (surface_ == nullptr) { … }` block with:

```cpp
  // The surface a frame paints into is the frame's size: one standing at another size is rebuilt
  // rather than stretched into the new client rectangle by end_frame(). An empty buffer is a
  // surface that was never made, so it is rebuilt too.
  const bool wrong_size =
      surface_ != nullptr && surface_->backbuffer != nullptr &&
      (surface_->backbuffer->GetWidth() != static_cast<UINT>(width_) ||
       surface_->backbuffer->GetHeight() != static_cast<UINT>(height_));
  if (surface_ == nullptr || wrong_size) {
    // A surface GDI+ would not make on the way in is tried again here, the way any other failed
    // build is: a failed frame, never a blank one presented as success.
    rebuild_surface();
    if (surface_ == nullptr) {
      frame_failure_ = status_of(Gdiplus::GenericError);
      return nullptr;
    }
  }
```

- [ ] **Step 5: State the contract**

In `src/render/backend.hpp`, in `begin_frame`'s comment, after the sentence about the client area,
add:

```
  // The surface it paints into is `width_px` by `height_px`: one standing at another size is
  // rebuilt for this frame, so what end_frame() presents is the frame's own size and never the
  // previous one scaled or clipped.
```

- [ ] **Step 6: Run the two tests, then the full suite**

```bash
cmake --build build-x86 --config Debug --parallel
./build-x86/Debug/ofdview_tests.exe --filter begin_frame_rebuilds
ctest --test-dir build-x86 -C Debug --output-on-failure
```

Expected: both PASS; `100% tests passed out of 2`.

- [ ] **Step 7: Commit**

```bash
git add src/render/d2d/d2d_backend.cpp src/render/gdiplus/gdiplus_backend.cpp \
        src/render/backend.hpp tests/test_backend.cpp tests/test_gdiplus_path.cpp
git commit -m "fix(render): begin_frame rebuilds a surface of another size"
```

---

### Task 3: `ofd::Frame` moves to where its only callers are

**Files:**
- Create: `tests/frame.hpp`
- Modify: `src/ofd/paint_page.hpp` (delete the struct, its comment block, and `#include <span>`)
- Modify: `tests/test_backend.cpp` (`#include "frame.hpp"`, `using ofd::test::Frame`)
- Modify: `tests/test_gdiplus_path.cpp` (same two lines)

**Interfaces:**
- Produces: `ofd::test::Frame` in `tests/frame.hpp`, field-for-field the struct being deleted
  (`std::span<const PagePlacement> pages; std::uint32_t background_bgra{0xFFFFFFFFu};`), so no test
  body changes.
- Consumes: `ofd::PagePlacement` from `ofd/paint_page.hpp`.

- [ ] **Step 1: Create `tests/frame.hpp`**

```cpp
#pragma once

// One frame as the tests hand it to a backend: the pages to paint, in paint order, and the colour
// behind them. It lives here because the tests are its only users -- the control builds a
// vector<PagePlacement> and calls begin_frame()/paint_page() directly, and the export builds one
// page -- so a production header that declared it would be a shape no production code fills.

#include <cstdint>
#include <span>

#include "ofd/paint_page.hpp"

namespace ofd::test {

struct Frame {
  std::span<const PagePlacement> pages;
  // 0xAARRGGBB, the order the display list carries, which is B,G,R,A once it is a pixel in the
  // surface. Opaque white by default.
  std::uint32_t background_bgra{0xFFFFFFFFu};
};

}  // namespace ofd::test
```

- [ ] **Step 2: Delete the production struct**

In `src/ofd/paint_page.hpp`, remove the `Frame` comment block and struct (from `// One frame: the
pages to paint…` through the closing `};`), and delete `#include <span>` — nothing else in the
header uses it (check `PagePlacement` and `paint_page` before deleting; if a span survives, keep the
include).

- [ ] **Step 3: Point the two test files at it**

In `tests/test_backend.cpp` and `tests/test_gdiplus_path.cpp`: replace `using ofd::Frame;` with
`using ofd::test::Frame;` and add `#include "frame.hpp"` to the include block, alphabetically among
the quoted includes. No other line changes.

- [ ] **Step 4: Build; the suite must be green with no test edited**

```bash
cmake --build build-x86 --config Debug --parallel
ctest --test-dir build-x86 -C Debug --output-on-failure
```

Expected: `100% tests passed out of 2`, and `git diff --stat` shows no test bodies touched:
`tests/test_backend.cpp` and `tests/test_gdiplus_path.cpp` changed by two lines each.

- [ ] **Step 5: Commit**

```bash
git add src/ofd/paint_page.hpp tests/frame.hpp tests/test_backend.cpp tests/test_gdiplus_path.cpp
git commit -m "refactor(ofd): a frame the tests own lives with the tests"
```

---

### Task 4: The exported PNG carries the density as `pHYs`

**Files:**
- Test: `tests/test_export.cpp` (a temporary-PNG RAII beside `TemporaryPackage`; the test after
  `cpp_wrapper_exception_on_bad_path`)

**Interfaces:**
- Consumes: `ofd::detail::write_png(const wchar_t*, const ofd_bitmap&)` from
  `ofdview/ofdview.hpp` (already included), `ofd_view_render_to_bitmap`, the file's own `View`
  (pinned DPI), `TemporaryPackage`, `ofd::test::make_minimal_ofd`.
- Produces: nothing other tasks use.

- [ ] **Step 1: Write the failing-by-absence test**

Beside `TemporaryPackage`, add:

```cpp
// A PNG written where the test can read it back, removed again when the test ends.
class TemporaryPng {
 public:
  TemporaryPng() {
    static int counter = 0;
    std::error_code error;
    path_ = std::filesystem::temp_directory_path(error) /
            ("ofdview_export_" + std::to_string(::GetCurrentProcessId()) + "_" +
             std::to_string(++counter) + ".png");
    wide_path_ = path_.wstring();
  }

  ~TemporaryPng() {
    std::error_code error;
    std::filesystem::remove(path_, error);
  }

  TemporaryPng(const TemporaryPng&) = delete;
  TemporaryPng& operator=(const TemporaryPng&) = delete;

  const wchar_t* path() const noexcept { return wide_path_.c_str(); }

  // The `pHYs` chunk's nine bytes -- pixels per metre in each direction, then 1 for the metre
  // unit -- or nothing when the file has no such chunk.
  std::optional<std::array<std::uint32_t, 3>> phys() const {
    std::ifstream file(path_, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(file)),
                            std::istreambuf_iterator<char>());
    static constexpr unsigned char kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (bytes.size() < 8 || std::memcmp(bytes.data(), kSignature, 8) != 0) {
      return std::nullopt;
    }
    const auto read_be32 = [&bytes](std::size_t at) {
      return (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at])) << 24) |
             (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 1])) << 16) |
             (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 2])) << 8) |
             static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 3]));
    };
    std::size_t at = 8;
    while (at + 12 <= bytes.size()) {
      const std::uint32_t length = read_be32(at);
      const std::string type(bytes.data() + at + 4, 4);
      if (type == "pHYs") {
        if (length < 9 || at + 8 + 9 > bytes.size()) {
          return std::nullopt;
        }
        return std::array<std::uint32_t, 3>{
            read_be32(at + 8), read_be32(at + 12),
            static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 16]))};
      }
      if (type == "IEND") {
        return std::nullopt;
      }
      at += 12 + length;  // length, type, data, CRC
    }
    return std::nullopt;
  }

 private:
  std::filesystem::path path_;
  std::wstring wide_path_;
};
```

Plus `#include <array>`, `<optional>`, `<iterator>` in the file's include block.

The test:

```cpp
TEST(export_png_carries_the_density_as_phys) {
  // A printed page's size comes from the file's own density: the exporter documents that the PNG
  // says what it was rasterised at, and the chunk WIC writes for that is pHYs, in pixels per
  // metre. A host that prints the file is reading these two numbers.
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);
  view.use_dpi(150, 800, 600);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  const TemporaryPng png;
  ofd_bitmap bitmap{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &bitmap) == OFD_OK);
  REQUIRE(bitmap.dpi == 150u);
  ofd::detail::write_png(png.path(), bitmap);
  ofd_view_free_bitmap(&bitmap);

  const std::optional<std::array<std::uint32_t, 3>> phys = png.phys();
  REQUIRE(phys.has_value());
  // 150 DPI is 150 / 0.0254 = 5905.5 pixels per metre, and the encoder truncates rather than
  // rounds: the file carries 5905. What that shortfall costs a host that prints it is 0.5 px/m out
  // of 5905.5 -- one part in twelve thousand, a few hundredths of a millimetre on an A4 edge, and
  // never a page of another size.
  CHECK_EQ((*phys)[0], 5905u);
  CHECK_EQ((*phys)[1], 5905u);
  CHECK_EQ((*phys)[2], 1u);  // the unit byte: metres, never the inch fallback

  // A page exported at the default 96 DPI: 96 / 0.0254 = 3779.5 pixels per metre, written as 3779.
  // This case is the truncation discriminator: a writer that rounded would answer 3780 here.
  view.use_dpi(96, 800, 600);
  ofd_bitmap plain{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &plain) == OFD_OK);
  REQUIRE(plain.dpi == 96u);
  const TemporaryPng plain_png;
  ofd::detail::write_png(plain_png.path(), plain);
  ofd_view_free_bitmap(&plain);
  const std::optional<std::array<std::uint32_t, 3>> plain_phys = plain_png.phys();
  REQUIRE(plain_phys.has_value());
  CHECK_EQ((*plain_phys)[0], 3779u);
  CHECK_EQ((*plain_phys)[1], 3779u);
}
```

Use `CHECK_EQ` / `REQUIRE` — `tests/test_framework.hpp` defines no `REQUIRE_EQ`.

- [ ] **Step 2: Build and run; it must pass against the WIC writer**

```bash
cmake --build build-x86 --config Debug --parallel
./build-x86/Debug/ofdview_tests.exe --filter export_png_carries_the_density_as_phys
```

Expected: PASS. If it fails on the numbers, read the actual bytes the report prints before touching
the test: the chunk is what it is, and the expected value comes from `dpi / 0.0254` truncated.

- [ ] **Step 3: Full suite, then commit**

```bash
ctest --test-dir build-x86 -C Debug --output-on-failure
git add tests/test_export.cpp
git commit -m "test(export): the PNG's density is its pHYs chunk"
```

---

### Task 5: The record catches up

**Files:**
- Modify: `TODO.md` (delete the four closed entries; extend the surviving flake entry)
- Modify: `docs/superpowers/specs/2026-12-09-todo-batch-one-design.md` (`状态:` line; §2's
  `device.hpp` becomes `backend.hpp`, and the "new hook" sentence becomes the truth: the backends'
  existing hooks suffice)
- Modify: `docs/superpowers/plans/2026-12-09-todo-batch-one.md` (three places where this plan
  turned out to be wrong; a plan that keeps its errors teaches the next reader the wrong thing)

**Interfaces:** none. This task changes documents only.

- [ ] **Step 1: Delete the four entries from `TODO.md`**

Remove, whole and only, these sections:

- `## Nothing asserts the XP subsystem version -- open`
- `## The exported PNG's density has no test -- open`
- `## ofd::Frame has no producer -- open`
- ``## `begin_frame` does not resize a standing surface -- open``

Then reread the preamble: "None of them is a user-visible defect today: the two that could be …"
still names exactly the two performance entries that remain, so it stands. If a sentence elsewhere
in the file refers to a deleted entry, reword it rather than deleting it.

- [ ] **Step 2: Record the second flake data point**

The entry `## A Direct2D test run that failed once after a rebuild (2026-12-09) -- open` stays. It
now has a second occurrence: the first `ctest` run in the worktree
`E:/projects/ofdview/.worktrees/todo-batch-one`, immediately after the first build there, failed on
`ofdview_tests_direct2d` (`LastTestsFailed.log` read `1:ofdview_tests_direct2d`) and passed on the
next two runs; the failing detail was lost because the follow-up run overwrote `LastTest.log` —
again. Append one sentence saying so, in the entry's own voice, and note that the loss happened the
same way the entry already warns about.

- [ ] **Step 3: Correct the design doc's stale facts**

`状态:` → `已实施（2026-12-09）`. In §2, `device.hpp` → `src/render/backend.hpp` (that is where
`begin_frame`'s contract is written), and replace the sentence proposing a new
`surface_matches_for_testing()` hook with:

```
观测方式：不读窗口像素（DWM 下会抖）。Direct2D 已有 `target_for_testing()`（拿得到
`GetPixelSize()`），GDI+ 已有 `surface_bitmap_for_testing()`（拿得到回读位图的宽高），两个后端各用自己的，
不加新钩子。
```

- [ ] **Step 4: Correct this plan's own three errors**

(a) Task 1, Step 3: the mutation as written (edit `Directory.Build.props` inside the worktree) is
inert — a worktree nested in the main checkout imports the parent's copy *after* its own, and the
parent sets the property unconditionally. Replace the step's two commands with the form that works,
and record what the linker actually writes:

```
# 1. A global MSBuild property outranks every .props assignment, so the file need not change:
cmake --build build-x86 --config Debug --parallel -- -p:WindowsTargetPlatformMinVersion=6.2
# 2. The images now say 6.00 -- a 6.2 request links as 6.00, not 6.02:
./build-x86/Debug/ofdview_tests.exe --filter the_images_ask_windows_xp
# 3. Rebuild without the switch to restore 5.01, and re-run: PASS.
```

(b) Task 4, Step 1 and Step 2: the expected numbers are wrong. WIC's PNG encoder **truncates**
`dpi / 0.0254`; it does not round. Replace `5906` with `5905` and `3780` with `3779` throughout that
task's snippet and prose, replace the "rounds rather than down" sentence with "truncates", and turn
the 96 dpi comment into the truncation discriminator it now is ("a writer that rounded would answer
3780 here"). Also note the magnitude honestly: 0.5 px/m out of 5905 is about one part in twelve
thousand, a few hundredths of a millimetre on an A4 edge.

(c) Task 4, Step 1: the parser snippet's unit byte. `read_be32(at + 16)` reads the unit plus the
CRC's first three bytes; the data is nine bytes — two 4-byte values and one unit byte. Replace that
element with the single-byte read the implementation uses:

```
            static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 16]))};
```

- [ ] **Step 5: Commit the record**

```bash
git add TODO.md docs/superpowers/specs/2026-12-09-todo-batch-one-design.md \
        docs/superpowers/plans/2026-12-09-todo-batch-one.md
git commit -m "docs(todo): four entries closed and their record corrected"
```

---

### Task 6: The one-line polish four reviews left

**Files:**
- Modify: `src/render/d2d/d2d_backend.cpp`
- Modify: `src/render/gdiplus/gdiplus_backend.cpp`
- Modify: `src/ofd/paint_page.hpp`
- Modify: `tests/frame.hpp`
- Modify: `tests/test_backend.cpp`
- Modify: `tests/test_export.cpp`

**Interfaces:** none. Every item is a comment, a dead include, or one added check; no signature,
behaviour or test expectation changes except the two added checks, which only pin what the tests
already claim.

**Why one task:** these are nine one-line items the four task reviews graded Minor, so none of them
reopens a task; they are collected rather than lost. Anything found here that turns out not to be a
one-line change is a report, not a rewrite.

- [ ] **Step 1: The two backend comments that stopped being true** — exactly the two replacements
listed below, with the text given.

(a) `src/render/d2d/d2d_backend.cpp`, in `resize()`'s failure branch:

```
    // A target whose device has left is not a resize failure: the next paint reports the loss and
    // the caller recovers, which is the one place it is handled. Any other failure leaves the
    // surface at the old size, and either the next resize or a frame asked for at that size --
    // begin_frame() rebuilds a surface of another size -- repairs it.
```

(b) `src/render/gdiplus/gdiplus_backend.cpp`, in `begin_frame()`:

```
  // The surface a frame paints into is the frame's size: one standing at another size is rebuilt
  // rather than stretched into the new client rectangle by end_frame(). A surface that was never
  // made is made here, so either arm of the condition below ends with a buffer of the frame's size.
```

- [ ] **Step 2: The 0×0 stanza checks what its comment claims**

In `tests/test_backend.cpp`, in `backend_begin_frame_rebuilds_a_surface_of_another_size`, add the
check and reword the comment:

```
  // An empty client area is not a frame: a 0 x 0 client area answers null, the surface it had is
  // still there afterwards, and the next real frame is painted at its own size.
  const Frame empty_host_frame{std::span<const PagePlacement>(), 0xFFFFFFFFu};
  CHECK_EQ(paint_frame(backend, empty_host_frame, 0, 0), S_OK);
  CHECK(backend.has_surface_for_testing());
```

- [ ] **Step 3: The moved `Frame` keeps the sentence that explains its alpha byte**

In `tests/frame.hpp`, after `// surface. Opaque white by default.` in the `background_bgra`
comment, add: `The alpha is not used: both backends present an opaque surface.`

- [ ] **Step 4: A dead include**

In `src/ofd/paint_page.hpp`, delete `#include <cstdint>` — nothing in the header uses
`std::uint32_t` since `Frame` moved, and `ofd/display_list.hpp` carries its own.

- [ ] **Step 5: The `pHYs` test asserts all three bytes in both cases, and cannot spin**

In `tests/test_export.cpp`, four one-line changes:

(a) after `CHECK_EQ((*plain_phys)[1], 3779u);` add a line `CHECK_EQ((*plain_phys)[2], 1u);` with the trailing comment
`// metres, never the inch fallback` — the 96 dpi case asserts the unit too, as the ruling asked.

(b) in `phys()`, before the advance at `at += 12 + length;`, stop on a declared length that cannot
fit rather than letting `12 + length` wrap:

```
      if (length > bytes.size() - at) {
        return std::nullopt;
      }
      at += 12 + length;  // length, type, data, CRC
```

(c) replace the 150 dpi comment's magnitude claim ("under a thousandth of a unit of measure") with
what the numbers support — the file's density is short by 0.5 px/m out of 5905.5, one part in
twelve thousand, a few hundredths of a millimetre on an A4 edge, and never a page of another size.

(d) `phys()`'s own comment says it answers nothing "when the file has no such chunk"; it also
answers nothing for a file that is not a PNG or whose `pHYs` is shorter than nine bytes. Say so.

- [ ] **Step 6: Build, focused runs, full suite, commit**

```bash
cmake --build build-x86 --config Debug --parallel
./build-x86/Debug/ofdview_tests.exe --filter begin_frame_rebuilds
./build-x86/Debug/ofdview_tests.exe --filter export_png_carries_the_density_as_phys
ctest --test-dir build-x86 -C Debug --output-on-failure
git add src/render/d2d/d2d_backend.cpp src/render/gdiplus/gdiplus_backend.cpp \
        src/ofd/paint_page.hpp tests/frame.hpp tests/test_backend.cpp tests/test_export.cpp
git commit -m "docs(render): the last four reviews' one-line polish"
```
