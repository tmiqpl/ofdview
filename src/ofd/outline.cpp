#include "ofd/outline.hpp"

#include <cstddef>
#include <map>
#include <string>
#include <utility>

#include "ofd/units.hpp"

namespace ofd {
namespace {

using schema::CT_Action;
using schema::CT_Bookmark;
using schema::CT_Dest;
using schema::CT_OutlineElem;

// 表54's `Type`: how the destination describes where the view should stop. A value this build does
// not know is no description at all -- the page it names is still the page, and only the box
// around it cannot be placed.
DestType dest_type_of(const std::string& type) {
  if (type == "XYZ") {
    return DestType::Xyz;
  }
  if (type == "Fit") {
    return DestType::Fit;
  }
  if (type == "FitH") {
    return DestType::FitH;
  }
  if (type == "FitV") {
    return DestType::FitV;
  }
  if (type == "FitR") {
    return DestType::FitR;
  }
  return DestType::None;
}

// Writes `dest` into `entry`: the page it names, and the box and zoom it places the view with.
// 表54 defaults every coordinate to 0 and reads a `Zoom` of 0 as "the zoom the reader has", so an
// attribute the document left out keeps the value it already had -- 0 -- rather than needing a
// flag to say it was empty.
void apply_dest(OutlineEntry& entry, const CT_Dest& dest, const std::map<std::string, int>& pages) {
  entry.dest_type = dest.type.has_value() ? dest_type_of(*dest.type) : DestType::None;
  if (dest.page_id.has_value()) {
    // `PageID` is a `Page@ID` -- the string Document.xml gives the page, never a page index -- so
    // it is looked up, and a document whose page IDs repeat answers the first page that carries
    // that one, because `pages` is built in document order and a `map` keeps the first of two
    // equal keys.
    const auto found = pages.find(*dest.page_id);
    entry.page_index = found != pages.end() ? found->second : -1;
  }
  if (dest.left.has_value()) {
    entry.left = mm_to_dip(*dest.left);
  }
  if (dest.top.has_value()) {
    entry.top = mm_to_dip(*dest.top);
  }
  if (dest.right.has_value()) {
    entry.right = mm_to_dip(*dest.right);
  }
  if (dest.bottom.has_value()) {
    entry.bottom = mm_to_dip(*dest.bottom);
  }
  if (dest.zoom.has_value()) {
    entry.zoom = *dest.zoom;
  }
}

// What activating this entry does: 表17 makes `Actions` the action carried out when the entry is
// activated, and `CT_Action`'s choice is exactly one of a `Goto`, a `URI`, an attachment, a sound
// and a movie. The first action this layer can follow answers for the entry -- a `Goto` through
// its `Dest` or through the document's named destinations, a `URI` as the address it opens -- and
// an action it cannot follow (an attachment, a sound, a movie) is passed over: a heading that also
// carries one still has no target here. An entry with no action at all reads as a heading.
void apply_action(OutlineEntry& entry, const CT_OutlineElem& elem,
                  const std::map<std::string, int>& pages,
                  const std::map<std::string, const CT_Dest*>& bookmarks) {
  for (const CT_Action& action : elem.actions) {
    if (action.kind == CT_Action::Kind::GotoDest) {
      if (action.dest.has_value()) {
        apply_dest(entry, *action.dest, pages);
      }
      return;
    }
    if (action.kind == CT_Action::Kind::GotoBookmark) {
      if (!action.bookmark.has_value()) {
        return;
      }
      // A named destination the document does not declare, or one it declares without a `Dest`,
      // leads nowhere: the entry keeps what it had, which is -1 and no destination type.
      const auto found = bookmarks.find(*action.bookmark);
      if (found != bookmarks.end() && found->second != nullptr) {
        apply_dest(entry, *found->second, pages);
      }
      return;
    }
    if (action.kind == CT_Action::Kind::Uri) {
      if (action.uri.has_value()) {
        entry.uri = *action.uri;
      }
      return;
    }
  }
}

// Reads `siblings` and everything under them, depth first: an entry is pushed before its children,
// so the vector is in document order and a parent's children follow it directly.
void append(std::vector<OutlineEntry>& out, const std::vector<CT_OutlineElem>& siblings, int parent,
            const std::map<std::string, int>& pages,
            const std::map<std::string, const CT_Dest*>& bookmarks) {
  for (const CT_OutlineElem& elem : siblings) {
    OutlineEntry entry;
    entry.title = elem.title;
    entry.parent = parent;
    entry.child_count = static_cast<int>(elem.children.size());
    entry.expanded = elem.expanded;
    apply_action(entry, elem, pages, bookmarks);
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

  // The named destinations, each pointing at its own `Dest` unresolved: a `Goto` that goes by name
  // lands wherever that bookmark does, and answers the same box and zoom.
  std::map<std::string, const CT_Dest*> bookmarks;
  for (const CT_Bookmark& bookmark : package.bookmarks()) {
    bookmarks.insert({bookmark.name, bookmark.dest.has_value() ? &*bookmark.dest : nullptr});
  }

  std::vector<OutlineEntry> entries;
  append(entries, package.outlines(), -1, pages, bookmarks);
  return entries;
}

}  // namespace ofd
