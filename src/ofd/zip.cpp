#include "ofd/zip.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/inflate.hpp"

namespace ofd {
namespace {

constexpr std::uint32_t kLocalHeaderSignature = 0x04034B50;
constexpr std::uint32_t kCentralHeaderSignature = 0x02014B50;
constexpr std::uint32_t kEndOfCentralDirectorySignature = 0x06054B50;

constexpr std::size_t kLocalHeaderSize = 30;
constexpr std::size_t kCentralHeaderSize = 46;
constexpr std::size_t kEndOfCentralDirectorySize = 22;

// The end-of-central-directory record sits in the last 64 KiB plus its own size,
// because the archive comment it announces is itself at most 64 KiB long.
constexpr std::size_t kMaxArchiveComment = 64 * 1024;

// 32- and 16-bit fields saturated to these values announce ZIP64 records instead
// of a real value; this reader has no ZIP64 support, so they are rejected.
constexpr std::uint32_t kZip64Marker32 = 0xFFFFFFFF;
constexpr std::uint16_t kZip64Marker16 = 0xFFFF;

constexpr std::uint16_t kMethodStored = 0;
constexpr std::uint16_t kMethodDeflated = 8;

// Bit 0 of the general purpose flags marks an encrypted payload.
constexpr std::uint16_t kFlagEncrypted = 0x0001;

std::uint16_t read_u16(std::span<const std::byte> bytes, std::size_t offset) {
  return static_cast<std::uint16_t>(std::to_integer<unsigned>(bytes[offset]) |
                                    (std::to_integer<unsigned>(bytes[offset + 1]) << 8));
}

std::uint32_t read_u32(std::span<const std::byte> bytes, std::size_t offset) {
  return static_cast<std::uint32_t>(read_u16(bytes, offset)) |
         (static_cast<std::uint32_t>(read_u16(bytes, offset + 2)) << 16);
}

// Returns the `length` bytes at `offset`, or throws. Every offset and length that
// comes out of the archive passes through here before it is used.
std::span<const std::byte> checked_slice(std::span<const std::byte> bytes, std::uint64_t offset,
                                         std::uint64_t length, std::string_view what) {
  if (offset > bytes.size() || length > bytes.size() - offset) {
    throw ZipError("zip: " + std::string(what) + " runs past the end of the archive");
  }
  return bytes.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(length));
}

std::string quoted(std::string_view name) { return "\"" + std::string(name) + '"'; }

[[noreturn]] void throw_over_limit(std::string_view name, std::uint64_t declared) {
  throw ZipError("zip: entry " + quoted(name) + " declares " + std::to_string(declared) +
                 " bytes, over the " + std::to_string(kInflateMaxOutput) + " byte limit");
}

char ascii_lower(char value) noexcept {
  return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
}

// ASCII folding only: UTF-8 case mapping is out of scope, and the byte-wise
// comparison of the remaining bytes keeps the match deterministic.
bool equals_ignore_ascii_case(std::string_view left, std::string_view right) noexcept {
  if (left.size() != right.size()) {
    return false;
  }
  for (std::size_t index = 0; index < left.size(); ++index) {
    if (ascii_lower(left[index]) != ascii_lower(right[index])) {
      return false;
    }
  }
  return true;
}

// Refuses names that could address anything outside the package directory once
// written to disk: absolute paths, drive letters, backslash separators and "."
// or ".." components. A trailing slash stays legal because ZIP stores directory
// entries that way.
void validate_name(std::string_view name) {
  if (name.empty()) {
    throw ZipError("zip: entry name is empty");
  }
  if (name.find('\0') != std::string_view::npos) {
    throw ZipError("zip: entry " + quoted(name) + " contains a NUL byte");
  }
  if (name.find('\\') != std::string_view::npos) {
    throw ZipError("zip: entry " + quoted(name) + " uses a backslash separator");
  }
  if (name.front() == '/') {
    throw ZipError("zip: entry " + quoted(name) + " is an absolute path");
  }
  if (name.size() >= 2 && name[1] == ':') {
    throw ZipError("zip: entry " + quoted(name) + " starts with a drive letter");
  }

  std::size_t start = 0;
  while (start < name.size()) {
    std::size_t end = name.find('/', start);
    if (end == std::string_view::npos) {
      end = name.size();
    }
    const std::string_view component = name.substr(start, end - start);
    if (component.empty()) {
      throw ZipError("zip: entry " + quoted(name) + " has an empty path component");
    }
    if (component == ".") {
      throw ZipError("zip: entry " + quoted(name) + " contains a current-directory component");
    }
    if (component == "..") {
      throw ZipError("zip: entry " + quoted(name) + " contains a parent-directory component");
    }
    start = end + 1;
  }
}

std::size_t find_end_of_central_directory(std::span<const std::byte> bytes) {
  if (bytes.size() < kEndOfCentralDirectorySize) {
    throw ZipError("zip: file is too small to hold an end-of-central-directory record");
  }
  const std::size_t lowest =
      bytes.size() > kEndOfCentralDirectorySize + kMaxArchiveComment
          ? bytes.size() - kEndOfCentralDirectorySize - kMaxArchiveComment
          : 0;
  for (std::size_t position = bytes.size() - kEndOfCentralDirectorySize + 1;
       position-- > lowest;) {
    if (read_u32(bytes, position) == kEndOfCentralDirectorySignature) {
      return position;
    }
  }
  throw ZipError("zip: no end-of-central-directory record found");
}

std::vector<ZipEntry> parse_central_directory(std::span<const std::byte> bytes) {
  const std::size_t eocd_offset = find_end_of_central_directory(bytes);
  const std::span<const std::byte> eocd = checked_slice(
      bytes, eocd_offset, kEndOfCentralDirectorySize, "end-of-central-directory record");

  const std::uint16_t disk = read_u16(eocd, 4);
  const std::uint16_t directory_disk = read_u16(eocd, 6);
  const std::uint16_t entries_on_disk = read_u16(eocd, 8);
  const std::uint16_t total_entries = read_u16(eocd, 10);
  const std::uint32_t directory_size = read_u32(eocd, 12);
  const std::uint32_t directory_offset = read_u32(eocd, 16);
  const std::uint16_t comment_length = read_u16(eocd, 20);

  if (eocd_offset + kEndOfCentralDirectorySize + comment_length > bytes.size()) {
    throw ZipError("zip: archive comment runs past the end of the archive");
  }
  if (disk != 0 || directory_disk != 0) {
    throw ZipError("zip: multi-disk archives are not supported");
  }
  if (entries_on_disk != total_entries) {
    throw ZipError("zip: entry counts differ between disks");
  }
  if (entries_on_disk == kZip64Marker16 || total_entries == kZip64Marker16 ||
      directory_size == kZip64Marker32 || directory_offset == kZip64Marker32) {
    throw ZipError("zip: ZIP64 archives are not supported");
  }

  // The directory has to lie entirely before the record that announces it, which
  // also keeps it inside the buffer.
  const std::uint64_t directory_end = static_cast<std::uint64_t>(directory_offset) + directory_size;
  if (directory_end > eocd_offset) {
    throw ZipError("zip: central directory is out of bounds");
  }

  std::vector<ZipEntry> entries;
  entries.reserve(total_entries);
  // Bound the declared expanded workload across the archive as well as each entry.
  constexpr std::uint64_t kExpandedBudget = 1024ull * 1024 * 1024;
  std::uint64_t expanded_bytes = 0;
  std::uint64_t offset = directory_offset;
  for (std::uint16_t index = 0; index < total_entries; ++index) {
    if (offset + kCentralHeaderSize > directory_end) {
      throw ZipError("zip: central directory is truncated");
    }
    const std::span<const std::byte> header =
        checked_slice(bytes, offset, kCentralHeaderSize, "central directory header");
    if (read_u32(header, 0) != kCentralHeaderSignature) {
      throw ZipError("zip: bad central directory entry signature");
    }

    const std::uint16_t flags = read_u16(header, 8);
    const std::uint16_t method = read_u16(header, 10);
    const std::uint32_t crc = read_u32(header, 16);
    const std::uint32_t compressed_size = read_u32(header, 20);
    const std::uint32_t uncompressed_size = read_u32(header, 24);
    const std::uint16_t name_length = read_u16(header, 28);
    const std::uint16_t extra_length = read_u16(header, 30);
    const std::uint16_t entry_comment_length = read_u16(header, 32);
    const std::uint32_t local_offset = read_u32(header, 42);

    const std::uint64_t record_size = kCentralHeaderSize + static_cast<std::uint64_t>(name_length) +
                                      extra_length + entry_comment_length;
    if (offset + record_size > directory_end) {
      throw ZipError("zip: central directory entry runs past the end of the directory");
    }

    const std::span<const std::byte> name_bytes =
        checked_slice(bytes, offset + kCentralHeaderSize, name_length, "entry name");
    std::string name(reinterpret_cast<const char*>(name_bytes.data()), name_bytes.size());
    validate_name(name);

    if ((flags & kFlagEncrypted) != 0) {
      throw ZipError("zip: encrypted entry " + quoted(name) + " is not supported");
    }
    if (method != kMethodStored && method != kMethodDeflated) {
      throw ZipError("zip: entry " + quoted(name) + " uses unsupported compression method " +
                     std::to_string(method));
    }
    if (uncompressed_size > kInflateMaxOutput) {
      throw_over_limit(name, uncompressed_size);
    }
    if (uncompressed_size > kExpandedBudget - expanded_bytes) {
      throw ZipError("zip: archive exceeds the expanded data budget");
    }
    expanded_bytes += uncompressed_size;
    // A stored entry carries the bytes verbatim, so the two sizes cannot differ.
    if (method == kMethodStored && compressed_size != uncompressed_size) {
      throw ZipError("zip: stored entry " + quoted(name) +
                     " records different compressed and uncompressed sizes");
    }

    entries.push_back(
        ZipEntry{std::move(name), crc, compressed_size, uncompressed_size, local_offset, method});
    offset += record_size;
  }
  return entries;
}

}  // namespace

ZipArchive ZipArchive::open(std::span<const std::byte> bytes) {
  ZipArchive archive;
  archive.bytes_ = bytes;
  archive.entries_ = parse_central_directory(bytes);
  return archive;
}

const ZipEntry* ZipArchive::find(std::string_view name) const noexcept {
  for (const ZipEntry& entry : entries_) {
    if (equals_ignore_ascii_case(entry.name, name)) {
      return &entry;
    }
  }
  return nullptr;
}

std::vector<std::byte> ZipArchive::extract(const ZipEntry& e) const {
  if (e.method != kMethodStored && e.method != kMethodDeflated) {
    throw ZipError("zip: entry " + quoted(e.name) + " uses unsupported compression method " +
                   std::to_string(e.method));
  }
  if (e.uncompressed_size > kInflateMaxOutput) {
    throw_over_limit(e.name, e.uncompressed_size);
  }

  const std::span<const std::byte> local =
      checked_slice(bytes_, e.local_offset, kLocalHeaderSize, "local file header");
  if (read_u32(local, 0) != kLocalHeaderSignature) {
    throw ZipError("zip: bad local file header signature for entry " + quoted(e.name));
  }
  const std::uint16_t local_method = read_u16(local, 8);
  const std::uint16_t name_length = read_u16(local, 26);
  const std::uint16_t extra_length = read_u16(local, 28);
  if (local_method != e.method) {
    throw ZipError("zip: local header of entry " + quoted(e.name) +
                   " records a different compression method than the central directory");
  }

  const std::span<const std::byte> local_name = checked_slice(
      bytes_, e.local_offset + kLocalHeaderSize, name_length, "local file header name");
  if (std::string_view(reinterpret_cast<const char*>(local_name.data()), local_name.size()) !=
      e.name) {
    throw ZipError("zip: local header name does not match entry " + quoted(e.name));
  }

  const std::uint64_t data_offset =
      e.local_offset + kLocalHeaderSize + name_length + extra_length;
  const std::span<const std::byte> data =
      checked_slice(bytes_, data_offset, e.compressed_size, "entry data");

  std::vector<std::byte> out;
  if (e.method == kMethodStored) {
    if (e.compressed_size != e.uncompressed_size) {
      throw ZipError("zip: stored entry " + quoted(e.name) +
                     " records different compressed and uncompressed sizes");
    }
    out.assign(data.begin(), data.end());
  } else {
    // The caller only ever sees ZipError, so an inflate failure is translated.
    try {
      out = inflate_raw(data, static_cast<std::size_t>(e.uncompressed_size), kInflateMaxOutput);
    } catch (const InflateError& error) {
      throw ZipError("zip: inflating entry " + quoted(e.name) + " failed: " + error.what());
    }
  }

  if (out.size() != e.uncompressed_size) {
    throw ZipError("zip: entry " + quoted(e.name) + " expanded to " + std::to_string(out.size()) +
                   " bytes but declares " + std::to_string(e.uncompressed_size));
  }
  if (ofd::crc32(out) != e.crc32) {
    throw ZipError("zip: crc32 mismatch for entry " + quoted(e.name));
  }
  return out;
}

}  // namespace ofd
