#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <vector>

#include <dwrite.h>
#include <wrl/client.h>

namespace ofd::render {

// An in-memory DirectWrite font source using only the Windows 7 interfaces. A registration
// owns its source; any open stream retains it independently while DirectWrite reads fragments.
class DwriteMemoryFonts {
 public:
  explicit DwriteMemoryFonts(IDWriteFactory* factory);
  ~DwriteMemoryFonts();
  DwriteMemoryFonts(const DwriteMemoryFonts&) = delete;
  DwriteMemoryFonts& operator=(const DwriteMemoryFonts&) = delete;

  struct Font {
    std::shared_ptr<const std::vector<std::byte>> source;
    Microsoft::WRL::ComPtr<IDWriteFontCollection> collection;
    Microsoft::WRL::ComPtr<IDWriteFontFace> face;
  };

  Font load(std::span<const std::byte> bytes);
  // Call after releasing this document's own collections and faces. IDs are not reused.
  void clear();

 private:
  class Loader;
  Microsoft::WRL::ComPtr<IDWriteFactory> factory_;
  Microsoft::WRL::ComPtr<Loader> loader_;
};

}  // namespace ofd::render
