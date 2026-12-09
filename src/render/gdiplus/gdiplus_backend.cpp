#include "render/gdiplus/gdiplus_backend.hpp"

#include <cmath>
#include <cstddef>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <string>

#include "ofd/paint_page.hpp"
#include "render/gdiplus/gdiplus_canvas.hpp"
#include "render/gdiplus/gdiplus_device.hpp"

namespace ofd::render {
namespace {

// What a window without a usable DPI is measured at.
constexpr unsigned kBaseDpi = 96;

// GDI+ is started once for the process and never shut down. A shutdown would have to be ordered
// against every bitmap, graphics and font still alive -- the process-wide ones the test harness
// keeps among them -- and a process exit reclaims all of it anyway. The token is therefore the
// process's for as long as it runs, and zero is what a failed start leaves behind.
ULONG_PTR gdiplus_token() {
  static const ULONG_PTR token = [] {
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR started = 0;
    return Gdiplus::GdiplusStartup(&started, &input, nullptr) == Gdiplus::Ok ? started : 0;
  }();
  return token;
}

// The GDI+ status a failure message carries: the number is what a bug report can be looked up
// with, where the enum names are not printed by anything.
std::string status_text(Gdiplus::Status status) {
  return std::string(" (GDI+ status ") + std::to_string(static_cast<int>(status)) + ')';
}

// A backend status is a Gdiplus::Status for this backend; the interface only promises the
// backend's own code, so it is widened and narrowed here rather than spelled out at every return.
std::int32_t status_of(Gdiplus::Status status) noexcept {
  return static_cast<std::int32_t>(status);
}

// A canvas smaller than one pixel still needs a pixel, and the pixel count is what a bitmap has
// to be.
int canvas_pixels(float dip, float scale) noexcept {
  const int pixels = static_cast<int>(std::lround(dip * scale));
  return pixels > 0 ? pixels : 1;
}

// Copies the pixels of `bitmap` out, one row at a time: a GDI+ surface's stride need not be the
// tightly packed width * 4 the export hands its caller.
bool read_pixels(Gdiplus::Bitmap& bitmap, Bitmap* out) {
  if (out == nullptr) {
    return false;
  }
  *out = Bitmap{};
  const int width = static_cast<int>(bitmap.GetWidth());
  const int height = static_cast<int>(bitmap.GetHeight());
  if (width <= 0 || height <= 0) {
    return false;
  }
  Gdiplus::Rect area(0, 0, width, height);
  Gdiplus::BitmapData data{};
  if (bitmap.LockBits(&area, Gdiplus::ImageLockModeRead, PixelFormat32bppPARGB, &data) !=
      Gdiplus::Ok) {
    return false;
  }
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4;
  const bool packed = data.Stride > 0 && static_cast<std::size_t>(data.Stride) >= row_bytes;
  if (packed) {
    out->pixels.resize(row_bytes * static_cast<std::size_t>(height));
    for (int row = 0; row < height; ++row) {
      std::memcpy(out->pixels.data() + static_cast<std::size_t>(row) * row_bytes,
                  static_cast<const std::uint8_t*>(data.Scan0) +
                      static_cast<std::size_t>(row) * static_cast<std::size_t>(data.Stride),
                  row_bytes);
    }
    out->width = width;
    out->height = height;
    out->stride = static_cast<int>(row_bytes);
  }
  // The pixels are already copied out, so a failed unlock costs the surface, not the page.
  static_cast<void>(bitmap.UnlockBits(&data));
  if (!packed) {
    *out = Bitmap{};
  }
  return packed;
}

}  // namespace

GdiPlusBackend::GdiPlusBackend() {
  if (gdiplus_token() == 0) {
    throw std::runtime_error("GDI+ could not be started");
  }
}

GdiPlusBackend::~GdiPlusBackend() = default;

BackendKind GdiPlusBackend::kind() const noexcept { return BackendKind::GdiPlus; }

float GdiPlusBackend::dpi_scale() const noexcept {
  return static_cast<float>(dpi_) / static_cast<float>(kBaseDpi);
}

std::unique_ptr<GdiPlusBackend::GdiPlusSurface> GdiPlusBackend::make_surface(int width,
                                                                            int height) {
  if (width <= 0 || height <= 0) {
    return nullptr;
  }
  auto surface = std::make_unique<GdiPlusSurface>();
  surface->backbuffer = std::make_unique<Gdiplus::Bitmap>(width, height, PixelFormat32bppPARGB);
  if (surface->backbuffer->GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  surface->canvas.reset(Gdiplus::Graphics::FromImage(surface->backbuffer.get()));
  if (surface->canvas == nullptr || surface->canvas->GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  return surface;
}

void GdiPlusBackend::rebuild_surface() noexcept {
  surface_.reset();
  // The frame's view of the surface goes with it, for the same reason.
  canvas_.reset();
  device_.reset();
  drawing_ = false;
  if (width_ <= 0 || height_ <= 0) {
    return;
  }
  try {
    surface_ = make_surface(width_, height_);
  } catch (const std::exception&) {
    surface_.reset();
  }
}

bool GdiPlusBackend::attach(HWND hwnd, int width_px, int height_px, unsigned dpi) {
  if (hwnd == nullptr) {
    return false;
  }
  surface_.reset();
  canvas_.reset();
  device_.reset();
  drawing_ = false;
  hwnd_ = hwnd;
  width_ = width_px > 0 ? width_px : 0;
  height_ = height_px > 0 ? height_px : 0;
  dpi_ = dpi != 0 ? dpi : kBaseDpi;
  if (width_ <= 0 || height_ <= 0) {
    // An empty client area has nothing to present to yet: the surface follows the first size.
    return true;
  }
  surface_ = make_surface(width_, height_);
  return surface_ != nullptr;
}

void GdiPlusBackend::detach() noexcept {
  surface_.reset();
  // A canvas drawing into a surface that has gone is a call into freed memory.
  canvas_.reset();
  device_.reset();
  drawing_ = false;
  hwnd_ = nullptr;
  width_ = 0;
  height_ = 0;
}

bool GdiPlusBackend::resize(int width_px, int height_px, unsigned dpi) {
  width_ = width_px > 0 ? width_px : 0;
  height_ = height_px > 0 ? height_px : 0;
  dpi_ = dpi != 0 ? dpi : kBaseDpi;
  if (hwnd_ == nullptr || width_ <= 0 || height_ <= 0) {
    // Nothing to resize: there is no window to present to, or no client area to fill. A surface
    // that is standing belongs to a window the caller is done with, so it goes too.
    surface_.reset();
    return true;
  }
  if (surface_ != nullptr && surface_->backbuffer->GetWidth() == static_cast<UINT>(width_) &&
      surface_->backbuffer->GetHeight() == static_cast<UINT>(height_)) {
    // The buffer is already the size the client reports: a move that left the size alone must not
    // cost a buffer allocation.
    return true;
  }
  // The buffer is made again rather than stretched, so the next frame fills the client area
  // exactly and nothing of the frame before it survives outside the new one.
  rebuild_surface();
  return surface_ != nullptr;
}

Device* GdiPlusBackend::begin_frame(int width_px, int height_px, unsigned dpi,
                                    std::uint32_t background) {
  frame_failure_ = 0;
  if (hwnd_ == nullptr || width_px <= 0 || height_px <= 0) {
    // Nothing to present to: a control whose window is gone, or whose client area is empty, has
    // no frame to present and says so the way a frame with nothing on it does.
    return nullptr;
  }
  width_ = width_px;
  height_ = height_px;
  dpi_ = dpi != 0 ? dpi : kBaseDpi;
  if (surface_ == nullptr) {
    // A surface GDI+ would not make on the way in is tried again here, the way any other failed
    // build is: a failed frame, never a blank one presented as success.
    rebuild_surface();
    if (surface_ == nullptr) {
      frame_failure_ = status_of(Gdiplus::GenericError);
      return nullptr;
    }
  }

  Gdiplus::Graphics& graphics = *surface_->canvas;
  Gdiplus::Status status = graphics.GetLastStatus();
  if (status == Gdiplus::Ok) {
    // The frame starts from its background: the pages are drawn over it in paint order. The
    // background is cleared opaque whatever alpha the frame carries, because the surface is
    // presented with its alpha ignored (the Direct2D target ignores it too): a host that zeroed
    // its options struct would otherwise present nothing, or blend stale content in.
    status = graphics.Clear(Gdiplus::Color(background | 0xFF000000u));
  }
  if (status != Gdiplus::Ok) {
    frame_failure_ = status_of(status);
    return nullptr;
  }

  try {
    // The canvas is a view of this surface and the page's offset, zoom and DPI travel in each
    // page's placement rather than on the graphics. It is stored -- not a temporary -- because it
    // is what the caller draws through until end_frame().
    canvas_ = std::make_unique<GdiPlusCanvas>(graphics, &fonts_);
    device_ = std::make_unique<GdiPlusDevice>(*canvas_, fonts_, images_, dpi_scale());
  } catch (const std::exception&) {
    // A surface that cannot be drawn on is a failed frame, and one end_frame() still ends: the
    // caller's next frame builds the surface again rather than being painted onto a canvas that
    // does not exist.
    canvas_.reset();
    device_.reset();
    frame_failure_ = status_of(Gdiplus::GenericError);
    return nullptr;
  }
  drawing_ = true;
  return device_.get();
}

std::int32_t GdiPlusBackend::end_frame() {
  if (!drawing_) {
    // No frame in flight: there is nothing left to present, and the surface is left as it is. The
    // contract is one end_frame() per begin_frame(); a caller that breaks it is answered rather
    // than left with a backend that cannot paint the next pair.
    return frame_failure_;
  }
  drawing_ = false;
  // The canvas goes before the blit: a page that ended with a group open has it blended back by the
  // canvas going away, while the surface it blends into is still there. A canvas allocates a path,
  // a brush and a pen per item and a surface per open group, so a page that threw partway through
  // leaves the frame half drawn -- the frame is the boundary for it, and the caller's error is what
  // says so.
  canvas_.reset();
  device_.reset();

  const HDC hdc = ::GetDC(hwnd_);
  if (hdc == nullptr) {
    return status_of(Gdiplus::Win32Error);
  }
  Gdiplus::Status status = Gdiplus::Ok;
  {
    // One blit is the whole of presenting: the window shows the buffer as it stands, never the
    // individual drawing calls as they land.
    Gdiplus::Graphics screen(hdc);
    status = screen.GetLastStatus();
    if (status == Gdiplus::Ok) {
      status = screen.DrawImage(surface_->backbuffer.get(), 0, 0, width_, height_);
    }
  }
  ::ReleaseDC(hwnd_, hdc);
  return status_of(status);
}

bool GdiPlusBackend::lost(std::int32_t status) const noexcept {
  // GDI+ has no device to lose: there is no hardware state behind a surface, only the memory a
  // bitmap took and the device context a window gave. So every failure a frame comes back with is
  // a surface failure, and building the surface again is the answer to all of them. A frame that
  // painted is zero, and zero is not one.
  return status != 0;
}

void GdiPlusBackend::recover() {
  // The same path as a resize, at the client size last reported: whatever the surface was, it is a
  // new one afterwards, and a rebuild that fails leaves none for the next paint to report.
  rebuild_surface();
}

void GdiPlusBackend::reset_document() {
  // The pictures decoded and the fonts registered out of the document that was open go with it; the
  // new document decodes its own bytes and registers its own files the first time a page shows one.
  // The fonts are dropped rather than left registered, because a collection holds the memory it read
  // them from for as long as it lives: keeping it would keep a closed document's files alive. The
  // surface outlives documents, because what it holds -- a blank buffer -- belongs to the window.
  fonts_.reset();
  images_.reset();
}

bool GdiPlusBackend::render_page(const ofd::DisplayList& list, float scale, unsigned dpi,
                                 Bitmap* out, std::string* error) {
  // The pixel size comes straight from `scale`: the caller has already folded the DPI into it, so
  // applying `dpi` here would scale the page twice.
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

  // Everything past this point allocates -- the page bitmap, a group's surface, the strings a
  // failure carries, the pixel copy -- so it is wrapped the way D2dBackend::render_page wraps its
  // own: one interface, one answer to a failure it does not otherwise report.
  try {
    const int width = canvas_pixels(list.width_dip, scale);
    const int height = canvas_pixels(list.height_dip, scale);
    Gdiplus::Bitmap page(width, height, PixelFormat32bppPARGB);
    const Gdiplus::Status created = page.GetLastStatus();
    if (created != Gdiplus::Ok) {
      if (error != nullptr) {
        *error = "the page bitmap could not be made" + status_text(created);
      }
      return false;
    }

    Gdiplus::Status drawn = Gdiplus::Ok;
    {
      // The drawing session is scoped to the page: the canvas and the graphics over the bitmap are
      // gone before its pixels are copied out.
      Gdiplus::Graphics graphics(&page);
      drawn = graphics.GetLastStatus();
      if (drawn == Gdiplus::Ok) {
        // An export is a page on paper, not a layer to be composited later: it starts from opaque
        // white and every draw lands on that.
        drawn = graphics.Clear(Gdiplus::Color(0xFFFFFFFFu));
      }
      if (drawn == Gdiplus::Ok) {
        try {
          // The export's ratio is the whole DIP-to-pixel scale here; the placement's own scale is 1
          // because the list is rasterised at the ratio it was asked for.
          GdiPlusCanvas canvas(graphics, &fonts_);
          GdiPlusDevice device(canvas, fonts_, images_, scale);
          ofd::paint_page(list, device, ofd::PagePlacement{&list, 0.0f, 0.0f, 1.0f});
        } catch (const std::exception&) {
          drawn = Gdiplus::GenericError;
        }
      }
    }
    if (drawn != Gdiplus::Ok) {
      if (error != nullptr) {
        *error = "the page could not be drawn" + status_text(drawn);
      }
      return false;
    }
    if (!read_pixels(page, out)) {
      if (error != nullptr) {
        *error = "the rendered page could not be read back";
      }
      return false;
    }
    return true;
  } catch (const std::exception& failure) {
    *out = Bitmap{};
    if (error != nullptr) {
      *error = failure.what();
    }
    return false;
  }
}

bool GdiPlusBackend::surface_bitmap_for_testing(Bitmap* out) const {
  if (surface_ == nullptr || surface_->backbuffer == nullptr) {
    return false;
  }
  return read_pixels(*surface_->backbuffer, out);
}

}  // namespace ofd::render
