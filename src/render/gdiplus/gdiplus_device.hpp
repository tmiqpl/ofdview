#pragma once

// One GDI+ surface, as the translator sees it: the canvas it draws on, the faces it can draw text
// with, the pictures it has decoded, and how many device pixels one page DIP is there.
//
// A value object: it borrows its three parts and owns nothing, so the backend makes one per frame
// (or per exported page) beside the canvas it points at.

#include "render/device.hpp"

namespace ofd::render {

class GdiPlusCanvas;
class GdiPlusFontLibrary;
class GdiPlusImages;

class GdiPlusDevice final : public Device {
 public:
  // `pixels_per_dip` is the DIP-to-pixel ratio of the surface the canvas draws on -- dpi / 96 for a
  // window, the caller's export ratio for an offscreen page -- and the only place that ratio is
  // applied.
  GdiPlusDevice(GdiPlusCanvas& canvas, GdiPlusFontLibrary& fonts, GdiPlusImages& images,
                float pixels_per_dip);

  Canvas& canvas() override;
  FontLibrary& fonts() override;
  Images& images() override;
  float pixels_per_dip() const override;

 private:
  GdiPlusCanvas& canvas_;
  GdiPlusFontLibrary& fonts_;
  GdiPlusImages& images_;
  float pixels_per_dip_;
};

}  // namespace ofd::render
