// Tests for the document's outline: the flattened tree `ofd::load_outline` builds, and the two
// functions the C API answers it through. Nothing here creates a window.

#include <cstddef>
#include <string>
#include <vector>

#include "ofd/outline.hpp"
#include "ofd/package.hpp"
#include "ofd_fixture.hpp"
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
