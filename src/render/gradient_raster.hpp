#pragma once

// Computing a radial ramp's colour in software, for the rasteriser that cannot ask for one.
//
// A radial ramp is two circles: the start circle the first stop fills and the end circle the last,
// with the colours interpolated between them (表 29). When the two circles do not share a centre the
// space between them is not concentric, and the model every vector format uses -- PDF's type 3
// shading, SVG's `fr`/`fx`/`fy`, Direct2D's radial brush with an origin offset -- parameterises it
// along the cone through both circles rather than along the spokes from one point. That model is
// what this file computes; Direct2D takes it directly, GDI+ has no brush for it and paints a bitmap
// this file filled.
//
// What it reads is a render::Shader -- the ramp a Paint carries, already page DIP -- so nothing here
// knows what an OFD item is: a sink that has a Shader and no native brush for it hands the same
// value over.

#include <cstdint>
#include <vector>

#include "render/canvas.hpp"

namespace ofd::render {

// Where the point (x, y) sits along `ramp`, in the shader's own units: 0 is the first stop, 1 the
// last, and outside the two circles the nearer end. A ramp Direct2D would call degenerate -- an
// inner circle as large as the outer one, or circles written with no radius -- answers 0, which
// paints the first stop and never a hole.
float radial_position(const Shader& ramp, float x, float y) noexcept;

// The colour of `ramp` at `position`, the stops interpolated exactly as a gradient stop collection
// interpolates them. 0xAARRGGBB.
std::uint32_t ramp_colour(const Shader& ramp, float position) noexcept;

// One sample as a rasteriser that blends premultiplied pixels wants it: the straight-alpha word
// `ramp_colour` gives, its colour multiplied by its own alpha and by `opacity`, and its alpha
// scaled by `opacity` too, because a bitmap brush has no opacity of its own. One spelling of that
// arithmetic, so a sink with no native brush for the ramp and a sink that builds the picture itself
// lay down the same sample. `opacity` outside [0, 1] and one that is not a number read as 1, as
// every other clamp in the seam does.
std::uint32_t premultiplied(std::uint32_t bgra, float opacity = 1.0f) noexcept;

// Whether a ramp is one a rasteriser's own radial brush cannot draw: its two circles do not share a
// centre, which is the eccentric ramp, or the start circle is not inside the end one, which is the
// degenerate pair a native brush resolves differently from PDF's extend rules -- it pads the last
// stop on the near side too, where a reader pads the first.
bool needs_software_ramp(const Shader& ramp) noexcept;

// One rectangle in the space the shader is written in, in page DIP.
struct RampBounds {
  float x{0};
  float y{0};
  float width{0};
  float height{0};
};

// Fills `pixels` with `ramp` as it appears over `bounds`, sampled at `scale` pixels per unit: a
// sample is page DIP because the ramp's geometry is page DIP, so it is asked for its colour where it
// falls. 0xAARRGGBB, one per sample, premultiplied by the caller where its rasteriser wants it.
// `width` and `height` are the raster's own size, at most `kMaxSideRamp`.
constexpr int kMaxSideRamp = 2048;
bool rasterise_ramp(const Shader& ramp, const RampBounds& bounds, float scale, int& width,
                    int& height, std::vector<std::uint32_t>& pixels);

}  // namespace ofd::render
