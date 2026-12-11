#pragma once

// The Direct2D canvas: the ten primitives of render/canvas.hpp drawn on an ID2D1RenderTarget.
//
// Everything it is handed is already resolved -- paths and gradients in page DIP, a glyph's place as
// one matrix -- so this file only turns each value into the Direct2D call that draws it, and knows
// nothing about a document, a display list or an OFD item.
//
// The canvas is a view of one target and owns none of it: the target, the font library and the
// picture store all outlive it, and it is made per frame (or per exported page) beside them.

#include <cstdint>
#include <span>
#include <vector>

#include <d2d1.h>
#include <wrl/client.h>

#include "render/canvas.hpp"

namespace ofd::render {

class D2dFontLibrary;
class D2dImages;

class D2dCanvas final : public Canvas {
 public:
  // `target` is what everything is drawn on and `factory` is what creates its geometries, stroke
  // styles and layers -- both borrowed, and both must outlive the canvas. `fonts` and `images` are
  // the device's own: a glyph run is drawn through the face it names and a picture through the store
  // that decoded it. Throws RenderError when either of the two Direct2D objects is missing, which is
  // a device that cannot draw at all.
  D2dCanvas(ID2D1RenderTarget* target, ID2D1Factory* factory, D2dFontLibrary* fonts,
            D2dImages* images);
  // Pops every layer the canvas still holds, so a page that left a group open -- or threw partway
  // through one -- cannot hand the target back with a layer still pushed: EndDraw answers
  // D2DERR_WRONG_STATE for that frame and for every frame after it on a reused target.
  ~D2dCanvas() override;

  void save() override;
  void restore() override;

  void set_matrix(const Matrix& page_to_device) override;
  void concat(const Matrix& local_to_current) override;

  void clip_path(const Path& region) override;
  void draw_path(const Path& path, const Paint* fill, const Paint* stroke) override;
  void draw_image(const Image& image, const Rect& dest, float opacity) override;
  void draw_glyphs(const Typeface& typeface, float em_dip,
                   std::span<const std::uint16_t> glyphs,
                   std::span<const GlyphPlacement> placements, const Paint& paint) override;

  void save_layer(float alpha) override;
  void restore_layer() override;

 private:
  // What save() puts back: the matrix, and how many layers were open when it was made. A clip pushed
  // inside the save is popped by its restore, and so is a layer a group opened there and left open.
  struct State {
    Matrix matrix;
    std::size_t layers{0};
  };

  // The brush one paint draws with, its opacity already applied. A ramp that cannot be made -- fewer
  // than two stops, a target that refuses the stop collection -- paints the shader's flat colour, so
  // the object still shows.
  Microsoft::WRL::ComPtr<ID2D1Brush> brush_for(const Paint& paint);
  // Fills `geometry` with a ramp Direct2D's own radial brush cannot draw, and answers whether it did.
  bool fill_with_software_ramp(const Shader& ramp, float opacity, ID2D1Geometry* geometry);
  // A stroke with such a ramp: the same raster, drawn as a bitmap brush along the outline.
  bool stroke_with_software_ramp(const Shader& ramp, float opacity, const Paint& stroke,
                                 ID2D1Geometry* geometry);
  // The raster of `ramp` over `extent`, as a bitmap brush; `holder` keeps the bitmap the brush
  // samples alive. Null when the raster cannot be made.
  Microsoft::WRL::ComPtr<ID2D1BitmapBrush> software_ramp_brush(
      const Shader& ramp, float opacity, const D2D1_RECT_F& extent,
      Microsoft::WRL::ComPtr<ID2D1Bitmap>& holder);

  void apply_transform();
  void pop_clip_or_layer() noexcept;

  ID2D1RenderTarget* target_;
  ID2D1Factory* factory_;
  D2dFontLibrary* fonts_;
  D2dImages* images_;
  // Page DIP to device pixels: the page's matrix, then one concat() after another.
  Matrix matrix_;
  std::vector<State> saved_;
  // The open layers and clips, innermost last. A null entry represents an axis-aligned clip;
  // mask and opacity layers own a layer object. They must be popped in the order pushed.
  std::vector<Microsoft::WRL::ComPtr<ID2D1Layer>> layers_;
};

}  // namespace ofd::render
