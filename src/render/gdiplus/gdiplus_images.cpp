#include "render/gdiplus/gdiplus_images.hpp"

#include <string>
#include <utility>

#include <shlwapi.h>
#include <wrl/client.h>

#include "render/image_mask.hpp"

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

// How near white a pixel has to be before a seal impression's paper is keyed out. A scanned paper
// is not exactly 255 after JPEG compression, and a colour the eye reads as paper is well above
// this; a stamp's own pale ink is below it.
constexpr BYTE kPaperThreshold = 245;

// The cache key: two decodes of the same file -- keyed and not, cut out by one mask or another --
// are two different pictures, so they cannot share an entry. A mask is part of the key because the
// same picture under two masks is two pictures, and the cost is the picture's, not the mask's.
std::string cache_key(std::string_view resource_id, bool key_near_white, std::string_view mask_key) {
  std::string key(resource_id);
  if (key_near_white) {
    key.push_back('\x01');
  }
  if (!mask_key.empty()) {
    key.push_back('\x02');
    key.append(mask_key);
  }
  return key;
}

// SHCreateMemStream makes a read-only IStream over a block of memory and takes the length as a
// UINT. The bytes it points at are the caller's, which outlive the whole of the decode.
constexpr std::size_t kMaxStreamBytes = 0xFFFFFFFFu;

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

GdiPlusImages::GdiPlusImages(std::size_t budget_bytes) : budget_bytes_(budget_bytes) {}

const Image* GdiPlusImages::decode(std::string_view id, std::span<const std::byte> bytes,
                                   DecodeOptions options) {
  const std::string key = cache_key(id, options.key_near_white, {});
  const std::unordered_map<std::string, Entry>::iterator found = entries_.find(key);
  if (found != entries_.end()) {
    // A hit is the whole point of the cache: the file is not looked at, and the entry becomes the
    // newest so the next eviction takes something else.
    lru_.splice(lru_.begin(), lru_, found->second.order);
    pinned_key_ = key;
    return found->second.picture.get();
  }
  // Nothing to decode: the layout pass could not read the file the document names, and the page
  // draws around the hole. It is not cached, because a later load may ship the file.
  if (bytes.empty()) {
    return nullptr;
  }
  return remember(key, decode_picture(bytes, options.key_near_white));
}

const Image* GdiPlusImages::masked(const Image& base, const Image& mask) {
  const auto* const picture = dynamic_cast<const GdiPlusImage*>(&base);
  const auto* const cut_by = dynamic_cast<const GdiPlusImage*>(&mask);
  if (picture == nullptr || cut_by == nullptr) {
    // A picture this store did not decode is one it cannot cut, and the caller draws `base` whole.
    return nullptr;
  }
  const std::string key = cache_key(picture->key(), false, cut_by->key());
  if (const std::unordered_map<std::string, Entry>::iterator found = entries_.find(key);
      found != entries_.end()) {
    lru_.splice(lru_.begin(), lru_, found->second.order);
    pinned_key_ = key;
    return found->second.picture.get();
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
  return remember(key, std::move(pixels));
}

const GdiPlusImage* GdiPlusImages::remember(std::string key,
                                            std::unique_ptr<Gdiplus::Image> picture) {
  if (picture == nullptr) {
    return nullptr;
  }
  const std::size_t bytes = static_cast<std::size_t>(picture->GetWidth()) *
                            static_cast<std::size_t>(picture->GetHeight()) * 4u;
  auto decoded = std::make_unique<GdiPlusImage>(std::move(picture), bytes, key);
  const GdiPlusImage* const resident = decoded.get();
  lru_.push_front(key);
  entries_.emplace(lru_.front(), Entry{std::move(decoded), lru_.begin()});
  used_bytes_ += bytes;

  // The cap is soft. The picture just decoded is already answered below, so it is never the one
  // evicted; only the older entries go, oldest first, until what is left fits. The entry the
  // preceding decode answered stays too: the translator decodes a picture and then its mask before
  // asking for the cut, and the base picture must still be there when it does.
  while (used_bytes_ > budget_bytes_ && entries_.size() > 1) {
    if (!pinned_key_.empty() && lru_.back() == pinned_key_) {
      break;
    }
    evict_oldest();
  }
  pinned_key_ = key;
  return resident;
}

void GdiPlusImages::reset() {
  entries_.clear();
  lru_.clear();
  used_bytes_ = 0;
  pinned_key_.clear();
}

void GdiPlusImages::evict_oldest() {
  const std::unordered_map<std::string, Entry>::iterator oldest = entries_.find(lru_.back());
  if (oldest == entries_.end()) {
    // A name the map no longer holds is bookkeeping, not an entry: drop it and say nothing was
    // evicted, so that the loop that called this still sees the list shrink instead of spinning on
    // the same stale name.
    lru_.pop_back();
    return;
  }
  used_bytes_ -= oldest->second.picture->bytes();
  entries_.erase(oldest);
  lru_.pop_back();
}

std::unique_ptr<Gdiplus::Image> GdiPlusImages::decode_picture(std::span<const std::byte> encoded,
                                                              bool key_near_white) const {
  if (encoded.empty() || encoded.size() > kMaxStreamBytes) {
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
