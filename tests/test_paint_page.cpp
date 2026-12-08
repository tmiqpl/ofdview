// Tests for the translator: what one of a page's items becomes as Canvas calls, and what the page
// as a whole must never leak into the next one. A recording canvas stands in for a rasteriser, so
// the assertions are the numbers a sink would be handed rather than pixels no backend can fake.

#include <cmath>
#include <cstddef>
#include <initializer_list>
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
using ofd::ImageItem;
using ofd::OpacityGroup;
using ofd::PagePlacement;
using ofd::PathItem;
using ofd::PathSeg;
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

std::size_t count_of(const RecordingDevice& device, Kind kind) {
  std::size_t count = 0;
  for (const RecordingCanvas::Event& event : device.canvas_.events) {
    if (event.kind == kind) {
      ++count;
    }
  }
  return count;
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
  // One drawable path and one image the translator cannot draw yet: the path still paints and the
  // count names the one item the page went without.
  ofd::ImageItem picture;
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
