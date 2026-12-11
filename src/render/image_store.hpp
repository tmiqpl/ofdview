#pragma once

// The cache policy the two picture stores share: a picture is decoded once, kept while the bytes it
// costs fit a soft budget, and dropped oldest first when they do not. What a picture is differs --
// WIC pixels for Direct2D, a GDI+ Image for GDI+ -- so each store keeps its own decoding and its own
// per-target drawing; only the bookkeeping lives here.
//
// The entry the preceding decode answered is held until the next one, so a mask can be decoded after
// the picture it cuts without the budget taking that picture away.

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace ofd::render {

// How near white a pixel has to be before a seal impression's paper is keyed out. A scanned paper is
// not exactly 255 after JPEG compression, and a colour the eye reads as paper is well above this; a
// stamp's own pale ink is below it.
inline constexpr std::uint8_t kPaperThreshold = 245;

// The most encoded bytes a decode is handed: IWICStream::InitializeFromMemory and SHCreateMemStream
// both take the length as a 32-bit count.
inline constexpr std::size_t kMaxEncodedBytes = 0xFFFFFFFFu;
// Check decoded dimensions before making a pixel buffer; encoded length alone is not a budget.
inline bool image_dimensions_supported(std::uint64_t width, std::uint64_t height) noexcept {
  constexpr std::uint64_t kMaxPixels = 64ull * 1024 * 1024;
  return width > 0 && height > 0 && width <= 32768 && height <= 32768 &&
         width <= kMaxPixels / height;
}

// The cache key: two decodes of the same file -- keyed and not, cut out by one mask or another --
// are two different pictures, so they cannot share an entry. A mask is part of the key because the
// same picture under two masks is two pictures, and the cost is the picture's, not the mask's.
inline std::string image_cache_key(std::string_view resource_id, bool key_near_white,
                                   std::string_view mask_key) {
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

// The pictures one device has decoded, keyed by what a decode was asked for. `Picture` is a store's
// own picture type, and has to answer `bytes()` -- what its decoded pixels cost, four bytes per
// decoded pixel -- because that is what the budget counts.
template <class Picture>
class ImageStore {
 public:
  // `budget_bytes` is a soft cap on the decoded pixels kept resident.
  explicit ImageStore(std::size_t budget_bytes = 64u * 1024u * 1024u) noexcept
      : budget_bytes_(budget_bytes) {}

  // Decoded bytes currently resident. The picture just handed out is included even when it alone
  // exceeds the budget: the cap is soft, and a picture that does not fit is still a picture the
  // caller asked for.
  std::size_t used_bytes() const noexcept { return used_bytes_; }

  // Drops every picture and the account of them. This is not virtual, so a store's own reset() --
  // the one Images::reset() reaches -- calls it first and then forgets what it holds besides them.
  void reset() noexcept {
    entries_.clear();
    lru_.clear();
    used_bytes_ = 0;
    pinned_key_.clear();
  }

 protected:
  struct Entry {
    std::unique_ptr<Picture> picture;
    typename std::list<std::string>::iterator order;  // this entry's place in lru_, newest first
  };

  // The picture `key` names, or null when it is not resident. A hit is the whole point of the cache:
  // the picture becomes the newest so the next eviction takes something else, and it is pinned so
  // the decode after this one cannot take it either.
  const Picture* find(const std::string& key) {
    const auto found = entries_.find(key);
    if (found == entries_.end()) {
      return nullptr;
    }
    lru_.splice(lru_.begin(), lru_, found->second.order);
    pinned_key_ = key;
    return found->second.picture.get();
  }

  // `picture` becomes the resident entry for `key`: its bytes are accounted for, and older entries
  // are evicted until what is left fits. A caller adds only a picture it has just decoded, so
  // `picture` is never null, and only after a `find` for `key` missed, so `key` is not resident --
  // a second entry under a resident name would be one the map could not reach. The answer is that
  // picture, held before it moves into the map, so it is the picture the caller just decoded and not
  // whatever the map holds under that name.
  const Picture* add(std::string key, std::unique_ptr<Picture> picture) {
    const std::size_t cost = picture->bytes();
    const Picture* const resident = picture.get();
    lru_.push_front(key);
    entries_.emplace(lru_.front(), Entry{std::move(picture), lru_.begin()});
    used_bytes_ += cost;
    evict_to_budget();
    pinned_key_ = key;
    return resident;
  }

  // Every resident picture, in no particular order.
  template <class Fn>
  void for_each_picture(Fn&& fn) const {
    for (const auto& resident : entries_) {
      fn(*resident.second.picture);
    }
  }

 private:
  // The cap is soft. The picture just added is already the answer, so it is never the one evicted;
  // only the older entries go, oldest first, until what is left fits. The entry the preceding
  // decode answered stays too: the translator decodes a picture and then its mask before asking for
  // the cut, and the base picture must still be there when it does.
  void evict_to_budget() {
    while (used_bytes_ > budget_bytes_ && entries_.size() > 1) {
      if (!pinned_key_.empty() && lru_.back() == pinned_key_) {
        break;
      }
      evict_oldest();
    }
  }

  void evict_oldest() {
    const auto oldest = entries_.find(lru_.back());
    if (oldest == entries_.end()) {
      // A name the map no longer holds is bookkeeping, not an entry: drop it and say nothing was
      // evicted, so the loop that called this still sees the list shrink instead of spinning on the
      // same stale name.
      lru_.pop_back();
      return;
    }
    used_bytes_ -= oldest->second.picture->bytes();
    entries_.erase(oldest);
    lru_.pop_back();
  }

  std::size_t budget_bytes_;
  std::size_t used_bytes_{0};
  std::list<std::string> lru_;                                 // the keys, newest first
  std::unordered_map<std::string, Entry> entries_;             // the same keys, and their pictures
  // The key the preceding decode answered, held so the next decode cannot evict it. Empty when
  // nothing is held.
  std::string pinned_key_;
};

}  // namespace ofd::render
