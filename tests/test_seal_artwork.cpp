#include <chrono>
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd/package.hpp"
#include "ofd/page_layout.hpp"
#include "ofd/seal_artwork.hpp"
#include "ofd/zip.hpp"
#include "ofd_fixture.hpp"
#include "test_framework.hpp"

namespace {

// A red square filling the seal's own 30 x 20 mm page, so a test can tell the seal's items
// from the page's by their colour alone.
const char* const kRedSeal = R"(<ofd:Layer><ofd:PathObject Boundary="1 1 28 18" LineWidth="1">
  <ofd:FillColor Value="255 0 0" ColorSpace="5"/>
  <ofd:AbbreviatedData>M 0 0 L 28 0 L 28 18 L 0 18 Z</ofd:AbbreviatedData>
</ofd:PathObject></ofd:Layer>)";

ofd::Package open_sealed(bool with_seal) {
  return ofd::Package::open_bytes(ofd::test::make_sealed_ofd(kRedSeal, "90 8 30 20", with_seal));
}

}  // namespace

TEST(signature_reads_the_stamp_and_its_seal) {
  // The seal of an OFD signature is a whole little OFD package embedded in the signed value,
  // wrapped in the signature's DER; finding it is what lets the page show its stamp.
  const ofd::Package package = open_sealed(true);
  const std::vector<ofd::SealStamp> seals = ofd::extract_seal_stamps(package);

  REQUIRE(seals.size() == std::size_t{1});
  CHECK_EQ(seals[0].page_id, std::string("1"));
  CHECK_EQ(seals[0].boundary.x, 90.0f);
  CHECK_EQ(seals[0].boundary.y, 8.0f);
  CHECK_EQ(seals[0].boundary.w, 30.0f);
  CHECK_EQ(seals[0].boundary.h, 20.0f);

  // The embedded package really is an OFD: it opens, and its page is the seal's 30 x 20 mm.
  REQUIRE(seals[0].package != nullptr);
  const ofd::Package seal = ofd::Package::open_bytes(*seals[0].package);
  REQUIRE(seal.pages().size() == std::size_t{1});
  CHECK_EQ(seal.pages()[0].width_mm, 30.0f);
  CHECK_EQ(seal.pages()[0].height_mm, 20.0f);
}

// A stamped seal is a `SES_Seal`: a DER structure whose picture field is either an OFD package
// or the impression itself, named by format -- "BMP" in the construction permits on file, which
// is what 施工许可证.ofd carries (a 245 x 248 palette bitmap). A reader that only takes the package
// shows no seal for it at all.
TEST(signature_reads_an_impression_carried_as_a_bitmap) {
  const std::vector<std::byte> bmp = ofd::test::encode_bmp_red_4x4();
  REQUIRE(bmp.size() > 54u);
  const ofd::Package package = ofd::Package::open_bytes(
      ofd::test::make_image_sealed_ofd("89.5 142 41 42", bmp));
  const std::vector<ofd::SealStamp> seals = ofd::extract_seal_stamps(package);

  REQUIRE(seals.size() == std::size_t{1});
  CHECK_EQ(seals[0].boundary.x, 89.5f);
  CHECK_EQ(seals[0].boundary.w, 41.0f);
  REQUIRE(seals[0].image->size() == bmp.size());
  CHECK(std::memcmp(seals[0].image->data(), bmp.data(), bmp.size()) == 0);
  CHECK_EQ(seals[0].image_width, 4);
  CHECK_EQ(seals[0].image_height, 4);
}

// "BM" is two bytes that occur in any DER blob by chance, so the header around it is checked
// before the bytes are taken for a picture: a signature that merely mentions those letters must
// not produce a seal, or a document would paint garbage where nothing was signed.
TEST(signature_does_not_take_a_bare_b_m_pair_for_a_picture) {
  // Long enough to be a bitmap's header, so only the header's own fields can tell it apart.
  const std::string text =
      "BM this blob merely starts with those two letters and is not a bitmap at all, 80 bytes.";
  std::vector<std::byte> junk;
  for (const char c : text) {
    junk.push_back(static_cast<std::byte>(static_cast<unsigned char>(c)));
  }
  const std::vector<std::byte> seal = ofd::test::make_image_sealed_ofd("89.5 142 41 42", junk);
  const ofd::Package package = ofd::Package::open_bytes(seal);
  const std::vector<ofd::SealStamp> seals = ofd::extract_seal_stamps(package);

  // The stamp keeps its place -- it is declared -- but carries no impression.
  REQUIRE(seals.size() == std::size_t{1});
  CHECK(seals[0].image == nullptr);
  CHECK_EQ(seals[0].image_width, 0);
}

// Some generators carry the impression as a picture rather than as a package: iOFD writes a PNG
// into the signed value and names a Seal.esl that holds the same bytes. A reader that only looks
// for an embedded OFD package shows no stamp at all.
TEST(signature_reads_an_impression_carried_as_an_image) {
  const std::vector<std::byte> png = ofd::test::encode_png_red_4x4();
  const ofd::Package package = ofd::Package::open_bytes(
      ofd::test::make_image_sealed_ofd("90 8 30 20", png));
  const std::vector<ofd::SealStamp> seals = ofd::extract_seal_stamps(package);

  REQUIRE(seals.size() == std::size_t{1});
  CHECK_EQ(seals[0].page_id, std::string("1"));
  CHECK_EQ(seals[0].boundary.x, 90.0f);
  CHECK(seals[0].package == nullptr);
  // The picture comes back whole -- header and end chunk both, and nothing of the DER around it.
  REQUIRE(seals[0].image != nullptr);
  CHECK_EQ(seals[0].image->size(), png.size());
  CHECK(std::memcmp(seals[0].image->data(), png.data(), png.size()) == 0);
  // The size a renderer needs to place it comes out of the picture's own header.
  CHECK_EQ(seals[0].image_width, 4);
  CHECK_EQ(seals[0].image_height, 4);
}

TEST(signature_without_a_seal_package_keeps_the_stamp_position) {
  // An invoice whose artwork was stripped still declares where its stamp belongs: the stamp
  // is reported with an empty package, and nothing is drawn for it.
  const ofd::Package package = open_sealed(false);
  const std::vector<ofd::SealStamp> seals = ofd::extract_seal_stamps(package);

  REQUIRE(seals.size() == std::size_t{1});
  CHECK_EQ(seals[0].boundary.w, 30.0f);
  CHECK(seals[0].package == nullptr);
}

TEST(signature_unsigned_package_has_no_stamps) {
  const ofd::Package package = ofd::Package::open_bytes(ofd::test::make_minimal_ofd(1, 210.0f, 140.0f));
  CHECK(ofd::extract_seal_stamps(package).empty());
}

TEST(append_transformed_scales_and_moves_every_item_kind) {
  // Placing a seal is one scale and one translation applied to a whole display list: glyph
  // origins and sizes shrink with it, a path's own matrix absorbs it, and the images and
  // fonts the list brought along are re-indexed for the list it joins.
  ofd::DisplayList source;
  source.width_dip = 100.0f;
  source.height_dip = 50.0f;

  ofd::GlyphRunItem run;
  run.origin_x = 10.0f;
  run.origin_y = 20.0f;
  run.size_dip = 4.0f;
  run.utf8 = "ab";
  run.advances_dip = {2.0f, 3.0f};
  run.offsets_y_dip = {0.0f, 5.0f};
  run.embedded_font = 0;
  source.items.emplace_back(run);

  ofd::PathItem path;
  path.transform[0] = 1.0f;
  path.transform[3] = 1.0f;
  path.transform[4] = 6.0f;
  path.transform[5] = 7.0f;
  path.stroke_width_dip = 2.0f;
  source.items.emplace_back(path);

  ofd::ImageItem image;
  image.image_index = 0;
  image.dest_x = 1.0f;
  image.dest_y = 2.0f;
  image.dest_w = 3.0f;
  image.dest_h = 4.0f;
  source.items.emplace_back(image);
  source.images.push_back(ofd::ImageRequest{"res", {}});
  source.embedded_fonts.push_back(ofd::EmbeddedFont{"family", {}});

  ofd::DisplayList target;
  // The target already holds one image, so the appended item's index has to shift past it.
  target.images.push_back(ofd::ImageRequest{"other", {}});
  ofd::append_transformed(target, source, 2.0f, 100.0f, 200.0f);

  REQUIRE(target.items.size() == std::size_t{3});
  const auto* moved_run = std::get_if<ofd::GlyphRunItem>(&target.items[0]);
  REQUIRE(moved_run != nullptr);
  CHECK_EQ(moved_run->origin_x, 120.0f);
  CHECK_EQ(moved_run->origin_y, 240.0f);
  CHECK_EQ(moved_run->size_dip, 8.0f);
  CHECK_EQ(moved_run->advances_dip[1], 6.0f);
  CHECK_EQ(moved_run->offsets_y_dip[1], 10.0f);
  CHECK_EQ(moved_run->embedded_font, 0);

  const auto* moved_path = std::get_if<ofd::PathItem>(&target.items[1]);
  REQUIRE(moved_path != nullptr);
  CHECK_EQ(moved_path->transform[0], 2.0f);
  CHECK_EQ(moved_path->transform[4], 112.0f);
  CHECK_EQ(moved_path->transform[5], 214.0f);
  // The later painter scales the local pen by the transformed matrix, not twice.
  CHECK_EQ(moved_path->stroke_width_dip * moved_path->transform[0], 4.0f);

  // An image is the one item whose placement lives in its matrix rather than in its numbers:
  // the renderer draws the destination rectangle under that matrix, so the seal's scale and
  // offset go there and the rectangle keeps the size the document wrote.
  const auto* moved_image = std::get_if<ofd::ImageItem>(&target.items[2]);
  REQUIRE(moved_image != nullptr);
  CHECK_EQ(moved_image->dest_x, 1.0f);
  CHECK_EQ(moved_image->dest_y, 2.0f);
  CHECK_EQ(moved_image->dest_w, 3.0f);
  CHECK_EQ(moved_image->dest_h, 4.0f);
  CHECK_EQ(moved_image->transform[0], 2.0f);
  CHECK_EQ(moved_image->transform[3], 2.0f);
  CHECK_EQ(moved_image->transform[4], 100.0f);
  CHECK_EQ(moved_image->transform[5], 200.0f);
  CHECK_EQ(moved_image->image_index, 1);

  // The seal's image and font came across, and the page's own stayed first.
  REQUIRE(target.images.size() == std::size_t{2});
  CHECK_EQ(target.images[0].resource_id, std::string("other"));
  CHECK_EQ(target.images[1].resource_id, std::string("res"));
  REQUIRE(target.embedded_fonts.size() == std::size_t{1});
  CHECK_EQ(target.embedded_fonts[0].family_name, std::string("family"));
}

TEST(append_transformed_remaps_the_mask_and_scales_strokes_once) {
  ofd::DisplayList source;
  source.images.resize(2);
  ofd::ImageItem picture;
  picture.image_index = 0;
  picture.mask_index = 1;
  source.items.emplace_back(picture);
  ofd::PathItem path;
  path.stroke_width_dip = 2.0f;
  path.dash = {3.0f};
  path.dash_offset_dip = 1.0f;
  source.items.emplace_back(path);
  ofd::GlyphRunItem text;
  text.stroke_width_dip = 2.0f;
  text.dash = {3.0f};
  text.dash_offset_dip = 1.0f;
  source.items.emplace_back(text);
  ofd::DisplayList page;
  page.images.resize(3);
  ofd::append_transformed(page, source, 2.0f, 0.0f, 0.0f);
  CHECK_EQ(std::get<ofd::ImageItem>(page.items[0]).mask_index, 4);
  const auto& moved_path = std::get<ofd::PathItem>(page.items[1]);
  CHECK_EQ(moved_path.stroke_width_dip * moved_path.transform[0], 4.0f);
  CHECK_EQ(moved_path.dash[0] * moved_path.transform[0], 6.0f);
  CHECK_EQ(moved_path.dash_offset_dip * moved_path.transform[0], 2.0f);
  const auto& moved_text = std::get<ofd::GlyphRunItem>(page.items[2]);
  CHECK_EQ(moved_text.stroke_width_dip, 4.0f);
  CHECK_EQ(moved_text.dash[0], 6.0f);
  CHECK_EQ(moved_text.dash_offset_dip, 2.0f);
}

TEST(append_transformed_shares_the_artworks_encoded_resources) {
  ofd::DisplayList source;
  source.images.push_back(ofd::ImageRequest{"picture", std::vector<std::byte>(4096, std::byte{7})});
  source.embedded_fonts.push_back(ofd::EmbeddedFont{"font", std::vector<std::byte>(4096, std::byte{9})});
  ofd::DisplayList target;
  ofd::append_transformed(target, source, 1.0f, 0.0f, 0.0f);
  ofd::append_transformed(target, source, 1.0f, 10.0f, 10.0f);
  REQUIRE(target.images.size() == 2u);
  REQUIRE(target.embedded_fonts.size() == 2u);
  CHECK_EQ(target.images[0].bytes.data(), source.images[0].bytes.data());
  CHECK_EQ(target.images[1].bytes.data(), source.images[0].bytes.data());
  CHECK_EQ(target.embedded_fonts[0].bytes.data(), source.embedded_fonts[0].bytes.data());
  CHECK_EQ(target.embedded_fonts[1].bytes.data(), source.embedded_fonts[0].bytes.data());
  source = {};
  CHECK_EQ(static_cast<int>(target.images[0].bytes[0]), 7);
  CHECK_EQ(static_cast<int>(target.embedded_fonts[1].bytes[0]), 9);
}

TEST(embedded_artwork_resources_have_their_own_cache_namespace) {
  constexpr char kImage[] = "<ofd:ImageObject ID=\"1\" ResourceID=\"42\" Boundary=\"0 0 10 10\"/>";
  const auto artwork = ofd::test::make_page_ofd(std::string("<ofd:Layer>") + kImage + "</ofd:Layer>", 10.0f, 10.0f);
  const auto package = ofd::Package::open_bytes(ofd::test::make_image_sealed_ofd("20 20 10 10", artwork, kImage));
  const auto seals = ofd::load_seals(package);
  const auto resources = ofd::load_resources(package);
  const auto list = ofd::lay_out_page(package, resources, seals, 0, nullptr);
  REQUIRE(list.images.size() == 2u);
  CHECK(list.images[0].resource_id != list.images[1].resource_id);
}

// A merged package keeps the signing tree in a directory and writes both names relative to it:
// `Signature@BaseLoc` inside Signatures.xml, `SignedValue` inside the signature. Resolving them
// from the package root instead finds neither, and the page silently loses its seal.
TEST(signature_resolves_paths_relative_to_the_file_that_writes_them) {
  const ofd::Package package = ofd::Package::open_bytes(
      ofd::test::make_sealed_ofd(kRedSeal, "90 8 30 20", /*with_seal=*/true,
                                 /*relative_paths=*/true));
  const std::vector<ofd::SealStamp> seals = ofd::extract_seal_stamps(package);

  REQUIRE(seals.size() == std::size_t{1});
  CHECK_EQ(seals[0].page_id, std::string("1"));
  CHECK_EQ(seals[0].boundary.x, 90.0f);
  REQUIRE(seals[0].package != nullptr);
  const ofd::Package seal = ofd::Package::open_bytes(*seals[0].package);
  CHECK(seal.pages().size() == std::size_t{1});
}

TEST(signature_stamp_page_ref_and_boundary_come_from_the_model) {
  // The StampAnnot's PageRef and Boundary reach the SealStamp unchanged: PageRef names a page ID,
  // and Boundary is ST_Box "x y w h".
  const std::vector<std::byte> zip = ofd::test::make_sealed_ofd(
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\"/>", "10 20 30 20");
  const ofd::Package package = ofd::Package::open_bytes(zip);
  const std::vector<ofd::SealStamp> stamps = ofd::extract_seal_stamps(package);
  REQUIRE(stamps.size() == 1u);
  CHECK_EQ(stamps[0].page_id, std::string("1"));
  CHECK_EQ(stamps[0].boundary.x, 10.0f);
  CHECK_EQ(stamps[0].boundary.y, 20.0f);
  CHECK_EQ(stamps[0].boundary.w, 30.0f);
  CHECK_EQ(stamps[0].boundary.h, 20.0f);
  CHECK(stamps[0].package != nullptr);
}

// The signed value is attacker-controlled, and the search for the seal in it used to be
// quadratic: every local-header signature cost a walk back through the end-of-directory
// record. A megabyte of nothing but local headers is the shape that turns a page load into a
// hang, and the time bound is the assertion -- the fixed scan does a bounded handful of
// candidates, the broken one needs minutes.
TEST(signature_refuses_a_megabyte_of_local_headers_in_bounded_work) {
  std::vector<std::byte> noise(1u << 20);
  for (std::size_t at = 0; at + 4 <= noise.size(); at += 4) {
    noise[at] = std::byte{0x50};
    noise[at + 1] = std::byte{0x4b};
    noise[at + 2] = std::byte{0x03};
    noise[at + 3] = std::byte{0x04};
  }
  const std::vector<std::byte> ofd = ofd::test::make_image_sealed_ofd("90 8 30 20", noise);
  const ofd::Package package = ofd::Package::open_bytes(ofd);

  const auto start = std::chrono::steady_clock::now();
  const std::vector<ofd::SealStamp> seals = ofd::extract_seal_stamps(package);
  const auto elapsed = std::chrono::steady_clock::now() - start;

  REQUIRE(seals.size() == std::size_t{1});
  CHECK(seals[0].package == nullptr);
  CHECK(seals[0].image == nullptr);
  CHECK(std::chrono::duration_cast<std::chrono::seconds>(elapsed).count() < 5);
}

// The same shape for the picture search, whose forward scan for an end marker is the other
// half of the old cost.
TEST(signature_refuses_a_megabyte_of_png_signatures_in_bounded_work) {
  std::vector<std::byte> noise(1u << 20);
  const std::byte png[4] = {std::byte{0x89}, std::byte{'P'}, std::byte{'N'}, std::byte{'G'}};
  for (std::size_t at = 0; at + 4 <= noise.size(); at += 4) {
    for (std::size_t index = 0; index < 4; ++index) {
      noise[at + index] = png[index];
    }
  }
  const std::vector<std::byte> ofd = ofd::test::make_image_sealed_ofd("90 8 30 20", noise);
  const ofd::Package package = ofd::Package::open_bytes(ofd);

  const auto start = std::chrono::steady_clock::now();
  const std::vector<ofd::SealStamp> seals = ofd::extract_seal_stamps(package);
  const auto elapsed = std::chrono::steady_clock::now() - start;

  REQUIRE(seals.size() == std::size_t{1});
  CHECK(seals[0].image == nullptr);
  CHECK(std::chrono::duration_cast<std::chrono::seconds>(elapsed).count() < 5);
}

// A signature may declare as many stamps as it likes, and each one used to carry its own copy of
// the whole seal package. The reader caps how many it keeps, so a document that declares ten
// thousand costs the same as the handful a real invoice writes.
TEST(signature_caps_the_stamps_one_document_may_declare) {
  const ofd::Package package = ofd::Package::open_bytes(
      ofd::test::make_sealed_ofd(kRedSeal, "90 8 30 20", true, false, {}, 10000));
  const std::vector<ofd::SealStamp> seals = ofd::extract_seal_stamps(package);
  REQUIRE(seals.size() == std::size_t{256});
  CHECK_EQ(seals.front().page_id, std::string("1"));
}

// Every stamp a signature declares shows the same impression, and the impression is the
// document's memory: the stamps share it rather than each holding a copy.
TEST(signature_shares_one_artwork_across_its_stamps) {
  const ofd::Package package = ofd::Package::open_bytes(
      ofd::test::make_sealed_ofd(kRedSeal, "90 8 30 20", true, false, {}, 4));
  const std::vector<ofd::SealStamp> seals = ofd::extract_seal_stamps(package);
  REQUIRE(seals.size() == std::size_t{4});
  for (std::size_t index = 1; index < seals.size(); ++index) {
    CHECK(seals[index].package.get() == seals[0].package.get());
    CHECK(seals[index].image.get() == seals[0].image.get());
  }
}

// A document may carry more than one signature -- a company seal on every page and a 骑缝章 on the
// stack -- and the bound on stamps is the document's, not one signature's. The second signature's
// stamps must not be refused because the first one used the room.
TEST(signature_keeps_a_second_signatures_stamps) {
  const ofd::Package package = ofd::Package::open_bytes(
      ofd::test::make_two_sealed_ofd(200, 1, 1024 * 1024));
  const std::vector<ofd::SealStamp> seals = ofd::extract_seal_stamps(package);

  REQUIRE(seals.size() == std::size_t{201});
  CHECK(seals.front().package != nullptr);
  CHECK(seals.back().package != nullptr);
  CHECK_EQ(seals.back().page_id, std::string("1"));
}

// The stamps of one signature are one impression: laid out once and shared, so a page with three
// stamps on it costs one package and one list, not three.
TEST(seals_shares_one_layout_between_the_stamps_of_one_signature) {
  const ofd::Package package = ofd::Package::open_bytes(
      ofd::test::make_sealed_ofd(kRedSeal, "90 8 30 20", true, false, {}, 3));
  const ofd::SealSet seals = ofd::load_seals(package);

  REQUIRE(seals.stamps.size() == std::size_t{3});
  REQUIRE(seals.lists.size() == std::size_t{3});
  REQUIRE(seals.lists[0] != nullptr);
  CHECK(seals.lists[0].get() == seals.lists[1].get());
  CHECK(seals.lists[1].get() == seals.lists[2].get());
  CHECK(!seals.lists[0]->items.empty());
  CHECK(seals.packages[0].has_value());
  CHECK(!seals.packages[1].has_value());
  CHECK(!seals.packages[2].has_value());
}
