#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace project6::rhi {

// Borrows one linear RGBA8 subresource. The caller owns the backing bytes.
// The byte offset and pitch refer to the CPU source. The last row may end
// at the end of the span without storing padding after its pixel bytes.
class LinearRgba8View {
public:
    LinearRgba8View(std::span<const std::byte> bytes, std::uint32_t width, std::uint32_t height,
                    std::size_t byte_offset, std::size_t row_pitch);

    [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
    [[nodiscard]] std::size_t row_bytes() const noexcept { return row_bytes_; }
    [[nodiscard]] std::size_t row_pitch() const noexcept { return row_pitch_; }
    [[nodiscard]] std::span<const std::byte> row(std::uint32_t index) const;

private:
    std::span<const std::byte> bytes_;
    std::uint32_t width_;
    std::uint32_t height_;
    std::size_t row_pitch_;
    std::size_t row_bytes_;
};

} // namespace project6::rhi
