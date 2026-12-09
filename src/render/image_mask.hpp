#pragma once

// Cutting a picture out with its `ImageMask`. 表 43 makes the mask a 二值图 -- a picture of two
// values -- of the same size as the picture it masks: a light pixel shows the picture there, a
// dark one hides it. Both decoders hand their pixels through here, so the rule is one rule
// however the pixels arrived, and the pixels are in the layout both of them produce: four bytes a
// pixel, blue first, top row first.

#include <cstddef>
#include <cstdint>

namespace ofd::render {

// A picture's decoded pixels, writable. `stride` is signed because a decoder may hand its rows
// bottom-up -- a negative stride walks backwards from the last row -- and a mask that walked the
// wrong way through a bitmap would corrupt whatever the heap put next to it.
struct PixelView {
  std::uint8_t* pixels{nullptr};
  int width{0};
  int height{0};
  std::ptrdiff_t stride{0};
};

// The mask's decoded pixels, which a picture of another size samples.
struct MaskView {
  const std::uint8_t* pixels{nullptr};
  int width{0};
  int height{0};
  std::ptrdiff_t stride{0};
};

// Hides the part of `picture` its mask hides: a dark mask pixel clears the picture's pixel to
// transparent black, and a light one leaves it as it was. A mask of another size is sampled
// nearest-neighbour, so a cut stays on the mask's own edge rather than fading across the pixels
// around it. A cut-out is all a 二值图 can ask for, which is why the picture's own alpha is not
// scaled: a mask pixel is black or white, and nothing in between.
//
// Answers false when either view is unusable -- no pixels, no area, a stride too short for its
// width -- and leaves the picture untouched: a mask that cannot be read must not cost the picture
// it was meant to cut.
bool apply_binary_mask(const PixelView& picture, const MaskView& mask) noexcept;

}  // namespace ofd::render
