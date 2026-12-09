#ifndef OFDVIEW_OFDVIEW_HPP
#define OFDVIEW_OFDVIEW_HPP

// The C++ surface over ofdview.h: ofd::View is the control as a value -- one that creates,
// opens, navigates, exports and destroys the window it was given -- and ofd::Error is what an
// operation that fails throws.
//
// Header-only: a host that wants the C API pays for nothing here, and a host that includes this
// file links the same ofdview library.
//
// The threading rules are the C API's: every call belongs to the thread that owns the control's
// window, because the state the calls write and the window itself belong to that thread.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <cstdio>
#include <stdexcept>
#include <string>
#include <utility>

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "ofdview/ofdview.h"

namespace ofd {

// The exception a failed ofd::View operation throws. `status` is the ofd_status the C API
// answered with, and what() the text ofd_view_last_error() held at that moment -- or a sentence
// of its own where there was no control to ask, which is ofd_view_create() failing.
class Error : public std::runtime_error {
 public:
  Error(ofd_status status, const char* reason)
      : std::runtime_error(reason != nullptr && reason[0] != '\0' ? reason : fallback_text(status)),
        status_(status) {}

  // The failure class the C API would have returned, for a host that switches on it.
  ofd_status status() const noexcept { return status_; }

 private:
  static const char* fallback_text(ofd_status status) noexcept {
    switch (status) {
      case OFD_OK:
        return "no error";
      case OFD_E_INVALID_ARG:
        return "invalid argument";
      case OFD_E_OPEN_FAILED:
        return "the document could not be opened";
      case OFD_E_PARSE_FAILED:
        return "the document is not a valid OFD package";
      case OFD_E_UNSUPPORTED:
        return "unsupported content";
      case OFD_E_NO_MEMORY:
        return "out of memory";
      case OFD_E_RENDER_FAILED:
        return "the page could not be rendered";
      case OFD_E_BACKEND_UNAVAILABLE:
        return "the graphics backend asked for is not available";
    }
    return "unknown error";
  }

  ofd_status status_;
};

namespace detail {

// WIC needs COM on the calling thread. The control's own Direct2D factory initialises it too, but
// the wrapper must not depend on that order: a host that exports before it ever showed the control
// still has to work. Once per thread, as the factory's is, because an apartment is per thread; it
// is held for the thread's life, and an apartment the host already established -- of either model
// -- is not an error.
inline void initialise_com() {
  struct Once {
    Once() {
      static_cast<void>(
          ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
    }
  };
  thread_local Once once;
}

[[noreturn]] inline void throw_wic(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  const std::string message =
      std::string("writing the PNG: ") + what + " failed (HRESULT " + code + ')';
  throw Error(OFD_E_RENDER_FAILED, message.c_str());
}

inline void check_wic(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    throw_wic(what, hr);
  }
}

// Writes the page ofd_view_render_to_bitmap() produced to `utf16_path` as a PNG. The pixels are
// premultiplied BGRA and every one of them is opaque -- the export is drawn over white -- so the
// straight-alpha buffer the encoder is handed carries the same bytes. The density the bitmap
// reports goes into the file, so a host that prints the PNG at its own resolution gets the page
// at the size it has on paper.
inline void write_png(const wchar_t* utf16_path, const ofd_bitmap& bitmap) {
  using Microsoft::WRL::ComPtr;

  initialise_com();
  ComPtr<IWICImagingFactory> factory;
  check_wic(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(factory.GetAddressOf())),
            "CoCreateInstance(CLSID_WICImagingFactory)");

  ComPtr<IWICStream> stream;
  check_wic(factory->CreateStream(stream.GetAddressOf()), "IWICImagingFactory::CreateStream");
  check_wic(stream->InitializeFromFilename(utf16_path, GENERIC_WRITE),
            "IWICStream::InitializeFromFilename");

  ComPtr<IWICBitmapEncoder> encoder;
  check_wic(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf()),
            "IWICImagingFactory::CreateEncoder(PNG)");
  check_wic(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache),
            "IWICBitmapEncoder::Initialize");

  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> properties;
  check_wic(encoder->CreateNewFrame(frame.GetAddressOf(), properties.GetAddressOf()),
            "IWICBitmapEncoder::CreateNewFrame");
  check_wic(frame->Initialize(properties.Get()), "IWICBitmapFrameEncode::Initialize");
  check_wic(frame->SetSize(bitmap.width, bitmap.height), "IWICBitmapFrameEncode::SetSize");
  // The density the page was rasterised at travels with the file. Without it the encoder would
  // write a PNG that claims 96 DPI, and a page exported on a 150% display -- 1.5 times the pixels
  // -- would print half as large again.
  check_wic(frame->SetResolution(bitmap.dpi, bitmap.dpi),
            "IWICBitmapFrameEncode::SetResolution");

  // A PNG has an alpha channel, and the encoder picks the 32-bit layout for it. The two names
  // for those bytes describe the same pixels here, because every one of them is opaque.
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  check_wic(frame->SetPixelFormat(&format), "IWICBitmapFrameEncode::SetPixelFormat");
  if (!IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA) &&
      !IsEqualGUID(format, GUID_WICPixelFormat32bppPBGRA)) {
    throw Error(OFD_E_UNSUPPORTED, "the PNG encoder would not take 32-bit BGRA pixels");
  }
  check_wic(frame->WritePixels(bitmap.height, bitmap.stride, bitmap.stride * bitmap.height,
                               bitmap.pixels),
            "IWICBitmapFrameEncode::WritePixels");
  check_wic(frame->Commit(), "IWICBitmapFrameEncode::Commit");
  check_wic(encoder->Commit(), "IWICBitmapEncoder::Commit");
}

}  // namespace detail

// The control as a value: creating one creates the window, destroying one destroys it. Move-only,
// because the C API owns one handle per control and two owners would free it twice.
class View {
 public:
  // The control as a child of `parent` at 0 by 0 in its client area; `options` may be null for
  // the defaults, `options->backend` included, which is OFD_BACKEND_AUTO. Throws Error when the
  // window or the backend could not be made -- the failures the C API reports without a control
  // whose last_error() could explain them, and status() says which of the two it was. The backend
  // is fixed here for the whole life of the view; ofd_view_backend(handle()) reports it.
  explicit View(HWND parent, const ofd_view_options* options = nullptr) {
    ofd_view* created = nullptr;
    const ofd_status status = ofd_view_create(parent, options, &created);
    if (status != OFD_OK) {
      throw Error(status, nullptr);
    }
    view_ = created;
  }

  ~View() { ofd_view_destroy(view_); }

  View(const View&) = delete;
  View& operator=(const View&) = delete;

  // A moved-from view holds no handle: it can be destroyed, and every other call on it is the C
  // API's null-handle case.
  View(View&& other) noexcept : view_(std::exchange(other.view_, nullptr)) {}

  View& operator=(View&& other) noexcept {
    if (this != &other) {
      ofd_view_destroy(view_);
      view_ = std::exchange(other.view_, nullptr);
    }
    return *this;
  }

  // The handle the C API takes, for the calls this class does not wrap.
  ofd_view* handle() const noexcept { return view_; }

  // The control's window, for the host to size and place like any other child.
  HWND hwnd() const noexcept { return ofd_view_hwnd(view_); }

  // The backend the control ended up with: the one asked for, or the one AUTO settled on. It is
  // fixed for the life of the view, so this is worth reading once and keeping.
  ofd_backend backend() const noexcept { return ofd_view_backend(view_); }

  // Opens `utf16_path`, replacing the open document. Throws Error carrying the status of the
  // failure class ofd_view_open() documents and the control's text for it.
  void open(const wchar_t* utf16_path) { check(ofd_view_open(view_, utf16_path)); }

  // Closes the document. The C API has no status to return here, so a failure is only readable
  // in last_error().
  void close() noexcept { ofd_view_close(view_); }

  int page_count() const noexcept { return ofd_view_page_count(view_); }

  // The document's outline, as the control hands it out: one node per entry, linked by `child`,
  // `next` and `parent`, with the title, the page and the destination beside it. The nodes are the
  // document's own and stay valid until it is closed. `outline_at` throws Error for an index that
  // is not an entry; `outline_first` answers null for a document with no outline, which is no
  // failure.
  int outline_count() const noexcept { return ofd_view_outline_count(view_); }

  const ofd_outline_info* outline_first() const noexcept {
    return ofd_view_outline_first(view_);
  }

  const ofd_outline_info* outline_at(int index) const {
    const ofd_outline_info* const entry = ofd_view_outline_at(view_, index);
    check(entry != nullptr ? OFD_OK : OFD_E_INVALID_ARG);
    return entry;
  }

  void go_to_page(int index0) { check(ofd_view_go_to_page(view_, index0)); }

  int current_page() const noexcept { return ofd_view_current_page(view_); }

  void set_zoom(float zoom) noexcept { ofd_view_set_zoom(view_, zoom); }

  float zoom() const noexcept { return ofd_view_zoom(view_); }

  void fit(ofd_fit_mode mode) { check(ofd_view_fit(view_, mode)); }

  const char* last_error() const noexcept { return ofd_view_last_error(view_); }

  void set_event_callback(ofd_event_cb callback, void* user) noexcept {
    ofd_view_set_event_callback(view_, callback, user);
  }

  // Renders the page on show at the zoom the control has to `utf16_path` as a PNG: what a host
  // that prints or saves a page needs, from the bitmap ofd_view_render_to_bitmap() would hand it.
  // The file carries the density the bitmap reports, so its printed size is the page's own.
  // Throws Error when the page cannot be rendered or the file cannot be written.
  void render_to_png(const wchar_t* utf16_path) const {
    if (utf16_path == nullptr) {
      throw Error(OFD_E_INVALID_ARG, "render_to_png: no path");
    }
    ofd_bitmap bitmap{};
    const ofd_status status = ofd_view_render_to_bitmap(
        view_, ofd_view_current_page(view_), ofd_view_zoom(view_), &bitmap);
    if (status != OFD_OK) {
      throw Error(status, ofd_view_last_error(view_));
    }
    // The C API handed over an allocation of its own, which is freed however the encoding ends.
    struct Release {
      ofd_bitmap* bitmap;
      ~Release() { ofd_view_free_bitmap(bitmap); }
    } release{&bitmap};
    detail::write_png(utf16_path, bitmap);
  }

 private:
  // Turns a status the C API returned into the exception a C++ host expects, with the text the
  // control recorded for it.
  void check(ofd_status status) const {
    if (status != OFD_OK) {
      throw Error(status, ofd_view_last_error(view_));
    }
  }

  ofd_view* view_{nullptr};
};

}  // namespace ofd

#endif  // OFDVIEW_OFDVIEW_HPP
