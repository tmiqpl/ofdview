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

class FontProvider;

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

  const Typeface* from_memory(std::span<const std::byte> file, std::string_view name,
                              std::size_t index) override;
  const Typeface* embedded(std::size_t index) const override;
  const Typeface* match(const FontRequest& request) override;
  const Typeface* fallback_for(std::uint32_t codepoint, const FontRequest& request) override;
  void reset() override;

 private:
  // The Typeface for `face`, made once and kept: a page asks for the same family on every run, and
  // an equal face is the same IDWriteFontFace object, so the wrap is looked up by it.
  const Typeface* wrap(const Microsoft::WRL::ComPtr<IDWriteFontFace>& face,
                       std::string_view family) const;

  std::unique_ptr<FontProvider> provider_;
  mutable std::unordered_map<const IDWriteFontFace*, std::unique_ptr<D2dTypeface>> typefaces_;
};

}  // namespace ofd::render
