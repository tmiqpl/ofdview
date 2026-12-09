#include "render/d2d/d2d_factory.hpp"

#include <cstdio>
#include <string>

#include "render/render_error.hpp"
#include "render/system_module.hpp"

namespace ofd::render {
namespace {

// `D2D1CreateFactory` as d2d1.dll exports it. The function is resolved at run time rather than
// linked, so a host that never creates this backend never maps the DLL (see system_module.hpp).
using CreateFactoryFn = HRESULT(STDMETHODCALLTYPE*)(D2D1_FACTORY_TYPE factory_type, REFIID iid,
                                                    const D2D1_FACTORY_OPTIONS* options,
                                                    void** factory);

[[noreturn]] void throw_hresult(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  throw RenderError(std::string(what) + " failed (HRESULT " + code + ')');
}

// WIC and the imaging formats need COM, and neither the window nor the exporter initialises it
// on the renderer's behalf. Once per process is enough; a different apartment model already in
// place is not an error, because Direct2D works in either.
void initialise_com_once() {
  struct Once {
    Once() { ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE); }
  };
  static Once once;
}

}  // namespace

D2dFactory D2dFactory::create() {
  initialise_com_once();

  D2dFactory factory;
  const auto create_factory =
      reinterpret_cast<CreateFactoryFn>(system_proc(L"d2d1.dll", "D2D1CreateFactory"));
  if (create_factory == nullptr) {
    throw SystemLibraryMissing("Direct2D is not available (d2d1.dll could not be loaded)");
  }
  const HRESULT hr =
      create_factory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr,
                     reinterpret_cast<void**>(factory.factory_.GetAddressOf()));
  if (FAILED(hr)) {
    throw_hresult("Direct2D factory creation", hr);
  }
  const HRESULT wic = ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                         IID_PPV_ARGS(factory.wic_.GetAddressOf()));
  if (FAILED(wic)) {
    throw_hresult("WIC imaging factory creation", wic);
  }
  return factory;
}

}  // namespace ofd::render
