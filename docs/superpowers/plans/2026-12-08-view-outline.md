# The control's outline and the demo's sidebar -- implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The control hands a host the outline of the document it shows, and the demo draws it in a sidebar whose items jump to their page.

**Architecture:** The outline's type moves to `include/ofdview/ofd_outline.h`; the linked-node builder moves out of `doc_core.cpp` into `src/doc/outline.{hpp,cpp}` as `ofd::doc::Outline`, which `DocCore` and `ViewCore` each hold. The control gains three reads shaped like `ofd_doc_outline_*`; the demo gains a `SysTreeView32` pane fed by them.

**Tech Stack:** C++20, C API (MSVC x86/x64), Win32 (`SysTreeView32`), CMake, and the existing `ofdview_tests` suite under both Direct2D and GDI+.

**Spec:** `docs/superpowers/specs/2026-12-08-view-outline-design.md`

## Global Constraints

- `include/ofdview/ofd_outline.h` is compiled as C by `tests/doc_header_is_c.c`: no C++ construct, no `bool`, no default argument.
- Every exported function is listed in `src/api/ofdview.def`; `tests/test_exports.cpp` fails when the headers and the list disagree.
- An `ofd_outline_info*` and its `title`/`uri` stay valid until the document is closed, and never move (the store is a `std::deque`).
- `ofd_doc_*`'s outline behaviour does not change; its existing cases in `tests/test_outline.cpp` and `tests/test_doc_api.cpp` must keep passing unmodified.
- `demo` builds with `/W4 /WX /permissive- /utf-8`; the export mode (`--export-png`) creates no frame and uses no tree.
- Build: `cmake --build build-x86 --config Debug --target ofdview_tests ofdview_demo`; test: `ctest -C Debug --output-on-failure` from `build-x86`.

## Review Focus

- **A node pointer read after `ofd_view_close`.** A host that keeps an `ofd_outline_info*` past the close reads freed memory; the design says "valid until the document is closed". A test pins the post-close *answers* (0/null), not the dangling read — state the rule in the header comments.
- **A view created and never opened.** `ofd_view_outline_count` must answer 0 and `_first` null, not read an empty optional.
- **An open that fails after a good one.** The previous document stays open, so its outline must stay too; a test opens a good package then a malformed one and re-reads the outline.
- **An entry whose `page_index` is -1.** It is in the tree, activating it does nothing, and no page changes — a heading is not a broken link.
- **`ofd_view_outline_first`'s error state.** Like the document API's, it is a success and clears the view's last error; `_at` out of range sets "outline index out of range".
- **An empty outline in the demo.** The pane is created but hidden, and the control gets the full width back, so `fapiao.ofd` looks as it did.

---

### Task 1: One header for an outline entry

**Files:**
- Create: `include/ofdview/ofd_outline.h`
- Modify: `include/ofdview/ofd_doc.h` (the `ofd_dest_type` and `ofd_outline_info` declarations, around :133-197)
- Modify: `include/ofdview/ofdview.h` (the include block, after :34)
- Test: `tests/test_view_outline.cpp` (new), `CMakeLists.txt` (the `ofdview_tests` source list)

**Interfaces:**
- Consumes: nothing.
- Produces: `ofd_dest_type` and `ofd_outline_info`, declared by `ofdview/ofd_outline.h` and reachable from both `ofdview/ofd_doc.h` and `ofdview/ofdview.h`. Field names, types and comments are unchanged.

- [ ] **Step 1: Write the failing test**

`tests/test_view_outline.cpp`, including **only** the control's header — the point of the file is that the control's header alone names an outline entry:

```cpp
// Tests for the outline of the document a control shows: the entries it hands out, the tree they
// link, and the page each one names. The control is created in a message-only window and the
// package is a real file, because ofd_view_open takes a path.

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "ofd_fixture.hpp"
#include "ofdview/ofdview.h"
#include "test_framework.hpp"
#include "window_host.hpp"

TEST(view_header_alone_names_an_outline_entry) {
  // The type belongs to both halves of the API, so the control's header has to name it without
  // the document API's header being included first.
  ofd_outline_info entry{};
  entry.title = "";
  entry.page_index = -1;
  entry.dest_type = OFD_DEST_XYZ;
  CHECK(entry.title != nullptr);
  CHECK_EQ(entry.page_index, -1);
  CHECK(entry.dest_type == OFD_DEST_XYZ);
}
```

Add `tests/test_view_outline.cpp` to the `ofdview_tests` source list in `CMakeLists.txt` (beside `tests/test_view_input.cpp`).

- [ ] **Step 2: Run it to verify the failure**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests`
Expected: compile error in `tests/test_view_outline.cpp`: `ofd_outline_info` is not a type, `OFD_DEST_XYZ` undeclared.

- [ ] **Step 3: Create `include/ofdview/ofd_outline.h` and move the declarations**

The file is `#ifndef OFDVIEW_OFD_OUTLINE_H` guarded, includes only `<stdint.h>`, wraps the two
declarations in `extern "C"` like the other public headers, and carries the block comment that
explains a node's lifetime (moved from `ofd_doc.h`) plus the `ofd_dest_type` and
`ofd_outline_info` declarations **verbatim**, comments included. Its own header comment says what
the file is: the type one outline entry has, shared by `ofd_doc_*`'s outline and the control's, so
that a host reads one definition whichever half it uses.

`ofd_doc.h` deletes those declarations from where they are and includes
`"ofdview/ofd_outline.h"` right after `"ofdview/ofd_status.h"`. `ofdview.h` includes the same
header beside its `ofd_status.h` include. Neither header keeps a second copy.

- [ ] **Step 4: Run it to verify the pass**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests ofdview_demo`
Then: `cd build-x86 && ctest -C Debug --output-on-failure`
Expected: build clean under `/W4 /WX`; both test entries pass.

- [ ] **Step 5: Commit**

```bash
git add include/ofdview/ofd_outline.h include/ofdview/ofd_doc.h include/ofdview/ofdview.h tests/test_view_outline.cpp CMakeLists.txt
git commit -m "refactor: one header declares an outline entry, for both APIs"
```

---

### Task 2: `ofd::doc::Outline`, the one builder

**Files:**
- Create: `src/doc/outline.hpp`, `src/doc/outline.cpp`
- Modify: `src/doc/doc_core.hpp` (the `OutlineNode` declaration at :28-37, `outline_` at :130-133 and the three accessors at :90-99), `src/doc/doc_core.cpp` (the `build_outline` in the anonymous namespace, around :128-200, and the constructor at :205-213)
- Modify: `CMakeLists.txt` (the `ofdview_objects` source list, after `src/ofd/outline.cpp`)
- Test: `tests/test_outline.cpp`

**Interfaces:**
- Consumes: `ofd::load_outline(const Package&) -> std::vector<ofd::OutlineEntry>`; `ofd::dip_to_pt(float) -> float`; `ofd_outline_info`, `ofd_dest_type`.
- Produces, in `namespace ofd::doc`:

```cpp
struct OutlineNode { std::string title; std::string uri; ofd_outline_info info{}; };
class Outline {
 public:
  explicit Outline(const Package& package);
  int count() const noexcept;
  const ofd_outline_info* first() const noexcept;
  const ofd_outline_info* at(int index) const noexcept;
};
```

- [ ] **Step 1: Write the failing tests**

Append to `tests/test_outline.cpp` (it already has `outline_of()` and includes `ofd/doc_core.hpp`'s
world; add `#include "doc/outline.hpp"`):

```cpp
TEST(doc_outline_nodes_link_the_tree_by_address) {
  // The C API's shape: one node per entry, pre-order, linked by child, next and parent, with the
  // title and the URI pointing at the node's own strings.
  const std::vector<std::byte> bytes = ofd::test::make_outlined_ofd(4, R"(
    <ofd:OutlineElem Title="One"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2"/></ofd:Goto>
    </ofd:Action></ofd:Actions>
      <ofd:OutlineElem Title="One.A"><ofd:Actions><ofd:Action Event="CLICK">
        <ofd:Goto><ofd:Dest Type="XYZ" PageID="4"/></ofd:Goto>
      </ofd:Action></ofd:Actions></ofd:OutlineElem>
    </ofd:OutlineElem>
    <ofd:OutlineElem Title="Two"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="1"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)");
  const ofd::Package package =
      ofd::Package::open_bytes(ofd::test::copy_bytes(bytes));
  const ofd::doc::Outline outline(package);
  REQUIRE_EQ(outline.count(), 3);
  const ofd_outline_info* const one = outline.first();
  REQUIRE(one != nullptr);
  CHECK_EQ(std::string(one->title), std::string("One"));
  CHECK_EQ(one->page_index, 1);
  CHECK_EQ(one->child_count, 1);
  REQUIRE(one->child != nullptr);
  CHECK_EQ(std::string(one->child->title), std::string("One.A"));
  CHECK_EQ(one->child->page_index, 3);
  CHECK(one->child->parent == one);
  REQUIRE(one->next != nullptr);
  CHECK_EQ(std::string(one->next->title), std::string("Two"));
  CHECK(one->next->parent == nullptr);
  CHECK(one->next->next == nullptr);
  CHECK(outline.at(-1) == nullptr);
  CHECK(outline.at(3) == nullptr);
}

TEST(doc_outline_is_empty_when_the_document_has_none) {
  const std::vector<std::byte> bytes = ofd::test::make_page_ofd(
      "<ofd:Layer/>");
  const ofd::Package package = ofd::Package::open_bytes(ofd::test::copy_bytes(bytes));
  const ofd::doc::Outline outline(package);
  CHECK_EQ(outline.count(), 0);
  CHECK(outline.first() == nullptr);
  CHECK(outline.at(0) == nullptr);
}
```

- [ ] **Step 2: Run them to verify the failure**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests`
Expected: `doc/outline.hpp` not found (or `ofd::doc::Outline` undeclared).

- [ ] **Step 3: Implement `src/doc/outline.{hpp,cpp}`**

`outline.hpp` declares `OutlineNode` and `Outline` exactly as in Interfaces, with a header comment
saying the file is the C API's shape of the outline: the nodes the document owns, linked by address,
built from the window-free `ofd::load_outline` and owned by `DocCore` and `ViewCore` alike.

`outline.cpp` moves `build_outline` from `doc_core.cpp` **verbatim** into `Outline::Outline`,
storing the result in `nodes_` (still a `std::deque`, still two passes — the second one takes the
addresses only after every node is in), and adds `count()`, `first()` and `at()` with the bounds
check `DocCore::outline_at` has today.

- [ ] **Step 4: Point `DocCore` at it**

In `src/doc/doc_core.hpp`: delete `struct OutlineNode`, `#include "doc/outline.hpp"`, and replace
`std::deque<OutlineNode> outline_` with `Outline outline_` (the header comment about the deque
moves to `outline.hpp`). The three accessors keep their bodies as one-line delegations. In
`src/doc/doc_core.cpp`: delete the anonymous-namespace `build_outline`, and make the constructor
build `outline_(package_)`.

Add `src/doc/outline.cpp` to `ofdview_objects` after `src/ofd/outline.cpp`.

- [ ] **Step 5: Run to verify the pass**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests ofdview_demo`
Then: `cd build-x86 && ctest -C Debug --output-on-failure`
Expected: clean build; both entries pass, including the existing `doc_outline_*` cases unmodified.

- [ ] **Step 6: Commit**

```bash
git add src/doc/outline.hpp src/doc/outline.cpp src/doc/doc_core.hpp src/doc/doc_core.cpp tests/test_outline.cpp CMakeLists.txt
git commit -m "refactor: one outline builder, owned by the document API"
```

---

### Task 3: The control answers the outline

**Files:**
- Modify: `src/view/view_internal.hpp` (the document members around :83-99 and the accessors around :140-160), `src/view/view.cpp` (`open()` at :391-460, `close()`), `src/api/ofdview_api.cpp` (after `ofd_view_page_count`, :198), `src/api/ofdview.def` (after `ofd_view_page_count`), `include/ofdview/ofdview.h` (after `ofd_view_page_count`, :167), `include/ofdview/ofdview.hpp` (in `View`, after `page_count()`)
- Test: `tests/test_view_outline.cpp`

**Interfaces:**
- Consumes: `ofd::doc::Outline` (Task 2), `ofd_outline_info` (Task 1), `ofd::test::make_outlined_ofd`.
- Produces:

```c
int OFD_API ofd_view_outline_count(ofd_view* view);
const ofd_outline_info* OFD_API ofd_view_outline_first(ofd_view* view);
const ofd_outline_info* OFD_API ofd_view_outline_at(ofd_view* view, int index);
```

and on `ViewCore`: `int outline_count() const noexcept; const ofd_outline_info* outline_first() const noexcept; const ofd_outline_info* outline_at(int index) const noexcept;`, and on the C++ `View`: `int outline_count() const noexcept`, `const ofd_outline_info* outline_first() const noexcept`, `const ofd_outline_info* outline_at(int index) const noexcept`.

Semantics: no document, no outline and a null handle all answer 0 / null without setting an error;
`_first` is a success that clears the view's last error; `_at` out of range answers null and records
`"outline index out of range"`; a live node stays valid, unmoved, until `ofd_view_close`.

- [ ] **Step 1: Write the failing tests**

Complete `tests/test_view_outline.cpp` with the helpers the other control tests use — a
`TemporaryPackage` (copy from `tests/test_view.cpp:53-79`), a `View` holder
(`tests/test_view.cpp:186-215`), `using ofd::test::MessageWindow;` — and these cases:

```cpp
TEST(view_outline_is_empty_before_a_document_is_opened)
TEST(view_outline_reads_the_document_it_opened)          // count, order, titles, page_index,
                                                          // child/next/parent, expanded
TEST(view_outline_at_refuses_an_index_that_is_not_an_entry)  // null + last_error text
TEST(view_outline_first_clears_an_earlier_failure)        // _at bad, then _first, last_error ""
TEST(view_outline_survives_going_to_another_page)         // title pointers equal before/after
TEST(view_outline_is_empty_after_close)
TEST(view_outline_answers_a_document_with_no_outline)     // count 0, first null, no error
TEST(view_outline_stays_when_a_later_open_fails)          // good open, then a non-package file
TEST(view_outline_replaces_the_previous_documents)        // outlined open, then plain open
```

Assertions use `make_outlined_ofd(4, …)` with the four-entry tree from Task 2's first test.
`view_outline_stays_when_a_later_open_fails` opens the outlined package, then calls `ofd_view_open`
with a file containing `"not a package"`, checks the open failed and the outline still answers 4.

- [ ] **Step 2: Declare the three functions in `ofdview.h` and add them to the test build, then verify the failure**

Declarations only — no implementation yet. Run:
`cmake --build build-x86 --config Debug --target ofdview_tests`
Expected: link error, unresolved external `ofd_view_outline_count` (and the other two).

- [ ] **Step 3: Implement the control's own**

`src/view/view_internal.hpp`: `#include "doc/outline.hpp"`, a member
`std::optional<ofd::doc::Outline> outline;` beside `package` with a comment saying what it is (the
document's outline, read once when the document opens, because a node's address is handed to the
host and nothing may move it), and the three accessors as small inline bodies.
`src/view/view.cpp`: in `open()`, after the new package is committed (`package = std::move(opened);`),
`outline.emplace(*package);` — before `relayout()`, so a throw from the layout leaves the outline
consistent with the package it names; in `close()`, `outline.reset();` beside the other state.

- [ ] **Step 4: Export them**

`src/api/ofdview_api.cpp`, after `ofd_view_page_count`:

```cpp
int OFD_API ofd_view_outline_count(ofd_view* view) {
  ViewCore* const core = ofd::ui::core_of(view);
  return core != nullptr ? core->outline_count() : 0;
}
```

`_first` answers `core->outline_first()` and clears `core->last_error` (a success, as the document
API's `_first` clears the thread's error); `_at` answers the node, or records
`"outline index out of range"` in `core->last_error` and returns null. A null view returns null and
records nothing. `src/api/ofdview.def`: the three names after `ofd_view_page_count`, in the same
order as the header.

- [ ] **Step 5: Wrap them for the demo**

`include/ofdview/ofdview.hpp`, in `class View` after `page_count()`:

```cpp
  // The document's outline, as the control hands it out: `outline_at` throws OFD_E_INVALID_ARG's
  // Error for an index that is not an entry, and the nodes stay valid until the document closes.
  int outline_count() const noexcept { return ofd_view_outline_count(view_); }
  const ofd_outline_info* outline_first() const noexcept {
    return ofd_view_outline_first(view_);
  }
  const ofd_outline_info* outline_at(int index) const { check(ofd_view_outline_at(view_, index)); }
```

(`check` returns the status's payload where it has one; if the existing `check` does not, call it and
return `ofd_view_outline_at` again — read the class's private helpers before writing this body.)

- [ ] **Step 6: Run to verify the pass**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests ofdview_demo`
Then: `cd build-x86 && ctest -C Debug --output-on-failure`
Expected: clean build; both entries pass, `dll_exports_exactly_the_functions_the_headers_declare`
included.

- [ ] **Step 7: Commit**

```bash
git add src/view/view_internal.hpp src/view/view.cpp src/api/ofdview_api.cpp src/api/ofdview.def include/ofdview/ofdview.h include/ofdview/ofdview.hpp tests/test_view_outline.cpp
git commit -m "feat: the control hands out the outline it shows"
```

---

### Task 4: The demo's sidebar

**Files:**
- Modify: `demo/main.cpp` (header comment at :1-22, `kId*` at :47, `DemoApp`'s members and helpers, `create_children()` at :365, `layout()` at :404, `command()` at :447, `open_file()` at :525, `view_event()` at :564, `handle()` at :324)
- Test: `tests/test_demo_smoke.cpp`

**Interfaces:**
- Consumes: `ofd::View::outline_count/first/at` and `ofd_outline_info` (Task 3), `ofd::test::make_outlined_ofd`.
- Produces: a `SysTreeView32` child of the frame, visible only when the open document declares an outline, whose items carry `page_index + 1` in `lParam`; activating one calls `go_to_page`.

- [ ] **Step 1: Write the failing test**

Add to `tests/test_demo_smoke.cpp`:

```cpp
TEST(demo_follows_the_documents_outline) {
  // The demo's sidebar is the outline as the control hands it out: a tree that exists only while
  // it has something to show, whose item count is the document's entry count.
  const std::filesystem::path demo = demo_binary();
  REQUIRE(!demo.empty());

  const TemporaryFile outlined(L".ofd");
  outlined.write(ofd::test::make_outlined_ofd(4, R"(
    <ofd:OutlineElem Title="One"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>
    <ofd:OutlineElem Title="Two"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="1"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)"));
  // …start the demo on it, wait for the frame, find the tree child, TVM_GETCOUNT == 2,
  // IsWindowVisible(tree) != FALSE, close the window.
  // …then the same with make_page_ofd (no outline): the frame exists, no visible tree.
}

// The window a run of the demo leaves open, found by the class the demo registers; null after
// `timeout_ms` of waiting, which is what a demo that failed to start looks like.
HWND wait_for_demo_frame(DWORD timeout_ms);
```

Implement the helper and the test's body: `CreateProcessW` with the demo and the package path (no
`CREATE_NO_WINDOW`: the run is a window this test reads), a poll of
`::FindWindowW(L"OfdViewDemoFrame", nullptr)` every 50 ms, a
`::FindWindowExW(frame, nullptr, L"SysTreeView32", nullptr)` for the pane,
`::SendMessageW(tree, TVM_GETCOUNT, 0, 0)` for the count (it takes no pointer, so it is safe to
send across processes), `::IsWindowVisible(tree)`, and `::PostMessageW(frame, WM_CLOSE, 0, 0)` then
`::WaitForSingleObject(process.hProcess, 5000)` with `::TerminateProcess` as the fallback. The test
needs `<commctrl.h>`.

Run: `cmake --build build-x86 --config Debug --target ofdview_tests ofdview_demo`
Then: run just this case — `build-x86\Debug\ofdview_tests.exe` with the filter the framework takes
(`--filter demo_follows_the_documents_outline`, as `tests/main.cpp` parses it).
Expected: FAIL — no `SysTreeView32` child, so the pane is never found.

- [ ] **Step 2: Create the pane and feed it**

In `demo/main.cpp`, beside the other ids: `constexpr int kIdOutline = 1007;` and the metrics
`kOutlineWidth = 220`. In `DemoApp`'s declaration: `HWND outline_tree_{nullptr};`,
`void sync_outline();`, `void select_outline_page(int page);`, `void activate_outline_item(HTREEITEM item);`,
`void handle_outline_notification(const NMHDR* header);` and `HTREEITEM first_item_of_page(int page)`.

In `create_children()`: create the tree with
`WC_TREEVIEWW`, `WS_CHILD | WS_TABSTOP | TVS_HASBUTTONS | TVS_HASLINES | TVS_LINESATROOT | TVS_SHOWSELALWAYS`,
id `kIdOutline`; hide it; and treat its null handle as a failure like the other controls.

In `handle()`: `case WM_NOTIFY: handle_outline_notification(reinterpret_cast<const NMHDR*>(lparam)); return 0;`
— the tree's `NM_DBLCLK` and `TVN_KEYDOWN` (VK_RETURN) are the only notifications acted on; every
other notification is ignored.

`sync_outline()`: delete every item (`TVM_DELETEITEM`, `TVI_ROOT`); if `view_` is absent or
`view_->outline_count() == 0`, `::ShowWindow(outline_tree_, SW_HIDE)` and return; otherwise insert
each entry under its parent, in document order, by walking `outline_first()`/`child`/`next` — an
`HTREEITEM` per node in a `std::vector` indexed like the pre-order walk; the item's text is
`widen(entry->title)`, its `lParam` is `entry->page_index + 1`; after a node's children are in,
collapse it when `entry->expanded == 0`; then `::ShowWindow(outline_tree_, SW_SHOW)`.

Call `sync_outline()` after a successful `open_file()`/`open_file_dialog()`/`drop_files()` — the
open path already funnels through `open_file()` — and from `view_event` for `OFD_EVENT_DOC_OPENED`
and for the document being closed. `select_outline_page(page)` selects the first item whose `lParam`
is `page + 1`, without scrolling the tree away from the selection (`TVM_SELECTITEM` with
`TVGN_CARET`), and is called from `update_page_text()` and from the page-changed event.

`activate_outline_item(item)`: `TVM_GETITEM` into a `TVITEMW` with `mask = TVIF_PARAM`; when the
`lParam` is 0 nothing happens; otherwise `view_->go_to_page(lParam - 1)` inside the same try/catch
`step_page()` uses, then `update_page_text()`.

In `layout()`: when the pane is shown, it takes `kOutlineWidth` DIP at the left of the row under the
toolbar and the control moves right of it by that width plus `kMargin`; when it is hidden the
control keeps the whole width. Both heights are the row's height, as today.

Update the file's header comment: the demo's list of what it does gains the sidebar and the jump.

- [ ] **Step 3: Run to verify the pass**

Run: `cmake --build build-x86 --config Debug --target ofdview_tests ofdview_demo`
Then: `build-x86\Debug\ofdview_tests.exe --filter demo_follows_the_documents_outline`
Expected: PASS.

- [ ] **Step 4: Run the whole suite**

Run: `cd build-x86 && ctest -C Debug --output-on-failure`
Expected: both entries pass; the existing export-mode demo cases are untouched.

- [ ] **Step 5: Commit**

```bash
git add demo/main.cpp tests/test_demo_smoke.cpp
git commit -m "feat(demo): an outline sidebar that jumps to the entry's page"
```

---

### Task 5: The docs say what the control now answers

**Files:**
- Modify: `README.md` (the outline section around :354-368 and the API table at :394; the known-limitations line at :603), `README.zh-CN.md` (the same three places, around :320-355 and :527)

- [ ] **Step 1: Update the prose and the tables**

The outline section gains one paragraph: the control hands out the same `ofd_outline_info` nodes
through `ofd_view_outline_count/first/at`, with the same lifetime (until the document is closed),
and the same "an entry that jumps nowhere is not a failure" semantics; the demo's sidebar is the
one-walk example. The API tables gain the three `ofd_view_outline_*` rows in both languages. The
known-limitations line stops listing "outlines" among the things that are modelled but unused: it
says the control reads the outline and the demo draws it, and that no reader state (which node is
expanded) is written back.

- [ ] **Step 2: Check that nothing else in the READMEs contradicts it**

Run: `grep -n "outline" README.md README.zh-CN.md`
Expected: every remaining mention is either the document API's, the control's new one, or the
limitation just reworded.

- [ ] **Step 3: Commit**

```bash
git add README.md README.zh-CN.md
git commit -m "docs: the control answers the outline, and the demo draws it"
```
