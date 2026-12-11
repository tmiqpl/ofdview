#pragma once

// The Direct2D backend's faces: the files a document embeds, the installed families, and the
// DirectWrite queries behind a render::Typeface.
//
// A FontLibrary in the canvas's sense (render/fonts.hpp) -- it answers which face draws a request,
// which file an embedded run addresses, and what one face measures -- and in DirectWrite's: the
// factory, the in-memory font loader and the system fallback chain are here. The strategy of it --
// which face a damaged document's text falls back to, how a run splits into stretches, whether a
// run's own glyph indices are used -- is the shaper's (ofd/text_shape.hpp), so nothing here knows
// what a text run is.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

// Direct2D first: dwrite.h only forward-declares the geometry sink a glyph outline is written
// through, and a sink is a class a caller implements.
#include <d2d1.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include "render/canvas.hpp"
#include "render/fonts.hpp"

namespace ofd::render {

// A test can model an older DirectWrite without replacing the installed system DLL.
using DwriteInterfaceProbe = bool (*)(REFIID);
void set_dwrite_interface_probe_for_testing(DwriteInterfaceProbe probe) noexcept;

// One DirectWrite face, as the canvas asks about it. Every query is its own, so a glyph index means
// something only together with the face that gave it; the character map and the advance table are
// read once and kept, because the translator asks per glyph and a page is painted many times.
class D2dTypeface final : public Typeface {
 public:
  D2dTypeface(Microsoft::WRL::ComPtr<IDWriteFontFace> face, std::string family);

  std::string_view family() const noexcept override { return family_; }
  bool has_glyph(std::uint32_t codepoint) const override;
  std::uint16_t glyph_id(std::uint32_t codepoint) const override;
  FontMetrics metrics(float em_dip) const override;
  float advance(float em_dip, std::uint16_t glyph) const override;
  void glyph_outline(float em_dip, std::uint16_t glyph, Path& out) const override;

  // The face itself, for the rasterisers that draw text with it: a glyph run is DirectWrite's call
  // and its face is the argument.
  IDWriteFontFace* font_face() const noexcept { return face_.Get(); }

 private:
  Microsoft::WRL::ComPtr<IDWriteFontFace> face_;
  std::string family_;
  // Codepoint to glyph index, .notdef included: a face that has no glyph for a character answers 0,
  // and asking again costs another character-map walk.
  mutable std::unordered_map<std::uint32_t, std::uint16_t> glyphs_;
  // Glyph index to its advance in the face's own design units, scaled per call by the em asked for.
  mutable std::unordered_map<std::uint16_t, float> advances_;
  // How many design units one em is, read once: the scale every measurement and outline is drawn
  // at, and a property of the face rather than of the size asked for.
  mutable float design_units_per_em_{0};
};

// The faces one Direct2D device draws with. It holds the DirectWrite factory and the embedded files
// registered on it, so it outlives a render target and a lost device: a font a document shipped is
// registered once, not once per frame.
class D2dFontLibrary final : public FontLibrary {
 public:
  // Throws RenderError when DirectWrite cannot be created, which is what a machine without it
  // reports.
  D2dFontLibrary();
  // Unregisters the in-memory font file loader every embedded font hangs off: the faces this
  // library handed out must not outlive it.
  ~D2dFontLibrary() override;

  D2dFontLibrary(const D2dFontLibrary&) = delete;
  D2dFontLibrary& operator=(const D2dFontLibrary&) = delete;

  const Typeface* register_embedded_font(std::span<const std::byte> file,
                                         std::string_view name, std::size_t index) override;
  const Typeface* embedded(std::size_t index, const FontRequest& request) const override;
  const Typeface* match(const FontRequest& request) override;
  const Typeface* fallback_for(std::uint32_t codepoint, const FontRequest& request) override;
  Fallback fallback_with_scale(std::uint32_t codepoint, const FontRequest& request) override;
  void reset() override;

 private:
  // What one lookup asked for, and the key its face is kept under. It is the request and not the
  // IDWriteFontFace the request answered with: the system chain builds a face per lookup
  // (Provider::find_face calls IDWriteFont::CreateFontFace on every query), and DirectWrite
  // promises nothing about handing the same object back for the same query, so a pointer cannot be
  // an identity a cache relies on. The request is one: two identical requests always mean the same
  // face on the page, so they answer one pointer and no wrapper is made that nothing can reach
  // again.
  struct FaceKey {
    // Which question was asked. A name lookup, a fallback for one character and an embedded file's
    // position can otherwise spell the same other fields.
    enum class Question { Match, Fallback, Embedded };

    Question question{Question::Match};
    std::string family;
    int weight{0};
    bool bold{false};
    bool italic{false};
    bool serif{false};
    bool fixed_width{false};
    // The character a fallback answer was asked about, and the display-list position an embedded
    // answer came from; each is read only for its own question.
    std::uint32_t codepoint{0};
    std::size_t embedded_index{0};

    bool operator==(const FaceKey&) const = default;
  };

  struct FaceKeyHash {
    std::size_t operator()(const FaceKey& key) const noexcept;
  };

  // The request fields, with the question set to Match: what every by-name lookup is keyed under.
  static FaceKey key_of(const FontRequest& request);

  // The Typeface answering `key`, made once and kept: a page asks for the same family on every run,
  // and two runs asking the same question must draw with the same object. An entry over a face the
  // lookup no longer resolves is replaced, because an embedded position stands for "the file this
  // page offered there" and a different page may offer a different file at it.
  const Typeface* wrap(const FaceKey& key, const Microsoft::WRL::ComPtr<IDWriteFontFace>& face,
                       std::string_view family, float em_scale = 1.0f) const;

  // The DirectWrite plumbing: the factory, the in-memory loader, the embedded files and the
  // fallback chain. Defined beside this class's methods, so no header carries DirectWrite detail.
  class Provider;
  std::unique_ptr<Provider> provider_;
  struct CachedFace {
    std::unique_ptr<D2dTypeface> typeface;
    float em_scale{1.0f};
  };
  mutable std::unordered_map<FaceKey, CachedFace, FaceKeyHash> typefaces_;
};

}  // namespace ofd::render
