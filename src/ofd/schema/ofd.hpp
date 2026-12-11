#pragma once

// The main entry's model, one type per `OFD.xsd` complex type: the `OFD` root, `DocBody`,
// `CT_DocInfo` and `Version`. OFD.xml names every document in the package; this viewer opens the
// first DocBody (see package.cpp), but the model keeps them all.
//
// Dates and IDs stay strings: the viewer displays them, and no arithmetic is done on either.

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/schema/xml_reader.hpp"

namespace ofd::schema {

// CT_DocInfo (表 4).
struct DocInfo {
  std::string doc_id;
  std::optional<std::string> title;
  std::optional<std::string> author;
  std::optional<std::string> subject;
  std::optional<std::string> abstract_text;
  std::optional<std::string> creation_date;
  std::optional<std::string> mod_date;
  std::optional<std::string> doc_usage;
  std::optional<std::string> cover;
  std::vector<std::string> keywords;
  std::optional<std::string> creator;
  std::optional<std::string> creator_version;
  std::vector<std::pair<std::string, std::string>> custom_datas;
};

// One `ofd:Version` entry inside a DocBody.
struct VersionRef {
  std::string id;
  int index{0};
  bool current{false};
  std::string base_loc;
};

// One `ofd:DocBody`.
struct DocBody {
  DocInfo doc_info;
  std::string doc_root;
  std::vector<VersionRef> versions;
  std::optional<std::string> signatures;
};

// The `ofd:OFD` root (表 3).
struct OFD {
  std::optional<std::string> version;
  std::optional<std::string> doc_type;
  std::vector<DocBody> bodies;
};

// Reads an `ofd:OFD` root. Throws SchemaError when `root` is not one.
OFD parse_ofd(const Ctx& ctx, pugi::xml_node root);
OFD parse_ofd(pugi::xml_node root, Diagnostics* diagnostics = nullptr);

}  // namespace ofd::schema
