// Tests for the document's outline: the flattened tree `ofd::load_outline` builds, and the three
// functions the C API answers it through. Nothing here creates a window.

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "ofd/outline.hpp"
#include "ofd/package.hpp"
#include "ofd/units.hpp"
#include "ofd_fixture.hpp"
#include "ofdview/ofd_doc.h"
#include "test_framework.hpp"

namespace {

std::vector<ofd::OutlineEntry> outline_of(int page_count, std::string_view outlines_xml,
                                          std::string_view bookmarks_xml = {}) {
  const std::vector<std::byte> bytes =
      ofd::test::make_outlined_ofd(page_count, outlines_xml, bookmarks_xml);
  const ofd::Package package = ofd::Package::open_bytes(ofd::test::copy_bytes(bytes));
  return ofd::load_outline(package);
}

}  // namespace

TEST(outline_reads_the_tree_in_document_order) {
  const std::vector<ofd::OutlineEntry> entries = outline_of(4, R"(
    <ofd:OutlineElem Title="One"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2"/></ofd:Goto>
    </ofd:Action></ofd:Actions>
      <ofd:OutlineElem Title="One.A" Count="1" Expanded="false"><ofd:Actions>
        <ofd:Action Event="CLICK"><ofd:Goto><ofd:Dest Type="XYZ" PageID="4"/></ofd:Goto>
      </ofd:Action></ofd:Actions></ofd:OutlineElem>
      <ofd:OutlineElem Title="One.B"><ofd:Actions><ofd:Action Event="CLICK">
        <ofd:Goto><ofd:Dest Type="XYZ" PageID="3"/></ofd:Goto>
      </ofd:Action></ofd:Actions></ofd:OutlineElem>
    </ofd:OutlineElem>
    <ofd:OutlineElem Title="Two"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="1"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)");

  REQUIRE(entries.size() == 4u);
  CHECK_EQ(entries[0].title, std::string("One"));
  CHECK_EQ(entries[0].page_index, 1);
  CHECK_EQ(entries[0].parent, -1);
  CHECK_EQ(entries[0].child_count, 2);
  CHECK_EQ(entries[0].expanded, true);
  CHECK_EQ(entries[1].title, std::string("One.A"));
  CHECK_EQ(entries[1].page_index, 3);
  CHECK_EQ(entries[1].parent, 0);
  CHECK_EQ(entries[1].child_count, 0);
  CHECK_EQ(entries[1].expanded, false);
  CHECK_EQ(entries[2].title, std::string("One.B"));
  CHECK_EQ(entries[2].page_index, 2);
  CHECK_EQ(entries[2].parent, 0);
  CHECK_EQ(entries[3].title, std::string("Two"));
  CHECK_EQ(entries[3].page_index, 0);
  CHECK_EQ(entries[3].parent, -1);
  CHECK_EQ(entries[3].child_count, 0);
  CHECK_EQ(entries[3].expanded, true);
}

TEST(outline_keeps_an_entry_whose_page_id_is_unknown) {
  // A `PageID` no page of the document declares is an entry that jumps nowhere, not a reason to
  // drop the heading: the sidebar the host builds still shows it.
  const std::vector<ofd::OutlineEntry> entries = outline_of(2, R"(
    <ofd:OutlineElem Title="Gone"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="99"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)");
  REQUIRE(entries.size() == 1u);
  CHECK_EQ(entries[0].title, std::string("Gone"));
  CHECK_EQ(entries[0].page_index, -1);
}

TEST(outline_resolves_a_named_destination_through_bookmarks) {
  // A `Goto` that goes by name lands wherever the `ofd:Bookmarks` entry of that name points.
  const std::vector<ofd::OutlineEntry> entries =
      outline_of(3,
                 R"(<ofd:OutlineElem Title="Chapter"><ofd:Actions><ofd:Action Event="CLICK">
                      <ofd:Goto><ofd:Bookmark Name="chapter-2"/></ofd:Goto>
                    </ofd:Action></ofd:Actions></ofd:OutlineElem>)",
                 R"(<ofd:Bookmark Name="chapter-2"><ofd:Dest Type="XYZ" PageID="3"/></ofd:Bookmark>)");
  REQUIRE(entries.size() == 1u);
  CHECK_EQ(entries[0].page_index, 2);
}

TEST(outline_keeps_an_entry_that_jumps_nowhere) {
  // No action, an action of another kind, and a name nothing declares all read the same way: the
  // entry is there and names no page.
  const std::vector<ofd::OutlineEntry> entries = outline_of(1, R"(
    <ofd:OutlineElem Title="Heading"/>
    <ofd:OutlineElem Title="Link"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:URI URI="https://example.com"/>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>
    <ofd:OutlineElem Title="Dangling"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Bookmark Name="missing"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)");
  REQUIRE(entries.size() == 3u);
  CHECK_EQ(entries[0].page_index, -1);
  CHECK_EQ(entries[1].page_index, -1);
  CHECK_EQ(entries[2].page_index, -1);
}

TEST(outline_is_empty_when_the_document_has_none) {
  CHECK_EQ(outline_of(1, {}).size(), 0u);
}

TEST(outline_reports_expanded_unless_the_document_says_otherwise) {
  const std::vector<ofd::OutlineEntry> entries = outline_of(1, R"(
    <ofd:OutlineElem Title="Absent"/>
    <ofd:OutlineElem Title="True" Expanded="true"/>
    <ofd:OutlineElem Title="False" Expanded="false"/>)");
  REQUIRE(entries.size() == 3u);
  CHECK_EQ(entries[0].expanded, true);
  CHECK_EQ(entries[1].expanded, true);
  CHECK_EQ(entries[2].expanded, false);
}

TEST(outline_reports_the_destination_an_entry_jumps_to) {
  // 表54: `Type` says how the target is described, and it decides which of the four coordinates
  // mean anything. `Left`/`Top`/`Right`/`Bottom` default to 0 and `Zoom` of 0 (or absent) means
  // "keep the zoom the reader has", so an absent one is reported as the standard's own default
  // rather than as a number the document did not write.
  const std::vector<ofd::OutlineEntry> entries = outline_of(2, R"(
    <ofd:OutlineElem Title="XYZ"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2" Left="20.1919" Top="84.1195" Zoom="1.7435"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>
    <ofd:OutlineElem Title="XYZ without a position"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>
    <ofd:OutlineElem Title="FitR"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="FitR" PageID="1" Left="10" Top="20" Right="110" Bottom="220"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>
    <ofd:OutlineElem Title="Fit height"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="FitV" PageID="1" Left="30"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)");
  REQUIRE(entries.size() == 4u);

  // Millimetres in, DIP out -- the unit everything above the schema layer works in.
  CHECK(entries[0].dest_type == ofd::DestType::Xyz);
  CHECK(std::fabs(entries[0].left - ofd::mm_to_dip(20.1919f)) < 0.001f);
  CHECK(std::fabs(entries[0].top - ofd::mm_to_dip(84.1195f)) < 0.001f);
  CHECK(std::fabs(entries[0].zoom - 1.7435f) < 0.0001f);

  // Nothing written beyond the page: the standard's defaults, not a guess.
  CHECK(entries[1].dest_type == ofd::DestType::Xyz);
  CHECK_EQ(entries[1].left, 0.0f);
  CHECK_EQ(entries[1].top, 0.0f);
  CHECK_EQ(entries[1].bottom, 0.0f);
  CHECK_EQ(entries[1].zoom, 0.0f);

  CHECK(entries[2].dest_type == ofd::DestType::FitR);
  CHECK(std::fabs(entries[2].right - ofd::mm_to_dip(110.0f)) < 0.001f);
  CHECK(std::fabs(entries[2].bottom - ofd::mm_to_dip(220.0f)) < 0.001f);

  CHECK(entries[3].dest_type == ofd::DestType::FitV);
  CHECK(std::fabs(entries[3].left - ofd::mm_to_dip(30.0f)) < 0.001f);
  CHECK_EQ(entries[3].top, 0.0f);
}

TEST(outline_reports_a_uri_action_and_a_typed_destination) {
  // The choice under `Actions/Action` is exactly one of Goto/URI/GotoA/Sound/Movie (CT_Action),
  // so an entry either jumps or opens a URI, and both are what activating it does.
  const std::vector<ofd::OutlineEntry> entries = outline_of(1, R"(
    <ofd:OutlineElem Title="Site"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:URI URI="https://example.com/ofd"/>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>
    <ofd:OutlineElem Title="Odd type"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="Cursor" PageID="1"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)");
  REQUIRE(entries.size() == 2u);
  CHECK(entries[0].dest_type == ofd::DestType::None);
  CHECK_EQ(entries[0].page_index, -1);
  CHECK_EQ(entries[0].uri, std::string("https://example.com/ofd"));

  // A `Type` this build does not know is no destination type at all, but the page it names is
  // still the page: the entry leads somewhere even when the box around it cannot be placed.
  CHECK(entries[1].dest_type == ofd::DestType::None);
  CHECK_EQ(entries[1].page_index, 0);
  CHECK_EQ(entries[1].uri, std::string());
}

TEST(doc_outline_action_answers_the_destination_in_points) {
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const std::vector<std::byte> bytes = ofd::test::make_outlined_ofd(2, R"(
    <ofd:OutlineElem Title="Placed"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2" Left="20.1919" Top="84.1195" Zoom="1.7435"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>
    <ofd:OutlineElem Title="Site"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:URI URI="https://example.com/ofd"/>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>
    <ofd:OutlineElem Title="Heading"/>)");
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  REQUIRE(document != nullptr);

  ofd_action action{};
  REQUIRE(ofd_doc_outline_action(document, 0, &action) == OFD_OK);
  CHECK(action.dest_type == OFD_DEST_XYZ);
  CHECK_EQ(action.page_index, 1);
  // Millimetres in the document, points out: 20.1919 mm is 20.1919 * 72 / 25.4.
  CHECK(std::fabs(action.left - 57.23) < 0.01);
  CHECK(std::fabs(action.top - 238.45) < 0.01);
  CHECK(std::fabs(action.zoom - 1.7435) < 0.0001);
  CHECK_EQ(action.right, 0.0);
  CHECK_EQ(std::string(action.uri), std::string());

  REQUIRE(ofd_doc_outline_action(document, 1, &action) == OFD_OK);
  CHECK(action.dest_type == OFD_DEST_NONE);
  CHECK_EQ(action.page_index, -1);
  CHECK_EQ(std::string(action.uri), std::string("https://example.com/ofd"));

  // A heading: an action with nothing behind it, which is what a zeroed structure would say.
  REQUIRE(ofd_doc_outline_action(document, 2, &action) == OFD_OK);
  CHECK(action.dest_type == OFD_DEST_NONE);
  CHECK_EQ(action.page_index, -1);
  REQUIRE(action.uri != nullptr);
  CHECK_EQ(std::string(action.uri), std::string());

  ofd_action none{};
  CHECK_EQ(ofd_doc_outline_action(document, 3, &none), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_last_error(), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_doc_outline_action(nullptr, 0, &none), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_doc_outline_action(document, 0, nullptr), OFD_E_INVALID_ARG);
  ofd_doc_close(document);
  CHECK_EQ(ofd_doc_outline_action(document, 0, &none), OFD_E_INVALID_ARG);
  ofd_shutdown();
}
