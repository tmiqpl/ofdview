#pragma once

// Fonts for the renderer: embedded fonts loaded from memory, plus the chain that finds a
// system font when the document's own font is not available. The provider owns the shaping
// helper as well, so the renderer only has to place the glyphs it hands back.
//
// This is the DirectWrite plumbing a canvas backend needs -- the factory, the embedded files, the
// family and per-character lookups -- and it held it for the display-list renderer first. The
// canvas takes it through D2dFontLibrary (render/d2d_fonts.hpp), which asks the questions below;
// the display-list renderer keeps its shaping until it goes, and both go once the backend paints
// the canvas.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <dwrite_3.h>
#include <wrl/client.h>

#include "ofd/display_list.hpp"

namespace ofd::render {

// The font a text run is drawn with. `family` is the name to look up through
// collection_for(); `used_embedded` says the name came from an embedded font rather than the
// system; `fallback` says the requested family was not found at all and the system fallback
// chain (or the last-resort default) supplied a different one.
struct FontChoice {
  std::string family;
  bool used_embedded{false};
  bool fallback{false};
  // The one-font collection an embedded answer lives in, borrowed from the provider; null when
  // the answer is a system family. A family name alone cannot tell two embedded files apart when
  // a document ships two subsets of the same face, so the collection is carried with the choice.
  IDWriteFontCollection* collection{nullptr};
};

// One stretch of a run drawn with a single face: what one DrawGlyphRun needs.
//
// A run is a stretch apiece when the font the document asked for cannot draw all of its
// characters. A subset that lost its `cmap`, or a face that simply has no glyph for a
// character, would otherwise turn that character -- and, since the whole run is shaped with
// one face, only that character -- into a box; the system fallback chain names the font that
// can draw each stretch, and each stretch is placed with the face it names.
struct ShapedSegment {
  // The family that answered for this stretch: the document's own font, or the one the
  // fallback chain supplied when it could not.
  std::string family;
  Microsoft::WRL::ComPtr<IDWriteFontFace> face;
  std::vector<UINT16> glyph_indices;
  // Per glyph, in DIP: the run's own advances where the item carried them, the font's own
  // advances elsewhere.
  std::vector<float> glyph_advances;
  std::vector<DWRITE_GLYPH_OFFSET> glyph_offsets;
  float em_dip{0};
  float ascent_dip{0};
  float descent_dip{0};
  // How far this stretch moves the pen: the sum of its glyph advances. The next stretch is
  // drawn that far along, so the run reads as one line however many faces it took.
  float advance_dip{0};
};

// One run of glyphs mapped from a GlyphRunItem, as the stretches it takes to draw it, plus the
// vertical metrics a layout pass needs. No segments means nothing can be drawn.
struct ShapedRun {
  // In paint order. Every stretch is drawn at the origin plus the advances of the ones before
  // it.
  std::vector<ShapedSegment> segments;
  // The font the run asked for, and the metrics of the stretch that opens it.
  FontChoice choice;
  float em_dip{0};
  float ascent_dip{0};
  float descent_dip{0};
  // The whole run's advance: what measure_text() reports and a caller laying the run out uses.
  float advance_total{0};
};

class FontProvider {
 public:
  // Throws RenderError when DirectWrite cannot be created. The provider is the DirectWrite
  // factory and the fonts registered on it, and nothing else: a glyph run it hands back draws on
  // any render target, so a rebuilt window surface keeps the fonts it already registered.
  FontProvider();

  // Unregisters the in-memory font file loader every embedded font hangs off. Collections
  // created by this provider must not outlive it.
  ~FontProvider();

  FontProvider(const FontProvider&) = delete;
  FontProvider& operator=(const FontProvider&) = delete;

  // Registers `ttf` under `family_name`, the name the document asked for. A font that cannot
  // be read at all is counted in degraded_count() and dropped, so choose() falls back to the
  // system for it. A subset that lost its `cmap` is kept: it draws only for a run that names
  // its glyphs (`GlyphRunItem::glyph_ids`), and choose() never answers with it by name.
  // Never throws for bad font data.
  //
  // Registering a family that is already registered under the same family name and file size
  // is a no-op, so a renderer can hand a page's fonts over on every draw without re-parsing
  // them.
  // `index` is the position the file has in the display list's embedded fonts, which is how a
  // run names the *file* it was written with rather than only its family: a document may ship
  // several subsets of one face, and each subset holds different glyphs.
  void add_embedded_font(std::string family_name, std::span<const std::byte> ttf,
                         std::size_t index);

  // One face, with the family name it reports: what a renderer that draws glyphs itself needs, and
  // what the two lookups below answer with. A null face means there is none.
  struct NamedFace {
    Microsoft::WRL::ComPtr<IDWriteFontFace> face;
    // The name the face itself reports, which is what the collection -- not the document -- knows it
    // by: a file's own name rather than the name the document registered it under, and the requested
    // name when the file carries none at all (a nameless subset).
    std::string family;
  };

  // The face `family` names at `weight` and `italic`: an embedded file of that name first, then an
  // installed family, then the installed family that stands in for the style the document's name
  // declares or the shape the resource asks for. A null face means none of them is there --
  // `choose()` guesses at the end of its chain, and a caller that has to tell an answer from a guess
  // asks this instead.
  NamedFace named_face(std::string_view family, int weight, bool italic, bool fixed_width = false,
                       bool serif = false) const;

  // The face of the embedded file the display list lists at `index`, or a null face when this
  // provider refused that file or was never offered it. Unlike named_face(), this is the file a
  // run's glyph indices address and not some other file that happens to share its family name.
  NamedFace embedded_face(std::size_t index) const;

  // The installed face the system fallback chain offers for `codepoint` when the family a run names
  // cannot draw it, or a null face when no installed font claims it.
  NamedFace fallback_face(std::uint32_t codepoint, std::string_view family, bool bold,
                          bool italic) const;

  // Drops every embedded font and every refusal remembered for the last document, keeping the
  // DirectWrite factory and the system collection: what a provider kept between documents gets.
  void reset_embedded_fonts();

  // The font a request resolves to: an embedded font first, then a system family of that
  // name, then the system fallback chain, then "Segoe UI" as the last resort. Only the last
  // two mark the choice as `fallback`.
  // `fixed_width` and `serif` are 表 44's hints about the face the document was written with; they
  // only shape the stand-in chosen when the family itself is not installed.
  FontChoice choose(std::string_view family, bool bold, bool italic, bool allow_embedded = true,
                    bool fixed_width = false, bool serif = false) const;

  // The collection `family` lives in: an embedded font's own one-font collection, or the
  // system collection. Never null once the provider exists.
  IDWriteFontCollection* collection_for(std::string_view family) const noexcept;

  // How many fonts could not be used as the document asked, for the lifetime of the provider:
  // an embedded font that was dropped, and a run the fallback chain had to rescue. A
  // diagnostic for the page, not a per-draw count -- it only grows.
  int degraded_count() const noexcept { return degraded_count_; }

  // Counts one degradation a caller noticed itself: a run shape() produced but that cannot be
  // drawn as it stands. shape() counts the ones it finds on its own.
  void note_degraded_run() noexcept { ++degraded_count_; }

  // Maps `run` to glyphs. Not const: a run the chosen font cannot draw is counted in
  // degraded_count().
  ShapedRun shape(const GlyphRunItem& run);

 private:
  // One font the provider refused, remembered by the name the document asked for and the size
  // of the file it offered.
  struct RejectedFont {
    std::string requested;
    std::size_t byte_size{0};
  };

  // One font registered from memory, with the family name the font itself reports.
  struct LoadedFont {
    std::string requested;
    std::string family;
    // The size of the file it was built from, so the same font offered again is recognised
    // without reading a byte of it.
    std::size_t byte_size{0};
    // False for a subset that lost its `cmap`. Such a file can still draw, but only by glyph
    // index: a run that hands the glyphs over may use it, while a run that asks it to map
    // characters must not find it, or every character would come out as a box.
    bool has_cmap{false};
    Microsoft::WRL::ComPtr<IDWriteFontCollection1> collection;
    // The face built straight from the file, when DirectWrite could make one. A subset can be
    // stripped of its `name` table as well as its `cmap`, and then the collection holds a family
    // with no name for `FindFamilyName` to find: the glyph path asks the file for its face instead,
    // because a glyph index addresses the file and needs nothing named.
    Microsoft::WRL::ComPtr<IDWriteFontFace> face;
  };

  struct FallbackFont {
    Microsoft::WRL::ComPtr<IDWriteFontFace> face;
    std::string family;
    float scale{1.0f};
    // How many UTF-16 units, from the position the chain was asked about, this face covers.
    UINT32 length{0};
  };

  // The embedded font registered under `family`, or null when none is.
  const LoadedFont* loaded_font_for(std::string_view family) const noexcept;

  // The font registered for display-list index `index`, or null when that file was refused.
  const LoadedFont* loaded_font_at(std::size_t index) const noexcept;

  // The registration work behind add_embedded_font(): the slot in `embedded_`, or -1.
  int load_embedded(std::string family_name, std::span<const std::byte> ttf);

  // Counts one font that could not be used, and remembers it so the same one is neither parsed
  // nor counted again on the next draw.
  void reject(std::string_view family_name, std::size_t byte_size);

  // The first font the system fallback chain offers for `text`, starting from
  // `base_family`. Its face is null when no installed font claims the text.
  FallbackFont fallback_font(const std::wstring& text, std::string_view base_family,
                             IDWriteFontCollection* base_collection, bool bold, bool italic,
                             std::size_t position = 0) const;

  Microsoft::WRL::ComPtr<IDWriteFontFace> face_for(const FontChoice& choice, int weight,
                                                   bool italic) const;

  Microsoft::WRL::ComPtr<IDWriteFactory5> factory_;
  Microsoft::WRL::ComPtr<IDWriteInMemoryFontFileLoader> loader_;
  Microsoft::WRL::ComPtr<IDWriteFontCollection> system_;
  Microsoft::WRL::ComPtr<IDWriteFontFallback> fallback_;
  std::vector<LoadedFont> embedded_;
  // Per display-list index, the slot in `embedded_` that file registered as, or -1 when it was
  // refused. A run whose file is -1 here must not be answered by another file of its family.
  std::vector<int> embedded_slots_;
  std::vector<RejectedFont> rejected_;
  int degraded_count_{0};
};

struct TextExtents {
  float advance_dip{0}, ascent_dip{0}, descent_dip{0}, em_dip{0};
};

// Total advance and the vertical metrics of a run, in DIP. All zero when nothing can draw it.
TextExtents measure_text(FontProvider&, const GlyphRunItem&);

}  // namespace ofd::render
