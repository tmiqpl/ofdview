// Pixel tests for the image half of the Direct2D renderer: where a picture lands on the
// page and how the object CTM turns it. The fixture is an 8 x 8 PNG in four 4 x 4
// quadrants -- red, green / blue, and grey at half alpha -- so an assertion can say which
// corner of the picture ended up where. One flat colour cannot: it reads the same under any
// scale, translation or tiling of the brush.

#include <cstdint>
#include <cstdlib>

#include "ofd/display_list.hpp"
#include "ofd/units.hpp"
#include "ofd_fixture.hpp"
#include "pixel.hpp"
#include "render/d2d/d2d_images.hpp"
#include "render/image_mask.hpp"
#include "test_framework.hpp"

namespace {

using ofd::DisplayList;
using ofd::ImageItem;
using ofd::ImageRequest;
using ofd::test::Bitmap;
using ofd::test::count_pixels_near;
using ofd::test::render_factory;
using ofd::test::render_display_list;

// What the half transparent grey quadrant looks like once it is composited over the white
// canvas: the pixel is premultiplied to 128 * 128 / 255 = 64 and then blended,
// 64 + 255 * (1 - 128 / 255) = 191. Straight alpha carried through unconverted would put
// 128 + 127 there instead, so this value is what distinguishes a premultiplied conversion
// from a missing one.
constexpr int kHalfGreyOverWhite = 191;

// The canvas every test draws on: 100 x 100 DIP, one pixel per DIP.
DisplayList canvas() {
  DisplayList list;
  list.width_dip = 100.0f;
  list.height_dip = 100.0f;
  return list;
}

// Appends one image item placed at `boundary` under `ctm` (the identity when omitted), and
// the request it indexes. The picture is the four quadrant PNG of ofd_fixture.cpp.
void add_image(DisplayList& list, float x, float y, float w, float h,
               const float ctm[6] = nullptr) {
  list.images.push_back(ImageRequest{"img", ofd::test::encode_png_quadrants_8x8()});
  ImageItem item;
  item.image_index = static_cast<int>(list.images.size()) - 1;
  item.dest_x = x;
  item.dest_y = y;
  item.dest_w = w;
  item.dest_h = h;
  if (ctm != nullptr) {
    for (int i = 0; i < 6; ++i) {
      item.transform[i] = ctm[i];
    }
  }
  list.items.push_back(item);
}

// Appends the quadrant picture with its left half cut away by a 二值图: `ImageMask`, which names
// another picture file whose light pixels keep the picture's and whose dark ones hide it.
void add_masked_image(DisplayList& list, float x, float y, float w, float h) {
  list.images.push_back(ImageRequest{"img", ofd::test::encode_png_quadrants_8x8()});
  list.images.push_back(ImageRequest{"mask", ofd::test::encode_png_mask_left_half_8x8()});
  ImageItem item;
  item.image_index = 0;
  item.mask_index = 1;
  item.dest_x = x;
  item.dest_y = y;
  item.dest_w = w;
  item.dest_h = h;
  list.items.push_back(item);
}

// True when the pixel at (x, y) holds these channel values within `tol` levels: the room a
// resampled edge or a premultiplication rounding needs. The canvas starts opaque and every
// picture here is opaque or blended onto it, so alpha is not compared.
bool matches(const Bitmap& bitmap, int x, int y, int red, int green, int blue, int tol = 2) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  if (pixel == nullptr) {
    return false;
  }
  return std::abs(static_cast<int>(pixel[2]) - red) <= tol &&
         std::abs(static_cast<int>(pixel[1]) - green) <= tol &&
         std::abs(static_cast<int>(pixel[0]) - blue) <= tol;
}

// True when the pixel is the white the canvas was cleared to.
bool is_white(const Bitmap& bitmap, int x, int y) {
  return matches(bitmap, x, y, 255, 255, 255);
}

// True when the pixel matches none of the four quadrant colours, i.e. it is a blend.
bool is_blend(const Bitmap& bitmap, int x, int y) {
  return !matches(bitmap, x, y, 255, 0, 0) && !matches(bitmap, x, y, 0, 255, 0) &&
         !matches(bitmap, x, y, 0, 0, 255) &&
         !matches(bitmap, x, y, kHalfGreyOverWhite, kHalfGreyOverWhite, kHalfGreyOverWhite);
}

// A blue page behind everything: what a stamp's paper has to let through, and what a picture's own
// white would cover. Blue rather than red so the picture's red ink stays distinguishable from the
// page on both sides of the keying.
void add_blue_page(DisplayList& list) {
  ofd::PathItem page;
  page.segs = {
      ofd::PathSeg{ofd::PathSeg::Kind::MoveTo, {0.0f, 0.0f}},
      ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {list.width_dip, 0.0f}},
      ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {list.width_dip, list.height_dip}},
      ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {0.0f, list.height_dip}},
      ofd::PathSeg{ofd::PathSeg::Kind::Close, {}},
  };
  page.fill = 0xFF0000FFu;  // 0xAARRGGBB
  list.items.push_back(page);
}

// Appends a 4 x 4 white picture with a red block in it, optionally asking for its paper to be keyed
// out. The fixture is a 24-bit BMP on purpose: keying is for pictures that carry no alpha channel
// of their own -- a scan, a JPEG -- and a PNG stores alpha, so its paper is painted as stored.
void add_white_picture(DisplayList& list, bool paper_is_transparent) {
  ImageRequest request{"paper", ofd::test::encode_bmp_white_with_a_red_block_4x4()};
  request.white_is_transparent = paper_is_transparent;
  list.images.push_back(std::move(request));
  ImageItem item;
  item.image_index = static_cast<int>(list.images.size()) - 1;
  item.dest_x = 10.0f;
  item.dest_y = 10.0f;
  item.dest_w = 40.0f;
  item.dest_h = 40.0f;
  list.items.push_back(item);
}

}  // namespace

TEST_REQUIRES_BACKEND(Direct2D, render_image_keyed_paper_lets_the_page_show_through) {
  // A seal impression is a picture of a stamp on its paper, and the paper is not part of the
  // stamp: the renderer keys it out so the page keeps showing through. The same picture without
  // the flag is the control -- a page's own artwork paints its white as stored, which is what
  // makes the keying visible at all.
  ofd::render::D2dImages cache(render_factory());

  DisplayList keyed = canvas();
  add_blue_page(keyed);
  add_white_picture(keyed, /*paper_is_transparent=*/true);
  const Bitmap keyed_pixels = render_display_list(keyed, 1.0f, nullptr, &cache);
  // The picture is 4 x 4 inside 40 x 40 DIP at (10, 10), so one picture pixel is 10 DIP: (15, 15)
  // reads its top-left pixel, which is paper, and (25, 25) reads the red block, which is ink.
  // Over the paper the blue page shows through -- the paper was dropped -- and the ink still paints.
  CHECK(matches(keyed_pixels, 15, 15, 0, 0, 255));
  CHECK(matches(keyed_pixels, 25, 25, 255, 0, 0));

  DisplayList painted = canvas();
  add_blue_page(painted);
  add_white_picture(painted, /*paper_is_transparent=*/false);
  const Bitmap painted_pixels = render_display_list(painted, 1.0f, nullptr, &cache);
  // Not keyed: the picture's own white covers the page it was placed on, and the ink is still ink.
  CHECK(is_white(painted_pixels, 15, 15));
  CHECK(matches(painted_pixels, 25, 25, 255, 0, 0));
}

TEST_REQUIRES_BACKEND(Direct2D, render_image_placed_at_boundary) {
  // An 8 x 8 picture stretched over the 40 x 20 DIP boundary at (10, 10): each of its
  // quadrants lands in one corner of the rectangle. The sides of the rectangle are
  // deliberately different, because swapping the two scale factors moves the quadrants --
  // a picture of one colour could not show that.
  ofd::render::D2dImages cache(render_factory());
  DisplayList list = canvas();
  add_image(list, 10.0f, 10.0f, 40.0f, 20.0f);

  const Bitmap bitmap = render_display_list(list, 1.0f, nullptr, &cache);

  // The four corners of the drawn rectangle, which are the four corners of the picture.
  CHECK(matches(bitmap, 10, 10, 255, 0, 0));  // top left: red
  CHECK(matches(bitmap, 49, 10, 0, 255, 0));  // top right: green
  CHECK(matches(bitmap, 10, 29, 0, 0, 255));  // bottom left: blue
  CHECK(matches(bitmap, 49, 29, kHalfGreyOverWhite, kHalfGreyOverWhite, kHalfGreyOverWhite));

  // The centre of the rectangle falls on the meeting point of the four quadrants, so it is
  // a mixture of all of them, in none of their colours. A brush that tiled the picture, or
  // clamped it instead of stretching it, would leave one quadrant's own colour here.
  REQUIRE(bitmap.at(30, 20) != nullptr);
  CHECK(is_blend(bitmap, 30, 20));
  // Every channel lands between the values of the quadrants that contributed, so nothing
  // was clamped or left unpainted.
  const std::uint8_t* const centre = bitmap.at(30, 20);
  CHECK(centre[2] > 40 && centre[2] < 210);
  CHECK(centre[1] > 40 && centre[1] < 210);
  CHECK(centre[0] > 40 && centre[0] < 210);

  // Outside the boundary the page is untouched, so the picture covers exactly its box and
  // not a pixel more.
  CHECK(is_white(bitmap, 5, 5));
  CHECK(is_white(bitmap, 55, 20));
  CHECK(is_white(bitmap, 30, 35));
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 2), 100 * 100 - 40 * 20);
}

TEST_REQUIRES_BACKEND(Direct2D, render_image_respects_ctm_rotation) {
  // The picture is written in a boundary at (10, 10) to (30, 30), but the object CTM turns
  // it a quarter turn about (40, 40):
  //   (x, y) -> (-y + 80, x)
  // so the 20 x 20 square is painted at (50, 10)-(70, 30), and the quadrants turn with it:
  // the picture's red top left corner ends up in the top right of the painted square.
  ofd::render::D2dImages cache(render_factory());
  DisplayList list = canvas();
  const float quarter_turn[6] = {0.0f, 1.0f, -1.0f, 0.0f, 80.0f, 0.0f};
  add_image(list, 10.0f, 10.0f, 20.0f, 20.0f, quarter_turn);

  const Bitmap bitmap = render_display_list(list, 1.0f, nullptr, &cache);

  // One sample inside each quadrant of the painted square. The footprint alone would not
  // say which way the picture was turned, and a mirrored mapping would keep the footprint
  // and move these colours to the opposite corners.
  CHECK(matches(bitmap, 54, 14, 0, 0, 255));  // top left: blue
  CHECK(matches(bitmap, 66, 14, 255, 0, 0));  // top right: red
  CHECK(matches(bitmap, 54, 26, kHalfGreyOverWhite, kHalfGreyOverWhite, kHalfGreyOverWhite));
  CHECK(matches(bitmap, 66, 26, 0, 255, 0));  // bottom right: green

  // Where the boundary was written there is nothing left, and the page around the turned
  // square is untouched.
  CHECK(is_white(bitmap, 20, 20));
  CHECK(is_white(bitmap, 40, 20));
  CHECK(is_white(bitmap, 60, 40));
  CHECK(is_white(bitmap, 45, 15));
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 2), 100 * 100 - 20 * 20);
}

TEST_REQUIRES_BACKEND(Direct2D, render_image_unit_square_under_ctm) {
  // The layout pass draws a scaled image as the object's unit square, so the item's
  // destination is mm_to_dip(1) and the CTM scales it. A 5x CTM is an 18.9 DIP square, and
  // the translation places it. The quadrants prove the picture is stretched over exactly
  // that square and not over the page.
  ofd::render::D2dImages cache(render_factory());
  DisplayList list = canvas();
  const float unit = ofd::mm_to_dip(1.0f);
  const float five = 5.0f;
  const float ctm[6] = {five, 0.0f, 0.0f, five, 10.0f, 10.0f};
  add_image(list, 0.0f, 0.0f, unit, unit, ctm);

  const Bitmap bitmap = render_display_list(list, 1.0f, nullptr, &cache);

  const int last = static_cast<int>(10.0f + unit * five) - 1;
  CHECK(matches(bitmap, 10, 10, 255, 0, 0));     // top left: red
  CHECK(matches(bitmap, last, 10, 0, 255, 0));   // top right: green
  CHECK(matches(bitmap, 10, last, 0, 0, 255));   // bottom left: blue
  CHECK(matches(bitmap, last, last, kHalfGreyOverWhite, kHalfGreyOverWhite, kHalfGreyOverWhite));

  // Nothing outside the placed square is touched.
  CHECK(is_white(bitmap, 5, 5));
  CHECK(is_white(bitmap, last + 2, 20));
  CHECK(is_white(bitmap, 20, last + 2));
}

TEST(render_image_mask_cuts_the_picture_out) {
  // The mask's left half is white and its right half black, so the pictures's left quadrants are
  // drawn and its right ones are paper: the cut is a cut, not a fade, and the page shows through
  // where the mask says nothing is there.
  DisplayList list = canvas();
  add_masked_image(list, 10.0f, 10.0f, 40.0f, 20.0f);

  const Bitmap bitmap = render_display_list(list, 1.0f);
  CHECK(matches(bitmap, 14, 13, 255, 0, 0));  // top left: red, kept
  CHECK(matches(bitmap, 14, 27, 0, 0, 255));  // bottom left: blue, kept
  CHECK(matches(bitmap, 46, 13, 255, 255, 255));  // top right: green, cut away
  CHECK(matches(bitmap, 46, 27, 255, 255, 255));  // bottom right: cut away
}

TEST(render_image_mask_of_another_size_is_sampled_nearest) {
  // 表 43 makes the mask the picture's size; one of another size is sampled by nearest neighbour, so
  // a cut still falls on the mask's own edge instead of fading across the pixels around it.
  DisplayList list = canvas();
  list.images.push_back(ImageRequest{"img", ofd::test::encode_png_quadrants_8x8()});
  list.images.push_back(ImageRequest{"mask", ofd::test::encode_png_mask_left_half_8x8()});
  ImageItem item;
  item.image_index = 0;
  item.mask_index = 1;
  item.dest_x = 10.0f;
  item.dest_y = 10.0f;
  item.dest_w = 16.0f;  // twice the mask's own size: the mask says nothing about the picture's
  item.dest_h = 16.0f;
  list.items.push_back(item);

  const Bitmap bitmap = render_display_list(list, 1.0f);
  // The picture spans 10..26 DIP, so the mask's white half covers 10..18: the quadrants under it
  // are drawn, and its black half is paper as usual.
  CHECK(matches(bitmap, 13, 13, 255, 0, 0));
  CHECK(matches(bitmap, 13, 21, 0, 0, 255));
  CHECK(matches(bitmap, 21, 13, 255, 255, 255));
  CHECK(matches(bitmap, 21, 21, 255, 255, 255));
}

TEST(apply_binary_mask_walks_a_bottom_up_picture_the_right_way_round) {
  // A decoder may hand its rows bottom-up, which a negative stride says: the first row of the
  // picture is the last one in memory. A mask that took the stride for a length would walk forward
  // from the last row and clear the wrong pixels -- or leave the buffer.
  constexpr int kWidth = 2;
  constexpr int kHeight = 2;
  constexpr std::ptrdiff_t kStride = -static_cast<std::ptrdiff_t>(kWidth) * 4;
  std::uint8_t picture[2 * 2 * 4];
  for (std::uint8_t& byte : picture) {
    byte = 0x7F;  // an opaque grey in every channel
  }
  // The mask keeps its left column and hides its right one, stored bottom-up like the picture: a
  // negative stride means the rows run backwards from the address the decoder named.
  std::uint8_t mask[2 * 2 * 4];
  for (std::uint8_t& byte : mask) {
    byte = 0xFF;
  }
  // The address of the first row is the *last* row of the buffer when the stride is negative.
  std::uint8_t* const picture_top = picture + (kHeight - 1) * (-kStride);
  std::uint8_t* const mask_top = mask + (kHeight - 1) * (-kStride);
  for (int row = 0; row < kHeight; ++row) {
    std::uint8_t* const mask_row = mask_top + row * kStride;
    for (int column = 1; column < kWidth; ++column) {
      std::uint8_t* const pixel = mask_row + column * 4;
      pixel[0] = 0;
      pixel[1] = 0;
      pixel[2] = 0;
    }
  }

  ofd::render::PixelView picture_view{picture_top, kWidth, kHeight, kStride};
  const ofd::render::MaskView mask_view{mask_top, kWidth, kHeight, kStride};
  REQUIRE(ofd::render::apply_binary_mask(picture_view, mask_view));

  // The left column of both rows is untouched; the right column of both was cleared to transparent
  // black, whichever way round the rows ran.
  for (int row = 0; row < kHeight; ++row) {
    const std::uint8_t* const picture_row = picture_top + row * kStride;
    CHECK_EQ(static_cast<int>(picture_row[3]), 0x7F);
    CHECK_EQ(static_cast<int>(picture_row[4 + 3]), 0);
    CHECK_EQ(static_cast<int>(picture_row[4]), 0);
  }
}
