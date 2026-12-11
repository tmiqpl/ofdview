// Tests for the Win32 control shell: the window it makes, the state open/fit/zoom leave
// behind, and the pixels it paints. Everything runs headless -- the control is a child of a
// WS_POPUP window that is never shown -- and every assertion is either on a value the API
// reports or on an offscreen render of the same page.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include <wrl/client.h>

#include "fake_device.hpp"
#include "layout_helpers.hpp"
#include "ofd/units.hpp"
#include "ofd_fixture.hpp"
#include "ofdview/ofdview.h"
#include "pixel.hpp"
#include "render/d2d/d2d_backend.hpp"
#include "test_framework.hpp"
#include "view/view_core.hpp"
#include "window_host.hpp"

namespace {

using ofd::test::MessageWindow;
using ofd::ui::ViewCore;

// A page with three filled rectangles on it and no text: geometry only, so the control's device
// and the offscreen harness's device have nothing but the Direct2D rasteriser to disagree
// about when the two renders are compared pixel by pixel.
// A path's own numbers are in the object's space, which its Boundary places on the page: the
// rectangle below is written from the box's corner, not from the page's. Its Boundary also clips
// it (表 34), so a rectangle that disagreed with its box would be drawn as nothing.
constexpr char kRectPage[] =
    "<ofd:Layer>"
    "<ofd:PathObject ID=\"1\" Boundary=\"10 10 40 40\" Fill=\"true\" FillColor=\"#FF0000\" "
    "Data=\"M 0 0 L 40 0 L 40 40 L 0 40 Z\"/>"
    "<ofd:PathObject ID=\"2\" Boundary=\"60 10 40 40\" Fill=\"true\" FillColor=\"#0000FF\" "
    "Data=\"M 0 0 L 40 0 L 40 40 L 0 40 Z\"/>"
    "<ofd:PathObject ID=\"3\" Boundary=\"10 60 90 8\" Fill=\"true\" FillColor=\"#000000\" "
    "Data=\"M 0 0 L 90 0 L 90 8 L 0 8 Z\"/>"
    "</ofd:Layer>";

// A package written to a temporary file, because ofd_view_open takes a path: the bytes a test
// builds have to reach the disk. Removed again when the test ends.
class TemporaryPackage {
 public:
  explicit TemporaryPackage(std::vector<std::byte> bytes) {
    static int counter = 0;
    std::error_code error;
    path_ = std::filesystem::temp_directory_path(error) /
            ("ofdview_view_" + std::to_string(::GetCurrentProcessId()) + "_" +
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

// A ZIP container whose Document.xml is not well formed: the file is readable, and it is not
// an OFD package. What a truncated or hand-edited package looks like.
std::vector<std::byte> make_malformed_ofd() {
  ofd::test::ZipWriter writer;
  writer.add("OFD.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?><ofd:OFD "
             "xmlns:ofd=\"http://www.ofdspec.org/2016\" DocType=\"OFD\" Version=\"1.0\">"
             "<ofd:DocBody><ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody>"
             "</ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?><ofd:Document "
             "xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Pages>");
  return writer.finish();
}

// A ZIP container whose Document.xml names its page and whose page entry is not an `ofd:Page`
// document: the package is whole enough to list the page, and the file the page points at holds
// some other element. What a package from a generator that writes its pages differently looks
// like.
std::vector<std::byte> make_page_not_a_page_ofd() {
  ofd::test::ZipWriter writer;
  writer.add("OFD.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?><ofd:OFD "
             "xmlns:ofd=\"http://www.ofdspec.org/2016\" DocType=\"OFD\" Version=\"1.0\">"
             "<ofd:DocBody><ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody>"
             "</ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?><ofd:Document "
             "xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Pages>"
             "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
             "</ofd:Pages></ofd:Document>");
  writer.add("Doc_0/Pages/Page_0/Content.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?><ofd:PageBlock "
             "xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Layer/></ofd:PageBlock>");
  return writer.finish();
}

// Page `index`'s content: the red and the blue rectangle of kRectPage, then `index + 1`
// black bars. Every page of a document built from it carries a different number of items -- 3, 4,
// 5, ... -- so a frame that collected the wrong page, or a page another one has replaced, is a
// frame with a count that does not belong to the page it was placed for.
std::string indexed_page_content(int index) {
  std::string content =
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Boundary=\"10 10 40 40\" Fill=\"true\" FillColor=\"#FF0000\" "
      "Data=\"M 0 0 L 40 0 L 40 40 L 0 40 Z\"/>"
      "<ofd:PathObject ID=\"2\" Boundary=\"60 10 40 40\" Fill=\"true\" FillColor=\"#0000FF\" "
      "Data=\"M 0 0 L 40 0 L 40 40 L 0 40 Z\"/>";
  for (int bar = 0; bar <= index; ++bar) {
    const std::string top = std::to_string(80 + bar * 2);
    const std::string bottom = std::to_string(81 + bar * 2);
    content += "<ofd:PathObject ID=\"" + std::to_string(3 + bar) + "\" Boundary=\"10 " + top +
               " 90 1\" Fill=\"true\" FillColor=\"#000000\" Data=\"M 0 0 L 90 0 L 90 1 L 0 1 Z\"/>";
  }
  content += "</ofd:Layer>";
  return content;
}

// A document of `page_count` 210 x 100 mm pages, page `index` carrying
// indexed_page_content(index): a frame can show four of them at 50% in an 800-pixel-tall client,
// and each page's item count is its own. What a one-page fixture cannot give a frame that
// collects more than one page. `missing_page`, when it is not -1, is left out of the archive
// while Document.xml still declares it: a page the document has and the package does not.
std::vector<std::byte> make_indexed_pages_ofd(int page_count, int missing_page = -1) {
  constexpr char kBox[] = "0 0 210 100";
  constexpr char kDeclaration[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>";
  constexpr char kNamespace[] = "xmlns:ofd=\"http://www.ofdspec.org/2016\"";

  ofd::test::ZipWriter writer;
  writer.add("OFD.xml", std::string(kDeclaration) + "<ofd:OFD " + kNamespace +
                            " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody>"
                            "<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>");

  std::string document = std::string(kDeclaration) + "<ofd:Document " + kNamespace +
                         "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>" + kBox +
                         "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>";
  for (int page = 0; page < page_count; ++page) {
    document += "<ofd:Page ID=\"" + std::to_string(page + 1) + "\" BaseLoc=\"Pages/Page_" +
                std::to_string(page) + "/Content.xml\"/>";
  }
  document += "</ofd:Pages></ofd:Document>";
  writer.add("Doc_0/Document.xml", document);

  for (int page = 0; page < page_count; ++page) {
    if (page == missing_page) {
      continue;
    }
    writer.add("Doc_0/Pages/Page_" + std::to_string(page) + "/Content.xml",
               std::string(kDeclaration) + "<ofd:Page " + kNamespace +
                   "><ofd:Area><ofd:PhysicalBox>" + kBox +
                   "</ofd:PhysicalBox></ofd:Area><ofd:Content>" + indexed_page_content(page) +
                   "</ofd:Content></ofd:Page>");
  }
  return writer.finish();
}

// The control, destroyed with the test that made it.
class View {
 public:
  explicit View(HWND parent, const ofd_view_options* options = nullptr) {
    static_cast<void>(ofd_view_create(parent, options, &view_));
  }

  ~View() { ofd_view_destroy(view_); }

  View(const View&) = delete;
  View& operator=(const View&) = delete;

  ofd_view* get() const noexcept { return view_; }
  ViewCore* core() const noexcept { return ofd::ui::core_of(view_); }

  // Sizes the control the way a host would, which is what makes WM_SIZE arrive.
  void resize(int width, int height) {
    ::MoveWindow(ofd_view_hwnd(view_), 0, 0, width, height, FALSE);
  }

 private:
  ofd_view* view_{nullptr};
};

// One rendered page, with the same byte layout ViewCore::render_page_bitmap reports.
struct PageBitmap {
  int width{0};
  int height{0};
  int stride{0};
  std::vector<std::uint8_t> pixels;

  const std::uint8_t* at(int x, int y) const {
    if (x < 0 || y < 0 || x >= width || y >= height || stride <= 0) {
      return nullptr;
    }
    return pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride) +
           static_cast<std::size_t>(x) * 4;
  }
};

// Renders one page of the control offscreen, reporting whether it produced a bitmap at all.
bool render_page(const View& view, int page, float zoom, PageBitmap* out) {
  ofd::render::Bitmap bitmap;
  if (!view.core()->render_page_bitmap(page, zoom, &bitmap)) {
    *out = PageBitmap{};
    return false;
  }
  out->width = bitmap.width;
  out->height = bitmap.height;
  out->stride = bitmap.stride;
  out->pixels = std::move(bitmap.pixels);
  return true;
}

// How many pixels of `bitmap` are within `tolerance` of red, green, blue: the same question
// count_pixels_near answers for the offscreen harness's canvas, asked of a page the control
// rendered. The bytes are premultiplied B,G,R,A, so the channel order is reversed.
int count_page_pixels_near(const PageBitmap& bitmap, std::uint8_t r, std::uint8_t g,
                           std::uint8_t b, int tolerance) {
  int count = 0;
  for (int y = 0; y < bitmap.height; ++y) {
    for (int x = 0; x < bitmap.width; ++x) {
      const std::uint8_t* const pixel = bitmap.at(x, y);
      if (pixel != nullptr && std::abs(static_cast<int>(pixel[2]) - static_cast<int>(r)) <=
                                   tolerance &&
          std::abs(static_cast<int>(pixel[1]) - static_cast<int>(g)) <= tolerance &&
          std::abs(static_cast<int>(pixel[0]) - static_cast<int>(b)) <= tolerance) {
        ++count;
      }
    }
  }
  return count;
}

// A backend that draws nothing and remembers what the control painted through it, so a test can
// see what the control actually collected: one entry per page of the last frame, in paint order,
// with the page-to-device transform the translator set and how many paths the page drew after it.
// Putting this in the control's backend slot is the only way to ask -- a window surface cannot be read
// back -- and the pixels of the same pages are checked through the real backend and
// render_page_bitmap in the test that installs it. kind() answers Direct2D because nothing in the
// control asks; this is not a rasteriser of any kind.
class RecordingBackend final : public ofd::render::Backend {
 public:
  // One page of the frame: the matrix paint_page() set for it -- the page's offset and zoom, in
  // device pixels -- and how many paths it drew, which is the page's own ink count.
  struct PaintedPage {
    ofd::render::Matrix matrix;
    std::size_t paths{0};
  };

  ofd::render::BackendKind kind() const noexcept override {
    return ofd::render::BackendKind::Direct2D;
  }
  bool attach(HWND, int, int, unsigned) override { return true; }
  void detach() noexcept override {}
  bool resize(int, int, unsigned) override { return true; }
  ofd::render::Device* begin_frame(int width_px, int height_px, unsigned dpi,
                                   std::uint32_t background_argb) override {
    if (width_px <= 0 || height_px <= 0) {
      // The control reports no client area: there is nothing to present to, and the frame is not a
      // failure -- the same answer a real backend gives.
      return nullptr;
    }
    background = background_argb;
    // The target works at the DPI the control passes, and the frame starts from no events: the
    // translator sets a page's matrix before it draws anything on that page.
    device_.canvas_.events.clear();
    device_.pixels_per_dip_ = static_cast<float>(dpi) / 96.0f;
    return &device_;
  }
  std::int32_t end_frame() override {
    painted.clear();
    for (const ofd::test::RecordingCanvas::Event& event : device_.canvas_.events) {
      if (event.kind == ofd::test::RecordingCanvas::Kind::SetMatrix) {
        painted.push_back(PaintedPage{event.matrix, 0});
      } else if (event.kind == ofd::test::RecordingCanvas::Kind::DrawPath && !painted.empty()) {
        ++painted.back().paths;
      }
    }
    return 0;
  }
  bool needs_surface_recreation(std::int32_t) const noexcept override { return false; }
  void recreate_surface_after_failure() override {}
  void reset_document() override {}
  bool render_page(const ofd::DisplayList&, float, unsigned, ofd::render::Bitmap* out,
                   std::string* error) override {
    *out = ofd::render::Bitmap{};
    if (error != nullptr) {
      *error = "the recording backend renders nothing";
    }
    return false;
  }

  // The pages of the last frame the control asked for, in paint order.
  std::vector<PaintedPage> painted;
  // The colour behind them, which the control resolves from the host's options.
  std::uint32_t background{0};

 private:
  // The target the frame is painted through: a canvas that records every primitive and the three
  // tables the translator asks for a face or a picture. Nothing here rasterises.
  ofd::test::RecordingDevice device_;
};

// The control's backend as the Direct2D one it is, or null when it is not. The cases that call this
// are marked as needing Direct2D, so they run in the entry where a control created with AUTO paints
// through it.
ofd::render::D2dBackend* d2d_backend_of(ofd_view* handle) {
  ofd::render::Backend* const backend = ofd::ui::core_of(handle)->backend.get();
  if (backend == nullptr || backend->kind() != ofd::render::BackendKind::Direct2D) {
    return nullptr;
  }
  return static_cast<ofd::render::D2dBackend*>(backend);
}

}  // namespace

TEST(view_a_zeroed_options_struct_paints_on_white) {
  // `ofd_view_options options{}` is the idiom the header invites, and it leaves background_argb at
  // 0x00000000. Alpha is not used -- the surface is opaque -- so taken literally that is black:
  // every page of every document a host opens that way would be unreadable. 0 is not a colour a
  // host can mean, so it means the default.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  ofd_view_options options{};
  options.struct_size = static_cast<std::uint32_t>(sizeof options);

  View view(host.get(), &options);
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_page_ofd(kRectPage));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(200, 200);

  view.core()->backend = std::make_unique<RecordingBackend>();
  auto* const recorder = static_cast<RecordingBackend*>(view.core()->backend.get());
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  CHECK(view.core()->last_error.empty());
  CHECK_EQ(recorder->background, 0xFFFFFFFFu);
}

TEST(view_a_background_color_is_taken_as_given) {
  // The default is what an unset colour resolves to, not what a colour becomes: a host that names
  // one gets it, alpha and all, which is the other half of the rule above being safe.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  ofd_view_options options{};
  options.struct_size = static_cast<std::uint32_t>(sizeof options);
  options.background_argb = 0xFF102030u;

  View view(host.get(), &options);
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_page_ofd(kRectPage));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(200, 200);

  view.core()->backend = std::make_unique<RecordingBackend>();
  auto* const recorder = static_cast<RecordingBackend*>(view.core()->backend.get());
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  CHECK(view.core()->last_error.empty());
  CHECK_EQ(recorder->background, 0xFF102030u);
}

TEST(view_a_page_is_not_painted_at_a_zoom_the_device_cannot_scale) {
  // A placement's scale reaches the canvas as a matrix, so a zoom that is zero, negative or not a
  // number is a page of NaN coordinates -- ink nowhere, and nothing a reader could see to say why.
  // The zoom is clamped where it is set, so this is the frame refusing a state it cannot draw
  // rather than an API a host can reach; the GDI+ backend used to guard each placement inside its
  // own paint path, and the seam promises its sink no such guard.
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_page_ofd(kRectPage));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(200, 200);

  view.core()->backend = std::make_unique<RecordingBackend>();
  auto* const recorder = static_cast<RecordingBackend*>(view.core()->backend.get());

  for (const float zoom : {std::numeric_limits<float>::quiet_NaN(), 0.0f}) {
    view.core()->zoom = zoom;
    ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
    CHECK(view.core()->last_error.empty());
    CHECK(recorder->painted.empty());
  }

  // The same frame at a zoom it can apply is the page it always was, so the case is about the
  // scale and not about a frame that stopped painting pages.
  view.core()->zoom = 1.0f;
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  CHECK(view.core()->last_error.empty());
  REQUIRE(recorder->painted.size() == std::size_t{1});
}

TEST(view_create_child_of_message_window) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  ofd_view* view = nullptr;
  REQUIRE(ofd_view_create(host.get(), nullptr, &view) == OFD_OK);
  REQUIRE(view != nullptr);

  const HWND control = ofd_view_hwnd(view);
  REQUIRE(control != nullptr);
  CHECK(IsWindow(control) != FALSE);
  CHECK_EQ(GetParent(control), host.get());
  wchar_t class_name[64] = {};
  REQUIRE(::GetClassNameW(control, class_name, 64) > 0);
  CHECK(std::wcscmp(class_name, L"OfdViewControl") == 0);

  // A control without a document reports nothing rather than failing.
  CHECK_EQ(ofd_view_page_count(view), 0);
  CHECK_EQ(ofd_view_current_page(view), 0);
  CHECK_EQ(ofd_view_zoom(view), 1.0f);

  ofd_view_destroy(view);
  CHECK(IsWindow(control) == FALSE);

  // A caller that knows only the first field of the options still gets the defaults for the
  // rest: struct_size says where its copy of the structure ends.
  ofd_view_options partial{};
  partial.struct_size = static_cast<std::uint32_t>(offsetof(ofd_view_options, background_argb));
  ofd_view* second = nullptr;
  CHECK_EQ(ofd_view_create(host.get(), &partial, &second), OFD_OK);
  CHECK(second != nullptr);
  ofd_view_destroy(second);

  // Bad arguments come back as a status: no exception, no partial view.
  CHECK_EQ(ofd_view_create(host.get(), nullptr, nullptr), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_create(nullptr, nullptr, &second), OFD_E_INVALID_ARG);
  CHECK(second == nullptr);
}

TEST_REQUIRES_BACKEND(Direct2D, view_destroy_after_host_destroys_window) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  ofd_view* view = nullptr;
  REQUIRE(ofd_view_create(host.get(), nullptr, &view) == OFD_OK);
  REQUIRE(view != nullptr);
  const HWND control = ofd_view_hwnd(view);
  REQUIRE(control != nullptr);

  // The ordinary way a control dies: the host destroys its frame, and Windows destroys the
  // child window with it. Nothing calls ofd_view_destroy first.
  host.destroy();
  CHECK(IsWindow(control) == FALSE);

  // The handle has to survive its window: the API is still the host's to call, and it answers
  // from state that outlived the window instead of from freed memory.
  CHECK(ofd_view_hwnd(view) == nullptr);
  CHECK_EQ(ofd_view_page_count(view), 0);
  CHECK_EQ(ofd_view_current_page(view), 0);
  CHECK_EQ(ofd_view_zoom(view), 1.0f);
  // Nothing device-bound outlives the window: the backend let go of the surface it presented to
  // and of the device the pages were drawn on. The backend object itself stays, so the control can
  // still say which one it paints with.
  const ofd::render::D2dBackend* const backend = d2d_backend_of(view);
  REQUIRE(backend != nullptr);
  CHECK(!backend->has_surface_for_testing());
  CHECK(backend->target_for_testing() == nullptr);

  // And destroying it now must free the core exactly once.
  ofd_view_destroy(view);
}

TEST(view_open_minimal_package_reports_pages) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  CHECK_EQ(ofd_view_page_count(view.get()), 3);
  CHECK_EQ(ofd_view_current_page(view.get()), 0);

  CHECK_EQ(ofd_view_go_to_page(view.get(), 2), OFD_OK);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);
  // A page the document does not have leaves the current one alone.
  CHECK_EQ(ofd_view_go_to_page(view.get(), 3), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);
  CHECK_EQ(ofd_view_go_to_page(view.get(), -1), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);

  ofd_view_set_zoom(view.get(), 2.0f);
  ofd_view_close(view.get());
  CHECK_EQ(ofd_view_page_count(view.get()), 0);
  CHECK_EQ(ofd_view_current_page(view.get()), 0);
  // Closing leaves nothing of the old document behind, the zoom included.
  CHECK_EQ(ofd_view_zoom(view.get()), 1.0f);
}

TEST(view_fit_width_uses_client_width) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  view.resize(800, 600);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_WIDTH) == OFD_OK);

  PageBitmap painted;
  REQUIRE(render_page(view, 0, ofd_view_zoom(view.get()), &painted));
  // The page is as wide as the client area in pixels, whatever DPI the control measures at: the
  // fit is computed in DIP and the render puts it back into pixels at that DPI.
  CHECK(std::abs(painted.width - 800) <= 1);
  CHECK(painted.height > 0);
}

TEST(view_zoom_clamped) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  ofd_view_set_zoom(view.get(), 100.0f);
  CHECK_EQ(ofd_view_zoom(view.get()), 8.0f);
  CHECK(ofd_view_zoom(view.get()) <= 8.0f);
  ofd_view_set_zoom(view.get(), 0.001f);
  CHECK_EQ(ofd_view_zoom(view.get()), 0.1f);
  CHECK(ofd_view_zoom(view.get()) >= 0.1f);
  // A zoom a host sets is not rescaled by a resize afterwards.
  ofd_view_set_zoom(view.get(), 2.0f);
  view.resize(400, 400);
  CHECK_EQ(ofd_view_zoom(view.get()), 2.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, view_render_matches_offscreen_render) {
  MessageWindow host;
  ofd_view_options options{};
  options.struct_size = static_cast<std::uint32_t>(sizeof options);
  options.background_argb = 0xFFFFFFFFu;  // the white the offscreen harness clears to
  options.page_gap_dip = 12;
  View view(host.get(), &options);
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_page_ofd(kRectPage));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);
  // 96 DPI, so one DIP is one pixel and the control's scale is exactly the harness's.
  view.core()->on_dpi_changed(96, 400, 400);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_ACTUAL) == OFD_OK);

  const ofd::DisplayList& list = view.core()->borrow_page_display_list(0);
  // Three rectangles, each bracketed by the box it declares, inside the page's own bracket.
  REQUIRE(list.items.size() == std::size_t{11});

  PageBitmap painted;
  REQUIRE(render_page(view, 0, ofd_view_zoom(view.get()), &painted));
  const ofd::test::Bitmap reference =
      ofd::test::render_display_list(list, ofd_view_zoom(view.get()));
  REQUIRE(painted.width == reference.w);
  REQUIRE(painted.height == reference.h);

  // The same page through two devices has to agree to within the harness tolerance.
  int mismatched = 0;
  for (int y = 0; y < reference.h; ++y) {
    for (int x = 0; x < reference.w; ++x) {
      const std::uint8_t* const control_pixel = painted.at(x, y);
      const std::uint8_t* const harness_pixel = reference.at(x, y);
      if (control_pixel == nullptr || harness_pixel == nullptr) {
        ++mismatched;
        continue;
      }
      for (int channel = 0; channel < 3; ++channel) {
        if (std::abs(static_cast<int>(control_pixel[channel]) -
                     static_cast<int>(harness_pixel[channel])) > 2) {
          ++mismatched;
          break;
        }
      }
    }
  }
  CHECK_EQ(mismatched, 0);
  // Two blank images would also match: the page has to carry the ink the fixture put on it.
  CHECK(ofd::test::count_pixels_near(reference, 255, 0, 0, 2) > 0);
  CHECK(ofd::test::count_pixels_near(reference, 255, 255, 255, 0) > 0);
}

TEST(view_dpi_150_scales_correctly) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_ACTUAL) == OFD_OK);

  // 96 DPI: one DIP is one pixel.
  view.core()->on_dpi_changed(96, 800, 600);
  PageBitmap at_96;
  REQUIRE(render_page(view, 0, ofd_view_zoom(view.get()), &at_96));

  // 150%: the same page at the same zoom is 1.5 times as wide in pixels, which is the whole
  // point of measuring the page in DIP.
  view.core()->on_dpi_changed(144, 800, 600);
  PageBitmap at_150;
  REQUIRE(render_page(view, 0, ofd_view_zoom(view.get()), &at_150));

  CHECK_EQ(ofd_view_zoom(view.get()), 1.0f);  // a DPI change must not undo an actual-size view
  const float page_width_dip = view.core()->borrow_page_display_list(0).width_dip;
  CHECK(std::abs(at_96.width - static_cast<int>(std::lround(page_width_dip))) <= 1);
  CHECK(std::abs(at_150.width - static_cast<int>(std::lround(page_width_dip * 1.5f))) <= 1);
  CHECK(std::abs(at_150.height * 2 - at_96.height * 3) <= 2);
}

TEST(view_forwarded_dpi_change_moves_no_window) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 300);
  view.core()->on_dpi_changed(96, 400, 300);

  RECT before{};
  REQUIRE(::GetWindowRect(ofd_view_hwnd(view.get()), &before) != FALSE);

  // A host forwards WM_DPICHANGED to the control, as the README asks of a host that wants the
  // new DPI to arrive at once. The message carries the rectangle the *system* suggests for the
  // window it was sent to -- the host's own frame -- so a control that moved itself onto it
  // would jump out of the host's layout. The control takes the DPI and nothing else.
  RECT suggested{0, 0, 640, 480};
  ::SendMessage(ofd_view_hwnd(view.get()), WM_DPICHANGED, MAKEWPARAM(144, 144),
                reinterpret_cast<LPARAM>(&suggested));

  RECT after{};
  REQUIRE(::GetWindowRect(ofd_view_hwnd(view.get()), &after) != FALSE);
  CHECK_EQ(after.left, before.left);
  CHECK_EQ(after.top, before.top);
  CHECK_EQ(after.right, before.right);
  CHECK_EQ(after.bottom, before.bottom);
  // The DPI itself did arrive: the control scales its pages by it.
  CHECK_EQ(view.core()->dpi, 144u);
  CHECK_EQ(view.core()->dpi_scale(), 1.5f);
}

TEST_REQUIRES_BACKEND(Direct2D, view_recreate_target_rebuilds_the_surface) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_page_ofd(kRectPage));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);
  view.core()->on_dpi_changed(96, 400, 400);

  // A frame that paints for real, driven the way the host drives it: WM_PAINT in, a surface and
  // the device behind it out. The relayout a resize runs has laid the page on show out already, so
  // the cache is emptied first: a cached page after the frame proves the frame went through the
  // pages rather than merely making a surface.
  view.core()->document->drop_cached_layouts();
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  REQUIRE(view.core()->last_error.empty());
  ofd::render::D2dBackend* const backend = d2d_backend_of(view.get());
  REQUIRE(backend != nullptr);
  REQUIRE(backend->has_surface_for_testing());
  REQUIRE(backend->target_for_testing() != nullptr);
  REQUIRE(view.core()->document->holds_layout(0));

  // Holding the old surface alive keeps the allocator from handing the same address to the
  // rebuilt one, so "a different surface" is a real assertion and not a coincidence.
  Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> previous = backend->target_for_testing();

  // A device reset ends the frame with D2DERR_RECREATE_TARGET; the control has to recover the
  // backend -- the surface and the pictures cached for it -- then paint again. The font library
  // deliberately survives that: it holds no render target.
  view.core()->inject_paint_failure = D2DERR_RECREATE_TARGET;
  view.core()->on_paint();

  CHECK(view.core()->last_error.empty());
  REQUIRE(backend->target_for_testing() != nullptr);
  CHECK(backend->target_for_testing() != previous.Get());
  CHECK(backend->has_surface_for_testing());

  // The rebuilt device paints the same page, and it still matches the offscreen harness.
  // The laid-out page survives the device change: a display list holds no device resources.
  CHECK(view.core()->document->holds_layout(0));
  PageBitmap painted;
  REQUIRE(render_page(view, 0, 1.0f, &painted));
  const ofd::test::Bitmap reference =
      ofd::test::render_display_list(view.core()->borrow_page_display_list(0), 1.0f);
  CHECK_EQ(painted.width, reference.w);
  CHECK_EQ(painted.height, reference.h);
}

TEST(view_open_missing_file_sets_last_error) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const std::filesystem::path missing =
      std::filesystem::temp_directory_path() / L"ofdview_view_no_such_package.ofd";
  CHECK_EQ(ofd_view_open(view.get(), missing.wstring().c_str()), OFD_E_OPEN_FAILED);
  const char* const message = ofd_view_last_error(view.get());
  REQUIRE(message != nullptr);
  CHECK(std::strlen(message) > 0);
  // Nothing was opened, so the control still reports an empty document.
  CHECK_EQ(ofd_view_page_count(view.get()), 0);
  CHECK_EQ(ofd_view_current_page(view.get()), 0);
}

TEST(view_open_malformed_package_reports_parse_failed) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  // Read, and not an OFD package: no ZIP container at all.
  const TemporaryPackage garbage(
      ofd::test::copy_bytes(ofd::test::as_bytes("this file is not an OFD package")));
  CHECK_EQ(ofd_view_open(view.get(), garbage.path()), OFD_E_PARSE_FAILED);
  REQUIRE(ofd_view_last_error(view.get()) != nullptr);
  CHECK(std::strlen(ofd_view_last_error(view.get())) > 0);
  CHECK_EQ(ofd_view_page_count(view.get()), 0);

  // Read, a ZIP container, and structurally invalid inside: Document.xml is not well formed.
  const TemporaryPackage malformed(make_malformed_ofd());
  CHECK_EQ(ofd_view_open(view.get(), malformed.path()), OFD_E_PARSE_FAILED);
  REQUIRE(ofd_view_last_error(view.get()) != nullptr);
  CHECK(std::strlen(ofd_view_last_error(view.get())) > 0);
  CHECK_EQ(ofd_view_page_count(view.get()), 0);

  // The distinction is the point: the same control still opens a package that is one.
  const TemporaryPackage good(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  CHECK_EQ(ofd_view_open(view.get(), good.path()), OFD_OK);
  CHECK_EQ(ofd_view_page_count(view.get()), 1);
}

TEST(view_open_accepts_a_page_that_is_not_a_page_and_reports_it_when_it_draws) {
  // 表 12: a page is an `ofd:Page` document, and one whose Content.xml is some other element is a
  // page the control cannot draw. Opening it does not fail: page content is parsed when a page is
  // laid out, and relayout() lets the page on show's layout failure cost only the fallback size
  // rather than the document (0f3231f), so a content root is not what open validates -- the parse
  // layer's rejection of one is covered by `schema_page_rejects_a_root_that_is_not_a_page`. What
  // the control owes a host is the report: the page does not draw, and the error names the entry
  // and what is wrong with it.
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(make_page_not_a_page_ofd());
  CHECK(ofd_view_open(view.get(), package.path()) == OFD_OK);
  CHECK_EQ(ofd_view_page_count(view.get()), 1);
  CHECK(std::strlen(ofd_view_last_error(view.get())) == 0);

  ofd_bitmap bitmap{};
  CHECK_EQ(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &bitmap), OFD_E_RENDER_FAILED);
  CHECK(bitmap.pixels == nullptr);
  const char* const message = ofd_view_last_error(view.get());
  REQUIRE(message != nullptr);
  const std::string reason(message);
  CHECK(reason.find("Page_0/Content.xml") != std::string::npos);
  CHECK(reason.find("ofd:Page") != std::string::npos);
}

TEST_REQUIRES_BACKEND(Direct2D, view_failed_paint_asks_for_another_frame) {
  // A visible host, because an update region exists only while the window is visible and the
  // retry is exactly that: a region the control asked for again.
  MessageWindow host(true);
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_page_ofd(kRectPage));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);

  // A frame that paints leaves nothing to retry.
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  REQUIRE(view.core()->last_error.empty());
  RECT dirty{};
  CHECK(::GetUpdateRect(view.core()->hwnd, &dirty, FALSE) == FALSE);

  // A failure that is not device loss: BeginPaint has already validated the region it was
  // handed, so the frame has to be asked for again or the client stays blank.
  view.core()->inject_paint_failure = E_FAIL;
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  CHECK(!view.core()->last_error.empty());
  CHECK(view.core()->paint_retry_pending);
  CHECK(::GetUpdateRect(view.core()->hwnd, &dirty, FALSE) != FALSE);

  // One more attempt, not a spin: the retry fails the same way, and a failure that never
  // clears does not ask for yet another frame.
  view.core()->inject_paint_failure = E_FAIL;
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  CHECK(::GetUpdateRect(view.core()->hwnd, &dirty, FALSE) == FALSE);

  // A frame that succeeds again leaves the control clean and asks for nothing.
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  CHECK(!view.core()->paint_retry_pending);
  CHECK(!view.core()->paint_retry_requested);
  CHECK(view.core()->last_error.empty());
  CHECK(::GetUpdateRect(view.core()->hwnd, &dirty, FALSE) == FALSE);
}

TEST(view_paints_the_seal_its_signature_carries) {
  // A signed document's stamp is not page content: the seal is a little OFD package embedded
  // in the signature's signed value, placed where the SignedInfo's StampAnnot says
  // (90 8 30 20 mm here). The page itself paints nothing, so any ink is the seal.
  const std::vector<std::byte> sealed = ofd::test::make_sealed_ofd(
      "<ofd:Layer><ofd:PathObject Boundary=\"1 1 28 18\" LineWidth=\"1\" Fill=\"true\">"
      "<ofd:FillColor Value=\"255 0 0\" ColorSpace=\"5\"/>"
      "<ofd:AbbreviatedData>M 0 0 L 28 0 L 28 18 L 0 18 Z</ofd:AbbreviatedData>"
      "</ofd:PathObject></ofd:Layer>",
      "90 8 30 20", true);
  TemporaryPackage package(sealed);
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  view.resize(800, 600);
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  PageBitmap bitmap;
  REQUIRE(render_page(view, 0, 1.0f, &bitmap));

  // The stamp covers x 90..120 mm and y 8..28 mm, an area the page itself leaves blank. The
  // middle of it must be red, and a corner of the page must stay white.
  const float scale = static_cast<float>(bitmap.width) / 210.0f;
  const auto at_mm = [&bitmap, scale](float x_mm, float y_mm) {
    return bitmap.at(static_cast<int>(x_mm * scale), static_cast<int>(y_mm * scale));
  };
  const std::uint8_t* inside = at_mm(100.0f, 18.0f);
  REQUIRE(inside != nullptr);
  CHECK(inside[2] > 200);
  CHECK(inside[1] < 60);
  CHECK(inside[0] < 60);
  const std::uint8_t* outside = at_mm(10.0f, 100.0f);
  REQUIRE(outside != nullptr);
  CHECK(outside[0] > 250);
  CHECK(outside[1] > 250);
  CHECK(outside[2] > 250);
}

TEST(view_puts_a_seal_inside_the_page_it_is_stamped_on) {
  // The seal is appended to the page's list after the page laid its own content out, and the page's
  // box is the outermost bracket of that list. The stamp goes inside that bracket: a stamp appended
  // after the pop would be the one thing on the page the page does not bound.
  const std::vector<std::byte> sealed = ofd::test::make_sealed_ofd(
      "<ofd:Layer><ofd:PathObject Boundary=\"1 1 28 18\" LineWidth=\"1\" Fill=\"true\">"
      "<ofd:FillColor Value=\"255 0 0\" ColorSpace=\"5\"/>"
      "<ofd:AbbreviatedData>M 0 0 L 28 0 L 28 18 L 0 18 Z</ofd:AbbreviatedData>"
      "</ofd:PathObject></ofd:Layer>",
      "90 8 30 20", true);
  TemporaryPackage package(sealed);
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  view.resize(800, 600);
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  const ofd::DisplayList& list = view.core()->borrow_page_display_list(0);
  REQUIRE(list.items.size() >= 4);
  CHECK(std::holds_alternative<ofd::ClipItem>(list.items.front()));

  // The page's bracket opens first and closes last: the first push is the page box, so the first
  // time the push/pop depth comes back to zero must be the list's last item. A stamp appended after
  // that pop would close the page early and paint outside the box.
  std::size_t depth = 0;
  std::size_t first_close = list.items.size();
  for (std::size_t index = 0; index < list.items.size(); ++index) {
    if (std::holds_alternative<ofd::ClipItem>(list.items[index])) {
      ++depth;
    } else if (std::holds_alternative<ofd::ClipPopItem>(list.items[index])) {
      REQUIRE(depth > 0);
      --depth;
      if (depth == 0 && first_close == list.items.size()) {
        first_close = index;
      }
    }
  }
  CHECK_EQ(first_close, list.items.size() - 1);
  CHECK_EQ(depth, std::size_t{0});
}

TEST(view_cuts_a_seal_to_the_clip_its_stamp_declares) {
  // A 骑缝章 (a seal straddling the stack edge) stamps the same impression on every page of a stack
  // but shows only one narrow slice of it per page: `Boundary` says where the whole seal goes, and
  // `Clip` says which part of it this page shows. Consecutive pages then lay their slices side by
  // side and join into one seal. The slice is a box inside the seal, so its place on the page is
  // `Boundary`'s corner plus `Clip`'s offset -- 90 + 6 mm here, four millimetres wide.
  const std::vector<std::byte> sealed = ofd::test::make_sealed_ofd(
      "<ofd:Layer><ofd:PathObject Boundary=\"1 1 28 18\" LineWidth=\"1\" Fill=\"true\">"
      "<ofd:FillColor Value=\"255 0 0\" ColorSpace=\"5\"/>"
      "<ofd:AbbreviatedData>M 0 0 L 28 0 L 28 18 L 0 18 Z</ofd:AbbreviatedData>"
      "</ofd:PathObject></ofd:Layer>",
      "90 8 30 20", true, false, "6 0 4 20");
  TemporaryPackage package(sealed);
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  view.resize(800, 600);
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  const ofd::DisplayList& list = view.core()->borrow_page_display_list(0);
  const float k = ofd::kDipPerMm;
  const std::vector<std::pair<float, float>> expected{{96.0f * k, 8.0f * k},
                                                     {100.0f * k, 8.0f * k},
                                                     {100.0f * k, 28.0f * k},
                                                     {96.0f * k, 28.0f * k}};
  // The seal is bracketed by the clip its stamp declares, and the bracket is the one the seal's own
  // items sit in: the first clip that matches the box must close after them and before the page's.
  std::size_t opened = list.items.size();
  for (std::size_t index = 0; index < list.items.size(); ++index) {
    if (const auto* clip = std::get_if<ofd::ClipItem>(&list.items[index])) {
      const std::vector<std::pair<float, float>> corners = test::clip_corners(*clip);
      if (corners.size() != 4) {
        continue;
      }
      bool same = true;
      for (std::size_t corner = 0; corner < 4; ++corner) {
        same = same && std::abs(corners[corner].first - expected[corner].first) <= 0.5f &&
               std::abs(corners[corner].second - expected[corner].second) <= 0.5f;
      }
      if (same) {
        opened = index;
        break;
      }
    }
  }
  REQUIRE(opened < list.items.size());
  // Everything up to the matching pop is inside the slice, and the seal's own path is in there.
  bool painted_inside = false;
  std::size_t depth = 0;
  for (std::size_t index = opened; index < list.items.size(); ++index) {
    if (std::holds_alternative<ofd::ClipItem>(list.items[index])) {
      ++depth;
    } else if (std::holds_alternative<ofd::ClipPopItem>(list.items[index])) {
      --depth;
      if (depth == 0) {
        break;
      }
    } else if (std::holds_alternative<ofd::PathItem>(list.items[index])) {
      painted_inside = true;
    }
  }
  CHECK(painted_inside);
}

TEST(view_paints_only_the_slice_of_the_seal_the_clip_names) {
  // The same stamp, seen from the page: the seal's artwork covers its whole 30 x 20 mm page in red,
  // but the page it is stamped on shows the four millimetres `Clip` names and nothing else.
  const std::vector<std::byte> sealed = ofd::test::make_sealed_ofd(
      "<ofd:Layer><ofd:PathObject Boundary=\"0 0 30 20\" LineWidth=\"1\" Fill=\"true\">"
      "<ofd:FillColor Value=\"255 0 0\" ColorSpace=\"5\"/>"
      "<ofd:AbbreviatedData>M 0 0 L 30 0 L 30 20 L 0 20 Z</ofd:AbbreviatedData>"
      "</ofd:PathObject></ofd:Layer>",
      "90 8 30 20", true, false, "6 0 4 20");
  TemporaryPackage package(sealed);
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  view.resize(800, 600);
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  PageBitmap bitmap;
  REQUIRE(render_page(view, 0, 1.0f, &bitmap));
  const float scale = static_cast<float>(bitmap.width) / 210.0f;
  const auto at_mm = [&bitmap, scale](float x_mm, float y_mm) {
    return bitmap.at(static_cast<int>(x_mm * scale), static_cast<int>(y_mm * scale));
  };
  const auto red = [](const std::uint8_t* pixel) {
    return pixel != nullptr && pixel[2] > 200 && pixel[1] < 60 && pixel[0] < 60;
  };
  // The slice: x 96..100 mm, y 8..28 mm. Inside it the seal is red.
  CHECK(red(at_mm(98.0f, 18.0f)));
  CHECK(red(at_mm(96.5f, 9.0f)));
  CHECK(red(at_mm(99.5f, 27.0f)));
  // Either side of it the seal's own artwork is there but the page shows paper.
  const std::uint8_t* left = at_mm(92.0f, 18.0f);
  REQUIRE(left != nullptr);
  CHECK(left[0] > 250);
  CHECK(left[1] > 250);
  CHECK(left[2] > 250);
  const std::uint8_t* right = at_mm(112.0f, 18.0f);
  REQUIRE(right != nullptr);
  CHECK(right[0] > 250);
  CHECK(right[1] > 250);
  CHECK(right[2] > 250);
}

TEST(view_leaves_a_seal_picture_with_its_own_alpha_alone) {
  // A picture that stores an alpha channel says which of its pixels are paper, and a white pixel it
  // marks opaque is meant to paint: keying it would turn a seal's white lettering into a hole. Only
  // a picture with no alpha of its own -- the scanned bitmap -- is keyed.
  const std::string painted =
      "<ofd:PathObject ID=\"5\" Boundary=\"0 0 210 140\" Fill=\"true\" LineWidth=\"0\">"
      "<ofd:FillColor Value=\"0 0 0\" Space=\"DeviceRGB\"/>"
      "<ofd:AbbreviatedData>M 0 0 L 210 0 L 210 140 L 0 140 C</ofd:AbbreviatedData>"
      "</ofd:PathObject>";
  const std::vector<std::byte> sealed = ofd::test::make_image_sealed_ofd(
      "0 0 210 140", ofd::test::encode_png_white_4x4(), painted);
  TemporaryPackage package(sealed);
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  view.resize(800, 600);
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  PageBitmap bitmap;
  REQUIRE(render_page(view, 0, 1.0f, &bitmap));
  const float scale = static_cast<float>(bitmap.width) / 210.0f;
  const std::uint8_t* inside =
      bitmap.at(static_cast<int>(70.0f * scale), static_cast<int>(70.0f * scale));
  REQUIRE(inside != nullptr);
  CHECK(inside[0] > 250);
  CHECK(inside[1] > 250);
  CHECK(inside[2] > 250);
}

TEST(view_paints_text_in_the_colour_a_draw_param_names) {
  // The stamp in draw_param_ref.ofd: a layer names a draw parameter whose FillColor is red, and the
  // text in it has no colour of its own. Read as black, the whole stamp text is the wrong colour.
  const std::string res = ofd::test::ofd_res_xml(
      "<ofd:Fonts><ofd:Font ID=\"1\" FontName=\"Segoe UI\" FamilyName=\"Segoe UI\"/>"
      "</ofd:Fonts>"
      "<ofd:DrawParams><ofd:DrawParam ID=\"2\"><ofd:FillColor Value=\"255 0 0\"/>"
      "</ofd:DrawParam></ofd:DrawParams>");
  const std::string page =
      "<ofd:Layer ID=\"3\" DrawParam=\"2\">"
      "<ofd:TextObject ID=\"4\" Boundary=\"20 20 120 25\" Font=\"1\" Size=\"18\">"
      "<ofd:TextCode X=\"0\" Y=\"18\">INVOICE STAMP</ofd:TextCode></ofd:TextObject></ofd:Layer>";
  const TemporaryPackage package(ofd::test::make_page_ofd(page, 210.0f, 140.0f, res));
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  view.resize(800, 600);
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  PageBitmap bitmap;
  REQUIRE(render_page(view, 0, 1.0f, &bitmap));
  REQUIRE(bitmap.width > 0);

  // Every pixel the text inks must be red ink, not one of them a neutral grey: an antialiased
  // edge of red over white is still red-dominant, while black text has three equal channels.
  int red_ink = 0;
  int neutral_ink = 0;
  for (int y = 0; y < bitmap.height; ++y) {
    for (int x = 0; x < bitmap.width; ++x) {
      const std::uint8_t* pixel = bitmap.at(x, y);
      if (pixel == nullptr) {
        continue;
      }
      const int blue = pixel[0];
      const int green = pixel[1];
      const int red = pixel[2];
      const int lightest = red > green ? (red > blue ? red : blue) : (green > blue ? green : blue);
      const int darkest = red < green ? (red < blue ? red : blue) : (green < blue ? green : blue);
      if (darkest > 250) {
        continue;  // paper
      }
      if (lightest - darkest < 12 && lightest < 200) {
        ++neutral_ink;
      } else if (red == lightest && red - green > 10 && red - blue > 10) {
        ++red_ink;
      }
    }
  }
  CHECK(neutral_ink == 0);
  CHECK(red_ink > 40);
}

TEST(view_keys_out_the_paper_of_a_bitmap_seal) {
  // A seal impression is scanned on white paper, and the paper is not part of the stamp: drawn
  // opaquely it lays a white box over whatever it was stamped on. The reference rendering of
  // 施工许可证.ofd -- its PDF -- carries a one-bit mask that is exactly the non-white pixels, so the
  // same rule is applied here: pure paper becomes transparent, the ink stays.
  const std::vector<std::byte> bmp = ofd::test::encode_bmp_white_with_a_red_block_4x4();
  const std::string painted =
      "<ofd:PathObject ID=\"5\" Boundary=\"0 0 210 140\" Fill=\"true\" LineWidth=\"0\">"
      "<ofd:FillColor Value=\"0 0 0\" Space=\"DeviceRGB\"/>"
      "<ofd:AbbreviatedData>M 0 0 L 210 0 L 210 140 L 0 140 C</ofd:AbbreviatedData>"
      "</ofd:PathObject>";
  // The stamp covers the page, so its paper is over the painted rectangle everywhere.
  const std::vector<std::byte> sealed = ofd::test::make_image_sealed_ofd("0 0 210 140", bmp, painted);
  TemporaryPackage package(sealed);
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  view.resize(800, 600);
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  PageBitmap bitmap;
  REQUIRE(render_page(view, 0, 1.0f, &bitmap));
  const float scale = static_cast<float>(bitmap.width) / 210.0f;
  const auto at_mm = [&bitmap, scale](float x_mm, float y_mm) {
    return bitmap.at(static_cast<int>(x_mm * scale), static_cast<int>(y_mm * scale));
  };

  // The picture is laid into the stamp's Boundary by aspect, so a square filler fills it: one
  // picture pixel is 35 mm here, and the red block covers pixels 1 and 2, from 35 to 105 mm.
  // The red block is ink: it paints over the black page. The bitmap is BGRA, so red is the third
  // byte.
  const std::uint8_t* ink = at_mm(70.0f, 70.0f);
  REQUIRE(ink != nullptr);
  CHECK(ink[2] > 200);
  CHECK(ink[1] < 60);
  CHECK(ink[0] < 60);

  // The picture's paper is not: the page's own black shows through where the seal is white.
  const std::uint8_t* paper = at_mm(17.0f, 17.0f);
  REQUIRE(paper != nullptr);
  CHECK(paper[0] < 40);
  CHECK(paper[1] < 40);
  CHECK(paper[2] < 40);
}

TEST(view_paints_a_seal_carried_as_a_bitmap) {
  // The same stamp with a BMP impression: a palette bitmap out of a `SES_Seal` has to decode like
  // any other picture the renderer is handed.
  const std::vector<std::byte> sealed = ofd::test::make_image_sealed_ofd(
      "90 8 30 20", ofd::test::encode_bmp_red_4x4());
  TemporaryPackage package(sealed);
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  view.resize(800, 600);
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  PageBitmap bitmap;
  REQUIRE(render_page(view, 0, 1.0f, &bitmap));

  const float scale = static_cast<float>(bitmap.width) / 210.0f;
  const std::uint8_t* inside =
      bitmap.at(static_cast<int>(100.0f * scale), static_cast<int>(18.0f * scale));
  REQUIRE(inside != nullptr);
  CHECK(inside[2] > 200);
  CHECK(inside[0] < 60);
}

TEST(view_paints_a_seal_carried_as_an_image) {
  // The same stamp, with the impression carried as a picture: the seal is one image scaled into
  // the StampAnnot's Boundary, drawn over the page for the same reason a package seal is.
  const std::vector<std::byte> sealed =
      ofd::test::make_image_sealed_ofd("90 8 30 20", ofd::test::encode_png_red_4x4());
  TemporaryPackage package(sealed);
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  view.resize(800, 600);
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  PageBitmap bitmap;
  REQUIRE(render_page(view, 0, 1.0f, &bitmap));

  const float scale = static_cast<float>(bitmap.width) / 210.0f;
  const auto at_mm = [&bitmap, scale](float x_mm, float y_mm) {
    return bitmap.at(static_cast<int>(x_mm * scale), static_cast<int>(y_mm * scale));
  };
  const std::uint8_t* inside = at_mm(100.0f, 18.0f);
  REQUIRE(inside != nullptr);
  CHECK(inside[2] > 200);
  CHECK(inside[0] < 60);
  const std::uint8_t* outside = at_mm(10.0f, 100.0f);
  REQUIRE(outside != nullptr);
  CHECK(outside[0] > 250);
  CHECK(outside[1] > 250);
  CHECK(outside[2] > 250);
}

TEST(view_paints_background_template_before_page_content) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  // The page references template "2" without a ZOrder, which OFD reads as Background. The
  // template draws the horizontal line at y = 10 mm and the page's own content the one at
  // y = 0 mm, so the paint order the control lays out is readable from the two items.
  const TemporaryPackage package(ofd::test::make_template_ofd(
      "<ofd:Layer><ofd:PathObject ID=\"1\" Data=\"M 0 0 L 10 0\" "
      "StrokeColor=\"#FF0000\"/></ofd:Layer>",
      "<ofd:Layer><ofd:PathObject ID=\"2\" Data=\"M 0 10 L 10 10\" "
      "StrokeColor=\"#0000FF\"/></ofd:Layer>",
      ""));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  const ofd::DisplayList& list = view.core()->borrow_page_display_list(0);
  // The page's bracket, then the template's line and the page's own, then the pop.
  REQUIRE(list.items.size() == std::size_t{4});
  const ofd::PathItem* template_item = std::get_if<ofd::PathItem>(&list.items[1]);
  const ofd::PathItem* page_item = std::get_if<ofd::PathItem>(&list.items[2]);
  REQUIRE(template_item != nullptr);
  REQUIRE(page_item != nullptr);
  CHECK_EQ(template_item->segs[0].x[1], ofd::mm_to_dip(10.0f));
  CHECK_EQ(page_item->segs[0].x[1], 0.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, view_paints_through_its_backend) {
  // The control's paint path holds no rasteriser object of its own: the pages it shows are handed
  // to its backend, and the ink that comes out of an export is the backend's. A frame that goes
  // through the real backend reports nothing, and the same page rendered through it -- the two
  // rectangles and the line the fixture draws -- carries the red and the blue the pixel tests see.
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);
  REQUIRE(view.core()->backend != nullptr);
  CHECK(view.core()->backend->kind() == ofd::render::BackendKind::Direct2D);

  const TemporaryPackage package(ofd::test::make_page_ofd(kRectPage));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);
  view.core()->on_dpi_changed(96, 400, 400);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_ACTUAL) == OFD_OK);

  // A real frame: the visible page is collected into a Frame and presented by the backend.
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  CHECK(view.core()->last_error.empty());

  ofd::render::Bitmap bitmap;
  REQUIRE(view.core()->render_page_bitmap(0, 1.0f, &bitmap));
  REQUIRE(bitmap.stride == bitmap.width * 4);
  int red = 0;
  int blue = 0;
  int white = 0;
  for (int y = 0; y < bitmap.height; ++y) {
    const std::uint8_t* const row = bitmap.pixels.data() +
                                    static_cast<std::size_t>(y) *
                                        static_cast<std::size_t>(bitmap.stride);
    for (int x = 0; x < bitmap.width; ++x) {
      const std::uint8_t* const pixel = row + static_cast<std::size_t>(x) * 4;
      if (pixel[2] > 200 && pixel[1] < 60 && pixel[0] < 60) {
        ++red;
      } else if (pixel[0] > 200 && pixel[1] < 60 && pixel[2] < 60) {
        ++blue;
      } else if (pixel[0] > 250 && pixel[1] > 250 && pixel[2] > 250) {
        ++white;
      }
    }
  }
  // A blank page would be all white: the fixture's two filled rectangles have to be on it.
  CHECK(red > 0);
  CHECK(blue > 0);
  CHECK(white > 0);
}

TEST(view_export_uses_the_same_backend) {
  // The export API and the control's own offscreen render are one call through one backend: the
  // same pixel size, the same stride and the same DPI. The DPI is already folded into the scale by
  // the caller, so a 150% display exports the page at 1.5 times its DIP -- and reports 144 DPI.
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_page_ofd(kRectPage));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);
  view.core()->on_dpi_changed(144, 400, 400);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_ACTUAL) == OFD_OK);
  const float zoom = ofd_view_zoom(view.get());
  CHECK_EQ(zoom, 1.0f);

  ofd::render::Bitmap direct;
  REQUIRE(view.core()->render_page_bitmap(0, zoom, &direct));

  ofd_bitmap exported{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, zoom, &exported) == OFD_OK);
  CHECK_EQ(static_cast<int>(exported.width), direct.width);
  CHECK_EQ(static_cast<int>(exported.height), direct.height);
  CHECK_EQ(static_cast<int>(exported.stride), direct.stride);
  CHECK_EQ(exported.dpi, view.core()->raster_dpi(zoom));
  CHECK_EQ(exported.dpi, 144u);
  // The pixel count is the page's DIP multiplied by the zoom and the control's DPI scale, once.
  CHECK_EQ(static_cast<int>(exported.width),
           static_cast<int>(std::lround(view.core()->borrow_page_display_list(0).width_dip * 1.5f)));
  ofd_view_free_bitmap(&exported);
}

TEST(view_frame_hands_every_page_to_the_backend) {
  // A frame with more than one page on it. Laying out a second page reallocates the page cache,
  // and laying out a fourth makes the cache drop its oldest page and move the rest down, so a
  // frame that keeps references into the cache hands its backend a page it has already given up:
  // the page arrives empty, or with another page's content. Every page of the frame has to arrive
  // whole, with the items of that page and at the place the client shows it.
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(make_indexed_pages_ofd(4));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  // Four 100 mm pages and their gaps come to about 1550 DIP, so an 800-pixel client at 50% shows
  // all four and the frame has four pages to collect.
  view.resize(800, 800);
  view.core()->on_dpi_changed(96, 800, 800);
  ofd_view_set_zoom(view.get(), 0.5f);
  REQUIRE(ofd_view_zoom(view.get()) == 0.5f);
  REQUIRE(view.core()->scroll_y_dip == 0.0f);
  REQUIRE(view.core()->page_count() == 4);

  // Each page on its own, through the real backend: every one of them carries a red and a blue
  // rectangle, so a page the frame shows is a page with ink on it. A frame cannot be read back --
  // nothing in the tree reads the window surface -- so the frame's own evidence is what the backend was
  // handed, below.
  for (int page = 0; page < 4; ++page) {
    PageBitmap painted;
    REQUIRE(render_page(view, page, 0.5f, &painted));
    CHECK(count_page_pixels_near(painted, 255, 0, 0, 2) > 0);
    CHECK(count_page_pixels_near(painted, 0, 0, 255, 2) > 0);
  }

  // The frame is what lays the pages out: an empty cache is what makes it collect four of them,
  // and what makes collecting one move the pages already collected.
  view.core()->document->drop_cached_layouts();
  view.core()->backend = std::make_unique<RecordingBackend>();
  auto* const recorder = static_cast<RecordingBackend*>(view.core()->backend.get());
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  CHECK(view.core()->last_error.empty());

  // Four pages, in document order, each with its own ink -- page `i` draws `i + 3` rectangles, and
  // each rectangle reaches the canvas as one draw_path() -- and each placed below the one before
  // it. A frame holding a reference into the page cache brings back another page's ink count, or
  // the same page twice. The transform is the one paint_page() sets for a page at x 0 at 50%, on a
  // target with one pixel per DIP: half-size across, and the offset below the page before.
  REQUIRE(recorder->painted.size() == std::size_t{4});
  for (int page = 0; page < 4; ++page) {
    const RecordingBackend::PaintedPage& painted = recorder->painted[static_cast<std::size_t>(page)];
    CHECK_EQ(painted.paths, static_cast<std::size_t>(page) + 3);
    CHECK_EQ(painted.matrix.a, 0.5f);
    CHECK_EQ(painted.matrix.e, 0.0f);
    if (page > 0) {
      const float before = recorder->painted[static_cast<std::size_t>(page) - 1].matrix.f;
      CHECK(painted.matrix.f > before);
    }
  }
}

TEST(view_export_failure_names_the_page_and_the_reason) {
  // A failed export says why it failed. The page whose content the package does not carry is the
  // case a host can act on, and the reason comes from the layout that could not read the page --
  // not from the fixed sentence that says a page could not be rendered.
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(make_indexed_pages_ofd(2, /*missing_page=*/1));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  REQUIRE(ofd_view_page_count(view.get()) == 2);
  view.resize(400, 400);

  ofd_bitmap exported{};
  CHECK(ofd_view_render_to_bitmap(view.get(), 1, 1.0f, &exported) == OFD_E_RENDER_FAILED);
  CHECK(exported.pixels == nullptr);
  const char* const reason = ofd_view_last_error(view.get());
  REQUIRE(reason != nullptr);
  const std::string message(reason);
  // Which page, and what was wrong with it: the layout's own words about the missing entry.
  CHECK(message.find("page 2") != std::string::npos);
  CHECK(message.find("Page_1/Content.xml") != std::string::npos);

  // The page beside it still exports, so the failure is the page's and not the document's.
  ofd_bitmap first{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &first) == OFD_OK);
  ofd_view_free_bitmap(&first);
}
