#include "project6/linear_texture.hpp"

#include <limits>
#include <stdexcept>

namespace project6::rhi {

LinearRgba8View::LinearRgba8View(std::span<const std::byte> bytes, std::uint32_t width,
                               std::uint32_t height, std::size_t byte_offset, std::size_t row_pitch)
    : bytes_(bytes), width_(width), height_(height), row_pitch_(row_pitch), row_bytes_(0) {
    constexpr std::size_t pixel_bytes = 4;
    if (width == 0 || height == 0) {
        throw std::invalid_argument("Linear RGBA8 texture dimensions must be nonzero");
    }
    if (width > std::numeric_limits<std::size_t>::max() / pixel_bytes) {
        throw std::length_error("Linear RGBA8 row size exceeds addressable bytes");
    }
    row_bytes_ = static_cast<std::size_t>(width) * pixel_bytes;
    if (row_pitch < row_bytes_) {
        throw std::invalid_argument("Linear RGBA8 row pitch is smaller than the pixel row");
    }

    // Reserve the last row's pixel bytes before bounding the preceding strides.
    if (byte_offset > bytes.size() || row_bytes_ > bytes.size() - byte_offset ||
        height - 1 > (bytes.size() - byte_offset - row_bytes_) / row_pitch) {
        throw std::out_of_range("Linear RGBA8 texture lies outside its source bytes");
    }
    bytes_ = bytes.subspan(byte_offset);
}

std::span<const std::byte> LinearRgba8View::row(std::uint32_t index) const {
    if (index >= height_) {
        throw std::out_of_range("Linear RGBA8 texture row index is out of bounds");
    }
    return bytes_.subspan(static_cast<std::size_t>(index) * row_pitch_, row_bytes_);
}

} // namespace project6::rhi
