#pragma once

// The GDI+ canvas: the ten primitives of render/canvas.hpp drawn on a Gdiplus::Graphics.
//
// Everything it is handed is already resolved -- paths and gradients in page DIP, a glyph's place as
// one matrix -- so this file only turns each value into the GDI+ call that draws it, and knows
// nothing about a document, a display list or an OFD item.
//
// The graphics is a view of one surface and owns none of it: the bitmap, the window's device
// context and the font library all outlive it, and it is made per frame (or per exported page)
// beside them. Its page unit is UnitPixel, so the transform it holds is the page's matrix and every
// length it is handed -- a stroke width, a dash, an em -- is page DIP.
//
// A group is drawn into a bitmap of its own and blended back once at its alpha, which is what an
// OFD composite object means: GDI+ has no layer stack of its own, so the layer -- and the stack of
// them a nested group needs -- is this canvas's. The bitmaps are kept per depth and reused, because
// one per group would cost a window-sized allocation on every frame a translucent object is on.

#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// gdiplus.h wants the OLE interfaces -- IStream, PROPID -- that WIN32_LEAN_AND_MEAN leaves out of
// windows.h.
#include <objidl.h>
#include <propidl.h>

#include <gdiplus.h>

#include "render/canvas.hpp"

namespace ofd::render {

class GdiPlusFontLibrary;

class GdiPlusCanvas final : public Canvas {
 public:
  // `graphics` is what everything is drawn on and `fonts` what a glyph run is drawn through -- both
  // borrowed, and both must outlive the canvas. Throws RenderError when the graphics is missing,
  // which is a device that cannot draw at all.
  // The pool may outlive a frame; only one canvas can use a pool at a time.
  struct Scratch {
    std::unique_ptr<Gdiplus::Bitmap> bitmap;
    std::unique_ptr<Gdiplus::Graphics> graphics;
    int width{0};
    int height{0};
    Scratch() = default;
    Scratch(Scratch&&) noexcept = default;
    Scratch& operator=(Scratch&& other) noexcept {
      if (this != &other) {
        graphics.reset();
        bitmap.reset();
        bitmap = std::move(other.bitmap);
        graphics = std::move(other.graphics);
        width = other.width;
        height = other.height;
      }
      return *this;
    }
  };
  struct LayerPool {
    std::vector<Scratch> surfaces;
    std::uint64_t byte_budget{256ull * 1024 * 1024};
  };
  explicit GdiPlusCanvas(Gdiplus::Graphics& graphics, GdiPlusFontLibrary* fonts,
                         LayerPool* pool = nullptr);
  // Closes every group the canvas still holds, so a page that ended with one open -- or threw
  // partway through one -- leaves the graphics the state the page's caller lent it: GDI+ keeps a
  // save per group, and an unbalanced one is a state the next frame's Restore would put back.
  ~GdiPlusCanvas() override;

  GdiPlusCanvas(const GdiPlusCanvas&) = delete;
  GdiPlusCanvas& operator=(const GdiPlusCanvas&) = delete;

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
  void save_layer(float alpha, const Rect& bounds) override;
  bool wants_layer_bounds() const noexcept override { return true; }
  void restore_layer() override;

 private:
  // What save() puts back: the matrix, and how many groups were open when it was made. A clip
  // pushed inside the save is undone by its restore, and so is a group a page opened there and left
  // open. The GDI+ state is the save on the graphics that was current at the time, and it is only
  // put back on that graphics -- a save made inside a group goes away with the group's surface --
  // which is why the graphics it was made on is kept beside it.
  struct State {
    Matrix matrix;
    std::size_t layers{0};
    Gdiplus::GraphicsState graphics_state{0};
    Gdiplus::Graphics* surface{nullptr};
  };

  // One open group: the surface its content is drawn into, the state of the graphics it will be
  // blended back into, and the alpha it is blended at. A group with no area to draw into -- an
  // empty clip -- opens nothing, and is a layer the rest of the page draws straight through.
  struct Layer {
    bool opened{false};
    Gdiplus::Graphics* parent{nullptr};
    Gdiplus::GraphicsState parent_state{0};
    Gdiplus::Graphics* graphics{nullptr};
    Gdiplus::Bitmap* surface{nullptr};
    Gdiplus::Rect bounds;
    float alpha{1.0f};
  };

  // The graphics the next call draws on: the surface the page was given, or the group opened
  // innermost.
  Gdiplus::Graphics* current() noexcept;
  // The transform the current surface draws under: the page matrix composed with the negation of
  // every open group's visible-clip origin. It is the one definition of where a page point lands on
  // that surface, so a call that sets a transform itself -- draw_glyphs, which gives each glyph its
  // own -- asks this question rather than composing the page matrix again on its own.
  Matrix current_transform() const noexcept;
  // The surface the group at `depth` draws into, at least `bounds` big and cleared; null when GDI+
  // will not make one.
  Gdiplus::Graphics* layer_surface(std::size_t depth, const Gdiplus::Rect& bounds);
  // Blends the innermost open group back at its alpha and puts the graphics it was drawn over back
  // the way it was. Does nothing when no group is open.
  void close_layer();
  void open_layer(float alpha, const Rect* ink_bounds);
  // Blends that group, or nothing when there is no area to blend.
  void blend(const Layer& layer);

  // Puts current_transform() on the surface the next call draws on.
  void apply_transform();

  // The brush one paint draws with, its opacity folded into the colours it carries: GDI+ has no
  // brush opacity of its own. A ramp that cannot be made -- fewer than two stops -- paints the
  // shader's flat colour, so the object still shows.
  std::unique_ptr<Gdiplus::Brush> brush_for(const Paint& paint) const;
  // Fills `geometry` with a ramp GDI+'s own radial brush cannot draw, and answers whether it did.
  bool fill_with_software_ramp(const Shader& ramp, float opacity,
                               const Gdiplus::GraphicsPath& geometry);
  // Strokes `geometry` with such a ramp, and answers whether it did. A path gradient on a pen would
  // paint nothing outside its own ellipse, so a ramp that repeats or reflects is a texture here
  // too.
  bool stroke_with_software_ramp(const Shader& ramp, float opacity, const Paint& stroke,
                                 const Gdiplus::GraphicsPath& geometry);
  // The software raster of `ramp` over `geometry`'s bounds, as a texture brush; `bitmap` holds the
  // pixels the brush samples and must outlive it. Null when the raster cannot be made.
  std::unique_ptr<Gdiplus::TextureBrush> software_ramp_brush(
      const Shader& ramp, float opacity, const Gdiplus::RectF& extent,
      std::unique_ptr<Gdiplus::Bitmap>& bitmap) const;

  // A pad axial ramp as a one-row texture, clamped at both ends: GDI+'s own linear brush tiles or
  // mirrors and has no clamp mode, so a pad it cannot express is sampled here instead. The bitmap
  // a texture brush samples is not owned by the brush, so it lives in the canvas until the next
  // brush the canvas makes -- every caller uses its brush before asking for another.
  std::unique_ptr<Gdiplus::Brush> axial_texture(const Shader& shader, float opacity, float length,
                                                float cosine, float sine) const;

  Gdiplus::Graphics* graphics_;
  GdiPlusFontLibrary* fonts_;
  // Page DIP to device pixels: the page's matrix, then one concat() after another.
  Matrix matrix_;
  std::vector<State> saved_;
  std::vector<Layer> layers_;
  LayerPool local_pool_;
  LayerPool* pool_;
  // The bitmap behind the last texture brush brush_for() returned; see axial_texture().
  mutable std::unique_ptr<Gdiplus::Bitmap> texture_pixels_;
};

}  // namespace ofd::render
