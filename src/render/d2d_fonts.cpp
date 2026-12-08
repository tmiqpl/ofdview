#include "render/d2d_fonts.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <utility>

#include "render/font_style.hpp"
#include "render/system_module.hpp"
#include "render/render_error.hpp"

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

float units_per_em(const DWRITE_FONT_METRICS& metrics) noexcept {
  return metrics.designUnitsPerEm > 0 ? static_cast<float>(metrics.designUnitsPerEm) : 0.0f;
}

// One measurement in the em asked for, from a length in the face's design units.
float scale_to_em(float design_units, float units, float em_dip) noexcept {
  return units > 0.0f ? design_units * (em_dip / units) : 0.0f;
}

// A geometry sink that appends a glyph's outline to a render::Path rather than to a Direct2D
// geometry: a glyph outline is asked for as figures, and a Path is what a canvas is handed.
class PathSink final : public ID2D1SimplifiedGeometrySink {
 public:
  explicit PathSink(Path& out) noexcept : out_(out) {}
  PathSink(const PathSink&) = delete;
  PathSink& operator=(const PathSink&) = delete;

  // The fill rule travels with the Path and is the caller's, not this outline's: a glyph's contours
  // are filled as the union the face drew them as, which is the Path's own default.
  void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
  void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
  void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F point, D2D1_FIGURE_BEGIN) override {
    out_.move_to(point.x, point.y);
  }
  void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* points, UINT32 count) override {
    for (UINT32 index = 0; index < count; ++index) {
      out_.line_to(points[index].x, points[index].y);
    }
  }
  void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* beziers, UINT32 count) override {
    for (UINT32 index = 0; index < count; ++index) {
      const D2D1_BEZIER_SEGMENT& segment = beziers[index];
      out_.cubic_to(segment.point1.x, segment.point1.y, segment.point2.x, segment.point2.y,
                    segment.point3.x, segment.point3.y);
    }
  }
  void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END end) override {
    if (end == D2D1_FIGURE_END_CLOSED) {
      out_.close();
    }
  }
  HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (out == nullptr) {
      return E_POINTER;
    }
    if (iid == __uuidof(IUnknown) || iid == __uuidof(ID2D1SimplifiedGeometrySink)) {
      *out = static_cast<ID2D1SimplifiedGeometrySink*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG left = --references_;
    if (left == 0) {
      delete this;
    }
    return left;
  }

 private:
  ~PathSink() = default;

  Path& out_;
  ULONG references_{1};
};

[[noreturn]] void throw_hresult(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  throw RenderError(std::string(what) + " failed (HRESULT " + code + ')');
}

void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    throw_hresult(what, hr);
  }
}

std::string narrow(const std::wstring& wide) {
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

bool equals_icase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    const unsigned char left = static_cast<unsigned char>(a[i]);
    const unsigned char right = static_cast<unsigned char>(b[i]);
    const unsigned char lower_left = left >= 'A' && left <= 'Z' ? left + 32 : left;
    const unsigned char lower_right = right >= 'A' && right <= 'Z' ? right + 32 : right;
    if (lower_left != lower_right) {
      return false;
    }
  }
  return true;
}

// A font family name is ASCII in almost every document, but nothing stops a package from
// writing a Chinese one, so the conversion goes through UTF-8 rather than being assumed to
// be Latin-1.
std::wstring widen(std::string_view text) {
  std::wstring wide;
  const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
  std::size_t i = 0;
  while (i < text.size()) {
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
    bool valid = i + extra < text.size();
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

// The text-analysis source the fallback chain wants: it hands out the whole text as one block, so
// positions are plain offsets into it.
class TextSource final : public IDWriteTextAnalysisSource {
 public:
  explicit TextSource(const std::wstring& text) : text_(text) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
    if (object == nullptr) {
      return E_POINTER;
    }
    if (riid == __uuidof(IDWriteTextAnalysisSource) || riid == __uuidof(IUnknown)) {
      *object = static_cast<IDWriteTextAnalysisSource*>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG references = --references_;
    if (references == 0) {
      delete this;
    }
    return references;
  }

  HRESULT STDMETHODCALLTYPE GetTextAtPosition(UINT32 text_position, const WCHAR** text_string,
                                              UINT32* text_length) override {
    if (text_position >= text_.size()) {
      *text_string = nullptr;
      *text_length = 0;
      return S_OK;
    }
    *text_string = text_.c_str() + text_position;
    *text_length = static_cast<UINT32>(text_.size() - text_position);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetTextBeforePosition(UINT32 text_position,
                                                  const WCHAR** text_string,
                                                  UINT32* text_length) override {
    if (text_position == 0 || text_position > text_.size()) {
      *text_string = nullptr;
      *text_length = 0;
      return S_OK;
    }
    *text_string = text_.c_str();
    *text_length = text_position;
    return S_OK;
  }
  DWRITE_READING_DIRECTION STDMETHODCALLTYPE GetParagraphReadingDirection() override {
    return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
  }
  HRESULT STDMETHODCALLTYPE GetLocaleName(UINT32 text_position, UINT32* text_length,
                                          const WCHAR** locale_name) override {
    if (text_position >= text_.size()) {
      *text_length = 0;
      *locale_name = nullptr;
      return S_OK;
    }
    // A fixed locale keeps a glyph's shape from depending on the machine's settings.
    *text_length = static_cast<UINT32>(text_.size() - text_position);
    *locale_name = L"en-us";
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetNumberSubstitution(
      UINT32 text_position, UINT32* text_length,
      IDWriteNumberSubstitution** number_substitution) override {
    if (number_substitution != nullptr) {
      *number_substitution = nullptr;
    }
    *text_length = text_position >= text_.size()
                       ? 0u
                       : static_cast<UINT32>(text_.size() - text_position);
    return S_OK;
  }

 private:
  ~TextSource() = default;

  std::atomic<ULONG> references_{1};
  const std::wstring& text_;
};

// The family name a font family reports, preferred in the UI locale's spelling and in the
// first spelling the font carries when it has none.
std::string family_name_of(IDWriteFontFamily* family) {
  ComPtr<IDWriteLocalizedStrings> names;
  if (family == nullptr || FAILED(family->GetFamilyNames(names.GetAddressOf()))) {
    return {};
  }
  if (names->GetCount() == 0) {
    return {};
  }
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (FAILED(names->FindLocaleName(L"en-us", &index, &exists)) || !exists) {
    index = 0;
  }
  UINT32 length = 0;
  if (FAILED(names->GetStringLength(index, &length))) {
    return {};
  }
  std::wstring wide(length + 1, L'\0');
  if (FAILED(names->GetString(index, wide.data(), length + 1))) {
    return {};
  }
  wide.resize(length);
  return narrow(wide);
}

bool family_in(IDWriteFontCollection* collection, std::string_view family) {
  if (collection == nullptr || family.empty()) {
    return false;
  }
  const std::wstring wide = widen(family);
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (FAILED(collection->FindFamilyName(wide.c_str(), &index, &exists))) {
    return false;
  }
  return exists != FALSE;
}

// The face `collection` holds under `family`, in the weight and slant the run asks for. A
// missing family yields null rather than an exception: every caller has a fallback.
ComPtr<IDWriteFontFace> find_face(IDWriteFontCollection* collection, std::string_view family,
                                  int weight, bool italic) {
  if (collection == nullptr || family.empty()) {
    return nullptr;
  }
  const std::wstring wide = widen(family);
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (FAILED(collection->FindFamilyName(wide.c_str(), &index, &exists)) || !exists) {
    return nullptr;
  }
  ComPtr<IDWriteFontFamily> font_family;
  if (FAILED(collection->GetFontFamily(index, font_family.GetAddressOf()))) {
    return nullptr;
  }
  ComPtr<IDWriteFont> font;
  // 表 45's `Weight` is the range DirectWrite itself offers, so it is handed on as written: the
  // family answers with the nearest face it has, which is its Light one for a 300 and its Black one
  // for a 900 rather than the regular face in both cases.
  if (FAILED(font_family->GetFirstMatchingFont(
          static_cast<DWRITE_FONT_WEIGHT>(weight), DWRITE_FONT_STRETCH_NORMAL,
          italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, font.GetAddressOf()))) {
    return nullptr;
  }
  ComPtr<IDWriteFontFace> face;
  if (FAILED(font->CreateFontFace(face.GetAddressOf()))) {
    return nullptr;
  }
  return face;
}

}  // namespace

// The DirectWrite plumbing behind D2dFontLibrary: the factory, the in-memory loader and the
// embedded files registered on it, the system collection and the fallback chain. It is declared
// here rather than in the header so a canvas sees only the questions fonts.hpp asks, and it is
// held for the life of the library so an embedded font survives a lost render target.
class D2dFontLibrary::Provider {
 public:
  // Throws RenderError when DirectWrite cannot be created. The provider is the DirectWrite factory
  // and the fonts registered on it, and nothing else: a face it hands back draws on any render
  // target, so a rebuilt window surface keeps the fonts it already registered.
  Provider();
  // Unregisters the in-memory font file loader every embedded font hangs off. Collections created
  // by this provider must not outlive it.
  ~Provider();

  Provider(const Provider&) = delete;
  Provider& operator=(const Provider&) = delete;

  // One face, with the family name it reports. A null face means there is none.
  struct NamedFace {
    ComPtr<IDWriteFontFace> face;
    // The name the face itself reports, which is what the collection -- not the document -- knows it
    // by: a file's own name rather than the name the document registered it under, and the requested
    // name when the file carries none at all (a nameless subset).
    std::string family;
  };

  // Registers `ttf` under `family_name`, the name the document asked for, at the display list's
  // position `index`. Registering a family already registered under the same name and file size is
  // a no-op. Never throws for bad font data.
  void add_embedded_font(std::string family_name, std::span<const std::byte> ttf,
                         std::size_t index);

  // The face `family` names at `weight` and `italic`: an embedded file of that name first, then an
  // installed family, then the installed family that stands in for the style the document's name
  // declares or the shape the resource asks for. A null face means none of them is there.
  NamedFace named_face(std::string_view family, int weight, bool italic, bool fixed_width,
                       bool serif) const;

  // The face of the embedded file the display list lists at `index`, in the style `request`
  // asks for, or a null face when this provider refused that file or was never offered it.
  NamedFace embedded_face(std::size_t index, const FontRequest& request) const;

  // The installed face the system fallback chain offers for `codepoint` when the family a run names
  // cannot draw it, or a null face when no installed font claims it.
  NamedFace fallback_face(std::uint32_t codepoint, std::string_view family, bool bold,
                          bool italic) const;

  // Drops every embedded font and every refusal remembered for the last document, keeping the
  // DirectWrite factory and the system collection.
  void reset_embedded_fonts();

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
    ComPtr<IDWriteFontCollection1> collection;
    // The face built straight from the file, when DirectWrite could make one. A subset can be
    // stripped of its `name` table as well as its `cmap`, and then the collection holds a family
    // with no name for `FindFamilyName` to find: the glyph path asks the file for its face instead,
    // because a glyph index addresses the file and needs nothing named.
    ComPtr<IDWriteFontFace> face;
  };

  struct FallbackFont {
    ComPtr<IDWriteFontFace> face;
    std::string family;
  };

  // The embedded font registered under `family`, or null when none is.
  const LoadedFont* loaded_font_for(std::string_view family) const noexcept;

  // The font registered for display-list index `index`, or null when that file was refused.
  const LoadedFont* loaded_font_at(std::size_t index) const noexcept;

  // The registration work behind add_embedded_font(): the slot in `embedded_`, or -1.
  int load_embedded(std::string family_name, std::span<const std::byte> ttf);

  // Remembers a font that could not be used, so the same one is neither parsed nor counted again on
  // the next draw.
  void reject(std::string_view family_name, std::size_t byte_size);

  // The first font the system fallback chain offers for `text`, starting from `base_family`. Its
  // face is null when no installed font claims the text.
  FallbackFont fallback_font(const std::wstring& text, std::string_view base_family,
                             IDWriteFontCollection* base_collection, bool bold,
                             bool italic) const;

  ComPtr<IDWriteFactory5> factory_;
  ComPtr<IDWriteInMemoryFontFileLoader> loader_;
  ComPtr<IDWriteFontCollection> system_;
  ComPtr<IDWriteFontFallback> fallback_;
  std::vector<LoadedFont> embedded_;
  // Per display-list index, the slot in `embedded_` that file registered as, or -1 when it was
  // refused. A run whose file is -1 here must not be answered by another file of its family.
  std::vector<int> embedded_slots_;
  std::vector<RejectedFont> rejected_;
};

D2dFontLibrary::Provider::Provider() {
  // A shared factory is the process-wide one, so every view's provider sees the same system
  // font collection and the same registered loaders. DirectWrite is resolved at run time rather
  // than linked: a host that paints through GDI+ never maps the text engine it does not use.
  using CreateFactoryFn = HRESULT(STDMETHODCALLTYPE*)(DWRITE_FACTORY_TYPE factory_type, REFIID iid,
                                                      IUnknown** factory);
  const auto create_factory = reinterpret_cast<CreateFactoryFn>(
      system_proc(L"DWrite.dll", "DWriteCreateFactory"));
  if (create_factory == nullptr) {
    throw SystemLibraryMissing("DirectWrite is not available (DWrite.dll could not be loaded)");
  }
  check(create_factory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory5),
                       reinterpret_cast<IUnknown**>(factory_.GetAddressOf())),
        "DWriteCreateFactory");
  check(factory_->GetSystemFontCollection(system_.GetAddressOf(), TRUE),
        "IDWriteFactory::GetSystemFontCollection");

  ComPtr<IDWriteFactory2> factory2;
  check(factory_.As(&factory2), "IDWriteFactory5 as IDWriteFactory2");
  check(factory2->GetSystemFontFallback(fallback_.GetAddressOf()),
        "IDWriteFactory2::GetSystemFontFallback");

  check(factory_->CreateInMemoryFontFileLoader(loader_.GetAddressOf()),
        "IDWriteFactory5::CreateInMemoryFontFileLoader");
  // The loader has to be registered with the factory: the font collection resolves its file
  // references by reaching back into the registry, not through the font set that named them.
  check(factory_->RegisterFontFileLoader(loader_.Get()), "IDWriteFactory::RegisterFontFileLoader");
}

D2dFontLibrary::Provider::~Provider() {
  // A collection's font-file references stay valid only while the loader that served them is
  // registered, so everything built on top of the loader is released before it goes away.
  embedded_.clear();
  fallback_.Reset();
  system_.Reset();
  if (factory_ != nullptr && loader_ != nullptr) {
    factory_->UnregisterFontFileLoader(loader_.Get());
  }
}

void D2dFontLibrary::Provider::reject(std::string_view family_name, std::size_t byte_size) {
  // One string per distinct font the document gets wrong -- a handful in a real document, and
  // the list is a diagnosis of the document, not of how often it was painted.
  rejected_.push_back(RejectedFont{std::string(family_name), byte_size});
}

void D2dFontLibrary::Provider::add_embedded_font(std::string family_name,
                                                 std::span<const std::byte> ttf,
                                                 std::size_t index) {
  const int slot = load_embedded(std::move(family_name), ttf);
  // The slot is what a run's `embedded_font` names: the display list lists its files in order and
  // the library offers them in that order, so index i here is index i there. A file this provider
  // refused keeps its slot as -1, which is what stops a run written with it from being drawn with
  // a *different* file that happens to share its family name.
  if (index >= embedded_slots_.size()) {
    embedded_slots_.resize(index + 1, -1);
  }
  embedded_slots_[index] = slot;
}

int D2dFontLibrary::Provider::load_embedded(std::string family_name,
                                            std::span<const std::byte> ttf) {
  // A library hands a page's fonts over on every draw, so one this provider has already refused
  // is refused from memory: re-parsing a corrupt font every frame would cost more than the
  // drawing.
  for (const RejectedFont& rejected : rejected_) {
    if (rejected.byte_size == ttf.size() && equals_icase(rejected.requested, family_name)) {
      return -1;
    }
  }

  // Every way this can go wrong ends the same way: the font is remembered and dropped, so a run
  // that names it falls through to the system chain and the page still draws.
  if (family_name.empty() || ttf.empty() || ttf.size() > (std::numeric_limits<UINT32>::max)() ||
      factory_ == nullptr || loader_ == nullptr) {
    reject(family_name, ttf.size());
    return -1;
  }

  // A library hands a page's fonts over on every draw, so the same font offered again has to
  // be free: the name and the file size identify it, and neither costs a read of the bytes.
  // Two different files sharing a family name and a size would be taken for one another;
  // that is the price of not re-parsing megabytes per frame.
  const auto known = std::find_if(
      embedded_.begin(), embedded_.end(), [&](const LoadedFont& loaded) {
        return loaded.byte_size == ttf.size() && equals_icase(loaded.requested, family_name);
      });
  if (known != embedded_.end()) {
    return static_cast<int>(known - embedded_.begin());
  }

  ComPtr<IDWriteFontFile> file;
  if (FAILED(loader_->CreateInMemoryFontFileReference(
          factory_.Get(), ttf.data(), static_cast<UINT32>(ttf.size()), nullptr,
          file.GetAddressOf()))) {
    reject(family_name, ttf.size());
    return -1;
  }

  // One collection per embedded font: a document's fonts are looked up by family name, and a
  // single-font set makes that lookup exact.
  ComPtr<IDWriteFontSetBuilder1> builder;
  if (FAILED(factory_->CreateFontSetBuilder(builder.GetAddressOf())) ||
      FAILED(builder->AddFontFile(file.Get()))) {
    reject(family_name, ttf.size());
    return -1;
  }
  ComPtr<IDWriteFontSet> set;
  if (FAILED(builder->CreateFontSet(set.GetAddressOf()))) {
    reject(family_name, ttf.size());
    return -1;
  }
  ComPtr<IDWriteFontCollection1> collection;
  if (FAILED(factory_->CreateFontCollectionFromFontSet(set.Get(), collection.GetAddressOf())) ||
      collection->GetFontFamilyCount() == 0) {
    reject(family_name, ttf.size());
    return -1;
  }

  ComPtr<IDWriteFontFamily> family;
  ComPtr<IDWriteFont> font;
  ComPtr<IDWriteFontFace> face;
  if (FAILED(collection->GetFontFamily(0, family.GetAddressOf())) ||
      FAILED(family->GetFont(0, font.GetAddressOf())) ||
      FAILED(font->CreateFontFace(face.GetAddressOf()))) {
    reject(family_name, ttf.size());
    return -1;
  }

  // A subset that lost its `cmap` table still loads -- DirectWrite only refuses a font whose
  // tables are malformed -- but without a character map every character maps to .notdef, so the
  // font cannot answer for characters. It is registered all the same: a run that names its glyph
  // indices through `CGTransform` draws exactly as the document wrote it, and that is the only
  // way such a subset can be shown at all. `has_cmap` keeps it out of the by-name lookups, so a
  // run that has to map characters still falls back to a system face rather than to boxes.
  const void* cmap = nullptr;
  UINT32 cmap_size = 0;
  void* table_context = nullptr;
  BOOL has_cmap = FALSE;
  const HRESULT cmap_hr =
      face->TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG('c', 'm', 'a', 'p'), &cmap, &cmap_size,
                            &table_context, &has_cmap);
  if (table_context != nullptr) {
    face->ReleaseFontTable(table_context);
  }
  const bool maps_characters = SUCCEEDED(cmap_hr) && has_cmap != FALSE;

  // The face comes from the file as well as from the collection: a subset can be stripped of its
  // `name` table, and then the collection holds a family that `FindFamilyName` can never find. The
  // glyph path -- the only way such a file draws at all -- needs the face itself, and a face
  // reference names a file and a face index, so no family and no name is involved.
  ComPtr<IDWriteFontFace> own_face;
  ComPtr<IDWriteFactory3> factory3;
  if (SUCCEEDED(factory_.As(&factory3))) {
    ComPtr<IDWriteFontFaceReference> reference;
    if (SUCCEEDED(factory3->CreateFontFaceReference(file.Get(), 0, DWRITE_FONT_SIMULATIONS_NONE,
                                                    reference.GetAddressOf()))) {
      // The reference hands back the face by its own interface; the drawing side asks for the one
      // a render target takes.
      ComPtr<IDWriteFontFace3> made;
      if (SUCCEEDED(reference->CreateFontFace(made.GetAddressOf())) && made != nullptr) {
        made.As(&own_face);
      }
    }
  }

  LoadedFont loaded;
  loaded.requested = std::move(family_name);
  loaded.family = family_name_of(family.Get());
  if (loaded.family.empty()) {
    loaded.family = loaded.requested;
  }
  loaded.byte_size = ttf.size();
  loaded.has_cmap = maps_characters;
  loaded.collection = std::move(collection);
  loaded.face = std::move(own_face);
  embedded_.push_back(std::move(loaded));
  return static_cast<int>(embedded_.size()) - 1;
}

const D2dFontLibrary::Provider::LoadedFont* D2dFontLibrary::Provider::loaded_font_at(
    std::size_t index) const noexcept {
  if (index >= embedded_slots_.size()) {
    return nullptr;
  }
  const int slot = embedded_slots_[index];
  if (slot < 0 || static_cast<std::size_t>(slot) >= embedded_.size()) {
    return nullptr;
  }
  return &embedded_[static_cast<std::size_t>(slot)];
}

const D2dFontLibrary::Provider::LoadedFont* D2dFontLibrary::Provider::loaded_font_for(
    std::string_view family) const noexcept {
  for (const LoadedFont& loaded : embedded_) {
    // A file that cannot map characters answers no by-name lookup: it would draw boxes for every
    // run that asked it as a family. Only the exact-file path (`loaded_font_at`) may hand it out,
    // and only to a run that carries the glyphs themselves.
    if (!loaded.has_cmap) {
      continue;
    }
    // The document asks for the name it wrote; the collection knows the font by the name the
    // font itself carries. Either spelling finds it.
    if (equals_icase(loaded.requested, family) || equals_icase(loaded.family, family)) {
      return &loaded;
    }
  }
  return nullptr;
}

D2dFontLibrary::Provider::NamedFace D2dFontLibrary::Provider::named_face(
    std::string_view family, int weight, bool italic, bool fixed_width, bool serif) const {
  NamedFace answer;
  if (family.empty()) {
    return answer;
  }
  // The file the document embedded under this name comes first.
  if (const LoadedFont* loaded = loaded_font_for(family)) {
    answer.face = find_face(loaded->collection.Get(), loaded->family, weight, italic);
    // A subset can be stripped of its `name` table, and then no collection lookup finds it: the face
    // built straight from the file is the one its glyph indices address.
    if (answer.face == nullptr) {
      answer.face = loaded->face;
    }
    if (answer.face != nullptr) {
      answer.family = loaded->family;
    }
    return answer;
  }
  // The installed family the document named.
  const std::string requested(family);
  if (family_in(system_.Get(), requested)) {
    answer.face = find_face(system_.Get(), requested, weight, italic);
    if (answer.face != nullptr) {
      answer.family = requested;
    }
    return answer;
  }
  // A name that declares its style -- a Song face is a serif, a Hei a sans -- gets the installed
  // stand-in for that style first, and then the shape 表 44's `FixedWidth`/`Serif` describe.
  const std::string stand_in = style_stand_in(requested);
  if (!stand_in.empty() && family_in(system_.Get(), stand_in)) {
    answer.face = find_face(system_.Get(), stand_in, weight, italic);
    if (answer.face != nullptr) {
      answer.family = stand_in;
    }
    return answer;
  }
  for (const std::string& substitute : style_substitutes(fixed_width, serif)) {
    if (family_in(system_.Get(), substitute)) {
      answer.face = find_face(system_.Get(), substitute, weight, italic);
      if (answer.face != nullptr) {
        answer.family = substitute;
      }
      return answer;
    }
  }
  // Nothing this machine has answers the name, and nothing stands in for the style it declares: the
  // caller decides what a run written in it falls back to.
  return answer;
}

D2dFontLibrary::Provider::NamedFace D2dFontLibrary::Provider::embedded_face(
    std::size_t index, const FontRequest& request) const {
  NamedFace answer;
  const LoadedFont* loaded = loaded_font_at(index);
  if (loaded == nullptr) {
    return answer;
  }
  answer.family = loaded->family;
  // The file's own collection is asked for the run's style, so a subset that ships only the upright
  // face still draws slanted through DirectWrite's simulation -- the answer the old provider gave an
  // exact file. A subset stripped of its `name` table cannot be found by name, and its own face is
  // the only reference it has; that face is upright, but it is the file the run wrote.
  answer.face = find_face(loaded->collection.Get(), loaded->family, request.weight, request.italic);
  if (answer.face == nullptr) {
    answer.face = loaded->face;
  }
  // Nothing named answered: the first face of the collection the file was loaded into.
  if (answer.face == nullptr) {
    ComPtr<IDWriteFontFamily> family;
    ComPtr<IDWriteFont> font;
    if (loaded->collection != nullptr &&
        SUCCEEDED(loaded->collection->GetFontFamily(0, family.GetAddressOf())) &&
        SUCCEEDED(family->GetFont(0, font.GetAddressOf()))) {
      static_cast<void>(font->CreateFontFace(answer.face.GetAddressOf()));
    }
  }
  return answer;
}

D2dFontLibrary::Provider::NamedFace D2dFontLibrary::Provider::fallback_face(
    std::uint32_t codepoint, std::string_view family, bool bold, bool italic) const {
  NamedFace answer;
  // The chain maps a text, not a code point: one character is a text of one or two UTF-16 units,
  // because a character outside the basic plane is a surrogate pair.
  std::wstring text;
  if (codepoint >= 0x10000 && codepoint <= 0x10FFFF) {
    const std::uint32_t pair = codepoint - 0x10000;
    text.push_back(static_cast<wchar_t>(0xD800 + (pair >> 10)));
    text.push_back(static_cast<wchar_t>(0xDC00 + (pair & 0x3FF)));
  } else if (codepoint <= 0xFFFF) {
    text.push_back(static_cast<wchar_t>(codepoint));
  } else {
    return answer;
  }
  const FallbackFont mapped = fallback_font(text, family, system_.Get(), bold, italic);
  answer.face = mapped.face;
  answer.family = mapped.family;
  return answer;
}

void D2dFontLibrary::Provider::reset_embedded_fonts() {
  embedded_.clear();
  embedded_slots_.clear();
  rejected_.clear();
}

D2dFontLibrary::Provider::FallbackFont D2dFontLibrary::Provider::fallback_font(
    const std::wstring& text, std::string_view base_family,
    IDWriteFontCollection* base_collection, bool bold, bool italic) const {
  FallbackFont result;
  if (fallback_ == nullptr || text.empty()) {
    return result;
  }
  ComPtr<TextSource> source;
  source.Attach(new TextSource(text));
  const std::wstring base = widen(base_family);
  UINT32 mapped_length = 0;
  float scale = 1.0f;
  ComPtr<IDWriteFont> mapped;
  const HRESULT hr = fallback_->MapCharacters(
      source.Get(), 0, static_cast<UINT32>(text.size()), base_collection,
      base.empty() ? nullptr : base.c_str(),
      bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
      italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
      &mapped_length, mapped.GetAddressOf(), &scale);
  if (FAILED(hr) || mapped == nullptr || mapped_length == 0) {
    return result;
  }
  if (FAILED(mapped->CreateFontFace(result.face.GetAddressOf()))) {
    result.face.Reset();
    return result;
  }
  ComPtr<IDWriteFontFamily> family;
  if (SUCCEEDED(mapped->GetFontFamily(family.GetAddressOf()))) {
    result.family = family_name_of(family.Get());
  }
  return result;
}

D2dTypeface::D2dTypeface(ComPtr<IDWriteFontFace> face, std::string family)
    : face_(std::move(face)), family_(std::move(family)) {}

std::uint16_t D2dTypeface::glyph_id(std::uint32_t codepoint) const {
  const auto known = glyphs_.find(codepoint);
  if (known != glyphs_.end()) {
    return known->second;
  }
  // The character map is asked in code points, not UTF-16 units, so a character outside the basic
  // plane is one entry like any other.
  const UINT32 character = codepoint;
  UINT16 glyph = 0;
  std::uint16_t answer = 0;
  if (face_ != nullptr && SUCCEEDED(face_->GetGlyphIndices(&character, 1, &glyph))) {
    answer = glyph;
  }
  glyphs_.emplace(codepoint, answer);
  return answer;
}

bool D2dTypeface::has_glyph(std::uint32_t codepoint) const { return glyph_id(codepoint) != 0; }

FontMetrics D2dTypeface::metrics(float em_dip) const {
  FontMetrics answer;
  answer.em = em_dip;
  if (face_ == nullptr || !(em_dip > 0.0f)) {
    return answer;
  }
  DWRITE_FONT_METRICS metrics{};
  face_->GetMetrics(&metrics);
  if (design_units_per_em_ <= 0.0f) {
    design_units_per_em_ = units_per_em(metrics);
  }
  // Both are distances from the baseline, and both positive: ascent above it, descent below.
  answer.ascent = scale_to_em(static_cast<float>(metrics.ascent), design_units_per_em_, em_dip);
  answer.descent = scale_to_em(static_cast<float>(metrics.descent), design_units_per_em_, em_dip);
  return answer;
}

float D2dTypeface::advance(float em_dip, std::uint16_t glyph) const {
  if (face_ == nullptr || !(em_dip > 0.0f)) {
    return 0.0f;
  }
  if (design_units_per_em_ <= 0.0f) {
    DWRITE_FONT_METRICS metrics{};
    face_->GetMetrics(&metrics);
    design_units_per_em_ = units_per_em(metrics);
  }
  const auto known = advances_.find(glyph);
  if (known != advances_.end()) {
    return scale_to_em(known->second, design_units_per_em_, em_dip);
  }
  DWRITE_GLYPH_METRICS design{};
  if (FAILED(face_->GetDesignGlyphMetrics(&glyph, 1, &design, FALSE))) {
    return 0.0f;
  }
  const float width = static_cast<float>(design.advanceWidth);
  advances_.emplace(glyph, width);
  return scale_to_em(width, design_units_per_em_, em_dip);
}

void D2dTypeface::glyph_outline(float em_dip, std::uint16_t glyph, Path& out) const {
  if (face_ == nullptr || !(em_dip > 0.0f)) {
    return;
  }
  // One glyph, drawn at its own origin: the advance is irrelevant to a single glyph's outline and
  // the offset is none, because where the glyph goes is the matrix the caller draws it under.
  const float advance = 0.0f;
  const DWRITE_GLYPH_OFFSET no_offset{0.0f, 0.0f};
  ComPtr<PathSink> sink;
  sink.Attach(new PathSink(out));
  static_cast<void>(face_->GetGlyphRunOutline(em_dip, &glyph, &advance, &no_offset, 1, FALSE,
                                              FALSE, sink.Get()));
}

D2dFontLibrary::D2dFontLibrary() : provider_(std::make_unique<Provider>()) {}

D2dFontLibrary::~D2dFontLibrary() = default;

const Typeface* D2dFontLibrary::wrap(const FaceKey& key, const ComPtr<IDWriteFontFace>& face,
                                     std::string_view family) const {
  if (face == nullptr) {
    return nullptr;
  }
  const auto known = typefaces_.find(key);
  if (known != typefaces_.end() && known->second->font_face() == face.Get()) {
    return known->second.get();
  }
  // The key says what was asked, not which file answered: a position can be re-bound to another
  // page's file, and a family can go from a system face to the document's own. A wrapper over the
  // face this lookup no longer resolved is replaced rather than handed out.
  auto made = std::make_unique<D2dTypeface>(face, std::string(family));
  const Typeface* const answer = made.get();
  if (known != typefaces_.end()) {
    known->second = std::move(made);
  } else {
    typefaces_.emplace(key, std::move(made));
  }
  return answer;
}

D2dFontLibrary::FaceKey D2dFontLibrary::key_of(const FontRequest& request) {
  FaceKey key;
  key.family = std::string(request.family);
  key.weight = request.weight;
  key.bold = request.bold;
  key.italic = request.italic;
  key.serif = request.serif;
  key.fixed_width = request.fixed_width;
  return key;
}

std::size_t D2dFontLibrary::FaceKeyHash::operator()(const FaceKey& key) const noexcept {
  // One field folded into the running value at a time, so no two of them can cancel each other out.
  const auto combine = [](std::size_t seed, std::size_t value) noexcept {
    return seed ^ (value + 0x9e3779b9u + (seed << 6) + (seed >> 2));
  };
  std::size_t hash = std::hash<std::string>{}(key.family);
  hash = combine(hash, static_cast<std::size_t>(key.question));
  hash = combine(hash, static_cast<std::size_t>(key.weight));
  hash = combine(hash, key.bold ? 1u : 0u);
  hash = combine(hash, key.italic ? 1u : 0u);
  hash = combine(hash, key.serif ? 1u : 0u);
  hash = combine(hash, key.fixed_width ? 1u : 0u);
  hash = combine(hash, static_cast<std::size_t>(key.codepoint));
  hash = combine(hash, key.embedded_index);
  return hash;
}

const Typeface* D2dFontLibrary::from_memory(std::span<const std::byte> file,
                                            std::string_view name, std::size_t index) {
  // Registering is idempotent by name and file size, so a page that offers the same file on every
  // frame pays a comparison rather than a parse.
  provider_->add_embedded_font(std::string(name), file, index);
  return embedded(index, FontRequest{});
}

const Typeface* D2dFontLibrary::embedded(std::size_t index,
                                         const FontRequest& request) const {
  const Provider::NamedFace face = provider_->embedded_face(index, request);
  FaceKey key;
  key.question = FaceKey::Question::Embedded;
  key.embedded_index = index;
  // The file position names the file; the style is the run's, and the face it answers differs with
  // it, so both are part of the identity a wrapper is kept under.
  key.weight = request.weight;
  key.italic = request.italic;
  return wrap(key, face.face, face.family);
}

const Typeface* D2dFontLibrary::match(const FontRequest& request) {
  const Provider::NamedFace face = provider_->named_face(
      request.family, request.weight, request.italic, request.fixed_width, request.serif);
  return wrap(key_of(request), face.face, face.family);
}

const Typeface* D2dFontLibrary::fallback_for(std::uint32_t codepoint,
                                             const FontRequest& request) {
  const Provider::NamedFace face =
      provider_->fallback_face(codepoint, request.family, request.bold, request.italic);
  FaceKey key = key_of(request);
  key.question = FaceKey::Question::Fallback;
  key.codepoint = codepoint;
  return wrap(key, face.face, face.family);
}

void D2dFontLibrary::reset() {
  // A document's files go with it: the next one's glyph indices address its own files, and a
  // Typeface made from a file that is no longer registered would answer with outlines nothing
  // names.
  provider_->reset_embedded_fonts();
  typefaces_.clear();
}

}  // namespace ofd::render
