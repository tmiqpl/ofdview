#pragma once

// The document's outline -- its bookmarks tree -- flattened into document order with each entry's
// page target resolved. Nothing here needs a window, a graphics backend or a thread: it reads what
// the schema layer already parsed out of Document.xml.
//
// Document.xml nests `ofd:OutlineElem` inside `ofd:OutlineElem`, so the tree is read depth-first
// and the result is pre-order: an entry's direct children are the entries that follow it, up to
// `child_count` of them, before the next sibling. A host rebuilds a sidebar from `parent` alone.
//
// An entry's target is its first `Goto`: a `Dest` names a page by `PageID` -- a `Page@ID` string,
// never a page index -- and a `Bookmark` names one of the document's named destinations, whose own
// `Dest` is resolved the same way. An entry with no `Goto`, a `Goto` of another kind (a URI, an
// attachment, a movie), and a name no page or bookmark answers all leave `page_index` at -1: an
// entry that jumps nowhere is a heading, not a failure.

#include <string>
#include <vector>

#include "ofd/package.hpp"

namespace ofd {

// One outline entry, in document order.
struct OutlineEntry {
  // `Title` as written, UTF-8. Empty when the document wrote none, which the schema marks required
  // but does not enforce.
  std::string title;
  // The 0-based page this entry jumps to; -1 when the entry names no page of this document.
  int page_index{-1};
  // The index of the entry's parent in this same vector; -1 for a top-level one.
  int parent{-1};
  // How many direct children the entry has: the entries that follow it, in order, before the next
  // sibling.
  int child_count{0};
  // `Expanded`, whose schema default is true.
  bool expanded{true};
};

// Reads the whole outline of `package`. Never throws: a document with no `ofd:Outlines` answers an
// empty vector, and an entry whose target cannot be resolved is kept with `page_index` at -1.
std::vector<OutlineEntry> load_outline(const Package& package);

}  // namespace ofd
