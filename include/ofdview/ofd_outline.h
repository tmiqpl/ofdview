#ifndef OFDVIEW_OFD_OUTLINE_H
#define OFDVIEW_OFD_OUTLINE_H

// One entry of a document's outline, and how the jump it carries describes its target.
//
// The type is shared: `ofd_doc.h` hands these nodes out for a document a host opened itself, and
// `ofdview.h` hands out the same nodes for the document a control is showing. An entry is the
// document's own node, not a copy, so a host reads one definition and writes one walk whichever
// half of the API it is holding. Nothing here has a function of its own.

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// How the target of a jump describes the part of the page to show (表54).
//
// A `Goto` names a page and, by this type, says which of its four coordinates place the view in it:
// `OFD_DEST_XYZ` uses `left`, `top` and `zoom`; `OFD_DEST_FIT` frames the whole page;
// `OFD_DEST_FITH` the page's width and only `top`; `OFD_DEST_FITV` its height and only `left`;
// `OFD_DEST_FITR` the box the four coordinates make. `OFD_DEST_NONE` means the entry's action is
// not a `Goto` at all -- it opens a URI, or the entry is a plain heading -- or that it names a type
// this build does not know, in which case the page is still the page and only the box is unknown.
typedef enum ofd_dest_type {
  OFD_DEST_NONE = 0,
  OFD_DEST_XYZ,
  OFD_DEST_FIT,
  OFD_DEST_FITH,
  OFD_DEST_FITV,
  OFD_DEST_FITR
} ofd_dest_type;

// One entry of a document's outline (its bookmarks tree), and the three pointers that make the
// whole tree walkable without an index: `child` into it, `next` across it, `parent` back up.
//
// The entries are the `ofd:Outlines` tree Document.xml declares, and they are the document's own
// nodes, not copies: every pointer above points into the document, so it stays valid until the
// document is closed and is never null -- except `parent` at the top level and `child` and `next`
// where there is no child or no next sibling. Walking is therefore one loop:
//
//     for (const ofd_outline_info* n = ofd_doc_outline_first(doc); n != NULL; n = n->next)
//       for (const ofd_outline_info* c = n->child; c != NULL; c = c->next)
//         ...
//
// Document order is pre-order (an entry, then everything under it), which is also the order
// `ofd_doc_outline_at` and `ofd_view_outline_at` count in; `ofd_view_outline_first` and
// `ofd_doc_outline_first` are the two halves' ways into the same tree.
typedef struct ofd_outline_info {
  // `Title` as written, UTF-8, pointing at the document's own copy; "" -- never null -- for an
  // entry the document wrote without one. `uri` is the address a `URI` action opens, "" for every
  // entry that does not open one.
  const char* title;
  const char* uri;
  // The page the entry jumps to, counted from 0, and -1 when it names no page of this document: a
  // heading with no `Goto`, a URI action, or a page or bookmark this document does not have. An
  // entry that jumps nowhere is not a failure -- it is still part of the outline.
  int page_index;
  // How many direct children the entry has, which is what the `child` chain holds.
  int child_count;
  // `Expanded`, 1 or 0: what a host opens its tree with. 表17 gives it meaning only for an entry
  // with children; the schema defaults it to true, so only a document that says otherwise answers
  // 0.
  int expanded;
  // What activating the entry does (表17: `Actions` is the action carried out when the entry is
  // activated): the jump's `Dest@Type` and the box that type gives meaning to, in points -- 1/72
  // inch, the unit ofd_doc_page_size answers a page in -- with 0 where the document wrote none,
  // which is what 表54 defaults each coordinate to. `zoom` is 1.0 for 100%, and 0 -- the
  // standard's "absent" -- means the view keeps the zoom it has.
  ofd_dest_type dest_type;
  double left;
  double top;
  double right;
  double bottom;
  double zoom;
  // The tree around this entry: its parent (null at the top level), its first child (null when it
  // has none) and its next sibling (null at the end of a chain).
  const struct ofd_outline_info* parent;
  const struct ofd_outline_info* child;
  const struct ofd_outline_info* next;
} ofd_outline_info;

#ifdef __cplusplus
}
#endif

#endif  // OFDVIEW_OFD_OUTLINE_H
