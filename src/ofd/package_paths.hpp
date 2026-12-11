#pragma once

// Path arithmetic on package-relative entry names, shared by the package layer (which
// resolves page and resource BaseLocs) and the resource layer (which resolves
// Font@BaseLoc against its Res file's directory). Kept in one place so separator and
// leading-'/' handling cannot drift between the two. It also holds the one conversion of a
// filesystem path to the text an error message carries, for the same reason: one spelling of
// it, in UTF-8.

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace ofd::detail {

// `path` as the UTF-8 text an error message can carry. std::filesystem::path::string() converts
// through the host's ANSI code page instead, which throws for a name that is not in it -- and
// the message about a file that could not be opened is no place to throw.
inline std::string utf8_path(const std::filesystem::path& path) {
  const std::u8string utf8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

// Directory part of an entry name, without the separator:
// "Doc_0/Res/PublicRes.xml" -> "Doc_0/Res".
inline std::string package_entry_directory(std::string_view entry_name) {
  const std::size_t slash = entry_name.rfind('/');
  return slash == std::string_view::npos ? std::string() : std::string(entry_name.substr(0, slash));
}

// Resolves `name` against the package-relative directory `dir`; a leading separator
// means the package root. ZIP entry names only use '/', but some producers write '\'
// inside a BaseLoc, so separators are normalised here.
inline std::string resolve_package_entry(std::string_view dir, std::string_view name) {
  std::string path;
  if (!name.empty() && name.front() != '/' && name.front() != '\\') {
    path.assign(dir);
    if (!path.empty() && path.back() != '/') {
      path.push_back('/');
    }
  }
  path.append(name);

  for (char& ch : path) {
    if (ch == '\\') {
      ch = '/';
    }
  }
  const std::size_t first = path.find_first_not_of('/');
  return first == std::string::npos ? std::string() : path.substr(first);
}

}  // namespace ofd::detail
