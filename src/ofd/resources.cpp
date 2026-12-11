#include "ofd/resources.hpp"


#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/numbers.hpp"
#include "ofd/package.hpp"
#include "ofd/paint.hpp"
#include "ofd/package_paths.hpp"
#include "ofd/schema/res.hpp"
#include "ofd/xml.hpp"

namespace ofd {
namespace {

using detail::package_entry_directory;
using detail::resolve_package_entry;

char ascii_lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool ascii_iequals(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t index = 0; index < a.size(); ++index) {
    if (ascii_lower(a[index]) != ascii_lower(b[index])) {
      return false;
    }
  }
  return true;
}

// The colour model of a Type attribute, matched case-insensitively. Everything this viewer does
// not know -- including an absent Type -- reads as gray.
ColorSpaceType color_space_type(std::string_view type) {
  if (ascii_iequals(type, "RGB")) {
    return ColorSpaceType::Rgb;
  }
  if (ascii_iequals(type, "CMYK")) {
    return ColorSpaceType::Cmyk;
  }
  return ColorSpaceType::Gray;
}

// The schema's `CT_DrawParam` light pen, as the table the rest of the viewer looks up.
DrawParamRes to_draw_param(const schema::CT_DrawParam& param,
                           const std::unordered_map<std::string, ColorSpaceRes>& color_spaces) {
  DrawParamRes out;
  out.id = param.id;
  out.line_width_mm = param.line_width;
  if (param.dash_pattern) {
    out.dash_pattern = format_real_list(*param.dash_pattern);
  }
  out.dash_offset_mm = param.dash_offset;
  out.miter_limit = param.miter_limit;
  out.cap = param.cap;
  out.join = param.join;
  out.relative = param.relative.value_or("");
  out.fill_model = param.fill_color;
  out.stroke_model = param.stroke_color;
  const auto color_space_of = [&color_spaces](const std::optional<schema::CT_Color>& color)
      -> const ColorSpaceRes* {
    if (!color || !color->color_space) {
      return nullptr;
    }
    const auto found = color_spaces.find(*color->color_space);
    return found == color_spaces.end() ? nullptr : &found->second;
  };
  if (param.fill_color) {
    out.fill_color = paint_from_color(*param.fill_color, color_space_of(param.fill_color));
  }
  if (param.stroke_color) {
    out.stroke_color = paint_from_color(*param.stroke_color, color_space_of(param.stroke_color));
  }
  return out;
}

void resolve_draw_param_colors(ResourceSet& resources) {
  for (auto& [id, param] : resources.draw_params) {
    static_cast<void>(id);
    const auto resolve = [&resources](const schema::CT_Color& color) {
      return paint_from_color(color, color.color_space ? resources.color_space(*color.color_space) : nullptr);
    };
    if (param.fill_model) {
      param.fill_color = resolve(*param.fill_model);
    }
    if (param.stroke_model) {
      param.stroke_color = resolve(*param.stroke_model);
    }
  }
}

}  // namespace

const FontRes* ResourceSet::font(std::string_view id) const {
  const std::unordered_map<std::string, FontRes>::const_iterator found = fonts.find(std::string(id));
  return found == fonts.end() ? nullptr : &found->second;
}

const ColorSpaceRes* ResourceSet::color_space(std::string_view id) const {
  const std::unordered_map<std::string, ColorSpaceRes>::const_iterator found =
      color_spaces.find(std::string(id));
  return found == color_spaces.end() ? nullptr : &found->second;
}

const MultimediaRes* ResourceSet::multimedia(std::string_view id) const {
  const std::unordered_map<std::string, MultimediaRes>::const_iterator found =
      multimedias.find(std::string(id));
  return found == multimedias.end() ? nullptr : &found->second;
}

const CompositeUnitRes* ResourceSet::composite_unit(std::string_view id) const {
  const std::unordered_map<std::string, CompositeUnitRes>::const_iterator found =
      composite_units.find(std::string(id));
  return found == composite_units.end() ? nullptr : &found->second;
}

ResourceSet parse_resources(pugi::xml_node res_root, std::string_view res_dir,
                            schema::Diagnostics* diagnostics) {
  ResourceSet out;
  if (!res_root) {
    return out;
  }
  std::optional<schema::Res> model;
  try {
    model = schema::parse_res(res_root, diagnostics);
  } catch (const schema::SchemaError&) {
    // Not an `ofd:Res` document: it contributes nothing, which is never worth failing a load for.
    return out;
  }
  // The Res document's own BaseLoc names the directory its entries' BaseLocs are relative to, and
  // is itself relative to the file that declares the document. A real e-invoice writes
  // BaseLoc="Res" beside DocumentRes.xml, so qr.png resolves to Doc_0/Res/qr.png rather than
  // Doc_0/qr.png.
  const std::string dir = model->base_loc.empty() ? std::string(res_dir)
                                                  : resolve_package_entry(res_dir, model->base_loc);

  for (const schema::CT_ColorSpace& space : model->color_spaces) {
    ColorSpaceRes entry;
    entry.id = space.id;
    entry.type = color_space_type(space.type);
    if (space.bits_per_component > 0) {
      entry.bits = space.bits_per_component;
    }
    entry.palette.reserve(space.palette.size());
    for (const schema::Components& component : space.palette) {
      PaletteEntry palette_entry;
      palette_entry.components = component.value.value_or(std::vector<float>{});
      palette_entry.hexed = component.hexed || component.whole_hex;
      entry.palette.push_back(std::move(palette_entry));
    }
    out.color_spaces[entry.id] = std::move(entry);
  }

  for (const schema::CT_Font& font : model->fonts) {
    FontRes entry;
    entry.id = font.id;
    entry.font_name = font.font_name;
    entry.family_name = font.family_name.value_or("");
    entry.bold = font.bold;
    entry.italic = font.italic;
    entry.serif = font.serif;
    entry.fixed_width = font.fixed_width;
    entry.charset = font.charset;
    if (font.font_file && !font.font_file->empty()) {
      entry.base_loc = resolve_package_entry(dir, *font.font_file);
    }
    out.fonts[entry.id] = std::move(entry);
  }

  for (const schema::CT_DrawParam& param : model->draw_params) {
    DrawParamRes entry = to_draw_param(param, out.color_spaces);
    out.draw_params[entry.id] = std::move(entry);
  }

  for (const schema::CT_MultiMedia& media : model->multimedias) {
    MultimediaRes entry;
    entry.id = media.id;
    if (!media.media_file.empty()) {
      entry.media_file = resolve_package_entry(dir, media.media_file);
    }
    out.multimedias[entry.id] = std::move(entry);
  }
  for (const schema::CT_VectorG& unit : model->composite_graphic_units) {
    CompositeUnitRes entry;
    entry.width_mm = unit.width;
    entry.height_mm = unit.height;
    entry.objects = unit.content.objects;
    out.composite_units[unit.id] = std::move(entry);
  }
  return out;
}

namespace {

// Moves every entry of `from` into `into`, replacing the ones `into` already holds.
void merge(ResourceSet& into, ResourceSet&& from) {
  for (auto& entry : from.fonts) {
    into.fonts.insert_or_assign(entry.first, std::move(entry.second));
  }
  for (auto& entry : from.color_spaces) {
    into.color_spaces.insert_or_assign(entry.first, std::move(entry.second));
  }
  for (auto& entry : from.draw_params) {
    into.draw_params.insert_or_assign(entry.first, std::move(entry.second));
  }
  for (auto& entry : from.multimedias) {
    into.multimedias.insert_or_assign(entry.first, std::move(entry.second));
  }
  for (auto& entry : from.composite_units) {
    into.composite_units.insert_or_assign(entry.first, std::move(entry.second));
  }
}

// The tables of one resource document held at `entry_name`. A document that is missing, corrupt or
// not an `ofd:Res` document contributes nothing: a resource is never worth aborting a load for.
ResourceSet load_res(const Package& pkg, std::string_view entry_name,
                     schema::Diagnostics* diagnostics) {
  if (entry_name.empty()) {
    return {};
  }
  std::vector<std::byte> bytes;
  try {
    bytes = pkg.read_entry(entry_name);
  } catch (const PackageError&) {
    return {};
  }
  pugi::xml_document doc;
  if (!xml::load(doc, bytes, nullptr)) {
    return {};
  }
  const pugi::xml_node res_root = xml::child(doc, xml::kOfdNs, "Res");
  if (!res_root) {
    return {};
  }
  return parse_resources(res_root, package_entry_directory(entry_name), diagnostics);
}

}  // namespace

ResourceSet load_resources(const Package& pkg, schema::Diagnostics* diagnostics) {
  // PublicRes first, so a DocumentRes entry with the same ID replaces it. Both elements may repeat:
  // each document the package declares is read, in the order it was written, and a later one
  // replaces the entries an earlier one already holds.
  ResourceSet merged;
  for (const std::string& entry : pkg.public_res_entries()) {
    merge(merged, load_res(pkg, entry, diagnostics));
  }
  for (const std::string& entry : pkg.document_res_entries()) {
    merge(merged, load_res(pkg, entry, diagnostics));
  }
  resolve_draw_param_colors(merged);
  return merged;
}

ResourceSet load_page_resources(const Package& pkg, const ResourceSet& base,
                                std::string_view page_entry, const std::vector<std::string>& refs,
                                schema::Diagnostics* diagnostics) {
  ResourceSet merged = base;
  const std::string directory = package_entry_directory(page_entry);
  for (const std::string& ref : refs) {
    merge(merged, load_res(pkg, resolve_package_entry(directory, ref), diagnostics));
  }
  resolve_draw_param_colors(merged);
  return merged;
}

}  // namespace ofd
