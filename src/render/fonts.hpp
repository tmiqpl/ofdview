#pragma once

// The faces a backend can draw text with, and what it can tell the translator about one. This is
// the second half of a Device, and like the Canvas it carries no OFD vocabulary: a family name, a
// weight, a codepoint and a glyph index mean exactly what they mean to DirectWrite, GDI or
// FreeType. The strategy -- which face a damaged document's text falls back to, how a run splits
// into stretches, whether the document's own glyph ids are used -- stays on the OFD side, so a new
// sink only has to answer the questions below.
//
// Platform-free like canvas.hpp: no Windows header, no display list, no font file format.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "render/canvas.hpp"

namespace ofd::render {

// How tall one em of a face is and where its baseline sits inside it, in page DIP at the size the
// caller asked for: `ascent` reaches above the baseline and `descent` below it, both positive.
struct FontMetrics {
  float em{0};
  float ascent{0};
  float descent{0};
};

// What a document asked a face to be: the family it named, the face it wanted from that family,
// and the shape of face to stand in with when the family is not installed. The layout pass has
// already folded the document's weight and italic flags into `bold`/`italic`, so a rasteriser with
// only two faces can answer from those alone.
struct FontRequest {
  // The family the item names. It points at the item's own string, so it is only valid for the
  // length of the call it was made in.
  std::string_view family;
  bool bold{false};
  bool italic{false};
  // The document's 100..900 weight: a family with a full set of faces supplies the one asked for,
  // where `bold` is all a two-face rasteriser can offer.
  int weight{400};
  bool serif{false};
  bool fixed_width{false};
};

// One face. Every index or measurement it answers is its own, so a glyph index is only meaningful
// together with the face that gave it -- which is why a sink that keeps text as text can hand one
// straight to its text call, and why a translator never assumes two faces number glyphs alike.
//
// Every query is const because the translator only ever holds a const face -- the sink owns its
// typefaces and a page may not change them. An implementation that caches a character map or an
// advance table behind one of them keeps the cache in mutable members.
class Typeface {
 public:
  virtual ~Typeface() = default;

  virtual std::string_view family() const noexcept = 0;
  virtual bool has_glyph(std::uint32_t codepoint) const = 0;
  // 0 is .notdef: the glyph this face draws for a character it has none for.
  virtual std::uint16_t glyph_id(std::uint32_t codepoint) const = 0;
  // Measured at `em_dip`, so the translator never converts design units.
  virtual FontMetrics metrics(float em_dip) const = 0;
  // How far the pen moves after `glyph`, in page DIP.
  virtual float advance(float em_dip, std::uint16_t glyph) const = 0;
  // The glyph's outline appended to `out`, in page DIP at `em_dip`, with the glyph's own origin on
  // the baseline -- what a sink that draws text as shapes needs, and what a clip built from a text
  // area's glyphs is.
  virtual void glyph_outline(float em_dip, std::uint16_t glyph, Path& out) const = 0;
};

// The faces one device can draw with: the files a document embedded and whatever the system has.
// It outlives a frame and a lost device -- registered fonts are kept, because a re-parse would cost
// what the loss did not -- and is reset between documents, so the last one's files are not
// reachable from the next.
class FontLibrary {
 public:
  virtual ~FontLibrary() = default;

  // Registers an embedded font file under the name the document gave it and returns its face;
  // `index` is the display list's slot, not a face index inside the file. Idempotent, so
  // repainting recognises the file it already has. nullptr means it could not be read.
  virtual const Typeface* register_embedded_font(std::span<const std::byte> file,
                                                 std::string_view name, std::size_t index) = 0;
  // The face registered for `index` -- the position of a display list's embedded font -- or nullptr
  // when the library holds nothing there (the page never offered the file, or this sink rejected
  // it). A run that names its glyph indices must be drawn with the file they address, so the shaper
  // asks this, never `match`. `request` is the run's style: the file's own collection is asked for
  // that weight and slant, so a subset that ships only the upright face is still drawn slanted
  // through the rasteriser's simulation, and a file that carries several weights answers the one
  // the document asked for.
  virtual const Typeface* embedded(std::size_t index, const FontRequest& request) const = 0;
  // The installed face the request names, or nullptr when the system has none: the caller decides
  // what to fall back to, so this never guesses.
  virtual const Typeface* match(const FontRequest& request) = 0;
  // The installed face that can draw `codepoint` when the requested family cannot.
  virtual const Typeface* fallback_for(std::uint32_t codepoint, const FontRequest& request) = 0;
  struct Fallback {
    const Typeface* face{nullptr};
    float em_scale{1.0f};
  };
  virtual Fallback fallback_with_scale(std::uint32_t codepoint, const FontRequest& request) {
    return {fallback_for(codepoint, request), 1.0f};
  }
  // Drops the embedded faces and the lookups cached for the last document.
  virtual void reset() = 0;
};

}  // namespace ofd::render
