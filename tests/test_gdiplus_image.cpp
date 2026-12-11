// Tests for the image half of the GDI+ backend: decoding a file the display list carries in
// memory, the cache that keeps the decoded pictures, and where a picture lands on the page. The
// pixel tests use the same 8 x 8 PNG in four 4 x 4 quadrants as the Direct2D image tests -- red,
// green / blue, and grey at half alpha -- so an assertion can say which corner of the picture
// ended up where; one flat colour would read the same under any scale, rotation or tiling.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd_fixture.hpp"
#include "pixel.hpp"
#include "render/backend.hpp"
#include "render/gdiplus/gdiplus_backend.hpp"
#include "render/gdiplus/gdiplus_images.hpp"
#include "test_framework.hpp"

namespace {

using ofd::DisplayList;
using ofd::ImageItem;
using ofd::ImageRequest;
using ofd::PathItem;
using ofd::PathSeg;
using ofd::render::BackendKind;
using ofd::render::DecodeOptions;
using ofd::render::GdiPlusBackend;
using ofd::render::GdiPlusImages;
using ofd::render::Image;
using ofd::test::Bitmap;
using ofd::test::count_pixels_near;
using ofd::test::encode_jpeg_red_8x8;
using ofd::test::encode_png_mask_left_half_8x8;
using ofd::test::encode_png_quadrants_8x8;
using ofd::test::encode_png_red_4x4;
using ofd::test::render_page_with;

// What a channel may differ by and still be called the colour asked for: one step of resampling on
// a quadrant edge is noise, anything above a few levels is a real difference in geometry.
constexpr int kTol = 3;

// What one decoded pixel of the cache's account costs.
constexpr std::size_t kBytesPerPixel = 4u;

// 0xAARRGGBB, the order the display list carries.
constexpr std::uint32_t kRed = 0xFFFF0000;

// GDI+ has to be running before any picture is decoded, and it is the backend -- the one owner of
// the process's GDI+ start -- that sees to it. The cache tests need nothing else from a backend, so
// one is kept for the whole file rather than made and dropped per test.
void ensure_gdiplus_started() {
  static const GdiPlusBackend backend;
  static_cast<void>(backend);
}

// The canvas every pixel test draws on: 100 x 100 DIP, one pixel per DIP.
DisplayList canvas() {
  DisplayList list;
  list.width_dip = 100.0f;
  list.height_dip = 100.0f;
  return list;
}

// Appends one image item placed at the boundary (x, y, w, h) under `ctm` (the identity when
// omitted), plus the request it indexes. The picture is the four quadrant PNG of ofd_fixture.cpp.
void add_image(DisplayList& list, float x, float y, float w, float h,
               const float ctm[6] = nullptr) {
  list.images.push_back(ImageRequest{"img", encode_png_quadrants_8x8()});
  ImageItem item;
  item.image_index = static_cast<int>(list.images.size()) - 1;
  item.dest_x = x;
  item.dest_y = y;
  item.dest_w = w;
  item.dest_h = h;
  if (ctm != nullptr) {
    for (int index = 0; index < 6; ++index) {
      item.transform[index] = ctm[index];
    }
  }
  list.items.push_back(item);
}

// Appends the quadrant picture with its left half kept and its right half cut away by a 二值图:
// `ImageMask`, which names another picture file whose light pixels keep the picture's.
void add_masked_image(DisplayList& list, float x, float y, float w, float h) {
  list.images.push_back(ImageRequest{"img", encode_png_quadrants_8x8()});
  list.images.push_back(ImageRequest{"mask", encode_png_mask_left_half_8x8()});
  ImageItem item;
  item.image_index = 0;
  item.mask_index = 1;
  item.dest_x = x;
  item.dest_y = y;
  item.dest_w = w;
  item.dest_h = h;
  list.items.push_back(item);
}

// A filled rectangle as one closed subpath: content that must still paint after a broken picture.
PathItem filled_rect(float left, float top, float right, float bottom) {
  PathItem path;
  path.segs = {
      PathSeg{PathSeg::Kind::MoveTo, {left, top}},
      PathSeg{PathSeg::Kind::LineTo, {right, top}},
      PathSeg{PathSeg::Kind::LineTo, {right, bottom}},
      PathSeg{PathSeg::Kind::LineTo, {left, bottom}},
      PathSeg{PathSeg::Kind::Close, {}},
  };
  path.fill = kRed;
  return path;
}

// True when the pixel at (x, y) holds these channel values within `tol` levels. The canvas starts
// opaque white and every picture here is opaque or blended onto it, so alpha is not compared.
bool matches(const Bitmap& bitmap, int x, int y, int red, int green, int blue, int tol = kTol) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  if (pixel == nullptr) {
    return false;
  }
  return std::abs(static_cast<int>(pixel[2]) - red) <= tol &&
         std::abs(static_cast<int>(pixel[1]) - green) <= tol &&
         std::abs(static_cast<int>(pixel[0]) - blue) <= tol;
}

// True when the pixel is the white the export cleared the page to.
bool is_white(const Bitmap& bitmap, int x, int y) {
  return matches(bitmap, x, y, 255, 255, 255);
}

// True when the pixel is the picture's half transparent grey quadrant seen over the white canvas:
// three equal channels, darker than no picture at all and lighter than the grey the file stores.
// A linear resample of that quadrant lands on 191 every pixel (64 premultiplied over white is 64 +
// 255 * 127 / 255); GDI+'s high quality kernel rings around a half-alpha edge that the quadrant is
// only four pixels wide, so its corner reads a few levels off. The grey is therefore checked by
// shape, while the three opaque quadrants -- where a resample has one answer -- are checked by
// value.
bool is_half_grey(const Bitmap& bitmap, int x, int y) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  if (pixel == nullptr) {
    return false;
  }
  const int red = pixel[2];
  const int green = pixel[1];
  const int blue = pixel[0];
  return std::abs(red - green) <= 6 && std::abs(green - blue) <= 6 && red >= 165 && red <= 215;
}

}  // namespace

TEST(gdiplus_image_decodes_png_from_memory) {
  ensure_gdiplus_started();
  GdiPlusImages images;
  const std::vector<std::byte> png = encode_png_red_4x4();

  // The bytes the display list carries are all the decoder gets: no path, no archive, no disk.
  const Image* const image = images.decode("img-1", png, DecodeOptions{});
  REQUIRE(image != nullptr);
  CHECK_EQ(image->width(), 4);
  CHECK_EQ(image->height(), 4);
  CHECK_EQ(images.used_bytes(), 4u * 4u * kBytesPerPixel);

  // The same resource again is the same picture, decoded once: the file is not even looked at, so
  // an empty span still hits and the account does not grow.
  const Image* const again = images.decode("img-1", std::span<const std::byte>{}, DecodeOptions{});
  CHECK(again == image);
  CHECK_EQ(images.used_bytes(), 4u * 4u * kBytesPerPixel);

  // A different resource is a different entry, accounted for at its own size.
  const std::vector<std::byte> jpeg = encode_jpeg_red_8x8();
  const Image* const second = images.decode("img-2", jpeg, DecodeOptions{});
  REQUIRE(second != nullptr);
  CHECK(second != image);
  CHECK_EQ(second->width(), 8);
  CHECK_EQ(images.used_bytes(), 4u * 4u * kBytesPerPixel + 8u * 8u * kBytesPerPixel);
}

TEST(gdiplus_image_keeps_independent_pixels_after_decode) {
  ensure_gdiplus_started();
  GdiPlusImages images;
  const Image* const image = images.decode("owned", encode_png_red_4x4(), DecodeOptions{});
  const auto* const stored = dynamic_cast<const ofd::render::GdiPlusImage*>(image);
  REQUIRE(stored != nullptr);
  // The decoder's temporary stream has gone; the cache owns a separately allocated raster.
  auto* const raster = dynamic_cast<Gdiplus::Bitmap*>(stored->image());
  REQUIRE(raster != nullptr);
  Gdiplus::Color pixel;
  REQUIRE(raster->GetPixel(1, 1, &pixel) == Gdiplus::Ok);
  CHECK_EQ(pixel.GetValue(), 0xFFFF0000u);
}

TEST(gdiplus_image_draws_into_the_boundary) {
  // The 8 x 8 picture stretched over the 40 x 20 DIP boundary at (10, 10): each quadrant lands in
  // one corner of the rectangle. The sides are deliberately different, because swapping the two
  // scale factors moves the quadrants and a picture of one colour could not show that.
  DisplayList list = canvas();
  add_image(list, 10.0f, 10.0f, 40.0f, 20.0f);

  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);
  REQUIRE(bitmap.w == 100);
  REQUIRE(bitmap.h == 100);

  // Sampled a few pixels inside each corner, away from the resampled quadrant edges, where each
  // opaque quadrant has one answer; the half transparent one is read by shape (see is_half_grey).
  CHECK(matches(bitmap, 14, 13, 255, 0, 0));  // top left: red
  CHECK(matches(bitmap, 46, 13, 0, 255, 0));  // top right: green
  CHECK(matches(bitmap, 14, 27, 0, 0, 255));  // bottom left: blue
  CHECK(is_half_grey(bitmap, 46, 27));

  // The centre falls on the meeting point of the four quadrants, so it is a mixture of all of them
  // and in none of their colours: the picture is stretched over its box, not tiled across it, and a
  // single quadrant does not fill what the picture was asked to cover.
  const std::uint8_t* const centre = bitmap.at(30, 20);
  REQUIRE(centre != nullptr);
  CHECK(!matches(bitmap, 30, 20, 255, 0, 0));
  CHECK(!matches(bitmap, 30, 20, 0, 255, 0));
  CHECK(!matches(bitmap, 30, 20, 0, 0, 255));

  // Outside the boundary the page is untouched, so the picture covers exactly its box and no pixel
  // more.
  CHECK(is_white(bitmap, 5, 5));
  CHECK(is_white(bitmap, 55, 20));
  CHECK(is_white(bitmap, 30, 35));
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100 - 40 * 20);
}

TEST(gdiplus_image_respects_ctm) {
  // The picture is written in a boundary at (10, 10) to (30, 30), but the object CTM turns it a
  // quarter turn about (40, 40):
  //   (x, y) -> (-y + 80, x)
  // so the 20 x 20 square is painted at (50, 10)-(70, 30), and the quadrants turn with it: the
  // picture's red top left corner ends up in the top right of the painted square.
  DisplayList list = canvas();
  const float quarter_turn[6] = {0.0f, 1.0f, -1.0f, 0.0f, 80.0f, 0.0f};
  add_image(list, 10.0f, 10.0f, 20.0f, 20.0f, quarter_turn);

  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);

  CHECK(matches(bitmap, 55, 15, 0, 0, 255));  // top left: blue
  CHECK(matches(bitmap, 65, 15, 255, 0, 0));  // top right: red
  CHECK(is_half_grey(bitmap, 52, 26));
  CHECK(matches(bitmap, 65, 25, 0, 255, 0));  // bottom right: green

  // Where the boundary was written there is nothing left, and the page around the turned square is
  // untouched. The footprint alone would not say which way the picture was turned.
  CHECK(is_white(bitmap, 20, 20));
  CHECK(is_white(bitmap, 40, 20));
  CHECK(is_white(bitmap, 60, 35));
  CHECK(is_white(bitmap, 45, 15));
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100 - 20 * 20);
}

TEST(gdiplus_image_negative_boundary_is_folded) {
  // A Boundary is a corner and two lengths, and a damaged document can write both of them
  // negative. The rectangle it names is never mirrored: the two corners are folded into
  // left/top/right/bottom, so the same picture lands in the same place as an upright boundary --
  // mirroring it is the CTM's business, not the sign of a length.
  DisplayList list = canvas();
  add_image(list, 50.0f, 30.0f, -40.0f, -20.0f);

  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);

  CHECK(matches(bitmap, 14, 13, 255, 0, 0));  // top left: red
  CHECK(matches(bitmap, 46, 13, 0, 255, 0));  // top right: green
  CHECK(matches(bitmap, 14, 27, 0, 0, 255));  // bottom left: blue
  CHECK(is_half_grey(bitmap, 46, 27));
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100 - 40 * 20);
}

TEST(gdiplus_image_cache_evicts_over_budget) {
  ensure_gdiplus_started();
  // The cap is soft: the picture a caller is about to draw is never the one thrown away, so a
  // budget smaller than one image still draws that image, and only the older entries go. The entry
  // the preceding decode answered is held back as well, because the translator decodes a picture
  // and then its mask before asking for the cut -- the case after this one is that property on its
  // own -- so the second picture below does not take the first one away, and the third one is what
  // pushes it out.
  GdiPlusImages images(1);
  const std::vector<std::byte> png = encode_png_red_4x4();
  REQUIRE(images.decode("img-1", png, DecodeOptions{}) != nullptr);
  CHECK_EQ(images.used_bytes(), 4u * 4u * kBytesPerPixel);

  const std::vector<std::byte> jpeg = encode_jpeg_red_8x8();
  const Image* const second = images.decode("img-2", jpeg, DecodeOptions{});
  REQUIRE(second != nullptr);

  // Both are resident: img-1 was the decode before this one, so decoding img-2 could not evict it.
  CHECK_EQ(second->width(), 8);
  CHECK_EQ(images.used_bytes(), 4u * 4u * kBytesPerPixel + 8u * 8u * kBytesPerPixel);

  // A third picture pushes img-1 out: it is no longer the one the preceding decode answered.
  const Image* const third = images.decode("img-3", png, DecodeOptions{});
  REQUIRE(third != nullptr);
  CHECK_EQ(third->width(), 4);
  CHECK_EQ(images.used_bytes(), 8u * 8u * kBytesPerPixel + 4u * 4u * kBytesPerPixel);

  // Nothing resident is left once the store is reset for a new document.
  images.reset();
  CHECK_EQ(images.used_bytes(), std::size_t{0});
}

TEST(gdiplus_image_cache_keeps_the_picture_its_mask_is_decoded_against) {
  ensure_gdiplus_started();
  // paint_page decodes a picture, then its mask, and only then asks for the cut. With a budget that
  // cannot hold both, decoding the mask must not evict the picture the cut is about to be made
  // from: the store hands out the pictures it owns, so an entry taken away there would leave the
  // cut reading a picture that is gone.
  GdiPlusImages images(1);
  const Image* const base =
      images.decode("img", ofd::test::encode_png_quadrants_8x8(), DecodeOptions{});
  REQUIRE(base != nullptr);
  const Image* const mask =
      images.decode("mask", ofd::test::encode_png_mask_left_half_8x8(), DecodeOptions{});
  REQUIRE(mask != nullptr);
  // The base is still there: the mask's own decode answered it, and the base was the decode before.
  CHECK_EQ(images.used_bytes(), 2u * 8u * 8u * kBytesPerPixel);

  const Image* const cut = images.masked(*base, *mask);
  REQUIRE(cut != nullptr);
  CHECK_EQ(cut->width(), 8);
  CHECK_EQ(cut->height(), 8);
}

TEST(gdiplus_image_cache_evicts_the_least_recently_used) {
  ensure_gdiplus_started();
  // Which entry goes is a matter of use, not of the order the page first asked for them: with room
  // for two 4 x 4 pictures, a third evicts the one that has gone longest unasked for. Two resources
  // alone cannot say that -- there the untouched one is also the one listed first, so insertion
  // order answers the same question -- hence the third and the touch in between.
  const std::vector<std::byte> png = encode_png_red_4x4();
  GdiPlusImages images(2u * 4u * 4u * kBytesPerPixel);

  const Image* const first = images.decode("img-1", png, DecodeOptions{});
  REQUIRE(first != nullptr);
  const Image* const second = images.decode("img-2", png, DecodeOptions{});
  REQUIRE(second != nullptr);
  REQUIRE(first != second);
  CHECK_EQ(images.used_bytes(), 2u * 4u * 4u * kBytesPerPixel);

  // img-1 is asked for again, so img-2 is now the picture that has gone longest unasked for.
  REQUIRE(images.decode("img-1", std::span<const std::byte>{}, DecodeOptions{}) == first);
  CHECK_EQ(images.used_bytes(), 2u * 4u * 4u * kBytesPerPixel);

  const Image* const third = images.decode("img-3", png, DecodeOptions{});
  REQUIRE(third != nullptr);
  CHECK(third != first);

  // The eviction took img-2, the untouched one, and left the touched img-1 resident -- so img-2 is
  // a miss again (no bytes to decode it from) and img-1 still answers with the same picture.
  CHECK_EQ(images.used_bytes(), 2u * 4u * 4u * kBytesPerPixel);
  REQUIRE(images.decode("img-1", std::span<const std::byte>{}, DecodeOptions{}) == first);
  CHECK(images.decode("img-2", std::span<const std::byte>{}, DecodeOptions{}) == nullptr);
  CHECK_EQ(images.used_bytes(), 2u * 4u * 4u * kBytesPerPixel);
}

TEST(gdiplus_image_invalid_bytes_draws_nothing) {
  ensure_gdiplus_started();
  // Bytes that are not an image at all are a miss, not a failed page: the picture drawing nothing
  // means the page keeps the rest of its content, so the rectangle after it still paints and the
  // area the picture asked for is left as the export's white.
  DisplayList list = canvas();
  list.images.push_back(ImageRequest{"broken", std::vector<std::byte>(64, std::byte{0x7F})});
  ImageItem item;
  item.image_index = 0;
  item.dest_x = 0.0f;
  item.dest_y = 0.0f;
  item.dest_w = 100.0f;
  item.dest_h = 100.0f;
  list.items.push_back(item);
  list.items.push_back(filled_rect(10.0f, 10.0f, 30.0f, 30.0f));

  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 20 * 20);
  CHECK(matches(bitmap, 20, 20, 255, 0, 0));
  CHECK(is_white(bitmap, 70, 70));
  CHECK(is_white(bitmap, 5, 5));

  // The same for a resource the package never shipped: no bytes at all is nothing to draw either.
  DisplayList missing = canvas();
  missing.images.push_back(ImageRequest{"absent", {}});
  ImageItem absent = item;
  missing.items.push_back(absent);
  missing.items.push_back(filled_rect(10.0f, 10.0f, 30.0f, 30.0f));
  const Bitmap absent_bitmap = render_page_with(BackendKind::GdiPlus, missing, 1.0f);
  CHECK_EQ(count_pixels_near(absent_bitmap, 255, 0, 0, kTol), 20 * 20);
  CHECK(is_white(absent_bitmap, 70, 70));

  // Nothing that failed is remembered: neither a file GDI+ refused nor a resource the package never
  // shipped becomes an entry, so the account stays empty and a later request decodes again.
  GdiPlusImages images;
  CHECK(images.decode("broken", std::vector<std::byte>(64, std::byte{0x7F}), DecodeOptions{}) ==
        nullptr);
  CHECK(images.decode("absent", std::span<const std::byte>{}, DecodeOptions{}) == nullptr);
  CHECK_EQ(images.used_bytes(), std::size_t{0});
}

TEST(gdiplus_image_mask_cuts_the_picture_out) {
  // The same cut as the Direct2D renderer's: the mask's white half is drawn, its black half is the
  // page, and nothing of the picture's right half survives.
  DisplayList list = canvas();
  add_masked_image(list, 10.0f, 10.0f, 40.0f, 20.0f);

  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);
  CHECK(matches(bitmap, 14, 13, 255, 0, 0));      // top left: red, kept
  CHECK(matches(bitmap, 14, 27, 0, 0, 255));      // bottom left: blue, kept
  CHECK(is_white(bitmap, 46, 13));                // top right: cut away
  CHECK(is_white(bitmap, 46, 27));                // bottom right: cut away
}
