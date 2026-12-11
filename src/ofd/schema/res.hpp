#pragma once

// The resource document's model, one type per `Res.xsd` complex type. The tables are flat lists
// here, in document order; building the ID-keyed lookup tables -- and merging PublicRes with
// DocumentRes -- is `resources.cpp`'s job.
//
// Every pen field of CT_DrawParam is optional on purpose: a parameter that leaves one out takes it
// from the parameter its `Relative` names, and only then from the OFD default. Applying the XSD
// default here would lose the difference between "the document wrote 0.353" and "the document
// left it out".

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/schema/page.hpp"
#include "ofd/schema/xml_reader.hpp"
#include "ofd/types.hpp"

namespace ofd::schema {

// CT_ColorSpace (表 24, 表 25): the model its channels are read in, the bits per channel, and the
// palette an `Index` selects from.
struct CT_ColorSpace {
  std::string type;
  int bits_per_component{8};
  std::optional<std::string> profile;
  // One `Palette/CV` per entry, positions preserved: `Index` selects by position, so an entry
  // that could not be read is kept as an unusable placeholder rather than dropped.
  std::vector<Components> palette;
  std::string id;
};

// CT_DrawParam (表 21). `fill_color`/`stroke_color` are CT_Color's own colours: what an object that
// names no colour of its own paints and strokes with.
struct CT_DrawParam {
  std::optional<std::string> relative;
  std::optional<float> line_width;
  std::optional<JoinStyle> join;
  std::optional<CapStyle> cap;
  std::optional<float> dash_offset;
  std::optional<std::vector<float>> dash_pattern;
  std::optional<float> miter_limit;
  std::optional<CT_Color> fill_color;
  std::optional<CT_Color> stroke_color;
  std::string id;
};

// CT_Font (表 44). `font_file` is the FontFile entry's text as written -- or, when a generator
// writes the file name as a `BaseLoc` attribute instead, that attribute (a Legacy spelling, read
// with a diagnostic). Resolving it against the resource document's BaseLoc is the resource
// layer's job.
struct CT_Font {
  std::string font_name;
  std::optional<std::string> family_name;
  std::string charset{"unicode"};
  bool italic{false};
  bool bold{false};
  bool serif{false};
  bool fixed_width{false};
  std::optional<std::string> font_file;
  std::string id;
};

// CT_MultiMedia (表 23): the file a picture, a sound or a video lives in. `media_file` comes from
// the MediaFile element, or from the same-named attribute a generator writes instead.
struct CT_MultiMedia {
  std::string type;
  std::optional<std::string> format;
  std::string media_file;
  std::string id;
};

// CT_VectorG (表 50): a reusable group of objects, the content a CompositeObject names. `content`
// is the standard's form of that content.
struct CT_VectorG {
  float width{0};
  float height{0};
  std::optional<std::string> thumbnail;
  std::optional<std::string> substitution;
  CT_PageBlock content;
  std::string id;
};

// The `ofd:Res` root: five collections, in document order.
struct Res {
  std::string base_loc;
  std::vector<CT_ColorSpace> color_spaces;
  std::vector<CT_DrawParam> draw_params;
  std::vector<CT_Font> fonts;
  std::vector<CT_MultiMedia> multimedias;
  std::vector<CT_VectorG> composite_graphic_units;
};

// Reads an `ofd:Res` root. Throws SchemaError when `root` is not one. An entry without an ID
// cannot be referenced and is skipped with a Warning; `BaseLoc` is required by the schema and a
// missing one is an Error that leaves the directory empty.
Res parse_res(const Ctx& ctx, pugi::xml_node root);
Res parse_res(pugi::xml_node root, Diagnostics* diagnostics = nullptr);

}  // namespace ofd::schema
