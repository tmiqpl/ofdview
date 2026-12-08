# The document API's outline -- implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Two exported C functions that hand a windowless host the document's outline -- its
entries in document order, each with a title, the page it jumps to, its parent, and its child
count.

**Architecture:** A new window-free layer, `src/ofd/outline.cpp`, flattens the parsed
`schema::Document::outlines` into a pre-order vector of `ofd::OutlineEntry`, resolving each
`Goto` through `Page@ID` or through `ofd:Bookmarks`. `Package` exposes the two parsed schema
vectors, `DocCore` owns the flattened vector, and `src/api/ofd_doc_api.cpp` answers it by index.

**Tech Stack:** C++20 for the library, C99 for the public header, pugixml already parsed by the
schema layer, the project's own `tests/test_framework.hpp`.

**Spec:** `docs/superpowers/specs/2026-12-08-doc-outline-design.md`

## Global Constraints

- The public header `include/ofdview/ofd_doc.h` must compile as C99 -- `tests/doc_header_is_c.c`
  includes it -- so: no `bool`, no C++ type, no default arguments, no anonymous unions.
- Every new export goes in `src/api/ofdview.def`; `tests/test_exports.cpp` fails the suite when
  the `.def` and the headers disagree.
- Public strings point at the library's own memory and stay valid until `ofd_doc_close`.
- `page_index` is 0-based; an entry that names no page of this document is `-1`, never an error.
- Warnings are errors: `/W4 /WX /permissive-`, and the suite runs on both backends
  (`ofdview_tests_direct2d`, `ofdview_tests_gdiplus`).
- Build and test, from the repo root:

```
cmake --build build-x86 --config Debug --parallel
ctest --test-dir build-x86 -C Debug --output-on-failure
```

## Review Focus

- An outline entry whose `Dest@PageID` names a page the package does not have: the entry still
  appears in the tree, with `page_index == -1` (a heading that jumps nowhere is a heading).
- `Expanded` absent or `"true"`: the entry reports `expanded == 1`; only `"false"` reports 0.
- A `Goto` that names a bookmark, whose `Bookmark@Name` no `ofd:Bookmark` declares: `-1`, not a
  throw and not a silent 0.
- `title` is never null: a missing `Title` (which `Document.xsd` marks required) reads as `""`.
- A closed document's handle: both functions answer the null case (0 / `OFD_E_INVALID_ARG`) rather
  than reading freed memory.

---

### Task 1: `ofd::load_outline` and the fixture that feeds it

**Files:**
- Create: `src/ofd/outline.hpp`, `src/ofd/outline.cpp`
- Modify: `src/ofd/package.hpp` (two accessors), `CMakeLists.txt:41-66` (add `src/ofd/outline.cpp`)
- Create: `tests/test_outline.cpp`; Modify: `CMakeLists.txt:123-138` (add it to `ofdview_tests`)
- Modify: `tests/ofd_fixture.hpp`, `tests/ofd_fixture.cpp` (the package builder)

**Interfaces:**
- Consumes: `Package::pages()` (`ofd::PageInfo{id, base_loc, width_mm, height_mm}`), and from
  `Package`: `const std::vector<schema::CT_OutlineElem>& outlines() const noexcept` and
  `const std::vector<schema::CT_Bookmark>& bookmarks() const noexcept`.
- Produces:
  ```cpp
  namespace ofd {
  struct OutlineEntry {
    std::string title;
    int page_index{-1};
    int parent{-1};
    int child_count{0};
    bool expanded{true};
  };
  std::vector<OutlineEntry> load_outline(const Package& package);
  }
  ```
  and in the fixture:
  ```cpp
  // `page_count` pages with IDs "1".."N"; `outlines_xml` goes inside ofd:Outlines (empty writes
  // none) and `bookmarks_xml` inside ofd:Bookmarks.
  std::vector<std::byte> make_outlined_ofd(int page_count, std::string_view outlines_xml,
                                           std::string_view bookmarks_xml = {});
  ```

- [ ] **Step 1: Write the fixture builder**

In `tests/ofd_fixture.cpp`, next to `make_page_ofd`, write `make_outlined_ofd` with the same
`kXmlDeclaration`/`kOfdNsDeclaration` idiom: `ofd:Document` -> `ofd:CommonData` with a
`PhysicalBox` of 210 x 297 -> `ofd:Pages` holding `page_count` `ofd:Page` elements with
`ID="1".."N"` and `BaseLoc="Pages/Page_{i}/Content.xml"` -> the optional `ofd:Outlines` -> the
optional `ofd:Bookmarks` (in that order, which is `Document.xsd`'s). Each page's content is an
empty `ofd:Content`. Declare it in the header with the comment above.

- [ ] **Step 2: Write the failing test**

In `tests/test_outline.cpp` (include `"ofd/outline.hpp"`, `"ofd/package.hpp"`, `"ofd_fixture.hpp"`,
`"test_framework.hpp"`), one case:

```cpp
TEST(outline_reads_the_tree_in_document_order) {
  const std::vector<std::byte> bytes = ofd::test::make_outlined_ofd(4, R"(
    <ofd:OutlineElem Title="One"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2"/></ofd:Goto>
    </ofd:Action></ofd:Actions>
      <ofd:OutlineElem Title="One.A" Count="1" Expanded="false"><ofd:Actions>
        <ofd:Action Event="CLICK"><ofd:Goto><ofd:Dest Type="XYZ" PageID="4"/></ofd:Goto>
      </ofd:Action></ofd:Actions></ofd:OutlineElem>
      <ofd:OutlineElem Title="One.B"><ofd:Actions><ofd:Action Event="CLICK">
        <ofd:Goto><ofd:Dest Type="XYZ" PageID="3"/></ofd:Goto>
      </ofd:Action></ofd:Actions></ofd:OutlineElem>
    </ofd:OutlineElem>
    <ofd:OutlineElem Title="Two"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="1"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)");
  const ofd::Package package = ofd::Package::open_bytes(ofd::test::copy_bytes(bytes));
  const std::vector<ofd::OutlineEntry> entries = ofd::load_outline(package);
  REQUIRE(entries.size() == 4u);
  CHECK_EQ(entries[0].title, std::string("One"));
  CHECK_EQ(entries[0].page_index, 1);
  CHECK_EQ(entries[0].parent, -1);
  CHECK_EQ(entries[0].child_count, 2);
  CHECK_EQ(entries[0].expanded, true);
  CHECK_EQ(entries[1].title, std::string("One.A"));
  CHECK_EQ(entries[1].page_index, 3);
  CHECK_EQ(entries[1].parent, 0);
  CHECK_EQ(entries[1].child_count, 0);
  CHECK_EQ(entries[1].expanded, false);
  CHECK_EQ(entries[2].title, std::string("One.B"));
  CHECK_EQ(entries[2].parent, 0);
  CHECK_EQ(entries[3].title, std::string("Two"));
  CHECK_EQ(entries[3].page_index, 0);
  CHECK_EQ(entries[3].parent, -1);
}
```

- [ ] **Step 3: Run it and watch it fail**

Run: `cmake --build build-x86 --config Debug --parallel --target ofdview_tests`
Expected: a compile error -- `ofd/outline.hpp` does not exist.

- [ ] **Step 4: Write the layer**

`src/ofd/outline.hpp`: the header comment says what the file is (the outline, flattened, page
targets resolved) and that nothing here needs a window or a backend; then `OutlineEntry` and
`load_outline` exactly as in Interfaces.

`src/ofd/outline.cpp`: a recursive `append(std::vector<OutlineEntry>& out, const
std::vector<schema::CT_OutlineElem>& siblings, int parent)` that, for each sibling in order,
pushes an entry (`title`, `expanded = elem.expanded`, `parent`), records `child_count =
elem.children.size()`, and recurses into `children` with the parent index it just pushed. Set
`page_index` from the entry's first action whose `kind == schema::CT_Action::Kind::GotoDest` and
whose `dest` has a `page_id`, looked up in a `std::map<std::string, int>` built from
`package.pages()` (first page wins). For `Kind::GotoBookmark`, look the action's `bookmark` name up
in `package.bookmarks()`, and resolve that bookmark's `dest` the same way. Build both maps once
before the walk.

In `src/ofd/package.hpp`, beside `pages()`:

```cpp
  // The outline and the named destinations Document.xml declares, as the schema layer read them:
  // `load_outline()` resolves the one through the other.
  const std::vector<schema::CT_OutlineElem>& outlines() const noexcept { return document_model_.outlines; }
  const std::vector<schema::CT_Bookmark>& bookmarks() const noexcept { return document_model_.bookmarks; }
```

Add `src/ofd/outline.cpp` to `ofdview_objects` in `CMakeLists.txt` and `tests/test_outline.cpp`
to `ofdview_tests`.

- [ ] **Step 5: Run it and watch it pass**

Run: `cmake --build build-x86 --config Debug --parallel --target ofdview_tests`
then `build-x86\Debug\ofdview_tests.exe outline_reads_the_tree_in_document_order`
Expected: PASS.

- [ ] **Step 6: Add the resolution and absence cases**

One test per case, in the same file:
- `outline_keeps_an_entry_whose_page_id_is_unknown`: `PageID="99"` on a 2-page package ->
  `entries[0].page_index == -1`, entry still present.
- `outline_resolves_a_bookmark_by_name`: an entry whose `Goto` holds
  `<ofd:Bookmark Name="c2"/>` and a `ofd:Bookmarks` block declaring
  `<ofd:Bookmark Name="c2"><ofd:Dest Type="XYZ" PageID="2"/></ofd:Bookmark>` -> page index 1.
- `outline_keeps_an_entry_with_no_action`: `<ofd:OutlineElem Title="Only"/>` -> one entry, `-1`.
- `outline_is_empty_without_outlines`: `make_outlined_ofd(1, {})` -> empty vector, no throw.
- `outline_reports_expanded_unless_the_document_says_otherwise`: `Expanded="true"` -> 1,
  absent -> 1, `Expanded="false"` -> 0.

Run the binary with each name; then the whole suite.

- [ ] **Step 7: Commit**

```bash
git add src/ofd/outline.hpp src/ofd/outline.cpp src/ofd/package.hpp CMakeLists.txt tests/test_outline.cpp tests/ofd_fixture.hpp tests/ofd_fixture.cpp
git commit -m "feat: flatten a document's outline with its page targets resolved"
```

### Task 2: the two exported functions

**Files:**
- Modify: `include/ofdview/ofd_doc.h` (struct + two declarations, with the prose the rest of the
  header keeps), `src/doc/doc_core.hpp` (the vector and its accessor),
  `src/doc/doc_core.cpp` (build it at open), `src/api/ofd_doc_api.cpp` (the two functions),
  `src/api/ofdview.def` (two names)
- Modify: `tests/test_outline.cpp` (API-level cases), `README.md:305-375` and
  `README.zh-CN.md` (the document API section and its table)

**Interfaces:**
- Consumes: `ofd::load_outline(const Package&)` and `ofd::OutlineEntry` from Task 1;
  `DocHandle`/`doc_handle_of()` and `failure()`/`success()` in `src/api/ofd_doc_api.cpp`.
- Produces:
  ```c
  typedef struct ofd_outline_info {
    const char* title;
    int page_index;
    int parent;
    int child_count;
    int expanded;
  } ofd_outline_info;

  int OFD_API ofd_doc_outline_count(const ofd_doc* doc);
  ofd_status OFD_API ofd_doc_outline_info(const ofd_doc* doc, int index, ofd_outline_info* out);
  ```
  and in `DocCore`: `const std::vector<OutlineEntry>& outline() const noexcept`.

- [ ] **Step 1: Write the failing API test**

In `tests/test_outline.cpp`, using `ofd_test`'s `ofd_init(&options)` / `ofd_doc_open_memory` /
`ofd_doc_close` / `ofd_shutdown` sequence (see `tests/test_doc_api.cpp` for the exact calls):

```cpp
TEST(doc_outline_answers_by_index_and_reports_both_failures) {
  // one top-level entry with one child, opened as a document
  ...
  CHECK_EQ(ofd_doc_outline_count(document), 2);
  ofd_outline_info info{};
  REQUIRE(ofd_doc_outline_info(document, 1, &info) == OFD_OK);
  CHECK_EQ(std::string(info.title), std::string("One.A"));
  CHECK_EQ(info.parent, 0);
  CHECK_EQ(info.child_count, 0);
  CHECK_EQ(info.expanded, 1);
  ofd_outline_info none{};
  CHECK_EQ(ofd_doc_outline_info(document, 2, &none), OFD_E_INVALID_ARG);   // out of range
  CHECK_EQ(ofd_doc_outline_info(nullptr, 0, &none), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_doc_outline_info(document, 0, nullptr), OFD_E_INVALID_ARG);
  ofd_doc_close(document);
  CHECK_EQ(ofd_doc_outline_count(document), 0);                            // closed handle
  CHECK_EQ(ofd_doc_outline_info(document, 0, &none), OFD_E_INVALID_ARG);
  ofd_shutdown();
}
```

- [ ] **Step 2: Run it and watch it fail**

Run: `cmake --build build-x86 --config Debug --parallel --target ofdview_tests`
Expected: a compile error -- no `ofd_doc_outline_count`.

- [ ] **Step 3: Write the header, the core and the API**

`include/ofdview/ofd_doc.h`: put `ofd_outline_info` and the two declarations after
`ofd_doc_page_size`, with a comment in the header's own voice: where the outline comes from
(`ofd:Outlines`), that document order is pre-order so `parent` is what rebuilds the tree, what
`page_index == -1` means, that `title` is UTF-8 and lives until the document is closed, and that
the struct has no `struct_size` for the reason `ofd_bitmap` gives.

`src/doc/doc_core.hpp`: `std::vector<OutlineEntry> outline_;` and
`const std::vector<OutlineEntry>& outline() const noexcept { return outline_; }`, with a line
saying it is read once at open. `src/doc/doc_core.cpp`: `outline_ = load_outline(package_);` in
the constructor's body, after the members are moved in (before the cache is ever used).

`src/api/ofd_doc_api.cpp`:

```cpp
int OFD_API ofd_doc_outline_count(const ofd_doc* doc) {
  DocHandle* const handle = doc_handle_of(const_cast<ofd_doc*>(doc));
  return handle != nullptr ? static_cast<int>(handle->document->outline().size()) : 0;
}

ofd_status OFD_API ofd_doc_outline_info(const ofd_doc* doc, int index, ofd_outline_info* out) {
  DocHandle* const handle = doc_handle_of(const_cast<ofd_doc*>(doc));
  if (handle == nullptr || out == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no document, or no place to put the outline entry");
  }
  const std::vector<ofd::OutlineEntry>& entries = handle->document->outline();
  if (index < 0 || static_cast<std::size_t>(index) >= entries.size()) {
    return failure(OFD_E_INVALID_ARG, "outline index out of range");
  }
  const ofd::OutlineEntry& entry = entries[static_cast<std::size_t>(index)];
  out->title = entry.title.c_str();
  out->page_index = entry.page_index;
  out->parent = entry.parent;
  out->child_count = entry.child_count;
  out->expanded = entry.expanded ? 1 : 0;
  return success();
}
```

Add both names to `src/api/ofdview.def` after `ofd_doc_page_size`.

- [ ] **Step 4: Run it and watch it pass, then the whole suite**

Run: `cmake --build build-x86 --config Debug --parallel` and
`ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 2/2 tests pass, `ofdview_tests_direct2d` included -- which is where
`doc_outline_answers_by_index_and_reports_both_failures`, `test_exports.cpp` and the C99 header
check run.

- [ ] **Step 5: Document it**

`README.md`'s "The document API (headless)" section: one paragraph after `ofd_page_render`'s on
what the outline is and what a host does with it (walk `count` entries, rebuild the tree from
`parent`, jump with `page_index`), and a row in the function table
(`ofd_doc_outline_count` / `ofd_doc_outline_info`). The same two edits in `README.zh-CN.md`.

- [ ] **Step 6: Commit**

```bash
git add include/ofdview/ofd_doc.h src/doc/doc_core.hpp src/doc/doc_core.cpp src/api/ofd_doc_api.cpp src/api/ofdview.def tests/test_outline.cpp README.md README.zh-CN.md
git commit -m "feat(doc): answer a document's outline by index"
```

### Task 2b: what activating an entry does

**Files:**
- Modify: `src/ofd/outline.hpp` (`DestType`, the destination fields on `OutlineEntry`),
  `src/ofd/outline.cpp` (`apply_dest`/`apply_action`), `include/ofdview/ofd_doc.h` (`ofd_dest_type`,
  `ofd_action`, `ofd_doc_outline_action`), `src/api/ofd_doc_api.cpp`, `src/api/ofdview.def`,
  `tests/test_outline.cpp`, `README.md`, `README.zh-CN.md`

**Interfaces:**
- Produces (revised on the same branch: the by-value `ofd_doc_outline_info(doc, index, out)` was
  replaced by linked nodes, `ofd_doc_outline_first`/`_at`, so that the tree can be walked by
  pointer and nothing is copied): `ofd::DestType{None, Xyz, Fit, FitH, FitV, FitR}`; `OutlineEntry::dest_type`, `left`,
  `top`, `right`, `bottom` (DIP, 0 when the document wrote none), `zoom` (0 = keep the reader's),
  `uri`; and the exported `ofd_doc_outline_action(const ofd_doc*, int, ofd_action*)` filling
  `ofd_action{dest_type, page_index, left, top, right, bottom, zoom, uri}` with the box in points.

- [ ] **Step 1: Write the failing tests** -- one for the shared layer (each `Type`, an absent
  coordinate reading as 0, an absent `Zoom` reading as 0, a `FitR` box, a `URI` action, an unknown
  `Type`), one for the API (the same numbers in points, the failures, a heading).
- [ ] **Step 2: Watch them fail** -- `ofd::DestType` does not exist.
- [ ] **Step 3: Read `Dest@Type`/`Left`/`Top`/`Right`/`Bottom`/`Zoom` and `Action/URI` in
  `apply_action`, converting millimetres with `mm_to_dip`; convert to points in the API with
  `dip_to_pt`.** A `Goto` that names a bookmark follows the bookmark's own `Dest`.
- [ ] **Step 4: Run the suite** (`ctest --test-dir build-x86 -C Debug --output-on-failure`).
- [ ] **Step 5: Commit** -- `feat(doc): report what activating an outline entry does`.

### Task 3: the real sample, then the pull request

**Files:** none committed (a throwaway test, then `docs/superpowers/` and the PR body)

- [ ] **Step 1: Check the implementation against the sample by hand**

Copy `E:\新建文件夹\电子文件存储格式标准(带书签).ofd` to a temporary path inside the repo, add a
throwaway test that opens it with `ofd_doc_open`, walks `ofd_doc_outline_count` entries and prints
`index, parent, page_index, title`, and compare with the numbers in issue #2: 110 entries, 4
levels (23/54/28/5), entry 0 `目次` -> page 1, entry 5 `5. 概述` with `child_count == 4` and
`expanded == 0`, and the last entry `参考文献` -> page 131.

- [ ] **Step 2: Delete the throwaway test and the copied file, and confirm the suite is green**

Run: `ctest --test-dir build-x86 -C Debug --output-on-failure`
Expected: 2/2 pass, and `git status` shows no stray sample.

- [ ] **Step 3: Commit the design and the plan**

```bash
git add docs/superpowers/specs/2026-12-08-doc-outline-design.md docs/superpowers/plans/2026-12-08-doc-outline.md
git commit -m "docs: the document API's outline, designed and planned"
```

- [ ] **Step 4: Push and open the pull request**

```bash
git push -u origin feat/doc-outline
gh pr create --title "feat(doc): expose the document's outline" --body "Closes #2. ..."
```
The body names what was left out on purpose -- `Dest` geometry and `UseOutlines` -- and points at
the design doc.
