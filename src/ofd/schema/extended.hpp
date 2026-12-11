#pragma once

// The model of the OFD documents a viewer opens but does not paint: annotations, attachments,
// custom tags, extensions and the version list. One type per complex type of
// `Annotations.xsd`, `Annotation.xsd`, `Attachments.xsd`, `CustomTags.xsd`, `Extensions.xsd` and
// `Version.xsd`.
//
// They are modelled rather than ignored so a later feature -- a stamp the document carries as an
// annotation, an outline, a signature's signed version -- has the standard's shape to read, and so
// a document that writes them is parsed and diagnosed like any other.

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/schema/page.hpp"
#include "ofd/schema/xml_reader.hpp"
#include "ofd/types.hpp"

namespace ofd::schema {

// `Annotations.xsd`: the list of per-page annotation documents.
struct AnnotationPageRef {
  std::string page_id;
  std::string file_loc;
};

struct AnnotationsFile {
  std::vector<AnnotationPageRef> pages;
};

// `Annotation.xsd`'s `Annot`: one annotation, with the page block that draws it.
struct PageAnnot {
  std::optional<std::string> id;
  std::string type;
  std::string creator;
  std::string last_mod_date;
  bool visible{true};
  std::optional<std::string> subtype;
  bool print{true};
  bool no_zoom{false};
  bool no_rotate{false};
  bool read_only{true};
  std::optional<std::string> remark;
  std::vector<std::pair<std::string, std::string>> parameters;
  CT_PageBlock appearance;
  std::optional<BBox> appearance_boundary;
};

// The `ofd:PageAnnot` root.
struct Annotations {
  std::vector<PageAnnot> annots;
};

// `Attachments.xsd`'s `CT_Attachment`.
struct CT_Attachment {
  std::string id;
  std::string name;
  std::optional<std::string> format;
  std::optional<std::string> creation_date;
  std::optional<std::string> mod_date;
  std::optional<float> size;
  bool visible{true};
  std::string usage{"none"};
  std::string file_loc;
};

struct Attachments {
  std::vector<CT_Attachment> attachments;
};

// `CustomTags.xsd`'s `CustomTag`.
struct CT_CustomTag {
  std::string namespace_uri;
  std::optional<std::string> schema_loc;
  std::string file_loc;
};

struct CustomTags {
  std::vector<CT_CustomTag> tags;
};

// `Extensions.xsd`'s `CT_Extension`. `Data` is `xs:anyType`: its text is kept and nothing else.
struct CT_Extension {
  std::string app_name;
  std::optional<std::string> company;
  std::optional<std::string> app_version;
  std::optional<std::string> date;
  std::string ref_id;
  std::vector<std::pair<std::string, std::string>> properties;
  std::optional<std::string> data;
  std::optional<std::string> extend_data;
};

struct Extensions {
  std::vector<CT_Extension> extensions;
};

// `Version.xsd`'s `DocVersion`: the files one version of the document consists of.
struct DocVersion {
  struct FileRef {
    std::string id;
    std::string loc;
  };
  std::string id;
  std::optional<std::string> version;
  std::optional<std::string> name;
  std::optional<std::string> creation_date;
  std::vector<FileRef> files;
  std::string doc_root;
};

// Each throws SchemaError when `root` is not its element.
AnnotationsFile parse_annotations_file(const Ctx& ctx, pugi::xml_node root);
Annotations parse_annotations(const Ctx& ctx, pugi::xml_node root);
Attachments parse_attachments(const Ctx& ctx, pugi::xml_node root);
CustomTags parse_custom_tags(const Ctx& ctx, pugi::xml_node root);
Extensions parse_extensions(const Ctx& ctx, pugi::xml_node root);
DocVersion parse_version(const Ctx& ctx, pugi::xml_node root);

}  // namespace ofd::schema
