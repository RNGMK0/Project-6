#include "project6/windows_storage.hpp"

#include <utility>

#if defined(PROJECT6_HAS_DSTORAGE_SDK)
#include <dstorage.h>

#include <bit>
#include <new>
#endif

namespace project6::windows_host {

HRESULT acquire_scarlett_storage_factory(const GUID* iid, StorageFactoryPtr* factory,
                                         OpenStorageFactory open, void* context) noexcept {
    if (!factory) return E_POINTER;
    factory->reset();
    if (!iid || !open) return E_INVALIDARG;
    if (!IsEqualGUID(*iid, scarlett_storage_factory_iid)) return E_NOINTERFACE;

    StorageFactoryPtr candidate;
    const HRESULT status = open(context, candidate);
    if (FAILED(status)) return status;
    if (status != S_OK || !candidate) return E_UNEXPECTED;
    *factory = std::move(candidate);
    return S_OK;
}

#if defined(PROJECT6_HAS_DSTORAGE_SDK)
namespace {

class NativeStorageFactory final : public StorageStagingFactory {
public:
    ~NativeStorageFactory() override {
        if (factory) factory->Release();
        if (module) FreeLibrary(module);
    }

    HRESULT set_staging_buffer_size(std::uint32_t bytes) noexcept override {
        return factory->SetStagingBufferSize(bytes);
    }

    HMODULE module{};
    IDStorageFactory* factory{};
};

} // namespace
#endif

HRESULT open_windows_storage_factory(void* context, StorageFactoryPtr& factory) noexcept {
    factory.reset();
    const auto* dll = static_cast<const std::filesystem::path*>(context);
    if (!dll || !dll->is_absolute()) return E_INVALIDARG;
#if defined(PROJECT6_HAS_DSTORAGE_SDK)
    auto native = std::unique_ptr<NativeStorageFactory>(new (std::nothrow) NativeStorageFactory);
    if (!native) return E_OUTOFMEMORY;
    native->module = LoadLibraryExW(dll->c_str(), nullptr,
                                   LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!native->module) return HRESULT_FROM_WIN32(GetLastError());

    const auto address = GetProcAddress(native->module, "DStorageGetFactory");
    if (!address) return HRESULT_FROM_WIN32(GetLastError());
    const auto get_factory = std::bit_cast<decltype(&DStorageGetFactory)>(address);
    void* result = nullptr;
    const HRESULT status = get_factory(__uuidof(IDStorageFactory), &result);
    native->factory = static_cast<IDStorageFactory*>(result);
    if (FAILED(status)) return status;
    if (status != S_OK || !native->factory) return E_UNEXPECTED;
    factory = std::move(native);
    return S_OK;
#else
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
#endif
}

} // namespace project6::windows_host
