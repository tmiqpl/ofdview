# The control's outline, and the demo's sidebar -- design

## Intent

The document API's outline landed in #3 and #2's answer said plainly what it left out: `View: 不动`.
So a host that shows pages through the control still cannot build a bookmark sidebar, and the demo
(`demo/main.cpp`) still has nothing but prev/next and a page list. Issue #4 is that gap.

The shape is decided: **Doc is the owner**. The type, the builder and the semantics of an outline
entry live on the document side; the control holds one of the same objects and answers the same
questions. #5 will later make the control hold a whole `DocCore`; this round only stops the outline
from being written twice.

## Goals

- `ofdview.h` and `ofd_doc.h` name an outline entry through one shared header, so a host reads one
  definition whichever half of the API it uses.
- One builder: `ofd::load_outline` stays the window-free resolution, and the linked `ofd_outline_info`
  nodes it becomes are built by one piece of code used by both `DocCore` and `ViewCore`.
- The control answers `ofd_view_outline_count` / `ofd_view_outline_first` / `ofd_view_outline_at`
  with the same values, the same pointer lifetime and the same failure semantics as the document
  API's three.
- The demo shows the outline in a tree pane and jumps to the entry's page when one is activated.
- No behaviour changes for `ofd_doc_*`: its own tests pin the outline it already hands out.

## Non-goals

- `Dest`'s landing point: `Left` / `Top` / `Right` / `Bottom` place the view inside the page, and the
  control has no horizontal scroll and no "scroll to a document point" call. A `Goto` that says
  `Left=20` is followed to its page and nowhere within it. Separately actionable once the control
  grows that call.
- `Dest`'s `Zoom` applied on activation. The value is handed out; the demo keeps the reader's zoom,
  which is what 表54 says 0 means and what a reader that jumps between chapters usually wants.
- `VPreferences/PageMode=UseOutlines`. The schema reads it; nothing here changes a host's window
  layout because of it.
- The control holding a `DocCore` (issue #5), and any edit of the outline.
- Actions other than `Goto` and `URI`: `GotoA`, `Sound` and `Movie` stay unopened, as in #3.

## Constraints

- `include/ofdview/ofd_outline.h` is read by a C compiler (`tests/doc_header_is_c.c`): no C++
  construct, no `bool`, no default argument.
- Every exported function is listed in `src/api/ofdview.def`; `tests/test_exports.cpp` fails the
  suite when the headers and the list disagree, in either direction.
- A node's title and URI point at the document's own memory and stay valid until the document is
  closed -- the guarantee #3's design made, now made by the control too.
- Nodes never move: the store is a `std::deque`, as `DocCore` already keeps it.
- `demo` builds with `/W4 /WX /permissive- /utf-8`; the export mode (`--export-png`) creates no
  frame and must stay untouched by the sidebar.
- The demo is a host, so it only uses the public API: no include of `src/` headers.

## Approaches

1. **The control answers flat values** -- a private `ofd_view_outline_entry` struct per index, with
   `parent` as an index. The control needs only `load_outline` and a vector. Rejected: the shape
   forks from the document's, so a host that reads both halves learns two shapes, and the tree is
   rebuilt by arithmetic in the demo -- the thing #3's linked nodes exist to avoid.
2. **`doc::Outline` owns the nodes; both halves hold one** -- the linked type moves to a shared
   public header, the node builder moves out of `doc_core.cpp` into `src/doc/outline.{hpp,cpp}`,
   `DocCore` and `ViewCore` each keep a `doc::Outline`. **Chosen.** One builder, one shape, one set of
   semantics; `DocCore` changes from "holds the deque" to "holds the object that holds the deque",
   which is a mechanical edit its existing tests already pin.
3. **The control holds a `DocCore`** -- outlined in #5. Rejected here: it needs `DocCore` to borrow
   the control's backend and a declared-page-size query, and it turns a sidebar into a refactor of
   the whole document model. Correct, but it is its own round.

### Where the shared builder lives

`src/doc/outline.{hpp,cpp}`, not `src/ofd/`. The file's product is the C API's shape
(`ofd_outline_info` with its addresses and its points), so it belongs beside the document API that
owns that shape; the window-free resolution (`ofd::load_outline`, `ofd::OutlineEntry`, DIP) stays in
`src/ofd/outline.{hpp,cpp}` where it is. `src/ofd` includes no public header today and this keeps it
that way; the cost is that `src/view` includes a sibling module's header, which is what a shared
model is.

## The shape

```c
/* include/ofdview/ofd_outline.h -- included by ofd_doc.h and ofdview.h */
typedef enum ofd_dest_type { OFD_DEST_NONE = 0, OFD_DEST_XYZ, OFD_DEST_FIT,
                             OFD_DEST_FITH, OFD_DEST_FITV, OFD_DEST_FITR } ofd_dest_type;
typedef struct ofd_outline_info { /* unchanged fields, unchanged comments */ } ofd_outline_info;
```

`ofd_doc.h` drops the two declarations and includes `ofdview/ofd_outline.h`; `ofdview.h` includes it
and declares:

```c
int OFD_API ofd_view_outline_count(ofd_view* view);
const ofd_outline_info* OFD_API ofd_view_outline_first(ofd_view* view);
const ofd_outline_info* OFD_API ofd_view_outline_at(ofd_view* view, int index);
```

Semantics, copied from `ofd_doc_outline_*` deliberately: a view with no document and a document
with no outline both answer 0 and null, without a failure; `_first` clears the last error (the
document API clears the thread's, the control clears its own), an out-of-range `_at` answers null
and records "outline index out of range" in the view's last error; a null `view` answers 0 / null
and has nowhere to record anything.

`src/doc/outline.hpp`:

```cpp
namespace ofd::doc {
struct OutlineNode { std::string title, uri; ofd_outline_info info{}; };
class Outline {
 public:
  explicit Outline(const Package& package);   // build(); throws what load_outline throws (nothing)
  int count() const noexcept;
  const ofd_outline_info* first() const noexcept;
  const ofd_outline_info* at(int index) const noexcept;
 private:
  std::deque<OutlineNode> nodes_;
};
}
```

`DocCore` holds one and its three accessors delegate to it; `ViewCore` holds
`std::optional<doc::Outline> outline: optional because "no document" is a control that was created
but never opened, and `Outline` is built from a package and has no empty state.

The C++ wrapper (`include/ofdview/ofdview.hpp`) gains the three reads on `View`, because the demo
uses the wrapper and not the C calls directly.

## The demo

- A `SysTreeView32` child of the frame, left of the control, `TVS_HASBUTTONS | TVS_HASLINES |
  TVS_LINESATROOT | TVS_SHOWSELALWAYS`, fixed 220 DIP wide, in the row under the toolbar.
- Built from the document's outline after `open()` and emptied by `close()`; a document with no
  outline hides the pane and gives its width back to the control, so `fapiao.ofd` looks exactly as it
  does today.
- An item's text is the node's `title` widened from UTF-8; its page index travels in the item's
  `lParam` (as `page_index + 1`, so 0 can mean "no page"). Children are inserted under their parent,
  and the state the document declares is set after they are in: a tree a control builds arrives
  collapsed, so an entry the document left open has to be opened here and `Expanded=false` closed.
- Activating an item -- a click on its label or icon, or Enter on the selection -- calls
  `go_to_page(page)`; an entry with no page does nothing and is the only thing a click on a heading
  can do. The press is read in front of the control's own window procedure because a tree view's
  click notification carries no point and its double-click notification carries no item: the
  point is the only thing that says which entry the reader pointed at, and the label-or-icon test
  the only thing that tells an entry from the expand button beside it.
- A page change from any source (combo, keys, outline click) selects the first outline item that
  names the page being shown, so the pane follows the reader like a reader's sidebar.
- `WM_NOTIFY` reaches a handler; the frame's `layout()` splits the row under the toolbar into the
  pane and the control.

## What is left to the builder

The demo's exact metrics and the tree's event plumbing (`TVN_ITEMEXPANDED` is not needed: the
document is the source of `expanded`, and the demo does not write it back). The C++ wrapper's
method placement. The wording of the README tables.
