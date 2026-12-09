// Tests for the two value types every backend is handed: the matrix that composes in draw order,
// and the path a translator builds one item at a time.
//
// They are tested before a backend consumes them because both are pure arithmetic with a fixed
// answer: a sign wrong in the composition, or a determinant taken as a magnitude, would draw every
// object of every page wrongly and would do it identically in each rasteriser. Pixels cannot tell
// the two mistakes apart as directly as these numbers can.

#include <cmath>
#include <limits>
#include <vector>

#include "render/canvas.hpp"
#include "test_framework.hpp"

namespace {

using ofd::render::FillRule;
using ofd::render::Matrix;
using ofd::render::Path;

// The suite's own tolerance helper, as tests/test_gradient_raster.cpp has it.
bool near(float actual, float expected, float tolerance) {
  return std::fabs(static_cast<double>(actual) - static_cast<double>(expected)) <= tolerance;
}

}  // namespace

TEST(matrix_composes_in_draw_order_and_places_points) {
  const Matrix m = Matrix{1, 0, 0, 1, 10, 0} * Matrix{2, 0, 0, 3, 0, 0};  // translate after scale
  float x = 0, y = 0;
  m.transform_point(1.0f, 1.0f, x, y);
  CHECK(near(x, 12.0f, 1e-5f));
  CHECK(near(y, 3.0f, 1e-5f));
}

TEST(matrix_determinant_is_the_area_scale) {
  CHECK(near((Matrix{2, 0, 0, 3, 0, 0}.determinant()), 6.0f, 1e-5f));
  CHECK(near((Matrix{0, 1, -1, 0, 0, 0}.determinant()), 1.0f, 1e-5f));   // a quarter turn
  CHECK(near((Matrix{-1, 0, 0, 1, 0, 0}.determinant()), -1.0f, 1e-5f));  // a mirror
}

TEST(a_path_records_its_segments_in_order) {
  Path path;
  CHECK(path.empty());
  path.move_to(1, 2);
  path.line_to(3, 4);
  path.cubic_to(1, 2, 3, 4, 5, 6);
  path.close();
  REQUIRE(path.segments().size() == 4);
  CHECK(path.segments()[2].kind == Path::Segment::Kind::CubicTo);
  CHECK(near(path.segments()[2].x[4], 5.0f, 1e-6f));
  CHECK(path.segments()[3].kind == Path::Segment::Kind::Close);
  CHECK(!path.empty());
}

TEST(a_path_carries_its_own_fill_rule) {
  Path path;
  CHECK(path.fill_rule() == FillRule::NonZero);
  path.set_fill_rule(FillRule::EvenOdd);
  CHECK(path.fill_rule() == FillRule::EvenOdd);
}

TEST(matrix_defaults_to_the_identity) {
  const Matrix m;
  float x = 0, y = 0;
  m.transform_point(1.0f, 1.0f, x, y);
  CHECK(near(x, 1.0f, 1e-6f));
  CHECK(near(y, 1.0f, 1e-6f));
  CHECK(near(m.determinant(), 1.0f, 1e-6f));
}

TEST(matrix_composes_across_entries) {
  // A quarter turn applied to a (2,3) scale: b and c are the entries the diagonal never touches,
  // so each one has to land in the other's place for the result to be a turn and a scale.
  const Matrix m = Matrix{0, 1, -1, 0, 0, 0} * Matrix{2, 0, 0, 3, 0, 0};
  float x = 0, y = 0;
  m.transform_point(1.0f, 1.0f, x, y);
  CHECK(near(x, -3.0f, 1e-5f));
  CHECK(near(y, 2.0f, 1e-5f));
}

TEST(close_leaves_its_coordinates_empty) {
  Path path;
  path.move_to(1, 2);
  path.close();
  REQUIRE(path.segments().size() == 2);
  const Path::Segment& close = path.segments()[1];
  CHECK(close.kind == Path::Segment::Kind::Close);
  for (float coordinate : close.x) CHECK(coordinate == 0.0f);
}

TEST(matrix_length_scale_is_the_lengths_scale_and_zero_when_it_has_none) {
  CHECK(near((Matrix{2, 0, 0, 3, 0, 0}).length_scale(), std::sqrt(6.0f), 1e-5f));
  CHECK(near((Matrix{0, 1, -1, 0, 0, 0}).length_scale(), 1.0f, 1e-5f));   // a quarter turn
  CHECK(near((Matrix{-1, 0, 0, 1, 0, 0}).length_scale(), 1.0f, 1e-5f));  // a mirror
  CHECK(near((Matrix{0, 0, 0, 0, 0, 0}).length_scale(), 0.0f, 1e-6f));
  CHECK(near((Matrix{std::nanf(""), 0, 0, 1, 0, 0}).length_scale(), 0.0f, 1e-6f));
  CHECK(near((Matrix{std::numeric_limits<float>::infinity(), 0, 0, 1, 0, 0}).length_scale(),
             0.0f, 1e-6f));
}

TEST(matrix_of_copies_a_glyph_placement_into_a_matrix) {
  const ofd::render::GlyphPlacement placement{2, 3, 5, 7, 11, 13};
  const Matrix m = ofd::render::matrix_of(placement);
  CHECK(near(m.a, 2.0f, 1e-6f));
  CHECK(near(m.b, 3.0f, 1e-6f));
  CHECK(near(m.c, 5.0f, 1e-6f));
  CHECK(near(m.d, 7.0f, 1e-6f));
  CHECK(near(m.e, 11.0f, 1e-6f));
  CHECK(near(m.f, 13.0f, 1e-6f));
}

TEST(dash_is_usable_refuses_a_pattern_no_rasteriser_can_lay_down) {
  CHECK(ofd::render::dash_is_usable(std::vector<float>{}));
  CHECK(ofd::render::dash_is_usable(std::vector<float>{4.0f, 2.0f}));
  CHECK(!ofd::render::dash_is_usable(std::vector<float>{4.0f, 0.0f}));
  CHECK(!ofd::render::dash_is_usable(std::vector<float>{-1.0f}));
  CHECK(!ofd::render::dash_is_usable(std::vector<float>{std::nanf("")}));
  CHECK(!ofd::render::dash_is_usable(
      std::vector<float>{std::numeric_limits<float>::infinity()}));
}
