#pragma once

// A file a test writes and the test removes. The API calls that take a path need the bytes on
// disk, and two runs of the suite -- ctest's two backend entries, two worktrees of the same repo --
// must not write to the same name: a fixed name let one run open the package another had just
// written, which is the shape of a flake nothing reproduces.

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <process.h>

#include "test_framework.hpp"

namespace ofd::test {

// `tag` only names the family the file belongs to, so a leftover in %TEMP% says where it came from.
class TemporaryFile {
 public:
  TemporaryFile(const std::vector<std::byte>& bytes, const char* tag) {
    static int counter = 0;
    std::error_code error;
    path_ = std::filesystem::temp_directory_path(error) /
            ("ofdview_" + std::string(tag) + "_" + std::to_string(::_getpid()) + "_" +
             std::to_string(++counter) + ".ofd");
    wide_path_ = path_.wstring();
    std::ofstream out(path_, std::ios::binary | std::ios::trunc);
    REQUIRE(static_cast<bool>(out));
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    REQUIRE(static_cast<bool>(out));
  }

  ~TemporaryFile() {
    std::error_code error;
    std::filesystem::remove(path_, error);
  }

  TemporaryFile(const TemporaryFile&) = delete;
  TemporaryFile& operator=(const TemporaryFile&) = delete;

  const wchar_t* path() const noexcept { return wide_path_.c_str(); }
  const std::filesystem::path& path_object() const noexcept { return path_; }

 private:
  std::filesystem::path path_;
  std::wstring wide_path_;
};

}  // namespace ofd::test
