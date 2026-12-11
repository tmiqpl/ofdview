// Guards what the shipped binaries import, which is what a host ends up deploying beside its own
// executable: no Direct3D DLL behind this backend's Direct2D 1.0 render targets, no Direct2D or
// DirectWrite (both are reached through LoadLibrary), and no C runtime (/MT links it in). The check
// reads the PE import directory of the running executable, of the demo and of ofdview.dll itself.
// What it cannot see is a LoadLibrary at run time, which would leave the import directory
// untouched; the requirement is about linkage, and that is what this reads. The one thing outside
// those tables is the subsystem version the loader reads before it maps the image, so that is read
// from the optional header too.

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "test_framework.hpp"

namespace {

using Bytes = std::vector<std::uint8_t>;

// Reads a whole file, or throws: a guard that silently reads nothing would pass.
Bytes read_file(const std::filesystem::path& file) {
  const HANDLE handle = ::CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    throw std::runtime_error("cannot open " + file.string());
  }
  struct Close {
    HANDLE handle;
    ~Close() { ::CloseHandle(handle); }
  } closing{handle};

  LARGE_INTEGER size{};
  if (!::GetFileSizeEx(handle, &size) || size.QuadPart <= 0) {
    throw std::runtime_error("cannot size " + file.string());
  }
  Bytes bytes(static_cast<std::size_t>(size.QuadPart));
  std::size_t read = 0;
  while (read < bytes.size()) {
    DWORD chunk = 0;
    const DWORD want = static_cast<DWORD>(bytes.size() - read);
    if (!::ReadFile(handle, bytes.data() + read, want, &chunk, nullptr) || chunk == 0) {
      throw std::runtime_error("cannot read " + file.string());
    }
    read += chunk;
  }
  return bytes;
}

template <typename T>
T load_at(const Bytes& bytes, std::size_t offset) {
  if (offset > bytes.size() || sizeof(T) > bytes.size() - offset) {
    throw std::runtime_error("the image is truncated");
  }
  T value{};
  std::memcpy(&value, bytes.data() + offset, sizeof value);
  return value;
}

std::string lower(std::string text) {
  for (char& c : text) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return text;
}

// One imported function: the DLL the loader has to find, and the name it looks up in it. An import
// by ordinal has no name and reads as "", which still names the DLL a module check is about.
struct ImportedName {
  std::string module;
  std::string function;
};

// The part of a PE image both readers below start from: its file header, and where the optional
// header begins and which of its two widths it is. Either width appears because the x64 and the x86
// build both make executables this guard has to read, and the optional headers of the two are laid
// out differently, so each caller reads it as its own structure.
struct PeLayout {
  IMAGE_FILE_HEADER file;
  std::size_t optional;
  WORD magic;
};

// The DOS header, the NT signature and the file header, in the order the loader reads them, with
// the fault messages naming the file the bytes were read from.
PeLayout pe_layout(const Bytes& bytes, const std::filesystem::path& image) {
  const IMAGE_DOS_HEADER dos = load_at<IMAGE_DOS_HEADER>(bytes, 0);
  if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) {
    throw std::runtime_error(image.string() + " is not a PE image");
  }
  const std::size_t nt = static_cast<std::size_t>(dos.e_lfanew);
  if (load_at<DWORD>(bytes, nt) != IMAGE_NT_SIGNATURE) {
    throw std::runtime_error(image.string() + " has no NT headers");
  }
  const IMAGE_FILE_HEADER file = load_at<IMAGE_FILE_HEADER>(bytes, nt + 4);
  const std::size_t optional = nt + 4 + sizeof(IMAGE_FILE_HEADER);
  const WORD magic = load_at<WORD>(bytes, optional);
  if (magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC && magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
    throw std::runtime_error(image.string() + " is not a PE32 or PE32+ image");
  }
  return PeLayout{file, optional, magic};
}

// Everything an image imports, module by module in the order the import directory lists it.
std::vector<ImportedName> imported_names(const std::filesystem::path& exe) {
  const Bytes bytes = read_file(exe);
  const PeLayout layout = pe_layout(bytes, exe);

  IMAGE_DATA_DIRECTORY imports{};
  if (layout.magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    imports = load_at<IMAGE_OPTIONAL_HEADER64>(bytes, layout.optional)
                  .DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  } else {
    imports = load_at<IMAGE_OPTIONAL_HEADER32>(bytes, layout.optional)
                  .DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  }
  if (imports.VirtualAddress == 0 || imports.Size == 0) {
    return {};
  }

  // The directories are RVAs; the bytes on disk are addressed by file offset.
  const std::size_t sections = layout.optional + layout.file.SizeOfOptionalHeader;
  auto offset_of = [&](std::uint32_t rva) -> std::size_t {
    for (WORD index = 0; index < layout.file.NumberOfSections; ++index) {
      const IMAGE_SECTION_HEADER section =
          load_at<IMAGE_SECTION_HEADER>(bytes, sections + index * sizeof(IMAGE_SECTION_HEADER));
      const std::size_t span =
          section.Misc.VirtualSize > section.SizeOfRawData ? section.Misc.VirtualSize
                                                         : section.SizeOfRawData;
      if (rva >= section.VirtualAddress && rva < section.VirtualAddress + span) {
        return static_cast<std::size_t>(rva - section.VirtualAddress) + section.PointerToRawData;
      }
    }
    throw std::runtime_error(exe.string() + ": an import RVA points outside every section");
  };
  auto text_at = [&](std::size_t at) {
    std::string text;
    for (std::size_t cursor = at; cursor < bytes.size() && bytes[cursor] != 0; ++cursor) {
      text.push_back(static_cast<char>(bytes[cursor]));
    }
    return text;
  };

  std::vector<ImportedName> names;
  for (std::size_t at = offset_of(imports.VirtualAddress);; at += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
    const IMAGE_IMPORT_DESCRIPTOR descriptor = load_at<IMAGE_IMPORT_DESCRIPTOR>(bytes, at);
    if (descriptor.Name == 0) {
      break;  // the array ends with an all-zero entry
    }
    const std::size_t name_at = offset_of(descriptor.Name);
    if (name_at >= bytes.size()) {
      throw std::runtime_error(exe.string() + ": an import name starts past the end");
    }
    const std::string module = lower(text_at(name_at));
    // The functions of that DLL, walked through its lookup table: by name where the table carries
    // one, and by ordinal where it does not. The table's address is an RVA -- the 32-bit field the
    // descriptor holds -- and `offset_of` is what turns an RVA into a place in the bytes.
    const std::uint32_t lookup = descriptor.OriginalFirstThunk;
    if (lookup == 0) {
      continue;
    }
    const std::size_t width = layout.magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC ? 8 : 4;
    for (std::size_t entry = offset_of(lookup);; entry += width) {
      const std::uint64_t thunk = width == 8 ? load_at<std::uint64_t>(bytes, entry)
                                             : load_at<std::uint32_t>(bytes, entry);
      if (thunk == 0) {
        break;
      }
      const std::uint64_t ordinal_flag = width == 8 ? IMAGE_ORDINAL_FLAG64 : IMAGE_ORDINAL_FLAG32;
      if ((thunk & ordinal_flag) != 0) {
        names.push_back(ImportedName{module, {}});
        continue;
      }
      const std::size_t import_at = offset_of(static_cast<std::uint32_t>(thunk));
      names.push_back(ImportedName{module, text_at(import_at + sizeof(WORD))});
    }
  }
  return names;
}

// The version the loader reads before it maps the image. YY-Thunks writes it from
// `WindowsTargetPlatformMinVersion`, so a property changed -- or a thunks package that guesses
// differently -- leaves every import test green and the DLL unloadable on XP, which is the one
// thing the import tables cannot show.
std::pair<WORD, WORD> subsystem_version(const std::filesystem::path& image) {
  const Bytes bytes = read_file(image);
  const PeLayout layout = pe_layout(bytes, image);
  if (layout.magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    const IMAGE_OPTIONAL_HEADER64 header = load_at<IMAGE_OPTIONAL_HEADER64>(bytes, layout.optional);
    return {header.MajorSubsystemVersion, header.MinorSubsystemVersion};
  }
  const IMAGE_OPTIONAL_HEADER32 header = load_at<IMAGE_OPTIONAL_HEADER32>(bytes, layout.optional);
  return {header.MajorSubsystemVersion, header.MinorSubsystemVersion};
}

// The DLL names in an image's import directory, lower case.
std::vector<std::string> imported_modules(const std::filesystem::path& exe) {
  std::vector<std::string> modules;
  for (const ImportedName& import : imported_names(exe)) {
    if (modules.empty() || modules.back() != import.module) {
      modules.push_back(import.module);
    }
  }
  return modules;
}


std::filesystem::path current_executable() {
  std::vector<wchar_t> buffer(MAX_PATH);
  for (;;) {
    const DWORD written =
        ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (written == 0) {
      throw std::runtime_error("cannot name the running executable");
    }
    if (written < buffer.size()) {
      return std::filesystem::path(std::wstring(buffer.data(), written));
    }
    buffer.resize(buffer.size() * 2);
  }
}

}  // namespace

TEST(the_executable_imports_no_direct3d) {
  const std::vector<std::string> modules = imported_modules(current_executable());
  REQUIRE(!modules.empty());  // an empty list would make every check below vacuous
  for (const std::string& module : modules) {
    CHECK(module != "d3d11.dll");
    CHECK(module != "d3d12.dll");
    CHECK(module != "dxgi.dll");
  }
}

// Direct2D and DirectWrite are reached through `LoadLibrary` the first time a run needs them, not
// through the import table. A static import maps them into every process that links this library --
// a host painting through GDI+ alone would pay for a rasteriser it never asked for, and for the
// text engine behind it.
TEST(the_executable_does_not_import_direct2d_or_directwrite) {
  const std::vector<std::string> modules = imported_modules(current_executable());
  REQUIRE(!modules.empty());
  for (const std::string& module : modules) {
    CHECK(module != "d2d1.dll");
    CHECK(module != "dwrite.dll");
  }
}

TEST(the_demo_does_not_import_direct2d_or_directwrite) {
  const std::filesystem::path demo = current_executable().parent_path() / "ofdview_demo.exe";
  REQUIRE(std::filesystem::exists(demo));
  const std::vector<std::string> modules = imported_modules(demo);
  REQUIRE(!modules.empty());
  for (const std::string& module : modules) {
    CHECK(module != "d2d1.dll");
    CHECK(module != "dwrite.dll");
  }
}

TEST(the_demo_imports_no_direct3d) {
  // The demo links the library and nothing else that draws: it is the executable a host ships,
  // so it is worth looking at separately.
  const std::filesystem::path demo = current_executable().parent_path() / "ofdview_demo.exe";
  REQUIRE(std::filesystem::exists(demo));
  const std::vector<std::string> modules = imported_modules(demo);
  REQUIRE(!modules.empty());
  for (const std::string& module : modules) {
    CHECK(module != "d3d11.dll");
    CHECK(module != "d3d12.dll");
    CHECK(module != "dxgi.dll");
  }
}

// The DLL is where these imports now live -- the suite links the static form, so the library's own
// import table is only read here. It is the artifact a host ships, so it is the one that matters.
TEST(the_dll_imports_no_direct3d) {
  const std::filesystem::path dll = current_executable().parent_path() / "ofdview.dll";
  // The build makes the DLL beside the suite; a run without it is broken, not clean. This used
  // to return quietly, and every claim below reported [ OK ] against no artifact at all.
  REQUIRE(std::filesystem::exists(dll));
  const std::vector<std::string> modules = imported_modules(dll);
  REQUIRE(!modules.empty());
  for (const std::string& module : modules) {
    CHECK(module != "d3d11.dll");
    CHECK(module != "d3d12.dll");
    CHECK(module != "dxgi.dll");
  }
}

TEST(the_dll_does_not_import_direct2d_or_directwrite) {
  const std::filesystem::path dll = current_executable().parent_path() / "ofdview.dll";
  REQUIRE(std::filesystem::exists(dll));
  const std::vector<std::string> modules = imported_modules(dll);
  REQUIRE(!modules.empty());
  for (const std::string& module : modules) {
    CHECK(module != "d2d1.dll");
    CHECK(module != "dwrite.dll");
  }
}

// The CRT is linked statically (OFDVIEW_STATIC_RUNTIME, the default), so the DLL stands alone: a
// host installs no VC++ redistributable and ships no runtime beside it. A name from the
// redistributable or the UCRT in this table is that promise broken.
TEST(the_dll_needs_no_c_runtime) {
  if constexpr (!OFDVIEW_EXPECT_STATIC_RUNTIME) {
    SKIP("this build explicitly uses the shared C runtime");
  }
  const std::filesystem::path dll = current_executable().parent_path() / "ofdview.dll";
  REQUIRE(std::filesystem::exists(dll));
  const std::vector<std::string> modules = imported_modules(dll);
  REQUIRE(!modules.empty());
  for (const std::string& module : modules) {
    CHECK(module != "vcruntime140.dll");
    CHECK(module != "vcruntime140_1.dll");
    CHECK(module != "vcruntime140d.dll");
    CHECK(module != "vcruntime140_1d.dll");
    CHECK(module != "msvcp140.dll");
    CHECK(module != "msvcp140_1.dll");
    CHECK(module != "msvcp140_2.dll");
    CHECK(module != "msvcp140d.dll");
    CHECK(module != "ucrtbase.dll");
    CHECK(module != "ucrtbased.dll");
    CHECK(module != "msvcrt.dll");
    CHECK(module != "msvcrtd.dll");
    CHECK(module.find("api-ms-win-crt-") == std::string::npos);
  }
}
// An "API set" DLL is a Windows 7 and newer indirection: `api-ms-win-core-*`. Windows XP has no
// such module, so an import of one is a module that cannot load there however much of its body is
// thunked -- the loader fails before any code runs.
TEST(the_dll_imports_no_api_set_module) {
  if constexpr (!OFDVIEW_EXPECT_STATIC_RUNTIME) {
    SKIP("the XP loader contract applies to the self-contained static-runtime build");
  }
  const std::filesystem::path dll = current_executable().parent_path() / "ofdview.dll";
  REQUIRE(std::filesystem::exists(dll));
  for (const std::string& module : imported_modules(dll)) {
    CHECK(module.find("api-ms-win-") == std::string::npos);
  }
}

// The entry points this build asks Windows for that Windows XP never had: the list YY-Thunks stands
// in for, and what a module loses when a thunk stops covering one. Reading it is the only way to see
// from a modern machine that the older one would be asked for something it cannot answer.
TEST(the_dll_asks_windows_xp_for_nothing_it_never_had) {
  if constexpr (!OFDVIEW_EXPECT_STATIC_RUNTIME) {
    SKIP("the XP loader contract applies to the self-contained static-runtime build");
  }
  const std::filesystem::path dll = current_executable().parent_path() / "ofdview.dll";
  REQUIRE(std::filesystem::exists(dll));
  const std::set<std::string> after_xp = {
      "acquiresrwlockexclusive",     "releasesrwlockexclusive",  "tryacquiresrwlockexclusive",
      "sleepconditionvariablesrw",   "wakeallconditionvariable", "initializecriticalsectionex",
      "getsystemtimepreciseasfiletime", "createfile2",           "copyfile2",
      "getfileinformationbyhandleex", "setfileinformationbyhandle", "getfinalpathnamebyhandlew",
      "getlocaleinfoex",             "lcmapstringex",             "comparestringex",
      "createsymboliclinkw",         "getdpiforwindow",          "getdpiforsystem",
      "setprocessdpiawarenesscontext"};
  bool saw_any = false;
  for (const ImportedName& import : imported_names(dll)) {
    saw_any = saw_any || !import.function.empty();
    CHECK(after_xp.count(lower(import.function)) == 0);
  }
  CHECK(saw_any);
}

// Every image a host can deploy asks for 5.01 and no newer system, which is what makes it start
// on XP at all: the thunks above make the entry points exist, and this is the number the loader
// checks before it runs any of them.
TEST(the_images_ask_windows_xp) {
  // All three images, not whichever the build happened to leave behind: the subsystem number is
  // a claim about what a host deploys, and a run that checked only the suite's own executable
  // would pass without it.
  const std::filesystem::path beside = current_executable().parent_path();
  const std::vector<std::filesystem::path> images{current_executable(), beside / "ofdview_demo.exe",
                                                  beside / "ofdview.dll"};
  for (const std::filesystem::path& image : images) {
    REQUIRE(std::filesystem::exists(image));
  }
  for (const std::filesystem::path& image : images) {
    const std::pair<WORD, WORD> version = subsystem_version(image);
    CHECK_EQ(version.first, WORD{5});
    CHECK_EQ(version.second, WORD{1});
  }
}
