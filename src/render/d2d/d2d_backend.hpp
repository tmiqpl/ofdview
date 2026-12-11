#pragma once

// The Direct2D backend: a window painted through an ID2D1HwndRenderTarget, a page exported
// through a WIC bitmap render target, and the font library and picture store every page needs.
// No Direct3D device of its own: the Direct2D factory makes the window target, the exporter's
// target is software, and nothing this backend calls imports Direct3D.
//
// The types below this one stay public: the Direct2D-specific tests drive the canvas, the font
// library and the picture store directly.

#include <cstdint>
#include <memory>
#include <string>

#include <d2d1.h>
#include <wrl/client.h>

#include "ofd/display_list.hpp"
#include "render/backend.hpp"
#include "render/d2d/d2d_canvas.hpp"
#include "render/d2d/d2d_device.hpp"
#include "render/d2d/d2d_factory.hpp"
#include "render/d2d/d2d_fonts.hpp"
#include "render/d2d/d2d_images.hpp"

namespace ofd::render {

class D2dBackend final : public Backend {
 public:
  // Builds the factory and the objects every page needs -- the font library and the picture store
  // -- and throws RenderError when either cannot be made, which create_backend() reports as the
  // backend being unavailable. Nothing here is window-bound, so a
  // backend straight from here exports pages, and attach() adds the window surface.
  D2dBackend();

  BackendKind kind() const noexcept override;
  FontLibrary* font_library() noexcept override { return fonts_.get(); }

  bool attach(HWND hwnd, int width_px, int height_px, unsigned dpi) override;
  void detach() noexcept override;
  bool resize(int width_px, int height_px, unsigned dpi) override;

  Device* begin_frame(int width_px, int height_px, unsigned dpi,
                      std::uint32_t background) override;
  std::int32_t end_frame() override;
  bool needs_surface_recreation(std::int32_t status) const noexcept override;
  void recreate_surface_after_failure() override;

  void reset_document() override;

  bool render_page(const ofd::DisplayList& list, float scale, unsigned dpi, Bitmap* out,
                   std::string* error) override;

  // Test seams, each the only way to see a failure a machine that works cannot produce.
  //
  // `set_rebuild_failure_for_testing` makes building the font library throw, which is what a
  // rebuild failing part-way looks like: the factory made and nothing drawable built on it. It
  // is what reset_document() reports, and what makes create_backend() report that Direct2D is
  // unavailable. `set_target_failure_for_testing` makes the next window surface fail to be made,
  // which is the one thing surface recreation can fail at. Both last until cleared, are read
  // unsynchronised, and are only ever set by a test: the control is single-threaded, like the
  // window it paints.
  void set_rebuild_failure_for_testing(bool fail) noexcept { rebuild_fails_for_testing_ = fail; }
  void set_target_failure_for_testing(bool fail) noexcept { target_fails_for_testing_ = fail; }

  // What the backend holds right now, so a test can see that a window the host destroyed, and the
  // rebuild a control recovers from, left the surface the way the control says they did.
  bool has_surface_for_testing() const noexcept { return target_ != nullptr; }
  ID2D1HwndRenderTarget* target_for_testing() const noexcept { return target_.Get(); }
  D2dFontLibrary* fonts_for_testing() const noexcept { return fonts_.get(); }

 private:
  // The target's DIP against the caller's DIP: what the control's pages, which are measured in
  // DIP, have to be scaled by to be drawn at the window's DPI.
  float dpi_scale() const noexcept;

  // The window surface. Made for the size and DPI last reported, and only when there is a client
  // area to fill: an empty one is not a failure, it is a control that has not been sized yet.
  // Returns false when the surface cannot be made, and leaves the backend with none.
  bool make_target() noexcept;
  void release_target() noexcept;

  // The font library and the picture store: what every page needs, built on the factory and
  // rebuilt when a document is closed. Throws RenderError when a part cannot be made; a build
  // that fails leaves nothing behind.
  void create_render_objects();
  void release_render_objects() noexcept;

  // Declared first, so everything made through it is destroyed before it.
  std::unique_ptr<D2dFactory> factory_;
  // Declared before the pictures, so the pictures -- which belong to this
  // target -- are released before the target they were made on.
  Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> target_;
  std::unique_ptr<D2dFontLibrary> fonts_;
  std::unique_ptr<D2dImages> images_;
  HWND hwnd_{nullptr};
  // The client area the caller last reported, and the DPI the pages are scaled at. The target is
  // made at 96 DPI with one pixel per DIP, so the page scale carries the DPI and nothing is
  // scaled twice.
  int width_{0};
  int height_{0};
  unsigned dpi_{96};
  // The test seams above; false is the production behaviour.
  bool rebuild_fails_for_testing_{false};
  bool target_fails_for_testing_{false};
  // The frame between begin_frame() and end_frame(): the canvas painting into the target and the
  // device the caller paints through, made together and dropped by end_frame() -- the canvas first,
  // because a page that left a layer open has it popped by the canvas going away while the target's
  // drawing session is still open. Declared last, so both are gone before the target they belong
  // to. `drawing_` is whether a BeginDraw() is waiting for its EndDraw(): a frame that failed after
  // it began still has to end, and a frame that never began has nothing to end.
  std::unique_ptr<D2dCanvas> canvas_;
  std::unique_ptr<D2dDevice> device_;
  bool drawing_{false};
  // The status the first half of the frame failed with, answered by end_frame(): non-zero when the
  // surface could not be made or repaired, zero otherwise. A frame with nothing to present to is
  // zero, because it is not a failure.
  std::int32_t frame_failure_{0};
};

}  // namespace ofd::render
