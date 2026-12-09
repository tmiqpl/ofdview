#include "render/gdiplus/gdiplus_device.hpp"

#include "render/gdiplus/gdiplus_canvas.hpp"
#include "render/gdiplus/gdiplus_fonts.hpp"
#include "render/gdiplus/gdiplus_images.hpp"

namespace ofd::render {

GdiPlusDevice::GdiPlusDevice(GdiPlusCanvas& canvas, GdiPlusFontLibrary& fonts, GdiPlusImages& images,
                             float pixels_per_dip)
    : canvas_(canvas), fonts_(fonts), images_(images), pixels_per_dip_(pixels_per_dip) {}

Canvas& GdiPlusDevice::canvas() { return canvas_; }

FontLibrary& GdiPlusDevice::fonts() { return fonts_; }

Images& GdiPlusDevice::images() { return images_; }

float GdiPlusDevice::pixels_per_dip() const { return pixels_per_dip_; }

}  // namespace ofd::render
