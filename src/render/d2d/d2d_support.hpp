#pragma once

// The two Direct2D translation units' shared spelling of a failed HRESULT and a packed 0xAARRGGBB
// colour. It is Direct2D's own -- these names are HRESULT and D2D1_COLOR_F -- so nothing under
// render/gdiplus may include it.

#include <cstdint>
#include <cstdio>
#include <string>

#include <d2d1.h>

#include "render/render_error.hpp"

namespace ofd::render {

[[noreturn]] inline void throw_hresult(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  throw RenderError(std::string(what) + " failed (HRESULT " + code + ')');
}

inline void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    throw_hresult(what, hr);
  }
}

// The colours the canvas is handed are 0xAARRGGBB: alpha in the top byte, then red, green and blue.
// Direct2D wants the four components separately, so the word is taken apart rather than
// reinterpreted as a byte sequence.
inline D2D1_COLOR_F color_from_word(std::uint32_t word) noexcept {
  return D2D1_COLOR_F{static_cast<float>((word >> 16) & 0xFFu) / 255.0f,
                      static_cast<float>((word >> 8) & 0xFFu) / 255.0f,
                      static_cast<float>(word & 0xFFu) / 255.0f,
                      static_cast<float>((word >> 24) & 0xFFu) / 255.0f};
}

}  // namespace ofd::render
