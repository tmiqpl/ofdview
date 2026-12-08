// Tests for the demo host: that the executable this build produced is where the tests can find
// it, and that running it the way the README says -- open a package, export a page -- works end
// to end. The demo is the only subject that runs the whole chain in one real process: WinMain,
// the control's window and device, the package, the offscreen render and the WIC PNG encoder.
// The file it writes is decoded again here, because a PNG of the right shape can still be a
// blank page.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include <windows.h>
#include <commctrl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "ofd_fixture.hpp"
#include "test_framework.hpp"

namespace {

constexpr wchar_t kDemoName[] = L"ofdview_demo.exe";

// A page with one rectangle set in pure blue on it: an export of it has ink in the byte order
// the encoder was handed, so the decoded file says whether the page reached it at all.
constexpr char kBlueRectPage[] =
    "<ofd:Layer>"
    "<ofd:PathObject ID=\"1\" Boundary=\"10 10 40 40\" Fill=\"true\" FillColor=\"#0000FF\" "
    "Data=\"M 10 10 L 50 10 L 50 50 L 10 50 Z\"/>"
    "</ofd:Layer>";

// The directory this test executable sits in. Both configurations put their artifacts in one
// per-configuration directory, so a Debug run tests the Debug demo and a Release run the
// Release one, without either of them naming the other.
std::filesystem::path executable_directory() {
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length =
        ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) {
      return {};
    }
    if (length < static_cast<DWORD>(buffer.size())) {
      buffer.resize(length);
      break;
    }
    buffer.resize(buffer.size() * 2);
  }
  return std::filesystem::path(buffer).parent_path();
}

// The demo executable, or an empty path when this build has none. Beside the test executable is
// where a build puts it; the working directory and a multi-config build's Debug and Release
// subdirectories are the fallback of a test run from the build root. Which configuration the
// directory is -- or whether it is one at all -- is not this test's business.
std::filesystem::path demo_binary() {
  std::vector<std::filesystem::path> directories;
  const std::filesystem::path beside = executable_directory();
  if (!beside.empty()) {
    directories.push_back(beside);
  }
  std::error_code error;
  const std::filesystem::path working = std::filesystem::current_path(error);
  if (!error) {
    directories.push_back(working);
    directories.push_back(working / L"Debug");
    directories.push_back(working / L"Release");
  }
  for (const std::filesystem::path& directory : directories) {
    const std::filesystem::path candidate = directory / kDemoName;
    if (std::filesystem::exists(candidate)) {
      return candidate;
    }
  }
  return {};
}

// A file that goes away with the test. The demo takes paths, so both the package it opens and
// the PNG it writes have to be real files.
class TemporaryFile {
 public:
  explicit TemporaryFile(const wchar_t* extension) {
    static int counter = 0;
    std::error_code error;
    path_ = std::filesystem::temp_directory_path(error) /
            (std::wstring(L"ofdview_demo_") + std::to_wstring(::GetCurrentProcessId()) +
             L"_" + std::to_wstring(++counter) + extension);
  }

  ~TemporaryFile() {
    std::error_code error;
    std::filesystem::remove(path_, error);
  }

  TemporaryFile(const TemporaryFile&) = delete;
  TemporaryFile& operator=(const TemporaryFile&) = delete;

  const std::filesystem::path& path() const noexcept { return path_; }

  void write(const std::vector<std::byte>& bytes) const {
    std::ofstream file(path_, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  }

 private:
  std::filesystem::path path_;
};

// One big-endian 32-bit field of a PNG header.
std::uint32_t big_endian(const unsigned char* bytes) {
  return (static_cast<std::uint32_t>(bytes[0]) << 24) |
         (static_cast<std::uint32_t>(bytes[1]) << 16) |
         (static_cast<std::uint32_t>(bytes[2]) << 8) | static_cast<std::uint32_t>(bytes[3]);
}

// WIC needs COM. The control initialises it for its own use, but this test decodes a file of its
// own, and a second call in the same apartment is harmless.
void initialise_com_once() {
  struct Once {
    Once() {
      static_cast<void>(
          ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
    }
  };
  static Once once;
}

// A decoded PNG: 32bpp BGRA rows, the layout the demo's encoder was handed, plus the density the
// file declares.
struct DecodedImage {
  std::uint32_t width{0};
  std::uint32_t height{0};
  double dpi_x{0.0};
  double dpi_y{0.0};
  std::vector<std::uint8_t> pixels;

  // One pixel, or null outside the image. The bytes are blue, green, red, alpha.
  const std::uint8_t* at(std::uint32_t x, std::uint32_t y) const {
    if (x >= width || y >= height || pixels.empty()) {
      return nullptr;
    }
    return pixels.data() + static_cast<std::size_t>(y) * width * 4 +
           static_cast<std::size_t>(x) * 4;
  }
};

// Decodes `path` with WIC, the decoder half of the encoder the demo writes with, so what comes
// back is what a host's own imaging code would see. False when the file is not a PNG this
// machine can read.
bool decode_png(const std::filesystem::path& path, DecodedImage* out) {
  using Microsoft::WRL::ComPtr;

  initialise_com_once();
  *out = DecodedImage{};
  ComPtr<IWICImagingFactory> factory;
  if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(factory.GetAddressOf())))) {
    return false;
  }
  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnLoad,
                                                decoder.GetAddressOf()))) {
    return false;
  }
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, frame.GetAddressOf()))) {
    return false;
  }
  // The PNG codec reports the density the file carries -- the one the demo wrote -- or 96 for a
  // file without any, which is exactly the difference the checks below are after.
  if (FAILED(frame->GetResolution(&out->dpi_x, &out->dpi_y))) {
    return false;
  }
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(factory->CreateFormatConverter(converter.GetAddressOf()))) {
    return false;
  }
  if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom))) {
    return false;
  }
  if (FAILED(converter->GetSize(&out->width, &out->height))) {
    return false;
  }
  out->pixels.resize(static_cast<std::size_t>(out->width) * out->height * 4);
  if (FAILED(converter->CopyPixels(nullptr, out->width * 4,
                                   static_cast<UINT>(out->pixels.size()),
                                   out->pixels.data()))) {
    *out = DecodedImage{};
    return false;
  }
  return true;
}

// One run of the demo with `arguments`, with its stderr captured. The demo is a separate process,
// so the only way to see which backend it picked is what it says on stderr.
struct DemoRun {
  DWORD exit_code{1};
  std::wstring error_output;
};

DemoRun run_demo(const std::filesystem::path& demo, const std::wstring& arguments,
                 const std::filesystem::path& error_file) {
  DemoRun result;
  std::error_code ignored;
  std::filesystem::remove(error_file, ignored);

  SECURITY_ATTRIBUTES inheritable{};
  inheritable.nLength = sizeof inheritable;
  inheritable.bInheritHandle = TRUE;
  HANDLE error_handle = ::CreateFileW(error_file.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                      &inheritable, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (error_handle == INVALID_HANDLE_VALUE) {
    return result;
  }

  std::wstring command = L"\"" + demo.wstring() + L"\" " + arguments;
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdError = error_handle;
  startup.hStdOutput = error_handle;
  startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
  PROCESS_INFORMATION process{};
  const BOOL started = ::CreateProcessW(demo.c_str(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  ::CloseHandle(error_handle);
  if (started == FALSE) {
    return result;
  }
  ::CloseHandle(process.hThread);

  // A demo that hangs is a test that never finishes: the wait is the guard.
  const DWORD waited = ::WaitForSingleObject(process.hProcess, 60000);
  if (waited != WAIT_OBJECT_0) {
    ::TerminateProcess(process.hProcess, 1);
  }
  if (waited == WAIT_OBJECT_0) {
    ::GetExitCodeProcess(process.hProcess, &result.exit_code);
  }
  ::CloseHandle(process.hProcess);

  std::ifstream file(error_file, std::ios::binary);
  if (file.is_open()) {
    const std::string text((std::istreambuf_iterator<char>(file)),
                           std::istreambuf_iterator<char>());
    const int length = ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (length > 1) {
      result.error_output.assign(static_cast<std::size_t>(length - 1), L'\0');
      ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, result.error_output.data(), length);
    }
  }
  return result;
}

// One run of the demo that leaves its own window open, so a test can look at what the host put
// there. The frame is the demo's own class inside this process: a window another run left behind
// cannot answer for this one, which is why the process id is part of the search.
class DemoWindow {
 public:
  DemoWindow(const std::filesystem::path& demo, const std::filesystem::path& package) {
    std::wstring command = L"\"" + demo.wstring() + L"\" \"" + package.wstring() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (::CreateProcessW(demo.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                         &startup, &process) == FALSE) {
      return;
    }
    process_ = process.hProcess;
    process_id_ = process.dwProcessId;
    ::CloseHandle(process.hThread);
    frame_ = wait_for_frame(10000);
  }

  ~DemoWindow() { close(); }

  DemoWindow(const DemoWindow&) = delete;
  DemoWindow& operator=(const DemoWindow&) = delete;

  // The demo's own window, or null when it never came up.
  HWND frame() const noexcept { return frame_; }

  // The outline pane: the demo's tree view, or null when a build of the demo has none.
  HWND tree() const noexcept {
    return frame_ != nullptr ? ::FindWindowExW(frame_, nullptr, L"SysTreeView32", nullptr) : nullptr;
  }

  // How many items the tree holds, all levels of it; -1 when there is no tree.
  int tree_item_count() const noexcept {
    const HWND tree_view = tree();
    return tree_view != nullptr ? static_cast<int>(::SendMessageW(tree_view, TVM_GETCOUNT, 0, 0))
                                : -1;
  }

  // Whether the pane is on screen: a document with no outline hides it and gives its width back
  // to the pages.
  bool tree_is_visible() const noexcept {
    const HWND tree_view = tree();
    return tree_view != nullptr && ::IsWindowVisible(tree_view) != FALSE;
  }

 private:
  struct Lookup {
    DWORD process_id{0};
    HWND frame{nullptr};
  };

  static BOOL CALLBACK look_up(HWND window, LPARAM param) {
    auto* const lookup = reinterpret_cast<Lookup*>(param);
    wchar_t class_name[64] = {};
    if (::GetClassNameW(window, class_name, static_cast<int>(std::size(class_name))) == 0 ||
        std::wcscmp(class_name, L"OfdViewDemoFrame") != 0) {
      return TRUE;
    }
    DWORD process_id = 0;
    ::GetWindowThreadProcessId(window, &process_id);
    if (process_id != lookup->process_id) {
      return TRUE;
    }
    lookup->frame = window;
    return FALSE;
  }

  // The frame once the demo has opened its document and shown the window: the window exists
  // before the open and is shown after it, so waiting for the visible one is waiting for the
  // document to be on it. Null when the demo never got that far.
  HWND wait_for_frame(DWORD timeout_ms) {
    for (DWORD waited = 0; waited <= timeout_ms; waited += 50) {
      Lookup lookup{process_id_, nullptr};
      ::EnumWindows(&DemoWindow::look_up, reinterpret_cast<LPARAM>(&lookup));
      if (lookup.frame != nullptr && ::IsWindowVisible(lookup.frame) != FALSE) {
        return lookup.frame;
      }
      ::Sleep(50);
    }
    return nullptr;
  }

  void close() noexcept {
    if (process_ == nullptr) {
      return;
    }
    if (frame_ != nullptr && ::IsWindow(frame_)) {
      ::PostMessageW(frame_, WM_CLOSE, 0, 0);
    }
    if (::WaitForSingleObject(process_, 5000) != WAIT_OBJECT_0) {
      ::TerminateProcess(process_, 1);
      ::WaitForSingleObject(process_, 5000);
    }
    ::CloseHandle(process_);
    process_ = nullptr;
    frame_ = nullptr;
  }

  HANDLE process_{nullptr};
  DWORD process_id_{0};
  HWND frame_{nullptr};
};

}  // namespace

TEST(demo_backend_flag_picks_the_backend) {
  // The demo has to be able to run a document through either backend: it is the only place a
  // person can see what the two actually paint. The choice is a command-line flag, and the run
  // says on stderr which backend it ended up with, so a wrapped or refused request is visible.
  const std::filesystem::path demo = demo_binary();
  REQUIRE(!demo.empty());
  TemporaryFile package(L".ofd");
  package.write(ofd::test::make_page_ofd(kBlueRectPage));
  const std::filesystem::path here = std::filesystem::temp_directory_path();

  struct Case {
    const wchar_t* flag;
    const wchar_t* expected;
  };
  const Case cases[] = {{L"--backend gdiplus", L"gdiplus"},
                        {L"--backend direct2d", L"direct2d"}};
  int index = 0;
  for (const Case& one : cases) {
    ++index;
    TemporaryFile png(L".png");
    std::error_code ignored;
    std::filesystem::remove(png.path(), ignored);
    const std::wstring arguments = std::wstring(one.flag) + L" --export-png \"" +
                                   package.path().wstring() + L"\" \"" +
                                   png.path().wstring() + L"\"";
    const DemoRun run = run_demo(demo, arguments, here / "ofdview_demo_backend.err");
    CHECK_EQ(run.exit_code, 0u);
    CHECK(std::filesystem::exists(png.path()));
    // "ofdview_demo: backend gdiplus", on the run that asked for it.
    const std::wstring wanted = std::wstring(L"backend ") + one.expected;
    CHECK(run.error_output.find(wanted) != std::wstring::npos);
  }
}

// Which system DLLs the run actually mapped, on its own report (`--report-modules`). Direct2D is
// reached through `LoadLibrary`, so a run that paints through GDI+ must not have mapped d2d1.dll
// at any point -- neither when the backend was built nor after the page was drawn.
//
// DirectWrite is a weaker claim: this library only reaches it through LoadLibrary too, but GDI+
// loads it on its own the moment a font family is created (measured on Windows 11), so a page with
// text in it drags the DLL in whoever draws -- and the compatibility layer the executable now links
// for Windows XP has already mapped it by the time the control is built, so this case does not say
// when. Its absence from the *import table* is what the guard in test_no_d3d_imports.cpp reads; here
// only the GDI+ run's d2d1.dll is asserted, and the D2D run's DWrite as the proof that the on-demand
// load really happens.
TEST(demo_reports_the_modules_it_loaded) {
  const std::filesystem::path demo = demo_binary();
  REQUIRE(!demo.empty());
  TemporaryFile package(L".ofd");
  package.write(ofd::test::make_page_ofd(kBlueRectPage));
  const std::filesystem::path here = std::filesystem::temp_directory_path();

  struct Case {
    const wchar_t* flag;
    const wchar_t* expected[4];
  };
  const Case cases[] = {
      {L"--backend gdiplus",
       {L"built, d2d1.dll not loaded", L"rendered, d2d1.dll not loaded",
        L"built, gdiplus.dll loaded", L"rendered, gdiplus.dll loaded"}},
      {L"--backend direct2d",
       {L"rendered, d2d1.dll loaded", L"rendered, DWrite.dll loaded", L"built, gdiplus.dll loaded",
        L"rendered, gdiplus.dll loaded"}},
  };
  for (const Case& one : cases) {
    TemporaryFile png(L".png");
    std::error_code ignored;
    std::filesystem::remove(png.path(), ignored);
    const std::wstring arguments = std::wstring(one.flag) + L" --report-modules --export-png \"" +
                                   package.path().wstring() + L"\" \"" + png.path().wstring() +
                                   L"\"";
    const DemoRun run = run_demo(demo, arguments, here / "ofdview_demo_modules.err");
    CHECK_EQ(run.exit_code, 0u);
    for (const wchar_t* wanted : one.expected) {
      CHECK(run.error_output.find(wanted) != std::wstring::npos);
    }
  }
}

TEST(demo_unknown_backend_is_a_usage_error) {
  // A name the demo does not know is a mistake the command line should report, not a quiet
  // fallback to AUTO: a run that asked for one rasteriser and got another is the one thing the
  // backend choice must never do.
  const std::filesystem::path demo = demo_binary();
  REQUIRE(!demo.empty());
  const std::filesystem::path here = std::filesystem::temp_directory_path();
  const DemoRun run = run_demo(demo, L"--backend metal --export-png nowhere.ofd nowhere.png",
                               here / "ofdview_demo_backend.err");
  CHECK_EQ(run.exit_code, 2u);
  CHECK(run.error_output.find(L"--backend") != std::wstring::npos);
}

TEST(demo_binary_exists) {
  const std::filesystem::path demo = demo_binary();
  REQUIRE(!demo.empty());
  CHECK(std::filesystem::exists(demo));
  CHECK(demo.filename() == kDemoName);
}

TEST(demo_smoke_run_opens_fixture_and_exports_png) {
  const std::filesystem::path demo = demo_binary();
  REQUIRE(!demo.empty());

  TemporaryFile package(L".ofd");
  package.write(ofd::test::make_page_ofd(kBlueRectPage));
  TemporaryFile png(L".png");
  std::error_code ignored;
  std::filesystem::remove(png.path(), ignored);

  const std::wstring command = L"\"" + demo.wstring() + L"\" --export-png \"" +
                               package.path().wstring() + L"\" \"" +
                               png.path().wstring() + L"\"";
  std::wstring mutable_command = command;

  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process{};
  REQUIRE(::CreateProcessW(demo.c_str(), mutable_command.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != FALSE);
  ::CloseHandle(process.hThread);

  // A demo that hangs is a test that never finishes: the wait is the guard.
  const DWORD waited = ::WaitForSingleObject(process.hProcess, 60000);
  if (waited != WAIT_OBJECT_0) {
    ::TerminateProcess(process.hProcess, 1);
  }
  DWORD exit_code = 1;
  if (waited == WAIT_OBJECT_0) {
    ::GetExitCodeProcess(process.hProcess, &exit_code);
  }
  ::CloseHandle(process.hProcess);
  REQUIRE(waited == WAIT_OBJECT_0);
  CHECK_EQ(exit_code, 0u);

  // What the demo wrote is a PNG of the page: the signature, and the header's pixel size in the
  // page's own proportion. The pixel size is the page at whatever DPI the machine runs at, so
  // this test reads the density the file declares rather than the pixels; pinning the pixels
  // belongs to the C API test, which can set the control's DPI.
  std::ifstream file(png.path(), std::ios::binary);
  REQUIRE(file.is_open());
  std::vector<unsigned char> header(24, 0);
  file.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
  REQUIRE(file.gcount() == static_cast<std::streamsize>(header.size()));

  const unsigned char signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  CHECK(std::memcmp(header.data(), signature, sizeof signature) == 0);
  REQUIRE(std::memcmp(header.data() + 12, "IHDR", 4) == 0);
  const std::uint32_t width = big_endian(header.data() + 16);
  const std::uint32_t height = big_endian(header.data() + 20);
  CHECK(width > 0);
  CHECK(height > 0);
  // 210 by 297 mm: the exported image has the page's shape, whatever it was rendered at.
  CHECK(std::abs(static_cast<double>(width) / static_cast<double>(height) - 210.0 / 297.0) <
        0.01);

  DecodedImage image;
  REQUIRE(decode_png(png.path(), &image));
  CHECK_EQ(image.width, width);
  CHECK_EQ(image.height, height);

  // The file carries the density the page was rasterised at, so what it says its millimetre size
  // is stays the page's own however many pixels the demo's DPI made of it: 210 by 297 mm to
  // within a millimetre. A file that claims 96 dpi prints half as large again on a 150% display.
  REQUIRE(image.dpi_x > 0.0);
  REQUIRE(image.dpi_y > 0.0);
  CHECK(std::abs(image.dpi_x - image.dpi_y) < 0.5);
  CHECK(std::abs(static_cast<double>(image.width) / image.dpi_x * 25.4 - 210.0) < 1.0);
  CHECK(std::abs(static_cast<double>(image.height) / image.dpi_y * 25.4 - 297.0) < 1.0);

  // The corner of an OFD page has nothing on it, so it is the white the export cleared to -- and
  // opaque, because a transparent corner is a page that prints black.
  const std::uint8_t* const corner = image.at(2, 2);
  REQUIRE(corner != nullptr);
  CHECK_EQ(corner[0], 255u);
  CHECK_EQ(corner[1], 255u);
  CHECK_EQ(corner[2], 255u);
  CHECK_EQ(corner[3], 255u);

  // And the page has its rectangle on it: blue first, then green and red, the order a 32bpp BGRA
  // buffer keeps. A page whose ink never reached the file has no such pixel at all, and a
  // writer that handed the encoder the pixels the other way round would give pure red instead.
  int blue_pixels = 0;
  for (std::uint32_t y = 0; y < image.height; ++y) {
    for (std::uint32_t x = 0; x < image.width; ++x) {
      const std::uint8_t* const pixel = image.at(x, y);
      if (pixel != nullptr && pixel[0] >= 250 && pixel[1] <= 5 && pixel[2] <= 5 &&
          pixel[3] == 255) {
        ++blue_pixels;
      }
    }
  }
  CHECK(blue_pixels > 0);
}

TEST(demo_follows_the_documents_outline) {
  // The demo's sidebar is the outline as the control hands it out: a tree whose item count is the
  // document's entry count, shown only while there is something to show.
  const std::filesystem::path demo = demo_binary();
  REQUIRE(!demo.empty());

  const TemporaryFile outlined(L".ofd");
  outlined.write(ofd::test::make_outlined_ofd(4, R"(
    <ofd:OutlineElem Title="One"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>
    <ofd:OutlineElem Title="Two"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="1"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)"));
  {
    const DemoWindow run(demo, outlined.path());
    REQUIRE(run.frame() != nullptr);
    REQUIRE(run.tree() != nullptr);
    CHECK(run.tree_is_visible());
    CHECK_EQ(run.tree_item_count(), 2);

    // The first entry names page 2 of the package, which the control counts from 0: activating it
    // -- Enter on the selected entry, the keyboard form of the double click -- moves the document
    // to that page, and the page list the host shows follows.
    const HWND tree = run.tree();
    const auto first = reinterpret_cast<HTREEITEM>(
        ::SendMessageW(tree, TVM_GETNEXTITEM, TVGN_ROOT, 0));
    REQUIRE(first != nullptr);
    ::SendMessageW(tree, TVM_SELECTITEM, TVGN_CARET, reinterpret_cast<LPARAM>(first));
    ::SendMessageW(tree, WM_KEYDOWN, VK_RETURN, 0);
    const HWND pages = ::GetDlgItem(run.frame(), 1006);
    REQUIRE(pages != nullptr);
    CHECK_EQ(static_cast<int>(::SendMessageW(pages, CB_GETCURSEL, 0, 0)), 1);
  }

  // A document that declares no outline: the pane is there and out of the way, so the pages keep
  // the width the sidebar would have taken.
  const TemporaryFile plain(L".ofd");
  plain.write(ofd::test::make_page_ofd("<ofd:Layer/>"));
  {
    const DemoWindow run(demo, plain.path());
    REQUIRE(run.frame() != nullptr);
    REQUIRE(run.tree() != nullptr);
    CHECK(!run.tree_is_visible());
  }
}
