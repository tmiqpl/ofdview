// Guards src/api/ofdview.def: ofdview.dll exports the C API under the names its headers declare,
// and nothing else. A function added to a header and not to the .def is a symbol a host cannot
// link, and one removed from the headers but left in the .def is a link error here -- both are
// found by this case rather than by the first caller.
//
// What the parsed lists cannot say is whether the DLL that got built carries them;
// tests/test_pe_compatibility.cpp reads the same image from the outside, and the demo links what
// the import library offers, which is the check that the decoration on x86 resolves.

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "test_framework.hpp"

#ifndef OFDVIEW_SOURCE_DIR
#error "OFDVIEW_SOURCE_DIR must name the source tree, so the headers and the .def can be read"
#endif

namespace {

namespace stdfs = std::filesystem;

std::string trim(const std::string& text) {
  const std::size_t first = text.find_first_not_of(" \t");
  if (first == std::string::npos) {
    return {};
  }
  const std::size_t last = text.find_last_not_of(" \t");
  return text.substr(first, last - first + 1);
}

std::string read_text(const stdfs::path& file, const char* what) {
  std::ifstream stream(file, std::ios::binary);
  if (!stream) {
    throw std::runtime_error(std::string("cannot open the ") + what + ": " + file.string());
  }
  std::string text{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
  // The sources are checked out with CRLF and committed with LF; the parse below is line-based and
  // neither ending may leave a stray byte in a name.
  text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
  return text;
}

// Every function a public header declares, in order: the identifier after each `OFD_API` marker,
// which only a declaration puts there immediately before the name and its parenthesis.
std::vector<std::string> declared_functions(const stdfs::path& header) {
  const std::string text = read_text(header, "public header");
  std::vector<std::string> names;
  const std::string marker = "OFD_API ";
  for (std::size_t at = text.find(marker); at != std::string::npos;
       at = text.find(marker, at + marker.size())) {
    const std::size_t start = at + marker.size();
    std::size_t end = start;
    while (end < text.size() &&
           ((text[end] >= 'a' && text[end] <= 'z') || (text[end] >= '0' && text[end] <= '9') ||
            text[end] == '_')) {
      ++end;
    }
    if (end > start && end < text.size() && text[end] == '(') {
      names.push_back(text.substr(start, end - start));
    }
  }
  return names;
}

// One `EXPORTS` entry: the name a host imports, and the symbol the entry aliases, which is none --
// the list writes the names as the headers declare them and the linker resolves them. A blank
// line, a `;` comment and the `EXPORTS` keyword are the only lines that carry no entry.
struct Export {
  std::string name;
  std::string target;  // "" when the entry aliases nothing
};

bool is_def_syntax_line(const std::string& trimmed) {
  return trimmed.empty() || trimmed[0] == ';' || trimmed == "EXPORTS";
}

std::vector<Export> def_exports(const stdfs::path& def) {
  const std::string text = read_text(def, "module-definition file");
  std::vector<Export> exports;
  std::size_t at = 0;
  while (at < text.size()) {
    const std::size_t eol = text.find('\n', at);
    const std::string line =
        trim(text.substr(at, eol == std::string::npos ? std::string::npos : eol - at));
    at = eol == std::string::npos ? text.size() : eol + 1;
    if (is_def_syntax_line(line)) {
      continue;
    }
    const std::size_t equals = line.find('=');
    if (equals == std::string::npos) {
      exports.push_back(Export{line, {}});
    } else {
      exports.push_back(Export{trim(line.substr(0, equals)), trim(line.substr(equals + 1))});
    }
  }
  return exports;
}

// The list this build linked. It is one file for both architectures: on x86 the linker finds the
// __stdcall symbol behind an undecorated entry itself (src/api/ofdview.def says how).
stdfs::path def_of_this_build() {
  return stdfs::path(OFDVIEW_SOURCE_DIR) / "src" / "api" / "ofdview.def";
}

std::vector<std::string> all_declared() {
  const stdfs::path root = stdfs::path(OFDVIEW_SOURCE_DIR) / "include" / "ofdview";
  std::vector<std::string> names = declared_functions(root / "ofdview.h");
  for (std::string& name : declared_functions(root / "ofd_doc.h")) {
    names.push_back(std::move(name));
  }
  return names;
}

bool contains(const std::vector<std::string>& names, const std::string& name) {
  for (const std::string& held : names) {
    if (held == name) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST(dll_exports_exactly_the_functions_the_headers_declare) {
  const std::vector<std::string> declared = all_declared();
  const std::vector<Export> exports = def_exports(def_of_this_build());
  REQUIRE(!declared.empty());  // an unreadable header would make every count below vacuous
  REQUIRE(!exports.empty());

  // Every declaration is exported, once: a host that links what the header promises links.
  for (const std::string& name : declared) {
    std::size_t found = 0;
    for (const Export& held : exports) {
      if (held.name == name) {
        ++found;
      }
    }
    CHECK_EQ(found, std::size_t{1});
  }
  // And nothing else is: the parser, the layout pass and the backends stay inside the DLL.
  for (const Export& held : exports) {
    CHECK(contains(declared, held.name));
  }
  CHECK_EQ(exports.size(), declared.size());
}

TEST(dll_export_names_are_undecorated_on_both_architectures) {
  const std::vector<Export> exports = def_exports(def_of_this_build());
  REQUIRE(!exports.empty());
  for (const Export& held : exports) {
    // What a host imports is the name in the header -- never a leading underscore, an `@N` or a
    // mangled C++ name -- so that is what the entry has to say. An entry that aliases a decorated
    // symbol would export a name this rejects, and one that aliases anything else would be a
    // second name for the same function.
    REQUIRE(!held.name.empty());
    CHECK(held.name[0] != '_');
    CHECK(held.name.find('@') == std::string::npos);
    CHECK(held.name.find('?') == std::string::npos);
    CHECK(held.target.empty());
  }
}
