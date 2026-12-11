#pragma once

// The GDI+ backend: the window surface is a 32bpp bitmap this process owns and a GDI+ graphics
// object drawing into it, blitted to the window's device context once the frame is done -- so a
// frame reaches the screen whole or not at all. There is no device behind it to lose: a surface
// that fails is one GDI+ would not make, so recovery recreates it.
// The surface presents the frame's RGB with alpha ignored, matching the Direct2D target.
//
// Everything is drawn in pixels. Every canvas this backend makes works in UnitPixel, and the
// DIP-to-pixel scale is the window's dpi / 96, which the canvas's device carries: from there on one
// unit of a page's placement is one pixel of the surface.
//
// The types below this one stay public: the GDI+-specific tests drive the canvas, the font library
// and the picture store directly.

#include <cstdint>
#include <memory>
#include <string>

#include "ofd/display_list.hpp"
// backend.hpp brings windows.h, which gdiplus.h needs, so it comes first. gdiplus.h also wants
// the OLE interfaces -- IStream, PROPID -- that WIN32_LEAN_AND_MEAN leaves out of windows.h.
#include "render/backend.hpp"

#include <objidl.h>
#include <propidl.h>

#include <gdiplus.h>

#include "render/gdiplus/gdiplus_canvas.hpp"
#include "render/gdiplus/gdiplus_device.hpp"
#include "render/gdiplus/gdiplus_fonts.hpp"
#include "render/gdiplus/gdiplus_images.hpp"

namespace ofd::render {

class GdiPlusBackend final : public Backend {
 public:
  // Throws std::runtime_error when GDI+ cannot be started, which is the only thing that can stop
  // a backend existing: there is no device to create.
  GdiPlusBackend();
  ~GdiPlusBackend() override;

  GdiPlusBackend(const GdiPlusBackend&) = delete;
  GdiPlusBackend& operator=(const GdiPlusBackend&) = delete;

  BackendKind kind() const noexcept override;
  FontLibrary* font_library() noexcept override { return &fonts_; }

  bool attach(HWND hwnd, int width_px, int height_px, unsigned dpi) override;
  void detach() noexcept override;
  bool resize(int width_px, int height_px, unsigned dpi) override;

  Device* begin_frame(int width_px, int height_px, unsigned dpi,
                      std::uint32_t background) override;
  std::int32_t end_frame() override;
  // True for every non-zero status, not only for a lost device: a GDI+ surface failure is the only
  // kind a frame comes back with, so the control recreates the surface and repaints once. A
  // permanent failure is still reported by that repaint. A backend with a real device must not
  // copy this: it has failures that recovering cannot fix.
  bool needs_surface_recreation(std::int32_t status) const noexcept override;
  void recreate_surface_after_failure() override;

  void reset_document() override;

  bool render_page(const ofd::DisplayList& list, float scale, unsigned dpi, Bitmap* out,
                   std::string* error) override;

  // Test seam: the pixels of the double buffer the last frame was painted into, in the layout
  // render_page returns. A window that is never shown clips every drawing call away, so this is
  // how a test reads what a frame put on the surface; nothing in the backend reads it.
  bool surface_bitmap_for_testing(Bitmap* out) const;

 private:
  // The double buffer and the graphics object drawing into it, made together and dropped
  // together: a Graphics on a bitmap that has gone is a call into freed memory.
  struct GdiPlusSurface {
    std::unique_ptr<Gdiplus::Bitmap> backbuffer;
    std::unique_ptr<Gdiplus::Graphics> canvas;
  };

  // The target's DIP against the caller's DIP: what the control's pages, which are measured in
  // DIP, have to be scaled by to be drawn at the window's DPI.
  float dpi_scale() const noexcept;

  // A buffer of `width` by `height` pixels and the canvas that draws into it, or nullptr when
  // GDI+ will not make them.
  static std::unique_ptr<GdiPlusSurface> make_surface(int width, int height);
  // Drops the surface and makes one for the client size last reported. On failure the backend
  // holds none, and the next paint says so rather than present a blank frame.
  void rebuild_surface() noexcept;

  std::unique_ptr<GdiPlusSurface> surface_;
  // The decoded pictures and the registered fonts of the document being shown. They belong to no
  // surface -- which is why they outlive a rebuilt one -- and belong to their document, so a new
  // one drops them.
  GdiPlusImages images_;
  GdiPlusFontLibrary fonts_;
  HWND hwnd_{nullptr};
  // The client area in pixels as the caller last reported it -- the buffer is exactly this size,
  // which is what makes a resize a new buffer rather than a stretched one -- and the DPI of those
  // pixels: pages are rasterised at placement scale * dpi / 96 pixels per DIP.
  int width_{0};
  int height_{0};
  unsigned dpi_{96};
  // The frame between begin_frame() and end_frame(): the canvas drawing into the surface and the
  // device the caller paints through, made together and dropped by end_frame() -- the canvas first,
  // because a group a page left open is blended by the canvas going away, while the surface is
  // still there to blend into. Declared last, so both are gone before the surface they belong to.
  // `drawing_` is whether a frame was begun and has not been ended: it is what tells end_frame() to
  // present the surface rather than answer for a frame that was never opened.
  GdiPlusCanvas::LayerPool layer_pool_;
  std::unique_ptr<GdiPlusCanvas> canvas_;
  std::unique_ptr<GdiPlusDevice> device_;
  bool drawing_{false};
  // The status the first half of the frame failed with, answered by end_frame(): non-zero when the
  // surface could not be made or cleared, zero otherwise. A frame with nothing to present to is
  // zero, because it is not a failure.
  std::int32_t frame_failure_{0};
};

}  // namespace ofd::render
