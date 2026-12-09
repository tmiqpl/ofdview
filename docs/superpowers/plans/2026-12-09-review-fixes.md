# The review wave's important fixes -- implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Close findings I-1 … I-13 of `docs/reviews/2026-12-09-codebase-review.md`, in its §7 order, with the existing suite green on both backends.

**Architecture:** Four batches. (1) Untrusted input: bound the seal scans and share one seal artwork. (2) Test credibility: make the DLL cases fail loudly, unique temp files, counted runtime skips, one tolerance for the doc/control comparison. (3) Rendering: GDI+ linear spread, the scratch reset, and spread-correct software radials. (4) Contracts: rewrite the `Boundary` prose, per-thread COM in `ofd_init`, and the named-backend wording.

**Tech Stack:** C++20, MSVC `/W4 /WX /permissive-`, `tests/test_framework.hpp`, CTest with one entry per backend.

**Spec:** `docs/superpowers/specs/2026-12-09-review-fixes-design.md`

## Global Constraints

- Only the files named per task change; `include/ofdview/*.h` keep their ABI (no struct fields added or removed).
- Both entries stay green: `ofdview_tests_direct2d` and `ofdview_tests_gdiplus` (whose skip count must be reported, not hidden).
- `src/render` keeps its include and word rules (`CMakeLists.txt:88-110`).
- Build and run, from the repo root:

```
cmake --build build-x86 --config Debug --parallel
OFDVIEW_BACKEND=direct2d ./build-x86/Debug/ofdview_tests.exe <filter>
ctest --test-dir build-x86 -C Debug --output-on-failure
```

- A case filter runs every case whose name contains the string.

## Review Focus

- A signed value of a megabyte of repeated local-header signatures: load finishes without the quadratic scan, and a real embedded package beside that noise is still found. Pinned by Task 1.
- A signature declaring thousands of `StampAnnot`: the stamps are capped, the artwork is opened once, and the page still draws one seal per stamp that survived. Pinned by Task 2.
- A second thread that calls `ofd_init(OFD_BACKEND_DIRECT2D)` and opens a document: it must not fail or fall back. Pinned by Task 12.
- A `Pad` radial ramp: pixels must not move when non-Pad ramps gain a software path. Pinned by Task 10's regression case.
- A GDI+ scratch whose `Graphics` construction failed: the next group rebuilds instead of dereferencing null. Pinned by Task 9.

---

## Batch 1 -- untrusted input

### Task 1 (I-1): bound the seal discovery scans

**Files:**
- Modify: `src/ofd/signature.cpp:56-118` (`zip_size_at`, `embedded_package`), `:181-214`
  (`embedded_image`)
- Test: `tests/test_signature.cpp`

**Interfaces:**
- Produces: `constexpr std::size_t kMaxSealCandidates = 64;` and
  `constexpr std::size_t kMaxImageCandidates = 64;` in the anonymous namespace.

- [ ] **Step 1: Write the failing tests**

```cpp
// A signed value that spends its whole length on local-header signatures has to be refused, and
// refused in time a page load can afford: the old scan walked the end-of-directory record back
// for every one of them.
TEST(a_signed_value_full_of_local_headers_is_refused_in_bounded_work) {
  std::vector<std::byte> noise(1u << 20);
  for (std::size_t at = 0; at + 4 <= noise.size(); at += 4) {
    noise[at] = std::byte{0x50}; noise[at + 1] = std::byte{0x4b};
    noise[at + 2] = std::byte{0x03}; noise[at + 3] = std::byte{0x04};
  }
  const auto start = std::chrono::steady_clock::now();
  const std::vector<ofd::SealStamp> seals = read_seals_of_signed_value(noise);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  CHECK(seals.empty());
  // The fixed scan does a handful of candidates; the broken one is ~16 000 x N steps.
  CHECK(std::chrono::duration_cast<std::chrono::seconds>(elapsed).count() < 5);
}

TEST(a_signed_value_of_png_signatures_is_refused_in_bounded_work) { /* same shape, 0x89 'P' 'N' 'G' */ }
```

`read_seals_of_signed_value` is a helper the test file already has, or is built from the fixture's
signature writer (see the existing cases at `tests/test_signature.cpp:20-130`).

- [ ] **Step 2: Run to verify they fail**

`OFDVIEW_BACKEND=direct2d ./build-x86/Debug/ofdview_tests.exe signed_value` → the new cases either
hang past the 5 s assertion or fail it. Kill the run if it does not answer.

- [ ] **Step 3: Implement the bounds**

In `embedded_package`: keep a `std::size_t candidates = 0;`, and before `zip_size_at` do the cheap
structural check — `at + 30 <= size`, `le16(size, at + 26)` (name length) in `[1, 255]`,
`le16(size, at + 28)` (extra length) `<= 4096`, and every name byte printable ASCII. Count only the
candidates that pass, `continue` on the 64th. In `embedded_image`: count hits and stop at 64.

- [ ] **Step 4: Run to verify they pass**

Same filter → `[ OK ]`, and the full `signature` filter stays green.

- [ ] **Step 5: Commit**

```bash
git add src/ofd/signature.cpp tests/test_signature.cpp
git commit -m "fix(ofd): bound the scans that find a seal in a signed value"
```

### Task 2 (I-2): one artwork per signature, and a stamp cap

**Files:**
- Modify: `src/ofd/signature.hpp:24-45`, `src/ofd/signature.cpp:260-290`
- Modify: `src/ofd/page_layout.cpp:23-80`, `src/ofd/page_layout.hpp:29-33`
- Test: `tests/test_signature.cpp`, `tests/test_paint_page.cpp`

**Interfaces:**
- `SealStamp`: `std::shared_ptr<const std::vector<std::byte>> package;` and the same for `image`
  (null when the artwork is absent).
- `SealStamp`: `std::size_t list_index{0};` — the stamp's slot in `SealSet::lists`, which now holds
  one entry per stamp (a reused list for stamps that share an artwork).
- `constexpr std::size_t kMaxSealStamps = 256;` in `signature.cpp`; `append_signature` stops
  pushing at the cap.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ten_thousand_stamps_are_capped_and_share_one_artwork) {
  // The fixture writes one signature declaring N StampAnnot elements over a seal package.
  const std::vector<ofd::SealStamp> stamps = read_seals(package_with_stamps(10000));
  CHECK_EQ(stamps.size(), std::size_t{256});
  CHECK(stamps[0].package != nullptr);
  CHECK(stamps[0].package.get() == stamps[1].package.get());  // shared, not copied
}

TEST(two_stamps_on_one_page_both_draw) { /* fixture with 2 stamps: page list carries 2 seals */ }
```

`test_paint_page.cpp`'s existing seal cases show how to assert the drawn count.

- [ ] **Step 2: Run to verify they fail** — `read_seals` returns all 10 000 and each owns a copy.

- [ ] **Step 3: Implement**

`append_signature` builds the shared blob once
(`std::make_shared<const std::vector<std::byte>>(std::move(seal))`) and assigns the same pointer to
every stamp, capped at 256. `fill_seal_lists` keys on `seal.package.get()` (and `image.get()`): the
first stamp with a given pointer opens the package, lays it out, stores it, and copies its list into
every later stamp's `lists` slot without reopening. `SealSet::packages` keeps one entry per stamp,
engaged only for the first.

- [ ] **Step 4: Run the seal and page suites green** — `signature`, `paint_page`, `view`, `doc_api`.

- [ ] **Step 5: Commit** — `fix(ofd): hold one seal artwork per signature`

### Task 3 (I-3): the row guard in `ofd_surface_alloc`

**Files:** `src/api/ofd_doc_api.cpp:490-510`; `tests/test_doc_api.cpp`

- [ ] **Step 1: Failing test**

```cpp
TEST(surface_alloc_refuses_a_row_longer_than_an_int_measures) {
  ofd_surface surface{};
  CHECK_EQ(ofd_surface_alloc(&surface, (std::numeric_limits<int>::max)() / 4 + 1, 1),
           OFD_E_INVALID_ARG);
  CHECK(surface.pixels == nullptr);
}
```

- [ ] **Step 2: Run → fails with `OFD_E_NO_MEMORY` or a huge stride.**
- [ ] **Step 3: Add the `row_bytes > INT_MAX` guard before the byte count, same message as
  `ofd_surface_init`.**
- [ ] **Step 4: Run `surface` → green.**
- [ ] **Step 5: Commit** — `fix(api): a surface row that does not fit an int is refused`

---

## Batch 2 -- the suite's credibility

### Task 4 (I-10): the DLL is a dependency, and its absence is loud

**Files:** `CMakeLists.txt:215`; `tests/test_no_d3d_imports.cpp:288-362`

- [ ] **Step 1: Watch the silence fail.** Copy `build-x86/Debug/ofdview_tests.exe` to a temp dir and
  run `the_dll` there: today every case prints `[  OK  ]`. Record the output.
- [ ] **Step 2: Change each of the six guards** from `if (!exists(dll)) return;` to
  `REQUIRE(std::filesystem::exists(dll))` with a message naming the artifact (`"ofdview.dll was not
  built beside the suite; build the ofdview target"`).
- [ ] **Step 3: Add the dependency**: `add_dependencies(ofdview_tests ofdview_demo ofdview)`.
- [ ] **Step 4: Rebuild; run in the build dir (green) and in the temp dir (now a failing case).**
- [ ] **Step 5: Commit** — `fix(build): the suite builds the DLL it reads, and says so when it is gone`

### Task 5 (I-11): unique temp files

**Files:** create `tests/temp_file.hpp`; modify `tests/test_doc_api.cpp:198, 396, 702`

**Interfaces:** `class TemporaryFile { explicit TemporaryFile(const std::vector<std::byte>& bytes, const wchar_t* tag); const wchar_t* path(); }` — name is
`ofdview_<tag>_<pid>_<counter>.ofd`, removed in the destructor.

- [ ] **Step 1: Write the test that pins it** — two `TemporaryFile`s made with the same tag in one
  process have different paths and both exist.
- [ ] **Step 2: Run it → fails to compile (no header).**
- [ ] **Step 3: Implement the header and use it at the three sites.**
- [ ] **Step 4: `ctest -j2` green, twice.**
- [ ] **Step 5: Commit** — `test(doc): every temp package gets a name of its own`

### Task 6 (I-12): counted skips

**Files:** `tests/test_framework.hpp:88-140`; `tests/test_d2d_canvas.cpp`,
`test_d2d_fonts.cpp`, `test_gdiplus_canvas.cpp`, `test_gdiplus_text.cpp`, `test_render_text.cpp`

**Interfaces:** `class SkipTest { public: const char* why; };`, `#define SKIP(why) throw ::ofd::test::SkipTest{why}`.
`run_all` reports `[ SKIP ] name (why)` and a final `N skipped at runtime` line; runtime skips are
not failures and do not count as run cases.

- [ ] **Step 1: Failing test** — in `tests/test_smoke.cpp`, a case that calls `SKIP("because")`;
  assert the harness's counters by running that filter and checking the summary line says
  `1 skipped at runtime`.
- [ ] **Step 2: Run → prints `[ FAIL ]` (unexpected exception).**
- [ ] **Step 3: Implement `SkipTest` + catch in `run_all` + counters; replace the five `note_skip`
  helpers and their 42 call sites with `SKIP("…")`, deleting the `return`s that followed them.**
- [ ] **Step 4: Full GDI+ run: summary names every runtime skip, and no case that skipped prints
  `[ OK ]`.**
- [ ] **Step 5: Commit** — `test: a skipped case says so and is counted`

### Task 7 (I-13): one tolerance for the control/API comparison

**Files:** `tests/test_doc_api.cpp:388-470`

- [ ] **Step 1: Change the comparison** to the >2-per-channel rule `tests/test_view.cpp:594-600`
  uses, keeping the existing count and message, with a comment naming the fourth-decimal scale gap
  the two paths have and the mask-layer optimisation waiting on this.
- [ ] **Step 2: Run the case under both backends** → green.
- [ ] **Step 3: Commit** — `test(doc): the control and the API agree to the suite's tolerance`

---

## Batch 3 -- rendering

### Task 8 (I-7): GDI+ linear gradients continue the way the document asked

**Files:** `src/render/gdiplus/gdiplus_canvas.cpp:338-350`; `tests/test_gdiplus_canvas.cpp`

- [ ] **Step 1: Failing pixel test** — fill a rectangle with an axial ramp whose axis is the left
  half of the rectangle, `Spread::Pad`: the right quarter must be the last stop's colour, not a
  repeat of the ramp.
- [ ] **Step 2: Run → tiled colours, fail.**
- [ ] **Step 3: `SetWrapMode` after construction:** Pad→`WrapModeClamp`, Repeat→`WrapModeTile`,
  Reflect→`WrapModeTileFlipX`; check the status.
- [ ] **Step 4: Run → green; add Repeat and Reflect cases pinning their wrap modes.**
- [ ] **Step 5: Commit** — `fix(render): a gdi+ linear ramp ends where the document says`

### Task 9 (I-9): a scratch that failed rebuilds

**Files:** `src/render/gdiplus/gdiplus_canvas.cpp:586-620`; `tests/test_gdiplus_canvas.cpp`

- [ ] **Step 1: Failing test** — call `layer_surface` with a bounds whose bitmap cannot be made
  (e.g. `Gdiplus::Rect{0, 0, (std::numeric_limits<int>::max)(), 1}`), expect null; then call it with
  a small bounds and expect a usable graphics. Today the second call returns the same broken
  scratch, or crashes.
- [ ] **Step 2: Run → crash/fail.**
- [ ] **Step 3: Clear `bitmap`, `width`, `height` in the `Graphics`-failure arm.**
- [ ] **Step 4: Run → green; the gdiplus canvas suite too.**
- [ ] **Step 5: Commit** — `fix(render): a gdi+ group surface that failed is rebuilt, not reused`

### Task 10 (I-8): spread reaches the software ramp, for fill and stroke

**Files:** `src/render/gradient_raster.cpp:20-75`; `src/render/gradient_raster.hpp`;
`src/render/gdiplus/gdiplus_canvas.cpp:379-500`; `src/render/d2d/d2d_canvas.cpp:316-420`;
`tests/test_gradient_raster.cpp`, `tests/test_gdiplus_canvas.cpp`, `tests/test_d2d_canvas.cpp`

- [ ] **Step 1: Failing unit tests** — `radial_position` with `Spread::Repeat` folds past the end
  (t = 1.25 answers 0.25), `Reflect` mirrors (1.25 → 0.75), `Pad` still clamps; and
  `needs_software_ramp` is true for a radial with `spread != Pad`.
- [ ] **Step 2: Run → fail.**
- [ ] **Step 3: Implement the fold** after the root selection: `Pad` clamp, `Repeat` `t - floor(t)`,
  `Reflect` mirror into `[0,2)` then `2 - t` when `t > 1`. Make `needs_software_ramp` true for
  non-Pad radials.
- [ ] **Step 4: Route the stroke.** Add `stroke_with_software_ramp` (or a shared
  `software_ramp_brush`) to both canvases: a texture brush on the pen in GDI+, a bitmap brush on
  `DrawGeometry` in Direct2D, built from the same raster. Spoofed by a stroked ring with
  `Spread::Repeat` on both backends.
- [ ] **Step 5: Regression case**: a `Pad` radial's pixels are unchanged (keep an existing case
  green).
- [ ] **Step 6: Full suite both backends; commit** — `fix(render): a radial ramp repeats and reflects past its end`

---

## Batch 4 -- contracts

### Task 11 (I-4): the prose states the cut

**Files:** `docs/ofd-semantics.md:71-83`, `docs/ofd-semantics.zh-CN.md` (matching paragraph)

- [ ] **Step 1: Rewrite both paragraphs** to say: a unit's `Boundary` is a hard cut; the cost is a
  stroke along its own box losing its outer half and a turned figure losing what crosses the box;
  the zero-area rule stays; the page and a page block still clip; cite the 2026-12-06 design and the
  commit.
- [ ] **Step 2: `git diff --check`; grep both files for "does not cut"/"不裁" to prove no stale
  sentence remains.**
- [ ] **Step 3: Commit** — `docs(ofd): a unit's Boundary cuts, and the prose now says so`

### Task 12 (I-5): `ofd_init` makes this thread's apartment

**Files:** `src/api/ofd_doc_api.cpp:40-70, 229-255`; `include/ofdview/ofd_doc.h:14-22`;
`tests/test_doc_api.cpp`

- [ ] **Step 1: Failing test** — a `std::thread` that calls `ofd_init({backend = OFD_BACKEND_DIRECT2D})`,
  opens the minimal package from memory, asserts `ofd_doc_page_count(...) == 1` and `OFD_OK`,
  then `ofd_shutdown`. Today: `OFD_E_BACKEND_UNAVAILABLE` (WIC creation fails without COM).
- [ ] **Step 2: Run → fail with that status.**
- [ ] **Step 3: Implement:** `ThreadState` gains `bool com_initialised{false};`; `ofd_init` calls
  `CoInitializeEx` once per thread on the first reference, records `BOOL` for `S_OK`/`S_FALSE`
  (ignore `RPC_E_CHANGED_MODE`), `ofd_shutdown` calls `CoUninitialize` when the count reaches zero
  and this thread created the apartment. Update `ofd_doc.h`'s threading paragraph to say the
  apartment is left when the last `ofd_shutdown` runs.
- [ ] **Step 4: Run the thread case and the whole doc_api suite → green.**
- [ ] **Step 5: Commit** — `fix(api): ofd_init settles the calling thread's COM apartment`

### Task 13 (I-6): the headers own the missing-DLL exception

**Files:** `include/ofdview/ofd_status.h:63-67`, `include/ofdview/ofdview.h:112-118`,
`include/ofdview/ofd_doc.h:44-50`

- [ ] **Step 1: Add the exception to each comment**: naming Direct2D on a machine without
  `d2d1.dll`/`DWrite.dll` shows the document through GDI+ (the alternative is not showing it);
  naming GDI+ is honoured or refused. Point at `ofd_view_backend`/`ofd_doc_backend` for the truth.
- [ ] **Step 2: `tests/doc_header_is_c.c` still compiles** (comment-only change, but the C header
  build is the gate).
- [ ] **Step 3: Commit** — `docs(api): a named backend, and the one case it cannot be honoured`

---

## Final gate

- [ ] `ctest --test-dir build-x86 -C Debug --output-on-failure` — both entries green.
- [ ] `ctest -j2` — green twice, for Task 5.
- [ ] Update `TODO.md`: the two entries the wave touched (mask layer's test blocker is gone; note
  the seal caps), and append anything the wave found but did not fix.
- [ ] Request a whole-branch review with the four batch commits as the range.
