#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#include "ofd/package_paths.hpp"

namespace ofd::detail {

// A whole document is retained in memory. Check the limit and both integer domains before
// allocating or converting the length (especially in a 32-bit process).
inline constexpr std::uint64_t kMaxDocumentBytes = 512ull * 1024 * 1024;

template <class Error>
std::vector<std::byte> read_file_bytes(const std::filesystem::path& path,
                                       std::uint64_t byte_limit = kMaxDocumentBytes) {
  const std::string name = utf8_path(path);
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    throw Error("the document could not be opened: \"" + name + '"');
  }
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  if (size < 0) {
    throw Error("the size of the document could not be determined: \"" + name + '"');
  }
  const auto length = static_cast<std::uint64_t>(size);
  std::vector<std::byte> bytes;
  if (length > byte_limit || length > bytes.max_size() ||
      length > static_cast<std::uint64_t>((std::numeric_limits<std::streamsize>::max)())) {
    throw Error("the document is larger than the supported file size: \"" + name + '"');
  }
  in.seekg(0, std::ios::beg);
  if (!in) {
    throw Error("the document could not be read: \"" + name + '"');
  }
  bytes.resize(static_cast<std::size_t>(length));
  if (!bytes.empty() && !in.read(reinterpret_cast<char*>(bytes.data()),
                                 static_cast<std::streamsize>(length))) {
    throw Error("the document could not be read: \"" + name + '"');
  }
  return bytes;
}

}  // namespace ofd::detail
