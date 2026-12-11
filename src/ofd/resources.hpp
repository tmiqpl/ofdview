#pragma once

// The OFD resource tables: the fonts, colour spaces, draw parameters and multimedia
// objects that a document references by ID from its content.
//
// A package declares them in two places: PublicRes, shared by the whole document, and
// DocumentRes, whose entries override the public ones with the same ID. Both are plain
// `ofd:Res` documents that this layer reads once into flat lookup tables; the content
// layer then resolves its Font/ColorSpace/DrawParam references against them.
//
// Missing resources are not fatal: a declared Res document that is absent, corrupt or
// not well formed contributes no entries, and a single value that cannot be read falls
// back to its default. A document that references an entry the tables do not hold is the
// content layer's problem to report, not an error of opening the package.

#include <optional>
#include <vector>
#include <string>
#include <string_view>
#include <unordered_map>

#include "ofd/paint.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/schema/xml_reader.hpp"
#include "ofd/types.hpp"
#include "pugixml.hpp"

namespace ofd {

class Package;

// Colour model of an `ofd:ColorSpace`. An unrecognised `Type` reads as Gray, so a
// colour space the viewer does not know degrades to grayscale instead of failing.
enum class ColorSpaceType { Gray, Rgb, Cmyk };

// One `ofd:Font` entry. `base_loc` is the package-relative entry name of the embedded
// font file, resolved against the BaseLoc directory of the Res document that declares it;
// empty when the font is not embedded and `font_name`/`family_name` must be resolved
// through the system instead.
struct FontRes {
  std::string id;
  std::string font_name;
  std::string family_name;
  std::string base_loc;
  // The face is bold or slanted: what a run that names this font asks the system for.
  bool bold{false};
  bool italic{false};
  // 表 44's three hints for matching a substitute: the character set, whether the face is serifed
  // and whether it is fixed width. They describe the face the document was written with, so a run
  // whose family is not installed can ask for a stand-in of the same shape.
  std::string charset{"unicode"};
  bool serif{false};
  bool fixed_width{false};
};

// One palette entry: the channels a `CV` carries, and whether they were written as hex (which
// fixes them to the 8-bit scale).
struct PaletteEntry {
  std::vector<float> components;
  bool hexed{false};
};

// One `ofd:ColorSpace` entry. `bits` is BitsPerComponent, the bits per channel; `palette` holds
// the pre-defined colours a `CT_Color` may select with its `Index` (表 25), position for position.
struct ColorSpaceRes {
  std::string id;
  ColorSpaceType type{ColorSpaceType::Gray};
  int bits{8};
  std::vector<PaletteEntry> palette;
};

// One `ofd:DrawParam` entry. Every pen field is optional: an entry that leaves one out takes it
// from the parameter its `Relative` names, and only then from the OFD default. OFD states
// LineWidth in millimetres; its default of 1 pt is 0.353 mm.
struct DrawParamRes {
  std::string id;
  std::optional<float> line_width_mm;
  std::optional<std::string> dash_pattern;
  std::optional<float> dash_offset_mm;
  std::optional<float> miter_limit;
  std::optional<CapStyle> cap;
  std::optional<JoinStyle> join;
  // CT_DrawParam's own two colours: what an object in the layer paints and strokes with when it
  // names no colour of its own. Unset when the parameter carries none, so the search goes on to
  // `relative` and then to the object's default.
  std::optional<Paint> fill_color;
  std::optional<Paint> stroke_color;
  // CT_DrawParam's `Relative`: the parameter this one stands on. Whatever this one leaves out --
  // a colour, a width, or the pen's join, cap and miter limit -- comes from there, and that one
  // may stand on a third. A chain that loops finds nothing.
  std::string relative;
  // Retain the unresolved colors so their spaces can be resolved against the final merged
  // resource tables (including page-local overlays).
  std::optional<schema::CT_Color> fill_model;
  std::optional<schema::CT_Color> stroke_model;
};

// One `ofd:MultiMedia` entry. `media_file` is the package-relative entry name of the file
// the entry names, resolved against the BaseLoc directory of the Res document that
// declares it, exactly as FontRes::base_loc is; empty when the document leaves MediaFile
// out.
struct MultimediaRes {
  std::string id;
  std::string media_file;
};

// One `CompositeGraphicUnit` (表 50): the reusable group a `CompositeObject` names with its
// `ResourceID`. The objects stay in the schema's own model; resolving them into display items is
// the content layer's job.
struct CompositeUnitRes {
  float width_mm{0};
  float height_mm{0};
  std::vector<schema::PageObject> objects;
};

// The resource tables of one document, keyed by ID. Lookups never insert: an unknown ID
// reads as nullptr. They build the string key the map is ordered by, so looking one up may
// throw std::bad_alloc -- which is why none of them is noexcept, where an allocation failure
// would otherwise call std::terminate.
struct ResourceSet {
  std::unordered_map<std::string, FontRes> fonts;
  std::unordered_map<std::string, ColorSpaceRes> color_spaces;
  std::unordered_map<std::string, DrawParamRes> draw_params;
  std::unordered_map<std::string, MultimediaRes> multimedias;
  std::unordered_map<std::string, CompositeUnitRes> composite_units;

  const FontRes* font(std::string_view id) const;
  const ColorSpaceRes* color_space(std::string_view id) const;
  const MultimediaRes* multimedia(std::string_view id) const;
  const CompositeUnitRes* composite_unit(std::string_view id) const;
};

// Reads one `ofd:Res` root. An entry without an ID cannot be referenced and is skipped;
// unknown children and attributes are ignored, so a document that carries more than this
// layer models still yields the entries it does understand. An empty node yields an
// empty set.
//
// A Res document's BaseLocs -- a font's and a multimedia's alike -- are relative to the
// directory its own `BaseLoc` attribute names, which is itself relative to the file that
// declares it: a node alone cannot know either. parse_resources() therefore treats the
// Res root's BaseLoc as relative to the package root; load_resources() reads a package,
// where that directory is known.
ResourceSet parse_resources(pugi::xml_node res_root, std::string_view res_dir = {},
                            schema::Diagnostics* diagnostics = nullptr);

// The merged tables of `pkg`: every PublicRes first, then every DocumentRes, whose entries
// replace the public ones with the same ID. A resource pkg declares but does not ship, or ships
// malformed, is skipped.
ResourceSet load_resources(const Package& pkg, schema::Diagnostics* diagnostics = nullptr);

// Overlay the PageRes documents relative to their page content file's directory.
ResourceSet load_page_resources(const Package& pkg, const ResourceSet& base,
                                std::string_view page_entry, const std::vector<std::string>& refs,
                                schema::Diagnostics* diagnostics = nullptr);

}  // namespace ofd
