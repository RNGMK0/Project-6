#include "project6/windows_storage.hpp"

#include <iostream>
#include <new>

namespace {

using namespace project6::windows_host;

struct Fixture {
    unsigned opens{};
    unsigned releases{};
    std::uint32_t staging_bytes{};
    HRESULT open_result{S_OK};
    HRESULT staging_result{S_OK};
    bool returns_factory{true};
};

class OwnedFactory final : public StorageStagingFactory {
public:
    explicit OwnedFactory(Fixture& fixture) : fixture_(fixture) {}
    ~OwnedFactory() override { ++fixture_.releases; }

    HRESULT set_staging_buffer_size(std::uint32_t bytes) noexcept override {
        if (SUCCEEDED(fixture_.staging_result)) fixture_.staging_bytes = bytes;
        return fixture_.staging_result;
    }

private:
    Fixture& fixture_;
};

HRESULT open_fixture(void* context, StorageFactoryPtr& factory) noexcept {
    auto& fixture = *static_cast<Fixture*>(context);
    ++fixture.opens;
    if (fixture.returns_factory) {
        factory.reset(new (std::nothrow) OwnedFactory(fixture));
        if (!factory) return E_OUTOFMEMORY;
    }
    return fixture.open_result;
}

bool check(bool condition, const char* label) {
    if (!condition) std::cerr << label << '\n';
    return condition;
}

} // namespace

int main() {
    const GUID title_iid{0x62959d11, 0xd45f, 0x4884, {0xa0, 0xa3, 0xf7, 0x86, 0x2e, 0xa2, 0x43, 0xae}};
    const GUID unknown_iid{};
    Fixture fixture;
    StorageFactoryPtr factory;
    if (!check(acquire_scarlett_storage_factory(&title_iid, &factory, open_fixture, &fixture) == S_OK &&
               factory && fixture.opens == 1, "Acquire title factory IID")) return 1;
    if (!check(factory->set_staging_buffer_size(scarlett_startup_staging_bytes) == S_OK &&
               fixture.staging_bytes == 0x02000000, "Forward the exact title staging size")) return 1;
    fixture.staging_result = E_INVALIDARG;
    if (!check(factory->set_staging_buffer_size(1) == E_INVALIDARG &&
               fixture.staging_bytes == 0x02000000, "Propagate a Windows staging failure")) return 1;
    if (!check(acquire_scarlett_storage_factory(&unknown_iid, &factory, open_fixture, &fixture) == E_NOINTERFACE &&
               !factory && fixture.opens == 1 && fixture.releases == 1, "Reject unknown IID and clear the output")) return 1;

    if (!check(acquire_scarlett_storage_factory(nullptr, &factory, open_fixture, &fixture) == E_INVALIDARG &&
               acquire_scarlett_storage_factory(&title_iid, nullptr, open_fixture, &fixture) == E_POINTER &&
               acquire_scarlett_storage_factory(&title_iid, &factory, nullptr, &fixture) == E_INVALIDARG &&
               !factory && fixture.opens == 1, "Reject invalid arguments before opening native storage")) return 1;

    fixture.open_result = E_ACCESSDENIED;
    if (!check(acquire_scarlett_storage_factory(&title_iid, &factory, open_fixture, &fixture) == E_ACCESSDENIED &&
               !factory && fixture.releases == 2, "Release an object left by a failed provider")) return 1;
    fixture.open_result = S_OK;
    fixture.returns_factory = false;
    if (!check(acquire_scarlett_storage_factory(&title_iid, &factory, open_fixture, &fixture) == E_UNEXPECTED &&
               !factory, "Reject an empty successful acquisition")) return 1;

    std::filesystem::path relative(L"dstorage.dll");
    if (!check(acquire_scarlett_storage_factory(&title_iid, &factory, open_windows_storage_factory, &relative) ==
                   E_INVALIDARG && !factory,
               "Reject a relative DLL path")) return 1;
    return 0;
}
