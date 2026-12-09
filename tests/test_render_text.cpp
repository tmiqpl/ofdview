// Pixel tests for the text half of the Direct2D renderer. Every test draws a hand-built
// display list into an offscreen bitmap and reads the ink back, so the assertions describe
// what a reader of the page sees: there is ink, the advances move the glyphs, the size
// changes the height. Glyph shapes are never compared, because a font update must not break
// the build.
//
// A run's advances are one value per character with `advances_are_absolute` set, which is what
// the layout writes. A hand-built list that wants a character measured leaves the list short --
// or empty -- and the flag false; the shaper reads a written zero as the document's own placement.
// The old spelling for "measure this one" was a NaN in the list, which the shaper now treats as
// damage and drops the glyph for.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "ofd/display_list.hpp"
#include "ofd_fixture.hpp"
#include "pixel.hpp"
#include "render/d2d/d2d_fonts.hpp"
#include "test_framework.hpp"

namespace {

using ofd::DisplayList;
using ofd::GlyphRunItem;
using ofd::test::Bitmap;
using ofd::test::render_display_list;

// 0xAARRGGBB, opaque black.
constexpr std::uint32_t kBlack = 0xFF000000;

// A pixel is ink when it is clearly darker than the white canvas: antialiased edges are
// neither, and their exact coverage is not what these tests are about.
constexpr int kInkThreshold = 128;

// One library for the whole run: it owns a DirectWrite factory, a registered font file loader
// and the system font collection, all of which cost more than a test does. A test that registers
// a font of its own makes its own library.
ofd::render::D2dFontLibrary& fonts() {
  static ofd::render::D2dFontLibrary library;
  return library;
}

void note_skip(const char* why) { std::printf("  (skipped: %s)\n", why); }

DisplayList canvas(float width_dip = 200.0f, float height_dip = 100.0f) {
  DisplayList list;
  list.width_dip = width_dip;
  list.height_dip = height_dip;
  return list;
}

GlyphRunItem text_run(std::string utf8, float size_dip, float origin_x, float origin_y) {
  GlyphRunItem run;
  run.font_family = "Segoe UI";
  run.size_dip = size_dip;
  run.utf8 = std::move(utf8);
  run.origin_x = origin_x;
  run.origin_y = origin_y;
  run.color_bgra = kBlack;
  return run;
}

int count_ink(const Bitmap& bitmap) {
  int count = 0;
  for (int y = 0; y < bitmap.h; ++y) {
    for (int x = 0; x < bitmap.w; ++x) {
      const std::uint8_t* pixel = bitmap.at(x, y);
      if (pixel != nullptr && pixel[2] < kInkThreshold && pixel[1] < kInkThreshold &&
          pixel[0] < kInkThreshold) {
        ++count;
      }
    }
  }
  return count;
}

// Ink pixels in one canvas row, for the tests that assert a band of the page is untouched.
int row_ink_count(const Bitmap& bitmap, int y) {
  int count = 0;
  for (int x = 0; x < bitmap.w; ++x) {
    const std::uint8_t* pixel = bitmap.at(x, y);
    if (pixel != nullptr && pixel[2] < kInkThreshold && pixel[1] < kInkThreshold &&
        pixel[0] < kInkThreshold) {
      ++count;
    }
  }
  return count;
}

// Bounding box of the ink on the canvas; `empty` when nothing was drawn.
struct Bounds {
  int left{0};
  int top{0};
  int right{-1};
  int bottom{-1};
  bool empty() const { return right < left || bottom < top; }
  int width() const { return right - left + 1; }
  int height() const { return bottom - top + 1; }
};

Bounds ink_bounds(const Bitmap& bitmap) {
  Bounds box;
  for (int y = 0; y < bitmap.h; ++y) {
    for (int x = 0; x < bitmap.w; ++x) {
      const std::uint8_t* pixel = bitmap.at(x, y);
      if (pixel == nullptr || pixel[2] >= kInkThreshold || pixel[1] >= kInkThreshold ||
          pixel[0] >= kInkThreshold) {
        continue;
      }
      if (box.empty()) {
        box = Bounds{x, y, x, y};
      } else {
        box.left = x < box.left ? x : box.left;
        box.top = y < box.top ? y : box.top;
        box.right = x > box.right ? x : box.right;
        box.bottom = y > box.bottom ? y : box.bottom;
      }
    }
  }
  return box;
}

}  // namespace

TEST_REQUIRES_BACKEND(Direct2D, render_text_draws_glyphs) {
  DisplayList list = canvas();
  list.items.push_back(text_run("WWW", 24.0f, 10.0f, 60.0f));

  const Bitmap bitmap = render_display_list(list, 1.0f, &fonts());

  // Three 24-DIP capitals are a few hundred pixels of ink; "any ink at all" would pass on a
  // stray antialiased dot.
  CHECK(count_ink(bitmap) > 200);

  const Bounds box = ink_bounds(bitmap);
  REQUIRE(!box.empty());
  // The run starts at its origin and sits on its baseline: ink to the right of x=10, above
  // y=60 and not below it.
  CHECK(box.left >= 10);
  CHECK(box.left <= 14);
  CHECK(box.bottom <= 61);
  CHECK(box.top < 60 - 12);
  CHECK(box.right > box.left + 30);
}

TEST_REQUIRES_BACKEND(Direct2D, render_text_hscale_narrows_the_glyph) {
  // `HScale` squeezes the glyph itself and leaves the pen where the advances put it: a 24-DIP
  // capital drawn at half scale is about half as wide, and its ink still starts at the origin.
  GlyphRunItem run = text_run("W", 24.0f, 10.0f, 60.0f);
  DisplayList plain = canvas();
  plain.items.push_back(run);
  run.hscale = 0.5f;
  DisplayList squeezed = canvas();
  squeezed.items.push_back(run);

  const Bounds plain_box = ink_bounds(render_display_list(plain, 1.0f, &fonts()));
  const Bounds narrow_box = ink_bounds(render_display_list(squeezed, 1.0f, &fonts()));
  REQUIRE(!plain_box.empty());
  REQUIRE(!narrow_box.empty());

  const int plain_width = plain_box.right - plain_box.left;
  const int narrow_width = narrow_box.right - narrow_box.left;
  CHECK(narrow_width < plain_width * 3 / 4);
  CHECK(narrow_width > plain_width / 4);
  CHECK(std::abs(narrow_box.left - plain_box.left) <= 1);
  // The height is the glyph's own, untouched by the squeeze.
  CHECK(std::abs((narrow_box.bottom - narrow_box.top) - (plain_box.bottom - plain_box.top)) <= 2);
}

TEST_REQUIRES_BACKEND(Direct2D, render_text_advances_respected) {
  // The same three capitals twice, with only the first character's advance different. The second
  // and third glyphs are measured by the face, so their places follow the first advance, and the
  // right-hand edge of the run has to move by exactly the advance's difference, at twice the scale
  // in pixels.
  //
  // A hand-built list says "measure this character" the way the display list does: an empty or
  // short `advances_dip` with `advances_are_absolute` false. The layout always writes one value
  // per character and sets the flag, so it never leaves a gap; and the shaper treats a non-finite
  // advance as damage and drops that glyph rather than measuring it, which is why the old NaN
  // spelling was replaced.
  GlyphRunItem run = text_run("WWW", 16.0f, 10.0f, 60.0f);
  run.advances_dip = {20.0f};
  DisplayList narrow = canvas();
  narrow.items.push_back(run);

  run.advances_dip = {40.0f};
  DisplayList wide = canvas();
  wide.items.push_back(run);

  const Bitmap a = render_display_list(narrow, 2.0f, &fonts());
  const Bitmap b = render_display_list(wide, 2.0f, &fonts());

  const Bounds box_a = ink_bounds(a);
  const Bounds box_b = ink_bounds(b);
  REQUIRE(!box_a.empty());
  REQUIRE(!box_b.empty());

  // The first glyph is placed at the origin either way, so the left edge does not move.
  CHECK(std::abs(box_b.left - box_a.left) <= 1);
  // Twenty more DIP of advance at scale 2 is forty more pixels of run.
  CHECK(std::abs((box_b.right - box_a.right) - 40) <= 3);
  CHECK(box_b.width() > box_a.width() + 30);

  // 表 46: a DeltaX of 0 is the offset the document wrote -- the glyph sits on top of the one
  // before it, which is how a stamp overprints. A list that stops before a character asks the
  // face to measure that character instead.
  run.advances_dip = {0.0f, 0.0f, 0.0f};
  DisplayList zeroed = canvas();
  zeroed.items.push_back(run);
  run.advances_dip.clear();
  DisplayList measured = canvas();
  measured.items.push_back(run);

  const Bounds box_zeroed = ink_bounds(render_display_list(zeroed, 2.0f, &fonts()));
  const Bounds box_measured = ink_bounds(render_display_list(measured, 2.0f, &fonts()));
  REQUIRE(!box_zeroed.empty());
  REQUIRE(!box_measured.empty());
  // Three glyphs in one place are one glyph wide; measured, the run is three.
  CHECK(box_zeroed.width() < box_measured.width() - 20);
}

TEST_REQUIRES_BACKEND(Direct2D, render_text_slants_a_family_that_has_no_italic_face) {
  // `Italic` on an embedded face that only has the upright one: DirectWrite draws the letter as it
  // is, so the renderer slants it -- the way GDI+ does for the same document, and the way the file
  // asked to be seen. The slanted run reaches further right at the top than the upright one.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }
  ofd::render::D2dFontLibrary provider;
  REQUIRE(provider.from_memory(font, "Upright Only", 0) != nullptr);

  DisplayList upright_list = canvas(220.0f, 140.0f);
  upright_list.embedded_fonts.push_back(ofd::EmbeddedFont{"Upright Only", font});
  GlyphRunItem upright = text_run("H", 80.0f, 40.0f, 110.0f);
  upright.embedded_font = 0;
  upright_list.items.push_back(upright);

  DisplayList slanted_list = canvas(220.0f, 140.0f);
  slanted_list.embedded_fonts.push_back(ofd::EmbeddedFont{"Upright Only", font});
  GlyphRunItem slanted = upright;
  slanted.italic = true;
  slanted_list.items.push_back(slanted);

  const Bounds upright_box = ink_bounds(render_display_list(upright_list, 1.0f, &provider));
  const Bounds slanted_box = ink_bounds(render_display_list(slanted_list, 1.0f, &provider));
  REQUIRE(!upright_box.empty());
  REQUIRE(!slanted_box.empty());
  // The top of the letter leans right: the slanted ink reaches at least a few pixels further.
  CHECK(slanted_box.right > upright_box.right + 3);
  // The baseline end stays where it was, which is what a shear about the baseline does.
  CHECK(std::abs(slanted_box.left - upright_box.left) <= 4);
}

TEST_REQUIRES_BACKEND(Direct2D, render_text_dashes_the_pen_a_hollow_run_asks_for) {
  // 表 34's pen belongs to every 图元, a text object included: a dashed `DashPattern` draws the
  // outline in dashes, so the same letters leave visibly less ink than the solid pen does.
  GlyphRunItem run = text_run("H", 60.0f, 40.0f, 100.0f);
  run.fill_text = false;
  run.stroke_text = true;
  run.stroke_width_dip = 2.0f;
  run.stroke_bgra = kBlack;
  DisplayList solid_list = canvas();
  solid_list.items.push_back(run);

  run.dash = {2.0f, 6.0f};
  DisplayList dashed_list = canvas();
  dashed_list.items.push_back(run);

  const int solid_ink = count_ink(render_display_list(solid_list, 1.0f, &fonts()));
  const int dashed_ink = count_ink(render_display_list(dashed_list, 1.0f, &fonts()));
  CHECK(solid_ink > 100);
  CHECK(dashed_ink < solid_ink / 2);
}

TEST_REQUIRES_BACKEND(Direct2D, render_text_turn_rotates_each_measured_glyph) {
  // `CharDirection` without deltas: the run's advances come from the face, so the layout hands the
  // turn to the renderer. Four capitals in a row turn a quarter clockwise, so the run stands up --
  // taller than it is wide -- instead of lying along the page.
  const float baseline = 70.0f;
  DisplayList upright = canvas();
  upright.items.push_back(text_run("IIII", 20.0f, 20.0f, baseline));

  GlyphRunItem turned_run = text_run("IIII", 20.0f, 20.0f, baseline);
  turned_run.turn = 90;
  DisplayList turned = canvas();
  turned.items.push_back(turned_run);

  const Bounds upright_box = ink_bounds(render_display_list(upright, 1.0f, &fonts()));
  const Bounds turned_box = ink_bounds(render_display_list(turned, 1.0f, &fonts()));
  REQUIRE(!upright_box.empty());
  REQUIRE(!turned_box.empty());
  // `CharDirection` turns each character about its own drawn point and leaves the reading
  // direction alone, so the four bars lie along the page instead of standing up in a row.
  CHECK(upright_box.height() > 6);
  CHECK(turned_box.height() < upright_box.height() - 4);
  CHECK(turned_box.width() > upright_box.width());
}

TEST_REQUIRES_BACKEND(Direct2D, render_text_size_scales_height) {
  DisplayList small_list = canvas();
  small_list.items.push_back(text_run("H", 20.0f, 20.0f, 80.0f));

  DisplayList large_list = canvas();
  large_list.items.push_back(text_run("H", 40.0f, 20.0f, 80.0f));

  const Bounds small_box = ink_bounds(render_display_list(small_list, 1.0f, &fonts()));
  const Bounds large_box = ink_bounds(render_display_list(large_list, 1.0f, &fonts()));
  REQUIRE(!small_box.empty());
  REQUIRE(!large_box.empty());

  // Twice the em size is twice the cap height, give or take the antialiased edges.
  CHECK(std::abs(static_cast<float>(large_box.height()) -
                 2.0f * static_cast<float>(small_box.height())) <= 3.0f);
  CHECK(std::abs(2 * small_box.width() - large_box.width()) <= 3);
  // Both runs sit on the same baseline.
  CHECK(std::abs(large_box.bottom - small_box.bottom) <= 2);
}

TEST_REQUIRES_BACKEND(Direct2D, render_text_run_transform_rotates_about_origin) {
  // The run's origin and size already carry the object CTM, so `transform` holds only the
  // residual linear part. A vertical flip about the origin has to turn the ink above the
  // baseline into ink below it -- and the origin itself must not move.
  DisplayList upright = canvas();
  upright.items.push_back(text_run("H", 40.0f, 60.0f, 60.0f));

  GlyphRunItem flipped = text_run("H", 40.0f, 60.0f, 60.0f);
  flipped.transform[3] = -1.0f;
  DisplayList upside_down = canvas();
  upside_down.items.push_back(flipped);

  const Bounds upright_box = ink_bounds(render_display_list(upright, 1.0f, &fonts()));
  const Bounds flipped_box = ink_bounds(render_display_list(upside_down, 1.0f, &fonts()));
  REQUIRE(!upright_box.empty());
  REQUIRE(!flipped_box.empty());

  CHECK(upright_box.bottom <= 61);
  CHECK(flipped_box.top >= 59);
  CHECK(std::abs(flipped_box.left - upright_box.left) <= 2);
  CHECK(std::abs(flipped_box.height() - upright_box.height()) <= 3);
}

TEST_REQUIRES_BACKEND(Direct2D, render_text_embedded_font_draws) {
  // A page whose font ships inside it. The bytes are an installed font registered under a
  // family name no system font carries, so unless the renderer registers the display list's
  // embedded_fonts the run is answered by the system fallback chain instead of the document.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }

  const std::string family = "Ofd Embedded Only Sans";
  GlyphRunItem run = text_run("WWW", 24.0f, 10.0f, 60.0f);
  run.font_family = family;
  run.embedded_font = 0;

  DisplayList list = canvas();
  list.embedded_fonts.push_back(ofd::EmbeddedFont{family, font});
  list.items.push_back(run);

  // Its own library: registering a font changes what its family names resolve to, and the
  // rest of this file shares one library.
  ofd::render::D2dFontLibrary provider;
  CHECK(provider.embedded(0, ofd::render::FontRequest{}) == nullptr);
  const Bitmap bitmap = render_display_list(list, 1.0f, &provider);

  // The run drew: ink right of the origin and above the baseline, as for a system font.
  CHECK(count_ink(bitmap) > 200);
  const Bounds box = ink_bounds(bitmap);
  REQUIRE(!box.empty());
  CHECK(box.left >= 10);
  CHECK(box.left <= 14);
  CHECK(box.bottom <= 61);
  CHECK(box.top < 60 - 12);

  // Ink alone cannot tell the embedded collection from the system fallback chain, which
  // answers for an unknown family as well. The face at the position the run names, in the
  // library the page was drawn with, is what proves paint_page registered the list's font --
  // and the shaper places the glyphs through that same face.
  const ofd::render::Typeface* const embedded = provider.embedded(0, ofd::render::FontRequest{});
  REQUIRE(embedded != nullptr);
  CHECK_EQ(embedded->family(), std::string("Segoe UI"));
  CHECK(embedded->has_glyph('W'));

  // Repainting the same page registers the same font again, which must leave the same picture
  // and the same face rather than stacking up a second collection.
  const Bitmap repaint = render_display_list(list, 1.0f, &provider);
  CHECK(provider.embedded(0, ofd::render::FontRequest{}) == embedded);
  const Bounds repaint_box = ink_bounds(repaint);
  CHECK_EQ(count_ink(repaint), count_ink(bitmap));
  CHECK_EQ(repaint_box.left, box.left);
  CHECK_EQ(repaint_box.top, box.top);
  CHECK_EQ(repaint_box.right, box.right);
  CHECK_EQ(repaint_box.bottom, box.bottom);
}

TEST_REQUIRES_BACKEND(Direct2D, render_text_deltay_stacks_glyphs) {
  // DeltaY moves each glyph down the page within one run; the run's origin stays put, so the
  // three capitals must land in three separate bands instead of on one line.
  DisplayList list = canvas(200.0f, 170.0f);
  GlyphRunItem run = text_run("WWW", 20.0f, 10.0f, 20.0f);
  run.offsets_y_dip = {0.0f, 50.0f, 100.0f};
  list.items.push_back(run);

  const Bitmap bitmap = render_display_list(list, 1.0f, &fonts());

  const Bounds box = ink_bounds(bitmap);
  REQUIRE(!box.empty());
  CHECK(box.height() > 90);
  // Three rows of ink at the three origins, with white canvas in between: a renderer that
  // ignored the offset would leave everything above y = 30.
  CHECK(box.top < 15);
  CHECK(box.bottom > 105);
  CHECK(count_ink(bitmap) > 100);
  CHECK_EQ(row_ink_count(bitmap, 35), 0);
  CHECK_EQ(row_ink_count(bitmap, 85), 0);
}

// True when the pixel at (x, y) is plainly inked: antialiased edges are neither.
bool is_ink(const Bitmap& bitmap, int x, int y) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  return pixel != nullptr && pixel[2] < kInkThreshold && pixel[1] < kInkThreshold &&
         pixel[0] < kInkThreshold;
}

TEST_REQUIRES_BACKEND(Direct2D, render_hollow_text_strokes_the_outline_instead_of_filling) {
  // `Stroke="true" Fill="false"`: the letters are their outline. An I is a plain bar -- filled it is
  // solid, stroked only its middle is paper -- so the same glyph twice says what the two switches
  // did, and the box they agree on says the pen follows the glyph the fill would have drawn.
  DisplayList filled_list = canvas();
  filled_list.items.push_back(text_run("I", 60.0f, 40.0f, 80.0f));

  DisplayList hollow_list = canvas();
  GlyphRunItem hollow_run = text_run("I", 60.0f, 40.0f, 80.0f);
  hollow_run.fill_text = false;
  hollow_run.stroke_text = true;
  hollow_run.stroke_bgra = kBlack;
  hollow_run.stroke_width_dip = 1.5f;
  hollow_list.items.push_back(hollow_run);

  const Bitmap filled = render_display_list(filled_list, 1.0f, &fonts());
  const Bitmap hollow = render_display_list(hollow_list, 1.0f, &fonts());
  const Bounds filled_box = ink_bounds(filled);
  const Bounds hollow_box = ink_bounds(hollow);
  REQUIRE(!filled_box.empty());
  REQUIRE(!hollow_box.empty());

  // The outline is the glyph the fill would have drawn: the same bar, give or take the pen.
  CHECK(std::abs(filled_box.left - hollow_box.left) <= 3);
  CHECK(std::abs(filled_box.right - hollow_box.right) <= 3);
  CHECK(std::abs(filled_box.top - hollow_box.top) <= 3);
  CHECK(std::abs(filled_box.bottom - hollow_box.bottom) <= 3);

  // The middle of the bar is inked when it is filled and paper when it is only outlined.
  const int middle_x = (filled_box.left + filled_box.right) / 2;
  const int middle_y = (filled_box.top + filled_box.bottom) / 2;
  CHECK(is_ink(filled, middle_x, middle_y));
  CHECK(!is_ink(hollow, middle_x, middle_y));
  // ... and the outline itself is there, on both edges of the bar. A 1.5 DIP pen is a couple of
  // pixels wide, so its edge is looked for rather than a pixel counted to.
  const auto edge_inked = [&hollow, middle_y](int from, int to) {
    for (int x = from; x <= to; ++x) {
      if (is_ink(hollow, x, middle_y)) {
        return true;
      }
    }
    return false;
  };
  CHECK(edge_inked(hollow_box.left, hollow_box.left + 2));
  CHECK(edge_inked(hollow_box.right - 2, hollow_box.right));
}
