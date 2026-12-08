#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd/layout.hpp"
#include "ofd/resources.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"
#include "layout_helpers.hpp"
#include "schema_objects.hpp"
#include "test_framework.hpp"

using ofd::BBox;
using ofd::ClipItem;
using ofd::ClipPopItem;
using ofd::DisplayList;
using ofd::GlyphRunItem;
using ofd::ImageItem;
using ofd::LayoutInput;
using ofd::Matrix;
using ofd::PathItem;
using ofd::PathSeg;
using ofd::schema::ImageObject;
using ofd::schema::Layer;
using ofd::schema::PageObject;
using ofd::schema::PathObject;
using ofd::schema::TextObject;

namespace {

// One page of 210 x 297 mm holding `layers`, laid out with no resource tables.
DisplayList layout_layers(std::vector<Layer> layers) {
  const ofd::schema::Page page = test::page_of(std::move(layers));

  LayoutInput in;
  in.content = &page;
  return test::without_page_clip(ofd::layout_page(in));
}

// One page holding a single layer, with `clip` as its PageBlock boundary.
DisplayList layout_objects(std::vector<PageObject> objects,
                           std::optional<BBox> clip = std::nullopt) {
  Layer layer = test::layer_of(std::move(objects));
  layer.block_boundary = clip;
  return layout_layers({std::move(layer)});
}

// A path with `data` and a 1 mm pen, painting what 表 35 defaults to: the stroke.
PathObject path_object(std::string data) {
  PathObject path = test::path_of(data);
  path.line_width = 1.0f;
  return path;
}

// A text object at 4 mm with one TextCode at `x`, `y`.
TextObject text_object(std::string text, float x, float y) {
  TextObject object = test::text_of();
  object.size = 4.0f;
  ofd::schema::CT_TextCode code;
  code.text = std::move(text);
  code.x = x;
  code.y = y;
  object.codes.push_back(std::move(code));
  return object;
}

// One document colour on the 0..1 scale a synthetic page writes its components in.
ofd::schema::CT_Color rgb(float red, float green, float blue) {
  ofd::schema::CT_Color color;
  color.value = std::vector<float>{red, green, blue};
  return color;
}

// Compares a composed DIP value (a matrix applied to a coordinate) with one computed a
// different way: the two agree to within the rounding of the multiply and add.
bool near(float actual, float expected) {
  return std::fabs(static_cast<double>(actual) - static_cast<double>(expected)) <= 1e-3;
}

// One `ofd:Clip` with a single path area, spelled the way the schema holds it.
ofd::schema::CT_Clip clip_of(std::string data, BBox boundary = BBox{}) {
  ofd::schema::ClipArea area;
  PathObject path = test::path_of(data);
  path.boundary = boundary;
  area.content = std::move(path);
  return ofd::schema::CT_Clip{{std::move(area)}};
}

// One axial ramp between two document colours, from (x0, y0) to (x1, y1) in the object's own
// millimetres, as a fill colour.
ofd::schema::CT_Color axial_fill(float x0, float y0, float x1, float y1,
                                 std::string_view start, std::string_view end) {
  ofd::schema::CT_AxialShd ramp;
  ramp.start_point = ofd::Pos{x0, y0};
  ramp.end_point = ofd::Pos{x1, y1};
  ramp.stops.push_back(ofd::schema::GradientStop{0.0f, test::color_of(start)});
  ramp.stops.push_back(ofd::schema::GradientStop{1.0f, test::color_of(end)});
  ofd::schema::CT_Color fill = test::color_of(start);
  fill.axial = ramp;
  return fill;
}

}  // namespace

TEST(layout_path_gradient_index_points_at_its_ramp) {
  PathObject path = path_object("M 0 0 L 10 0 L 10 10 Z");
  path.boundary = BBox{20.0f, 30.0f, 40.0f, 40.0f};
  path.fill = true;
  path.fill_color = axial_fill(0.0f, 0.0f, 10.0f, 0.0f, "255 0 0", "0 255 0");

  const DisplayList list = layout_objects({path});
  REQUIRE(list.gradients.size() == std::size_t{1});
  const PathItem* item = std::get_if<PathItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  CHECK_EQ(item->fill_gradient, 0);
  // The stroke has no ramp of its own.
  CHECK_EQ(item->stroke_gradient, -1);
  // The solid fallback stays what the first stop paints.
  REQUIRE(item->fill.has_value());
  CHECK_EQ(*item->fill, 0xFFFF0000u);
}

// A segment position that is not a number is not a position any sort can compare: a bare `<`
// over a NaN is not a strict weak ordering. The layout stores it as 0 before sorting -- the rule
// the translator applies on the way to a Shader -- so the stops sort and reach the display list
// finite and inside the ramp's [0,1] domain.
TEST(layout_gradient_with_a_non_finite_position_sorts_finite) {
  PathObject path = path_object("M 0 0 L 10 0 L 10 10 Z");
  path.fill = true;
  ofd::schema::CT_AxialShd ramp;
  ramp.start_point = ofd::Pos{0.0f, 0.0f};
  ramp.end_point = ofd::Pos{10.0f, 0.0f};
  ramp.stops.push_back(ofd::schema::GradientStop{std::nanf(""), test::color_of("255 0 0")});
  ramp.stops.push_back(ofd::schema::GradientStop{0.25f, test::color_of("0 0 255")});
  path.fill_color = test::color_of("255 0 0");
  path.fill_color->axial = ramp;

  const DisplayList list = layout_objects({path});
  REQUIRE(list.gradients.size() == std::size_t{1});
  const ofd::GradientItem& item = list.gradients[0];
  REQUIRE(item.stops.size() == std::size_t{2});
  CHECK_EQ(item.stops[0].position, 0.0f);  // the NaN, stored where the translator stores it
  CHECK_EQ(item.stops[1].position, 0.25f);
  for (const ofd::GradientStopItem& stop : item.stops) {
    CHECK(std::isfinite(stop.position));
    CHECK(stop.position >= 0.0f);
    CHECK(stop.position <= 1.0f);
  }
}

// An object's own clip brackets its items: the push before, the pop after, and the region placed
// from the object's frame so the two land on one another.
TEST(layout_object_clips_bracket_the_object) {
  PathObject square = path_object("M 0 0 L 10.722 0 L 10.722 7.803 L 0 7.803");
  square.boundary = BBox{296.2176f, 94.7014f, 3.7825f, 2.7527f};
  ofd::schema::ClipArea area;
  PathObject clip_path = test::path_of("M 0 7.803 L 10.722 3.902 L 0 0 C");
  clip_path.boundary = BBox{0.0f, 0.0f, 10.722f, 7.803f};
  ofd::Matrix area_ctm;
  area_ctm.a = 0.3528f;
  area_ctm.d = 0.3528f;
  area.ctm = area_ctm;
  area.content = std::move(clip_path);
  square.clips.push_back(ofd::schema::CT_Clip{{std::move(area)}});

  const DisplayList list = layout_objects({square});
  REQUIRE(list.items.size() == std::size_t{3});
  const ClipItem* push = std::get_if<ClipItem>(&list.items[0]);
  REQUIRE(push != nullptr);
  CHECK(std::holds_alternative<PathItem>(list.items[1]));
  CHECK(std::holds_alternative<ClipPopItem>(list.items[2]));

  // The triangle is normalised into its own Boundary (here the geometry already fills it), the
  // Area's CTM scales it, and the object's Boundary origin moves it onto the page.
  REQUIRE(push->segs.size() == std::size_t{4});
  CHECK(near(push->segs[0].x[0], ofd::mm_to_dip(296.2176f)));
  CHECK(near(push->segs[0].x[1], ofd::mm_to_dip(94.7014f + 0.3528f * 7.803f)));
  CHECK(near(push->segs[1].x[0], ofd::mm_to_dip(296.2176f + 0.3528f * 10.722f)));
  CHECK(near(push->segs[1].x[1], ofd::mm_to_dip(94.7014f + 0.3528f * 3.902f)));
}

// Two `ofd:Clip` elements restrict the object twice, so they nest: push, push, paint, pop, pop.
TEST(layout_two_object_clips_nest) {
  PathObject square = path_object("M 0 0 L 10 0 L 10 10 L 0 10");
  square.clips = {clip_of("M 0 0 L 10 0 L 10 10 L 0 10", BBox{0.0f, 0.0f, 10.0f, 10.0f}),
                  clip_of("M 0 0 L 5 0 L 5 5 L 0 5", BBox{0.0f, 0.0f, 5.0f, 5.0f})};

  const DisplayList list = layout_objects({square});
  REQUIRE(list.items.size() == std::size_t{5});
  CHECK(std::holds_alternative<ClipItem>(list.items[0]));
  CHECK(std::holds_alternative<ClipItem>(list.items[1]));
  CHECK(std::holds_alternative<PathItem>(list.items[2]));
  CHECK(std::holds_alternative<ClipPopItem>(list.items[3]));
  CHECK(std::holds_alternative<ClipPopItem>(list.items[4]));
}

TEST(layout_path_object_uses_line_width_and_colors) {
  PathObject path = path_object("M 0 0 L 10 0");
  path.line_width = 2.0f;
  path.stroke = true;
  path.stroke_color = rgb(1.0f, 0.0f, 0.0f);
  path.cap = ofd::CapStyle::Round;
  path.join = ofd::JoinStyle::Round;

  const DisplayList list = layout_objects({path});
  REQUIRE(list.items.size() == std::size_t{1});
  const PathItem* item = std::get_if<PathItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  CHECK_EQ(item->stroke_width_dip, ofd::mm_to_dip(2.0f));
  REQUIRE(item->stroke.has_value());
  CHECK_EQ(*item->stroke, 0xFFFF0000u);
  CHECK(!item->fill.has_value());
  REQUIRE(item->segs.size() == std::size_t{2});
  CHECK_EQ(item->segs[0].kind, PathSeg::Kind::MoveTo);
  CHECK_EQ(item->segs[1].x[0], ofd::mm_to_dip(10.0f));
  CHECK_EQ(item->segs[1].x[1], 0.0f);
  CHECK(item->cap == ofd::CapStyle::Round);
  CHECK(item->join == ofd::JoinStyle::Round);
  // A path with no CTM is drawn under the identity.
  CHECK_EQ(item->transform[0], 1.0f);
  CHECK_EQ(item->transform[1], 0.0f);
  CHECK_EQ(item->transform[2], 0.0f);
  CHECK_EQ(item->transform[3], 1.0f);
  CHECK_EQ(item->transform[4], 0.0f);
  CHECK_EQ(item->transform[5], 0.0f);

  // A colour written the way a document writes one -- four components are CMYK -- reaches the
  // item as the red they name. A component out of range is to_bgra's own clamp, which
  // test_color.cpp pins.
  PathObject wild = path_object("M 0 0 L 1 1");
  wild.fill = true;
  wild.fill_color = test::color_of("0 255 255 0");

  const DisplayList clamped = layout_objects({wild});
  REQUIRE(clamped.items.size() == std::size_t{1});
  const PathItem* clamped_item = std::get_if<PathItem>(&clamped.items[0]);
  REQUIRE(clamped_item != nullptr);
  REQUIRE(clamped_item->fill.has_value());
  // Clamped to c=0, m=1, y=1: red.
  CHECK_EQ(*clamped_item->fill, 0xFFFF0000u);
  CHECK(!clamped_item->stroke.has_value());
}

TEST(layout_path_fill_and_stroke_both) {
  PathObject path = path_object("M 0 0 L 10 10");
  path.fill = true;
  path.fill_color = rgb(0.0f, 1.0f, 0.0f);
  path.stroke = true;
  path.stroke_color = rgb(0.0f, 0.0f, 1.0f);

  const DisplayList list = layout_objects({path});
  REQUIRE(list.items.size() == std::size_t{1});
  const PathItem* item = std::get_if<PathItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  REQUIRE(item->fill.has_value());
  REQUIRE(item->stroke.has_value());
  CHECK_EQ(*item->fill, 0xFF00FF00u);
  CHECK_EQ(*item->stroke, 0xFF0000FFu);
  // An object that paints neither still draws nothing: 表 35's `Stroke` default is what a path has
  // to turn off to paint nothing at all.
  PathObject plain = path_object("M 0 0 L 1 0");
  plain.stroke = false;
  const DisplayList bare = layout_objects({plain});
  REQUIRE(bare.items.size() == std::size_t{1});
  const PathItem* bare_item = std::get_if<PathItem>(&bare.items[0]);
  REQUIRE(bare_item != nullptr);
  CHECK(!bare_item->fill.has_value());
  CHECK(!bare_item->stroke.has_value());
}

TEST(layout_even_odd_rule_reaches_the_path_item) {
  PathObject even_odd = path_object("M 0 0 L 1 0 L 1 1 Z M 0.2 0.2 L 0.8 0.2 L 0.8 0.8 Z");
  even_odd.rule = ofd::schema::FillRule::EvenOdd;
  PathObject non_zero = path_object("M 0 0 L 1 0 L 1 1 Z");
  non_zero.rule = ofd::schema::FillRule::NonZero;

  const DisplayList list = layout_objects({even_odd, non_zero});
  REQUIRE(list.items.size() == std::size_t{2});

  const PathItem* first = std::get_if<PathItem>(&list.items[0]);
  REQUIRE(first != nullptr);
  CHECK(first->even_odd);

  const PathItem* second = std::get_if<PathItem>(&list.items[1]);
  REQUIRE(second != nullptr);
  CHECK(!second->even_odd);
}

TEST(layout_colour_alpha_reaches_the_paint_word) {
  // The colour's own Alpha multiplies the object's, and the packed word is what the
  // renderer draws with: a stroke at alpha 0 packs to a word with no alpha in it, so the
  // renderer paints nothing.
  PathObject faded = path_object("M 0 0 L 1 1");
  ofd::schema::CT_Color stroke = rgb(1.0f, 0.0f, 0.0f);
  stroke.alpha = 0;
  faded.stroke = true;
  faded.stroke_color = stroke;

  const DisplayList list = layout_objects({faded});
  REQUIRE(list.items.size() == std::size_t{1});
  const PathItem* item = std::get_if<PathItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  REQUIRE(item->stroke.has_value());
  CHECK_EQ((*item->stroke >> 24) & 0xFFu, 0u);
  CHECK_EQ((*item->stroke >> 16) & 0xFFu, 0xFFu);
}

TEST(layout_path_dash_pattern_converted) {
  // DashPattern is a list of millimetre lengths; the display list holds DIP.
  PathObject dashed = path_object("M 0 0 L 10 0");
  dashed.dash_pattern = std::vector<float>{1.0f, 2.0f};
  const DisplayList list = layout_objects({dashed});
  REQUIRE(list.items.size() == std::size_t{1});
  const PathItem* item = std::get_if<PathItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  REQUIRE(item->dash.size() == std::size_t{2});
  CHECK_EQ(item->dash[0], ofd::mm_to_dip(1.0f));
  CHECK_EQ(item->dash[1], ofd::mm_to_dip(2.0f));

  // No pattern means a solid stroke.
  const DisplayList solid = layout_objects({path_object("M 0 0 L 10 0")});
  REQUIRE(solid.items.size() == std::size_t{1});
  const PathItem* solid_item = std::get_if<PathItem>(&solid.items[0]);
  REQUIRE(solid_item != nullptr);
  CHECK(solid_item->dash.empty());
}

TEST(layout_image_object_uses_boundary_and_resource) {
  ImageObject image;
  image.resource_id = "12";
  image.boundary = BBox{10.0f, 20.0f, 30.0f, 40.0f};
  // A second placement of the same MultiMedia resource shares one request.
  ImageObject repeat;
  repeat.resource_id = "12";
  repeat.boundary = BBox{0.0f, 0.0f, 5.0f, 5.0f};

  const DisplayList list = layout_objects({image, repeat});
  REQUIRE(list.items.size() == std::size_t{2});
  const ImageItem* first = std::get_if<ImageItem>(&list.items[0]);
  const ImageItem* second = std::get_if<ImageItem>(&list.items[1]);
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  CHECK_EQ(first->dest_x, 0.0f);
  CHECK_EQ(first->dest_y, 0.0f);
  CHECK_EQ(first->dest_w, ofd::mm_to_dip(30.0f));
  CHECK_EQ(first->dest_h, ofd::mm_to_dip(40.0f));
  CHECK_EQ(first->image_index, 0);
  // No CTM: the box is what the picture fills, and the matrix only moves it to the Boundary's
  // corner -- the same composition a sized or turned picture gets.
  CHECK_EQ(first->transform[0], 1.0f);
  CHECK_EQ(first->transform[1], 0.0f);
  CHECK_EQ(first->transform[2], 0.0f);
  CHECK_EQ(first->transform[3], 1.0f);
  CHECK_EQ(first->transform[4], ofd::mm_to_dip(10.0f));
  CHECK_EQ(first->transform[5], ofd::mm_to_dip(20.0f));
  CHECK_EQ(second->image_index, 0);
  REQUIRE(list.images.size() == std::size_t{1});
  CHECK_EQ(list.images[0].resource_id, std::string("12"));
}

TEST(layout_image_request_carries_resource_bytes) {
  // The layout pass reads each distinct image file out of the package once, so the renderer
  // never has to touch the archive or the disk while painting. A resource the package does
  // not ship costs that image's bytes and nothing else: the page still lays out.
  ofd::ResourceSet resources;
  resources.multimedias.emplace("12", ofd::MultimediaRes{"12", "Pages/Images/a.png"});
  resources.multimedias.emplace("13", ofd::MultimediaRes{"13", "Pages/Images/gone.png"});

  std::vector<std::string> fetched;
  LayoutInput in;
  in.res = &resources;
  in.fetch_entry = [&fetched](std::string_view entry) -> std::vector<std::byte> {
    fetched.emplace_back(entry);
    if (entry == "Pages/Images/a.png") {
      return {std::byte{1}, std::byte{2}, std::byte{3}};
    }
    throw std::runtime_error("not in the package");
  };

  ImageObject image;
  image.resource_id = "12";
  image.boundary = BBox{10.0f, 20.0f, 30.0f, 40.0f};
  ImageObject repeat = image;
  ImageObject missing;
  missing.resource_id = "13";
  missing.boundary = BBox{5.0f, 5.0f, 5.0f, 5.0f};

  const ofd::schema::Page page = test::page_of({image, repeat, missing});
  in.content = &page;
  const DisplayList list = test::without_page_clip(ofd::layout_page(in));

  REQUIRE(list.images.size() == std::size_t{2});
  CHECK_EQ(list.images[0].resource_id, std::string("12"));
  CHECK_EQ(list.images[0].bytes.size(), std::size_t{3});
  CHECK_EQ(static_cast<int>(list.images[0].bytes[0]), 1);
  // One read per distinct resource, not per placement.
  CHECK_EQ(fetched.size(), std::size_t{2});

  // A file the package does not ship leaves empty bytes rather than failing the page.
  CHECK_EQ(list.images[1].resource_id, std::string("13"));
  CHECK(list.images[1].bytes.empty());
}

TEST(layout_clip_from_pageblock_boundary) {
  // A layer that carries a PageBlock boundary is bracketed by a clip pair.
  const BBox clip_box{5.0f, 6.0f, 100.0f, 200.0f};
  const DisplayList list = layout_objects({path_object("M 0 0 L 1 0")}, clip_box);

  REQUIRE(list.items.size() == std::size_t{3});
  const ClipItem* clip = std::get_if<ClipItem>(&list.items[0]);
  REQUIRE(clip != nullptr);
  CHECK(!clip->even_odd);
  REQUIRE(clip->segs.size() == std::size_t{5});
  CHECK_EQ(clip->segs[0].kind, PathSeg::Kind::MoveTo);
  CHECK_EQ(clip->segs[0].x[0], ofd::mm_to_dip(5.0f));
  CHECK_EQ(clip->segs[0].x[1], ofd::mm_to_dip(6.0f));
  CHECK_EQ(clip->segs[1].x[0], ofd::mm_to_dip(105.0f));
  CHECK_EQ(clip->segs[1].x[1], ofd::mm_to_dip(6.0f));
  CHECK_EQ(clip->segs[2].x[0], ofd::mm_to_dip(105.0f));
  CHECK_EQ(clip->segs[2].x[1], ofd::mm_to_dip(206.0f));
  CHECK_EQ(clip->segs[3].x[0], ofd::mm_to_dip(5.0f));
  CHECK_EQ(clip->segs[3].x[1], ofd::mm_to_dip(206.0f));
  CHECK_EQ(clip->segs[4].kind, PathSeg::Kind::Close);
  CHECK(std::holds_alternative<PathItem>(list.items[1]));
  CHECK(std::holds_alternative<ClipPopItem>(list.items[2]));

  // A layer without a boundary emits neither half of the pair.
  const DisplayList unclipped = layout_objects({path_object("M 0 0 L 1 0")});
  REQUIRE(unclipped.items.size() == std::size_t{1});
  CHECK(std::holds_alternative<PathItem>(unclipped.items[0]));
}

TEST(layout_clip_pairs_per_layer) {
  // Layers are flattened from their page blocks, so each one that carries a boundary
  // emits its own pair, in document order.
  Layer first = test::layer_of({path_object("M 0 0 L 1 0")});
  first.block_boundary = BBox{0.0f, 0.0f, 10.0f, 10.0f};
  Layer second = test::layer_of({path_object("M 0 0 L 1 0")});
  second.block_boundary = BBox{20.0f, 20.0f, 10.0f, 10.0f};

  const DisplayList list = layout_layers({first, second});
  REQUIRE(list.items.size() == std::size_t{6});
  CHECK(std::holds_alternative<ClipItem>(list.items[0]));
  CHECK(std::holds_alternative<PathItem>(list.items[1]));
  CHECK(std::holds_alternative<ClipPopItem>(list.items[2]));
  CHECK(std::holds_alternative<ClipItem>(list.items[3]));
  CHECK(std::holds_alternative<PathItem>(list.items[4]));
  CHECK(std::holds_alternative<ClipPopItem>(list.items[5]));
  const ClipItem* second_clip = std::get_if<ClipItem>(&list.items[3]);
  REQUIRE(second_clip != nullptr);
  CHECK_EQ(second_clip->segs[0].x[0], ofd::mm_to_dip(20.0f));
  CHECK_EQ(second_clip->segs[0].x[1], ofd::mm_to_dip(20.0f));
}

TEST(layout_clip_normalises_inverted_boundary) {
  // A Boundary with a negative extent describes the same rectangle written the other way
  // round; it must clip to that rectangle instead of to an empty region.
  const DisplayList list = layout_objects({path_object("M 0 0 L 1 0")},
                                          BBox{105.0f, 206.0f, -100.0f, -200.0f});
  REQUIRE(list.items.size() == std::size_t{3});
  const ClipItem* clip = std::get_if<ClipItem>(&list.items[0]);
  REQUIRE(clip != nullptr);
  REQUIRE(clip->segs.size() == std::size_t{5});
  CHECK_EQ(clip->segs[0].x[0], ofd::mm_to_dip(5.0f));
  CHECK_EQ(clip->segs[0].x[1], ofd::mm_to_dip(6.0f));
  CHECK_EQ(clip->segs[1].x[0], ofd::mm_to_dip(105.0f));
  CHECK_EQ(clip->segs[1].x[1], ofd::mm_to_dip(6.0f));
  CHECK_EQ(clip->segs[2].x[0], ofd::mm_to_dip(105.0f));
  CHECK_EQ(clip->segs[2].x[1], ofd::mm_to_dip(206.0f));
  CHECK_EQ(clip->segs[3].x[0], ofd::mm_to_dip(5.0f));
  CHECK_EQ(clip->segs[3].x[1], ofd::mm_to_dip(206.0f));
  CHECK_EQ(clip->segs[4].kind, PathSeg::Kind::Close);
  CHECK(std::holds_alternative<PathItem>(list.items[1]));
  CHECK(std::holds_alternative<ClipPopItem>(list.items[2]));
}

TEST(layout_ctm_rotation_180_flips_origin) {
  // A page turned right round: the CTM maps (x, y) to (210 - x, 297 - y).
  Matrix flip;
  flip.a = -1.0f;
  flip.d = -1.0f;
  flip.e = 210.0f;
  flip.f = 297.0f;

  TextObject text = text_object("A", 10.0f, 20.0f);
  text.ctm = flip;
  PathObject path = path_object("M 10 20 L 10 30");
  path.ctm = flip;
  ImageObject image;
  image.resource_id = "12";
  image.boundary = BBox{10.0f, 20.0f, 30.0f, 40.0f};
  image.ctm = flip;

  const DisplayList list = layout_objects({text, path, image});
  REQUIRE(list.items.size() == std::size_t{3});

  // The run's origin has the turn folded in, and only the turn is left in the matrix.
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->origin_x, ofd::mm_to_dip(200.0f));
  CHECK_EQ(run->origin_y, ofd::mm_to_dip(277.0f));
  CHECK_EQ(run->transform[0], -1.0f);
  CHECK_EQ(run->transform[1], 0.0f);
  CHECK_EQ(run->transform[2], 0.0f);
  CHECK_EQ(run->transform[3], -1.0f);
  CHECK_EQ(run->transform[4], 0.0f);
  CHECK_EQ(run->transform[5], 0.0f);

  // The path's own point stays in object space and the CTM travels in the transform.
  const PathItem* item = std::get_if<PathItem>(&list.items[1]);
  REQUIRE(item != nullptr);
  REQUIRE(item->segs.size() == std::size_t{2});
  CHECK_EQ(item->segs[0].x[0], ofd::mm_to_dip(10.0f));
  CHECK_EQ(item->segs[0].x[1], ofd::mm_to_dip(20.0f));
  CHECK_EQ(item->transform[0], -1.0f);
  CHECK_EQ(item->transform[3], -1.0f);
  CHECK_EQ(item->transform[4], ofd::mm_to_dip(210.0f));
  CHECK_EQ(item->transform[5], ofd::mm_to_dip(297.0f));
  // Transformed by the matrix, that point lands where the text origin does.
  const float placed_x = item->transform[0] * item->segs[0].x[0] +
                         item->transform[2] * item->segs[0].x[1] + item->transform[4];
  const float placed_y = item->transform[1] * item->segs[0].x[0] +
                         item->transform[3] * item->segs[0].x[1] + item->transform[5];
  CHECK(near(placed_x, run->origin_x));
  CHECK(near(placed_y, run->origin_y));

  // The same turn reaches the image: it changes no area, so it is the box that turns, and the
  // picture lands upside down where the box's own corners go -- the mirror of 190..220 mm by
  // 277..317 mm, not a 1 mm square hung off the page's corner.
  const ImageItem* picture = std::get_if<ImageItem>(&list.items[2]);
  REQUIRE(picture != nullptr);
  CHECK_EQ(picture->dest_x, 0.0f);
  CHECK_EQ(picture->dest_y, 0.0f);
  CHECK_EQ(picture->dest_w, ofd::mm_to_dip(30.0f));
  CHECK_EQ(picture->dest_h, ofd::mm_to_dip(40.0f));
  CHECK_EQ(picture->transform[0], -1.0f);
  CHECK_EQ(picture->transform[1], 0.0f);
  CHECK_EQ(picture->transform[2], 0.0f);
  CHECK_EQ(picture->transform[3], -1.0f);
  // Applied after the turn, the Boundary moves the turned box: the turn maps the box's corner to
  // (210, 297), and the Boundary origin adds (10, 20).
  CHECK_EQ(picture->transform[4], ofd::mm_to_dip(220.0f));
  CHECK_EQ(picture->transform[5], ofd::mm_to_dip(317.0f));
  const float image_x = picture->transform[0] * picture->dest_w +
                        picture->transform[2] * picture->dest_h + picture->transform[4];
  const float image_y = picture->transform[1] * picture->dest_w +
                        picture->transform[3] * picture->dest_h + picture->transform[5];
  CHECK(near(image_x, ofd::mm_to_dip(190.0f)));
  CHECK(near(image_y, ofd::mm_to_dip(277.0f)));
}

TEST(layout_ctm_negative_scale_recorded) {
  // A mirror in x: the transform keeps the negative scale for the renderer...
  Matrix mirror;
  mirror.a = -1.0f;
  PathObject path = path_object("M 10 20 L 30 20");
  path.ctm = mirror;

  const DisplayList list = layout_objects({path});
  REQUIRE(list.items.size() == std::size_t{1});
  const PathItem* item = std::get_if<PathItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  CHECK(item->transform[0] < 0.0f);
  CHECK_EQ(item->transform[0], -1.0f);
  CHECK_EQ(item->transform[3], 1.0f);
  CHECK_EQ(item->segs[0].x[0], ofd::mm_to_dip(10.0f));
  CHECK_EQ(item->segs[0].x[1], ofd::mm_to_dip(20.0f));

  // ...and an image carries it too: the unit square is mirrored about x = 200 and the
  // Boundary moves the mirrored square by (10, 20), so its [0, 1] mm span lands on
  // [180, 210] mm: the box turned back to front, which is how the sample writes its 镜像.
  ImageObject image;
  image.resource_id = "12";
  image.boundary = BBox{10.0f, 20.0f, 30.0f, 40.0f};
  Matrix placed;
  placed.a = -1.0f;
  placed.e = 200.0f;
  image.ctm = placed;

  const DisplayList mirrored = layout_objects({image});
  REQUIRE(mirrored.items.size() == std::size_t{1});
  const ImageItem* placed_item = std::get_if<ImageItem>(&mirrored.items[0]);
  REQUIRE(placed_item != nullptr);
  CHECK_EQ(placed_item->dest_x, 0.0f);
  CHECK_EQ(placed_item->dest_y, 0.0f);
  CHECK_EQ(placed_item->dest_w, ofd::mm_to_dip(30.0f));
  CHECK_EQ(placed_item->dest_h, ofd::mm_to_dip(40.0f));
  CHECK_EQ(placed_item->transform[0], -1.0f);
  CHECK_EQ(placed_item->transform[1], 0.0f);
  CHECK_EQ(placed_item->transform[2], 0.0f);
  CHECK_EQ(placed_item->transform[3], 1.0f);
  // The CTM's own translation of 200 mm and the Boundary origin of 10 mm add up.
  CHECK_EQ(placed_item->transform[4], ofd::mm_to_dip(210.0f));
  CHECK_EQ(placed_item->transform[5], ofd::mm_to_dip(20.0f));
  const float left = placed_item->transform[0] * placed_item->dest_x + placed_item->transform[4];
  const float right = placed_item->transform[0] * (placed_item->dest_x + placed_item->dest_w) +
                      placed_item->transform[4];
  CHECK(near(left, ofd::mm_to_dip(210.0f)));
  CHECK(near(right, ofd::mm_to_dip(180.0f)));
}

TEST(layout_text_ctm_residual_rotation_recorded) {
  // A quarter turn: origin and size take the rotation, and the residual matrix carries
  // the turn itself so the glyphs are not drawn upright.
  Matrix rotate;
  rotate.a = 0.0f;
  rotate.b = 1.0f;
  rotate.c = -1.0f;
  rotate.d = 0.0f;

  TextObject text = text_object("A", 10.0f, 20.0f);
  text.ctm = rotate;

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{1});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->origin_x, ofd::mm_to_dip(-20.0f));
  CHECK_EQ(run->origin_y, ofd::mm_to_dip(10.0f));
  CHECK_EQ(run->size_dip, ofd::mm_to_dip(4.0f));
  CHECK_EQ(run->transform[0], 0.0f);
  CHECK_EQ(run->transform[1], 1.0f);
  CHECK_EQ(run->transform[2], -1.0f);
  CHECK_EQ(run->transform[3], 0.0f);
}

TEST(layout_objects_keep_source_order) {
  TextObject text = text_object("A", 1.0f, 2.0f);
  PathObject first_path = path_object("M 0 0 L 5 5");
  first_path.line_width = 3.0f;
  ImageObject image;
  image.resource_id = "20";
  image.boundary = BBox{1.0f, 2.0f, 3.0f, 4.0f};
  PathObject second_path = path_object("M 5 5 L 9 9");
  second_path.line_width = 4.0f;

  const DisplayList list = layout_objects({text, first_path, image, second_path});
  REQUIRE(list.items.size() == std::size_t{4});
  CHECK(std::holds_alternative<GlyphRunItem>(list.items[0]));
  REQUIRE(std::holds_alternative<PathItem>(list.items[1]));
  CHECK(std::holds_alternative<ImageItem>(list.items[2]));
  REQUIRE(std::holds_alternative<PathItem>(list.items[3]));
  CHECK_EQ(std::get<PathItem>(list.items[1]).stroke_width_dip, ofd::mm_to_dip(3.0f));
  CHECK_EQ(std::get<PathItem>(list.items[3]).stroke_width_dip, ofd::mm_to_dip(4.0f));
}

TEST(layout_path_with_unparseable_data_emits_nothing) {
  // Damaged path data costs that object, not the page.
  const DisplayList list = layout_objects({path_object(""), path_object("nonsense")});
  CHECK(list.items.empty());
}

TEST(layout_image_without_resource_is_skipped) {
  // Nothing to decode and nothing to draw: no item and no image request.
  ImageObject image;
  image.boundary = BBox{1.0f, 2.0f, 3.0f, 4.0f};

  const DisplayList list = layout_objects({image});
  CHECK(list.items.empty());
  CHECK(list.images.empty());
}

TEST(layout_path_boundary_places_the_item) {
  // Path data stays in the object's own coordinates and the Boundary origin travels in the
  // item's matrix, so a rotated CTM rotates the object about its own origin and the Boundary
  // then places the result -- page = Boundary + CTM(local).
  PathObject path = path_object("M 0 0.2 L 73 0.2");
  path.boundary = BBox{68.5f, 17.8f, 73.0f, 0.4f};

  const DisplayList list = layout_objects({path});
  REQUIRE(list.items.size() == std::size_t{1});
  const PathItem* item = std::get_if<PathItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  REQUIRE(item->segs.size() == std::size_t{2});
  CHECK_EQ(item->segs[0].x[0], 0.0f);
  CHECK_EQ(item->segs[0].x[1], ofd::mm_to_dip(0.2f));
  CHECK_EQ(item->segs[1].x[0], ofd::mm_to_dip(73.0f));
  CHECK_EQ(item->segs[1].x[1], ofd::mm_to_dip(0.2f));
  // The Boundary enters as the matrix's translation, once: page = Boundary + CTM(local).
  CHECK_EQ(item->transform[0], 1.0f);
  CHECK_EQ(item->transform[4], ofd::mm_to_dip(68.5f));
  CHECK_EQ(item->transform[5], ofd::mm_to_dip(17.8f));

  // The same path under a quarter turn: the points rotate about the object's own origin and
  // the Boundary is added afterwards, which is what keeps a seal's curved text on its circle.
  PathObject turned = path;
  ofd::Matrix ctm;
  ctm.a = 0.0f;
  ctm.b = 1.0f;
  ctm.c = -1.0f;
  ctm.d = 0.0f;
  turned.ctm = ctm;
  const DisplayList turned_list = layout_objects({turned});
  const PathItem* turned_item = std::get_if<PathItem>(&turned_list.items[0]);
  REQUIRE(turned_item != nullptr);
  CHECK_EQ(turned_item->transform[0], 0.0f);
  CHECK_EQ(turned_item->transform[1], 1.0f);
  CHECK_EQ(turned_item->transform[4], ofd::mm_to_dip(68.5f));
}

TEST(layout_object_clip_keeps_the_path_as_written) {
  // A clip path is drawn where its own numbers put it, inside the object it cuts: an ellipse
  // written 18.4..61.6 mm across a 80 mm-wide area is a 43 mm ellipse with margins, not one
  // stretched to fill the area. Stretching every clip into its own Boundary turned a stamp-sized
  // hole into the whole object, which is how a stress sample's clipped gradient came out as a
  // plain rectangle.
  PathObject object = path_object("M 0 0 L 80 0 L 80 34 L 0 34 C");
  object.boundary = BBox{15.0f, 162.0f, 80.0f, 34.0f};
  object.clips.push_back(clip_of(
      "M 40 3 B 51.8 3 61.6 10.5 61.6 17 B 61.6 23.5 51.8 31 40 31 C",
      BBox{0.0f, 0.0f, 80.0f, 34.0f}));

  const DisplayList list = layout_objects({object});
  REQUIRE(list.items.size() == std::size_t{3});
  const ClipItem* const push = std::get_if<ClipItem>(&list.items[0]);
  REQUIRE(push != nullptr);
  // The ellipse's leftmost point is (18.4, 17) in the area's own coordinates, and the object's
  // Boundary origin (15, 162) places it on the page.
  REQUIRE(push->segs.size() >= std::size_t{2});
  CHECK(near(push->segs[0].x[0], ofd::mm_to_dip(15.0f + 40.0f)));
  CHECK(near(push->segs[0].x[1], ofd::mm_to_dip(162.0f + 3.0f)));
}

TEST(layout_object_clip_from_a_path_object_brackets_the_object) {
  // The clip a real document writes -- `Clip/Area/PathObject` -- has to reach the display list as
  // a clip pair around the object it was written on, or the object paints whole.
  PathObject object = path_object("M 0 0 L 80 0 L 80 34 L 0 34 C");
  object.boundary = BBox{15.0f, 162.0f, 80.0f, 34.0f};
  object.clips.push_back(clip_of(
      "M 40 3 B 51.8 3 61.6 10.5 61.6 17 B 61.6 23.5 51.8 31 40 31 C",
      BBox{0.0f, 0.0f, 80.0f, 34.0f}));

  const DisplayList list = layout_objects({object});
  REQUIRE(list.items.size() == std::size_t{3});
  const ClipItem* const push = std::get_if<ClipItem>(&list.items[0]);
  REQUIRE(push != nullptr);
  CHECK(push->segs.size() >= std::size_t{2});
  CHECK(std::holds_alternative<PathItem>(list.items[1]));
  CHECK(std::holds_alternative<ClipPopItem>(list.items[2]));
}

// A vertical label: `ReadDirection="90"` reads a column downwards, and 表 46's `DeltaY` is what
// says how far each row sits below the one before it. The offsets are what the shaper folds into
// per-glyph offsets, so the run stays a single item; the `ReadDirection` itself adds no step -- a
// code that writes no `DeltaY` is not one character a row, it is every character where the code put
// it.
TEST(layout_vertical_text_stacks_one_character_per_row) {
  TextObject text = test::text_of();
  text.font = "10";
  text.boundary = BBox{14.0f, 80.0f, 4.2f, 22.0f};
  text.size = 3.6f;
  text.read_direction = 90;
  ofd::schema::CT_TextCode code;
  code.text = "竖排文字";
  code.x = 0.0f;
  code.y = 3.1f;
  code.delta_y = std::vector<float>{3.6f, 3.6f, 3.6f};
  text.codes.push_back(code);

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{1});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  REQUIRE(run->offsets_y_dip.size() == std::size_t{4});
  REQUIRE(run->advances_dip.size() == std::size_t{4});
  // One row per character, the `DeltaY` apart, and no sideways advance at all.
  const float size = ofd::mm_to_dip(3.6f);
  for (std::size_t i = 0; i < 4; ++i) {
    CHECK(near(run->offsets_y_dip[i], size * static_cast<float>(i)));
    CHECK_EQ(run->advances_dip[i], 0.0f);
  }
  CHECK(run->advances_are_absolute);
  // The first character keeps the baseline the code gave it.
  CHECK(near(run->origin_x, ofd::mm_to_dip(14.0f)));
  CHECK(near(run->origin_y, ofd::mm_to_dip(80.0f + 3.1f)));
}

// The same code without `DeltaY`: no row is written, so none is made up. Every character stays on
// the code's own baseline and the run advances nowhere.
TEST(layout_vertical_text_without_deltay_keeps_one_baseline) {
  TextObject text = test::text_of();
  text.font = "10";
  text.size = 3.6f;
  text.read_direction = 90;
  text.codes.push_back(ofd::schema::CT_TextCode{"\xE7\xAB\x96\xE6\x8E\x92", 0.0f, 3.1f});

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{1});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  CHECK(run->offsets_y_dip.empty());
  REQUIRE(run->advances_dip.size() == std::size_t{2});
  CHECK_EQ(run->advances_dip[0], 0.0f);
  CHECK_EQ(run->advances_dip[1], 0.0f);
}

// `ReadDirection="270"` is 表 47's other vertical direction: a column read upwards, which the
// document writes as negative `DeltaY`. The `ReadDirection` does not flip the sign for it -- the
// list is the step, as written.
TEST(layout_vertical_text_read_upwards_stacks_rows_up) {
  TextObject text = test::text_of();
  text.font = "10";
  text.boundary = BBox{14.0f, 80.0f, 4.2f, 22.0f};
  text.size = 3.6f;
  text.read_direction = 270;
  ofd::schema::CT_TextCode code;
  code.text = "竖排文字";
  code.x = 0.0f;
  code.y = 30.0f;
  code.delta_y = std::vector<float>{-3.6f, -3.6f, -3.6f};
  text.codes.push_back(code);

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{1});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  REQUIRE(run->offsets_y_dip.size() == std::size_t{4});
  const float size = ofd::mm_to_dip(3.6f);
  for (std::size_t i = 0; i < 4; ++i) {
    // Upwards: the offsets are the row above the baseline, not below it.
    CHECK(near(run->offsets_y_dip[i], -size * static_cast<float>(i)));
  }
}

// `ReadDirection="180"`: right to left. The glyphs stay upright and the run keeps its baseline;
// what the direction does is order the document's own `DeltaX` -- it does not turn the numbers
// around and it does not supply a step of its own. A code that writes advances walks them; one
// that writes none stands still.
TEST(layout_read_direction_180_advances_leftwards) {
  TextObject text = test::text_of();
  text.font = "10";
  text.size = 3.6f;
  text.read_direction = 180;
  // A right-to-left label writes its advances as negatives, the way the pen has to walk.
  text.codes.push_back(
      ofd::schema::CT_TextCode{"\xE5\x8F\xB3\xE5\x90\x91", 30.0f, 3.1f,
                               std::vector<float>{-1.5f, -1.5f}, std::nullopt});

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{1});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  REQUIRE(run->advances_dip.size() == std::size_t{2});
  CHECK_EQ(run->advances_dip[0], -ofd::mm_to_dip(1.5f));
  CHECK_EQ(run->advances_dip[1], -ofd::mm_to_dip(1.5f));
  CHECK(run->advances_are_absolute);
  CHECK_EQ(run->offsets_y_dip.size(), std::size_t{0});
}

// The same label without `DeltaX`: nothing is negated and nothing is stepped in.
TEST(layout_read_direction_180_without_deltax_stands_still) {
  TextObject text = test::text_of();
  text.font = "10";
  text.size = 3.6f;
  text.read_direction = 180;
  text.codes.push_back(ofd::schema::CT_TextCode{"\xE5\x8F\xB3\xE5\x90\x91", 30.0f, 3.1f});

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{1});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  REQUIRE(run->advances_dip.size() == std::size_t{2});
  CHECK_EQ(run->advances_dip[0], 0.0f);
  CHECK_EQ(run->advances_dip[1], 0.0f);
}
// `CharDirection="90"` turns each character on its row, a quarter clockwise: its top faces the
// right. A run carries one transform for all of its glyphs, so each turned character is a run of
// its own, placed where its row put it.
TEST(layout_char_direction_turns_each_character_on_its_row) {
  TextObject text = test::text_of();
  text.font = "10";
  text.boundary = BBox{40.0f, 80.0f, 4.2f, 22.0f};
  text.size = 3.6f;
  text.read_direction = 90;
  text.char_direction = 90;
  ofd::schema::CT_TextCode code;
  code.text = "竖排文字";
  code.x = 0.0f;
  code.y = 3.1f;
  code.delta_y = std::vector<float>{3.6f, 3.6f, 3.6f};
  text.codes.push_back(code);

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{4});
  const float size = ofd::mm_to_dip(3.6f);
  for (std::size_t i = 0; i < 4; ++i) {
    const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[i]);
    REQUIRE(run != nullptr);
    CHECK_EQ(run->offsets_y_dip.size(), std::size_t{0});
    // The character is placed by its origin, so the run it was cut into carries no advance.
    CHECK_EQ(run->advances_dip.size(), std::size_t{0});
    // One character each, on its own row, at the same column.
    CHECK_EQ(run->utf8.size(), std::size_t{3});  // one CJK character is three UTF-8 bytes
    CHECK(near(run->origin_x, ofd::mm_to_dip(40.0f)));
    CHECK(near(run->origin_y, ofd::mm_to_dip(80.0f + 3.1f) + size * static_cast<float>(i)));
    // On its side: the renderer moves the glyph by its ascent so its box fills the row.
    CHECK(run->sideways);
    // A quarter turn clockwise: (x, y) -> (-y, x).
    CHECK(near(run->transform[0], 0.0f));
    CHECK(near(run->transform[1], 1.0f));
    CHECK(near(run->transform[2], -1.0f));
    CHECK(near(run->transform[3], 0.0f));
  }
}

// A run whose advances the document did write is placed on them: each turned character is a run of
// its own, starting where its own advance puts it.
TEST(layout_char_direction_places_each_character_on_its_advance) {
  TextObject text = text_object("ABCD", 0.0f, 0.0f);
  text.char_direction = 90;
  text.codes.front().delta_x = std::vector<float>{2.0f, 2.0f, 2.0f, 2.0f};

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{4});
  for (std::size_t index = 0; index < 4; ++index) {
    const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[index]);
    REQUIRE(run != nullptr);
    CHECK_EQ(run->utf8.size(), std::size_t{1});
    CHECK(run->sideways);
    CHECK(near(run->origin_x, ofd::mm_to_dip(2.0f) * static_cast<float>(index)));
    CHECK(near(run->origin_y, 0.0f));
    CHECK_EQ(run->turn, 0);
  }
}

TEST(layout_hollow_text_carries_its_pen_through) {
  // The run says how it is painted as well as what it says: the pen's colour and width travel with
  // it, and `Fill="false"` keeps the fill from painting on top of the hollow letters.
  TextObject text = text_object("HOLLOW", 0.0f, 2.0f);
  text.size = 9.0f;
  text.boundary = BBox{14.0f, 116.0f, 129.0f, 12.0f};
  text.has_boundary = true;
  text.fill = false;
  text.stroke = true;
  text.line_width = 0.35f;
  text.stroke_color = rgb(0.0f, 0.0f, 0.0f);
  // 表 34's pen, which a text object strokes with exactly as a path does: a dashed outline in
  // round-capped, beveled segments. The lengths travel in the run's own page DIP, so the CTM that
  // scaled the width scaled them too.
  text.cap = ofd::CapStyle::Round;
  text.join = ofd::JoinStyle::Bevel;
  text.miter_limit = 2.5f;
  text.dash_pattern = std::vector<float>{1.0f, 2.0f};
  text.dash_offset = 0.5f;

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{3});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[1]);
  REQUIRE(run != nullptr);
  CHECK(!run->fill_text);
  CHECK(run->stroke_text);
  CHECK_EQ(run->stroke_width_dip, ofd::mm_to_dip(0.35f));
  CHECK(run->cap == ofd::CapStyle::Round);
  CHECK(run->join == ofd::JoinStyle::Bevel);
  CHECK_EQ(run->miter_limit, 2.5f);
  REQUIRE(run->dash.size() == std::size_t{2});
  CHECK_EQ(run->dash[0], ofd::mm_to_dip(1.0f));
  CHECK_EQ(run->dash[1], ofd::mm_to_dip(2.0f));
  CHECK_EQ(run->dash_offset_dip, ofd::mm_to_dip(0.5f));
}

TEST(layout_image_mask_becomes_a_request_of_its_own) {
  // The mask is a picture file in the same package, so the item names it the way it names the
  // picture -- a second request -- and the renderer decides where each pixel of the picture goes.
  ImageObject image;
  image.resource_id = "301";
  image.image_mask = "302";
  image.boundary = BBox{10.0f, 20.0f, 30.0f, 40.0f};

  ofd::ResourceSet resources;
  resources.multimedias.emplace("301", ofd::MultimediaRes{"301", "Pages/Images/color.png"});
  resources.multimedias.emplace("302", ofd::MultimediaRes{"302", "Pages/Images/mask.png"});

  const ofd::schema::Page page = test::page_of({image});

  LayoutInput in;
  in.content = &page;
  in.res = &resources;
  in.fetch_entry = [](std::string_view) -> std::vector<std::byte> {
    return {std::byte{1}};
  };
  const DisplayList list = test::without_page_clip(ofd::layout_page(in));

  REQUIRE(list.items.size() == std::size_t{1});
  const ImageItem* item = std::get_if<ImageItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  REQUIRE(list.images.size() == std::size_t{2});
  CHECK_EQ(list.images[0].resource_id, std::string("301"));
  CHECK_EQ(list.images[1].resource_id, std::string("302"));
  CHECK_EQ(item->image_index, 0);
  CHECK_EQ(item->mask_index, 1);
}

TEST(layout_image_ctm_draws_unit_square) {
  // The real e-invoice shape: a 20x CTM draws the object's unit square 20 mm wide, and the
  // Boundary origin then places it at (8.5, 3.5) mm. Reading the Boundary as the size
  // instead would draw a 20 mm picture scaled by 20 -- 400 mm across.
  ImageObject image;
  image.resource_id = "106";
  image.boundary = BBox{8.5f, 3.5f, 20.0f, 20.0f};
  Matrix scale;
  scale.a = 20.0f;
  scale.d = 20.0f;
  image.ctm = scale;

  const DisplayList list = layout_objects({image});
  REQUIRE(list.items.size() == std::size_t{1});
  const ImageItem* item = std::get_if<ImageItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  CHECK_EQ(item->dest_x, 0.0f);
  CHECK_EQ(item->dest_y, 0.0f);
  CHECK_EQ(item->dest_w, ofd::mm_to_dip(1.0f));
  CHECK_EQ(item->dest_h, ofd::mm_to_dip(1.0f));
  CHECK_EQ(item->transform[0], 20.0f);
  CHECK_EQ(item->transform[3], 20.0f);
  CHECK_EQ(item->transform[4], ofd::mm_to_dip(8.5f));
  CHECK_EQ(item->transform[5], ofd::mm_to_dip(3.5f));
  // The placed square spans 8.5..28.5 mm in x and 3.5..23.5 mm in y.
  const float right = item->transform[0] * item->dest_w + item->transform[4];
  const float bottom = item->transform[3] * item->dest_h + item->transform[5];
  CHECK(near(right, ofd::mm_to_dip(28.5f)));
  CHECK(near(bottom, ofd::mm_to_dip(23.5f)));
}

// One composite holding `objects`, with `boundary` and the CTM written over it when given.
std::shared_ptr<ofd::schema::CompositeObject> composite_object(
    BBox boundary, std::vector<PageObject> objects, std::optional<Matrix> ctm = std::nullopt) {
  auto composite = std::make_shared<ofd::schema::CompositeObject>();
  composite->boundary = boundary;
  composite->has_boundary = true;
  composite->ctm = ctm;
  composite->inline_objects = std::move(objects);
  return composite;
}

TEST(layout_composite_places_its_children_in_its_own_space) {
  // A group's children are written in the group's coordinates: a path at (0, 0) inside a group whose
  // Boundary starts at (41, 47) lands at (41, 47) on the page, and the group paints its children in
  // document order between nothing at all -- a group is a unit like any other.
  PathObject child = path_object("M 0 0 L 10 0");
  const DisplayList list =
      layout_objects({composite_object(BBox{41.0f, 47.0f, 42.0f, 42.0f}, {child})});

  REQUIRE(list.items.size() == std::size_t{3});
  const PathItem* path = std::get_if<PathItem>(&list.items[1]);
  REQUIRE(path != nullptr);
  CHECK_EQ(path->transform[0], 1.0f);
  CHECK_EQ(path->transform[4], ofd::mm_to_dip(41.0f));
  CHECK_EQ(path->transform[5], ofd::mm_to_dip(47.0f));
}

TEST(layout_composite_ctm_turns_its_children_about_its_own_origin) {
  // The group's CTM is in the container's space, so a turn of the group turns everything inside it
  // about the group's origin -- a 120 degree turn about (0, 0) of a group at (157, 47) leaves the
  // child's origin at (157, 47) and leaves the rotation in the child's matrix.
  PathObject child = path_object("M 1 0 L 11 0");
  Matrix turn;
  turn.a = -0.5f;
  turn.b = 0.8660254f;
  turn.c = -0.8660254f;
  turn.d = -0.5f;
  turn.e = 49.6865f;
  turn.f = 13.3135f;

  const DisplayList list = layout_objects(
      {composite_object(BBox{157.0f, 47.0f, 42.0f, 42.0f}, {child}, turn)});
  REQUIRE(list.items.size() == std::size_t{3});
  const PathItem* path = std::get_if<PathItem>(&list.items[1]);
  REQUIRE(path != nullptr);
  CHECK(near(path->transform[0], -0.5f));
  CHECK(near(path->transform[1], 0.8660254f));
  CHECK(near(path->transform[2], -0.8660254f));
  CHECK(near(path->transform[3], -0.5f));
  CHECK(near(path->transform[4], ofd::mm_to_dip(157.0f + 49.6865f)));
  CHECK(near(path->transform[5], ofd::mm_to_dip(47.0f + 13.3135f)));
  // The child's own point (1, 0) lands where the group's turn puts it.
  const float x = path->transform[0] * ofd::mm_to_dip(1.0f) + path->transform[4];
  const float y = path->transform[1] * ofd::mm_to_dip(1.0f) + path->transform[5];
  CHECK(near(x, ofd::mm_to_dip(157.0f + 49.6865f - 0.5f)));
  CHECK(near(y, ofd::mm_to_dip(47.0f + 13.3135f + 0.8660254f)));
}

TEST(layout_nested_composites_compose_their_frames) {
  // Three groups turned the same 120 degrees compose back to the identity -- the turn's fixed point
  // is (21, 21), the centre of the 42 mm box -- so the figure three levels down lands exactly where
  // an unturned group would have put it. That is what a sample checks by drawing one figure three
  // ways: directly, turned once, and turned once inside a group inside a group.
  Matrix turn;
  turn.a = -0.5f;
  turn.b = 0.8660254f;
  turn.c = -0.8660254f;
  turn.d = -0.5f;
  turn.e = 49.6865f;
  turn.f = 13.3135f;

  PathObject child = path_object("M 0 0 L 1 0");
  const auto inner = composite_object(BBox{0.0f, 0.0f, 42.0f, 42.0f}, {child}, turn);
  const auto middle = composite_object(BBox{0.0f, 0.0f, 42.0f, 42.0f}, {inner}, turn);
  const auto outer = composite_object(BBox{41.0f, 47.0f, 42.0f, 42.0f}, {middle}, turn);
  // The same figure, placed by a group that is not turned at all.
  const auto straight = composite_object(BBox{41.0f, 47.0f, 42.0f, 42.0f}, {child});

  const DisplayList list = layout_objects({outer, straight});
  // Three groups nest their cuts, then the child, then a pop for each; the straight group adds its
  // own cut and pop after them.
  REQUIRE(list.items.size() == std::size_t{10});
  const PathItem* nested = std::get_if<PathItem>(&list.items[3]);
  const PathItem* direct = std::get_if<PathItem>(&list.items[8]);
  REQUIRE(nested != nullptr);
  REQUIRE(direct != nullptr);
  for (int index = 0; index < 6; ++index) {
    CHECK(near(nested->transform[index], direct->transform[index]));
  }
  CHECK(near(direct->transform[0], 1.0f));
  CHECK(near(direct->transform[4], ofd::mm_to_dip(41.0f)));
  CHECK(near(direct->transform[5], ofd::mm_to_dip(47.0f)));
}

TEST(layout_a_translucent_composite_brackets_exactly_its_children) {
  // A group's `Alpha` is one opacity over the flattened children, so the layout writes them inside a
  // single OpacityGroup: a renderer pushes one layer for the span and pops it at its end. The span is
  // exactly the children -- the layer's own clip pair stays outside it, so a group never closes a
  // clip it did not open.
  auto composite = composite_object(BBox{41.0f, 47.0f, 42.0f, 42.0f},
                                    {path_object("M 0 0 L 10 0"), path_object("M 0 10 L 10 10")});
  composite->alpha = 102;

  const DisplayList list = layout_objects({composite});
  // The layer's clip, the group, its two children, and the pop for the clip.
  REQUIRE(list.items.size() == std::size_t{5});
  const ofd::OpacityGroup* group = std::get_if<ofd::OpacityGroup>(&list.items[1]);
  REQUIRE(group != nullptr);
  CHECK(near(group->opacity, 0.4f));
  CHECK_EQ(group->item_count, std::size_t{2});
  CHECK(std::get_if<PathItem>(&list.items[2]) != nullptr);
  CHECK(std::get_if<PathItem>(&list.items[3]) != nullptr);
  CHECK(std::holds_alternative<ClipPopItem>(list.items[4]));
}

TEST(layout_nested_translucent_composites_nest_their_spans) {
  // Two translucent groups are two spans over the same item stream, one inside the other, so a
  // renderer that pops at each span's end pops the inner one first. A group's own Boundary brackets
  // its children with a clip, so the inner span ends before that cut does: the pop stays inside the
  // outer span, which is what keeps the two layers' lifetimes nested rather than interleaved.
  auto inner = composite_object(BBox{0.0f, 0.0f, 42.0f, 42.0f}, {path_object("M 0 0 L 1 0")});
  inner->alpha = 51;
  auto outer = composite_object(BBox{41.0f, 47.0f, 42.0f, 42.0f},
                                {inner, path_object("M 0 21 L 1 21")});
  outer->alpha = 102;

  const DisplayList list = layout_objects({outer});
  // The layer's clip, the outer group, the inner group's own cut, the inner group, its child, the pop
  // for that cut, the outer group's second child, and the pop for the layer's clip.
  REQUIRE(list.items.size() == std::size_t{8});
  CHECK(std::holds_alternative<ClipItem>(list.items[0]));
  const ofd::OpacityGroup* outer_group = std::get_if<ofd::OpacityGroup>(&list.items[1]);
  REQUIRE(outer_group != nullptr);
  CHECK(near(outer_group->opacity, 0.4f));
  CHECK_EQ(outer_group->item_count, std::size_t{5});
  CHECK(std::holds_alternative<ClipItem>(list.items[2]));
  const ofd::OpacityGroup* inner_group = std::get_if<ofd::OpacityGroup>(&list.items[3]);
  REQUIRE(inner_group != nullptr);
  CHECK(near(inner_group->opacity, 0.2f));
  CHECK_EQ(inner_group->item_count, std::size_t{1});
  CHECK(std::get_if<PathItem>(&list.items[4]) != nullptr);
  CHECK(std::holds_alternative<ClipPopItem>(list.items[5]));
  CHECK(std::get_if<PathItem>(&list.items[6]) != nullptr);
  CHECK(std::holds_alternative<ClipPopItem>(list.items[7]));
  // The inner span ends before the outer one does, so the layers pop innermost first.
  CHECK_EQ(std::size_t{3} + 1 + inner_group->item_count, std::size_t{5});
  CHECK_EQ(std::size_t{1} + 1 + outer_group->item_count, std::size_t{7});
}

TEST(layout_a_fully_transparent_composite_paints_nothing) {
  // `Alpha="0"` is nothing to see -- not a group painted at full strength, which is what an Alpha
  // the viewer ignored used to mean -- and an empty group is not written at all.
  auto composite =
      composite_object(BBox{41.0f, 47.0f, 42.0f, 42.0f}, {path_object("M 0 0 L 10 0")});
  composite->alpha = 0;

  const DisplayList list = layout_objects({composite});
  // Nothing but the layer's own clip pair is left.
  REQUIRE(list.items.size() == std::size_t{2});
  CHECK(std::holds_alternative<ClipItem>(list.items[0]));
  CHECK(std::holds_alternative<ClipPopItem>(list.items[1]));
}

TEST(layout_composite_clip_turns_with_its_group) {
  // A group's `Clips` are written in the group's own space, so a turn of the group turns its clip:
  // the rectangle is built as four corners through the frame, which a page-space pair of ranges
  // could not be.
  PathObject child = path_object("M 0 0 L 54 0 L 54 54");
  Matrix turn;  // a quarter turn: (x, y) -> (-y + 100, x)
  turn.a = 0.0f;
  turn.b = 1.0f;
  turn.c = -1.0f;
  turn.d = 0.0f;
  turn.e = 100.0f;
  turn.f = 0.0f;
  const ofd::schema::CT_Clip group_clip = clip_of("M 0 0 L 10 0 L 10 10 C");
  const auto group = composite_object(BBox{20.0f, 30.0f, 50.0f, 50.0f}, {child}, turn);
  group->clips.push_back(group_clip);

  const DisplayList list = layout_objects({group});
  // The group's own box, its own clip, the child, and a pop for each.
  REQUIRE(list.items.size() == std::size_t{5});
  const ClipItem* clip = std::get_if<ClipItem>(&list.items[1]);
  REQUIRE(clip != nullptr);
  REQUIRE(clip->segs.size() == std::size_t{4});
  // The group's origin is at (20, 30) and its turn maps (0, 0) to (100, 0).
  CHECK(near(clip->segs[0].x[0], ofd::mm_to_dip(120.0f)));
  CHECK(near(clip->segs[0].x[1], ofd::mm_to_dip(30.0f)));
  // (10, 0) turns to (100, 10): the clip's second corner is ten millimetres *down* the page, not
  // ten to the right.
  CHECK(near(clip->segs[1].x[0], ofd::mm_to_dip(120.0f)));
  CHECK(near(clip->segs[1].x[1], ofd::mm_to_dip(40.0f)));
}

TEST(layout_image_ctm_that_turns_the_box_mirrors_it_in_place) {
  // A CTM that changes no area cannot be the image's size -- there is nothing to size with -- so
  // it is a turn of the object's own box: `-1 0 0 1 58 0` mirrors a 58 mm wide picture inside the
  // box it was given, which is how a sample writes "镜像" over a 58 mm wide Boundary. Reading it
  // as the size of the unit square instead leaves a 1 mm speck in the corner.
  ImageObject image;
  image.resource_id = "106";
  image.boundary = BBox{216.0f, 100.0f, 58.0f, 26.0f};
  image.has_boundary = true;
  Matrix mirror;
  mirror.a = -1.0f;
  mirror.e = 58.0f;
  image.ctm = mirror;

  const DisplayList list = layout_objects({image});
  REQUIRE(list.items.size() == std::size_t{3});
  const ImageItem* item = std::get_if<ImageItem>(&list.items[1]);
  REQUIRE(item != nullptr);
  CHECK_EQ(item->dest_w, ofd::mm_to_dip(58.0f));
  CHECK_EQ(item->dest_h, ofd::mm_to_dip(26.0f));
  CHECK_EQ(item->transform[0], -1.0f);
  CHECK_EQ(item->transform[1], 0.0f);
  CHECK_EQ(item->transform[2], 0.0f);
  CHECK_EQ(item->transform[3], 1.0f);
  CHECK_EQ(item->transform[4], ofd::mm_to_dip(274.0f));
  CHECK_EQ(item->transform[5], ofd::mm_to_dip(100.0f));
  // The picture spans 216..274 mm, the box the file declared, drawn back to front.
  const float left = item->transform[0] * item->dest_w + item->transform[4];
  CHECK(near(left, ofd::mm_to_dip(216.0f)));
}

TEST(layout_image_ctm_that_turns_the_box_rotates_it_in_place) {
  // A quarter turn is the same case: no area changes, so the box is what turns.
  ImageObject image;
  image.resource_id = "106";
  image.boundary = BBox{40.0f, 20.0f, 60.0f, 20.0f};
  image.has_boundary = true;
  Matrix turn;
  turn.a = 0.0f;
  turn.b = 1.0f;
  turn.c = -1.0f;
  turn.d = 0.0f;
  turn.e = 20.0f;
  turn.f = 60.0f;
  image.ctm = turn;

  const DisplayList list = layout_objects({image});
  REQUIRE(list.items.size() == std::size_t{3});
  const ImageItem* item = std::get_if<ImageItem>(&list.items[1]);
  REQUIRE(item != nullptr);
  CHECK_EQ(item->dest_w, ofd::mm_to_dip(60.0f));
  CHECK_EQ(item->dest_h, ofd::mm_to_dip(20.0f));
  CHECK_EQ(item->transform[0], 0.0f);
  CHECK_EQ(item->transform[1], 1.0f);
  CHECK_EQ(item->transform[2], -1.0f);
  CHECK_EQ(item->transform[3], 0.0f);
  CHECK_EQ(item->transform[4], ofd::mm_to_dip(60.0f));
  CHECK_EQ(item->transform[5], ofd::mm_to_dip(80.0f));
}

TEST(layout_image_translation_only_ctm_fills_boundary) {
  // A CTM whose linear part is the identity keeps the synthetic-fixture rule: the image
  // fills its Boundary and the CTM only moves it.
  ImageObject image;
  image.resource_id = "12";
  image.boundary = BBox{10.0f, 20.0f, 30.0f, 40.0f};
  Matrix translate;
  translate.e = 5.0f;
  translate.f = 6.0f;
  image.ctm = translate;

  const DisplayList list = layout_objects({image});
  REQUIRE(list.items.size() == std::size_t{1});
  const ImageItem* item = std::get_if<ImageItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  CHECK_EQ(item->dest_x, 0.0f);
  CHECK_EQ(item->dest_y, 0.0f);
  CHECK_EQ(item->dest_w, ofd::mm_to_dip(30.0f));
  CHECK_EQ(item->dest_h, ofd::mm_to_dip(40.0f));
  CHECK_EQ(item->transform[0], 1.0f);
  CHECK_EQ(item->transform[3], 1.0f);
  // The CTM's own translation and the Boundary origin add up, so the box lands at (15, 26) mm.
  CHECK_EQ(item->transform[4], ofd::mm_to_dip(15.0f));
  CHECK_EQ(item->transform[5], ofd::mm_to_dip(26.0f));
}

TEST(layout_paints_the_three_slots_in_the_standard_order) {
  // GB/T 33190-2016 图16, bottom to top: background template, background layers, body template,
  // body layers, foreground template, foreground layers. The page's layers are written in the
  // opposite order here, so document order alone cannot pass this test.
  const auto layer_at = [](float x, std::optional<ofd::schema::LayerType> type) {
    Layer layer;
    if (type) {
      layer.type = *type;
    }
    PathObject path = path_object("M 0 0 L 1 0");
    path.boundary.x = x;
    layer.objects.emplace_back(path);
    return layer;
  };

  const ofd::schema::Page page = test::page_of({layer_at(1.0f, ofd::schema::LayerType::Foreground),
                                                layer_at(2.0f, ofd::schema::LayerType::Body),
                                                layer_at(3.0f, ofd::schema::LayerType::Background)});
  const ofd::schema::Page body_template =
      test::page_of({layer_at(4.0f, std::nullopt)}, std::nullopt);
  const ofd::schema::Page foreground_template =
      test::page_of({layer_at(5.0f, std::nullopt)}, std::nullopt);

  LayoutInput in;
  in.content = &page;
  in.templates.push_back(ofd::TemplatePage{&body_template, ofd::PaintOrder::Body});
  in.templates.push_back(ofd::TemplatePage{&foreground_template, ofd::PaintOrder::Foreground});

  const DisplayList list = test::without_page_clip(ofd::layout_page(in));
  REQUIRE(list.items.size() == std::size_t{5});
  const float expected[] = {3.0f, 4.0f, 2.0f, 5.0f, 1.0f};
  for (std::size_t index = 0; index < list.items.size(); ++index) {
    const PathItem* item = std::get_if<PathItem>(&list.items[index]);
    REQUIRE(item != nullptr);
    CHECK_EQ(item->transform[4], ofd::mm_to_dip(expected[index]));
  }
}

TEST(layout_alpha_and_pen_style_reach_the_display_list) {
  PathObject path = path_object("M 0 0 L 10 0");
  path.stroke = true;
  path.stroke_color = rgb(1.0f, 0.0f, 0.0f);
  path.alpha = 128;
  path.cap = ofd::CapStyle::Square;
  path.join = ofd::JoinStyle::Bevel;
  path.miter_limit = 2.5f;
  path.dash_pattern = std::vector<float>{2.0f, 2.0f};
  path.dash_offset = 0.5f;

  const DisplayList list = layout_objects({path});
  REQUIRE(list.items.size() == std::size_t{1});
  const PathItem* item = std::get_if<PathItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  // 表34's Alpha multiplies the colour's own opacity.
  REQUIRE(item->stroke.has_value());
  CHECK_EQ(*item->stroke, 0x80FF0000u);
  CHECK(item->cap == ofd::CapStyle::Square);
  CHECK(item->join == ofd::JoinStyle::Bevel);
  CHECK_EQ(item->miter_limit, 2.5f);
  CHECK_EQ(item->dash_offset_dip, ofd::mm_to_dip(0.5f));
}

TEST(layout_image_alpha_becomes_the_picture_opacity) {
  ImageObject image;
  image.resource_id = "12";
  image.boundary = BBox{0.0f, 0.0f, 10.0f, 10.0f};
  image.alpha = 64;

  const DisplayList list = layout_objects({image});
  REQUIRE(list.items.size() == std::size_t{1});
  const ImageItem* item = std::get_if<ImageItem>(&list.items[0]);
  REQUIRE(item != nullptr);
  CHECK(near(item->opacity, 64.0f / 255.0f));
}

TEST(layout_carries_the_glyphs_a_cgtransform_names) {
  // The document hands the glyphs over (11.4): the run must carry them, one per character, so the
  // renderer can draw the file's own outlines instead of mapping characters through a table the
  // subset may not have.
  TextObject text = text_object("abcde", 0.0f, 0.0f);
  text.transforms.push_back(test::glyphs_of(0, 3, {9757, 1516, 3}));
  text.transforms.push_back(test::glyphs_of(3, 2, {42, 7}));

  const DisplayList list = layout_objects({text});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  REQUIRE(run->glyph_ids.size() == std::size_t{5});
  CHECK_EQ(run->glyph_ids[0], std::uint16_t{9757});
  CHECK_EQ(run->glyph_ids[2], std::uint16_t{3});
  CHECK_EQ(run->glyph_ids[3], std::uint16_t{42});
  CHECK_EQ(run->glyph_ids[4], std::uint16_t{7});
}

TEST(layout_uses_glyphs_only_where_they_cover_a_whole_code) {
  // A code covered only in part cannot mix named glyphs with mapped characters in one run -- one
  // advance list, one face -- so it is drawn through the character map instead.
  TextObject text = text_object("ab", 0.0f, 0.0f);
  text.transforms.push_back(test::glyphs_of(1, 1, {12}));

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{1});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  CHECK(run->glyph_ids.empty());
}

TEST(layout_gives_each_textcode_the_glyphs_its_own_transforms_name) {
  // 表 48 and the schema: a code's `CGTransform` entries sit immediately before it and count from
  // that code's first character. Read as offsets into the whole object, the second code's entries
  // fell past its own text and its glyph indices were dropped.
  TextObject text = text_object("ab", 0.0f, 0.0f);
  text.codes.push_back(ofd::schema::CT_TextCode{"cd", 20.0f, 0.0f});
  text.transforms.push_back(test::glyphs_of(0, 2, {11, 12}, 0));
  text.transforms.push_back(test::glyphs_of(0, 2, {21, 22}, 1));

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{2});
  const GlyphRunItem* first = std::get_if<GlyphRunItem>(&list.items[0]);
  const GlyphRunItem* second = std::get_if<GlyphRunItem>(&list.items[1]);
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(first->glyph_ids.size() == std::size_t{2});
  CHECK_EQ(first->glyph_ids[0], std::uint16_t{11});
  CHECK_EQ(first->glyph_ids[1], std::uint16_t{12});
  // One glyph per character: where each one starts needs no saying.
  CHECK(first->glyph_at.empty());
  REQUIRE(second->glyph_ids.size() == std::size_t{2});
  CHECK_EQ(second->glyph_ids[0], std::uint16_t{21});
  CHECK_EQ(second->glyph_ids[1], std::uint16_t{22});
}

TEST(layout_draws_a_ligature_as_the_one_glyph_it_is) {
  // 11.4.3: two characters, one glyph. The run has to carry the glyph the layouter chose, say which
  // character it starts at, and keep the advance of both characters on it -- otherwise the ligature
  // is a zero-width mark and the rest of the line slides over it.
  TextObject text = text_object("fl", 0.0f, 0.0f);
  text.transforms.push_back(test::glyphs_of(0, 2, {192}));

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{1});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  REQUIRE(run->glyph_ids.size() == std::size_t{1});
  CHECK_EQ(run->glyph_ids[0], std::uint16_t{192});
  REQUIRE(run->glyph_at.size() == std::size_t{1});
  CHECK_EQ(run->glyph_at[0], std::size_t{0});
}

TEST(layout_draws_one_character_as_the_glyphs_it_is_made_of) {
  // 11.4.4: one character, two glyphs -- a Thai vowel drawn as a base and its mark. Both glyphs
  // belong to the same character, so both start at it.
  TextObject text = text_object("\xE0\xB8\xB3", 0.0f, 0.0f);
  text.transforms.push_back(test::glyphs_of(0, 1, {124, 181}));

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{1});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  REQUIRE(run->glyph_ids.size() == std::size_t{2});
  CHECK_EQ(run->glyph_ids[0], std::uint16_t{124});
  CHECK_EQ(run->glyph_ids[1], std::uint16_t{181});
  REQUIRE(run->glyph_at.size() == std::size_t{2});
  CHECK_EQ(run->glyph_at[0], std::size_t{0});
  CHECK_EQ(run->glyph_at[1], std::size_t{0});
}

TEST(layout_clips_a_unit_to_its_boundary) {
  // A Boundary is the area a unit is shown in, and what it draws beyond that area is not part of
  // it: each unit that wrote a box is bracketed by one clip pair over the box, in the container's
  // frame. The cut is the point -- a stroke along the box's own edge loses its outer half, and a
  // figure whose parts straddle the box loses them there.
  TextObject text = text_object("A", 0.0f, 2.0f);
  text.boundary = BBox{10.0f, 10.0f, 20.0f, 5.0f};
  text.has_boundary = true;
  PathObject path = path_object("M 0 0 L 10 0");
  path.boundary = BBox{40.0f, 10.0f, 12.0f, 4.0f};
  path.has_boundary = true;

  const DisplayList list = layout_objects({text, path});
  REQUIRE(list.items.size() == std::size_t{6});

  const ClipItem* text_clip = std::get_if<ClipItem>(&list.items[0]);
  REQUIRE(text_clip != nullptr);
  const auto text_corners = test::clip_corners(*text_clip);
  REQUIRE(text_corners.size() == std::size_t{4});
  CHECK(near(text_corners[0].first, ofd::mm_to_dip(10.0f)));
  CHECK(near(text_corners[0].second, ofd::mm_to_dip(10.0f)));
  CHECK(near(text_corners[1].first, ofd::mm_to_dip(30.0f)));
  CHECK(near(text_corners[1].second, ofd::mm_to_dip(10.0f)));
  CHECK(near(text_corners[2].first, ofd::mm_to_dip(30.0f)));
  CHECK(near(text_corners[2].second, ofd::mm_to_dip(15.0f)));
  CHECK(near(text_corners[3].first, ofd::mm_to_dip(10.0f)));
  CHECK(near(text_corners[3].second, ofd::mm_to_dip(15.0f)));
  CHECK(std::get_if<GlyphRunItem>(&list.items[1]) != nullptr);
  CHECK(std::holds_alternative<ClipPopItem>(list.items[2]));

  const ClipItem* path_clip = std::get_if<ClipItem>(&list.items[3]);
  REQUIRE(path_clip != nullptr);
  const auto path_corners = test::clip_corners(*path_clip);
  REQUIRE(path_corners.size() == std::size_t{4});
  CHECK(near(path_corners[0].first, ofd::mm_to_dip(40.0f)));
  CHECK(near(path_corners[0].second, ofd::mm_to_dip(10.0f)));
  CHECK(near(path_corners[2].first, ofd::mm_to_dip(52.0f)));
  CHECK(near(path_corners[2].second, ofd::mm_to_dip(14.0f)));
  CHECK(std::get_if<PathItem>(&list.items[4]) != nullptr);
  CHECK(std::holds_alternative<ClipPopItem>(list.items[5]));
}

TEST(layout_a_boundary_that_covers_the_page_cuts_nothing) {
  // A converted page writes its own page box as the Boundary of every glyph on it. Such a cut can
  // only be the page's own bracket applied a second time, so it is not pushed: a backend that clips
  // with a layer pays a mask the size of the page for each one, and a page of four thousand glyphs
  // is four thousand of them. A box smaller than the page is a cut and stays one.
  PathObject covered = path_object("M 10 10 L 20 40");
  covered.boundary = BBox{0.0f, 0.0f, 210.0f, 297.0f};
  covered.has_boundary = true;

  const DisplayList whole = layout_objects({covered});
  REQUIRE(whole.items.size() == std::size_t{1});
  CHECK(std::get_if<ClipItem>(&whole.items[0]) == nullptr);
  CHECK(std::get_if<PathItem>(&whole.items[0]) != nullptr);

  PathObject inner = path_object("M 10 10 L 20 40");
  inner.boundary = BBox{0.0f, 0.0f, 100.0f, 100.0f};
  inner.has_boundary = true;

  const DisplayList cut = layout_objects({inner});
  REQUIRE(cut.items.size() == std::size_t{3});
  CHECK(std::holds_alternative<ClipItem>(cut.items[0]));
  CHECK(std::holds_alternative<PathItem>(cut.items[1]));
  CHECK(std::holds_alternative<ClipPopItem>(cut.items[2]));
}

TEST(layout_keeps_a_turned_boundary_that_holds_the_page) {
  // A box a group turns is a quad, not a rectangle: here the rectangle that holds the turned box
  // covers the page while the box itself leaves the page's corners out. Only a region that is
  // axis-aligned on the page can be dismissed by its corners, so this one stays a cut.
  PathObject child = path_object("M 0 0 L 10 0 L 10 10");
  child.boundary = BBox{0.0f, 0.0f, 210.0f, 297.0f};
  child.has_boundary = true;
  Matrix turn;  // 45 degrees about the group's origin, then to the right
  const float k = 0.70710678f;
  turn.a = k;
  turn.b = k;
  turn.c = -k;
  turn.d = k;
  turn.e = 125.0f;
  const auto group = composite_object(BBox{0.0f, 0.0f, 210.0f, 297.0f}, {child}, turn);

  const DisplayList list = layout_objects({group});
  CHECK(std::holds_alternative<ClipItem>(list.items.front()));
  CHECK(std::holds_alternative<ClipPopItem>(list.items.back()));
}

TEST(layout_keeps_a_page_covering_boundary_when_the_page_box_is_unknown) {
  // With no `Area` there is no page bracket, so a Boundary that would have covered one is the only
  // cut the page has: it stays, or the page would come out unclipped.
  PathObject path = path_object("M 10 10 L 20 40");
  path.boundary = BBox{0.0f, 0.0f, 210.0f, 297.0f};
  path.has_boundary = true;
  const ofd::schema::Page page = test::page_of(std::vector<PageObject>{path}, std::nullopt);
  LayoutInput in;
  in.content = &page;
  const DisplayList list = ofd::layout_page(in);

  REQUIRE(list.items.size() == std::size_t{3});
  CHECK(std::holds_alternative<ClipItem>(list.items[0]));
  CHECK(std::holds_alternative<PathItem>(list.items[1]));
  CHECK(std::holds_alternative<ClipPopItem>(list.items[2]));
}

TEST(layout_clips_a_unit_inside_a_composite_where_the_composite_put_it) {
  // A child's box is written in its group's space, so the group's own frame is what places the cut:
  // a box at (1, 2) inside a group at (20, 30) cuts at (21, 32), not at (1, 2) on the page.
  PathObject child = path_object("M 0 0 L 10 0");
  child.boundary = BBox{1.0f, 2.0f, 4.0f, 3.0f};
  child.has_boundary = true;

  const DisplayList list =
      layout_objects({composite_object(BBox{20.0f, 30.0f, 50.0f, 20.0f}, {child})});
  // The group's own cut, then the child's inside it, then the child, then one pop each.
  REQUIRE(list.items.size() == std::size_t{5});
  const ClipItem* group_clip = std::get_if<ClipItem>(&list.items[0]);
  REQUIRE(group_clip != nullptr);
  const auto group_corners = test::clip_corners(*group_clip);
  REQUIRE(group_corners.size() == std::size_t{4});
  CHECK(near(group_corners[0].first, ofd::mm_to_dip(20.0f)));
  CHECK(near(group_corners[0].second, ofd::mm_to_dip(30.0f)));

  const ClipItem* child_clip = std::get_if<ClipItem>(&list.items[1]);
  REQUIRE(child_clip != nullptr);
  const auto child_corners = test::clip_corners(*child_clip);
  REQUIRE(child_corners.size() == std::size_t{4});
  CHECK(near(child_corners[0].first, ofd::mm_to_dip(21.0f)));
  CHECK(near(child_corners[0].second, ofd::mm_to_dip(32.0f)));
  CHECK(near(child_corners[2].first, ofd::mm_to_dip(25.0f)));
  CHECK(near(child_corners[2].second, ofd::mm_to_dip(35.0f)));
  CHECK(std::get_if<PathItem>(&list.items[2]) != nullptr);
  CHECK(std::holds_alternative<ClipPopItem>(list.items[3]));
  CHECK(std::holds_alternative<ClipPopItem>(list.items[4]));
}

TEST(layout_clips_the_page_to_its_own_box) {
  // 表 12: a page is the area its `Area` declares, and what a document draws outside it is not part
  // of the page. The bracket is the first item of the list and the pop the last, so every template
  // and layer of the page is inside it -- whichever consumer draws the list.
  PathObject path = path_object("M 0 0 L 300 0");
  const ofd::schema::Page page = test::page_of(std::vector<PageObject>{path});
  LayoutInput in;
  in.content = &page;
  const DisplayList list = ofd::layout_page(in);

  REQUIRE(list.items.size() == std::size_t{3});
  const ClipItem* clip = std::get_if<ClipItem>(&list.items.front());
  REQUIRE(clip != nullptr);
  const auto corners = test::clip_corners(*clip);
  REQUIRE(corners.size() == std::size_t{4});
  CHECK(near(corners[0].first, 0.0f));
  CHECK(near(corners[0].second, 0.0f));
  CHECK(near(corners[1].first, ofd::mm_to_dip(test::kPageBox.w)));
  CHECK(near(corners[1].second, 0.0f));
  CHECK(near(corners[2].first, ofd::mm_to_dip(test::kPageBox.w)));
  CHECK(near(corners[2].second, ofd::mm_to_dip(test::kPageBox.h)));
  CHECK(std::get_if<PathItem>(&list.items[1]) != nullptr);
  CHECK(std::holds_alternative<ClipPopItem>(list.items.back()));
}

TEST(layout_does_not_clip_a_page_whose_box_is_unknown) {
  // No `Area` and no declared size: there is no box to cut at, and a malformed page must not become
  // a blank one.
  PathObject path = path_object("M 0 0 L 10 0");
  const ofd::schema::Page page = test::page_of(std::vector<PageObject>{path}, std::nullopt);
  LayoutInput in;
  in.content = &page;
  const DisplayList list = ofd::layout_page(in);

  REQUIRE(list.items.size() == std::size_t{1});
  CHECK(std::get_if<ClipItem>(&list.items[0]) == nullptr);
  CHECK(std::get_if<PathItem>(&list.items[0]) != nullptr);
}

TEST(layout_unit_with_no_area_shows_nothing) {
  // A Boundary is the area the unit is displayed in, so a box with no width or no height is an
  // area with nothing in it -- and clipping to it leaves nothing. Sample files carry such an
  // object as a trap for readers that place text by its TextCode alone: its numbers are perfectly
  // good, and the box is what says there is nowhere to put them.
  TextObject point = text_object("Boundary 为 0", 0.0f, 2.58f);
  point.boundary = BBox{15.0f, 191.0f, 0.0f, 0.0f};
  point.has_boundary = true;
  TextObject flat = text_object("no height", 15.0f, 200.0f);
  flat.boundary = BBox{15.0f, 200.0f, 30.0f, 0.0f};
  flat.has_boundary = true;
  PathObject path = path_object("M 0 0 L 10 10");
  path.boundary = BBox{15.0f, 210.0f, 0.0f, 8.0f};
  path.has_boundary = true;
  ImageObject image;
  image.resource_id = "12";
  image.boundary = BBox{15.0f, 220.0f, 6.0f, 0.0f};
  image.has_boundary = true;

  CHECK(layout_objects({point, flat, path, image}).items.empty());
}

TEST(layout_text_without_a_boundary_is_still_shown) {
  // The attribute is optional, and leaving it out means an origin at the object's own corner --
  // not an empty area, which is why the two cases are told apart rather than both read as zero.
  TextObject text = text_object("A", 1.0f, 2.0f);
  CHECK(!text.has_boundary);

  const DisplayList list = layout_objects({text});
  REQUIRE(list.items.size() == std::size_t{1});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->origin_x, ofd::mm_to_dip(1.0f));
}

TEST(layout_splits_a_range_over_the_glyphs_it_names) {
  // 11.4.5: four characters drawn as two glyphs. The groups are monotone, so the first glyph draws
  // the first half of the range and the second the second half, and every character keeps its
  // advance instead of the run coming out half as wide as it was laid out.
  TextObject text = text_object("abcd", 0.0f, 0.0f);
  text.transforms.push_back(test::glyphs_of(0, 4, {9, 8}));

  const DisplayList list = layout_objects({text});
  const GlyphRunItem* run = std::get_if<GlyphRunItem>(&list.items[0]);
  REQUIRE(run != nullptr);
  REQUIRE(run->glyph_ids.size() == std::size_t{2});
  CHECK_EQ(run->glyph_ids[0], std::uint16_t{9});
  CHECK_EQ(run->glyph_ids[1], std::uint16_t{8});
  REQUIRE(run->glyph_at.size() == std::size_t{2});
  CHECK_EQ(run->glyph_at[0], std::size_t{0});
  CHECK_EQ(run->glyph_at[1], std::size_t{2});
  CHECK_EQ(run->utf8, std::string("abcd"));
}
