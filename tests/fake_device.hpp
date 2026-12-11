#pragma once

// A Device that draws nothing and remembers every call, so the translator can be tested without a
// rasteriser: what paint_page hands a sink is exactly the sequence of primitives here, and a test
// reads it back instead of pixels. The vocabulary is the ten Canvas methods and no more; a later
// task that adds images or text extends the event struct, not the canvas.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "render/canvas.hpp"
#include "render/device.hpp"
#include "render/fonts.hpp"
#include "render/images.hpp"

namespace ofd::test {

// Records one call of the Canvas it belongs to. Every field is the value that call was handed,
// left at its default for the calls that carry nothing of it.
class RecordingCanvas final : public ofd::render::Canvas {
 public:
  enum class Kind {
    SetMatrix,
    Save,
    Restore,
    Concat,
    ClipPath,
    DrawPath,
    SaveLayer,
    RestoreLayer,
    DrawImage,
    DrawGlyphs,
  };

  struct Event {
    Kind kind{Kind::Save};
    // SetMatrix and Concat.
    ofd::render::Matrix matrix;
    // ClipPath and DrawPath.
    ofd::render::Path path;
    // DrawPath: which of the two halves the path was painted with, and each one's numbers. A
    // stroke-only outline leaves has_fill false and the fill default, which is what a sink is
    // meant to see rather than a transparent fill.
    bool has_fill{false};
    bool has_stroke{false};
    ofd::render::Paint fill;
    ofd::render::Paint stroke;
    // SaveLayer.
    float alpha{0};
    // DrawImage.
    const ofd::render::Image* image{nullptr};
    ofd::render::Rect dest;
    float opacity{0};
    // DrawGlyphs.
    const ofd::render::Typeface* typeface{nullptr};
    float em_dip{0};
    std::vector<std::uint16_t> glyphs;
    std::vector<ofd::render::GlyphPlacement> placements;
    ofd::render::Paint paint;

    // The one Paint a DrawPath carried, whichever half it was: how a test reads a stroke's width
    // without caring whether the item also filled.
    const ofd::render::Paint& fill_or_stroke() const noexcept { return has_fill ? fill : stroke; }
  };

  void save() override { events.push_back(Event{Kind::Save}); }

  void restore() override { events.push_back(Event{Kind::Restore}); }

  void set_matrix(const ofd::render::Matrix& page_to_device) override {
    Event event;
    event.kind = Kind::SetMatrix;
    event.matrix = page_to_device;
    events.push_back(event);
  }

  void concat(const ofd::render::Matrix& local_to_current) override {
    Event event;
    event.kind = Kind::Concat;
    event.matrix = local_to_current;
    events.push_back(event);
  }

  void clip_path(const ofd::render::Path& region) override {
    Event event;
    event.kind = Kind::ClipPath;
    event.path = region;
    events.push_back(event);
  }

  void draw_path(const ofd::render::Path& path, const ofd::render::Paint* fill,
                 const ofd::render::Paint* stroke) override {
    Event event;
    event.kind = Kind::DrawPath;
    event.path = path;
    if (fill != nullptr) {
      event.has_fill = true;
      event.fill = *fill;
    }
    if (stroke != nullptr) {
      event.has_stroke = true;
      event.stroke = *stroke;
    }
    events.push_back(event);
  }

  void draw_image(const ofd::render::Image& image, const ofd::render::Rect& dest,
                  float opacity) override {
    Event event;
    event.kind = Kind::DrawImage;
    event.image = &image;
    event.dest = dest;
    event.opacity = opacity;
    events.push_back(event);
  }

  void draw_glyphs(const ofd::render::Typeface& typeface, float em_dip,
                   std::span<const std::uint16_t> glyphs,
                   std::span<const ofd::render::GlyphPlacement> placements,
                   const ofd::render::Paint& paint) override {
    Event event;
    event.kind = Kind::DrawGlyphs;
    event.typeface = &typeface;
    event.em_dip = em_dip;
    event.glyphs.assign(glyphs.begin(), glyphs.end());
    event.placements.assign(placements.begin(), placements.end());
    event.paint = paint;
    events.push_back(event);
  }

  void save_layer(float alpha) override {
    Event event;
    event.kind = Kind::SaveLayer;
    event.alpha = alpha;
    events.push_back(event);
  }

  void restore_layer() override { events.push_back(Event{Kind::RestoreLayer}); }

  std::vector<Event> events;
};

// One face drawn by hand: the characters it can draw and the glyph each one is, an advance per
// glyph, and an outline one em square, so a case can say exactly what a face answers without a font
// file. Advances and the outline are given in ems and answered in page DIP at the em they are asked
// for, the way a real face scales its design units.
class FakeTypeface final : public ofd::render::Typeface {
 public:
  explicit FakeTypeface(std::string family) : family_(std::move(family)) {}

  // Adds a character this face can draw: the glyph it draws and how far the pen moves after it, in
  // ems. Chainable, so a case reads as the character map it is building.
  FakeTypeface& map(std::uint32_t codepoint, std::uint16_t glyph, float advance_em) {
    for (const Character& known : cmap_) {
      if (known.codepoint == codepoint) {
        return *this;
      }
    }
    cmap_.push_back(Character{codepoint, glyph});
    if (advances_.size() <= glyph) {
      advances_.resize(glyph + 1, 0.0f);
    }
    advances_[glyph] = advance_em;
    return *this;
  }

  // The `count` characters starting at `first`, each the next glyph id and each advancing
  // `advance_em`: the latin alphabet a run test needs, without spelling out a table per case.
  FakeTypeface& map_range(std::uint32_t first, std::uint16_t glyph, int count, float advance_em) {
    for (int index = 0; index < count; ++index) {
      map(first + static_cast<std::uint32_t>(index),
          static_cast<std::uint16_t>(glyph + index), advance_em);
    }
    return *this;
  }

  std::string_view family() const noexcept override { return family_; }

  bool has_glyph(std::uint32_t codepoint) const override { return glyph_id(codepoint) != 0; }

  std::uint16_t glyph_id(std::uint32_t codepoint) const override {
    for (const Character& known : cmap_) {
      if (known.codepoint == codepoint) {
        return known.glyph;
      }
    }
    return 0;
  }

  ofd::render::FontMetrics metrics(float em_dip) const override {
    return ofd::render::FontMetrics{em_dip, em_dip * ascent_em_, em_dip * descent_em_};
  }

  float advance(float em_dip, std::uint16_t glyph) const override {
    ++advance_queries;
    return glyph < advances_.size() ? em_dip * advances_[glyph] : 0.0f;
  }

  // The em square hanging below the glyph's origin, so a clip built from it is a box a case can
  // name the corners of.
  void glyph_outline(float em_dip, std::uint16_t glyph, ofd::render::Path& out) const override {
    static_cast<void>(glyph);
    ++outline_queries;
    out.move_to(0.0f, 0.0f);
    out.line_to(em_dip, 0.0f);
    out.line_to(em_dip, -em_dip);
    out.line_to(0.0f, -em_dip);
    out.close();
  }

  // How many times the face was asked to measure or to outline, which is how a case says that the
  // document's own advance was used instead of the face's.
  mutable int advance_queries{0};
  mutable int outline_queries{0};

 private:
  struct Character {
    std::uint32_t codepoint;
    std::uint16_t glyph;
  };

  std::string family_;
  std::vector<Character> cmap_;
  // One advance per glyph id, in ems.
  std::vector<float> advances_;
  float ascent_em_{0.8f};
  float descent_em_{0.2f};
};

// The faces one target holds, and what it was asked for. A file the case makes readable is
// registered under the name the document gave it and answers `register_embedded_font` and
// `embedded`; the installed faces answer `match` by family and `fallback_for` by character, so a case can say which
// face answers and which one has to stand in.
class RecordingFontLibrary final : public ofd::render::FontLibrary {
 public:
  const ofd::render::Typeface* register_embedded_font(std::span<const std::byte>,
                                                      std::string_view name,
                                                      std::size_t index) override {
    asks.push_back("register_embedded_font:" + std::string(name));
    const ofd::render::Typeface* face = nullptr;
    for (const ReadableFile& file : readable_files) {
      if (file.name == name) {
        face = file.face;
      }
    }
    if (index >= registered.size()) {
      registered.resize(index + 1, nullptr);
    }
    registered[index] = face;
    return face;
  }

  const ofd::render::Typeface* embedded(std::size_t index,
                                        const ofd::render::FontRequest& request) const override {
    // The request is kept as the shaper handed it over, with its family copied: a request's
    // string_view points at the display list's own string and is only valid for the call, so a case
    // that reads it afterwards would be reading a string the page no longer holds.
    embedded_family = std::string(request.family);
    embedded_request = request;
    embedded_request.family = std::string_view(embedded_family);
    return index < registered.size() ? registered[index] : nullptr;
  }

  const ofd::render::Typeface* match(const ofd::render::FontRequest& request) override {
    asks.push_back("match:" + std::string(request.family));
    for (const ofd::render::Typeface* face : installed) {
      if (face->family() == request.family) {
        return face;
      }
    }
    return nullptr;
  }

  const ofd::render::Typeface* fallback_for(std::uint32_t codepoint,
                                            const ofd::render::FontRequest&) override {
    asks.push_back("fallback:" + std::to_string(codepoint));
    for (const ofd::render::Typeface* face : fallbacks) {
      if (face->has_glyph(codepoint)) {
        return face;
      }
    }
    return nullptr;
  }

  Fallback fallback_with_scale(std::uint32_t codepoint,
                               const ofd::render::FontRequest& request) override {
    return {fallback_for(codepoint, request), fallback_scale};
  }

  void reset() override {
    registered.clear();
    asks.clear();
  }

  // The files a page may offer, by the name the document gives them: a name that is not here is a
  // file this sink refuses.
  struct ReadableFile {
    std::string name;
    const ofd::render::Typeface* face{nullptr};
  };

  std::vector<ReadableFile> readable_files;
  // The installed faces `match` may answer, and the ones `fallback_for` may answer.
  std::vector<const ofd::render::Typeface*> installed;
  std::vector<const ofd::render::Typeface*> fallbacks;
  float fallback_scale{1.0f};
  // The faces registered so far, by the position the display list gives each file.
  std::vector<const ofd::render::Typeface*> registered;
  // What `embedded` was last asked for: the run's own style, which the shaper has to pass on so a
  // file carrying several faces answers the one the document asked for. `embedded_request.family`
  // points at `embedded_family`, kept beside it for the length of the case.
  mutable ofd::render::FontRequest embedded_request;
  mutable std::string embedded_family;
  // What the translator asked for, in order, as `match:<family>`, `fallback:<codepoint>` and
  // `register_embedded_font:<name>`.
  std::vector<std::string> asks;
};

// Records what the translator asked for, in the order it asked, and answers a picture unless a case
// says the resource's bytes are unreadable or its mask cannot be applied, so a case can assert both
// the asks and which picture the canvas was handed. Each decode() gets a picture of its own: two
// pictures are then two requests' answers and never one shared object.
class RecordingImages final : public ofd::render::Images {
 public:
  // The picture decode() and masked() answer with. One pixel is all a stub needs: the translator
  // never reads a picture's size, it only hands it on to the canvas.
  class Picture final : public ofd::render::Image {
   public:
    int width() const noexcept override { return 1; }
    int height() const noexcept override { return 1; }
  };

  const ofd::render::Image* decode(std::string_view id, std::span<const std::byte>,
                                   ofd::render::DecodeOptions options) override {
    calls.push_back("decode:" + std::string(id));
    options_seen.push_back(options);
    for (const std::string& unreadable_id : unreadable) {
      if (unreadable_id == id) {
        return nullptr;
      }
    }
    return remember(std::string(id));
  }

  const ofd::render::Image* masked(const ofd::render::Image& base,
                                   const ofd::render::Image& mask) override {
    calls.push_back("masked:" + id_of(base) + "+" + id_of(mask));
    last_masked = nullptr;
    if (!masked_answers_null) {
      last_masked = remember(id_of(base));
    }
    return last_masked;
  }

  void reset() override {}

  // The asks in order, as `decode:<resource>` and `masked:<resource>+<mask resource>`.
  std::vector<std::string> calls;
  // What each decode() was told to do with the picture, in the same order as the decode asks.
  std::vector<ofd::render::DecodeOptions> options_seen;
  // The resources whose bytes are not a picture this sink can read: decode() answers null for these
  // and these alone, which is the one answer it has that is not a picture.
  std::vector<std::string> unreadable;
  // Whether the mask cannot be cut out, which is the other answer masked() has: null, meaning the
  // caller draws the picture whole.
  bool masked_answers_null{false};
  // The picture masked() last answered with -- null when it answered null, so a case can tell the
  // cut-out picture from the one decode() gave.
  const ofd::render::Image* last_masked{nullptr};

 private:
  // One picture, with the resource it was asked for, so `id_of` can name the halves of a masked()
  // call the way the case wrote them.
  struct Decoded {
    std::string id;
    std::unique_ptr<Picture> picture;
  };

  const ofd::render::Image* remember(std::string id) {
    decoded.push_back(Decoded{std::move(id), std::make_unique<Picture>()});
    return decoded.back().picture.get();
  }

  std::string id_of(const ofd::render::Image& picture) const {
    for (const Decoded& entry : decoded) {
      if (entry.picture.get() == &picture) {
        return entry.id;
      }
    }
    return "?";
  }

  std::vector<Decoded> decoded;
};

// A target whose two pixels per DIP is the default, so a placement of scale 3 lands at 6: the
// number a test asserts without also asserting the DPI.
class RecordingDevice final : public ofd::render::Device {
 public:
  ofd::render::Canvas& canvas() override { return canvas_; }

  ofd::render::FontLibrary& fonts() override { return fonts_; }

  ofd::render::Images& images() override { return images_; }

  float pixels_per_dip() const override { return pixels_per_dip_; }

  // Public like the canvas, because a case reads -- and hands faces to -- the target it asked for.
  RecordingCanvas canvas_;
  RecordingFontLibrary fonts_;
  RecordingImages images_;
  float pixels_per_dip_{2.0f};
};

}  // namespace ofd::test
