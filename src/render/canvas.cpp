#include "render/canvas.hpp"

namespace ofd::render {

Matrix Matrix::operator*(const Matrix& rhs) const noexcept {
  return Matrix{
      a * rhs.a + c * rhs.b, b * rhs.a + d * rhs.b,
      a * rhs.c + c * rhs.d, b * rhs.c + d * rhs.d,
      a * rhs.e + c * rhs.f + e, b * rhs.e + d * rhs.f + f,
  };
}

float Matrix::determinant() const noexcept { return a * d - b * c; }

void Matrix::transform_point(float x, float y, float& out_x, float& out_y) const noexcept {
  out_x = a * x + c * y + e;
  out_y = b * x + d * y + f;
}

void Path::move_to(float x, float y) {
  segments_.push_back(Segment{Segment::Kind::MoveTo, {x, y}});
}

void Path::line_to(float x, float y) {
  segments_.push_back(Segment{Segment::Kind::LineTo, {x, y}});
}

void Path::cubic_to(float x1, float y1, float x2, float y2, float x, float y) {
  segments_.push_back(Segment{Segment::Kind::CubicTo, {x1, y1, x2, y2, x, y}});
}

void Path::close() { segments_.push_back(Segment{Segment::Kind::Close}); }

void Path::set_fill_rule(FillRule rule) noexcept { fill_rule_ = rule; }

bool Path::empty() const noexcept { return segments_.empty(); }

std::span<const Path::Segment> Path::segments() const noexcept { return segments_; }

FillRule Path::fill_rule() const noexcept { return fill_rule_; }

}  // namespace ofd::render
