#include "render/d2d/d2d_device.hpp"

#include "render/d2d/d2d_canvas.hpp"
#include "render/d2d/d2d_fonts.hpp"
#include "render/d2d/d2d_images.hpp"

namespace ofd::render {

D2dDevice::D2dDevice(D2dCanvas& canvas, D2dFontLibrary& fonts, D2dImages& images,
                     float pixels_per_dip)
    : canvas_(canvas), fonts_(fonts), images_(images), pixels_per_dip_(pixels_per_dip) {}

Canvas& D2dDevice::canvas() { return canvas_; }

FontLibrary& D2dDevice::fonts() { return fonts_; }

Images& D2dDevice::images() { return images_; }

float D2dDevice::pixels_per_dip() const { return pixels_per_dip_; }

}  // namespace ofd::render
