// Tests for backend selection -- which backend create_backend() hands back for which request, and what a
// request it cannot satisfy reports -- and for the Direct2D backend's port of the control's
// painting, attaching and export code. Everything here runs headless: the page renders go to
// bitmaps, and the window the surface tests attach to is a WS_POPUP that is never shown.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "dwrite_baseline.hpp"
#include "frame.hpp"
#include "ofd/display_list.hpp"
#include "ofd/paint_page.hpp"
#include "ofd/path_data.hpp"
#include "ofd_fixture.hpp"
#include "ofdview/ofdview.h"
#include "pixel.hpp"
#include "render/backend.hpp"
#include "render/system_module.hpp"
#include "render/d2d/d2d_backend.hpp"
#include "render/d2d/d2d_fonts.hpp"
#include "render/gdiplus/gdiplus_backend.hpp"
#include "test_framework.hpp"
#include "view/view_core.hpp"
#include "window_host.hpp"

namespace {

using ofd::DisplayList;
using ofd::GlyphRunItem;
using ofd::ImageItem;
using ofd::ImageRequest;
using ofd::PagePlacement;
using ofd::PathItem;
using ofd::PathSeg;
using ofd::render::Backend;
using ofd::render::BackendKind;
using ofd::render::Bitmap;
using ofd::render::D2dBackend;
using ofd::render::GdiPlusBackend;
using ofd::render::create_backend;
using ofd::render::set_backend_probe_for_testing;
using ofd::render::set_missing_module_probe_for_testing;
using ofd::render::to_string;
using ofd::test::Frame;
using ofd::test::MessageWindow;
using ofd::test::render_display_list;

// 0xAARRGGBB, the order the display list carries.
constexpr std::uint32_t kRed = 0xFFFF0000;
constexpr std::uint32_t kGreen = 0xFF00FF00;
constexpr std::uint32_t kBlue = 0xFF0000FF;
constexpr std::uint32_t kBlack = 0xFF000000;

// What the harness allows a channel to differ by: two devices drawing the same list have to
// agree to the last bit or two of antialiasing, and a real difference in geometry is far bigger.
constexpr int kTolerance = 2;

// A pixel is ink when it is clearly darker than the white canvas: antialiased edges are neither.
constexpr int kInkThreshold = 128;

// Refuses every backend for as long as it exists, and clears the probe however the test ends: a
// probe left in place would make every later create_backend() in the run fail.
struct ProbeRefusal {
  ProbeRefusal() { set_backend_probe_for_testing(+[](BackendKind) { return false; }); }
  ProbeRefusal(const ProbeRefusal&) = delete;
  ProbeRefusal& operator=(const ProbeRefusal&) = delete;
  ~ProbeRefusal() { set_backend_probe_for_testing(nullptr); }
};

// Refuses Direct2D and nothing else, for as long as it exists: what a machine whose Direct2D
// factory cannot start looks like to create_backend().
struct Direct2dRefusal {
  Direct2dRefusal() {
    set_backend_probe_for_testing(+[](BackendKind kind) { return kind != BackendKind::Direct2D; });
  }
  Direct2dRefusal(const Direct2dRefusal&) = delete;
  Direct2dRefusal& operator=(const Direct2dRefusal&) = delete;
  ~Direct2dRefusal() { set_backend_probe_for_testing(nullptr); }
};

// Reports `module` as not installed for as long as it exists, which is what a machine without
// Direct2D or DirectWrite looks like to the code that resolves them at run time.
struct MissingLibrary {
  explicit MissingLibrary(const wchar_t* module) {
    wanted = module;
    // Compared by text, not by address: two literals for the same DLL need not be one pointer, and
    // a probe that quietly matched nothing would let the test pass on the machine it is about.
    set_missing_module_probe_for_testing(
        +[](const wchar_t* module) { return ::wcscmp(module, wanted) == 0; });
  }
  MissingLibrary(const MissingLibrary&) = delete;
  MissingLibrary& operator=(const MissingLibrary&) = delete;
  ~MissingLibrary() { set_missing_module_probe_for_testing(nullptr); }

  static inline const wchar_t* wanted = nullptr;
};

// Refuses GDI+ and nothing else, for as long as it exists: the probe that tells a GdiPlus request
// apart from a Direct2D one that fell back.
struct GdiPlusRefusal {
  GdiPlusRefusal() {
    set_backend_probe_for_testing(+[](BackendKind kind) { return kind != BackendKind::GdiPlus; });
  }
  GdiPlusRefusal(const GdiPlusRefusal&) = delete;
  GdiPlusRefusal& operator=(const GdiPlusRefusal&) = delete;
  ~GdiPlusRefusal() { set_backend_probe_for_testing(nullptr); }
};

// The harness's font library: the backend brings its own, so a text run compared across the two is
// two libraries drawing the same glyphs with the same DirectWrite factory type.
ofd::render::D2dFontLibrary& harness_fonts() {
  static ofd::render::D2dFontLibrary library;
  return library;
}

// An axis-aligned rectangle as one closed subpath: move, three lines, close.
PathItem filled_rect(float left, float top, float right, float bottom, std::uint32_t colour) {
  PathItem path;
  path.segs = {
      PathSeg{PathSeg::Kind::MoveTo, {left, top}},
      PathSeg{PathSeg::Kind::LineTo, {right, top}},
      PathSeg{PathSeg::Kind::LineTo, {right, bottom}},
      PathSeg{PathSeg::Kind::LineTo, {left, bottom}},
      PathSeg{PathSeg::Kind::Close, {}},
  };
  path.fill = colour;
  return path;
}

GlyphRunItem text_run(std::string utf8, float size_dip, float origin_x, float origin_y) {
  GlyphRunItem run;
  run.font_family = "Segoe UI";
  run.size_dip = size_dip;
  run.utf8 = std::move(utf8);
  run.origin_x = origin_x;
  run.origin_y = origin_y;
  run.color_bgra = kBlack;
  return run;
}

// One page with two filled paths and a line of text on it: the two renders then have to agree
// about geometry and glyphs, not merely about the white background they both start from.
DisplayList ink_page() {
  DisplayList list;
  list.width_dip = 160.0f;
  list.height_dip = 120.0f;
  list.items.push_back(filled_rect(10.0f, 10.0f, 60.0f, 50.0f, kRed));
  list.items.push_back(filled_rect(70.0f, 20.0f, 150.0f, 40.0f, kBlue));
  list.items.push_back(text_run("Page", 24.0f, 12.0f, 90.0f));
  return list;
}

// One page with a path, an image and a line of text on it: one item of each kind the two backends
// rasterise differently, so comparing what each drew is comparing all three.
DisplayList mixed_page() {
  DisplayList list;
  list.width_dip = 200.0f;
  list.height_dip = 200.0f;
  list.items.push_back(filled_rect(10.0f, 10.0f, 70.0f, 50.0f, kRed));
  list.images.push_back(ImageRequest{"Image_0", ofd::test::encode_png_red_4x4()});
  ImageItem image;
  image.image_index = 0;
  image.dest_x = 100.0f;
  image.dest_y = 10.0f;
  image.dest_w = 64.0f;
  image.dest_h = 64.0f;
  list.items.push_back(image);
  list.items.push_back(text_run("Page", 24.0f, 12.0f, 160.0f));
  return list;
}

// The four bytes of pixel (x, y) in a backend bitmap, whose rows are `stride` bytes apart.
const std::uint8_t* pixel_at(const Bitmap& bitmap, int x, int y) {
  if (x < 0 || y < 0 || x >= bitmap.width || y >= bitmap.height || bitmap.stride <= 0) {
    return nullptr;
  }
  return bitmap.pixels.data() +
         static_cast<std::size_t>(y) * static_cast<std::size_t>(bitmap.stride) +
         static_cast<std::size_t>(x) * 4;
}

// Pixels whose four channels are not all within kTolerance of the reference: two blank canvases
// would match perfectly, so every test that compares also asserts the ink below.
int mismatched_pixels(const Bitmap& actual, const ofd::test::Bitmap& expected) {
  int mismatched = 0;
  for (int y = 0; y < expected.h; ++y) {
    for (int x = 0; x < expected.w; ++x) {
      const std::uint8_t* const drawn = pixel_at(actual, x, y);
      const std::uint8_t* const reference = expected.at(x, y);
      if (drawn == nullptr || reference == nullptr) {
        ++mismatched;
        continue;
      }
      for (int channel = 0; channel < 4; ++channel) {
        if (std::abs(static_cast<int>(drawn[channel]) - static_cast<int>(reference[channel])) >
            kTolerance) {
          ++mismatched;
          break;
        }
      }
    }
  }
  return mismatched;
}

// The pixels clearly darker than the white canvas: proof that a page was drawn rather than left
// blank.
int count_ink(const Bitmap& bitmap) {
  int count = 0;
  for (int y = 0; y < bitmap.height; ++y) {
    for (int x = 0; x < bitmap.width; ++x) {
      const std::uint8_t* const pixel = pixel_at(bitmap, x, y);
      if (pixel != nullptr && pixel[2] < kInkThreshold && pixel[1] < kInkThreshold &&
          pixel[0] < kInkThreshold) {
        ++count;
      }
    }
  }
  return count;
}

// Where a page's contents ended up: the box around everything that is not the white canvas. Colour
// is not part of it -- a red path and a blue one are both ink on a page -- because the question is
// where the contents are, which is what two rasterisers have to agree about.
struct InkBounds {
  int left{0};
  int top{0};
  int right{-1};
  int bottom{-1};
  bool empty() const { return right < left || bottom < top; }
};

InkBounds ink_bounds(const ofd::test::Bitmap& bitmap) {
  InkBounds box;
  for (int y = 0; y < bitmap.h; ++y) {
    for (int x = 0; x < bitmap.w; ++x) {
      const std::uint8_t* const pixel = bitmap.at(x, y);
      if (pixel == nullptr || (pixel[0] >= 250 && pixel[1] >= 250 && pixel[2] >= 250)) {
        continue;
      }
      if (box.empty()) {
        box = InkBounds{x, y, x, y};
      } else {
        box.left = x < box.left ? x : box.left;
        box.top = y < box.top ? y : box.top;
        box.right = x > box.right ? x : box.right;
        box.bottom = y > box.bottom ? y : box.bottom;
      }
    }
  }
  return box;
}

// The pixels of a backend bitmap whose blue, green, red and alpha bytes are all exactly the given
// ones: the question a background test asks of a surface, where no antialiasing can be involved.
int count_pixels_of(const Bitmap& bitmap, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
  int count = 0;
  for (int y = 0; y < bitmap.height; ++y) {
    for (int x = 0; x < bitmap.width; ++x) {
      const std::uint8_t* const pixel = pixel_at(bitmap, x, y);
      if (pixel != nullptr && pixel[0] == b && pixel[1] == g && pixel[2] == r && pixel[3] == 255) {
        ++count;
      }
    }
  }
  return count;
}

// The frame the surface tests present: one page at the window's top-left, at 1:1.
Frame one_page_frame(const DisplayList& list, PagePlacement* placement) {
  *placement = PagePlacement{&list, 0.0f, 0.0f, 1.0f};
  return Frame{std::span<const PagePlacement>(placement, 1), 0xFFFFFFFFu};
}

// One frame the way a caller makes one: begin_frame() at the client area the backend was attached
// at, a paint_page() per placement, then end_frame() -- the same three steps the control runs. The
// status is end_frame()'s, with a page the translator threw on reported as the generic failure a
// canvas that threw inside a frame used to be. `dpi` is 96 in every case here, which is what the
// attach calls in this file use.
std::int32_t paint_frame(Backend& backend, const Frame& frame, int width_px, int height_px,
                         unsigned dpi = 96) {
  ofd::render::Device* const device =
      backend.begin_frame(width_px, height_px, dpi, frame.background_bgra);
  bool page_failed = false;
  if (device != nullptr) {
    for (const PagePlacement& page : frame.pages) {
      if (page.list == nullptr) {
        continue;
      }
      try {
        ofd::paint_page(*page.list, *device, page);
      } catch (const std::exception&) {
        page_failed = true;
      }
    }
  }
  const std::int32_t status = backend.end_frame();
  return page_failed && status == 0 ? E_FAIL : status;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// The Direct2D backend. The cases that make a real Direct2D render target -- a window surface this
// process owns -- carry the Direct2D marker and are skipped by a run that is the GDI+ entry's,
// rather than failing on a machine whose Direct2D cannot make one, which is what the second backend
// exists for. The probe and naming cases below need no surface and run in both entries.
// ---------------------------------------------------------------------------------------------

TEST_REQUIRES_BACKEND(Direct2D, backend_creates_direct2d) {
  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::Direct2D, false, &error);
  REQUIRE(backend != nullptr);
  CHECK(error.empty());
  CHECK(backend->kind() == BackendKind::Direct2D);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_win7_direct2d_paints_window_and_bitmap) {
  const ofd::test::BaseDirectWrite base_only;
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  std::string error;
  const auto backend = create_backend(BackendKind::Direct2D, false, &error);
  if (backend == nullptr) throw std::runtime_error(error);
  REQUIRE(backend->kind() == BackendKind::Direct2D);
  REQUIRE(backend->attach(host.get(), 200, 200, 96));
  const DisplayList list = mixed_page();
  PagePlacement placement;
  const Frame frame = one_page_frame(list, &placement);
  CHECK_EQ(paint_frame(*backend, frame, 200, 200), S_OK);

  Bitmap bitmap;
  REQUIRE(backend->render_page(list, 1.0f, 96, &bitmap, &error));
  CHECK(count_ink(bitmap) > 50);  // black text; both other objects are red
  const auto* image = pixel_at(bitmap, 120, 40);
  REQUIRE(image != nullptr);
  CHECK(image[2] > 200 && image[1] < 60 && image[0] < 60);
}

TEST(backend_probe_can_refuse_direct2d) {
  const ProbeRefusal refused;
  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::Direct2D, false, &error);
  CHECK(backend == nullptr);
  CHECK(!error.empty());
}

TEST(backend_to_string_names_the_kinds) {
  CHECK_EQ(to_string(BackendKind::Direct2D), std::string_view{"direct2d"});
  CHECK_EQ(to_string(BackendKind::GdiPlus), std::string_view{"gdiplus"});
}

TEST_REQUIRES_BACKEND(Direct2D, backend_render_page_matches_the_renderer) {
  // The port has to render what the control's renderer renders: the same display list through the
  // backend and through the offscreen harness, pixel for pixel, on two devices.
  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::Direct2D, false, &error);
  REQUIRE(backend != nullptr);

  const DisplayList list = ink_page();
  Bitmap rendered;
  REQUIRE(backend->render_page(list, 1.0f, 96, &rendered, &error));
  CHECK(error.empty());

  const ofd::test::Bitmap reference = render_display_list(list, 1.0f, &harness_fonts());
  REQUIRE(rendered.width == reference.w);
  REQUIRE(rendered.height == reference.h);
  CHECK_EQ(mismatched_pixels(rendered, reference), 0);

  // Two blank images would also match: the page has to carry the ink it puts on itself.
  CHECK(count_ink(rendered) > 0);
  CHECK(ofd::test::count_pixels_near(reference, 255, 0, 0, kTolerance) > 0);
  CHECK(ofd::test::count_pixels_near(reference, 255, 255, 255, 0) > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_render_page_exports_bgra_over_white) {
  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::Direct2D, false, &error);
  REQUIRE(backend != nullptr);

  Bitmap rendered;
  REQUIRE(backend->render_page(ink_page(), 1.0f, 96, &rendered, &error));
  CHECK_EQ(rendered.stride, rendered.width * 4);
  CHECK_EQ(rendered.pixels.size(),
           static_cast<std::size_t>(rendered.width) * rendered.height * 4u);
  // The paper is opaque white, and premultiplied white is four 0xFF bytes.
  const std::uint8_t* const corner = pixel_at(rendered, 0, 0);
  REQUIRE(corner != nullptr);
  CHECK_EQ(static_cast<int>(corner[3]), 255);
  CHECK_EQ(static_cast<int>(corner[2]), 255);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_paint_then_export_then_paint_draws_the_image_each_time) {
  // The window surface and the export are two render targets, and a Direct2D 1.0 bitmap belongs
  // to the target that made it: painting, exporting and painting again has to make the pictures
  // for each one, or the frame fails and the export comes out blank.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::Direct2D, false, &error);
  REQUIRE(backend != nullptr);
  REQUIRE(backend->attach(host.get(), 200, 200, 96));

  const DisplayList list = mixed_page();
  PagePlacement placement;
  const Frame frame = one_page_frame(list, &placement);
  CHECK_EQ(paint_frame(*backend, frame, 200, 200), S_OK);

  Bitmap exported;
  REQUIRE(backend->render_page(list, 1.0f, 96, &exported, &error));
  const std::uint8_t* const inside = pixel_at(exported, 120, 40);
  REQUIRE(inside != nullptr);
  CHECK(inside[2] > 200);  // red
  CHECK(inside[1] < 60);
  CHECK(inside[0] < 60);

  // The window paints again on bitmaps of its own, not on the exporter's.
  CHECK_EQ(paint_frame(*backend, frame, 200, 200), S_OK);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_render_page_reports_size_stride_and_dpi) {
  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::Direct2D, false, &error);
  REQUIRE(backend != nullptr);

  const DisplayList list = ink_page();
  const float scale = 1.5f;
  Bitmap rendered;
  // The DPI is informational -- the caller has already folded it into the scale -- so a render at
  // 144 DPI is the page at 1.5 times its DIP, and nothing gets scaled twice.
  REQUIRE(backend->render_page(list, scale, 144, &rendered, &error));
  CHECK(error.empty());

  CHECK_EQ(rendered.width, static_cast<int>(std::lround(list.width_dip * scale)));
  CHECK_EQ(rendered.height, static_cast<int>(std::lround(list.height_dip * scale)));
  CHECK_EQ(rendered.stride, rendered.width * 4);
  CHECK_EQ(rendered.pixels.size(),
           static_cast<std::size_t>(rendered.stride) * static_cast<std::size_t>(rendered.height));

  // The canvas starts opaque white and every draw is over it, so nothing in the export is
  // translucent: an export is a page, not a layer to be composited later.
  int translucent = 0;
  for (int y = 0; y < rendered.height; ++y) {
    for (int x = 0; x < rendered.width; ++x) {
      const std::uint8_t* const pixel = pixel_at(rendered, x, y);
      if (pixel == nullptr || pixel[3] != 255) {
        ++translucent;
      }
    }
  }
  CHECK_EQ(translucent, 0);
  CHECK(count_ink(rendered) > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_attach_paint_resize_and_detach) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::Direct2D, false, &error);
  REQUIRE(backend != nullptr);

  const DisplayList list = ink_page();
  PagePlacement placement;
  const Frame frame = one_page_frame(list, &placement);

  REQUIRE(backend->attach(host.get(), 320, 240, 96));
  const std::int32_t painted = paint_frame(*backend, frame, 320, 240);
  CHECK_EQ(painted, S_OK);
  CHECK(!backend->needs_surface_recreation(painted));

  // A resize takes the surface with it, and the frame after it presents again.
  REQUIRE(backend->resize(400, 300, 96));
  const std::int32_t resized = paint_frame(*backend, frame, 400, 300);
  CHECK_EQ(resized, S_OK);
  CHECK(!backend->needs_surface_recreation(resized));

  backend->detach();
  // A detached backend has no window to present to: the frame goes nowhere, which is not a
  // failure to report, and the window handle it was given is not reached for again.
  const std::int32_t detached = paint_frame(*backend, frame, 400, 300);
  CHECK_EQ(detached, S_OK);
  CHECK(!backend->needs_surface_recreation(detached));
}

TEST_REQUIRES_BACKEND(Direct2D, backend_attach_with_empty_client_is_not_a_failure) {
  // A control is created before it is sized: a 0 x 0 client area means "no surface yet", not a
  // failed attach, and a frame drawn into it has nowhere to go rather than a failure to report.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  D2dBackend backend;
  CHECK(backend.attach(host.get(), 0, 0, 96));
  CHECK(!backend.has_surface_for_testing());

  PagePlacement placement;
  const DisplayList list = ink_page();
  const Frame frame = one_page_frame(list, &placement);
  CHECK_EQ(paint_frame(backend, frame, 0, 0), S_OK);
  CHECK(!backend.has_surface_for_testing());  // still nothing to paint into until it is sized

  REQUIRE(backend.resize(320, 240, 96));
  CHECK_EQ(paint_frame(backend, frame, 320, 240), S_OK);
  CHECK(backend.has_surface_for_testing());
}

TEST_REQUIRES_BACKEND(Direct2D, backend_begin_frame_rebuilds_a_surface_of_another_size) {
  // The control resizes on WM_SIZE, but begin_frame is the call that owns the frame's surface, and
  // a surface at the old size presents a clipped picture as a success. Each frame is asked for at
  // the size it will present.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  D2dBackend backend;
  REQUIRE(backend.attach(host.get(), 320, 240, 96));

  const DisplayList list = ink_page();
  PagePlacement placement;
  const Frame frame = one_page_frame(list, &placement);
  CHECK_EQ(paint_frame(backend, frame, 320, 240), S_OK);
  REQUIRE(backend.target_for_testing() != nullptr);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().width, 320u);

  // A frame that grows, asked for without resize(): the surface follows the frame.
  CHECK_EQ(paint_frame(backend, frame, 400, 300), S_OK);
  REQUIRE(backend.target_for_testing() != nullptr);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().width, 400u);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().height, 300u);

  // And one that shrinks: a comparison written only as "bigger" would pass the check above.
  CHECK_EQ(paint_frame(backend, frame, 200, 150), S_OK);
  REQUIRE(backend.target_for_testing() != nullptr);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().width, 200u);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().height, 150u);

  // An empty client area is not a frame: begin_frame() answers no device, so the frame draws
  // nothing, the surface it had is still there afterwards at the size it had, and the next real
  // frame is painted at its own size.
  const Frame empty_host_frame{std::span<const PagePlacement>(), 0xFFFFFFFFu};
  CHECK_EQ(paint_frame(backend, empty_host_frame, 0, 0), S_OK);
  CHECK(backend.has_surface_for_testing());
  REQUIRE(backend.target_for_testing() != nullptr);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().width, 200u);
  CHECK_EQ(paint_frame(backend, frame, 640, 480), S_OK);
  REQUIRE(backend.target_for_testing() != nullptr);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().width, 640u);
  CHECK_EQ(backend.target_for_testing()->GetPixelSize().height, 480u);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_begin_frame_reports_a_rebuild_it_cannot_make) {
  // A frame that needs a new surface and cannot get one is the failure the first frame reports,
  // and the surface it could not make is gone rather than standing at the old size pretending to
  // be the frame's.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  D2dBackend backend;
  REQUIRE(backend.attach(host.get(), 320, 240, 96));

  const DisplayList list = ink_page();
  PagePlacement placement;
  const Frame frame = one_page_frame(list, &placement);
  CHECK_EQ(paint_frame(backend, frame, 320, 240), S_OK);

  backend.set_target_failure_for_testing(true);
  CHECK(paint_frame(backend, frame, 400, 300) != S_OK);
  CHECK(!backend.has_surface_for_testing());
}

// ---------------------------------------------------------------------------------------------
// The frame seam. begin_frame() answers the surface to paint through, or nothing when there is
// nowhere to present to; end_frame() presents the frame and answers its status; and a caller that
// breaks the once-per-begin rule is answered rather than left with a backend that cannot paint the
// frame after it.
// ---------------------------------------------------------------------------------------------

TEST_REQUIRES_BACKEND(Direct2D, a_frame_needs_no_surface_and_says_so_without_failing) {
  // A control makes its backend before it is shown, sized or given a window, so the first frame a
  // backend is asked for is one it has nothing to present to. begin_frame() answers null -- no
  // window is a frame with nothing to say, not a failure -- and end_frame() is still made, and
  // answers 0, the way a frame that reached the window does. This is the interface's own promise,
  // so both rasterisers are asked it: this case is Direct2D's, and the plain one below is GDI+'s,
  // so the GDI+ entry -- where this case is skipped -- runs it as well.
  D2dBackend direct2d;
  CHECK(direct2d.begin_frame(200, 200, 96, 0xFFFFFFFFu) == nullptr);
  CHECK_EQ(direct2d.end_frame(), 0);
  CHECK(!direct2d.needs_surface_recreation(0));
}

TEST(a_gdiplus_frame_needs_no_surface_and_says_so_without_failing) {
  // The same promise, asked of the other rasteriser.
  GdiPlusBackend gdiplus;
  CHECK(gdiplus.begin_frame(200, 200, 96, 0xFFFFFFFFu) == nullptr);
  CHECK_EQ(gdiplus.end_frame(), 0);
  CHECK(!gdiplus.needs_surface_recreation(0));
}

TEST(end_frame_reports_a_frame_that_was_drawn) {
  // What begin_frame() hands back is the surface itself, so a page painted through it is on the
  // buffer end_frame() presents: the status is 0, and the ink and the frame's background are both
  // there to read. A status-only test would pass on a surface that never took the page. The GDI+
  // surface can be read back, which is why this case is its backend's.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  GdiPlusBackend backend;
  REQUIRE(backend.attach(host.get(), 96, 80, 96));

  DisplayList page;
  page.width_dip = 96.0f;
  page.height_dip = 80.0f;
  page.items.push_back(filled_rect(10.0f, 10.0f, 60.0f, 50.0f, kRed));
  // At (20, 10) DIP and no zoom, the rectangle covers device (30, 20) to (79, 59).
  const PagePlacement placed{&page, 20.0f, 10.0f, 1.0f};

  ofd::render::Device* const device = backend.begin_frame(96, 80, 96, kGreen);
  REQUIRE(device != nullptr);
  static_cast<void>(ofd::paint_page(page, *device, placed));
  CHECK_EQ(backend.end_frame(), 0);

  Bitmap surface;
  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  const std::uint8_t* const inside = pixel_at(surface, 35, 30);
  REQUIRE(inside != nullptr);
  CHECK(inside[2] > 200);  // the page's red
  CHECK(inside[1] < 60);
  // And the background the frame began with is everywhere the page put no ink.
  const std::uint8_t* const outside = pixel_at(surface, 5, 5);
  REQUIRE(outside != nullptr);
  CHECK(outside[1] > 200);  // the frame's green
  CHECK(outside[0] < 60);
}

TEST(a_frame_that_ends_twice_is_not_a_crash_and_the_second_answer_is_the_surfaces) {
  // The contract is one end_frame() per begin_frame(). A caller that ends a second time is not
  // following it, and the backend has to answer rather than crash: with nothing left to present
  // the answer is 0, the surface is left as it is, and the pair after it paints as though the
  // broken one had never been made.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  GdiPlusBackend backend;
  REQUIRE(backend.attach(host.get(), 32, 24, 96));

  DisplayList page;
  page.width_dip = 32.0f;
  page.height_dip = 24.0f;
  page.items.push_back(filled_rect(4.0f, 4.0f, 20.0f, 16.0f, kBlue));
  const PagePlacement placed{&page, 0.0f, 0.0f, 1.0f};

  ofd::render::Device* device = backend.begin_frame(32, 24, 96, kGreen);
  REQUIRE(device != nullptr);
  static_cast<void>(ofd::paint_page(page, *device, placed));
  REQUIRE(backend.end_frame() == 0);
  // The second end: nothing is left to present, so there is nothing to fail.
  CHECK_EQ(backend.end_frame(), 0);

  // And the surface is not left in a state that cannot paint: the next pair is a whole frame.
  device = backend.begin_frame(32, 24, 96, kRed);
  REQUIRE(device != nullptr);
  static_cast<void>(ofd::paint_page(page, *device, placed));
  CHECK_EQ(backend.end_frame(), 0);

  Bitmap surface;
  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  // The second frame's background, not the first's: the pair after the broken one really painted.
  const std::uint8_t* const background = pixel_at(surface, 1, 1);
  REQUIRE(background != nullptr);
  CHECK(background[2] > 200);  // the second frame's red
  CHECK(background[0] < 60);
  const std::uint8_t* const inside = pixel_at(surface, 10, 10);
  REQUIRE(inside != nullptr);
  CHECK(inside[0] > 200);  // the page's blue
  CHECK(inside[2] < 60);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_lost_is_only_recreate_target) {
  // A Direct2D 1.0 render target reports a device that left it with one status, and that is the
  // only one the caller is told to recover from.
  D2dBackend backend;
  CHECK(backend.needs_surface_recreation(D2DERR_RECREATE_TARGET));
  CHECK(!backend.needs_surface_recreation(S_OK));
  CHECK(!backend.needs_surface_recreation(E_FAIL));
  // The DXGI statuses the 1.1 port also recovered from are not accepted any more: nothing in this
  // backend speaks DXGI. 0x887A0005 is the old DXGI_ERROR_DEVICE_REMOVED.
  CHECK(!backend.needs_surface_recreation(static_cast<std::int32_t>(0x887A0005)));
}

TEST_REQUIRES_BACKEND(Direct2D, backend_recover_rebuilds_the_surface_and_keeps_the_fonts) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  D2dBackend backend;
  const DisplayList list = ink_page();
  PagePlacement placement;
  const Frame frame = one_page_frame(list, &placement);
  REQUIRE(backend.attach(host.get(), 320, 240, 96));
  CHECK_EQ(paint_frame(backend, frame, 320, 240), S_OK);

  // Held, so the allocator cannot hand the rebuilt target the same address -- otherwise "a
  // different surface" would only be a coincidence.
  Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> before_target = backend.target_for_testing();
  ofd::render::D2dFontLibrary* const before_fonts = backend.fonts_for_testing();
  REQUIRE(before_target != nullptr);
  REQUIRE(before_fonts != nullptr);

  // Recovery rebuilds the surface and its pictures, so the next frame paints on the new
  // surface. The font library holds no render target, so the fonts are not registered again.
  backend.recreate_surface_after_failure();
  REQUIRE(backend.target_for_testing() != nullptr);
  CHECK(backend.target_for_testing() != before_target.Get());
  CHECK(backend.fonts_for_testing() == before_fonts);
  CHECK_EQ(paint_frame(backend, frame, 320, 240), S_OK);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_recover_drops_the_pictures_the_old_surface_made) {
  // The pictures a page draws are cached for the surface that drew them, and recovery throws that
  // surface away -- so the frame after it has to make them again. A stale bitmap would be refused
  // by the new target, which fails the whole frame.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  D2dBackend backend;
  const DisplayList list = mixed_page();  // a path, a picture and a line of text
  PagePlacement placement;
  const Frame frame = one_page_frame(list, &placement);
  REQUIRE(backend.attach(host.get(), 200, 200, 96));
  CHECK_EQ(paint_frame(backend, frame, 200, 200), S_OK);

  backend.recreate_surface_after_failure();
  CHECK_EQ(paint_frame(backend, frame, 200, 200), S_OK);

  // And the picture is still on the page, not merely a frame that reported success.
  Bitmap exported;
  std::string error;
  REQUIRE(backend.render_page(list, 1.0f, 96, &exported, &error));
  const std::uint8_t* const inside = pixel_at(exported, 120, 40);
  REQUIRE(inside != nullptr);
  CHECK(inside[2] > 200);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_failed_recover_leaves_nothing_to_paint_on) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  D2dBackend backend;
  const DisplayList list = ink_page();
  PagePlacement placement;
  const Frame frame = one_page_frame(list, &placement);
  REQUIRE(backend.attach(host.get(), 320, 240, 96));
  REQUIRE(paint_frame(backend, frame, 320, 240) == S_OK);

  // A surface that cannot be made is the one thing recovery can fail at. It lasts until it is
  // cleared, so the paint after the failed recovery is the paint under test: it must report that
  // it has nothing to draw on, not present a white frame and call it a success.
  backend.set_target_failure_for_testing(true);
  backend.recreate_surface_after_failure();
  CHECK(backend.target_for_testing() == nullptr);
  const std::int32_t after_failed_recover = paint_frame(backend, frame, 320, 240);
  CHECK(after_failed_recover != S_OK);
  // Nothing was presented, so there is no surface to have been lost either.
  CHECK(!backend.needs_surface_recreation(after_failed_recover));

  // The failure is not sticky: once the surface can be made again, a single paint builds it.
  backend.set_target_failure_for_testing(false);
  CHECK_EQ(paint_frame(backend, frame, 320, 240), S_OK);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_paint_repairs_what_a_failed_reset_left_behind) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  D2dBackend backend;
  const DisplayList list = ink_page();
  PagePlacement placement;
  const Frame frame = one_page_frame(list, &placement);
  REQUIRE(backend.attach(host.get(), 320, 240, 96));
  REQUIRE(paint_frame(backend, frame, 320, 240) == S_OK);

  // The other half-built shape: a surface with nothing drawable built beside it. reset_document()
  // builds the font library and the picture store in place -- it keeps the surface -- so a build
  // that fails part-way leaves exactly that. A frame drawn on it would be blank, and it must say so
  // rather than present the empty surface.
  backend.set_rebuild_failure_for_testing(true);
  bool threw = false;
  try {
    backend.reset_document();
  } catch (const std::exception&) {
    threw = true;
  }
  CHECK(threw);

  const std::int32_t after_failed_reset = paint_frame(backend, frame, 320, 240);
  CHECK(after_failed_reset != S_OK);
  CHECK(!backend.needs_surface_recreation(after_failed_reset));

  backend.set_rebuild_failure_for_testing(false);
  CHECK_EQ(paint_frame(backend, frame, 320, 240), S_OK);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_both_backends_clip_an_object_to_its_own_clip) {
  // A square painted and clipped to a triangle: the pixels on the triangle are inked and the
  // corner the triangle does not reach is not. Without the clip the square shows whole, which is
  // what the timeline's arrow looked like before.
  constexpr float kScale = 1.0f;
  DisplayList list;
  list.width_dip = 60.0f;
  list.height_dip = 60.0f;

  ofd::ClipItem clip;
  clip.segs = {ofd::PathSeg{ofd::PathSeg::Kind::MoveTo, {5.0f, 55.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {55.0f, 30.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {5.0f, 5.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::Close, {}}};
  list.items.push_back(clip);

  ofd::PathItem square;
  square.segs = {ofd::PathSeg{ofd::PathSeg::Kind::MoveTo, {5.0f, 5.0f}},
                 ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {55.0f, 5.0f}},
                 ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {55.0f, 55.0f}},
                 ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {5.0f, 55.0f}},
                 ofd::PathSeg{ofd::PathSeg::Kind::Close, {}}};
  square.fill = 0xFFFF0000u;
  list.items.push_back(square);
  list.items.push_back(ofd::ClipPopItem{});

  for (const ofd::render::BackendKind kind :
       {ofd::render::BackendKind::Direct2D, ofd::render::BackendKind::GdiPlus}) {
    const ofd::test::Bitmap bitmap = ofd::test::render_page_with(kind, list, kScale);
    REQUIRE(bitmap.w == 60);
    REQUIRE(bitmap.h == 60);
    // Inside the triangle, just right of its left edge.
    const std::uint8_t* const inside = bitmap.at(12, 30);
    REQUIRE(inside != nullptr);
    CHECK(inside[2] > 200);
    CHECK(inside[0] < 60);
    // The top right corner of the square, which the triangle does not cover.
    const std::uint8_t* const outside = bitmap.at(50, 10);
    REQUIRE(outside != nullptr);
    CHECK(outside[0] > 200);
    CHECK(outside[2] > 200);
  }
}

TEST_REQUIRES_BACKEND(Direct2D, backend_both_backends_clip_a_rectangle_at_the_targets_scale) {
  // A clip whose region is a rectangle needs no mask: Direct2D clips an axis-aligned rectangle
  // without an intermediate surface, and a layer costs one. Every object Boundary is such a
  // rectangle -- a page of converted text carries one per glyph -- so the fast path is the common
  // case, and it has to place the rectangle in the target's own pixels: the box here is page DIP
  // 20..60 and the target draws at 2x, so the ink stays inside device 40..120.
  constexpr float kScale = 2.0f;
  DisplayList list;
  list.width_dip = 60.0f;
  list.height_dip = 60.0f;

  ofd::ClipItem clip;
  clip.segs = {ofd::PathSeg{ofd::PathSeg::Kind::MoveTo, {20.0f, 20.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {60.0f, 20.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {60.0f, 60.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {20.0f, 60.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::Close, {}}};
  list.items.push_back(clip);

  // The square runs past the clip's top and left edges, so a pixel outside the clip that would be
  // red without it, and one inside it, is what the case asserts.
  ofd::PathItem square;
  square.segs = {ofd::PathSeg{ofd::PathSeg::Kind::MoveTo, {0.0f, 0.0f}},
                 ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {55.0f, 0.0f}},
                 ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {55.0f, 55.0f}},
                 ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {0.0f, 55.0f}},
                 ofd::PathSeg{ofd::PathSeg::Kind::Close, {}}};
  square.fill = 0xFFFF0000u;
  list.items.push_back(square);
  list.items.push_back(ofd::ClipPopItem{});

  for (const ofd::render::BackendKind kind :
       {ofd::render::BackendKind::Direct2D, ofd::render::BackendKind::GdiPlus}) {
    const ofd::test::Bitmap bitmap = ofd::test::render_page_with(kind, list, kScale);
    REQUIRE(bitmap.w == 120);
    REQUIRE(bitmap.h == 120);
    // Page DIP (30, 30) and (50, 50): inside the clip, which is 20..60 either way.
    for (const int at : {60, 100}) {
      const std::uint8_t* const inside = bitmap.at(at, at);
      REQUIRE(inside != nullptr);
      CHECK(inside[2] > 200);
      CHECK(inside[0] < 60);
    }
    // Page DIP (10, 10) and (17, 30): inside the square, above and left of the clip.
    const std::uint8_t* const above = bitmap.at(20, 20);
    REQUIRE(above != nullptr);
    CHECK(above[0] > 200);
    CHECK(above[2] > 200);
    const std::uint8_t* const left = bitmap.at(34, 60);
    REQUIRE(left != nullptr);
    CHECK(left[0] > 200);
    CHECK(left[2] > 200);
  }
}

TEST_REQUIRES_BACKEND(Direct2D, backend_both_backends_stroke_the_closing_edge) {
  // A closed path's last edge is the one the `C` operator adds: the segment from the current
  // point back to where the subpath started. intro-数科 draws every card border that way, and
  // without the close the top edge of each card was simply not there -- a hole in a line, which
  // no reader shows. Both rasterisers have to draw it.
  constexpr float kScale = 1.0f;
  DisplayList list;
  list.width_dip = 100.0f;
  list.height_dip = 100.0f;
  ofd::PathItem triangle;
  // Through the parser, because the close is what OFD's `C` has to become.
  triangle.segs = ofd::parse_path_data("M 10 10 L 90 10 L 90 90 C");
  triangle.stroke = 0xFFFF0000u;  // opaque red, BGRA
  triangle.stroke_width_dip = 4.0f;
  list.items.push_back(triangle);

  for (const ofd::render::BackendKind kind :
       {ofd::render::BackendKind::Direct2D, ofd::render::BackendKind::GdiPlus}) {
    const ofd::test::Bitmap bitmap = ofd::test::render_page_with(kind, list, kScale);
    REQUIRE(bitmap.w == 100);
    REQUIRE(bitmap.h == 100);
    // On the closing edge, which runs from (90, 90) back to (10, 10): its midpoint is (50, 50).
    const std::uint8_t* const on_edge = bitmap.at(50, 50);
    REQUIRE(on_edge != nullptr);
    CHECK(on_edge[2] > 200);  // red
    CHECK(on_edge[0] < 60);   // and not white
    // The other two edges are inked too, so the test cannot pass on any single stroke.
    const std::uint8_t* const top = bitmap.at(50, 10);
    REQUIRE(top != nullptr);
    CHECK(top[2] > 200);
  }
}

TEST_REQUIRES_BACKEND(Direct2D, backend_both_backends_paint_an_axial_gradient) {
  // The ramp is in the display list, not the renderer: one list, two rasterisers, the same sweep
  // left to right. Both have to show the first stop at the start of the axis, the last at its end,
  // and something between them halfway -- a renderer that ignored the ramp would paint the whole
  // rectangle one colour, and one that read the colours in the wrong order would have the two
  // ends swapped.
  constexpr float kScale = 1.0f;
  constexpr std::uint32_t kRampBlue = 0xFF0000FFu;
  constexpr std::uint32_t kRampRed = 0xFFFF0000u;

  DisplayList list;
  list.width_dip = 100.0f;
  list.height_dip = 40.0f;
  ofd::PathItem rect;
  rect.segs = {ofd::PathSeg{ofd::PathSeg::Kind::MoveTo, {0.0f, 0.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {100.0f, 0.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {100.0f, 40.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {0.0f, 40.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::Close, {}}};
  rect.fill = kRampBlue;
  rect.fill_gradient = 0;
  list.items.push_back(rect);

  ofd::GradientItem ramp;
  ramp.kind = ofd::GradientItem::Kind::Axial;
  ramp.x0 = 0.0f;
  ramp.y0 = 20.0f;
  ramp.x1 = 100.0f;
  ramp.y1 = 20.0f;
  ramp.stops.push_back(ofd::GradientStopItem{0.0f, kRampBlue});
  ramp.stops.push_back(ofd::GradientStopItem{1.0f, kRampRed});
  list.gradients.push_back(ramp);

  for (const ofd::render::BackendKind kind :
       {ofd::render::BackendKind::Direct2D, ofd::render::BackendKind::GdiPlus}) {
    const ofd::test::Bitmap bitmap = ofd::test::render_page_with(kind, list, kScale);
    REQUIRE(bitmap.w == 100);
    REQUIRE(bitmap.h == 40);
    const auto channel = [&bitmap](int x, int y, int index) {
      const std::uint8_t* const pixel = bitmap.at(x, y);
      return pixel == nullptr ? -1 : static_cast<int>(pixel[index]);
    };
    // The surface is BGRA, so byte 0 is blue and byte 2 is red. The blue end is within a few
    // steps of the first stop.
    CHECK(std::abs(channel(2, 20, 0) - 255) <= 8);
    CHECK(std::abs(channel(2, 20, 2) - 0) <= 8);
    // The red end.
    CHECK(std::abs(channel(97, 20, 0) - 0) <= 8);
    CHECK(std::abs(channel(97, 20, 2) - 255) <= 8);
    // Halfway is neither end: the ramp really interpolates.
    CHECK(channel(50, 20, 0) > 80);
    CHECK(channel(50, 20, 2) > 80);
  }
}

TEST_REQUIRES_BACKEND(Direct2D, backend_both_backends_paint_a_radial_gradient) {
  // A radial ramp runs from its centre out to its radius, and past the radius the last stop has to
  // carry on -- "pad" is what both rasterisers' extend modes mean, and a rectangle whose corners
  // lie outside the ramp's circle is painted, not left blank. A brush that only paints inside its
  // own circle leaves the corners of the box white, which is what a page of a star-clipped
  // gradient looked like.
  constexpr float kScale = 1.0f;
  constexpr std::uint32_t kRampBlue = 0xFF0000FFu;
  constexpr std::uint32_t kRampRed = 0xFFFF0000u;

  DisplayList list;
  list.width_dip = 100.0f;
  list.height_dip = 40.0f;
  ofd::PathItem rect;
  rect.segs = {ofd::PathSeg{ofd::PathSeg::Kind::MoveTo, {0.0f, 0.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {100.0f, 0.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {100.0f, 40.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {0.0f, 40.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::Close, {}}};
  rect.fill = kRampBlue;
  rect.fill_gradient = 0;
  list.items.push_back(rect);

  ofd::GradientItem ramp;
  ramp.kind = ofd::GradientItem::Kind::Radial;
  ramp.x0 = 50.0f;
  ramp.y0 = 20.0f;
  ramp.x1 = 50.0f;
  ramp.y1 = 20.0f;
  ramp.r0 = 0.0f;
  ramp.r1 = 10.0f;
  ramp.stops.push_back(ofd::GradientStopItem{0.0f, kRampBlue});
  ramp.stops.push_back(ofd::GradientStopItem{1.0f, kRampRed});
  list.gradients.push_back(ramp);

  for (const ofd::render::BackendKind kind :
       {ofd::render::BackendKind::Direct2D, ofd::render::BackendKind::GdiPlus}) {
    const ofd::test::Bitmap bitmap = ofd::test::render_page_with(kind, list, kScale);
    REQUIRE(bitmap.w == 100);
    REQUIRE(bitmap.h == 40);
    const auto channel = [&bitmap](int x, int y, int index) {
      const std::uint8_t* const pixel = bitmap.at(x, y);
      return pixel == nullptr ? -1 : static_cast<int>(pixel[index]);
    };
    // The centre holds the first stop; the edge of the radius the last. The tolerance is a step or
    // two of the ramp: the pixel sampled for "the centre" sits half a pixel off it, which a ten DIP
    // radius turns into a few levels.
    CHECK(std::abs(channel(50, 20, 0) - 255) <= 24);
    CHECK(std::abs(channel(50, 20, 2) - 0) <= 24);
    CHECK(std::abs(channel(50, 29, 0) - 0) <= 24);
    CHECK(std::abs(channel(50, 29, 2) - 255) <= 24);
    // The corners are outside the ramp's circle, and the last stop is what carries on there.
    CHECK(std::abs(channel(5, 5, 0) - 0) <= 24);
    CHECK(std::abs(channel(5, 5, 2) - 255) <= 24);
    CHECK(std::abs(channel(95, 35, 2) - 255) <= 24);
  }
}

TEST_REQUIRES_BACKEND(Direct2D, backend_both_backends_paint_an_eccentric_radial_gradient) {
  // A ramp whose two circles do not share a centre: the document writes where it starts and where
  // it ends. 表 29 gives the two circles and no formula for the space between them, so what is
  // asserted here is not "the interior looks like this" but that both rasterisers read the same
  // document the same way -- the eccentric ramp is one picture, not two. The end circle's far edge
  // is the one place the definition pins: the last stop.
  constexpr float kScale = 1.0f;
  constexpr std::uint32_t kRampBlue = 0xFF0000FFu;
  constexpr std::uint32_t kRampRed = 0xFFFF0000u;

  DisplayList list;
  list.width_dip = 100.0f;
  list.height_dip = 40.0f;
  ofd::PathItem rect;
  rect.segs = {ofd::PathSeg{ofd::PathSeg::Kind::MoveTo, {0.0f, 0.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {100.0f, 0.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {100.0f, 40.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::LineTo, {0.0f, 40.0f}},
               ofd::PathSeg{ofd::PathSeg::Kind::Close, {}}};
  rect.fill = kRampBlue;
  rect.fill_gradient = 0;
  list.items.push_back(rect);

  ofd::GradientItem ramp;
  ramp.kind = ofd::GradientItem::Kind::Radial;
  ramp.x0 = 35.0f;  // where the ramp starts
  ramp.y0 = 20.0f;
  ramp.x1 = 50.0f;  // the circle it ends on
  ramp.y1 = 20.0f;
  ramp.r0 = 0.0f;
  ramp.r1 = 10.0f;
  ramp.stops.push_back(ofd::GradientStopItem{0.0f, kRampBlue});
  ramp.stops.push_back(ofd::GradientStopItem{1.0f, kRampRed});
  list.gradients.push_back(ramp);

  const ofd::test::Bitmap direct2d =
      ofd::test::render_page_with(ofd::render::BackendKind::Direct2D, list, kScale);
  const ofd::test::Bitmap gdiplus =
      ofd::test::render_page_with(ofd::render::BackendKind::GdiPlus, list, kScale);
  REQUIRE(direct2d.w == gdiplus.w);
  REQUIRE(direct2d.h == gdiplus.h);

  int differing = 0;
  for (int y = 0; y < direct2d.h; ++y) {
    for (int x = 0; x < direct2d.w; ++x) {
      const std::uint8_t* const left = direct2d.at(x, y);
      const std::uint8_t* const right = gdiplus.at(x, y);
      REQUIRE(left != nullptr);
      REQUIRE(right != nullptr);
      for (int channel = 0; channel < 3; ++channel) {
        if (std::abs(static_cast<int>(left[channel]) - static_cast<int>(right[channel])) > 24) {
          ++differing;
          break;
        }
      }
    }
  }
  // Both backends compute this ramp from the same cone, so they differ only in the antialiasing of
  // its edges: a ramp read as concentric circles, or parameterised along one centre's spokes, is
  // most of the box.
  CHECK(differing * 200 < direct2d.w * direct2d.h);

  // The end circle's far edge holds the last stop, on both.
  for (const ofd::test::Bitmap* bitmap : {&direct2d, &gdiplus}) {
    const std::uint8_t* const pixel = bitmap->at(59, 20);
    REQUIRE(pixel != nullptr);
    CHECK(std::abs(static_cast<int>(pixel[0]) - 0) <= 24);
    CHECK(std::abs(static_cast<int>(pixel[2]) - 255) <= 24);
  }
}

TEST_REQUIRES_BACKEND(Direct2D, backend_both_backends_draw_the_same_page) {
  // The claim the two backends make for each other (README, "Render backends"): they do not paint
  // identical pixels, but they put the same document in the same place. One list carrying a path,
  // an image and a text run is exported at the same scale through each backend; both have to draw
  // something, and what they drew has to sit in the same box on the page. It needs both backends,
  // so it carries the marker of the one the GDI+ entry skips.
  constexpr float kScale = 1.0f;
  const DisplayList list = mixed_page();
  const ofd::test::Bitmap direct2d =
      ofd::test::render_page_with(BackendKind::Direct2D, list, kScale);
  const ofd::test::Bitmap gdiplus =
      ofd::test::render_page_with(BackendKind::GdiPlus, list, kScale);
  REQUIRE(direct2d.w == gdiplus.w);
  REQUIRE(direct2d.h == gdiplus.h);

  const InkBounds direct2d_box = ink_bounds(direct2d);
  const InkBounds gdiplus_box = ink_bounds(gdiplus);
  // Two blank canvases would agree on everything: the page has to carry what it was given.
  CHECK(!direct2d_box.empty());
  CHECK(!gdiplus_box.empty());

  // 5% of the page extent: two rasterisers can hide a pixel or two of antialiasing inside an edge,
  // while a scale, an origin or an item's placement they disagree about is many times that.
  const float extent_dip = list.width_dip > list.height_dip ? list.width_dip : list.height_dip;
  const int tolerance = static_cast<int>(std::lround(extent_dip * kScale * 0.05f));
  CHECK(std::abs(direct2d_box.left - gdiplus_box.left) <= tolerance);
  CHECK(std::abs(direct2d_box.top - gdiplus_box.top) <= tolerance);
  CHECK(std::abs(direct2d_box.right - gdiplus_box.right) <= tolerance);
  CHECK(std::abs(direct2d_box.bottom - gdiplus_box.bottom) <= tolerance);
}

// ---------------------------------------------------------------------------------------------
// The GDI+ backend. Its window surface is a double buffer this process owns, so a test can read
// back what a frame painted -- through surface_bitmap_for_testing, the same row-copy path an
// export takes -- where a window surface can only be presented.
// ---------------------------------------------------------------------------------------------

TEST(gdiplus_backend_creates) {
  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::GdiPlus, false, &error);
  REQUIRE(backend != nullptr);
  CHECK(error.empty());
  CHECK(backend->kind() == BackendKind::GdiPlus);
}

TEST(gdiplus_is_the_fallback_when_direct2d_is_refused) {
  // A machine whose Direct3D cannot start: the backend a host that allowed a fallback is given,
  // and the refusal a host that named Direct2D and allowed none is told about.
  const Direct2dRefusal refused_direct2d;
  std::string error;
  const std::unique_ptr<Backend> fallback = create_backend(BackendKind::Direct2D, true, &error);
  REQUIRE(fallback != nullptr);
  CHECK(error.empty());
  CHECK(fallback->kind() == BackendKind::GdiPlus);

  std::string refused_error;
  CHECK(create_backend(BackendKind::Direct2D, false, &refused_error) == nullptr);
  CHECK(!refused_error.empty());
}

TEST(direct2d_falls_back_when_the_library_it_needs_is_missing) {
  // A machine without d2d1.dll (or without DWrite.dll, which the Direct2D backend's fonts come
  // from) cannot build that backend at all. That is not a host asking for a rasteriser this build
  // will not give it: the document is still shown, through GDI+, even when the request named
  // Direct2D and allowed no fallback.
  for (const wchar_t* module : {L"d2d1.dll", L"DWrite.dll"}) {
    const MissingLibrary missing(module);
    std::string error;
    const std::unique_ptr<Backend> fallback = create_backend(BackendKind::Direct2D, false, &error);
    REQUIRE(fallback != nullptr);
    CHECK(error.empty());
    CHECK(fallback->kind() == BackendKind::GdiPlus);
  }
}

TEST(a_backend_that_fails_for_another_reason_does_not_fall_back) {
  // What the fallback rule does *not* cover: a Direct2D that is present but cannot be made. A host
  // that named it and allowed no fallback is still told so, because what it asked for may be what
  // it is required to run.
  const Direct2dRefusal refused_direct2d;
  std::string error;
  CHECK(create_backend(BackendKind::Direct2D, false, &error) == nullptr);
  CHECK(!error.empty());
}

TEST(gdiplus_never_falls_back) {
  // GDI+ is the end of the fallback chain: a host that names it and allows a fallback still gets
  // GDI+ or nothing, never Direct2D. With Direct2D allowed by the probe, only the GdiPlus request
  // can be refused here -- so nullptr is create_backend() refusing to hand back the other backend.
  const GdiPlusRefusal refused_gdiplus;
  std::string error;
  CHECK(create_backend(BackendKind::GdiPlus, true, &error) == nullptr);
  CHECK(!error.empty());
}

TEST_REQUIRES_BACKEND(Direct2D, direct2d_is_reachable_behind_a_refused_gdiplus) {
  // The other half of gdiplus_never_falls_back, and the reason its nullptr is a refusal rather than
  // every request failing: the same probe allows Direct2D, so the backend the GdiPlus request must
  // not fall back to exists and is made. It needs a real device, so it is marked.
  const GdiPlusRefusal refused_gdiplus;
  std::string error;
  const std::unique_ptr<Backend> direct2d = create_backend(BackendKind::Direct2D, false, &error);
  REQUIRE(direct2d != nullptr);
  CHECK(direct2d->kind() == BackendKind::Direct2D);
}

TEST(gdiplus_backend_paints_the_background) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::GdiPlus, false, &error);
  REQUIRE(backend != nullptr);
  auto* const gdiplus = static_cast<GdiPlusBackend*>(backend.get());

  REQUIRE(backend->attach(host.get(), 64, 48, 96));
  // A page on the frame, so what is painted is the shape the control paints rather than an empty
  // frame, and the background is what the buffer holds everywhere the page puts no ink.
  DisplayList page;
  page.width_dip = 64.0f;
  page.height_dip = 48.0f;
  const PagePlacement placement{&page, 0.0f, 0.0f, 1.0f};
  const Frame frame{std::span<const PagePlacement>(&placement, 1), kGreen};

  const std::int32_t painted = paint_frame(*backend, frame, 64, 48);
  CHECK_EQ(painted, 0);
  CHECK(!backend->needs_surface_recreation(painted));

  Bitmap surface;
  REQUIRE(gdiplus->surface_bitmap_for_testing(&surface));
  CHECK_EQ(surface.width, 64);
  CHECK_EQ(surface.height, 48);
  CHECK_EQ(surface.stride, surface.width * 4);
  CHECK_EQ(surface.pixels.size(),
           static_cast<std::size_t>(surface.stride) * static_cast<std::size_t>(surface.height));
  CHECK_EQ(count_pixels_of(surface, 0, 255, 0), 64 * 48);
}

TEST(gdiplus_backend_presents_an_alpha_zero_background_opaque) {
  // A frame's background can arrive with no alpha: the control resolves an unset colour to white,
  // but the backend is a boundary of its own, and it must present whatever it is handed rather
  // than paint nothing. The surface is PixelFormat32bppPARGB and the window blit
  // composites it source-over, while the Direct2D target ignores alpha outright: clearing with
  // the alpha as given would make the two backends disagree, and alpha 0 would present nothing of
  // the frame at all. So the background is cleared opaque and the RGB is what reaches the surface.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::GdiPlus, false, &error);
  REQUIRE(backend != nullptr);
  auto* const gdiplus = static_cast<GdiPlusBackend*>(backend.get());

  REQUIRE(backend->attach(host.get(), 32, 24, 96));
  // 0x00123456: transparent, and a colour no default in the backend could have produced.
  const Frame transparent_frame{std::span<const PagePlacement>(), 0x00123456u};
  CHECK_EQ(paint_frame(*backend, transparent_frame, 32, 24), 0);

  Bitmap surface;
  REQUIRE(gdiplus->surface_bitmap_for_testing(&surface));
  CHECK_EQ(surface.width, 32);
  CHECK_EQ(surface.height, 24);
  // count_pixels_of also demands alpha 255, so this is the colour and the opacity both.
  CHECK_EQ(count_pixels_of(surface, 0x56, 0x34, 0x12), 32 * 24);
}

TEST(gdiplus_export_empty_list_is_white) {
  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::GdiPlus, false, &error);
  REQUIRE(backend != nullptr);

  std::string render_error;
  DisplayList empty;
  empty.width_dip = 120.0f;
  empty.height_dip = 80.0f;
  Bitmap rendered;
  REQUIRE(backend->render_page(empty, 1.0f, 96, &rendered, &render_error));
  CHECK(render_error.empty());

  CHECK_EQ(rendered.width, 120);
  CHECK_EQ(rendered.height, 80);
  CHECK_EQ(rendered.stride, rendered.width * 4);
  CHECK_EQ(rendered.pixels.size(),
           static_cast<std::size_t>(rendered.stride) * static_cast<std::size_t>(rendered.height));
  // An export is a page on paper, not a layer: every pixel of an empty page is opaque white.
  CHECK_EQ(count_pixels_of(rendered, 255, 255, 255), 120 * 80);

  // The same page through the harness helper the GDI+ pixel tests compare against: one backend
  // made for the call, its rows copied out through its stride.
  const ofd::test::Bitmap helper = ofd::test::render_page_with(BackendKind::GdiPlus, empty, 1.0f);
  CHECK_EQ(helper.w, rendered.width);
  CHECK_EQ(helper.h, rendered.height);
  CHECK_EQ(helper.px.size(), rendered.pixels.size());
  CHECK_EQ(ofd::test::count_pixels_near(helper, 255, 255, 255, 0), 120 * 80);
}

TEST(gdiplus_backend_resizes_without_stale_pixels) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::GdiPlus, false, &error);
  REQUIRE(backend != nullptr);
  auto* const gdiplus = static_cast<GdiPlusBackend*>(backend.get());
  REQUIRE(backend->attach(host.get(), 320, 240, 96));

  PagePlacement placement{nullptr, 0.0f, 0.0f, 1.0f};
  const Frame green_frame{std::span<const PagePlacement>(&placement, 1), kGreen};
  REQUIRE(paint_frame(*backend, green_frame, 320, 240) == 0);

  // A smaller client area: if the double buffer survived the resize at its old size, the frame
  // after it would leave the part outside the new one green and only repaint the rest.
  REQUIRE(backend->resize(100, 80, 96));
  const Frame red_frame{std::span<const PagePlacement>(&placement, 1), kRed};
  REQUIRE(paint_frame(*backend, red_frame, 100, 80) == 0);

  Bitmap surface;
  REQUIRE(gdiplus->surface_bitmap_for_testing(&surface));
  CHECK_EQ(surface.width, 100);
  CHECK_EQ(surface.height, 80);
  CHECK_EQ(count_pixels_of(surface, 0, 0, 255), 100 * 80);
}

TEST(gdiplus_backend_recovers_once) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  std::string error;
  const std::unique_ptr<Backend> backend = create_backend(BackendKind::GdiPlus, false, &error);
  REQUIRE(backend != nullptr);
  auto* const gdiplus = static_cast<GdiPlusBackend*>(backend.get());
  REQUIRE(backend->attach(host.get(), 32, 24, 96));

  PagePlacement placement{nullptr, 0.0f, 0.0f, 1.0f};
  const Frame frame{std::span<const PagePlacement>(&placement, 1), kGreen};
  REQUIRE(paint_frame(*backend, frame, 32, 24) == 0);

  // GDI+ has no device to lose: a surface that fails is a buffer or a window DC this process
  // could not get, and the answer to either is to build the surface again. So every failure is
  // recoverable by recreating the surface, and a frame that painted needs no recovery.
  CHECK(backend->needs_surface_recreation(E_FAIL));
  CHECK(!backend->needs_surface_recreation(0));

  backend->recreate_surface_after_failure();
  CHECK_EQ(paint_frame(*backend, frame, 32, 24), 0);

  Bitmap surface;
  REQUIRE(gdiplus->surface_bitmap_for_testing(&surface));
  CHECK_EQ(surface.width, 32);
  CHECK_EQ(surface.height, 24);
  CHECK_EQ(count_pixels_of(surface, 0, 255, 0), 32 * 24);
}

// ---------------------------------------------------------------------------------------------
// Choosing the backend through the C API: the backend a control is created with, what it reports
// about it, the event that announces it, and what a host is told when the backend it named is not
// there. These run under both ctest entries: a request that names a backend is served by that
// backend whichever one the run calls its own.
// ---------------------------------------------------------------------------------------------

namespace {

// A page with a black rectangle and a red one on it: a page a test can tell from the blank white
// canvas an export starts from, whichever backend drew it.
constexpr char kInkPage[] =
    "<ofd:Layer>"
    "<ofd:PathObject ID=\"1\" Boundary=\"10 10 40 40\" Fill=\"true\" FillColor=\"#FF0000\" "
    "Data=\"M 10 10 L 50 10 L 50 50 L 10 50 Z\"/>"
    "<ofd:PathObject ID=\"2\" Boundary=\"60 10 40 40\" Fill=\"true\" FillColor=\"#000000\" "
    "Data=\"M 60 10 L 100 10 L 100 50 L 60 50 Z\"/>"
    "</ofd:Layer>";

// A package written to a temporary file, because ofd_view_open takes a path: the bytes a test
// builds have to reach the disk. Removed again when the test ends.
class TemporaryPackage {
 public:
  explicit TemporaryPackage(std::vector<std::byte> bytes) {
    static int counter = 0;
    std::error_code error;
    path_ = std::filesystem::temp_directory_path(error) /
            ("ofdview_backend_" + std::to_string(::GetCurrentProcessId()) + "_" +
             std::to_string(++counter) + ".ofd");
    wide_path_ = path_.wstring();
    std::ofstream file(path_, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  }

  ~TemporaryPackage() {
    std::error_code error;
    std::filesystem::remove(path_, error);
  }

  TemporaryPackage(const TemporaryPackage&) = delete;
  TemporaryPackage& operator=(const TemporaryPackage&) = delete;

  const wchar_t* path() const noexcept { return wide_path_.c_str(); }

 private:
  std::filesystem::path path_;
  std::wstring wide_path_;
};

// What an ofd_backend is, spelled the way the event spells it, so a failed comparison says which
// two backends it was about.
const char* backend_text(ofd_backend backend) noexcept {
  switch (backend) {
    case OFD_BACKEND_AUTO:
      return "auto";
    case OFD_BACKEND_DIRECT2D:
      return "direct2d";
    case OFD_BACKEND_GDIPLUS:
      return "gdiplus";
  }
  return "unknown";
}

// The options structure a host built against this header passes: everything it knows about, with a
// backend request in it.
ofd_view_options options_for(ofd_backend backend) noexcept {
  ofd_view_options options{};
  options.struct_size = static_cast<std::uint32_t>(sizeof options);
  options.background_argb = 0xFFFFFFFFu;
  options.page_gap_dip = 12;
  options.backend = static_cast<std::uint32_t>(backend);
  return options;
}

// One control, created with a backend request, destroyed with the test that made it. The status
// ofd_view_create() answered is kept, because a refused request leaves no view to ask.
class View {
 public:
  View(HWND parent, const ofd_view_options* options)
      : status_(ofd_view_create(parent, options, &view_)) {}

  ~View() { ofd_view_destroy(view_); }

  View(const View&) = delete;
  View& operator=(const View&) = delete;

  ofd_status status() const noexcept { return status_; }
  ofd_view* get() const noexcept { return view_; }
  ofd::ui::ViewCore* core() const noexcept { return ofd::ui::core_of(view_); }

  // Sizes the control the way a host would, which is what makes WM_SIZE arrive.
  void resize(int width, int height) {
    ::MoveWindow(ofd_view_hwnd(view_), 0, 0, width, height, FALSE);
  }

  // Pins the DPI and the client size, so the export measures the page with one DIP per pixel
  // whatever monitor the test runs on.
  void use_96_dpi(int width, int height) { core()->on_dpi_changed(96, width, height); }

 private:
  ofd_view* view_{nullptr};
  ofd_status status_{OFD_E_INVALID_ARG};
};

// What OFDVIEW_BACKEND names, or an empty string when it names nothing this build knows: the
// no-API path a test run takes, read here so a test can assert what AUTO resolves to in this run.
std::string environment_backend() {
  constexpr DWORD kCapacity = 16;
  wchar_t name[kCapacity] = {};
  const DWORD length = ::GetEnvironmentVariableW(L"OFDVIEW_BACKEND", name, kCapacity);
  if (length == 0 || length >= kCapacity) {
    return {};
  }
  const std::wstring configured(name, length);
  if (configured == L"gdiplus") {
    return "gdiplus";
  }
  if (configured == L"direct2d") {
    return "direct2d";
  }
  return {};
}

// The events a control reported, in the order it reported them: the type, the page the event
// describes and the message it carried, which is what an announcement of the backend is made of.
struct EventRecorder;

void record_event(void* user, const ofd_event* event);

struct EventRecorder {
  struct Entry {
    ofd_event_type type{OFD_EVENT_DOC_OPENED};
    int page_index{0};
    bool has_message{false};
    std::string message;
  };

  std::vector<Entry> entries;

  void install(ofd_view* view) { ofd_view_set_event_callback(view, &record_event, this); }
};

void record_event(void* user, const ofd_event* event) {
  auto* const recorder = static_cast<EventRecorder*>(user);
  EventRecorder::Entry entry;
  entry.type = event->type;
  entry.page_index = event->page_index;
  entry.has_message = event->message != nullptr;
  entry.message = event->message != nullptr ? event->message : "";
  recorder->entries.push_back(entry);
}

// Exports the first page of the ink fixture through `view`, and returns how many of its pixels are
// not white: proof that the control's backend drew a page rather than leaving the export's canvas
// alone. Zero when the page could not be opened or exported at all.
int exported_ink(View& view) {
  const TemporaryPackage package(ofd::test::make_page_ofd(kInkPage));
  if (ofd_view_open(view.get(), package.path()) != OFD_OK) {
    return 0;
  }
  view.resize(400, 400);
  view.use_96_dpi(400, 400);
  ofd_bitmap bitmap{};
  if (ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &bitmap) != OFD_OK) {
    return 0;
  }
  int ink = 0;
  for (std::uint32_t y = 0; y < bitmap.height; ++y) {
    const std::uint8_t* const row = bitmap.pixels + static_cast<std::size_t>(y) * bitmap.stride;
    for (std::uint32_t x = 0; x < bitmap.width; ++x) {
      const std::uint8_t* const pixel = row + static_cast<std::size_t>(x) * 4;
      if (pixel[0] < 250 || pixel[1] < 250 || pixel[2] < 250) {
        ++ink;
      }
    }
  }
  ofd_view_free_bitmap(&bitmap);
  return ink;
}

}  // namespace

TEST(view_create_with_the_gdiplus_backend) {
  // A host that names GDI+ gets GDI+, and a control that paints: the page it exports carries the
  // ink the fixture put on it, not the white canvas the export starts from.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  const ofd_view_options options = options_for(OFD_BACKEND_GDIPLUS);
  View view(host.get(), &options);
  REQUIRE(view.status() == OFD_OK);
  REQUIRE(view.get() != nullptr);
  CHECK_EQ(backend_text(ofd_view_backend(view.get())), "gdiplus");
  CHECK(exported_ink(view) > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, view_create_with_the_direct2d_backend) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  const ofd_view_options options = options_for(OFD_BACKEND_DIRECT2D);
  View view(host.get(), &options);
  REQUIRE(view.status() == OFD_OK);
  REQUIRE(view.get() != nullptr);
  CHECK_EQ(backend_text(ofd_view_backend(view.get())), "direct2d");
  CHECK(exported_ink(view) > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, view_backend_reports_the_selection) {
  // AUTO is resolved when the control is created, so the query answers with the backend that was
  // chosen and never with AUTO; a request that names one is answered with that one.
  MessageWindow automatic_host;
  View automatic(automatic_host.get(), nullptr);
  REQUIRE(automatic.status() == OFD_OK);
  const ofd_backend chosen = ofd_view_backend(automatic.get());
  CHECK(chosen != OFD_BACKEND_AUTO);
  CHECK(chosen == OFD_BACKEND_DIRECT2D || chosen == OFD_BACKEND_GDIPLUS);

  MessageWindow direct2d_host;
  const ofd_view_options direct2d_options = options_for(OFD_BACKEND_DIRECT2D);
  View direct2d(direct2d_host.get(), &direct2d_options);
  REQUIRE(direct2d.status() == OFD_OK);
  CHECK_EQ(backend_text(ofd_view_backend(direct2d.get())), "direct2d");

  MessageWindow gdiplus_host;
  const ofd_view_options gdiplus_options = options_for(OFD_BACKEND_GDIPLUS);
  View gdiplus(gdiplus_host.get(), &gdiplus_options);
  REQUIRE(gdiplus.status() == OFD_OK);
  CHECK_EQ(backend_text(ofd_view_backend(gdiplus.get())), "gdiplus");

  // There is no control behind a null handle to name a backend for, and the query does not fail:
  // it answers the value that means nothing was chosen.
  CHECK_EQ(backend_text(ofd_view_backend(nullptr)), "auto");
}

TEST(view_backend_event_precedes_doc_opened) {
  // The backend is fixed when the control is created, but a host only has a callback afterwards --
  // so every open announces it, before the document the open is about. The message names the
  // backend the query reports, which is how a host that never asked hears which rasteriser painted
  // its pages.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get(), nullptr);
  REQUIRE(view.status() == OFD_OK);
  const char* const selected = backend_text(ofd_view_backend(view.get()));

  EventRecorder recorder;
  recorder.install(view.get());
  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  REQUIRE(recorder.entries.size() >= std::size_t{2});
  CHECK(recorder.entries[0].type == OFD_EVENT_BACKEND_SELECTED);
  // It describes no page: the backend belongs to the control, not to the document.
  CHECK_EQ(recorder.entries[0].page_index, -1);
  REQUIRE(recorder.entries[0].has_message);
  CHECK_EQ(recorder.entries[0].message, selected);
  CHECK(recorder.entries[1].type == OFD_EVENT_DOC_OPENED);
  CHECK_EQ(recorder.entries[1].page_index, 0);
  CHECK(!recorder.entries[1].has_message);

  // A second open announces it again and still first: the announcement is part of opening, not of
  // creating, and a control whose backend never changes is not switching backends.
  recorder.entries.clear();
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  REQUIRE(recorder.entries.size() >= std::size_t{2});
  CHECK(recorder.entries[0].type == OFD_EVENT_BACKEND_SELECTED);
  CHECK_EQ(recorder.entries[0].message, selected);
  CHECK(recorder.entries[1].type == OFD_EVENT_DOC_OPENED);
}

TEST(view_explicit_backend_unavailable_returns_error) {
  // A host that named a backend on a machine where that backend cannot be made is told so, rather
  // than quietly handed the other one: what it named may be what it is required to run. Both
  // backends are asked, because a factory that refused one kind of explicit request and fell back
  // for the other would pass a test that only asked the one.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  const auto expect_refusal = [&host](ofd_view_options options) {
    ofd_view* view = nullptr;
    CHECK_EQ(static_cast<int>(ofd_view_create(host.get(), &options, &view)),
             static_cast<int>(OFD_E_BACKEND_UNAVAILABLE));
    CHECK(view == nullptr);
    ofd_view_destroy(view);  // does nothing unless the create wrongly succeeded
  };

  {
    const GdiPlusRefusal refused_gdiplus;
    expect_refusal(options_for(OFD_BACKEND_GDIPLUS));
  }
  {
    const Direct2dRefusal refused_direct2d;
    expect_refusal(options_for(OFD_BACKEND_DIRECT2D));
  }
}

TEST(view_named_direct2d_falls_back_when_the_library_is_missing) {
  // The one case that overrides `OFD_BACKEND_DIRECT2D`: the machine has no Direct2D to give (its
  // DLL, or the DirectWrite the backend's fonts come from, is not installed), so the document is
  // shown through GDI+ and the control says which rasteriser that is -- reporting it, and on the
  // backend-selected event -- rather than leaving the host to find out from the pixels.
  for (const wchar_t* module : {L"d2d1.dll", L"DWrite.dll"}) {
    const MissingLibrary missing(module);
    MessageWindow host;
    REQUIRE(host.get() != nullptr);
    const ofd_view_options options = options_for(OFD_BACKEND_DIRECT2D);
    View view(host.get(), &options);
    REQUIRE(view.status() == OFD_OK);
    REQUIRE(view.get() != nullptr);
    CHECK_EQ(backend_text(ofd_view_backend(view.get())), "gdiplus");

    const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
    EventRecorder recorder;
    recorder.install(view.get());
    REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
    REQUIRE(!recorder.entries.empty());
    CHECK(recorder.entries[0].type == OFD_EVENT_BACKEND_SELECTED);
    REQUIRE(recorder.entries[0].has_message);
    CHECK_EQ(recorder.entries[0].message, "gdiplus");
  }
}

TEST(view_auto_falls_back_to_the_other_backend) {
  // A host that let the control decide gets the other backend when the preferred one cannot be
  // made -- here a machine whose Direct3D cannot start -- and the control reports which one it
  // ended up with.
  const Direct2dRefusal refused_direct2d;
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get(), nullptr);
  REQUIRE(view.status() == OFD_OK);
  REQUIRE(view.get() != nullptr);
  CHECK_EQ(backend_text(ofd_view_backend(view.get())), "gdiplus");
  CHECK(exported_ink(view) > 0);
}

TEST(view_auto_follows_the_environment) {
  // OFDVIEW_BACKEND is the no-API way to point a control at a backend: this run sets it, and a
  // control created with AUTO has to resolve to the backend it names. Unset, AUTO is Direct2D.
  const std::string configured = environment_backend();
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View automatic(host.get(), nullptr);
  REQUIRE(automatic.status() == OFD_OK);
  REQUIRE(automatic.get() != nullptr);
  CHECK_EQ(backend_text(ofd_view_backend(automatic.get())),
           configured.empty() ? "direct2d" : configured.c_str());

  // And it overrides AUTO and nothing else: a host that named a backend keeps it whether or not
  // the environment names the other one.
  const ofd_view_options named_gdiplus = options_for(OFD_BACKEND_GDIPLUS);
  MessageWindow named_host;
  REQUIRE(named_host.get() != nullptr);
  View named(named_host.get(), &named_gdiplus);
  REQUIRE(named.status() == OFD_OK);
  REQUIRE(named.get() != nullptr);
  CHECK_EQ(backend_text(ofd_view_backend(named.get())), "gdiplus");
}

TEST(view_old_options_struct_means_auto) {
  // A caller built against a header that predates `backend` allocates a structure that ends before
  // it, so the field past struct_size must not be read -- the memory there holds whatever the caller
  // happens to have. Refusing Direct2D is what makes the difference visible, whichever backend this
  // run calls its own: were the field read, the request would name Direct2D explicitly and come back
  // OFD_E_BACKEND_UNAVAILABLE; unread, it is AUTO, which takes the fallback GDI+ offers.
  const Direct2dRefusal refused_direct2d;
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  ofd_view_options old{};
  old.struct_size = static_cast<std::uint32_t>(offsetof(ofd_view_options, backend));
  old.background_argb = 0xFFFFFFFFu;
  old.page_gap_dip = 12;
  // Written all the same, the way a field past a caller's struct_size holds something.
  old.backend = static_cast<std::uint32_t>(OFD_BACKEND_DIRECT2D);
  View view(host.get(), &old);
  REQUIRE(view.status() == OFD_OK);
  REQUIRE(view.get() != nullptr);
  CHECK_EQ(backend_text(ofd_view_backend(view.get())), "gdiplus");
}

TEST(view_semantics_hold_on_gdiplus) {
  // The control's own semantics belong to the control, not to the rasteriser: pages, paging, the
  // zoom and the export's size and DPI are the same whichever backend paints the page.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  const ofd_view_options options = options_for(OFD_BACKEND_GDIPLUS);
  View view(host.get(), &options);
  REQUIRE(view.status() == OFD_OK);
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  CHECK_EQ(ofd_view_page_count(view.get()), 3);
  CHECK_EQ(ofd_view_current_page(view.get()), 0);

  REQUIRE(ofd_view_go_to_page(view.get(), 2) == OFD_OK);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);
  // A page the document does not have leaves the current one alone, as it does on Direct2D.
  CHECK_EQ(static_cast<int>(ofd_view_go_to_page(view.get(), 3)),
           static_cast<int>(OFD_E_INVALID_ARG));
  CHECK_EQ(ofd_view_current_page(view.get()), 2);

  view.resize(400, 400);
  view.use_96_dpi(400, 400);
  ofd_view_set_zoom(view.get(), 2.0f);
  CHECK_EQ(ofd_view_zoom(view.get()), 2.0f);

  // The page's own size in DIP, scaled by the zoom and by the control's DPI: the export measures
  // what it drew and says which DPI it drew it at, so a host prints the page at its real size.
  const float width_dip = view.core()->borrow_page_display_list(2).width_dip;
  ofd_bitmap bitmap{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 2, 2.0f, &bitmap) == OFD_OK);
  CHECK_EQ(static_cast<int>(bitmap.width), static_cast<int>(std::lround(width_dip * 2.0f)));
  CHECK_EQ(static_cast<int>(bitmap.stride), static_cast<int>(bitmap.width) * 4);
  CHECK_EQ(static_cast<int>(bitmap.dpi), 192);
  ofd_view_free_bitmap(&bitmap);
}

// ---------------------------------------------------------------------------------------------
// What both backends share. The base DPI, the pixel size a page is exported at, the argument check
// render_page() opens with, and the row copy that packs a decoded surface into a Bitmap are the
// same on either side, so they are asked of the seam rather than of a backend.
// ---------------------------------------------------------------------------------------------

TEST(page_pixels_never_answers_a_page_of_no_pixels) {
  CHECK_EQ(ofd::render::page_pixels(100.0f, 1.0f), 100);
  CHECK_EQ(ofd::render::page_pixels(100.0f, 2.0f), 200);
  CHECK_EQ(ofd::render::page_pixels(0.0f, 1.0f), 1);
  CHECK_EQ(ofd::render::page_pixels(100.0f, 0.0f), 1);
  CHECK_EQ(ofd::render::page_pixels(0.4f, 1.0f), 1);   // rounds to 0, and a page needs a pixel
  CHECK_EQ(ofd::render::page_pixels(2.5f, 1.0f), 3);   // lround rounds half away from zero
}

TEST(page_pixels_answers_a_pixel_for_a_measure_it_cannot_round) {
  // lround is undefined for a value that is not finite, so the answer must not be whatever the
  // conversion happens to leave behind: a page nobody can measure is still a page of one pixel.
  CHECK_EQ(ofd::render::page_pixels(std::nanf(""), 1.0f), 1);
  CHECK_EQ(ofd::render::page_pixels(1.0f, std::numeric_limits<float>::infinity()), 1);
  CHECK_EQ(ofd::render::page_pixels(1.0e30f, 1.0e30f), 1);
  // That product is infinite; this one is finite and still no page, so the guard has to cover a
  // value lround can take but an int cannot hold.
  CHECK_EQ(ofd::render::page_pixels(1.0e30f, 2.0f), 1);
}

TEST(prepare_page_export_checks_the_request_both_backends_share) {
  Bitmap out;
  out.width = 7;
  std::string error = "stale";
  CHECK(ofd::render::prepare_page_export(1.0f, &out, &error));
  CHECK_EQ(out.width, 0);
  CHECK(error.empty());

  out.width = 7;
  error = "stale";
  CHECK(!ofd::render::prepare_page_export(0.0f, &out, &error));
  CHECK_EQ(error, std::string("render_page: scale must be positive and finite"));
  CHECK_EQ(out.width, 0);

  out.width = 7;
  error.clear();
  CHECK(!ofd::render::prepare_page_export(std::nanf(""), &out, &error));
  CHECK_EQ(error, std::string("render_page: scale must be positive and finite"));

  CHECK(!ofd::render::prepare_page_export(1.0f, nullptr, nullptr));
}

TEST(prepare_page_export_refuses_a_scale_that_is_not_finite) {
  // An infinite scale is refused with the message the NaN case carries, and the bitmap is zeroed
  // the way every other refused export leaves it.
  Bitmap out;
  out.width = 7;
  std::string error;
  CHECK(!ofd::render::prepare_page_export(std::numeric_limits<float>::infinity(), &out, &error));
  CHECK_EQ(error, std::string("render_page: scale must be positive and finite"));
  CHECK_EQ(out.width, 0);
}

TEST(copy_bitmap_rows_packs_rows_into_a_bitmap) {
  // Two rows of two BGRA pixels, with four bytes of padding after each row.
  const std::uint8_t source[] = {
      1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 0, 0,
      9, 10, 11, 12, 13, 14, 15, 16, 0, 0, 0, 0,
  };
  Bitmap out;
  REQUIRE(ofd::render::copy_bitmap_rows(source, 12, 2, 2, &out));
  CHECK_EQ(out.width, 2);
  CHECK_EQ(out.height, 2);
  CHECK_EQ(out.stride, 8);
  REQUIRE(out.pixels.size() == 16u);
  CHECK_EQ(out.pixels[0], 1);
  CHECK_EQ(out.pixels[8], 9);  // the second row starts at its own row, not after the padding

  Bitmap failed;
  CHECK(!ofd::render::copy_bitmap_rows(source, 4, 2, 2, &failed));  // stride shorter than a row
  CHECK(failed.pixels.empty());
}

TEST(copy_bitmap_rows_needs_a_bitmap_to_fill) {
  const std::uint8_t source[] = {1, 2, 3, 4, 5, 6, 7, 8};
  CHECK(!ofd::render::copy_bitmap_rows(source, 8, 2, 1, nullptr));
}

TEST(copy_bitmap_rows_refuses_a_negative_stride) {
  // A surface whose rows run backwards cannot be walked row by row from its first pixel, and the
  // bitmap it was to fill is left empty rather than holding what a walk past its start read.
  const std::uint8_t source[] = {1, 2, 3, 4, 5, 6, 7, 8};
  Bitmap out;
  out.width = 7;
  CHECK(!ofd::render::copy_bitmap_rows(source, -8, 2, 1, &out));
  CHECK(out.pixels.empty());
  CHECK_EQ(out.width, 0);
}

TEST(the_export_error_messages_are_the_ones_the_backends_answer) {
  Bitmap out;
  std::string error;
  CHECK(!ofd::render::prepare_page_export(1.0f, nullptr, &error));
  CHECK_EQ(error, std::string("render_page: no bitmap to fill"));
  CHECK(!ofd::render::copy_bitmap_rows(nullptr, 8, 2, 2, &out));
  CHECK(out.pixels.empty());
}
