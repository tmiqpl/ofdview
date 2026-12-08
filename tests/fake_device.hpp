#pragma once

// A Device that draws nothing and remembers every call, so the translator can be tested without a
// rasteriser: what paint_page hands a sink is exactly the sequence of primitives here, and a test
// reads it back instead of pixels. The vocabulary is the ten Canvas methods and no more; a later
// task that adds images or text extends the event struct, not the canvas.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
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

// Decodes nothing, for the same reason. Task 3 replaces it with a recording Images.
class StubImages final : public ofd::render::Images {
 public:
  const ofd::render::Image* decode(std::string_view, std::span<const std::byte>,
                                   ofd::render::DecodeOptions) override {
    return nullptr;
  }

  const ofd::render::Image* masked(const ofd::render::Image&, const ofd::render::Image&) override {
    return nullptr;
  }

  void reset() override {}
};

// A target whose two pixels per DIP is the default, so a placement of scale 3 lands at 6: the
// number a test asserts without also asserting the DPI.
class RecordingDevice final : public ofd::render::Device {
 public:
  ofd::render::Canvas& canvas() override { return canvas_; }

  ofd::render::FontLibrary& fonts() override { return fonts_; }

  ofd::render::Images& images() override { return images_; }

  float pixels_per_dip() const override { return pixels_per_dip_; }

  RecordingCanvas canvas_;
  float pixels_per_dip_{2.0f};

 private:
  StubFontLibrary fonts_;
  StubImages images_;
};

}  // namespace ofd::test
