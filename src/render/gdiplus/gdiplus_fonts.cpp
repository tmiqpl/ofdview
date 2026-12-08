#include "render/gdiplus/gdiplus_fonts.hpp"

#include "render/font_name.hpp"
#include "render/font_style.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace ofd::render {
namespace {

// The families tried when the one the document asked for cannot draw the run, in order. A document
// whose font went missing is far more likely to be Chinese than not, so the Chinese faces come first
// and a Latin face last, where something always answers. The chain is fixed rather than discovered:
// GDI+ has no system fallback service to ask, and a list this short is what the check below can walk
// on every run without costing the frame.
constexpr const wchar_t* kFallbackFamilies[] = {L"Microsoft YaHei", L"SimSun", L"Segoe UI"};

// The height a candidate face is selected at when its coverage is checked. Which characters a font
// maps does not depend on the height, and a page's largest size would only make the check dearer.
constexpr int kCheckFontHeight = 12;

// How many (family, text) coverage answers are kept. A repaint of the same page asks the same
// questions; a document with more distinct runs than this re-asks the rest, which is why the cache is
// a repaint accelerator and not a store.
constexpr std::size_t kMaxCoverageEntries = 4096;

// What GetGlyphIndicesW writes for a character the selected font has no glyph for.
constexpr WORD kNoGlyph = 0xFFFF;

bool equals_icase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    unsigned char left = static_cast<unsigned char>(a[i]);
    unsigned char right = static_cast<unsigned char>(b[i]);
    if (left >= 'A' && left <= 'Z') {
      left = static_cast<unsigned char>(left + 32);
    }
    if (right >= 'A' && right <= 'Z') {
      right = static_cast<unsigned char>(right + 32);
    }
    if (left != right) {
      return false;
    }
  }
  return true;
}

// Two family names spelled the same way but for case are one family, and a name written in Chinese is
// compared as written: the ordinal comparison is what a font table's own names are, not a locale's.
bool equals_icase(std::wstring_view a, std::wstring_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  if (a.empty()) {
    return true;
  }
  return ::CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

}  // namespace

RunText decode_run_text(std::string_view utf8) {
  RunText decoded;
  decoded.starts.push_back(0);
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
      // A byte that cannot start a sequence: it stands for one replacement character, so the code
      // points before and after it keep their own places in the advances and offsets.
      decoded.text.push_back(L'\uFFFD');
      decoded.starts.push_back(static_cast<std::uint32_t>(decoded.text.size()));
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
      decoded.text.push_back(L'\uFFFD');
      decoded.starts.push_back(static_cast<std::uint32_t>(decoded.text.size()));
      ++i;
      continue;
    }
    i += extra + 1;
    if (code_point >= 0x10000) {
      code_point -= 0x10000;
      decoded.text.push_back(static_cast<wchar_t>(0xD800 + (code_point >> 10)));
      decoded.text.push_back(static_cast<wchar_t>(0xDC00 + (code_point & 0x3FF)));
    } else {
      decoded.text.push_back(static_cast<wchar_t>(code_point));
    }
    decoded.starts.push_back(static_cast<std::uint32_t>(decoded.text.size()));
  }
  return decoded;
}

bool GdiPlusFonts::FaceKey::operator<(const FaceKey& other) const {
  if (embedded != other.embedded) {
    return embedded < other.embedded;
  }
  if (family != other.family) {
    return family < other.family;
  }
  if (size != other.size) {
    return size < other.size;
  }
  return style < other.style;
}

GdiPlusFonts::GdiPlusFonts() = default;

GdiPlusFonts::~GdiPlusFonts() {
  reset();
  if (check_dc_ != nullptr) {
    ::DeleteDC(check_dc_);
  }
}

void GdiPlusFonts::add_embedded(std::string_view family, std::span<const std::byte> bytes,
                               std::size_t index) {
  if (index >= slots_.size()) slots_.resize(index + 1);
  slots_[index] = nullptr;
  if (family.empty() || bytes.empty() ||
      bytes.size() > static_cast<std::size_t>((std::numeric_limits<INT>::max)())) {
    return;
  }
  // A renderer hands a page's fonts over on every draw, so the same file offered again has to be
  // free: the name and the file size identify it, and neither costs a read of the bytes. Two
  // different files sharing a family name and a size would be taken for one another, which is the
  // price of not re-parsing megabytes per frame.
  for (const std::unique_ptr<EmbeddedFont>& held : embedded_fonts_) {
    if (held->source_size == bytes.size() && equals_icase(held->family, family)) {
      slots_[index] = held.get();
      return;
    }
  }

  auto loaded = std::make_unique<EmbeddedFont>();
  loaded->family = std::string(family);
  loaded->source_size = bytes.size();
  // A subset can be stripped of its `name` table as well as its `cmap`, and then no text engine can
  // look it up: `AddMemoryFont` answers Ok and adds no family, and every GDI+ text call needs a
  // family to build a `Font` from. GDI+ draws such a file by glyph index happily -- the outlines are
  // all a rasteriser wants -- so the family the document named is written into a copy of the file,
  // and the copy is the one both GDI+ and GDI are handed. A file that names itself is left alone.
  const std::vector<std::byte> named = ofd::render::font_with_family_name(bytes, family);
  if (!named.empty()) {
    loaded->bytes = named;
  } else {
    loaded->bytes.assign(bytes.begin(), bytes.end());
  }
  // One collection per file: two subsets of one face report the same family name, and a face has
  // to be built from *this* file's collection to be that file at all.
  //
  // GDI+ answers Ok and adds no family often enough to matter: measured on this machine at roughly
  // one attempt in five for a file the process has already been handed, and occasionally for a file
  // it has not. Nothing in the call tells the two apart, so the collection is simply built again --
  // a fresh collection per attempt, because the empty one is not going to change its mind -- and the
  // file is left to the chain only when every attempt comes back empty.
  constexpr int kRegistrationAttempts = 4;
  INT after = 0;
  for (int attempt = 0; attempt < kRegistrationAttempts && after <= 0; ++attempt) {
    loaded->collection = std::make_unique<Gdiplus::PrivateFontCollection>();
    if (loaded->collection->AddMemoryFont(loaded->bytes.data(),
                                          static_cast<INT>(loaded->bytes.size())) !=
        Gdiplus::Ok) {
      loaded->collection.reset();
      continue;
    }
    after = loaded->collection->GetFamilyCount();
    if (after <= 0) {
      loaded->collection.reset();
    }
  }
  // The registration is recorded whether or not GDI+ took the file, and its story ends there: a file
  // refused after every attempt is not offered again, because a refusal that is retried on the next
  // frame can turn into an acceptance on it -- the same document then draws its text in a substitute
  // face for one frame and in its own face the next. The copy of the bytes has to stay alive for as
  // long as the collection that reads them, which is why it is recorded before anything below can
  // fail; a file that was refused records them too, so the next offer of it is a no-op.
  EmbeddedFont* const held = loaded.get();
  embedded_fonts_.push_back(std::move(loaded));
  slots_[index] = held;
  if (held->collection == nullptr) {
    // A file GDI+ refuses -- or never takes, which looks the same from here -- leaves the family
    // unknown, and the resolution chain answers for the run the way it does for any family the
    // document did not ship.
    return;
  }
  // GDI gets the same pinned bytes as a memory font: the coverage check below selects faces through
  // GDI, and a font only the private collection holds is one GDI answers about with a substitute --
  // whose verdict then lands on the document's face, in both directions. A memory font wins the name
  // even against an installed family of the same name, which is the collision a document's font
  // normally causes. A file GDI will not take (a subset that lost its `cmap`, say) leaves no handle,
  // and the registration is then one the collection holds and resolution never returns: a face GDI
  // cannot measure is not a candidate, so the chain answers for the family and the run is counted
  // degraded -- readable text over the document's own subset, the verdict DirectWrite reaches on that
  // file.
  DWORD gdi_fonts = 0;
  HANDLE const mem_handle = ::AddFontMemResourceEx(
      held->bytes.data(), static_cast<DWORD>(held->bytes.size()), nullptr, &gdi_fonts);
  if (mem_handle != nullptr) {
    if (gdi_fonts > 0) {
      held->mem_handle = mem_handle;
    } else {
      ::RemoveFontMemResourceEx(mem_handle);
    }
  }
  if (after <= 0) {
    // The file loaded but added no family -- a file whose names are all broken. There is nothing
    // to look up.
    return;
  }

  // The family the file itself carries, which is the name GDI+ resolves it by. A document names its
  // font with the name the font has in its own table, but nothing stops it from writing another, so
  // both spellings are kept: `family` is what a run asks for, `resolved` is what answers.
  std::vector<Gdiplus::FontFamily> families(static_cast<std::size_t>(after));
  INT found = 0;
  if (held->collection->GetFamilies(after, families.data(), &found) != Gdiplus::Ok || found <= 0) {
    return;
  }
  const Gdiplus::FontFamily& added = families.front();
  WCHAR name[LF_FACESIZE]{};
  if (added.GetFamilyName(name) != Gdiplus::Ok) {
    return;
  }
  held->resolved = name;
  held->em_height = added.GetEmHeight(Gdiplus::FontStyleRegular);
  held->cell_ascent = added.GetCellAscent(Gdiplus::FontStyleRegular);
}

const Gdiplus::FontFamily* GdiPlusFonts::family_of(const Gdiplus::Font* face) const {
  if (face == nullptr) {
    return nullptr;
  }
  for (const std::pair<const FaceKey, Face>& entry : faces_) {
    if (entry.second.font.get() == face) {
      return entry.second.family.get();
    }
  }
  return nullptr;
}

const GdiPlusFonts::EmbeddedFont* GdiPlusFonts::embedded_at(std::size_t index) const noexcept {
  return index < slots_.size() ? slots_[index] : nullptr;
}

Gdiplus::Font* GdiPlusFonts::font_for(const EmbeddedFont* embedded, std::wstring_view family,
                                      float size, int style) {
  const FaceKey key{embedded, std::wstring(family), size, style};
  const std::map<FaceKey, Face>::iterator known = faces_.find(key);
  if (known != faces_.end()) {
    return known->second.font.get();
  }

  Face face;
  const std::wstring name(family);
  if (embedded != nullptr) {
    // The document's own file, built from the family GDI+ made for *that* registration: two files
    // may report the same family name, and only the one the run names holds its glyphs. Its
    // metrics are the ones recorded with the file, because the collection's family cannot be
    // asked of the face again.
    face.font = std::make_unique<Gdiplus::Font>(name.c_str(), size, style, Gdiplus::UnitPixel,
                                                embedded->collection.get());
    if (face.font->GetLastStatus() != Gdiplus::Ok) {
      face.font.reset();
    } else if (embedded->em_height != 0) {
      face.family =
          std::make_unique<Gdiplus::FontFamily>(name.c_str(), embedded->collection.get());
      face.ascent_ratio =
          static_cast<float>(embedded->cell_ascent) / static_cast<float>(embedded->em_height);
    }
  }
  if (face.font == nullptr) {
    // The family is asked for on its own before a font is made of it: GDI+ hands out a font for a
    // family it does not have, silently drawn in a substitute, so a font's own status cannot tell a
    // face from a stand-in -- and a stand-in that answered for a run would make every family look
    // installed. A family the installed collection does not hold is not a face at all, and the chain
    // moves on.
    Gdiplus::FontFamily installed(name.c_str());
    if (!installed.IsAvailable()) {
      return nullptr;
    }
    const UINT16 em_units = installed.GetEmHeight(style);
    if (em_units == 0) {
      return nullptr;
    }
    face.font = std::make_unique<Gdiplus::Font>(name.c_str(), size, style, Gdiplus::UnitPixel);
    if (face.font->GetLastStatus() != Gdiplus::Ok) {
      return nullptr;
    }
    face.family = std::make_unique<Gdiplus::FontFamily>(name.c_str());
    face.ascent_ratio =
        static_cast<float>(installed.GetCellAscent(style)) / static_cast<float>(em_units);
  }
  Gdiplus::Font* const raw = face.font.get();
  faces_.emplace(key, std::move(face));
  return raw;
}

Gdiplus::Font* GdiPlusFonts::face_for(const GlyphRunItem& run, std::string_view text,
                                      bool* fell_back, bool glyphs_are_explicit,
                                      bool* exact_file) {
  if (fell_back != nullptr) {
    *fell_back = false;
  }
  if (exact_file != nullptr) {
    *exact_file = false;
  }
  if (text.empty() || !std::isfinite(run.size_dip) || !(run.size_dip > 0.0f)) {
    return nullptr;
  }
  const int style = (run.bold ? Gdiplus::FontStyleBold : 0) |
                    (run.italic ? Gdiplus::FontStyleItalic : 0);

  // The chain: the exact file the run names (when the document shipped one GDI+ and GDI can both
  // read), then an installed family of the name it wrote, then the fallbacks. A candidate that is
  // not there is not a candidate; one that is there but cannot map every character of the run is
  // passed over, because a face without the glyphs draws boxes where the text should be.
  //
  // The exact file is selected by display-list index, never by family: several subsets of one face
  // can share a name, and each holds only its own slice of the alphabet. A run whose file is not
  // usable therefore goes to the installed family and the chain -- another file with the same name
  // would draw blanks where its sibling has no outline.
  struct Candidate {
    const EmbeddedFont* embedded;
    std::wstring family;
    bool requested;  // the face the document asked for, so drawing with it is not a fallback
  };
  std::vector<Candidate> candidates;
  const bool names_a_file = run.embedded_font >= 0;
  if (names_a_file) {
    // A file the run names is usable here when GDI+ read it, which is the only thing a face is
    // built from. GDI's own registration is what the coverage test needs, not the face: a subset
    // that lost its `cmap` -- and so registered no GDI font -- can still be drawn by glyph index.
    if (const EmbeddedFont* const exact =
            embedded_at(static_cast<std::size_t>(run.embedded_font));
        exact != nullptr && !exact->resolved.empty() &&
        (exact->mem_handle != nullptr || glyphs_are_explicit)) {
      candidates.push_back(Candidate{exact, exact->resolved, true});
    }
  }
  const std::wstring requested = decode_run_text(run.font_family).text;
  if (!requested.empty()) {
    // With no embedded file named, the installed family of the written name is the document's own
    // request; with a file named but unusable, it is only a stand-in.
    candidates.push_back(Candidate{nullptr, requested, !names_a_file});
  }
  // A name that declares its style gets the installed stand-in for that style before the
  // generics: the chain below always opens with a sans face, which would set a Song title in a
  // Hei one.
  const std::string stand_in = ofd::render::style_stand_in(run.font_family);
  if (!stand_in.empty()) {
    candidates.push_back(Candidate{nullptr, decode_run_text(stand_in).text, false});
  }
  // 表 44's `FixedWidth` and `Serif` describe the shape of the face the document was written with:
  // a monospaced amount column kept in a proportional stand-in stops lining up.
  for (const std::string& substitute :
       ofd::render::style_substitutes(run.fixed_width, run.serif)) {
    candidates.push_back(Candidate{nullptr, decode_run_text(substitute).text, false});
  }
  for (const wchar_t* fallback : kFallbackFamilies) {
    candidates.push_back(Candidate{nullptr, fallback, false});
  }

  Gdiplus::Font* last = nullptr;
  for (const Candidate& candidate : candidates) {
    Gdiplus::Font* const face =
        font_for(candidate.embedded, candidate.family, run.size_dip, style);
    if (face == nullptr) {
      continue;
    }
    last = face;
    // Glyph indices need no character map: an explicit run is answered by its own file without
    // asking GDI whether the family can spell the text.
    const bool usable = candidate.embedded != nullptr && glyphs_are_explicit
                            ? true
                            : covers(candidate.family, text);
    if (usable) {
      if (exact_file != nullptr) {
        *exact_file = candidate.embedded != nullptr;
      }
      if (!candidate.requested) {
        if (fell_back != nullptr) {
          *fell_back = true;
        }
        ++degraded_count_;
      }
      return face;
    }
  }

  // Nothing maps every character of the run. The last face that exists draws what it can -- which is
  // still more than dropping the run, and the same answer the Direct2D renderer gives -- and the run
  // is counted, because the document asked for a font that cannot draw it.
  if (last != nullptr) {
    if (fell_back != nullptr) {
      *fell_back = true;
    }
    ++degraded_count_;
  }
  return last;
}

float GdiPlusFonts::ascent_dip(const Gdiplus::Font* face) const {
  if (face == nullptr) {
    return 0.0f;
  }
  for (const std::pair<const FaceKey, Face>& entry : faces_) {
    if (entry.second.font.get() == face) {
      return face->GetSize() * entry.second.ascent_ratio;
    }
  }
  return 0.0f;
}

bool GdiPlusFonts::covers(std::wstring_view family, std::string_view text) {
  const std::pair<std::wstring, std::string> key{std::wstring(family), std::string(text)};
  const std::map<std::pair<std::wstring, std::string>, bool>::iterator known = coverage_.find(key);
  if (known != coverage_.end()) {
    return known->second;
  }
  const bool answer = check_coverage(family, text);
  if (coverage_.size() < kMaxCoverageEntries) {
    coverage_.emplace(key, answer);
  }
  return answer;
}

bool GdiPlusFonts::check_coverage(std::wstring_view family, std::string_view text) {
  if (check_dc_ == nullptr) {
    check_dc_ = ::CreateCompatibleDC(nullptr);
    if (check_dc_ == nullptr) {
      // With no device context there is no way to ask, and the face the candidate names is a better
      // answer than moving down a chain on a question that could not be put.
      return true;
    }
  }
  const std::wstring name(family);
  const HFONT font =
      ::CreateFontW(-kCheckFontHeight, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                    OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                    DEFAULT_PITCH | FF_DONTCARE, name.c_str());
  if (font == nullptr) {
    return true;
  }
  const HGDIOBJ previous = ::SelectObject(check_dc_, font);
  bool covered = true;
  // The question is about the candidate's own face, which is why an embedded font is registered with
  // GDI as well as with the private collection: a family GDI cannot see is replaced by one it can,
  // and the glyphs it would then report are the substitute's. A family that only GDI+ holds never
  // reaches this call as a candidate of its own -- face_for() leaves it to the chain -- so what is
  // selected here is the face the candidate names.
  const RunText wide = decode_run_text(text);
  if (!wide.text.empty()) {
    std::vector<WORD> indices(wide.text.size(), 0);
    const int mapped = ::GetGlyphIndicesW(check_dc_, wide.text.c_str(),
                                          static_cast<int>(wide.text.size()), indices.data(),
                                          GGI_MARK_NONEXISTING_GLYPHS);
    if (mapped > 0) {
      covered = std::none_of(indices.begin(), indices.end(),
                             [](WORD index) { return index == kNoGlyph; });
    }
  }
  ::SelectObject(check_dc_, previous);
  ::DeleteObject(font);
  return covered;
}

void GdiPlusFonts::reset() {
  // The faces were made from the collection, so they go before it does; the byte copies are what the
  // collection read the fonts out of, so they go after it. GDI's own resource goes between the two:
  // it was made from the same bytes, and nothing may keep reading them once this returns.
  faces_.clear();
  coverage_.clear();
  for (const std::unique_ptr<EmbeddedFont>& held : embedded_fonts_) {
    if (held->mem_handle != nullptr) {
      ::RemoveFontMemResourceEx(held->mem_handle);
      held->mem_handle = nullptr;
    }
  }
  slots_.clear();
  embedded_fonts_.clear();
  degraded_count_ = 0;
}

}  // namespace ofd::render
