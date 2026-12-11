// Pixel tests for the path, dash and clip half of the GDI+ backend. Every test builds a display
// list by hand, renders it through the backend -- the export path for most, the window surface for
// the placement test -- and then reads the pixels back, so the assertions describe what a reader of
// the page sees rather than which GDI+ call ran.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <limits>
#include <span>
#include <vector>

#include "frame.hpp"
#include "ofd/display_list.hpp"
#include "ofd/paint_page.hpp"
#include "pixel.hpp"
#include "render/backend.hpp"
#include "render/gdiplus/gdiplus_backend.hpp"
#include "test_framework.hpp"
#include "window_host.hpp"

namespace {

using ofd::ClipItem;
using ofd::ClipPopItem;
using ofd::DisplayList;
using ofd::PagePlacement;
using ofd::PathItem;
using ofd::PathSeg;
using ofd::render::BackendKind;
using ofd::render::GdiPlusBackend;
using ofd::test::Bitmap;
using ofd::test::count_pixels_near;
using ofd::test::Frame;
using ofd::test::MessageWindow;
using ofd::test::render_page_with;

// 0xAARRGGBB, the order the display list carries.
constexpr std::uint32_t kRed = 0xFFFF0000;
constexpr std::uint32_t kGreen = 0xFF00FF00;

// What a channel may differ by and still be called the colour asked for: one step of antialiasing
// coverage would be noise, anything above two is a real difference in geometry.
constexpr int kTol = 2;

DisplayList canvas(float width_dip = 100.0f, float height_dip = 100.0f) {
  DisplayList list;
  list.width_dip = width_dip;
  list.height_dip = height_dip;
  return list;
}

// An axis-aligned rectangle as one closed subpath: move, three lines, close.
std::vector<PathSeg> rect_segs(float left, float top, float right, float bottom) {
  return {
      PathSeg{PathSeg::Kind::MoveTo, {left, top}},
      PathSeg{PathSeg::Kind::LineTo, {right, top}},
      PathSeg{PathSeg::Kind::LineTo, {right, bottom}},
      PathSeg{PathSeg::Kind::LineTo, {left, bottom}},
      PathSeg{PathSeg::Kind::Close, {}},
  };
}

// A straight horizontal line at `y`, as one open subpath.
std::vector<PathSeg> line_segs(float left, float y, float right) {
  return {
      PathSeg{PathSeg::Kind::MoveTo, {left, y}},
      PathSeg{PathSeg::Kind::LineTo, {right, y}},
  };
}

PathItem filled_rect(float left, float top, float right, float bottom, std::uint32_t colour) {
  PathItem path;
  path.segs = rect_segs(left, top, right, bottom);
  path.fill = colour;
  return path;
}

// One page through the GDI+ backend's export path.
Bitmap render(const DisplayList& list) {
  return render_page_with(BackendKind::GdiPlus, list, 1.0f);
}

// One frame the way a caller paints it: begin_frame() at the client area the backend was attached
// at, one paint_page() per placement, then end_frame(). The status is end_frame()'s, with a page
// the translator threw on reported as the generic failure a canvas that threw used to be.
std::int32_t paint_frame(GdiPlusBackend& backend, const Frame& frame, int width_px, int height_px,
                         unsigned dpi) {
  ofd::render::Device* const device =
      backend.begin_frame(width_px, height_px, dpi, frame.background_bgra);
  bool page_failed = false;
  if (device != nullptr) {
    for (const PagePlacement& page : frame.pages) {
      if (page.list == nullptr) {
        continue;
      }
      try {
        ofd::paint_page(*page.list, *device, page);
      } catch (const std::exception&) {
        page_failed = true;
      }
    }
  }
  const std::int32_t status = backend.end_frame();
  return page_failed && status == 0 ? E_FAIL : status;
}

bool pixel_is(const std::uint8_t* pixel, int r, int g, int bl, int tol = kTol) {
  return pixel != nullptr && std::abs(static_cast<int>(pixel[2]) - r) <= tol &&
         std::abs(static_cast<int>(pixel[1]) - g) <= tol &&
         std::abs(static_cast<int>(pixel[0]) - bl) <= tol;
}

bool is_red(const Bitmap& bitmap, int x, int y) { return pixel_is(bitmap.at(x, y), 255, 0, 0); }

bool is_white(const Bitmap& bitmap, int x, int y) {
  return pixel_is(bitmap.at(x, y), 255, 255, 255);
}

// Two looser readings for a dashed line, where a dash boundary can leave a pixel part-covered: the
// run structure is what the test is about, not the exact coverage of the pixel on the seam.
bool is_ink(const Bitmap& bitmap, int x, int y) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  return pixel != nullptr && pixel[2] > 200 && pixel[1] < 60 && pixel[0] < 60;
}

bool is_bare(const Bitmap& bitmap, int x, int y) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  return pixel != nullptr && pixel[2] > 240 && pixel[1] > 240 && pixel[0] > 240;
}

// The four bytes of one pixel of a backend surface, whose rows may be padded.
const std::uint8_t* surface_at(const ofd::render::Bitmap& bitmap, int x, int y) {
  if (x < 0 || y < 0 || x >= bitmap.width || y >= bitmap.height ||
      bitmap.stride < bitmap.width * 4) {
    return nullptr;
  }
  return bitmap.pixels.data() +
         static_cast<std::size_t>(y) * static_cast<std::size_t>(bitmap.stride) +
         static_cast<std::size_t>(x) * 4;
}

// Bounding box of the pixels close to the given colour; `empty` when the canvas holds no such
// pixel at all.
struct Bounds {
  int left{0};
  int top{0};
  int right{-1};
  int bottom{-1};
  bool empty() const { return right < left || bottom < top; }
  int width() const { return right - left + 1; }
  int height() const { return bottom - top + 1; }
};

Bounds bounds_of(const Bitmap& bitmap, int r, int g, int bl) {
  Bounds box;
  for (int y = 0; y < bitmap.h; ++y) {
    for (int x = 0; x < bitmap.w; ++x) {
      if (!pixel_is(bitmap.at(x, y), r, g, bl)) {
        continue;
      }
      if (box.empty()) {
        box = Bounds{x, y, x, y};
      } else {
        box.left = x < box.left ? x : box.left;
        box.top = y < box.top ? y : box.top;
        box.right = x > box.right ? x : box.right;
        box.bottom = y > box.bottom ? y : box.bottom;
      }
    }
  }
  return box;
}

}  // namespace

TEST(gdiplus_draws_a_filled_rectangle) {
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap bitmap = render(list);

  CHECK_EQ(bitmap.w, 100);
  CHECK_EQ(bitmap.h, 100);
  CHECK(is_red(bitmap, 30, 30));
  CHECK(is_red(bitmap, 11, 11));
  CHECK(is_red(bitmap, 48, 48));
  CHECK(is_white(bitmap, 5, 5));
  CHECK(is_white(bitmap, 60, 60));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST(gdiplus_path_ctm_is_applied_and_restored) {
  // The item's own matrix belongs inside the page's placement: rendered at 2x, a 20 DIP square under
  // {2,0,0,2,10,10} covers 40 DIP at (10,10), which is 80 pixels from pixel 20. The page scale is
  // what makes the matrix's order observable -- at 1x the page transform is the identity and
  // multiplying on either side gives the same pixels.
  DisplayList list = canvas();
  PathItem transformed = filled_rect(0, 0, 20, 20, kRed);
  transformed.transform[0] = 2.0f;
  transformed.transform[3] = 2.0f;
  transformed.transform[4] = 10.0f;
  transformed.transform[5] = 10.0f;
  list.items.push_back(transformed);
  // A second item in the same list that the matrix must not touch: the item's transform is the
  // item's alone, so this square stays at its own coordinates.
  list.items.push_back(filled_rect(60, 60, 80, 80, kGreen));

  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 2.0f);

  CHECK_EQ(bitmap.w, 200);
  CHECK_EQ(bitmap.h, 200);
  const Bounds red = bounds_of(bitmap, 255, 0, 0);
  REQUIRE(!red.empty());
  CHECK_EQ(red.width(), 80);
  CHECK_EQ(red.height(), 80);
  CHECK_EQ(red.left, 20);
  CHECK_EQ(red.top, 20);
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 80 * 80);

  // 20 DIP at (60,60), doubled by the page scale and not multiplied by the item above it.
  const Bounds green = bounds_of(bitmap, 0, 255, 0);
  REQUIRE(!green.empty());
  CHECK_EQ(green.width(), 40);
  CHECK_EQ(green.height(), 40);
  CHECK_EQ(green.left, 120);
  CHECK_EQ(green.top, 120);
  CHECK_EQ(count_pixels_near(bitmap, 0, 255, 0, kTol), 40 * 40);
}

TEST(gdiplus_paint_scales_the_page_by_the_window_dpi) {
  // A placement is DIP-to-DIP and the surface is in pixels, so the window's dpi / 96 scales the
  // page's content and its offset together: the same frame puts a 10 DIP square at (20,10) covers
  // pixels 20..29 at 96 dpi, and 15 pixels from pixel 30 at 144 dpi.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  DisplayList page = canvas();
  page.items.push_back(filled_rect(0, 0, 10, 10, kRed));
  const PagePlacement placed{&page, 20.0f, 10.0f, 1.0f};
  const Frame frame{std::span<const PagePlacement>(&placed, 1), kGreen};

  GdiPlusBackend backend;
  REQUIRE(backend.attach(host.get(), 200, 150, 96));
  CHECK_EQ(paint_frame(backend, frame, 200, 150, 96), 0);
  ofd::render::Bitmap surface;
  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  CHECK(pixel_is(surface_at(surface, 20, 10), 255, 0, 0));
  CHECK(pixel_is(surface_at(surface, 29, 19), 255, 0, 0));
  CHECK(pixel_is(surface_at(surface, 30, 10), 0, 255, 0));
  CHECK(pixel_is(surface_at(surface, 19, 10), 0, 255, 0));
  CHECK(pixel_is(surface_at(surface, 20, 9), 0, 255, 0));

  // The same window at 144 dpi: everything about the page is 1.5x, offset and size alike.
  REQUIRE(backend.attach(host.get(), 200, 150, 144));
  CHECK_EQ(paint_frame(backend, frame, 200, 150, 144), 0);
  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  CHECK(pixel_is(surface_at(surface, 30, 15), 255, 0, 0));
  CHECK(pixel_is(surface_at(surface, 44, 29), 255, 0, 0));
  CHECK(pixel_is(surface_at(surface, 45, 15), 0, 255, 0));
  CHECK(pixel_is(surface_at(surface, 29, 15), 0, 255, 0));
  CHECK(pixel_is(surface_at(surface, 30, 14), 0, 255, 0));
}

TEST(gdiplus_begin_frame_rebuilds_a_surface_of_another_size) {
  // The same contract on the other backend: the surface a frame paints into is the frame's size,
  // however the caller got there. GDI+ stretches the old surface into the new client rectangle at
  // end_frame(), so a stale one is a page drawn at the wrong scale rather than a clipped one.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  DisplayList page = canvas();
  page.items.push_back(filled_rect(0, 0, 10, 10, kRed));
  const PagePlacement placed{&page, 0.0f, 0.0f, 1.0f};
  const Frame frame{std::span<const PagePlacement>(&placed, 1), kGreen};

  GdiPlusBackend backend;
  REQUIRE(backend.attach(host.get(), 200, 150, 96));
  CHECK_EQ(paint_frame(backend, frame, 200, 150, 96), 0);

  CHECK_EQ(paint_frame(backend, frame, 320, 240, 96), 0);
  ofd::render::Bitmap surface;
  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  CHECK_EQ(surface.width, 320);
  CHECK_EQ(surface.height, 240);

  CHECK_EQ(paint_frame(backend, frame, 96, 80, 96), 0);
  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  CHECK_EQ(surface.width, 96);
  CHECK_EQ(surface.height, 80);
}

TEST(gdiplus_empty_client_and_failed_rebuild_can_recover) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  GdiPlusBackend backend;
  REQUIRE(backend.attach(host.get(), 80, 60, 96));
  REQUIRE(backend.resize(0, 0, 96));
  CHECK(backend.begin_frame(0, 0, 96, kGreen) == nullptr);
  CHECK_EQ(backend.end_frame(), 0);
  ofd::render::Bitmap surface;
  CHECK(!backend.surface_bitmap_for_testing(&surface));
  // This size is refused by the raster budget, without allocating a giant bitmap.
  CHECK(backend.begin_frame(20000, 20000, 96, kGreen) == nullptr);
  CHECK(backend.end_frame() != 0);
  REQUIRE(backend.begin_frame(80, 60, 96, kGreen) != nullptr);
  CHECK_EQ(backend.end_frame(), 0);
  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  CHECK_EQ(surface.width, 80);
  CHECK_EQ(surface.height, 60);
}

TEST(gdiplus_even_odd_fill_leaves_a_hole) {
  // One path with two clockwise subpaths: nonzero winds up solid, alternate leaves the middle of
  // the inner rectangle empty.
  PathItem path;
  path.segs = rect_segs(10, 10, 90, 90);
  const std::vector<PathSeg> inner = rect_segs(30, 30, 70, 70);
  path.segs.insert(path.segs.end(), inner.begin(), inner.end());
  path.fill = kRed;

  DisplayList winding = canvas();
  winding.items.push_back(path);
  const Bitmap solid = render(winding);
  CHECK(is_red(solid, 50, 50));

  DisplayList alternate = canvas();
  path.even_odd = true;
  alternate.items.push_back(path);
  const Bitmap holed = render(alternate);
  CHECK(is_white(holed, 50, 50));
  CHECK(is_red(holed, 20, 50));
  CHECK(is_white(holed, 5, 50));
}

TEST(gdiplus_stroke_width_is_applied) {
  DisplayList list = canvas();
  PathItem line;
  // Half-pixel centre so a one-DIP stroke covers one row of pixels rather than two half ones.
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  list.items.push_back(line);

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 50, 50));
  CHECK(is_white(bitmap, 50, 49));
  CHECK(is_white(bitmap, 50, 51));

  // One DIP of stroke is one or two pixels across, not a hairline and not a band.
  const Bounds box = bounds_of(bitmap, 255, 0, 0);
  REQUIRE(!box.empty());
  CHECK(box.height() >= 1);
  CHECK(box.height() <= 2);
  CHECK(std::abs(box.width() - 80) <= kTol);
  CHECK(std::abs(box.left - 10) <= kTol);
}

TEST(gdiplus_dash_pattern_shows_gaps) {
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  line.dash = {4.0f, 4.0f};
  list.items.push_back(line);

  const Bitmap bitmap = render(list);

  // Four DIP on, four DIP off from x = 10: painted at 12, bare at 15, painted again at 20.
  CHECK(is_ink(bitmap, 12, 50));
  CHECK(is_bare(bitmap, 15, 50));
  CHECK(is_ink(bitmap, 20, 50));
  CHECK(is_bare(bitmap, 23, 50));

  // Ten dashes over the eighty pixels of the line, so the row is painted in ten separate runs. An
  // unscaled or ignored dash pattern would be one run, and a pattern that never paints none.
  int runs = 0;
  bool painted_before = false;
  for (int x = 10; x < 90; ++x) {
    const bool painted = is_ink(bitmap, x, 50);
    if (painted && !painted_before) {
      ++runs;
    }
    painted_before = painted;
  }
  CHECK_EQ(runs, 10);
}

TEST(gdiplus_clip_hides_outside_content) {
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 40, 40));
  CHECK(is_red(bitmap, 21, 21));
  CHECK(is_white(bitmap, 10, 10));
  CHECK(is_white(bitmap, 40, 10));
  CHECK(is_white(bitmap, 90, 90));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST(gdiplus_clip_areas_are_a_union) {
  // 8.4: "最终的裁剪范围是各个分路径的并集" -- the areas of one clip add up. Two rectangles that
  // overlap therefore cover the whole span, where even-odd would punch the overlap out.
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 80);
  for (const ofd::PathSeg& seg : rect_segs(40, 20, 80, 80)) {
    clip.segs.push_back(seg);
  }
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 30, 50));
  CHECK(is_red(bitmap, 50, 50));
  CHECK(is_red(bitmap, 70, 50));
  CHECK(is_white(bitmap, 10, 50));
  CHECK(is_white(bitmap, 90, 50));
}

TEST(gdiplus_clip_cuts_to_the_glyphs_of_a_text_area) {
  // 8.4 and 表 33: an area may be a text object, and the region is the outline of its glyphs.
  DisplayList list = canvas(200.0f, 100.0f);
  ClipItem clip;
  ofd::GlyphRunItem run;
  run.font_family = "Segoe UI";
  run.size_dip = 80.0f;
  run.utf8 = "I";
  run.origin_x = 30.0f;
  run.origin_y = 90.0f;
  clip.texts.push_back(run);
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 200.0f, 100.0f, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 40, 50));
  CHECK(is_white(bitmap, 5, 50));
  CHECK(is_white(bitmap, 150, 50));
  CHECK(is_white(bitmap, 40, 5));
}

TEST(gdiplus_bad_path_is_skipped_not_fatal) {
  // A coordinate no rasteriser should see drops that item and nothing else: the good rectangle
  // after it still paints, so the page never comes back blank.
  DisplayList list = canvas();
  PathItem bad = filled_rect(0, 0, 100, 100, kRed);
  bad.segs[1].x[0] = std::numeric_limits<float>::quiet_NaN();
  list.items.push_back(bad);
  list.items.push_back(filled_rect(10, 10, 30, 30, kRed));

  const Bitmap bitmap = render(list);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 20 * 20);
  CHECK(is_red(bitmap, 20, 20));
  CHECK(is_white(bitmap, 60, 60));
}

TEST(gdiplus_paint_draws_a_page_at_its_placement) {
  // The window surface, not the export: a frame places its page on the target, and the page's
  // zoom and its offset are both scaled by dpi / 96 the way the Direct2D backend scales them.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  GdiPlusBackend backend;
  REQUIRE(backend.attach(host.get(), 96, 80, 96));

  DisplayList page = canvas();
  page.items.push_back(filled_rect(0, 0, 10, 10, kRed));

  // At (20, 10) DIP and no zoom, the rectangle covers pixels 20..29 of both axes.
  const PagePlacement placed{&page, 20.0f, 10.0f, 1.0f};
  const Frame frame{std::span<const PagePlacement>(&placed, 1), kGreen};
  CHECK_EQ(paint_frame(backend, frame, 96, 80, 96), 0);

  ofd::render::Bitmap surface;
  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  CHECK(pixel_is(surface_at(surface, 25, 15), 255, 0, 0));
  CHECK(pixel_is(surface_at(surface, 5, 5), 0, 255, 0));
  CHECK(pixel_is(surface_at(surface, 40, 40), 0, 255, 0));

  // At 2x the page's own pixels and its offset both double, so the same rectangle is twenty
  // pixels across at (40, 20) and the surface behind it is the frame's background.
  const PagePlacement zoomed{&page, 20.0f, 10.0f, 2.0f};
  const Frame zoomed_frame{std::span<const PagePlacement>(&zoomed, 1), kGreen};
  CHECK_EQ(paint_frame(backend, zoomed_frame, 96, 80, 96), 0);

  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  CHECK(pixel_is(surface_at(surface, 45, 25), 255, 0, 0));
  CHECK(pixel_is(surface_at(surface, 55, 35), 255, 0, 0));
  CHECK(pixel_is(surface_at(surface, 30, 30), 0, 255, 0));
  CHECK(pixel_is(surface_at(surface, 5, 5), 0, 255, 0));
}

TEST(gdiplus_empty_clip_masks_everything) {
  // A clip with no geometry is a boundary nothing can be inside: it masks the whole page out
  // instead of turning into an unclipped region that shows everything.
  DisplayList list = canvas();
  list.items.push_back(ClipItem{});
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render(list);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 0);
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
}

TEST(gdiplus_non_finite_clip_masks_everything) {
  // A clip no rasteriser can trust must never reveal content outside it, so an unrepairable one
  // masks everything out as well.
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  clip.segs[1].x[0] = std::numeric_limits<float>::quiet_NaN();
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render(list);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 0);
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
}

TEST(gdiplus_unclosed_clip_is_popped_at_end) {
  // A clip the list never pops must not leak out of the list: the page is drawn inside it, and
  // whatever the caller draws afterwards is not clipped by it.
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  // No ClipPopItem.

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 40, 40));
  CHECK(is_white(bitmap, 10, 10));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST(gdiplus_clip_pop_without_push_is_ignored) {
  DisplayList list = canvas();
  list.items.push_back(ClipPopItem{});
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 30, 30));
  CHECK(is_white(bitmap, 5, 5));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST(gdiplus_clip_pop_restores_the_page) {
  // The clip goes away with its pop: a rectangle drawn after it paints outside the clip's box.
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(0, 0, 20, 20);
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 20, 20, kRed));
  list.items.push_back(ClipPopItem{});
  list.items.push_back(filled_rect(40, 40, 80, 80, kRed));

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 10, 10));
  CHECK(is_red(bitmap, 60, 60));
  CHECK(is_white(bitmap, 30, 30));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 20 * 20 + 40 * 40);
}

TEST(gdiplus_dash_a_denormal_width_cannot_carry_drops_the_stroke) {
  // A width small enough to be a denormal -- a damaged document can write one -- makes a dash
  // ratio infinite, which GDI+ refuses; the stroke a document did not write would otherwise be
  // what lands on the page. The item keeps its fill and loses its stroke, which is what the
  // Direct2D renderer does when its own width overflows.
  DisplayList list = canvas();
  PathItem square = filled_rect(10, 10, 90, 90, kGreen);
  square.stroke = kRed;
  square.stroke_width_dip = 1e-39f;
  square.dash = {4.0f, 2.0f};
  list.items.push_back(square);

  const Bitmap bitmap = render(list);

  CHECK_EQ(count_pixels_near(bitmap, 0, 255, 0, kTol), 80 * 80);
  // Not a pixel of the stroke, along an edge or anywhere else.
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 0);
  CHECK(is_white(bitmap, 9, 9));
  CHECK(is_white(bitmap, 91, 91));
}

TEST(gdiplus_alpha_lays_the_colour_down_translucent) {
  // 表34's Alpha is the unit's own opacity: half-alpha red over the white page is pink, not the
  // opaque red the same FillColor draws at Alpha 255.
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, 0x80FF0000u));

  const Bitmap bitmap = render(list);

  CHECK(pixel_is(bitmap.at(30, 30), 255, 128, 128, 3));
  CHECK(is_white(bitmap, 5, 5));
}

TEST(gdiplus_square_cap_extends_past_the_end) {
  // A Square cap adds half the stroke width beyond each end, which a Butt cap does not. The line
  // runs x = 20..80 with a width of 10, so the square reaches x = 15 and the butt x = 20.
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(20, 50.5f, 80);
  line.stroke = kRed;
  line.stroke_width_dip = 10.0f;
  line.cap = ofd::CapStyle::Square;
  list.items.push_back(line);

  const Bitmap bitmap = render(list);

  CHECK(is_ink(bitmap, 16, 50));
  CHECK(is_ink(bitmap, 84, 50));
  CHECK(is_bare(bitmap, 12, 50));
  CHECK(is_bare(bitmap, 88, 50));
}

TEST(gdiplus_dash_offset_starts_the_pattern_later) {
  // DashOffset 10 on a 10-on/10-off pattern begins in the gap: bare to x = 20, painted 20..30.
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  line.dash = {10.0f, 10.0f};
  line.dash_offset_dip = 10.0f;
  list.items.push_back(line);

  const Bitmap bitmap = render(list);

  CHECK(is_bare(bitmap, 12, 50));
  CHECK(is_ink(bitmap, 25, 50));
  CHECK(is_bare(bitmap, 35, 50));
  CHECK(is_ink(bitmap, 45, 50));
}
