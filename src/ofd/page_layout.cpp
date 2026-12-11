#include "ofd/page_layout.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <variant>

#include "ofd/layout.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/schema/xml_reader.hpp"
#include "ofd/units.hpp"

namespace ofd {
namespace {

// The document's stamps, laid out once: a seal is a small OFD package of its own, embedded in
// the signature's SignedValue, so each one is opened, parsed and laid out the way a page is.
// A seal that cannot be read -- no embedded package, a package that is not an OFD, a page
// whose content will not parse -- costs its own stamp and nothing else.
void fill_seal_lists(SealSet& seals) {
  seals.packages.resize(seals.stamps.size());
  seals.lists.resize(seals.stamps.size());
  // Stamps of one signature share one artwork: the first stamp that carries a given blob opens it
  // and lays it out, and every later stamp with the same blob points at the same list instead of
  // paying for the same package again. The artwork's bytes are shared by the reader, so the
  // pointer is what says two stamps are one impression.
  std::vector<std::pair<const void*, std::shared_ptr<const DisplayList>>> laid_out;
  for (std::size_t index = 0; index < seals.stamps.size(); ++index) {
    SealStamp& seal = seals.stamps[index];
    if (seal.package == nullptr && seal.image == nullptr) {
      continue;
    }
    const void* const artwork = seal.package != nullptr ? seal.package.get() : seal.image.get();
    std::shared_ptr<const DisplayList> reused;
    for (const auto& entry : laid_out) {
      if (entry.first == artwork) {
        reused = entry.second;
        break;
      }
    }
    if (reused != nullptr) {
      seals.lists[index] = std::move(reused);
      continue;
    }
    auto keep = [&](DisplayList list) {
      auto shared = std::make_shared<const DisplayList>(std::move(list));
      seals.lists[index] = shared;
      laid_out.emplace_back(artwork, std::move(shared));
    };
    // Some signatures carry the impression as a picture rather than as a package: one image,
    // drawn into a box of its own size, which the stamp's Boundary then scales like a seal page.
    if (seal.package == nullptr) {
      if (seal.image == nullptr) {
        continue;
      }
      const float width = static_cast<float>(seal.image_width);
      const float height = static_cast<float>(seal.image_height);
      if (!(width > 0.0f) || !(height > 0.0f)) {
        continue;
      }
      DisplayList picture;
      picture.width_dip = width;
      picture.height_dip = height;
      ImageRequest request;
      // Two artworks are two pictures, so each needs a cache entry of its own; the stamps of one
      // artwork share the entry this list makes.
      request.resource_id = "seal " + std::to_string(index);
      request.cache_key = std::string(1, '\0') + request.resource_id;
      request.bytes = EncodedBytes(seal.image);
      request.white_is_transparent = true;
      picture.images.push_back(std::move(request));
      ImageItem item;
      item.image_index = 0;
      item.dest_w = width;
      item.dest_h = height;
      picture.items.push_back(item);
      keep(std::move(picture));
      continue;
    }
    try {
      Package stamp = Package::open_bytes(*seal.package);
      if (stamp.pages().empty()) {
        keep(DisplayList{});
        continue;
      }
      const ResourceSet stamp_resources = load_resources(stamp);
      // Use the shared page path so local resources and templates in the artwork resolve too.
      DisplayList list = lay_out_page(stamp, stamp_resources, SealSet{}, 0, nullptr);
      // Resource IDs are local to each embedded package. A scope marker that cannot occur in
      // an XML ID keeps both renderers' document-wide caches from mixing the body and seals.
      const std::string scope = std::string(1, '\0') + "seal " + std::to_string(index) + ':';
      for (ImageRequest& request : list.images) {
        request.cache_key = scope + (request.cache_key.empty() ? request.resource_id : request.cache_key);
        request.resource_id = scope + request.resource_id;
      }
      // The package must outlive the layout's node references, so it moves in only after the
      // list has been built from it.
      seals.packages[index] = std::move(stamp);
      keep(std::move(list));
    } catch (const PackageError&) {
      keep(DisplayList{});
    } catch (const schema::SchemaError&) {
      keep(DisplayList{});
    }
  }
}

// A rectangle in page DIP as the clip region that cuts an impression down to the slice its stamp
// names. The four corners walk the region the renderers fill, the same way a unit's own box does.
ClipItem box_clip(float left, float top, float right, float bottom) {
  ClipItem clip;
  const float corners[4][2] = {{left, top}, {right, top}, {right, bottom}, {left, bottom}};
  for (int index = 0; index < 4; ++index) {
    clip.segs.push_back(
        PathSeg{index == 0 ? PathSeg::Kind::MoveTo : PathSeg::Kind::LineTo,
                {corners[index][0], corners[index][1]}});
  }
  clip.segs.push_back(PathSeg{PathSeg::Kind::Close, {}});
  return clip;
}

// The one message a page's diagnostics produce: a count, and the first entry that is a problem
// named by its path so the document can be searched for it.
std::string diagnostic_report(int index0, const schema::Diagnostics& diagnostics) {
  // One report for the page, not one per attribute: a host asks what is wrong with a page, and a
  // page can be wrong in forty places. The first diagnostic that is a problem is named, so the
  // message points at an element the document can be searched for; a `Legacy` entry before it is a
  // compatibility spelling and is not what the count is about.
  const std::size_t unread = diagnostics.count(schema::Diagnostic::Severity::Warning) +
                             diagnostics.count(schema::Diagnostic::Severity::Error);
  if (unread == 0) {
    return {};
  }
  std::string message = "page " + std::to_string(index0 + 1) + ": " + std::to_string(unread) +
                        " element(s) were not read as the standard writes them";
  for (const schema::Diagnostic& entry : diagnostics.entries()) {
    if (entry.severity != schema::Diagnostic::Severity::Warning &&
        entry.severity != schema::Diagnostic::Severity::Error) {
      continue;
    }
    message += ": ";
    message += entry.path;
    message += ": ";
    message += entry.message;
    break;
  }
  return message;
}

}  // namespace

SealSet load_seals(const Package& package) {
  SealSet seals;
  seals.stamps = extract_seal_stamps(package);
  fill_seal_lists(seals);
  return seals;
}

// Puts the stamps that belong to page `index0` on top of its list, each scaled to the Boundary
// its signature declares. A seal whose package is its own page box scales by whichever of the
// two axes is tighter, so a stamp is never stretched. A stamp that names a Clip shows only that
// part of the impression, placed from the seal's own corner -- which is how a 骑缝章 shows one
// slice per page of a stack.
void append_seals(DisplayList& list, const Package& package, const SealSet& seals, int index0) {
  if (index0 < 0 || static_cast<std::size_t>(index0) >= package.pages().size()) {
    return;
  }
  // The page's own box is the outermost bracket of the list it laid out, and a stamp goes inside
  // it: appended after the pop it would be the one thing on the page that the page does not bound.
  const bool page_bracket = !list.items.empty() &&
                            std::holds_alternative<ClipItem>(list.items.front()) &&
                            std::holds_alternative<ClipPopItem>(list.items.back());
  if (page_bracket) {
    list.items.pop_back();
  }
  const std::string& page_id = package.pages()[static_cast<std::size_t>(index0)].id;
  for (std::size_t stamp = 0; stamp < seals.stamps.size(); ++stamp) {
    const SealStamp& seal = seals.stamps[stamp];
    if (seals.lists[stamp] == nullptr) {
      continue;
    }
    const DisplayList& seal_list = *seals.lists[stamp];
    if (seal.page_id != page_id || seal_list.items.empty()) {
      continue;
    }
    // Though the artwork's resource bytes are shared, its placed drawing operations are not.
    constexpr std::size_t kPlacedItemBudget = 1000000;
    if (list.items.size() >= kPlacedItemBudget ||
        seal_list.items.size() > kPlacedItemBudget - list.items.size()) {
      list.resource_limit_reached = true;
      break;
    }
    if (!(seal_list.width_dip > 0.0f) || !(seal_list.height_dip > 0.0f)) {
      continue;
    }
    const float width_dip = seal.boundary.w * kDipPerMm;
    const float height_dip = seal.boundary.h * kDipPerMm;
    const float scale =
        std::min(width_dip / seal_list.width_dip, height_dip / seal_list.height_dip);
    if (!std::isfinite(scale) || !(scale > 0.0f)) {
      continue;
    }
    // The slice `Clip` names is a box inside the impression, so it lands on the page from the
    // seal's own corner: `Boundary` places the artwork, and `Clip` then cuts it. A slice the stamp
    // did not write is no slice at all -- the whole impression shows.
    bool cut = false;
    if (seal.clip) {
      const BBox& slice = *seal.clip;
      // A box is not normalised, so an inverted one is folded the right way round, as a unit's own
      // Boundary is.
      const float left = seal.boundary.x + std::min(slice.x, slice.x + slice.w);
      const float top = seal.boundary.y + std::min(slice.y, slice.y + slice.h);
      const float right = seal.boundary.x + std::max(slice.x, slice.x + slice.w);
      const float bottom = seal.boundary.y + std::max(slice.y, slice.y + slice.h);
      list.items.push_back(box_clip(left * kDipPerMm, top * kDipPerMm, right * kDipPerMm,
                                    bottom * kDipPerMm));
      cut = true;
    }
    append_transformed(list, seal_list, scale, seal.boundary.x * kDipPerMm,
                       seal.boundary.y * kDipPerMm);
    if (cut) {
      list.items.push_back(ClipPopItem{});
    }
  }
  if (page_bracket) {
    list.items.push_back(ClipPopItem{});
  }
}

DisplayList lay_out_page(const Package& package, const ResourceSet& resources,
                         const SealSet& seals, int index0, std::string* report) {
  if (report != nullptr) {
    report->clear();
  }
  if (index0 < 0 || static_cast<std::size_t>(index0) >= package.pages().size()) {
    throw std::out_of_range("page index out of range");
  }

  // The page's content and the resources it names, laid out once. layout_page degrades an item
  // it cannot resolve instead of failing, so the only throw here is a page the package cannot
  // read at all.
  const std::vector<PageInfo>& pages = package.pages();
  const auto page0 = static_cast<std::size_t>(index0);
  // What the schema layer could not read as the standard writes it, for this page. A Legacy
  // spelling (a comma in an array, `DrawParamID`) is not a problem and is not reported; a value
  // that fell back to a default, or a required attribute the document left out, is.
  schema::Diagnostics diagnostics;
  schema::Page content = schema::parse_page(package.page_content_xml(page0), &diagnostics);

  // The page's template pages, in the document order the `Template` references appear. Each paints
  // in the slot its `ZOrder` names, under the page's own layers of that slot (GB/T 33190-2016
  // 图16), so a Background template is the paper, a Body one sits with the body, and a Foreground
  // one -- a stamp, typically -- stays over everything. A template the package names but does not
  // ship costs that template and nothing else. The parsed pages live in a deque for the duration
  // of the layout: the input points at them, and a vector would move them out from under it.
  std::deque<schema::Page> template_pages;
  std::deque<ResourceSet> template_resources;
  std::optional<ResourceSet> page_resources;
  if (!content.page_res.empty()) {
    page_resources = load_page_resources(package, resources, pages[page0].base_loc,
                                         content.page_res, &diagnostics);
  }
  std::vector<TemplatePage> templates;
  for (const schema::PageTemplateRef& reference : content.templates) {
    pugi::xml_node template_root;
    try {
      template_root = package.template_page_xml(reference.template_id);
    } catch (const PackageError&) {
      continue;
    }
    if (!template_root) {
      continue;
    }
    template_pages.push_back(schema::parse_page(template_root, &diagnostics));
    const ResourceSet* resolved = &resources;
    if (!template_pages.back().page_res.empty()) {
      template_resources.push_back(load_page_resources(
          package, resources, package.template_page_entry(reference.template_id),
          template_pages.back().page_res, &diagnostics));
      resolved = &template_resources.back();
    }
    templates.push_back(TemplatePage{&template_pages.back(), paint_order_of(reference.z_order), resolved});
  }

  const Package* const document = &package;
  // Layout retains the encoded images/fonts; apply a combined per-page budget before inflating
  // them, independently of the package's cache and the decoder's pixel budget.
  std::size_t resources_remaining = 128u * 1024u * 1024u;
  bool resources_limited = false;
  LayoutInput input;
  input.content = &content;
  input.templates = std::move(templates);
  input.page = &pages[page0];
  input.res = page_resources ? &*page_resources : &resources;
  input.fetch_entry = [document, &resources_remaining, &resources_limited](std::string_view entry) {
    if (const auto size = document->entry_size(entry); size && *size > resources_remaining) {
      resources_limited = true;
      return std::vector<std::byte>{};
    }
    auto bytes = document->read_entry_cached(entry);
    resources_remaining -= bytes.size();
    return bytes;
  };

  DisplayList laid_out = layout_page(input);
  laid_out.resource_limit_reached = laid_out.resource_limit_reached || resources_limited;
  append_seals(laid_out, package, seals, index0);
  if (report != nullptr) {
    *report = diagnostic_report(index0, diagnostics);
    if (laid_out.resource_limit_reached) {
      if (!report->empty()) *report += ' ';
      *report += "page " + std::to_string(index0 + 1) + ": content exceeded a rendering resource limit";
    }
  }
  return laid_out;
}

std::string font_fallback_report(int index0, int degraded) {
  if (degraded <= 0) {
    return {};
  }
  return "page " + std::to_string(index0 + 1) + ": " + std::to_string(degraded) +
         " text run(s) fell back to a system font";
}

void merge_font_fallback_report(std::string& report, int index0, int layout_count, int backend_count) {
  if (backend_count <= layout_count) return;
  const std::string previous = font_fallback_report(index0, layout_count);
  if (!previous.empty() && report.ends_with(previous)) {
    report.resize(report.size() - previous.size());
    if (!report.empty() && report.back() == ' ') report.pop_back();
  }
  if (!report.empty()) report += ' ';
  report += font_fallback_report(index0, backend_count);
}

}  // namespace ofd
