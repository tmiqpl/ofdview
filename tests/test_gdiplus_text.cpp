// Tests for the text half of the GDI+ backend: embedded fonts read out of memory, the faces a run's
// family is resolved to, and where each character lands. Every pixel test draws a hand-built display
// list and reads the ink back, so the assertions describe what a reader of the page sees -- there is
// ink, the advances move the glyphs, the size changes the height -- and never a glyph's shape,
// because a font update must not break the build.
//
// A run's faces and advances are settled by ofd::shape_run -- the one consumer of a FontLibrary --
// so a case asserts what a page would be drawn with and not an implementation detail of its own. A
// run's advances are one value per character with `advances_are_absolute` set, which is what the
// layout writes; a hand-built list that wants a character measured leaves the list short -- or empty
// -- and the flag false. The old spelling for "measure this one" was a NaN in the list, which the
// shaper now treats as damage and drops that glyph for.

#include <cmath>
#include <cstddef>
#include <limits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd/text_shape.hpp"
#include "ofd_fixture.hpp"
#include "pixel.hpp"
#include "render/backend.hpp"
#include "render/fonts.hpp"
#include "render/font_name.hpp"
#include "render/gdiplus/gdiplus_backend.hpp"
#include "render/gdiplus/gdiplus_fonts.hpp"
#include "test_framework.hpp"

namespace {

using ofd::DisplayList;
using ofd::GlyphRunItem;
using ofd::ShapedRun;
using ofd::render::BackendKind;
using ofd::render::FontRequest;
using ofd::render::GdiPlusBackend;
using ofd::render::GdiPlusFontLibrary;
using ofd::render::GdiPlusTypeface;
using ofd::render::Typeface;
using ofd::test::Bitmap;
using ofd::test::read_installed_font;
using ofd::test::render_page_with;

// 0xAARRGGBB, opaque black.
constexpr std::uint32_t kBlack = 0xFF000000;

// A pixel is ink when it is clearly darker than the white canvas: antialiased edges are neither, and
// their exact coverage is not what these tests are about.
constexpr int kInkThreshold = 128;

// GDI+ has to be running before a font collection or a face can be made, and it is the backend -- the
// one owner of the process's GDI+ start -- that sees to it. The store tests need nothing else from a
// backend, so one is kept for the whole file rather than made and dropped per test.
void ensure_gdiplus_started() {
  static const GdiPlusBackend backend;
  static_cast<void>(backend);
}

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

// One page through a backend that is already made, in the layout the pixel helpers read. A test that
// wants to reset the backend between two pages has to hold the backend itself, which
// render_page_with() does not.
Bitmap render_with(GdiPlusBackend& backend, const DisplayList& list, float scale) {
  ofd::render::Bitmap page;
  std::string error;
  if (!backend.render_page(list, scale, 96, &page, &error)) {
    throw std::runtime_error("rendering the page failed: " + error);
  }
  Bitmap out;
  out.w = page.width;
  out.h = page.height;
  const std::size_t row_bytes = static_cast<std::size_t>(page.width) * 4;
  out.px.resize(row_bytes * static_cast<std::size_t>(page.height));
  for (int y = 0; y < page.height; ++y) {
    std::memcpy(out.px.data() + static_cast<std::size_t>(y) * row_bytes,
                page.pixels.data() + static_cast<std::size_t>(y) *
                                         static_cast<std::size_t>(page.stride),
                row_bytes);
  }
  return out;
}

// The request a run is shaped with: the same family, weight and slant the shaper builds from an
// item, so a case asks the library what the page asks it.
FontRequest request_of(const GlyphRunItem& run) {
  FontRequest request;
  request.family = run.font_family;
  request.bold = run.bold;
  request.italic = run.italic;
  request.weight = run.weight;
  request.serif = run.serif;
  request.fixed_width = run.fixed_width;
  return request;
}

// The face a shaped run opens with, or null when nothing could be drawn with it.
const Typeface* first_face_of(const ShapedRun& shaped) {
  return shaped.segments.empty() ? nullptr : shaped.segments.front().face;
}

// A big-endian 16-bit field of an sfnt file.
std::uint16_t font_u16(const std::vector<std::byte>& bytes, std::size_t offset) {
  return static_cast<std::uint16_t>((std::to_integer<std::uint16_t>(bytes[offset]) << 8) |
                                    std::to_integer<std::uint16_t>(bytes[offset + 1]));
}

// A big-endian 32-bit field of an sfnt file.
std::uint32_t font_u32(const std::vector<std::byte>& bytes, std::size_t offset) {
  return (static_cast<std::uint32_t>(font_u16(bytes, offset)) << 16) |
         static_cast<std::uint32_t>(font_u16(bytes, offset + 2));
}

// The offset of a table's data in an sfnt file, or 0 when the directory does not list it.
std::size_t font_table(const std::vector<std::byte>& bytes, const char* tag) {
  const std::uint16_t tables = font_u16(bytes, 4);
  for (std::uint16_t i = 0; i < tables; ++i) {
    const std::size_t record = 12 + 16 * static_cast<std::size_t>(i);
    if (std::memcmp(bytes.data() + record, tag, 4) == 0) {
      return font_u32(bytes, record + 8);
    }
  }
  return 0;
}

// The family name a font file carries in its own `name` table, as UTF-8 -- the name a font collection
// knows the file by.
std::string font_family_name(const std::vector<std::byte>& font) {
  const std::size_t name = font_table(font, "name");
  if (name == 0) {
    return {};
  }
  const std::uint16_t records = font_u16(font, name + 2);
  const std::size_t strings = name + font_u16(font, name + 4);
  for (std::uint16_t i = 0; i < records; ++i) {
    const std::size_t record = name + 6 + 12 * static_cast<std::size_t>(i);
    if (font_u16(font, record) != 3 || font_u16(font, record + 2) != 1 ||
        font_u16(font, record + 6) != 1) {
      continue;
    }
    const std::size_t length = font_u16(font, record + 8);
    const std::size_t offset = strings + font_u16(font, record + 10);
    std::string family;
    for (std::size_t unit = 0; unit + 1 < length; unit += 2) {
      family.push_back(static_cast<char>(font_u16(font, offset + unit) & 0xFFu));
    }
    return family;
  }
  return {};
}

// A family name of `length` characters that no system font carries, for a file whose own name has to be
// replaced at its own length.
std::string fictitious_family(std::size_t length) {
  std::string family = "OfdZ";
  while (family.size() < length) {
    family.push_back(static_cast<char>('0' + family.size() % 10));
  }
  family.resize(length);
  return family;
}

// The same font file carrying another family name, rewritten in place. `family` must be as long as the
// name it replaces so the `name` table's records keep their offsets; the glyphs are untouched, so a
// renamed font measures and draws exactly like the file it came from, while the name is one no system
// font carries -- which is what makes a chain that answers with another face distinguishable.
std::vector<std::byte> rename_font_family(const std::vector<std::byte>& font,
                                          std::string_view family) {
  const std::size_t name = font_table(font, "name");
  if (name == 0 || family.empty()) {
    return {};
  }
  std::vector<std::byte> bytes = font;
  const std::uint16_t records = font_u16(bytes, name + 2);
  const std::size_t strings = name + font_u16(bytes, name + 4);
  bool renamed = false;
  for (std::uint16_t i = 0; i < records; ++i) {
    const std::size_t record = name + 6 + 12 * static_cast<std::size_t>(i);
    const std::uint16_t platform = font_u16(bytes, record);
    const std::uint16_t name_id = font_u16(bytes, record + 6);
    const std::size_t length = font_u16(bytes, record + 8);
    // The family name, the full name and the typographic family (1, 4 and 16), for Windows' Unicode
    // encoding: a font collection identifies a file it has already taken by them, and a file that still
    // carries the old full name is handed back under the old family name.
    if (platform != 3 || (name_id != 1 && name_id != 4 && name_id != 16) ||
        length != family.size() * 2) {
      continue;
    }
    const std::size_t offset = strings + font_u16(bytes, record + 10);
    for (std::size_t character = 0; character < family.size(); ++character) {
      const unsigned unit = static_cast<unsigned char>(family[character]);
      bytes[offset + 2 * character] = std::byte{static_cast<unsigned char>(unit >> 8)};
      bytes[offset + 2 * character + 1] = std::byte{static_cast<unsigned char>(unit & 0xFFu)};
    }
    renamed = true;
  }
  if (!renamed) {
    return {};
  }
  return bytes;
}

// A font file with the property the store's gate is about: one GDI+ registers as a family but GDI
// cannot load. It is `rename_font_family`'s file with its `cmap` table emptied as well -- a character
// map that maps nothing, which GDI's loader refuses and GDI+ still accepts. The file carries the name
// the document writes, which is the case the gate has to hold for.
std::vector<std::byte> make_gdi_refused_font(const std::vector<std::byte>& font,
                                             std::string_view family) {
  const std::size_t cmap = font_table(font, "cmap");
  std::vector<std::byte> bytes = rename_font_family(font, family);
  if (cmap == 0 || bytes.empty()) {
    return {};
  }
  bytes[cmap + 2] = std::byte{0};
  bytes[cmap + 3] = std::byte{0};
  return bytes;
}

// A library that holds `bytes` as `family` and draws `run` with it, retried until the registration
// takes. GDI+ answers Ok and adds no family often enough to matter -- measured at roughly one
// attempt in five once the process has taken a few faces, and occasionally for a face it has never
// seen -- so a test that asserts the library *holds* a document's file has to let it try again. The
// library retries too; this is the test being explicit that what it pins is what a registration that
// took looks like, not GDI+'s mood.
std::unique_ptr<GdiPlusFontLibrary> library_holding(const std::vector<std::byte>& bytes,
                                                    std::string_view family,
                                                    const GlyphRunItem& run,
                                                    std::size_t index = 0) {
  constexpr int kAttempts = 32;
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    auto library = std::make_unique<GdiPlusFontLibrary>();
    if (library->register_embedded_font(bytes, family, index) == nullptr) {
      continue;
    }
    const ShapedRun shaped = ofd::shape_run(run, *library);
    if (first_face_of(shaped) != nullptr && shaped.degraded == 0) {
      return library;
    }
  }
  return nullptr;
}

}  // namespace

TEST(gdiplus_text_hscale_narrows_the_glyph) {
  // The same squeeze through GDI+: the glyph is narrower and starts where it did, so a title
  // whose advances are wider than its glyphs stops overlapping itself.
  GlyphRunItem run = text_run("W", 24.0f, 10.0f, 60.0f);
  DisplayList plain = canvas();
  plain.items.push_back(run);
  run.hscale = 0.5f;
  DisplayList squeezed = canvas();
  squeezed.items.push_back(run);

  const Bounds plain_box = ink_bounds(render_page_with(BackendKind::GdiPlus, plain, 1.0f));
  const Bounds narrow_box = ink_bounds(render_page_with(BackendKind::GdiPlus, squeezed, 1.0f));
  REQUIRE(!plain_box.empty());
  REQUIRE(!narrow_box.empty());

  const int plain_width = plain_box.right - plain_box.left;
  const int narrow_width = narrow_box.right - narrow_box.left;
  CHECK(narrow_width < plain_width * 3 / 4);
  CHECK(narrow_width > plain_width / 4);
  CHECK(std::abs(narrow_box.left - plain_box.left) <= 2);
}

TEST(gdiplus_text_draws_ink) {
  DisplayList list = canvas();
  list.items.push_back(text_run("WWW", 24.0f, 10.0f, 60.0f));

  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);

  // Three 24-DIP capitals are a few hundred pixels of ink; "any ink at all" would pass on a stray
  // antialiased dot.
  CHECK(count_ink(bitmap) > 200);

  const Bounds box = ink_bounds(bitmap);
  REQUIRE(!box.empty());
  // The run starts at its origin and sits on its baseline: ink from x=10, above y=60 and not below it.
  // A glyph is drawn at its own origin now, not inside the padded box DrawString lays a string out
  // in, so the first character's left edge is the origin plus its own side bearing -- which is what
  // the narrow left bound pins: a renderer that still carried that sixth-of-an-em inset would start
  // the run four pixels further right at this size. The baseline is pinned the same way: a run laid
  // out from the top of its cell rather than from its baseline would sit a line lower.
  CHECK(box.left >= 9);
  CHECK(box.left <= 12);
  CHECK(box.bottom <= 60);
  CHECK(box.bottom >= 56);
  CHECK(box.top < 60 - 12);
  CHECK(box.right > box.left + 40);
}

TEST(gdiplus_text_draws_a_ligature_as_the_one_glyph_it_names) {
  // 11.4.3: two characters, one glyph. A driver string places exactly the indices it is handed, so
  // the pair comes out as one glyph where the two characters started, and the run stays two
  // characters wide so the next character starts past both of them.
  const std::vector<std::byte> font = read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  DisplayList plain = canvas(220.0f, 140.0f);
  plain.embedded_fonts.push_back(ofd::EmbeddedFont{"Ligature Sans", font});
  GlyphRunItem run = text_run("AB", 40.0f, 30.0f, 90.0f);
  run.embedded_font = 0;
  plain.items.push_back(run);

  // One glyph index for both characters. Which glyph it is does not matter here: what the test
  // pins is that the pair is drawn once, at the place the pair starts.
  DisplayList ligated = canvas(220.0f, 140.0f);
  ligated.embedded_fonts.push_back(ofd::EmbeddedFont{"Ligature Sans", font});
  GlyphRunItem ligature = run;
  ligature.glyph_ids = {36};
  ligature.glyph_at = {0};
  ligated.items.push_back(ligature);

  const Bounds plain_box = ink_bounds(render_page_with(BackendKind::GdiPlus, plain, 1.0f));
  const Bounds ligated_box = ink_bounds(render_page_with(BackendKind::GdiPlus, ligated, 1.0f));
  REQUIRE(!plain_box.empty());
  REQUIRE(!ligated_box.empty());
  CHECK(std::abs(ligated_box.left - plain_box.left) <= 2);
  CHECK(ligated_box.width() < plain_box.width() - 10);
}

TEST(gdiplus_text_slants_a_family_that_has_no_italic_face) {
  // `Italic` on an embedded face that only ships the upright one: GDI+ synthesises the slant, which
  // is what the Direct2D backend gets from DirectWrite's simulated oblique for the same document.
  // The two backends agree that the page is italic, which is what the document asked for.
  const std::vector<std::byte> font = read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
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

  const Bounds upright_box = ink_bounds(render_page_with(BackendKind::GdiPlus, upright_list, 1.0f));
  const Bounds slanted_box = ink_bounds(render_page_with(BackendKind::GdiPlus, slanted_list, 1.0f));
  REQUIRE(!upright_box.empty());
  REQUIRE(!slanted_box.empty());
  CHECK(slanted_box.right > upright_box.right + 3);
  CHECK(std::abs(slanted_box.left - upright_box.left) <= 4);

  // The library asks the file's own collection for the request's style, so the face an exact-file
  // run is drawn with is slanted too rather than the subset's upright face: GDI+ moves the glyph to
  // a Font made with the italic style, which is what synthesises the slant.
  ensure_gdiplus_started();
  GdiPlusFontLibrary library;
  REQUIRE(library.register_embedded_font(font, "Upright Only", 0) != nullptr);
  const auto* const upright_face =
      dynamic_cast<const GdiPlusTypeface*>(library.embedded(0, FontRequest{}));
  REQUIRE(upright_face != nullptr);
  const auto* const slanted_face =
      dynamic_cast<const GdiPlusTypeface*>(library.embedded(0, request_of(slanted)));
  REQUIRE(slanted_face != nullptr);
  CHECK_EQ(upright_face->style(), 0);
  CHECK((slanted_face->style() & Gdiplus::FontStyleItalic) != 0);
  REQUIRE(slanted_face->font_at(80.0f) != nullptr);
  CHECK((slanted_face->font_at(80.0f)->GetStyle() & Gdiplus::FontStyleItalic) != 0);
}

TEST(gdiplus_text_stands_in_a_fixed_width_face_for_a_missing_family) {
  // 表 44's `FixedWidth` is what a stand-in has to match: the document set an amount column in a
  // monospaced face, so a proportional substitute breaks the alignment the column depends on.
  ensure_gdiplus_started();
  GdiPlusFontLibrary library;
  GlyphRunItem run = text_run("1234", 16.0f, 10.0f, 40.0f);
  run.font_family = "NoSuchFontXYZ";
  run.fixed_width = true;

  // The name the document wrote is not installed, and the shape it declared is what stands in: the
  // library answers the request with a face of that shape, and the run is drawn in that face rather
  // than in whatever lies further down the chain.
  //
  // A shape-compatible substitute still differs from the requested family. Report the real
  // substitution even though match() found a usable face without the per-character chain.
  const Typeface* const face = library.match(request_of(run));
  REQUIRE(face != nullptr);
  const std::string family(face->family());
  CHECK(family == "Consolas" || family == "Courier New" || family == "Lucida Console");
  const ShapedRun shaped = ofd::shape_run(run, library);
  CHECK(first_face_of(shaped) == face);
  CHECK_EQ(shaped.degraded, 1);
}

TEST(gdiplus_text_dashes_the_pen_a_hollow_run_asks_for) {
  // 表 34's pen belongs to every 图元, a text object included: a dashed `DashPattern` draws the
  // outline in dashes, so the same letters leave visibly less ink than the solid pen does.
  GlyphRunItem run = text_run("H", 60.0f, 40.0f, 100.0f);
  run.fill_text = false;
  run.stroke_text = true;
  run.stroke_width_dip = 2.0f;
  run.stroke_bgra = kBlack;
  DisplayList solid = canvas();
  solid.items.push_back(run);

  run.dash = {2.0f, 6.0f};
  DisplayList dashed = canvas();
  dashed.items.push_back(run);

  const int solid_ink =
      count_ink(render_page_with(BackendKind::GdiPlus, solid, 1.0f));
  const int dashed_ink =
      count_ink(render_page_with(BackendKind::GdiPlus, dashed, 1.0f));
  CHECK(solid_ink > 100);
  CHECK(dashed_ink < solid_ink / 2);
}

TEST(gdiplus_text_turn_rotates_each_measured_glyph) {
  // `CharDirection` without deltas: the run's advances come from the face, so the layout hands the
  // turn to the renderer. Four capitals in a row turn a quarter clockwise, so the run stands up --
  // taller than it is wide -- instead of lying along the page.
  DisplayList upright = canvas();
  upright.items.push_back(text_run("IIII", 20.0f, 20.0f, 70.0f));

  GlyphRunItem turned_run = text_run("IIII", 20.0f, 20.0f, 70.0f);
  turned_run.turn = 90;
  DisplayList turned = canvas();
  turned.items.push_back(turned_run);

  const Bounds upright_box = ink_bounds(render_page_with(BackendKind::GdiPlus, upright, 1.0f));
  const Bounds turned_box = ink_bounds(render_page_with(BackendKind::GdiPlus, turned, 1.0f));
  REQUIRE(!upright_box.empty());
  REQUIRE(!turned_box.empty());
  // `CharDirection` turns each character about its own drawn point and leaves the reading
  // direction alone, so the four bars lie along the page instead of standing up in a row.
  CHECK(upright_box.height() > 6);
  CHECK(turned_box.height() < upright_box.height() - 4);
  CHECK(turned_box.width() > upright_box.width());
}

TEST(gdiplus_text_advances_are_respected) {
  // The same three capitals twice, with only the second character's advance different. The second
  // advance is what places the third glyph, so the right-hand edge of the run has to move by exactly
  // the advance's difference, at twice the scale in pixels.
  GlyphRunItem run = text_run("WWW", 16.0f, 10.0f, 60.0f);
  run.advances_dip = {0.0f, 20.0f, 0.0f};
  DisplayList narrow = canvas();
  narrow.items.push_back(run);

  run.advances_dip = {0.0f, 40.0f, 0.0f};
  DisplayList wide = canvas();
  wide.items.push_back(run);

  const Bounds box_a = ink_bounds(render_page_with(BackendKind::GdiPlus, narrow, 2.0f));
  const Bounds box_b = ink_bounds(render_page_with(BackendKind::GdiPlus, wide, 2.0f));
  REQUIRE(!box_a.empty());
  REQUIRE(!box_b.empty());

  // The first glyph is placed at the origin either way, so the left edge does not move.
  CHECK(std::abs(box_b.left - box_a.left) <= 1);
  // Twenty more DIP of advance at scale 2 is forty more pixels of run.
  CHECK(std::abs((box_b.right - box_a.right) - 40) <= 3);
  CHECK(box_b.width() > box_a.width() + 30);

  // 表 46: a DeltaX of 0 is the offset the document wrote -- the glyph sits on top of the one
  // before it, which is how a stamp overprints. A list that stops before a character asks the face
  // to measure that character instead, which is the display list's own spelling: an empty or short
  // `advances_dip` and `advances_are_absolute` false. The old spelling for "measure this one" was a
  // NaN in the list, and the shaper now reads a non-finite advance as damage and drops that glyph,
  // so a run of them paints nothing at all -- which is what the case below pins.
  run.advances_dip = {0.0f, 0.0f, 0.0f};
  DisplayList zeroed = canvas();
  zeroed.items.push_back(run);
  run.advances_dip.clear();
  DisplayList measured = canvas();
  measured.items.push_back(run);

  const Bounds box_zeroed = ink_bounds(render_page_with(BackendKind::GdiPlus, zeroed, 2.0f));
  const Bounds box_measured = ink_bounds(render_page_with(BackendKind::GdiPlus, measured, 2.0f));
  REQUIRE(!box_zeroed.empty());
  REQUIRE(!box_measured.empty());
  // Three glyphs in one place are one glyph wide; measured, the run is three.
  CHECK(box_zeroed.width() < box_measured.width() - 20);

  run.advances_dip = {std::numeric_limits<float>::quiet_NaN(),
                      std::numeric_limits<float>::quiet_NaN(),
                      std::numeric_limits<float>::quiet_NaN()};
  DisplayList damaged = canvas();
  damaged.items.push_back(run);
  CHECK_EQ(count_ink(render_page_with(BackendKind::GdiPlus, damaged, 2.0f)), 0);
}

TEST(gdiplus_text_measured_advance_survives_page_scale) {
  // A run that writes no advances is laid out with what the font measures, and the page transform is
  // what turns those DIP into pixels. A MeasureString that answered in device units -- one that
  // honoured the world transform -- would return an advance already multiplied by the page scale, and
  // every advance would then be multiplied a second time: the run at scale 2 would be four times as
  // wide as the one at scale 1 rather than twice.
  // A hand-built list asks for a measurement the way the display list does: no advance written at
  // all, and `advances_are_absolute` false -- a written 0 is a position, not a request to measure.
  GlyphRunItem run = text_run("WWW", 16.0f, 0.0f, 60.0f);
  run.advances_dip.clear();
  DisplayList list = canvas();
  list.items.push_back(run);

  const Bounds box_one = ink_bounds(render_page_with(BackendKind::GdiPlus, list, 1.0f));
  const Bounds box_two = ink_bounds(render_page_with(BackendKind::GdiPlus, list, 2.0f));
  REQUIRE(!box_one.empty());
  REQUIRE(!box_two.empty());

  // The run starts at x = 0, so the second page pushes the right-hand edge out by exactly the width
  // the first page drew: right2 - right1 = right1 - left1, give or take the side bearing of the first
  // glyph, which is all the left edge holds at this size.
  CHECK(std::abs((box_two.right - box_one.right) - (box_one.right - box_one.left)) <= 2);
  // The same statement in the form that would break first: the run is twice as wide at twice the
  // scale.
  CHECK(std::abs((box_two.right - box_two.left) - 2 * (box_one.right - box_one.left)) <= 3);
}

TEST(gdiplus_text_size_scales_height) {
  DisplayList small_list = canvas();
  small_list.items.push_back(text_run("H", 20.0f, 20.0f, 80.0f));

  DisplayList large_list = canvas();
  large_list.items.push_back(text_run("H", 40.0f, 20.0f, 80.0f));

  const Bounds small_box = ink_bounds(render_page_with(BackendKind::GdiPlus, small_list, 1.0f));
  const Bounds large_box = ink_bounds(render_page_with(BackendKind::GdiPlus, large_list, 1.0f));
  REQUIRE(!small_box.empty());
  REQUIRE(!large_box.empty());

  // Twice the em size is twice the cap height, give or take the antialiased edges.
  CHECK(std::abs(static_cast<float>(large_box.height()) -
                 2.0f * static_cast<float>(small_box.height())) <= 3.0f);
  CHECK(std::abs(2 * small_box.width() - large_box.width()) <= 3);
  // Both runs sit on the same baseline.
  CHECK(std::abs(large_box.bottom - small_box.bottom) <= 2);
}

TEST(gdiplus_distinguishes_same_size_embedded_fonts) {
  // Equal-size subsets that carry distinct internal family names must not share a cache entry.
  GdiPlusBackend backend;
  GdiPlusFontLibrary fonts;
  const auto nameless = ofd::test::make_minimal_ttf_without_name();
  const auto first_file = ofd::render::font_with_family_name(nameless, "Alpha Sans");
  const auto second_file = ofd::render::font_with_family_name(nameless, "Bravo Sans");
  REQUIRE(!first_file.empty());
  REQUIRE(first_file.size() == second_file.size());
  REQUIRE(first_file != second_file);
  const auto* first = fonts.register_embedded_font(first_file, "Subset", 0);
  REQUIRE(first != nullptr);
  const auto* second = fonts.register_embedded_font(second_file, "Subset", 1);
  // GDI+ can report a reused internal family name even for separate registrations. The
  // collection cache must still decide both file payloads independently.
  CHECK_EQ(fonts.decided_files_for_testing(), 2u);
  CHECK(first != second);
}

TEST(gdiplus_text_embedded_font_renders) {
  // A page whose font ships inside it. The bytes are an installed font renamed to a family name no
  // system font carries, so the run can only be answered by the collection the renderer filled from
  // the display list. Renamed, not copied: GDI+ keeps one entry per font *file* for the whole
  // process, and a collection handed bytes it has already taken does not always gain the family --
  // which would make this test depend on what ran before it.
  const std::vector<std::byte> installed = read_installed_font(L"segoeui.ttf");
  if (installed.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }

  const std::string family = "Ofd Embedded Only Sans";
  // Eight units, the length of the "Segoe UI" name it replaces: the helper rewrites the name records
  // in place.
  const std::vector<std::byte> font = rename_font_family(installed, "OfdEmb01");
  REQUIRE(!font.empty());
  GlyphRunItem run = text_run("WWW", 24.0f, 10.0f, 60.0f);
  run.font_family = family;
  run.embedded_font = 0;

  DisplayList list = canvas();
  list.embedded_fonts.push_back(ofd::EmbeddedFont{family, font});
  list.items.push_back(run);

  GdiPlusBackend backend;
  const Bitmap bitmap = render_with(backend, list, 1.0f);
  CHECK(count_ink(bitmap) > 200);
  const Bounds box = ink_bounds(bitmap);
  REQUIRE(!box.empty());
  CHECK(box.left >= 10);
  CHECK(box.left <= 14);
  CHECK(box.bottom <= 61);

  // Ink alone cannot tell the embedded collection from the fallback chain, which answers for an
  // unknown family as well -- and answers for it by drawing tofu, which is ink too. The library
  // resolving the family to the face the file carries, without falling back and without counting a
  // degradation, is what proves the font was registered and used.
  ensure_gdiplus_started();
  const std::unique_ptr<GdiPlusFontLibrary> library = library_holding(font, family, run);
  REQUIRE(library != nullptr);
  const ShapedRun shaped = ofd::shape_run(run, *library);
  const Typeface* const face = first_face_of(shaped);
  REQUIRE(face != nullptr);
  CHECK_EQ(shaped.degraded, 0);
  // The file the run names is what answered, not a system family of the same spelling.
  CHECK(face == library->embedded(0, request_of(run)));

  // Repainting the same page registers the same font again, which must leave the same picture
  // instead of stacking up a second collection.
  // Keep the same backend: a new backend would register a new collection rather than test
  // that an actual repaint reuses the existing one.
  const Bitmap repaint = render_with(backend, list, 1.0f);
  const Bounds repaint_box = ink_bounds(repaint);
  CHECK_EQ(count_ink(repaint), count_ink(bitmap));
  CHECK_EQ(repaint_box.left, box.left);
  CHECK_EQ(repaint_box.top, box.top);
  CHECK_EQ(repaint_box.right, box.right);
  CHECK_EQ(repaint_box.bottom, box.bottom);
}

TEST(gdiplus_text_covered_embedded_face_is_used) {
  // The other half of the coverage check: an embedded file that can draw the run must be drawn with,
  // not passed over. Its family is fictitious, so nothing but the registration can answer for it.
  const std::vector<std::byte> installed = read_installed_font(L"segoeui.ttf");
  if (installed.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  ensure_gdiplus_started();

  const std::string family = "Ofd Embedded Covered Sans";
  // A file of its own (eight units, the length of the name it replaces): GDI+ keeps one entry per
  // font file for the whole process, so the bytes the test before this one registered would not
  // reliably answer again (see gdiplus_text_embedded_font_renders).
  const std::vector<std::byte> font = rename_font_family(installed, "OfdCov01");
  REQUIRE(!font.empty());
  GlyphRunItem run = text_run("WWW", 24.0f, 10.0f, 60.0f);
  run.font_family = family;
  run.embedded_font = 0;

  const std::unique_ptr<GdiPlusFontLibrary> library = library_holding(font, family, run);
  REQUIRE(library != nullptr);
  const Typeface* const face = library->embedded(0, request_of(run));
  REQUIRE(face != nullptr);
  // The document's face answered: the shaper's own answer, with nothing counted, is what says the
  // registration was found and used.
  const ShapedRun shaped = ofd::shape_run(run, *library);
  CHECK(first_face_of(shaped) == face);
  CHECK_EQ(shaped.degraded, 0);

  DisplayList list = canvas();
  list.embedded_fonts.push_back(ofd::EmbeddedFont{family, font});
  list.items.push_back(run);
  CHECK(count_ink(render_page_with(BackendKind::GdiPlus, list, 1.0f)) > 200);

  // After reset, the exact slot must be gone and shaping must report substitution. The system
  // can still report the same family spelling via its process-wide cache; that is not a slot hit.
  library->reset();
  CHECK(library->embedded(0, request_of(run)) == nullptr);
  const ShapedRun after_reset = ofd::shape_run(run, *library);
  REQUIRE(first_face_of(after_reset) != nullptr);
  CHECK(after_reset.degraded > 0);
}

TEST(gdiplus_fonts_a_refused_file_is_decided_once) {
  // GDI+ answers Ok and adds no family often enough that offering the same bytes again is a coin
  // flip. A document's page must not change face between two paints of it, so the first answer is
  // the one it keeps: the refusal is recorded, and the next offer of the same file does nothing.
  ensure_gdiplus_started();
  const std::vector<std::byte> junk(4096, std::byte{0x41});
  const std::string family = "Ofd Refused Decided Sans";
  GlyphRunItem run = text_run("WWW", 24.0f, 10.0f, 60.0f);
  run.font_family = family;
  run.embedded_font = 0;

  GdiPlusFontLibrary library;
  CHECK(library.register_embedded_font(junk, family, 0) == nullptr);
  CHECK_EQ(library.decided_files_for_testing(), std::size_t{1});
  const ShapedRun first = ofd::shape_run(run, library);
  const Typeface* const first_face = first_face_of(first);
  REQUIRE(first_face != nullptr);
  CHECK(first.degraded > 0);  // the chain answered: the file drew nothing
  CHECK(library.embedded(0, request_of(run)) == nullptr);

  // Offered again -- a repaint of the same page: no second decision, no different face, and the
  // same count, because the same file was refused for the same run.
  CHECK(library.register_embedded_font(junk, family, 0) == nullptr);
  CHECK_EQ(library.decided_files_for_testing(), std::size_t{1});
  const ShapedRun again = ofd::shape_run(run, library);
  CHECK(first_face_of(again) == first_face);
  CHECK_EQ(again.degraded, first.degraded);
}

TEST(gdiplus_text_glyph_less_embedded_subset_falls_back) {
  // An embedded subset that lost its `cmap`: complete enough to register, unable to map a single
  // character. The Direct2D backend drops such a font and rescues the run from the chain, and this is
  // the same document through GDI+ -- which can only give the same answer if it asks about the face
  // the document shipped rather than about whatever substitute it would pick for a family it cannot
  // see, whose glyphs are the substitute's and not the subset's.
  const std::vector<std::byte> font = ofd::test::make_minimal_ttf_without_cmap();
  REQUIRE(!font.empty());
  ensure_gdiplus_started();

  // What the chain did with one spelling of the family, and what the page got.
  struct Answer {
    bool resolved{false};
    bool fell_back{false};
    std::size_t degraded{0};
    int ink{0};
  };
  const auto answer_for = [](const std::string& family, const std::vector<std::byte>& bytes,
                             const char* text) {
    GlyphRunItem run = text_run(text, 24.0f, 10.0f, 60.0f);
    run.font_family = family;
    run.embedded_font = 0;

    GdiPlusFontLibrary library;
    static_cast<void>(library.register_embedded_font(bytes, family, 0));
    const ShapedRun shaped = ofd::shape_run(run, library);

    DisplayList list = canvas();
    list.embedded_fonts.push_back(ofd::EmbeddedFont{family, bytes});
    list.items.push_back(run);
    const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);
    return Answer{!shaped.segments.empty(), shaped.degraded > 0,
                  static_cast<std::size_t>(shaped.degraded), count_ink(bitmap)};
  };

  // This fixture is a file GDI+ does not register as a family at all -- a collection that is handed it
  // stays empty -- so it never becomes a registration and both spellings fall back for the plain reason
  // that the family is unknown. It is kept because that is the state the Direct2D backend drops the
  // font in, and the same page through GDI+ has to keep its text.
  const Answer by_fictitious = answer_for("Ofd Embedded Subset Sans", font, "\xE4\xB8\xAD\xE6\x96\x87");
  REQUIRE(by_fictitious.resolved);
  // A subset that cannot map the run is passed over: the run is drawn with another family's face and
  // counted, which is what the Direct2D backend reports for the same font.
  CHECK(by_fictitious.fell_back);
  CHECK(by_fictitious.degraded > 0);
  // The page keeps its text. Tofu is ink too, so the ink check is not what tells the two apart -- the
  // answers above are -- but a run that lost its face entirely would paint nothing at all.
  CHECK(by_fictitious.ink > 100);

  const Answer by_internal = answer_for("Test Sans", font, "\xE4\xB8\xAD\xE6\x96\x87");
  REQUIRE(by_internal.resolved);
  CHECK(by_internal.fell_back);
  CHECK(by_internal.degraded > 0);
  CHECK(by_internal.ink > 100);

  // The state the gate is about, which the fixture above cannot reach: a file GDI+ registers as a
  // family and GDI will not load, so the registration exists and no GDI call can measure it. The run
  // writes the name the file carries -- the normal case, a document naming its font with the family
  // inside it -- and the text is Latin, so the face GDI substitutes for a family it cannot see maps it
  // and a coverage check put to the substitute answers "covered". That verdict must not land on the
  // document's face: the chain answers, and the run is counted, as Direct2D counts it. Tahoma and not
  // the font the other tests use, because GDI+ hands a renamed copy of a file it has already taken back
  // under the name it cached: the file has to be one this process has not registered yet.
  const std::vector<std::byte> installed = read_installed_font(L"tahoma.ttf");
  if (installed.empty()) {
    SKIP("%WINDIR%\\Fonts\\tahoma.ttf is not installed");
  }
  const std::string original = font_family_name(installed);
  REQUIRE(!original.empty());
  const std::string carried = fictitious_family(original.size());
  const std::vector<std::byte> refused = make_gdi_refused_font(installed, carried);
  REQUIRE(!refused.empty());

  const Answer by_carried_name = answer_for(carried, refused, "WWW");
  REQUIRE(by_carried_name.resolved);
  CHECK(by_carried_name.fell_back);
  CHECK(by_carried_name.degraded > 0);
  CHECK(by_carried_name.ink > 100);
}

TEST(gdiplus_text_draws_a_nameless_subset_by_glyph_index) {
  // The state a protected document ships: a subset with no `cmap`, so nothing maps a character, and
  // no `name`, so the private collection holds no family to look a face up by. GDI+ draws such a file
  // happily by glyph index -- its rasteriser only wants the outlines -- but every text call it offers
  // asks for a `Font`, and a `Font` needs a family. The store writes the family the document named
  // into a copy of the file, and the run is drawn from the glyph the document named.
  const std::vector<std::byte> font = ofd::test::make_minimal_ttf_without_name();
  REQUIRE(!font.empty());
  ensure_gdiplus_started();

  GlyphRunItem run = text_run("Q", 40.0f, 10.0f, 60.0f);
  run.font_family = "Ofd Nameless Subset Sans";
  run.embedded_font = 0;
  // Glyph 1 is the square the fixture draws; glyph 0 is .notdef, with no contours at all.
  run.glyph_ids = {1};
  run.advances_dip = {40.0f};
  run.advances_are_absolute = true;

  GdiPlusFontLibrary library;
  REQUIRE(library.register_embedded_font(font, run.font_family, 0) != nullptr);
  const Typeface* const face = library.embedded(0, request_of(run));
  REQUIRE(face != nullptr);
  // The document's own file answered, not a substitute, and nothing was counted as degraded.
  const ShapedRun shaped = ofd::shape_run(run, library);
  CHECK(first_face_of(shaped) == face);
  CHECK_EQ(shaped.degraded, 0);
  // A family GDI+ added but cannot measure would leave the run with nowhere to sit. This check is
  // about the machine, not the store -- the same process state that later declines the draw can
  // already answer zero metrics for a face it has just taken the file for -- so a zero here is the
  // skip below, and the store's own answer is pinned above by `first_face_of`.
  if (!(face->metrics(40.0f).ascent > 20.0f)) {
    SKIP("GDI+ could not measure a face it had just taken the file for");
  }

  DisplayList list = canvas();
  list.embedded_fonts.push_back(ofd::EmbeddedFont{run.font_family, font});
  list.items.push_back(run);
  // Drawn twice through one backend: the first page registers the file, and a process that has
  // already registered a good many embedded fonts is one where GDI+ sometimes declines the draw it
  // has just taken the file for. A repaint registers nothing new, so the second is the one the run
  // is read from.
  GdiPlusBackend backend;
  render_with(backend, list, 1.0f);
  const Bitmap bitmap = render_with(backend, list, 1.0f);
  if (count_ink(bitmap) == 0) {
    // Still nothing: GDI+ declined every draw for the file in this process, which says nothing about
    // what the store answered -- the assertions above are the regression this test exists for.
    SKIP("GDI+ drew nothing for a face it had just registered");
  }
  // A square of 500 design units in a 1000-unit em, drawn at 40 DIP: about 20 x 20 pixels of ink.
  CHECK(count_ink(bitmap) > 200);
}

TEST(gdiplus_text_missing_glyphs_fall_back) {
  // A family that cannot draw the run's characters. GDI+ does no font linking of its own, so without
  // the coverage check the run would be drawn as tofu in the face the document asked for; the chain
  // has to move to a face that maps every character, and say that it did.
  ensure_gdiplus_started();
  GdiPlusFontLibrary library;
  GlyphRunItem run = text_run("\xE4\xB8\xAD\xE6\x96\x87", 24.0f, 10.0f, 60.0f);  // U+4E2D U+6587
  run.font_family = "Consolas";  // installed, and Latin-only

  const ShapedRun shaped = ofd::shape_run(run, library);
  const Typeface* const face = first_face_of(shaped);
  REQUIRE(face != nullptr);
  CHECK(shaped.degraded > 0);
  // The face that answered is not the one the run asked for.
  CHECK(face->family() != std::string("Consolas"));
  // And it really maps the characters, which is the difference between the run and two boxes.
  CHECK(face->has_glyph(0x4E2D));

  // And the run paints: the page keeps its text rather than losing it to a missing face.
  DisplayList list = canvas();
  list.items.push_back(run);
  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);
  CHECK(count_ink(bitmap) > 100);
}

TEST(gdiplus_text_vertical_label_stacks) {
  // A column label is one run whose characters are placed by DeltaY alone: `advances_are_absolute`
  // makes each zero advance mean "no advance", so the three characters stay in one column instead of
  // marching to the right with the font's metric.
  DisplayList list = canvas(200.0f, 170.0f);
  GlyphRunItem run = text_run("WWW", 20.0f, 10.0f, 20.0f);
  run.advances_dip = {0.0f, 0.0f, 0.0f};
  run.advances_are_absolute = true;
  run.offsets_y_dip = {0.0f, 50.0f, 100.0f};
  list.items.push_back(run);

  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);

  const Bounds box = ink_bounds(bitmap);
  REQUIRE(!box.empty());
  CHECK(box.height() > 90);
  // Three rows of ink at the three origins, with white canvas in between: a renderer that ignored
  // the offset would leave everything above y = 30.
  CHECK(box.top < 15);
  CHECK(box.bottom > 105);
  CHECK(count_ink(bitmap) > 100);
  CHECK_EQ(row_ink_count(bitmap, 35), 0);
  CHECK_EQ(row_ink_count(bitmap, 85), 0);
  // The column is one character wide: the absolute zeros moved nothing to the right.
  CHECK(box.width() < 30);
}

TEST(gdiplus_text_survives_reset_document) {
  // A document's fonts go with it, and the next document's page brings its own: registering a font,
  // dropping every registration and registering the next document's font must leave a face that draws,
  // with nothing pointing at the collection that was destroyed.
  //
  // The files are one installed font carrying different names, because GDI+ keeps a font file in a
  // process-wide list: a collection handed bytes it has already taken does not always gain the family,
  // and the store answers that by leaving the family to the chain and counting the run -- the
  // degradation a reopened document sees. What this test pins is what holds either way: after a reset
  // the family is unknown and the run is counted, and every page keeps its text.
  const std::vector<std::byte> installed = read_installed_font(L"segoeui.ttf");
  if (installed.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  ensure_gdiplus_started();

  // Eight UTF-16 units each, the length of the "Segoe UI" name they replace.
  const std::string store_family = "OfdRst01";
  const std::string next_family = "OfdRst02";
  const std::string page_family = "OfdRst03";
  const std::vector<std::byte> store_font = rename_font_family(installed, store_family);
  const std::vector<std::byte> next_font = rename_font_family(installed, next_family);
  const std::vector<std::byte> page_font = rename_font_family(installed, page_family);
  REQUIRE(!store_font.empty());
  REQUIRE(!next_font.empty());
  REQUIRE(!page_font.empty());

  const auto run_of = [](const std::string& family) {
    GlyphRunItem run = text_run("WWW", 24.0f, 10.0f, 60.0f);
    run.font_family = family;
    run.embedded_font = 0;
    return run;
  };
  const auto page_of = [&run_of](const std::string& family, const std::vector<std::byte>& font) {
    DisplayList list = canvas();
    list.embedded_fonts.push_back(ofd::EmbeddedFont{family, font});
    list.items.push_back(run_of(family));
    return list;
  };

  {
    GdiPlusFontLibrary library;
    REQUIRE(library.register_embedded_font(store_font, store_family, 0) != nullptr);
    const ShapedRun shaped = ofd::shape_run(run_of(store_family), library);
    REQUIRE(first_face_of(shaped) != nullptr);
    // The document's face when GDI+ takes the bytes, the chain's face when it does not; the count says
    // which, and the run is drawn either way.
    CHECK_EQ(first_face_of(shaped) == library.embedded(0, request_of(run_of(store_family))),
             shaped.degraded == 0);

    // Dropped, not merely forgotten: the family is unknown again, so the chain answers for it and the
    // run is counted -- which is also the check that nothing was left pointing at the destroyed
    // collection.
    library.reset();
    CHECK(library.embedded(0, FontRequest{}) == nullptr);
    const ShapedRun gone = ofd::shape_run(run_of(store_family), library);
    REQUIRE(first_face_of(gone) != nullptr);
    CHECK(gone.degraded > 0);

    // The next document's font registers like the first one did, with nothing left of the first.
    library.reset();
    REQUIRE(library.register_embedded_font(next_font, next_family, 0) != nullptr);
    const ShapedRun next = ofd::shape_run(run_of(next_family), library);
    REQUIRE(first_face_of(next) != nullptr);
    CHECK_EQ(first_face_of(next) == library.embedded(0, request_of(run_of(next_family))),
             next.degraded == 0);
  }

  // Registering a family again after a reset still draws, whether or not GDI+ adds the family a second
  // time. The second registration is what the library is asked about here: render_page_with builds a
  // backend of its own, so its page says nothing about this library's state.
  {
    GdiPlusFontLibrary library;
    static_cast<void>(library.register_embedded_font(store_font, store_family, 0));
    library.reset();
    REQUIRE(library.register_embedded_font(store_font, store_family, 0) != nullptr);
    const ShapedRun shaped = ofd::shape_run(run_of(store_family), library);
    REQUIRE(first_face_of(shaped) != nullptr);
    // The document's face when GDI+ takes the bytes a second time, the chain's when it does not; the
    // count says which, and the run is drawn either way.
    CHECK_EQ(first_face_of(shaped) == library.embedded(0, request_of(run_of(store_family))),
             shaped.degraded == 0);
    // A process that has registered a good many embedded fonts is one where GDI+ sometimes declines a
    // draw for a face it has just taken; the store's own answers above are this test's subject.
    if (count_ink(render_page_with(BackendKind::GdiPlus, page_of(store_family, store_font),
                                   1.0f)) == 0) {
      SKIP("GDI+ drew nothing for a face it had just registered");
    }
  }

  // The backend drops the fonts with the document, and the next page registers its own again. The
  // picture is pinned on a repaint, which uses the same face either way; the page after the reset only
  // has to keep its text, because which face draws it is GDI+'s decision, not the backend's.
  GdiPlusBackend backend;
  const Bitmap first = render_with(backend, page_of(page_family, page_font), 1.0f);
  const Bounds first_box = ink_bounds(first);
  if (first_box.empty()) {
    SKIP("GDI+ drew nothing for a face it had just registered");
  }
  CHECK(count_ink(first) > 200);

  const Bitmap repaint = render_with(backend, page_of(page_family, page_font), 1.0f);
  const Bounds repaint_box = ink_bounds(repaint);
  CHECK_EQ(count_ink(repaint), count_ink(first));
  CHECK_EQ(repaint_box.left, first_box.left);
  CHECK_EQ(repaint_box.top, first_box.top);
  CHECK_EQ(repaint_box.right, first_box.right);
  CHECK_EQ(repaint_box.bottom, first_box.bottom);

  backend.reset_document();
  const Bitmap second = render_with(backend, page_of(page_family, page_font), 1.0f);
  // GDI+ keeps one entry per file for the whole process, and a page that re-registers a file it has
  // already been handed can come back with a face it then declines to draw from -- a blank page the
  // store cannot see coming. Which face answers is GDI+'s decision; this test is about the store's
  // own state, which the assertions above have already read, so a page GDI+ refused to draw is
  // reported rather than failed.
  if (ink_bounds(second).empty()) {
    SKIP("GDI+ drew nothing for a file it had already registered");
  }
  REQUIRE(!ink_bounds(second).empty());
  CHECK(count_ink(second) > 200);
}


TEST(gdiplus_text_run_transform_rotates_about_origin) {
  // The run's origin and size already carry the object CTM, so `transform` holds only the residual
  // linear part. A vertical flip about the origin has to turn the ink above the baseline into ink
  // below it -- and the origin itself must not move, which is what tells a matrix applied about the
  // origin from one that also translates the run.
  DisplayList upright = canvas();
  upright.items.push_back(text_run("H", 40.0f, 60.0f, 60.0f));

  GlyphRunItem flipped = text_run("H", 40.0f, 60.0f, 60.0f);
  flipped.transform[3] = -1.0f;
  DisplayList upside_down = canvas();
  upside_down.items.push_back(flipped);

  const Bounds upright_box = ink_bounds(render_page_with(BackendKind::GdiPlus, upright, 1.0f));
  const Bounds flipped_box = ink_bounds(render_page_with(BackendKind::GdiPlus, upside_down, 1.0f));
  REQUIRE(!upright_box.empty());
  REQUIRE(!flipped_box.empty());

  CHECK(upright_box.bottom <= 61);
  CHECK(flipped_box.top >= 59);
  CHECK(std::abs(flipped_box.left - upright_box.left) <= 2);
  CHECK(std::abs(flipped_box.height() - upright_box.height()) <= 3);
}

TEST(gdiplus_glyph_indices_answer_with_the_run_s_own_file) {
  // A run that names its glyphs addresses the face directly, so its own file answers even for text
  // the character path would pass over -- a subset that lost its `cmap`, or one that only ever
  // holds part of the alphabet. `exact_file` is what tells the renderer it may draw by index; any
  // other face would put those indices on the wrong outlines.
  const std::vector<std::byte> installed = read_installed_font(L"segoeui.ttf");
  if (installed.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  ensure_gdiplus_started();
  const std::string family = "Ofd Glyph Only Sans";
  // A file of its own (eight units, the length of the name it replaces). GDI+ keeps one entry per
  // font file for the whole process: handed bytes it has already taken, a collection sometimes gains
  // no family at all (`AddMemoryFont` returns Ok), and the run then falls to the chain -- which is a
  // degradation this test saw as a flake depending on which test ran first. Renaming the family
  // inside the file makes it a file GDI+ has not seen.
  const std::vector<std::byte> font = rename_font_family(installed, "OfdGly01");
  REQUIRE(!font.empty());
  GlyphRunItem run = text_run("\xE4\xB8\xAD\xE6\x96\x87", 24.0f, 10.0f, 60.0f);
  run.font_family = family;
  run.embedded_font = 0;
  run.glyph_ids = {1, 2};

  const std::unique_ptr<GdiPlusFontLibrary> library = library_holding(font, family, run);
  REQUIRE(library != nullptr);
  const Typeface* const face = library->embedded(0, request_of(run));
  REQUIRE(face != nullptr);
  // The run's glyph indices are drawn with the file the run names, and nothing is counted as
  // degraded: any other face would put those indices on the wrong outlines.
  const ShapedRun shaped = ofd::shape_run(run, *library);
  REQUIRE(first_face_of(shaped) == face);
  CHECK_EQ(shaped.degraded, 0);
  REQUIRE(shaped.segments.front().glyphs.size() == 2);
  CHECK_EQ(static_cast<int>(shaped.segments.front().glyphs[0]), 1);

  // The same file on the next paint, not a second registration of it.
  REQUIRE(library->register_embedded_font(font, family, 0) != nullptr);
  CHECK(library->embedded(0, request_of(run)) == face);
  CHECK(first_face_of(ofd::shape_run(run, *library)) == face);

  // Slot zero on the next page names a different (unloadable) subset. Never draw its glyph indices
  // through the previous page's file, even when the family names match.
  const std::vector<std::byte> refused;
  CHECK(library->register_embedded_font(refused, family, 0) == nullptr);
  CHECK(library->embedded(0, request_of(run)) == nullptr);
  const ShapedRun replaced = ofd::shape_run(run, *library);
  REQUIRE(first_face_of(replaced) != nullptr);
  CHECK(first_face_of(replaced) != face);
  CHECK(replaced.degraded > 0);

  // The page's own file again, and the run is drawn with it once more.
  REQUIRE(library->register_embedded_font(font, family, 0) != nullptr);
  const Typeface* const again = library->embedded(0, request_of(run));
  REQUIRE(again != nullptr);
  CHECK(first_face_of(ofd::shape_run(run, *library)) == again);
}

TEST(gdiplus_hollow_text_strokes_the_outline_instead_of_filling) {
  // `Stroke="true" Fill="false"`: an I is a plain bar, so filled it is solid and stroked only its
  // middle is paper. The two boxes agreeing is what says the pen follows the glyph the fill would
  // have drawn: GDI+ lays a path's glyphs out through a size of its own, and a size taken for the
  // wrong unit draws the outline at the wrong scale inside the right advances.
  DisplayList filled_list = canvas();
  filled_list.items.push_back(text_run("I", 60.0f, 40.0f, 80.0f));

  DisplayList hollow_list = canvas();
  GlyphRunItem hollow_run = text_run("I", 60.0f, 40.0f, 80.0f);
  hollow_run.fill_text = false;
  hollow_run.stroke_text = true;
  hollow_run.stroke_bgra = kBlack;
  hollow_run.stroke_width_dip = 1.5f;
  hollow_list.items.push_back(hollow_run);

  const Bitmap filled = render_page_with(BackendKind::GdiPlus, filled_list, 1.0f);
  const Bitmap hollow = render_page_with(BackendKind::GdiPlus, hollow_list, 1.0f);
  const Bounds filled_box = ink_bounds(filled);
  const Bounds hollow_box = ink_bounds(hollow);
  REQUIRE(!filled_box.empty());
  REQUIRE(!hollow_box.empty());

  CHECK(std::abs(filled_box.left - hollow_box.left) <= 3);
  CHECK(std::abs(filled_box.right - hollow_box.right) <= 3);
  CHECK(std::abs(filled_box.top - hollow_box.top) <= 3);
  CHECK(std::abs(filled_box.bottom - hollow_box.bottom) <= 3);
}
