#pragma once

#include "render/d2d/d2d_fonts.hpp"

namespace ofd::test {

// Model the DirectWrite factory interfaces available on Windows 7 SP1. All objects returned
// through the base interface are real DirectWrite objects from the running system.
class BaseDirectWrite {
 public:
  BaseDirectWrite() {
    render::set_dwrite_interface_probe_for_testing(+[](REFIID iid) {
      return iid == __uuidof(IDWriteFactory);
    });
  }
  BaseDirectWrite(const BaseDirectWrite&) = delete;
  BaseDirectWrite& operator=(const BaseDirectWrite&) = delete;
  ~BaseDirectWrite() { render::set_dwrite_interface_probe_for_testing(nullptr); }
};

}  // namespace ofd::test
