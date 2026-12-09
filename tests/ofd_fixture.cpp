#include "ofd_fixture.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// windows.h's min/max macros would break std::numeric_limits::max below.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/inflate.hpp"

namespace ofd::test {
namespace {

// Field values pinned by the ZIP format, kept as named constants so the byte
// layout below reads like the record table.
constexpr std::uint32_t kLocalHeaderSignature = 0x04034B50;
constexpr std::uint32_t kCentralHeaderSignature = 0x02014B50;
constexpr std::uint32_t kEndOfCentralDirectorySignature = 0x06054B50;
constexpr std::uint16_t kVersionNeeded = 20;  // 2.0: stored/deflated, no ZIP64
constexpr std::uint16_t kMethodStored = 0;
constexpr std::uint16_t kFlagsNone = 0;
constexpr std::uint16_t kDosTime = 0;
constexpr std::uint16_t kDosDate = 0;

void append_u16(std::vector<std::byte>& out, std::uint16_t value) {
  out.push_back(static_cast<std::byte>(value & 0xFFu));
  out.push_back(static_cast<std::byte>(value >> 8));
}

void append_u32(std::vector<std::byte>& out, std::uint32_t value) {
  append_u16(out, static_cast<std::uint16_t>(value & 0xFFFFu));
  append_u16(out, static_cast<std::uint16_t>(value >> 16));
}

void append_bytes(std::vector<std::byte>& out, std::span<const std::byte> bytes) {
  out.insert(out.end(), bytes.begin(), bytes.end());
}

std::uint32_t to_u32(std::size_t size, const char* what) {
  if (size > std::numeric_limits<std::uint32_t>::max()) {
    throw std::length_error(std::string("test ZipWriter: ") + what + " does not fit a ZIP32 field");
  }
  return static_cast<std::uint32_t>(size);
}

}  // namespace
void ZipWriter::add(std::string name, std::string_view data) {
  if (name.empty()) {
    throw std::invalid_argument("test ZipWriter: entry name must not be empty");
  }
  const std::uint32_t local_offset = to_u32(local_headers_and_data_.size(), "archive offset");
  const std::uint32_t size = to_u32(data.size(), "entry size");
  const std::uint32_t text_offset = to_u32(name.size(), "entry name");

  const std::span<const std::byte> payload = as_bytes(data);
  append_u32(local_headers_and_data_, kLocalHeaderSignature);
  append_u16(local_headers_and_data_, kVersionNeeded);
  append_u16(local_headers_and_data_, kFlagsNone);
  append_u16(local_headers_and_data_, kMethodStored);
  append_u16(local_headers_and_data_, kDosTime);
  append_u16(local_headers_and_data_, kDosDate);
  append_u32(local_headers_and_data_, ofd::crc32(payload));
  append_u32(local_headers_and_data_, size);
  append_u32(local_headers_and_data_, size);
  append_u16(local_headers_and_data_, static_cast<std::uint16_t>(text_offset));
  append_u16(local_headers_and_data_, 0);  // extra field length
  append_bytes(local_headers_and_data_, as_bytes(name));
  append_bytes(local_headers_and_data_, payload);

  records_.push_back(Record{std::move(name), ofd::crc32(payload), size, local_offset});
}

std::vector<std::byte> ZipWriter::finish() {
  std::vector<std::byte> out = local_headers_and_data_;
  const std::uint32_t central_offset = to_u32(out.size(), "central directory offset");

  for (const Record& record : records_) {
    append_u32(out, kCentralHeaderSignature);
    append_u16(out, kVersionNeeded);  // version made by
    append_u16(out, kVersionNeeded);  // version needed
    append_u16(out, kFlagsNone);
    append_u16(out, kMethodStored);
    append_u16(out, kDosTime);
    append_u16(out, kDosDate);
    append_u32(out, record.crc32);
    append_u32(out, record.size);
    append_u32(out, record.size);
    append_u16(out, static_cast<std::uint16_t>(record.name.size()));
    append_u16(out, 0);  // extra field length
    append_u16(out, 0);  // comment length
    append_u16(out, 0);  // disk number start
    append_u16(out, 0);  // internal attributes
    append_u32(out, 0);  // external attributes
    append_u32(out, record.local_offset);
    append_bytes(out, as_bytes(record.name));
  }

  const std::uint32_t central_size = to_u32(out.size() - central_offset, "central directory size");
  const std::uint16_t count = static_cast<std::uint16_t>(records_.size());
  append_u32(out, kEndOfCentralDirectorySignature);
  append_u16(out, 0);  // this disk number
  append_u16(out, 0);  // disk with the central directory
  append_u16(out, count);
  append_u16(out, count);
  append_u32(out, central_size);
  append_u32(out, central_offset);
  append_u16(out, 0);  // archive comment length
  return out;
}

namespace {

// Page sizes are written as the shortest decimal that round-trips, so the package
// layer reads back exactly the value the test passed in.
std::string format_real(float value) {
  char buffer[32];
  std::snprintf(buffer, sizeof buffer, "%g", static_cast<double>(value));
  return buffer;
}

constexpr std::string_view kOfdNsDeclaration = "xmlns:ofd=\"http://www.ofdspec.org/2016\"";
constexpr std::string_view kXmlDeclaration = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";

}  // namespace

std::vector<std::byte> make_minimal_ofd(int page_count, float w_mm, float h_mm) {
  if (page_count < 0) {
    throw std::invalid_argument("test make_minimal_ofd: page_count must not be negative");
  }
  const std::string box = "0 0 " + format_real(w_mm) + " " + format_real(h_mm);

  ZipWriter writer;
  writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " +
                             std::string(kOfdNsDeclaration) +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody><ofd:DocInfo>"
                             "<ofd:DocID>minimal</ofd:DocID></ofd:DocInfo>"
                             "<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot>"
                             "</ofd:DocBody></ofd:OFD>");

  std::string document = std::string(kXmlDeclaration) + "<ofd:Document " +
                         std::string(kOfdNsDeclaration) +
                         "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>" + box +
                         "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>";
  for (int page = 0; page < page_count; ++page) {
    document += "<ofd:Page ID=\"" + std::to_string(page + 1) + "\" BaseLoc=\"Pages/Page_" +
                std::to_string(page) + "/Content.xml\"/>";
  }
  document += "</ofd:Pages></ofd:Document>";
  writer.add("Doc_0/Document.xml", document);

  for (int page = 0; page < page_count; ++page) {
    writer.add("Doc_0/Pages/Page_" + std::to_string(page) + "/Content.xml",
               std::string(kXmlDeclaration) + "<ofd:Page " +
                   std::string(kOfdNsDeclaration) +
                   "><ofd:Area><ofd:PhysicalBox>" + box +
                   "</ofd:PhysicalBox></ofd:Area><ofd:Content/></ofd:Page>");
  }
  return writer.finish();
}

std::vector<std::byte> make_minimal_ofd_in(std::string_view ns) {
  const std::string declaration =
      ns.empty() ? std::string() : "xmlns:ofd=\"" + std::string(ns) + "\"";
  ZipWriter writer;
  writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " + declaration +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody>"
                             "<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot>"
                             "</ofd:DocBody></ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             std::string(kXmlDeclaration) + "<ofd:Document " + declaration +
                 "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 140"
                 "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>"
                 "<ofd:Page ID=\"7\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                 "</ofd:Pages></ofd:Document>");
  writer.add("Doc_0/Pages/Page_0/Content.xml",
             std::string(kXmlDeclaration) + "<ofd:Page " + declaration +
                 "><ofd:Area><ofd:PhysicalBox>0 0 210 140</ofd:PhysicalBox></ofd:Area>"
                 "<ofd:Content><ofd:Layer><ofd:PathObject Boundary=\"1 1 10 10\" "
                 "LineWidth=\"1\" Fill=\"true\" FillColor=\"#FF0000\" "
                 "Data=\"M 0 0 L 10 0 L 10 10 Z\"/>"
                 "</ofd:Layer></ofd:Content></ofd:Page>");
  return writer.finish();
}

std::vector<std::byte> make_page_ofd(std::string_view content_children, float w_mm,
                                     float h_mm, std::string_view public_res) {
  const std::string box = "0 0 " + format_real(w_mm) + " " + format_real(h_mm);
  const std::string resource_reference =
      public_res.empty()
          ? std::string()
          : "<ofd:PublicRes BaseLoc=\"Res\">PublicRes.xml</ofd:PublicRes>";

  ZipWriter writer;
  writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " +
                             std::string(kOfdNsDeclaration) +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody><ofd:DocRoot>"
                             "Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             std::string(kXmlDeclaration) + "<ofd:Document " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>" + box +
                 "</ofd:PhysicalBox></ofd:PageArea>" + resource_reference +
                 "</ofd:CommonData><ofd:Pages>"
                 "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                 "</ofd:Pages></ofd:Document>");
  writer.add("Doc_0/Pages/Page_0/Content.xml",
             std::string(kXmlDeclaration) + "<ofd:Page " +
                 std::string(kOfdNsDeclaration) + "><ofd:Area><ofd:PhysicalBox>" + box +
                 "</ofd:PhysicalBox></ofd:Area><ofd:Content>" +
                 std::string(content_children) + "</ofd:Content></ofd:Page>");
  if (!public_res.empty()) {
    writer.add("Doc_0/Res/PublicRes.xml", std::string(public_res));
  }
  return writer.finish();
}

std::vector<std::byte> make_outlined_ofd(int page_count, std::string_view outlines_xml,
                                         std::string_view bookmarks_xml) {
  const std::string namespace_declaration(kOfdNsDeclaration);
  const std::string declaration(kXmlDeclaration);
  const std::string box = "0 0 " + format_real(210.0f) + " " + format_real(297.0f);

  std::string pages;
  for (int page = 0; page < page_count; ++page) {
    const std::string index = std::to_string(page);
    const std::string id = std::to_string(page + 1);
    pages += "<ofd:Page ID=\"" + id + "\" BaseLoc=\"Pages/Page_" + index +
             "/Content.xml\"/>";
  }
  const std::string outlines = outlines_xml.empty()
                                   ? std::string()
                                   : "<ofd:Outlines>" + std::string(outlines_xml) +
                                         "</ofd:Outlines>";
  const std::string bookmarks = bookmarks_xml.empty()
                                    ? std::string()
                                    : "<ofd:Bookmarks>" + std::string(bookmarks_xml) +
                                          "</ofd:Bookmarks>";

  ZipWriter writer;
  writer.add("OFD.xml", declaration + "<ofd:OFD " + namespace_declaration +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody><ofd:DocRoot>"
                             "Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             declaration + "<ofd:Document " + namespace_declaration +
                 "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>" + box +
                 "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>" + pages +
                 "</ofd:Pages>" + outlines + bookmarks + "</ofd:Document>");
  for (int page = 0; page < page_count; ++page) {
    const std::string index = std::to_string(page);
    const std::string entry = "Doc_0/Pages/Page_" + index + "/Content.xml";
    writer.add(entry, declaration + "<ofd:Page " + namespace_declaration +
                           "><ofd:Content></ofd:Content></ofd:Page>");
  }
  return writer.finish();
}

std::vector<std::byte> make_template_ofd(std::string_view page_children,
                                         std::string_view template_children,
                                         std::string_view z_order, float w_mm, float h_mm) {
  const std::string box = "0 0 " + format_real(w_mm) + " " + format_real(h_mm);
  const std::string z_order_attribute =
      z_order.empty() ? std::string() : " ZOrder=\"" + std::string(z_order) + "\"";

  ZipWriter writer;
  writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " +
                             std::string(kOfdNsDeclaration) +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody><ofd:DocRoot>"
                             "Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             std::string(kXmlDeclaration) + "<ofd:Document " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:CommonData>"
                 "<ofd:TemplatePage ID=\"2\" BaseLoc=\"TPLS/Tpl_0/Content.xml\"/>"
                 "<ofd:PageArea><ofd:PhysicalBox>" +
                 box +
                 "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>"
                 "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                 "</ofd:Pages></ofd:Document>");
  writer.add("Doc_0/Pages/Page_0/Content.xml",
             std::string(kXmlDeclaration) + "<ofd:Page " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:Area><ofd:PhysicalBox>" + box +
                 "</ofd:PhysicalBox></ofd:Area>"
                 "<ofd:Template TemplateID=\"2\"" +
                 z_order_attribute +
                 "/><ofd:Content>" + std::string(page_children) +
                 "</ofd:Content></ofd:Page>");
  // The archive spells the directory "Tpls", the BaseLoc "TPLS".
  writer.add("Doc_0/Tpls/Tpl_0/Content.xml",
             std::string(kXmlDeclaration) + "<ofd:Page " +
                 std::string(kOfdNsDeclaration) + "><ofd:Content>" +
                 std::string(template_children) + "</ofd:Content></ofd:Page>");
  return writer.finish();
}

std::vector<std::byte> make_sealed_ofd(std::string_view seal_children,
                                       std::string_view stamp_boundary, bool with_seal,
                                       bool relative_paths, std::string_view stamp_clip,
                                       std::size_t stamp_count) {
  // The seal impression: a 30 x 20 mm page of its own, the size a StampAnnot usually covers.
  const std::string seal_box = "0 0 30 20";
  ZipWriter seal_writer;
  seal_writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " +
                                 std::string(kOfdNsDeclaration) +
                                 " Version=\"1.0\"><ofd:DocBody><ofd:DocRoot>"
                                 "Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>");
  seal_writer.add("Doc_0/Document.xml",
                  std::string(kXmlDeclaration) + "<ofd:Document " +
                      std::string(kOfdNsDeclaration) +
                      "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>" + seal_box +
                      "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>"
                      "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                      "</ofd:Pages></ofd:Document>");
  seal_writer.add("Doc_0/Pages/Page_0/Content.xml",
                  std::string(kXmlDeclaration) + "<ofd:Page " +
                      std::string(kOfdNsDeclaration) +
                      "><ofd:Area><ofd:PhysicalBox>" + seal_box +
                      "</ofd:PhysicalBox></ofd:Area><ofd:Content>" +
                      std::string(seal_children) + "</ofd:Content></ofd:Page>");
  const std::vector<std::byte> seal = seal_writer.finish();

  // Every stamp the signature declares, all on one page and over one box.
  std::string stamp_annots;
  for (std::size_t index = 0; index < (stamp_count == 0 ? 1 : stamp_count); ++index) {
    stamp_annots += "<ofd:StampAnnot ID=\"" + std::to_string(index + 1) + "\" PageRef=\"1\" Boundary=\"" +
                    std::string(stamp_boundary) + "\"" +
                    (stamp_clip.empty() ? std::string()
                                        : " Clip=\"" + std::string(stamp_clip) + "\"") +
                    "/>";
  }

  // The signed value wraps the package: a DER blob's framing before it and its signature
  // bytes after it, neither of which may stop the archive from being found.
  std::string signed_value = "\x30\x82\x10\x00test-signature-blob";
  if (with_seal) {
    signed_value.append(reinterpret_cast<const char*>(seal.data()), seal.size());
  }
  signed_value.append("\x00\x01trailing-signature-bytes");

  ZipWriter writer;
  writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " +
                             std::string(kOfdNsDeclaration) +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody>"
                             "<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot>"
                             "<ofd:Signatures>Doc_0/Signs/Signatures.xml</ofd:Signatures>"
                             "</ofd:DocBody></ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             std::string(kXmlDeclaration) + "<ofd:Document " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 140"
                 "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>"
                 "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                 "</ofd:Pages></ofd:Document>");
  writer.add("Doc_0/Pages/Page_0/Content.xml",
             std::string(kXmlDeclaration) + "<ofd:Page " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:Area><ofd:PhysicalBox>0 0 210 140</ofd:PhysicalBox></ofd:Area>"
                 "<ofd:Content/></ofd:Page>");
  writer.add("Doc_0/Signs/Signatures.xml",
             std::string(kXmlDeclaration) + "<ofd:Signatures " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:MaxSignId>1</ofd:MaxSignId>"
                 "<ofd:Signature ID=\"1\" BaseLoc=\"" +
                 std::string(relative_paths ? "Sign_0/Signature.xml"
                                            : "/Doc_0/Signs/Sign_0/Signature.xml") +
                 "\"/></ofd:Signatures>");
  writer.add("Doc_0/Signs/Sign_0/Signature.xml",
             std::string(kXmlDeclaration) + "<ofd:Signature " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:SignedInfo>" + stamp_annots + "</ofd:SignedInfo>"
                 "<ofd:SignedValue>" +
                 std::string(relative_paths ? "SignedValue.dat"
                                            : "/Doc_0/Signs/Sign_0/SignedValue.dat") +
                 "</ofd:SignedValue></ofd:Signature>");
  writer.add("Doc_0/Signs/Sign_0/SignedValue.dat", signed_value);
  return writer.finish();
}

std::vector<std::byte> make_two_sealed_ofd(std::size_t first_stamps, std::size_t second_stamps,
                                           std::size_t second_artwork_bytes) {
  const std::string seal_box = "0 0 30 20";
  const char* const red_square =
      "<ofd:Layer><ofd:PathObject Boundary=\"1 1 28 18\" LineWidth=\"1\">"
      "<ofd:FillColor Value=\"255 0 0\" ColorSpace=\"5\"/>"
      "<ofd:AbbreviatedData>M 0 0 L 28 0 L 28 18 L 0 18 Z</ofd:AbbreviatedData>"
      "</ofd:PathObject></ofd:Layer>";
  // A seal of its own, padded past `padding` bytes when the case needs a large impression.
  const auto seal_package = [&](std::size_t padding) {
    ZipWriter seal_writer;
    seal_writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " +
                                 std::string(kOfdNsDeclaration) +
                                 " Version=\"1.0\"><ofd:DocBody><ofd:DocRoot>"
                                 "Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>");
    seal_writer.add("Doc_0/Document.xml",
                    std::string(kXmlDeclaration) + "<ofd:Document " +
                        std::string(kOfdNsDeclaration) +
                        "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>" + seal_box +
                        "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>"
                        "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                        "</ofd:Pages></ofd:Document>");
    seal_writer.add("Doc_0/Pages/Page_0/Content.xml",
                    std::string(kXmlDeclaration) + "<ofd:Page " +
                        std::string(kOfdNsDeclaration) +
                        "><ofd:Area><ofd:PhysicalBox>" + seal_box +
                        "</ofd:PhysicalBox></ofd:Area><ofd:Content>" + red_square +
                        "</ofd:Content></ofd:Page>");
    if (padding > 0) {
      seal_writer.add("Padding.bin", std::string(padding, 'x'));
    }
    return seal_writer.finish();
  };
  const auto signed_value = [](const std::vector<std::byte>& seal) {
    std::string value = "\x30\x82\x10\x00test-signature-blob";
    value.append(reinterpret_cast<const char*>(seal.data()), seal.size());
    value.append("\x00\x01trailing-signature-bytes");
    return value;
  };
  const auto signature_xml = [](std::size_t stamps) {
    std::string annots;
    for (std::size_t index = 0; index < stamps; ++index) {
      annots += "<ofd:StampAnnot ID=\"" + std::to_string(index + 1) +
                "\" PageRef=\"1\" Boundary=\"90 8 30 20\"/>";
    }
    return std::string(kXmlDeclaration) + "<ofd:Signature " +
           std::string(kOfdNsDeclaration) + "><ofd:SignedInfo>" + annots +
           "</ofd:SignedInfo><ofd:SignedValue>SignedValue.dat</ofd:SignedValue>"
           "</ofd:Signature>";
  };

  ZipWriter writer;
  writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " +
                             std::string(kOfdNsDeclaration) +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody>"
                             "<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot>"
                             "<ofd:Signatures>Doc_0/Signs/Signatures.xml</ofd:Signatures>"
                             "</ofd:DocBody></ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             std::string(kXmlDeclaration) + "<ofd:Document " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 140"
                 "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>"
                 "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                 "</ofd:Pages></ofd:Document>");
  writer.add("Doc_0/Pages/Page_0/Content.xml",
             std::string(kXmlDeclaration) + "<ofd:Page " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:Area><ofd:PhysicalBox>0 0 210 140</ofd:PhysicalBox></ofd:Area>"
                 "<ofd:Content/></ofd:Page>");
  writer.add("Doc_0/Signs/Signatures.xml",
             std::string(kXmlDeclaration) + "<ofd:Signatures " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:MaxSignId>2</ofd:MaxSignId>"
                 "<ofd:Signature ID=\"1\" BaseLoc=\"Sign_0/Signature.xml\"/>"
                 "<ofd:Signature ID=\"2\" BaseLoc=\"Sign_1/Signature.xml\"/>"
                 "</ofd:Signatures>");
  writer.add("Doc_0/Signs/Sign_0/Signature.xml", signature_xml(first_stamps));
  writer.add("Doc_0/Signs/Sign_0/SignedValue.dat", signed_value(seal_package(0)));
  writer.add("Doc_0/Signs/Sign_1/Signature.xml", signature_xml(second_stamps));
  writer.add("Doc_0/Signs/Sign_1/SignedValue.dat",
             signed_value(seal_package(second_artwork_bytes)));
  return writer.finish();
}

std::vector<std::byte> make_image_sealed_ofd(std::string_view stamp_boundary,
                                             const std::vector<std::byte>& picture,
                                             std::string_view page_children) {
  // The signed value is a DER blob whose payload is the stamp itself, as iOFD writes it: the
  // picture, not a package.
  std::string signed_value = "\x30\x82\x10\x00test-signature-blob";
  signed_value.append(reinterpret_cast<const char*>(picture.data()), picture.size());
  signed_value.append("\x00\x01trailing-signature-bytes");

  ZipWriter writer;
  writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " +
                             std::string(kOfdNsDeclaration) +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody>"
                             "<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot>"
                             "<ofd:Signatures>Doc_0/Signs/Signatures.xml</ofd:Signatures>"
                             "</ofd:DocBody></ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             std::string(kXmlDeclaration) + "<ofd:Document " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 140"
                 "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>"
                 "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                 "</ofd:Pages></ofd:Document>");
  writer.add("Doc_0/Pages/Page_0/Content.xml",
             std::string(kXmlDeclaration) + "<ofd:Page " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:Area><ofd:PhysicalBox>0 0 210 140</ofd:PhysicalBox></ofd:Area>"
                 "<ofd:Content><ofd:Layer ID=\"1\">" +
                 std::string(page_children) + "</ofd:Layer></ofd:Content></ofd:Page>");
  writer.add("Doc_0/Signs/Signatures.xml",
             std::string(kXmlDeclaration) + "<ofd:Signatures " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:MaxSignId>1</ofd:MaxSignId>"
                 "<ofd:Signature ID=\"1\" "
                 "BaseLoc=\"/Doc_0/Signs/Sign_0/Signature.xml\"/></ofd:Signatures>");
  writer.add("Doc_0/Signs/Sign_0/Signature.xml",
             std::string(kXmlDeclaration) + "<ofd:Signature " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:SignedInfo><ofd:StampAnnot ID=\"1\" PageRef=\"1\" Boundary=\"" +
                 std::string(stamp_boundary) +
                 "\"/><ofd:Seal><ofd:BaseLoc>/Doc_0/Signs/Sign_0/Seal.esl</ofd:BaseLoc>"
                 "</ofd:Seal></ofd:SignedInfo>"
                 "<ofd:SignedValue>/Doc_0/Signs/Sign_0/SignedValue.dat</ofd:SignedValue>"
                 "</ofd:Signature>");
  writer.add("Doc_0/Signs/Sign_0/SignedValue.dat", signed_value);
  return writer.finish();
}

std::string ofd_res_xml(std::string_view children) {
  return std::string(kXmlDeclaration) + "<ofd:Res " + std::string(kOfdNsDeclaration) + ">" +
         std::string(children) + "</ofd:Res>";
}
pugi::xml_node parse_res_root(pugi::xml_document& doc, std::string_view children) {
  const std::string text = ofd_res_xml(children);
  if (!ofd::xml::load(doc, as_bytes(text), nullptr)) {
    return pugi::xml_node();
  }
  return ofd::xml::child(doc, ofd::xml::kOfdNs, "Res");
}

pugi::xml_node parse_page_root(pugi::xml_document& doc, std::string_view children, float w_mm,
                               float h_mm) {
  const std::string text =
      std::string(kXmlDeclaration) + "<ofd:Page " + std::string(kOfdNsDeclaration) +
      "><ofd:Area><ofd:PhysicalBox>0 0 " + format_real(w_mm) + " " + format_real(h_mm) +
      "</ofd:PhysicalBox></ofd:Area><ofd:Content>" + std::string(children) +
      "</ofd:Content></ofd:Page>";
  if (!ofd::xml::load(doc, as_bytes(text), nullptr)) {
    return pugi::xml_node();
  }
  return ofd::xml::child(doc, ofd::xml::kOfdNs, "Page");
}

namespace {

// One CommonData resource reference: "Res/PublicRes.xml" becomes
// `<ofd:PublicRes BaseLoc="Res">PublicRes.xml</ofd:PublicRes>`, and an entry sitting
// directly in the document directory gets no BaseLoc.
std::string res_reference(std::string_view element, std::string_view entry) {
  if (entry.empty()) {
    return std::string();
  }
  const std::size_t slash = entry.rfind('/');
  std::string reference = "<ofd:" + std::string(element);
  if (slash != std::string_view::npos) {
    reference += " BaseLoc=\"" + std::string(entry.substr(0, slash)) + "\"";
  }
  const std::size_t name_offset = slash == std::string_view::npos ? 0 : slash + 1;
  reference += ">" + std::string(entry.substr(name_offset)) + "</ofd:" + std::string(element) +
               ">";
  return reference;
}

}  // namespace

std::vector<std::byte> make_resource_ofd(
    std::string_view public_res, std::string_view document_res,
    std::initializer_list<std::pair<std::string, std::string>> files) {
  return make_resource_ofd_at("Doc_0/Document.xml", public_res, document_res, files);
}

std::vector<std::byte> make_resource_ofd_at(
    std::string_view document_entry, std::string_view public_res,
    std::string_view document_res,
    std::initializer_list<std::pair<std::string, std::string>> files) {
  ZipWriter writer;
  writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " +
                             std::string(kOfdNsDeclaration) +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody>"
                             "<ofd:DocRoot>" +
                             std::string(document_entry) +
                             "</ofd:DocRoot></ofd:DocBody></ofd:OFD>");

  writer.add(std::string(document_entry),
             std::string(kXmlDeclaration) + "<ofd:Document " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 297"
                 "</ofd:PhysicalBox></ofd:PageArea>" +
                 res_reference("PublicRes", public_res) +
                 res_reference("DocumentRes", document_res) +
                 "</ofd:CommonData><ofd:Pages>"
                 "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                 "</ofd:Pages></ofd:Document>");

  // The page content sits under the document's own directory, exactly like a resource.
  const std::size_t slash = document_entry.rfind('/');
  const std::string doc_dir = slash == std::string_view::npos
                                  ? std::string()
                                  : std::string(document_entry.substr(0, slash + 1));
  writer.add(doc_dir + "Pages/Page_0/Content.xml", std::string(kXmlDeclaration) +
                                                       "<ofd:Page " +
                                                       std::string(kOfdNsDeclaration) + "/>");

  for (const std::pair<std::string, std::string>& file : files) {
    writer.add(file.first, file.second);
  }
  return writer.finish();
}

namespace {

// TrueType tables are big-endian, and every field below is written field by field rather than
// memcpy'd, so the fixture reads like the format it is imitating.
void append_be16(std::vector<std::byte>& out, std::uint16_t value) {
  out.push_back(static_cast<std::byte>(value >> 8));
  out.push_back(static_cast<std::byte>(value & 0xFFu));
}

void append_be32(std::vector<std::byte>& out, std::uint32_t value) {
  append_be16(out, static_cast<std::uint16_t>(value >> 16));
  append_be16(out, static_cast<std::uint16_t>(value & 0xFFFFu));
}

void pad_to_four(std::vector<std::byte>& out) {
  while (out.size() % 4 != 0) {
    out.push_back(std::byte{0});
  }
}

// The sum of a table's bytes read as big-endian 32-bit words, zero-padded at the end -- the
// value a TrueType table directory records for it.
std::uint32_t table_checksum(const std::vector<std::byte>& bytes) {
  std::uint32_t sum = 0;
  for (std::size_t offset = 0; offset < bytes.size(); offset += 4) {
    std::uint32_t word = 0;
    for (std::size_t byte = 0; byte < 4; ++byte) {
      word <<= 8;
      if (offset + byte < bytes.size()) {
        word |= std::to_integer<std::uint32_t>(bytes[offset + byte]);
      }
    }
    sum += word;
  }
  return sum;
}

struct TtfTable {
  std::string tag;
  std::vector<std::byte> bytes;
};

void append_utf16_be(std::vector<std::byte>& out, std::wstring_view text) {
  for (const wchar_t character : text) {
    append_be16(out, static_cast<std::uint16_t>(character));
  }
}

// A `name` table holding one family and one subfamily spelling, so the font reports a family
// name to the font collection the way an installed font does.
std::vector<std::byte> name_table(std::wstring_view family, std::wstring_view style) {
  constexpr std::uint16_t kRecords = 2;
  constexpr std::uint16_t kPlatformWindows = 3;
  constexpr std::uint16_t kEncodingUnicodeBmp = 1;
  constexpr std::uint16_t kLanguageUsEnglish = 0x0409;
  constexpr std::uint16_t kNameFamily = 1;
  constexpr std::uint16_t kNameSubfamily = 2;

  std::vector<std::byte> table;
  append_be16(table, 0);  // format
  append_be16(table, kRecords);
  append_be16(table, static_cast<std::uint16_t>(6 + 12 * kRecords));  // string offset

  const std::uint16_t family_bytes = static_cast<std::uint16_t>(family.size() * 2);
  const std::uint16_t style_bytes = static_cast<std::uint16_t>(style.size() * 2);
  append_be16(table, kPlatformWindows);
  append_be16(table, kEncodingUnicodeBmp);
  append_be16(table, kLanguageUsEnglish);
  append_be16(table, kNameFamily);
  append_be16(table, family_bytes);
  append_be16(table, 0);

  append_be16(table, kPlatformWindows);
  append_be16(table, kEncodingUnicodeBmp);
  append_be16(table, kLanguageUsEnglish);
  append_be16(table, kNameSubfamily);
  append_be16(table, style_bytes);
  append_be16(table, family_bytes);

  append_utf16_be(table, family);
  append_utf16_be(table, style);
  return table;
}

}  // namespace

std::vector<std::byte> read_installed_font(const wchar_t* file_name) {
  wchar_t directory[MAX_PATH]{};
  const UINT length = ::GetWindowsDirectoryW(directory, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return {};
  }
  std::wstring path(directory, length);
  path += L"\\Fonts\\";
  path += file_name;

  // std::ifstream takes a wide path on Windows, so a font name outside the ANSI code page
  // still opens.
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return {};
  }
  const std::vector<char> bytes{std::istreambuf_iterator<char>(file),
                                std::istreambuf_iterator<char>()};
  return {reinterpret_cast<const std::byte*>(bytes.data()),
          reinterpret_cast<const std::byte*>(bytes.data()) + bytes.size()};
}

namespace {

// The subset both fixtures are made of. `named` writes the `name` table, and the `OS/2` and `post`
// tables that go with a font a text engine is meant to use; `boxed` gives the file a second glyph --
// a filled square -- so a run drawn by glyph index has ink at index 1. Neither writes a `cmap`.
std::vector<std::byte> minimal_subset(bool named, bool boxed) {
  std::vector<TtfTable> tables;

  // head: the font-wide geometry and the magic number every parser checks first.
  std::vector<std::byte> head;
  append_be32(head, 0x00010000);  // version
  append_be32(head, 0x00010000);  // fontRevision
  append_be32(head, 0);           // checkSumAdjustment
  append_be32(head, 0x5F0F3CF5);  // magicNumber
  append_be16(head, 0x000B);      // flags
  append_be16(head, 1000);        // unitsPerEm
  append_be32(head, 0);           // created (high)
  append_be32(head, 0);           // created (low)
  append_be32(head, 0);           // modified (high)
  append_be32(head, 0);           // modified (low)
  // The bounding box the font declares: the square when there is one, and empty otherwise. A font
  // that says it covers nothing is one a rasteriser is free to draw nothing from.
  append_be16(head, 0);                   // xMin
  append_be16(head, 0);                   // yMin
  append_be16(head, boxed ? 500 : 0);     // xMax
  append_be16(head, boxed ? 500 : 0);     // yMax
  append_be16(head, 0);           // macStyle
  append_be16(head, 8);           // lowestRecPPEM
  append_be16(head, 2);           // fontDirectionHint
  append_be16(head, 0);           // indexToLocFormat: short offsets
  append_be16(head, 0);           // glyphDataFormat
  tables.push_back(TtfTable{"head", std::move(head)});

  // hhea: the horizontal metrics header, one advance width for the one glyph.
  std::vector<std::byte> hhea;
  append_be32(hhea, 0x00010000);  // version
  append_be16(hhea, 800);         // ascender
  append_be16(hhea, 0xFF38);      // descender, -200 in font design units
  append_be16(hhea, 0);           // lineGap
  append_be16(hhea, 600);         // advanceWidthMax
  append_be16(hhea, 0);           // minLeftSideBearing
  append_be16(hhea, 0);           // minRightSideBearing
  append_be16(hhea, boxed ? 500 : 0);  // xMaxExtent
  append_be16(hhea, 1);           // caretSlopeRise
  append_be16(hhea, 0);           // caretSlopeRun
  append_be16(hhea, 0);           // caretOffset
  for (int reserved = 0; reserved < 4; ++reserved) {
    append_be16(hhea, 0);
  }
  append_be16(hhea, 0);            // metricDataFormat
  append_be16(hhea, boxed ? 2 : 1);  // numberOfHMetrics
  tables.push_back(TtfTable{"hhea", std::move(hhea)});

  // maxp 1.0: .notdef, and one more glyph when a run needs something to draw. The maximums are the
  // glyphs' own: a font whose `maxp` promises zero points is one a rasteriser sizes its buffers from,
  // and the square has four points in one contour.
  std::vector<std::byte> maxp;
  append_be32(maxp, 0x00010000);     // version 1.0
  append_be16(maxp, boxed ? 2 : 1);  // numGlyphs
  append_be16(maxp, boxed ? 4 : 0);  // maxPoints
  append_be16(maxp, boxed ? 1 : 0);  // maxContours
  append_be16(maxp, boxed ? 0 : 0);  // maxCompositePoints
  append_be16(maxp, boxed ? 0 : 0);  // maxCompositeContours
  append_be16(maxp, boxed ? 2 : 0);  // maxZones: the twilight zone and the glyph zone
  for (int field = 0; field < 8; ++field) {
    append_be16(maxp, 0);
  }
  tables.push_back(TtfTable{"maxp", std::move(maxp)});

  // hmtx: one longHorMetric for .notdef, and a second one for the square.
  std::vector<std::byte> hmtx;
  append_be16(hmtx, 600);  // advanceWidth of .notdef
  append_be16(hmtx, 0);    // its leftSideBearing
  if (boxed) {
    append_be16(hmtx, 500);  // advanceWidth of the square
    append_be16(hmtx, 0);    // its leftSideBearing
  }
  tables.push_back(TtfTable{"hmtx", std::move(hmtx)});

  // glyf: .notdef with no contours at all, then -- when one is wanted -- a square from (0, 0) to
  // (500, 500) in design units, four on-curve points and two-byte deltas so nothing is compressed.
  std::vector<std::byte> glyf;
  append_be16(glyf, 0);  // numberOfContours
  append_be16(glyf, 0);  // xMin
  append_be16(glyf, 0);  // yMin
  append_be16(glyf, 0);  // xMax
  append_be16(glyf, 0);  // yMax
  const std::size_t box_start = (glyf.size() + 1) / 2;
  if (boxed) {
    append_be16(glyf, 1);    // numberOfContours
    append_be16(glyf, 0);    // xMin
    append_be16(glyf, 0);    // yMin
    append_be16(glyf, 500);  // xMax
    append_be16(glyf, 500);  // yMax
    append_be16(glyf, 3);    // endPtsOfContours: the four points end at 3
    append_be16(glyf, 0);    // instructionLength
    for (int point = 0; point < 4; ++point) {
      glyf.push_back(std::byte{0x01});  // on-curve, two-byte deltas
    }
    append_be16(glyf, 0);      // x: 0
    append_be16(glyf, 500);    // x: 500
    append_be16(glyf, 0);      // x: 0
    append_be16(glyf, 0xFE0C);  // x: -500
    append_be16(glyf, 0);      // y: 0
    append_be16(glyf, 0);      // y: 0
    append_be16(glyf, 500);    // y: 500
    append_be16(glyf, 0);      // y: 0
  }
  const std::size_t box_end = glyf.size();
  tables.push_back(TtfTable{"glyf", std::move(glyf)});

  // loca: short offsets, in two-byte units, for .notdef and for the square when there is one.
  std::vector<std::byte> loca;
  append_be16(loca, 0);  // .notdef starts here
  append_be16(loca, static_cast<std::uint16_t>(box_start));  // and the square starts here
  if (boxed) {
    append_be16(loca, static_cast<std::uint16_t>(box_end / 2));
  }
  tables.push_back(TtfTable{"loca", std::move(loca)});

  if (named) {
    tables.push_back(TtfTable{"name", name_table(L"Test Sans", L"Regular")});
  }

  // OS/2 version 0: weight, metrics and the unicode ranges a text engine reads before it
  // will treat the file as a usable font.
  std::vector<std::byte> os2;
  append_be16(os2, 0);    // version
  append_be16(os2, 600);  // xAvgCharWidth
  append_be16(os2, 400);  // usWeightClass
  append_be16(os2, 5);    // usWidthClass
  append_be16(os2, 0);    // fsType
  // The ten subscript/superscript/strikeout metrics, signed values that nothing here uses.
  for (int field = 0; field < 10; ++field) {
    append_be16(os2, 0);
  }
  append_be16(os2, 0);  // sFamilyClass
  for (int panose = 0; panose < 10; ++panose) {
    os2.push_back(std::byte{0});
  }
  for (int range = 0; range < 4; ++range) {
    append_be32(os2, 0);
  }
  for (int vendor = 0; vendor < 4; ++vendor) {
    os2.push_back(std::byte{0});
  }
  append_be16(os2, 0x0040);  // fsSelection: regular
  append_be16(os2, 0x0020);  // usFirstCharIndex
  append_be16(os2, 0x0020);  // usLastCharIndex
  append_be16(os2, 800);     // sTypoAscender
  append_be16(os2, 0xFF38);  // sTypoDescender
  append_be16(os2, 0);       // sTypoLineGap
  append_be16(os2, 800);     // usWinAscent
  append_be16(os2, 200);     // usWinDescent
  if (named) {
    tables.push_back(TtfTable{"OS/2", std::move(os2)});
  }

  // post version 3.0: no glyph names, only the three metrics every font carries.
  std::vector<std::byte> post;
  append_be32(post, 0x00030000);
  append_be32(post, 0);  // italicAngle
  append_be16(post, 0);  // underlinePosition
  append_be16(post, 0);  // underlineThickness
  append_be32(post, 0);  // isFixedPitch
  for (int field = 0; field < 4; ++field) {
    append_be32(post, 0);
  }
  if (named) {
    tables.push_back(TtfTable{"post", std::move(post)});
  }


  // The table directory is sorted by tag, and each record points at the table's padded offset.
  std::sort(tables.begin(), tables.end(),
            [](const TtfTable& a, const TtfTable& b) { return a.tag < b.tag; });

  const std::uint16_t count = static_cast<std::uint16_t>(tables.size());
  std::uint16_t entry_selector = 0;
  while (static_cast<std::uint16_t>(2u << entry_selector) <= count) {
    ++entry_selector;
  }
  const std::uint16_t search_range = static_cast<std::uint16_t>((1u << entry_selector) * 16u);
  const std::uint16_t range_shift = static_cast<std::uint16_t>(count * 16u - search_range);

  std::vector<std::byte> font;
  append_be32(font, 0x00010000);  // sfntVersion: TrueType outlines
  append_be16(font, count);
  append_be16(font, search_range);
  append_be16(font, entry_selector);
  append_be16(font, range_shift);

  // A record is sixteen bytes -- tag, checksum, offset, length -- after the twelve-byte header.
  std::uint32_t offset = static_cast<std::uint32_t>(12 + 16 * tables.size());
  for (const TtfTable& table : tables) {
    for (const char character : table.tag) {
      font.push_back(static_cast<std::byte>(character));
    }
    append_be32(font, table_checksum(table.bytes));
    append_be32(font, offset);
    append_be32(font, static_cast<std::uint32_t>(table.bytes.size()));
    offset += static_cast<std::uint32_t>((table.bytes.size() + 3) & ~std::size_t{3});
  }
  std::vector<std::uint32_t> offsets;
  for (const TtfTable& table : tables) {
    offsets.push_back(static_cast<std::uint32_t>(font.size()));
    font.insert(font.end(), table.bytes.begin(), table.bytes.end());
    pad_to_four(font);
  }

  // head's checkSumAdjustment is the value that makes the whole file sum to 0xB1B0AFBA, so it
  // can only be written once every byte is in place.
  std::uint32_t adjustment = 0xB1B0AFBAu - table_checksum(font);
  for (std::size_t i = 0; i < tables.size(); ++i) {
    if (tables[i].tag == "head") {
      for (std::size_t byte = 0; byte < 4; ++byte) {
        font[offsets[i] + 8 + byte] =
            static_cast<std::byte>((adjustment >> (24 - 8 * byte)) & 0xFFu);
      }
    }
  }
  return font;
}

}  // namespace

std::vector<std::byte> make_minimal_ttf_without_cmap() {
  // Everything a text engine reads before it will treat the file as a font, and deliberately
  // no `cmap`: a font with no character map cannot map a character, which is the state an
  // embedded subset lands in when the tool that made it dropped the table.
  return minimal_subset(/*named=*/true, /*boxed=*/false);
}

std::vector<std::byte> make_minimal_ttf_without_name() {
  // The same subset with its `name` gone and one glyph that draws: the state a protected document
  // ships, where the only way in is the glyph index the document wrote.
  return minimal_subset(/*named=*/false, /*boxed=*/true);
}

namespace {

// WIC and the imaging formats need COM. The renderer initialises it for its own use, but a
// test may encode a fixture before it ever creates a device, so this is done here too; a
// second call in the same apartment is harmless.
void initialise_com_once() {
  struct Once {
    Once() {
      static_cast<void>(
          ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
    }
  };
  static Once once;
}

void check_wic(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    char code[16];
    std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
    throw std::runtime_error(std::string("test image encoder: ") + what +
                             " failed (HRESULT " + code + ')');
  }
}

// One image of `width` x `height` pixels, written by the WIC encoder for `container` and
// returned as the encoded file. `samples` holds four bytes per pixel, in the blue, green,
// red, alpha order WIC stores them; the alpha byte is left out of a container that has no
// alpha channel (JPEG). The image tests decode the result again, so the fixture and the
// decoder never share hand-written bytes that could be wrong in the same way twice.
std::vector<std::byte> encode_image(REFGUID container, UINT width, UINT height,
                                    std::span<const std::uint8_t> samples) {
  if (samples.size() != static_cast<std::size_t>(width) * height * 4u) {
    throw std::invalid_argument("test image encoder: one BGRA sample per pixel is required");
  }

  initialise_com_once();
  Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
  check_wic(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(factory.GetAddressOf())),
            "CoCreateInstance(CLSID_WICImagingFactory)");

  // An HGlobal-backed stream keeps the encoded file in memory, where a test can read it
  // back without a temporary file.
  Microsoft::WRL::ComPtr<IStream> stream;
  check_wic(::CreateStreamOnHGlobal(nullptr, TRUE, stream.GetAddressOf()),
            "CreateStreamOnHGlobal");

  Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
  check_wic(factory->CreateEncoder(container, nullptr, encoder.GetAddressOf()),
            "IWICImagingFactory::CreateEncoder");
  check_wic(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache),
            "IWICBitmapEncoder::Initialize");

  Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
  Microsoft::WRL::ComPtr<IPropertyBag2> options;
  check_wic(encoder->CreateNewFrame(frame.GetAddressOf(), options.GetAddressOf()),
            "IWICBitmapEncoder::CreateNewFrame");
  check_wic(frame->Initialize(options.Get()), "IWICBitmapFrameEncode::Initialize");
  check_wic(frame->SetSize(width, height), "IWICBitmapFrameEncode::SetSize");

  // JPEG has no alpha channel and takes BGR; PNG takes BGRA. The encoder is allowed to
  // pick a different format than the one asked for, and then the pixels below would be
  // the wrong layout, so anything else is an error rather than a silent bad fixture.
  WICPixelFormatGUID format = IsEqualGUID(container, GUID_ContainerFormatJpeg)
                                  ? GUID_WICPixelFormat24bppBGR
                                  : GUID_WICPixelFormat32bppBGRA;
  check_wic(frame->SetPixelFormat(&format), "IWICBitmapFrameEncode::SetPixelFormat");
  const bool has_alpha = static_cast<bool>(IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA));
  if (!has_alpha && !IsEqualGUID(format, GUID_WICPixelFormat24bppBGR)) {
    throw std::runtime_error("test image encoder: the encoder picked an unexpected format");
  }

  const std::size_t channels = has_alpha ? 4u : 3u;
  const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  std::vector<BYTE> pixels(count * channels, 0);
  for (std::size_t index = 0; index < count; ++index) {
    for (std::size_t channel = 0; channel < channels; ++channel) {
      pixels[index * channels + channel] = samples[index * 4 + channel];
    }
  }
  check_wic(frame->WritePixels(height, static_cast<UINT>(width * channels),
                               static_cast<UINT>(pixels.size()), pixels.data()),
            "IWICBitmapFrameEncode::WritePixels");
  check_wic(frame->Commit(), "IWICBitmapFrameEncode::Commit");
  check_wic(encoder->Commit(), "IWICBitmapEncoder::Commit");

  STATSTG stat{};
  check_wic(stream->Stat(&stat, STATFLAG_NONAME), "IStream::Stat");
  LARGE_INTEGER start{};
  check_wic(stream->Seek(start, STREAM_SEEK_SET, nullptr), "IStream::Seek");
  std::vector<std::byte> bytes(static_cast<std::size_t>(stat.cbSize.QuadPart));
  ULONG read = 0;
  check_wic(stream->Read(bytes.data(), static_cast<ULONG>(bytes.size()), &read),
            "IStream::Read");
  bytes.resize(read);
  return bytes;
}

// One opaque colour, one BGRA sample per pixel.
std::vector<std::uint8_t> flat_samples(UINT width, UINT height, std::uint8_t blue,
                                      std::uint8_t green, std::uint8_t red) {
  std::vector<std::uint8_t> samples(
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u, 0);
  for (std::size_t index = 0; index < samples.size(); index += 4) {
    samples[index + 0] = blue;
    samples[index + 1] = green;
    samples[index + 2] = red;
    samples[index + 3] = 0xFF;
  }
  return samples;
}

// Four 4 x 4 quadrants in an 8 x 8 picture: red top left, green top right, blue bottom
// left, and grey at half alpha bottom right. A test can then name a corner of the picture
// and see which corner of the page it reached, and the half transparent quadrant makes the
// premultiplied alpha conversion visible in a single pixel value.
std::vector<std::uint8_t> quadrant_samples() {
  // Indexed as [row][column] of the 2 x 2 quadrants, blue, green, red, alpha per pixel.
  static constexpr std::uint8_t kQuadrants[2][2][4] = {
      {{0, 0, 255, 255}, {0, 255, 0, 255}},
      {{255, 0, 0, 255}, {128, 128, 128, 128}},
  };
  std::vector<std::uint8_t> samples(8u * 8u * 4u, 0);
  for (std::size_t y = 0; y < 8; ++y) {
    for (std::size_t x = 0; x < 8; ++x) {
      const std::uint8_t* const quadrant = kQuadrants[y / 4][x / 4];
      for (std::size_t channel = 0; channel < 4; ++channel) {
        samples[(y * 8 + x) * 4 + channel] = quadrant[channel];
      }
    }
  }
  return samples;
}

}  // namespace

std::vector<std::byte> encode_png_red_4x4() {
  return encode_image(GUID_ContainerFormatPng, 4, 4, flat_samples(4, 4, 0, 0, 255));
}

std::vector<std::byte> encode_jpeg_red_8x8() {
  return encode_image(GUID_ContainerFormatJpeg, 8, 8, flat_samples(8, 8, 0, 0, 255));
}

std::vector<std::byte> encode_bmp_red_4x4() {
  return encode_image(GUID_ContainerFormatBmp, 4, 4, flat_samples(4, 4, 0, 0, 255));
}

std::vector<std::byte> encode_png_white_4x4() {
  return encode_image(GUID_ContainerFormatPng, 4, 4, flat_samples(4, 4, 255, 255, 255));
}

std::vector<std::byte> encode_bmp_white_with_a_red_block_4x4() {
  // A 24-bit BMP: file header, BITMAPINFOHEADER, then rows bottom-up, three bytes per pixel, each
  // row padded to a multiple of four. 4 x 3 is already a multiple of four, so there is no padding.
  constexpr int kWidth = 4;
  constexpr int kHeight = 4;
  constexpr std::size_t kPixelBytes = 14u + 40u + static_cast<std::size_t>(kWidth) * kHeight * 3u;
  const auto le = [](std::vector<std::byte>& out, std::uint32_t value, int bytes) {
    for (int index = 0; index < bytes; ++index) {
      out.push_back(static_cast<std::byte>((value >> (8 * index)) & 0xFFu));
    }
  };
  std::vector<std::byte> bmp;
  bmp.push_back(std::byte{'B'});
  bmp.push_back(std::byte{'M'});
  le(bmp, static_cast<std::uint32_t>(kPixelBytes), 4);  // file size
  le(bmp, 0, 2);                                        // reserved
  le(bmp, 0, 2);
  le(bmp, 54, 4);  // pixel data offset
  le(bmp, 40, 4);  // BITMAPINFOHEADER size
  le(bmp, static_cast<std::uint32_t>(kWidth), 4);
  le(bmp, static_cast<std::uint32_t>(kHeight), 4);  // positive: rows run bottom-up
  le(bmp, 1, 2);                                    // planes
  le(bmp, 24, 2);                                   // bits per pixel
  le(bmp, 0, 4);                                    // BI_RGB
  le(bmp, static_cast<std::uint32_t>(kWidth * kHeight * 3), 4);
  le(bmp, 2835, 4);  // pixels per metre, 72 DPI
  le(bmp, 2835, 4);
  le(bmp, 0, 4);
  le(bmp, 0, 4);
  for (int row = kHeight - 1; row >= 0; --row) {
    for (int column = 0; column < kWidth; ++column) {
      const bool red = (column == 1 || column == 2) && (row == 1 || row == 2);
      const std::uint8_t ink = red ? 0u : 255u;
      bmp.push_back(std::byte{ink});   // blue
      bmp.push_back(std::byte{ink});   // green
      bmp.push_back(std::byte{0xFF});  // red
    }
  }
  return bmp;
}

std::vector<std::byte> encode_png_quadrants_8x8() {
  return encode_image(GUID_ContainerFormatPng, 8, 8, quadrant_samples());
}

std::vector<std::byte> encode_png_mask_left_half_8x8() {
  // A 二值图 is black and white and nothing else: the left four columns keep the picture, the
  // right four hide it.
  std::vector<std::uint8_t> samples(8u * 8u * 4u, 0);
  for (std::size_t y = 0; y < 8; ++y) {
    for (std::size_t x = 0; x < 8; ++x) {
      const std::uint8_t value = x < 4 ? 0xFF : 0x00;
      for (std::size_t channel = 0; channel < 3; ++channel) {
        samples[(y * 8 + x) * 4 + channel] = value;
      }
      samples[(y * 8 + x) * 4 + 3] = 0xFF;
    }
  }
  return encode_image(GUID_ContainerFormatPng, 8, 8, samples);
}

}  // namespace ofd::test
