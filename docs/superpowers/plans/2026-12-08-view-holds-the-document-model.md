# The control holds the document model -- implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `ViewCore` uses the document API's `DocCore` for the document, and a document model no longer owns a rasteriser.

**Architecture:** `DocCore` loses `backend_`, `BackendRequest`, `BackendUnavailable`, `backend()`, `backend_kind()`; the `ofd_doc` handle owns the backend and passes it to `render_surface`. `ViewCore` replaces its copy of the document model with one `DocCore`, which it lays pages out through and paints with its own backend.

**Tech Stack:** C++20, the existing `ofdview_tests` suite under Direct2D and GDI+, CMake.

**Spec:** `docs/superpowers/specs/2026-12-08-view-holds-the-document-model-design.md`

## Global Constraints

- `ofd_doc_*` and `ofd_view_*`: same signatures, statuses, pixels and event order as before.
- A page handle must be closed before its document; the backend pointer it holds is owned by the
  document handle and never re-seated.
- Both sides still keep the three most recently laid-out pages (`kPageCacheLimit == 3`).
- Build: `cmake --build build-x86 --config Debug --target ofdview_tests ofdview_demo`; test:
  `cd build-x86 && ctest -C Debug --output-on-failure` (both backends).

## Review Focus

- **A package that is fine but no rasteriser can be made.** `ofd_doc_open` must still answer
  `OFD_E_BACKEND_UNAVAILABLE`, after the parse, with the same ordering for a bad package.
- **A page report's timing.** A cached page must not raise its report again; a fresh page must, in
  the order the pages were laid out, and before `OFD_EVENT_DOC_OPENED` when an open laid them.
- **`page_box_dip` must not lay a page out.** A fit or a page offset measured through it on a
  3000-page document would otherwise lay out the whole document.
- **The page cache the control used to own.** Its eviction is now the model's; the tests that
  cleared the control's cache must still force a fresh layout.
- **A document replaced while a callback is running.** A callback may open another document; the
  page being laid out must not be read past the end of the new one (today's `page_width_dip`
  checks the package every call; the model's answer must be the same).

---

### Task 1: The document model sheds the rasteriser

**Files:**
- Modify: `src/doc/doc_core.hpp` (`BackendRequest`/`BackendUnavailable` at :43-55, `open_*` at :63-68, `backend_kind()`/`backend()` at :75-76, the constructor at :105-106, `backend_` at :119), `src/doc/doc_core.cpp` (`open_memory` at :148-166, `backend_kind` at :171, `render_surface` at :233-294, the destructor), `src/api/ofd_doc_api.cpp` (`DocHandle` at :59-62, `PageHandle` at :65-68, `guard` at :120-150, `open_document` at :194-208, `thread_backend` at :154-158, opens at :256-290, `ofd_doc_close` at :292, `ofd_doc_backend` at :355-361, `ofd_page_open` at :369-392, `ofd_page_render` at :418-443)
- Test: `tests/test_doc_api.cpp`, `tests/test_backend.cpp`

**Interfaces:**
- Consumes: `render::create(BackendKind, bool allow_fallback, std::string* error)`, `render::Backend`.
- Produces:

```cpp
// src/doc/doc_core.hpp
static std::unique_ptr<DocCore> open_path(const std::wstring& path);
static std::unique_ptr<DocCore> open_memory(std::vector<std::byte> bytes);
RenderResult render_surface(render::Backend& backend, DocCore& document, const PageCore& page,
                            const Surface& surface, int left, int top, int width, int height,
                            int rotate, std::string* error);
```

- [ ] **Step 1: Write the failing tests**

In `tests/test_doc_api.cpp`, beside the other `render::`/`DocCore` cases (take the probe helpers
from `tests/test_backend.cpp:69-90` — copy them, they are small):

```cpp
// Refuses every rasteriser for as long as it exists, and clears the probe however the test ends.
struct ProbeRefusal {
  ProbeRefusal() { ofd::render::set_backend_probe_for_testing(+[](ofd::render::BackendKind) { return false; }); }
  ProbeRefusal(const ProbeRefusal&) = delete;
  ProbeRefusal& operator=(const ProbeRefusal&) = delete;
  ~ProbeRefusal() { ofd::render::set_backend_probe_for_testing(nullptr); }
};

TEST(doc_model_lays_pages_out_without_a_rasteriser) {
  // Layout is the model's, drawing is not: a machine that can make neither backend still parses
  // and lays a page out.
  const ProbeRefusal refusal;
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  REQUIRE(document->page_count() == 1);
  const ofd::DisplayList& list = document->page_list(0);
  CHECK(list.width_dip > 0.0f);
  float width_dip = 0.0f;
  float height_dip = 0.0f;
  document->page_box_dip(0, &width_dip, &height_dip);   // Task 2 adds this; until then, the list's
  CHECK(width_dip > 0.0f);                              // box stands for it
}

TEST(doc_open_refuses_without_a_rasteriser_after_the_parse) {
  const ProbeRefusal refusal;
  ofd_doc* document = nullptr;
  CHECK(ofd_doc_open_memory(ofd::test::as_bytes("nope").data(), 4, &document) ==
        OFD_E_PARSE_FAILED);      // the package comes first
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", "");
  CHECK(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) ==
        OFD_E_BACKEND_UNAVAILABLE);
  CHECK(document == nullptr);
}
```

(If `ofd_doc_open_memory` is not in the test file yet, the pattern is at `tests/test_doc_api.cpp`'s
other API cases: `ofd_init`, then the call, then `ofd_shutdown` at the end; the probe test must
leave neither the probe nor the library initialised.)

- [ ] **Step 2: Run them to verify the failure**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests`
Expected: compile errors — `open_memory` takes two arguments, `page_box_dip` does not exist.

- [ ] **Step 3: `DocCore` loses the rasteriser**

- `doc_core.hpp`: delete `struct BackendRequest`, `struct BackendUnavailable`, `backend_kind()`,
  `backend()`, the `backend_` member and the constructor's backend parameter; the `open_*` lose
  their `BackendRequest`. `render_surface` takes `render::Backend&` first, and its comment says the
  drawing is the caller's rasteriser.
- `doc_core.cpp`: `open_memory` parses and builds the model with `(package, resources, seals)`;
  `render_surface` draws through its `backend` parameter.
- Keep `#include "render/backend.hpp"`: `render_surface` still names `render::Backend`.

- [ ] **Step 4: The handle owns the rasteriser**

- `DocHandle` gains `std::unique_ptr<ofd::render::Backend> backend;`; `PageHandle` gains
  `ofd::render::Backend* backend{nullptr};`.
- `open_document` becomes a template over the open call:

```cpp
template <class OpenDocument>
ofd_status open_document(OpenDocument&& open, ofd_doc** out) {
  std::unique_ptr<DocCore> document = open();            // its failures come first
  std::string error;
  std::unique_ptr<ofd::render::Backend> backend = ofd::render::create(
      g_thread.backend_kind, g_thread.allow_backend_fallback, &error);
  if (backend == nullptr) {
    return failure(OFD_E_BACKEND_UNAVAILABLE,
                   error.empty() ? "no graphics backend is available" : error);
  }
  // … the handle, as today, with `handle->backend = std::move(backend);` …
}
```

  `thread_backend()` returns `ofd::render::BackendChoice` (or is inlined: the two opens call
  `DocCore::open_path(path)` / `open_memory(bytes)` and let `open_document` make the backend).
- `guard`: drop the `doc::BackendUnavailable` catch.
- `ofd_doc_backend`: `public_backend(handle->backend->kind())`.
- `ofd_doc_close`: `delete handle->document; handle->document = nullptr; handle->backend.reset();`
- `ofd_page_open`: `page->backend = handle->backend.get();`
- `ofd_page_render`: `render_surface(*opened->backend, *opened->page.document, opened->page, …)`.

- [ ] **Step 5: Migrate the tests to the new signatures**

- `tests/test_doc_api.cpp`: delete `any_backend()`, and drop the second argument from every
  `DocCore::open_memory(...)` / `open_path(...)` call (~25 sites). The two `backend_kind()` checks
  (at :197 and :406) become the `ofd_doc_backend` answer or a locally made `render::create`.
  `check_translucent_composite(kind)` (:204) makes its own backend and passes it to
  `render_surface`.
- `tests/test_backend.cpp`: the `{kind, false}` open and any `render_surface` call take a backend
  the test makes.
- `tests/test_outline.cpp` uses only `Package` and is untouched.

- [ ] **Step 6: Run to verify the pass**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests ofdview_demo`, then
`cd build-x86 && ctest -C Debug --output-on-failure`
Expected: both entries pass, `dll_exports_exactly_the_functions_the_headers_declare` included.

- [ ] **Step 7: Commit**

```bash
git add src/doc/doc_core.hpp src/doc/doc_core.cpp src/api/ofd_doc_api.cpp tests/test_doc_api.cpp tests/test_backend.cpp
git commit -m "refactor(doc): the document handle owns the rasteriser, not the model"
```

---

### Task 2: The model answers a page's box and whether it laid the page out

**Files:**
- Modify: `src/doc/doc_core.hpp`, `src/doc/doc_core.cpp`
- Test: `tests/test_doc_api.cpp`

**Interfaces:**
- Consumes: `Package::pages()` (`PageInfo::width_mm`/`height_mm`), `mm_to_dip`, the page cache.
- Produces:

```cpp
const Package& package() const noexcept;
void page_box_dip(int index0, float* width_dip, float* height_dip) const;   // throws out_of_range
const DisplayList& page_list(int index0, std::string* report = nullptr,
                             bool* laid_out_now = nullptr);
bool holds_layout(int index0) const noexcept;
void drop_cached_layouts() noexcept;
```

`page_box_dip` answers the laid-out box when the page is cached and the declared `PageArea` box
otherwise, and never lays anything out.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(doc_page_box_is_declared_until_the_page_is_laid_out) {
  // Document.xml says 210 x 297; the page's own box says 100 x 50. Reading a box must not cost a
  // layout -- a fit measured over every page of a long document would otherwise lay it all out.
  const std::vector<std::byte> bytes = page_ofd("0 0 210 297", "0 0 100 50", "");
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  float width_dip = 0.0f;
  float height_dip = 0.0f;
  document->page_box_dip(0, &width_dip, &height_dip);
  CHECK(std::fabs(width_dip - ofd::mm_to_dip(210.0f)) < 0.01f);
  CHECK(std::fabs(height_dip - ofd::mm_to_dip(297.0f)) < 0.01f);
  CHECK_EQ(document->layout_count(), 0);

  document->page_list(0);
  document->page_box_dip(0, &width_dip, &height_dip);
  CHECK(std::fabs(width_dip - ofd::mm_to_dip(100.0f)) < 0.01f);
  CHECK(std::fabs(height_dip - ofd::mm_to_dip(50.0f)) < 0.01f);

  CHECK(ofd::test::throws<std::out_of_range>([&] { document->page_box_dip(1, &width_dip, &height_dip); }));
}

TEST(doc_page_list_says_when_it_laid_the_page_out) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", "");
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  bool laid_out_now = false;
  document->page_list(0, nullptr, &laid_out_now);
  CHECK(laid_out_now);
  document->page_list(0, nullptr, &laid_out_now);
  CHECK(!laid_out_now);
  CHECK(document->holds_layout(0));
  document->drop_cached_layouts();
  CHECK(!document->holds_layout(0));
  document->page_list(0, nullptr, &laid_out_now);
  CHECK(laid_out_now);
}
```

- [ ] **Step 2: Run them to verify the failure**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests`
Expected: `page_box_dip`, `holds_layout`, `drop_cached_layouts` and the third `page_list`
parameter do not exist.

- [ ] **Step 3: Implement them**

`page_box_dip` reads `cached_page(index0)` and answers its `DisplayList` box when that is non-zero,
else `mm_to_dip(package_.pages()[index].width_mm/height_mm)`; out of range throws
`std::out_of_range("page index out of range")`, as `page_list` does. `page_list` sets
`*laid_out_now = false` on the cached path and `true` after `lay_out_page`. `holds_layout` and
`drop_cached_layouts` say what they are for in their comments: the cache policy and a test's fresh
layout.

- [ ] **Step 4: Run to verify the pass**

Run: `cd build-x86 && ctest -C Debug --output-on-failure`
Expected: both entries pass.

- [ ] **Step 5: Commit**

```bash
git add src/doc/doc_core.hpp src/doc/doc_core.cpp tests/test_doc_api.cpp
git commit -m "feat(doc): answer a page's box without laying it out"
```

---

### Task 3: The control holds the model

**Files:**
- Modify: `src/view/view_internal.hpp` (members at :79-135, `page_list`/`page_width_dip`/`page_height_dip`/`page_count` declarations, `CachedPage` at :69-73), `src/view/view.cpp` (the cache constant at :27, the `page_list`/`cached_page`/`lay_out_page`/`page_width_dip`/`page_height_dip` block at :219-260 and :619-640, `open()` at :391-467, `close()` at :437-453, `relayout` at :524-556, `on_paint` at :780-800, `render_page_bitmap` at :828-850)
- Test: `tests/test_view.cpp`, `tests/test_view_input.cpp`, `tests/test_backend.cpp`

**Interfaces:**
- Consumes: everything Task 1 and Task 2 produce.
- Produces: `ViewCore::document` (`std::unique_ptr<ofd::doc::DocCore>`), and the wrappers
  `page_count()`, `page_list(int)`, `page_width_dip(int)`, `page_height_dip(int)` keeping today's
  signatures so the tests keep reading them.

- [ ] **Step 1: Replace the document members**

`view_internal.hpp`: `#include "doc/doc_core.hpp"`; delete `struct CachedPage`, `package`,
`resources`, `seals`, `page_cache` and the `outline` optional; add
`std::unique_ptr<ofd::doc::DocCore> document;`. `view.cpp`: delete `kPageCacheLimit`, `cached_page`,
`lay_out_page`, and the cache handling in `open`/`close`; the wrappers become:

```cpp
int ViewCore::page_count() const noexcept { return document != nullptr ? document->page_count() : 0; }

const ofd::DisplayList& ViewCore::page_list(int index) {
  std::string report;
  bool laid_out_now = false;
  const ofd::DisplayList& list = document->page_list(index, &report, &laid_out_now);
  if (laid_out_now && !report.empty()) {
    report_error(std::move(report));
  }
  return list;
}

float ViewCore::page_width_dip(int index) const {
  if (document == nullptr) {
    return 0.0f;
  }
  float width_dip = 0.0f;
  float height_dip = 0.0f;
  try {
    document->page_box_dip(index, &width_dip, &height_dip);
  } catch (const std::out_of_range&) {
    return 0.0f;
  }
  return width_dip;
}
```

(`page_height_dip` the same; the `try` keeps today's "an index the open document does not have is 0
DIP", which a callback that swapped documents mid-layout relies on.)

- [ ] **Step 2: `open()` and `close()`**

`open()`: read the bytes; `backend->reset_document()`; `document = DocCore::open_memory(read_document(path))`;
reset `current_page`, `scroll_y_dip`; read `backend_name`; `holding_reports = true`; `relayout()`
inside the same `try` that clears `holding_reports` on a throw; `invalidate()`; the same events in
the same order. The outline is `document->outline_*` now: `outline_count/first/at` in
`view_internal.hpp` delegate to `document`, and the `outline` member is gone.

`close()`: `document.reset();` plus the view state it already resets, `backend->reset_document()`,
`invalidate()`.

- [ ] **Step 3: Migrate the tests that read inside the control**

- `tests/test_view.cpp:624,651,1272` and `tests/test_view_input.cpp:597,643,732`: the
  `page_cache.clear()` calls become `view.core()->document->drop_cached_layouts();`; the
  `page_cache.size()/front().index` checks become `holds_layout(...)`/`layout_count()` deltas (the
  behaviour they pin: a frame lays out the pages it paints, and an evicted page is laid out again).
- `tests/test_view_input.cpp:709,724-735`: `core()->package.has_value()` becomes
  `core()->document != nullptr`; `core()->package->extract_count()` becomes
  `core()->document->package().extract_count()`.
- `tests/test_view.cpp:1257`: `core()->page_count()` stays (the wrapper).
- `tests/test_backend.cpp:1567`: `core()->page_list(2)` stays.

- [ ] **Step 4: Run to verify the pass**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests ofdview_demo`
Then: `cd build-x86 && ctest -C Debug --output-on-failure`
Expected: both entries pass. If an event-order or pixel case fails, the model's report timing or a
page box is the cause -- fix the cause, not the assertion.

- [ ] **Step 5: Commit**

```bash
git add src/view/view_internal.hpp src/view/view.cpp tests/test_view.cpp tests/test_view_input.cpp tests/test_backend.cpp
git commit -m "refactor(view): the control holds the document model"
```

---

### Task 4: The docs say where the model lives

**Files:**
- Modify: `README.md` (the layout section at :628-640, the control section's opening, the document API section's backend paragraph at :386-397), `README.zh-CN.md` (the same three places)
- Modify: `docs/superpowers/specs/2026-12-08-doc-outline-design.md`? No — it is history.

- [ ] **Step 1: Update the prose**

The layout section's line for `src/doc/` becomes "the document model and the document API's
implementation -- the package, resources, seals, layout cache and outline, with no rasteriser of
its own", and `src/view/` becomes "the control: the window, its messages, the device and where the
pages go on it, over a `DocCore`". The document API section says the rasteriser belongs to the
document handle, and the control's section says the control and the document API lay pages out
with the same model, each painting with its own backend. Both languages.

- [ ] **Step 2: Check nothing else contradicts it**

Run: `grep -rn "backend" README.md README.zh-CN.md | grep -i "own\|hold\|make" `
Expected: no sentence still says the document itself makes the rasteriser.

- [ ] **Step 3: Commit**

```bash
git add README.md README.zh-CN.md
git commit -m "docs: the document model has no rasteriser; the handle and the control do"
```
