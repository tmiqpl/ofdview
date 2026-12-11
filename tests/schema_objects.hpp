#pragma once

// Builds the schema structs the way a document would carry them, so a layout test can say
// `text.size = 3.6f` instead of assembling a CT_Text by hand. A test-only header: the layout pass
// reads the same structs, and the point of the tests is to hand it what a page would.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/schema/page.hpp"
#include "ofd/schema/xml_reader.hpp"
#include "ofd/types.hpp"

namespace test {

// The A4 box a layout test's page is written in unless it says otherwise: the size the layout
// tests were written against, and what a page's own `Area` carries.
inline constexpr ofd::BBox kPageBox{0.0f, 0.0f, 210.0f, 297.0f};

// One CT_Color from the value a document writes: "255 0 0", "0.5", "#FF0000". The components are
// read by the schema's own reader, so a test's colour lands on the same scale a document's does.
inline ofd::schema::CT_Color color_of(std::string_view value) {
  const ofd::schema::Ctx ctx;
  const ofd::schema::Components components =
      ofd::schema::parse_components_text(ctx, "Color", value);
  ofd::schema::CT_Color color;
  color.value = components.value;
  color.value_hexed = components.hexed;
  color.value_whole_hex = components.whole_hex;
  color.value_unreadable = components.unreadable;
  return color;
}

// One `ofd:TextObject`: an ID, no text and no pen. A test sets the fields it is about.
inline ofd::schema::TextObject text_of(std::string_view id = "1") {
  ofd::schema::TextObject text;
  text.id = std::string(id);
  return text;
}

// One `ofd:PathObject` carrying `data` as its `AbbreviatedData`.
inline ofd::schema::PathObject path_of(std::string_view data, std::string_view id = "1") {
  ofd::schema::PathObject path;
  path.id = std::string(id);
  path.abbreviated_data = std::string(data);
  return path;
}

// One `ofd:ImageObject` placing the MultiMedia resource `resource_id`.
inline ofd::schema::ImageObject image_of(std::string_view resource_id, std::string_view id = "1") {
  ofd::schema::ImageObject image;
  image.id = std::string(id);
  image.resource_id = std::string(resource_id);
  return image;
}

// One `ofd:Layer` of `type` holding `objects` in document order.
inline ofd::schema::Layer layer_of(std::vector<ofd::schema::PageObject> objects,
                                   ofd::schema::LayerType type = ofd::schema::LayerType::Body) {
  ofd::schema::Layer layer;
  layer.type = type;
  layer.objects = std::move(objects);
  return layer;
}

// One `ofd:Page` with `area` as its `Area`, and `layers` in document order. A page with no area
// (`std::nullopt`) takes its size from a template page or from Document.xml.
inline ofd::schema::Page page_of(std::vector<ofd::schema::Layer> layers,
                                 std::optional<ofd::BBox> area = kPageBox) {
  ofd::schema::Page page;
  if (area) {
    ofd::schema::CT_PageArea page_area;
    page_area.physical_box = *area;
    page.area = page_area;
  }
  page.layers = std::move(layers);
  return page;
}

// The same page, holding one Body layer of `objects`.
inline ofd::schema::Page page_of(std::vector<ofd::schema::PageObject> objects,
                                 std::optional<ofd::BBox> area = kPageBox) {
  std::vector<ofd::schema::Layer> layers;
  layers.push_back(layer_of(std::move(objects)));
  return page_of(std::move(layers), area);
}

// One `ofd:CGTransform` (11.4): the `count` characters from `position` of the TextCode at
// `code_index` are drawn with `glyphs`.
inline ofd::schema::CT_CGTransform glyphs_of(int position, int count,
                                             std::vector<std::uint16_t> glyphs,
                                             int code_index = 0) {
  ofd::schema::CT_CGTransform transform;
  transform.code_position = position;
  transform.code_count = count;
  transform.glyph_count = static_cast<int>(glyphs.size());
  transform.glyphs = std::move(glyphs);
  transform.code_index = code_index;
  return transform;
}

}  // namespace test
