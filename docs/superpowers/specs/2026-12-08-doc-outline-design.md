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

1. **A pdfium-shaped set of getters** -- `ofd_outline_title(node)`, `ofd_outline_page(node)`, ...
   one call per field over an opaque handle. Small functions, but the handle is opaque, so a host
   that wants its own copy of anything pays a call per field and a second allocation for the
   strings.
2. **A struct filled by index** -- `ofd_doc_outline_info(doc, index, out)`, with `parent` and
   `child_count` to rebuild the tree. No handle, but the tree is rebuilt by arithmetic a host has
   to write, and a struct handed out by value cannot carry pointers into the document without
   pointing somewhere other than at itself.
3. **The document's own nodes, linked** -- `ofd_outline_info` with `child`, `next` and `parent`,
   handed out as `const ofd_outline_info*` pointing into the document. A sidebar is one walk; the
   strings and the geometry live in the node, so nothing is copied and nothing is freed;
   `ofd_doc_outline_count` and `ofd_doc_outline_at` keep the indexed view for bindings that want an
   array.

**Chosen: 3, over 2.** The tree never changes after open, so a walk over pointers into it costs
nothing and is the shape a C host wants; the index form survives beside it for random access. The
cost is one rule to document -- the nodes are the document's and die with it, like the pointers
`ofd_page_report` answers.

## The design

`src/ofd/outline.hpp/.cpp` -- the shared, window-free layer, next to `page_layout.hpp` -- keeps the
flat, pre-order view it resolves:

```cpp
namespace ofd {
enum class DestType { None, Xyz, Fit, FitH, FitV, FitR };
struct OutlineEntry {
  std::string title;         // as written, UTF-8, possibly ""
  std::string uri;           // the address a URI action opens, "" otherwise
  int page_index{-1};        // resolved target; -1 when no page could be named
  int parent{-1};            // index of the parent entry; -1 at the top level
  int child_count{0};        // how many entries name this one as their parent
  bool expanded{true};       // `Expanded`, whose schema default is true
  DestType dest_type{DestType::None};
  float left, top, right, bottom;  // DIP; 表54's 0 where the document wrote none
  float zoom{0.0f};                // 1.0 is 100%, 0 keeps the reader's zoom
};
std::vector<OutlineEntry> load_outline(const Package& package);
}
```

`load_outline` walks `ofd:Outlines` in document order (pre-order), takes each entry's first action
this layer can follow, and resolves it: a `Dest` through `Page@ID`, a `Bookmark@Name` through
`ofd:Bookmarks`, a `URI` as the address it opens. A `PageID` no page declares, an entry with no
action, and an action of a kind a reader here cannot carry out all leave `page_index` at -1 -- an
entry that jumps nowhere is a heading in a document, not an error. Duplicate page IDs resolve to
the first page, which is what `pages()` order gives.

`src/doc/doc_core.cpp` turns that into the C API's own nodes once, at open: a `deque<OutlineNode>`
(a deque because the nodes link to each other by address and a deque never moves what it holds),
each node holding its two strings and the `ofd_outline_info` the API hands out, with the boxes
converted from millimetres to the points the API answers page geometry in. A second pass sets the
pointers, which is when the addresses are final.

`ofd_doc.h`:

```c
typedef enum ofd_dest_type {
  OFD_DEST_NONE = 0, OFD_DEST_XYZ, OFD_DEST_FIT, OFD_DEST_FITH, OFD_DEST_FITV, OFD_DEST_FITR
} ofd_dest_type;

typedef struct ofd_outline_info {
  const char* title;      /* UTF-8; until close; never null */
  const char* uri;        /* "" unless the action opens one */
  int page_index;         /* 0-based; -1 when the entry names no page of this document */
  int child_count;
  int expanded;
  ofd_dest_type dest_type;
  double left, top, right, bottom;   /* points; 表54 defaults each to 0 */
  double zoom;                       /* 1.0 is 100%; 0 = keep the reader's zoom */
  const struct ofd_outline_info* parent;  /* null at the top level */
  const struct ofd_outline_info* child;   /* first child, null when none */
  const struct ofd_outline_info* next;    /* next sibling, null at the end */
} ofd_outline_info;

int OFD_API ofd_doc_outline_count(const ofd_doc* doc);
const ofd_outline_info* OFD_API ofd_doc_outline_first(const ofd_doc* doc);
const ofd_outline_info* OFD_API ofd_doc_outline_at(const ofd_doc* doc, int index);
```

- `ofd_doc_outline_first` answers the first top-level entry, or null when the document declares no
  outline -- which is an empty outline, not a failure: the thread's last error stays `OFD_OK`.
- `ofd_doc_outline_at` answers null with `OFD_E_INVALID_ARG` for a null or closed document and an
  index outside `[0, count)`.
- The nodes, and the strings and boxes inside them, are the document's: valid until it is closed,
  invalid after.
- The structure carries no `struct_size`: like `ofd_bitmap`, a later field becomes a function of
  its own rather than an extension of this one, and the three pointers are what a copy of this
  structure may not do.

Why the destination is reported with 表54's defaults instead of "written / not written" flags: the
standard gives every coordinate the default 0 and gives `Zoom` the meaning "keep the current zoom"
when it is 0 or absent, so an attribute the document left out and one it wrote as 0 mean the same
thing. `Dest@Type` is what says which of the four coordinates matter.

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
- The three exported functions through `ofd_doc_open_memory`: count, the pointer walk
  (`child`/`next`/`parent`) against the index walk, null and closed-document and out-of-range
  answers, an outline-free document answering null with no error, and `title`/`uri` pointers that
  are `""` rather than null.
- The action: each `Dest@Type`, a box with an attribute missing (表54's 0), a `Zoom` absent (0), a
  `FitR` box, a `URI` action, a `Type` this build does not know, and the points the API answers
  millimetres in.
- The real sample (`电子文件存储格式标准(带书签).ofd`, 110 entries, 4 levels) checked by hand
  against the implementation, not committed: tests do not read files from outside the repo.
