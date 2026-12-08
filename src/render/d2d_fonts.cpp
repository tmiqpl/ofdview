#include "render/d2d_fonts.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <utility>

#include "render/font_provider.hpp"

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

// The em a face's design units are scaled to: one em of page DIP is that many design units.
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

}  // namespace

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

D2dFontLibrary::D2dFontLibrary() : provider_(std::make_unique<FontProvider>()) {}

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
  return embedded(index);
}

const Typeface* D2dFontLibrary::embedded(std::size_t index) const {
  const FontProvider::NamedFace face = provider_->embedded_face(index);
  FaceKey key;
  key.question = FaceKey::Question::Embedded;
  key.embedded_index = index;
  return wrap(key, face.face, face.family);
}

const Typeface* D2dFontLibrary::match(const FontRequest& request) {
  const FontProvider::NamedFace face = provider_->named_face(
      request.family, request.weight, request.italic, request.fixed_width, request.serif);
  return wrap(key_of(request), face.face, face.family);
}

const Typeface* D2dFontLibrary::fallback_for(std::uint32_t codepoint,
                                             const FontRequest& request) {
  const FontProvider::NamedFace face =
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
