#pragma once

// Where the business side decides which face draws which character of a run, and how far the pen
// walks after each glyph. The rules are the ones the DirectWrite provider held: the file the run
// names first, then the family, then the system's per-character fallback, then the last resort --
// and every degradation of that chain counted. The faces themselves answer only what a face can:
// a glyph index, a measurement, an outline (render/fonts.hpp).
//
// Platform-free, like the rest of src/ofd: a run, a face and page DIP, and nothing a rasteriser
// owns but the face it was handed.

#include <cstdint>
#include <vector>

#include "ofd/display_list.hpp"
#include "render/fonts.hpp"

namespace ofd {

// One stretch of a run drawn with one face: the glyphs that face answers for, one advance, one
// horizontal offset and one vertical offset per glyph -- all in page DIP -- and the metrics the
// stretch is laid out with. A run the document's own face can draw whole is one stretch; a run that
// took the system's fallback chain is one stretch per face the chain named.
struct ShapedSegment {
  const render::Typeface* face{nullptr};
  // The glyphs, and one register per glyph for the three arrays below.
  std::vector<std::uint16_t> glyphs;
  // How far the pen moves after each glyph. The document's own advance where the run carries one,
  // the face's measurement where it does not, and 0 where the document wrote no advance at all.
  std::vector<float> advances_dip;
  // The glyph's own horizontal offset from the pen, in page DIP. This seam has no mark
  // positioning, so every glyph sits on the pen and the offset is 0.
  std::vector<float> offsets_x_dip;
  // How far below the run's baseline the glyph sits, from the document's per-character `DeltaY`.
  std::vector<float> offsets_y_dip;
  float em_dip{0};
  float ascent_dip{0};
  float descent_dip{0};
  // The width of the whole stretch: the sum of its advances.
  float advance_dip{0};
};

// One run, shaped: the stretches in drawing order, the metrics of the first of them, the width of
// the whole run, and how many times the document's own typesetting had to be degraded to draw it.
struct ShapedRun {
  std::vector<ShapedSegment> segments;
  float em_dip{0};
  float ascent_dip{0};
  float descent_dip{0};
  float advance_total{0};
  // Every degradation counts: a file the page named that the library does not hold, a face that has
  // to stand in for the one the document asked for, a character no face has, and a glyph dropped
  // because its advance is not a number. A run with nothing drawable in it is one more.
  int degraded{0};
};

// Shapes **run** with the faces **fonts** holds. An empty run -- no characters, no size, or a size a
// rasteriser cannot lay down -- comes back with no segments and nothing counted, which is a run
// there was nothing to draw rather than one the document got wrong.
ShapedRun shape_run(const GlyphRunItem& run, render::FontLibrary& fonts);

}  // namespace ofd
