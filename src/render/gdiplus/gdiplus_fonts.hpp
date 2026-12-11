#pragma once

// The GDI+ backend's faces: the files a document embeds, the installed families, and the GDI
// queries behind a render::Typeface.
//
// A FontLibrary in the canvas's sense (render/fonts.hpp) -- it answers which face draws a request,
// which file an embedded run addresses, and what one face measures -- and in GDI's: the private
// collections the files are read into, the memory fonts GDI is handed from the same bytes, and the
// device context a glyph index, an advance and an outline are asked about in. The strategy of it --
// which face a damaged document's text falls back to, how a run splits into stretches, whether a
// run's own glyph indices are used -- is the shaper's (ofd/text_shape.hpp), so nothing here knows
// what a text run is.
//
// An embedded file is copied in and kept twice over: GDI+ reads a font out of the memory it is
// handed for as long as the collection lives, and GDI reads the same pinned bytes as a memory font,
// which is the only way a glyph index or an outline can be asked about the document's own face
// rather than about whatever substitute GDI would pick for a family it cannot see.

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// gdiplus.h wants the OLE interfaces -- IStream, PROPID -- that WIN32_LEAN_AND_MEAN leaves out of
// windows.h.
#include <objidl.h>
#include <propidl.h>

#include <gdiplus.h>

#include "render/canvas.hpp"
#include "render/fonts.hpp"

namespace ofd::render {

// One GDI+ face, as the canvas asks about it. Every query is its own, so a glyph index means
// something only together with the face that gave it; the character map is read a code point at a
// time and kept, because the shaper asks per character and a page is painted many times.
//
// The measurements come from two places, and each is the one that can answer: GDI+ knows the
// family's design metrics and draws the glyphs, and GDI is what takes a glyph index -- a rasteriser
// that draws text as text never needs one, and a text engine that maps characters has no other way
// to name a single glyph.
class GdiPlusTypeface final : public Typeface {
 public:
  // The face a library makes, in the style it asked for: `name` is what GDI+ knows the family by
  // -- and draws it with -- while `measure_name` is what GDI knows it by, which is the family the
  // file's own bytes carry. `family` is what a page reports the face as, and `collection` is the
  // registration an embedded file lives in -- null for an installed family. `measure_dc` is
  // borrowed from the library and outlives this face. An empty `measure_name` means GDI has no face
  // to ask: a file it refused, or a name it only answers with a substitute for, whose glyph
  // indices and outlines would be the substitute's and not the document's.
  GdiPlusTypeface(std::wstring name, std::string family,
                  Gdiplus::PrivateFontCollection* collection, int style, HDC measure_dc,
                  std::wstring measure_name);
  ~GdiPlusTypeface() override;

  GdiPlusTypeface(const GdiPlusTypeface&) = delete;
  GdiPlusTypeface& operator=(const GdiPlusTypeface&) = delete;

  std::string_view family() const noexcept override { return family_; }
  bool has_glyph(std::uint32_t codepoint) const override;
  std::uint16_t glyph_id(std::uint32_t codepoint) const override;
  FontMetrics metrics(float em_dip) const override;
  float advance(float em_dip, std::uint16_t glyph) const override;
  void glyph_outline(float em_dip, std::uint16_t glyph, Path& out) const override;

  // The GDI+ font this face draws with at `em_dip`, made once and kept: DrawDriverString takes a
  // Font, and a Font carries the size. Null when GDI+ will not make one, which is no face to draw
  // a glyph with.
  Gdiplus::Font* font_at(float em_dip) const;
  // The weight and slant this face was made with. A subset that ships only its upright face is
  // asked for italic all the same, and GDI+ synthesises the slant, so this is where a caller can
  // see that the file was styled by the run rather than drawn as stored.
  int style() const noexcept { return style_; }

 private:
  // The face's own proportions, in the design units the em height divides out: what places a
  // baseline and a line at any size the caller asks for.
  float ascent_ratio() const noexcept;
  float descent_ratio() const noexcept;

  // The GDI font the index queries are asked about, at the one height they are measured at, or
  // null when GDI does not have this face -- a subset it refused, or a family it would answer
  // about with a substitute, whose glyphs would be the substitute's and not the document's. Null
  // leaves every index, advance and outline where they were: nothing, so the chain stands in.
  HFONT measure_font_{nullptr};
  HDC measure_dc_{nullptr};

  // The family name the face reports, and the name GDI+ resolves the family by. GDI may know it by
  // another (see the constructor's `measure_name`), so the two are kept apart.
  std::string family_;
  std::wstring name_;
  // The registration an embedded file lives in, borrowed; null for an installed family.
  Gdiplus::PrivateFontCollection* collection_{nullptr};
  int style_{0};
  // The family this face was made from, kept for the metrics it answers and for the Fonts made
  // from it. It is made where the font is, so an embedded file's own design is what is measured
  // rather than whatever the system has under the same name.
  std::unique_ptr<Gdiplus::FontFamily> design_;
  // Code point to glyph index, .notdef included: a face that has no glyph for a character answers
  // 0, and asking again costs another character-map walk.
  mutable std::map<std::uint32_t, std::uint16_t> glyphs_;
  // The GDI+ fonts this face has drawn with, one per em asked for: a page draws a run many times
  // and a Font per glyph would cost more than the glyph does.
  mutable std::map<float, std::unique_ptr<Gdiplus::Font>> fonts_;
};

// The faces one GDI+ device draws with. It holds the private collections the embedded files were
// read into and the GDI memory fonts made from the same bytes, so it outlives a frame and a
// rebuilt surface -- a font a document shipped is registered once, not once per paint -- and is
// reset between documents, so the last one's files are not reachable from the next.
class GdiPlusFontLibrary final : public FontLibrary {
 public:
  // Creates the one device context every glyph index, advance and outline is measured in, and
  // needs GDI+ already running, which the backend that owns the library sees to.
  GdiPlusFontLibrary();
  // Drops every registration and every face; the faces go before the collections they were read
  // from, and GDI's own resource after them.
  ~GdiPlusFontLibrary() override;

  GdiPlusFontLibrary(const GdiPlusFontLibrary&) = delete;
  GdiPlusFontLibrary& operator=(const GdiPlusFontLibrary&) = delete;

  const Typeface* register_embedded_font(std::span<const std::byte> file,
                                         std::string_view name, std::size_t index) override;
  const Typeface* embedded(std::size_t index, const FontRequest& request) const override;
  const Typeface* match(const FontRequest& request) override;
  const Typeface* fallback_for(std::uint32_t codepoint, const FontRequest& request) override;
  Fallback fallback_with_scale(std::uint32_t codepoint, const FontRequest& request) override;
  void reset() override;

  // How many files have been offered and decided -- taken or refused. A file is decided once: GDI+
  // can answer Ok and add no family, and a refusal retried on the next frame can become an
  // acceptance on it, which would change a page's face between two paints of it.
  std::size_t decided_files_for_testing() const noexcept { return embedded_.size(); }

 private:
  // One embedded file, and everything read out of it at registration: the collection GDI+ loaded
  // it into, GDI's handle on the same bytes, and the two family names the two of them know it by --
  // which need not be the same name.
  struct EmbeddedFont {
    std::string requested;  // the name the document gave the file
    std::wstring resolved;  // the family name the file itself carries, which is how GDI+ knows it
    // Original file identity; only needed separately when bytes were renamed or rejected.
    std::vector<std::byte> source;
    std::vector<std::byte> bytes;  // pinned: the collection and GDI read the font out of this
    // The one-file collection this registration lives in, so a face can be built from *this* file
    // even when another file reports the same family name. Null when GDI+ took no family from it.
    std::unique_ptr<Gdiplus::PrivateFontCollection> collection;
    // What AddFontMemResourceEx returned for those same bytes: GDI's handle on the document's
    // face, and the only way a glyph index, an advance or an outline can be asked about it. Null
    // when GDI refused the file, which leaves a registration only a run drawn by glyph index can
    // use.
    HANDLE mem_handle{nullptr};
    // The family GDI knows those bytes by: the one inside them, which is the name
    // AddFontMemResourceEx registered it under. It is not always the name GDI+ resolves the file
    // by -- GDI+ keeps one entry per file for the whole process, so a renamed copy comes back under
    // the family the first file of those bytes was registered by -- and GDI answers only about a
    // name it was handed. Empty when GDI took no face from the file.
    std::wstring gdi_family;
  };

  // What one lookup asked for, and the key its face is kept under: the family it resolves to, the
  // style it was asked for in, and which registration answered -- so a position re-bound to another
  // page's file, or a family that goes from the system's to the document's own, is a different
  // answer rather than the old one handed out again.
  struct FaceKey {
    const EmbeddedFont* embedded{nullptr};
    std::wstring name;
    int style{0};
    bool operator<(const FaceKey& other) const;
  };

  // The face registered at `index`, or null when this library holds nothing there.
  const EmbeddedFont* embedded_at(std::size_t index) const noexcept;
  // The registration a document gave the name `family`, or null when it shipped none under it.
  const EmbeddedFont* embedded_named(std::string_view family) const noexcept;
  // The Typeface answering `key`, made once and kept. An entry over a face the lookup no longer
  // resolves is replaced, because an embedded position stands for "the file this page offered
  // there" and a different page may offer a different file at it.
  const Typeface* wrap(const EmbeddedFont* embedded, std::wstring_view name, int style) const;
  // The installed family `name` at `style`, or null when this machine has none: a family GDI+
  // does not know is not a face, and a name GDI+ hands out a substitute for would make every
  // family look installed.
  const Typeface* installed_face(std::wstring_view name, int style) const;

  std::vector<std::unique_ptr<EmbeddedFont>> embedded_;
  // Display-list indices are page-local; the registrations above are document-wide.
  std::vector<const EmbeddedFont*> slots_;
  // The device context every measurement and outline is asked in, made once for the library.
  HDC measure_dc_{nullptr};
  mutable std::map<FaceKey, std::unique_ptr<GdiPlusTypeface>> faces_;
};

}  // namespace ofd::render
