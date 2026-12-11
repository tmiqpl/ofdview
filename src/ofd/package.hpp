#pragma once

// The OFD package layer: the ZIP container, its entry list and the page list.
//
// open() reads OFD.xml, follows the first DocBody to its Document.xml and exposes the
// pages with the size declared in the document's PageArea, together with the template pages
// the document declares by ID. Nothing deeper is read up front: the declared PublicRes and
// DocumentRes are only resolved to their entry names, and both resource documents and the
// page contents are parsed on first use.
//
// Every parsed pugi::xml_document is owned by the Package, and only the last few page
// documents stay parsed, so a returned pugi::xml_node is valid until that page's entry is
// evicted: copy what is needed while it is there.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/schema/document.hpp"
#include "ofd/schema/ofd.hpp"
#include "ofd/types.hpp"
#include "ofd/zip.hpp"
#include "pugixml.hpp"

namespace ofd {

// Every failure of this layer, including a rejected ZIP container or a package entry
// that fails its CRC check.
struct PackageError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

class Package {
 public:
  // Reads the whole file into memory; throws PackageError when it cannot be read or is
  // not an OFD package.
  static Package open_file(const std::filesystem::path& path);

  // Takes ownership of the archive bytes; throws PackageError when they are not a ZIP
  // container, when OFD.xml or Document.xml is missing or not well formed, when
  // Document.xml declares a PhysicalBox that is not "x0 y0 x1 y1" or that covers no
  // area, or when a page has no usable BaseLoc.
  static Package open_bytes(std::vector<std::byte> bytes);

  // Move-only: the ZIP reader is a non-owning view of the bytes and the XML documents
  // are owned here, so a copy would either dangle or have to re-parse everything.
  Package(const Package&) = delete;
  Package& operator=(const Package&) = delete;
  Package(Package&&) = default;
  Package& operator=(Package&&) = default;

  // Page list in document order, sized from the Document.xml PageArea. A document
  // without a PageArea leaves both sizes at 0.
  const std::vector<PageInfo>& pages() const noexcept { return pages_; }

  // The `ofd:Document` element of Document.xml; never empty after a successful open.
  pugi::xml_node document() const noexcept;

  // The outline and the named destinations Document.xml declares, as the schema layer read them:
  // `load_outline()` resolves an outline entry's jump through the one and the other.
  const std::vector<schema::CT_OutlineElem>& outlines() const noexcept {
    return document_model_.outlines;
  }
  const std::vector<schema::CT_Bookmark>& bookmarks() const noexcept {
    return document_model_.bookmarks;
  }

  // The `ofd:Res` root of the document's first PublicRes when Document.xml declares one, an
  // empty node otherwise: test it with .empty(). Parsed on first use and never throws,
  // so a declared PublicRes that is missing, corrupt or not well formed reads as absent
  // -- reporting it is the resource layer's job.
  pugi::xml_node public_res_xml() const noexcept;

  // Entry name of the document's first PublicRes relative to the package root
  // ("Doc_0/Res/PublicRes.xml"), empty when Document.xml declares none. Present whether
  // or not that entry could be read.
  std::string_view public_res_entry() const noexcept;

  // Every PublicRes Document.xml declares, in document order. The schema allows any number,
  // and real packages merge several documents -- a converted page keeps a `PublicRes` of its
  // own beside the invoice's -- so all of them are read.
  const std::vector<std::string>& public_res_entries() const noexcept {
    return public_res_entries_;
  }

  // Entry name of the document's first DocumentRes relative to the package root, empty when
  // Document.xml declares none. Only the name is resolved here; the XML document is
  // read and parsed by the resource layer.
  std::string_view document_res_entry() const noexcept;

  // Every DocumentRes Document.xml declares, in document order; its entries override the
  // PublicRes ones with the same ID.
  const std::vector<std::string>& document_res_entries() const noexcept {
    return document_res_entries_;
  }

  // Entry name of the document's signatures file (OFD.xml's `ofd:Signatures`), resolved
  // against the package root, empty when the document is unsigned. Only the name is
  // resolved here; the signature layer reads and parses it.
  std::string_view signatures_entry() const noexcept { return signatures_entry_; }

  // The `ofd:Page` root of one page's Content.xml, parsed on first use and kept while the
  // reader is around that page. Throws PackageError for an out-of-range index or an
  // unreadable page. The node is valid until that page's entry is evicted -- at most
  // kPageDocCacheLimit pages stay parsed -- so a caller copies what it needs instead of
  // holding the node across another page's read.
  pugi::xml_node page_content_xml(std::size_t page0) const;

  // Entry name of the template page Document.xml declares with ID `id`, resolved against
  // the document directory; empty when the document declares no such template. The lookup
  // builds the string key the map is ordered by, so it is not noexcept.
  std::string_view template_page_entry(std::string_view id) const;

  // The `ofd:Page` root of template page `id` -- a page a page's `ofd:Template` reference
  // points at. Empty when Document.xml declares no such ID, or when the entry it names is
  // missing or does not hold an `ofd:Page`. Shares the bounded page-document cache with
  // page_content_xml(), and its node has the same lifetime. Throws PackageError only when
  // the entry cannot be read at all.
  pugi::xml_node template_page_xml(std::string_view id) const;

  // How many page content documents stay parsed at once: the pages a reader is moving
  // between, without every page of a long document costing its XML for as long as the file
  // is open. The page that falls out is read and parsed again when it comes back.
  static constexpr std::size_t kPageDocCacheLimit = 8;

  // How many bytes of decompressed entries are kept for the next read. A page's images and
  // fonts are read out of the archive every time that page is laid out -- a zoom, a resize
  // and a page change all do it -- so the bytes are kept instead of inflated again. 64 MB
  // holds the working set of the pages a view shows and is small enough that no document can
  // make the viewer hold all of itself.
  static constexpr std::size_t kEntryCacheBudget = std::size_t{64} * 1024 * 1024;

  // Raw bytes of one archive entry, named as in the archive
  // ("Doc_0/Pages/Page_0/Content.xml") and matched case-insensitively. Throws
  // PackageError when the entry is missing or fails its size or CRC check. Always
  // decompresses: this is the primitive the rest of the layer reads through.
  std::vector<std::byte> read_entry(std::string_view name) const;
  // Size declared by the validated directory, without inflating the entry.
  std::optional<std::size_t> entry_size(std::string_view name) const noexcept;

  // The same bytes, from the cache when it holds them: what a page's layout reads its fonts
  // and images through, so laying the same page out again costs a copy rather than an
  // inflate. `name` is matched exactly -- read_entry() decides case-insensitively which entry
  // that is -- and an entry larger than the whole budget is handed back uncached. Throws what
  // read_entry() throws.
  std::vector<std::byte> read_entry_cached(std::string_view name) const;

  // Test seam: how many bytes read_entry_cached() may keep. The default is
  // kEntryCacheBudget; a test drives eviction with a budget of a few bytes rather than
  // building a package of 64 MB of entries.
  void set_entry_cache_budget(std::size_t bytes) noexcept { entry_cache_budget_ = bytes; }

  // Test seam: how many entries were really decompressed, which is how a test proves an entry
  // came out of the cache. Nothing in the library reads it.
  int extract_count() const noexcept { return extract_count_; }

 private:
  explicit Package(std::unique_ptr<std::vector<std::byte>> bytes);

  void load_document_metadata();
  void load_xml(pugi::xml_document& out, std::string_view entry_name) const;
  void load_public_res() const noexcept;
  // The content document held for `entry_name`, parsed into the bounded cache on first use.
  // The reference is valid until that entry is evicted, exactly like page_content_xml()'s
  // node; the caller reads its root while it is there.
  pugi::xml_document& content_document(std::string_view entry_name) const;

  // One decompressed entry kept for the next read, with the tick it was last asked for: the
  // least recently used one is what makes room when the budget is full.
  struct CachedEntry {
    std::string name;
    std::vector<std::byte> bytes;
    std::uint64_t used{0};
  };

  // The ZIP reader holds a span into these bytes, so the buffer lives behind a pointer:
  // moving the Package moves the pointer and leaves the span valid.
  std::unique_ptr<std::vector<std::byte>> bytes_;
  ZipArchive archive_;
  std::vector<PageInfo> pages_;
  // The template pages Document.xml declares, keyed by ID: entry names already resolved
  // against the document directory.
  std::map<std::string, std::string> template_entries_;
  pugi::xml_document document_;
  // The typed document tree the package was built from: the layers above read what a page needs,
  // and this keeps what the document itself says without going back to the XML.
  schema::OFD ofd_model_;
  schema::Document document_model_;
  // The PublicRes and DocumentRes entries named by Document.xml, already resolved
  // against the document directory; empty when the document declares none.
  std::vector<std::string> public_res_entries_;
  std::vector<std::string> document_res_entries_;
  std::string signatures_entry_;
  mutable std::optional<pugi::xml_document> public_res_;
  mutable bool public_res_tried_{false};
  // The page content documents parsed so far, and their entries in the order they were parsed,
  // oldest first: the one kPageDocCacheLimit pushes out is dropped from both. Template pages
  // share this cache, because a template is a content document like a page.
  mutable std::map<std::string, pugi::xml_document> page_docs_;
  mutable std::vector<std::string> page_doc_order_;
  // The decompressed entries kept for the next read.
  mutable std::vector<CachedEntry> entry_cache_;
  mutable std::uint64_t cache_tick_{0};
  mutable std::size_t cache_bytes_{0};
  std::size_t entry_cache_budget_{kEntryCacheBudget};
  mutable int extract_count_{0};
};

}  // namespace ofd
