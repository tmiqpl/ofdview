// Tests for the outline of the document a control shows: the entries it hands out, the tree they
// link, and the page each one names. The control is created in a message-only window and the
// package is a real file, because ofd_view_open takes a path.

#include "ofdview/ofdview.h"
#include "test_framework.hpp"

TEST(view_header_alone_names_an_outline_entry) {
  // The type belongs to both halves of the API, so the control's header has to name it without
  // the document API's header being included first.
  ofd_outline_info entry{};
  entry.title = "";
  entry.page_index = -1;
  entry.dest_type = OFD_DEST_XYZ;
  CHECK(entry.title != nullptr);
  CHECK_EQ(entry.page_index, -1);
  CHECK(entry.dest_type == OFD_DEST_XYZ);
}
