#pragma once

// Electronic seals. An OFD document's visible stamp is not part of the page content: the
// signature declares a `StampAnnot` (the page it belongs to and the Boundary it covers) and
// carries the seal's artwork inside its `SignedValue`, where GB/T 33190 stores it as a whole
// little OFD package of its own -- a page of red text and paths, the seal impression.
//
// This layer finds those impressions and hands back the package bytes; laying the seal out
// and placing it is the layout pass's job. It verifies nothing: signature validation is out
// of scope for this viewer, and a seal is drawn whether or not its signature is good.

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ofd/types.hpp"

namespace ofd {

class Package;

// One signature's stamp on one page.
struct SealStamp {
  // The page the stamp belongs to, as `StampAnnot@PageRef`: a page ID, not a page index.
  std::string page_id;
  // Where the seal goes, in millimetres on that page.
  BBox boundary;
  // `StampAnnot@Clip`, in millimetres from `boundary`'s top-left corner: the part of the impression
  // this page shows. A 骑缝章 (a seal straddling the edge of a stack) stamps the same impression on
  // every page but shows one narrow slice per page, so the slices join into one seal when the pages
  // are stacked. Absent when the page shows the whole stamp.
  std::optional<BBox> clip;
  // The seal's own OFD package (a ZIP holding OFD.xml), shared by every stamp the signature
  // declares; null when the signature carries no embedded package or the one it carries cannot be
  // found. Shared so that ten thousand stamps cost one artwork, not ten thousand copies.
  std::shared_ptr<const std::vector<std::byte>> package;
  // Some generators carry the impression as a picture instead: a PNG or JPEG wrapped in the same
  // DER, with no package at all (iOFD writes the round stamp that way). Null when the artwork is
  // a package, and when there is none.
  std::shared_ptr<const std::vector<std::byte>> image;
  // The picture's own size in pixels; 0 when `image` is empty.
  int image_width{0};
  int image_height{0};
};

// Every `StampAnnot` the package's signatures declare, in signature order. Never throws: a
// package with no signatures file, a signature that cannot be read, and a SignedValue with
// no recognisable embedded OFD package all contribute nothing, and the page simply has one
// stamp fewer.
std::vector<SealStamp> extract_seal_stamps(const Package& package);

}  // namespace ofd
