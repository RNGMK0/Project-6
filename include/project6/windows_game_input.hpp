#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

namespace project6::windows_host {

enum class InputStatus { Ready, NoReading, InvalidArgument, MissingProvider, MissingExport, Failed };

struct InputResult {
    InputStatus status;
    std::int32_t native_code;
};

struct GamepadState {
    std::uint32_t buttons;
    std::array<float, 2> triggers;
    std::array<float, 2> left_stick;
    std::array<float, 2> right_stick;
};

class GameInputAdapter {
public:
    // Dependency names are resolved in System32. An explicit name lets a host
    // probe an unavailable provider without changing the installed runtime.
    explicit GameInputAdapter(std::wstring_view module = L"GameInput.dll");
    ~GameInputAdapter();
    [[nodiscard]] InputResult status() const noexcept;
    [[nodiscard]] InputResult current_gamepad(GamepadState& state) const noexcept;

private:
    struct Implementation;
    std::unique_ptr<Implementation> impl_;
};

} // namespace project6::windows_host
