#include "render/d2d/dwrite_memory_fonts.hpp"

#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>

#include <wrl/implements.h>

#include "render/d2d/d2d_support.hpp"

namespace ofd::render {
namespace {

using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using FontData = std::shared_ptr<const std::vector<std::byte>>;
using Key = std::uint64_t;

class FontStream final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IDWriteFontFileStream> {
 public:
  explicit FontStream(FontData data) noexcept : data_(std::move(data)) {}

  HRESULT STDMETHODCALLTYPE ReadFileFragment(const void** fragment, UINT64 offset, UINT64 size,
                                              void** context) override {
    if (fragment == nullptr || context == nullptr) return E_POINTER;
    *fragment = nullptr;
    *context = nullptr;
    if (offset > data_->size() || size > data_->size() - offset) return E_FAIL;
    *fragment = data_->data() + static_cast<std::size_t>(offset);
    return S_OK;
  }
  void STDMETHODCALLTYPE ReleaseFileFragment(void*) override {}
  HRESULT STDMETHODCALLTYPE GetFileSize(UINT64* size) override {
    *size = data_->size();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetLastWriteTime(UINT64* time) override {
    *time = 0;
    return E_NOTIMPL;
  }

 private:
  FontData data_;
};

class SingleFile final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IDWriteFontFileEnumerator> {
 public:
  explicit SingleFile(ComPtr<IDWriteFontFile> file) noexcept : next_(std::move(file)) {}

  HRESULT STDMETHODCALLTYPE MoveNext(BOOL* has_current) override {
    current_ = std::move(next_);
    *has_current = current_ != nullptr;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetCurrentFontFile(IDWriteFontFile** file) override {
    return current_ != nullptr ? current_.CopyTo(file) : E_FAIL;
  }

 private:
  ComPtr<IDWriteFontFile> next_;
  ComPtr<IDWriteFontFile> current_;
};

}  // namespace

class DwriteMemoryFonts::Loader final
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IDWriteFontFileLoader,
                          IDWriteFontCollectionLoader> {
 public:
  Key add(const FontData& source) {
    const std::lock_guard<std::mutex> hold(lock_);
    const Key key = next_++;
    sources_.emplace(key, source);
    return key;
  }
  void erase(Key key) {
    const std::lock_guard<std::mutex> hold(lock_);
    sources_.erase(key);
  }
  void clear() {
    const std::lock_guard<std::mutex> hold(lock_);
    sources_.clear();
  }

  HRESULT STDMETHODCALLTYPE CreateStreamFromKey(const void* file_key, UINT32 size,
                                                 IDWriteFontFileStream** stream) override {
    if (stream == nullptr) return E_POINTER;
    *stream = nullptr;
    if (file_key == nullptr || size != sizeof(Key)) return E_INVALIDARG;
    Key key = 0;
    std::memcpy(&key, file_key, sizeof(key));
    FontData data;
    {
      const std::lock_guard<std::mutex> hold(lock_);
      const auto found = sources_.find(key);
      if (found == sources_.end()) return E_FAIL;
      data = found->second.lock();
    }
    if (data == nullptr) return E_FAIL;
    auto made = Make<FontStream>(std::move(data));
    if (made == nullptr) return E_OUTOFMEMORY;
    *stream = made.Detach();
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE CreateEnumeratorFromKey(IDWriteFactory* factory, const void* key,
                                                      UINT32 size,
                                                      IDWriteFontFileEnumerator** files) override {
    if (files == nullptr) return E_POINTER;
    *files = nullptr;
    if (key == nullptr || size != sizeof(Key)) return E_INVALIDARG;
    ComPtr<IDWriteFontFile> file;
    const HRESULT hr = factory->CreateCustomFontFileReference(key, size, this, file.GetAddressOf());
    if (FAILED(hr)) return hr;
    auto made = Make<SingleFile>(std::move(file));
    if (made == nullptr) return E_OUTOFMEMORY;
    *files = made.Detach();
    return S_OK;
  }

 private:
  std::mutex lock_;
  std::unordered_map<Key, std::weak_ptr<const std::vector<std::byte>>> sources_;
  Key next_{0};
};

DwriteMemoryFonts::DwriteMemoryFonts(IDWriteFactory* factory)
    : factory_(factory), loader_(Make<Loader>()) {
  if (loader_ == nullptr) throw_hresult("DirectWrite memory font loader allocation", E_OUTOFMEMORY);
  check(factory_->RegisterFontFileLoader(loader_.Get()), "IDWriteFactory::RegisterFontFileLoader");
  const HRESULT hr = factory_->RegisterFontCollectionLoader(loader_.Get());
  if (FAILED(hr)) {
    factory_->UnregisterFontFileLoader(loader_.Get());
    throw_hresult("IDWriteFactory::RegisterFontCollectionLoader", hr);
  }
}

DwriteMemoryFonts::~DwriteMemoryFonts() {
  factory_->UnregisterFontCollectionLoader(loader_.Get());
  factory_->UnregisterFontFileLoader(loader_.Get());
}

DwriteMemoryFonts::Font DwriteMemoryFonts::load(std::span<const std::byte> bytes) {
  Font font;
  font.source = std::make_shared<const std::vector<std::byte>>(bytes.begin(), bytes.end());
  const Key key = loader_->add(font.source);
  ComPtr<IDWriteFontFile> file;
  BOOL supported = FALSE;
  DWRITE_FONT_FILE_TYPE file_type{};
  DWRITE_FONT_FACE_TYPE face_type{};
  UINT32 count = 0;
  if (FAILED(factory_->CreateCustomFontFileReference(&key, sizeof(key), loader_.Get(),
                                                     file.GetAddressOf())) ||
      FAILED(file->Analyze(&supported, &file_type, &face_type, &count)) || !supported || count == 0 ||
      FAILED(factory_->CreateFontFace(face_type, 1, file.GetAddressOf(), 0,
                                       DWRITE_FONT_SIMULATIONS_NONE, font.face.GetAddressOf()))) {
    loader_->erase(key);
    return {};
  }

  // A name allows style selection and synthetic italic, but the exact face remains usable by
  // glyph index even if DirectWrite cannot build a collection from a nameless subset.
  if (FAILED(factory_->CreateCustomFontCollection(loader_.Get(), &key, sizeof(key),
                                                  font.collection.GetAddressOf()))) {
    font.collection.Reset();
  }
  return font;
}

void DwriteMemoryFonts::clear() { loader_->clear(); }

}  // namespace ofd::render
