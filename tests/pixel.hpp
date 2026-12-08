#pragma once

// Offscreen pixel testing: render a display list into a WIC bitmap and read the pixels
// back. The point is to check what the backend actually put on the surface, not what
// calls it made, so a test can assert "the centre of that rectangle is red" without a
// window, a swap chain or a GPU.

#include <cstdint>
#include <vector>

#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "ofd/display_list.hpp"
#include "render/backend.hpp"

namespace ofd::render {
class D2dFactory;
class D2dFontLibrary;
class D2dImages;
}

namespace ofd::test {

// A WIC bitmap with a Software render target over it: the same pair the export path draws
// through, and the only kind of target a Direct2D 1.0 bitmap can be read back from. The bitmap
// is held here because the target writes into it -- a target whose bitmap went away has nowhere
// to put its pixels.
struct WicTarget {
  Microsoft::WRL::ComPtr<IWICBitmap> bitmap;
  Microsoft::WRL::ComPtr<ID2D1RenderTarget> target;

  ID2D1RenderTarget* get() const noexcept { return target.Get(); }
};

// A `width` by `height` 96-DPI premultiplied BGRA target over a fresh WIC bitmap, made by
// `factory`. Throws std::runtime_error when either half cannot be made.
WicTarget make_wic_target(ofd::render::D2dFactory& factory, int width, int height);

// The factory the harness draws with, and the one a test that needs its own picture store or target
// builds them from: a Direct2D bitmap belongs to the target that made it, so a store and the
// target it serves have to come from one factory.
ofd::render::D2dFactory& render_factory();

// One rendered canvas. `px` holds `h` rows of `w` pixels, four bytes each in the
// premultiplied blue, green, red, alpha order a 32bppPBGRA WIC surface stores -- the same
// byte order as the 0xAARRGGBB words the display list carries.
struct Bitmap {
  int w{0};
  int h{0};
  std::vector<std::uint8_t> px;

  // The four bytes of pixel (x, y), or nullptr outside the canvas.
  const std::uint8_t* at(int x, int y) const;
};

// The pixels `target` has drawn, `width` by `height`, in this file's layout. A Direct2D 1.0 bitmap
// cannot be mapped by the CPU, so they come back through the WIC bitmap under the target. Throws
// std::runtime_error when the lock or the copy fails.
Bitmap read_target(WicTarget& target, int width, int height);

// Draws `list` through `ofd::paint_page` and a D2dCanvas into a 32bppPBGRA WIC surface of
// `width_dip * scale` by `height_dip * scale` pixels, cleared to opaque white first, and copies
// the result out: the same software target export uses, so what a test sees is what a host gets.
// `fonts` is the library the text runs are shaped with; without one, the harness lends its own.
// `images` is the store the image items are decoded through; without one, the harness lends its
// own, so a list carrying image bytes draws either way. `offset_y_dip` is the page's placement
// below the one above it, so a test can check that the draw puts the page where the caller
// pointed it. Throws std::runtime_error when the target or the read-back fails.
Bitmap render_display_list(const ofd::DisplayList& list, float scale,
                           ofd::render::D2dFontLibrary* fonts = nullptr,
                           ofd::render::D2dImages* images = nullptr,
                           float offset_y_dip = 0.0f);

// Renders `list` through a backend of `kind` -- the export path a host takes, rather than the
// harness's own Direct2D context -- on a fresh backend made for the call, and returns the page in
// this file's layout. The backend's rows are copied through its stride, so the result is the same
// tightly packed canvas render_display_list returns. Throws std::runtime_error when no backend of
// that kind can be created, or when it cannot render the page.
Bitmap render_page_with(ofd::render::BackendKind kind, const ofd::DisplayList& list, float scale);

// Number of pixels whose red, green and blue channels are all within `tol` of the given
// values. Alpha is not compared: the canvas starts opaque white and stays opaque.
int count_pixels_near(const Bitmap& b, std::uint8_t r, std::uint8_t g, std::uint8_t bl, int tol);

}  // namespace ofd::test
