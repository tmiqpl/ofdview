// Tests for the two value types every backend is handed: the matrix that composes in draw order,
// and the path a translator builds one item at a time.
//
// They are tested before a backend consumes them because both are pure arithmetic with a fixed
// answer: a sign wrong in the composition, or a determinant taken as a magnitude, would draw every
// object of every page wrongly and would do it identically in each rasteriser. Pixels cannot tell
// the two mistakes apart as directly as these numbers can.

#include <cmath>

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
