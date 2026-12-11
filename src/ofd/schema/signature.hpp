#pragma once

// The signature documents' model, one type per `Signature.xsd` and `Signatures.xsd` type: the
// `Signature` root with its `SignedInfo` and its `SignedValue` reference, and the `Signatures` list
// that names each signature's file.
//
// Nothing here verifies anything: signature validation is out of scope for this viewer. The model
// is what a seal is drawn from -- its `StampAnnot` and the bytes `SignedValue` names.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/schema/xml_reader.hpp"
#include "ofd/types.hpp"

namespace ofd::schema {

// One `ofd:StampAnnot` (表 67): where a signature's seal goes, and on which page.
struct StampAnnot {
  std::optional<std::string> id;
  std::string page_ref;
  BBox boundary;
  std::optional<BBox> clip;
};

// `SignedInfo` (表 67, 表 68): who signed, with what, over which files, and where the seal appears.
struct SignedInfo {
  struct Provider {
    std::string provider_name;
    std::optional<std::string> version;
    std::optional<std::string> company;
  };
  struct Reference {
    std::string file_ref;
    std::string check_value;
  };

  Provider provider;
  std::optional<std::string> method;
  std::optional<std::string> date_time;
  std::vector<Reference> references;
  // `CheckMethod`, "MD5" by default.
  std::string check_method{"MD5"};
  std::vector<StampAnnot> stamp_annots;
  // `Seal/BaseLoc`: the seal file the signature names, as written.
  std::optional<std::string> seal_base_loc;
};

// The `ofd:Signature` root.
struct Signature {
  SignedInfo signed_info;
  // `SignedValue`: the file holding the signed DER blob, as written.
  std::string signed_value;
};

// One `ofd:Signature` entry of `Signatures.xml`.
struct SignatureEntry {
  std::optional<std::string> id;
  // `Type`, "Seal" or "Sign"; "Seal" by default.
  std::string type{"Seal"};
  std::string base_loc;
};

// The `ofd:Signatures` root.
struct Signatures {
  std::optional<std::string> max_sign_id;
  std::vector<SignatureEntry> signatures;
};

// Read the two roots. Each throws SchemaError when `root` is not its element.
Signature parse_signature(const Ctx& ctx, pugi::xml_node root);
Signature parse_signature(pugi::xml_node root, Diagnostics* diagnostics = nullptr);
Signatures parse_signatures(const Ctx& ctx, pugi::xml_node root);
Signatures parse_signatures(pugi::xml_node root, Diagnostics* diagnostics = nullptr);

}  // namespace ofd::schema
