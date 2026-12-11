#pragma once

// Minimal, dependency-free test harness.
//
// A test is a plain function registered under its own name; run_all() runs every
// case whose name contains the filter substring and returns the failure count as
// the process exit code. A failed assertion is recorded and reported, it never
// aborts the whole run; REQUIRE only skips the rest of the current case.
//
// A case may also say which render backend it needs (TEST_REQUIRES_BACKEND): a run told to skip
// that backend -- `--skip-backend direct2d` -- reports the case as skipped instead of running it,
// and says at the end how many it skipped. That is how the same binary covers both backends.
//
// A case that cannot run on the machine it is on -- a font Windows does not install, a rasteriser
// that drew nothing -- says so with SKIP("why"). It reports [ SKIP ] with the reason, is counted
// apart from the run cases, and is not a failure; the summary names the count.
//
// Header-only on purpose: every test translation unit links the same registry
// instance through Registry::instance(), so adding tests needs no build glue.

#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <type_traits>
#include <vector>

namespace ofd::test {

using TestFn = void (*)();

// The backend a case needs, spelled the way ofd::render::to_string() spells it: one word per
// backend, so a marker and the --skip-backend that answers it cannot disagree. The harness names the
// two itself instead of including the render layer's header, which would put windows.h in every
// test translation unit.
enum class Backend { Direct2D, GdiPlus };

inline const char* backend_name(Backend backend) noexcept {
  return backend == Backend::Direct2D ? "direct2d" : "gdiplus";
}

// Whether `name` is a backend --skip-backend may take.
inline bool is_backend_name(const char* name) noexcept {
  return name != nullptr && (std::strcmp(name, "direct2d") == 0 || std::strcmp(name, "gdiplus") == 0);
}

struct Case {
  const char* name;
  TestFn fn;
  // The backend the case needs, or null for one that runs under any of them.
  const char* backend;
};

// Thrown by REQUIRE so the remainder of the current case is skipped.
class AbortTest {};

// Thrown by SKIP: the case could not run on this machine, which is not the same as passing.
class SkipTest {
 public:
  explicit SkipTest(const char* why) noexcept : why(why) {}
  const char* const why;
};

class Registry {
 public:
  static Registry& instance();

  void add(const char* name, TestFn fn, const char* backend);
  // Runs the cases whose name contains `filter` -- every case when it is null or empty -- except
  // the ones that need `skip_backend`, which are reported and counted as skipped.
  int run_all(const char* filter, const char* skip_backend);

  // How many cases ran, and how many of those that SKIPped could not run here.
  int run_count() const noexcept { return run_count_; }
  int runtime_skips() const noexcept { return runtime_skips_; }

  // A registry a case runs to test the harness itself reports nothing: its output is not the
  // suite's, and a printed [ SKIP ] from it would read as a case of the real run.
  void set_quiet(bool value) noexcept { quiet_ = value; }

  void record_failure(const std::string& message, const char* file, int line);

 private:
  void begin_case();
  void end_case();

  std::vector<Case> cases_;
  int case_failures_ = 0;
  int total_failures_ = 0;
  int run_count_ = 0;
  int skipped_count_ = 0;
  int runtime_skips_ = 0;
  bool quiet_ = false;
};

struct Registrar {
  Registrar(const char* name, TestFn fn, const char* backend) {
    Registry::instance().add(name, fn, backend);
  }
};

inline Registry& Registry::instance() {
  static Registry registry;
  return registry;
}

inline void Registry::add(const char* name, TestFn fn, const char* backend) {
  cases_.push_back(Case{name, fn, backend});
}

inline void Registry::begin_case() { case_failures_ = 0; }

inline void Registry::end_case() { total_failures_ += case_failures_; }

inline void Registry::record_failure(const std::string& message, const char* file, int line) {
  ++case_failures_;
  if (!quiet_) {
    std::printf("  FAIL %s:%d: %s\n", file, line, message.c_str());
  }
}

inline int Registry::run_all(const char* filter, const char* skip_backend) {
  skipped_count_ = 0;
  runtime_skips_ = 0;
  run_count_ = 0;
  total_failures_ = 0;
  int matched_count = 0;
  const bool filter_active = filter != nullptr && filter[0] != '\0';
  for (const Case& test_case : cases_) {
    if (filter_active && std::strstr(test_case.name, filter) == nullptr) {
      continue;
    }
    ++matched_count;
    if (test_case.backend != nullptr && skip_backend != nullptr &&
        std::strcmp(test_case.backend, skip_backend) == 0) {
      ++skipped_count_;
      if (!quiet_) {
        std::printf("[ SKIP ] %s (requires the %s backend)\n", test_case.name, test_case.backend);
      }
      continue;
    }
    begin_case();
    bool skipped = false;
    try {
      test_case.fn();
    } catch (const SkipTest& skip) {
      // The case says why it cannot run here; it is not a failure and not a run either.
      skipped = true;
      ++runtime_skips_;
      if (!quiet_) {
        std::printf("[ SKIP ] %s (%s)\n", test_case.name, skip.why);
      }
    } catch (const AbortTest&) {
      // REQUIRE already recorded the failure.
    } catch (const std::exception& error) {
      record_failure(std::string("unexpected exception: ") + error.what(), "<harness>", 0);
    } catch (...) {
      record_failure("unexpected non-standard exception", "<harness>", 0);
    }
    end_case();
    if (skipped) {
      continue;
    }
    ++run_count_;
    if (!quiet_) {
      if (case_failures_ == 0) {
        std::printf("[  OK  ] %s\n", test_case.name);
      } else {
        std::printf("[ FAIL ] %s (%d failed checks)\n", test_case.name, case_failures_);
      }
    }
  }
  if (!quiet_) {
    std::printf("%d tests, %d failures\n", run_count_, total_failures_);
    if (runtime_skips_ > 0) {
      std::printf(
          "%d tests skipped at runtime: this machine or this backend lacks what they need\n",
          runtime_skips_);
    }
    if (skipped_count_ > 0) {
      std::printf("%d tests skipped: this run is not the %s backend's\n", skipped_count_,
                  skip_backend);
    }
  }
  if (matched_count == 0) {
    if (!quiet_) {
      std::fprintf(stderr, "no tests matched the requested filter\n");
    }
    return 2;
  }
  return total_failures_ == 0 ? 0 : 1;
}

namespace detail {

inline std::string quoted(const char* text) {
  return text != nullptr ? std::string("\"") + text + '"' : std::string("nullptr");
}

// Renders a compared value for CHECK_EQ diagnostics. Types that cannot be
// rendered compactly fall back to a placeholder instead of failing to compile.
template <typename T>
std::string describe(const T& value) {
  using Decayed = std::decay_t<T>;
  if constexpr (std::is_same_v<Decayed, std::string>) {
    return quoted(value.c_str());
  } else if constexpr (std::is_same_v<Decayed, bool>) {
    return value ? "true" : "false";
  } else if constexpr (std::is_convertible_v<const T&, const char*>) {
    return quoted(value);
  } else if constexpr (std::is_integral_v<Decayed>) {
    char buffer[32];
    if constexpr (std::is_signed_v<Decayed>) {
      std::snprintf(buffer, sizeof buffer, "%lld", static_cast<long long>(value));
    } else {
      std::snprintf(buffer, sizeof buffer, "%llu", static_cast<unsigned long long>(value));
    }
    return buffer;
  } else if constexpr (std::is_floating_point_v<Decayed>) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%g", static_cast<double>(value));
    return buffer;
  } else {
    return "<value>";
  }
}

inline void check(bool passed, const char* expression, const char* file, int line) {
  if (!passed) {
    Registry::instance().record_failure(std::string("CHECK failed: ") + expression, file, line);
  }
}

inline void require(bool passed, const char* expression, const char* file, int line) {
  if (!passed) {
    Registry::instance().record_failure(std::string("REQUIRE failed: ") + expression, file, line);
    throw AbortTest{};
  }
}

// True when a compared type is a C string -- a char pointer or an array of char that decays
// to one. Two of those are compared by their text, below.
template <typename T>
inline constexpr bool is_c_string_v =
    std::is_pointer_v<std::decay_t<T>> &&
    std::is_same_v<std::remove_cv_t<std::remove_pointer_t<std::decay_t<T>>>, char>;

// Two C strings compared by their text. The generic template would compare the two addresses,
// which passes when the compiler happened to merge two literals and fails when two buffers hold
// the same text: a false pass is the one a test harness must never report.
inline void check_eq(const char* actual, const char* expected, const char* expression,
                     const char* file, int line) {
  // A null on either side has no text to compare, so identity is what a caller that compares
  // against null means.
  const bool passed = actual == nullptr || expected == nullptr
                          ? actual == expected
                          : std::strcmp(actual, expected) == 0;
  if (!passed) {
    Registry::instance().record_failure(std::string("CHECK_EQ failed: ") + expression +
                                            " (actual: " + quoted(actual) +
                                            ", expected: " + quoted(expected) + ")",
                                        file, line);
  }
}

template <typename Actual, typename Expected>
  requires(!(is_c_string_v<Actual> && is_c_string_v<Expected>))
void check_eq(const Actual& actual, const Expected& expected, const char* expression,
              const char* file, int line) {
  if (!(actual == expected)) {
    Registry::instance().record_failure(std::string("CHECK_EQ failed: ") + expression +
                                            " (actual: " + describe(actual) +
                                            ", expected: " + describe(expected) + ")",
                                        file, line);
  }
}

}  // namespace detail
}  // namespace ofd::test

#define TEST(case_name)                                                              \
  static void case_name();                                                           \
  namespace {                                                                        \
  const ::ofd::test::Registrar ofd_test_registrar_##case_name(#case_name, &case_name, nullptr); \
  }                                                                                  \
  static void case_name()

// A case that asserts something about `backend` -- Direct2D or GdiPlus -- itself, which the
// Backend interface does not expose, so it runs in that backend's own ctest entry and is skipped in
// the other one.
#define TEST_REQUIRES_BACKEND(backend, case_name)                                        \
  static void case_name();                                                               \
  namespace {                                                                            \
  const ::ofd::test::Registrar ofd_test_registrar_##case_name(                             \
      #case_name, &case_name, ::ofd::test::backend_name(::ofd::test::Backend::backend));   \
  }                                                                                      \
  static void case_name()

#define CHECK(expression) \
  ::ofd::test::detail::check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

#define REQUIRE(expression) \
  ::ofd::test::detail::require(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

// The case cannot run on this machine: a font, a codec, a rasteriser the run does not have.
// Reported and counted as a skip, never as a pass.
#define SKIP(why) throw ::ofd::test::SkipTest{why}

#define CHECK_EQ(actual, expected) \
  ::ofd::test::detail::check_eq((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)
