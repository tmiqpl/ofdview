#pragma once

// The Direct2D backend's pictures: every image a page references is decoded once into an
// IWICBitmap and kept between repaints, and dropped again once the budget for them is spent. The
// decoded pixels are the cache's own; a Direct2D bitmap made from them belongs to one render target,
// because a Direct2D 1.0 bitmap is only usable by the target that created it.
//
// So the pictures serve one target at a time: set_target() is what a caller says before it draws,
// and a different target drops every Direct2D bitmap while keeping the decoded pixels. A caller
// that lets a target go without calling clear_target() first leaves the pictures pointing at it --
// set_target() compares pointers, and a recycled one would look like the same target -- so every
// owner of a target releases it before it dies, which is what the backend's release_target() and
// the exporter's scope guard do.

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "render/images.hpp"

namespace ofd::render {

class D2dFactory;

// One decoded picture: 32bpp premultiplied BGRA pixels, with a seal impression's paper keyed out
// when that is what was asked for, and the bitmap the current target draws.
class D2dImage final : public Image {
 public:
  D2dImage(Microsoft::WRL::ComPtr<IWICBitmap> pixels, int width, int height, std::size_t bytes,
           std::string key);

  int width() const noexcept override { return width_; }
  int height() const noexcept override { return height_; }

  // What the picture's decoded pixels cost, which is what the cache's budget counts.
  std::size_t bytes() const noexcept { return bytes_; }
  // The decode this picture answers: the resource id, whether its paper was keyed and which mask cut
  // it. A cut-out is a decode of its own, so it has a key of its own.
  const std::string& key() const noexcept { return key_; }
  // The decoded pixels themselves, which a caller that reads them -- a mask, a test -- locks.
  IWICBitmap* pixels() const noexcept { return pixels_.Get(); }

  // The bitmap `target` draws, made from the decoded pixels the first time it is asked for on that
  // target. Null when there is no target to make one for, and when the target refuses it: a picture
  // that cannot be drawn is one the page does without.
  ID2D1Bitmap* bitmap(ID2D1RenderTarget* target) const;
  // Drops the bitmap of a target that is about to go away, keeping the pixels.
  void drop_bitmap() const noexcept;

 private:
  Microsoft::WRL::ComPtr<IWICBitmap> pixels_;
  // The bitmap for the current target, made on first use and dropped when the target changes.
  mutable Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap_;
  mutable ID2D1RenderTarget* target_{nullptr};
  int width_{0};
  int height_{0};
  std::size_t bytes_{0};
  std::string key_;
};

// The pictures one Direct2D device has decoded. Like the font library it outlives a frame and is
// reset between documents. The entry the preceding decode answered is held until the next one, so
// a mask can be decoded after the picture it cuts without the budget taking that picture away.
class D2dImages final : public Images {
 public:
  // `factory` must outlive the pictures: its WIC factory is what they are decoded through.
  // `budget_bytes` is a soft cap on the decoded pixels kept resident, counted as four bytes per
  // decoded pixel.
  explicit D2dImages(D2dFactory& factory, std::size_t budget_bytes = 64u * 1024 * 1024);

  const Image* decode(std::string_view id, std::span<const std::byte> bytes,
                      DecodeOptions options) override;
  const Image* masked(const Image& base, const Image& mask) override;
  void reset() override;

  // The render target the pictures hand bitmaps out for. A target different from the current one
  // drops every bitmap and keeps the decoded pixels, because those bitmaps cannot be drawn on it.
  void set_target(ID2D1RenderTarget* target);
  // Drops every bitmap, keeping the decoded pixels: what an exporter does when its own target goes
  // away.
  void clear_target() noexcept;

  // Decoded bytes currently resident. The picture just handed out is included even when it alone
  // exceeds the budget: the cap is soft, and a picture that does not fit is still a picture the
  // caller asked for.
  std::size_t used_bytes() const noexcept { return used_bytes_; }

 private:
  struct Entry {
    std::unique_ptr<D2dImage> picture;
    std::list<std::string>::iterator order;  // this entry's place in lru_, newest first
  };

  // The pixels of `encoded`, or null when they are not a picture this sink can read.
  Microsoft::WRL::ComPtr<IWICBitmap> decode_pixels(std::span<const std::byte> encoded,
                                                   bool key_near_white);
  // The entry `key` names, remembered with `pixels`; null when the pixels are unusable.
  const D2dImage* remember(std::string key, Microsoft::WRL::ComPtr<IWICBitmap> pixels);
  void drop_bitmaps() noexcept;
  void evict_oldest();

  D2dFactory& factory_;
  std::size_t budget_bytes_;
  std::size_t used_bytes_{0};
  // Not owned: the backend owns its window target, an exporter its own.
  ID2D1RenderTarget* current_target_{nullptr};
  std::list<std::string> lru_;
  std::unordered_map<std::string, Entry> entries_;
  // The key the preceding decode answered, held so the next decode cannot evict it: the translator
  // decodes a picture, then its mask, and only then asks for the cut. Empty when nothing is held.
  std::string pinned_key_;
};

}  // namespace ofd::render
