#pragma once

// One Direct2D target, as the translator sees it: the canvas it draws on, the faces it can draw
// text with, the pictures it has decoded, and how many device pixels one page DIP is there.
//
// A value object: it borrows its three parts and owns nothing, so the backend makes one per frame
// (or per exported page) beside the canvas it points at.

#include "render/device.hpp"

namespace ofd::render {

class D2dCanvas;
class D2dFontLibrary;
class D2dImages;

class D2dDevice final : public Device {
 public:
  // `pixels_per_dip` is the DIP-to-pixel ratio of the target the canvas draws on -- dpi / 96 for a
  // window, the caller's export ratio for an offscreen page -- and the only place that ratio is
  // applied.
  D2dDevice(D2dCanvas& canvas, D2dFontLibrary& fonts, D2dImages& images, float pixels_per_dip);

  Canvas& canvas() override;
  FontLibrary& fonts() override;
  Images& images() override;
  float pixels_per_dip() const override;

 private:
  D2dCanvas& canvas_;
  D2dFontLibrary& fonts_;
  D2dImages& images_;
  float pixels_per_dip_;
};

}  // namespace ofd::render
