#include "render/gdiplus/gdiplus_images.hpp"

#include <string>
#include <utility>

#include <shlwapi.h>
#include <wrl/client.h>

#include "render/image_mask.hpp"

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

// The picture redrawn into a bitmap whose pixels a caller can read and write -- one known layout,
// whatever the decoded file was: a palette, 24-bit, 32-bit straight alpha and premultiplied all
// come out the same. Keying and masking both need the pixels, and a picture that cannot be redrawn
// answers null rather than being drawn as stored.
std::unique_ptr<Gdiplus::Bitmap> as_argb_bitmap(Gdiplus::Image* picture) {
  if (picture == nullptr) {
    return nullptr;
  }
  const INT width = static_cast<INT>(picture->GetWidth());
  const INT height = static_cast<INT>(picture->GetHeight());
  if (width <= 0 || height <= 0) {
    return nullptr;
  }
  std::unique_ptr<Gdiplus::Bitmap> copy =
      std::make_unique<Gdiplus::Bitmap>(width, height, PixelFormat32bppARGB);
  if (copy->GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  Gdiplus::Graphics graphics(copy.get());
  if (graphics.GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  graphics.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
  if (graphics.DrawImage(picture, 0, 0, width, height) != Gdiplus::Ok) {
    return nullptr;
  }
  return copy;
}

}  // namespace

GdiPlusImage::GdiPlusImage(std::unique_ptr<Gdiplus::Image> image, std::size_t bytes, std::string key)
    : image_(std::move(image)), bytes_(bytes), key_(std::move(key)) {
  if (image_ != nullptr) {
    width_ = static_cast<int>(image_->GetWidth());
    height_ = static_cast<int>(image_->GetHeight());
  }
}

GdiPlusImages::GdiPlusImages(std::size_t budget_bytes) : ImageStore<GdiPlusImage>(budget_bytes) {}

const Image* GdiPlusImages::decode(std::string_view id, std::span<const std::byte> bytes,
                                   DecodeOptions options) {
  const std::string key = image_cache_key(id, options.key_near_white, {});
  if (const GdiPlusImage* const resident = find(key); resident != nullptr) {
    // A hit is the whole point of the cache: the file is not looked at.
    return resident;
  }
  // Nothing to decode: the layout pass could not read the file the document names, and the page
  // draws around the hole. It is not cached, because a later load may ship the file.
  if (bytes.empty()) {
    return nullptr;
  }
  std::unique_ptr<Gdiplus::Image> picture = decode_picture(bytes, options.key_near_white);
  if (picture == nullptr) {
    return nullptr;
  }
  const std::size_t decoded = static_cast<std::size_t>(picture->GetWidth()) *
                              static_cast<std::size_t>(picture->GetHeight()) * 4u;
  return add(key, std::make_unique<GdiPlusImage>(std::move(picture), decoded, key));
}

const Image* GdiPlusImages::masked(const Image& base, const Image& mask) {
  const auto* const picture = dynamic_cast<const GdiPlusImage*>(&base);
  const auto* const cut_by = dynamic_cast<const GdiPlusImage*>(&mask);
  if (picture == nullptr || cut_by == nullptr) {
    // A picture this store did not decode is one it cannot cut, and the caller draws `base` whole.
    return nullptr;
  }
  const std::string key = image_cache_key(picture->key(), false, cut_by->key());
  if (const GdiPlusImage* const resident = find(key); resident != nullptr) {
    return resident;
  }

  // The cut is a picture of its own: the base's pixels are copied, so the mask never touches the
  // picture the page draws unmasked elsewhere, and the copy is what the mask cuts.
  std::unique_ptr<Gdiplus::Bitmap> pixels = as_argb_bitmap(picture->image());
  if (pixels == nullptr) {
    return nullptr;
  }
  const INT width = static_cast<INT>(pixels->GetWidth());
  const INT height = static_cast<INT>(pixels->GetHeight());
  Gdiplus::Rect whole(0, 0, width, height);
  Gdiplus::BitmapData data{};
  if (pixels->LockBits(&whole, Gdiplus::ImageLockModeRead | Gdiplus::ImageLockModeWrite,
                       PixelFormat32bppARGB, &data) != Gdiplus::Ok) {
    return nullptr;
  }
  // The mask is a 二值图, so what it says about a pixel is a lit or a dark one; the shared helper
  // walks both pictures the way their own strides say, and a mask of another size is sampled. A
  // mask that cannot be converted or locked is no cut at all: answering the base whole would cache
  // an unmasked image under the masked key, and every later frame would show it.
  std::unique_ptr<Gdiplus::Bitmap> mask_pixels = as_argb_bitmap(cut_by->image());
  if (mask_pixels == nullptr) {
    static_cast<void>(pixels->UnlockBits(&data));
    return nullptr;
  }
  Gdiplus::Rect mask_whole(0, 0, static_cast<INT>(mask_pixels->GetWidth()),
                           static_cast<INT>(mask_pixels->GetHeight()));
  Gdiplus::BitmapData mask_data{};
  if (mask_pixels->LockBits(&mask_whole, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB,
                            &mask_data) != Gdiplus::Ok) {
    static_cast<void>(pixels->UnlockBits(&data));
    return nullptr;
  }
  const PixelView picture_view{static_cast<std::uint8_t*>(data.Scan0), static_cast<int>(width),
                               static_cast<int>(height),
                               static_cast<std::ptrdiff_t>(data.Stride)};
  const MaskView mask_view{static_cast<const std::uint8_t*>(mask_data.Scan0), mask_whole.Width,
                           mask_whole.Height, static_cast<std::ptrdiff_t>(mask_data.Stride)};
  const bool cut = apply_binary_mask(picture_view, mask_view);
  static_cast<void>(mask_pixels->UnlockBits(&mask_data));
  static_cast<void>(pixels->UnlockBits(&data));
  if (!cut) {
    // A cut that could not be made is no picture either, for the same reason.
    return nullptr;
  }
  const std::size_t decoded = static_cast<std::size_t>(width) *
                              static_cast<std::size_t>(height) * 4u;
  return add(key, std::make_unique<GdiPlusImage>(std::move(pixels), decoded, key));
}

void GdiPlusImages::reset() {
  ImageStore<GdiPlusImage>::reset();
}

std::unique_ptr<Gdiplus::Image> GdiPlusImages::decode_picture(std::span<const std::byte> encoded,
                                                              bool key_near_white) const {
  if (encoded.empty() || encoded.size() > kMaxEncodedBytes) {
    return nullptr;
  }

  // The encoded file is in memory already -- the layout pass read it out of the package -- so it is
  // decoded from a stream over those bytes and never from a file on disk. SHCreateMemStream makes
  // the stream at reference count one and that reference is the caller's, so it is attached rather
  // than handed to the ComPtr constructor, which would take one of its own and leave the stream --
  // and the copy of the encoded file it holds -- alive past this function. Owning the reference
  // here is what releases the stream at the end of the decode, after the read. Nothing asserts that
  // release: a stream outliving the decode is invisible to a pixel test, so the ownership verifies by
  // inspection. What this store's own tests do cover is an entry's place in the eviction order --
  // gdiplus_image_cache_evicts_the_least_recently_used.
  ComPtr<IStream> stream;
  stream.Attach(::SHCreateMemStream(reinterpret_cast<const BYTE*>(encoded.data()),
                                    static_cast<UINT>(encoded.size())));
  if (!stream) {
    return nullptr;
  }
  // The picture is decoded while the Image is being made. Bytes that are no image at all -- or one
  // of a format GDI+ does not know -- leave a failed object rather than an exception.
  std::unique_ptr<Gdiplus::Image> image = std::make_unique<Gdiplus::Image>(stream.Get());
  if (image->GetLastStatus() != Gdiplus::Ok || image->GetWidth() == 0 ||
      image->GetHeight() == 0) {
    return nullptr;
  }
  // A picture with its own alpha already says which pixels are paper, and redrawing it to key its
  // white would round every edge: only a picture that carries no alpha -- a scan, an 8-bit bitmap,
  // a JPEG -- is keyed out.
  if (!key_near_white || Gdiplus::IsAlphaPixelFormat(image->GetPixelFormat())) {
    return image;
  }
  std::unique_ptr<Gdiplus::Bitmap> pixels = as_argb_bitmap(image.get());
  if (pixels == nullptr) {
    return nullptr;
  }
  const UINT width = static_cast<UINT>(pixels->GetWidth());
  const UINT height = static_cast<UINT>(pixels->GetHeight());
  Gdiplus::Rect whole(0, 0, static_cast<INT>(width), static_cast<INT>(height));
  Gdiplus::BitmapData data{};
  if (pixels->LockBits(&whole, Gdiplus::ImageLockModeRead | Gdiplus::ImageLockModeWrite,
                       PixelFormat32bppARGB, &data) != Gdiplus::Ok) {
    return nullptr;
  }
  for (UINT row = 0; row < height; ++row) {
    auto* const pixels_in_row =
        reinterpret_cast<BYTE*>(static_cast<BYTE*>(data.Scan0) + row * data.Stride);
    for (UINT column = 0; column < width; ++column) {
      BYTE* const pixel = pixels_in_row + column * 4u;
      if (pixel[0] >= kPaperThreshold && pixel[1] >= kPaperThreshold &&
          pixel[2] >= kPaperThreshold) {
        *reinterpret_cast<DWORD*>(pixel) = 0u;
      }
    }
  }
  static_cast<void>(pixels->UnlockBits(&data));
  return pixels;
}

}  // namespace ofd::render
