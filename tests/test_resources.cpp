#include "ofd_fixture.hpp"

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/package.hpp"
#include "ofd/color.hpp"
#include "ofd/resources.hpp"
#include "ofd/xml.hpp"
#include "test_framework.hpp"

using ofd::test::make_minimal_ofd;
using ofd::test::make_resource_ofd;
using ofd::test::make_resource_ofd_at;
using ofd::test::ofd_res_xml;
using ofd::test::parse_res_root;

namespace {

const std::string kXml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
const std::string kOfdNs = std::string(ofd::xml::kOfdNs);

// A resource document whose ofd:Res root is not closed: the package still opens, and
// the resource layer has to report it as absent rather than propagate a parse failure.
std::string malformed_res() {
  return kXml + "<ofd:Res xmlns:ofd=\"" + kOfdNs + "\"><ofd:Fonts>";
}

ofd::ResourceSet load(const std::vector<std::byte>& zip) {
  return ofd::load_resources(ofd::Package::open_bytes(zip));
}

std::vector<std::byte> make_zip(
    std::initializer_list<std::pair<std::string, std::string>> entries) {
  ofd::test::ZipWriter writer;
  for (const std::pair<std::string, std::string>& entry : entries) {
    writer.add(entry.first, entry.second);
  }
  return writer.finish();
}

}  // namespace

TEST(resources_parse_fonts_with_embedded_file) {
  const std::vector<std::byte> zip = make_resource_ofd(
      "Res/PublicRes.xml", {},
      {{"Doc_0/Res/PublicRes.xml",
        ofd_res_xml("<ofd:Fonts>"
                    "<ofd:Font ID=\"2\" FontName=\"SimSun\" FamilyName=\"SimSun\" "
                    "BaseLoc=\"Fonts/simsun.ttf\"/>"
                    "<ofd:Font ID=\"3\" FontName=\"Arial\" FamilyName=\"Arial\"/>"
                    "</ofd:Fonts>")}});
  const ofd::ResourceSet resources = load(zip);

  REQUIRE(resources.fonts.size() == std::size_t{2});
  const ofd::FontRes* embedded = resources.font("2");
  REQUIRE(embedded != nullptr);
  CHECK_EQ(embedded->id, std::string("2"));
  CHECK_EQ(embedded->font_name, std::string("SimSun"));
  CHECK_EQ(embedded->family_name, std::string("SimSun"));
  // BaseLoc is relative to the directory of the Res file that declares it, so the
  // stored value is the package-relative entry name of the font file.
  CHECK_EQ(embedded->base_loc, std::string("Doc_0/Res/Fonts/simsun.ttf"));

  const ofd::FontRes* system = resources.font("3");
  REQUIRE(system != nullptr);
  CHECK_EQ(system->base_loc, std::string());

  CHECK(resources.font("missing") == nullptr);
}

// CT_Font names its file with a `FontFile` child element, which is what every generator
// writes; `BaseLoc` is the attribute spelling this layer also takes from the ones that use
// it. Both resolve against the Res document's own BaseLoc directory.
TEST(resources_font_file_element_names_the_embedded_file) {
  const std::vector<std::byte> zip = make_resource_ofd(
      "Res/PublicRes.xml", {},
      {{"Doc_0/Res/PublicRes.xml",
        ofd_res_xml("<ofd:Fonts>"
                    "<ofd:Font ID=\"2\" FontName=\"Verdana Bold\" FamilyName=\"Verdana\" "
                    "Bold=\"true\"><ofd:FontFile>Fonts/verdana-bold.ttf</ofd:FontFile></ofd:Font>"
                    "<ofd:Font ID=\"3\" FontName=\"Cambria Italic\" FamilyName=\"Cambria\" "
                    "Italic=\"true\"><ofd:FontFile>Fonts/cambria-italic.ttf</ofd:FontFile>"
                    "</ofd:Font>"
                    "</ofd:Fonts>")}});
  const ofd::ResourceSet resources = load(zip);

  const ofd::FontRes* bold = resources.font("2");
  REQUIRE(bold != nullptr);
  CHECK_EQ(bold->base_loc, std::string("Doc_0/Res/Fonts/verdana-bold.ttf"));
  CHECK(bold->bold);
  CHECK(!bold->italic);

  const ofd::FontRes* italic = resources.font("3");
  REQUIRE(italic != nullptr);
  CHECK_EQ(italic->base_loc, std::string("Doc_0/Res/Fonts/cambria-italic.ttf"));
  CHECK(!italic->bold);
  CHECK(italic->italic);
}

TEST(resources_read_the_shape_hints_a_font_declares) {
  // 表 44: `Charset`, `Serif` and `FixedWidth` describe the face, "用于匹配替代字型" -- the hints a
  // reader uses when the family the document names is not installed. Read as absent, a fixed-width
  // amount column is stood in for by a proportional face and stops lining up.
  const std::vector<std::byte> zip = make_resource_ofd(
      "Res/PublicRes.xml", {},
      {{"Doc_0/Res/PublicRes.xml",
        ofd_res_xml("<ofd:Fonts>"
                    "<ofd:Font ID=\"2\" FontName=\"Courier New\" FamilyName=\"Courier New\" "
                    "Serif=\"true\" FixedWidth=\"true\" Charset=\"prc\"/>"
                    "<ofd:Font ID=\"3\" FontName=\"Arial\" FamilyName=\"Arial\"/>"
                    "</ofd:Fonts>")}});
  const ofd::ResourceSet resources = load(zip);

  const ofd::FontRes* described = resources.font("2");
  REQUIRE(described != nullptr);
  CHECK(described->serif);
  CHECK(described->fixed_width);
  CHECK_EQ(described->charset, std::string("prc"));

  // The defaults 表 44 states: no serifs, not fixed width, and the unicode character set.
  const ofd::FontRes* plain = resources.font("3");
  REQUIRE(plain != nullptr);
  CHECK(!plain->serif);
  CHECK(!plain->fixed_width);
  CHECK_EQ(plain->charset, std::string("unicode"));
}

TEST(resources_parse_colorspace_gray_rgb_cmyk) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_res_root(
      doc,
      "<ofd:ColorSpaces>"
      "<ofd:ColorSpace ID=\"1\" Type=\"Gray\"/>"
      "<ofd:ColorSpace ID=\"2\" Type=\"RGB\" BitsPerComponent=\"8\"/>"
      "<ofd:ColorSpace ID=\"3\" Type=\"CMYK\" BitsPerComponent=\"16\"/>"
      "<ofd:ColorSpace ID=\"4\" Type=\"cmyk\"/>"
      "<ofd:ColorSpace ID=\"5\" Type=\"Hsv\"/>"
      "<ofd:ColorSpace ID=\"6\" Type=\"RGB\" BitsPerComponent=\"many\"/>"
      "</ofd:ColorSpaces>");
  REQUIRE(root);
  const ofd::ResourceSet resources = ofd::parse_resources(root);

  REQUIRE(resources.color_spaces.size() == std::size_t{6});
  const ofd::ColorSpaceRes* gray = resources.color_space("1");
  REQUIRE(gray != nullptr);
  CHECK(gray->type == ofd::ColorSpaceType::Gray);
  CHECK_EQ(gray->bits, 8);

  const ofd::ColorSpaceRes* rgb = resources.color_space("2");
  REQUIRE(rgb != nullptr);
  CHECK(rgb->type == ofd::ColorSpaceType::Rgb);
  CHECK_EQ(rgb->bits, 8);

  const ofd::ColorSpaceRes* cmyk = resources.color_space("3");
  REQUIRE(cmyk != nullptr);
  CHECK(cmyk->type == ofd::ColorSpaceType::Cmyk);
  CHECK_EQ(cmyk->bits, 16);

  // The type string is matched case-insensitively, and an unknown type falls back to
  // the Gray default instead of throwing.
  const ofd::ColorSpaceRes* lower = resources.color_space("4");
  REQUIRE(lower != nullptr);
  CHECK(lower->type == ofd::ColorSpaceType::Cmyk);

  const ofd::ColorSpaceRes* unknown = resources.color_space("5");
  REQUIRE(unknown != nullptr);
  CHECK(unknown->type == ofd::ColorSpaceType::Gray);

  // An unparsable component size keeps the 8-bit default.
  const ofd::ColorSpaceRes* broken = resources.color_space("6");
  REQUIRE(broken != nullptr);
  CHECK_EQ(broken->bits, 8);

  CHECK(resources.color_space("missing") == nullptr);
}

TEST(resources_read_the_colours_a_drawparam_carries) {
  // CT_DrawParam holds a FillColor and a StrokeColor, not just the pen's width. A stamp writes its
  // red there and paints every object in the layer with it.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_res_root(
      doc,
      "<ofd:DrawParams>"
      "<ofd:DrawParam ID=\"1\"><ofd:FillColor Value=\"255 0 0\"/></ofd:DrawParam>"
      "<ofd:DrawParam ID=\"2\"><ofd:StrokeColor Value=\"0 0 255\" Alpha=\"128\"/></ofd:DrawParam>"
      "<ofd:DrawParam ID=\"3\" LineWidth=\"2\"/>"
      "</ofd:DrawParams>");
  REQUIRE(root);
  const ofd::ResourceSet resources = ofd::parse_resources(root);

  const auto red = resources.draw_params.find(std::string("1"));
  REQUIRE(red != resources.draw_params.end());
  REQUIRE(red->second.fill_color.has_value());
  CHECK_EQ(ofd::to_bgra(red->second.fill_color->color), 0xFFFF0000u);
  CHECK(!red->second.stroke_color.has_value());

  // CT_Color's own Alpha rides along with the colour.
  const auto blue = resources.draw_params.find(std::string("2"));
  REQUIRE(blue != resources.draw_params.end());
  REQUIRE(blue->second.stroke_color.has_value());
  CHECK_EQ(ofd::to_bgra(blue->second.stroke_color->color), 0x800000FFu);

  // A parameter with no colour children holds none, so nothing is invented for it.
  const auto plain = resources.draw_params.find(std::string("3"));
  REQUIRE(plain != resources.draw_params.end());
  CHECK(!plain->second.fill_color.has_value());
  CHECK(!plain->second.stroke_color.has_value());
  REQUIRE(plain->second.line_width_mm.has_value());
  CHECK_EQ(*plain->second.line_width_mm, 2.0f);
}

TEST(resources_parse_drawparam_and_multimedia) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_res_root(
      doc,
      "<ofd:DrawParams>"
      "<ofd:DrawParam ID=\"10\" LineWidth=\"0.5\" DashPattern=\"1 2\"/>"
      "<ofd:DrawParam ID=\"11\"/>"
      "<ofd:DrawParam ID=\"12\" LineWidth=\"wide\"/>"
      "</ofd:DrawParams>"
      "<ofd:MultiMedias>"
      "<ofd:MultiMedia ID=\"20\" Type=\"Video\" MediaFile=\"Res/clip.mp4\"/>"
      "</ofd:MultiMedias>");
  REQUIRE(root);
  const ofd::ResourceSet resources = ofd::parse_resources(root);

  REQUIRE(resources.draw_params.size() == std::size_t{3});
  const auto dashed = resources.draw_params.find(std::string("10"));
  REQUIRE(dashed != resources.draw_params.end());
  CHECK(dashed->second.line_width_mm.has_value());
  CHECK_EQ(*dashed->second.line_width_mm, 0.5f);
  REQUIRE(dashed->second.dash_pattern.has_value());
  CHECK_EQ(*dashed->second.dash_pattern, std::string("1 2"));

  // A DrawParam that leaves a pen field out carries none, so the layout can take the value from
  // the parameter its Relative names and only then from the OFD default.
  const auto plain = resources.draw_params.find(std::string("11"));
  REQUIRE(plain != resources.draw_params.end());
  CHECK(!plain->second.line_width_mm.has_value());
  CHECK(!plain->second.dash_pattern.has_value());

  // An unparsable value is a value the parameter does not carry, exactly like an absent one.
  const auto unparsable = resources.draw_params.find(std::string("12"));
  REQUIRE(unparsable != resources.draw_params.end());
  CHECK(!unparsable->second.line_width_mm.has_value());

  REQUIRE(resources.multimedias.size() == std::size_t{1});
  const ofd::MultimediaRes* media = resources.multimedia("20");
  REQUIRE(media != nullptr);
  CHECK_EQ(media->id, std::string("20"));
  CHECK_EQ(media->media_file, std::string("Res/clip.mp4"));
  CHECK(resources.multimedia("missing") == nullptr);
}

TEST(resources_multimedia_media_file_resolves_against_res_dir) {
  // A MediaFile sits next to the Res document that declares it, so its package entry is the
  // Res directory plus MediaFile -- the same rule Font@BaseLoc follows, and the renderer
  // needs it because it reads the picture by entry name.
  const std::vector<std::byte> zip = make_resource_ofd(
      {}, "Res/DocumentRes.xml",
      {{"Doc_0/Res/DocumentRes.xml",
        ofd_res_xml("<ofd:MultiMedias>"
                    "<ofd:MultiMedia ID=\"20\" Type=\"Image\" MediaFile=\"Images/a.png\"/>"
                    "</ofd:MultiMedias>")}});
  const ofd::ResourceSet resources = load(zip);

  const ofd::MultimediaRes* const media = resources.multimedia("20");
  REQUIRE(media != nullptr);
  CHECK_EQ(media->media_file, std::string("Doc_0/Res/Images/a.png"));
}

TEST(resources_read_every_table_a_res_document_repeats) {
  // CT_Res is a choice with maxOccurs="unbounded": a Res document may write Fonts, MultiMedias,
  // DrawParams and ColorSpaces any number of times, and real generators do -- one MultiMedias
  // element per picture. Reading only the first loses every entry after it.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_res_root(
      doc,
      "<ofd:Fonts><ofd:Font ID=\"1\" FontName=\"A\"/></ofd:Fonts>"
      "<ofd:MultiMedias><ofd:MultiMedia ID=\"10\" Type=\"Image\" MediaFile=\"a.png\"/>"
      "</ofd:MultiMedias>"
      "<ofd:Fonts><ofd:Font ID=\"2\" FontName=\"B\"/></ofd:Fonts>"
      "<ofd:MultiMedias><ofd:MultiMedia ID=\"11\" Type=\"Image\" MediaFile=\"b.png\"/>"
      "</ofd:MultiMedias>"
      "<ofd:DrawParams><ofd:DrawParam ID=\"20\" LineWidth=\"1\"/></ofd:DrawParams>"
      "<ofd:DrawParams><ofd:DrawParam ID=\"21\" LineWidth=\"2\"/></ofd:DrawParams>"
      "<ofd:ColorSpaces><ofd:ColorSpace ID=\"30\" Type=\"RGB\" BitsPerComponent=\"8\"/>"
      "</ofd:ColorSpaces>"
      "<ofd:ColorSpaces><ofd:ColorSpace ID=\"31\" Type=\"CMYK\" BitsPerComponent=\"16\"/>"
      "</ofd:ColorSpaces>");
  REQUIRE(root);
  const ofd::ResourceSet resources = ofd::parse_resources(root);

  REQUIRE(resources.fonts.size() == std::size_t{2});
  CHECK(resources.font(std::string_view("1")) != nullptr);
  CHECK(resources.font(std::string_view("2")) != nullptr);

  REQUIRE(resources.multimedias.size() == std::size_t{2});
  const ofd::MultimediaRes* second = resources.multimedia("11");
  REQUIRE(second != nullptr);
  CHECK_EQ(second->media_file, std::string("b.png"));

  REQUIRE(resources.draw_params.size() == std::size_t{2});
  CHECK(resources.draw_params.count(std::string("21")) == std::size_t{1});

  REQUIRE(resources.color_spaces.size() == std::size_t{2});
  CHECK_EQ(resources.color_spaces.at(std::string("31")).bits, 16);
}

TEST(resources_document_overrides_public) {
  // The two Res files sit in different directories and both declare a font BaseLoc,
  // so a merge that resolved every font against one shared directory would show up in
  // the resolved paths.
  const std::vector<std::byte> zip = make_resource_ofd(
      "Res/PublicRes.xml", "Doc/DocumentRes.xml",
      {{"Doc_0/Res/PublicRes.xml",
        ofd_res_xml("<ofd:Fonts>"
                    "<ofd:Font ID=\"2\" FontName=\"public\" FamilyName=\"public\" "
                    "BaseLoc=\"Fonts/p.ttf\"/>"
                    "<ofd:Font ID=\"4\" FontName=\"public-only\" "
                    "FamilyName=\"public-only\" BaseLoc=\"Fonts/p.ttf\"/>"
                    "</ofd:Fonts>"
                    "<ofd:ColorSpaces><ofd:ColorSpace ID=\"7\" Type=\"RGB\"/>"
                    "</ofd:ColorSpaces>")},
       {"Doc_0/Doc/DocumentRes.xml",
        ofd_res_xml("<ofd:Fonts>"
                    "<ofd:Font ID=\"2\" FontName=\"document\" FamilyName=\"document\" "
                    "BaseLoc=\"Fonts/d.ttf\"/>"
                    "<ofd:Font ID=\"3\" FontName=\"extra\" FamilyName=\"extra\"/>"
                    "</ofd:Fonts>")}});
  const ofd::ResourceSet resources = load(zip);

  // The DocumentRes entry for the same ID wins, the PublicRes-only IDs survive, and
  // each BaseLoc is resolved against the directory of the Res file declaring it.
  REQUIRE(resources.fonts.size() == std::size_t{3});
  const ofd::FontRes* overridden = resources.font("2");
  REQUIRE(overridden != nullptr);
  CHECK_EQ(overridden->font_name, std::string("document"));
  CHECK_EQ(overridden->base_loc, std::string("Doc_0/Doc/Fonts/d.ttf"));
  const ofd::FontRes* public_only = resources.font("4");
  REQUIRE(public_only != nullptr);
  CHECK_EQ(public_only->font_name, std::string("public-only"));
  CHECK_EQ(public_only->base_loc, std::string("Doc_0/Res/Fonts/p.ttf"));
  const ofd::FontRes* added = resources.font("3");
  REQUIRE(added != nullptr);
  CHECK_EQ(added->font_name, std::string("extra"));
  CHECK_EQ(added->base_loc, std::string());
  CHECK(resources.color_space("7") != nullptr);
}

TEST(resources_resolve_draw_param_colours_after_merging_tables) {
  const auto zip = make_resource_ofd("Res/PublicRes.xml", "Res/DocumentRes.xml", {
      {"Doc_0/Res/PublicRes.xml", ofd_res_xml("<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\"><ofd:Palette><ofd:CV>0 0 0</ofd:CV><ofd:CV>255 0 0</ofd:CV></ofd:Palette></ofd:ColorSpace></ofd:ColorSpaces>")},
      {"Doc_0/Res/DocumentRes.xml", ofd_res_xml("<ofd:DrawParams><ofd:DrawParam ID=\"8\"><ofd:FillColor ColorSpace=\"5\" Index=\"1\"/></ofd:DrawParam></ofd:DrawParams>")}});
  const auto resources = load(zip);
  const auto& paint = resources.draw_params.at("8").fill_color;
  REQUIRE(paint.has_value());
  CHECK_EQ(ofd::to_bgra(paint->color), 0xFFFF0000u);
}

TEST(resources_document_res_resolves_against_nested_doc_root) {
  // The DocRoot is nested, so both resource references are relative to a document
  // directory that is not the package root and not one level deep.
  const std::vector<std::byte> zip = ofd::test::make_resource_ofd_at(
      "Doc/Inner/Document.xml", "Res/PublicRes.xml", "Res/DocumentRes.xml",
      {{"Doc/Inner/Res/PublicRes.xml",
        ofd_res_xml("<ofd:Fonts>"
                    "<ofd:Font ID=\"2\" FontName=\"public\" FamilyName=\"public\"/>"
                    "</ofd:Fonts>")},
       {"Doc/Inner/Res/DocumentRes.xml",
        ofd_res_xml("<ofd:Fonts>"
                    "<ofd:Font ID=\"2\" FontName=\"document\" FamilyName=\"document\" "
                    "BaseLoc=\"Fonts/embedded.ttf\"/>"
                    "</ofd:Fonts>")}});
  const ofd::Package package = ofd::Package::open_bytes(zip);

  CHECK_EQ(std::string(package.public_res_entry()),
           std::string("Doc/Inner/Res/PublicRes.xml"));
  CHECK_EQ(std::string(package.document_res_entry()),
           std::string("Doc/Inner/Res/DocumentRes.xml"));

  const ofd::ResourceSet resources = ofd::load_resources(package);
  REQUIRE(resources.fonts.size() == std::size_t{1});
  const ofd::FontRes* font = resources.font("2");
  REQUIRE(font != nullptr);
  CHECK_EQ(font->font_name, std::string("document"));
  // The font's BaseLoc follows the DocumentRes directory, not the document directory.
  CHECK_EQ(font->base_loc, std::string("Doc/Inner/Res/Fonts/embedded.ttf"));
}

TEST(resources_missing_public_res_is_empty) {
  // A package that declares no PublicRes at all.
  const ofd::Package minimal = ofd::Package::open_bytes(make_minimal_ofd(1, 210.0f, 297.0f));
  CHECK(minimal.public_res_entry().empty());
  CHECK(minimal.document_res_entry().empty());
  const ofd::ResourceSet absent = ofd::load_resources(minimal);
  CHECK(absent.fonts.empty());
  CHECK(absent.color_spaces.empty());
  CHECK(absent.draw_params.empty());
  CHECK(absent.multimedias.empty());
  CHECK(absent.font("2") == nullptr);

  // Declared but not shipped: the resource layer reports it as empty, never throws.
  const ofd::ResourceSet missing = load(make_resource_ofd("Res/PublicRes.xml", {}, {}));
  CHECK(missing.fonts.empty());
  CHECK(missing.color_spaces.empty());

  // Declared, shipped, but not well formed.
  const ofd::ResourceSet malformed = load(make_resource_ofd(
      "Res/PublicRes.xml", {}, {{"Doc_0/Res/PublicRes.xml", malformed_res()}}));
  CHECK(malformed.fonts.empty());

  // A PublicRes that does parse survives an absent DocumentRes.
  const ofd::ResourceSet public_only = load(make_resource_ofd(
      "Res/PublicRes.xml", "Res/DocumentRes.xml",
      {{"Doc_0/Res/PublicRes.xml",
        ofd_res_xml("<ofd:Fonts><ofd:Font ID=\"2\" FontName=\"A\" FamilyName=\"A\"/>"
                    "</ofd:Fonts>")}}));
  REQUIRE(public_only.fonts.size() == std::size_t{1});
  REQUIRE(public_only.font("2") != nullptr);
  CHECK_EQ(public_only.font("2")->font_name, std::string("A"));
}

TEST(resources_empty_res_declaration_is_ignored) {
  // A reference with a BaseLoc but no entry name names no file: the package must still
  // open and neither accessor may report an entry.
  const std::vector<std::byte> zip = make_zip(
      {{"OFD.xml", kXml + "<ofd:OFD xmlns:ofd=\"" + kOfdNs + "\"><ofd:DocBody>"
                            "<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot>"
                            "</ofd:DocBody></ofd:OFD>"},
       {"Doc_0/Document.xml",
        kXml + "<ofd:Document xmlns:ofd=\"" + kOfdNs + "\"><ofd:CommonData>"
               "<ofd:PublicRes BaseLoc=\"Res\"/><ofd:DocumentRes BaseLoc=\"Res\"/>"
               "</ofd:CommonData><ofd:Pages>"
               "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
               "</ofd:Pages></ofd:Document>"},
       {"Doc_0/Pages/Page_0/Content.xml",
        kXml + "<ofd:Page xmlns:ofd=\"" + kOfdNs + "\"/>"}});

  const ofd::Package package = ofd::Package::open_bytes(zip);
  CHECK(package.public_res_entry().empty());
  CHECK(package.document_res_entry().empty());
  const ofd::ResourceSet resources = ofd::load_resources(package);
  CHECK(resources.fonts.empty());
}

TEST(resources_unknown_props_tolerated) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_res_root(
      doc,
      "<ofd:Unknown Version=\"9\"/>"
      "<ofd:Fonts Version=\"2.0\">"
      "<ofd:Font ID=\"2\" FontName=\"A\" FamilyName=\"A\" Charset=\"unicode\" Weight=\"bold\"/>"
      "<ofd:NotAFont ID=\"9\"/>"
      "<ofd:Font FontName=\"nameless\" FamilyName=\"nameless\"/>"
      "</ofd:Fonts>"
      "<ofd:ColorSpaces>"
      "<ofd:ColorSpace ID=\"1\" Type=\"RGB\" Extra=\"x\"/>"
      "</ofd:ColorSpaces>");
  REQUIRE(root);
  const ofd::ResourceSet resources = ofd::parse_resources(root);

  // Unknown children, unknown attributes and repeated declarations are ignored; an
  // entry without an ID cannot be referenced and is skipped.
  REQUIRE(resources.fonts.size() == std::size_t{1});
  const ofd::FontRes* font = resources.font("2");
  REQUIRE(font != nullptr);
  CHECK_EQ(font->font_name, std::string("A"));
  CHECK(resources.font("9") == nullptr);
  CHECK(resources.color_space("1") != nullptr);

  // An empty node has nothing to offer and must not be mistaken for a failure.
  const ofd::ResourceSet empty = ofd::parse_resources(pugi::xml_node());
  CHECK(empty.fonts.empty());
  CHECK(empty.color_spaces.empty());
  CHECK(empty.draw_params.empty());
  CHECK(empty.multimedias.empty());
}

TEST(resources_res_baseloc_prefixes_entries) {
  // The Res document's own BaseLoc names the directory its entries live in: BaseLoc="Res"
  // beside DocumentRes.xml makes qr.png resolve to Doc_0/Res/qr.png. A real e-invoice also
  // writes MediaFile as an element rather than an attribute.
  const std::vector<std::byte> zip = make_resource_ofd(
      {}, "DocumentRes.xml",
      {{"Doc_0/DocumentRes.xml",
        kXml + "<ofd:Res xmlns:ofd=\"" + kOfdNs + "\" BaseLoc=\"Res\">"
               "<ofd:Fonts><ofd:Font ID=\"9\" FontName=\"f\" FamilyName=\"f\" "
               "BaseLoc=\"Fonts/f.ttf\"/></ofd:Fonts>"
               "<ofd:MultiMedias><ofd:MultiMedia ID=\"106\" Type=\"Image\" Format=\"PNG\">"
               "<ofd:MediaFile>qr.png</ofd:MediaFile></ofd:MultiMedia></ofd:MultiMedias>"
               "</ofd:Res>"}});
  const ofd::ResourceSet resources = load(zip);

  REQUIRE(resources.multimedia("106") != nullptr);
  CHECK_EQ(resources.multimedia("106")->media_file, std::string("Doc_0/Res/qr.png"));
  REQUIRE(resources.font("9") != nullptr);
  CHECK_EQ(resources.font("9")->base_loc, std::string("Doc_0/Res/Fonts/f.ttf"));
}

TEST(resources_read_every_declared_res_document) {
  // Document.xml may declare PublicRes any number of times: a merged package keeps the
  // converted page's own table beside the invoice's, with an absolute entry of its own. Every
  // one of them has to be read, or that page loses its fonts and pictures.
  const std::string document =
      kXml + "<ofd:Document xmlns:ofd=\"" + kOfdNs +
      "\"><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 140</ofd:PhysicalBox>"
      "</ofd:PageArea><ofd:PublicRes>PublicRes.xml</ofd:PublicRes>"
      "<ofd:PublicRes>/nested/Doc_0/PublicRes.xml</ofd:PublicRes>"
      "<ofd:DocumentRes>DocumentRes.xml</ofd:DocumentRes></ofd:CommonData><ofd:Pages>"
      "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/></ofd:Pages></ofd:Document>";
  const std::vector<std::byte> zip = make_zip(
      {{"OFD.xml", kXml + "<ofd:OFD xmlns:ofd=\"" + kOfdNs +
                        "\" DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody><ofd:DocRoot>"
                        "Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>"},
       {"Doc_0/Document.xml", document},
       {"Doc_0/Pages/Page_0/Content.xml",
        kXml + "<ofd:Page xmlns:ofd=\"" + kOfdNs + "\"/>"},
       {"Doc_0/PublicRes.xml",
        kXml + "<ofd:Res xmlns:ofd=\"" + kOfdNs +
            "\"><ofd:Fonts><ofd:Font ID=\"1\" FontName=\"one\" FamilyName=\"one\"/>"
            "</ofd:Fonts></ofd:Res>"},
       {"nested/Doc_0/PublicRes.xml",
        kXml + "<ofd:Res xmlns:ofd=\"" + kOfdNs + "\" BaseLoc=\"/nested/Doc_0/Res\">"
               "<ofd:Fonts><ofd:Font ID=\"2\" FontName=\"two\" FamilyName=\"two\">"
               "<ofd:FontFile>font_2.ttf</ofd:FontFile></ofd:Font></ofd:Fonts>"
               "<ofd:MultiMedias><ofd:MultiMedia ID=\"3\" Type=\"Image\">"
               "<ofd:MediaFile>image_3.png</ofd:MediaFile></ofd:MultiMedia></ofd:MultiMedias>"
               "</ofd:Res>"},
       {"Doc_0/DocumentRes.xml",
        kXml + "<ofd:Res xmlns:ofd=\"" + kOfdNs +
            "\"><ofd:Fonts><ofd:Font ID=\"1\" FontName=\"override\" "
            "FamilyName=\"override\"/></ofd:Fonts></ofd:Res>"}});

  const ofd::Package package = ofd::Package::open_bytes(zip);
  REQUIRE(package.public_res_entries().size() == std::size_t{2});
  CHECK_EQ(package.public_res_entries()[1], std::string("nested/Doc_0/PublicRes.xml"));

  const ofd::ResourceSet resources = ofd::load_resources(package);
  const ofd::FontRes* second = resources.font("2");
  REQUIRE(second != nullptr);
  CHECK_EQ(second->base_loc, std::string("nested/Doc_0/Res/font_2.ttf"));
  const ofd::FontRes* first = resources.font("1");
  REQUIRE(first != nullptr);
  CHECK_EQ(first->font_name, std::string("override"));
  const ofd::MultimediaRes* media = resources.multimedia("3");
  REQUIRE(media != nullptr);
  CHECK_EQ(media->media_file, std::string("nested/Doc_0/Res/image_3.png"));
}

TEST(resources_reads_a_palette_from_the_colour_space) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_res_root(
      doc,
      "<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\"><ofd:Palette>"
      "<ofd:CV>0 0 0</ofd:CV><ofd:CV>255 0 0</ofd:CV></ofd:Palette>"
      "</ofd:ColorSpace></ofd:ColorSpaces>");
  REQUIRE(root);
  const ofd::ResourceSet resources = ofd::parse_resources(root);
  const ofd::ColorSpaceRes* const space = resources.color_space("5");
  REQUIRE(space != nullptr);
  REQUIRE(space->palette.size() == 2u);
  REQUIRE(space->palette[1].components.size() == 3u);
  CHECK_EQ(space->palette[1].components[0], 255.0f);
}

TEST(resources_reads_a_font_charset_and_its_embedded_file) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_res_root(
      doc,
      "<ofd:Fonts><ofd:Font ID=\"10\" FontName=\"SimSun\" FamilyName=\"SimSun\""
      " Charset=\"prc\" Serif=\"true\" FixedWidth=\"true\" Bold=\"true\" Italic=\"true\">"
      "<ofd:FontFile>Font_10.ttf</ofd:FontFile></ofd:Font></ofd:Fonts>");
  REQUIRE(root);
  const ofd::ResourceSet resources = ofd::parse_resources(root);
  const ofd::FontRes* const font = resources.font("10");
  REQUIRE(font != nullptr);
  CHECK_EQ(font->charset, std::string("prc"));
  CHECK(font->serif);
  CHECK(font->fixed_width);
  CHECK(font->bold);
  CHECK(font->italic);
  CHECK_EQ(font->base_loc, std::string("Font_10.ttf"));
}

TEST(resources_ignores_a_resource_document_that_is_not_well_formed) {
  const std::vector<std::byte> zip = make_resource_ofd("Res/PublicRes.xml", {},
                                                       {{"Doc_0/Res/PublicRes.xml", malformed_res()}});
  const ofd::ResourceSet resources = load(zip);
  CHECK(resources.fonts.empty());
  CHECK(resources.color_spaces.empty());
  CHECK(resources.draw_params.empty());
  CHECK(resources.multimedias.empty());
}

TEST(resources_reads_a_font_file_named_as_an_attribute) {
  // A generator's spelling: BaseLoc on the Font element instead of a FontFile child.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_res_root(
      doc,
      "<ofd:Fonts><ofd:Font ID=\"1\" FontName=\"A\" BaseLoc=\"Res/A.ttf\"/></ofd:Fonts>");
  REQUIRE(root);
  ofd::schema::Diagnostics diagnostics;
  const ofd::ResourceSet resources = ofd::parse_resources(root, {}, &diagnostics);
  const ofd::FontRes* const font = resources.font("1");
  REQUIRE(font != nullptr);
  CHECK_EQ(font->base_loc, std::string("Res/A.ttf"));
  CHECK_EQ(diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy), 1u);
}
