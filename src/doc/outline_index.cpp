#include "doc/outline_index.hpp"

#include <cstddef>
#include <deque>
#include <utility>
#include <vector>

#include "ofd/outline.hpp"
#include "ofd/units.hpp"

namespace ofd::doc {

Outline::Outline(const Package& package) {
  const std::vector<OutlineEntry> entries = load_outline(package);
  std::deque<OutlineNode> nodes;
  for (const OutlineEntry& entry : entries) {
    OutlineNode node;
    node.title = entry.title;
    node.uri = entry.uri;
    ofd_outline_info& info = node.info;
    info.page_index = entry.page_index;
    info.child_count = entry.child_count;
    info.expanded = entry.expanded ? 1 : 0;
    switch (entry.dest_type) {
      case DestType::Xyz:
        info.dest_type = OFD_DEST_XYZ;
        break;
      case DestType::Fit:
        info.dest_type = OFD_DEST_FIT;
        break;
      case DestType::FitH:
        info.dest_type = OFD_DEST_FITH;
        break;
      case DestType::FitV:
        info.dest_type = OFD_DEST_FITV;
        break;
      case DestType::FitR:
        info.dest_type = OFD_DEST_FITR;
        break;
      case DestType::None:
        info.dest_type = OFD_DEST_NONE;
        break;
    }
    info.left = static_cast<double>(dip_to_pt(entry.left));
    info.top = static_cast<double>(dip_to_pt(entry.top));
    info.right = static_cast<double>(dip_to_pt(entry.right));
    info.bottom = static_cast<double>(dip_to_pt(entry.bottom));
    info.zoom = static_cast<double>(entry.zoom);
    nodes.push_back(std::move(node));
  }

  // The second pass, once the deque holds every node and nothing can move again: the strings, and
  // the three pointers each entry links the tree with. `last_child[i]` is the child of `i` that the
  // next one is the sibling of, and `last_top` does the same for the entries at the top level.
  std::vector<ofd_outline_info*> last_child(nodes.size(), nullptr);
  ofd_outline_info* last_top = nullptr;
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    ofd_outline_info& info = nodes[index].info;
    info.title = nodes[index].title.c_str();
    info.uri = nodes[index].uri.c_str();
    const int parent = entries[index].parent;
    if (parent < 0) {
      if (last_top != nullptr) {
        last_top->next = &info;
      }
      last_top = &info;
      continue;
    }
    const auto slot = static_cast<std::size_t>(parent);
    info.parent = &nodes[slot].info;
    if (last_child[slot] == nullptr) {
      nodes[slot].info.child = &info;
    } else {
      last_child[slot]->next = &info;
    }
    last_child[slot] = &info;
  }
  nodes_ = std::move(nodes);
}

int Outline::count() const noexcept { return static_cast<int>(nodes_.size()); }

const ofd_outline_info* Outline::first() const noexcept {
  return nodes_.empty() ? nullptr : &nodes_.front().info;
}

const ofd_outline_info* Outline::at(int index) const noexcept {
  if (index < 0 || static_cast<std::size_t>(index) >= nodes_.size()) {
    return nullptr;
  }
  return &nodes_[static_cast<std::size_t>(index)].info;
}

}  // namespace ofd::doc
