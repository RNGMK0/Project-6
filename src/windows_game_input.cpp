#include "project6/windows_game_input.hpp"

#include <windows.h>
#include <GameInput.h>
#include <wrl/client.h>

#include <algorithm>
#include <bit>
#include <string>

namespace project6::windows_host {
namespace {

InputResult result(InputStatus status, HRESULT hr) noexcept {
    return {status, static_cast<std::int32_t>(hr)};
}

bool valid_module_name(std::wstring_view name) noexcept {
    return name.size() > 4 && name.ends_with(L".dll") && std::ranges::all_of(name, [](wchar_t c) {
        return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
               (c >= L'0' && c <= L'9') || c == L'-' || c == L'_' || c == L'.';
    });
}

} // namespace

struct GameInputAdapter::Implementation {
    HMODULE module = nullptr;
    Microsoft::WRL::ComPtr<IGameInput> input;
    InputResult open_result{};

    ~Implementation() {
        input.Reset();
        if (module) FreeLibrary(module);
    }
};

GameInputAdapter::GameInputAdapter(std::wstring_view name) : impl_(std::make_unique<Implementation>()) {
    if (!valid_module_name(name)) {
        impl_->open_result = result(InputStatus::InvalidArgument, E_INVALIDARG);
        return;
    }
    impl_->module = LoadLibraryExW(std::wstring(name).c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!impl_->module) {
        const auto error = GetLastError();
        impl_->open_result = result(error == ERROR_MOD_NOT_FOUND ? InputStatus::MissingProvider : InputStatus::Failed,
                                    HRESULT_FROM_WIN32(error));
        return;
    }
    const auto address = GetProcAddress(impl_->module, "GameInputCreate");
    if (!address) {
        impl_->open_result = result(InputStatus::MissingExport, HRESULT_FROM_WIN32(GetLastError()));
        return;
    }
    const auto create = std::bit_cast<decltype(&GameInputCreate)>(address);
    const HRESULT hr = create(impl_->input.GetAddressOf());
    impl_->open_result = SUCCEEDED(hr) && impl_->input ? result(InputStatus::Ready, hr) :
        result(InputStatus::Failed, FAILED(hr) ? hr : E_UNEXPECTED);
}

GameInputAdapter::~GameInputAdapter() = default;

InputResult GameInputAdapter::status() const noexcept { return impl_->open_result; }

InputResult GameInputAdapter::current_gamepad(GamepadState& state) const noexcept {
    state = {};
    if (status().status != InputStatus::Ready) return status();
    Microsoft::WRL::ComPtr<IGameInputReading> reading;
    const HRESULT hr = impl_->input->GetCurrentReading(GameInputKindGamepad, nullptr, reading.GetAddressOf());
    if (hr == GAMEINPUT_E_READING_NOT_FOUND) return result(InputStatus::NoReading, hr);
    if (FAILED(hr)) return result(InputStatus::Failed, hr);
    if (!reading) return result(InputStatus::Failed, E_UNEXPECTED);

    GameInputGamepadState native{};
    if (!reading->GetGamepadState(&native)) return result(InputStatus::NoReading, S_FALSE);
    state = {static_cast<std::uint32_t>(native.buttons), {native.leftTrigger, native.rightTrigger},
             {native.leftThumbstickX, native.leftThumbstickY}, {native.rightThumbstickX, native.rightThumbstickY}};
    return result(InputStatus::Ready, S_OK);
}

} // namespace project6::windows_host
