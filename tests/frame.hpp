#pragma once

// One frame as the tests hand it to a backend: the pages to paint, in paint order, and the colour
// behind them. It lives here because the tests are its only users -- the control builds a
// vector<PagePlacement> and calls begin_frame()/paint_page() directly, and the export builds one
// page -- so a production header that declared it would be a shape no production code fills.

#include <cstdint>
#include <span>

#include "ofd/paint_page.hpp"

namespace ofd::test {

struct Frame {
  std::span<const PagePlacement> pages;
  // 0xAARRGGBB, the order the display list carries, which is B,G,R,A once it is a pixel in the
  // surface. Opaque white by default. The alpha is not used: both backends present an opaque
  // surface.
  std::uint32_t background_bgra{0xFFFFFFFFu};
};

}  // namespace ofd::test
