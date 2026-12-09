// Pixel tests for the Direct2D canvas: what each of its ten primitives puts on the surface, read
// back from a WIC bitmap render target. They are the only tests that see the canvas as a rasteriser
// can -- a clip as ink that is not there, a layer as a blend counted once, a glyph at the matrix it
// was placed with -- and every one of them is a shape a page really draws.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "ofd_fixture.hpp"
#include "pixel.hpp"
#include "render/canvas.hpp"
#include "render/d2d/d2d_canvas.hpp"
#include "render/d2d/d2d_factory.hpp"
#include "render/d2d/d2d_fonts.hpp"
#include "render/d2d/d2d_images.hpp"
#include "render/fonts.hpp"
#include "test_framework.hpp"

namespace {

using ofd::render::Canvas;
using ofd::render::D2dCanvas;
using ofd::render::D2dFontLibrary;
using ofd::render::GlyphPlacement;
using ofd::render::Matrix;
using ofd::render::Paint;
using ofd::render::Path;
using ofd::render::Rect;
using ofd::render::Shader;
using ofd::test::Bitmap;

// The page every case draws on: one pixel per DIP, so a point in a call is a pixel to assert on.
constexpr int kWidth = 200;
constexpr int kHeight = 120;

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

// Draws through a real D2dCanvas over a white WIC target and reads the ink back: the same surface
// pair an exported page is rasterised into, so what a case asserts is what a host would see.
template <typename Draw>
Bitmap drawn(Draw&& draw, ofd::render::D2dFontLibrary* fonts = nullptr,
             ofd::render::D2dImages* images = nullptr) {
  ofd::test::WicTarget target =
      ofd::test::make_wic_target(ofd::test::render_factory(), kWidth, kHeight);
  D2dCanvas canvas(target.get(), ofd::test::render_factory().factory(), fonts, images);
  target.get()->BeginDraw();
  target.get()->Clear(D2D1::ColorF(D2D1::ColorF::White));
  draw(canvas);
  CHECK(SUCCEEDED(target.get()->EndDraw()));
  return ofd::test::read_target(target, kWidth, kHeight);
}

// True when the pixel is the white the target was cleared to.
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

// The blue, green and red channels of a pixel, which a grey is the same value in.
int grey_of(const Bitmap& bitmap, int x, int y) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  if (pixel == nullptr) {
    return -1;
  }
  return static_cast<int>(pixel[2]);
}

// Grey levels a resampled or antialiased edge may differ by. Spelled `close_to` because `near` and
// `far` are the Windows headers' own words, not this file's.
bool close_to(int actual, int expected, int tolerance) {
  return std::abs(actual - expected) <= tolerance;
}

}  // namespace

TEST_REQUIRES_BACKEND(Direct2D, a_filled_path_puts_ink_where_the_points_say) {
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

TEST_REQUIRES_BACKEND(Direct2D, a_clip_path_keeps_ink_outside_its_region) {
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

TEST_REQUIRES_BACKEND(Direct2D, save_and_restore_put_the_matrix_back) {
  const Paint fill = opaque_black();
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    // The page is drawn at twice its size, so where a concatenated transform lands says in which
    // order the two matrices compose: an item moved 30 DIP right of the page's origin and then
    // scaled is at 80..120, where scaling first would put it at 50..90.
    canvas.set_matrix(Matrix{2.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f});
    canvas.save();
    canvas.concat(Matrix{1.0f, 0.0f, 0.0f, 1.0f, 30.0f, 0.0f});
    canvas.draw_path(rect_path(10.0f, 10.0f, 30.0f, 30.0f), &fill, nullptr);
    canvas.restore();
    // The same points again, now that the transform the save() was made under is back.
    canvas.draw_path(rect_path(10.0f, 10.0f, 30.0f, 30.0f), &fill, nullptr);
  });
  // The first rectangle went where the concatenated matrix put it, the second stayed put, and the
  // space between them is where neither of them landed.
  CHECK(close_to(grey_of(bitmap, 100, 40), 0, 2));
  CHECK(close_to(grey_of(bitmap, 30, 50), 0, 2));
  CHECK(is_white(bitmap, 70, 40));
}

TEST_REQUIRES_BACKEND(Direct2D, a_layer_at_half_alpha_blends_once) {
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

TEST_REQUIRES_BACKEND(Direct2D, a_layer_left_open_is_popped_when_the_canvas_goes) {
  // A page that reached its end with a group still open -- or threw partway through one -- leaves a
  // layer on the target's stack. The canvas is gone by the time the caller ends the draw session, so
  // it is the canvas that has to unwind: a layer left behind makes EndDraw answer
  // D2DERR_WRONG_STATE, and every frame after it on a reused target fails too.
  ofd::test::WicTarget target =
      ofd::test::make_wic_target(ofd::test::render_factory(), kWidth, kHeight);
  ID2D1RenderTarget* const surface = target.get();
  const Paint fill = opaque_black();

  {
    D2dCanvas canvas(surface, ofd::test::render_factory().factory(), nullptr, nullptr);
    surface->BeginDraw();
    surface->Clear(D2D1::ColorF(D2D1::ColorF::White));
    canvas.save_layer(0.5f);
    canvas.draw_path(rect_path(10.0f, 10.0f, 40.0f, 40.0f), &fill, nullptr);
  }
  CHECK(SUCCEEDED(surface->EndDraw()));

  // The next frame draws on the same target and lands where its own points say: the first frame's
  // layer is gone, and its ink with it.
  {
    D2dCanvas canvas(surface, ofd::test::render_factory().factory(), nullptr, nullptr);
    surface->BeginDraw();
    surface->Clear(D2D1::ColorF(D2D1::ColorF::White));
    canvas.draw_path(rect_path(100.0f, 10.0f, 130.0f, 40.0f), &fill, nullptr);
    CHECK(SUCCEEDED(surface->EndDraw()));
  }
  const Bitmap bitmap = ofd::test::read_target(target, kWidth, kHeight);
  CHECK(close_to(grey_of(bitmap, 115, 25), 0, 2));
  CHECK(is_white(bitmap, 25, 25));
}

TEST_REQUIRES_BACKEND(Direct2D, a_glyph_run_lands_at_its_placement) {
  D2dFontLibrary fonts;
  const ofd::render::FontRequest request{"Segoe UI", false, false, 400, false, false};
  const ofd::render::Typeface* const face = fonts.match(request);
  if (face == nullptr || !face->has_glyph('H')) {
    SKIP("Segoe UI is not installed");
  }
  const std::uint16_t glyph = face->glyph_id('H');
  const Paint fill = opaque_black();
  const Bitmap bitmap = drawn(
      [&](Canvas& canvas) {
        // One glyph at the pen the placement names, drawn at the origin of its own matrix: an em of
        // forty DIP puts the cap well above the baseline at y = 30.
        const std::vector<std::uint16_t> glyphs{glyph};
        const std::vector<GlyphPlacement> placements{
            GlyphPlacement{1.0f, 0.0f, 0.0f, 1.0f, 20.0f, 30.0f}};
        canvas.draw_glyphs(*face, 40.0f, glyphs, placements, fill);
      },
      &fonts);
  // Ink inside the box the glyph's own origin starts, and none of it on the page beside it.
  CHECK(ink_in(bitmap, 18, 0, 80, 34) > 0);
  CHECK_EQ(ink_in(bitmap, 90, 0, kWidth, kHeight), 0);
  CHECK_EQ(ink_in(bitmap, 0, 60, kWidth, kHeight), 0);
}

TEST_REQUIRES_BACKEND(Direct2D, a_draw_image_puts_the_picture_in_its_destination) {
  // A decoded picture is drawn into the box the caller names and nowhere else: the red 4 x 4
  // fixture stretched over 20 DIP says the picture landed in its destination rather than at the
  // origin or over the whole page. No mask is involved, so this is the plain draw_image path.
  ofd::render::D2dImages images(ofd::test::render_factory());
  const ofd::render::Image* const picture =
      images.decode("img", ofd::test::encode_png_red_4x4(), ofd::render::DecodeOptions{});
  REQUIRE(picture != nullptr);
  const Bitmap bitmap = drawn(
      [&](Canvas& canvas) {
        canvas.draw_image(*picture, Rect{10.0f, 10.0f, 20.0f, 20.0f}, 1.0f);
      },
      nullptr, &images);
  // The middle of the destination is the picture's red, and the page around it is untouched.
  const std::uint8_t* const inside = bitmap.at(20, 20);
  REQUIRE(inside != nullptr);
  CHECK(inside[2] > 200);  // red
  CHECK(inside[1] < 40);   // green
  CHECK(inside[0] < 40);   // blue
  CHECK(is_white(bitmap, 5, 20));
  CHECK(is_white(bitmap, 35, 20));
  CHECK(is_white(bitmap, 20, 35));
}

TEST_REQUIRES_BACKEND(Direct2D, a_gradient_shader_paints_between_its_stops) {
  Shader ramp;
  ramp.kind = Shader::Kind::Axial;
  ramp.x0 = 0.0f;
  ramp.y0 = 60.0f;
  ramp.x1 = 200.0f;
  ramp.y1 = 60.0f;
  ramp.stops.push_back(ofd::render::GradientStop{0.0f, 0xFF000000u});  // black
  ramp.stops.push_back(ofd::render::GradientStop{1.0f, 0xFFFFFFFFu});  // white
  Paint fill;
  fill.shader = ramp;
  const Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.draw_path(rect_path(0.0f, 0.0f, 200.0f, 120.0f), &fill, nullptr);
  });
  // The ramp runs left to right: black at its first stop and white at its last, with the colours
  // between them on the way.
  CHECK(grey_of(bitmap, 5, 60) < 32);
  CHECK(grey_of(bitmap, 195, 60) > 224);
}

TEST_REQUIRES_BACKEND(Direct2D, a_software_ramp_lays_its_colour_down_at_its_alpha) {
  // A focal (eccentric) radial ramp is the one both backends compute in software. Every stop here is
  // the same half-transparent colour, so whatever the sampler answers the pixel must be that colour
  // at 0x80 over white. 0x80C86432 is A=128, R=200, G=100, B=50: at half alpha over white the blue
  // channel is 50*0.502 + 127 = 152. An unmultiplied upload -- which Direct2D reads as already
  // premultiplied -- lays the plain colour down and answers 50 + 127 = 177.
  Shader ramp;
  ramp.kind = Shader::Kind::Radial;
  ramp.x0 = 40.0f;
  ramp.y0 = 60.0f;
  ramp.x1 = 100.0f;
  ramp.y1 = 60.0f;
  ramp.r0 = 10.0f;
  ramp.r1 = 40.0f;
  ramp.stops.push_back(ofd::render::GradientStop{0.0f, 0x80C86432u});
  ramp.stops.push_back(ofd::render::GradientStop{1.0f, 0x80C86432u});
  Paint fill;
  fill.shader = ramp;
  const ofd::test::Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.draw_path(rect_path(30, 30, 130, 90), &fill, nullptr);
  });
  const std::uint8_t* const pixel = bitmap.at(80, 60);
  REQUIRE(pixel != nullptr);
  CHECK(close_to(pixel[0], 152, 2));  // blue
  CHECK(close_to(pixel[1], 177, 2));  // green
  CHECK(close_to(pixel[2], 227, 2));  // red
}

TEST_REQUIRES_BACKEND(Direct2D, a_software_ramp_folds_the_paints_opacity_in) {
  // The same focal ramp at half paint opacity. A bitmap brush has no opacity of its own, so the
  // canvas folds it into the samples -- and the alpha with it. 0x80C86432 premultiplied and halved
  // is A=64, R=50, G=25, B=13; over white that reads 204/216/241. A canvas that leaves the paint's
  // opacity out lays the full-strength picture down and reads 152/177/227 instead.
  Shader ramp;
  ramp.kind = Shader::Kind::Radial;
  ramp.x0 = 40.0f;
  ramp.y0 = 60.0f;
  ramp.x1 = 100.0f;
  ramp.y1 = 60.0f;
  ramp.r0 = 10.0f;
  ramp.r1 = 40.0f;
  ramp.stops.push_back(ofd::render::GradientStop{0.0f, 0x80C86432u});
  ramp.stops.push_back(ofd::render::GradientStop{1.0f, 0x80C86432u});
  Paint fill;
  fill.shader = ramp;
  fill.opacity = 0.5f;
  const ofd::test::Bitmap bitmap = drawn([&](Canvas& canvas) {
    canvas.draw_path(rect_path(30, 30, 130, 90), &fill, nullptr);
  });
  const std::uint8_t* const pixel = bitmap.at(80, 60);
  REQUIRE(pixel != nullptr);
  CHECK(close_to(pixel[0], 204, 2));  // blue
  CHECK(close_to(pixel[1], 216, 2));  // green
  CHECK(close_to(pixel[2], 241, 2));  // red
}

// The GDI+ stroke case's mirror: a repeating radial ramp continues past its outer circle on both
// backends, so a stroke can cross it without the two disagreeing.
TEST_REQUIRES_BACKEND(Direct2D, a_d2d_stroke_folds_a_repeating_radial_ramp) {
  Shader ramp;
  ramp.kind = Shader::Kind::Radial;
  ramp.x0 = 100.0f;
  ramp.y0 = 60.0f;
  ramp.x1 = 100.0f;
  ramp.y1 = 60.0f;
  ramp.r0 = 0.0f;
  ramp.r1 = 10.0f;
  ramp.spread = ofd::render::Spread::Repeat;
  ramp.stops.push_back(ofd::render::GradientStop{0.0f, 0xFF0000FFu});  // blue
  ramp.stops.push_back(ofd::render::GradientStop{1.0f, 0xFFFF0000u});  // red
  Paint stroke;
  stroke.shader = ramp;
  stroke.stroke_width = 10.0f;
  Path line;
  line.move_to(120.0f, 60.0f);
  line.line_to(180.0f, 60.0f);
  const Bitmap bitmap = drawn([&](Canvas& canvas) { canvas.draw_path(line, nullptr, &stroke); });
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
