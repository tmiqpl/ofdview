#include "ofd/package.hpp"

#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/file_io.hpp"
#include "ofd/package_paths.hpp"
#include "ofd/schema/document.hpp"
#include "ofd/schema/ofd.hpp"
#include "ofd/xml.hpp"

namespace ofd {
namespace {

using detail::package_entry_directory;
using detail::resolve_package_entry;

// Entry names of every `CommonData` resource reference, in document order: an entry's name is
// relative to its BaseLoc, which is itself relative to the document directory. A reference with no
// name is skipped, which merely leaves that resource absent.
std::vector<std::string> res_entries(const std::vector<schema::ResRef>& references,
                                     std::string_view doc_dir) {
  std::vector<std::string> entries;
  for (const schema::ResRef& reference : references) {
    if (reference.loc.empty()) {
      continue;
    }
    // A document is free to leave the BaseLoc out -- a real e-invoice writes
    // `<ofd:DocumentRes>DocumentRes.xml</ofd:DocumentRes>` -- and then the name is relative to the
    // document directory directly.
    const std::string dir =
        reference.base_loc ? resolve_package_entry(doc_dir, *reference.base_loc)
                           : std::string(doc_dir);
    entries.push_back(resolve_package_entry(dir, reference.loc));
  }
  return entries;
}

// The `ofd:Page` root of a page content document, which is the only shape the later layers accept.
pugi::xml_node page_root(pugi::xml_document& doc, std::string_view entry_name) {
  const pugi::xml_node root = xml::child(doc, xml::kOfdNs, "Page");
  if (!root) {
    throw PackageError("OFD package: " + std::string(entry_name) + " has no ofd:Page root");
  }
  return root;
}

}  // namespace

Package::Package(std::unique_ptr<std::vector<std::byte>> bytes)
    : bytes_(std::move(bytes)), archive_(ZipArchive::open(*bytes_)) {}

Package Package::open_file(const std::filesystem::path& path) {
  return open_bytes(detail::read_file_bytes<PackageError>(path));
}

Package Package::open_bytes(std::vector<std::byte> bytes) {
  if (bytes.size() > detail::kMaxDocumentBytes) {
    throw PackageError("OFD package: document exceeds the supported byte budget");
  }
  std::unique_ptr<std::vector<std::byte>> owned =
      std::make_unique<std::vector<std::byte>>(std::move(bytes));
  try {
    Package package(std::move(owned));
    package.load_document_metadata();
    return package;
  } catch (const ZipError& error) {
    throw PackageError(std::string("OFD package: ") + error.what());
  }
}

pugi::xml_node Package::document() const noexcept {
  return xml::child(document_, xml::kOfdNs, "Document");
}

pugi::xml_node Package::public_res_xml() const noexcept {
  load_public_res();
  if (!public_res_) {
    return pugi::xml_node();
  }
  return xml::child(*public_res_, xml::kOfdNs, "Res");
}

std::string_view Package::public_res_entry() const noexcept {
  return public_res_entries_.empty() ? std::string_view{}
                                     : std::string_view(public_res_entries_.front());
}

std::string_view Package::document_res_entry() const noexcept {
  return document_res_entries_.empty() ? std::string_view{}
                                       : std::string_view(document_res_entries_.front());
}

void Package::load_public_res() const noexcept {
  if (public_res_tried_) {
    return;
  }
  // Set before parsing, so a failed attempt is not repeated on the next call.
  public_res_tried_ = true;
  if (public_res_entries_.empty()) {
    return;
  }
  try {
    pugi::xml_document doc;
    load_xml(doc, public_res_entries_.front());
    if (xml::child(doc, xml::kOfdNs, "Res")) {
      public_res_.emplace(std::move(doc));
    }
  } catch (const PackageError&) {
    // A resource this layer does not owe: public_res_xml() reports it as absent.
  }
}

pugi::xml_node Package::page_content_xml(std::size_t page0) const {
  if (page0 >= pages_.size()) {
    throw PackageError("OFD package: page " + std::to_string(page0) + " is out of range (" +
                       std::to_string(pages_.size()) + " pages)");
  }
  const std::string& entry_name = pages_[page0].base_loc;
  return page_root(content_document(entry_name), entry_name);
}

std::string_view Package::template_page_entry(std::string_view id) const {
  const auto found = template_entries_.find(std::string(id));
  return found == template_entries_.end() ? std::string_view{} : std::string_view(found->second);
}

pugi::xml_node Package::template_page_xml(std::string_view id) const {
  const std::string entry(template_page_entry(id));
  if (entry.empty()) {
    return pugi::xml_node();
  }
  // A template entry that is not an ofd:Page document paints nothing; parsing it is the
  // caller's job only when it is one, so the shape is checked here.
  return xml::child(content_document(entry), xml::kOfdNs, "Page");
}

pugi::xml_document& Package::content_document(std::string_view entry_name) const {
  const std::string name(entry_name);
  const std::map<std::string, pugi::xml_document>::iterator cached = page_docs_.find(name);
  if (cached != page_docs_.end()) {
    return cached->second;
  }

  pugi::xml_document doc;
  load_xml(doc, name);
  // The oldest document makes room for this one. The node handed back points into the
  // document kept here, so a caller holding one across another read may be holding a
  // document that has just been evicted: what is needed has to be copied while it is there.
  if (page_docs_.size() >= kPageDocCacheLimit) {
    page_docs_.erase(page_doc_order_.front());
    page_doc_order_.erase(page_doc_order_.begin());
  }
  const std::map<std::string, pugi::xml_document>::iterator inserted =
      page_docs_.emplace(name, std::move(doc)).first;
  page_doc_order_.push_back(name);
  return inserted->second;
}

std::optional<std::size_t> Package::entry_size(std::string_view name) const noexcept {
  const ZipEntry* entry = archive_.find(name);
  return entry != nullptr ? std::optional<std::size_t>(static_cast<std::size_t>(entry->uncompressed_size))
                          : std::nullopt;
}

std::vector<std::byte> Package::read_entry(std::string_view name) const {
  const ZipEntry* const entry = archive_.find(name);
  if (entry == nullptr) {
    throw PackageError("OFD package: no entry named \"" + std::string(name) + "\"");
  }
  try {
    std::vector<std::byte> bytes = archive_.extract(*entry);
    ++extract_count_;
    return bytes;
  } catch (const ZipError& error) {
    throw PackageError("OFD package: entry \"" + std::string(name) + "\" is corrupt: " +
                       error.what());
  }
}

std::vector<std::byte> Package::read_entry_cached(std::string_view name) const {
  const std::uint64_t tick = ++cache_tick_;
  for (CachedEntry& cached : entry_cache_) {
    if (cached.name == name) {
      cached.used = tick;
      return cached.bytes;
    }
  }

  std::vector<std::byte> bytes = read_entry(name);
  const std::size_t size = bytes.size();
  // An entry bigger than the whole budget is handed back uncached: keeping it would evict every
  // entry that does fit, for one nothing else shares the budget with.
  if (size > entry_cache_budget_) {
    return bytes;
  }
  while (!entry_cache_.empty() && cache_bytes_ + size > entry_cache_budget_) {
    std::size_t oldest = 0;
    for (std::size_t index = 1; index < entry_cache_.size(); ++index) {
      if (entry_cache_[index].used < entry_cache_[oldest].used) {
        oldest = index;
      }
    }
    cache_bytes_ -= entry_cache_[oldest].bytes.size();
    entry_cache_.erase(entry_cache_.begin() + static_cast<std::ptrdiff_t>(oldest));
  }
  cache_bytes_ += size;
  entry_cache_.push_back(CachedEntry{std::string(name), std::move(bytes), tick});
  return entry_cache_.back().bytes;
}

void Package::load_document_metadata() {
  pugi::xml_document ofd_doc;
  load_xml(ofd_doc, "OFD.xml");

  const pugi::xml_node ofd_root = xml::child(ofd_doc, xml::kOfdNs, "OFD");
  if (!ofd_root) {
    throw PackageError("OFD package: OFD.xml has no ofd:OFD root");
  }
  try {
    ofd_model_ = schema::parse_ofd(ofd_root);
  } catch (const schema::SchemaError& error) {
    throw PackageError(std::string("OFD package: ") + error.what());
  }
  // A package may hold several documents; this layer opens the first ofd:DocBody and leaves the
  // rest unread.
  if (ofd_model_.bodies.empty()) {
    throw PackageError("OFD package: OFD.xml has no ofd:DocBody");
  }
  const schema::DocBody& body = ofd_model_.bodies.front();
  if (body.doc_root.empty()) {
    throw PackageError("OFD package: OFD.xml ofd:DocBody has no ofd:DocRoot");
  }

  const std::string document_entry = resolve_package_entry(std::string_view{}, body.doc_root);
  load_xml(document_, document_entry);
  const pugi::xml_node document_root = xml::child(document_, xml::kOfdNs, "Document");
  if (!document_root) {
    throw PackageError("OFD package: " + document_entry + " has no ofd:Document root");
  }
  try {
    document_model_ = schema::parse_document(document_root);
  } catch (const schema::SchemaError& error) {
    throw PackageError(std::string("OFD package: ") + error.what());
  }

  // PageArea holds the document-wide page size. ST_Box is "x y w h" (表 2), so the last two values
  // are the size itself; a document without a PageArea of its own leaves every page at 0 x 0, which
  // the page's own content box may still fill in.
  float width_mm = 0.0f;
  float height_mm = 0.0f;
  const schema::CommonData& common_data = document_model_.common_data;
  if (common_data.has_page_area) {
    width_mm = common_data.page_area.physical_box.w;
    height_mm = common_data.page_area.physical_box.h;
    // The box is the page, so one that covers no area describes a document with nothing to show:
    // rejecting it here is what keeps a zero or negative page size out of the fit and the scroll
    // arithmetic.
    if (!(width_mm > 0.0f) || !(height_mm > 0.0f)) {
      throw PackageError("OFD package: " + document_entry +
                         " ofd:PhysicalBox is empty or inverted");
    }
  }

  const std::string doc_dir = package_entry_directory(document_entry);
  // Template pages are named by ID from a page's ofd:Template, and their BaseLoc is resolved
  // against the document directory exactly like a page's.
  for (const schema::TemplatePageRef& template_page : common_data.template_pages) {
    if (template_page.id.empty() || template_page.base_loc.empty()) {
      continue;
    }
    template_entries_.insert_or_assign(template_page.id,
                                       resolve_package_entry(doc_dir, template_page.base_loc));
  }

  for (const schema::PageRef& page : document_model_.pages) {
    // BaseLoc is the only thing that locates a page's content, so a page without one cannot be
    // opened at all: reject the package instead of listing a dead page.
    if (page.base_loc.empty()) {
      throw PackageError("OFD package: " + document_entry + " has a page without BaseLoc");
    }
    PageInfo info;
    info.id = page.id;
    info.base_loc = resolve_package_entry(doc_dir, page.base_loc);
    info.width_mm = width_mm;
    info.height_mm = height_mm;
    pages_.push_back(std::move(info));
  }

  // PublicRes and DocumentRes are reachable from the document alone. Only their entry names are
  // resolved here: parsing resources is the resource layer's job, and doing it now would make a
  // broken resource fatal to opening the package. Both elements may repeat -- a merged document
  // declares one table per source -- so every reference is kept.
  public_res_entries_ = res_entries(common_data.public_res, doc_dir);
  document_res_entries_ = res_entries(common_data.document_res, doc_dir);

  // OFD.xml names the signatures file in the DocBody, next to DocRoot. Its entry name is relative
  // to the package root, the way DocRoot itself is; a signature BaseLoc inside it is relative to
  // the package root too (real files write "/Doc_0/Signs/Sign_0/...").
  if (body.signatures && !body.signatures->empty()) {
    signatures_entry_ = resolve_package_entry(std::string_view{}, *body.signatures);
  }
}

void Package::load_xml(pugi::xml_document& out, std::string_view entry_name) const {
  const std::vector<std::byte> bytes = read_entry(entry_name);
  if (!xml::load(out, bytes, nullptr)) {
    throw PackageError("OFD package: " + std::string(entry_name) + " is not well-formed XML");
  }
}

}  // namespace ofd
