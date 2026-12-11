// The Direct2D font library's tests: which face a request resolves to, what happens to an embedded
// font that cannot be used, what a face measures, and whether the answer is actually drawable. They
// talk to the real DirectWrite chain, because the chain *is* the behaviour under test, and they
// shape through ofd::shape_run -- the one consumer of a FontLibrary -- so a case asserts what a page
// would be drawn with and not an implementation detail of its own.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <dwrite_3.h>

#include "dwrite_baseline.hpp"
#include "ofd/display_list.hpp"
#include "ofd/text_shape.hpp"
#include "ofd_fixture.hpp"
#include "render/d2d/d2d_fonts.hpp"
#include "render/font_style.hpp"
#include "render/font_name.hpp"
#include "render/fonts.hpp"
#include "test_framework.hpp"

namespace {

using ofd::GlyphRunItem;
using ofd::ShapedRun;
using ofd::ShapedSegment;
using ofd::render::D2dFontLibrary;
using ofd::render::D2dTypeface;
using ofd::render::FontRequest;
using ofd::render::Typeface;

// A request for `family` at a regular weight, upright: the shape every case starts from.
FontRequest request_of(std::string_view family, bool italic = false, int weight = 400) {
  FontRequest request;
  request.family = family;
  request.italic = italic;
  request.weight = weight;
  return request;
}

// The face a request resolves to, as the DirectWrite face behind it: what a case reads the
// weight and the slant of.
IDWriteFontFace* font_face_of(const Typeface& face) {
  return static_cast<const D2dTypeface&>(face).font_face();
}

// The stretch a run opens with. A run the document's own face can draw whole has exactly one;
// these tests are about that case, and about what happens when it cannot.
const ShapedSegment* first_segment(const ShapedRun& shaped) {
  return shaped.segments.empty() ? nullptr : &shaped.segments.front();
}

// A run that asks for `family` and draws one letter: enough to prove a family can be shaped.
GlyphRunItem letter_run(std::string family) {
  GlyphRunItem run;
  run.font_family = std::move(family);
  run.size_dip = 24.0f;
  run.utf8 = "A";
  return run;
}

// Whether the library really has `family`: the difference between a fallback that named an
// installed font and one that only named a string.
bool family_installed(D2dFontLibrary& fonts, std::string_view family) {
  const Typeface* const face = fonts.match(request_of(family));
  return face != nullptr && face->family() == family;
}

// The library's answer has to be something that can actually be drawn, not just a name: a glyph for
// the letter and a width for it.
bool draws_something(const Typeface& face) {
  const std::uint16_t glyph = face.glyph_id('A');
  return glyph != 0 && face.advance(24.0f, glyph) > 0.0f;
}

// The face an embedded position holds in the run's own style: the position names the file, so a
// default request asks for it exactly as the page registered it.
const Typeface* embedded_at(const D2dFontLibrary& fonts, std::size_t index) {
  return fonts.embedded(index, ofd::render::FontRequest{});
}

}  // namespace

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_keeps_both_characters_advance_on_a_ligature) {
  // 11.4.3: two characters drawn as one glyph. The ligature carries the advance of both, so the
  // rest of the line starts where the two characters ended and not where the one glyph does.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  D2dFontLibrary fonts;
  REQUIRE(fonts.register_embedded_font(font, "Ligature Sans", 0) != nullptr);

  GlyphRunItem probe = letter_run("Ligature Sans");
  probe.embedded_font = 0;
  probe.utf8 = "AB";
  const ShapedRun mapped = ofd::shape_run(probe, fonts);
  REQUIRE(!mapped.segments.empty());
  REQUIRE(mapped.segments.front().glyphs.size() == std::size_t{2});

  GlyphRunItem ligature = probe;
  ligature.glyph_ids = {mapped.segments.front().glyphs[0]};
  ligature.glyph_at = {0};
  ligature.advances_dip = {10.0f, 5.0f};
  const ShapedRun shaped = ofd::shape_run(ligature, fonts);
  const ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->glyphs.size() == std::size_t{1});
  CHECK_EQ(segment->glyphs[0], mapped.segments.front().glyphs[0]);
  REQUIRE(segment->advances_dip.size() == std::size_t{1});
  CHECK_EQ(segment->advances_dip[0], 15.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_draws_one_character_as_its_two_glyphs) {
  // 11.4.4: one character, two glyphs. The first carries the character's advance and the second
  // none, so the pair occupies one character's width and the next character follows it.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  D2dFontLibrary fonts;
  REQUIRE(fonts.register_embedded_font(font, "Mark Sans", 0) != nullptr);

  GlyphRunItem probe = letter_run("Mark Sans");
  probe.embedded_font = 0;
  probe.utf8 = "A";
  const ShapedRun mapped = ofd::shape_run(probe, fonts);
  REQUIRE(!mapped.segments.empty());
  REQUIRE(!mapped.segments.front().glyphs.empty());
  const std::uint16_t glyph = mapped.segments.front().glyphs.front();

  GlyphRunItem composed = probe;
  composed.glyph_ids = {glyph, glyph};
  composed.glyph_at = {0, 0};
  composed.advances_dip = {12.0f};
  const ShapedRun shaped = ofd::shape_run(composed, fonts);
  const ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->glyphs.size() == std::size_t{2});
  REQUIRE(segment->advances_dip.size() == std::size_t{2});
  CHECK_EQ(segment->advances_dip[0], 12.0f);
  CHECK_EQ(segment->advances_dip[1], 0.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_slants_a_family_that_has_no_italic_face) {
  // `Italic` (表 45) asks for a slanted face. A family that only ships the upright one -- an
  // embedded subset, here -- gets DirectWrite's simulated oblique, so the run is still slanted and
  // the page reads the way the document asked; GDI+ synthesises the same slant of its own.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  D2dFontLibrary fonts;
  REQUIRE(fonts.register_embedded_font(font, "Upright Only", 0) != nullptr);

  const Typeface* const upright = fonts.match(request_of("Upright Only", false));
  REQUIRE(upright != nullptr);
  CHECK_EQ(font_face_of(*upright)->GetSimulations(), DWRITE_FONT_SIMULATIONS_NONE);

  const Typeface* const slanted = fonts.match(request_of("Upright Only", true));
  REQUIRE(slanted != nullptr);
  CHECK((font_face_of(*slanted)->GetSimulations() & DWRITE_FONT_SIMULATIONS_OBLIQUE) != 0);

  // The same answer for the file's position: the shaper asks embedded() with the run's style, so an
  // exact-file run is slanted too rather than drawing the subset's upright face.
  const Typeface* const exact_slanted = fonts.embedded(0, request_of("Upright Only", true));
  REQUIRE(exact_slanted != nullptr);
  CHECK((font_face_of(*exact_slanted)->GetSimulations() & DWRITE_FONT_SIMULATIONS_OBLIQUE) != 0);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_picks_the_face_a_weight_asks_for) {
  // 表 45's `Weight` runs 100..900, and 300 is not 400: the family's own Light face is what a
  // document that asked for one has to get, not the regular face rounded to.
  D2dFontLibrary fonts;
  const Typeface* const regular = fonts.match(request_of("Segoe UI"));
  if (regular == nullptr) {
    SKIP("Segoe UI is not installed");
  }
  CHECK_EQ(regular->family(), std::string("Segoe UI"));

  const Typeface* const light = fonts.match(request_of("Segoe UI", false, 300));
  REQUIRE(light != nullptr);
  Microsoft::WRL::ComPtr<IDWriteFontFace3> light_face;
  REQUIRE(SUCCEEDED(font_face_of(*light)->QueryInterface(IID_PPV_ARGS(light_face.GetAddressOf()))));
  CHECK_EQ(static_cast<int>(light_face->GetWeight()), 300);

  const Typeface* const black = fonts.match(request_of("Segoe UI", false, 900));
  REQUIRE(black != nullptr);
  Microsoft::WRL::ComPtr<IDWriteFontFace3> black_face;
  REQUIRE(SUCCEEDED(font_face_of(*black)->QueryInterface(IID_PPV_ARGS(black_face.GetAddressOf()))));
  CHECK_EQ(static_cast<int>(black_face->GetWeight()), 900);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_answers_a_request_with_one_face) {
  // The face is kept per request, not per IDWriteFontFace: the chain asks CreateFontFace on every
  // lookup, and nothing promises that an equal question gets the same COM object back, so two
  // identical requests would otherwise be handed two wrappers over one face and the old ones would
  // never be pruned. Two identical requests are one answer; a different weight is a different one.
  D2dFontLibrary fonts;
  const Typeface* const regular = fonts.match(request_of("Arial"));
  if (regular == nullptr) {
    SKIP("Arial is not installed");
  }
  CHECK(fonts.match(request_of("Arial")) == regular);
  const Typeface* const bold = fonts.match(request_of("Arial", false, 700));
  REQUIRE(bold != nullptr);
  CHECK(bold != regular);

  // The same for the fallback chain, asked about one code point twice: U+4E2D, which no Latin face
  // has, so the system's chain answers it.
  const Typeface* const fallback = fonts.fallback_for(0x4E2D, request_of("Segoe UI"));
  if (fallback == nullptr) {
    SKIP("no installed font covers U+4E2D");
  }
  CHECK(fonts.fallback_for(0x4E2D, request_of("Segoe UI")) == fallback);
}

TEST_REQUIRES_BACKEND(Direct2D, a_rebound_embedded_position_answers_the_new_file) {
  // A display-list position stands for the file a page offered there, not for a file for the
  // library's whole life: page 1 may bind one file at position 0 and page 2 another at the same
  // position, where only page 2's file holds page 2's glyphs.
  D2dFontLibrary fonts;
  const Typeface* const first =
      fonts.register_embedded_font(ofd::test::make_minimal_ttf_without_cmap(), "Rebound Sans", 0);
  REQUIRE(first != nullptr);
  // The family is the file's own, not the document's name for it.
  CHECK_EQ(first->family(), std::string("Test Sans"));

  const Typeface* const second =
      fonts.register_embedded_font(ofd::test::make_minimal_ttf_without_name(), "Rebound Sans", 0);
  REQUIRE(second != nullptr);
  CHECK(second != first);
  // The second file carries no `name`, so the name the document registered it under is the family
  // it reports; either way it is not the first file's face.
  CHECK_EQ(second->family(), std::string("Rebound Sans"));
  CHECK(embedded_at(fonts, 0) == second);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_distinguishes_same_size_embedded_fonts) {
  const auto nameless = ofd::test::make_minimal_ttf_without_name();
  const auto first_file = ofd::render::font_with_family_name(nameless, "Alpha Sans");
  const auto second_file = ofd::render::font_with_family_name(nameless, "Bravo Sans");
  REQUIRE(!first_file.empty());
  REQUIRE(first_file.size() == second_file.size());
  REQUIRE(first_file != second_file);
  D2dFontLibrary fonts;
  const auto* first = fonts.register_embedded_font(first_file, "Subset", 0);
  REQUIRE(first != nullptr);
  const auto* second = fonts.register_embedded_font(second_file, "Subset", 1);
  REQUIRE(second != nullptr);
  CHECK(first != second);
  CHECK_EQ(first->family(), std::string("Alpha Sans"));
  CHECK_EQ(second->family(), std::string("Bravo Sans"));
}

TEST_REQUIRES_BACKEND(Direct2D, a_same_named_file_registered_later_takes_over) {
  // The system's answer for a family is not the answer for good: a document may embed a file under
  // that same name, and from then on match() has to answer with the file.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"times.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\times.ttf is not installed");
  }
  D2dFontLibrary fonts;
  const Typeface* const installed = fonts.match(request_of("Arial"));
  if (installed == nullptr) {
    SKIP("Arial is not installed");
  }
  const Typeface* const elsewhere = fonts.match(request_of("Segoe UI"));
  if (elsewhere == nullptr) {
    SKIP("Segoe UI is not installed");
  }

  REQUIRE(fonts.register_embedded_font(font, "Arial", 0) != nullptr);
  const Typeface* const embedded = fonts.match(request_of("Arial"));
  REQUIRE(embedded != nullptr);
  CHECK(embedded != installed);
  // The answer is the file's face, which reports the family the file carries rather than the name
  // the document registered it under.
  CHECK_EQ(embedded->family(), std::string("Times New Roman"));
  CHECK(fonts.match(request_of("Arial")) == embedded);
  // Replacing that one answer leaves another family's cached answer where it was.
  CHECK(fonts.match(request_of("Segoe UI")) == elsewhere);
}

TEST_REQUIRES_BACKEND(Direct2D, a_face_does_not_outlive_the_registration_it_came_from) {
  // A cache keyed on the IDWriteFontFace would be a cache of DirectWrite's own per-query objects:
  // the same request would grow a wrapper apiece. The request is the identity, two requests that
  // differ in weight are two faces, and a wrapper retired by reset() is not assumed to come back.
  D2dFontLibrary fonts;
  const Typeface* const regular = fonts.match(request_of("Arial"));
  if (regular == nullptr) {
    SKIP("Arial is not installed");
  }
  CHECK(fonts.match(request_of("Arial")) == regular);

  const Typeface* const bold = fonts.match(request_of("Arial", false, 700));
  REQUIRE(bold != nullptr);
  CHECK(bold != regular);
  // Answering the bold request did not disturb the regular one's answer.
  CHECK(fonts.match(request_of("Arial")) == regular);

  // Reset retires the embedded file and the wrapper over it. Re-registering the same bytes is a
  // new answer, and this asks only that it is a live one -- not that it is the pointer before.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  D2dFontLibrary embedded;
  const Typeface* const before = embedded.register_embedded_font(font, "Reset Sans", 0);
  REQUIRE(before != nullptr);
  embedded.reset();
  const Typeface* const after = embedded.register_embedded_font(font, "Reset Sans", 0);
  REQUIRE(after != nullptr);
  CHECK_EQ(after->family(), std::string("Segoe UI"));
  CHECK(after->has_glyph('A'));
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_reset_answers_nothing_stale) {
  // A new document gets a new registration set: the retired file is neither at its position nor
  // reachable by the name it was registered under, and registering again works.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  D2dFontLibrary fonts;
  const Typeface* const before = fonts.register_embedded_font(font, "Reset Only Family", 0);
  REQUIRE(before != nullptr);
  CHECK(embedded_at(fonts, 0) == before);

  fonts.reset();
  CHECK(embedded_at(fonts, 0) == nullptr);
  CHECK(fonts.match(request_of("Reset Only Family")) == nullptr);

  const Typeface* const after = fonts.register_embedded_font(font, "Reset Only Family", 0);
  REQUIRE(after != nullptr);
  CHECK_EQ(after->family(), std::string("Segoe UI"));
  CHECK(embedded_at(fonts, 0) == after);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_stands_in_a_face_of_the_shape_a_font_declares) {
  // 表 44 gives a font resource `Serif` and `FixedWidth` "用于匹配替代字型": a family that is not
  // installed is stood in for by a face of the same shape, so a fixed-width amount column keeps
  // lining up and a serifed title keeps its serifs.
  D2dFontLibrary fonts;
  FontRequest fixed_width = request_of("NoSuchFontXYZ");
  fixed_width.fixed_width = true;
  const Typeface* const fixed = fonts.match(fixed_width);
  REQUIRE(fixed != nullptr);
  CHECK(fixed->family() == "Consolas" || fixed->family() == "Courier New" ||
        fixed->family() == "Lucida Console");

  FontRequest serifed = request_of("NoSuchFontXYZ");
  serifed.serif = true;
  const Typeface* const serif = fonts.match(serifed);
  REQUIRE(serif != nullptr);
  CHECK(serif->family() == "Times New Roman" || serif->family() == "Georgia" ||
        serif->family() == "Cambria");

  // A resource that declares neither is not stood in for at all: the library never guesses, and the
  // name nothing answers goes back to the caller, whose chain -- the shaper's -- ends at its own
  // last resort.
  CHECK(fonts.match(request_of("NoSuchFontXYZ")) == nullptr);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_win7_preserves_the_exact_embedded_subset) {
  const ofd::test::BaseDirectWrite base_only;
  D2dFontLibrary fonts;
  const auto installed = ofd::test::read_installed_font(L"segoeui.ttf");
  REQUIRE(!installed.empty());  // In-box on Windows 7 and later.
  REQUIRE(fonts.register_embedded_font(installed, "Document Sans", 0) != nullptr);
  const auto* named = fonts.match(request_of("Document Sans"));
  REQUIRE(named != nullptr);
  CHECK(draws_something(*named));

  const auto subset = ofd::test::make_minimal_ttf_without_name();
  REQUIRE(fonts.register_embedded_font(subset, "Document Sans", 1) != nullptr);
  GlyphRunItem run = letter_run("Document Sans");
  run.embedded_font = 1;
  run.glyph_ids = {0};
  const auto shaped = ofd::shape_run(run, fonts);
  REQUIRE(shaped.segments.size() == 1u);
  const auto* subset_face = shaped.segments.front().face;
  REQUIRE(subset_face != nullptr);
  CHECK(font_face_of(*subset_face) != font_face_of(*embedded_at(fonts, 0)));
  REQUIRE(shaped.segments.front().glyphs.size() == 1u);
  CHECK_EQ(shaped.segments.front().glyphs.front(), 0);
  CHECK_EQ(shaped.degraded, 0);
  fonts.reset();
  CHECK(embedded_at(fonts, 1) == nullptr);
  REQUIRE(fonts.register_embedded_font(installed, "Document Sans", 1) != nullptr);
  CHECK(draws_something(*embedded_at(fonts, 1)));
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_win7_fallback_provides_a_covered_face) {
  const ofd::test::BaseDirectWrite base_only;
  D2dFontLibrary fonts;
  const auto request = request_of("Arial");
  constexpr std::uint32_t kCodepoint = 0x4E2D;  // 中, absent from Arial.
  const auto* arial = fonts.match(request);
  REQUIRE(arial != nullptr);
  REQUIRE(!arial->has_glyph(kCodepoint));
  const auto* cjk = fonts.match(request_of("SimSun"));
  if (cjk == nullptr || !cjk->has_glyph(kCodepoint)) {
    SKIP("SimSun is not installed; this case needs an installed CJK font");
  }
  const auto fallback = fonts.fallback_with_scale(kCodepoint, request);
  REQUIRE(fallback.face != nullptr);
  CHECK(fallback.face->has_glyph(kCodepoint));
  CHECK(fallback.em_scale > 0.0f);
  GlyphRunItem run = letter_run("Arial");
  run.utf8 = "\xE4\xB8\xAD";
  run.advances_dip = {31.0f};
  run.advances_are_absolute = true;
  const auto shaped = ofd::shape_run(run, fonts);
  REQUIRE(shaped.segments.size() == 1u);
  REQUIRE(shaped.segments.front().glyphs.size() == 1u);
  CHECK(shaped.segments.front().glyphs.front() != 0);
  CHECK_EQ(shaped.advance_total, 31.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_loads_embedded_ttf_from_memory) {
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }

  D2dFontLibrary fonts;
  const Typeface* const face = fonts.register_embedded_font(font, "Embedded Sans", 0);
  REQUIRE(face != nullptr);
  // The file the display list lists at this position is this face, and offering it again -- as a
  // page does on every frame -- finds the face the library already holds rather than parsing it
  // twice.
  CHECK(embedded_at(fonts, 0) == face);
  CHECK(fonts.register_embedded_font(font, "Embedded Sans", 0) == face);

  // The name reported is the one the font itself carries, which is what the collection -- not the
  // document's request -- knows it by.
  CHECK(!face->family().empty());
  CHECK(family_installed(fonts, face->family()));
  CHECK(draws_something(*face));
  // A complete font that maps characters is the one a run typed by character is drawn with, too.
  const Typeface* const by_name = fonts.match(request_of("Embedded Sans"));
  REQUIRE(by_name != nullptr);
  CHECK_EQ(by_name->family(), face->family());
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_answers_a_system_family) {
  D2dFontLibrary fonts;
  const Typeface* const face = fonts.match(request_of("Segoe UI"));
  if (face == nullptr) {
    SKIP("Segoe UI is not installed, so the system chain answered instead");
  }
  // An installed family is exactly what the document asked for: the face reports the same name, and
  // it can be drawn with.
  CHECK_EQ(face->family(), std::string("Segoe UI"));
  CHECK(family_installed(fonts, face->family()));
  CHECK(draws_something(*face));
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_never_guesses_a_family_it_does_not_have) {
  D2dFontLibrary fonts;

  // A family no document can be asking for: the library answers nothing rather than naming the
  // system chain's own choice, which is the shaper's last resort and not the library's.
  CHECK(fonts.match(request_of("NoSuchFontXYZ")) == nullptr);
  // Asked for again in a different spelling and a different slant, the answer is the same nothing.
  CHECK(fonts.match(request_of("nosuchfontxyz", true)) == nullptr);

  // The run written in it still paints: the shaper ends its chain at a face it knows can draw, and
  // counts the substitution as a degradation of the document.
  GlyphRunItem run = letter_run("NoSuchFontXYZ");
  const ShapedRun shaped = ofd::shape_run(run, fonts);
  REQUIRE(!shaped.segments.empty());
  REQUIRE(shaped.segments.front().face != nullptr);
  CHECK(shaped.degraded > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_embedded_without_cmap_answers_only_glyphs) {
  D2dFontLibrary fonts;
  // The file loads -- DirectWrite only refuses a font whose tables are malformed -- and it is
  // registered at the position the document offers it at, because a run that names its glyph
  // indices can still draw with it.
  const Typeface* const subset =
      fonts.register_embedded_font(ofd::test::make_minimal_ttf_without_cmap(), "Broken Sans", 0);
  REQUIRE(subset != nullptr);
  CHECK(embedded_at(fonts, 0) == subset);
  // Without a character map every character maps to .notdef, so a by-name lookup must never answer
  // with it: every character of a run that has to map characters would come out as a box.
  CHECK(fonts.match(request_of("Broken Sans")) == nullptr);

  GlyphRunItem run = letter_run("Broken Sans");
  run.embedded_font = 0;
  const ShapedRun shaped = ofd::shape_run(run, fonts);
  REQUIRE(!shaped.segments.empty());
  // The system face answers with the glyph 'A' really has, which is the difference between the run
  // and a box, and the file the document named that could not draw it is counted.
  CHECK(!shaped.segments.front().glyphs.empty());
  CHECK(shaped.segments.front().glyphs.front() != 0);
  CHECK(shaped.degraded > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_draws_a_nameless_subset_by_glyph_index) {
  // The hardest case a protected document hands over: a subset stripped of its `cmap` and of its
  // `name`, so no character map can map it and no family lookup can find it. Only the glyph indices
  // the document wrote are left, and they address the file itself -- which is why the file's own
  // face has to answer them, not a system family that was never named.
  D2dFontLibrary fonts;
  const Typeface* const face = fonts.register_embedded_font(
      ofd::test::make_minimal_ttf_without_name(), "Broken Sans", 0);
  REQUIRE(face != nullptr);
  CHECK_EQ(face->family(), std::string("Broken Sans"));
  CHECK(embedded_at(fonts, 0) == face);

  GlyphRunItem run = letter_run("Broken Sans");
  run.embedded_font = 0;
  run.glyph_ids = {0};
  run.advances_dip = {24.0f};
  run.advances_are_absolute = true;
  const ShapedRun shaped = ofd::shape_run(run, fonts);
  REQUIRE(!shaped.segments.empty());
  // The stretch is the document's own file, and the glyph is the index it wrote.
  CHECK(shaped.segments.front().face == face);
  REQUIRE(shaped.segments.front().glyphs.size() == std::size_t{1});
  CHECK_EQ(static_cast<int>(shaped.segments.front().glyphs.front()), 0);
  // Drawing as the document wrote it degrades nothing.
  CHECK_EQ(shaped.degraded, 0);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_remembers_a_font_it_refused) {
  D2dFontLibrary fonts;
  std::vector<std::byte> broken;
  for (const char c : std::string("this is not a font at all")) {
    broken.push_back(static_cast<std::byte>(c));
  }

  // A page offers its fonts again on every draw. A file that cannot be used must answer nothing
  // both times -- never throw, and never be handed out as a face -- and must not stop the files
  // after it from loading.
  CHECK(fonts.register_embedded_font(broken, "Broken Sans", 0) == nullptr);
  CHECK(fonts.register_embedded_font(broken, "Broken Sans", 1) == nullptr);
  CHECK(embedded_at(fonts, 0) == nullptr);
  CHECK(embedded_at(fonts, 1) == nullptr);

  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  CHECK(fonts.register_embedded_font(font, "Sound Sans", 2) != nullptr);
  CHECK(embedded_at(fonts, 2) != nullptr);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_missing_glyphs_use_the_fallback_chain) {
  // A font that loads but cannot draw the run's characters -- the usual state of an embedded
  // subset -- has to be rescued per run, not just per family.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }

  D2dFontLibrary fonts;
  REQUIRE(fonts.register_embedded_font(font, "Embedded Sans", 0) != nullptr);

  // U+4E2D, which Segoe UI has no glyph for. Whatever the machine installs for it, the run must
  // still map to glyphs, with a face that really has the character, and be counted as degraded.
  GlyphRunItem run = letter_run("Embedded Sans");
  run.embedded_font = 0;
  run.utf8 = "\xE4\xB8\xAD";
  const ShapedRun shaped = ofd::shape_run(run, fonts);

  CHECK(shaped.degraded > 0);
  const ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  CHECK(!segment->glyphs.empty());
  REQUIRE(segment->face != nullptr);
  CHECK(segment->face->has_glyph(0x4E2D));
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_splits_a_run_the_requested_face_cannot_draw) {
  // "A" is in every Latin face and U+4E2D is in none of them. Shaping the whole run with one face
  // leaves that character as .notdef -- a box on the page -- which is what a document whose
  // embedded subset lost its cmap produces, and what the invoice-free scan of intro-数科 found on
  // page 5. The run comes back in stretches instead, each mapped by a face that has its characters,
  // and the stretches add up to the run.
  D2dFontLibrary fonts;
  GlyphRunItem run = letter_run("Arial");
  run.size_dip = 24.0f;
  run.utf8 = "A\xE4\xB8\xAD";
  const ShapedRun shaped = ofd::shape_run(run, fonts);
  REQUIRE(!shaped.segments.empty());

  std::size_t glyphs = 0;
  float total = 0.0f;
  for (const ShapedSegment& segment : shaped.segments) {
    REQUIRE(segment.face != nullptr);
    REQUIRE(!segment.glyphs.empty());
    // The one thing no stretch may contain: the glyph a font draws for a character it lacks.
    for (const std::uint16_t index : segment.glyphs) {
      CHECK(index != 0);
    }
    glyphs += segment.glyphs.size();
    total += segment.advance_dip;
  }
  CHECK_EQ(glyphs, std::size_t{2});
  CHECK(shaped.advance_total > 0.0f);
  // Each stretch reports the advance it takes; the canvas draws the next one that far along.
  CHECK(std::abs(shaped.advance_total - total) < 1e-4f);
}

// The library holds a DirectWrite factory and nothing else: no render target, no device. That is
// what lets a document's fonts outlive a window surface that had to be rebuilt.
TEST(d2d_fonts_needs_no_graphics_device) {
  ofd::render::D2dFontLibrary fonts;
  CHECK(fonts.match(request_of("Segoe UI")) != nullptr);
}

TEST(font_style_stand_in_reads_the_style_a_name_declares) {
  CHECK_EQ(ofd::render::style_stand_in("\xE6\x96\xB9\xE6\xAD\xA3\xE5\xB0\x8F\xE6\xA0\x87\xE5\xAE\x8B"
                                       "\xE4\xBD\x93"),
           std::string("SimSun"));  // 方正小标宋体
  CHECK_EQ(ofd::render::style_stand_in("\xE9\xBB\x91\xE4\xBD\x93"),
           std::string("Microsoft YaHei"));  // 黑体
  CHECK_EQ(ofd::render::style_stand_in("\xE6\xA5\xB7\xE4\xBD\x93"),
           std::string("KaiTi"));  // 楷体
  CHECK_EQ(ofd::render::style_stand_in("\xE4\xBB\xBF\xE5\xAE\x8B"), std::string("FangSong"));  // 仿宋
  CHECK_EQ(ofd::render::style_stand_in("Arial"), std::string());
  CHECK_EQ(ofd::render::style_stand_in(""), std::string());
}

TEST(style_candidates_names_the_family_then_the_stand_in_then_the_shape) {
  using ofd::render::style_candidates;
  CHECK(style_candidates("", false, false).empty());

  const std::vector<std::string> song =
      style_candidates("\xE5\xAE\x8B\xE4\xBD\x93", false, false);  // 宋体
  REQUIRE(song.size() == 2);
  CHECK_EQ(song[0], std::string("\xE5\xAE\x8B\xE4\xBD\x93"));
  CHECK_EQ(song[1], std::string("SimSun"));

  // Fixed width wins over serif.
  const std::vector<std::string> fixed = style_candidates("Arial", true, true);
  REQUIRE(fixed.size() == 4);
  CHECK_EQ(fixed[0], std::string("Arial"));
  CHECK_EQ(fixed[1], std::string("Consolas"));
  CHECK_EQ(fixed[2], std::string("Courier New"));
  CHECK_EQ(fixed[3], std::string("Lucida Console"));

  // A substitute that names the family itself is not repeated.
  CHECK(style_candidates("Consolas", true, false) ==
        (std::vector<std::string>{"Consolas", "Courier New", "Lucida Console"}));
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_prefers_the_style_a_missing_name_declares) {
  // "方正小标宋体" is not installed on a stock Windows; the run has to come out in a Song face
  // rather than whichever sans the system chain happens to open with.
  D2dFontLibrary fonts;
  if (fonts.match(request_of("SimSun")) == nullptr) {
    SKIP("SimSun is not installed");
  }
  const Typeface* const face =
      fonts.match(request_of("\xE6\x96\xB9\xE6\xAD\xA3\xE5\xB0\x8F\xE6\xA0\x87\xE5\xAE\x8B\xE4\xBD\x93"));
  REQUIRE(face != nullptr);
  CHECK_EQ(face->family(), std::string("SimSun"));
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_missing_font_file_keeps_going) {
  D2dFontLibrary fonts;

  // The package named a font but shipped nothing, and what it shipped is not a font at all. Neither
  // is allowed to throw: an embedded font that cannot be read is a degraded page, not a failed one.
  CHECK(fonts.register_embedded_font({}, "Absent Sans", 0) == nullptr);
  CHECK(fonts.register_embedded_font(ofd::test::as_bytes("this is not a font"), "Garbage Sans", 1) == nullptr);
  // Neither name resolves, and neither is remembered as a face.
  CHECK(fonts.match(request_of("Absent Sans")) == nullptr);
  CHECK(fonts.match(request_of("Garbage Sans")) == nullptr);
  CHECK(embedded_at(fonts, 0) == nullptr);
  CHECK(embedded_at(fonts, 1) == nullptr);

  // The library still answers for a family this machine has: one bad file costs that file and no
  // more.
  CHECK(fonts.match(request_of("Segoe UI")) != nullptr);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_offsets_y_move_glyphs) {
  // The item's per-character downward offsets survive shaping as what the document wrote: a glyph
  // moved 10 DIP down carries +10, and the placement -- not the face -- is what turns that into a
  // move down the page.
  D2dFontLibrary fonts;
  GlyphRunItem run;
  run.font_family = "Segoe UI";
  run.size_dip = 20.0f;
  run.utf8 = "ABC";
  run.offsets_y_dip = {0.0f, 10.0f, 25.0f};

  const ShapedRun shaped = ofd::shape_run(run, fonts);
  const ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->face != nullptr);
  REQUIRE(segment->offsets_y_dip.size() == segment->glyphs.size());
  REQUIRE(segment->glyphs.size() == std::size_t{3});
  CHECK_EQ(segment->offsets_y_dip[0], 0.0f);
  CHECK_EQ(segment->offsets_y_dip[1], 10.0f);
  CHECK_EQ(segment->offsets_y_dip[2], 25.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_offsets_y_place_named_glyphs) {
  // `DeltaY` and `CGTransform` together: a run drawn by glyph index has to put its glyphs on their
  // rows exactly as one the character map placed does.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  D2dFontLibrary fonts;
  REQUIRE(fonts.register_embedded_font(font, "Row Sans", 0) != nullptr);

  GlyphRunItem probe = letter_run("Row Sans");
  probe.embedded_font = 0;
  probe.utf8 = "ABC";
  const ShapedRun mapped = ofd::shape_run(probe, fonts);
  REQUIRE(!mapped.segments.empty());
  REQUIRE(mapped.segments.front().glyphs.size() == std::size_t{3});

  GlyphRunItem named = probe;
  named.glyph_ids = mapped.segments.front().glyphs;
  named.offsets_y_dip = {0.0f, 10.0f, 25.0f};
  const ShapedRun shaped = ofd::shape_run(named, fonts);
  const ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->offsets_y_dip.size() == std::size_t{3});
  CHECK_EQ(segment->offsets_y_dip[0], 0.0f);
  CHECK_EQ(segment->offsets_y_dip[1], 10.0f);
  CHECK_EQ(segment->offsets_y_dip[2], 25.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_keeps_a_negative_advance) {
  // OFD clears a password row with a negative advance, so a zero advance may mean "ask the
  // font" but a negative one is a real movement back to the left margin.
  D2dFontLibrary fonts;
  GlyphRunItem run;
  run.font_family = "Segoe UI";
  run.size_dip = 20.0f;
  run.utf8 = "ABCD";
  run.advances_dip = {10.0f, 10.0f, -15.0f, 10.0f};

  const ShapedRun shaped = ofd::shape_run(run, fonts);
  const ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->face != nullptr);
  REQUIRE(segment->advances_dip.size() == std::size_t{4});
  CHECK_EQ(segment->advances_dip[0], 10.0f);
  CHECK_EQ(segment->advances_dip[1], 10.0f);
  CHECK_EQ(segment->advances_dip[2], -15.0f);
  CHECK_EQ(segment->advances_dip[3], 10.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_keeps_a_written_zero_advance) {
  // 表 46's DeltaX is the offset the document wrote, so a 0 is a position: the glyph stays where
  // the one before it was drawn. Only an entry that is not a number at all -- the marker the
  // layout layer writes when the document ran out of entries -- asks the face how wide the glyph
  // is.
  D2dFontLibrary fonts;
  GlyphRunItem run;
  run.font_family = "Segoe UI";
  run.size_dip = 20.0f;
  run.utf8 = "ABCD";
  run.advances_dip = {0.0f, 12.0f, 0.0f, 12.0f};

  const ShapedRun shaped = ofd::shape_run(run, fonts);
  const ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->advances_dip.size() == std::size_t{4});
  CHECK_EQ(segment->advances_dip[0], 0.0f);
  CHECK_EQ(segment->advances_dip[1], 12.0f);
  CHECK_EQ(segment->advances_dip[2], 0.0f);
  CHECK_EQ(segment->advances_dip[3], 12.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_drops_an_advance_that_is_not_a_number) {
  // `DeltaX` is a number or it is nothing at all. A written advance that is not a number says
  // nothing about where the next glyph starts, so the glyph it belongs to is dropped and the rest
  // of the run keeps its place -- the shaper's rule, which the face's own advances are asked for
  // only when the document wrote no list at all (ofd/text_shape.cpp, and that file's own case).
  D2dFontLibrary fonts;
  GlyphRunItem written;
  written.font_family = "Segoe UI";
  written.size_dip = 20.0f;
  written.utf8 = "ABCD";
  written.advances_dip = {std::numeric_limits<float>::quiet_NaN(), 12.0f,
                          std::numeric_limits<float>::quiet_NaN(), 12.0f};

  const ShapedRun shaped = ofd::shape_run(written, fonts);
  const ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->glyphs.size() == std::size_t{2});
  REQUIRE(segment->advances_dip.size() == std::size_t{2});
  CHECK_EQ(segment->advances_dip[0], 12.0f);
  CHECK_EQ(segment->advances_dip[1], 12.0f);
  CHECK(shaped.degraded > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_uses_the_file_a_run_names_not_its_twin) {
  // A document may ship several subsets of one face -- this deck has three files called
  // "HelveticaNeue", each holding a different slice of the alphabet. A run names one file by its
  // display-list index, and that file's glyphs are the only ones that are right for it: borrowing
  // a same-named sibling draws blanks where the sibling has no outline.
  const std::vector<std::byte> complete = ofd::test::read_installed_font(L"segoeui.ttf");
  if (complete.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  D2dFontLibrary fonts;
  // Index 0 is a subset that lost its `cmap`: it holds glyphs but cannot map a character, so it is
  // registered by position and answerable by nothing else.
  const Typeface* const first =
      fonts.register_embedded_font(ofd::test::make_minimal_ttf_without_cmap(), "Twin Sans", 0);
  REQUIRE(first != nullptr);
  const Typeface* const second = fonts.register_embedded_font(complete, "Twin Sans", 1);
  REQUIRE(second != nullptr);

  // Index 0 is the subset with no character map: it cannot map the run's characters, so the run
  // written with it goes to the system chain instead of being drawn with index 1's file, which
  // merely shares its name.
  GlyphRunItem refused = letter_run("Twin Sans");
  refused.embedded_font = 0;
  const ShapedRun degraded = ofd::shape_run(refused, fonts);
  REQUIRE(!degraded.segments.empty());
  CHECK(degraded.segments.front().face != second);

  // Index 1 is the complete file, and it answers for a run that names it.
  GlyphRunItem exact = letter_run("Twin Sans");
  exact.embedded_font = 1;
  const ShapedRun shaped = ofd::shape_run(exact, fonts);
  REQUIRE(!shaped.segments.empty());
  CHECK(shaped.segments.front().face == second);
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_draws_the_glyphs_a_run_names) {
  // A document that hands the glyphs over (`CGTransform`) must be drawn with exactly those glyphs:
  // they are the layouter's own choice and the only thing a subset without a `cmap` can draw.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    SKIP("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
  }
  D2dFontLibrary fonts;
  REQUIRE(fonts.register_embedded_font(font, "Index Sans", 0) != nullptr);

  // What the face answers for the same text by character, so the indices below are real ones and
  // the advances they bring can be compared.
  GlyphRunItem probe = letter_run("Index Sans");
  probe.embedded_font = 0;
  probe.utf8 = "ABC";
  const ShapedRun mapped = ofd::shape_run(probe, fonts);
  REQUIRE(!mapped.segments.empty());
  REQUIRE(mapped.segments.front().glyphs.size() == std::size_t{3});
  const std::vector<std::uint16_t> indices = mapped.segments.front().glyphs;

  // The same indices, with the advances the document wrote: both are handed through untouched.
  GlyphRunItem named = probe;
  named.glyph_ids = indices;
  named.advances_dip = {10.0f, 20.0f, 30.0f};
  named.advances_are_absolute = true;
  const ShapedRun shaped = ofd::shape_run(named, fonts);
  REQUIRE(shaped.segments.size() == std::size_t{1});
  CHECK(shaped.segments.front().glyphs == indices);
  REQUIRE(shaped.segments.front().advances_dip.size() == std::size_t{3});
  CHECK_EQ(shaped.segments.front().advances_dip[0], 10.0f);
  CHECK_EQ(shaped.segments.front().advances_dip[1], 20.0f);
  CHECK_EQ(shaped.segments.front().advances_dip[2], 30.0f);

  // No written advance asks the face how wide the glyph is, exactly as the character path does.
  GlyphRunItem measured = probe;
  measured.glyph_ids = indices;
  measured.advances_dip.clear();
  const ShapedRun by_metrics = ofd::shape_run(measured, fonts);
  REQUIRE(by_metrics.segments.size() == std::size_t{1});
  REQUIRE(by_metrics.segments.front().advances_dip.size() == std::size_t{3});
  for (std::size_t index = 0; index < 3; ++index) {
    CHECK_EQ(by_metrics.segments.front().advances_dip[index],
             mapped.segments.front().advances_dip[index]);
  }
}

TEST_REQUIRES_BACKEND(Direct2D, d2d_fonts_measures_a_face_for_the_canvas) {
  // What a canvas asks a face before it draws a glyph: how tall the em is, where the baseline sits
  // inside it, how far the pen moves, and the outline the glyph's own origin starts at. The em is
  // the size the caller asked for, so no caller ever converts design units.
  D2dFontLibrary fonts;
  const Typeface* const face = fonts.match(request_of("Segoe UI"));
  if (face == nullptr) {
    SKIP("Segoe UI is not installed");
  }
  const ofd::render::FontMetrics metrics = face->metrics(40.0f);
  CHECK_EQ(metrics.em, 40.0f);
  CHECK(metrics.ascent > 20.0f);
  CHECK(metrics.descent > 0.0f);

  const std::uint16_t glyph = face->glyph_id('H');
  REQUIRE(glyph != 0);
  CHECK(face->advance(40.0f, glyph) > 0.0f);
  // The same glyph at twice the em is twice as wide: the advance is scaled, not tabulated.
  const float wide = face->advance(80.0f, glyph);
  CHECK(std::abs(wide - 2.0f * face->advance(40.0f, glyph)) < 1e-3f);

  ofd::render::Path outline;
  face->glyph_outline(40.0f, glyph, outline);
  CHECK(!outline.empty());
  // The outline is in page DIP at the em asked for: the tallest point of a cap is inside the em
  // and above the baseline, and nothing in it is outside the em's own square.
  float top = 0.0f;
  float bottom = 0.0f;
  float left = 0.0f;
  for (const ofd::render::Path::Segment& segment : outline.segments()) {
    const int points = segment.kind == ofd::render::Path::Segment::Kind::CubicTo ? 3 : 1;
    for (int point = 0; point < points; ++point) {
      top = (std::min)(top, segment.x[point * 2 + 1]);
      bottom = (std::max)(bottom, segment.x[point * 2 + 1]);
      left = (std::min)(left, segment.x[point * 2]);
    }
  }
  CHECK(top < 0.0f);
  CHECK(top > -40.0f);
  CHECK(bottom >= 0.0f);
  CHECK(left > -1.0f);
}
