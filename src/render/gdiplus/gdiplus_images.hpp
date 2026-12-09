#pragma once

// The GDI+ backend's pictures: every image a page references is decoded once from the bytes the
// display list carries and kept between repaints, and dropped again once the budget for them is
// spent.
//
// An Images in the canvas's sense (render/images.hpp) -- it answers a picture for a resource, cuts
// one out with a mask, and keeps both -- and in GDI+'s: a Gdiplus::Image reads a memory stream and
// holds its own pixels, so a decoded picture belongs to no surface and survives a window being
// rebuilt. A seal impression's paper is keyed out while the picture is decoded, and a mask is a
// cut-out of its own, because the same picture cut two ways is two pictures and the page may draw
// both.

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// gdiplus.h wants the OLE interfaces -- IStream, PROPID -- that WIN32_LEAN_AND_MEAN leaves out of
// windows.h.
#include <objidl.h>
#include <propidl.h>

#include <gdiplus.h>

#include "render/images.hpp"

namespace ofd::render {

// One decoded picture, owned by the store that decoded it and drawn by a GDI+ canvas wherever the
// page puts it.
class GdiPlusImage final : public Image {
 public:
  GdiPlusImage(std::unique_ptr<Gdiplus::Image> image, std::size_t bytes, std::string key);

  int width() const noexcept override { return width_; }
  int height() const noexcept override { return height_; }

  // The GDI+ object a canvas draws, which is the decoded picture itself unless it had to be
  // redrawn to key its paper or to be cut out by a mask.
  Gdiplus::Image* image() const noexcept { return image_.get(); }
  // What the picture's pixels cost, which is what the cache's budget counts.
  std::size_t bytes() const noexcept { return bytes_; }
  // The decode this picture answers: the resource id, whether its paper was keyed and which mask
  // cut it. A cut-out is a decode of its own, so it has a key of its own.
  const std::string& key() const noexcept { return key_; }

 private:
  std::unique_ptr<Gdiplus::Image> image_;
  int width_{0};
  int height_{0};
  std::size_t bytes_{0};
  std::string key_;
};

// The pictures one GDI+ device has decoded. Like the font library it outlives a frame and a rebuilt
// surface, and is reset between documents. The entry the preceding decode answered is held until
// the next one, so a mask can be decoded after the picture it cuts without the budget taking that
// picture away.
class GdiPlusImages final : public Images {
 public:
  // `budget_bytes` is a soft cap on the decoded pictures kept resident, counted as four bytes per
  // decoded pixel. GDI+ must already be running, which the backend that owns the store sees to.
  explicit GdiPlusImages(std::size_t budget_bytes = 64u * 1024 * 1024);

  GdiPlusImages(const GdiPlusImages&) = delete;
  GdiPlusImages& operator=(const GdiPlusImages&) = delete;

  const Image* decode(std::string_view id, std::span<const std::byte> bytes,
                      DecodeOptions options) override;
  const Image* masked(const Image& base, const Image& mask) override;
  void reset() override;

  // Decoded bytes currently resident. The picture just handed out is included even when it alone
  // exceeds the budget: the cap is soft, and a picture that does not fit is still a picture the
  // caller asked for.
  std::size_t used_bytes() const noexcept { return used_bytes_; }

 private:
  struct Entry {
    std::unique_ptr<GdiPlusImage> picture;
    std::list<std::string>::iterator order;  // this entry's place in lru_, newest first
  };

  // The picture `encoded` holds, or null when it is not one GDI+ can read. `key_near_white` asks
  // for a seal impression's paper to be dropped as the pixels are read.
  std::unique_ptr<Gdiplus::Image> decode_picture(std::span<const std::byte> encoded,
                                                 bool key_near_white) const;
  // The entry `key` names, remembered with `picture`; null when the picture is unusable.
  const GdiPlusImage* remember(std::string key, std::unique_ptr<Gdiplus::Image> picture);
  void evict_oldest();

  std::size_t budget_bytes_;
  std::size_t used_bytes_{0};
  std::list<std::string> lru_;
  std::unordered_map<std::string, Entry> entries_;
  // The key the preceding decode answered, held so the next decode cannot evict it: the translator
  // decodes a picture, then its mask, and only then asks for the cut. Empty when nothing is held.
  std::string pinned_key_;
};

}  // namespace ofd::render
