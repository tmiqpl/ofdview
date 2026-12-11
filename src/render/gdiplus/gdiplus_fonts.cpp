#include "render/gdiplus/gdiplus_fonts.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

#include "render/font_name.hpp"
#include "render/font_style.hpp"

namespace ofd::render {
namespace {

// The families tried when the one the document asked for cannot draw the character, in order. A
// document whose font went missing is far more likely to be Chinese than not, so the Chinese faces
// come first and a Latin face last, where something always answers. The chain is fixed rather than
// discovered: GDI+ has no system fallback service to ask, and a list this short is what the check
// below can walk per character without costing the frame.
constexpr const wchar_t* kFallbackFamilies[] = {L"Microsoft YaHei", L"SimSun", L"Segoe UI"};

// The height a face is selected at when GDI is asked about one of its glyphs. An outline, an
// advance and a character map do not depend on the height, so one height serves every size a page
// asks for and each answer is scaled out of it: large enough that a design unit is no longer lost
// to the integer a GDI metric is, and small enough that an outline's buffer stays modest.
constexpr int kMeasureHeight = 1024;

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

// Two family names spelled the same way but for case are one family, and a name written in Chinese
// is compared as written: the ordinal comparison is what a font table's own names are, not a
// locale's.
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

// A family name as UTF-16, which is what every GDI and GDI+ call takes. A name the document wrote
// in a script outside the basic plane is two units, like any other character of it.
std::wstring widen(std::string_view utf8) {
  std::wstring wide;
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
      wide.push_back(L'\uFFFD');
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
      wide.push_back(L'\uFFFD');
      ++i;
      continue;
    }
    i += extra + 1;
    if (code_point >= 0x10000) {
      code_point -= 0x10000;
      wide.push_back(static_cast<wchar_t>(0xD800 + (code_point >> 10)));
      wide.push_back(static_cast<wchar_t>(0xDC00 + (code_point & 0x3FF)));
    } else {
      wide.push_back(static_cast<wchar_t>(code_point));
    }
  }
  return wide;
}

// A family name as UTF-8, which is what a page reports and what a document writes.
std::string narrow(std::wstring_view wide) {
  std::string text;
  text.reserve(wide.size());
  for (std::size_t i = 0; i < wide.size(); ++i) {
    std::uint32_t code_point = static_cast<std::uint32_t>(wide[i]);
    if (code_point >= 0xD800 && code_point <= 0xDBFF && i + 1 < wide.size()) {
      const std::uint32_t low = static_cast<std::uint32_t>(wide[i + 1]);
      if (low >= 0xDC00 && low <= 0xDFFF) {
        code_point = 0x10000 + ((code_point - 0xD800) << 10) + (low - 0xDC00);
        ++i;
      }
    }
    if (code_point < 0x80) {
      text.push_back(static_cast<char>(code_point));
    } else if (code_point < 0x800) {
      text.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
      text.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    } else if (code_point < 0x10000) {
      text.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
      text.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
      text.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    } else {
      text.push_back(static_cast<char>(0xF0 | (code_point >> 18)));
      text.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
      text.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
      text.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    }
  }
  return text;
}

// The weight and slant a request asks a family for. GDI+ knows four faces of a family -- regular,
// bold, italic and bold italic -- so the document's 100..900 weight, which the layout has already
// folded into `bold`, is answered from that flag alone.
int style_of(const FontRequest& request) noexcept {
  return (request.bold ? Gdiplus::FontStyleBold : 0) |
         (request.italic ? Gdiplus::FontStyleItalic : 0);
}

// A `FIXED` as the value it stands for: a signed whole part and a fraction that follows its sign.
float fixed_to_float(const FIXED& value) noexcept {
  return static_cast<float>(value.value) + static_cast<float>(value.fract) / 65536.0f;
}

// One point of a glyph's outline in the em asked for, with the y axis turned the way a canvas
// draws: GDI writes an outline with y upward from the baseline, and a page has y downward.
struct OutlinePoint {
  float x{0};
  float y{0};
};

OutlinePoint point_of(const POINTFX& point, float scale) noexcept {
  return OutlinePoint{fixed_to_float(point.x) * scale, -fixed_to_float(point.y) * scale};
}

// The cubic that draws the same shape as the quadratic from `from` through `control` to `to`: its
// two control points are a third of the way along each of the quadratic's legs.
void add_quadratic(Path& out, const OutlinePoint& from, const OutlinePoint& control,
                   const OutlinePoint& to) {
  out.cubic_to(from.x + 2.0f / 3.0f * (control.x - from.x),
               from.y + 2.0f / 3.0f * (control.y - from.y),
               to.x + 2.0f / 3.0f * (control.x - to.x),
               to.y + 2.0f / 3.0f * (control.y - to.y), to.x, to.y);
}

// Appends the contours of a GGO_NATIVE buffer to `out`, every coordinate scaled from the height
// the face was measured at to the em the caller asked for, in the four record kinds a TrueType
// outline is written as. A quadratic spline is the one kind that needs converting: a canvas's Path
// carries cubics, and the quadratic's control point is a third of the way along each leg of the
// one that draws it. A contour is always closed, because a glyph's contour is.
void append_outline(const std::vector<std::byte>& buffer, float scale, Path& out) {
  const auto* const begin = reinterpret_cast<const std::byte*>(buffer.data());
  const std::byte* const end = begin + buffer.size();
  const std::byte* at = begin;
  while (at + sizeof(TTPOLYGONHEADER) <= end) {
    const auto* const header = reinterpret_cast<const TTPOLYGONHEADER*>(at);
    if (header->cb < sizeof(TTPOLYGONHEADER) || at + header->cb > end) {
      return;
    }
    const std::byte* const contour_end = at + header->cb;
    OutlinePoint current = point_of(header->pfxStart, scale);
    out.move_to(current.x, current.y);
    const std::byte* curve_at = at + sizeof(TTPOLYGONHEADER);
    while (curve_at + sizeof(TTPOLYCURVE) <= contour_end) {
      const auto* const curve = reinterpret_cast<const TTPOLYCURVE*>(curve_at);
      const std::size_t points = curve->cpfx;
      // A curve record is its two words and one point per coordinate: `TTPOLYCURVE` spells the
      // first of them inline, so the count is taken from the words rather than from `sizeof`.
      const std::size_t record = 2 * sizeof(WORD) + points * sizeof(POINTFX);
      if (points == 0 || curve_at + record > contour_end) {
        return;
      }
      if (curve->wType == TT_PRIM_LINE) {
        for (std::size_t point = 0; point < points; ++point) {
          current = point_of(curve->apfx[point], scale);
          out.line_to(current.x, current.y);
        }
      } else if (curve->wType == TT_PRIM_QSPLINE) {
        // A run of control points: every point but the last is an off-curve control, the point
        // after it an end, and consecutive controls imply the midpoint between them. The last
        // point of the run is an end of its own.
        for (std::size_t point = 0; point + 1 < points; ++point) {
          const OutlinePoint control = point_of(curve->apfx[point], scale);
          const OutlinePoint next = point_of(curve->apfx[point + 1], scale);
          const OutlinePoint to = point + 1 == points - 1
                                      ? next
                                      : OutlinePoint{(control.x + next.x) / 2.0f,
                                                     (control.y + next.y) / 2.0f};
          add_quadratic(out, current, control, to);
          current = to;
        }
      } else if (curve->wType == TT_PRIM_CSPLINE) {
        for (std::size_t point = 0; point + 3 <= points; point += 3) {
          const OutlinePoint control1 = point_of(curve->apfx[point], scale);
          const OutlinePoint control2 = point_of(curve->apfx[point + 1], scale);
          const OutlinePoint to = point_of(curve->apfx[point + 2], scale);
          out.cubic_to(control1.x, control1.y, control2.x, control2.y, to.x, to.y);
          current = to;
        }
      } else {
        return;
      }
      curve_at += record;
    }
    out.close();
    at = contour_end;
  }
}

// Whether GDI itself has the installed family `name`. A name it does not have is answered with a
// substitute, whose glyph indices, advances and outlines are not the document's -- so a measurement
// is only taken from a family GDI really holds. The name is matched against the font table, which
// is the only answer that survives localisation: GDI reports a family in the system's own language
// (微软雅黑 for Microsoft YaHei), and a face read back from the device context by name would refuse
// every one of them. An embedded file is not asked about here: its bytes are handed to GDI as a
// memory font, which the font table does not list, so the handle AddFontMemResourceEx answered (or
// refused to) is what says whether GDI has that face -- see GdiPlusFontLibrary::wrap.
int CALLBACK count_face(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM found) {
  *reinterpret_cast<int*>(found) = 1;
  return 0;  // one is the answer: the family is there, and nothing after it matters
}

bool gdi_has_family(HDC dc, const std::wstring& name) {
  if (dc == nullptr || name.empty() || name.size() >= LF_FACESIZE) {
    return false;
  }
  LOGFONTW request{};
  request.lfCharSet = DEFAULT_CHARSET;
  std::copy(name.begin(), name.end(), request.lfFaceName);
  request.lfFaceName[name.size()] = L'\0';
  int found = 0;
  ::EnumFontFamiliesExW(dc, &request, count_face, reinterpret_cast<LPARAM>(&found), 0);
  return found != 0;
}

// The GDI font that measures `name` at the one height every measurement is taken at, or null when
// there is no name: a face GDI has never been handed is one it answers about with a substitute.
HFONT make_measure_font(HDC dc, const std::wstring& name, int style) {
  if (dc == nullptr || name.empty()) {
    return nullptr;
  }
  LOGFONTW request{};
  request.lfHeight = -kMeasureHeight;
  request.lfWeight = (style & Gdiplus::FontStyleBold) != 0 ? FW_BOLD : FW_NORMAL;
  request.lfItalic = (style & Gdiplus::FontStyleItalic) != 0 ? TRUE : FALSE;
  request.lfCharSet = DEFAULT_CHARSET;
  request.lfOutPrecision = OUT_TT_PRECIS;
  request.lfClipPrecision = CLIP_DEFAULT_PRECIS;
  request.lfQuality = ANTIALIASED_QUALITY;
  request.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
  if (name.size() >= LF_FACESIZE) {
    return nullptr;
  }
  std::copy(name.begin(), name.end(), request.lfFaceName);
  request.lfFaceName[name.size()] = L'\0';
  const HFONT font = ::CreateFontIndirectW(&request);
  if (font == nullptr) {
    return nullptr;
  }
  return font;
}

}  // namespace

GdiPlusTypeface::GdiPlusTypeface(std::wstring name, std::string family,
                                 Gdiplus::PrivateFontCollection* collection, int style,
                                 HDC measure_dc, std::wstring measure_name)
    : measure_dc_(measure_dc), family_(std::move(family)), name_(std::move(name)),
      collection_(collection), style_(style) {
  // The family the face is drawn from: the registration an embedded file lives in, so its own
  // design is what is measured and drawn, or the installed family of that name.
  auto design = std::make_unique<Gdiplus::FontFamily>(name_.c_str(), collection_);
  if (design->GetLastStatus() == Gdiplus::Ok) {
    design_ = std::move(design);
  }
  measure_font_ = make_measure_font(measure_dc_, measure_name, style_);
}

GdiPlusTypeface::~GdiPlusTypeface() {
  // The fonts go before the family they were made from, and the GDI face is this class's own.
  fonts_.clear();
  if (measure_font_ != nullptr) {
    ::DeleteObject(measure_font_);
    measure_font_ = nullptr;
  }
}

float GdiPlusTypeface::ascent_ratio() const noexcept {
  if (design_ == nullptr) {
    return 0.0f;
  }
  const UINT16 em = design_->GetEmHeight(style_);
  return em == 0 ? 0.0f : static_cast<float>(design_->GetCellAscent(style_)) / em;
}

float GdiPlusTypeface::descent_ratio() const noexcept {
  if (design_ == nullptr) {
    return 0.0f;
  }
  const UINT16 em = design_->GetEmHeight(style_);
  return em == 0 ? 0.0f : static_cast<float>(design_->GetCellDescent(style_)) / em;
}

Gdiplus::Font* GdiPlusTypeface::font_at(float em_dip) const {
  if (!(em_dip > 0.0f) || name_.empty()) {
    return nullptr;
  }
  const std::map<float, std::unique_ptr<Gdiplus::Font>>::iterator known = fonts_.find(em_dip);
  if (known != fonts_.end()) {
    return known->second.get();
  }
  auto font = std::make_unique<Gdiplus::Font>(name_.c_str(), em_dip, style_, Gdiplus::UnitPixel,
                                              collection_);
  if (font->GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  Gdiplus::Font* const made = font.get();
  fonts_.emplace(em_dip, std::move(font));
  return made;
}

FontMetrics GdiPlusTypeface::metrics(float em_dip) const {
  FontMetrics answer;
  answer.em = em_dip;
  if (!(em_dip > 0.0f)) {
    return answer;
  }
  // Where the baseline sits inside the em, which is the face's own proportion and not the size
  // the caller asked for.
  answer.ascent = em_dip * ascent_ratio();
  answer.descent = em_dip * descent_ratio();
  return answer;
}

std::uint16_t GdiPlusTypeface::glyph_id(std::uint32_t codepoint) const {
  const std::map<std::uint32_t, std::uint16_t>::iterator known = glyphs_.find(codepoint);
  if (known != glyphs_.end()) {
    return known->second;
  }
  std::uint16_t answer = 0;
  // GDI's character map is asked in UTF-16, so a character outside the basic plane is the pair
  // that spells it there. One glyph index per code unit is written, and a pair GDI has a glyph
  // for answers both of its units with it; a unit it cannot map answers the notdef marker.
  wchar_t text[2] = {L'\0', L'\0'};
  int length = 0;
  if (codepoint >= 0x10000 && codepoint <= 0x10FFFF) {
    const std::uint32_t pair = codepoint - 0x10000;
    text[0] = static_cast<wchar_t>(0xD800 + (pair >> 10));
    text[1] = static_cast<wchar_t>(0xDC00 + (pair & 0x3FF));
    length = 2;
  } else if (codepoint <= 0xFFFF && (codepoint < 0xD800 || codepoint > 0xDFFF)) {
    text[0] = static_cast<wchar_t>(codepoint);
    length = 1;
  }
  if (measure_font_ != nullptr && measure_dc_ != nullptr && length > 0) {
    const HGDIOBJ previous = ::SelectObject(measure_dc_, measure_font_);
    WORD glyphs[2] = {kNoGlyph, kNoGlyph};
    const int mapped =
        ::GetGlyphIndicesW(measure_dc_, text, length, glyphs, GGI_MARK_NONEXISTING_GLYPHS);
    if (mapped > 0 && glyphs[0] != kNoGlyph &&
        (length == 1 || glyphs[1] == glyphs[0] || glyphs[1] == 0)) {
      answer = glyphs[0];
    }
    ::SelectObject(measure_dc_, previous);
  }
  glyphs_.emplace(codepoint, answer);
  return answer;
}

bool GdiPlusTypeface::has_glyph(std::uint32_t codepoint) const {
  return glyph_id(codepoint) != 0;
}

float GdiPlusTypeface::advance(float em_dip, std::uint16_t glyph) const {
  if (!(em_dip > 0.0f) || measure_font_ == nullptr || measure_dc_ == nullptr) {
    return 0.0f;
  }
  // GDI measures a glyph's advance from the outline it has for it: the cell increment is the
  // distance the pen moves, in the logical units the face was selected at, so it is scaled out of
  // that height into the em asked for. There is no call that takes a glyph index and a string's
  // width -- GetTextExtentPoint32W measures characters, which a Typeface is never asked about --
  // and the index is only read as one because GGO_GLYPH_INDEX says so: without it GDI takes the
  // number for a character code and answers about the wrong glyph entirely.
  const HGDIOBJ previous = ::SelectObject(measure_dc_, measure_font_);
  GLYPHMETRICS metrics{};
  MAT2 identity{};
  identity.eM11.value = 1;
  identity.eM22.value = 1;
  float advance = 0.0f;
  if (::GetGlyphOutlineW(measure_dc_, glyph, GGO_METRICS | GGO_GLYPH_INDEX, &metrics, 0, nullptr,
                         &identity) != GDI_ERROR) {
    advance = static_cast<float>(metrics.gmCellIncX) * (em_dip / static_cast<float>(kMeasureHeight));
  }
  ::SelectObject(measure_dc_, previous);
  return advance > 0.0f ? advance : 0.0f;
}

void GdiPlusTypeface::glyph_outline(float em_dip, std::uint16_t glyph, Path& out) const {
  if (!(em_dip > 0.0f) || measure_font_ == nullptr || measure_dc_ == nullptr) {
    return;
  }
  // The native outline, unhinted: a glyph is filled at whatever scale the page is being drawn at,
  // and a grid-fitted outline is fitted to one size and wrong at every other. GDI writes it in the
  // logical units the face was selected at, so it is scaled out of that height into the em.
  const float scale = em_dip / static_cast<float>(kMeasureHeight);
  const HGDIOBJ previous = ::SelectObject(measure_dc_, measure_font_);
  MAT2 identity{};
  identity.eM11.value = 1;
  identity.eM22.value = 1;
  GLYPHMETRICS metrics{};
  // GGO_GLYPH_INDEX is what makes the number an index rather than a character code; without it
  // GDI answers with the outline of whatever character that number spells.
  const DWORD format = GGO_NATIVE | GGO_GLYPH_INDEX | GGO_UNHINTED;
  std::vector<std::byte> buffer;
  const DWORD size =
      ::GetGlyphOutlineW(measure_dc_, glyph, format, &metrics, 0, nullptr, &identity);
  if (size != GDI_ERROR && size > 0) {
    buffer.resize(size);
    if (::GetGlyphOutlineW(measure_dc_, glyph, format, &metrics, size, buffer.data(), &identity) ==
        GDI_ERROR) {
      buffer.clear();
    }
  }
  if (buffer.empty()) {
    // Not every driver answers the unhinted form. The hinted one is the same outline fitted to a
    // height no page draws at, which is still a great deal better than no outline at all.
    const DWORD hinted = GGO_NATIVE | GGO_GLYPH_INDEX;
    const DWORD hinted_size =
        ::GetGlyphOutlineW(measure_dc_, glyph, hinted, &metrics, 0, nullptr, &identity);
    if (hinted_size != GDI_ERROR && hinted_size > 0) {
      buffer.resize(hinted_size);
      if (::GetGlyphOutlineW(measure_dc_, glyph, hinted, &metrics, hinted_size, buffer.data(),
                             &identity) == GDI_ERROR) {
        buffer.clear();
      }
    }
  }
  ::SelectObject(measure_dc_, previous);
  if (!buffer.empty()) {
    append_outline(buffer, scale, out);
  }
}

bool GdiPlusFontLibrary::FaceKey::operator<(const FaceKey& other) const {
  if (embedded != other.embedded) {
    return embedded < other.embedded;
  }
  if (name != other.name) {
    return name < other.name;
  }
  return style < other.style;
}

GdiPlusFontLibrary::GdiPlusFontLibrary() {
  // The one device context every glyph index, advance and outline is asked in. A GDI+ session
  // starts for the process in the backend, which is what an owner of this library is.
  measure_dc_ = ::CreateCompatibleDC(nullptr);
}

GdiPlusFontLibrary::~GdiPlusFontLibrary() {
  reset();
  if (measure_dc_ != nullptr) {
    ::DeleteDC(measure_dc_);
    measure_dc_ = nullptr;
  }
}

const GdiPlusFontLibrary::EmbeddedFont* GdiPlusFontLibrary::embedded_at(
    std::size_t index) const noexcept {
  return index < slots_.size() ? slots_[index] : nullptr;
}

const GdiPlusFontLibrary::EmbeddedFont* GdiPlusFontLibrary::embedded_named(
    std::string_view family) const noexcept {
  if (family.empty()) {
    return nullptr;
  }
  for (const std::unique_ptr<EmbeddedFont>& held : embedded_) {
    // A file GDI cannot read is one no glyph index, advance or outline of it can be asked for, so
    // it answers by name for nothing: every character a face maps would come out wrong.
    if (held->mem_handle != nullptr && equals_icase(held->requested, family)) {
      return held.get();
    }
  }
  return nullptr;
}

const Typeface* GdiPlusFontLibrary::wrap(const EmbeddedFont* embedded, std::wstring_view name,
                                         int style) const {
  if (name.empty()) {
    return nullptr;
  }
  const FaceKey key{embedded, std::wstring(name), style};
  const std::map<FaceKey, std::unique_ptr<GdiPlusTypeface>>::iterator known = faces_.find(key);
  if (known != faces_.end()) {
    return known->second.get();
  }
  // The name GDI knows this face by, which is not always the one GDI+ does: an embedded file is
  // registered with GDI under the family its own bytes carry, while GDI+ keeps one entry per file
  // for the whole process and so reports a renamed copy under the family the first file of those
  // bytes was registered by. A family name GDI was never handed is one it draws with a substitute,
  // whose glyphs are not the document's; an installed family is one the font table lists.
  const std::wstring measure_name =
      embedded != nullptr
          ? embedded->gdi_family
          : (gdi_has_family(measure_dc_, std::wstring(name)) ? std::wstring(name) : std::wstring());
  auto made = std::make_unique<GdiPlusTypeface>(std::wstring(name), narrow(name),
                                                embedded != nullptr ? embedded->collection.get()
                                                                    : nullptr,
                                                style, measure_dc_, measure_name);
  const Typeface* const answer = made.get();
  faces_.emplace(key, std::move(made));
  return answer;
}

const Typeface* GdiPlusFontLibrary::installed_face(std::wstring_view name, int style) const {
  if (name.empty()) {
    return nullptr;
  }
  // The family is asked for on its own before a face is made of it: GDI+ hands out a font for a
  // family it does not have, silently drawn in a substitute, so a font's own status cannot tell a
  // face from a stand-in -- and a stand-in that answered for a request would make every family
  // look installed.
  Gdiplus::FontFamily family(std::wstring(name).c_str());
  if (!family.IsAvailable() || family.GetEmHeight(style) == 0) {
    return nullptr;
  }
  return wrap(nullptr, name, style);
}

const Typeface* GdiPlusFontLibrary::from_memory(std::span<const std::byte> file,
                                                std::string_view name, std::size_t index) {
  if (index >= slots_.size()) {
    slots_.resize(index + 1, nullptr);
  }
  // The position stands for "the file this page offered here": a page that offers nothing at it
  // takes away whatever an earlier page bound there.
  slots_[index] = nullptr;
  if (name.empty() || file.empty() ||
      file.size() > static_cast<std::size_t>((std::numeric_limits<INT>::max)())) {
    return nullptr;
  }
  // Compare source bytes rather than size alone: equal-size subsets can differ in glyphs.
  for (const std::unique_ptr<EmbeddedFont>& held : embedded_) {
    const auto& source = held->source.empty() ? held->bytes : held->source;
    if (equals_icase(held->requested, name) &&
        std::equal(source.begin(), source.end(), file.begin(), file.end())) {
      slots_[index] = held.get();
      return embedded(index, FontRequest{});
    }
  }

  auto loaded = std::make_unique<EmbeddedFont>();
  loaded->requested = std::string(name);
  // A subset can be stripped of its `name` table as well as its `cmap`, and then no text engine
  // can look it up: `AddMemoryFont` answers Ok and adds no family, and every GDI+ text call needs
  // a family to build a `Font` from. GDI+ draws such a file by glyph index happily -- the outlines
  // are all a rasteriser wants -- so the family the document named is written into a copy of the
  // file, and the copy is the one both GDI+ and GDI are handed. A file that names itself is left
  // alone.
  const std::vector<std::byte> named = ofd::render::font_with_family_name(file, name);
  // Bytes that are no sfnt file at all -- a document's font damaged past recognition, or bytes
  // that were never one -- are refused here rather than left to GDI+ to judge. Handed garbage,
  // AddMemoryFont can answer Ok, and the collection then reports a family belonging to a file this
  // process registered earlier: the garbage becomes a face, and a run that names it is drawn with
  // another document's glyphs under a name it was never given. Neither a name to read nor a name to
  // write means the bytes cannot be read as a font; a subset that has merely lost its `name` table
  // is the case the copy exists for, and answers `named`.
  if (named.empty() && ofd::render::font_family_name(file).empty()) {
    // Refused, and recorded as decided: a damaged file is not offered again either, so the page
    // does not change its mind about it on the next paint.
    loaded->source.assign(file.begin(), file.end());
    embedded_.push_back(std::move(loaded));
    slots_[index] = embedded_.back().get();
    return nullptr;
  }
  if (!named.empty()) {
    loaded->source.assign(file.begin(), file.end());
    loaded->bytes = named;
  } else {
    loaded->bytes.assign(file.begin(), file.end());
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
  // The registration is recorded whether or not GDI+ took the file, and its story ends there: a
  // file refused after every attempt is not offered again, because a refusal that is retried on the
  // next frame can turn into an acceptance on it -- the same document then draws its text in a
  // substitute face for one frame and in its own face the next. The copy of the bytes has to stay
  // alive for as long as the collection that reads them, which is why it is recorded before
  // anything below can fail; a file that was refused records them too, so the next offer of it is
  // a no-op.
  EmbeddedFont* const held = loaded.get();
  embedded_.push_back(std::move(loaded));
  slots_[index] = held;
  if (held->collection == nullptr) {
    return nullptr;
  }
  // GDI gets the same pinned bytes as a memory font: the glyph index, the advance and the outline
  // are asked through GDI, and a font only the private collection holds is one GDI answers about
  // with a substitute -- whose glyphs would then be taken for the document's. A memory font wins
  // the name even against an installed family of the same name, which is the collision a
  // document's font normally causes. A file GDI will not take (a subset that lost its `cmap`, say)
  // leaves no handle, and no GDI query answers for it: the outlines it holds are still drawn, by
  // glyph index, from the collection GDI+ read it into.
  DWORD gdi_fonts = 0;
  HANDLE const mem_handle = ::AddFontMemResourceEx(
      held->bytes.data(), static_cast<DWORD>(held->bytes.size()), nullptr, &gdi_fonts);
  if (mem_handle != nullptr) {
    if (gdi_fonts > 0) {
      held->mem_handle = mem_handle;
      // The family GDI registered those bytes under is the one written inside them, which is how a
      // glyph index can be asked about the document's own face rather than about a substitute.
      held->gdi_family = widen(ofd::render::font_family_name(held->bytes));
      if (held->gdi_family.empty()) {
        // No family name could be read back out of the bytes; GDI's own registration would then be
        // a name this face cannot spell, so none is asked about.
        held->mem_handle = nullptr;
        ::RemoveFontMemResourceEx(mem_handle);
      }
    } else {
      ::RemoveFontMemResourceEx(mem_handle);
    }
  }
  if (after <= 0) {
    // The file loaded but added no family -- a file whose names are all broken. There is nothing
    // to look up.
    return nullptr;
  }

  // The family the file itself carries, which is the name GDI+ resolves it by. A document names its
  // font with the name the font has in its own table, but nothing stops it from writing another, so
  // `requested` is what a run asks for and `resolved` is what answers.
  std::vector<Gdiplus::FontFamily> families(static_cast<std::size_t>(after));
  INT found = 0;
  if (held->collection->GetFamilies(after, families.data(), &found) != Gdiplus::Ok || found <= 0) {
    return nullptr;
  }
  WCHAR name_buffer[LF_FACESIZE]{};
  if (families.front().GetFamilyName(name_buffer) != Gdiplus::Ok) {
    return nullptr;
  }
  held->resolved = name_buffer;
  return embedded(index, FontRequest{});
}

const Typeface* GdiPlusFontLibrary::embedded(std::size_t index,
                                            const FontRequest& request) const {
  const EmbeddedFont* const file = embedded_at(index);
  if (file == nullptr || file->collection == nullptr || file->resolved.empty()) {
    return nullptr;
  }
  // The file's own collection is asked for the run's style, so a subset that ships only the
  // upright face is still drawn slanted through GDI+'s simulation.
  return wrap(file, file->resolved, style_of(request));
}

const Typeface* GdiPlusFontLibrary::match(const FontRequest& request) {
  if (request.family.empty()) {
    return nullptr;
  }
  const int style = style_of(request);
  // The file the document embedded under this name comes first: a document that ships its own
  // face means that one, however the machine is stocked.
  if (const EmbeddedFont* const embedded_file = embedded_named(request.family)) {
    return wrap(embedded_file, embedded_file->resolved, style);
  }
  // The installed families in the order they are tried: the one the document named, the one that
  // stands in for the style its name declares, then the shape 表 44's `FixedWidth`/`Serif` describe.
  for (const std::string& candidate :
       ofd::render::style_candidates(request.family, request.fixed_width, request.serif)) {
    if (const Typeface* const face = installed_face(widen(candidate), style)) {
      return face;
    }
  }
  // Nothing this machine has answers the name, and nothing stands in for the style it declares:
  // the caller decides what a run written in it falls back to.
  return nullptr;
}

const Typeface* GdiPlusFontLibrary::fallback_for(std::uint32_t codepoint,
                                                 const FontRequest& request) {
  const int style = style_of(request);
  // The chain the old store walked per run, walked now per character: the candidates the style and
  // shape name, and then the fixed list that ends where something always answers.
  std::vector<std::wstring> candidates;
  for (const std::string& candidate :
       ofd::render::style_candidates(request.family, request.fixed_width, request.serif)) {
    candidates.push_back(widen(candidate));
  }
  for (const wchar_t* fallback : kFallbackFamilies) {
    candidates.emplace_back(fallback);
  }
  for (const std::wstring& family : candidates) {
    const Typeface* const face = installed_face(family, style);
    if (face != nullptr && face->has_glyph(codepoint)) {
      return face;
    }
  }
  return nullptr;
}

FontLibrary::Fallback GdiPlusFontLibrary::fallback_with_scale(std::uint32_t codepoint,
                                                               const FontRequest& request) {
  const Typeface* face = fallback_for(codepoint, request);
  if (face == nullptr) return {};
  const Typeface* reference = match(request);
  if (reference == nullptr || reference == face) return {face, 1.0f};
  // GDI+ supplies no fallback scale. Match the baseline-to-top height of the original face.
  const float original = reference->metrics(1.0f).ascent;
  const float replacement = face->metrics(1.0f).ascent;
  const float scale = (original > 0.0f && replacement > 0.0f) ? original / replacement : 1.0f;
  return {face, std::isfinite(scale) ? std::clamp(scale, 0.5f, 2.0f) : 1.0f};
}

void GdiPlusFontLibrary::reset() {
  // The faces were made from the collections, so they go before them; the byte copies are what the
  // collections read the fonts out of, so they go after that. GDI's own resource goes in between:
  // it was made from the same bytes, and nothing may keep reading them once this returns.
  faces_.clear();
  for (const std::unique_ptr<EmbeddedFont>& held : embedded_) {
    if (held->mem_handle != nullptr) {
      ::RemoveFontMemResourceEx(held->mem_handle);
      held->mem_handle = nullptr;
    }
  }
  slots_.clear();
  embedded_.clear();
}

}  // namespace ofd::render
