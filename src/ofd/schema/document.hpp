#pragma once

// The document description's model, one type per `Document.xsd` complex type: `Document.xsd`'s
// root and `CT_PageArea`, `CT_Permission`, `CT_VPreferences`, `CT_OutlineElem` and `CT_Bookmark`,
// which it shares with `Definitions.xsd`.
//
// BaseLocs and resource references are kept exactly as written. Joining them to the archive's
// directories needs the package, and is `package.cpp`'s job.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/schema/page.hpp"
#include "ofd/schema/xml_reader.hpp"

namespace ofd::schema {

// A page tree node (表 11): the page's ID and the content document it names.
struct PageRef {
  std::string id;
  std::string base_loc;
};

// A template page the document declares (表 13). `z_order` is the template's default slot; a page
// that references it may override it.
struct TemplatePageRef {
  std::string id;
  std::optional<std::string> name;
  std::optional<TemplateOrder> z_order;
  std::string base_loc;
};

// CT_Permission (表 8).
struct CT_Permission {
  std::optional<bool> edit;
  std::optional<bool> annot;
  std::optional<bool> allow_export;
  std::optional<bool> signature;
  std::optional<bool> watermark;
  std::optional<bool> print_screen;
  std::optional<bool> print_printable;
  std::optional<int> print_copies;
  std::optional<std::string> valid_start;
  std::optional<std::string> valid_end;
};

// CT_VPreferences (表 9).
struct CT_VPreferences {
  std::optional<std::string> page_mode;
  std::optional<std::string> page_layout;
  std::optional<std::string> tab_display;
  std::optional<bool> hide_toolbar;
  std::optional<bool> hide_menubar;
  std::optional<bool> hide_window_ui;
  // The choice's two elements: a mode, or a zoom factor.
  std::optional<std::string> zoom_mode;
  std::optional<float> zoom;
};

// CT_OutlineElem (表 10): one outline node, with its children.
struct CT_OutlineElem {
  std::string title;
  std::optional<int> count;
  bool expanded{true};
  std::vector<CT_Action> actions;
  std::vector<CT_OutlineElem> children;
};

// CT_Bookmark (表 10).
struct CT_Bookmark {
  std::string name;
  std::optional<CT_Dest> dest;
};

// One `ofd:PublicRes`/`ofd:DocumentRes` reference: the element's text names the entry, and the
// `BaseLoc` attribute -- which the schema does not give that element, but generators write --
// names the directory it is relative to. Both are kept as written.
struct ResRef {
  std::string loc;
  std::optional<std::string> base_loc;
};

// CommonData (表 6): the document-wide page area, its resources and its templates.
struct CommonData {
  std::uint32_t max_unit_id{0};
  CT_PageArea page_area;
  // Whether the document wrote a PageArea at all: a present box that covers no area is a broken
  // document, an absent one is a document that leaves every page its own size.
  bool has_page_area{false};
  std::vector<ResRef> public_res;
  std::vector<ResRef> document_res;
  std::vector<TemplatePageRef> template_pages;
  std::optional<std::string> default_cs;
};

// The `ofd:Document` root (表 6, 表 12).
struct Document {
  CommonData common_data;
  std::vector<PageRef> pages;
  std::vector<CT_OutlineElem> outlines;
  std::optional<CT_Permission> permissions;
  std::vector<CT_Action> actions;
  std::optional<CT_VPreferences> view_preferences;
  std::vector<CT_Bookmark> bookmarks;
  std::optional<std::string> annotations;
  std::optional<std::string> custom_tags;
  std::optional<std::string> attachments;
  std::optional<std::string> extensions;
};

// Reads an `ofd:Document` root. Throws SchemaError when `root` is not one.
Document parse_document(const Ctx& ctx, pugi::xml_node root);
Document parse_document(pugi::xml_node root, Diagnostics* diagnostics = nullptr);

}  // namespace ofd::schema
