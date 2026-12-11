// Tests for the software radial ramp: the cone a PDF, SVG or Direct2D reader solves between two
// circles, which is what GDI+ has no brush for. The numbers are the ones a document writes, so the
// cases are the shapes it can write: concentric circles, an inner circle that is small and offset,
// and one that is not inside the outer one at all.

#include <cmath>
#include <cstdint>

#include "render/canvas.hpp"
#include "render/gradient_raster.hpp"
#include "test_framework.hpp"

namespace {

using ofd::render::radial_position;
using ofd::render::ramp_colour;
using ofd::render::Shader;

// One ramp with two stops: the first at 0, the last at 1.
Shader ramp_of(float x0, float y0, float r0, float x1, float y1, float r1) {
  Shader ramp;
  ramp.kind = Shader::Kind::Radial;
  ramp.x0 = x0;
  ramp.y0 = y0;
  ramp.r0 = r0;
  ramp.x1 = x1;
  ramp.y1 = y1;
  ramp.r1 = r1;
  ramp.stops.push_back(ofd::render::GradientStop{0.0f, 0xFF0000FFu});  // blue
  ramp.stops.push_back(ofd::render::GradientStop{1.0f, 0xFFFF0000u});  // red
  return ramp;
}

bool near(float actual, float expected, float tolerance) {
  return std::fabs(static_cast<double>(actual) - static_cast<double>(expected)) <= tolerance;
}

}  // namespace

TEST(radial_ramp_starts_at_the_inner_circle_and_ends_at_the_outer) {
  // The ramp of a document: from a circle of radius one at (12, 12) to one of radius forty-six at
  // (60, 60), in millimetres. The point on the first circle is the first stop, the point on the
  // second the last, and the outside of the second the last one again -- "pad".
  const Shader ramp = ramp_of(12.0f, 12.0f, 1.0f, 60.0f, 60.0f, 46.0f);

  // On the inner circle, on the ray away from the outer one.
  CHECK(near(radial_position(ramp, 12.0f - 0.7071f, 12.0f - 0.7071f), 0.0f, 0.03f));
  // On the outer circle: (60, 60) plus forty-six millimetres along the diagonal.
  const float kOnOuter = 46.0f * 0.7071f;
  CHECK(near(radial_position(ramp, 60.0f + kOnOuter, 60.0f + kOnOuter), 1.0f, 0.03f));
  // Well outside it.
  CHECK(near(radial_position(ramp, 200.0f, 200.0f), 1.0f, 0.03f));
  // Well behind the inner circle, where the cone has no circle through the point: the first stop.
  CHECK(near(radial_position(ramp, -500.0f, -500.0f), 0.0f, 0.03f));
}

TEST(radial_ramp_between_concentric_circles_is_the_distance_scaled) {
  // Circles that share a centre degenerate to the plain radial ramp a reader would draw anyway: the
  // position is how far out the point is, between the two radii.
  const Shader ramp = ramp_of(50.0f, 50.0f, 10.0f, 50.0f, 50.0f, 50.0f);
  CHECK(near(radial_position(ramp, 50.0f, 50.0f), 0.0f, 0.01f));
  CHECK(near(radial_position(ramp, 80.0f, 50.0f), 0.5f, 0.01f));
  CHECK(near(radial_position(ramp, 50.0f, 100.0f), 1.0f, 0.01f));
  CHECK(near(radial_position(ramp, 50.0f, 140.0f), 1.0f, 0.01f));
}

TEST(radial_ramp_colour_interpolates_its_stops) {
  Shader ramp = ramp_of(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 10.0f);
  ramp.stops.clear();
  ramp.stops.push_back(ofd::render::GradientStop{0.0f, 0xFF0000FFu});  // blue
  ramp.stops.push_back(ofd::render::GradientStop{0.5f, 0xFF00FF00u});  // green
  ramp.stops.push_back(ofd::render::GradientStop{1.0f, 0xFFFF0000u});  // red
  CHECK_EQ(ramp_colour(ramp, 0.0f), 0xFF0000FFu);
  CHECK_EQ(ramp_colour(ramp, 0.5f), 0xFF00FF00u);
  CHECK_EQ(ramp_colour(ramp, 1.0f), 0xFFFF0000u);
  CHECK_EQ(ramp_colour(ramp, 0.25f), 0xFF008080u);
  // Outside the two ends the end colours hold, which is the pad every rasteriser draws.
  CHECK_EQ(ramp_colour(ramp, -1.0f), 0xFF0000FFu);
  CHECK_EQ(ramp_colour(ramp, 2.0f), 0xFFFF0000u);
}

TEST(rasterise_ramp_samples_its_bounds_at_the_scale_it_is_given) {
  Shader ramp;
  ramp.kind = Shader::Kind::Radial;
  ramp.x0 = 10.0f;
  ramp.y0 = 5.0f;
  ramp.x1 = 10.0f;
  ramp.y1 = 5.0f;
  ramp.r0 = 0.0f;
  ramp.r1 = 2.0f;
  ramp.stops.push_back(ofd::render::GradientStop{0.0f, 0xFF000000u});
  ramp.stops.push_back(ofd::render::GradientStop{1.0f, 0xFFFFFFFFu});

  const ofd::render::RampBounds bounds{10.0f, 5.0f, 40.0f, 20.0f};
  int width = 0;
  int height = 0;
  std::vector<std::uint32_t> pixels;
  REQUIRE(ofd::render::rasterise_ramp(ramp, bounds, 2.0f, width, height, pixels));
  CHECK_EQ(width, 80);
  CHECK_EQ(height, 40);
  REQUIRE(pixels.size() == 3200u);
  // The first sample is the ramp at the centre of the first source pixel, (10.25, 5.25) in the
  // page: 0.354 from the centre of a circle of radius two, so a dark grey. A sample that lost the
  // bounds' origin would fall outside the circle and pad to white instead.
  CHECK_EQ(pixels.front(),
           ofd::render::ramp_colour(ramp, ofd::render::radial_position(ramp, 10.25f, 5.25f)));

  // A ramp wider than the cap is sampled at the cap, so a wrongly written boundary cannot cost a
  // gigabyte of pixels. Both sides are pinned: 4000 DIP at 0.512 pixels per DIP is the 2048 cap
  // across and six pixels down, where sampling the 8 asked for would make it eighty.
  const ofd::render::RampBounds wide{0.0f, 0.0f, 4000.0f, 10.0f};
  REQUIRE(ofd::render::rasterise_ramp(ramp, wide, 8.0f, width, height, pixels));
  CHECK_EQ(width, ofd::render::kMaxSideRamp);
  CHECK_EQ(height, 6);

  const ofd::render::RampBounds empty{0.0f, 0.0f, 0.0f, 20.0f};
  CHECK(!ofd::render::rasterise_ramp(ramp, empty, 2.0f, width, height, pixels));
}

TEST(premultiplied_folds_the_colour_alpha_and_the_paint_opacity) {
  using ofd::render::premultiplied;
  // 0x80C86432 is A=128, R=200, G=100, B=50. Half alpha over its own colour is 100/50/25, and the
  // alpha channel is what it was: the word a premultiplied rasteriser blends.
  CHECK_EQ(premultiplied(0x80C86432u), 0x80643219u);
  // The paint's own opacity scales the alpha too, because a bitmap brush has no opacity of its own.
  CHECK_EQ(premultiplied(0x80C86432u, 0.5f), 0x4032190Du);
  // Nothing there is nothing to lay down, and an opaque colour at full paint opacity is itself.
  CHECK_EQ(premultiplied(0x00C86432u), 0x00000000u);
  CHECK_EQ(premultiplied(0xFFC86432u), 0xFFC86432u);
  // A value no rasteriser should see is full opacity, as the seam's other clamps read it.
  CHECK_EQ(premultiplied(0xFFC86432u, std::nanf("")), 0xFFC86432u);
}

// A ramp's spread says what happens past its two ends: pad holds the end colours, repeat starts
// the ramp again, reflect runs it backwards. The reader paints all three; the software ramp is
// what a reader with no native brush uses, so it has to fold the parameter the same way a native
// brush does.
TEST(a_radial_ramp_repeats_past_its_outer_circle) {
  Shader ramp = ramp_of(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 10.0f);
  ramp.spread = ofd::render::Spread::Repeat;
  // The point is a quarter of a radius past the outer circle: the ramp starts again.
  CHECK(near(radial_position(ramp, 12.5f, 0.0f), 0.25f, 1e-4f));
  CHECK(near(radial_position(ramp, 17.5f, 0.0f), 0.75f, 1e-4f));
}

TEST(a_radial_ramp_reflects_past_its_outer_circle) {
  Shader ramp = ramp_of(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 10.0f);
  ramp.spread = ofd::render::Spread::Reflect;
  // A quarter past the end comes back a quarter from the end; three quarters past is a quarter
  // from the start.
  CHECK(near(radial_position(ramp, 12.5f, 0.0f), 0.75f, 1e-4f));
  CHECK(near(radial_position(ramp, 17.5f, 0.0f), 0.25f, 1e-4f));
}

TEST(an_offset_radial_ramp_uses_the_nonnegative_radius_branch) {
  Shader ramp = ramp_of(0.0f, 0.0f, 0.0f, 5.0f, 0.0f, 10.0f);
  // At x=-9, the circle with t=1.8 has centre 9 and radius 18. The other root has negative radius.
  ramp.spread = ofd::render::Spread::Repeat;
  CHECK(near(radial_position(ramp, -9.0f, 0.0f), 0.8f, 1e-4f));
  ramp.spread = ofd::render::Spread::Reflect;
  CHECK(near(radial_position(ramp, -9.0f, 0.0f), 0.2f, 1e-4f));
}

TEST(a_pad_radial_ramp_still_holds_its_end_colours) {
  Shader ramp = ramp_of(0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 10.0f);
  // Inside the start circle the first stop holds; past the end circle the last one does.
  CHECK(near(radial_position(ramp, 1.0f, 0.0f), 0.0f, 1e-4f));
  CHECK(near(radial_position(ramp, 20.0f, 0.0f), 1.0f, 1e-4f));
}

// A radial ramp that repeats or reflects has no native brush that agrees with the cone -- GDI+
// paints nothing outside its ellipse, and Direct2D's native brush would have to be trusted to fold
// the parameter the same way -- so every sink computes it instead.
TEST(a_radial_ramp_that_is_not_padded_asks_for_the_software_ramp) {
  Shader ramp = ramp_of(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 10.0f);
  CHECK(!ofd::render::needs_software_ramp(ramp));
  ramp.spread = ofd::render::Spread::Repeat;
  CHECK(ofd::render::needs_software_ramp(ramp));
  ramp.spread = ofd::render::Spread::Reflect;
  CHECK(ofd::render::needs_software_ramp(ramp));
}
