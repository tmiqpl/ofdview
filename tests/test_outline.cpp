// Tests for the document's outline: the flattened tree `ofd::load_outline` builds, and the three
// functions the C API answers it through. Nothing here creates a window.

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "doc/outline_index.hpp"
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
TEST(doc_outline_walks_the_tree_by_pointer_and_by_index) {
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const std::vector<std::byte> bytes = ofd::test::make_outlined_ofd(2, R"(
    <ofd:OutlineElem Title="One"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2" Left="20.1919" Top="84.1195" Zoom="1.7435"/></ofd:Goto>
    </ofd:Action></ofd:Actions>
      <ofd:OutlineElem Title="One.A"><ofd:Actions><ofd:Action Event="CLICK">
        <ofd:Goto><ofd:Dest Type="XYZ" PageID="1"/></ofd:Goto>
      </ofd:Action></ofd:Actions></ofd:OutlineElem>
    </ofd:OutlineElem>
    <ofd:OutlineElem Title="Two"/>)");
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  REQUIRE(document != nullptr);
  CHECK_EQ(ofd_doc_outline_count(document), 3);

  // The document's own nodes, linked: `child` into the tree, `next` across it, `parent` back up.
  const ofd_outline_info* const one = ofd_doc_outline_first(document);
  REQUIRE(one != nullptr);
  CHECK_EQ(std::string(one->title), std::string("One"));
  CHECK(one->parent == nullptr);
  CHECK_EQ(one->page_index, 1);
  CHECK_EQ(one->child_count, 1);
  CHECK_EQ(one->expanded, 1);
  CHECK(one->dest_type == OFD_DEST_XYZ);
  // Millimetres in the document, points out: 20.1919 mm is 20.1919 * 72 / 25.4.
  CHECK(std::fabs(one->left - 57.23) < 0.01);
  CHECK(std::fabs(one->top - 238.45) < 0.01);
  CHECK(std::fabs(one->zoom - 1.7435) < 0.0001);
  CHECK_EQ(std::string(one->uri), std::string());

  const ofd_outline_info* const child = one->child;
  REQUIRE(child != nullptr);
  CHECK_EQ(std::string(child->title), std::string("One.A"));
  CHECK(child->parent == one);
  CHECK(child->child == nullptr);
  CHECK_EQ(child->page_index, 0);
  CHECK(child->next == nullptr);

  const ofd_outline_info* const two = one->next;
  REQUIRE(two != nullptr);
  CHECK_EQ(std::string(two->title), std::string("Two"));
  CHECK(two->parent == nullptr);
  CHECK(two->child == nullptr);
  CHECK(two->next == nullptr);
  CHECK_EQ(two->page_index, -1);
  CHECK(two->dest_type == OFD_DEST_NONE);

  // The same entries by index, in document order: 0 One, 1 One.A, 2 Two.
  CHECK(ofd_doc_outline_at(document, 0) == one);
  CHECK(ofd_doc_outline_at(document, 1) == child);
  CHECK(ofd_doc_outline_at(document, 2) == two);

  CHECK(ofd_doc_outline_at(document, 3) == nullptr);
  CHECK_EQ(ofd_last_error(), OFD_E_INVALID_ARG);
  CHECK(ofd_doc_outline_at(document, -1) == nullptr);
  CHECK(ofd_doc_outline_at(nullptr, 0) == nullptr);
  CHECK_EQ(ofd_doc_outline_count(nullptr), 0);
  CHECK(ofd_doc_outline_first(nullptr) == nullptr);

  // A closed document answers the null case rather than reading what it deleted.
  ofd_doc_close(document);
  CHECK_EQ(ofd_doc_outline_count(document), 0);
  CHECK(ofd_doc_outline_first(document) == nullptr);
  CHECK(ofd_doc_outline_at(document, 0) == nullptr);
  ofd_shutdown();
}

TEST(doc_outline_answers_an_empty_tree_and_a_title_that_is_never_null) {
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const std::vector<std::byte> bare = ofd::test::make_outlined_ofd(1, {});
  ofd_doc* empty = nullptr;
  REQUIRE(ofd_doc_open_memory(bare.data(), bare.size(), &empty) == OFD_OK);
  CHECK_EQ(ofd_doc_outline_count(empty), 0);
  // A document with no outline is not a failure: nothing is where the first entry would have been.
  CHECK(ofd_doc_outline_first(empty) == nullptr);
  CHECK_EQ(ofd_last_error(), OFD_OK);
  ofd_doc_close(empty);

  // `Title` is required by the schema but not enforced by it, so a heading without one reads as ""
  // rather than as a null pointer a host would have to test for.
  const std::vector<std::byte> untitled =
      ofd::test::make_outlined_ofd(1, R"(<ofd:OutlineElem/>)");
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(untitled.data(), untitled.size(), &document) == OFD_OK);
  const ofd_outline_info* const entry = ofd_doc_outline_first(document);
  REQUIRE(entry != nullptr);
  REQUIRE(entry->title != nullptr);
  REQUIRE(entry->uri != nullptr);
  CHECK_EQ(std::string(entry->title), std::string());
  CHECK_EQ(entry->page_index, -1);
  ofd_doc_close(document);
  ofd_shutdown();
}

TEST(doc_outline_reports_a_uri_action_on_the_node) {
  // The choice under `Actions/Action` is exactly one of Goto/URI/GotoA/Sound/Movie (CT_Action), so
  // an entry either jumps or opens a URI, and the node says which.
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const std::vector<std::byte> bytes = ofd::test::make_outlined_ofd(1, R"(
    <ofd:OutlineElem Title="Site"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:URI URI="https://example.com/ofd"/>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)");
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  const ofd_outline_info* const entry = ofd_doc_outline_first(document);
  REQUIRE(entry != nullptr);
  CHECK(entry->dest_type == OFD_DEST_NONE);
  CHECK_EQ(entry->page_index, -1);
  CHECK_EQ(std::string(entry->uri), std::string("https://example.com/ofd"));
  ofd_doc_close(document);
  ofd_shutdown();
}

TEST(doc_outline_answers_each_destination_type_in_points) {
  REQUIRE(ofd_init(nullptr) == OFD_OK);
  const std::vector<std::byte> bytes = ofd::test::make_outlined_ofd(2, R"(
    <ofd:OutlineElem Title="Placed"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2" Left="20.1919" Top="84.1195" Zoom="1.7435"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>
    <ofd:OutlineElem Title="Fit width"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="FitH" PageID="1" Top="42"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>
    <ofd:OutlineElem Title="Odd type"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="Cursor" PageID="1"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)");
  ofd_doc* document = nullptr;
  REQUIRE(ofd_doc_open_memory(bytes.data(), bytes.size(), &document) == OFD_OK);
  REQUIRE(document != nullptr);

  const ofd_outline_info* const placed = ofd_doc_outline_at(document, 0);
  REQUIRE(placed != nullptr);
  CHECK(placed->dest_type == OFD_DEST_XYZ);
  CHECK_EQ(placed->page_index, 1);
  CHECK(std::fabs(placed->left - 57.23) < 0.01);
  CHECK(std::fabs(placed->top - 238.45) < 0.01);
  CHECK_EQ(placed->right, 0.0);
  CHECK_EQ(placed->bottom, 0.0);

  const ofd_outline_info* const fit_width = ofd_doc_outline_at(document, 1);
  REQUIRE(fit_width != nullptr);
  CHECK(fit_width->dest_type == OFD_DEST_FITH);
  CHECK_EQ(fit_width->left, 0.0);
  CHECK(std::fabs(fit_width->top - 119.06) < 0.01);
  CHECK_EQ(fit_width->zoom, 0.0);

  // A `Type` this build does not know is no description at all, but the page it names is still the
  // page: the entry leads somewhere even when the box cannot be placed.
  const ofd_outline_info* const odd = ofd_doc_outline_at(document, 2);
  REQUIRE(odd != nullptr);
  CHECK(odd->dest_type == OFD_DEST_NONE);
  CHECK_EQ(odd->page_index, 0);
  ofd_doc_close(document);
  ofd_shutdown();
}

TEST(doc_outline_nodes_link_the_tree_by_address) {
  // The C API's shape: one node per entry, pre-order, linked by child, next and parent, with the
  // title and the URI pointing at the node's own strings.
  const std::vector<std::byte> bytes = ofd::test::make_outlined_ofd(4, R"(
    <ofd:OutlineElem Title="One"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2"/></ofd:Goto>
    </ofd:Action></ofd:Actions>
      <ofd:OutlineElem Title="One.A"><ofd:Actions><ofd:Action Event="CLICK">
        <ofd:Goto><ofd:Dest Type="XYZ" PageID="4"/></ofd:Goto>
      </ofd:Action></ofd:Actions></ofd:OutlineElem>
    </ofd:OutlineElem>
    <ofd:OutlineElem Title="Two"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="1"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)");
  const ofd::Package package = ofd::Package::open_bytes(ofd::test::copy_bytes(bytes));
  const ofd::doc::Outline outline(package);
  REQUIRE(outline.count() == 3);
  const ofd_outline_info* const one = outline.first();
  REQUIRE(one != nullptr);
  CHECK_EQ(std::string(one->title), std::string("One"));
  CHECK_EQ(one->page_index, 1);
  CHECK_EQ(one->child_count, 1);
  REQUIRE(one->child != nullptr);
  CHECK_EQ(std::string(one->child->title), std::string("One.A"));
  CHECK_EQ(one->child->page_index, 3);
  CHECK(one->child->parent == one);
  REQUIRE(one->next != nullptr);
  CHECK_EQ(std::string(one->next->title), std::string("Two"));
  CHECK(one->next->parent == nullptr);
  CHECK(one->next->next == nullptr);
  CHECK(outline.at(-1) == nullptr);
  CHECK(outline.at(3) == nullptr);
}

TEST(doc_outline_is_empty_when_the_document_has_none) {
  const std::vector<std::byte> bytes =
      ofd::test::make_page_ofd("<ofd:Layer/>");
  const ofd::Package package = ofd::Package::open_bytes(ofd::test::copy_bytes(bytes));
  const ofd::doc::Outline outline(package);
  CHECK_EQ(outline.count(), 0);
  CHECK(outline.first() == nullptr);
  CHECK(outline.at(0) == nullptr);
}
