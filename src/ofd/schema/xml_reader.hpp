#pragma once

// Reading the OFD documents into the schema model: the typed attribute and element readers every
// parse_* in this directory is built from, and the diagnostics a value that could not be read is
// reported through.
//
// One rule holds for the whole layer: a value the document wrote and this layer cannot read never
// fails the document. The reader returns std::nullopt, records one Diagnostic naming the element
// path and the attribute, and the caller applies the schema's default. That is what lets a viewer
// show a document that breaks the schema, and still say where it did.
//
// Numbers are float, not double. A page is measured in millimetres and float carries about seven
// significant digits -- 1e-7 mm is far below anything an output device can show -- so the model
// reuses the project's BBox/Matrix/Pos instead of introducing a second geometry type.

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/types.hpp"
#include "ofd/xml.hpp"
#include "pugixml.hpp"

namespace ofd::schema {

// One thing the parser could not read as the schema writes it. `path` is the element path from the
// document root plus the attribute, e.g. "Page/Content/Layer/TextObject[2]@LineWidth".
struct Diagnostic {
  enum class Severity {
    // A spelling the standard does not define that documents in the wild write, and this layer
    // honours anyway: "DrawParamID" for "DrawParam", commas in an ST_Array, "EvenOdd".
    Legacy,
    // A value that could not be read; the schema default answered in its place.
    Warning,
    // A required attribute or element is absent, or a structural rule broke.
    Error,
  };
  Severity severity{Severity::Warning};
  std::string path;
  std::string message;
};

// The diagnostics of one parsed document. Bounded: the first kLimit entries are kept and the rest
// are counted in one final entry, so a hostile document cannot make the viewer allocate per
// diagnostic it raises.
class Diagnostics {
 public:
  static constexpr std::size_t kLimit = 64;

  void add(Diagnostic::Severity severity, std::string path, std::string message);

  const std::vector<Diagnostic>& entries() const noexcept { return entries_; }
  // How many entries of `severity` were kept; the truncation entry is not one of them.
  std::size_t count(Diagnostic::Severity severity) const noexcept;
  bool empty() const noexcept { return entries_.empty(); }

 private:
  std::vector<Diagnostic> entries_;
  // How many diagnostics were raised past kLimit. Their count rides in the truncation entry.
  std::size_t dropped_{0};
};

// What every reader needs: the drawing's OFD namespace (xml::kOfdNs accepts every revision an OFD
// element may live in), the sink diagnostics go to, and the path of the element being read.
struct Ctx {
  std::string_view ns{xml::kOfdNs};
  Diagnostics* diagnostics{nullptr};
  std::string path;
};

// Thrown when the root handed to a parse_* is not the element that function parses.
struct SchemaError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// True when two spellings are equal ignoring ASCII case. The readers compare the schema's
// enumerations and booleans with it, because generators write `round`, `background` and `TRUE`.
bool ascii_iequals(std::string_view a, std::string_view b) noexcept;

// The context of a child element: `parent.path` plus "/element", or "/element[index]" when
// `index` is not 0. A 0 index means the element is not one of several, so it carries no index.
Ctx child_ctx(const Ctx& parent, std::string_view element, std::size_t index = 0);

// The attribute as written, unparsed. std::nullopt when the element does not carry it.
std::optional<std::string_view> raw_attr(const Ctx& ctx, pugi::xml_node node,
                                         std::string_view name);

// The attribute as an owned string. Absence is normal and is not diagnosed.
std::optional<std::string> attr_string(const Ctx& ctx, pugi::xml_node node,
                                       std::string_view name);

// The attribute as one finite number / one integer / one schema boolean ("true", "false", "1",
// "0", in any case). A value that is not one of those is a Warning and no value.
std::optional<float> attr_real(const Ctx& ctx, pugi::xml_node node, std::string_view name);
std::optional<int> attr_int(const Ctx& ctx, pugi::xml_node node, std::string_view name);
std::optional<bool> attr_bool(const Ctx& ctx, pugi::xml_node node, std::string_view name);

// ST_Box ("x y w h"), ST_Array (space-separated numbers), ST_Pos ("x y") and a CTM (six numbers).
// A value of the wrong length is a Warning and no value, so a caller never acts on half a box.
std::optional<BBox> attr_box(const Ctx& ctx, pugi::xml_node node, std::string_view name);
std::optional<Matrix> attr_matrix(const Ctx& ctx, pugi::xml_node node, std::string_view name);
std::optional<Pos> attr_pos(const Ctx& ctx, pugi::xml_node node, std::string_view name);
std::optional<std::vector<float>> attr_array(const Ctx& ctx, pugi::xml_node node,
                                             std::string_view name);

// The same list, for a value that did not come from an attribute of `node`: an element's own
// text, or a compatibility spelling whose value sits in another attribute. `path` is the full
// diagnostic path, attribute suffix included.
std::optional<std::vector<float>> parse_array_text(const Ctx& ctx, std::string_view path,
                                                   std::string_view text);

// One component list as OFD writes a colour value: numbers, `#ee` components, or a whole colour in
// `#RRGGBB`/`#RGB`. `unreadable` says the document wrote a value this layer could not read; the
// caller decides what that means for the colour.
struct Components {
  std::optional<std::vector<float>> value;
  bool hexed{false};
  bool whole_hex{false};
  bool unreadable{false};
};
Components parse_components_text(const Ctx& ctx, std::string_view path, std::string_view text);

// The tokens of a component list, split on spaces and commas.
void split_component_tokens(std::string_view text, std::vector<std::string_view>& out);

// The same for an ST_Box written as element text ("x y w h"): a page area's physical box is an
// element, not an attribute.
std::optional<BBox> parse_box_text(const Ctx& ctx, std::string_view path, std::string_view text);

// The same readers for an attribute the schema marks `use="required"`: an absent one is an Error
// as well as no value.
std::optional<std::string> require_string(const Ctx& ctx, pugi::xml_node node,
                                          std::string_view name);
std::optional<float> require_real(const Ctx& ctx, pugi::xml_node node, std::string_view name);
std::optional<int> require_int(const Ctx& ctx, pugi::xml_node node, std::string_view name);
std::optional<BBox> require_box(const Ctx& ctx, pugi::xml_node node, std::string_view name);

// The character data of `node`: trimmed, and exactly as written.
std::string element_text(const Ctx& ctx, pugi::xml_node node);
std::string element_text_exact(const Ctx& ctx, pugi::xml_node node);

// The first child element with `local` in the drawing's OFD namespace, and every one of them.
pugi::xml_node child(const Ctx& ctx, pugi::xml_node node, std::string_view local);
std::vector<pugi::xml_node> children(const Ctx& ctx, pugi::xml_node node, std::string_view local);

// True when `element` is an element named `local` in a namespace an OFD element may live in.
bool is_ofd_element(pugi::xml_node element, std::string_view local);

}  // namespace ofd::schema
