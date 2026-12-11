#pragma once

// The render backend: everything the control and the export path need from a rasteriser,
// without knowing which one it is. A backend owns the window surface, the recovery behind a
// device that leaves it, and the offscreen page export; the caller opens a frame, paints its
// pages through the device it is handed, and ends it.
//
// A backend is fixed for the life of the control: it is chosen once, and there is no way to
// switch one for another afterwards, because everything drawn through it -- fonts, decoded
// images, the surface -- belongs to it.
//
// The window handle puts Windows in this header, as it is in the rest of src/render; src/ofd
// stays platform-free. min/max are kept out of the way for the same reason they are in
// view_core.hpp: the sources around this one use std::min and std::max.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/display_list.hpp"
#include "render/device.hpp"

namespace ofd::render {

enum class BackendKind { Direct2D, GdiPlus };

// The name a kind is reported under, "direct2d" or "gdiplus": lower case, because it is what a
// host reads in a message and what a test run names its backend with.
std::string_view to_string(BackendKind kind) noexcept;

// One page rasterised for export: 4 bytes per pixel in premultiplied B,G,R,A -- the order an
// 0xAARRGGBB word stores -- with rows `stride` bytes apart. `stride` is always width * 4, so a
// backend reading back a surface with padded rows copies them one row at a time.
struct Bitmap {
  int width{0};
  int height{0};
  int stride{0};
  std::vector<std::uint8_t> pixels;
};

// What a window without a usable DPI is measured at, and the DPI every render target works in: the
// control scales DPI itself -- every page is asked for at zoom times dpi / 96 -- so one DIP on a
// target is one pixel, whatever the monitor says.
inline constexpr unsigned kBaseDpi = 96;

// One side of a page `dip` long, at `scale` pixels per DIP, in pixels: rounded to the nearest pixel
// and never less than one, because a page of no pixels is a surface no rasteriser can make. A
// measure that cannot be rounded -- not finite, or too large for an int -- is answered one pixel
// too.
int page_pixels(float dip, float scale) noexcept;
// A bounded raster allocation, shared by the two export paths.
bool raster_dimensions_supported(int width, int height) noexcept;

// The argument check both render_page() implementations open with: clears `*error` and zeroes
// `*out`, and answers false when there is no bitmap to fill or `scale` is not positive and finite,
// writing the message the caller is told. Either pointer may be null, and `*out` is zeroed only
// once there is one.
bool prepare_page_export(float scale, Bitmap* out, std::string* error);

// Copies a decoded surface's pixels into `*out`: `height` rows of `width` four-byte pixels whose
// rows are `source_stride` bytes apart, packed to width * 4. Answers false -- leaving `*out` zeroed
// -- when there is no surface to walk or the request does not describe one: no source, no pixels, or
// a stride shorter than a row.
bool copy_bitmap_rows(const std::uint8_t* source, std::ptrdiff_t source_stride, int width,
                      int height, Bitmap* out);

// Test seam: return false to make create_backend() treat `kind` as unavailable, which is the only way
// to see the fallback on a machine that can create both backends. Null clears it; unset is the
// production behaviour, and the seam is only ever set by a test. It and its reader are
// unsynchronised, which is enough because the control is single-threaded: the seam is set on the
// thread that creates the backend, like every other call into it.
using BackendProbe = bool (*)(BackendKind);
void set_backend_probe_for_testing(BackendProbe probe) noexcept;

class Backend {
 public:
  virtual ~Backend() = default;
  virtual BackendKind kind() const noexcept = 0;
  // Font matching is independent of a window or image target.
  virtual FontLibrary* font_library() noexcept { return nullptr; }

  // Makes the window surface for `hwnd`, `width_px` by `height_px` pixels, at `dpi`. Returns
  // false when the surface cannot be made; a surface that already exists is replaced. An empty
  // client area is not a failure -- there is nothing to present to yet -- and an empty surface
  // only stops a frame from drawing.
  virtual bool attach(HWND hwnd, int width_px, int height_px, unsigned dpi) = 0;
  // Gives the window back: the surface presents to it and must not outlive it. Whatever was
  // built for the window goes with it, so a control that is destroyed and attached again starts
  // from nothing.
  virtual void detach() noexcept = 0;
  // The client area changed size, or the window moved to a monitor of another DPI. Returns false
  // when the surface could not be resized; a lost device is not an error here, it is what
  // needs_surface_recreation() and recreate_surface_after_failure() are for.
  virtual bool resize(int width_px, int height_px, unsigned dpi) = 0;

  // Starts one frame on the window surface for the client area the caller reports -- `width_px` by
  // `height_px` pixels at `dpi` -- and clears it with `background`, 0xAARRGGBB in the order the
  // display list carries. Returns the device to paint the frame's pages through, which stays valid
  // until end_frame(), or null when there is nothing to present to: no window, or an empty client
  // area, which is not a failure. The surface it paints into is `width_px` by `height_px`: one
  // standing at another size is rebuilt for this frame, so what end_frame() presents is the frame's
  // own size and never the previous one scaled or clipped. A surface that cannot be made is null
  // too, and end_frame() answers its failure then, because a window left blank by every frame after
  // it would be worse than one reported as failed.
  virtual Device* begin_frame(int width_px, int height_px, unsigned dpi,
                              std::uint32_t background) = 0;
  // Ends the frame begin_frame() started and presents it. Called exactly once after every
  // begin_frame(), even when painting threw, because both rasterisers pair their begin and end
  // calls. Returns 0 when the frame was presented -- a backend with HRESULTs maps every success to
  // zero, positive statuses included, because a frame that presented is not a failure -- and a
  // non-zero code of its own otherwise, which is what needs_surface_recreation() reads. An
  // end_frame() for a frame that never started answers the status begin_frame() could not start it
  // with, or 0 when there was nothing to present to. A caller that breaks the pairing must not
  // leave the backend broken, and one whose frame had no surface is still told what went wrong.
  // Never throws.
  virtual std::int32_t end_frame() = 0;
  // Whether this backend can recover from `status` by recreating its surface and retrying.
  // Direct2D does this for D2DERR_RECREATE_TARGET; GDI+ does it for any frame failure.
  virtual bool needs_surface_recreation(std::int32_t status) const noexcept = 0;
  // Throws the surface and everything built on it away and builds them again -- the pictures
  // cached for it included. What is not the surface's -- the fonts a document registered -- is
  // kept, so a lost surface does not cost a font parse. The next frame is on a fresh surface; a
  // rebuild that fails leaves nothing to paint on, and that frame reports the failure the way it
  // reports any other.
  virtual void recreate_surface_after_failure() = 0;

  // Drops the per-document state -- the registered embedded fonts and the decoded images --
  // while keeping the window surface. Called on every open() and close(): font registration is
  // append-only and images are keyed by resource id, so both would otherwise carry over from
  // the previous document.
  virtual void reset_document() = 0;

  // Rasterises one page offscreen at `scale` DIP-to-pixel on a white background, for the export
  // API and for the pixel tests. `dpi` is informational: the caller has already folded the DPI
  // into `scale`, so a backend must not apply it a second time. It is there for a backend whose
  // rasteriser works in DIP and has to be told what the caller measured the scale at, and so
  // that the export says which DPI it rendered for. On failure `out` is zeroed and empty, `*error`
  // carries the reason when it is not null, and the result is false.
  virtual bool render_page(const ofd::DisplayList& list, float scale, unsigned dpi, Bitmap* out,
                           std::string* error) = 0;
};

// What a caller's `OFD_BACKEND_*` request means -- the enum's own numeric value, so this layer
// needs no opinion about the public header: the backend to make, and whether the other one will do
// when it cannot be.
struct BackendChoice {
  BackendKind kind{BackendKind::Direct2D};
  bool allow_fallback{true};
};

// AUTO, and any value this build does not know -- a caller built against a header that added a
// backend asks for a document rather than for a refusal -- read the environment and then prefer
// Direct2D with GDI+ behind it. A named backend means exactly that one and no fallback: what a host
// named may be what it is required to run.
BackendChoice choose_backend(std::uint32_t request) noexcept;

// The backend `OFDVIEW_BACKEND` names, or nullopt: the no-API path a test run and a diagnosis in the
// field take. Lower case, the way an OFD_EVENT_BACKEND_SELECTED message spells the name.
std::optional<BackendKind> backend_from_environment() noexcept;

// `requested` Direct2D or GdiPlus: exactly that backend, or nullptr -- never the other one.
// `requested` Direct2D with `allow_fallback`: Direct2D, else GDI+, else nullptr. So GdiPlus is
// never produced for a Direct2D request that did not allow a fallback. `requested` GdiPlus with
// `allow_fallback`: the same as without it -- GDI+ is the end of the chain, so there is nothing
// below it to fall back to and the flag is ignored.
std::unique_ptr<Backend> create_backend(BackendKind requested, bool allow_fallback,
                                        std::string* error);

}  // namespace ofd::render
