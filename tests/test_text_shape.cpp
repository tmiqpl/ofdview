// Tests for the shaper: which face draws which character of a run, and how far the pen goes after
// each glyph. The faces are hand-built, so every answer the shaper takes from one is a number a case
// can name -- a glyph id, an advance, whether a character can be drawn at all -- and the rules
// lifted out of the DirectWrite provider are pinned without a rasteriser.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "fake_device.hpp"
#include "ofd/display_list.hpp"
#include "ofd/text_shape.hpp"
#include "test_framework.hpp"

namespace {

using ofd::GlyphRunItem;
using ofd::ShapedRun;
using ofd::ShapedSegment;
using ofd::test::FakeTypeface;
using ofd::test::RecordingFontLibrary;

// The suite's own tolerance helper, as tests/test_gradient_raster.cpp has it.
bool near(float actual, float expected, float tolerance) {
  return std::fabs(static_cast<double>(actual) - static_cast<double>(expected)) <= tolerance;
}

// A run of `utf8` in `family` at one em of ten DIP, with everything else at its default: the numbers
// a case does not care about stay out of the way.
GlyphRunItem run_of(std::string family, std::string utf8) {
  GlyphRunItem run;
  run.font_family = std::move(family);
  run.utf8 = std::move(utf8);
  run.size_dip = 10.0f;
  return run;
}

// A font file's bytes: one non-zero byte is enough, because a library is only asked to recognise the
// name it was handed.
std::vector<std::byte> bytes_of() { return std::vector<std::byte>(1, std::byte{0}); }

}  // namespace

TEST(a_run_the_face_can_draw_becomes_one_segment) {
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f).map('b', 2, 0.5f).map('c', 3, 0.5f);
  RecordingFontLibrary fonts;
  fonts.installed.push_back(&latin);

  GlyphRunItem run = run_of("Latin", "abc");
  run.advances_dip = {4.0f, 5.0f, 6.0f};
  run.advances_are_absolute = true;

  const ShapedRun shaped = ofd::shape_run(run, fonts);
  REQUIRE(shaped.segments.size() == 1);
  const ShapedSegment& segment = shaped.segments.front();
  CHECK(segment.face == &latin);
  REQUIRE(segment.glyphs.size() == 3);
  CHECK_EQ(segment.glyphs[0], 1);
  CHECK_EQ(segment.glyphs[1], 2);
  CHECK_EQ(segment.glyphs[2], 3);
  REQUIRE(segment.advances_dip.size() == 3);
  CHECK(near(segment.advances_dip[0], 4.0f, 1e-6f));
  CHECK(near(segment.advances_dip[1], 5.0f, 1e-6f));
  CHECK(near(segment.advances_dip[2], 6.0f, 1e-6f));
  CHECK(near(segment.advance_dip, 15.0f, 1e-6f));
  CHECK(near(segment.em_dip, 10.0f, 1e-6f));
  CHECK(near(shaped.advance_total, 15.0f, 1e-6f));
  CHECK(near(shaped.em_dip, 10.0f, 1e-6f));
  CHECK_EQ(shaped.degraded, 0);

  // A run that carries no advances of its own is measured by the face it was given, and the face is
  // asked at the size the run draws at: half an em of ten DIP is five.
  GlyphRunItem measured_run = run_of("Latin", "abc");
  const ShapedRun measured = ofd::shape_run(measured_run, fonts);
  REQUIRE(measured.segments.size() == 1);
  REQUIRE(measured.segments.front().advances_dip.size() == 3);
  CHECK(near(measured.segments.front().advances_dip[0], 5.0f, 1e-6f));
  CHECK(near(measured.segments.front().advance_dip, 15.0f, 1e-6f));
}

TEST(a_character_the_face_cannot_draw_is_taken_from_the_fallback_chain) {
  // 'b' has no glyph in the named face; the fallback face has it. The run is one stretch per face
  // answering, and the second stretch starts where the first one's advance left the pen.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f);
  FakeTypeface wide("Wide");
  wide.map('b', 7, 0.25f);
  RecordingFontLibrary fonts;
  fonts.installed.push_back(&latin);
  fonts.fallbacks.push_back(&wide);

  GlyphRunItem run = run_of("Latin", "ab");
  run.advances_dip = {4.0f, 5.0f};
  run.advances_are_absolute = true;

  const ShapedRun shaped = ofd::shape_run(run, fonts);
  REQUIRE(shaped.segments.size() == 2);
  const ShapedSegment& first = shaped.segments[0];
  const ShapedSegment& second = shaped.segments[1];
  CHECK(first.face == &latin);
  REQUIRE(first.glyphs.size() == 1);
  CHECK_EQ(first.glyphs[0], 1);
  CHECK(near(first.advance_dip, 4.0f, 1e-6f));
  CHECK(second.face == &wide);
  REQUIRE(second.glyphs.size() == 1);
  CHECK_EQ(second.glyphs[0], 7);
  REQUIRE(second.advances_dip.size() == 1);
  CHECK(near(second.advances_dip[0], 5.0f, 1e-6f));
  CHECK(near(second.advance_dip, 5.0f, 1e-6f));
  // The pen crosses from the first stretch to the second at 4, so the run is as wide as the
  // document said and not a glyph wider.
  CHECK(near(first.advance_dip + second.advance_dip, shaped.advance_total, 1e-6f));
  CHECK(near(shaped.advance_total, 9.0f, 1e-6f));
  // A face that has to stand in is a degradation of the document, counted once for the stretch.
  CHECK(shaped.degraded >= 1);
}

TEST(fallback_scales_the_glyph_without_changing_a_written_advance) {
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f);
  FakeTypeface replacement("Replacement");
  replacement.map('b', 7, 0.5f);
  RecordingFontLibrary fonts;
  fonts.installed.push_back(&latin);
  fonts.fallbacks.push_back(&replacement);
  fonts.fallback_scale = 0.75f;
  auto run = run_of("Latin", "ab");
  run.advances_dip = {4.0f, 6.0f};
  const auto shaped = ofd::shape_run(run, fonts);
  REQUIRE(shaped.segments.size() == 2u);
  CHECK_EQ(shaped.segments[0].em_dip, 10.0f);
  CHECK_EQ(shaped.segments[1].em_dip, 7.5f);
  CHECK_EQ(shaped.segments[1].advance_dip, 6.0f);
  run.advances_dip.clear();
  const auto measured = ofd::shape_run(run, fonts);
  REQUIRE(measured.segments.size() == 2u);
  CHECK_EQ(measured.segments[1].advance_dip, 3.75f);
}

TEST(explicit_glyph_ids_address_the_named_file_and_are_not_remapped) {
  // The file's own glyph indices, with no character map on the face at all: what a subset that lost
  // its `cmap` ships. They come through unchanged, and the face is never asked to map a character.
  FakeTypeface subset("Subset");
  RecordingFontLibrary fonts;
  fonts.readable_files.push_back({std::string("Subset"), &subset});
  REQUIRE(fonts.register_embedded_font(bytes_of(), "Subset", 0) == &subset);

  GlyphRunItem run = run_of("Subset", "ab");
  run.embedded_font = 0;
  run.glyph_ids = {7, 8};
  run.glyph_at = {0, 1};
  run.advances_dip = {4.0f, 5.0f};
  run.advances_are_absolute = true;

  const ShapedRun shaped = ofd::shape_run(run, fonts);
  REQUIRE(shaped.segments.size() == 1);
  const ShapedSegment& segment = shaped.segments.front();
  CHECK(segment.face == &subset);
  REQUIRE(segment.glyphs.size() == 2);
  CHECK_EQ(segment.glyphs[0], 7);
  CHECK_EQ(segment.glyphs[1], 8);
  REQUIRE(segment.advances_dip.size() == 2);
  CHECK(near(segment.advances_dip[0], 4.0f, 1e-6f));
  CHECK(near(segment.advances_dip[1], 5.0f, 1e-6f));
  CHECK_EQ(subset.advance_queries, 0);
  CHECK_EQ(shaped.degraded, 0);
}

TEST(a_missing_embedded_file_falls_back_and_is_counted_degraded) {
  // The run names the position of a file this page never offered the library: the glyph indices
  // address no face at all, so the characters are mapped through the system face instead -- never
  // another file's glyphs -- and the degradation is counted.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f).map('b', 2, 0.5f);
  RecordingFontLibrary fonts;
  fonts.installed.push_back(&latin);

  GlyphRunItem run = run_of("Latin", "ab");
  run.embedded_font = 0;
  run.glyph_ids = {7, 8};
  run.glyph_at = {0, 1};
  run.advances_dip = {4.0f, 5.0f};
  run.advances_are_absolute = true;

  const ShapedRun shaped = ofd::shape_run(run, fonts);
  REQUIRE(shaped.segments.size() == 1);
  const ShapedSegment& segment = shaped.segments.front();
  CHECK(segment.face == &latin);
  REQUIRE(segment.glyphs.size() == 2);
  CHECK_EQ(segment.glyphs[0], 1);
  CHECK_EQ(segment.glyphs[1], 2);
  CHECK(shaped.degraded >= 1);
}

TEST(absolute_advances_are_never_measured) {
  // The document placed every character itself, so a zero is where the next one starts and not an
  // invitation to ask the face -- which is what a note run and a password row rely on.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f).map('b', 2, 0.5f);
  RecordingFontLibrary fonts;
  fonts.installed.push_back(&latin);

  GlyphRunItem run = run_of("Latin", "ab");
  run.advances_dip = {3.0f, 0.0f};
  run.advances_are_absolute = true;

  const ShapedRun shaped = ofd::shape_run(run, fonts);
  REQUIRE(shaped.segments.size() == 1);
  const ShapedSegment& segment = shaped.segments.front();
  REQUIRE(segment.advances_dip.size() == 2);
  CHECK(near(segment.advances_dip[0], 3.0f, 1e-6f));
  CHECK(near(segment.advances_dip[1], 0.0f, 1e-6f));
  CHECK(near(segment.advance_dip, 3.0f, 1e-6f));
  CHECK_EQ(latin.advance_queries, 0);
}

TEST(a_non_finite_advance_drops_the_glyph_and_keeps_the_run) {
  // A damaged number is not an advance, and it is not an absence either: the glyph it belongs to is
  // dropped so no rasteriser sees a NaN, the count says the document was degraded, and the rest of
  // the run is drawn where the advances that are left put it.
  FakeTypeface latin("Latin");
  latin.map('a', 1, 0.5f).map('b', 2, 0.5f).map('c', 3, 0.5f);
  RecordingFontLibrary fonts;
  fonts.installed.push_back(&latin);

  GlyphRunItem run = run_of("Latin", "abc");
  run.advances_dip = {1.0f, std::nanf(""), 1.0f};
  run.advances_are_absolute = true;

  const ShapedRun shaped = ofd::shape_run(run, fonts);
  REQUIRE(shaped.segments.size() == 1);
  const ShapedSegment& segment = shaped.segments.front();
  REQUIRE(segment.glyphs.size() == 2);
  CHECK_EQ(segment.glyphs[0], 1);
  CHECK_EQ(segment.glyphs[1], 3);
  REQUIRE(segment.advances_dip.size() == 2);
  for (const float advance : segment.advances_dip) {
    CHECK(std::isfinite(advance));
  }
  CHECK(near(segment.advance_dip, 2.0f, 1e-6f));
  CHECK(shaped.degraded >= 1);
}
