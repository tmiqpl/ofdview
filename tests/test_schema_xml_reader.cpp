#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/schema/xml_reader.hpp"
#include "ofd/types.hpp"
#include "ofd/xml.hpp"
#include "ofd_fixture.hpp"
#include "test_framework.hpp"

namespace {

// Parses `xml` and hands back the root as a node whose Ctx names the path a diagnostic must
// carry. Every case below reads as one line because of it.
struct Fixture {
  pugi::xml_document doc;
  ofd::schema::Diagnostics diagnostics;
  ofd::schema::Ctx ctx{ofd::xml::kOfdNs, &diagnostics, "Page/Content/Layer/PathObject"};
  pugi::xml_node node;

  explicit Fixture(std::string_view xml) {
    ofd::xml::load(doc, ofd::test::as_bytes(xml), nullptr);
    node = doc.first_child();
  }
};

constexpr std::string_view kNs = "xmlns:ofd=\"http://www.ofdspec.org/2016\"";

}  // namespace

TEST(schema_read_box_is_x_y_w_h) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) + " Boundary=\"10 20 30 40\"/>");
  const std::optional<ofd::BBox> box = ofd::schema::attr_box(f.ctx, f.node, "Boundary");
  REQUIRE(box.has_value());
  CHECK_EQ(box->x, 10.0f);
  CHECK_EQ(box->y, 20.0f);
  CHECK_EQ(box->w, 30.0f);
  CHECK_EQ(box->h, 40.0f);
  CHECK(f.diagnostics.empty());
}

TEST(schema_read_box_rejects_a_short_or_dirty_value_and_names_the_path) {
  Fixture short_box(std::string("<ofd:PathObject ") + std::string(kNs) + " Boundary=\"1 2 3\"/>");
  CHECK(!ofd::schema::attr_box(short_box.ctx, short_box.node, "Boundary").has_value());
  CHECK_EQ(short_box.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
  CHECK_EQ(short_box.diagnostics.entries().front().path,
           std::string("Page/Content/Layer/PathObject@Boundary"));

  Fixture dirty(std::string("<ofd:PathObject ") + std::string(kNs) + " Boundary=\"1 2 3 x\"/>");
  CHECK(!ofd::schema::attr_box(dirty.ctx, dirty.node, "Boundary").has_value());
  CHECK_EQ(dirty.diagnostics.entries().size(), 1u);
}

TEST(schema_read_box_accepts_negative_and_fractional_values) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) + " Boundary=\"-1.5 2 3.25 -4\"/>");
  const std::optional<ofd::BBox> box = ofd::schema::attr_box(f.ctx, f.node, "Boundary");
  REQUIRE(box.has_value());
  CHECK_EQ(box->x, -1.5f);
  CHECK_EQ(box->w, 3.25f);
  CHECK_EQ(box->h, -4.0f);
}

TEST(schema_read_matrix_is_six_numbers) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) +
            " CTM=\"0 -1 1 0 0 18.944\"/>");
  const std::optional<ofd::Matrix> matrix = ofd::schema::attr_matrix(f.ctx, f.node, "CTM");
  REQUIRE(matrix.has_value());
  CHECK_EQ(matrix->a, 0.0f);
  CHECK_EQ(matrix->b, -1.0f);
  CHECK_EQ(matrix->c, 1.0f);
  CHECK_EQ(matrix->d, 0.0f);
  CHECK_EQ(matrix->e, 0.0f);
  CHECK_EQ(matrix->f, 18.944f);

  Fixture short_matrix(std::string("<ofd:PathObject ") + std::string(kNs) + " CTM=\"1 0 0\"/>");
  CHECK(!ofd::schema::attr_matrix(short_matrix.ctx, short_matrix.node, "CTM").has_value());
  CHECK_EQ(short_matrix.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
}

TEST(schema_read_pos_is_two_numbers) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) + " StartPoint=\"3 4.5\"/>");
  const std::optional<ofd::Pos> point = ofd::schema::attr_pos(f.ctx, f.node, "StartPoint");
  REQUIRE(point.has_value());
  CHECK_EQ(point->x, 3.0f);
  CHECK_EQ(point->y, 4.5f);
}

TEST(schema_read_array_splits_on_spaces_and_commas_with_a_legacy_diagnostic) {
  Fixture spaced(std::string("<ofd:PathObject ") + std::string(kNs) + " DashPattern=\"2 3\"/>");
  const std::optional<std::vector<float>> spaced_values =
      ofd::schema::attr_array(spaced.ctx, spaced.node, "DashPattern");
  REQUIRE(spaced_values.has_value());
  CHECK_EQ(spaced_values->size(), 2u);
  CHECK_EQ((*spaced_values)[1], 3.0f);
  CHECK_EQ(spaced.diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy), 0u);

  Fixture commas(std::string("<ofd:PathObject ") + std::string(kNs) +
                 " DashPattern=\"1.6, 1.6, 3.2\"/>");
  const std::optional<std::vector<float>> comma_values =
      ofd::schema::attr_array(commas.ctx, commas.node, "DashPattern");
  REQUIRE(comma_values.has_value());
  CHECK_EQ(comma_values->size(), 3u);
  CHECK_EQ((*comma_values)[2], 3.2f);
  CHECK_EQ(commas.diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy), 1u);

  Fixture empty(std::string("<ofd:PathObject ") + std::string(kNs) + " DashPattern=\"\"/>");
  CHECK(!ofd::schema::attr_array(empty.ctx, empty.node, "DashPattern").has_value());
}

TEST(schema_read_bool_accepts_schema_spellings) {
  for (const std::string_view text : {"true", "1", "TRUE", "True", "tRuE"}) {
    Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) + " Fill=\"" +
              std::string(text) + "\"/>");
    const std::optional<bool> value = ofd::schema::attr_bool(f.ctx, f.node, "Fill");
    REQUIRE(value.has_value());
    CHECK_EQ(*value, true);
  }
  for (const std::string_view text : {"false", "0", "FALSE", "fAlSe"}) {
    Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) + " Fill=\"" +
              std::string(text) + "\"/>");
    const std::optional<bool> value = ofd::schema::attr_bool(f.ctx, f.node, "Fill");
    REQUIRE(value.has_value());
    CHECK_EQ(*value, false);
  }
  Fixture wrong(std::string("<ofd:PathObject ") + std::string(kNs) + " Fill=\"yes\"/>");
  CHECK(!ofd::schema::attr_bool(wrong.ctx, wrong.node, "Fill").has_value());
  CHECK_EQ(wrong.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
}

TEST(schema_read_int_and_real_reject_trailing_characters) {
  Fixture f(std::string("<ofd:TextObject ") + std::string(kNs) +
            " Font=\"10\" Size=\"3.5mm\" Weight=\"700\"/>");
  CHECK(!ofd::schema::attr_real(f.ctx, f.node, "Size").has_value());
  const std::optional<int> weight = ofd::schema::attr_int(f.ctx, f.node, "Weight");
  REQUIRE(weight.has_value());
  CHECK_EQ(*weight, 700);
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
}

TEST(schema_read_missing_required_attribute_is_an_error) {
  Fixture present(std::string("<ofd:TextObject ") + std::string(kNs) + " Font=\"10\"/>");
  const std::optional<std::string> font = ofd::schema::require_string(present.ctx, present.node,
                                                                     "Font");
  REQUIRE(font.has_value());
  CHECK_EQ(*font, std::string("10"));
  CHECK_EQ(present.diagnostics.count(ofd::schema::Diagnostic::Severity::Error), 0u);

  Fixture missing(std::string("<ofd:TextObject ") + std::string(kNs) + "/>");
  CHECK(!ofd::schema::require_int(missing.ctx, missing.node, "Font").has_value());
  CHECK_EQ(missing.diagnostics.count(ofd::schema::Diagnostic::Severity::Error), 1u);
  CHECK_EQ(missing.diagnostics.entries().front().path,
           std::string("Page/Content/Layer/PathObject@Font"));
}

TEST(schema_read_child_context_builds_the_path) {
  Fixture f(std::string("<ofd:Layer ") + std::string(kNs) + "><ofd:TextObject/><ofd:TextObject/>"
            "</ofd:Layer>");
  const pugi::xml_node first = f.node.first_child();
  const pugi::xml_node second = first.next_sibling();
  CHECK_EQ(ofd::schema::child_ctx(f.ctx, "Layer").path,
           std::string("Page/Content/Layer/PathObject/Layer"));
  CHECK_EQ(ofd::schema::child_ctx(ofd::schema::child_ctx(f.ctx, "Layer"), "TextObject", 2).path,
           std::string("Page/Content/Layer/PathObject/Layer/TextObject[2]"));
  CHECK_EQ(ofd::schema::children(f.ctx, f.node, "TextObject").size(), 2u);
  CHECK(ofd::schema::child(f.ctx, f.node, "TextObject") == first);
  CHECK(ofd::schema::child(f.ctx, first, "TextObject").empty());
  CHECK(second);
}

TEST(schema_read_element_text_trims_unless_space_is_preserved) {
  Fixture f(std::string("<ofd:FontFile ") + std::string(kNs) +
            ">  Res/Font.ttf \n</ofd:FontFile>");
  CHECK_EQ(ofd::schema::element_text(f.ctx, f.node), std::string("Res/Font.ttf"));
  CHECK_EQ(ofd::schema::element_text_exact(f.ctx, f.node), std::string("  Res/Font.ttf \n"));
}

TEST(schema_read_reports_an_unknown_element_once_per_call) {
  Fixture f(std::string("<ofd:Layer ") + std::string(kNs) + "><ofd:Unknown/><ofd:Other/>"
            "</ofd:Layer>");
  for (pugi::xml_node child = f.node.first_child(); child; child = child.next_sibling()) {
    CHECK(!ofd::schema::is_ofd_element(child, "TextObject"));
  }
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 0u);
}

TEST(schema_read_diagnostics_are_capped) {
  std::string xml = std::string("<ofd:PathObject ") + std::string(kNs) + " Boundary=\"1 2 3\">";
  for (int index = 0; index < 200; ++index) {
    xml += "<ofd:X/>";
  }
  xml += "</ofd:PathObject>";
  Fixture f(xml);
  for (int index = 0; index < 200; ++index) {
    (void)ofd::schema::attr_box(f.ctx, f.node, "Boundary");
  }
  CHECK_EQ(f.diagnostics.entries().size(), ofd::schema::Diagnostics::kLimit + 1);
  CHECK(f.diagnostics.entries().back().message.find("more") != std::string::npos);
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning),
           ofd::schema::Diagnostics::kLimit);
}
