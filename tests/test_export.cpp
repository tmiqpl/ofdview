// Tests for the offscreen export and for the C++ wrapper over it: the bitmap a host gets when
// it wants a page to print or to save, and the RAII view whose render_to_png() turns that
// bitmap into a file. Headless like the view tests -- the control is a child of a WS_POPUP
// window that is never shown -- and every assertion is on the pixels the export returned, on the
// chunk bytes of the PNG the wrapper wrote, or on the exception the wrapper threw.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "dwrite_baseline.hpp"
#include "ofd_fixture.hpp"
#include "ofdview/ofdview.h"
#include "ofdview/ofdview.hpp"
#include "test_framework.hpp"
#include "view/view_internal.hpp"

namespace {

using ofd::ui::ViewCore;

constexpr wchar_t kHostClassName[] = L"OfdViewExportTestHost";

// The parent every control in this file is created in. A WS_POPUP window needs no desktop, and
// the control's own messages still arrive because they are sent to its window.
class MessageWindow {
 public:
  MessageWindow() {
    if (!register_class()) {
      return;
    }
    hwnd_ = ::CreateWindowExW(0, kHostClassName, L"", WS_POPUP, 0, 0, 1024, 768, nullptr,
                              nullptr, ::GetModuleHandleW(nullptr), nullptr);
  }

  ~MessageWindow() {
    if (hwnd_ != nullptr) {
      ::DestroyWindow(hwnd_);
    }
  }

  MessageWindow(const MessageWindow&) = delete;
  MessageWindow& operator=(const MessageWindow&) = delete;

  HWND get() const noexcept { return hwnd_; }

 private:
  // The class is the process's, not the test's: register it once.
  static bool register_class() {
    static const bool registered = [] {
      WNDCLASSEXW window_class{};
      window_class.cbSize = sizeof window_class;
      window_class.lpfnWndProc = ::DefWindowProcW;
      window_class.hInstance = ::GetModuleHandleW(nullptr);
      window_class.lpszClassName = kHostClassName;
      return ::RegisterClassExW(&window_class) != 0 ||
             ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    return registered;
  }

  HWND hwnd_{nullptr};
};

// A package written to a temporary file, because ofd_view_open takes a path: the bytes a test
// builds have to reach the disk. Removed again when the test ends.
class TemporaryPackage {
 public:
  explicit TemporaryPackage(std::vector<std::byte> bytes) {
    static int counter = 0;
    std::error_code error;
    path_ = std::filesystem::temp_directory_path(error) /
            ("ofdview_export_" + std::to_string(::GetCurrentProcessId()) + "_" +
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

// A PNG written where the test can read it back, removed again when the test ends.
class TemporaryPng {
 public:
  TemporaryPng() {
    static int counter = 0;
    std::error_code error;
    path_ = std::filesystem::temp_directory_path(error) /
            ("ofdview_export_" + std::to_string(::GetCurrentProcessId()) + "_" +
             std::to_string(++counter) + ".png");
    wide_path_ = path_.wstring();
  }

  ~TemporaryPng() {
    std::error_code error;
    std::filesystem::remove(path_, error);
  }

  TemporaryPng(const TemporaryPng&) = delete;
  TemporaryPng& operator=(const TemporaryPng&) = delete;

  const wchar_t* path() const noexcept { return wide_path_.c_str(); }

  // The `pHYs` chunk's nine bytes -- pixels per metre in each direction, then 1 for the metre
  // unit -- or nothing when the file has no such chunk, is not a PNG, carries a `pHYs` shorter
  // than nine bytes, or declares a chunk longer than the file holds.
  std::optional<std::array<std::uint32_t, 3>> phys() const {
    std::ifstream file(path_, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(file)),
                            std::istreambuf_iterator<char>());
    static constexpr unsigned char kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (bytes.size() < 8 || std::memcmp(bytes.data(), kSignature, 8) != 0) {
      return std::nullopt;
    }
    const auto read_be32 = [&bytes](std::size_t at) {
      return (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at])) << 24) |
             (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 1])) << 16) |
             (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 2])) << 8) |
             static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 3]));
    };
    std::size_t at = 8;
    while (at + 12 <= bytes.size()) {
      const std::uint32_t length = read_be32(at);
      const std::string type(bytes.data() + at + 4, 4);
      if (type == "pHYs") {
        if (length < 9 || at + 8 + 9 > bytes.size()) {
          return std::nullopt;
        }
        // The unit is one byte, not a 32-bit word: reading four here would take the CRC's first
        // three bytes with it.
        return std::array<std::uint32_t, 3>{
            read_be32(at + 8), read_be32(at + 12),
            static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 16]))};
      }
      if (type == "IEND") {
        return std::nullopt;
      }
      if (length > bytes.size() - at) {
        return std::nullopt;
      }
      at += 12 + length;  // length, type, data, CRC
    }
    return std::nullopt;
  }

 private:
  std::filesystem::path path_;
  std::wstring wide_path_;
};

// The control, destroyed with the test that made it.
class View {
 public:
  explicit View(HWND parent) { static_cast<void>(ofd_view_create(parent, nullptr, &view_)); }

  ~View() { ofd_view_destroy(view_); }

  View(const View&) = delete;
  View& operator=(const View&) = delete;

  ofd_view* get() const noexcept { return view_; }
  ViewCore* core() const noexcept { return ofd::ui::core_of(view_); }

  // Pins the DPI and the client size, so the export measures the page in DIP with one DIP per
  // pixel whatever monitor the test runs on.
  void use_96_dpi(int width, int height) { use_dpi(96, width, height); }

  // The DPI seam: a monitor of this density without a monitor that has one.
  void use_dpi(UINT dpi, int width, int height) { core()->on_dpi_changed(dpi, width, height); }

 private:
  ofd_view* view_{nullptr};
};

// A page with one blue rectangle on it. The colour of the exported pixels is what the
// premultiplied blue-green-red-alpha order test reads.
constexpr char kBlueRectPage[] =
    "<ofd:Layer>"
    "<ofd:PathObject ID=\"1\" Boundary=\"10 10 40 40\" Fill=\"true\" FillColor=\"#0000FF\" "
    "Data=\"M 10 10 L 50 10 L 50 50 L 10 50 Z\"/>"
    "</ofd:Layer>";

// A page with black text on it. The font the package names is not shipped, so the run falls
// back to a system font: what the test is after is whether any ink reaches the bitmap at all.
constexpr char kTextPage[] =
    "<ofd:Layer>"
    "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"10\" Boundary=\"10 10 190 20\" "
    "FillColor=\"#000000\">"
    "<ofd:TextCode X=\"15\" Y=\"25\">Export me</ofd:TextCode>"
    "</ofd:TextObject>"
    "</ofd:Layer>";

// One pixel of the exported bitmap, or null outside it. The bytes are the four the struct's
// comment documents: blue, green, red, alpha.
const std::uint8_t* pixel_at(const ofd_bitmap& bitmap, int x, int y) {
  if (bitmap.pixels == nullptr || x < 0 || y < 0 ||
      static_cast<std::uint32_t>(x) >= bitmap.width ||
      static_cast<std::uint32_t>(y) >= bitmap.height) {
    return nullptr;
  }
  return bitmap.pixels + static_cast<std::size_t>(y) * bitmap.stride +
         static_cast<std::size_t>(x) * 4;
}

// Millimetres to DIP at 96 DPI, the conversion the layout layer uses, so a test can name a
// point on the page the way the fixture wrote it.
int mm_to_px(double mm) { return static_cast<int>(std::lround(mm * 96.0 / 25.4)); }

}  // namespace

TEST(export_bitmap_dimensions_match_zoom) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);
  view.use_96_dpi(800, 600);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  // 210 by 297 mm is 793.7 by 1122.5 DIP: at 100% and 96 DPI the bitmap is the page in pixels.
  ofd_bitmap at_100{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &at_100) == OFD_OK);
  CHECK(std::abs(static_cast<int>(at_100.width) - 794) <= 1);
  CHECK(std::abs(static_cast<int>(at_100.height) - 1123) <= 1);
  // Rows are tightly packed: four bytes for every pixel and nothing after a row's last one.
  CHECK_EQ(at_100.stride, at_100.width * 4);
  CHECK(at_100.pixels != nullptr);
  // The bitmap says what density it was rasterised at, and the page's own size follows from it:
  // a host that prints it at that resolution gets 210 by 297 mm, not a page of another size.
  CHECK_EQ(at_100.dpi, 96u);
  CHECK(std::abs(static_cast<double>(at_100.width) - 210.0 / 25.4 * at_100.dpi) <= 1.0);
  CHECK(std::abs(static_cast<double>(at_100.height) - 297.0 / 25.4 * at_100.dpi) <= 1.0);
  ofd_view_free_bitmap(&at_100);

  // Zoom is applied to the page: half of it is half as many pixels in each direction, and half
  // the pixels per inch of the same page.
  ofd_bitmap at_50{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 0.5f, &at_50) == OFD_OK);
  CHECK(std::abs(static_cast<int>(at_50.width) - 397) <= 1);
  CHECK(std::abs(static_cast<int>(at_50.height) - 561) <= 1);
  CHECK_EQ(at_50.stride, at_50.width * 4);
  CHECK_EQ(at_50.dpi, 48u);
  CHECK(std::abs(static_cast<double>(at_50.height) - 297.0 / 25.4 * at_50.dpi) <= 1.0);
  ofd_view_free_bitmap(&at_50);
}

TEST(export_bitmap_reports_the_dpi_it_was_rasterised_at) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);
  view.use_dpi(96, 800, 600);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  // The same page on a 150% display: 1.5 times as many pixels, and the density the bitmap reports
  // is 144 rather than 96 -- which is what a printing host needs to know, because a bitmap of
  // 1191 pixels printed at 96 dpi is a page half as large again.
  view.use_dpi(144, 800, 600);
  ofd_bitmap at_144{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &at_144) == OFD_OK);
  CHECK_EQ(at_144.dpi, 144u);
  CHECK(std::abs(static_cast<double>(at_144.width) - 210.0 / 25.4 * 144.0) <= 1.0);
  CHECK(std::abs(static_cast<double>(at_144.height) - 297.0 / 25.4 * 144.0) <= 1.0);
  ofd_view_free_bitmap(&at_144);

  // Zoom is part of the density the page is rasterised at: half the zoom is half the pixels per
  // inch of the same page, so the millimetre size the two imply is what it was.
  ofd_bitmap at_half{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 0.5f, &at_half) == OFD_OK);
  CHECK_EQ(at_half.dpi, 72u);
  CHECK(std::abs(static_cast<double>(at_half.width) - 210.0 / 25.4 * 72.0) <= 1.0);
  ofd_view_free_bitmap(&at_half);
}

TEST(export_bitmap_is_pbgra_and_white_background) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);
  view.use_96_dpi(800, 600);

  const TemporaryPackage package(ofd::test::make_page_ofd(kBlueRectPage));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  ofd_bitmap bitmap{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &bitmap) == OFD_OK);

  // Nothing is drawn on the page's top-left corner: it is the opaque white the export clears
  // to, which is what makes the PNG behind the page white instead of transparent.
  const std::uint8_t* const corner = pixel_at(bitmap, 2, 2);
  REQUIRE(corner != nullptr);
  CHECK_EQ(corner[0], 255);
  CHECK_EQ(corner[1], 255);
  CHECK_EQ(corner[2], 255);
  CHECK_EQ(corner[3], 255);

  // 20 mm into the page is inside the rectangle, which is set in pure blue. In the exported
  // bytes blue comes first, then green, then red -- a premultiplied 32bpp PBGRA pixel, the
  // order a 0xAARRGGBB word stores, not the red-first order of a macro recording.
  const std::uint8_t* const ink = pixel_at(bitmap, mm_to_px(20.0), mm_to_px(20.0));
  REQUIRE(ink != nullptr);
  CHECK_EQ(ink[0], 255);
  CHECK_EQ(ink[1], 0);
  CHECK_EQ(ink[2], 0);
  CHECK_EQ(ink[3], 255);

  // Below the rectangle, the same column is the background again: the rows are laid out with
  // the stride the struct reports, not with one of another size.
  const std::uint8_t* const below = pixel_at(bitmap, mm_to_px(20.0), mm_to_px(70.0));
  REQUIRE(below != nullptr);
  CHECK_EQ(below[0], 255);
  CHECK_EQ(below[1], 255);
  CHECK_EQ(below[2], 255);

  ofd_view_free_bitmap(&bitmap);
}

TEST(export_bitmap_invalid_page_returns_invalid_arg) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  // No document is open, so there is no page to render.
  ofd_bitmap bitmap{};
  CHECK_EQ(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &bitmap), OFD_E_INVALID_ARG);
  CHECK(bitmap.pixels == nullptr);
  CHECK_EQ(bitmap.width, 0u);
  CHECK_EQ(bitmap.dpi, 0u);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  // An index outside the document, and a zoom the control has no such value for: the export keeps
  // to the 10% through 800% ofd_view_set_zoom() works in.
  CHECK_EQ(ofd_view_render_to_bitmap(view.get(), 1, 1.0f, &bitmap), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_render_to_bitmap(view.get(), -1, 1.0f, &bitmap), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_render_to_bitmap(view.get(), 0, 0.0f, &bitmap), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_render_to_bitmap(view.get(), 0, -1.0f, &bitmap), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_render_to_bitmap(view.get(), 0, 0.05f, &bitmap), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_render_to_bitmap(view.get(), 0, 9.0f, &bitmap), OFD_E_INVALID_ARG);

  // No place to put the result, and no view at all.
  CHECK_EQ(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, nullptr), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_render_to_bitmap(nullptr, 0, 1.0f, &bitmap), OFD_E_INVALID_ARG);

  // A failed call leaves nothing that would have to be freed, and the page is still there.
  CHECK(bitmap.pixels == nullptr);
  CHECK_EQ(bitmap.width, 0u);
  CHECK_EQ(bitmap.dpi, 0u);
  CHECK_EQ(ofd_view_page_count(view.get()), 1);
}

TEST(export_free_bitmap_null_is_noop) {
  // The two ways a bitmap holds nothing have to be quiet: a host that never got one must not
  // have to know.
  ofd_view_free_bitmap(nullptr);
  ofd_bitmap empty{};
  ofd_view_free_bitmap(&empty);
  CHECK(empty.pixels == nullptr);
  CHECK_EQ(empty.width, 0u);

  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);
  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  ofd_bitmap bitmap{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 0.25f, &bitmap) == OFD_OK);
  REQUIRE(bitmap.pixels != nullptr);
  ofd_view_free_bitmap(&bitmap);

  // Freed and zeroed, so freeing it again is the empty case and not a double free.
  CHECK(bitmap.pixels == nullptr);
  CHECK_EQ(bitmap.width, 0u);
  CHECK_EQ(bitmap.height, 0u);
  CHECK_EQ(bitmap.stride, 0u);
  CHECK_EQ(bitmap.dpi, 0u);
  ofd_view_free_bitmap(&bitmap);
}

TEST(export_bitmap_of_text_page_has_dark_pixels) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);
  view.use_96_dpi(800, 600);

  const TemporaryPackage package(ofd::test::make_page_ofd(kTextPage));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  ofd_bitmap bitmap{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &bitmap) == OFD_OK);

  // Glyph shapes are never compared -- a font update must not break the build -- but an export
  // of a page whose text did not draw at all is a blank page, and this one has ink on it.
  int dark = 0;
  for (std::uint32_t y = 0; y < bitmap.height; ++y) {
    for (std::uint32_t x = 0; x < bitmap.width; ++x) {
      const std::uint8_t* const pixel =
          pixel_at(bitmap, static_cast<int>(x), static_cast<int>(y));
      if (pixel != nullptr && pixel[0] < 128 && pixel[1] < 128 && pixel[2] < 128) {
        ++dark;
      }
    }
  }
  CHECK(dark > 0);
  ofd_view_free_bitmap(&bitmap);
}

TEST(cpp_wrapper_raii_opens_and_closes) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  const TemporaryPackage package(ofd::test::make_minimal_ofd(2, 210.0f, 297.0f));

  HWND control = nullptr;
  {
    ofd::View view(host.get());
    control = view.hwnd();
    REQUIRE(control != nullptr);
    CHECK(IsWindow(control) != FALSE);

    view.open(package.path());
    CHECK_EQ(view.page_count(), 2);
    view.go_to_page(1);
    CHECK_EQ(view.current_page(), 1);

    // A moved view owns the same handle, and the one it was moved out of owns nothing.
    ofd::View moved(std::move(view));
    CHECK(view.handle() == nullptr);
    CHECK(moved.handle() != nullptr);
    CHECK_EQ(moved.current_page(), 1);

    moved.fit(OFD_FIT_ACTUAL);
    CHECK_EQ(moved.zoom(), 1.0f);
    moved.set_zoom(2.0f);
    CHECK_EQ(moved.zoom(), 2.0f);
  }

  // The control died with the wrapper, and only the control: the host window it was a child of
  // is the host's own.
  CHECK(IsWindow(control) == FALSE);
  CHECK(IsWindow(host.get()) != FALSE);
}

TEST(cpp_wrapper_exception_on_bad_path) {
  MessageWindow host;
  ofd::View view(host.get());

  std::error_code ignored;
  const std::filesystem::path missing =
      std::filesystem::temp_directory_path() / L"ofdview_export_no_such_package.ofd";
  std::filesystem::remove(missing, ignored);

  bool thrown = false;
  try {
    view.open(missing.c_str());
  } catch (const ofd::Error& error) {
    thrown = true;
    // The failure class ofd_view_open() documents, and the control's own text for it, so a host
    // that shows what() says something a reader can act on.
    CHECK_EQ(error.status(), OFD_E_OPEN_FAILED);
    CHECK(std::strlen(error.what()) > 0);
  }
  CHECK(thrown);

  // ofd::Error is an ordinary standard exception, so a host that catches those still works.
  bool caught_as_standard = false;
  try {
    view.open(missing.c_str());
  } catch (const std::runtime_error& error) {
    caught_as_standard = true;
    CHECK(std::strlen(error.what()) > 0);
  }
  CHECK(caught_as_standard);

  // A failed open leaves the view usable and empty, with the reason readable.
  CHECK_EQ(view.page_count(), 0);
  CHECK(std::strlen(view.last_error()) > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, export_win7_direct2d_writes_png_with_the_base_factory) {
  const ofd::test::BaseDirectWrite base_only;
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  ofd_view_options options{};
  options.struct_size = sizeof options;
  options.backend = OFD_BACKEND_DIRECT2D;
  ofd::View view(host.get(), &options);
  REQUIRE(view.backend() == OFD_BACKEND_DIRECT2D);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 100.0f, 100.0f));
  view.open(package.path());
  const TemporaryPng png;
  view.render_to_png(png.path());
  const auto density = png.phys();
  REQUIRE(density.has_value());
  CHECK((*density)[0] > 0);
  CHECK_EQ((*density)[0], (*density)[1]);
  CHECK_EQ((*density)[2], 1u);
}

TEST(export_gdiplus_png_carries_the_density_without_wic) {
  const TemporaryPng png;
  std::vector<std::uint8_t> pixels(16, 255);
  ofd_bitmap bitmap{};
  bitmap.width = 2;
  bitmap.height = 2;
  bitmap.stride = 8;
  bitmap.dpi = 150;
  bitmap.pixels = pixels.data();
  ofd::detail::write_png_gdiplus(png.path(), bitmap);
  const auto density = png.phys();
  REQUIRE(density.has_value());
  CHECK((*density)[0] == 5905u || (*density)[0] == 5906u);
  CHECK_EQ((*density)[0], (*density)[1]);
  CHECK_EQ((*density)[2], 1u);
}

TEST(export_png_carries_the_density_as_phys) {
  // A printed page's size comes from the file's own density: the exporter documents that the PNG
  // says what it was rasterised at, and the chunk WIC writes for that is pHYs, in pixels per
  // metre. A host that prints the file is reading these two numbers.
  //
  // What it proves is the chunk's presence and its shape: a missing pHYs -- the sRGB, 96 DPI file
  // an encoder writes by default -- an inch-unit chunk, and a density unrelated to the bitmap's
  // dpi all fail it.
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);
  view.use_dpi(150, 800, 600);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  const TemporaryPng png;
  ofd_bitmap bitmap{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &bitmap) == OFD_OK);
  REQUIRE(bitmap.dpi == 150u);
  ofd::detail::write_png(png.path(), bitmap);
  ofd_view_free_bitmap(&bitmap);

  const std::optional<std::array<std::uint32_t, 3>> phys = png.phys();
  REQUIRE(phys.has_value());
  // 150 DPI is 150 / 0.0254 = 5905.5 pixels per metre, and the encoder truncates rather than
  // rounds: the file carries 5905, which is 149.99 DPI. The 0.5 px/m it drops is one part in
  // twelve thousand -- a few hundredths of a millimetre on an A4 edge, never another page size.
  CHECK_EQ((*phys)[0], 5905u);
  CHECK_EQ((*phys)[1], 5905u);
  CHECK_EQ((*phys)[2], 1u);  // the unit byte: metres, never the inch fallback

  // A page exported at the default 96 DPI: 96 / 0.0254 = 3779.5 pixels per metre, written as 3779
  // -- 95.99 DPI. This case pins the truncation: a writer that rounded would answer 3780 here.
  view.use_dpi(96, 800, 600);
  ofd_bitmap plain{};
  REQUIRE(ofd_view_render_to_bitmap(view.get(), 0, 1.0f, &plain) == OFD_OK);
  REQUIRE(plain.dpi == 96u);
  const TemporaryPng plain_png;
  ofd::detail::write_png(plain_png.path(), plain);
  ofd_view_free_bitmap(&plain);
  const std::optional<std::array<std::uint32_t, 3>> plain_phys = plain_png.phys();
  REQUIRE(plain_phys.has_value());
  CHECK_EQ((*plain_phys)[0], 3779u);
  CHECK_EQ((*plain_phys)[1], 3779u);
  CHECK_EQ((*plain_phys)[2], 1u);  // metres, never the inch fallback
}
