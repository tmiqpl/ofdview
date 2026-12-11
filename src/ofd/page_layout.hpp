#pragma once

// The page path a window and no window share: a document's seals laid out once, and one page's
// display list built from its content, its template pages, its resources and those seals.
//
// The control and the windowless document API both come through here, so a page is one page: the
// page's own box beats the `PageArea` Document.xml declares, the templates paint in document
// order, a stamp lands where its signature places it and shows the slice its `Clip` names, and the
// one diagnostic message a page produces is worded here.
//
// Nothing in this file needs a window, a graphics backend or a thread: it reads the package and
// builds a display list.

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd/package.hpp"
#include "ofd/resources.hpp"
#include "ofd/seal_artwork.hpp"

namespace ofd {

// The document's electronic seals, laid out once when the document opens. `packages` keeps each
// stamp's own little OFD package alive for as long as its layout may be appended, one slot per
// stamp, and `lists` is what each one laid out to. A stamp that cannot be read is an empty list
// and simply does not draw.
struct SealSet {
  std::vector<SealStamp> stamps;
  // The opened impression each distinct artwork was laid out from, held for the list's node
  // references; one entry per stamp, engaged only for the first stamp of an artwork.
  std::vector<std::optional<Package>> packages;
  // One list per stamp, shared by the stamps of one artwork: the same impression is laid out once,
  // however many stamps carry it.
  std::vector<std::shared_ptr<const DisplayList>> lists;
};

// Reads and lays out every seal the package carries. Never throws: a package with no signatures
// file, a signature that cannot be read, and a stamp whose artwork cannot be opened all contribute
// nothing but their own gap.
SealSet load_seals(const Package& package);

// Puts the stamps that belong to page `index0` on top of `list`, each scaled to the Boundary its
// signature declares and cut to the slice its `Clip` names. Never throws.
void append_seals(DisplayList& list, const Package& package, const SealSet& seals, int index0);

// Lays page `index0` out: its content, its template pages in the document order the `Template`
// references appear, the resources it names, and the seals that belong to it. `report`, when it is
// not null, receives the one message this page produces when something in it was not read as the
// standard writes it -- empty when there is nothing to say. Throws PackageError when the page
// cannot be read at all.
DisplayList lay_out_page(const Package& package, const ResourceSet& resources, const SealSet& seals,
                         int index0, std::string* report);

// The message a page's text produces when runs of it were drawn with a system font the document did
// not name -- one sentence naming the page and how many runs, in the wording the control raises as
// OFD_EVENT_ERROR -- or "" when every run was drawn with the face the document's font resource
// names. `degraded` is the display list's own count.
std::string font_fallback_report(int index0, int degraded);

// Combine the parser's known missing fonts with the backend's actual substitution count.
void merge_font_fallback_report(std::string& report, int index0, int layout_count, int backend_count);

}  // namespace ofd
