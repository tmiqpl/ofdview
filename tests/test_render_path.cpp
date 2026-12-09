// Pixel tests for the path and clip half of the Direct2D renderer. Every test renders a
// display list built by hand into an offscreen bitmap and then looks at the pixels, so the
// assertions describe what a reader of the page sees rather than which Direct2D call ran.

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <vector>

#include <wrl/client.h>

#include "ofd/display_list.hpp"
#include "ofd/layout.hpp"
#include "ofd/schema/page.hpp"
#include "layout_helpers.hpp"
#include "ofd_fixture.hpp"
#include "ofd/paint_page.hpp"
#include "pixel.hpp"
#include "render/d2d/d2d_canvas.hpp"
#include "render/d2d/d2d_device.hpp"
#include "render/d2d/d2d_factory.hpp"
#include "render/d2d/d2d_fonts.hpp"
#include "render/d2d/d2d_images.hpp"
#include "render/render_error.hpp"
#include "test_framework.hpp"

namespace {

using ofd::ClipItem;
using ofd::ClipPopItem;
using ofd::DisplayList;
using ofd::PathItem;
using ofd::PathSeg;
using ofd::test::Bitmap;
using ofd::test::count_pixels_near;
using ofd::test::render_display_list;

// 0xAARRGGBB, opaque red.
constexpr std::uint32_t kRed = 0xFFFF0000;

// Tolerance of the whole harness: one channel step of coverage differences would be noise,
// anything above two is a real difference in geometry.
constexpr int kTol = 2;

DisplayList canvas(float width_dip = 100.0f, float height_dip = 100.0f) {
  DisplayList list;
  list.width_dip = width_dip;
  list.height_dip = height_dip;
  return list;
}

// An axis-aligned rectangle as one closed subpath: move, three lines, close.
// One library for the whole run: a text clip is shaped with it, and building one per test would
// re-read the system font collection every time.
ofd::render::D2dFontLibrary& fonts() {
  static ofd::render::D2dFontLibrary library;
  return library;
}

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

bool pixel_near(const Bitmap& b, int x, int y, int r, int g, int bl) {
  const std::uint8_t* p = b.at(x, y);
  if (p == nullptr) {
    return false;
  }
  return std::abs(static_cast<int>(p[2]) - r) <= kTol &&
         std::abs(static_cast<int>(p[1]) - g) <= kTol &&
         std::abs(static_cast<int>(p[0]) - bl) <= kTol;
}

bool is_red(const Bitmap& b, int x, int y) { return pixel_near(b, x, y, 255, 0, 0); }
bool is_white(const Bitmap& b, int x, int y) { return pixel_near(b, x, y, 255, 255, 255); }

// Bounding box of the pixels close to the given colour; `empty` when the canvas holds no
// such pixel at all.
struct Bounds {
  int left{0};
  int top{0};
  int right{-1};
  int bottom{-1};
  bool empty() const { return right < left || bottom < top; }
  int width() const { return right - left + 1; }
  int height() const { return bottom - top + 1; }
};

Bounds bounds_of(const Bitmap& b, int r, int g, int bl) {
  Bounds box;
  for (int y = 0; y < b.h; ++y) {
    for (int x = 0; x < b.w; ++x) {
      if (!pixel_near(b, x, y, r, g, bl)) {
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

// A factory is a device-independent resource: two of them are two objects, and neither needs a
// Direct3D device behind it.
TEST_REQUIRES_BACKEND(Direct2D, render_factory_creates) {
  ofd::render::D2dFactory first = ofd::render::D2dFactory::create();
  CHECK(first.factory() != nullptr);
  CHECK(first.wic() != nullptr);
  ofd::render::D2dFactory second = ofd::render::D2dFactory::create();
  CHECK(second.factory() != nullptr);
  CHECK(second.factory() != first.factory());
}

// The canvas draws through a factory and a target: nothing between it and the page is a
// device, so it can draw on a window surface and on an exported bitmap alike.
TEST_REQUIRES_BACKEND(Direct2D, render_draws_with_a_factory_alone) {
  ofd::render::D2dFactory factory = ofd::render::D2dFactory::create();
  ofd::render::D2dFontLibrary fonts;
  ofd::render::D2dImages images(factory);
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));
  ofd::test::WicTarget target = ofd::test::make_wic_target(factory, 100, 100);
  REQUIRE(target.get() != nullptr);
  target.get()->BeginDraw();
  {
    ofd::render::D2dCanvas canvas(target.get(), factory.factory(), &fonts, &images);
    ofd::render::D2dDevice device(canvas, fonts, images, 1.0f);
    ofd::paint_page(list, device, ofd::PagePlacement{&list, 0.0f, 0.0f, 1.0f});
  }
  REQUIRE(SUCCEEDED(target.get()->EndDraw()));
}

TEST_REQUIRES_BACKEND(Direct2D, render_null_target_throws_render_error) {
  // A canvas without a target is a device that cannot draw at all, which is the one thing a canvas
  // constructor refuses rather than asking every draw call to check.
  ofd::render::D2dFactory factory = ofd::render::D2dFactory::create();
  bool thrown = false;
  try {
    const ofd::render::D2dCanvas canvas(nullptr, factory.factory(), nullptr, nullptr);
    static_cast<void>(canvas);
  } catch (const ofd::render::RenderError&) {
    thrown = true;
  }
  CHECK(thrown);
}

TEST_REQUIRES_BACKEND(Direct2D, render_filled_rect_center_pixel) {
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK_EQ(bitmap.w, 100);
  CHECK_EQ(bitmap.h, 100);
  CHECK(is_red(bitmap, 30, 30));
  CHECK(is_red(bitmap, 10, 10));
  CHECK(is_red(bitmap, 49, 49));
  CHECK(is_white(bitmap, 5, 5));
  CHECK(is_white(bitmap, 50, 50));
  CHECK(is_white(bitmap, 80, 80));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST_REQUIRES_BACKEND(Direct2D, render_outside_clip_is_white) {
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(is_red(bitmap, 40, 40));
  CHECK(is_red(bitmap, 20, 20));
  CHECK(is_white(bitmap, 10, 10));
  CHECK(is_white(bitmap, 40, 10));
  CHECK(is_white(bitmap, 90, 90));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);

  // The mask is in page DIP like everything else, so it scales with the canvas.
  const Bitmap doubled = render_display_list(list, 2.0f);
  CHECK_EQ(count_pixels_near(doubled, 255, 0, 0, kTol), 80 * 80);
}

TEST_REQUIRES_BACKEND(Direct2D, render_stroke_width_one_pixel_line) {
  DisplayList list = canvas();
  PathItem line;
  // Half-pixel centre so a one-DIP stroke covers exactly one row of pixels.
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(is_red(bitmap, 50, 50));
  CHECK(is_white(bitmap, 50, 49));
  CHECK(is_white(bitmap, 50, 51));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 80);
}

TEST_REQUIRES_BACKEND(Direct2D, render_even_odd_fill_rule) {
  // One path with two clockwise subpaths: nonzero winds up solid, alternate leaves the
  // middle of the inner rectangle empty.
  PathItem path;
  path.segs = rect_segs(10, 10, 90, 90);
  const std::vector<PathSeg> inner = rect_segs(30, 30, 70, 70);
  path.segs.insert(path.segs.end(), inner.begin(), inner.end());
  path.fill = kRed;

  DisplayList winding = canvas();
  winding.items.push_back(path);
  const Bitmap filled = render_display_list(winding, 1.0f);
  CHECK(is_red(filled, 50, 50));

  DisplayList alternate = canvas();
  path.even_odd = true;
  alternate.items.push_back(path);
  const Bitmap holed = render_display_list(alternate, 1.0f);
  CHECK(is_white(holed, 50, 50));
  CHECK(is_red(holed, 20, 50));
  CHECK(is_white(holed, 5, 50));
}

TEST_REQUIRES_BACKEND(Direct2D, render_dash_pattern_produces_gaps) {
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  line.dash = {4.0f, 4.0f};
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  // Walk the line and count how often it flips between painted and bare. Four on, four off
  // over the eighty pixels from x=10 to x=89 is ten dashes, and so nineteen flips.
  bool previous = is_red(bitmap, 10, 50);
  CHECK(previous);
  int flips = 0;
  for (int x = 11; x < 90; ++x) {
    const bool painted = is_red(bitmap, x, 50);
    if (painted != previous) {
      ++flips;
      previous = painted;
    }
  }
  CHECK_EQ(flips, 19);
  CHECK(is_white(bitmap, 14, 50));
  CHECK(is_red(bitmap, 18, 50));
  CHECK(is_white(bitmap, 86, 50));
}

TEST_REQUIRES_BACKEND(Direct2D, render_path_ctm_scales_dash_lengths) {
  // The CTM scales the dash lengths with the geometry: the same one-DIP 4-on/4-off line
  // under a 2x CTM has to show eight painted and eight bare DIP per period, not four.
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(5, 25.5f, 45);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  line.dash = {4.0f, 4.0f};
  line.transform[0] = 2.0f;
  line.transform[3] = 2.0f;
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  // The CTM puts the line at x=10..89 on rows 50 and 51; eight DIP of dash from x=10 to
  // x=17, eight DIP of gap from x=18 to x=25.
  CHECK(is_red(bitmap, 14, 51));
  CHECK(is_white(bitmap, 22, 51));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 80);

  // Five 16-DIP periods over the eighty-pixel line flip nine times; the unscaled pattern
  // would flip nineteen.
  bool previous = is_red(bitmap, 10, 51);
  CHECK(previous);
  int flips = 0;
  for (int x = 11; x < 90; ++x) {
    const bool painted = is_red(bitmap, x, 51);
    if (painted != previous) {
      ++flips;
      previous = painted;
    }
  }
  CHECK_EQ(flips, 9);
}

TEST_REQUIRES_BACKEND(Direct2D, render_odd_dash_array_repeats_the_whole_array) {
  // A three-length dash list alternates dash and gap, so the whole array repeating is what makes
  // the picture: on 4, off 2, on 1, off 4, on 2, off 1 -- the array's seven DIP -- and then from
  // the top again. That is how SVG, PDF and OFD read the list; pairing the dangling length with
  // a copy of itself would paint on 4, off 2, on 1, off 1 instead, a period of eight and the
  // wrong picture. Direct2D wants an even array, so the array is appended to itself here, which
  // is also why the seven-DIP cycle alternates and the picture repeats every fourteen.
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  line.dash = {4.0f, 2.0f, 1.0f};
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  // The line starts at x = 10 with a four-DIP dash.
  CHECK(is_red(bitmap, 12, 50));
  CHECK(is_white(bitmap, 14, 50));
  CHECK(is_red(bitmap, 16, 50));
  CHECK(is_white(bitmap, 17, 50));
  CHECK(is_red(bitmap, 21, 50));
  CHECK(is_white(bitmap, 23, 50));
  // Seven DIP on, the array is back at its first length, and that length is a dash again.
  CHECK(is_red(bitmap, 24, 50));
  CHECK(is_white(bitmap, 28, 50));
  CHECK(is_red(bitmap, 30, 50));
  CHECK(is_white(bitmap, 31, 50));
  CHECK(is_red(bitmap, 35, 50));
  CHECK(is_white(bitmap, 37, 50));

  // The same point of the picture, fourteen DIP later, is the same picture, all the way along.
  for (int x = 10; x + 14 < 90; ++x) {
    CHECK_EQ(is_red(bitmap, x, 50), is_red(bitmap, x + 14, 50));
  }

  // Six transitions per fourteen DIP from x = 10 to 89, which is 33; the duplicate-last-entry
  // convention gives 39, so this is what tells the two apart.
  bool previous = is_red(bitmap, 10, 50);
  CHECK(previous);
  int flips = 0;
  for (int x = 11; x < 90; ++x) {
    const bool painted = is_red(bitmap, x, 50);
    if (painted != previous) {
      ++flips;
      previous = painted;
    }
  }
  CHECK_EQ(flips, 33);
}

TEST_REQUIRES_BACKEND(Direct2D, render_one_component_fill_is_gray) {
  // OFD writes a gray colour as one component; the content layer reads it as Gray and the layout
  // packs it with the component on all three channels, so the page shows mid-grey ink. Reading
  // the single number as an RGB triple would leave every channel at 0 and paint opaque black.
  pugi::xml_document doc;
  const pugi::xml_node root = ofd::test::parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\" FillColor=\"0.5\" "
      "Data=\"M 10 10 L 90 10 L 90 90 L 10 90 Z\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::schema::Page content = ofd::schema::parse_page(root);
  ofd::LayoutInput in;
  in.content = &content;
  const DisplayList list = test::without_page_clip(ofd::layout_page(in));

  const Bitmap bitmap = render_display_list(list, 1.0f);
  // The path's coordinates are millimetres, so the rectangle is 28 to 255 DIP on both axes.
  CHECK(pixel_near(bitmap, 50, 50, 128, 128, 128));
  CHECK(pixel_near(bitmap, 200, 240, 128, 128, 128));
  // And the page really carries that ink rather than a blank canvas.
  CHECK(count_pixels_near(bitmap, 128, 128, 128, kTol) > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, render_non_finite_ctm_paints_nothing) {
  // A CTM that is not finite cannot place the path anywhere, so the item is dropped just
  // like one with a non-finite coordinate -- no NaN reaches the rasteriser. Every slot of
  // the SVG matrix, with both ways a value stops being finite.
  for (const float bad : {std::numeric_limits<float>::quiet_NaN(),
                          std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity()}) {
    for (int slot = 0; slot < 6; ++slot) {
      DisplayList list = canvas();
      PathItem path = filled_rect(5, 5, 25, 25, kRed);
      path.transform[slot] = bad;
      list.items.push_back(path);

      const Bitmap bitmap = render_display_list(list, 1.0f);

      CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 0);
      CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
    }
  }
}

TEST_REQUIRES_BACKEND(Direct2D, render_clip_areas_are_a_union) {
  // 8.4: "最终的裁剪范围是各个分路径的并集" -- the areas of one clip add up. Two rectangles that
  // overlap therefore cover the whole span, where even-odd would punch the overlap out, and two
  // nested clips would keep only what they share.
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 80);
  for (const PathSeg& seg : rect_segs(40, 20, 80, 80)) {
    clip.segs.push_back(seg);
  }
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(is_red(bitmap, 30, 50));
  CHECK(is_red(bitmap, 50, 50));  // the overlap, which an even-odd region would leave bare
  CHECK(is_red(bitmap, 70, 50));
  CHECK(is_white(bitmap, 10, 50));
  CHECK(is_white(bitmap, 90, 50));
}

TEST_REQUIRES_BACKEND(Direct2D, render_clip_cuts_to_the_glyphs_of_a_text_area) {
  // 8.4 and 表 33: an area may be a text object, and the region is the outline of its glyphs. A
  // rectangle clipped to one capital keeps the ink the letter covers and nothing else.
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

  const Bitmap bitmap = render_display_list(list, 1.0f, &fonts());

  // A bar of ink where the letter is, and bare paper around it: a clip that ignored the text, or
  // one that clipped everything away, both fail these.
  CHECK(is_red(bitmap, 40, 50));
  CHECK(is_white(bitmap, 5, 50));
  CHECK(is_white(bitmap, 150, 50));
  CHECK(is_white(bitmap, 40, 5));
}

TEST_REQUIRES_BACKEND(Direct2D, render_empty_clip_masks_everything) {
  // A clip with no geometry is a boundary nothing can be inside: it masks the whole page
  // out instead of turning into an unmasked layer that shows everything.
  DisplayList list = canvas();
  list.items.push_back(ClipItem{});
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 0);
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
}

TEST_REQUIRES_BACKEND(Direct2D, render_non_finite_clip_masks_everything) {
  // A clip no rasteriser can trust must never reveal content outside it, so an unrepairable
  // one masks everything out as well.
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  clip.segs[1].x[0] = std::numeric_limits<float>::quiet_NaN();
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 0);
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
}

TEST_REQUIRES_BACKEND(Direct2D, render_scale_2x_doubles_geometry) {
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap one = render_display_list(list, 1.0f);
  const Bitmap two = render_display_list(list, 2.0f);

  CHECK_EQ(two.w, 200);
  CHECK_EQ(two.h, 200);

  const Bounds unit_scale = bounds_of(one, 255, 0, 0);
  const Bounds doubled = bounds_of(two, 255, 0, 0);
  REQUIRE(!unit_scale.empty());
  REQUIRE(!doubled.empty());
  CHECK(std::abs(unit_scale.width() - 40) <= kTol);
  CHECK(std::abs(doubled.width() - 80) <= kTol);
  CHECK(std::abs(doubled.width() - 2 * unit_scale.width()) <= kTol);
  CHECK(std::abs(doubled.left - 2 * unit_scale.left) <= kTol);
  CHECK(std::abs(doubled.top - 2 * unit_scale.top) <= kTol);
}

TEST_REQUIRES_BACKEND(Direct2D, render_empty_display_list_is_blank) {
  const Bitmap bitmap = render_display_list(canvas(), 1.0f);

  CHECK_EQ(bitmap.w, 100);
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
}

TEST_REQUIRES_BACKEND(Direct2D, render_path_ctm_scales_geometry) {
  DisplayList list = canvas();
  PathItem path = filled_rect(5, 5, 25, 25, kRed);
  path.transform[0] = 2.0f;
  path.transform[3] = 2.0f;
  list.items.push_back(path);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  const Bounds box = bounds_of(bitmap, 255, 0, 0);
  REQUIRE(!box.empty());
  CHECK(std::abs(box.left - 10) <= kTol);
  CHECK(std::abs(box.top - 10) <= kTol);
  CHECK(std::abs(box.width() - 40) <= kTol);
  CHECK(is_red(bitmap, 30, 30));
  CHECK(is_white(bitmap, 5, 5));
}

TEST_REQUIRES_BACKEND(Direct2D, render_path_ctm_scales_stroke_width) {
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(5, 25, 35);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  // Doubling the CTM doubles the stroke width with the geometry, so the one-DIP line
  // becomes two rows of pixels across sixty columns.
  line.transform[0] = 2.0f;
  line.transform[3] = 2.0f;
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  const Bounds box = bounds_of(bitmap, 255, 0, 0);
  REQUIRE(!box.empty());
  CHECK(std::abs(box.height() - 2) <= kTol);
  CHECK(std::abs(box.left - 10) <= kTol);
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 60 * 2);
}

TEST_REQUIRES_BACKEND(Direct2D, render_clip_pop_without_push_is_ignored) {
  DisplayList list = canvas();
  list.items.push_back(ClipPopItem{});
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(is_red(bitmap, 30, 30));
  CHECK(is_white(bitmap, 5, 5));
}

TEST_REQUIRES_BACKEND(Direct2D, render_unclosed_clip_is_popped_at_end) {
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  // No ClipPopItem: the layer still has to be popped, or EndDraw fails and the canvas is
  // left half drawn.

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(is_red(bitmap, 40, 40));
  CHECK(is_white(bitmap, 10, 10));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST_REQUIRES_BACKEND(Direct2D, render_draw_moves_the_page_to_its_placement) {
  // A frame paints one page after another by placing each one down the client, and the placement's
  // offset is the only thing that separates them: the page has to arrive where the caller pointed
  // it -- moved down by exactly the offset, and otherwise the page it was.
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap offset = render_display_list(list, 1.0f, nullptr, nullptr, 20.0f);

  const Bounds box = bounds_of(offset, 255, 0, 0);
  REQUIRE(!box.empty());
  // Moved down by exactly the offset, and nothing else about the page changed.
  CHECK(std::abs(box.top - 30) <= 1);
  CHECK(std::abs(box.bottom - 69) <= 1);
  CHECK(std::abs(box.left - 10) <= kTol);
  CHECK(std::abs(box.width() - 40) <= kTol);
  CHECK(std::abs(box.height() - 40) <= kTol);
  CHECK(is_white(offset, 30, 15));
}

TEST_REQUIRES_BACKEND(Direct2D, render_alpha_paints_the_colour_translucent) {
  // 表34's Alpha is the unit's own opacity: half-alpha red over the white page is pink.
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, 0x80FF0000u));

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(pixel_near(bitmap, 30, 30, 255, 128, 128));
  CHECK(is_white(bitmap, 5, 5));
}

TEST_REQUIRES_BACKEND(Direct2D, render_square_cap_extends_past_the_end) {
  // A Square cap adds half the stroke width beyond each end; a Butt cap stops at the endpoint.
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(20, 50.5f, 80);
  line.stroke = kRed;
  line.stroke_width_dip = 10.0f;
  line.cap = ofd::CapStyle::Square;
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(pixel_near(bitmap, 16, 50, 255, 0, 0));
  CHECK(pixel_near(bitmap, 84, 50, 255, 0, 0));
  CHECK(is_white(bitmap, 12, 50));
  CHECK(is_white(bitmap, 88, 50));
}

TEST_REQUIRES_BACKEND(Direct2D, render_dash_offset_starts_the_pattern_later) {
  // DashOffset 10 on a 10-on/10-off pattern begins in the gap: bare to x = 20, painted 20..30.
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  line.dash = {10.0f, 10.0f};
  line.dash_offset_dip = 10.0f;
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(is_white(bitmap, 12, 50));
  CHECK(pixel_near(bitmap, 25, 50, 255, 0, 0));
  CHECK(is_white(bitmap, 35, 50));
  CHECK(pixel_near(bitmap, 45, 50, 255, 0, 0));
}
