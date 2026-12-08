// Tests for the outline of the document a control shows: the entries it hands out, the tree they
// link, and the page each one names. The control is created in a message-only window and the
// package is a real file, because ofd_view_open takes a path.

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "ofd_fixture.hpp"
#include "ofdview/ofdview.h"
#include "test_framework.hpp"
#include "window_host.hpp"

namespace {

using ofd::test::MessageWindow;

// The outline the cases below read: two top-level entries, the first with one child, the child
// saying it starts collapsed. Its three entries name pages of a four-page package, so every
// `page_index` is a page that exists.
constexpr char kOutlines[] = R"(
    <ofd:OutlineElem Title="One"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="2"/></ofd:Goto>
    </ofd:Action></ofd:Actions>
      <ofd:OutlineElem Title="One.A" Expanded="false"><ofd:Actions>
        <ofd:Action Event="CLICK"><ofd:Goto><ofd:Dest Type="XYZ" PageID="4"/></ofd:Goto>
      </ofd:Action></ofd:Actions></ofd:OutlineElem>
    </ofd:OutlineElem>
    <ofd:OutlineElem Title="Two"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="1"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)";

// A package written to a temporary file, because ofd_view_open takes a path: the bytes a test
// builds have to reach the disk. Removed again when the test ends.
class TemporaryPackage {
 public:
  explicit TemporaryPackage(std::vector<std::byte> bytes) {
    static int counter = 0;
    std::error_code error;
    path_ = std::filesystem::temp_directory_path(error) /
            ("ofdview_view_outline_" + std::to_string(::GetCurrentProcessId()) + "_" +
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

// The control, destroyed with the test that made it.
class View {
 public:
  explicit View(HWND parent) {
    static_cast<void>(ofd_view_create(parent, nullptr, &view_));
  }

  ~View() { ofd_view_destroy(view_); }

  View(const View&) = delete;
  View& operator=(const View&) = delete;

  ofd_view* get() const noexcept { return view_; }

 private:
  ofd_view* view_{nullptr};
};

std::string text_of(const char* utf8) { return utf8 != nullptr ? std::string(utf8) : std::string(); }

}  // namespace

TEST(view_outline_is_empty_before_a_document_is_opened) {
  const MessageWindow host;
  const View view(host.get());
  CHECK_EQ(ofd_view_outline_count(view.get()), 0);
  CHECK(ofd_view_outline_first(view.get()) == nullptr);
  CHECK_EQ(std::string(ofd_view_last_error(view.get())), std::string());

  // A handle that is not a control has no outline and nowhere to record why: the answers are the
  // empty ones, not a crash.
  CHECK_EQ(ofd_view_outline_count(nullptr), 0);
  CHECK(ofd_view_outline_first(nullptr) == nullptr);
  CHECK(ofd_view_outline_at(nullptr, 0) == nullptr);
}

TEST(view_outline_reads_the_document_it_opened) {
  const MessageWindow host;
  const View view(host.get());
  const TemporaryPackage package(ofd::test::make_outlined_ofd(4, kOutlines));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  REQUIRE(ofd_view_outline_count(view.get()) == 3);
  const ofd_outline_info* const one = ofd_view_outline_first(view.get());
  REQUIRE(one != nullptr);
  CHECK_EQ(text_of(one->title), std::string("One"));
  CHECK_EQ(one->page_index, 1);
  CHECK_EQ(one->child_count, 1);
  CHECK(one->expanded == 1);
  CHECK(one->parent == nullptr);

  // The child comes next in document order, and the sibling after it: the tree is walked by
  // address, which is what a sidebar does.
  const ofd_outline_info* const child = ofd_view_outline_at(view.get(), 1);
  REQUIRE(child != nullptr);
  CHECK_EQ(text_of(child->title), std::string("One.A"));
  CHECK_EQ(child->page_index, 3);
  CHECK(child->expanded == 0);
  CHECK(child->parent == one);
  CHECK(one->child == child);

  const ofd_outline_info* const two = ofd_view_outline_at(view.get(), 2);
  REQUIRE(two != nullptr);
  CHECK_EQ(text_of(two->title), std::string("Two"));
  CHECK_EQ(two->page_index, 0);
  CHECK(two->parent == nullptr);
  // One's only child has no next sibling; the two entries at the top level are siblings.
  CHECK(child->next == nullptr);
  CHECK(one->next == two);
  CHECK(ofd_view_outline_at(view.get(), 3) == nullptr);
  CHECK_EQ(one->child_count, 1);
}

TEST(view_outline_at_refuses_an_index_that_is_not_an_entry) {
  const MessageWindow host;
  const View view(host.get());
  const TemporaryPackage package(ofd::test::make_outlined_ofd(2, kOutlines));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  // Outside the outline is the caller's mistake, and the control says so in the only channel it
  // has for it. Nothing is returned to read a page from.
  CHECK(ofd_view_outline_at(view.get(), -1) == nullptr);
  CHECK_EQ(std::string(ofd_view_last_error(view.get())), std::string("outline index out of range"));
  CHECK(ofd_view_outline_at(view.get(), 4) == nullptr);
  CHECK_EQ(std::string(ofd_view_last_error(view.get())), std::string("outline index out of range"));
}

TEST(view_outline_first_clears_an_earlier_failure) {
  const MessageWindow host;
  const View view(host.get());
  const TemporaryPackage package(ofd::test::make_outlined_ofd(2, kOutlines));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  REQUIRE(ofd_view_outline_at(view.get(), 99) == nullptr);
  REQUIRE(std::string(ofd_view_last_error(view.get())) == "outline index out of range");

  // Finding the outline is a success, and a success clears the last failure: reading the first
  // entry is how a host starts its walk and is what a reader does after nothing went wrong.
  CHECK(ofd_view_outline_first(view.get()) != nullptr);
  CHECK_EQ(std::string(ofd_view_last_error(view.get())), std::string());
}

TEST(view_outline_survives_going_to_another_page) {
  const MessageWindow host;
  const View view(host.get());
  const TemporaryPackage package(ofd::test::make_outlined_ofd(4, kOutlines));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  const ofd_outline_info* const before = ofd_view_outline_at(view.get(), 2);
  REQUIRE(before != nullptr);
  const std::string title = text_of(before->title);

  REQUIRE(ofd_view_go_to_page(view.get(), 3) == OFD_OK);

  // The outline is the document's, not the page's: a page change moves nothing it holds.
  const ofd_outline_info* const after = ofd_view_outline_at(view.get(), 2);
  CHECK(after == before);
  REQUIRE(after != nullptr);
  CHECK_EQ(text_of(after->title), title);
  CHECK_EQ(after->page_index, 0);
}

TEST(view_outline_is_empty_after_close) {
  const MessageWindow host;
  const View view(host.get());
  const TemporaryPackage package(ofd::test::make_outlined_ofd(2, kOutlines));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  REQUIRE(ofd_view_outline_count(view.get()) == 3);

  ofd_view_close(view.get());

  CHECK_EQ(ofd_view_outline_count(view.get()), 0);
  CHECK(ofd_view_outline_first(view.get()) == nullptr);
}

TEST(view_outline_answers_a_document_with_no_outline) {
  const MessageWindow host;
  const View view(host.get());
  const TemporaryPackage package(ofd::test::make_page_ofd("<ofd:Layer/>"));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  // A document that declares no outline is an outline with nothing in it, not a failure.
  CHECK_EQ(ofd_view_outline_count(view.get()), 0);
  CHECK(ofd_view_outline_first(view.get()) == nullptr);
  CHECK_EQ(std::string(ofd_view_last_error(view.get())), std::string());
}

TEST(view_outline_stays_when_a_later_open_fails) {
  const MessageWindow host;
  const View view(host.get());
  const TemporaryPackage outlined(ofd::test::make_outlined_ofd(4, kOutlines));
  REQUIRE(ofd_view_open(view.get(), outlined.path()) == OFD_OK);
  REQUIRE(ofd_view_outline_count(view.get()) == 3);

  // A file that is not a package leaves the document that is open alone, which is the document
  // the host is still showing -- and so it leaves that document's outline alone too.
  const TemporaryPackage garbage([] {
    const std::string text = "not a package";
    std::vector<std::byte> bytes(text.size());
    std::memcpy(bytes.data(), text.data(), text.size());
    return bytes;
  }());
  CHECK(ofd_view_open(view.get(), garbage.path()) != OFD_OK);
  CHECK_EQ(ofd_view_outline_count(view.get()), 3);
  const ofd_outline_info* const first = ofd_view_outline_first(view.get());
  REQUIRE(first != nullptr);
  CHECK_EQ(text_of(first->title), std::string("One"));
}

TEST(view_outline_keeps_an_entry_whose_page_is_unknown) {
  // The page an entry names is not always a page of this document. The heading is still part of
  // the outline -- a sidebar shows it and activating it jumps nowhere -- and `page_index` is -1.
  const MessageWindow host;
  const View view(host.get());
  const TemporaryPackage package(ofd::test::make_outlined_ofd(2, R"(
    <ofd:OutlineElem Title="Gone"><ofd:Actions><ofd:Action Event="CLICK">
      <ofd:Goto><ofd:Dest Type="XYZ" PageID="99"/></ofd:Goto>
    </ofd:Action></ofd:Actions></ofd:OutlineElem>)"));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  REQUIRE(ofd_view_outline_count(view.get()) == 1);
  const ofd_outline_info* const gone = ofd_view_outline_first(view.get());
  REQUIRE(gone != nullptr);
  CHECK_EQ(text_of(gone->title), std::string("Gone"));
  CHECK_EQ(gone->page_index, -1);
}

TEST(view_outline_replaces_the_previous_documents) {
  const MessageWindow host;
  const View view(host.get());
  const TemporaryPackage outlined(ofd::test::make_outlined_ofd(4, kOutlines));
  const TemporaryPackage plain(ofd::test::make_page_ofd("<ofd:Layer/>"));
  REQUIRE(ofd_view_open(view.get(), outlined.path()) == OFD_OK);
  REQUIRE(ofd_view_outline_count(view.get()) == 3);

  REQUIRE(ofd_view_open(view.get(), plain.path()) == OFD_OK);

  // The outline is the new document's: the old one's nodes are gone with the package they were
  // read from.
  CHECK_EQ(ofd_view_outline_count(view.get()), 0);
  CHECK(ofd_view_outline_first(view.get()) == nullptr);
}
