#include "ofd/outline.hpp"

#include <cstddef>
#include <map>
#include <string>
#include <utility>

namespace ofd {
namespace {

using schema::CT_Action;
using schema::CT_Bookmark;
using schema::CT_Dest;
using schema::CT_OutlineElem;

// The page `dest` names, or -1. `PageID` is a `Page@ID` -- the string Document.xml gives the page,
// never a page index -- so it is looked up, and a document whose page IDs repeat answers the first
// page that carries that one, because `pages` is built in document order and a `map` keeps the
// first of two equal keys.
int page_of(const CT_Dest& dest, const std::map<std::string, int>& pages) {
  if (!dest.page_id.has_value()) {
    return -1;
  }
  const auto found = pages.find(*dest.page_id);
  return found != pages.end() ? found->second : -1;
}

// The page this entry jumps to: the first `Goto` it carries, resolved through the page IDs or
// through the document's named destinations. An action of another kind is not a jump at all and is
// passed over, because a heading may carry a URI beside the `Goto` that places it. A `Goto` that
// names nothing this document has answers -1 and is the entry's answer: the entry jumps nowhere,
// and a later action is not a better guess at where.
int target_of(const CT_OutlineElem& elem, const std::map<std::string, int>& pages,
              const std::map<std::string, int>& bookmarks) {
  for (const CT_Action& action : elem.actions) {
    if (action.kind == CT_Action::Kind::GotoDest && action.dest.has_value()) {
      return page_of(*action.dest, pages);
    }
    if (action.kind == CT_Action::Kind::GotoBookmark && action.bookmark.has_value()) {
      const auto found = bookmarks.find(*action.bookmark);
      return found != bookmarks.end() ? found->second : -1;
    }
  }
  return -1;
}

// Reads `siblings` and everything under them, depth first: an entry is pushed before its children,
// so the vector is in document order and a parent's children follow it directly.
void append(std::vector<OutlineEntry>& out, const std::vector<CT_OutlineElem>& siblings, int parent,
            const std::map<std::string, int>& pages, const std::map<std::string, int>& bookmarks) {
  for (const CT_OutlineElem& elem : siblings) {
    OutlineEntry entry;
    entry.title = elem.title;
    entry.page_index = target_of(elem, pages, bookmarks);
    entry.parent = parent;
    entry.child_count = static_cast<int>(elem.children.size());
    entry.expanded = elem.expanded;
    const int index = static_cast<int>(out.size());
    out.push_back(std::move(entry));
    append(out, elem.children, index, pages, bookmarks);
  }
}

}  // namespace

std::vector<OutlineEntry> load_outline(const Package& package) {
  // Every page ID the document declares, so a `Dest` can name one. A page the schema layer read
  // without an ID cannot be named by an outline and is not offered.
  std::map<std::string, int> pages;
  const std::vector<PageInfo>& declared = package.pages();
  for (std::size_t index = 0; index < declared.size(); ++index) {
    if (!declared[index].id.empty()) {
      pages.insert({declared[index].id, static_cast<int>(index)});
    }
  }

  // The named destinations, each already resolved to the page its own `Dest` names: a `Goto` that
  // goes by name lands wherever that bookmark does.
  std::map<std::string, int> bookmarks;
  for (const CT_Bookmark& bookmark : package.bookmarks()) {
    bookmarks.insert(
        {bookmark.name, bookmark.dest.has_value() ? page_of(*bookmark.dest, pages) : -1});
  }

  std::vector<OutlineEntry> entries;
  append(entries, package.outlines(), -1, pages, bookmarks);
  return entries;
}

}  // namespace ofd
