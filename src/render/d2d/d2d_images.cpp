#include "render/d2d/d2d_images.hpp"

#include <cstddef>
#include <string>
#include <utility>

#include "render/d2d/d2d_factory.hpp"
#include "render/image_mask.hpp"

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

// How near white a pixel has to be before a seal impression's paper is keyed out. A scanned paper
// is not exactly 255 after JPEG compression, and a colour the eye reads as paper is well above
// this; a stamp's own pale ink is below it.
constexpr unsigned kPaperThreshold = 245u;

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

// Whether the picture stores transparency of its own. A file that does says which pixels are paper
// and must be drawn as stored -- redrawing it to key its white would round every edge -- so keying
// is only for the pictures that carry no alpha channel: a scan, an 8-bit bitmap, a JPEG.
bool picture_has_alpha(IWICImagingFactory* wic, IWICBitmapFrameDecode* frame) {
  WICPixelFormatGUID format{};
  if (FAILED(frame->GetPixelFormat(&format))) {
    return false;
  }
  ComPtr<IWICComponentInfo> info;
  if (FAILED(wic->CreateComponentInfo(format, info.GetAddressOf()))) {
    return false;
  }
  ComPtr<IWICPixelFormatInfo2> pixels;
  if (FAILED(info->QueryInterface(IID_PPV_ARGS(pixels.GetAddressOf())))) {
    return false;
  }
  BOOL transparent = FALSE;
  if (FAILED(pixels->SupportsTransparency(&transparent))) {
    return false;
  }
  return transparent != FALSE;
}

// The bitmap is made 96 DPI and premultiplied BGRA, matching the surfaces the page is drawn onto:
// one bitmap pixel is then one DIP, so the bitmap's own rectangle is its pixel size whatever DPI the
// file records, and scaling it onto the destination is the only mapping the canvas has to do.
D2D1_BITMAP_PROPERTIES bitmap_properties() {
  return D2D1::BitmapProperties(
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
}

// A rectangle over the whole of a picture of that size.
WICRect whole_of(UINT width, UINT height) noexcept {
  return WICRect{0, 0, static_cast<INT>(width), static_cast<INT>(height)};
}

}  // namespace

D2dImages::D2dImages(D2dFactory& factory, std::size_t budget_bytes)
    : factory_(factory), budget_bytes_(budget_bytes) {}

D2dImage::D2dImage(ComPtr<IWICBitmap> pixels, int width, int height, std::size_t bytes,
                   std::string key)
    : pixels_(std::move(pixels)), width_(width), height_(height), bytes_(bytes),
      key_(std::move(key)) {}

ID2D1Bitmap* D2dImage::bitmap(ID2D1RenderTarget* target) const {
  if (target == nullptr || pixels_ == nullptr) {
    return nullptr;
  }
  if (target_ != target || bitmap_ == nullptr) {
    bitmap_.Reset();
    target_ = target;
    const D2D1_BITMAP_PROPERTIES properties = bitmap_properties();
    if (FAILED(target->CreateBitmapFromWicBitmap(pixels_.Get(), &properties,
                                                 bitmap_.GetAddressOf()))) {
      // The target refused the pixels: the page draws without this picture rather than failing.
      return nullptr;
    }
  }
  return bitmap_.Get();
}

void D2dImage::drop_bitmap() const noexcept {
  bitmap_.Reset();
  target_ = nullptr;
}

const Image* D2dImages::decode(std::string_view id, std::span<const std::byte> bytes,
                               DecodeOptions options) {
  const std::string key = cache_key(id, options.key_near_white, {});
  const auto found = entries_.find(key);
  if (found != entries_.end()) {
    // A hit is the whole point of the cache: the file is not looked at, and the picture becomes the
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
  return remember(key, decode_pixels(bytes, options.key_near_white));
}

const Image* D2dImages::masked(const Image& base, const Image& mask) {
  const auto* const picture = dynamic_cast<const D2dImage*>(&base);
  const auto* const cut_by = dynamic_cast<const D2dImage*>(&mask);
  if (picture == nullptr || cut_by == nullptr || picture->pixels() == nullptr ||
      cut_by->pixels() == nullptr) {
    // A picture this sink did not decode is one it cannot cut, and the caller draws `base` whole.
    return nullptr;
  }
  const std::string key = cache_key(picture->key(), false, cut_by->key());
  if (const auto found = entries_.find(key); found != entries_.end()) {
    lru_.splice(lru_.begin(), lru_, found->second.order);
    pinned_key_ = key;
    return found->second.picture.get();
  }

  // The cut is a picture of its own: the base's pixels are copied, so the mask never touches the
  // picture the page draws unmasked elsewhere, and the copy is what the mask cuts.
  IWICImagingFactory* const wic = factory_.wic();
  UINT width = 0;
  UINT height = 0;
  if (wic == nullptr || FAILED(picture->pixels()->GetSize(&width, &height)) || width == 0 ||
      height == 0) {
    return nullptr;
  }
  ComPtr<IWICBitmap> pixels;
  if (FAILED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                               pixels.GetAddressOf()))) {
    return nullptr;
  }
  // The copy's buffer stays locked until the mask has walked it: a WIC lock is what keeps the
  // pixels where the pointer says they are.
  const WICRect whole = whole_of(width, height);
  ComPtr<IWICBitmapLock> write;
  UINT stride = 0;
  BYTE* data = nullptr;
  UINT available = 0;
  if (FAILED(pixels->Lock(&whole, WICBitmapLockWrite, write.GetAddressOf())) ||
      FAILED(write->GetStride(&stride)) || FAILED(write->GetDataPointer(&available, &data)) ||
      data == nullptr || stride < width * 4u) {
    return nullptr;
  }
  if (FAILED(picture->pixels()->CopyPixels(&whole, stride, stride * height, data))) {
    return nullptr;
  }

  // The mask is a 二值图, so what it says about a pixel is a lit or a dark one, and the shared
  // helper walks both pictures the way their own strides say.
  UINT mask_width = 0;
  UINT mask_height = 0;
  if (FAILED(cut_by->pixels()->GetSize(&mask_width, &mask_height)) || mask_width == 0 ||
      mask_height == 0) {
    return nullptr;
  }
  const WICRect mask_whole = whole_of(mask_width, mask_height);
  ComPtr<IWICBitmapLock> mask_lock;
  UINT mask_stride = 0;
  BYTE* mask_data = nullptr;
  UINT mask_available = 0;
  if (FAILED(cut_by->pixels()->Lock(&mask_whole, WICBitmapLockRead, mask_lock.GetAddressOf())) ||
      FAILED(mask_lock->GetStride(&mask_stride)) ||
      FAILED(mask_lock->GetDataPointer(&mask_available, &mask_data)) || mask_data == nullptr) {
    return nullptr;
  }
  const PixelView picture_view{data, static_cast<int>(width), static_cast<int>(height),
                               static_cast<std::ptrdiff_t>(stride)};
  const MaskView mask_view{mask_data, static_cast<int>(mask_width), static_cast<int>(mask_height),
                           static_cast<std::ptrdiff_t>(mask_stride)};
  if (!apply_binary_mask(picture_view, mask_view)) {
    return nullptr;
  }
  mask_lock.Reset();
  return remember(key, pixels);
}

const D2dImage* D2dImages::remember(std::string key, ComPtr<IWICBitmap> pixels) {
  if (pixels == nullptr) {
    return nullptr;
  }
  UINT width = 0;
  UINT height = 0;
  if (FAILED(pixels->GetSize(&width, &height))) {
    return nullptr;
  }
  const std::size_t bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
  lru_.push_front(key);
  Entry& entry = entries_[lru_.front()];
  entry.picture = std::make_unique<D2dImage>(std::move(pixels), static_cast<int>(width),
                                             static_cast<int>(height), bytes, lru_.front());
  entry.order = lru_.begin();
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
  return entries_.find(lru_.front())->second.picture.get();
}

void D2dImages::evict_oldest() {
  const auto oldest = entries_.find(lru_.back());
  if (oldest == entries_.end()) {
    return;
  }
  used_bytes_ -= oldest->second.picture->bytes();
  entries_.erase(oldest);
  lru_.pop_back();
}

void D2dImages::set_target(ID2D1RenderTarget* target) {
  if (target != current_target_) {
    drop_bitmaps();
    current_target_ = target;
  }
}

void D2dImages::clear_target() noexcept {
  drop_bitmaps();
  current_target_ = nullptr;
}

void D2dImages::reset() {
  entries_.clear();
  lru_.clear();
  used_bytes_ = 0;
  current_target_ = nullptr;
  pinned_key_.clear();
}

void D2dImages::drop_bitmaps() noexcept {
  // The pixels stay: they are the expensive part, and the next target draws from them.
  for (auto& [key, entry] : entries_) {
    entry.picture->drop_bitmap();
  }
}

ComPtr<IWICBitmap> D2dImages::decode_pixels(std::span<const std::byte> encoded,
                                            bool key_near_white) {
  ComPtr<IWICBitmap> pixels;
  // IWICStream::InitializeFromMemory takes the length as a DWORD.
  constexpr std::size_t kMaxStreamBytes = 0xFFFFFFFFu;
  if (encoded.empty() || encoded.size() > kMaxStreamBytes) {
    return pixels;
  }

  IWICImagingFactory* const wic = factory_.wic();
  if (wic == nullptr) {
    return pixels;
  }

  // The encoded file is in memory already -- the layout pass read it out of the package -- so it is
  // decoded from a WIC stream over those bytes and never from a file on disk.
  ComPtr<IWICStream> stream;
  if (FAILED(wic->CreateStream(stream.GetAddressOf()))) {
    return pixels;
  }
  // InitializeFromMemory asks for a writable pointer although a decoder only reads; the bytes stay
  // untouched for as long as the stream lives, which is the whole of this call.
  if (FAILED(stream->InitializeFromMemory(
          reinterpret_cast<BYTE*>(const_cast<std::byte*>(encoded.data())),
          static_cast<DWORD>(encoded.size())))) {
    return pixels;
  }

  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                          decoder.GetAddressOf()))) {
    return pixels;
  }
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, frame.GetAddressOf()))) {
    return pixels;
  }

  // Formats the decoder cannot present directly -- a CMYK JPEG, a palettised PNG, one with straight
  // alpha -- are converted once here, so the canvas only ever sees the layout Direct2D draws fastest
  // and blends correctly.
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(wic->CreateFormatConverter(converter.GetAddressOf()))) {
    return pixels;
  }
  if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom))) {
    return pixels;
  }

  UINT width = 0;
  UINT height = 0;
  if (FAILED(converter->GetSize(&width, &height)) || width == 0 || height == 0) {
    return pixels;
  }

  // The decoded pixels live in a WIC bitmap of their own, so they can be handed to any number of
  // render targets without decoding the file again.
  if (FAILED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                               pixels.GetAddressOf()))) {
    return pixels;
  }
  const WICRect whole = whole_of(width, height);
  ComPtr<IWICBitmapLock> lock;
  if (FAILED(pixels->Lock(&whole, WICBitmapLockWrite, lock.GetAddressOf()))) {
    return ComPtr<IWICBitmap>{};
  }
  UINT stride = 0;
  BYTE* data = nullptr;
  UINT available = 0;
  if (FAILED(lock->GetStride(&stride))) {
    return ComPtr<IWICBitmap>{};
  }
  if (FAILED(lock->GetDataPointer(&available, &data))) {
    return ComPtr<IWICBitmap>{};
  }
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4u;
  if (data == nullptr || stride < row_bytes) {
    return ComPtr<IWICBitmap>{};
  }
  if (FAILED(converter->CopyPixels(&whole, stride, stride * height, data))) {
    return ComPtr<IWICBitmap>{};
  }

  // Keying needs the pixels, and they are in hand now: every pixel the eye would call white goes to
  // transparent black, which premultiplied BGRA makes one store per pixel whatever its colour was.
  if (key_near_white && !picture_has_alpha(wic, frame.Get())) {
    for (UINT row = 0; row < height; ++row) {
      BYTE* const pixels_in_row = data + static_cast<std::size_t>(row) * stride;
      for (std::size_t at = 0; at + 4 <= row_bytes; at += 4) {
        BYTE* const pixel = pixels_in_row + at;
        const unsigned red = pixel[2];
        const unsigned green = pixel[1];
        const unsigned blue = pixel[0];
        if (red >= kPaperThreshold && green >= kPaperThreshold && blue >= kPaperThreshold) {
          pixel[0] = 0;
          pixel[1] = 0;
          pixel[2] = 0;
          pixel[3] = 0;
        }
      }
    }
  }
  return pixels;
}

}  // namespace ofd::render
