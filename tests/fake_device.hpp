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

// Answers every question as "no face", which is all a path, clip or group test needs. Task 4
// replaces it with a recording library that holds hand-built faces.
class StubFontLibrary final : public ofd::render::FontLibrary {
 public:
  const ofd::render::Typeface* from_memory(std::span<const std::byte>, std::string_view,
                                           std::size_t) override {
    return nullptr;
  }

  const ofd::render::Typeface* match(const ofd::render::FontRequest&) override { return nullptr; }

  const ofd::render::Typeface* fallback_for(std::uint32_t,
                                            const ofd::render::FontRequest&) override {
    return nullptr;
  }

  void reset() override {}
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

  // Public like the canvas, because a case reads what the translator asked the target for.
  RecordingCanvas canvas_;
  RecordingImages images_;
  float pixels_per_dip_{2.0f};

 private:
  StubFontLibrary fonts_;
};

}  // namespace ofd::test
