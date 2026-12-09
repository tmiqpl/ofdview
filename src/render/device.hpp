#pragma once

// One drawing target, as the three things a page needs from it: where to draw, which faces exist,
// and which pictures are decoded. A backend hands one of these out and owns it; the translator only
// borrows it for a call.
//
// The three are one argument because they cannot be separated at the call site: a page that draws
// text has to ask a face for a glyph index and then draw it through the same target, and a future
// sink that can keep text as text (a PDF writer, a printer) takes the glyph index rather than an
// outline. A Canvas alone would leave the translator nowhere to look for either.
//
// Platform-free like canvas.hpp; the faces and pictures are declared in fonts.hpp and images.hpp,
// which only an implementation needs.

#include "render/canvas.hpp"

namespace ofd::render {

class FontLibrary;
class Images;

class Device {
 public:
  virtual ~Device() = default;

  // The target's drawing entry point. It is a view of one target -- a window's surface, one
  // offscreen page -- and does not own the faces or the pictures, which outlive a frame.
  virtual Canvas& canvas() = 0;
  virtual FontLibrary& fonts() = 0;
  virtual Images& images() = 0;
  // How many device pixels one page DIP is on this target: dpi / 96 for a window, the caller's
  // export ratio for an offscreen page, DIP to point for a page of paper. The DPI is applied here
  // and nowhere else, so a backend never multiplies it a second time.
  virtual float pixels_per_dip() const = 0;
};

}  // namespace ofd::render
