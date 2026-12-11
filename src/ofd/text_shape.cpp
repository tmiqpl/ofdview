#include "ofd/text_shape.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include "render/fonts.hpp"

namespace ofd {
namespace {

using render::FontLibrary;
using render::FontRequest;
using render::Typeface;

// The family the chain ends at when the system has neither the family the document named nor a
// face for a character of it: the one the DirectWrite provider ended its own chain with.
constexpr std::string_view kLastResortFamily = "Segoe UI";

bool same_family(std::string_view first, std::string_view second) noexcept {
  if (first.size() != second.size()) return false;
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
  for (std::size_t i = 0; i < first.size(); ++i) {
    if (lower(first[i]) != lower(second[i])) return false;
  }
  return true;
}

// The run's text as code points, one per character. The advances and the vertical offsets the
// document wrote are one per character and a face answers for a code point, so a character is a code
// point here; a byte sequence that is not UTF-8 becomes one replacement character, which keeps a
// damaged code's character count -- and therefore the length of every per-character list -- intact.
std::vector<std::uint32_t> decode_utf8(std::string_view utf8) {
  std::vector<std::uint32_t> characters;
  const auto* bytes = reinterpret_cast<const unsigned char*>(utf8.data());
  std::size_t i = 0;
  while (i < utf8.size()) {
    const unsigned char lead = bytes[i];
    std::uint32_t code_point = 0;
    std::size_t extra = 0;
    if (lead < 0x80) {
      code_point = lead;
    } else if ((lead & 0xE0) == 0xC0) {
      code_point = lead & 0x1Fu;
      extra = 1;
    } else if ((lead & 0xF0) == 0xE0) {
      code_point = lead & 0x0Fu;
      extra = 2;
    } else if ((lead & 0xF8) == 0xF0) {
      code_point = lead & 0x07u;
      extra = 3;
    } else {
      characters.push_back(0xFFFD);
      ++i;
      continue;
    }
    bool valid = i + extra < utf8.size();
    for (std::size_t k = 1; valid && k <= extra; ++k) {
      if ((bytes[i + k] & 0xC0) != 0x80) {
        valid = false;
      } else {
        code_point = (code_point << 6) | (bytes[i + k] & 0x3Fu);
      }
    }
    if (!valid || code_point > 0x10FFFF) {
      characters.push_back(0xFFFD);
      ++i;
      continue;
    }
    characters.push_back(code_point);
    i += extra + 1;
  }
  return characters;
}

// The face's own vertical metrics, read once per stretch at the size the run draws at.
void read_metrics(ShapedSegment& segment, float em_dip) {
  segment.em_dip = em_dip;
  if (segment.face == nullptr) {
    return;
  }
  const render::FontMetrics metrics = segment.face->metrics(em_dip);
  segment.ascent_dip = metrics.ascent;
  segment.descent_dip = metrics.descent;
}

// One glyph of a stretch, appended only where the glyph can be drawn: a glyph whose advance the
// document wrote as a number no rasteriser should see is dropped here, and the rest of the stretch
// keeps its place.
void append_glyph(ShapedSegment& segment, std::uint16_t glyph, float advance, float offset_y) {
  segment.glyphs.push_back(glyph);
  segment.advances_dip.push_back(advance);
  segment.offsets_x_dip.push_back(0.0f);
  segment.offsets_y_dip.push_back(offset_y);
  segment.advance_dip += advance;
}

// How far the pen moves after `glyph`. The document's own advance where it wrote one -- 0 included,
// which is where the next glyph starts -- the facing face's measurement where it wrote none, and 0
// when a run that placed its own characters wrote no list at all. Returns false when the entry is
// there but is not a number: that glyph is dropped rather than measured, because a damaged advance
// says nothing about where the next glyph belongs.
bool advance_of(const GlyphRunItem& run, const Typeface& face, std::size_t character,
                std::uint16_t glyph, float em_dip, float& advance) {
  if (character < run.advances_dip.size()) {
    const float written = run.advances_dip[character];
    if (!std::isfinite(written)) {
      return false;
    }
    advance = written;
    return true;
  }
  advance = run.advances_are_absolute ? 0.0f : face.advance(em_dip, glyph);
  return true;
}

// The document's per-character `DeltaY`, downward from the run's baseline: a row a damaged number
// names keeps its character on the baseline instead of dropping it.
float offset_y_of(const GlyphRunItem& run, std::size_t character) {
  if (character >= run.offsets_y_dip.size()) {
    return 0.0f;
  }
  const float written = run.offsets_y_dip[character];
  return std::isfinite(written) ? written : 0.0f;
}

// A stretch's metrics and width, and the run's own summary, taken from the stretches that could be
// built. Nothing is summarised from a run with no stretch at all.
void finish(ShapedRun& shaped) {
  if (shaped.segments.empty()) {
    return;
  }
  const ShapedSegment& first = shaped.segments.front();
  shaped.em_dip = first.em_dip;
  shaped.ascent_dip = first.ascent_dip;
  shaped.descent_dip = first.descent_dip;
  for (const ShapedSegment& segment : shaped.segments) {
    shaped.advance_total += segment.advance_dip;
  }
}

// Appends `segment` to the run unless nothing survived in it, so a stretch every one of whose glyphs
// was dropped leaves no empty draw behind.
void push_segment(ShapedRun& shaped, ShapedSegment& segment) {
  if (segment.glyphs.empty()) {
    segment = ShapedSegment{};
    return;
  }
  shaped.segments.push_back(std::move(segment));
  segment = ShapedSegment{};
}

}  // namespace

ShapedRun shape_run(const GlyphRunItem& run, FontLibrary& fonts) {
  ShapedRun shaped;
  // Nothing to shape: no characters, or a size no rasteriser can lay a glyph down at. That is a run
  // with nothing to draw, not a document that got something wrong, so nothing is counted.
  if (run.utf8.empty() || !std::isfinite(run.size_dip) || !(run.size_dip > 0.0f)) {
    return shaped;
  }
  const std::vector<std::uint32_t> characters = decode_utf8(run.utf8);
  if (characters.empty()) {
    return shaped;
  }

  FontRequest request;
  request.family = run.font_family;
  request.bold = run.bold;
  request.italic = run.italic;
  request.weight = run.weight;
  request.serif = run.serif;
  request.fixed_width = run.fixed_width;

  // The file the run names comes first. A document may ship several subsets of one face, each
  // holding a different slice of the alphabet, so family alone cannot tell them apart; the position
  // the display list gives the file is what does. A file the library does not hold -- the page never
  // offered it, or the sink refused it -- is a degradation and nothing more: the run is drawn with
  // the chain below rather than losing its text.
  const Typeface* exact = nullptr;
  if (run.embedded_font >= 0) {
    exact = fonts.embedded(static_cast<std::size_t>(run.embedded_font), request);
    if (exact == nullptr) {
      ++shaped.degraded;
    }
  }

  // Then the family the document named. When no system face carries it the run owes its text to the
  // fallback chain below, and to a face that can at least draw .notdef for a character nothing has.
  const Typeface* requested = exact;
  if (requested == nullptr) {
    requested = fonts.match(request);
    if (requested == nullptr) {
      ++shaped.degraded;  // the document's family is not installed
      const FontRequest last_resort{kLastResortFamily, run.bold, run.italic, run.weight, run.serif,
                                    run.fixed_width};
      requested = fonts.match(last_resort);
    } else if (!same_family(requested->family(), request.family)) {
      ++shaped.degraded;  // style matching can return a substitute without a null result
    }
  }

  // The document may hand the glyphs over itself (`CGTransform`, 11.4). A glyph index addresses the
  // face's own table, which is the one thing no character map is needed for -- and therefore the
  // only way a subset that lost its `cmap` can draw the outlines and the weight it shipped. Glyph
  // indices mean nothing to any other face, so this path needs the exact file the run names; when
  // that file is not there the run keeps to the character map. The counts need not agree: a ligature
  // is two characters and one glyph, a decomposed vowel one character and two glyphs, and `glyph_at`
  // says which character each glyph draws (11.4.3-11.4.5). A run that lists one index per character
  // says nothing and is read in order.
  const bool by_index =
      exact != nullptr &&
      (run.glyph_at.empty() ? run.glyph_ids.size() == characters.size()
                            : run.glyph_at.size() == run.glyph_ids.size());
  if (by_index) {
    ShapedSegment segment;
    segment.face = exact;
    read_metrics(segment, run.size_dip);
    const std::size_t count = run.glyph_ids.size();
    const bool per_glyph = run.glyph_at.size() == count;
    // The character a glyph draws: its own index when the two are one to one, the one it names
    // otherwise. A glyph that continues a character it shares with the one before it carries no
    // advance of its own.
    const auto character_of = [&](std::size_t glyph) {
      return per_glyph ? run.glyph_at[glyph] : glyph;
    };
    for (std::size_t index = 0; index < count; ++index) {
      const std::uint16_t glyph = run.glyph_ids[index];
      const std::size_t at = character_of(index);
      const bool starts = !per_glyph || index == 0 || run.glyph_at[index] != run.glyph_at[index - 1];
      float advance = 0.0f;
      if (starts) {
        // The group's advance is the advance of every character it draws: a ligature takes both
        // characters' advances, a mark draws for the one character that contains it.
        std::size_t end = characters.size();
        for (std::size_t later = index + 1; later < count; ++later) {
          if (character_of(later) != at) {
            end = character_of(later);
            break;
          }
        }
        const std::size_t last = per_glyph ? end : at + 1;
        float written = 0.0f;
        bool carries = false;
        bool damaged = false;
        for (std::size_t character = at; character < last; ++character) {
          if (character >= run.advances_dip.size()) {
            break;
          }
          const float value = run.advances_dip[character];
          if (!std::isfinite(value)) {
            damaged = true;
            break;
          }
          written += value;
          carries = true;
        }
        if (damaged) {
          ++shaped.degraded;
          continue;
        }
        if (carries) {
          advance = written;
        } else if (!run.advances_are_absolute) {
          // Nothing written for these characters asks the face how far its glyph goes, in the same
          // em the outlines are drawn with.
          advance = exact->advance(run.size_dip, glyph);
        }
      }
      append_glyph(segment, glyph, advance, offset_y_of(run, at));
    }
    push_segment(shaped, segment);
    finish(shaped);
    if (shaped.segments.empty()) {
      ++shaped.degraded;
    }
    return shaped;
  }

  // Otherwise the text is shaped in stretches: the face the document named where it can draw the
  // character, the system's per-character fallback where it cannot, and -- for a character no face
  // has -- the requested face drawing .notdef, counted, because the page is worth more than the
  // glyph. A stretch the chain ends on a face other than the requested one is a degradation too.
  ShapedSegment segment;
  // The characters no face can draw at all. Where the rest of the run still paints, each of them is
  // counted once; where nothing could be drawn, the run's own count below reports it once instead --
  // one count for one degradation, never one per character and then one more for the empty run.
  int lost = 0;
  for (std::size_t character = 0; character < characters.size(); ++character) {
    const std::uint32_t codepoint = characters[character];
    const Typeface* face = nullptr;
    float em = run.size_dip;
    if (requested != nullptr && requested->has_glyph(codepoint)) {
      face = requested;
    } else {
      const auto fallback = fonts.fallback_with_scale(codepoint, request);
      face = fallback.face;
      if (face != nullptr && face->has_glyph(codepoint)) {
        const float scaled = run.size_dip * fallback.em_scale;
        if (scaled > 0.0f && std::isfinite(scaled)) em = scaled;
      } else {
        face = nullptr;
      }
      if (face == nullptr) {
        // A character no face has: the requested face draws .notdef for it, and that stand-in is
        // the degradation.
        face = requested;
        if (face != nullptr) {
          ++shaped.degraded;
        }
      }
    }
    if (face == nullptr) {
      // No face to draw anything with at all, so the character is dropped and the run goes on. Its
      // loss is counted below, never here.
      ++lost;
      continue;
    }
    if (segment.face != face || segment.em_dip != em) {
      push_segment(shaped, segment);
      segment.face = face;
      read_metrics(segment, em);
      if (face != requested) {
        ++shaped.degraded;  // a face has to stand in for the one the document asked for
      }
    }
    const std::uint16_t glyph = face->glyph_id(codepoint);
    float advance = 0.0f;
    if (!advance_of(run, *face, character, glyph, em, advance)) {
      ++shaped.degraded;  // a damaged advance costs the glyph, not the run
      continue;
    }
    append_glyph(segment, glyph, advance, offset_y_of(run, character));
  }
  push_segment(shaped, segment);

  if (shaped.segments.empty()) {
    ++shaped.degraded;  // nothing could be drawn: the page keeps its other items
    return shaped;
  }
  shaped.degraded += lost;
  finish(shaped);
  return shaped;
}

}  // namespace ofd
