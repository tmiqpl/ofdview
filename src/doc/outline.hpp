#pragma once

// The document's outline as the C API hands it out: one node per entry, linked by address, with the
// boxes converted to the points the API answers page geometry in.
//
// This is the shape both halves of the API answer: `DocCore` keeps one for a document a host opened
// itself, and the control keeps one for the document it is showing, so a sidebar written against
// `ofdview/ofd_outline.h` walks either tree with the same loop. Nothing here needs a window, a
// backend or a thread: the entries come from the window-free `ofd::load_outline`
// (`ofd/outline.hpp`), read once when the document opens.

#include <deque>
#include <string>

#include "ofd/package.hpp"
#include "ofdview/ofd_outline.h"

namespace ofd::doc {

// One outline entry: the node the document hands out, with its two strings beside it so that the
// pointers inside `info` never point at a temporary.
struct OutlineNode {
  std::string title;
  std::string uri;
  ofd_outline_info info{};
};

// The whole outline, in document order: pre-order, so `at(index)` is the entry
// `ofd_doc_outline_at` and `ofd_view_outline_at` count to. A deque and not a vector: the nodes link
// to each other by address, and a deque never moves what it holds.
class Outline {
 public:
  // Reads `package`'s outline and resolves every entry's page. A document with no `ofd:Outlines`
  // makes an outline with nothing in it, which is an empty outline and not a failure.
  explicit Outline(const Package& package);

  int count() const noexcept;
  const ofd_outline_info* first() const noexcept;
  // The entry `index` in document order, or null when there is no such entry.
  const ofd_outline_info* at(int index) const noexcept;

 private:
  std::deque<OutlineNode> nodes_;
};

}  // namespace ofd::doc
