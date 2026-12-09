#pragma once

// Shared test fixtures: byte-view helpers, throw probes and a minimal stored-only
// ZIP writer used by every test that needs an archive.

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/xml.hpp"

namespace ofd::test {

inline std::span<const std::byte> as_bytes(std::string_view s) {
  return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
}

template <std::size_t N>
std::span<const std::byte> as_bytes(const std::uint8_t (&a)[N]) {
  return {reinterpret_cast<const std::byte*>(a), N};
}

// Reinterprets raw bytes as text so CHECK_EQ can compare std::string values.
inline std::string as_string(std::span<const std::byte> bytes) {
  if (bytes.empty()) {
    return {};
  }
  return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

// Copies a byte range into an owned vector, for tests that must corrupt it.
inline std::vector<std::byte> copy_bytes(std::span<const std::byte> bytes) {
  return {bytes.begin(), bytes.end()};
}

// True when `fn` throws exactly Error (or a class derived from it); any other
// exception type counts as a failure rather than being reported as success.
template <typename Error, typename Fn>
bool throws(Fn&& fn) {
  try {
    fn();
  } catch (const Error&) {
    return true;
  } catch (...) {
    return false;
  }
  return false;
}

// Builds a ZIP archive in memory from unsorted, uncompressed ("stored") entries.
// add() appends the local header and payload immediately, finish() appends the
// central directory and the end-of-central-directory record. The writer is a
// test fixture: it produces no ZIP64 records, no extra fields and no compression.
class ZipWriter {
 public:
  void add(std::string name, std::string_view data);

  // Returns the complete archive. Calling finish() twice yields the same bytes.
  std::vector<std::byte> finish();

 private:
  struct Record {
    std::string name;
    std::uint32_t crc32;
    std::uint32_t size;
    std::uint32_t local_offset;
  };

  std::vector<std::byte> local_headers_and_data_;
  std::vector<Record> records_;
};

// Builds a whole OFD package: OFD.xml naming Doc_0/Document.xml, that document with
// `page_count` pages (IDs "1".."page_count") sharing one w_mm x h_mm PageArea, and one
// Doc_0/Pages/Page_<n>/Content.xml per page. Each page content carries the same
// PhysicalBox and an empty Content, which is all a package level test needs.
std::vector<std::byte> make_minimal_ofd(int page_count, float w_mm, float h_mm);

// The same one-page package written in `ns` instead of the 2016 namespace: real packages come
// from OFD 1.0 ("http://www.ofdspec.org") and OFD 1.1 (".../2016") alike, and a viewer has to
// open both. An empty `ns` writes no xmlns declaration at all.
std::vector<std::byte> make_minimal_ofd_in(std::string_view ns);

// One page of w_mm x h_mm whose Content holds `content_children` -- the XML that sits inside
// `ofd:Content` -- so a test that paints a page has something on it to look at. A non-empty
// `public_res` is written to `Doc_0/Res/PublicRes.xml` and declared, so the page can reference the
// fonts, draw parameters and pictures a resource document holds.
std::vector<std::byte> make_page_ofd(std::string_view content_children, float w_mm = 210.0f,
                                     float h_mm = 297.0f, std::string_view public_res = {});

// `page_count` pages with IDs "1".."page_count", each an empty content document, and the outline
// and named destinations the document declares: `outlines_xml` is what goes inside `ofd:Outlines`
// (empty writes the element not at all) and `bookmarks_xml` what goes inside `ofd:Bookmarks`.
// Written in the order Document.xsd declares them, Pages then Outlines then Bookmarks.
std::vector<std::byte> make_outlined_ofd(int page_count, std::string_view outlines_xml,
                                         std::string_view bookmarks_xml = {});

// One page of w_mm x h_mm that references template page "2" as its Background (or `z_order`)
// layer, plus that template page's own content. Document.xml declares the TemplatePage with a
// BaseLoc spelled differently from the archive entry -- "TPLS" against "Tpls" -- which is
// how a real invoice writes it and what the case-insensitive entry lookup has to absorb.
// `z_order` empty leaves the ZOrder attribute out, so the Background default is what applies.
std::vector<std::byte> make_template_ofd(std::string_view page_children,
                                         std::string_view template_children,
                                         std::string_view z_order = "Background",
                                         float w_mm = 210.0f, float h_mm = 140.0f);

// One page that carries a signature stamp, laid out the way GB/T 33190 stores one:
// Signatures.xml names Signature.xml, whose SignedInfo holds a StampAnnot (PageRef "1" and
// `stamp_boundary` in millimetres) and whose SignedValue carries the seal as a whole little
// OFD package embedded as a ZIP inside the signed bytes -- preceded and followed by junk, as
// a real DER blob does. `seal_children` is the XML inside that seal page's `ofd:Content`.
// `with_seal` false writes a SignedValue with no embedded package at all, which is what an
// invoice whose artwork was stripped looks like.
// `relative_paths` writes the signature's BaseLoc and SignedValue the way a converter that
// keeps the whole signing tree one directory deep does -- "Sign_0/Signature.xml" and
// "SignedValue.dat" -- instead of the absolute spellings most packages use.
// `stamp_clip`, when written, is the `StampAnnot@Clip` box: the part of the seal the page is
// allowed to show, in millimetres from the seal's own top-left corner -- how a 骑缝章 shows one
// narrow slice of the same impression on every page of a stack.
// `stamp_count` is how many `StampAnnot` elements the signature declares, all on page "1" and
// covering the same box: the shape a document uses to make a reader that trusts it expensive.
std::vector<std::byte> make_sealed_ofd(std::string_view seal_children,
                                       std::string_view stamp_boundary, bool with_seal = true,
                                       bool relative_paths = false,
                                       std::string_view stamp_clip = {},
                                       std::size_t stamp_count = 1);

// Two signatures on one page: the first declares `first_stamps` stamps over its own seal, the
// second `second_stamps` over a seal padded to about `second_artwork_bytes`. The shape a
// multi-signature document has -- a company seal and a 骑缝章 -- and the one a document-wide bound
// has to keep whole.
std::vector<std::byte> make_two_sealed_ofd(std::size_t first_stamps, std::size_t second_stamps,
                                           std::size_t second_artwork_bytes);

// The same page and stamp, with the impression carried as a picture instead of a package: the
// signed value wraps `picture` in DER junk, and the signature names it with a `Seal` element the
// way iOFD writes its stamps. No `Seal.esl` entry is written, so the signed value is what
// answers. A picture is any format a reader has to recognise by its own header: PNG, JPEG, BMP.
// `page_children` is the XML that goes inside the page's `ofd:Content`, so a test can paint under
// the stamp.
std::vector<std::byte> make_image_sealed_ofd(std::string_view stamp_boundary,
                                             const std::vector<std::byte>& picture,
                                             std::string_view page_children = {});

// Wraps `children` in an `ofd:Res` root, the shape of both a PublicRes and a
// DocumentRes document.
std::string ofd_res_xml(std::string_view children);

// Wraps `children` in an `ofd:Res` root, parses it into `doc` and returns the root
// node; an empty node when the text is not well formed, so a REQUIRE at the call site
// reports it.
pugi::xml_node parse_res_root(pugi::xml_document& doc, std::string_view children);

// Wraps `children` in an `ofd:Page` root whose Area carries a w_mm x h_mm PhysicalBox and
// whose Content holds them, parses it into `doc` and returns the `ofd:Page` node; an empty
// node when the text is not well formed, so a REQUIRE at the call site reports it.
pugi::xml_node parse_page_root(pugi::xml_document& doc, std::string_view children,
                               float w_mm = 210.0f, float h_mm = 297.0f);

// Builds a one-page 210 x 297 mm package whose Document.xml CommonData declares
// PublicRes and/or DocumentRes, and whose archive also holds `files` (entry name ->
// contents) verbatim. Each reference is an entry name relative to the document
// directory ("Res/PublicRes.xml"); an empty one leaves that resource undeclared.
std::vector<std::byte> make_resource_ofd(
    std::string_view public_res, std::string_view document_res,
    std::initializer_list<std::pair<std::string, std::string>> files);

// Same package, with its document at `document_entry` instead of Doc_0/Document.xml, so
// a test can nest the DocRoot as deeply as it likes and watch BaseLoc resolution follow
// the document directory. The resource references stay relative to that directory.
std::vector<std::byte> make_resource_ofd_at(
    std::string_view document_entry, std::string_view public_res,
    std::string_view document_res,
    std::initializer_list<std::pair<std::string, std::string>> files);

// The bytes of a file in %WINDIR%\Fonts, or an empty vector when this machine does not
// have it: a test that wants a real font skips itself rather than fail for the environment.
std::vector<std::byte> read_installed_font(const wchar_t* file_name);

// A TrueType font that is complete except for its `cmap` table -- head, hhea, maxp, hmtx,
// loca, glyf, name, OS/2 and post, with the checksums a real file carries -- which is what an
// embedded subset that lost its character map looks like. No character maps to a glyph, so no
// text can be drawn with it: DirectWrite refuses to load the file at all.
std::vector<std::byte> make_minimal_ttf_without_cmap();

// A subset in the state the hardest documents ship it: no `cmap`, so nothing can map a character,
// and no `name`, so no family can be looked up -- only the glyph indices a document names, aimed at
// the outlines (which is what the tables `glyf`, `loca` and `hmtx` still carry). Glyph 0 is
// `.notdef` and glyph 1 is a filled square, so a run drawn by index has ink to find.
std::vector<std::byte> make_minimal_ttf_without_name();

// The image tests' fixtures, each written by the WIC encoder at test time: a 4 x 4 PNG of
// one opaque red colour, an 8 x 8 JPEG of the same colour, and an 8 x 8 PNG in four 4 x 4
// quadrants -- red, green / blue, and grey at half alpha -- whose four colours a pixel test
// can name by corner. A fixture built by the decoder's own tools cannot accidentally agree
// with a hand-written byte array.
std::vector<std::byte> encode_png_red_4x4();
std::vector<std::byte> encode_jpeg_red_8x8();
std::vector<std::byte> encode_bmp_red_4x4();

// A 4 x 4 24-bit BMP, white except for a red 2 x 2 block in the middle, written by hand so the
// pixels are exactly known: a seal impression's paper is the white it was scanned on, and keying
// it out is only visible against something painted underneath.
std::vector<std::byte> encode_bmp_white_with_a_red_block_4x4();

// A 4 x 4 PNG of opaque white: a picture that carries its own alpha channel, so its pixels are
// deliberate and must not be keyed out the way a scan's paper is.
std::vector<std::byte> encode_png_white_4x4();
std::vector<std::byte> encode_png_quadrants_8x8();
// An 8 x 8 二值图 for `ImageMask`: white on the left four columns, black on the right four, so a
// picture cut by it keeps its left half and loses its right -- the two halves of the quadrant
// fixture, one shown and one hidden.
std::vector<std::byte> encode_png_mask_left_half_8x8();

}  // namespace ofd::test
