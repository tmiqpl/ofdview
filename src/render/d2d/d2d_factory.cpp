#include "render/d2d/d2d_factory.hpp"
#include "render/d2d/d2d_support.hpp"

#include <utility>

#include "render/render_error.hpp"
#include "render/system_module.hpp"

namespace ofd::render {
namespace {

// `D2D1CreateFactory` as d2d1.dll exports it. The function is resolved at run time rather than
// linked, so a host that never creates this backend never maps the DLL (see system_module.hpp).
using CreateFactoryFn = HRESULT(STDMETHODCALLTYPE*)(D2D1_FACTORY_TYPE factory_type, REFIID iid,
                                                    const D2D1_FACTORY_OPTIONS* options,
                                                    void** factory);

}  // namespace

D2dFactory::Apartment::Apartment() {
  const HRESULT result = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  if (FAILED(result) && result != RPC_E_CHANGED_MODE) {
    throw_hresult("COM apartment initialization", result);
  }
  owned = SUCCEEDED(result);
}

D2dFactory::Apartment::~Apartment() {
  if (owned) {
    ::CoUninitialize();
  }
}

D2dFactory::Apartment::Apartment(Apartment&& other) noexcept
    : owned(std::exchange(other.owned, false)) {}

D2dFactory D2dFactory::create() {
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
