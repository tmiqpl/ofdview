#include "render/d2d/d2d_backend.hpp"

#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <utility>

#include "ofd/paint_page.hpp"
#include "render/d2d/d2d_canvas.hpp"
#include "render/d2d/d2d_device.hpp"
#include "render/render_error.hpp"

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

// What a window without a usable DPI is measured at, and the DPI every render target works in:
// the control scales DPI itself -- every page is asked for at zoom times dpi / 96 -- so one DIP on
// a target is one pixel, whatever the monitor says.
constexpr unsigned kBaseDpi = 96;

[[noreturn]] void throw_hresult(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  throw RenderError(std::string(what) + " failed (HRESULT " + code + ')');
}

void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    throw_hresult(what, hr);
  }
}

// A backend status is an HRESULT for this backend; the interface only promises the backend's own
// code, so it is widened and narrowed here rather than spelled out at every return.
std::int32_t status_of(HRESULT hr) noexcept { return static_cast<std::int32_t>(hr); }

// The status end_frame() hands the caller: 0 for a frame that presented, and the failing HRESULT
// itself otherwise, which is what lost() reads. Direct2D 1.0's EndDraw presents the frame and
// reports the first failure in it, so a failure here is a frame that did not reach the window.
std::int32_t frame_status(HRESULT hr) noexcept {
  return SUCCEEDED(hr) ? 0 : static_cast<std::int32_t>(hr);
}

// The frame carries 0xAARRGGBB -- alpha in the top byte, then red, green and blue -- and
// Direct2D wants the four components separately.
D2D1_COLOR_F color_from_word(std::uint32_t word) noexcept {
  return D2D1_COLOR_F{static_cast<float>((word >> 16) & 0xFFu) / 255.0f,
                      static_cast<float>((word >> 8) & 0xFFu) / 255.0f,
                      static_cast<float>(word & 0xFFu) / 255.0f,
                      static_cast<float>((word >> 24) & 0xFFu) / 255.0f};
}

// A canvas smaller than one pixel still needs a pixel, and the pixel count is what a target
// bitmap has to be.
int canvas_pixels(float dip, float scale) noexcept {
  const int pixels = static_cast<int>(std::lround(dip * scale));
  return pixels > 0 ? pixels : 1;
}

}  // namespace

D2dBackend::D2dBackend() {
  factory_ = std::make_unique<D2dFactory>(D2dFactory::create());
  create_render_objects();
}

BackendKind D2dBackend::kind() const noexcept { return BackendKind::Direct2D; }

float D2dBackend::dpi_scale() const noexcept {
  return static_cast<float>(dpi_) / static_cast<float>(kBaseDpi);
}

void D2dBackend::create_render_objects() {
  // Reverse order of construction: the pictures are made through the factory, and the canvas that
  // draws with both is made per frame.
  images_.reset();
  fonts_.reset();
  if (rebuild_fails_for_testing_) {
    // The factory was made and the font library -- the first thing built on it -- could not be,
    // which is the shape of every real rebuild failure, from DirectWrite running out of memory to
    // a font collection that cannot be read. See set_rebuild_failure_for_testing.
    throw RenderError("the font library could not be created");
  }
  fonts_ = std::make_unique<D2dFontLibrary>();
  images_ = std::make_unique<D2dImages>(*factory_);
}

void D2dBackend::release_render_objects() noexcept {
  images_.reset();
  fonts_.reset();
}

bool D2dBackend::make_target() noexcept {
  release_target();
  if (hwnd_ == nullptr || width_ <= 0 || height_ <= 0) {
    // Nothing to present to yet: an empty client area leaves the surface to the first resize.
    return true;
  }
  if (target_fails_for_testing_) {
    return false;
  }
  // One DIP to a pixel: the pixels the caller asked for, at the DPI a target counts in. The page
  // scale carries the monitor's DPI, so the surface never has to.
  const D2D1_PIXEL_FORMAT pixel_format =
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE);
  const D2D1_RENDER_TARGET_PROPERTIES properties =
      D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, pixel_format,
                                   static_cast<float>(kBaseDpi), static_cast<float>(kBaseDpi),
                                   D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
  const D2D1_HWND_RENDER_TARGET_PROPERTIES window =
      D2D1::HwndRenderTargetProperties(hwnd_,
                                       D2D1::SizeU(static_cast<UINT32>(width_),
                                                   static_cast<UINT32>(height_)),
                                       D2D1_PRESENT_OPTIONS_NONE);
  ComPtr<ID2D1HwndRenderTarget> made;
  if (FAILED(factory_->factory()->CreateHwndRenderTarget(properties, window,
                                                         made.GetAddressOf()))) {
    return false;
  }
  target_ = std::move(made);
  return true;
}

void D2dBackend::release_target() noexcept {
  // The frame's view of the target goes with it: a canvas painting into a target that has been
  // released is a call into a target that is gone.
  canvas_.reset();
  device_.reset();
  drawing_ = false;
  target_.Reset();
  if (images_ != nullptr) {
    // The pictures were made on the target that is going: a Direct2D 1.0 bitmap is only usable by
    // the target that created it.
    images_->clear_target();
  }
}

bool D2dBackend::attach(HWND hwnd, int width_px, int height_px, unsigned dpi) {
  if (hwnd == nullptr) {
    return false;
  }
  hwnd_ = hwnd;
  width_ = width_px > 0 ? width_px : 0;
  height_ = height_px > 0 ? height_px : 0;
  dpi_ = dpi != 0 ? dpi : kBaseDpi;
  return make_target();
}

void D2dBackend::detach() noexcept {
  release_target();
  hwnd_ = nullptr;
  width_ = 0;
  height_ = 0;
}

bool D2dBackend::resize(int width_px, int height_px, unsigned dpi) {
  width_ = width_px > 0 ? width_px : 0;
  height_ = height_px > 0 ? height_px : 0;
  dpi_ = dpi != 0 ? dpi : kBaseDpi;
  if (!target_ || width_ <= 0 || height_ <= 0) {
    // Nothing to resize: the first paint after a size comes back makes a surface of that size.
    return true;
  }
  const D2D1_SIZE_U current = target_->GetPixelSize();
  if (current.width == static_cast<UINT32>(width_) &&
      current.height == static_cast<UINT32>(height_)) {
    return true;
  }
  const HRESULT hr =
      target_->Resize(D2D1::SizeU(static_cast<UINT32>(width_), static_cast<UINT32>(height_)));
  if (FAILED(hr)) {
    // A target whose device has left is not a resize failure: the next paint reports the loss and
    // the caller recovers, which is the one place it is handled. Any other failure leaves the
    // surface at the old size, and it is the next resize -- a size or a DPI change, not the next
    // paint -- that tries again.
    return lost(status_of(hr));
  }
  return true;
}

Device* D2dBackend::begin_frame(int width_px, int height_px, unsigned dpi,
                                std::uint32_t background) {
  frame_failure_ = 0;
  if (hwnd_ == nullptr || width_px <= 0 || height_px <= 0) {
    // Nothing to paint to: a control whose window is gone, or whose client area is empty, has no
    // frame to present and says so the way a frame with nothing on it does.
    return nullptr;
  }
  width_ = width_px;
  height_ = height_px;
  dpi_ = dpi != 0 ? dpi : kBaseDpi;
  if (!target_ && !make_target()) {
    // A surface that cannot be made is a failed frame, never a blank one presented as success --
    // that would leave the window white for every frame after. There is no target to hand back,
    // so the failure waits for end_frame(), which the caller still makes.
    frame_failure_ = frame_status(E_FAIL);
    return nullptr;
  }
  if (fonts_ == nullptr || images_ == nullptr) {
    // A document that was closed and could not be rebuilt leaves nothing to draw the pages with;
    // the frame builds it or says it cannot, rather than presenting the empty surface.
    try {
      create_render_objects();
    } catch (const std::exception&) {
      frame_failure_ = frame_status(E_FAIL);
      return nullptr;
    }
  }
  ID2D1HwndRenderTarget* const target = target_.Get();
  // The pictures are cached for one target at a time: this frame draws with the ones the window
  // made, and an export that ran since the last frame left none behind.
  images_->set_target(target);

  target->BeginDraw();
  // From here the target owes an EndDraw() whatever happens below: a session with no EndDraw is a
  // target that answers D2DERR_WRONG_STATE for this frame and every one after it.
  drawing_ = true;
  target->Clear(color_from_word(background));

  try {
    // The canvas is a view of this target, and the page's offset, zoom and DPI travel in each
    // page's placement rather than on the target's transform. It is stored -- not a temporary --
    // because it is what the caller draws through until end_frame().
    canvas_ = std::make_unique<D2dCanvas>(target, factory_->factory(), fonts_.get(), images_.get());
    device_ = std::make_unique<D2dDevice>(*canvas_, *fonts_, *images_, dpi_scale());
  } catch (const std::exception&) {
    // A target that cannot be drawn on is a failed frame; the session it began is still ended, by
    // end_frame(), so the surface is usable for the next one. Whichever half of the frame's view was
    // built goes with the failure: a canvas and a device left behind are handed to nobody, and the
    // next frame would find them over a target it is drawing into itself.
    canvas_.reset();
    device_.reset();
    frame_failure_ = frame_status(E_FAIL);
    return nullptr;
  }
  return device_.get();
}

std::int32_t D2dBackend::end_frame() {
  if (!drawing_) {
    // No frame in flight: there is nothing left to present, and the surface is left as it is. The
    // contract is one end_frame() per begin_frame(); a caller that breaks it is answered rather
    // than left with a backend that cannot paint the next pair.
    return frame_failure_;
  }
  drawing_ = false;
  // The canvas goes before EndDraw: a page that ended with a layer open has it popped by the canvas
  // going away, while the session is still open, and EndDraw on a target with a layer still pushed
  // fails the frame it is ending.
  canvas_.reset();
  device_.reset();
  // EndDraw flushes the frame and presents it: there is no Present() of a swap chain here, and a
  // target that has lost its device says so in this result.
  const HRESULT ended = target_->EndDraw();
  if (FAILED(ended)) {
    return frame_status(ended);
  }
  return frame_failure_;
}

bool D2dBackend::lost(std::int32_t status) const noexcept {
  // The one way a Direct2D 1.0 render target reports a device that left it: it has to be made
  // again, and everything bound to it with it.
  return status == status_of(D2DERR_RECREATE_TARGET);
}

void D2dBackend::recover() {
  // The target and the pictures made on it go; the factory and the fonts stay, because neither
  // belongs to a render target -- an embedded font registered before the loss is not registered
  // again. A surface that cannot be made leaves the backend with none, and the next paint says so
  // with a failure of its own, which is the path the caller already reports.
  release_target();
  if (hwnd_ == nullptr || width_ <= 0 || height_ <= 0) {
    return;
  }
  static_cast<void>(make_target());
}

void D2dBackend::reset_document() {
  // Registration is append-only on the font library the backend holds, so a new document gets a new
  // library and a new picture store. The window surface stays: it is not the document's.
  release_render_objects();
  create_render_objects();
}

bool D2dBackend::render_page(const ofd::DisplayList& list, float scale, unsigned dpi, Bitmap* out,
                             std::string* error) {
  // Direct2D takes the pixel size straight from `scale`: the target works at 96 DPI, so `dpi` --
  // what the caller measured that scale at, which a backend rasterising in DIP would need to be
  // told -- is already folded into it.
  static_cast<void>(dpi);
  if (error != nullptr) {
    error->clear();
  }
  if (out == nullptr) {
    if (error != nullptr) {
      *error = "render_page: no bitmap to fill";
    }
    return false;
  }
  *out = Bitmap{};
  if (!(scale > 0.0f) || !std::isfinite(scale)) {
    if (error != nullptr) {
      *error = "render_page: scale must be positive and finite";
    }
    return false;
  }
  if (!factory_ || fonts_ == nullptr || images_ == nullptr) {
    if (error != nullptr) {
      *error = "render_page: the Direct2D factory is not there";
    }
    return false;
  }

  // The pictures are cached per target, and this target is about to go away: whatever it had made
  // is dropped on the way out, so the window's own bitmaps are made again rather than handed over
  // as somebody else's.
  struct ClearTarget {
    explicit ClearTarget(D2dImages* store) noexcept : images(store) {}
    ClearTarget(const ClearTarget&) = delete;
    ClearTarget& operator=(const ClearTarget&) = delete;
    ~ClearTarget() {
      if (images != nullptr) {
        images->clear_target();
      }
    }
    D2dImages* images;
  } clear_images(images_.get());

  try {
    const int width = canvas_pixels(list.width_dip, scale);
    const int height = canvas_pixels(list.height_dip, scale);

    // The page is rasterised into a WIC bitmap: software rendering, no graphics device, and the
    // pixels are readable by the CPU without a second copy through a staging bitmap.
    ComPtr<IWICBitmap> pixels;
    check(factory_->wic()->CreateBitmap(static_cast<UINT>(width), static_cast<UINT>(height),
                                       GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                                       pixels.GetAddressOf()),
          "IWICImagingFactory::CreateBitmap");

    const D2D1_PIXEL_FORMAT pixel_format =
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    const D2D1_RENDER_TARGET_PROPERTIES properties =
        D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, pixel_format,
                                     static_cast<float>(kBaseDpi), static_cast<float>(kBaseDpi),
                                     D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
    ComPtr<ID2D1RenderTarget> target;
    check(factory_->factory()->CreateWicBitmapRenderTarget(pixels.Get(), properties,
                                                          target.GetAddressOf()),
          "ID2D1Factory::CreateWicBitmapRenderTarget");

    images_->set_target(target.Get());
    target->BeginDraw();
    target->Clear(color_from_word(0xFFFFFFFFu));
    {
      // The canvas is destroyed before EndDraw, so a page that ends with a layer open has it
      // popped inside the session. The export's ratio is the whole DIP-to-pixel scale here; the
      // placement's own scale is 1 because the list is rasterised at the ratio it was asked for.
      D2dCanvas page_canvas(target.Get(), factory_->factory(), fonts_.get(), images_.get());
      D2dDevice device(page_canvas, *fonts_, *images_, scale);
      ofd::paint_page(list, device, ofd::PagePlacement{&list, 0.0f, 0.0f, 1.0f});
    }
    check(target->EndDraw(), "ID2D1RenderTarget::EndDraw");
    images_->clear_target();

    const WICRect whole{0, 0, width, height};
    ComPtr<IWICBitmapLock> lock;
    check(pixels->Lock(&whole, WICBitmapLockRead, lock.GetAddressOf()), "IWICBitmap::Lock");
    UINT stride = 0;
    UINT available = 0;
    BYTE* data = nullptr;
    check(lock->GetStride(&stride), "IWICBitmapLock::GetStride");
    check(lock->GetDataPointer(&available, &data), "IWICBitmapLock::GetDataPointer");
    // The bitmap's stride need not be the tightly packed row the export hands its caller, so the
    // rows are copied one at a time.
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 4;
    if (data == nullptr || stride < row_bytes) {
      throw RenderError("the locked bitmap has a stride smaller than its width");
    }
    out->pixels.resize(row_bytes * static_cast<std::size_t>(height));
    for (int row = 0; row < height; ++row) {
      std::memcpy(out->pixels.data() + static_cast<std::size_t>(row) * row_bytes,
                  data + static_cast<std::size_t>(row) * stride, row_bytes);
    }

    out->width = width;
    out->height = height;
    out->stride = static_cast<int>(row_bytes);
    return true;
  } catch (const std::exception& failure) {
    *out = Bitmap{};
    if (error != nullptr) {
      *error = failure.what();
    }
    return false;
  }
}

}  // namespace ofd::render
