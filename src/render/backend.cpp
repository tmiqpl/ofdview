#include "render/backend.hpp"

#include <climits>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <exception>
#include <memory>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#include "ofdview/ofd_status.h"
#include "render/d2d/d2d_backend.hpp"
#include "render/gdiplus/gdiplus_backend.hpp"
#include "render/render_error.hpp"

namespace ofd::render {
namespace {

// The probe create_backend() consults, and nothing else: unset is the production behaviour.
BackendProbe backend_probe = nullptr;

std::unique_ptr<Backend> create_direct2d(std::string* error, bool* library_missing) {
  if (library_missing != nullptr) {
    *library_missing = false;
  }
  if (backend_probe != nullptr && !backend_probe(BackendKind::Direct2D)) {
    if (error != nullptr) {
      *error = "the direct2d backend is not available";
    }
    return nullptr;
  }
  try {
    return std::make_unique<D2dBackend>();
  } catch (const SystemLibraryMissing& missing) {
    // `d2d1.dll` or `DWrite.dll` is not on this machine: there is no Direct2D here to ask for,
    // which is a different answer from one that cannot be made.
    if (library_missing != nullptr) {
      *library_missing = true;
    }
    if (error != nullptr) {
      *error = std::string("the direct2d backend is not available: ") + missing.what();
    }
    return nullptr;
  } catch (const std::exception& failure) {
    if (error != nullptr) {
      *error = std::string("the direct2d backend could not be created: ") + failure.what();
    }
    return nullptr;
  }
}

std::unique_ptr<Backend> create_gdiplus(std::string* error) {
  if (backend_probe != nullptr && !backend_probe(BackendKind::GdiPlus)) {
    if (error != nullptr) {
      *error = "the gdiplus backend is not available";
    }
    return nullptr;
  }
  try {
    return std::make_unique<GdiPlusBackend>();
  } catch (const std::exception& failure) {
    if (error != nullptr) {
      *error = std::string("the gdiplus backend could not be created: ") + failure.what();
    }
    return nullptr;
  }
}

}  // namespace

int page_pixels(float dip, float scale) noexcept {
  // lround is undefined for a value that is not finite, and its answer does not fit an int when the
  // product is finite but out of range either way: a page nobody can measure is answered a pixel,
  // the same as one that rounds to none.
  const float pixels_estimate = dip * scale;
  if (!std::isfinite(pixels_estimate) ||
      std::fabs(static_cast<double>(pixels_estimate)) > static_cast<double>(INT_MAX)) {
    return 1;
  }
  const int pixels = static_cast<int>(std::lround(pixels_estimate));
  return pixels > 0 ? pixels : 1;
}

bool raster_dimensions_supported(int width, int height) noexcept {
  constexpr std::uint64_t kMaxRasterBytes = 512ull * 1024 * 1024;
  return width > 0 && height > 0 && width <= INT_MAX / 4 &&
         static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4u <= kMaxRasterBytes;
}

bool prepare_page_export(float scale, Bitmap* out, std::string* error) {
  if (error != nullptr) {
    error->clear();
  }
  if (out == nullptr) {
    if (error != nullptr) {
      *error = "render_page: no bitmap to fill";
    }
    return false;
  }
  *out = Bitmap{};
  if (!(scale > 0.0f) || !std::isfinite(scale)) {
    if (error != nullptr) {
      *error = "render_page: scale must be positive and finite";
    }
    return false;
  }
  return true;
}

bool copy_bitmap_rows(const std::uint8_t* source, std::ptrdiff_t source_stride, int width,
                      int height, Bitmap* out) {
  if (out == nullptr) {
    return false;
  }
  *out = Bitmap{};
  if (source == nullptr || !raster_dimensions_supported(width, height)) {
    return false;
  }
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4u;
  // A stride shorter than the row it has to hold -- a negative one included -- cannot be walked
  // row by row: every row after the first would start before the surface's own.
  if (source_stride < static_cast<std::ptrdiff_t>(row_bytes) ||
      (height > 1 && source_stride > (std::numeric_limits<std::ptrdiff_t>::max)() / (height - 1))) {
    return false;
  }
  out->pixels.resize(row_bytes * static_cast<std::size_t>(height));
  for (int row = 0; row < height; ++row) {
    std::memcpy(out->pixels.data() + static_cast<std::size_t>(row) * row_bytes,
                source + static_cast<std::ptrdiff_t>(row) * source_stride, row_bytes);
  }
  out->width = width;
  out->height = height;
  out->stride = static_cast<int>(row_bytes);
  return true;
}

std::string_view to_string(BackendKind kind) noexcept {
  switch (kind) {
    case BackendKind::Direct2D:
      return "direct2d";
    case BackendKind::GdiPlus:
      return "gdiplus";
  }
  // Every kind answers above; this is only here so the compiler is not asked whether a function
  // that switches on a kind returns.
  return "unknown";
}

void set_backend_probe_for_testing(BackendProbe probe) noexcept { backend_probe = probe; }

std::optional<BackendKind> backend_from_environment() noexcept {
  // Enough for the longest name either backend has and then some: a value that does not fit is not
  // one of them.
  constexpr DWORD kCapacity = 16;
  wchar_t name[kCapacity] = {};
  const DWORD length = ::GetEnvironmentVariableW(L"OFDVIEW_BACKEND", name, kCapacity);
  if (length == 0 || length >= kCapacity) {
    return std::nullopt;
  }
  const std::wstring_view configured(name, length);
  if (configured == L"gdiplus") {
    return BackendKind::GdiPlus;
  }
  if (configured == L"direct2d") {
    return BackendKind::Direct2D;
  }
  return std::nullopt;
}

BackendChoice choose_backend(std::uint32_t request) noexcept {
  if (request == static_cast<std::uint32_t>(OFD_BACKEND_DIRECT2D)) {
    // A caller that named a backend gets that one or a refusal: what it named may be what it is
    // required to run, so the other backend would be a worse answer than none.
    return BackendChoice{BackendKind::Direct2D, false};
  }
  if (request == static_cast<std::uint32_t>(OFD_BACKEND_GDIPLUS)) {
    return BackendChoice{BackendKind::GdiPlus, false};
  }
  // AUTO, and any value this build does not know. Direct2D is the preferred one, and the fallback
  // to GDI+ is what a machine without it gets; the environment may name the backend instead, which
  // is how a test run covers both.
  return BackendChoice{backend_from_environment().value_or(BackendKind::Direct2D), true};
}

std::unique_ptr<Backend> create_backend(BackendKind requested, bool allow_fallback,
                                        std::string* error) {
  if (error != nullptr) {
    error->clear();
  }
  switch (requested) {
    case BackendKind::Direct2D: {
      std::string direct2d_error;
      bool library_missing = false;
      if (std::unique_ptr<Backend> backend = create_direct2d(&direct2d_error, &library_missing)) {
        return backend;
      }
      // A machine without `d2d1.dll` or `DWrite.dll` has no Direct2D to give anyone: GDI+ is what
      // the document is shown through, and that is forced even for a request that named Direct2D
      // and allowed no fallback, because the alternative is not showing the document at all. A
      // Direct2D that is installed but cannot be made is the other case and keeps its refusal
      // below.
      if (!allow_fallback && !library_missing) {
        // A host that named Direct2D and allowed no fallback is told it cannot have it, rather
        // than quietly handed the other backend: what it asked for may be what it is required to
        // run.
        if (error != nullptr) {
          *error = std::move(direct2d_error);
        }
        return nullptr;
      }
      std::string gdiplus_error;
      if (std::unique_ptr<Backend> backend = create_gdiplus(&gdiplus_error)) {
        return backend;
      }
      if (error != nullptr) {
        *error = direct2d_error + "; " + gdiplus_error;
      }
      return nullptr;
    }
    case BackendKind::GdiPlus:
      // Only a fallback from Direct2D reaches GDI+; a host that named it gets it or nothing.
      return create_gdiplus(error);
  }
  return nullptr;
}

}  // namespace ofd::render
