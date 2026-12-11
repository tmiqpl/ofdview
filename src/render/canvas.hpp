#pragma once

// The drawing primitives a render backend implements, and the values it is handed them in.
//
// Nothing here knows what an OFD document is. A backend is given a matrix in device pixels, paths
// whose points are already page DIP, and paint whose colours are already 0xAARRGGBB: every piece of
// OFD vocabulary -- a graphic unit's CTM, an item's gradient that sweeps the page rather than the
// object, a stroke width scaled by the square root of a determinant, a turned and squeezed glyph
// run -- is resolved by the translator on the OFD side before a call gets here. That is what makes
// a new sink (a PDF writer, a printer's own rasteriser) a subclass of Canvas and nothing else, and
// it is why this file includes no Windows header, no display list and no other render header: the
// only thing it borrows is the pen's two enums, which the content model and the display list
// already share (ofd/types.hpp).
//
// The rule this file and the two beside it make: a sink implements Canvas, FontLibrary (fonts.hpp)
// and Images (images.hpp), and nothing OFD-shaped. src/ofd/paint_page.cpp is the only place a
// DisplayList is read -- it resolves the document's vocabulary into the calls above and hands them
// to whatever device a backend made -- and CMakeLists.txt checks the boundary at configure time: a
// file under src/render/ that names the display list, or any of the OFD words the translator owns,
// stops the build and says which file and which word.

#include <cstdint>
#include <span>
#include <vector>

#include "ofd/types.hpp"

namespace ofd::render {

// A 2x3 affine transform in SVG's order (a b c d e f), mapping (x, y) to
// (a*x + c*y + e, b*x + d*y + f). It is spelled the way the display list and every vector format
// spell it, so passing a matrix across the seam is a copy and never a translation of six numbers.
struct Matrix {
  float a{1};
  float b{0};
  float c{0};
  float d{1};
  float e{0};
  float f{0};

  // The composition in which `rhs` is applied first: a point goes through `rhs` and then through
  // this matrix, so `translate(x, y) * scale(s)` scales the shape and then moves it, the way an
  // SVG transform list reads.
  Matrix operator*(const Matrix& rhs) const noexcept;

  // The signed area scale. The sign is part of the answer: a mirroring transform has a negative
  // one, and a caller that only wants how much lengths grow asks for the magnitude.
  float determinant() const noexcept;

  // How much lengths grow under this matrix: sqrt(|det|), which is the scale of a similarity and
  // a sane answer for a skew, where no single width is right anyway. It stays positive for a
  // mirror, whose negative determinant is a side of the area and not a length. 0 when the
  // determinant is not a finite number, which is a matrix with no length scale at all.
  float length_scale() const noexcept;

  // (x, y) through this matrix, written to the two references.
  void transform_point(float x, float y, float& out_x, float& out_y) const noexcept;
};

// One glyph's place on the page, as the same six numbers a Matrix has: where the pen is, how far a
// turn rotates it, how far a sideways run lifts it and how far a squeeze narrows it are all one
// matrix, so a backend sets a transform and draws the glyph at the origin.
struct GlyphPlacement {
  float a{1};
  float b{0};
  float c{0};
  float d{1};
  float e{0};
  float f{0};
};

// A placement as the Matrix it already is: the same six numbers in the same order, so a backend
// composes it with its own transforms without translating anything.
Matrix matrix_of(const GlyphPlacement& placement) noexcept;

// An axis-aligned rectangle in the space the call is made in: the destination an image is drawn
// into. `w` and `h` are width and height, which is how the display list writes a box too.
struct Rect {
  float x{0};
  float y{0};
  float w{0};
  float h{0};
};

// Which of a path's self-overlaps count as inside. NonZero is a star's middle filled, EvenOdd is a
// ring's middle hollow, and the document says which it means per path.
enum class FillRule { NonZero, EvenOdd };

// What a gradient does beyond the two ends of its ramp: hold the end colours still, start the ramp
// again, or run it backwards.
enum class Spread { Pad, Repeat, Reflect };

// One colour stop of a gradient: where it sits along the ramp, 0 at the first circle and 1 at the
// last, and its colour as 0xAARRGGBB.
struct GradientStop {
  float position{0};
  std::uint32_t bgra{0};
};

// What paints: one flat colour, or a gradient. Value semantics, so a backend can keep a copy for
// the length of a call; its geometry is in the caller's user space at the moment of the call, which
// for a page is page DIP.
struct Shader {
  enum class Kind { Solid, Axial, Radial } kind{Kind::Solid};
  // The colour of a Solid shader.
  std::uint32_t color{0xFF000000};
  // At least two stops, sorted by position, for a gradient. A ramp's two circles are its axis
  // (`x0,y0` to `x1,y1`) and, for a radial one, its inner and outer radius.
  std::vector<GradientStop> stops;
  float x0{0};
  float y0{0};
  float x1{0};
  float y1{0};
  float r0{0};
  float r1{0};
  Spread spread{Spread::Pad};
};

// How one fill or stroke of a path is painted. A flat colour is a Shader of kind Solid, so a
// backend has one code path for both and the translucent alpha an OFD colour can carry rides in the
// shader's own colour. The width and the dash pattern are page DIP, their scale already folded in by
// the caller; `miter_limit` is a ratio of the width.
struct Paint {
  Shader shader;
  float opacity{1.0f};
  // The stroke's width and dash pattern, and where the pattern starts.
  float stroke_width{0};
  std::vector<float> dash;
  float dash_offset{0};
  CapStyle cap{CapStyle::Butt};
  JoinStyle join{JoinStyle::Miter};
  // GB/T 33190's default for a pen that names none (表 34).
  float miter_limit{4.234f};
};

// Whether a dash pattern is one a rasteriser can lay down: every length finite and positive. An
// empty pattern is a solid stroke, which is usable.
bool dash_is_usable(std::span<const float> dash) noexcept;

// One outline, built segment by segment as the translator walks an item, and discarded once it has
// been drawn. It keeps its segments rather than any rasteriser's geometry object so that each sink
// can hand them to the object it has -- a Direct2D geometry, a GDI+ path, PDF's path operators --
// and the fill rule travels with the outline because a clip needs one as much as a fill does.
class Path {
 public:
  struct Segment {
    enum class Kind { MoveTo, LineTo, CubicTo, Close } kind{Kind::MoveTo};
    // A MoveTo and a LineTo use x[0], x[1]; a CubicTo its two control points and its end point in
    // x[0..5]; a Close none of them.
    float x[6]{};
  };

  void move_to(float x, float y);
  void line_to(float x, float y);
  void cubic_to(float x1, float y1, float x2, float y2, float x, float y);
  void close();
  void set_fill_rule(FillRule rule) noexcept;

  bool empty() const noexcept;
  std::span<const Segment> segments() const noexcept;
  FillRule fill_rule() const noexcept;

 private:
  std::vector<Segment> segments_;
  FillRule fill_rule_{FillRule::NonZero};
};

// A glyph run's faces and the pictures it paints are made by the backend and owned by the device
// that made them; the translator only points at them (fonts.hpp, images.hpp).
class Typeface;
class Image;

// The surface a page is painted onto, as ten calls. A backend supplies a subclass and nothing else;
// the order the calls arrive in, and what a document's items mean, are the caller's business.
//
// The Canvas only fails for a device-level reason -- allocation, a lost target -- and reports it by
// throwing RenderError. A document's own oddities are filtered before every call, so no method has
// to decide to skip anything.
class Canvas {
 public:
  virtual ~Canvas() = default;

  // The state stack: the matrix, the clip and the layer are saved and put back together.
  virtual void save() = 0;
  virtual void restore() = 0;

  // The whole page's transform, DIP to device pixels: DPI and zoom together, set once at the top of
  // a frame and replaced rather than multiplied, so a frame cannot inherit the last one's.
  virtual void set_matrix(const Matrix& page_to_device) = 0;
  // One more transform on top of the current one, undone with the save() it was made inside. Used
  // for what cannot be baked into geometry -- an image's mirror, a run's shear -- so that paths and
  // gradients keep their points in page DIP.
  virtual void concat(const Matrix& local_to_current) = 0;

  // Intersects the clip with `region`.
  virtual void clip_path(const Path& region) = 0;
  // Paints `path` with `fill`, and with `stroke` too when it is not null. Either paint may be null,
  // and the one that is null means that half of the path is not painted -- a stroke-only outline
  // passes a null fill rather than a transparent one.
  virtual void draw_path(const Path& path, const Paint* fill, const Paint* stroke) = 0;
  // `image` at `dest`, in the current matrix. A mirrored or turned image is drawn by concat()ing
  // its transform first, because a rectangle cannot carry the rotation.
  virtual void draw_image(const Image& image, const Rect& dest, float opacity) = 0;
  // `glyphs` at `placements`, one per glyph, each the glyph's own matrix into page DIP: the pen
  // position, a turn, a sideways lift and a horizontal squeeze are all one matrix, and all resolved
  // before the call. Glyph indices rather than outlines, so a sink that can keep text as text does.
  virtual void draw_glyphs(const Typeface& typeface, float em_dip,
                           std::span<const std::uint16_t> glyphs,
                           std::span<const GlyphPlacement> placements, const Paint& paint) = 0;

  // A group drawn at one alpha into a layer of its own and blended once, which is what an OFD
  // composite object means; nested groups save layers inside layers.
  virtual void save_layer(float alpha) = 0;
  // Optional conservative ink bounds in current user space, for sinks with offscreen layers.
  virtual void save_layer(float alpha, const Rect&) { save_layer(alpha); }
  virtual bool wants_layer_bounds() const noexcept { return false; }
  virtual void restore_layer() = 0;
};

}  // namespace ofd::render
