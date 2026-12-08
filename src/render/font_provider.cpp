#include "render/font_provider.hpp"

#include "render/system_module.hpp"

#include "render/font_style.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "render/d2d_renderer.hpp"

namespace ofd::render {
namespace {



using Microsoft::WRL::ComPtr;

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

// A run's text in UTF-16, with the offset of every code point so an advance written per
// character can be found again from a shaping cluster, which counts UTF-16 units.
struct DecodedText {
  std::wstring text;
  std::vector<std::uint32_t> code_point_offsets;
};

DecodedText decode_utf8(std::string_view utf8) {
  DecodedText decoded;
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
      decoded.code_point_offsets.push_back(static_cast<std::uint32_t>(decoded.text.size()));
      decoded.text.push_back(L'\uFFFD');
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
    decoded.code_point_offsets.push_back(static_cast<std::uint32_t>(decoded.text.size()));
    if (!valid || code_point > 0x10FFFF) {
      decoded.text.push_back(L'\uFFFD');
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
  }
  return decoded;
}

// A font family name is ASCII in almost every document, but nothing stops a package from
// writing a Chinese one, so the conversion goes through UTF-8 rather than being assumed to
// be Latin-1.
std::wstring widen(std::string_view text) { return decode_utf8(text).text; }

// The text-analysis source every DirectWrite shaper wants. It hands out the whole run as one
// block, so positions are plain offsets into `text`.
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

// Records the script of the run's leading characters. Shaping a run as one script is right
// for the single-script runs an OFD TextCode carries; a run that mixes scripts would need one
// GetGlyphs call per script segment, which this renderer does not do.
class ScriptSink final : public IDWriteTextAnalysisSink {
 public:
  DWRITE_SCRIPT_ANALYSIS script{};
  bool found{false};

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
    if (object == nullptr) {
      return E_POINTER;
    }
    if (riid == __uuidof(IDWriteTextAnalysisSink) || riid == __uuidof(IUnknown)) {
      *object = static_cast<IDWriteTextAnalysisSink*>(this);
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

  HRESULT STDMETHODCALLTYPE SetScriptAnalysis(
      UINT32 text_position, UINT32 /*text_length*/,
      const DWRITE_SCRIPT_ANALYSIS* script_analysis) override {
    if (!found && text_position == 0) {
      script = *script_analysis;
      found = true;
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetLineBreakpoints(
      UINT32 /*text_position*/, UINT32 /*text_length*/,
      const DWRITE_LINE_BREAKPOINT* /*line_breakpoints*/) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetBidiLevel(UINT32 /*text_position*/, UINT32 /*text_length*/,
                                         UINT8 /*explicit_level*/,
                                         UINT8 /*resolved_level*/) override {
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetNumberSubstitution(
      UINT32 /*text_position*/, UINT32 /*text_length*/,
      IDWriteNumberSubstitution* /*number_substitution*/) override {
    return S_OK;
  }

 private:
  ~ScriptSink() = default;

  std::atomic<ULONG> references_{1};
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

// What one GetGlyphs call produced, kept together because GetGlyphPlacements needs the same
// buffers back.
struct GlyphBuffers {
  DWRITE_SCRIPT_ANALYSIS script{};
  std::vector<UINT16> clusters;  // per text position: the first glyph of its cluster
  std::vector<DWRITE_SHAPING_TEXT_PROPERTIES> text_props;
  std::vector<DWRITE_SHAPING_GLYPH_PROPERTIES> glyph_props;
  std::vector<UINT16> indices;
  UINT32 count{0};
};

bool map_glyphs(IDWriteTextAnalyzer* analyzer, IDWriteFontFace* face, const std::wstring& text,
                GlyphBuffers& glyphs) {
  glyphs = GlyphBuffers{};
  if (analyzer == nullptr || face == nullptr || text.empty()) {
    return false;
  }
  ComPtr<TextSource> source;
  source.Attach(new TextSource(text));
  ComPtr<ScriptSink> sink;
  sink.Attach(new ScriptSink());
  if (FAILED(analyzer->AnalyzeScript(source.Get(), 0, static_cast<UINT32>(text.size()),
                                     sink.Get()))) {
    return false;
  }
  glyphs.script = sink->script;

  const UINT32 text_length = static_cast<UINT32>(text.size());
  // The estimate DirectWrite's own documentation recommends for the output buffers.
  const UINT32 capacity = text_length + text_length / 2 + 16;
  glyphs.clusters.assign(text_length, 0);
  glyphs.text_props.assign(text_length, DWRITE_SHAPING_TEXT_PROPERTIES{});
  glyphs.glyph_props.assign(capacity, DWRITE_SHAPING_GLYPH_PROPERTIES{});
  glyphs.indices.assign(capacity, 0);

  UINT32 produced = 0;
  const HRESULT hr = analyzer->GetGlyphs(
      text.data(), text_length, face, FALSE, FALSE, &glyphs.script, nullptr, nullptr, nullptr,
      nullptr, 0, capacity, glyphs.clusters.data(), glyphs.text_props.data(),
      glyphs.indices.data(), glyphs.glyph_props.data(), &produced);
  if (FAILED(hr) || produced == 0) {
    return false;
  }
  glyphs.count = produced;
  glyphs.indices.resize(produced);
  glyphs.glyph_props.resize(produced);
  return true;
}

bool place_glyphs(IDWriteTextAnalyzer* analyzer, IDWriteFontFace* face, const std::wstring& text,
                  GlyphBuffers& glyphs, float em_dip, std::vector<float>& advances,
                  std::vector<DWRITE_GLYPH_OFFSET>& offsets) {
  advances.assign(glyphs.count, 0.0f);
  offsets.assign(glyphs.count, DWRITE_GLYPH_OFFSET{0.0f, 0.0f});
  const HRESULT hr = analyzer->GetGlyphPlacements(
      text.data(), glyphs.clusters.data(), glyphs.text_props.data(),
      static_cast<UINT32>(text.size()), glyphs.indices.data(), glyphs.glyph_props.data(),
      glyphs.count, face, em_dip, FALSE, FALSE, &glyphs.script, nullptr, nullptr, nullptr, 0,
      advances.data(), offsets.data());
  return SUCCEEDED(hr);
}

// Glyph 0 is .notdef, the box a font draws for a character it has no glyph for. That is the
// signal that the font the document asked for cannot draw this text.
bool has_missing_glyph(const GlyphBuffers& glyphs) {
  return std::any_of(glyphs.indices.begin(), glyphs.indices.end(),
                     [](UINT16 index) { return index == 0; });
}

// For each glyph, the text position its cluster starts at, and whether the glyph is the first
// of that cluster. GetGlyphs' cluster map runs the other way -- one entry per text position,
// naming the first glyph of the cluster that position belongs to -- so it is inverted here.
struct GlyphClusters {
  std::vector<UINT32> start;
  std::vector<bool> first;
};

GlyphClusters glyph_clusters(const GlyphBuffers& glyphs) {
  GlyphClusters clusters;
  clusters.start.assign(glyphs.count, UINT32_MAX);
  for (std::size_t position = 0; position < glyphs.clusters.size(); ++position) {
    const UINT16 glyph = glyphs.clusters[position];
    if (glyph < glyphs.count && clusters.start[glyph] == UINT32_MAX) {
      clusters.start[glyph] = static_cast<UINT32>(position);
    }
  }
  clusters.first.assign(glyphs.count, false);
  UINT32 current = 0;
  for (UINT32 glyph = 0; glyph < glyphs.count; ++glyph) {
    if (clusters.start[glyph] == UINT32_MAX) {
      clusters.start[glyph] = current;
    } else {
      current = clusters.start[glyph];
      clusters.first[glyph] = true;
    }
  }
  return clusters;
}

// The index of the code point that starts at `utf16_position`, or `offsets.size()` when the
// position falls inside one (which only a broken cluster map produces).
std::size_t code_point_index(const std::vector<std::uint32_t>& offsets,
                             std::uint32_t utf16_position) {
  const auto found = std::lower_bound(offsets.begin(), offsets.end(), utf16_position);
  if (found == offsets.end() || *found != utf16_position) {
    return offsets.size();
  }
  return static_cast<std::size_t>(found - offsets.begin());
}

}  // namespace

FontProvider::FontProvider() {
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

FontProvider::~FontProvider() {
  // A collection's font-file references stay valid only while the loader that served them is
  // registered, so everything built on top of the loader is released before it goes away.
  embedded_.clear();
  fallback_.Reset();
  system_.Reset();
  if (factory_ != nullptr && loader_ != nullptr) {
    factory_->UnregisterFontFileLoader(loader_.Get());
  }
}

void FontProvider::reject(std::string_view family_name, std::size_t byte_size) {
  ++degraded_count_;
  // One string per distinct font the document gets wrong -- a handful in a real document, and
  // the count is a diagnostic of the document, not of how often it was painted.
  rejected_.push_back(RejectedFont{std::string(family_name), byte_size});
}

void FontProvider::add_embedded_font(std::string family_name, std::span<const std::byte> ttf,
                                     std::size_t index) {
  const int slot = load_embedded(std::move(family_name), ttf);
  // The slot is what a run's `embedded_font` names: the display list lists its files in order and
  // the renderer offers them in that order, so index i here is index i there. A file this provider
  // refused keeps its slot as -1, which is what stops a run written with it from being drawn with
  // a *different* file that happens to share its family name.
  if (index >= embedded_slots_.size()) {
    embedded_slots_.resize(index + 1, -1);
  }
  embedded_slots_[index] = slot;
}

int FontProvider::load_embedded(std::string family_name, std::span<const std::byte> ttf) {
  // A renderer hands a page's fonts over on every draw, so one this provider has already refused
  // is refused from memory: re-parsing a corrupt font every frame would cost more than the
  // drawing, and the refusal would be counted again each time.
  for (const RejectedFont& rejected : rejected_) {
    if (rejected.byte_size == ttf.size() && equals_icase(rejected.requested, family_name)) {
      return -1;
    }
  }

  // Every way this can go wrong ends the same way: the font is counted, remembered and dropped,
  // so a run that names it falls through to the system chain and the page still draws.
  if (family_name.empty() || ttf.empty() || ttf.size() > (std::numeric_limits<UINT32>::max)() ||
      factory_ == nullptr || loader_ == nullptr) {
    reject(family_name, ttf.size());
    return -1;
  }

  // A renderer hands a page's fonts over on every draw, so the same font offered again has to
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

const FontProvider::LoadedFont* FontProvider::loaded_font_at(std::size_t index) const noexcept {
  if (index >= embedded_slots_.size()) {
    return nullptr;
  }
  const int slot = embedded_slots_[index];
  if (slot < 0 || static_cast<std::size_t>(slot) >= embedded_.size()) {
    return nullptr;
  }
  return &embedded_[static_cast<std::size_t>(slot)];
}

const FontProvider::LoadedFont* FontProvider::loaded_font_for(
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

IDWriteFontCollection* FontProvider::collection_for(std::string_view family) const noexcept {
  if (const LoadedFont* loaded = loaded_font_for(family)) {
    return loaded->collection.Get();
  }
  return system_.Get();
}

FontChoice FontProvider::choose(std::string_view family, bool bold, bool italic,
                               bool allow_embedded, bool fixed_width, bool serif) const {
  if (allow_embedded) {
    if (const LoadedFont* loaded = loaded_font_for(family)) {
      return FontChoice{loaded->family, true, false, loaded->collection.Get()};
    }
  }
  if (family_in(system_.Get(), family)) {
    return FontChoice{std::string(family), false, false};
  }

  // The document's family is not installed. A name that declares its style -- a Song face is a
  // serif, a Hei a sans -- gets the installed stand-in for that style first: the system chain
  // would answer every one of those names with the same sans face and turn a 宋体 title into a
  // 黑体 one.
  const std::string stand_in = style_stand_in(family);
  if (!stand_in.empty() && family_in(system_.Get(), stand_in)) {
    return FontChoice{stand_in, false, true};
  }
  // 表 44's `FixedWidth` and `Serif` describe the shape of the face the document used, which is what
  // a stand-in has to match: a monospaced amount column set in a proportional face stops lining up.
  for (const std::string& substitute : style_substitutes(fixed_width, serif)) {
    if (family_in(system_.Get(), substitute)) {
      return FontChoice{substitute, false, true};
    }
  }

  // Otherwise choose() has no text to hand the chain, so it probes with a Latin letter -- the character a text font is expected to carry -- and
  // takes whatever family the system fallback offers for it. A run whose own characters are
  // not in that family is rescued per run by shape().
  const std::wstring probe(1, L'A');
  const FallbackFont mapped = fallback_font(probe, family, system_.Get(), bold, italic);
  if (!mapped.family.empty()) {
    return FontChoice{mapped.family, false, true};
  }
  return FontChoice{"Segoe UI", false, true};
}

ComPtr<IDWriteFontFace> FontProvider::face_for(const FontChoice& choice, int weight,
                                               bool italic) const {
  if (choice.family.empty()) {
    return nullptr;
  }
  IDWriteFontCollection* collection =
      choice.collection != nullptr ? choice.collection : system_.Get();
  ComPtr<IDWriteFontFace> face = find_face(collection, choice.family, weight, italic);
  if (face == nullptr && collection != system_.Get()) {
    // The embedded font is registered under a name of its own; the choice may have been made
    // against the system collection instead.
    face = find_face(system_.Get(), choice.family, weight, italic);
  }
  return face;
}

FontProvider::NamedFace FontProvider::named_face(std::string_view family, int weight,
                                                 bool italic, bool fixed_width,
                                                 bool serif) const {
  NamedFace answer;
  if (family.empty()) {
    return answer;
  }
  // The file the document embedded under this name comes first, exactly as it does in choose().
  if (const LoadedFont* loaded = loaded_font_for(family)) {
    answer.face = face_for(FontChoice{loaded->family, true, false, loaded->collection.Get()},
                           weight, italic);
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

FontProvider::NamedFace FontProvider::embedded_face(std::size_t index) const {
  NamedFace answer;
  const LoadedFont* loaded = loaded_font_at(index);
  if (loaded == nullptr) {
    return answer;
  }
  answer.family = loaded->family;
  // The file's own face when DirectWrite could build one from it, which is the only reference a
  // nameless subset has; otherwise the first face of the collection the file was loaded into.
  if (loaded->face != nullptr) {
    answer.face = loaded->face;
    return answer;
  }
  ComPtr<IDWriteFontFamily> family;
  ComPtr<IDWriteFont> font;
  if (loaded->collection != nullptr &&
      SUCCEEDED(loaded->collection->GetFontFamily(0, family.GetAddressOf())) &&
      SUCCEEDED(family->GetFont(0, font.GetAddressOf()))) {
    static_cast<void>(font->CreateFontFace(answer.face.GetAddressOf()));
  }
  return answer;
}

FontProvider::NamedFace FontProvider::fallback_face(std::uint32_t codepoint,
                                                    std::string_view family, bool bold,
                                                    bool italic) const {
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

void FontProvider::reset_embedded_fonts() {
  embedded_.clear();
  embedded_slots_.clear();
  rejected_.clear();
}

FontProvider::FallbackFont FontProvider::fallback_font(const std::wstring& text,
                                                       std::string_view base_family,
                                                       IDWriteFontCollection* base_collection,
                                                       bool bold, bool italic,
                                                       std::size_t position) const {
  FallbackFont result;
  if (fallback_ == nullptr || position >= text.size()) {
    return result;
  }
  ComPtr<TextSource> source;
  source.Attach(new TextSource(text));
  const std::wstring base = widen(base_family);
  UINT32 mapped_length = 0;
  float scale = 1.0f;
  ComPtr<IDWriteFont> mapped;
  const HRESULT hr = fallback_->MapCharacters(
      source.Get(), static_cast<UINT32>(position),
      static_cast<UINT32>(text.size() - position), base_collection,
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
  result.scale = scale > 0.0f && std::isfinite(scale) ? scale : 1.0f;
  result.length = mapped_length;
  return result;
}

namespace {

// The face's own vertical metrics, in the em the stretch is drawn at, plus the advance the
// stretch takes: what a caller needs to place the next one and to lay a line out.
void read_metrics(ShapedSegment& segment) {
  if (segment.face == nullptr) {
    return;
  }
  DWRITE_FONT_METRICS metrics{};
  segment.face->GetMetrics(&metrics);
  const float units = metrics.designUnitsPerEm > 0
                          ? static_cast<float>(metrics.designUnitsPerEm)
                          : 0.0f;
  const float scale = units > 0.0f ? segment.em_dip / units : 0.0f;
  segment.ascent_dip = static_cast<float>(metrics.ascent) * scale;
  segment.descent_dip = static_cast<float>(metrics.descent) * scale;
  for (const float advance : segment.glyph_advances) {
    segment.advance_dip += advance;
  }
}

// One stretch of the run placed with one face: the glyphs, the advances and the offsets as
// place_glyphs() and the item's own per-character values leave them. `base_utf16` is where the
// stretch starts in the run's text, so the item's per-character advances and vertical offsets
// are looked up at the right place despite the stretch being shaped on its own.
bool place_span(IDWriteTextAnalyzer* analyzer, IDWriteFontFace* face, const std::wstring& slice,
                std::size_t base_utf16, const std::vector<std::uint32_t>& code_point_offsets,
                float em_dip, const GlyphRunItem& run, GlyphBuffers& glyphs,
                std::vector<float>& advances, std::vector<DWRITE_GLYPH_OFFSET>& offsets) {
  if (!map_glyphs(analyzer, face, slice, glyphs)) {
    return false;
  }
  if (!place_glyphs(analyzer, face, slice, glyphs, em_dip, advances, offsets)) {
    return false;
  }
  // The run's own advances and vertical offsets are per character. A zero advance means
  // "whatever the font measures", while a negative one is a real advance -- a real
  // e-invoice clears a password row with an advance of -67.5 mm, which is what starts the
  // next row back at the left margin. A cluster can span several glyphs; its characters'
  // values go on the first of them and the rest follow with none, so the run stays as wide
  // as the document said and a cluster stays on one row.
  if (run.advances_dip.empty() && run.offsets_y_dip.empty()) {
    return true;
  }
  const GlyphClusters clusters = glyph_clusters(glyphs);
  for (UINT32 glyph = 0; glyph < glyphs.count; ++glyph) {
    if (!clusters.first[glyph]) {
      continue;
    }
    const std::size_t code_point =
        code_point_index(code_point_offsets, static_cast<std::uint32_t>(
                                                 base_utf16 + clusters.start[glyph]));
    // A written advance -- 0 included -- is the offset the document wrote; only an entry it never
    // wrote (the layout layer's non-finite marker) is left for the face to measure.
    const float written =
        code_point < run.advances_dip.size() ? run.advances_dip[code_point]
                                             : std::numeric_limits<float>::quiet_NaN();
    if (std::isfinite(written)) {
      advances[glyph] = written;
      for (UINT32 follow = glyph + 1; follow < glyphs.count && !clusters.first[follow];
           ++follow) {
        advances[follow] = 0.0f;
      }
    }
    // A positive DeltaY moves the glyph down the page, and a glyph offset's ascenderOffset
    // runs the other way, so the item's downward value is subtracted.
    if (code_point < run.offsets_y_dip.size()) {
      offsets[glyph].ascenderOffset -= run.offsets_y_dip[code_point];
    }
  }
  return true;
}

}  // namespace

ShapedRun FontProvider::shape(const GlyphRunItem& run) {
  ShapedRun shaped;
  if (run.utf8.empty() || !std::isfinite(run.size_dip) || !(run.size_dip > 0.0f) ||
      factory_ == nullptr) {
    return shaped;
  }
  const DecodedText decoded = decode_utf8(run.utf8);
  if (decoded.text.empty()) {
    return shaped;
  }

  ComPtr<IDWriteTextAnalyzer> analyzer;
  if (FAILED(factory_->CreateTextAnalyzer(analyzer.GetAddressOf()))) {
    ++degraded_count_;
    return shaped;
  }

  // The run names the file it was written with, and a document may ship several subsets of one
  // face (this deck has three "HelveticaNeue" files, each holding a different slice of the
  // alphabet). Family alone cannot tell them apart, so the display list's index does: the exact
  // file or the system chain, never another subset of the same name. A file this provider
  // refused -- a subset with no `cmap`, say -- therefore falls back instead of borrowing a
  // sibling's glyphs, which are not the ones the document wrote.
  const LoadedFont* const exact =
      run.embedded_font >= 0 ? loaded_font_at(static_cast<std::size_t>(run.embedded_font))
                             : nullptr;
  FontChoice choice;
  if (exact != nullptr) {
    choice = FontChoice{exact->family, true, false, exact->collection.Get()};
  } else {
    choice = choose(run.font_family, run.bold, run.italic, /*allow_embedded=*/false,
                    run.fixed_width, run.serif);
  }
  // The family first, because it also answers the weight and the slant a face may have to
  // simulate; the file's own face when the family cannot be found at all, which is what a subset
  // stripped of its `name` table leaves. The glyph path needs no name -- only the outlines the
  // document's indices address.
  ComPtr<IDWriteFontFace> requested = face_for(choice, run.weight, run.italic);
  if (requested == nullptr && exact != nullptr) {
    requested = exact->face;
  }
  bool degraded = false;

  // The document may hand the glyphs over itself (`CGTransform`, 11.4). A glyph index addresses
  // the face's own table, which is the one thing no character map is needed for -- and therefore
  // the only way a subset that lost its `cmap` can draw the outlines and the weight it shipped.
  // Glyph indices mean nothing to any other face, so this path needs the exact file the run
  // names; when that file is not there the run keeps to the character map and the chain below.
  // The counts need not agree: a ligature is two characters and one glyph, a decomposed vowel one
  // character and two glyphs, and `glyph_at` says which character each glyph draws (11.4.3-11.4.5).
  // A run that lists one index per character says nothing and is read in order. Either way a
  // character outside the basic plane would not line up with `decoded.text`'s UTF-16 units, so such
  // a run is mapped through the character map instead.
  const bool glyphs_line_up =
      run.glyph_at.empty() ? run.glyph_ids.size() == decoded.text.size()
                           : run.glyph_at.size() == run.glyph_ids.size();
  if (requested != nullptr && choice.used_embedded && glyphs_line_up) {
    DWRITE_FONT_METRICS face_metrics{};
    requested->GetMetrics(&face_metrics);
    const float units =
        face_metrics.designUnitsPerEm > 0 ? static_cast<float>(face_metrics.designUnitsPerEm) : 0.0f;
    const float unit_scale = units > 0.0f ? run.size_dip / units : 0.0f;

    const std::size_t count = run.glyph_ids.size();
    const std::size_t characters = decoded.text.size();
    const bool per_glyph = run.glyph_at.size() == count;
    // The character a glyph draws: its own index when the two are one to one, the one it names
    // otherwise. A glyph that continues a character it shares with the one before it carries no
    // advance of its own.
    const auto character_of = [&](std::size_t glyph) {
      return per_glyph ? run.glyph_at[glyph] : glyph;
    };
    std::vector<float> advances(count, 0.0f);
    std::vector<DWRITE_GLYPH_OFFSET> offsets(count);
    std::vector<UINT16> need_metrics;
    std::vector<std::size_t> need_positions;
    for (std::size_t index = 0; index < count; ++index) {
      const std::size_t at = character_of(index);
      const bool starts = !per_glyph || index == 0 || run.glyph_at[index] != run.glyph_at[index - 1];
      if (starts) {
        // The group's advance is the advance of every character it draws: a ligature takes both
        // characters' offsets, a mark draws for the one character that contains it.
        std::size_t end = characters;
        for (std::size_t later = index + 1; later < count; ++later) {
          if (character_of(later) != at) {
            end = character_of(later);
            break;
          }
        }
        float written = 0.0f;
        bool measured = false;
        for (std::size_t character = at; character < (per_glyph ? end : at + 1); ++character) {
          const float value =
              character < run.advances_dip.size() ? run.advances_dip[character]
                                                  : std::numeric_limits<float>::quiet_NaN();
          if (std::isfinite(value)) {
            written += value;
            measured = true;
          }
        }
        if (measured) {
          advances[index] = written;
        } else {
          // Nothing written for these characters asks the face how far its glyph goes, exactly as
          // the character path does; the answer has to come from the same design metrics the
          // outlines are drawn with.
          need_metrics.push_back(run.glyph_ids[index]);
          need_positions.push_back(index);
        }
      }
      const float written_y =
          at < run.offsets_y_dip.size() ? run.offsets_y_dip[at] : 0.0f;
      offsets[index].advanceOffset = 0.0f;
      // The same direction as the character path above: a positive DeltaY moves the glyph down
      // the page, and an ascender offset runs the other way.
      offsets[index].ascenderOffset = std::isfinite(written_y) ? -written_y : 0.0f;
    }
    if (!need_metrics.empty()) {
      std::vector<DWRITE_GLYPH_METRICS> design(need_metrics.size());
      if (SUCCEEDED(requested->GetDesignGlyphMetrics(
              need_metrics.data(), static_cast<UINT32>(need_metrics.size()), design.data(),
              FALSE))) {
        for (std::size_t index = 0; index < need_positions.size(); ++index) {
          advances[need_positions[index]] =
              static_cast<float>(design[index].advanceWidth) * unit_scale;
        }
      }
    }

    ShapedSegment segment;
    segment.family = choice.family;
    segment.face = requested;
    segment.glyph_indices = run.glyph_ids;
    segment.glyph_advances = std::move(advances);
    segment.glyph_offsets = std::move(offsets);
    segment.em_dip = run.size_dip;
    read_metrics(segment);
    shaped.em_dip = segment.em_dip;
    shaped.ascent_dip = segment.ascent_dip;
    shaped.descent_dip = segment.descent_dip;
    shaped.advance_total = segment.advance_dip;
    shaped.choice = choice;
    shaped.segments.push_back(std::move(segment));
    return shaped;
  }

  // The face the document asked for, when it can draw the whole run: one stretch, no
  // fallback, the common case.
  if (requested != nullptr) {
    GlyphBuffers glyphs;
    std::vector<float> advances;
    std::vector<DWRITE_GLYPH_OFFSET> offsets;
    if (place_span(analyzer.Get(), requested.Get(), decoded.text, 0, decoded.code_point_offsets,
                   run.size_dip, run, glyphs, advances, offsets) &&
        !has_missing_glyph(glyphs)) {
      ShapedSegment segment;
      segment.family = choice.family;
      segment.face = requested;
      segment.glyph_indices = std::move(glyphs.indices);
      segment.glyph_advances = std::move(advances);
      segment.glyph_offsets = std::move(offsets);
      segment.em_dip = run.size_dip;
      read_metrics(segment);
      shaped.em_dip = segment.em_dip;
      shaped.ascent_dip = segment.ascent_dip;
      shaped.descent_dip = segment.descent_dip;
      shaped.advance_total = segment.advance_dip;
      shaped.choice = choice;
      shaped.segments.push_back(std::move(segment));
      return shaped;
    }
  }

  // Otherwise the text is shaped in stretches: the system fallback chain names the font that
  // can draw each of them, so a character the requested face lacks is drawn by a face that
  // has it instead of turning into a box. A stretch the chain cannot name -- or one whose
  // face still misses a character -- keeps the requested face and is counted as degraded;
  // the page is worth more than the glyph.
  std::size_t position = 0;
  while (position < decoded.text.size()) {
    const FallbackFont mapped = fallback_font(
        decoded.text, choice.family,
        choice.collection != nullptr ? choice.collection : system_.Get(), run.bold, run.italic,
        position);
    const std::size_t remaining = decoded.text.size() - position;
    const std::size_t length =
        mapped.length > 0 ? std::min<std::size_t>(mapped.length, remaining) : std::size_t{1};
    const ComPtr<IDWriteFontFace> face = mapped.face != nullptr ? mapped.face : requested;
    const float em_dip = run.size_dip * (mapped.face != nullptr ? mapped.scale : 1.0f);

    GlyphBuffers glyphs;
    std::vector<float> advances;
    std::vector<DWRITE_GLYPH_OFFSET> offsets;
    const std::wstring slice = decoded.text.substr(position, length);
    if (face == nullptr ||
        !place_span(analyzer.Get(), face.Get(), slice, position, decoded.code_point_offsets,
                    em_dip, run, glyphs, advances, offsets)) {
      degraded = true;
      position += length;
      continue;
    }
    if (has_missing_glyph(glyphs) || !equals_icase(mapped.family, choice.family)) {
      degraded = true;
    }
    ShapedSegment segment;
    segment.family = mapped.family.empty() ? choice.family : mapped.family;
    segment.face = face;
    segment.glyph_indices = std::move(glyphs.indices);
    segment.glyph_advances = std::move(advances);
    segment.glyph_offsets = std::move(offsets);
    segment.em_dip = em_dip;
    read_metrics(segment);
    shaped.segments.push_back(std::move(segment));
    position += length;
  }

  if (shaped.segments.empty()) {
    ++degraded_count_;
    return shaped;
  }
  if (degraded) {
    ++degraded_count_;
  }
  shaped.choice = choice;
  shaped.em_dip = shaped.segments.front().em_dip;
  shaped.ascent_dip = shaped.segments.front().ascent_dip;
  shaped.descent_dip = shaped.segments.front().descent_dip;
  for (const ShapedSegment& segment : shaped.segments) {
    shaped.advance_total += segment.advance_dip;
  }
  return shaped;
}

TextExtents measure_text(FontProvider& fonts, const GlyphRunItem& run) {
  const ShapedRun shaped = fonts.shape(run);
  TextExtents extents;
  extents.advance_dip = shaped.advance_total;
  extents.ascent_dip = shaped.ascent_dip;
  extents.descent_dip = shaped.descent_dip;
  extents.em_dip = shaped.em_dip;
  return extents;
}

}  // namespace ofd::render
