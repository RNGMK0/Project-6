#pragma once

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <memory>

namespace project6::windows_host {

inline constexpr GUID scarlett_storage_factory_iid{
    0x62959d11, 0xd45f, 0x4884, {0xa0, 0xa3, 0xf7, 0x86, 0x2e, 0xa2, 0x43, 0xae}};
inline constexpr std::uint32_t scarlett_startup_staging_bytes = 32u * 1024 * 1024;

// Host-owned handle for the verified operation. The Windows factory is never
// returned as an Xbox COM pointer because the two vtable layouts differ.
class StorageStagingFactory {
public:
    virtual ~StorageStagingFactory() = default;
    virtual HRESULT set_staging_buffer_size(std::uint32_t bytes) noexcept = 0;
};

using StorageFactoryPtr = std::unique_ptr<StorageStagingFactory>;
using OpenStorageFactory = HRESULT (*)(void* context, StorageFactoryPtr& factory) noexcept;

HRESULT acquire_scarlett_storage_factory(const GUID* iid, StorageFactoryPtr* factory,
                                         OpenStorageFactory open, void* context) noexcept;

// Context points to an absolute path to the Microsoft DirectStorage DLL.
HRESULT open_windows_storage_factory(void* context, StorageFactoryPtr& factory) noexcept;

} // namespace project6::windows_host
