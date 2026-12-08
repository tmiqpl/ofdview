#include "pixel.hpp"

#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

#include "render/d2d_factory.hpp"
#include "render/d2d_renderer.hpp"
#include "render/font_provider.hpp"
#include "render/image_cache.hpp"

namespace ofd::test {
namespace {

using Microsoft::WRL::ComPtr;

[[noreturn]] void throw_hresult(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  throw std::runtime_error(std::string(what) + " failed (HRESULT " + code + ')');
}

void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    throw_hresult(what, hr);
  }
}

// The cache a caller does not bring its own one to. It lives as long as the factory, so a
// page redrawn by one test does not evict another test's images.
ofd::render::ImageCache& shared_image_cache() {
  static ofd::render::ImageCache cache(render_factory());
  return cache;
}

// The bitmap covers the display list's canvas at `scale`, and a canvas smaller than one
// pixel still needs a pixel.
int canvas_pixels(float dip, float scale) {
  const int pixels = static_cast<int>(std::lround(dip * scale));
  return pixels > 0 ? pixels : 1;
}

// Copies `height` rows of `width` four-byte pixels out of a mapped target.
Bitmap copy_rows(const BYTE* data, UINT stride, int width, int height) {
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4;
  if (stride < row_bytes) {
    throw std::runtime_error("the mapped target has a stride smaller than its width");
  }
  Bitmap result;
  result.w = width;
  result.h = height;
  result.px.resize(row_bytes * static_cast<std::size_t>(height));
  for (int y = 0; y < height; ++y) {
    std::memcpy(result.px.data() + static_cast<std::size_t>(y) * row_bytes,
                data + static_cast<std::size_t>(y) * stride, row_bytes);
  }
  return result;
}

}  // namespace

WicTarget make_wic_target(ofd::render::D2dFactory& factory, int width, int height) {
  WicTarget made;
  check(factory.wic()->CreateBitmap(static_cast<UINT>(width), static_cast<UINT>(height),
                                    GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                                    made.bitmap.GetAddressOf()),
        "IWICImagingFactory::CreateBitmap");
  const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_DEFAULT,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f,
      D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
  check(factory.factory()->CreateWicBitmapRenderTarget(made.bitmap.Get(), properties,
                                                       made.target.GetAddressOf()),
        "ID2D1Factory::CreateWicBitmapRenderTarget");
  return made;
}

ofd::render::D2dFactory& render_factory() {
  static ofd::render::D2dFactory factory = ofd::render::D2dFactory::create();
  return factory;
}

const std::uint8_t* Bitmap::at(int x, int y) const {
  if (x < 0 || y < 0 || x >= w || y >= h) {
    return nullptr;
  }
  const std::size_t offset = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                              static_cast<std::size_t>(x)) * 4;
  return px.data() + offset;
}

Bitmap read_target(WicTarget& target, int width, int height) {
  ComPtr<IWICBitmapLock> lock;
  const WICRect whole{0, 0, width, height};
  check(target.bitmap->Lock(&whole, WICBitmapLockRead, lock.GetAddressOf()), "IWICBitmap::Lock");
  UINT stride = 0;
  UINT available = 0;
  BYTE* data = nullptr;
  check(lock->GetStride(&stride), "IWICBitmapLock::GetStride");
  check(lock->GetDataPointer(&available, &data), "IWICBitmapLock::GetDataPointer");
  return copy_rows(data, stride, width, height);
}

Bitmap render_display_list(const ofd::DisplayList& list, float scale,
                           ofd::render::FontProvider* fonts,
                           ofd::render::ImageCache* images, float offset_y_dip) {
  const int width = canvas_pixels(list.width_dip, scale);
  const int height = canvas_pixels(list.height_dip, scale);

  // A WIC bitmap under a Direct2D render target is how a page is exported, and it needs no
  // graphics device of its own: what the harness sees is what render_page() hands a host.
  WicTarget target = make_wic_target(render_factory(), width, height);
  ID2D1RenderTarget* const surface = target.get();

  // The harness is the caller here, so it owns the draw session the renderer expects, and it is
  // also the caller whose transform the renderer has to compose with its own scale: a page
  // placed below another one is drawn by pre-translating the target.
  ofd::render::ImageCache& cache = images != nullptr ? *images : shared_image_cache();
  cache.set_target(surface);
  surface->BeginDraw();
  surface->Clear(D2D1::ColorF(D2D1::ColorF::White));
  surface->SetTransform(D2D1::Matrix3x2F::Translation(0.0f, offset_y_dip));
  ofd::render::D2dRenderer renderer(*render_factory().factory(), fonts, &cache);
  renderer.draw(list, surface, scale);
  check(surface->EndDraw(), "ID2D1RenderTarget::EndDraw");
  surface->SetTransform(D2D1::Matrix3x2F::Identity());
  cache.clear_target();

  // The pixels come back through WIC: a Direct2D 1.0 bitmap cannot be mapped by the CPU.
  return read_target(target, width, height);
}

Bitmap render_page_with(ofd::render::BackendKind kind, const ofd::DisplayList& list, float scale) {
  std::string error;
  const std::unique_ptr<ofd::render::Backend> backend = ofd::render::create(kind, false, &error);
  if (backend == nullptr) {
    throw std::runtime_error(std::string("no ") + std::string(ofd::render::to_string(kind)) +
                             " backend to render with: " + error);
  }
  ofd::render::Bitmap rendered;
  if (!backend->render_page(list, scale, 96, &rendered, &error)) {
    throw std::runtime_error("rendering the page failed: " + error);
  }
  const std::size_t row_bytes = static_cast<std::size_t>(rendered.width) * 4;
  if (rendered.stride < 0 || static_cast<std::size_t>(rendered.stride) < row_bytes) {
    throw std::runtime_error("the rendered page has a stride smaller than its width");
  }
  Bitmap result;
  result.w = rendered.width;
  result.h = rendered.height;
  result.px.resize(row_bytes * static_cast<std::size_t>(rendered.height));
  for (int y = 0; y < rendered.height; ++y) {
    std::memcpy(result.px.data() + static_cast<std::size_t>(y) * row_bytes,
                rendered.pixels.data() + static_cast<std::size_t>(y) *
                                             static_cast<std::size_t>(rendered.stride),
                row_bytes);
  }
  return result;
}

int count_pixels_near(const Bitmap& b, std::uint8_t r, std::uint8_t g, std::uint8_t bl,
                      int tol) {
  int count = 0;
  for (int y = 0; y < b.h; ++y) {
    for (int x = 0; x < b.w; ++x) {
      const std::uint8_t* p = b.at(x, y);
      if (p == nullptr) {
        continue;
      }
      if (std::abs(static_cast<int>(p[2]) - static_cast<int>(r)) <= tol &&
          std::abs(static_cast<int>(p[1]) - static_cast<int>(g)) <= tol &&
          std::abs(static_cast<int>(p[0]) - static_cast<int>(bl)) <= tol) {
        ++count;
      }
    }
  }
  return count;
}

}  // namespace ofd::test
