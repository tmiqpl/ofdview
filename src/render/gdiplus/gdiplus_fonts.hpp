#pragma once

// The GDI+ font store: the faces a page's text is drawn with. A run names a family, and this answers
// with a face that can actually draw its characters -- the embedded file the document shipped, then
// an installed family of the name it wrote, then a chain of CJK-capable families -- because GDI+ has
// no font linking of its own: a face without the glyphs draws boxes, and the only way to know which
// face has them is to ask it.
//
// An embedded file is copied in and kept. PrivateFontCollection reads a font out of the memory it is
// handed for as long as the collection lives, and the display list that offered the bytes is gone by
// the next frame; reset() drops the collection and with it those copies, so a document that has been
// closed leaves no font behind.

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

#include "ofd/display_list.hpp"

namespace ofd::render {

// The run's text in UTF-16, and where each of its code points starts in it: a GDI+ call takes UTF-16
// while the display list's advances and vertical offsets are per code point, and a code point outside
// the BMP is two UTF-16 units. `starts` holds one entry per code point and a final entry with
// text.size(), so code point i is [starts[i], starts[i + 1]) -- and a malformed byte, which becomes
// U+FFFD, is one code point like any other.
struct RunText {
  std::wstring text;
  std::vector<std::uint32_t> starts;
};

RunText decode_run_text(std::string_view utf8);

class GdiPlusFonts {
 public:
  // Neither the collection nor the device context the coverage check runs on is made here: a store is
  // a member of the backend, whose constructor is what starts GDI+ for the process.
  GdiPlusFonts();
  ~GdiPlusFonts();

  GdiPlusFonts(const GdiPlusFonts&) = delete;
  GdiPlusFonts& operator=(const GdiPlusFonts&) = delete;

  // Registers one embedded font file under `family`. A copy of the bytes is kept for as long as the
  // collection that reads them exists, and registering the same family and file size again is free --
  // a renderer offers a page's fonts on every draw. The same bytes also go to GDI, which is what lets
  // the coverage check measure the document's own face instead of a substitute. A file GDI+ will not
  // load is not registered at all; one that loads but adds no family to the collection is held and
  // never resolved, as is one GDI+ loads but GDI refuses, because a face no GDI call can see is one
  // no coverage check can vouch for -- the chain answers for the family, and the run is counted.
  // A file that carries no family name of its own has the family `family` written into a copy of it
  // before it is registered: GDI+ can draw such a subset by glyph index, but every text call it
  // offers needs a `Font`, and a `Font` needs a family to be built for.
  // `index` is the file's position in the display list's embedded fonts. A document may ship
  // several subsets of one face, and they all report the same family; the index is what lets a
  // run be drawn with the file it names rather than with a same-named sibling whose glyphs are a
  // different slice of the alphabet.
  void add_embedded(std::string_view family, std::span<const std::byte> bytes,
                    std::size_t index);

  // The face `run` is drawn with, resolving its family through the chain, and nullptr only when the
  // run asks for nothing drawable -- no text, or a size no font has. The face belongs to this store
  // and stays valid until the next reset(). `fell_back` is set when the answer is not the face the
  // run's own family names, which is also what the degradation count reports: one per run that was
  // drawn with another family's face, whether that family is missing or cannot map the characters.
  // `glyphs_are_explicit` says the run carries the glyph indices themselves (`CGTransform`, 11.4) and
  // will be drawn by index, so the run's own file answers without a coverage test -- that test maps
  // characters through a `cmap` the file may not have, and it is exactly the characters the indices
  // replace. `exact_file`, when passed, is set when the face is the file the run names rather than a
  // substitute: only such a face may be drawn by glyph index.
  Gdiplus::Font* face_for(const GlyphRunItem& run, std::string_view text, bool* fell_back,
                          bool glyphs_are_explicit = false, bool* exact_file = nullptr);

  // How far above the top of a face's layout box its baseline lies, in DIP: GDI+ draws a string from
  // the top of the cell it lays the string out in rather than from its baseline, so this is what puts
  // a run on the display list's baseline. 0 for a face this store does not hold, and for one whose
  // family reported no metrics -- a run is not drawn with either.
  float ascent_dip(const Gdiplus::Font* face) const;
  // The family `face` was made from, or null for a face this store did not make. A glyph outline is
  // asked for by family rather than by font, and this is the one the face was made from -- an
  // embedded file's own design, not whatever the system has under that name.
  const Gdiplus::FontFamily* family_of(const Gdiplus::Font* face) const;

  // Drops every registration, every cached face and the collection they were read from: what a new
  // document is drawn from. A pointer face_for() handed out is dangling afterwards, and the count
  // starts again at zero because it describes the document that went.
  void reset();

  // Runs that had to be drawn with another family's face since the last reset(): the document's own
  // fonts are missing, incomplete, or unable to draw what it puts them to.
  std::size_t degraded_count() const noexcept { return degraded_count_; }

  // How many files have been offered and decided -- taken or refused. A file is decided once: GDI+
  // can answer Ok and add no family, and a refusal retried on the next frame can become an
  // acceptance on it, which would change a page's face between two paints of it.
  std::size_t decided_files_for_testing() const noexcept { return embedded_fonts_.size(); }

 private:
  struct EmbeddedFont {
    std::string family;     // the name the document gave the file
    std::wstring resolved;  // the family name the file itself carries, which is how GDI+ knows it
    // The size of the file as the document shipped it: what a second offer of the same file is
    // recognised by. `bytes` may be a copy with a family name written into it, which is longer.
    std::size_t source_size{0};
    std::vector<std::byte> bytes;  // pinned: the collection and GDI read the font out of this
    // What AddFontMemResourceEx returned for those same bytes: GDI's handle on the document's face,
    // and the only way the coverage check can ask about it. Null when GDI refused the file, which is
    // what makes the registration unresolvable: the collection holds the face, and no name in the
    // chain -- the file's own or the document's -- is answered with it.
    HANDLE mem_handle{nullptr};
    // The family's own metrics, in its design units: what a face of any size measures its baseline
    // with. Read here, from the collection's own family, because a family asked of a face the
    // collection made cannot be released again -- GDI+ hands out the collection's family rather than a
    // copy of it, and freeing that one leaves the collection holding a dangling family.
    UINT16 em_height{0};
    UINT16 cell_ascent{0};
    // The one-file collection this registration lives in, so a face can be built from *this*
    // file even when another file reports the same family name.
    std::unique_ptr<Gdiplus::PrivateFontCollection> collection;
  };

  // One face: a family, an em size and a weight/slant. A display list names a family and a size per
  // run, so this is what makes a page's text cost a lookup rather than a font per character.
  struct FaceKey {
    const EmbeddedFont* embedded{nullptr};  // which file answered, null for an installed family
    std::wstring family;
    float size{0.0f};
    int style{0};
    bool operator<(const FaceKey& other) const;
  };

  // A face and the metric that places it: the cell ascent over the em height, which is the face's own
  // proportion and does not change with the size the run asks for.
  struct Face {
    std::unique_ptr<Gdiplus::Font> font;
    // The family the face was made from, kept for the calls that are asked by family rather than by
    // font -- a glyph outline is one. It is made where the font is, from the same collection, so an
    // embedded file's outlines are its own design rather than whatever the system has under that
    // name.
    std::unique_ptr<Gdiplus::FontFamily> family;
    float ascent_ratio{0.0f};
  };

  // Not noexcept: it decodes the family's UTF-8 name, and a std::wstring per run in the paint path
  // is an allocation that can fail.
  const EmbeddedFont* embedded_at(std::size_t index) const noexcept;
  Gdiplus::Font* font_for(const EmbeddedFont* embedded, std::wstring_view family, float size,
                          int style);

  bool covers(std::wstring_view family, std::string_view text);
  bool check_coverage(std::wstring_view family, std::string_view text);

  // One collection per embedded file, each made together with its registration: GDI+ has no way to
  // take a font back out of a collection, so a new document drops them all.
  std::vector<std::unique_ptr<EmbeddedFont>> embedded_fonts_;
  // Display-list indices are page-local; the registrations above are document-wide.
  std::vector<const EmbeddedFont*> slots_;
  std::map<FaceKey, Face> faces_;
  // What each face answered when asked whether it maps a run's characters: a repaint of the same page
  // asks the same questions, and a GetGlyphIndicesW per run per frame is not worth paying twice.
  std::map<std::pair<std::wstring, std::string>, bool> coverage_;
  // The memory device context the coverage check selects a candidate face into, made on first use.
  HDC check_dc_{nullptr};
  std::size_t degraded_count_{0};
};

}  // namespace ofd::render
