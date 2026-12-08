# The document API's outline -- design

## Intent

A host that draws its own pages has no way to build a bookmark sidebar or to jump to a chapter:
the outline lives in `Document.xml` and `ofd_doc.h` says nothing about it. Issue #2 has the sample
and the data model (`ofd:Outlines` -> nested `CT_OutlineElem`, each with `Title`, `Count`,
`Expanded`, and `Actions/Action@Event=CLICK/Goto/Dest@PageID`).

The schema layer already parses all of it (`schema::Document::outlines`,
`src/ofd/schema/document.cpp:232`); `Package` keeps the model privately and exposes no accessor.
So this is a plumbing problem with one real decision in it: what the C surface looks like.

## Goals

- A host can walk the document's outline in document order and read, for each entry, its title,
  the page it points at, its parent, its child count and whether it starts expanded.
- A host can read what activating an entry does: the jump's destination (表54's `Type`, its box and
  its zoom) or the URI the entry opens.
- Nothing is allocated by the caller and nothing leaks: reading the outline takes no handle and no
  close.
- Failure is the API's existing shape: an `ofd_status` and the thread's last error.

## Non-goals

- The actions a reader cannot follow from here: `GotoA` (an attachment), `Sound` and `Movie`. They
  are recorded in the standard and nothing in this library opens an attachment or plays media.
- `Action@Region`, the clickable area of a link on a page. An outline entry is activated from a
  list, not from a region, and the page-object action model is a separate piece of work.
- Reading outlines without a document (`Bookmarks` alone are not a tree).
- The control (`ofdview.h`) -- it gets nothing; the earlier plan to retire it is on hold.

## Constraints

- The public header is C99-clean: it is compiled as C by `tests/doc_header_is_c.c`, so no C++
  type, no `bool`, no default argument.
- Every exported name goes in `src/api/ofdview.def`; `tests/test_exports.cpp` fails the suite when
  the list and the headers disagree.
- Strings the API hands out point at the library's own memory and stay valid until the document is
  closed, like `ofd_page_report`'s (which is per page and until its next call).
- `PageID` is a `Page@ID` string, not a page index (`Definitions.xsd:35`, sample: `PageID="2"` is
  the second page).

## Approaches

1. **A pdfium-shaped handle tree** -- `ofd_doc_outline_first`, `ofd_outline_first_child`,
   `ofd_outline_next`, `ofd_outline_title`, ... Seven functions, one opaque `ofd_outline*` per
   node, and a lifetime question the pages already solved once: a handle that outlives its
   document. Walking a tree through pointers is what a pdfium host knows, and it allocates nothing
   -- but it is seven entry points, an opaque handle that must be validated against a liveness flag
   on every call, and a shape bindings have to wrap one function at a time.
2. **A flat snapshot, addressed by index** -- `ofd_doc_outline_count()` and
   `ofd_doc_outline_info(doc, index, out)`. Two functions, no handle, no ownership; validity is the
   document's, checked the way `ofd_doc_page_size` checks its index. The tree is rebuilt from
   `parent` and `child_count` (document order is pre-order, so a parent's children are contiguous),
   which is one loop a host writing a sidebar writes anyway.
3. **A struct holding the whole tree, allocated by the library** -- one call, one free, and every
   later field is a struct change. Rejected: it needs a free function and a second ownership rule
   for something that never changes after open.

**Chosen: 2.** The API already answers questions by index (`ofd_doc_page_size`,
`ofd_doc_page_count`), and the outline is immutable from open to close, so a handle buys nothing
the index does not already give. It is also the smallest surface to keep documented and exported.

## The design

`src/ofd/outline.hpp/.cpp` -- the shared, window-free layer, next to `page_layout.hpp`:

```cpp
namespace ofd {
struct OutlineEntry {
  std::string title;      // as written, UTF-8, possibly ""
  int page_index{-1};     // resolved target; -1 when no page could be named
  int parent{-1};         // index of the parent entry; -1 at the top level
  int child_count{0};     // how many entries name this one as their parent
  bool expanded{true};    // `Expanded`, whose schema default is true
};
std::vector<OutlineEntry> load_outline(const Package& package);
}
```

`load_outline` walks `ofd:Outlines` in document order (pre-order), takes each entry's first
`Goto`, and resolves it: a `Dest` through `Page@ID`, a `Bookmark@Name` through
`ofd:Bookmarks/Bookmark@Name`'s own `Dest`. A `PageID` no page declares, an entry with no `Goto`,
and an action of another kind all leave `page_index` at -1 -- an entry that jumps nowhere is a
heading in a document, not an error. Duplicate page IDs resolve to the first page, which is what
`pages()` order gives.

`Package` gains two narrow accessors -- `outlines()` and `bookmarks()` -- returning the parsed
schema vectors. `DocCore` builds the flat vector once in its constructor, from the package it just
opened, and exposes `const std::vector<OutlineEntry>& outline() const noexcept`.

`ofd_doc.h` gains the struct and the two functions:

```c
typedef struct ofd_outline_info {
  const char* title;   // UTF-8; valid until the document is closed; "" when none was written
  int page_index;      // 0-based; -1 when the entry names no page of this document
  int parent;          // index of the parent entry; -1 for a top-level one
  int child_count;     // how many entries name this one as their parent
  int expanded;        // 1 unless the document wrote Expanded="false"
} ofd_outline_info;

int OFD_API ofd_doc_outline_count(const ofd_doc* doc);
ofd_status OFD_API ofd_doc_outline_info(const ofd_doc* doc, int index, ofd_outline_info* out);
```

- `ofd_doc_outline_count` answers 0 for a null or closed document, like `ofd_doc_page_count`.
- `ofd_doc_outline_info` answers `OFD_E_INVALID_ARG`, with the thread's error text, for a null or
  closed document, a null `out`, or an index outside `[0, count)`; on success it writes every
  field, and `title` is never null.
- The struct carries no `struct_size`: like `ofd_bitmap`, a later field becomes a function of its
  own rather than an extension of this one.

and, for what activating an entry does (表17: `Actions` is "the action carried out when the entry is
activated"), a second call rather than more fields on the first:

```c
typedef enum ofd_dest_type {
  OFD_DEST_NONE = 0, OFD_DEST_XYZ, OFD_DEST_FIT, OFD_DEST_FITH, OFD_DEST_FITV, OFD_DEST_FITR
} ofd_dest_type;

typedef struct ofd_action {
  ofd_dest_type dest_type;
  int page_index;
  double left, top, right, bottom;  /* points; 表54 defaults each to 0 */
  double zoom;                      /* 1.0 is 100%; 0 = keep the reader's zoom */
  const char* uri;                  /* "" unless the action opens one */
} ofd_action;

ofd_status OFD_API ofd_doc_outline_action(const ofd_doc* doc, int index, ofd_action* out);
```

Why the payload is reported with 表54's defaults instead of "written / not written" flags: the
standard gives every coordinate the default 0 and gives `Zoom` the meaning "keep the current zoom"
when it is 0 or absent, so an attribute the document left out and one it wrote as 0 mean the same
thing. `Dest@Type` is what says which of the four coordinates matter.

Units: the document writes the box in millimetres, the layer above the schema works in DIP, and
this API answers page geometry in points (`ofd_doc_page_size`), so the box is converted on the way
out -- `ofd/units.hpp` already carries both factors.

## Left out, and why

- **`Count`.** 表17 calls it "a reference value for the number of leaf nodes under this node; the
  children that actually appear govern", so `child_count` is counted from the tree and `Count` is
  not read at all.
- **`VPreferences/PageMode=UseOutlines`.** It says a reader should open with the outline showing --
  a UI decision a headless API does not make.

## Tests

- `ofd::load_outline` against a fixture package: order, nesting, titles, `Expanded`, a numeric
  `PageID` resolved through `Page@ID`, a `PageID` no page declares, a named destination, an entry
  with no action, and a document with no `ofd:Outlines` (empty vector, no throw).
- The two exported functions through `ofd_doc_open_memory`: count, order, `parent`/`child_count`
  reconstructing the tree, null and closed-document and out-of-range answers, and a title pointer
  that is `""` rather than null.
- The action: each `Dest@Type`, a box with an attribute missing (表54's 0), a `Zoom` absent (0), a
  `FitR` box, a `URI` action, a `Type` this build does not know, and the points the API answers
  millimetres in.
- The real sample (`电子文件存储格式标准(带书签).ofd`, 110 entries, 4 levels) checked by hand
  against the implementation, not committed: tests do not read files from outside the repo.
