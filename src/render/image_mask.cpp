#include "render/image_mask.hpp"

// A mask pixel's red is where the picture's shows through: the value the 二值图 stores is the same
// in all three channels of a colour decode and the only channel of a grey one, so one channel is
// the whole answer and the middle of the range is the threshold -- a decoder that resamples a
// one-bit file can write values either side of it, and 128 is where black stops.
namespace {

constexpr unsigned kLightMask = 128;

// Which row or column of a mask that is not the picture's size answers for one of the picture's.
// Nearest-neighbour, so a mask edge falls between two picture pixels and nowhere in between.
int sample_index(int index, int picture_size, int mask_size) noexcept {
  if (mask_size <= 1) {
    return 0;
  }
  const int sampled = static_cast<int>(static_cast<long long>(index) * mask_size / picture_size);
  return sampled < mask_size ? sampled : mask_size - 1;
}

// The first row's address and the step to the next one, for a stride a decoder may have written
// negative: rows run top-down in the picture's own order either way.
std::ptrdiff_t row_step(std::ptrdiff_t stride) noexcept {
  return stride < 0 ? -stride : stride;
}

}  // namespace

namespace ofd::render {

bool apply_binary_mask(const PixelView& picture, const MaskView& mask) noexcept {
  if (picture.pixels == nullptr || mask.pixels == nullptr || picture.width <= 0 ||
      picture.height <= 0 || mask.width <= 0 || mask.height <= 0 ||
      row_step(picture.stride) < static_cast<std::ptrdiff_t>(picture.width) * 4 ||
      row_step(mask.stride) < static_cast<std::ptrdiff_t>(mask.width) * 4) {
    return false;
  }

  // A row is reached by adding the stride as written, so a decoder that hands its rows bottom-up --
  // a negative stride -- walks backwards from the address it gave, which is how Direct2D and GDI+
  // both describe one.
  for (int row = 0; row < picture.height; ++row) {
    std::uint8_t* const picture_row =
        picture.pixels + static_cast<std::ptrdiff_t>(row) * picture.stride;
    const std::uint8_t* const mask_row =
        mask.pixels + static_cast<std::ptrdiff_t>(sample_index(row, picture.height, mask.height)) *
                          mask.stride;
    for (int column = 0; column < picture.width; ++column) {
      const std::size_t mask_at =
          static_cast<std::size_t>(sample_index(column, picture.width, mask.width)) * 4u;
      if (mask_row[mask_at + 2u] >= kLightMask) {
        continue;
      }
      std::uint8_t* const pixel = picture_row + static_cast<std::size_t>(column) * 4u;
      pixel[0] = 0;
      pixel[1] = 0;
      pixel[2] = 0;
      pixel[3] = 0;
    }
  }
  return true;
}

}  // namespace ofd::render
