#include "project6/windows_game_input.hpp"

#include <iostream>
#include <stdexcept>

using namespace project6::windows_host;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

int main() {
    try {
        GamepadState state{};
        state.buttons = 123;
        GameInputAdapter invalid(L"C:\\GameInput.dll");
        require(invalid.current_gamepad(state).status == InputStatus::InvalidArgument && state.buttons == 0,
                "Invalid input must clear the output and reject a provider path");

        GameInputAdapter missing(L"project6-gameinput-test-missing.dll");
        require(missing.current_gamepad(state).status == InputStatus::MissingProvider,
                "A missing Windows provider must report MissingProvider");

        GameInputAdapter wrong(L"kernel32.dll");
        require(wrong.status().status == InputStatus::MissingExport,
                "A module without the named factory must report MissingExport");

        for (int pass = 0; pass < 2; ++pass) {
            GameInputAdapter native;
            const auto opened = native.status();
            if (opened.status == InputStatus::MissingProvider || opened.status == InputStatus::MissingExport) {
                std::cout << "Input contract failures passed. The Windows SDK v0 runtime is unavailable.\n";
                return 77;
            }
            if (opened.status != InputStatus::Ready) {
                std::cerr << "Native GameInput factory HRESULT 0x" << std::hex
                          << static_cast<std::uint32_t>(opened.native_code) << '\n';
                return 1;
            }
            const auto sample = native.current_gamepad(state);
            require(sample.status == InputStatus::Ready || sample.status == InputStatus::NoReading,
                    "Native GameInput query must return a reading or report no attached gamepad");
        }
        std::cout << "Verified native GameInput acquisition, gamepad query, release, and reopen.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
