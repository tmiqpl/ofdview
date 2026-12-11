#include "ofd/seal_artwork.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/package.hpp"
#include "ofd/package_paths.hpp"
#include "ofd/schema/signature.hpp"
#include "ofd/xml.hpp"
#include "ofd/zip.hpp"

namespace ofd {
namespace {

using detail::package_entry_directory;
using detail::resolve_package_entry;

// Archive entry names arrive from XML as absolute-looking paths ("/Doc_0/Signs/...").
std::string_view without_leading_slashes(std::string_view name) {
  const std::size_t first = name.find_first_not_of("/\\");
  return first == std::string_view::npos ? std::string_view{} : name.substr(first);
}

std::uint16_t le16(std::span<const std::byte> bytes, std::size_t at) {
  if (at + 2 > bytes.size()) {
    return 0;
  }
  return static_cast<std::uint16_t>(static_cast<unsigned>(bytes[at]) |
                                    (static_cast<unsigned>(bytes[at + 1]) << 8));
}

std::uint32_t le32(std::span<const std::byte> bytes, std::size_t at) {
  if (at + 4 > bytes.size()) {
    return 0;
  }
  return static_cast<std::uint32_t>(bytes[at]) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

constexpr std::uint32_t kLocalHeaderSignature = 0x04034b50u;
constexpr std::uint32_t kEndOfDirectorySignature = 0x06054b50u;
constexpr std::size_t kEndOfDirectorySize = 22;
constexpr std::size_t kMaxCommentSize = 0xFFFFu;

// The size of the ZIP that starts at `start`, read from the end-of-directory record at its
// end. A signature file's been signed over, so the embedded package is followed by more
// DER: the record is what says where the archive stops.
std::optional<std::size_t> zip_size_at(std::span<const std::byte> bytes, std::size_t start) {
  if (bytes.size() < kEndOfDirectorySize || start > bytes.size() - kEndOfDirectorySize) {
    return std::nullopt;
  }
  const std::size_t lowest =
      bytes.size() > kEndOfDirectorySize + kMaxCommentSize
          ? bytes.size() - kEndOfDirectorySize - kMaxCommentSize
          : std::size_t{0};
  for (std::size_t at = bytes.size() - kEndOfDirectorySize + 1; at-- > lowest;) {
    if (le32(bytes, at) != kEndOfDirectorySignature) {
      continue;
    }
    const std::size_t size = at + kEndOfDirectorySize + le16(bytes, at + 20);
    if (at < start || size > bytes.size()) {
      continue;
    }
    return size - start;
  }
  return std::nullopt;
}

// A signed value is the document's, and the document may be hostile: the search for its seal is
// a scan through whatever bytes it carries. These bounds keep that scan linear. Four signature
// bytes alone are noise in a DER blob, so a candidate is a local header whose own fields and
// entry name are readable, and a signature carries one artwork -- a value that spends itself on
// candidates is refused rather than followed, and no impression is this large.
constexpr std::size_t kMaxSealCandidates = 64;
constexpr std::size_t kMaxImageCandidates = 64;
constexpr std::size_t kMaxArtworkBytes = 8u * 1024u * 1024u;
// A signature may declare as many stamps as it likes; these bound what they can cost. The stamp
// count is what a page can show, and the artwork budget is the document's: every distinct
// impression is held once and shared by the stamps that carry it, so the count and the bytes are
// two independent bounds rather than a product.
constexpr std::size_t kMaxSealStamps = 256;
constexpr std::size_t kMaxSealArtworkBytes = 64u * 1024u * 1024u;

// Whether a complete local header starts at `at`: its fixed 30 bytes are present, the name and
// extra lengths are ones a ZIP writer would write, the name holds no control character, and the
// name itself fits in what is left.
bool looks_like_local_header(std::span<const std::byte> bytes, std::size_t at) {
  if (at + 30 > bytes.size()) {
    return false;
  }
  const std::size_t name_length = le16(bytes, at + 26);
  const std::size_t extra_length = le16(bytes, at + 28);
  if (name_length == 0 || name_length > 255 || extra_length > 4096) {
    return false;
  }
  if (name_length + extra_length > bytes.size() - at - 30) {
    return false;
  }
  for (std::size_t index = 0; index < name_length; ++index) {
    const unsigned char byte = static_cast<unsigned char>(bytes[at + 30 + index]);
    if (byte < 0x20 || byte == 0x7F) {
      return false;
    }
  }
  return true;
}

// The seal's own OFD package, wherever the signature's DER happens to hold it. The seal is
// a ZIP whose first entry is the usual one, so the local header signature is what finds it;
// a candidate only counts when the archive opens and holds an OFD.xml.
std::vector<std::byte> embedded_package(std::span<const std::byte> signed_value) {
  std::size_t candidates = 0;
  for (std::size_t at = 0; at + 4 <= signed_value.size(); ++at) {
    if (le32(signed_value, at) != kLocalHeaderSignature) {
      continue;
    }
    if (!looks_like_local_header(signed_value, at)) {
      continue;
    }
    if (candidates >= kMaxSealCandidates) {
      break;
    }
    ++candidates;
    const std::optional<std::size_t> size = zip_size_at(signed_value, at);
    if (!size || *size > kMaxArtworkBytes) {
      continue;
    }
    const std::span<const std::byte> candidate = signed_value.subspan(at, *size);
    try {
      const ZipArchive archive = ZipArchive::open(candidate);
      if (archive.find("OFD.xml") == nullptr) {
        continue;
      }
    } catch (const ZipError&) {
      continue;
    }
    return std::vector<std::byte>(candidate.begin(), candidate.end());
  }
  return {};
}

// A BMP announces itself with "BM", but those two letters occur in any DER blob by chance, so the
// header around them is checked before the bytes are taken for a picture: a zeroed reserved pair,
// a plausible file size, a known DIB header size and a pixel offset inside the file.
bool looks_like_bmp(std::span<const std::byte> blob, std::size_t at) {
  if (at + 34 > blob.size()) {
    return false;
  }
  const auto byte_at = [&blob](std::size_t index) { return static_cast<unsigned>(blob[index]); };
  if (byte_at(at) != 'B' || byte_at(at + 1) != 'M') {
    return false;
  }
  if (le16(blob, at + 6) != 0 || le16(blob, at + 8) != 0) {
    return false;
  }
  const std::uint32_t file_size = le32(blob, at + 2);
  if (file_size < 34 || file_size > blob.size() - at) {
    return false;
  }
  const std::uint32_t offset = le32(blob, at + 10);
  if (offset < 26 || offset > file_size) {
    return false;
  }
  const std::uint32_t dib = le32(blob, at + 14);
  return dib == 12 || dib == 40 || dib == 52 || dib == 56 || dib == 108 || dib == 124;
}

// The size a picture declares in its own header: the PNG's IHDR, a JPEG's frame header, or a
// bitmap's DIB header.
void read_image_size(std::span<const std::byte> image, int* width, int* height) {
  const auto byte_at = [&image](std::size_t at) {
    return at < image.size() ? static_cast<unsigned>(image[at]) : 0u;
  };
  if (image.size() > 24 && byte_at(0) == 0x89 && byte_at(1) == 'P') {
    const unsigned w = (byte_at(16) << 24) | (byte_at(17) << 16) | (byte_at(18) << 8) | byte_at(19);
    const unsigned h = (byte_at(20) << 24) | (byte_at(21) << 16) | (byte_at(22) << 8) | byte_at(23);
    *width = static_cast<int>(w);
    *height = static_cast<int>(h);
    return;
  }
  // A bitmap's DIB header holds the width and height as 32-bit fields -- 16-bit ones when the
  // header is the old 12-byte core header -- and a top-down bitmap writes its height negative.
  if (image.size() >= 26 && byte_at(0) == 'B' && byte_at(1) == 'M') {
    const unsigned dib = le32(image, 14);
    int w = 0;
    int h = 0;
    if (dib == 12) {
      w = static_cast<int>(le16(image, 18));
      h = static_cast<int>(le16(image, 20));
    } else {
      w = static_cast<int>(le32(image, 18));
      h = static_cast<int>(le32(image, 22));
    }
    if (h < 0) {
      h = -h;
    }
    *width = w;
    *height = h;
    return;
  }
  // A JPEG's frame header (SOF0..SOF15, except the four that are not frame headers) carries the
  // height and width after its two-byte length and one-byte precision.
  for (std::size_t at = 2; at + 9 < image.size(); ++at) {
    if (byte_at(at) != 0xFF) {
      continue;
    }
    const unsigned marker = byte_at(at + 1);
    if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
      *height = static_cast<int>((byte_at(at + 5) << 8) | byte_at(at + 6));
      *width = static_cast<int>((byte_at(at + 7) << 8) | byte_at(at + 8));
      return;
    }
  }
}

// The impression as a picture, when the DER wraps one instead of a package: a PNG bounded by its
// IEND chunk, a JPEG bounded by its end-of-image marker, or a bitmap bounded by the file size its
// own header declares. Anything shorter than a header, or a picture whose size cannot be read, is
// not one.
std::vector<std::byte> embedded_image(std::span<const std::byte> blob, int* width, int* height) {
  static constexpr std::byte kPngSignature[] = {std::byte{0x89}, std::byte{'P'}, std::byte{'N'},
                                                std::byte{'G'}};
  std::size_t candidates = 0;
  for (std::size_t at = 0; at + 8 <= blob.size(); ++at) {
    std::size_t end = 0;
    const bool signature = std::memcmp(blob.data() + at, kPngSignature, sizeof kPngSignature) == 0 ||
                           le16(blob, at) == 0xFFD8 || looks_like_bmp(blob, at);
    if (!signature) {
      continue;
    }
    // The budget is spent before the scan it bounds, so a value made of signatures cannot buy
    // one forward walk per byte.
    if (candidates >= kMaxImageCandidates) {
      break;
    }
    ++candidates;
    // The walk stops where an acceptable picture would end: one longer than the artwork cap is
    // discarded below, so searching past that point could only find what is already refused.
    const std::size_t limit = (std::min)(blob.size(), at + kMaxArtworkBytes + 8);
    if (std::memcmp(blob.data() + at, kPngSignature, sizeof kPngSignature) == 0) {
      // The end chunk is what bounds the picture; the DER's own framing follows it.
      for (std::size_t scan = at; scan + 8 <= limit; ++scan) {
        if (std::memcmp(blob.data() + scan, "IEND", 4) == 0) {
          end = scan + 8;
          break;
        }
      }
    } else if (le16(blob, at) == 0xFFD8) {
      for (std::size_t scan = at + 2; scan + 2 <= limit; ++scan) {
        if (le16(blob, scan) == 0xFFD9) {
          end = scan + 2;
          break;
        }
      }
    } else {
      end = at + le32(blob, at + 2);
    }
    if (end <= at || end - at > kMaxArtworkBytes) {
      continue;
    }
    const std::span<const std::byte> candidate = blob.subspan(at, end - at);
    read_image_size(candidate, width, height);
    if (*width > 0 && *height > 0) {
      return std::vector<std::byte>(candidate.begin(), candidate.end());
    }
  }
  return {};
}

// One signature document: the stamps it declares, each carrying the seal it found.
void append_signature_stamps(const Package& package, std::string_view entry,
                             std::vector<SealStamp>& out, std::size_t& artwork_budget) {
  // The cap is the document's, so this signature's stamps are allowed whatever room the earlier
  // ones left.
  if (out.size() >= kMaxSealStamps) {
    return;
  }
  pugi::xml_document signature;
  try {
    const std::vector<std::byte> bytes = package.read_entry_cached(entry);
    if (!xml::load(signature, bytes, nullptr)) {
      return;
    }
  } catch (const PackageError&) {
    return;
  }
  const pugi::xml_node root = xml::child(signature, xml::kOfdNs, "Signature");
  if (!root) {
    return;
  }
  schema::Signature signature_model;
  try {
    signature_model = schema::parse_signature(root);
  } catch (const schema::SchemaError&) {
    return;
  }

  // A signature without a place to draw contributes no work or artwork budget.
  const bool has_stamp = std::any_of(signature_model.signed_info.stamp_annots.begin(),
                                     signature_model.signed_info.stamp_annots.end(),
                                     [](const schema::StampAnnot& stamp) {
    return !stamp.page_ref.empty() && stamp.boundary.w > 0.0f && stamp.boundary.h > 0.0f;
  });
  if (!has_stamp) return;

  // The artwork is one package -- or one picture -- for the whole signature, shared by every
  // stamp it declares. The signed value is where GB/T 33190 puts it; a generator that keeps the
  // impression in `Seal@BaseLoc` instead is read from there, and whichever entry yields an
  // artwork first answers for the signature. Both names are relative to the signature document
  // that writes them, and a generator may also write them from the package root.
  std::vector<std::byte> seal;
  std::vector<std::byte> image;
  int image_width = 0;
  int image_height = 0;
  std::vector<std::string> sources;
  const std::string signature_dir = package_entry_directory(entry);
  if (!signature_model.signed_value.empty()) {
    sources.push_back(resolve_package_entry(signature_dir, signature_model.signed_value));
  }
  if (signature_model.signed_info.seal_base_loc) {
    const std::string seal_entry =
        resolve_package_entry(signature_dir, *signature_model.signed_info.seal_base_loc);
    if (seal_entry != (sources.empty() ? std::string() : sources.front())) {
      sources.push_back(seal_entry);
    }
  }
  for (const std::string& source : sources) {
    if (artwork_budget == 0 || !seal.empty() || !image.empty()) {
      break;
    }
    try {
      constexpr std::size_t kMaxSignedValueBytes = 16u * 1024 * 1024;
      const auto size = package.entry_size(source);
      if (!size || *size > kMaxSignedValueBytes) continue;
      const std::vector<std::byte> bytes = package.read_entry_cached(source);
      seal = embedded_package(bytes);
      if (seal.empty()) {
        image = embedded_image(bytes, &image_width, &image_height);
      }
    } catch (const PackageError&) {
      continue;
    }
  }

  // One artwork, shared: the blob is made once here and every stamp holds the same pointer. The
  // document's artwork budget is spent once per impression, and an impression it cannot afford is
  // dropped rather than refused: the stamps still report their place, with no artwork.
  const std::size_t artwork_bytes = seal.size() + image.size();
  if (artwork_bytes > artwork_budget) {
    seal.clear();
    image.clear();
  } else {
    artwork_budget -= artwork_bytes;
  }
  std::shared_ptr<const std::vector<std::byte>> package_blob;
  if (!seal.empty()) {
    package_blob = std::make_shared<const std::vector<std::byte>>(std::move(seal));
  }
  std::shared_ptr<const std::vector<std::byte>> image_blob;
  if (!image.empty()) {
    image_blob = std::make_shared<const std::vector<std::byte>>(std::move(image));
  }
  for (const schema::StampAnnot& annot : signature_model.signed_info.stamp_annots) {
    if (out.size() >= kMaxSealStamps) {
      break;
    }
    SealStamp stamp;
    stamp.page_id = annot.page_ref;
    stamp.boundary = annot.boundary;
    stamp.clip = annot.clip;
    if (stamp.page_id.empty() || !(stamp.boundary.w > 0.0f) || !(stamp.boundary.h > 0.0f)) {
      continue;
    }
    stamp.package = package_blob;
    stamp.image = image_blob;
    stamp.image_width = image_width;
    stamp.image_height = image_height;
    out.push_back(std::move(stamp));
  }
}

}  // namespace

std::vector<SealStamp> extract_seal_stamps(const Package& package) {
  std::vector<SealStamp> stamps;
  std::size_t artwork_budget = kMaxSealArtworkBytes;
  const std::string signatures_entry(without_leading_slashes(package.signatures_entry()));
  if (signatures_entry.empty()) {
    return stamps;
  }

  pugi::xml_document signatures;
  try {
    const std::vector<std::byte> bytes = package.read_entry_cached(signatures_entry);
    if (!xml::load(signatures, bytes, nullptr)) {
      return stamps;
    }
  } catch (const PackageError&) {
    return stamps;
  }
  const pugi::xml_node root = xml::child(signatures, xml::kOfdNs, "Signatures");
  if (!root) {
    return stamps;
  }
  schema::Signatures signatures_model;
  try {
    signatures_model = schema::parse_signatures(root);
  } catch (const schema::SchemaError&) {
    return stamps;
  }
  // `Signature@BaseLoc` is relative to the Signatures.xml that declares it, which may itself
  // sit in a subdirectory ("Doc_0/Signs/Signatures.xml" naming "Sign_0/Signature.xml"); an
  // absolute spelling is resolved from the package root, as everywhere else.
  const std::string signatures_dir = package_entry_directory(signatures_entry);
  for (const schema::SignatureEntry& signature : signatures_model.signatures) {
    if (stamps.size() >= kMaxSealStamps) break;
    if (signature.base_loc.empty()) {
      continue;
    }
    append_signature_stamps(package, resolve_package_entry(signatures_dir, signature.base_loc),
                            stamps, artwork_budget);
  }
  return stamps;
}

}  // namespace ofd
