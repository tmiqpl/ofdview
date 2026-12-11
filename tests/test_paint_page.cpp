// Tests for the translator: what one of a page's items becomes as Canvas calls, and what the page
// as a whole must never leak into the next one. A recording canvas stands in for a rasteriser, so
// the assertions are the numbers a sink would be handed rather than pixels no backend can fake.

#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "fake_device.hpp"
#include "ofd/display_list.hpp"
#include "ofd/paint_page.hpp"
#include "test_framework.hpp"

namespace {

using ofd::ClipItem;
using ofd::ClipPopItem;
using ofd::DisplayList;
using ofd::GlyphRunItem;
using ofd::GradientItem;
using ofd::GradientStopItem;
using ofd::ImageItem;
using ofd::ImageRequest;
using ofd::OpacityGroup;
using ofd::PagePlacement;
using ofd::PathItem;
using ofd::PathSeg;
using ofd::test::FakeTypeface;
using ofd::test::RecordingCanvas;
using ofd::test::RecordingDevice;

using Item = std::variant<GlyphRunItem, PathItem, ImageItem, ClipItem, ClipPopItem, OpacityGroup>;
using Kind = RecordingCanvas::Kind;

// The suite's own tolerance helper, as tests/test_gradient_raster.cpp has it.
bool near(float actual, float expected, float tolerance) {
  return std::fabs(static_cast<double>(actual) - static_cast<double>(expected)) <= tolerance;
}

// One page in paint order, with nothing else set: every case here paints one page.
DisplayList page_of(std::initializer_list<Item> items) {
  DisplayList list;
  for (const Item& item : items) {
    list.items.push_back(item);
  }
  return list;
}

PagePlacement placement_of(float x_dip, float y_dip, float scale) {
  PagePlacement placement;
  placement.x_dip = x_dip;
  placement.y_dip = y_dip;
  placement.scale = scale;
  return placement;
}

// A one-segment path with a solid fill: the item most cases here only need as "something drawn".
PathItem filled_path() {
  PathItem item;
  item.segs.push_back({PathSeg::Kind::LineTo, {1.0f, 2.0f}});
  item.fill = 0xFF000000u;
  return item;
}

// An image item with a boundary that has an area: a box with no area paints nothing, so every case
// that is not about the box itself sets one.
ImageItem placed_image() {
  ImageItem item;
  item.dest_w = 30.0f;
  item.dest_h = 40.0f;
  return item;
}

// The one event of `kind` the canvas recorded. A case that expects exactly one uses this to reach
// it; a case that expects none would pass a count assertion instead.
const RecordingCanvas::Event& only_event_of(const RecordingDevice& device, Kind kind) {
  const RecordingCanvas::Event* found = nullptr;
  std::size_t matches = 0;
  for (const RecordingCanvas::Event& event : device.canvas_.events) {
    if (event.kind != kind) {
      continue;
    }
    found = &event;
    ++matches;
  }
  REQUIRE(matches == 1);
  return *found;
}

const RecordingCanvas::Event& draw(const RecordingDevice& device) {
  return only_event_of(device, Kind::DrawPath);
}

// Every event of `kind` the canvas recorded, in the order it recorded them: a case whose item is
// handed over in more than one call reads them all.
std::vector<const RecordingCanvas::Event*> events_of(const RecordingDevice& device, Kind kind) {
  std::vector<const RecordingCanvas::Event*> found;
  for (const RecordingCanvas::Event& event : device.canvas_.events) {
    if (event.kind == kind) {
      found.push_back(&event);
    }
  }
  return found;
}

std::size_t count_of(const RecordingDevice& device, Kind kind) {
  std::size_t count = 0;
  for (const RecordingCanvas::Event& event : device.canvas_.events) {
    if (event.kind == kind) {
      ++count;
    }
  }
  return count;
}

// A resource's encoded bytes: one non-zero byte is enough, because the translator only asks whether
// there are any.
std::vector<std::byte> bytes_of() { return std::vector<std::byte>(1, std::byte{0}); }

// A run of `utf8` in the face every text case here hands its device, at one em of ten DIP, starting
// at (origin_x, origin_y). A case that cares about advances writes them; the ones that do not get a
// run the face measures.
GlyphRunItem text_run_of(std::string utf8, float origin_x, float origin_y) {
  GlyphRunItem run;
  run.font_family = "Latin";
  run.utf8 = std::move(utf8);
  run.size_dip = 10.0f;
  run.origin_x = origin_x;
  run.origin_y = origin_y;
  return run;
}

// The canvas's events without the page's own SetMatrix, which every case shares and none of these
// cases is about.
std::vector<Kind> drawn_kinds(const RecordingDevice& device) {
  std::vector<Kind> kinds;
  for (const RecordingCanvas::Event& event : device.canvas_.events) {
    if (event.kind != Kind::SetMatrix) {
      kinds.push_back(event.kind);
    }
  }
  return kinds;
}

// The Shader a path filled with `ramp` arrives with: the fill of the one DrawPath event a page of
// that one item records. The ramp sweeps the page rather than the object, so the case needs both the
// item's gradient index and the list's ramp.
ofd::render::Shader shader_of(const GradientItem& ramp) {
  PathItem item = filled_path();
  item.fill_gradient = 0;
  DisplayList list = page_of({item});
  list.gradients.push_back(ramp);
  RecordingDevice device;
  ofd::paint_page(list, device, placement_of(0, 0, 1));
  return draw(device).fill.shader;
}

// A radial ramp of three stops written the way a document writes one, with the axis, the radii and
// the Extend value the case is about.
GradientItem ramp_of(int extend) {
  GradientItem ramp;
  ramp.kind = GradientItem::Kind::Radial;
  ramp.stops.push_back(GradientStopItem{0.0f, 0xFF0000FFu});   // blue
  ramp.stops.push_back(GradientStopItem{0.5f, 0xFF00FF00u});   // green
  ramp.stops.push_back(GradientStopItem{1.0f, 0xFFFF0000u});   // red
  ramp.x0 = 12.0f;
  ramp.y0 = 12.0f;
  ramp.r0 = 1.0f;
  ramp.x1 = 60.0f;
  ramp.y1 = 60.0f;
  ramp.r1 = 46.0f;
  ramp.extend = extend;
  return ramp;
}

}  // namespace

TEST(paint_page_sets_one_matrix_for_the_page_placement) {
  RecordingDevice device;  // pixels_per_dip_ == 2
  ofd::PagePlacement placement;
  placement.x_dip = 5;
  placement.y_dip = 7;
  placement.scale = 3;
  ofd::paint_page(page_of({}), device, placement);
  REQUIRE(!device.canvas_.events.empty());
  const auto& first = device.canvas_.events.front();
  CHECK(first.kind == RecordingCanvas::Kind::SetMatrix);
  CHECK(near(first.matrix.a, 6.0f, 1e-5f));  // placement.scale * pixels_per_dip
  CHECK(near(first.matrix.d, 6.0f, 1e-5f));
  CHECK(near(first.matrix.e, 30.0f, 1e-5f));  // the offset is zoomed with the page: 5 * 6
  CHECK(near(first.matrix.f, 42.0f, 1e-5f));  // and 7 * 6
}

TEST(paint_page_counts_the_items_it_skipped) {
  // One drawable path and one picture whose resource this page does not carry: the path still paints
  // and the count names the one item the page went without.
  ofd::ImageItem picture = placed_image();
  picture.image_index = 0;
  RecordingDevice device;
  const std::size_t skipped =
      ofd::paint_page(page_of({filled_path(), picture}), device, placement_of(0, 0, 1));
  CHECK(skipped == 1);
  CHECK(count_of(device, RecordingCanvas::Kind::DrawPath) == 1);
}

TEST(a_path_arrives_with_its_object_matrix_baked_into_the_points) {
  // PathItem: transform = scale(2,2) then translate(10,20); one LineTo(1,2).
  ofd::PathItem item;
  item.transform[0] = 2;
  item.transform[3] = 2;
  item.transform[4] = 10;
  item.transform[5] = 20;
  item.segs.push_back({ofd::PathSeg::Kind::LineTo, {1.0f, 2.0f}});
  item.fill = 0xFF000000u;
  RecordingDevice device;
  ofd::paint_page(page_of({item}), device, placement_of(0, 0, 1));
  const auto& drawn = only_event_of(device, RecordingCanvas::Kind::DrawPath);
  REQUIRE(drawn.path.segments().size() == 1);
  CHECK(near(drawn.path.segments()[0].x[0], 12.0f, 1e-5f));
  CHECK(near(drawn.path.segments()[0].x[1], 24.0f, 1e-5f));
}

TEST(a_path_carries_its_even_odd_fill_rule) {
  // The rule travels with the path, so a sink that fills it needs no second word from the caller.
  ofd::PathItem item = filled_path();
  item.even_odd = true;
  RecordingDevice device;
  ofd::paint_page(page_of({item}), device, placement_of(0, 0, 1));
  CHECK(draw(device).path.fill_rule() == ofd::render::FillRule::EvenOdd);
}

TEST(a_scaled_path_scales_its_stroke_and_dash_by_the_root_of_its_determinant) {
  // transform = scale(2,3) -> sqrt(|det|) == 2.4494897; width 1 -> 2.4494897;
  // dash {4,2} -> {9.797959, 4.898979}; dash_offset 1 -> 2.4494897.
  ofd::PathItem item;
  item.transform[0] = 2;
  item.transform[3] = 3;
  item.segs.push_back({ofd::PathSeg::Kind::MoveTo, {0.0f, 0.0f}});
  item.segs.push_back({ofd::PathSeg::Kind::LineTo, {10.0f, 10.0f}});
  item.stroke = 0xFF000000u;
  item.stroke_width_dip = 1.0f;
  item.dash = {4.0f, 2.0f};
  item.dash_offset_dip = 1.0f;
  RecordingDevice device;
  ofd::paint_page(page_of({item}), device, placement_of(0, 0, 1));
  const auto& drawn = draw(device);
  REQUIRE(drawn.has_stroke);
  REQUIRE(drawn.stroke.dash.size() == 2);
  CHECK(near(drawn.fill_or_stroke().stroke_width, 2.4494897f, 1e-4f));
  CHECK(near(drawn.stroke.dash[0], 9.797959f, 1e-4f));
  CHECK(near(drawn.stroke.dash[1], 4.898979f, 1e-4f));
  CHECK(near(drawn.stroke.dash_offset, 2.4494897f, 1e-4f));
}

TEST(a_path_with_a_non_finite_coordinate_draws_nothing) {
  // One segment carries a NaN; no DrawPath event for it, and the next item still draws.
  ofd::PathItem broken;
  broken.segs.push_back({ofd::PathSeg::Kind::MoveTo, {0.0f, 0.0f}});
  broken.segs.push_back({ofd::PathSeg::Kind::LineTo, {std::nanf(""), 1.0f}});
  broken.fill = 0xFF000000u;
  ofd::PathItem drawn_next = filled_path();
  RecordingDevice device;
  ofd::paint_page(page_of({broken, drawn_next}), device, placement_of(0, 0, 1));
  CHECK(count_of(device, RecordingCanvas::Kind::DrawPath) == 1);
  const auto& drawn = draw(device);
  REQUIRE(drawn.path.segments().size() == 1);
  CHECK(near(drawn.path.segments()[0].x[0], 1.0f, 1e-5f));
  CHECK(near(drawn.path.segments()[0].x[1], 2.0f, 1e-5f));
}

TEST(a_path_with_no_paint_and_no_stroke_draws_nothing) {
  // Neither half set: the item is not handed over as an empty draw, and it counts as skipped.
  ofd::PathItem bare;
  bare.segs.push_back({PathSeg::Kind::MoveTo, {0.0f, 0.0f}});
  bare.segs.push_back({PathSeg::Kind::LineTo, {10.0f, 10.0f}});
  RecordingDevice device;
  const std::size_t skipped = ofd::paint_page(page_of({bare}), device, placement_of(0, 0, 1));
  CHECK(count_of(device, RecordingCanvas::Kind::DrawPath) == 0);
  CHECK(skipped == 1);
}

TEST(a_clip_is_popped_and_an_unbalanced_list_is_closed_at_the_end) {
  // ClipItem, one path, no ClipPopItem: exactly one ClipPath and exactly one Restore.
  // A stray ClipPopItem after that pops nothing: still one Restore, no underflow.
  ofd::ClipItem clip;
  clip.segs.push_back({PathSeg::Kind::MoveTo, {0.0f, 0.0f}});
  clip.segs.push_back({PathSeg::Kind::LineTo, {10.0f, 0.0f}});
  clip.segs.push_back({PathSeg::Kind::LineTo, {10.0f, 10.0f}});
  clip.segs.push_back({PathSeg::Kind::Close, {}});

  {
    RecordingDevice device;
    ofd::paint_page(page_of({clip, filled_path()}), device, placement_of(0, 0, 1));
    CHECK(count_of(device, RecordingCanvas::Kind::ClipPath) == 1);
    CHECK(count_of(device, RecordingCanvas::Kind::Restore) == 1);
  }
  {
    RecordingDevice device;
    ofd::ClipPopItem stray;
    ofd::paint_page(page_of({clip, filled_path(), stray}), device, placement_of(0, 0, 1));
    CHECK(count_of(device, RecordingCanvas::Kind::ClipPath) == 1);
    CHECK(count_of(device, RecordingCanvas::Kind::Restore) == 1);
  }
  {
    // Nothing to pop at all: the stray pop is ignored rather than restoring past the page's own
    // state.
    RecordingDevice device;
    ofd::ClipPopItem stray;
    ofd::paint_page(page_of({stray}), device, placement_of(0, 0, 1));
    CHECK(count_of(device, RecordingCanvas::Kind::Restore) == 0);
  }
}

TEST(a_mirroring_matrix_keeps_the_stroke_width_positive) {
  // transform = mirror on x (a = -1, d = 1): sqrt(|det|) == 1, so width 3 stays 3.
  ofd::PathItem item;
  item.transform[0] = -1;
  item.transform[3] = 1;
  item.segs.push_back({PathSeg::Kind::MoveTo, {0.0f, 0.0f}});
  item.segs.push_back({PathSeg::Kind::LineTo, {10.0f, 10.0f}});
  item.stroke = 0xFF000000u;
  item.stroke_width_dip = 3.0f;
  RecordingDevice device;
  ofd::paint_page(page_of({item}), device, placement_of(0, 0, 1));
  const auto& drawn = draw(device);
  REQUIRE(drawn.has_stroke);
  CHECK(near(drawn.stroke.stroke_width, 3.0f, 1e-5f));
}

TEST(a_stroke_of_no_width_paints_only_the_fill) {
  // A pen the document gave no width is no pen at all: the path is painted with its fill alone,
  // where a zero-width stroke would paint a hairline the document never asked for.
  ofd::PathItem item;
  item.segs.push_back({PathSeg::Kind::MoveTo, {0.0f, 0.0f}});
  item.segs.push_back({PathSeg::Kind::LineTo, {10.0f, 10.0f}});
  item.fill = 0xFF000000u;
  item.stroke = 0xFF0000FFu;
  item.stroke_width_dip = 0.0f;
  {
    RecordingDevice device;
    ofd::paint_page(page_of({item}), device, placement_of(0, 0, 1));
    const auto& drawn = draw(device);
    REQUIRE(drawn.has_fill);
    CHECK(!drawn.has_stroke);
  }
  {
    // The same pen with a width, on a CTM that collapses every length on it to zero: sqrt(|det|)
    // is 0, so the scaled width is 0 and the stroke is dropped the same way.
    ofd::PathItem collapsed = item;
    collapsed.stroke_width_dip = 3.0f;
    collapsed.transform[0] = 0;
    collapsed.transform[1] = 0;
    collapsed.transform[2] = 0;
    collapsed.transform[3] = 0;
    RecordingDevice device;
    ofd::paint_page(page_of({collapsed}), device, placement_of(0, 0, 1));
    const auto& drawn = draw(device);
    REQUIRE(drawn.has_fill);
    CHECK(!drawn.has_stroke);
  }
}

TEST(an_opacity_group_layers_its_own_items_and_no_more) {
  // OpacityGroup{0.5, 2} + 2 paths + 1 path:
  // SaveLayer(0.5), 2 x DrawPath, RestoreLayer, 1 x DrawPath -- in that order.
  ofd::OpacityGroup group{0.5f, 2};
  RecordingDevice device;
  ofd::paint_page(page_of({group, filled_path(), filled_path(), filled_path()}), device,
                  placement_of(0, 0, 1));

  std::vector<RecordingCanvas::Kind> kinds;
  for (const RecordingCanvas::Event& event : device.canvas_.events) {
    if (event.kind != RecordingCanvas::Kind::SetMatrix) {
      kinds.push_back(event.kind);
    }
  }
  REQUIRE(kinds.size() == 5);
  CHECK(kinds[0] == RecordingCanvas::Kind::SaveLayer);
  CHECK(kinds[1] == RecordingCanvas::Kind::DrawPath);
  CHECK(kinds[2] == RecordingCanvas::Kind::DrawPath);
  CHECK(kinds[3] == RecordingCanvas::Kind::RestoreLayer);
  CHECK(kinds[4] == RecordingCanvas::Kind::DrawPath);

  const auto& layer = only_event_of(device, RecordingCanvas::Kind::SaveLayer);
  CHECK(near(layer.alpha, 0.5f, 1e-6f));
}

TEST(an_opacity_group_that_runs_past_the_list_still_closes) {
  // OpacityGroup{0.5, 9} + one path: one SaveLayer and one RestoreLayer at the end, so the next
  // page does not inherit the layer.
  ofd::OpacityGroup group{0.5f, 9};
  RecordingDevice device;
  ofd::paint_page(page_of({group, filled_path()}), device, placement_of(0, 0, 1));
  CHECK(count_of(device, RecordingCanvas::Kind::SaveLayer) == 1);
  CHECK(count_of(device, RecordingCanvas::Kind::RestoreLayer) == 1);

  std::vector<RecordingCanvas::Kind> kinds;
  for (const RecordingCanvas::Event& event : device.canvas_.events) {
    if (event.kind != RecordingCanvas::Kind::SetMatrix) {
      kinds.push_back(event.kind);
    }
  }
  REQUIRE(kinds.size() == 3);
  CHECK(kinds[0] == RecordingCanvas::Kind::SaveLayer);
  CHECK(kinds[1] == RecordingCanvas::Kind::DrawPath);
  CHECK(kinds[2] == RecordingCanvas::Kind::RestoreLayer);
}

TEST(a_group_nested_inside_a_group_closes_innermost_first) {
  // OpacityGroup{0.5, 3} around OpacityGroup{0.25, 2} and two paths: the outer layer opens, the
  // inner one opens inside it, both draws belong to both, and the inner layer is closed before the
  // outer -- the stack a nested composite object is.
  ofd::OpacityGroup outer{0.5f, 3};
  ofd::OpacityGroup inner{0.25f, 2};
  RecordingDevice device;
  ofd::paint_page(page_of({outer, inner, filled_path(), filled_path()}), device,
                  placement_of(0, 0, 1));

  const std::vector<Kind> kinds = drawn_kinds(device);
  REQUIRE(kinds.size() == 6);
  CHECK(kinds[0] == Kind::SaveLayer);
  CHECK(kinds[1] == Kind::SaveLayer);
  CHECK(kinds[2] == Kind::DrawPath);
  CHECK(kinds[3] == Kind::DrawPath);
  CHECK(kinds[4] == Kind::RestoreLayer);
  CHECK(kinds[5] == Kind::RestoreLayer);

  const std::vector<const RecordingCanvas::Event*> layers = events_of(device, Kind::SaveLayer);
  REQUIRE(layers.size() == 2);
  CHECK(near(layers[0]->alpha, 0.5f, 1e-6f));
  CHECK(near(layers[1]->alpha, 0.25f, 1e-6f));
}

TEST(a_group_closes_after_the_clip_it_holds_is_popped) {
  // OpacityGroup{0.5, 3} around ClipItem, DrawPath, ClipPopItem: the clip's restore() comes before
  // the group's restore_layer(), so the layer is not closed while a clip it pushed is still on it.
  ofd::OpacityGroup group{0.5f, 3};
  ofd::ClipItem clip;
  clip.segs.push_back({PathSeg::Kind::MoveTo, {0.0f, 0.0f}});
  clip.segs.push_back({PathSeg::Kind::LineTo, {10.0f, 0.0f}});
  clip.segs.push_back({PathSeg::Kind::LineTo, {10.0f, 10.0f}});
  clip.segs.push_back({PathSeg::Kind::Close, {}});

  RecordingDevice device;
  ofd::paint_page(page_of({group, clip, filled_path(), ofd::ClipPopItem{}}), device,
                  placement_of(0, 0, 1));

  const std::vector<Kind> kinds = drawn_kinds(device);
  REQUIRE(kinds.size() == 6);
  CHECK(kinds[0] == Kind::SaveLayer);
  CHECK(kinds[1] == Kind::Save);  // the save the clip's pop restores
  CHECK(kinds[2] == Kind::ClipPath);
  CHECK(kinds[3] == Kind::DrawPath);
  CHECK(kinds[4] == Kind::Restore);      // the clip, before the layer
  CHECK(kinds[5] == Kind::RestoreLayer);
}

TEST(an_image_is_decoded_then_masked_then_drawn_under_its_matrix) {
  // ImageItem{image_index=0, mask_index=1} under a mirroring CTM: the picture is decoded, its mask
  // is decoded through the same cache, the two are combined, and only then does the canvas see the
  // picture -- inside a save() and the item's own concat()ed matrix, so a document that flipped the
  // picture gets it flipped.
  ImageItem item;
  item.image_index = 0;
  item.mask_index = 1;
  item.dest_x = 10.0f;
  item.dest_y = 20.0f;
  item.dest_w = 30.0f;
  item.dest_h = 40.0f;
  item.opacity = 0.75f;
  item.transform[0] = -1.0f;  // mirror on x, the matrix a rectangle cannot carry
  DisplayList list = page_of({item});
  list.images.push_back(ImageRequest{"img-0", bytes_of(), false});
  list.images.push_back(ImageRequest{"img-1", bytes_of(), false});

  RecordingDevice device;
  ofd::paint_page(list, device, placement_of(0, 0, 1));

  const std::vector<std::string> asked{"decode:img-0", "decode:img-1", "masked:img-0+img-1"};
  CHECK(device.images_.calls == asked);

  const std::vector<Kind> kinds = drawn_kinds(device);
  REQUIRE(kinds.size() == 4);
  CHECK(kinds[0] == Kind::Save);
  CHECK(kinds[1] == Kind::Concat);
  CHECK(kinds[2] == Kind::DrawImage);
  CHECK(kinds[3] == Kind::Restore);

  const auto& concatenated = only_event_of(device, Kind::Concat);
  CHECK(near(concatenated.matrix.a, -1.0f, 1e-6f));
  CHECK(near(concatenated.matrix.d, 1.0f, 1e-6f));

  const auto& drawn = only_event_of(device, Kind::DrawImage);
  REQUIRE(drawn.image != nullptr);
  // The canvas is handed the cut-out picture, not the one decode() gave: a mask that were dropped
  // after the cut would show the picture's whole surface.
  CHECK(device.images_.last_masked != nullptr);
  CHECK(drawn.image == device.images_.last_masked);
  CHECK(near(drawn.dest.x, 10.0f, 1e-6f));
  CHECK(near(drawn.dest.y, 20.0f, 1e-6f));
  CHECK(near(drawn.dest.w, 30.0f, 1e-6f));
  CHECK(near(drawn.dest.h, 40.0f, 1e-6f));
  CHECK(near(drawn.opacity, 0.75f, 1e-6f));
}

TEST(a_seal_asks_for_the_near_white_key_and_nothing_else_does) {
  // Two pictures, one of them a seal impression: only the seal keys its near-white paper out, and
  // the page's own artwork is decoded exactly as it is stored.
  ImageItem seal = placed_image();
  seal.image_index = 0;
  ImageItem art = placed_image();
  art.image_index = 1;
  DisplayList list = page_of({seal, art});
  list.images.push_back(ImageRequest{"seal", bytes_of(), true});
  list.images.push_back(ImageRequest{"art", bytes_of(), false});

  RecordingDevice device;
  ofd::paint_page(list, device, placement_of(0, 0, 1));

  const std::vector<std::string> asked{"decode:seal", "decode:art"};
  CHECK(device.images_.calls == asked);
  REQUIRE(device.images_.options_seen.size() == 2);
  CHECK(device.images_.options_seen[0].key_near_white);
  CHECK(!device.images_.options_seen[1].key_near_white);
}

TEST(an_image_whose_bytes_are_missing_draws_nothing) {
  // A request with no bytes is a resource the package does not ship: nothing is asked of the image
  // cache, no picture is laid down, and the item after it still paints.
  ImageItem missing = placed_image();
  missing.image_index = 0;
  DisplayList list = page_of({missing, filled_path()});
  list.images.push_back(ImageRequest{"gone", {}, false});

  RecordingDevice device;
  const std::size_t skipped = ofd::paint_page(list, device, placement_of(0, 0, 1));

  CHECK(device.images_.calls.empty());
  CHECK(count_of(device, Kind::DrawImage) == 0);
  CHECK(count_of(device, Kind::DrawPath) == 1);
  CHECK(skipped == 1);
}

TEST(an_image_the_sink_cannot_decode_draws_nothing) {
  // The bytes are there but they are not a picture this sink can read: the cache answers null, so
  // no matrix is pushed, nothing is laid down, and the item after it still paints.
  ImageItem unreadable = placed_image();
  unreadable.image_index = 0;
  DisplayList list = page_of({unreadable, filled_path()});
  list.images.push_back(ImageRequest{"broken", bytes_of(), false});

  RecordingDevice device;
  device.images_.unreadable.push_back("broken");
  const std::size_t skipped = ofd::paint_page(list, device, placement_of(0, 0, 1));

  const std::vector<std::string> asked{"decode:broken"};
  CHECK(device.images_.calls == asked);
  CHECK(count_of(device, Kind::DrawImage) == 0);
  CHECK(count_of(device, Kind::Save) == 0);
  CHECK(count_of(device, Kind::Concat) == 0);
  CHECK(count_of(device, Kind::DrawPath) == 1);
  CHECK(skipped == 1);
}

TEST(an_image_whose_mask_is_missing_draws_unmasked) {
  // The mask names a resource with no bytes: masked() is never called and the picture is drawn
  // exactly once, on its own -- a mask that is not there costs the cut-out, never the picture.
  ImageItem item = placed_image();
  item.image_index = 0;
  item.mask_index = 1;
  DisplayList list = page_of({item});
  list.images.push_back(ImageRequest{"img-0", bytes_of(), false});
  list.images.push_back(ImageRequest{"img-1", {}, false});

  RecordingDevice device;
  ofd::paint_page(list, device, placement_of(0, 0, 1));

  const std::vector<std::string> asked{"decode:img-0"};
  CHECK(device.images_.calls == asked);
  CHECK(count_of(device, Kind::DrawImage) == 1);
}

TEST(an_image_whose_mask_cannot_be_decoded_still_draws) {
  // The mask's bytes are there but they are not a picture this sink can read: masked() is never
  // asked, and the picture is drawn exactly once, on its own. A mask the cache cannot read is no
  // mask, never a reason to lose the picture.
  ImageItem item = placed_image();
  item.image_index = 0;
  item.mask_index = 1;
  DisplayList list = page_of({item});
  list.images.push_back(ImageRequest{"img-0", bytes_of(), false});
  list.images.push_back(ImageRequest{"img-1", bytes_of(), false});

  RecordingDevice device;
  device.images_.unreadable.push_back("img-1");
  const std::size_t skipped = ofd::paint_page(list, device, placement_of(0, 0, 1));

  const std::vector<std::string> asked{"decode:img-0", "decode:img-1"};
  CHECK(device.images_.calls == asked);
  CHECK(count_of(device, Kind::DrawImage) == 1);
  CHECK(skipped == 0);
}

TEST(an_image_whose_mask_cannot_be_applied_still_draws) {
  // Both pictures decode, but the cut cannot be made: masked() answers null, which the seam calls
  // "draw base unmasked". The picture is kept and laid down whole.
  ImageItem item = placed_image();
  item.image_index = 0;
  item.mask_index = 1;
  DisplayList list = page_of({item});
  list.images.push_back(ImageRequest{"img-0", bytes_of(), false});
  list.images.push_back(ImageRequest{"img-1", bytes_of(), false});

  RecordingDevice device;
  device.images_.masked_answers_null = true;
  const std::size_t skipped = ofd::paint_page(list, device, placement_of(0, 0, 1));

  const std::vector<std::string> asked{"decode:img-0", "decode:img-1", "masked:img-0+img-1"};
  CHECK(device.images_.calls == asked);
  CHECK(count_of(device, Kind::DrawImage) == 1);
  CHECK(device.images_.last_masked == nullptr);
  CHECK(skipped == 0);
}

TEST(an_image_with_a_non_finite_box_draws_nothing) {
  // A damaged document writes a NaN into the boundary: nothing is asked of the picture store, no
  // matrix is pushed, no picture is laid down, and the item after it still paints.
  ImageItem broken = placed_image();
  broken.image_index = 0;
  broken.dest_w = std::nanf("");
  DisplayList list = page_of({broken, filled_path()});
  list.images.push_back(ImageRequest{"img-0", bytes_of(), false});

  RecordingDevice device;
  const std::size_t skipped = ofd::paint_page(list, device, placement_of(0, 0, 1));

  CHECK(device.images_.calls.empty());
  CHECK(count_of(device, Kind::DrawImage) == 0);
  CHECK(count_of(device, Kind::Save) == 0);
  CHECK(count_of(device, Kind::Concat) == 0);
  CHECK(count_of(device, Kind::DrawPath) == 1);
  CHECK(skipped == 1);
}

TEST(an_image_with_a_negative_destination_is_folded_positive) {
  // A Boundary is a corner and two lengths, and a damaged document can write a negative one:
  // dest_x=40, dest_w=-30 covers the same ground as a rectangle at 10 that is 30 wide, so the sink
  // is handed the positive rectangle rather than a rule to invent.
  ImageItem item = placed_image();
  item.image_index = 0;
  item.dest_x = 40.0f;
  item.dest_y = 5.0f;
  item.dest_w = -30.0f;
  item.dest_h = 10.0f;
  DisplayList list = page_of({item});
  list.images.push_back(ImageRequest{"img-0", bytes_of(), false});

  RecordingDevice device;
  ofd::paint_page(list, device, placement_of(0, 0, 1));

  const auto& drawn = only_event_of(device, Kind::DrawImage);
  CHECK(near(drawn.dest.x, 10.0f, 1e-6f));
  CHECK(near(drawn.dest.y, 5.0f, 1e-6f));
  CHECK(near(drawn.dest.w, 30.0f, 1e-6f));
  CHECK(near(drawn.dest.h, 10.0f, 1e-6f));
}

TEST(an_image_with_a_zero_area_box_draws_nothing) {
  // A Boundary one of whose two lengths is zero covers no ground: the cache is never asked for a
  // picture that cannot show, no matrix is pushed, nothing is laid down, and the walk goes on to
  // the item after it.
  ImageItem empty = placed_image();
  empty.image_index = 0;
  empty.dest_h = 0.0f;
  DisplayList list = page_of({empty, filled_path()});
  list.images.push_back(ImageRequest{"img-0", bytes_of(), false});

  RecordingDevice device;
  const std::size_t skipped = ofd::paint_page(list, device, placement_of(0, 0, 1));

  CHECK(device.images_.calls.empty());
  CHECK(count_of(device, Kind::DrawImage) == 0);
  CHECK(count_of(device, Kind::Save) == 0);
  CHECK(count_of(device, Kind::Concat) == 0);
  CHECK(count_of(device, Kind::DrawPath) == 1);
  CHECK(skipped == 1);
}

TEST(an_image_with_a_non_finite_transform_draws_nothing) {
  // A damaged document writes a NaN into the picture's matrix, which would turn every point it
  // touches into one: the item is dropped like a path's, so the cache is never asked, no matrix is
  // pushed, nothing is laid down, and the item after it still paints.
  ImageItem broken = placed_image();
  broken.image_index = 0;
  broken.transform[0] = std::nanf("");
  DisplayList list = page_of({broken, filled_path()});
  list.images.push_back(ImageRequest{"img-0", bytes_of(), false});

  RecordingDevice device;
  const std::size_t skipped = ofd::paint_page(list, device, placement_of(0, 0, 1));

  CHECK(device.images_.calls.empty());
  CHECK(count_of(device, Kind::DrawImage) == 0);
  CHECK(count_of(device, Kind::Save) == 0);
  CHECK(count_of(device, Kind::Concat) == 0);
  CHECK(count_of(device, Kind::DrawPath) == 1);
  CHECK(skipped == 1);
}

TEST(an_image_with_a_non_finite_opacity_draws_nothing) {
  // Alpha travels to the sink as directly as the box does, so a NaN in it is a skip too rather than
  // a picture laid down at an alpha no rasteriser can read.
  ImageItem broken = placed_image();
  broken.image_index = 0;
  broken.opacity = std::nanf("");
  DisplayList list = page_of({broken, filled_path()});
  list.images.push_back(ImageRequest{"img-0", bytes_of(), false});

  RecordingDevice device;
  const std::size_t skipped = ofd::paint_page(list, device, placement_of(0, 0, 1));

  CHECK(device.images_.calls.empty());
  CHECK(count_of(device, Kind::DrawImage) == 0);
  CHECK(count_of(device, Kind::Save) == 0);
  CHECK(count_of(device, Kind::Concat) == 0);
  CHECK(count_of(device, Kind::DrawPath) == 1);
  CHECK(skipped == 1);
}

TEST(an_opacity_outside_its_range_is_clamped) {
  // Alpha is defined on [0,1] and a damaged document can write outside it: the sink is handed 1 for
  // 1.5 and 0 for -0.5, so no sink has to invent what an out-of-range alpha means.
  ImageItem item = placed_image();
  item.image_index = 0;
  const ImageRequest request{"img-0", bytes_of(), false};

  item.opacity = 1.5f;
  {
    DisplayList list = page_of({item});
    list.images.push_back(request);
    RecordingDevice device;
    ofd::paint_page(list, device, placement_of(0, 0, 1));
    CHECK(near(only_event_of(device, Kind::DrawImage).opacity, 1.0f, 1e-6f));
  }
  item.opacity = -0.5f;
  {
    DisplayList list = page_of({item});
    list.images.push_back(request);
    RecordingDevice device;
    ofd::paint_page(list, device, placement_of(0, 0, 1));
    CHECK(near(only_event_of(device, Kind::DrawImage).opacity, 0.0f, 1e-6f));
  }
}

TEST(a_mask_is_never_near_white_keyed) {
  // A mask is a binary picture, so it is decoded exactly as stored: keying its near-white pixels
  // out would eat the pixels that say "cut here". The base keeps the request's own option, so a
  // seal's paper is still keyed out.
  ImageItem item = placed_image();
  item.image_index = 0;
  item.mask_index = 1;
  DisplayList list = page_of({item});
  list.images.push_back(ImageRequest{"seal", bytes_of(), true});
  list.images.push_back(ImageRequest{"mask", bytes_of(), true});

  RecordingDevice device;
  ofd::paint_page(list, device, placement_of(0, 0, 1));

  const std::vector<std::string> asked{"decode:seal", "decode:mask", "masked:seal+mask"};
  CHECK(device.images_.calls == asked);
  REQUIRE(device.images_.options_seen.size() == 2);
  CHECK(device.images_.options_seen[0].key_near_white);
  CHECK(!device.images_.options_seen[1].key_near_white);
}

TEST(a_gradient_item_becomes_a_shader_with_its_spread_rule) {
  // The document's Extend, as the Shader a sink is handed: 0 (none) and 1 (pad) both hold the end
  // colours still, 2 starts the ramp again, 3 runs it backwards. The kind, the stops and the two
  // circles travel verbatim, because a ramp sweeps the page and needs no transforming.
  GradientItem ramp = ramp_of(1);
  CHECK(shader_of(ramp).spread == ofd::render::Spread::Pad);
  ramp.extend = 0;
  CHECK(shader_of(ramp).spread == ofd::render::Spread::Pad);
  ramp.extend = 2;
  CHECK(shader_of(ramp).spread == ofd::render::Spread::Repeat);
  ramp.extend = 3;
  CHECK(shader_of(ramp).spread == ofd::render::Spread::Reflect);

  ramp.extend = 1;
  const ofd::render::Shader shader = shader_of(ramp);
  CHECK(shader.kind == ofd::render::Shader::Kind::Radial);
  // A sink that cannot build the ramp paints the item's own colour, which for a gradient is its
  // first stop.
  CHECK_EQ(shader.color, 0xFF0000FFu);
  REQUIRE(shader.stops.size() == 3);
  CHECK_EQ(shader.stops[0].bgra, 0xFF0000FFu);
  CHECK_EQ(shader.stops[1].bgra, 0xFF00FF00u);
  CHECK_EQ(shader.stops[2].bgra, 0xFFFF0000u);
  CHECK(near(shader.stops[0].position, 0.0f, 1e-6f));
  CHECK(near(shader.stops[1].position, 0.5f, 1e-6f));
  CHECK(near(shader.stops[2].position, 1.0f, 1e-6f));
  CHECK(near(shader.x0, 12.0f, 1e-6f));
  CHECK(near(shader.y0, 12.0f, 1e-6f));
  CHECK(near(shader.r0, 1.0f, 1e-6f));
  CHECK(near(shader.x1, 60.0f, 1e-6f));
  CHECK(near(shader.y1, 60.0f, 1e-6f));
  CHECK(near(shader.r1, 46.0f, 1e-6f));
}

TEST(an_unsorted_ramp_reaches_the_canvas_sorted) {
  // A Shader documents its stops sorted by position and the layout writes them that way; a damaged
  // document does not. The seam sorts them -- stably, so two stops the document puts at one position
  // keep the order it wrote them in -- and clamps each position into [0,1], the whole domain a ramp
  // is defined on.
  GradientItem ramp = ramp_of(1);
  ramp.stops.clear();
  ramp.stops.push_back(GradientStopItem{1.5f, 0xFFFF0000u});   // red, clamped to 1
  ramp.stops.push_back(GradientStopItem{0.5f, 0xFF00FF00u});   // green
  ramp.stops.push_back(GradientStopItem{-0.5f, 0xFF0000FFu});  // blue, clamped to 0
  ramp.stops.push_back(GradientStopItem{0.5f, 0xFF00FFFFu});   // yellow, the second stop at 0.5

  const ofd::render::Shader shader = shader_of(ramp);
  REQUIRE(shader.stops.size() == 4);
  CHECK_EQ(shader.stops[0].bgra, 0xFF0000FFu);
  CHECK_EQ(shader.stops[1].bgra, 0xFF00FF00u);
  CHECK_EQ(shader.stops[2].bgra, 0xFF00FFFFu);
  CHECK_EQ(shader.stops[3].bgra, 0xFFFF0000u);
  CHECK(near(shader.stops[0].position, 0.0f, 1e-6f));
  CHECK(near(shader.stops[1].position, 0.5f, 1e-6f));
  CHECK(near(shader.stops[2].position, 0.5f, 1e-6f));
  CHECK(near(shader.stops[3].position, 1.0f, 1e-6f));
}

TEST(a_ramp_with_a_non_finite_stop_is_painted_from_the_seam) {
  // A NaN position is one `std::clamp` passes through unchanged, and it makes the seam's own sort
  // compare through a `<` that is no strict weak ordering -- formally undefined behaviour. The seam
  // stores it as 0 instead, so every position the canvas receives is finite, inside [0,1] and in
  // non-decreasing order, and the two stops now at 0 keep the order the document wrote them in.
  GradientItem ramp = ramp_of(1);
  ramp.stops[1].position = std::nanf("");  // green

  const ofd::render::Shader shader = shader_of(ramp);
  REQUIRE(shader.stops.size() == 3);
  CHECK_EQ(shader.stops[0].bgra, 0xFF0000FFu);  // blue, at 0 as written
  CHECK_EQ(shader.stops[1].bgra, 0xFF00FF00u);  // green, the NaN stored as 0 too
  CHECK_EQ(shader.stops[2].bgra, 0xFFFF0000u);  // red, still at 1
  for (std::size_t i = 0; i < shader.stops.size(); ++i) {
    CHECK(std::isfinite(shader.stops[i].position));
    CHECK(shader.stops[i].position >= 0.0f);
    CHECK(shader.stops[i].position <= 1.0f);
    if (i > 0) {
      CHECK(shader.stops[i - 1].position <= shader.stops[i].position);
    }
  }
}

TEST(an_unknown_extend_value_pads) {
  // 7 is not an Extend any reader defines. Padding is what every reader shows for the common case,
  // so an unknown value falls back to it rather than to a mode that would tile the page.
  CHECK(shader_of(ramp_of(7)).spread == ofd::render::Spread::Pad);
}

TEST(a_ramp_with_one_stop_paints_the_solid_colour) {
  // A Shader documents at least two stops, so a ramp with one has nothing to sweep between: the
  // item paints its own colour, exactly as both renderers it replaces do.
  PathItem item = filled_path();
  item.fill = 0xFF112233u;
  item.fill_gradient = 0;
  GradientItem ramp = ramp_of(1);
  ramp.stops.resize(1);
  DisplayList list = page_of({item});
  list.gradients.push_back(ramp);

  RecordingDevice device;
  ofd::paint_page(list, device, placement_of(0, 0, 1));

  const ofd::render::Shader shader = draw(device).fill.shader;
  CHECK(shader.kind == ofd::render::Shader::Kind::Solid);
  CHECK_EQ(shader.color, 0xFF112233u);
  CHECK(shader.stops.empty());
}

TEST(a_ramp_with_a_non_finite_radius_paints_the_solid_colour) {
  // The ramp's own geometry is what a sink maps every pixel it paints through, so a radius no
  // rasteriser can read is no ramp at all: the item degrades to the colour it carries, exactly as
  // an index naming no ramp does, rather than handing a sink a sweep of NaN.
  PathItem item = filled_path();
  item.fill = 0xFF112233u;
  item.fill_gradient = 0;
  GradientItem ramp = ramp_of(1);
  ramp.r1 = std::nanf("");
  DisplayList list = page_of({item});
  list.gradients.push_back(ramp);

  RecordingDevice device;
  ofd::paint_page(list, device, placement_of(0, 0, 1));

  const ofd::render::Shader shader = draw(device).fill.shader;
  CHECK(shader.kind == ofd::render::Shader::Kind::Solid);
  CHECK_EQ(shader.color, 0xFF112233u);
  CHECK(shader.stops.empty());
}

TEST(gradient_text_fills_placed_outlines_in_page_space) {
  GlyphRunItem run = text_run_of("AB", 20.0f, 40.0f);
  run.gradient = 0;
  DisplayList list = page_of({run});
  list.gradients.push_back(ramp_of(2));
  RecordingDevice device;
  FakeTypeface latin("Latin");
  latin.map('A', 1, 2.0f).map('B', 2, 2.0f);
  device.fonts_.installed.push_back(&latin);
  ofd::paint_page(list, device, placement_of(0, 0, 1));
  CHECK_EQ(count_of(device, Kind::DrawGlyphs), 0u);
  const auto& path = draw(device);
  CHECK(path.fill.shader.kind == ofd::render::Shader::Kind::Radial);
  CHECK_EQ(path.fill.shader.x0, 12.0f);
  CHECK_EQ(path.fill.shader.x1, 60.0f);
}

TEST(a_gradient_stroke_carries_the_ramp_and_the_scaled_width) {
  // A pen whose colour is a ramp is painted exactly as a solid one: the width scaled by the CTM,
  // and the ramp in place of the colour. The kind travels one to one, so an axial ramp stays axial.
  PathItem item;
  item.transform[0] = 2;
  item.transform[3] = 2;
  item.segs.push_back({PathSeg::Kind::MoveTo, {0.0f, 0.0f}});
  item.segs.push_back({PathSeg::Kind::LineTo, {10.0f, 10.0f}});
  item.stroke = 0xFF000000u;
  item.stroke_gradient = 0;
  item.stroke_width_dip = 1.0f;
  GradientItem ramp = ramp_of(2);
  ramp.kind = GradientItem::Kind::Axial;
  DisplayList list = page_of({item});
  list.gradients.push_back(ramp);

  RecordingDevice device;
  ofd::paint_page(list, device, placement_of(0, 0, 1));

  const auto& drawn = draw(device);
  REQUIRE(drawn.has_stroke);
  CHECK(!drawn.has_fill);
  CHECK(drawn.stroke.shader.kind == ofd::render::Shader::Kind::Axial);
  CHECK(drawn.stroke.shader.spread == ofd::render::Spread::Repeat);
  REQUIRE(drawn.stroke.shader.stops.size() == 3);
  CHECK(near(drawn.stroke.stroke_width, 2.0f, 1e-5f));  // 1 * sqrt(|det| = 4)
}

TEST(a_glyph_run_arrives_as_placements_and_the_paint_the_run_carries) {
  // One run, one face, two characters: the canvas is handed the glyphs the face maps them to, the em
  // the run draws at, one placement per glyph and the run's own colour -- and the item counts as
  // drawn rather than skipped.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f).map('b', 2, 0.5f);
  RecordingDevice device;
  device.fonts_.installed.push_back(&latin);

  GlyphRunItem run = text_run_of("ab", 10.0f, 20.0f);
  run.color_bgra = 0xFF112233u;
  const std::size_t skipped = ofd::paint_page(page_of({run}), device, placement_of(0, 0, 1));

  const auto& drawn = only_event_of(device, Kind::DrawGlyphs);
  CHECK(drawn.typeface == &latin);
  CHECK(near(drawn.em_dip, 10.0f, 1e-6f));
  REQUIRE(drawn.glyphs.size() == 2);
  CHECK_EQ(drawn.glyphs[0], 1);
  CHECK_EQ(drawn.glyphs[1], 2);
  REQUIRE(drawn.placements.size() == 2);
  CHECK_EQ(drawn.paint.shader.color, 0xFF112233u);
  CHECK(skipped == 0);
}

TEST(a_run_split_across_faces_walks_the_pen_between_its_stretches) {
  // A character the named face cannot draw is answered by a face the fallback chain holds, so the
  // run is two stretches of one glyph each. The pen crosses from the first to the second at the
  // first stretch's own advance: `b` starts at 10 + 4, not back at the run's origin where it would
  // be drawn over `a`.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f);
  FakeTypeface wide("Wide");
  wide.map('b', 7, 0.25f);
  RecordingDevice device;
  device.fonts_.installed.push_back(&latin);
  device.fonts_.fallbacks.push_back(&wide);

  GlyphRunItem run = text_run_of("ab", 10.0f, 20.0f);
  run.advances_dip = {4.0f, 5.0f};
  run.advances_are_absolute = true;
  const std::size_t skipped = ofd::paint_page(page_of({run}), device, placement_of(0, 0, 1));

  CHECK(skipped == 0);
  const std::vector<const RecordingCanvas::Event*> stretches = events_of(device, Kind::DrawGlyphs);
  REQUIRE(stretches.size() == 2);
  CHECK(stretches[0]->typeface == &latin);
  CHECK(stretches[1]->typeface == &wide);
  REQUIRE(stretches[0]->placements.size() == 1);
  REQUIRE(stretches[1]->placements.size() == 1);
  CHECK(near(stretches[0]->placements[0].e, 10.0f, 1e-5f));
  CHECK(near(stretches[1]->placements[0].e, 14.0f, 1e-5f));  // 10 + the first stretch's 4
}

TEST(paint_page_registers_a_pages_embedded_files_before_any_run) {
  // A page's font files go into the library before any run is shaped, so a run naming one by its
  // position in `embedded_fonts` finds it, and a repaint recognises the file it already holds.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f);
  RecordingDevice device;
  device.fonts_.installed.push_back(&latin);

  DisplayList list = page_of({text_run_of("a", 10.0f, 20.0f)});
  list.embedded_fonts.push_back(ofd::EmbeddedFont{"Subset", bytes_of()});
  const std::size_t skipped = ofd::paint_page(list, device, placement_of(0, 0, 1));

  REQUIRE(device.fonts_.asks.size() >= 2);
  CHECK(device.fonts_.asks[0] == "register_embedded_font:Subset");  // the page's files first
  CHECK(device.fonts_.asks[1] == "match:Latin");         // and only then the run's own face
  CHECK(count_of(device, Kind::DrawGlyphs) == 1);
  CHECK(skipped == 0);
}

TEST(a_runs_weight_and_slant_reach_the_embedded_files_lookup) {
  // The file a run names is asked for the run's own weight and slant, not for the shape of a face
  // the document wrote elsewhere: a subset that ships several faces has to answer the one the
  // document asked for, so the shaper hands the lookup the style the run carries.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f);
  RecordingDevice device;
  device.fonts_.readable_files.push_back({std::string("Subset"), &latin});

  GlyphRunItem run = text_run_of("a", 10.0f, 20.0f);
  run.embedded_font = 0;
  run.bold = true;
  run.italic = true;
  run.weight = 700;
  DisplayList list = page_of({run});
  list.embedded_fonts.push_back(ofd::EmbeddedFont{"Subset", bytes_of()});
  const std::size_t skipped = ofd::paint_page(list, device, placement_of(0, 0, 1));

  CHECK(skipped == 0);
  CHECK(count_of(device, Kind::DrawGlyphs) == 1);
  CHECK(device.fonts_.embedded_request.bold);
  CHECK(device.fonts_.embedded_request.italic);
  CHECK_EQ(device.fonts_.embedded_request.weight, 700);
  CHECK(device.fonts_.embedded_request.family == "Latin");
}

TEST(an_hscale_of_two_narrows_the_glyphs_and_keeps_the_advances) {
  // hscale 2 over two characters advancing 4 each: the squeeze is the glyph's own, so `a` is 2 while
  // the run's transform is the identity, and the pen keeps the document's advance -- the second glyph
  // starts 4 DIP on and not 8.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f).map('b', 2, 0.5f);
  RecordingDevice device;
  device.fonts_.installed.push_back(&latin);

  GlyphRunItem run = text_run_of("ab", 10.0f, 20.0f);
  run.hscale = 2.0f;
  run.advances_dip = {4.0f, 4.0f};
  run.advances_are_absolute = true;
  ofd::paint_page(page_of({run}), device, placement_of(0, 0, 1));

  const auto& drawn = only_event_of(device, Kind::DrawGlyphs);
  REQUIRE(drawn.placements.size() == 2);
  CHECK(near(drawn.placements[0].a, 2.0f, 1e-5f));
  CHECK(near(drawn.placements[0].d, 1.0f, 1e-5f));
  CHECK(near(drawn.placements[0].e, 10.0f, 1e-5f));
  CHECK(near(drawn.placements[1].e, 14.0f, 1e-5f));  // 10 + 4, not 10 + 8
}

TEST(a_turn_of_ninety_degrees_rotates_each_glyph_about_its_own_pen) {
  // `CharDirection` on a run the layout could not split: the placement's linear part is a quarter
  // turn about the glyph's own pen, so `b` is 1 and `c` is -1 while `e` is the pen itself. A quarter
  // turn is drawn by its box, exactly as the sideways case below pins, so `f` is the baseline lifted
  // one em rather than the baseline itself.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f).map('b', 2, 0.5f);
  RecordingDevice device;
  device.fonts_.installed.push_back(&latin);

  GlyphRunItem run = text_run_of("ab", 10.0f, 20.0f);
  run.turn = 90;
  run.advances_dip = {4.0f, 4.0f};
  run.advances_are_absolute = true;
  ofd::paint_page(page_of({run}), device, placement_of(0, 0, 1));

  const auto& drawn = only_event_of(device, Kind::DrawGlyphs);
  REQUIRE(drawn.placements.size() == 2);
  CHECK(near(drawn.placements[0].a, 0.0f, 1e-5f));
  CHECK(near(drawn.placements[0].b, 1.0f, 1e-5f));
  CHECK(near(drawn.placements[0].c, -1.0f, 1e-5f));
  CHECK(near(drawn.placements[0].d, 0.0f, 1e-5f));
  CHECK(near(drawn.placements[0].e, 10.0f, 1e-5f));  // the pen the first glyph is drawn at
  CHECK(near(drawn.placements[1].e, 14.0f, 1e-5f));  // and the second, one advance on
  CHECK(near(drawn.placements[1].f, 10.0f, 1e-5f));  // 20 - 10: the box is one em tall
}

TEST(a_sideways_run_lifts_the_glyph_by_its_em) {
  // A run the layout put on its side is placed by its box: the glyph moves up one em from the
  // baseline, so the row it sits in is filled instead of the body hanging below it.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f);
  RecordingDevice device;
  device.fonts_.installed.push_back(&latin);

  GlyphRunItem run = text_run_of("a", 10.0f, 20.0f);
  run.sideways = true;
  run.advances_dip = {4.0f};
  run.advances_are_absolute = true;
  ofd::paint_page(page_of({run}), device, placement_of(0, 0, 1));

  const auto& drawn = only_event_of(device, Kind::DrawGlyphs);
  REQUIRE(drawn.placements.size() == 1);
  const ofd::render::GlyphPlacement& placement = drawn.placements.front();
  CHECK(near(placement.a, 1.0f, 1e-5f));
  CHECK(near(placement.d, 1.0f, 1e-5f));
  CHECK(near(placement.e, 10.0f, 1e-5f));
  CHECK(near(placement.f, 10.0f, 1e-5f));  // 20 - the em of 10
}

TEST(an_hscale_on_a_mirrored_run_still_squeezes) {
  // The run's transform is a mirror in x and the squeeze is 2: `a` is -2 and `d` is 1, so the squeeze
  // is applied once and is not flipped again by the order it is composed in.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f);
  RecordingDevice device;
  device.fonts_.installed.push_back(&latin);

  GlyphRunItem run = text_run_of("a", 10.0f, 20.0f);
  run.transform[0] = -1.0f;
  run.hscale = 2.0f;
  run.advances_dip = {4.0f};
  run.advances_are_absolute = true;
  ofd::paint_page(page_of({run}), device, placement_of(0, 0, 1));

  const auto& drawn = only_event_of(device, Kind::DrawGlyphs);
  REQUIRE(drawn.placements.size() == 1);
  const ofd::render::GlyphPlacement& placement = drawn.placements.front();
  CHECK(near(placement.a, -2.0f, 1e-5f));
  CHECK(near(placement.d, 1.0f, 1e-5f));
}

TEST(a_text_area_clips_to_its_glyph_outlines_and_to_its_own_contours) {
  // Areas a document wrote as text objects: the item's own four corners come first, and the outline
  // of every glyph follows it, placed exactly where the fill would have drawn that glyph.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f).map('b', 2, 0.5f);
  RecordingDevice device;
  device.fonts_.installed.push_back(&latin);

  ClipItem clip;
  clip.segs.push_back({PathSeg::Kind::MoveTo, {0.0f, 0.0f}});
  clip.segs.push_back({PathSeg::Kind::LineTo, {10.0f, 0.0f}});
  clip.segs.push_back({PathSeg::Kind::LineTo, {10.0f, 10.0f}});
  clip.segs.push_back({PathSeg::Kind::LineTo, {0.0f, 10.0f}});
  GlyphRunItem run = text_run_of("ab", 20.0f, 30.0f);
  run.advances_dip = {4.0f, 4.0f};
  run.advances_are_absolute = true;
  clip.texts.push_back(run);

  ofd::paint_page(page_of({clip}), device, placement_of(0, 0, 1));

  const auto& clipped = only_event_of(device, Kind::ClipPath);
  // Four corners and then five segments of em square per glyph: the clip is not an empty region.
  REQUIRE(clipped.path.segments().size() == 4 + 2 * 5);
  CHECK(clipped.path.fill_rule() == ofd::render::FillRule::NonZero);
  CHECK(near(clipped.path.segments()[0].x[0], 0.0f, 1e-6f));
  CHECK(near(clipped.path.segments()[2].x[0], 10.0f, 1e-6f));

  const ofd::render::Path::Segment& first = clipped.path.segments()[4];
  CHECK(first.kind == ofd::render::Path::Segment::Kind::MoveTo);
  CHECK(near(first.x[0], 20.0f, 1e-6f));
  CHECK(near(first.x[1], 30.0f, 1e-6f));
  const ofd::render::Path::Segment& second = clipped.path.segments()[9];
  CHECK(second.kind == ofd::render::Path::Segment::Kind::MoveTo);
  CHECK(near(second.x[0], 24.0f, 1e-6f));  // one advance of 4 further on
  CHECK(near(second.x[1], 30.0f, 1e-6f));
}

TEST(a_text_area_with_no_contours_clips_to_its_glyphs_alone) {
  // The same item without a path of its own -- an area the document wrote as nothing but text. The
  // region is the letters' ink; clipping to the empty set it never had would blank everything the
  // area was meant to show.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f);
  RecordingDevice device;
  device.fonts_.installed.push_back(&latin);

  ClipItem clip;
  GlyphRunItem run = text_run_of("a", 20.0f, 30.0f);
  run.advances_dip = {4.0f};
  run.advances_are_absolute = true;
  clip.texts.push_back(run);

  ofd::paint_page(page_of({clip}), device, placement_of(0, 0, 1));

  const auto& clipped = only_event_of(device, Kind::ClipPath);
  REQUIRE(clipped.path.segments().size() == 5);  // one glyph's em square and nothing else
  CHECK(clipped.path.segments().front().kind == ofd::render::Path::Segment::Kind::MoveTo);
  CHECK(near(clipped.path.segments().front().x[0], 20.0f, 1e-6f));
  CHECK(near(clipped.path.segments().front().x[1], 30.0f, 1e-6f));
}

TEST(a_hollow_run_strokes_each_glyph_and_fills_nothing) {
  // `Stroke="true" Fill="false"` -- a hollow title. The letters are their outline, laid down with
  // the run's pen and no fill at all, already placed where the glyph sits: a sink is handed paths
  // whose points are page DIP, so the glyph's own matrix is folded into them rather than pushed onto
  // the canvas. The pen's width and its dashes travel with the run's residual matrix, exactly as a
  // path's do, so the 2 DIP pen of a run scaled 2x is laid down 4 DIP wide with dashes twice as long.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f);
  RecordingDevice device;
  device.fonts_.installed.push_back(&latin);

  GlyphRunItem run = text_run_of("a", 10.0f, 20.0f);
  run.fill_text = false;
  run.stroke_text = true;
  run.stroke_width_dip = 2.0f;
  run.stroke_bgra = 0xFF00FF00u;
  run.dash = {3.0f, 1.0f};
  run.dash_offset_dip = 1.0f;
  run.transform[0] = 2.0f;
  run.transform[3] = 2.0f;
  run.advances_dip = {4.0f};
  run.advances_are_absolute = true;
  const std::size_t skipped = ofd::paint_page(page_of({run}), device, placement_of(0, 0, 1));

  CHECK(skipped == 0);
  CHECK(count_of(device, Kind::DrawGlyphs) == 0);  // no fill: the inside is not painted at all
  const auto& drawn = only_event_of(device, Kind::DrawPath);
  CHECK(!drawn.has_fill);
  REQUIRE(drawn.has_stroke);
  CHECK(near(drawn.stroke.stroke_width, 4.0f, 1e-5f));  // 2 * sqrt(|det| = 4)
  CHECK_EQ(drawn.stroke.shader.color, 0xFF00FF00u);
  REQUIRE(drawn.stroke.dash.size() == 2);
  CHECK(near(drawn.stroke.dash[0], 6.0f, 1e-5f));        // 3 * sqrt(|det| = 4)
  CHECK(near(drawn.stroke.dash[1], 2.0f, 1e-5f));        // 1 * the same
  CHECK(near(drawn.stroke.dash_offset, 2.0f, 1e-5f));    // 1 * the same

  // The face's em square, placed rather than concatenated: its corner at the pen, a run scaled 2x.
  const std::span<const ofd::render::Path::Segment> segments = drawn.path.segments();
  REQUIRE(segments.size() == 5);
  CHECK(segments[0].kind == ofd::render::Path::Segment::Kind::MoveTo);
  CHECK(near(segments[0].x[0], 10.0f, 1e-5f));
  CHECK(near(segments[0].x[1], 20.0f, 1e-5f));
  CHECK(segments[1].kind == ofd::render::Path::Segment::Kind::LineTo);
  CHECK(near(segments[1].x[0], 30.0f, 1e-5f));  // 0 + one em of 10, twice
  CHECK(near(segments[1].x[1], 20.0f, 1e-5f));
  CHECK(near(segments[2].x[0], 30.0f, 1e-5f));
  CHECK(near(segments[2].x[1], 0.0f, 1e-5f));   // 20 - one em of 10, twice
  CHECK(count_of(device, Kind::Concat) == 0);   // nothing is pushed onto the canvas
  CHECK(count_of(device, Kind::Save) == 0);
  CHECK(count_of(device, Kind::Restore) == 0);
}
