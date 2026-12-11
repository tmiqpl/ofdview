// Tests for the windowless document API and for the page path it shares with the control. The
// control's own case is in test_view.cpp: these cases never create a window, and the shared-path
// case reaches the seam the two faces meet at -- ofd::lay_out_page -- directly.

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "doc/doc_core.hpp"
#include "ofdview/ofd_doc.h"
#include "ofdview/ofdview.h"
#include "ofd/page_layout.hpp"
#include "ofd/units.hpp"
#include "ofd/file_io.hpp"
#include "ofd/package.hpp"
#include "ofd/resources.hpp"
#include "ofd_fixture.hpp"
#include "temp_file.hpp"
#include "test_framework.hpp"
#include "view/view_core.hpp"
#include "window_host.hpp"
#include <objbase.h>

namespace {

// The one red shape a seal page needs to lay out to something with ink in it.
constexpr char kRedSeal[] =
    "<ofd:PathObject ID=\"1\" Boundary=\"0 0 30 20\" Data=\"M 0 0 L 30 0 L 30 20 L 0 20 Z\" "
    "Fill=\"true\" FillColor=\"255 0 0\"/>";

// One page package whose Document.xml declares `document_box` and whose page declares
// `page_box` of its own, with `content` inside its `ofd:Content`.
std::vector<std::byte> page_ofd(std::string_view document_box, std::string_view page_box,
                                std::string_view content) {
  const std::string declaration = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
  const std::string ns = "xmlns:ofd=\"http://www.ofdspec.org/2016\"";
  ofd::test::ZipWriter writer;
  writer.add("OFD.xml", declaration + "<ofd:OFD " + ns +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody><ofd:DocRoot>"
                             "Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             declaration + "<ofd:Document " + ns +
                 "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>" +
                 std::string(document_box) + "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData>"
                 "<ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                 "</ofd:Pages></ofd:Document>");
  writer.add("Doc_0/Pages/Page_0/Content.xml",
             declaration + "<ofd:Page " + ns + "><ofd:Area><ofd:PhysicalBox>" +
                 std::string(page_box) + "</ofd:PhysicalBox></ofd:Area><ofd:Content>" +
                 std::string(content) + "</ofd:Content></ofd:Page>");
  return writer.finish();
}

// A page whose left half is black -- millimetres in, pixels out -- so a render can be asked
// about its ink, its paper and, after a quarter turn, which half of the box the ink landed in.
constexpr char kLeftHalfPage[] =
    "<ofd:Layer>"
    "<ofd:PathObject ID=\"1\" Boundary=\"0 0 50 50\" Fill=\"true\" FillColor=\"#000000\" "
    "Data=\"M 0 0 L 50 0 L 50 50 L 0 50 Z\"/>"
    "</ofd:Layer>";

// A run of text whose font resource the package does not ship: both faces fall back to a system
// font, and a text run is where the two backends stop agreeing pixel for pixel.
constexpr char kTextLayer[] =
    "<ofd:Layer><ofd:TextObject ID=\"2\" Font=\"10\" Size=\"8\" Boundary=\"60 10 30 10\" "
    "FillColor=\"#102030\"><ofd:TextCode X=\"62\" Y=\"18\">OfdView</ofd:TextCode>"
    "</ofd:TextObject></ofd:Layer>";

constexpr std::uint32_t kInk = 0xFF000000u;       // opaque black, premultiplied BGRA
constexpr std::uint32_t kPaper = 0xFFFFFFFFu;     // opaque white
constexpr std::uint32_t kSentinel = 0xFF00FF00u;  // opaque green: what a render must not touch
constexpr std::uint8_t kPadding = 0xCD;           // the same, for the bytes between two rows

// A surface over a buffer of the test's own: every pixel is the sentinel, and so is every byte of
// the padding a stride leaves, so "left as it was" is a comparison of pixels.
struct OwnedSurface {
  std::vector<std::uint8_t> bytes;
  ofd::doc::Surface view;
};

OwnedSurface make_surface(int width, int height, int padding) {
  OwnedSurface owned;
  owned.view.width = width;
  owned.view.height = height;
  owned.view.stride = width * 4 + padding;
  owned.bytes.assign(static_cast<std::size_t>(owned.view.stride) *
                         static_cast<std::size_t>(height),
                     kPadding);
  owned.view.pixels = owned.bytes.data();
  for (int y = 0; y < height; ++y) {
    auto* row = reinterpret_cast<std::uint32_t*>(
        owned.bytes.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(owned.view.stride));
    for (int x = 0; x < width; ++x) {
      row[x] = kSentinel;
    }
  }
  return owned;
}

// One word of the surface, in the 0xAARRGGBB order the pixel layout stores.
std::uint32_t pixel_of(const ofd::doc::Surface& surface, int x, int y) {
  std::uint32_t word = 0;
  std::memcpy(&word,
              surface.pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(surface.stride) +
                  static_cast<std::size_t>(x) * 4,
              sizeof word);
  return word;
}

// The rasteriser these cases draw through: the one this run's OFDVIEW_BACKEND names, made once for
// the suite. A document has no backend of its own, so the drawing half brings one -- what the C
// API's document handle does, and what a host of the model would do.
ofd::render::Backend& test_backend() {
  static std::unique_ptr<ofd::render::Backend> backend = [] {
    const ofd::render::BackendChoice choice = ofd::render::choose_backend(OFD_BACKEND_AUTO);
    std::string error;
    return ofd::render::create_backend(choice.kind, choice.allow_fallback, &error);
  }();
  return *backend;
}

// Refuses every rasteriser for as long as it exists, and clears the probe however the test ends:
// a probe left in place would make every later create() in the run fail.
struct ProbeRefusal {
  ProbeRefusal() {
    ofd::render::set_backend_probe_for_testing(+[](ofd::render::BackendKind) { return false; });
  }
  ProbeRefusal(const ProbeRefusal&) = delete;
  ProbeRefusal& operator=(const ProbeRefusal&) = delete;
  ~ProbeRefusal() { ofd::render::set_backend_probe_for_testing(nullptr); }
};

}  // namespace

TEST(shared_path_lays_out_a_page_and_its_seal) {
  // One page, one stamp on it: the seam both the control and the document API go through.
  const std::vector<std::byte> bytes =
      ofd::test::make_sealed_ofd(kRedSeal, "90 8 30 20");
  ofd::Package package = ofd::Package::open_bytes(ofd::test::copy_bytes(bytes));
  const ofd::ResourceSet resources = ofd::load_resources(package);
  const ofd::SealSet seals = ofd::load_seals(package);
  REQUIRE(seals.stamps.size() == std::size_t{1});
  CHECK_EQ(seals.stamps[0].page_id, std::string("1"));

  std::string report;
  const ofd::DisplayList list = ofd::lay_out_page(package, resources, seals, 0, &report);
  CHECK(list.width_dip > 0.0f);
  CHECK(list.height_dip > 0.0f);
  CHECK_EQ(report, std::string());
  CHECK(!list.items.empty());
}

TEST(doc_page_size_is_points) {
  // pdfium's unit: a 210 x 297 mm page is 595.28 x 841.89 points.
  const std::vector<std::byte> bytes = page_ofd("0 0 210 297", "0 0 210 297", "");
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  CHECK_EQ(document->page_count(), 1);

  double width_pt = 0.0;
  double height_pt = 0.0;
  document->page_size_pt(0, &width_pt, &height_pt);
  CHECK(std::fabs(width_pt - 210.0 * 72.0 / 25.4) < 0.01);
  CHECK(std::fabs(height_pt - 297.0 * 72.0 / 25.4) < 0.01);
}

TEST(doc_page_size_reads_the_page_box_not_the_document_page_area) {
  // The page's own PhysicalBox is the box the paint fills, so it is the box the size is about:
  // Document.xml's PageArea says 210 x 297, the page says 100 x 50.
  const std::vector<std::byte> bytes = page_ofd("0 0 210 297", "0 0 100 50", "");
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);

  double width_pt = 0.0;
  double height_pt = 0.0;
  document->page_size_pt(0, &width_pt, &height_pt);
  CHECK(std::fabs(width_pt - 100.0 * 72.0 / 25.4) < 0.01);
  CHECK(std::fabs(height_pt - 50.0 * 72.0 / 25.4) < 0.01);
}

TEST(doc_open_distinguishes_an_unreadable_file_from_a_bad_package) {
  CHECK(ofd::test::throws<ofd::doc::DocOpenError>(
      [] { ofd::doc::DocCore::open_path(L"no such file.ofd"); }));
  CHECK(ofd::test::throws<ofd::PackageError>([] {
    ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(ofd::test::as_bytes("nope")));
  }));
}

TEST(doc_open_reads_a_file) {
  const std::vector<std::byte> bytes = page_ofd("0 0 210 297", "0 0 210 297", "");
  const ofd::test::TemporaryFile file(bytes, "doc_open");

  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_path(file.path_object().wstring());
  REQUIRE(document != nullptr);
  CHECK_EQ(document->page_count(), 1);
}

// Two runs of the suite -- or two entries of one ctest invocation -- write and open these files at
// the same time, so a name has to be the run's, not the case's.
TEST(temporary_files_with_one_tag_do_not_share_a_name) {
  const std::vector<std::byte> bytes = page_ofd("0 0 210 297", "0 0 210 297", "");
  const ofd::test::TemporaryFile first(bytes, "same_tag");
  const ofd::test::TemporaryFile second(bytes, "same_tag");
  CHECK(std::wstring(first.path()) != std::wstring(second.path()));
  CHECK(std::filesystem::exists(first.path_object()));
  CHECK(std::filesystem::exists(second.path_object()));
}

namespace {
void check_translucent_composite(ofd::render::BackendKind kind) {
  const auto bytes = page_ofd("0 0 100 50", "0 0 100 50", R"(
    <ofd:Layer ID="1"><ofd:CompositeObject ID="2" ResourceID="9" Boundary="0 0 90 50" Alpha="102">
      <ofd:PathObject ID="3" Boundary="0 0 60 50" Fill="true" FillColor="0 0 0" Stroke="false" Data="M 0 0 L 60 0 L 60 50 L 0 50 C"/>
      <ofd:PathObject ID="4" Boundary="30 0 60 50" Fill="true" FillColor="0 0 0" Stroke="false" Data="M 0 0 L 60 0 L 60 50 L 0 50 C"/>
    </ofd:CompositeObject></ofd:Layer>)");
  auto document = ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  // A document has no rasteriser of its own: the caller brings the one the page is drawn with.
  std::string open_error;
  std::unique_ptr<ofd::render::Backend> backend =
      ofd::render::create_backend(kind, false, &open_error);
  REQUIRE(backend != nullptr);
  ofd::doc::PageCore page{document.get(), 0};
  OwnedSurface surface = make_surface(100, 50, 0);
  std::string error;
  REQUIRE(ofd::doc::render_page_to_surface(*backend, *document, page, surface.view,
                                           0, 0, 100, 50, 0, &error) ==
          ofd::doc::RenderResult::Drawn);
  // The two black paths form one 40%-opaque group, including where they overlap.
  CHECK_EQ(pixel_of(surface.view, 15, 25), 0xFF999999u);
  CHECK_EQ(pixel_of(surface.view, 45, 25), 0xFF999999u);
  CHECK_EQ(pixel_of(surface.view, 75, 25), 0xFF999999u);
  CHECK_EQ(pixel_of(surface.view, 95, 25), kPaper);
}
}  // namespace

TEST_REQUIRES_BACKEND(Direct2D, doc_translucent_composite_direct2d) {
  check_translucent_composite(ofd::render::BackendKind::Direct2D);
}
TEST_REQUIRES_BACKEND(GdiPlus, doc_translucent_composite_gdiplus) {
  check_translucent_composite(ofd::render::BackendKind::GdiPlus);
}

TEST(doc_render_draws_the_ink_and_the_paper_and_nothing_beyond_the_box) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  OwnedSurface owned = make_surface(128, 128, 0);
  std::string error;
  REQUIRE(ofd::doc::RenderResult::Drawn == ofd::doc::render_page_to_surface(
      test_backend(), *document, page, owned.view, 0, 0, 100, 50, 0, &error));
  CHECK_EQ(error, std::string());

  // 100 x 50 mm at a 100 x 50 pixel box is one pixel per millimetre: the left half is the ink,
  // the right half is the paper the page is cleared to.
  CHECK_EQ(pixel_of(owned.view, 25, 25), kInk);
  CHECK_EQ(pixel_of(owned.view, 75, 25), kPaper);
  // Outside the box the caller's own pixels are still there.
  CHECK_EQ(pixel_of(owned.view, 110, 100), kSentinel);
  CHECK_EQ(pixel_of(owned.view, 25, 60), kSentinel);
}

TEST(doc_render_respects_a_padded_stride_and_the_box_origin) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  // 20 x 10 pixels over a page 100 x 50 mm wide: one pixel per 5 mm, so the left half's ink is the
  // box's left 10 columns.
  OwnedSurface owned = make_surface(64, 64, 16);
  std::string error;
  REQUIRE(ofd::doc::RenderResult::Drawn == ofd::doc::render_page_to_surface(
      test_backend(), *document, page, owned.view, 10, 7, 20, 10, 0, &error));

  // The box's columns 0-9 are the page's left half -- the ink -- and 10-19 its paper.
  CHECK_EQ(pixel_of(owned.view, 10, 7), kInk);
  CHECK_EQ(pixel_of(owned.view, 19, 7), kInk);
  CHECK_EQ(pixel_of(owned.view, 20, 7), kPaper);
  CHECK_EQ(pixel_of(owned.view, 29, 16), kPaper);
  CHECK_EQ(pixel_of(owned.view, 9, 7), kSentinel);
  CHECK_EQ(pixel_of(owned.view, 10, 6), kSentinel);
  CHECK_EQ(pixel_of(owned.view, 30, 7), kSentinel);
  CHECK_EQ(pixel_of(owned.view, 10, 17), kSentinel);

  // The padding between two rows is the test's bytes, not the renderer's.
  bool untouched = true;
  for (int y = 0; y < owned.view.height; ++y) {
    const std::uint8_t* row =
        owned.view.pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(owned.view.stride);
    for (int x = owned.view.width * 4; x < owned.view.stride; ++x) {
      if (row[x] != kPadding) {
        untouched = false;
      }
    }
  }
  CHECK(untouched);
}

TEST(doc_render_clips_a_box_that_runs_off_the_surface) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  OwnedSurface owned = make_surface(32, 32, 0);
  std::string error;
  // A box 100 x 50 pixels at (-20, -10): its top-left corner is off the surface, and what fits is
  // drawn. Source (20, 10) lands on the surface's (0, 0) and is ink; source (65, 40) is paper.
  REQUIRE(ofd::doc::RenderResult::Drawn == ofd::doc::render_page_to_surface(
      test_backend(), *document, page, owned.view, -20, -10, 100, 50, 0, &error));
  CHECK_EQ(pixel_of(owned.view, 0, 0), kInk);
  CHECK_EQ(pixel_of(owned.view, 10, 0), kInk);
  // Destination (29, 0) is source (49, 10): still the page's left half, and ink.
  CHECK_EQ(pixel_of(owned.view, 29, 0), kInk);
  // The surface's last column is destination 31, which is source 51: the page's right half, and
  // paper -- so the clip did not stop a column early.
  CHECK_EQ(pixel_of(owned.view, 31, 20), kPaper);
  CHECK_EQ(pixel_of(owned.view, 31, 0), kPaper);
}

TEST(doc_render_refuses_a_box_with_no_size) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  OwnedSurface owned = make_surface(16, 16, 0);
  std::string error;
  CHECK(ofd::doc::RenderResult::InvalidArgument ==
        ofd::doc::render_page_to_surface(test_backend(), *document, page, owned.view,
                                         0, 0, 0, 10, 0, &error));
  CHECK_EQ(error, std::string("the box has no area"));
  CHECK_EQ(pixel_of(owned.view, 0, 0), kSentinel);
}

TEST(doc_render_rotates_clockwise_by_a_quarter) {
  // 100 x 50 mm turned 90 degrees is 50 x 100: the box is the rotated page, so the fit is the
  // rotated fit. The ink was the page's left half and is now the top half of the box.
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  OwnedSurface owned = make_surface(64, 128, 0);
  std::string error;
  REQUIRE(ofd::doc::RenderResult::Drawn == ofd::doc::render_page_to_surface(
      test_backend(), *document, page, owned.view, 0, 0, 50, 100, 90, &error));
  CHECK_EQ(pixel_of(owned.view, 25, 10), kInk);
  CHECK_EQ(pixel_of(owned.view, 25, 90), kPaper);
  CHECK_EQ(pixel_of(owned.view, 55, 50), kSentinel);

  // A half turn puts the ink on the right and a three-quarter turn on the bottom.
  OwnedSurface half = make_surface(128, 64, 0);
  REQUIRE(ofd::doc::RenderResult::Drawn == ofd::doc::render_page_to_surface(
      test_backend(), *document, page, half.view, 0, 0, 100, 50, 180, &error));
  CHECK_EQ(pixel_of(half.view, 25, 25), kPaper);
  CHECK_EQ(pixel_of(half.view, 75, 25), kInk);

  OwnedSurface three_quarters = make_surface(64, 128, 0);
  REQUIRE(ofd::doc::RenderResult::Drawn == ofd::doc::render_page_to_surface(
      test_backend(), *document, page, three_quarters.view, 0, 0, 50, 100, 270, &error));
  CHECK_EQ(pixel_of(three_quarters.view, 25, 10), kPaper);
  CHECK_EQ(pixel_of(three_quarters.view, 25, 90), kInk);
}

TEST(doc_render_refuses_a_rotation_that_is_not_a_quarter) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  OwnedSurface owned = make_surface(32, 32, 0);
  std::string error;
  CHECK(ofd::doc::RenderResult::InvalidArgument ==
        ofd::doc::render_page_to_surface(test_backend(), *document, page, owned.view,
                                         0, 0, 32, 32, 45, &error));
  CHECK_EQ(error, std::string("rotate must be 0, 90, 180 or 270"));
  CHECK_EQ(pixel_of(owned.view, 0, 0), kSentinel);
}

TEST(doc_render_matches_the_control_export) {
  // The promise the two faces are one page path: the control's own export of a page and this
  // API's render of it are the same pixels, at the same scale, on the same backend. The page has
  // ink, paper and a text run in it, because text and antialiasing are where two backends stop
  // agreeing and where a comparison of two different rasterisers would be a mistake.
  const std::vector<std::byte> bytes =
      ofd::test::make_page_ofd(std::string(kLeftHalfPage) + kTextLayer, 100.0f, 50.0f);
  const ofd::test::TemporaryFile file(bytes, "matches_control");

  ofd::test::MessageWindow host;
  ofd_view* view = nullptr;
  REQUIRE(ofd_view_create(host.get(), nullptr, &view) == OFD_OK);
  REQUIRE(view != nullptr);
  ofd::ui::core_of(view)->on_dpi_changed(96, 800, 600);
  REQUIRE(ofd_view_open(view, file.path()) == OFD_OK);

  ofd_bitmap exported{};
  REQUIRE(ofd_view_render_to_bitmap(view, 0, 1.0f, &exported) == OFD_OK);

  // The page is drawn with the backend the control actually got, and no fallback: the two backends
  // do not agree with each other, so comparing across them would test nothing.
  const ofd::render::BackendKind same_kind = ofd_view_backend(view) == OFD_BACKEND_GDIPLUS
                                                 ? ofd::render::BackendKind::GdiPlus
                                                 : ofd::render::BackendKind::Direct2D;
  std::string backend_error;
  std::unique_ptr<ofd::render::Backend> backend =
      ofd::render::create_backend(same_kind, false, &backend_error);
  REQUIRE(backend != nullptr);
  CHECK(backend->kind() == same_kind);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_path(file.path_object().wstring());
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};
  page.list = document->retain_page_display_list(0, &page.report);
  OwnedSurface owned =
      make_surface(static_cast<int>(exported.width), static_cast<int>(exported.height), 0);
  std::string error;
  REQUIRE(ofd::doc::RenderResult::Drawn ==
          ofd::doc::render_page_to_surface(*backend, *document, page, owned.view, 0, 0,
                                           static_cast<int>(exported.width),
                                           static_cast<int>(exported.height), 0, &error));

  // The same size, and the same picture: the two faces are one page path and one backend. Their
  // scales are computed independently, though -- the control fits the page into the bitmap it
  // exported and this API is asked for that bitmap's size -- and the two answers differ in the
  // fourth decimal (1.0000 against 1.0001). An antialiased clip hides that; a clip snapped to
  // whole pixels shows it as a one-pixel fringe (TODO.md's masked-layer entry measures 377 pixels,
  // worst channel 12). So the comparison takes the suite's tolerance -- two levels per channel, as
  // test_view.cpp's control-vs-offscreen case -- rather than pin one renderer's edge.
  std::string mismatch;
  if (owned.view.width != static_cast<int>(exported.width) ||
      owned.view.height != static_cast<int>(exported.height)) {
    mismatch = "the control exported " + std::to_string(exported.width) + " x " +
               std::to_string(exported.height) + ", this API drew " +
               std::to_string(owned.view.width) + " x " + std::to_string(owned.view.height);
  } else {
    int worst = 0;
    int differing = 0;
    for (int y = 0; y < owned.view.height; ++y) {
      for (int x = 0; x < owned.view.width; ++x) {
        const std::uint8_t* theirs =
            exported.pixels + static_cast<std::size_t>(y) * exported.stride + x * 4;
        const std::uint8_t* ours =
            owned.view.pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(owned.view.stride) +
            x * 4;
        int delta = 0;
        for (int channel = 0; channel < 4; ++channel) {
          delta = std::max(delta, std::abs(static_cast<int>(theirs[channel]) -
                                            static_cast<int>(ours[channel])));
        }
        worst = std::max(worst, delta);
        if (delta != 0) {
          ++differing;
        }
      }
    }
    if (worst > 2) {
      mismatch = "the worst channel differs by " + std::to_string(worst) + " over " +
                 std::to_string(differing) + " pixels";
    }
  }
  CHECK_EQ(mismatch, std::string());

  ofd_view_destroy(view);
  ofd_view_free_bitmap(&exported);
}

TEST(doc_api_init_is_per_thread_and_refcounted) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);

  REQUIRE(ofd_init(nullptr) == OFD_OK);
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  ofd_shutdown();
  ofd_shutdown();

  // Still one reference: the thread is initialised and a document opens.
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  REQUIRE(document != nullptr);
  CHECK_EQ(ofd_doc_page_count(document), 1);
  ofd_doc_close(document);
  ofd_shutdown();

  // The last reference is gone, so there is no library for an open to open into.
  ofd_doc* refused = nullptr;
  CHECK_EQ(ofd_doc_open_memory(bytes.data(), bytes.size(), &refused), OFD_E_INVALID_ARG);
  CHECK(refused == nullptr);
  CHECK_EQ(ofd_last_error(), OFD_E_INVALID_ARG);
  CHECK(std::string(ofd_last_error_message()).find("ofd_init") != std::string::npos);
}

TEST(doc_api_refuses_a_thread_that_never_initialised) {
  std::thread worker([] {
    ofd_doc* document = nullptr;
    CHECK_EQ(ofd_doc_open(L"whatever.ofd", &document), OFD_E_INVALID_ARG);
    CHECK(document == nullptr);
    CHECK_EQ(ofd_last_error(), OFD_E_INVALID_ARG);
    CHECK_EQ(ofd_last_error_message()[0] == '\0' ? 1 : 0, 0);
  });
  worker.join();
}

TEST(doc_api_settles_the_threads_backend) {
  // GDI+ is on every Windows there is, so naming it makes the case independent of what this
  // machine can make of Direct2D.
  ofd_init_options options{};
  options.struct_size = sizeof options;
  options.backend = OFD_BACKEND_GDIPLUS;
  REQUIRE(ofd_init(&options) == OFD_OK);
  REQUIRE(ofd_init(&options) == OFD_OK);
  REQUIRE(ofd_init(nullptr) == OFD_OK);

  options.backend = OFD_BACKEND_DIRECT2D;
  CHECK_EQ(ofd_init(&options), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_last_error(), OFD_E_INVALID_ARG);
  CHECK(std::string(ofd_last_error_message()).find("backend") != std::string::npos);

  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  CHECK_EQ(ofd_doc_backend(document), OFD_BACKEND_GDIPLUS);
  ofd_doc_close(document);

  ofd_shutdown();
  ofd_shutdown();
  ofd_shutdown();
}

TEST(doc_api_answers_a_documents_pages_in_points) {
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const std::vector<std::byte> bytes = page_ofd("0 0 141.73 70.87", "0 0 100 50", kLeftHalfPage);
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  REQUIRE(document != nullptr);

  CHECK_EQ(ofd_doc_page_count(document), 1);
  CHECK(ofd_doc_backend(document) == OFD_BACKEND_DIRECT2D ||
        ofd_doc_backend(document) == OFD_BACKEND_GDIPLUS);

  double width_pt = 0.0;
  double height_pt = 0.0;
  CHECK_EQ(ofd_doc_page_size(document, 0, &width_pt, &height_pt), OFD_OK);
  CHECK(std::fabs(width_pt - 100.0 * 72.0 / 25.4) < 0.01);
  CHECK(std::fabs(height_pt - 50.0 * 72.0 / 25.4) < 0.01);

  ofd_page* page = nullptr;
  CHECK_EQ(ofd_page_open(document, 0, &page), OFD_OK);
  REQUIRE(page != nullptr);
  CHECK_EQ(ofd_page_size(page, &width_pt, &height_pt), OFD_OK);
  CHECK(std::fabs(width_pt - 100.0 * 72.0 / 25.4) < 0.01);
  CHECK_EQ(ofd_page_report(page), std::string());

  ofd_page_close(page);
  ofd_doc_close(document);
  ofd_shutdown();
}

TEST(doc_api_writes_into_a_surface_the_caller_owns) {
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  ofd_page* page = nullptr;
  REQUIRE(ofd_page_open(document, 0, &page) == OFD_OK);

  // A buffer with a stride of its own, so a render that walked the rows by width would land
  // wrong.
  std::vector<std::uint8_t> bytes_of_pixels(64 * 4 * 64, 0);
  ofd_surface surface{};
  REQUIRE(ofd_surface_init(&surface, bytes_of_pixels.data(), 64, 64, 64 * 4 + 8) == OFD_OK);
  CHECK_EQ(surface.width, 64);
  CHECK_EQ(surface.stride, 64 * 4 + 8);

  CHECK_EQ(ofd_page_render(page, &surface, 0, 0, 100, 50, 0), OFD_OK);
  ofd_page_render(page, &surface, 0, 0, 0, 50, 0);
  CHECK_EQ(ofd_last_error(), OFD_E_INVALID_ARG);

  CHECK_EQ(ofd_page_render(page, &surface, 0, 0, 100, 50, 45), OFD_E_INVALID_ARG);
  CHECK(std::string(ofd_last_error_message()).find("rotate") != std::string::npos);

  ofd_page_close(page);
  ofd_doc_close(document);
  ofd_shutdown();
}

TEST(doc_api_allocates_a_surface) {
  ofd_surface surface{};
  REQUIRE(ofd_surface_alloc(&surface, 40, 30) == OFD_OK);
  REQUIRE(surface.pixels != nullptr);
  CHECK_EQ(surface.width, 40);
  CHECK_EQ(surface.height, 30);
  CHECK_EQ(surface.stride, 40 * 4);
  ofd_surface_free(&surface);
  CHECK(surface.pixels == nullptr);
  CHECK_EQ(surface.width, 0);
  CHECK_EQ(surface.stride, 0);

  CHECK_EQ(ofd_surface_alloc(&surface, 0, 10), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_surface_init(nullptr, nullptr, 1, 1, 0), OFD_E_INVALID_ARG);
  ofd_surface_free(nullptr);
}

// The allocator writes a stride of its own, so it has to refuse a row it cannot write: a width
// whose four-byte row does not fit an int used to wrap into a negative stride, and the render
// then walked backwards through the pixels.
TEST(doc_api_refuses_a_surface_row_an_int_cannot_measure) {
  ofd_surface surface{};
  const int width = (std::numeric_limits<int>::max)() / 4 + 1;
  CHECK_EQ(ofd_surface_alloc(&surface, width, 1), OFD_E_INVALID_ARG);
  CHECK(surface.pixels == nullptr);
  CHECK_EQ(surface.stride, 0);
}

TEST(doc_api_refuses_a_page_whose_document_closed) {
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  ofd_page* page = nullptr;
  REQUIRE(ofd_page_open(document, 0, &page) == OFD_OK);
  ofd_doc_close(document);

  std::vector<std::uint8_t> pixels(4, 0);
  ofd_surface surface{};
  REQUIRE(ofd_surface_init(&surface, pixels.data(), 1, 1, 0) == OFD_OK);
  CHECK_EQ(ofd_page_render(page, &surface, 0, 0, 1, 1, 0), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_last_error(), OFD_E_INVALID_ARG);
  double width_pt = 0.0;
  double height_pt = 0.0;
  CHECK_EQ(ofd_page_size(page, &width_pt, &height_pt), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_page_report(page), std::string());
  CHECK_EQ(ofd_last_error(), OFD_E_INVALID_ARG);
  CHECK(std::string(ofd_last_error_message()).find("closed") != std::string::npos);

  ofd_page_close(page);
  ofd_shutdown();
}

TEST(doc_api_says_why_an_open_failed) {
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  ofd_doc* document = nullptr;
  CHECK_EQ(ofd_doc_open(L"no document is called this.ofd", &document), OFD_E_OPEN_FAILED);
  CHECK(document == nullptr);
  CHECK_EQ(ofd_last_error(), OFD_E_OPEN_FAILED);
  CHECK(std::string(ofd_last_error_message()).find("no document is called this.ofd") !=
        std::string::npos);
  CHECK_EQ(ofd_doc_open(nullptr, &document), OFD_E_INVALID_ARG);

  const std::vector<std::byte> junk = ofd::test::copy_bytes(ofd::test::as_bytes("not a package"));
  CHECK_EQ(ofd_doc_open_memory(junk.data(), junk.size(), &document), OFD_E_PARSE_FAILED);
  CHECK(document == nullptr);
  CHECK(!std::string(ofd_last_error_message()).empty());
  ofd_shutdown();
}

TEST(doc_api_page_report_names_what_was_not_read) {
  // A Boundary written with three numbers instead of four is what the schema layer reports, and
  // the page's report is the control's wording: the page, a count, and the first element.
  const char* unreadable =
      "<ofd:Layer><ofd:PathObject ID=\"1\" Boundary=\"0 0 10\" Data=\"M 0 0 L 1 1\"/>"
      "</ofd:Layer>";
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", unreadable);
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  ofd_page* page = nullptr;
  REQUIRE(ofd_page_open(document, 0, &page) == OFD_OK);

  const std::string report(ofd_page_report(page));
  CHECK(report.find("page 1:") == 0);
  CHECK(report.find("Boundary") != std::string::npos);

  ofd_page_close(page);
  ofd_doc_close(document);
  ofd_shutdown();
}

TEST(doc_api_refuses_an_index_that_is_not_a_page) {
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);

  ofd_page* page = nullptr;
  CHECK_EQ(ofd_page_open(document, 1, &page), OFD_E_INVALID_ARG);
  CHECK(page == nullptr);
  CHECK_EQ(ofd_page_open(document, -1, &page), OFD_E_INVALID_ARG);
  double width_pt = 0.0;
  double height_pt = 0.0;
  CHECK_EQ(ofd_doc_page_size(document, 1, &width_pt, &height_pt), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_doc_page_count(nullptr), 0);

  ofd_doc_close(document);
  ofd_shutdown();
}

TEST(doc_api_readme_snippet_draws_a_page) {
  // The README's sequence, in the order it gives it, on a package written to a file: a page at
  // 144 DPI, allocated by the library and drawn into the caller's box.
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  const ofd::test::TemporaryFile file(bytes, "readme_snippet");

  ofd_init_options options = {0};
  options.struct_size = sizeof options;
  options.backend = OFD_BACKEND_AUTO;
  REQUIRE(ofd_init(&options) == OFD_OK);

  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open(file.path(), &document) == OFD_OK);
  REQUIRE(document != nullptr);

  double width_pt = 0.0;
  double height_pt = 0.0;
  REQUIRE(ofd_doc_page_size(document, 0, &width_pt, &height_pt) == OFD_OK);

  ofd_page* page = nullptr;
  REQUIRE(ofd_page_open(document, 0, &page) == OFD_OK);

  ofd_surface flat = {0};
  REQUIRE(ofd_surface_alloc(&flat, (int)(width_pt * 2.0), (int)(height_pt * 2.0)) == OFD_OK);
  REQUIRE(ofd_page_render(page, &flat, 0, 0, (int)flat.width, (int)flat.height, 0) == OFD_OK);

  // Twice the point size, so 144 DPI: the left half of the page is the ink and the right its paper.
  const int middle = flat.height / 2;
  const auto word_at = [&flat](int x, int y) {
    std::uint32_t word = 0;
    std::memcpy(&word,
                flat.pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(flat.stride) +
                    static_cast<std::size_t>(x) * 4,
                sizeof word);
    return word;
  };
  CHECK_EQ(word_at(flat.width / 4, middle), kInk);
  CHECK_EQ(word_at(flat.width * 3 / 4, middle), kPaper);

  ofd_page_close(page);
  ofd_doc_close(document);
  ofd_surface_free(&flat);
  ofd_shutdown();
}

// ofd_doc.h promises ofd_init() is the thread the rasteriser's COM apartment is made on. WIC is
// created through CoCreateInstance on the opening thread, and an apartment is per thread, so a
// second thread without one cannot make Direct2D at all -- it falls back or, when the caller named
// the backend, fails.
TEST(doc_api_second_thread_gets_its_own_com_apartment) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  ofd_init_options options = {0};
  options.struct_size = sizeof options;
  options.backend = OFD_BACKEND_DIRECT2D;
  REQUIRE(ofd_init(&options) == OFD_OK);
  ofd_doc* main_document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &main_document) == OFD_OK);
  ofd_doc_close(main_document);
  ofd_shutdown();

  bool initialised = false;
  bool opened = false;
  std::thread worker([&] {
    ofd_init_options thread_options = {0};
    thread_options.struct_size = sizeof thread_options;
    thread_options.backend = OFD_BACKEND_DIRECT2D;
    initialised = ofd_init(&thread_options) == OFD_OK;
    ofd_doc* document = nullptr;
    opened = ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK;
    if (document != nullptr) {
      ofd_doc_close(document);
    }
    ofd_shutdown();
  });
  worker.join();
  CHECK(initialised);
  CHECK(opened);
}

TEST_REQUIRES_BACKEND(Direct2D, doc_api_releases_its_com_references_after_close) {
  const auto bytes = ofd::test::make_minimal_ofd(1, 100.0f, 100.0f);
  HRESULT result = E_FAIL;
  bool opened = false;
  std::thread thread([&] {
    ofd_init_options options{};
    options.struct_size = sizeof options;
    options.backend = OFD_BACKEND_DIRECT2D;
    if (ofd_init(&options) == OFD_OK) {
      ofd_doc* document = nullptr;
      opened = ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK;
      ofd_doc_close(document);
      ofd_shutdown();
      result = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
      if (SUCCEEDED(result)) {
        ::CoUninitialize();
      }
    }
  });
  thread.join();
  REQUIRE(opened);
  CHECK_EQ(result, S_OK);
}

TEST(doc_api_handle_survives_its_document_but_not_its_life) {
  // The promises of ofd_doc.h: a page whose document closed is refused, closing a document twice
  // does nothing, and a stale document handle cannot reach the document that reuses its memory.
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const std::vector<std::byte> first = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  const std::vector<std::byte> second = page_ofd("0 0 100 50", "0 0 100 50", "");

  ofd_doc* a = nullptr;
  REQUIRE(ofd_doc_open_memory(first.data(), first.size(), &a) == OFD_OK);
  ofd_page* page_a = nullptr;
  REQUIRE(ofd_page_open(a, 0, &page_a) == OFD_OK);
  ofd_doc_close(a);

  // A second document, which the allocator may well place where the first one was.
  ofd_doc* b = nullptr;
  REQUIRE(ofd_doc_open_memory(second.data(), second.size(), &b) == OFD_OK);
  CHECK_EQ(ofd_doc_page_count(b), 1);

  // The page of the closed document is refused, not followed into b.
  std::vector<std::uint8_t> pixels(100 * 50 * 4, 0);
  ofd_surface surface{};
  REQUIRE(ofd_surface_init(&surface, pixels.data(), 100, 50, 0) == OFD_OK);
  CHECK_EQ(ofd_page_render(page_a, &surface, 0, 0, 100, 50, 0), OFD_E_INVALID_ARG);
  std::uint32_t untouched = 0;
  std::memcpy(&untouched,
              surface.pixels + static_cast<std::size_t>(25) * static_cast<std::size_t>(surface.stride) +
                  static_cast<std::size_t>(25) * 4,
              sizeof untouched);
  CHECK_EQ(untouched, 0u);  // nothing was drawn

  // And closing the stale document handle again leaves b alone: it is still open and drawable.
  ofd_doc_close(a);
  CHECK_EQ(ofd_doc_page_count(b), 1);
  ofd_page* page_b = nullptr;
  REQUIRE(ofd_page_open(b, 0, &page_b) == OFD_OK);
  CHECK_EQ(ofd_page_render(page_b, &surface, 0, 0, 100, 50, 0), OFD_OK);

  ofd_page_close(page_a);
  ofd_page_close(page_b);
  ofd_doc_close(b);
  ofd_shutdown();
}

TEST(doc_page_handle_holds_its_own_layout) {
  // A page handle is opened once and drawn many times: what it holds is that page's layout, whatever
  // else the document lays out in between -- four pages, one more than the document keeps.
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(
          ofd::test::copy_bytes(ofd::test::make_minimal_ofd(4, 100.0f, 50.0f)));
  REQUIRE(document != nullptr);
  CHECK_EQ(document->page_count(), 4);

  std::vector<ofd::doc::PageCore> pages;
  for (int index = 0; index < 4; ++index) {
    ofd::doc::PageCore page{document.get(), index};
    page.list = document->retain_page_display_list(index, &page.report);
    pages.push_back(std::move(page));
  }
  CHECK_EQ(document->layout_count(), 4);

  OwnedSurface owned = make_surface(100, 50, 0);
  std::string error;
  for (const ofd::doc::PageCore& page : pages) {
    for (int render = 0; render < 3; ++render) {
      REQUIRE(ofd::doc::RenderResult::Drawn ==
              ofd::doc::render_page_to_surface(test_backend(), *document, page, owned.view,
                                               0, 0, 100, 50, 0, &error));
    }
  }
  // Twelve renders later, still four layouts: the document's cache is not what a handle draws from.
  CHECK_EQ(document->layout_count(), 4);
}

TEST(document_reader_respects_a_declared_byte_budget) {
  const std::vector<std::byte> bytes(32, std::byte{7});
  const ofd::test::TemporaryFile file(bytes, "byte_budget");
  CHECK(ofd::test::throws<ofd::doc::DocOpenError>([&] {
    static_cast<void>(ofd::detail::read_file_bytes<ofd::doc::DocOpenError>(file.path_object(), 16));
  }));
  CHECK(ofd::detail::read_file_bytes<ofd::doc::DocOpenError>(file.path_object(), 32) == bytes);
}

TEST(doc_api_negative_stride_is_rejected_without_changing_surface) {
  std::vector<std::uint8_t> pixels(16, 0);
  ofd_surface surface{};
  REQUIRE(ofd_surface_init(&surface, pixels.data(), 2, 2, 8) == OFD_OK);
  CHECK_EQ(ofd_surface_init(&surface, pixels.data(), 2, 2, -8), OFD_E_INVALID_ARG);
  CHECK_EQ(surface.stride, 8);
  CHECK_EQ(surface.width, 2);
  CHECK_EQ(surface.pixels, pixels.data());
}

TEST(doc_api_successful_queries_clear_the_previous_error) {
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const auto package = ofd::test::make_minimal_ofd(1, 100.0f, 100.0f);
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(package.data(), package.size(), &document) == OFD_OK);
  double width = 0, height = 0;
  CHECK_EQ(ofd_doc_page_size(document, 1, &width, &height), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_doc_page_count(document), 1);
  CHECK_EQ(ofd_last_error(), OFD_OK);
  CHECK_EQ(ofd_last_error_message(), "");
  ofd_doc_close(document);
  ofd_shutdown();
}

TEST(doc_api_surface_free_leaves_a_callers_buffer_alone) {
  // A surface of the caller's own memory is the caller's to release: ofd_surface_free() forgets it
  // and hands nothing to the allocator. Getting this wrong is a heap corruption, not a status.
  std::vector<std::uint8_t> buffer(16 * 16 * 4, 0x5A);
  ofd_surface surface{};
  REQUIRE(ofd_surface_init(&surface, buffer.data(), 16, 16, 0) == OFD_OK);
  surface.pixels[0] = 0x11;
  ofd_surface_free(&surface);
  CHECK(surface.pixels == nullptr);
  CHECK_EQ(surface.width, 0);
  CHECK_EQ(buffer[0], 0x11);              // the buffer is still the test's
  CHECK_EQ(buffer[buffer.size() - 1], 0x5A);

  // A surface the library made is released, and releasing it twice does nothing.
  ofd_surface owned{};
  REQUIRE(ofd_surface_alloc(&owned, 8, 8) == OFD_OK);
  void* const pixels = owned.pixels;
  CHECK(pixels != nullptr);
  ofd_surface_free(&owned);
  CHECK(owned.pixels == nullptr);
  ofd_surface_free(&owned);
}

TEST(doc_api_refuses_a_row_it_cannot_measure) {
  std::vector<std::uint8_t> buffer(16);
  ofd_surface surface{};
  // Four bytes a pixel: this row is wider than an int can count, so it is refused rather than
  // wrapped into a shorter stride a render would walk past.
  CHECK_EQ(ofd_surface_init(&surface, buffer.data(), 600000000, 1, 0), OFD_E_INVALID_ARG);
  CHECK_EQ(surface.pixels, nullptr);
  CHECK_EQ(ofd_surface_init(&surface, buffer.data(), 4, 1, 15), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_surface_init(&surface, buffer.data(), 4, 1, 16), OFD_OK);
  CHECK_EQ(surface.stride, 16);
}

TEST(doc_api_answers_the_threads_backend_before_a_document) {
  CHECK_EQ(ofd_init_backend(), OFD_BACKEND_AUTO);   // nothing initialised on this thread
  ofd_init_options options{};
  options.struct_size = sizeof options;
  options.backend = OFD_BACKEND_GDIPLUS;
  REQUIRE(ofd_init(&options) == OFD_OK);
  CHECK_EQ(ofd_init_backend(), OFD_BACKEND_GDIPLUS);
  ofd_shutdown();
  CHECK_EQ(ofd_init_backend(), OFD_BACKEND_AUTO);
}

TEST(doc_api_refuses_a_box_a_rasteriser_cannot_measure) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  ofd_page* page = nullptr;
  REQUIRE(ofd_page_open(document, 0, &page) == OFD_OK);

  std::vector<std::uint8_t> pixels(4 * 4 * 4, 0);
  ofd_surface surface{};
  REQUIRE(ofd_surface_init(&surface, pixels.data(), 4, 4, 0) == OFD_OK);
  CHECK_EQ(ofd_page_render(page, &surface, 0, 0, 1 << 20, 4, 0), OFD_E_INVALID_ARG);
  CHECK(std::string(ofd_last_error_message()).find("65536") != std::string::npos);

  ofd_page_close(page);
  ofd_doc_close(document);
  ofd_shutdown();
}

TEST(doc_api_page_report_names_a_system_font_fallback) {
  // A text object whose font resource the package does not ship: the run is drawn with a system
  // font, and the page's report is the sentence the control raises about it.
  const char* text_page =
      "<ofd:Layer><ofd:TextObject ID=\"1\" Font=\"10\" Size=\"10\" "
      "Boundary=\"10 10 80 20\" FillColor=\"#000000\">"
      "<ofd:TextCode X=\"15\" Y=\"25\">Fallback</ofd:TextCode></ofd:TextObject></ofd:Layer>";
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", text_page);
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  ofd_page* page = nullptr;
  REQUIRE(ofd_page_open(document, 0, &page) == OFD_OK);

  const std::string report(ofd_page_report(page));
  CHECK(report.find("page 1:") == 0);
  CHECK(report.find("fell back to a system font") != std::string::npos);

  ofd_page_close(page);
  ofd_doc_close(document);
  ofd_shutdown();
}

TEST(doc_api_reports_a_font_that_the_backend_had_to_substitute) {
  const auto bytes = ofd::test::make_page_ofd(
      "<ofd:Layer ID=\"1\"><ofd:TextObject ID=\"2\" Font=\"10\" Size=\"10\" Boundary=\"0 0 50 20\"><ofd:TextCode X=\"0\" Y=\"10\">A</ofd:TextCode></ofd:TextObject></ofd:Layer>",
      100.0f, 100.0f, ofd::test::ofd_res_xml("<ofd:Fonts><ofd:Font ID=\"10\" FontName=\"OfdView Missing Family 739184\"/></ofd:Fonts>"));
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  ofd_page* page = nullptr;
  REQUIRE(ofd_page_open(document, 0, &page) == OFD_OK);
  CHECK(std::string(ofd_page_report(page)).find("fell back to a system font") != std::string::npos);
  ofd_page_close(page);
  ofd_doc_close(document);
  ofd_shutdown();
}

TEST(doc_model_resolves_a_page_local_palette) {
  const std::string ns = " xmlns:ofd=\"http://www.ofdspec.org/2016\"";
  ofd::test::ZipWriter writer;
  writer.add("OFD.xml", "<ofd:OFD" + ns + " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody><ofd:DocRoot>Doc/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>");
  writer.add("Doc/Document.xml", "<ofd:Document" + ns + "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 100 100</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"Pages/Content.xml\"/></ofd:Pages></ofd:Document>");
  writer.add("Doc/Pages/Content.xml", "<ofd:Page" + ns + "><ofd:PageRes>Res.xml</ofd:PageRes><ofd:Content><ofd:Layer ID=\"2\"><ofd:PathObject ID=\"3\" Boundary=\"0 0 10 10\" Fill=\"true\" Stroke=\"false\"><ofd:FillColor ColorSpace=\"5\" Index=\"1\"/><ofd:AbbreviatedData>M 0 0 L 10 0 L 10 10 Z</ofd:AbbreviatedData></ofd:PathObject></ofd:Layer></ofd:Content></ofd:Page>");
  writer.add("Doc/Pages/Res.xml", ofd::test::ofd_res_xml("<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\"><ofd:Palette><ofd:CV>0 0 0</ofd:CV><ofd:CV>255 0 0</ofd:CV></ofd:Palette></ofd:ColorSpace></ofd:ColorSpaces>"));
  const auto document = ofd::doc::DocCore::open_memory(writer.finish());
  const auto& list = document->borrow_page_display_list(0);
  bool found = false;
  for (const auto& item : list.items) {
    if (const auto* path = std::get_if<ofd::PathItem>(&item)) {
      found = true;
      REQUIRE(path->fill.has_value());
      CHECK_EQ(*path->fill, 0xFFFF0000u);
    }
  }
  CHECK(found);
}

TEST(doc_model_keeps_measured_geometry_after_layout_eviction) {
  auto document = ofd::doc::DocCore::open_memory(page_ofd("0 0 210 297", "0 0 100 200", ""));
  double width = 0.0, height = 0.0;
  document->page_size_pt(0, &width, &height);
  REQUIRE(document->holds_layout(0));
  document->drop_cached_layouts();
  REQUIRE(!document->holds_layout(0));
  float width_dip = 0.0f, height_dip = 0.0f;
  document->page_box_dip(0, &width_dip, &height_dip);
  CHECK(std::fabs(width_dip - 377.95276f) < 0.01f);
  CHECK(std::fabs(height_dip - 755.90552f) < 0.01f);
}

TEST(doc_model_snapshot_stays_alive_when_cache_evicts_it) {
  auto document = ofd::doc::DocCore::open_memory(page_ofd("0 0 210 297", "0 0 100 200", kLeftHalfPage));
  const auto first = document->retain_page_display_list(0);
  REQUIRE(first != nullptr);
  CHECK(first == document->retain_page_display_list(0));
  document->drop_cached_layouts();
  CHECK(!document->holds_layout(0));
  CHECK(!first->items.empty());
  CHECK(std::fabs(first->width_dip - 377.95276f) < 0.01f);
}

TEST(doc_model_lays_pages_out_without_a_rasteriser) {
  // Layout is the model's and drawing is not: a machine that can make neither backend still parses
  // a package and lays a page out.
  const ProbeRefusal refusal;
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);
  REQUIRE(document->page_count() == 1);
  const ofd::DisplayList& list = document->borrow_page_display_list(0);
  CHECK(list.width_dip > 0.0f);
  CHECK(list.height_dip > 0.0f);
  CHECK(!list.items.empty());
}

TEST(doc_open_refuses_without_a_rasteriser_after_the_parse) {
  // A document handle owns the rasteriser, so a machine with neither backend has documents that
  // cannot be opened -- with the package's own failure still first, so a bad file is not reported
  // as a missing rasteriser.
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const ProbeRefusal refusal;

  const std::span<const std::byte> garbage = ofd::test::as_bytes("nope");
  ofd_doc* document = nullptr;
  CHECK_EQ(ofd_doc_open_memory(garbage.data(), garbage.size(), &document), OFD_E_PARSE_FAILED);
  CHECK(document == nullptr);

  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", "");
  CHECK_EQ(ofd_doc_open_memory(bytes.data(), bytes.size(), &document),
           OFD_E_BACKEND_UNAVAILABLE);
  CHECK(document == nullptr);
  ofd_shutdown();
}

TEST(doc_page_box_is_declared_until_the_page_is_laid_out) {
  // Document.xml says 210 x 297, the page's own box says 100 x 50. Reading a box must not cost a
  // layout: a fit measured over every page of a long document would otherwise lay it all out.
  const std::vector<std::byte> bytes = page_ofd("0 0 210 297", "0 0 100 50", "");
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);

  float width_dip = 0.0f;
  float height_dip = 0.0f;
  document->page_box_dip(0, &width_dip, &height_dip);
  CHECK(std::fabs(width_dip - ofd::mm_to_dip(210.0f)) < 0.01f);
  CHECK(std::fabs(height_dip - ofd::mm_to_dip(297.0f)) < 0.01f);
  CHECK_EQ(document->layout_count(), 0);

  // The page's own box beats the declared one once the content has been measured: it is the box
  // the paint fills.
  document->borrow_page_display_list(0);
  document->page_box_dip(0, &width_dip, &height_dip);
  CHECK(std::fabs(width_dip - ofd::mm_to_dip(100.0f)) < 0.01f);
  CHECK(std::fabs(height_dip - ofd::mm_to_dip(50.0f)) < 0.01f);

  CHECK(ofd::test::throws<std::out_of_range>(
      [&] { document->page_box_dip(1, &width_dip, &height_dip); }));
}

TEST(doc_page_list_says_when_it_laid_the_page_out) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", "");
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes));
  REQUIRE(document != nullptr);

  bool laid_out_now = false;
  document->borrow_page_display_list(0, nullptr, &laid_out_now);
  CHECK(laid_out_now);
  document->borrow_page_display_list(0, nullptr, &laid_out_now);
  CHECK(!laid_out_now);
  CHECK(document->holds_layout(0));

  // What a host clears when it wants the page laid out again -- the seam the control's tests read
  // instead of the cache they used to own.
  document->drop_cached_layouts();
  CHECK(!document->holds_layout(0));
  document->borrow_page_display_list(0, nullptr, &laid_out_now);
  CHECK(laid_out_now);
}
