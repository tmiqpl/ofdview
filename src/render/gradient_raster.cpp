#include "render/gradient_raster.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace ofd::render {
namespace {

// One channel of a packed 0xAARRGGBB word.
int channel_of(std::uint32_t word, int shift) { return static_cast<int>((word >> shift) & 0xFFu); }

std::uint32_t pack(int red, int green, int blue, int alpha) {
  return (static_cast<std::uint32_t>(alpha) << 24) | (static_cast<std::uint32_t>(red) << 16) |
         (static_cast<std::uint32_t>(green) << 8) | static_cast<std::uint32_t>(blue);
}

// Where a parameter outside [0, 1] goes: an absent `Extend` pads, a repeat starts the ramp again,
// a reflect runs it backwards. One spelling, so a ramp's continuation is the same wherever it is
// computed.
float fold_spread(double position, Spread spread) noexcept {
  switch (spread) {
    case Spread::Repeat: {
      const double folded = position - std::floor(position);
      return static_cast<float>(folded);
    }
    case Spread::Reflect: {
      double wrapped = std::fmod(position, 2.0);
      if (wrapped < 0.0) {
        wrapped += 2.0;
      }
      return static_cast<float>(wrapped <= 1.0 ? wrapped : 2.0 - wrapped);
    }
    case Spread::Pad:
      break;
  }
  return static_cast<float>(std::clamp(position, 0.0, 1.0));
}

}  // namespace

float radial_position(const Shader& ramp, float x, float y) noexcept {
  // The cone through the two circles: a point lies on the circle of parameter t when its distance
  // to that circle's centre equals that circle's radius.
  //   | p - (c0 + t (c1 - c0)) | = r0 + t (r1 - r0)
  // which expands to a quadratic in t. `dc` and `dr` are the differences between the circles.
  const double dx = static_cast<double>(ramp.x1) - static_cast<double>(ramp.x0);
  const double dy = static_cast<double>(ramp.y1) - static_cast<double>(ramp.y0);
  const double r0 = static_cast<double>(ramp.r0);
  const double r1 = static_cast<double>(ramp.r1);
  const double dr = r1 - r0;
  const double qx = static_cast<double>(x) - static_cast<double>(ramp.x0);
  const double qy = static_cast<double>(y) - static_cast<double>(ramp.y0);

  const double a = dx * dx + dy * dy - dr * dr;
  const double b = -2.0 * (qx * dx + qy * dy + r0 * dr);
  const double c = qx * qx + qy * qy - r0 * r0;

  // Concentric circles: the quadratic degenerates to a straight line in t, which is exactly the
  // distance from the shared centre scaled between the two radii.
  if (std::fabs(a) < 1e-9) {
    if (std::fabs(b) < 1e-12 || r1 <= r0) {
      return 0.0f;
    }
    const double t = -c / b;
    return fold_spread(t, ramp.spread);
  }

  const double discriminant = b * b - 4.0 * a * c;
  if (discriminant < 0.0) {
    // No circle of the cone passes through the point: it is outside the ramp, at whichever end is
    // nearer. A ramp whose cones open the other way answers the first stop.
    return 0.0f;
  }
  const double root = std::sqrt(discriminant);
  const double first = (-b - root) / (2.0 * a);
  const double second = (-b + root) / (2.0 * a);
  // Two roots: the point lies on two circles of the cone, one on the part of the ramp it is over and
  // one on the branch that runs backwards past the start. The root nearest the ramp is the answer,
  // which is the one inside it when there is one, and the end the point lies beyond when not.
  // Squaring the circle equation also admits roots on a negative-radius branch, which
  // cannot describe the circle through this pixel. Do not let that branch win merely because
  // it is closer to the nominal ramp (in particular before folding a repeated/reflecting ramp).
  const bool first_valid = r0 + first * dr >= 0.0;
  const bool second_valid = r0 + second * dr >= 0.0;
  if (!first_valid && !second_valid) {
    return 0.0f;
  }
  if (first_valid != second_valid) {
    return fold_spread(first_valid ? first : second, ramp.spread);
  }
  const auto distance_outside = [](double t) { return t < 0.0 ? -t : (t > 1.0 ? t - 1.0 : 0.0); };
  return fold_spread(distance_outside(first) <= distance_outside(second) ? first : second,
                     ramp.spread);
}

bool needs_software_ramp(const Shader& ramp) noexcept {
  if (ramp.kind != Shader::Kind::Radial || ramp.stops.size() < std::size_t{2}) {
    return false;
  }
  // A ramp that repeats or reflects past its end has no native brush that agrees with the cone:
  // GDI+'s paints nothing outside its ellipse, and a native brush of either backend would have to
  // be trusted to fold the parameter the way the document's spread says. The software ramp is the
  // one spelling of that fold, so both sinks use it.
  if (ramp.spread != Spread::Pad) {
    return true;
  }
  const double dx = static_cast<double>(ramp.x1) - static_cast<double>(ramp.x0);
  const double dy = static_cast<double>(ramp.y1) - static_cast<double>(ramp.y0);
  const double distance = std::sqrt(dx * dx + dy * dy);
  // The start circle must sit inside the end one for a native brush to agree with the cone: its
  // centre within the distance the radii leave.
  return distance + std::fabs(static_cast<double>(ramp.r0)) >
         static_cast<double>(ramp.r1);
}

bool rasterise_ramp(const Shader& ramp, const RampBounds& bounds, float scale, int& width,
                    int& height, std::vector<std::uint32_t>& pixels) {
  width = 0;
  height = 0;
  pixels.clear();
  if (!(bounds.width > 0.0f) || !(bounds.height > 0.0f) || !std::isfinite(bounds.width) ||
      !std::isfinite(bounds.height)) {
    return false;
  }
  // A cap on the raster: a wrongly written boundary must not cost a gigabyte of pixels.
  float usable = std::clamp(scale, 0.5f, 8.0f);
  usable = std::min(usable, static_cast<float>(kMaxSideRamp) /
                                std::max(bounds.width, bounds.height));
  if (!(usable > 0.0f) || !std::isfinite(usable)) {
    return false;
  }
  const int columns = std::clamp(static_cast<int>(std::ceil(bounds.width * usable)), 1, kMaxSideRamp);
  const int rows = std::clamp(static_cast<int>(std::ceil(bounds.height * usable)), 1, kMaxSideRamp);
  pixels.resize(static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows));
  // The ramp's geometry is page DIP, so a sample is already in the space the shader is written in.
  const double axis_x = static_cast<double>(ramp.x1) - ramp.x0;
  const double axis_y = static_cast<double>(ramp.y1) - ramp.y0;
  const double axis_squared = axis_x * axis_x + axis_y * axis_y;
  for (int row = 0; row < rows; ++row) {
    for (int column = 0; column < columns; ++column) {
      const float sample_x = bounds.x + (static_cast<float>(column) + 0.5f) / usable;
      const float sample_y = bounds.y + (static_cast<float>(row) + 0.5f) / usable;
      float position = 0.0f;
      if (ramp.kind == Shader::Kind::Axial) {
        if (axis_squared > 0.0 && std::isfinite(axis_squared)) {
          position = fold_spread(((static_cast<double>(sample_x) - ramp.x0) * axis_x +
                                  (static_cast<double>(sample_y) - ramp.y0) * axis_y) / axis_squared,
                                 ramp.spread);
        }
      } else {
        position = radial_position(ramp, sample_x, sample_y);
      }
      pixels[static_cast<std::size_t>(row) * static_cast<std::size_t>(columns) +
             static_cast<std::size_t>(column)] = ramp_colour(ramp, position);
    }
  }
  width = columns;
  height = rows;
  return true;
}

std::uint32_t ramp_colour(const Shader& ramp, float position) noexcept {
  if (ramp.stops.empty()) {
    return 0xFF000000u;
  }
  if (ramp.stops.size() == std::size_t{1}) {
    return ramp.stops.front().bgra;
  }
  const float at = std::clamp(position, 0.0f, 1.0f);
  // The stops arrive sorted, so the pair around `at` is found by walking them.
  std::size_t index = 0;
  while (index + 2 < ramp.stops.size() && at > ramp.stops[index + 1].position) {
    ++index;
  }
  const GradientStop& low = ramp.stops[index];
  const GradientStop& high = ramp.stops[index + 1];
  const float span = high.position - low.position;
  const float weight = span > 0.0f ? std::clamp((at - low.position) / span, 0.0f, 1.0f) : 0.0f;
  const auto mix = [weight](std::uint32_t from, std::uint32_t to, int shift) {
    const double value = static_cast<double>(channel_of(from, shift)) +
                         static_cast<double>(channel_of(to, shift) - channel_of(from, shift)) *
                             static_cast<double>(weight);
    return static_cast<int>(std::lround(std::clamp(value, 0.0, 255.0)));
  };
  return pack(mix(low.bgra, high.bgra, 16), mix(low.bgra, high.bgra, 8), mix(low.bgra, high.bgra, 0),
              mix(low.bgra, high.bgra, 24));
}

std::uint32_t premultiplied(std::uint32_t word, float opacity) noexcept {
  const double scale =
      std::isfinite(opacity) ? std::clamp(static_cast<double>(opacity), 0.0, 1.0) : 1.0;
  const double alpha_byte = static_cast<double>(channel_of(word, 24));
  // A colour channel is the sample's own alpha and the paint's opacity together, because the pixel
  // arrives premultiplied; the alpha channel takes only the opacity. Both are rounded once, in
  // double, so two sinks cannot disagree by a last bit over the same sample.
  const auto channel = [alpha_byte, scale](std::uint32_t value) {
    return static_cast<std::uint32_t>(
        std::lround(static_cast<double>(value) * alpha_byte / 255.0 * scale));
  };
  const auto alpha = static_cast<std::uint32_t>(std::lround(alpha_byte * scale));
  return (alpha << 24) | (channel((word >> 16) & 0xFFu) << 16) |
         (channel((word >> 8) & 0xFFu) << 8) | channel(word & 0xFFu);
}

}  // namespace ofd::render
