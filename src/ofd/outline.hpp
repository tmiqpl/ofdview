#pragma once

// The document's outline -- its bookmarks tree -- flattened into document order with each entry's
// page target resolved. Nothing here needs a window, a graphics backend or a thread: it reads what
// the schema layer already parsed out of Document.xml.
//
// Document.xml nests `ofd:OutlineElem` inside `ofd:OutlineElem`, so the tree is read depth-first
// and the result is pre-order: an entry comes before its first child, and everything under it comes
// before its next sibling. An entry's direct children are therefore not the entries that
// immediately follow it -- a child's children sit between the two -- so `parent`, which every entry
// carries, is what rebuilds the tree, and `child_count` is how many children that index has.
//
// What activating an entry does is its first `Goto` (表17: `Actions` is the action carried out when
// the entry is activated). A `Goto` holds either a `Dest` -- which names a page by `PageID`, a
// `Page@ID` string and never a page index, and places the view in it by `Type` and up to four
// coordinates -- or the name of one of the document's bookmarks, whose own `Dest` answers the same
// way. An entry with no `Goto`, a `Goto` of another kind (a URI, an attachment, a movie), and a
// name no page or bookmark answers all leave `page_index` at -1: an entry that jumps nowhere is a
// heading, not a failure.

#include <string>
#include <vector>

#include "ofd/package.hpp"

namespace ofd {

// How a `Dest` describes the part of the page the view should show (表54).
enum class DestType {
  None,  // no `Goto`, or a `Type` this build does not know
  Xyz,   // `Left`, `Top` and `Zoom`: the top-left corner, and a zoom factor
  Fit,   // the whole page in the window
  FitH,  // the page's width in the window; only `Top` means anything
  FitV,  // the page's height in the window; only `Left` means anything
  FitR,  // the box `Left`, `Top`, `Right`, `Bottom`
};

// One outline entry, in document order.
struct OutlineEntry {
  // `Title` as written, UTF-8. Empty when the document wrote none, which the schema marks required
  // but does not enforce.
  std::string title;
  // The 0-based page this entry jumps to; -1 when the entry names no page of this document.
  int page_index{-1};
  // The index of the entry's parent in this same vector; -1 for a top-level one.
  int parent{-1};
  // How many entries name this one as their parent: how many direct children it has.
  int child_count{0};
  // `Expanded`, whose schema default is true. 表17 gives it meaning only for an entry with
  // children: what a leaf says is kept as written and means nothing.
  bool expanded{true};

  // The destination the entry jumps to, if it jumps at all.
  DestType dest_type{DestType::None};
  // The destination's box, in DIP on the page's own surface, which is the unit everything above
  // the schema layer works in: the document writes millimetres, and 表54 defaults each of these to
  // 0, which is what one it did not write reads as. Which of them `dest_type` gives meaning to is
  // 表54's business, not this structure's.
  float left{0.0f};
  float top{0.0f};
  float right{0.0f};
  float bottom{0.0f};
  // `Zoom`: 1.0 is 100%, and 0 -- the standard's "absent" -- means "keep the zoom the reader has".
  float zoom{0.0f};
  // The URI the entry opens, when its action is a `URI` rather than a `Goto`. Empty otherwise.
  std::string uri;
};

// Reads the whole outline of `package`. Never throws: a document with no `ofd:Outlines` answers an
// empty vector, and an entry whose target cannot be resolved is kept with `page_index` at -1.
std::vector<OutlineEntry> load_outline(const Package& package);

}  // namespace ofd
