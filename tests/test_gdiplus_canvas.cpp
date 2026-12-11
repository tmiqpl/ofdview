// Pixel tests for the GDI+ canvas: what each of its ten primitives puts on the page, read back
// from the GDI+ bitmap it drew into. They are the GDI+ mirror of tests/test_d2d_canvas.cpp -- the
// only tests that see this canvas as a rasteriser does: a clip as ink that is not there, a layer
// as a blend counted once, a glyph at the matrix it was placed with -- and every one of them is a
// shape a page really draws.
//
// The canvas is made over a real Gdiplus::Graphics on a 32bpp premultiplied bitmap, the same kind
// of surface the backend paints its window and its exported pages into.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

#include "ofd_fixture.hpp"
#include "pixel.hpp"
#include "render/canvas.hpp"
#include "render/fonts.hpp"
#include "render/gdiplus/gdiplus_backend.hpp"
#include "render/gdiplus/gdiplus_canvas.hpp"
#include "render/gdiplus/gdiplus_fonts.hpp"
#include "render/gdiplus/gdiplus_images.hpp"
#include "render/images.hpp"
#include "render/render_error.hpp"
#include "test_framework.hpp"

namespace {

using ofd::render::Canvas;
using ofd::render::DecodeOptions;
using ofd::render::FontRequest;
using ofd::render::GdiPlusCanvas;
using ofd::render::GdiPlusFontLibrary;
using ofd::render::GdiPlusImages;
using ofd::render::GlyphPlacement;
using ofd::render::GradientStop;
using ofd::render::Matrix;
using ofd::render::Paint;
using ofd::render::Path;
using ofd::render::Rect;
using ofd::render::Shader;
using ofd::test::Bitmap;

// The page every case draws on: one pixel per DIP, so a point in a call is a pixel to assert on.
constexpr int kWidth = 200;
constexpr int kHeight = 120;

// GDI+ has to be running before a bitmap can be drawn on, and the backend is what starts it for
// the process. A case that draws without one keeps a backend for the whole file.
void ensure_gdiplus() {
  static const ofd::render::GdiPlusBackend backend;
  static_cast<void>(backend);
}

// The pixels of the page a case drew into: rows of blue, green, red, alpha, in the layout
// tests/pixel.hpp reads, so the assertions here are spelled the way the other pixel tests spell
// them.
Bitmap read_back(Gdiplus::Bitmap& page) {
  Gdiplus::Rect whole(0, 0, kWidth, kHeight);
  Gdiplus::BitmapData data{};
  if (page.LockBits(&whole, Gdiplus::ImageLockModeRead, PixelFormat32bppPARGB, &data) !=
      Gdiplus::Ok) {
    throw std::runtime_error("the page bitmap could not be read back");
  }
  Bitmap out;
  out.w = kWidth;
  out.h = kHeight;
  const std::size_t row_bytes = static_cast<std::size_t>(kWidth) * 4u;
  out.px.resize(row_bytes * static_cast<std::size_t>(kHeight));
  const auto* const pixels = static_cast<const std::uint8_t*>(data.Scan0);
  for (int row = 0; row < kHeight; ++row) {
    std::memcpy(out.px.data() + static_cast<std::size_t>(row) * row_bytes,
                pixels + static_cast<std::size_t>(row) * static_cast<std::size_t>(data.Stride),
                row_bytes);
  }
  static_cast<void>(page.UnlockBits(&data));
  return out;
}

// Draws through a real GdiPlusCanvas over a white bitmap and reads the ink back: the same pair the
// backend's export draws a page with, so what a case asserts is what a host would see. The canvas
// is destroyed -- and with it every layer and clip it still held -- before the pixels are read.
template <typename Draw>
Bitmap drawn(Draw&& draw, GdiPlusFontLibrary* fonts = nullptr) {
  ensure_gdiplus();
  Gdiplus::Bitmap page(kWidth, kHeight, PixelFormat32bppPARGB);
  if (page.GetLastStatus() != Gdiplus::Ok) {
    throw std::runtime_error("the page bitmap could not be made");
  }
  {
    Gdiplus::Graphics graphics(&page);
    if (graphics.GetLastStatus() != Gdiplus::Ok) {
      throw std::runtime_error("no graphics over the page bitmap");
    }
    graphics.Clear(Gdiplus::Color(0xFFFFFFFFu));
    GdiPlusCanvas canvas(graphics, fonts);
    draw(canvas);
  }
  return read_back(page);
}

// `opaque_black` is the paint a case fills with when the colour is not its subject.
Paint opaque_black() {
  Paint paint;
  paint.shader.color = 0xFF000000u;
  return paint;
}

// An axis-aligned rectangle as a Path: the one shape every primitive here can be asked for without
// a curve in it.
Path rect_path(float left, float top, float right, float bottom) {
  Path path;
  path.move_to(left, top);
  path.line_to(right, top);
  path.line_to(right, bottom);
  path.line_to(left, bottom);
  path.close();
  return path;
}

// True when the pixel is the white the page was cleared to.
bool is_white(const Bitmap& bitmap, int x, int y) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  if (pixel == nullptr) {
    return false;
  }
  return pixel[0] > 250 && pixel[1] > 250 && pixel[2] > 250;
}

// True when the pixel carries any ink at all: the glyph and ramp cases care that something was
// drawn, not what shade an antialiased edge came out.
bool has_ink(const Bitmap& bitmap, int x, int y) { return !is_white(bitmap, x, y); }

// How many pixels of the given box carry ink, the far corner excluded.
int ink_in(const Bitmap& bitmap, int left, int top, int right, int bottom) {
  int found = 0;
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      if (has_ink(bitmap, x, y)) {
        ++found;
      }
    }
  }
  return found;
}

// The red channel of a pixel, which a grey is the same value in. -1 outside the page.
int grey_of(const Bitmap& bitmap, int x, int y) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  if (pixel == nullptr) {
    return -1;
  }
  return static_cast<int>(pixel[2]);
}

// The blue, green and red channels of a pixel, each within `tolerance` of the colour asked for.
bool matches(const Bitmap& bitmap, int x, int y, int red, int green, int blue, int tolerance = 3) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  if (pixel == nullptr) {
    return false;
  }
  return std::abs(static_cast<int>(pixel[2]) - red) <= tolerance &&
         std::abs(static_cast<int>(pixel[1]) - green) <= tolerance &&
         std::abs(static_cast<int>(pixel[0]) - blue) <= tolerance;
}

// Grey levels a resampled or antialiased edge may differ by. Spelled `close_to` because `near` and
// `far` are the Windows headers' own words, not this file's.
bool close_to(int actual, int expected, int tolerance) {
  return std::abs(actual - expected) <= tolerance;
}

}  // namespace

TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_fills_the_points_it_is_given) {
  const Paint fill = opaque_black();
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.draw_path(rect_path(10.0f, 10.0f, 40.0f, 40.0f), &fill, nullptr);
  });
  // The middle of the rectangle is the colour it was filled with, and the page around it is the
  // white it was cleared to -- the points are the geometry, not a bounding box.
  CHECK(close_to(grey_of(bitmap, 25, 25), 0, 2));
  CHECK(is_white(bitmap, 5, 5));
  CHECK(is_white(bitmap, 45, 45));
}

TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_clips_to_its_region) {
  const Paint fill = opaque_black();
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    // A clip is one more state to save and put back, so the page's caller opens one first.
    canvas.save();
    canvas.clip_path(rect_path(0.0f, 0.0f, 100.0f, 120.0f));
    canvas.draw_path(rect_path(0.0f, 0.0f, 200.0f, 120.0f), &fill, nullptr);
    canvas.restore();
  });
  // The whole page was filled, and only the half the clip names kept any of it.
  CHECK(close_to(grey_of(bitmap, 50, 60), 0, 2));
  CHECK(is_white(bitmap, 150, 60));
}

TEST_REQUIRES_BACKEND(GdiPlus, a_clip_left_open_is_put_back_when_the_canvas_goes) {
  // A page that reached its end between save() and restore() -- or threw partway through -- leaves
  // its clip on the graphics the caller lent, which the next frame draws on. The canvas is gone by
  // then, so it is the destructor that has to put the state back.
  ensure_gdiplus();
  Gdiplus::Bitmap page(kWidth, kHeight, PixelFormat32bppPARGB);
  REQUIRE(page.GetLastStatus() == Gdiplus::Ok);
  Gdiplus::Graphics graphics(&page);
  REQUIRE(graphics.GetLastStatus() == Gdiplus::Ok);
  graphics.Clear(Gdiplus::Color(0xFFFFFFFFu));
  const Paint fill = opaque_black();
  {
    GdiPlusCanvas canvas(graphics, nullptr);
    canvas.save();
    canvas.clip_path(rect_path(0.0f, 0.0f, 100.0f, 120.0f));
  }
  {
    // The next frame draws the same graphics, with a rectangle that crosses where the old clip's
    // edge was; both halves of it must show.
    GdiPlusCanvas canvas(graphics, nullptr);
    canvas.draw_path(rect_path(50.0f, 10.0f, 150.0f, 40.0f), &fill, nullptr);
  }
  const Bitmap bitmap = read_back(page);
  CHECK(close_to(grey_of(bitmap, 75, 25), 0, 2));
  CHECK(close_to(grey_of(bitmap, 125, 25), 0, 2));
}

TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_mirrors_an_image) {
  ensure_gdiplus();
  // A picture is drawn into the box the caller names, under whatever matrix the canvas is holding:
  // a mirror about x = 50 turns the quadrant fixture's red top-left corner into its top-right one,
  // which says the picture went through the concatenated transform rather than being laid down as
  // stored.
  GdiPlusImages images;
  const ofd::render::Image* const picture =
      images.decode("img", ofd::test::encode_png_quadrants_8x8(), DecodeOptions{});
  REQUIRE(picture != nullptr);
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.save();
    canvas.concat(Matrix{-1.0f, 0.0f, 0.0f, 1.0f, 50.0f, 0.0f});
    canvas.draw_image(*picture, Rect{10.0f, 10.0f, 30.0f, 20.0f}, 1.0f);
    canvas.restore();
  });
  // The mirror is about the box's own middle, so the picture still covers 10..40 by 10..30 with
  // its corners swapped left to right.
  CHECK(matches(bitmap, 34, 13, 255, 0, 0));  // top left of the picture, now on the right
  CHECK(matches(bitmap, 16, 13, 0, 255, 0));  // top right of the picture, now on the left
  CHECK(is_white(bitmap, 5, 13));
  CHECK(is_white(bitmap, 45, 13));
  CHECK(is_white(bitmap, 20, 35));
}

TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_layers_a_group_once) {
  const Paint fill = opaque_black();
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.save_layer(0.5f);
    canvas.draw_path(rect_path(10.0f, 10.0f, 60.0f, 60.0f), &fill, nullptr);
    canvas.draw_path(rect_path(40.0f, 10.0f, 90.0f, 60.0f), &fill, nullptr);
    canvas.restore_layer();
  });
  // Black at half alpha over white is 128. The overlap is where the whole group is laid down at
  // that alpha, so it is the same grey: two 50% flows in a row would leave 191 there instead.
  CHECK(close_to(grey_of(bitmap, 20, 20), 128, 3));
  CHECK(close_to(grey_of(bitmap, 50, 20), 128, 3));
  CHECK(close_to(grey_of(bitmap, 80, 20), 128, 3));
}

TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_layers_a_group_under_a_zoomed_matrix) {
  // A group is drawn on a surface of the page's device pixels, so the visible clip is asked for with
  // the page's matrix taken off it: under a zoom of two the answer with the matrix on is half the
  // page, and a surface made from it truncates the group.
  const Paint fill = opaque_black();
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.set_matrix(Matrix{2.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f});
    canvas.save_layer(0.5f);
    canvas.draw_path(rect_path(10.0f, 10.0f, 40.0f, 40.0f), &fill, nullptr);
    canvas.restore_layer();
  });
  // The rect is at 20..80 in device pixels; inside the group it is black at half alpha over the
  // white page, so every channel is ~128.
  CHECK(close_to(grey_of(bitmap, 30, 30), 128, 3));
  CHECK(close_to(grey_of(bitmap, 70, 70), 128, 3));
  // y 60..80 is the band a surface sized by the query under the page matrix cuts off.
  CHECK(close_to(grey_of(bitmap, 50, 75), 128, 3));
  // Outside the doubled box there is only the page. (15,30) sits inside the box an un-doubled
  // matrix would have drawn, so a canvas that ignored the page's matrix would leave ink there; the
  // rest are outside either box.
  CHECK(is_white(bitmap, 15, 30));
  CHECK(is_white(bitmap, 10, 50));
  CHECK(is_white(bitmap, 90, 50));
  CHECK(is_white(bitmap, 50, 95));
}

TEST_REQUIRES_BACKEND(GdiPlus, a_group_keeps_its_origin_across_a_save_and_restore_inside_it) {
  // A group whose visible clip starts away from the page origin is drawn on a surface moved up and
  // left by that corner, so its transform is the page matrix plus the corner's negation. A save and
  // restore inside it puts the matrix back, and that put-back has to keep the shift: the rect at
  // page (50, 50) is drawn after the restore, and with the shift dropped it would land at
  // (100, 100) -- the corner twice over.
  const Paint fill = opaque_black();
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.clip_path(rect_path(50.0f, 50.0f, 150.0f, 120.0f));
    canvas.save_layer(1.0f);
    canvas.save();
    canvas.restore();  // nothing between: the group's surface must come back as it was
    canvas.draw_path(rect_path(50.0f, 50.0f, 70.0f, 70.0f), &fill, nullptr);
    // A clip pushed inside the group starts away from the surface's own origin, so the group opened
    // inside it has a shift of its own to add to the outer one's.
    canvas.save();
    canvas.clip_path(rect_path(60.0f, 60.0f, 140.0f, 110.0f));
    canvas.save_layer(1.0f);
    canvas.draw_path(rect_path(60.0f, 60.0f, 80.0f, 80.0f), &fill, nullptr);
    canvas.restore_layer();
    canvas.restore();
    canvas.restore_layer();
  });
  // Both rects are black at full alpha where the page put them, and the page around them is white.
  // The second box is where a group that dropped its shift would have landed.
  CHECK(close_to(grey_of(bitmap, 65, 65), 0, 2));
  CHECK(ink_in(bitmap, 50, 50, 70, 70) > 350);
  CHECK_EQ(ink_in(bitmap, 100, 100, 120, 120), 0);
  CHECK(is_white(bitmap, 110, 110));
  CHECK(is_white(bitmap, 48, 60));
  CHECK(is_white(bitmap, 72, 55));
  CHECK(is_white(bitmap, 65, 45));
  CHECK(is_white(bitmap, 85, 65));
  CHECK_EQ(ink_in(bitmap, 80, 60, 90, 80), 0);
}

TEST_REQUIRES_BACKEND(GdiPlus, a_nested_group_inside_an_empty_clip_stays_in_its_parent) {
  // A group whose visible clip is empty opens no surface and is a layer the page draws straight
  // through -- but "through" is the group around it, not the page. A is open at half alpha over
  // the page; inside it an empty clip makes B's save_layer open nothing, and the two rects drawn
  // from B must reach A, whose empty clip keeps them out, rather than the page, where they would
  // show outside A's clip and at full opacity. The rect drawn after the clip is popped is A's own
  // ink, at A's alpha.
  const Paint fill = opaque_black();
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.save_layer(0.5f);  // A
    canvas.save();
    canvas.clip_path(rect_path(0.0f, 0.0f, 100.0f, 120.0f));  // A's clip
    canvas.save();
    canvas.clip_path(Path{});  // an empty region, so B below has no surface to open
    canvas.save_layer(0.5f);   // B
    canvas.draw_path(rect_path(10.0f, 10.0f, 30.0f, 30.0f), &fill, nullptr);    // in A's clip
    canvas.draw_path(rect_path(110.0f, 10.0f, 130.0f, 30.0f), &fill, nullptr);  // outside it
    canvas.restore();  // pops B, and puts A's clip back
    canvas.draw_path(rect_path(40.0f, 40.0f, 60.0f, 60.0f), &fill, nullptr);
    canvas.restore();
    canvas.restore_layer();
  });
  // Nothing B drew reached the page: neither the rect inside A's clip nor the one outside it shows.
  // The rect A draws itself is black at half alpha, and the page beyond A's clip carries no ink.
  CHECK(is_white(bitmap, 20, 20));
  CHECK(is_white(bitmap, 120, 20));
  CHECK(close_to(grey_of(bitmap, 50, 50), 128, 3));
  CHECK(is_white(bitmap, 150, 100));
}

TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_places_a_glyph_run) {
  ensure_gdiplus();
  GdiPlusFontLibrary fonts;
  const FontRequest request{"Segoe UI", false, false, 400, false, false};
  const ofd::render::Typeface* const face = fonts.match(request);
  if (face == nullptr || !face->has_glyph('H')) {
    SKIP("Segoe UI is not installed");
  }
  const std::uint16_t glyph = face->glyph_id('H');
  const Paint fill = opaque_black();
  const Bitmap bitmap = drawn(
      [&](Canvas& canvas) {
        // Two glyphs at the pens the placements name, each drawn at the origin of its own matrix: an
        // em of forty DIP puts the cap well above the baseline at y = 30.
        const std::vector<std::uint16_t> glyphs{glyph, glyph};
        const std::vector<GlyphPlacement> placements{
            GlyphPlacement{1.0f, 0.0f, 0.0f, 1.0f, 20.0f, 30.0f},
            GlyphPlacement{1.0f, 0.0f, 0.0f, 1.0f, 100.0f, 30.0f}};
        canvas.draw_glyphs(*face, 40.0f, glyphs, placements, fill);
      },
      &fonts);
  // The first glyph is inside the box its own origin starts, the second is in its own, and neither
  // the margin before the first nor the space between them carries any ink. A run that ignored the
  // placements would put both glyphs at the origin, where none of those holds.
  CHECK(ink_in(bitmap, 18, 0, 80, 34) > 0);
  CHECK(ink_in(bitmap, 100, 0, 150, 34) > 0);
  CHECK_EQ(ink_in(bitmap, 0, 0, 18, 34), 0);
  CHECK_EQ(ink_in(bitmap, 60, 0, 90, 34), 0);
  CHECK_EQ(ink_in(bitmap, 160, 0, kWidth, kHeight), 0);
  CHECK_EQ(ink_in(bitmap, 0, 60, kWidth, kHeight), 0);
}

TEST_REQUIRES_BACKEND(GdiPlus, a_glyph_in_a_shifted_group_lands_where_its_placement_says) {
  // A group whose visible clip starts at (50, 50) is drawn on a surface moved up and left by that
  // corner. draw_glyphs sets each glyph's transform itself rather than going through the page's
  // apply_transform(), so it has to ask for the same shift: the glyph placed at page (60, 60) is
  // inside the group, and read at the surface's own origin it would be blended a corner away, at
  // (110, 110) -- beside where its placement put it. The glyph is a 'g' so that ink falls on both
  // sides of the pen: the body above the baseline, which the clip cuts at y = 50, and the tail
  // below it.
  ensure_gdiplus();
  GdiPlusFontLibrary fonts;
  const FontRequest request{"Segoe UI", false, false, 400, false, false};
  const ofd::render::Typeface* const face = fonts.match(request);
  if (face == nullptr || !face->has_glyph('g')) {
    SKIP("Segoe UI is not installed");
  }
  const std::uint16_t glyph = face->glyph_id('g');
  const Paint fill = opaque_black();
  const Bitmap bitmap = drawn(
      [&](Canvas& canvas) {
        canvas.clip_path(rect_path(50.0f, 50.0f, 150.0f, 120.0f));
        canvas.save_layer(1.0f);
        const std::vector<std::uint16_t> glyphs{glyph};
        const std::vector<GlyphPlacement> placements{
            GlyphPlacement{1.0f, 0.0f, 0.0f, 1.0f, 60.0f, 60.0f}};
        canvas.draw_glyphs(*face, 40.0f, glyphs, placements, fill);
        canvas.restore_layer();
      },
      &fonts);
  // Ink is where the pen says: the body inside the clip above the baseline, the tail below it.
  CHECK(ink_in(bitmap, 60, 50, 90, 60) > 0);
  CHECK(ink_in(bitmap, 60, 60, 90, 90) > 0);
  // And none of it is at the corner away, where a group that dropped its shift would put the same
  // glyph: its body and its tail both land in that box pre-fix, and none of it does now. The page
  // ends at y = 120, so the box stops there rather than at 140.
  CHECK_EQ(ink_in(bitmap, 110, 80, 140, 120), 0);
}

TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_canvas_paints_a_radial_shader) {
  // A concentric radial ramp from black at its centre to white at its circle: GDI+ paints it with a
  // path gradient, which drains from the circle's edge inwards, so the ramp is what says the stops
  // arrived in the order a shader defines them. Outside the circle the last stop is what shows,
  // which is the pad every reader gives a ramp past its end.
  Shader ramp;
  ramp.kind = Shader::Kind::Radial;
  ramp.x0 = 100.0f;
  ramp.y0 = 60.0f;
  ramp.x1 = 100.0f;
  ramp.y1 = 60.0f;
  ramp.r0 = 0.0f;
  ramp.r1 = 40.0f;
  ramp.stops.push_back(GradientStop{0.0f, 0xFF000000u});  // black
  ramp.stops.push_back(GradientStop{1.0f, 0xFFFFFFFFu});  // white
  Paint fill;
  fill.shader = ramp;
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.draw_path(rect_path(0.0f, 0.0f, 200.0f, 120.0f), &fill, nullptr);
  });
  // The middle of the ramp is its first stop, half way out is a colour between the two, the rim
  // carries the last one, and past the circle that colour goes on.
  CHECK(grey_of(bitmap, 100, 60) < 48);
  CHECK(grey_of(bitmap, 120, 60) > 40);
  CHECK(grey_of(bitmap, 120, 60) < 216);
  CHECK(grey_of(bitmap, 138, 60) > 200);
  CHECK(grey_of(bitmap, 160, 60) > 240);
}

// An axial ramp is continued past its ends the way the document asked. `Pad` is what an absent
// `Extend` means: hold the end colours. GDI+'s linear brush is built in WrapModeTile, though, so
// it repeated the whole ramp -- a second copy of the gradient where the last colour belongs.
TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_linear_ramp_is_continued_the_way_the_document_asked) {
  Shader ramp;
  ramp.kind = Shader::Kind::Axial;
  ramp.x0 = 0.0f;
  ramp.y0 = 60.0f;
  ramp.x1 = 100.0f;
  ramp.y1 = 60.0f;
  ramp.stops.push_back(GradientStop{0.0f, 0xFF000000u});  // black
  ramp.stops.push_back(GradientStop{1.0f, 0xFFFFFFFFu});  // white
  ramp.spread = ofd::render::Spread::Pad;
  Paint fill;
  fill.shader = ramp;
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.draw_path(rect_path(0.0f, 0.0f, 200.0f, 120.0f), &fill, nullptr);
  });
  // Left of the axis is the first stop, the axis itself runs between the two, and everything past
  // the last stop is the last stop -- one ramp, not two.
  CHECK(grey_of(bitmap, 10, 60) < 40);
  CHECK(grey_of(bitmap, 50, 60) > 100);
  CHECK(grey_of(bitmap, 50, 60) < 200);
  CHECK(grey_of(bitmap, 150, 60) > 240);
  CHECK(grey_of(bitmap, 190, 60) > 240);
}

TEST(gdiplus_group_surfaces_are_limited_to_known_ink_bounds) {
  ensure_gdiplus();
  Gdiplus::Bitmap page(kWidth, kHeight, PixelFormat32bppPARGB);
  Gdiplus::Graphics graphics(&page);
  GdiPlusCanvas::LayerPool pool;
  {
    GdiPlusCanvas canvas(graphics, nullptr, &pool);
    canvas.save_layer(0.5f, Rect{20.0f, 30.0f, 10.0f, 15.0f});
    const Paint fill = opaque_black();
    canvas.draw_path(rect_path(20.0f, 30.0f, 30.0f, 45.0f), &fill, nullptr);
    canvas.restore_layer();
  }
  REQUIRE(pool.surfaces.size() == 1u);
  CHECK(pool.surfaces[0].width <= 14);
  CHECK(pool.surfaces[0].height <= 19);
}

TEST(gdiplus_group_surface_budget_failure_leaves_the_canvas_usable) {
  ensure_gdiplus();
  Gdiplus::Bitmap page(kWidth, kHeight, PixelFormat32bppPARGB);
  Gdiplus::Graphics graphics(&page);
  GdiPlusCanvas::LayerPool pool;
  pool.byte_budget = 4096;
  GdiPlusCanvas canvas(graphics, nullptr, &pool);
  CHECK(ofd::test::throws<ofd::render::RenderError>([&] { canvas.save_layer(0.5f); }));
  canvas.save_layer(0.5f, Rect{20.0f, 30.0f, 10.0f, 15.0f});
  const Paint fill = opaque_black();
  canvas.draw_path(rect_path(20.0f, 30.0f, 30.0f, 45.0f), &fill, nullptr);
  canvas.restore_layer();
  REQUIRE(pool.surfaces[0].bitmap != nullptr);
}

TEST(gdiplus_group_surfaces_survive_between_canvases) {
  ensure_gdiplus();
  Gdiplus::Bitmap page(kWidth, kHeight, PixelFormat32bppPARGB);
  Gdiplus::Graphics graphics(&page);
  GdiPlusCanvas::LayerPool pool;
  {
    GdiPlusCanvas canvas(graphics, nullptr, &pool);
    canvas.save_layer(0.5f);
    canvas.restore_layer();
  }
  REQUIRE(pool.surfaces.size() == 1u);
  auto* const first = pool.surfaces[0].bitmap.get();
  REQUIRE(first != nullptr);
  {
    GdiPlusCanvas canvas(graphics, nullptr, &pool);
    canvas.save_layer(0.5f);
    canvas.restore_layer();
  }
  CHECK_EQ(pool.surfaces[0].bitmap.get(), first);
}

TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_axial_pad_preserves_exact_end_colours) {
  Shader ramp;
  ramp.kind = Shader::Kind::Axial;
  ramp.x0 = 40.0f;
  ramp.x1 = 160.0f;
  ramp.y0 = ramp.y1 = 60.0f;
  ramp.spread = ofd::render::Spread::Pad;
  ramp.stops = {{0.0f, 0xFF000000u}, {0.0005f, 0xFFFFFFFFu},
                {0.9995f, 0xFFFFFFFFu}, {1.0f, 0xFF000000u}};
  Paint fill;
  fill.shader = ramp;
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.draw_path(rect_path(0.0f, 0.0f, 200.0f, 120.0f), &fill, nullptr);
  });
  CHECK_EQ(grey_of(bitmap, 10, 60), 0);
  CHECK(grey_of(bitmap, 100, 60) > 250);
  CHECK_EQ(grey_of(bitmap, 190, 60), 0);
}

TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_linear_ramp_repeats_when_the_document_asked) {
  Shader ramp;
  ramp.kind = Shader::Kind::Axial;
  ramp.x0 = 0.0f;
  ramp.y0 = 60.0f;
  ramp.x1 = 100.0f;
  ramp.y1 = 60.0f;
  ramp.stops.push_back(GradientStop{0.0f, 0xFF000000u});
  ramp.stops.push_back(GradientStop{1.0f, 0xFFFFFFFFu});
  ramp.spread = ofd::render::Spread::Repeat;
  Paint fill;
  fill.shader = ramp;
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.draw_path(rect_path(0.0f, 0.0f, 200.0f, 120.0f), &fill, nullptr);
  });
  // The ramp starts again: x=150 is the middle of the second copy, x=190 near its end.
  CHECK(grey_of(bitmap, 150, 60) > 90);
  CHECK(grey_of(bitmap, 150, 60) < 170);
  CHECK(grey_of(bitmap, 190, 60) > 200);
}

TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_linear_ramp_reflects_when_the_document_asked) {
  Shader ramp;
  ramp.kind = Shader::Kind::Axial;
  ramp.x0 = 0.0f;
  ramp.y0 = 60.0f;
  ramp.x1 = 100.0f;
  ramp.y1 = 60.0f;
  ramp.stops.push_back(GradientStop{0.0f, 0xFF000000u});
  ramp.stops.push_back(GradientStop{1.0f, 0xFFFFFFFFu});
  ramp.spread = ofd::render::Spread::Reflect;
  Paint fill;
  fill.shader = ramp;
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.draw_path(rect_path(0.0f, 0.0f, 200.0f, 120.0f), &fill, nullptr);
  });
  // The ramp runs backwards past its end: x=150 is the middle of the mirrored copy, x=190 is near
  // the black end -- the case that tells a reflect from a repeat.
  CHECK(grey_of(bitmap, 150, 60) > 90);
  CHECK(grey_of(bitmap, 150, 60) < 170);
  CHECK(grey_of(bitmap, 190, 60) < 60);
}

// A radial ramp that repeats is still a ramp where it repeats: a stroke that crosses the outer
// circle shows the beginning of the ramp again, not the last colour held. GDI+'s path gradient
// has no repeat, so a repeating ramp's stroke is computed like its fill.
TEST_REQUIRES_BACKEND(GdiPlus, a_gdiplus_stroke_folds_a_repeating_radial_ramp) {
  Shader ramp;
  ramp.kind = Shader::Kind::Radial;
  ramp.x0 = 100.0f;
  ramp.y0 = 60.0f;
  ramp.x1 = 100.0f;
  ramp.y1 = 60.0f;
  ramp.r0 = 0.0f;
  ramp.r1 = 10.0f;
  ramp.spread = ofd::render::Spread::Repeat;
  ramp.stops.push_back(GradientStop{0.0f, 0xFF0000FFu});  // blue
  ramp.stops.push_back(GradientStop{1.0f, 0xFFFF0000u});  // red
  Paint stroke;
  stroke.shader = ramp;
  stroke.stroke_width = 10.0f;
  Path line;
  line.move_to(120.0f, 60.0f);
  line.line_to(180.0f, 60.0f);
  const Bitmap bitmap = drawn([&](Canvas& canvas) { canvas.draw_path(line, nullptr, &stroke); });
  // x=150 is fifty units from the centre -- five whole radii -- so the ramp is back at its first
  // stop; x=155 is five and a half radii out, the middle of the repeated ramp.
  const std::uint8_t* const first = bitmap.at(150, 60);
  REQUIRE(first != nullptr);
  CHECK(first[2] < 60);
  CHECK(first[0] > 200);
  const std::uint8_t* const middle = bitmap.at(155, 60);
  REQUIRE(middle != nullptr);
  CHECK(middle[0] > 90);
  CHECK(middle[0] < 170);
  CHECK(middle[2] > 90);
  CHECK(middle[2] < 170);
}
