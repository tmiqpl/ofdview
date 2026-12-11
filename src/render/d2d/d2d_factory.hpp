#pragma once

// The Direct2D factory the viewer draws with, and the WIC factory its pictures are decoded --
// and a page exported -- through. Both are device-independent resources: nothing here needs a
// Direct3D device, an ID2D1Device or a swap chain, which is why the viewer's executables import
// no Direct3D DLL at all.
//
// One factory per backend is enough: the geometries and stroke styles it makes are shareable
// between every render target it creates, and a render target carries its own device.

#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>

namespace ofd::render {

class D2dFactory {
 public:
  // Creates both factories, initialising COM for the thread on the way -- a different apartment
  // already in place is not an error, because Direct2D works in either. Throws RenderError
  // (declared in render_error.hpp) when either cannot be made.
  static D2dFactory create();

  ID2D1Factory* factory() const noexcept { return factory_.Get(); }
  IWICImagingFactory* wic() const noexcept { return wic_.Get(); }

 private:
  // Declared before the COM objects so they are released before this apartment reference.
  struct Apartment {
    Apartment();
    ~Apartment();
    Apartment(Apartment&& other) noexcept;
    Apartment(const Apartment&) = delete;
    Apartment& operator=(const Apartment&) = delete;
    bool owned{false};
  } apartment_;
  Microsoft::WRL::ComPtr<ID2D1Factory> factory_;
  Microsoft::WRL::ComPtr<IWICImagingFactory> wic_;
};

}  // namespace ofd::render
