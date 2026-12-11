#include <pugixml.hpp>
#include <zlib.h>

#include <string>

#include "test_framework.hpp"

namespace {

// A registry of its own for the harness's self-test, reachable from a captureless case function.
ofd::test::Registry& failing_probe() {
  static ofd::test::Registry registry;
  return registry;
}

}  // namespace

TEST(core_smoke_ok) { CHECK_EQ(1 + 1, 2); }

TEST(deps_zlib_linked) {
  const char s[] = "123456789";
  CHECK_EQ((unsigned)::crc32(0L, (const Bytef*)s, 9), 0xCBF43926u);
}

TEST(deps_pugixml_linked) {
  pugi::xml_document doc;
  REQUIRE(doc.load_string("<a x='1'/>"));
  CHECK_EQ(doc.child("a").attribute("x").as_int(), 1);
}

TEST(harness_counts_a_runtime_skip_and_does_not_call_it_a_failure) {
  // A case that cannot run on this machine -- a font it does not install, a backend that draws
  // nothing -- used to print a line and still report [ OK ], which made a run look complete when
  // it was not. The tally is the registry's own, so a registry of its own is what checks it.
  ofd::test::Registry probe;
  probe.set_quiet(true);
  probe.add("a_case_that_cannot_run_here", [] { SKIP("this machine lacks what it needs"); },
            nullptr);
  CHECK_EQ(probe.run_all(nullptr, nullptr), 0);
  CHECK_EQ(probe.runtime_skips(), 1);
  CHECK_EQ(probe.run_count(), 0);

  // A failure recorded before the skip is still a failure: the case cannot run *and* something it
  // checked was wrong, and folding the two counters must not hide that. The failure goes through
  // the probe's own record_failure -- CHECK always records into the running registry, which here
  // is the real one -- and the case then SKIPs.
  ofd::test::Registry& failing = failing_probe();
  failing.set_quiet(true);
  failing.add(
      "a_case_that_fails_then_cannot_run",
      [] {
        failing_probe().record_failure("a check that failed before the skip", __FILE__, __LINE__);
        SKIP("it cannot run either");
      },
      nullptr);
  CHECK_EQ(failing.run_all(nullptr, nullptr), 1);
  CHECK_EQ(failing.runtime_skips(), 1);
}

TEST(harness_rejects_a_filter_that_matches_no_cases) {
  ofd::test::Registry probe;
  probe.set_quiet(true);
  probe.add("ordinary_case", [] {}, nullptr);
  CHECK_EQ(probe.run_all("missing", nullptr), 2);
  CHECK_EQ(probe.run_count(), 0);
  CHECK_EQ(probe.run_all("ordinary", nullptr), 0);
  CHECK_EQ(probe.run_count(), 1);
  CHECK_EQ(probe.run_all("ordinary", nullptr), 0);
  CHECK_EQ(probe.run_count(), 1);
}

TEST(harness_compares_c_strings_by_text) {
  // Two separate buffers holding the same text are the same string. Comparing the two pointers
  // instead is how a CHECK_EQ on C strings reports a false failure -- or, when the compiler
  // merged two literals, a false pass.
  char first[] = "same text";
  char second[] = "same text";
  CHECK_EQ(static_cast<const char*>(first), static_cast<const char*>(second));
  CHECK_EQ(static_cast<const char*>(first), "same text");
  // A string with a value can be compared with a C string either way round.
  const std::string owned("same text");
  CHECK_EQ(owned, "same text");
  CHECK_EQ("same text", owned);
}
