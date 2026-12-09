#pragma once

// The pictures a backend can draw, and how it is asked to decode one. Decoding is the sink's own
// business -- WIC for the Direct2D backend, GDI+'s own codecs for the other, an image library for a
// future one -- so nothing here knows what a PNG is. What stays on the OFD side is which resource is
// wanted and whether a seal impression's paper shows through, which arrive as arguments to decode().

#include <cstddef>
#include <span>
#include <string_view>

#include "render/canvas.hpp"

namespace ofd::render {

// How to decode one picture.
struct DecodeOptions {
  // A seal impression is a picture of a stamp on its paper, and the paper is not part of the stamp:
  // key the near-white pixels out rather than laying a white box over whatever the stamp was put
  // on. False paints the picture exactly as it is stored.
  bool key_near_white{false};
};

// One decoded picture, owned by the Images that decoded it and drawn by draw_image().
class Image {
 public:
  virtual ~Image() = default;
  // In pixels.
  virtual int width() const noexcept = 0;
  virtual int height() const noexcept = 0;
};

// The pictures one device has decoded, keyed by resource id, so a page that draws the same resource
// twice decodes it once. Like FontLibrary it outlives a frame and is reset between documents.
class Images {
 public:
  virtual ~Images() = default;

  // `id` names the resource and `bytes` are the encoded file, so the sink never touches the
  // package or the disk. nullptr means these bytes are not a picture this sink can read, and the
  // caller then paints nothing.
  virtual const Image* decode(std::string_view id, std::span<const std::byte> bytes,
                              DecodeOptions options) = 0;
  // `base` cut out by the binary mask `mask`, as a picture of its own; nullptr when the mask cannot
  // be applied and the caller should draw `base` unmasked.
  virtual const Image* masked(const Image& base, const Image& mask) = 0;
  // Drops every picture decoded for the last document; the target it drew into is not its own.
  virtual void reset() = 0;
};

}  // namespace ofd::render
