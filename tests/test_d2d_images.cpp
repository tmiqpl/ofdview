// Tests for the decoded-image store: what it decodes, what it keeps, what it cuts out and what it
// refuses. Every fixture is a real PNG or JPEG written by the WIC encoder in ofd_fixture.cpp, so a
// test fails when the decoder stops understanding the files a document actually ships.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "ofd_fixture.hpp"
#include "pixel.hpp"
#include "render/d2d/d2d_factory.hpp"
#include "render/d2d/d2d_images.hpp"
#include "render/images.hpp"
#include "test_framework.hpp"

namespace {

using ofd::render::D2dFactory;
using ofd::render::D2dImage;
using ofd::render::D2dImages;
using ofd::render::DecodeOptions;
using ofd::render::Image;
using ofd::test::encode_jpeg_red_8x8;
using ofd::test::encode_png_red_4x4;

// One factory for the whole run: its WIC factory does every decode here, and creating it costs
// more than the pictures do.
D2dFactory& shared_factory() {
  static D2dFactory factory = D2dFactory::create();
  return factory;
}

// One target for the whole run. The pictures hand bitmaps out for the target they were asked
// about, so these tests are about decoding and keeping, not about surfaces.
ofd::test::WicTarget& shared_target() {
  static ofd::test::WicTarget target = ofd::test::make_wic_target(shared_factory(), 64, 64);
  return target;
}

// Pictures pointed at the shared target, which is what every case but the target-switching one
// wants.
D2dImages make_images(std::size_t budget_bytes = 64u * 1024u * 1024u) {
  D2dImages images(shared_factory(), budget_bytes);
  images.set_target(shared_target().get());
  return images;
}

// What one 32bpp bitmap of the given size costs; the store accounts in these bytes.
constexpr std::size_t png_bytes = 4u * 4u * 4u;
constexpr std::size_t jpeg_bytes = 8u * 8u * 4u;

// The decoded picture as the backend's own type: what a target draws and what a case measures.
const D2dImage& picture_of(const Image& image) { return static_cast<const D2dImage&>(image); }

}  // namespace

// A Direct2D bitmap belongs to the render target that made it, so a picture drawn on one target and
// then another makes a second bitmap. What a caller needs is that the bitmap it is handed draws on
// the target it just named -- whatever the old one pointed at, and even if the allocator hands the
// same address back.
namespace {

HRESULT draw_bitmap_on(ID2D1RenderTarget* target, ID2D1Bitmap* bitmap) {
  target->BeginDraw();
  target->DrawBitmap(bitmap, D2D1::RectF(0.0f, 0.0f, 8.0f, 8.0f));
  return target->EndDraw();
}

}  // namespace

TEST_REQUIRES_BACKEND(Direct2D, d2d_images_makes_a_bitmap_per_target) {
  D2dImages images(shared_factory());
  const std::vector<std::byte> png = encode_png_red_4x4();

  // A bitmap is only valid until the store next changes target, so each one is drawn with before
  // the store is moved on -- and the first one is kept alive, so that "a different bitmap came
  // back" is an assertion about the store rather than about where the allocator put it.
  ofd::test::WicTarget first_target = ofd::test::make_wic_target(shared_factory(), 64, 64);
  images.set_target(first_target.get());
  const Image* const image = images.decode("img-1", png, DecodeOptions{});
  REQUIRE(image != nullptr);
  const D2dImage& picture = picture_of(*image);
  ID2D1Bitmap* const first = picture.bitmap(first_target.get());
  REQUIRE(first != nullptr);
  CHECK(SUCCEEDED(draw_bitmap_on(first_target.get(), first)));
  Microsoft::WRL::ComPtr<ID2D1Bitmap> first_held = first;

  ofd::test::WicTarget second_target = ofd::test::make_wic_target(shared_factory(), 64, 64);
  images.set_target(second_target.get());
  // The encoded bytes are not looked at again: only the Direct2D bitmap is made again.
  const Image* const again = images.decode("img-1", std::span<const std::byte>{}, DecodeOptions{});
  REQUIRE(again == image);
  ID2D1Bitmap* const second = picture.bitmap(second_target.get());
  REQUIRE(second != nullptr);
  CHECK(second != first_held.Get());
  CHECK(SUCCEEDED(draw_bitmap_on(second_target.get(), second)));

  // Back to the first target: a bitmap is made again for it, not one kept from before, and it
  // draws there. That is what a reused address cannot fake while the old object is still alive.
  images.set_target(first_target.get());
  ID2D1Bitmap* const third = picture.bitmap(first_target.get());
  REQUIRE(third != nullptr);
  CHECK(third != first_held.Get());
  CHECK(SUCCEEDED(draw_bitmap_on(first_target.get(), third)));

  // A picture with no target has no surface to make a bitmap on.
  CHECK(picture.bitmap(nullptr) == nullptr);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_images_decodes_png) {
  D2dImages images = make_images();
  const std::vector<std::byte> png = encode_png_red_4x4();

  const Image* const image = images.decode("img-1", png, DecodeOptions{});
  REQUIRE(image != nullptr);
  CHECK_EQ(image->width(), 4);
  CHECK_EQ(image->height(), 4);

  // The store reports what it holds, so a caller can see the budget being spent.
  CHECK_EQ(images.used_bytes(), png_bytes);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_images_decodes_jpeg) {
  D2dImages images = make_images();
  const std::vector<std::byte> jpeg = encode_jpeg_red_8x8();

  const Image* const image = images.decode("img-1", jpeg, DecodeOptions{});
  REQUIRE(image != nullptr);
  CHECK_EQ(image->width(), 8);
  CHECK_EQ(image->height(), 8);
  CHECK_EQ(images.used_bytes(), jpeg_bytes);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_images_hits_do_not_redecode) {
  D2dImages images = make_images();
  const std::vector<std::byte> png = encode_png_red_4x4();

  const Image* const first = images.decode("img-1", png, DecodeOptions{});
  REQUIRE(first != nullptr);
  const std::size_t after_first = images.used_bytes();

  // The same resource again is the same picture: no new allocation and no new bytes. The encoded
  // file is not even looked at, so an empty span still hits.
  const Image* const second = images.decode("img-1", std::span<const std::byte>{}, DecodeOptions{});
  CHECK(second == first);
  CHECK_EQ(images.used_bytes(), after_first);

  // A different resource is a different entry.
  const std::vector<std::byte> jpeg = encode_jpeg_red_8x8();
  REQUIRE(images.decode("img-2", jpeg, DecodeOptions{}) != nullptr);
  CHECK_EQ(images.used_bytes(), after_first + jpeg_bytes);

  // The near-white key is part of the key: the same file asked for with its paper keyed out is a
  // different picture, so it is a miss and not the entry above.
  CHECK(images.decode("img-1", std::span<const std::byte>{}, DecodeOptions{true}) == nullptr);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_images_evicts_over_budget) {
  // The cap is soft: the picture a caller is about to draw is never the one thrown away, so a
  // budget smaller than one picture still draws that picture, and only the older entries go. The
  // entry the preceding decode answered is held back too, because the translator decodes a picture
  // and then its mask before asking for the cut.
  D2dImages images = make_images(1);
  const std::vector<std::byte> png = encode_png_red_4x4();
  REQUIRE(images.decode("img-1", png, DecodeOptions{}) != nullptr);
  CHECK_EQ(images.used_bytes(), png_bytes);

  const std::vector<std::byte> jpeg = encode_jpeg_red_8x8();
  const Image* const second = images.decode("img-2", jpeg, DecodeOptions{});
  REQUIRE(second != nullptr);
  CHECK_EQ(second->width(), 8);
  // Both are resident: img-1 was the preceding decode, so decoding img-2 could not evict it.
  CHECK_EQ(images.used_bytes(), png_bytes + jpeg_bytes);

  // A third picture pushes img-1 out: it is no longer the one the preceding decode answered.
  const Image* const third = images.decode("img-3", png, DecodeOptions{});
  REQUIRE(third != nullptr);
  CHECK_EQ(third->width(), 4);
  CHECK_EQ(images.used_bytes(), jpeg_bytes + png_bytes);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_images_keeps_the_picture_its_mask_is_decoded_against) {
  // paint_page decodes a picture, then its mask, and only then asks for the cut. With a budget that
  // cannot hold both, decoding the mask must not evict the picture the cut is about to be made
  // from -- an evicted entry would leave the picture pointer dangling under masked().
  D2dImages images = make_images(1);
  const Image* const base =
      images.decode("img", ofd::test::encode_png_quadrants_8x8(), DecodeOptions{});
  REQUIRE(base != nullptr);
  const Image* const mask =
      images.decode("mask", ofd::test::encode_png_mask_left_half_8x8(), DecodeOptions{});
  REQUIRE(mask != nullptr);
  // The base is still there: the mask's own decode answered it, and the base was the decode before.
  CHECK_EQ(images.used_bytes(), 2u * 8u * 8u * 4u);

  const Image* const cut = images.masked(*base, *mask);
  REQUIRE(cut != nullptr);
  CHECK_EQ(cut->width(), 8);
  CHECK_EQ(cut->height(), 8);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_images_reset_drops_every_picture) {
  D2dImages images = make_images();
  const std::vector<std::byte> png = encode_png_red_4x4();
  REQUIRE(images.decode("img", png, DecodeOptions{}) != nullptr);
  REQUIRE(images.used_bytes() > 0);

  images.reset();
  CHECK_EQ(images.used_bytes(), std::size_t{0});
  // Nothing stale is answered: a lookup with no bytes cannot hit the dropped entry ...
  CHECK(images.decode("img", std::span<const std::byte>{}, DecodeOptions{}) == nullptr);
  // ... and the next decode of the same resource is a fresh picture.
  const Image* const again = images.decode("img", png, DecodeOptions{});
  REQUIRE(again != nullptr);
  CHECK_EQ(again->width(), 4);
  CHECK_EQ(images.used_bytes(), png_bytes);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_images_invalid_bytes_returns_null) {
  D2dImages images = make_images();

  // Bytes that are not an image at all are a miss, not a throw: a page whose image file is damaged
  // still draws everything else.
  const std::vector<std::byte> junk(64, std::byte{0x7F});
  CHECK(images.decode("bad", junk, DecodeOptions{}) == nullptr);
  CHECK_EQ(images.used_bytes(), std::size_t{0});

  // Empty bytes are what a resource the package does not ship leaves behind: nothing to decode, and
  // nothing to remember.
  CHECK(images.decode("missing", std::span<const std::byte>{}, DecodeOptions{}) == nullptr);
  CHECK_EQ(images.used_bytes(), std::size_t{0});
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_images_cuts_a_picture_with_its_mask) {
  // 表 43's ImageMask: a 二值图 whose light pixels show the picture and whose dark ones hide it. The
  // mask keeps its left half, so the picture's left quadrants survive and its right ones go -- a
  // cut, not a fade, and the picture the page draws elsewhere is untouched.
  D2dImages images = make_images();
  const Image* const base =
      images.decode("img", ofd::test::encode_png_quadrants_8x8(), DecodeOptions{});
  const Image* const mask =
      images.decode("mask", ofd::test::encode_png_mask_left_half_8x8(), DecodeOptions{});
  REQUIRE(base != nullptr);
  REQUIRE(mask != nullptr);
  const std::size_t after_decode = images.used_bytes();

  const Image* const cut = images.masked(*base, *mask);
  REQUIRE(cut != nullptr);
  CHECK(cut != base);
  CHECK_EQ(cut->width(), 8);
  CHECK_EQ(cut->height(), 8);
  // The cut is a picture of its own, and it costs a picture's bytes.
  CHECK_EQ(images.used_bytes(), after_decode + 8u * 8u * 4u);

  // The cut's own pixels: the left half keeps the picture's colours, the right half is transparent
  // black, which is what the mask said.
  const D2dImage& picture = picture_of(*cut);
  const D2dImage& uncut = picture_of(*base);
  WICRect one{1, 1, 1, 1};  // the red quadrant, kept
  std::uint8_t kept[4] = {0, 0, 0, 0};
  REQUIRE(SUCCEEDED(picture.pixels()->CopyPixels(&one, 4, 4, kept)));
  CHECK(kept[2] > 200);  // red
  CHECK(kept[3] > 200);  // opaque
  WICRect hidden{6, 1, 1, 1};  // the green quadrant, cut away
  std::uint8_t cut_away[4] = {0, 0, 0, 0};
  REQUIRE(SUCCEEDED(picture.pixels()->CopyPixels(&hidden, 4, 4, cut_away)));
  CHECK_EQ(static_cast<int>(cut_away[3]), 0);
  // The picture the mask was applied over is still the picture it was.
  std::uint8_t whole[4] = {0, 0, 0, 0};
  REQUIRE(SUCCEEDED(uncut.pixels()->CopyPixels(&hidden, 4, 4, whole)));
  CHECK(whole[3] > 200);

  // The same pair again is the same cut: a cut is cached by the two decodes that made it.
  CHECK(images.masked(*base, *mask) == cut);
}
