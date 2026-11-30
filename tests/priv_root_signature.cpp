#include "project6/priv_root_signature.hpp"

#include <initializer_list>
#include <iostream>
#include <stdexcept>

namespace {

using project6::inspection::decode_priv_direct_root_signature;
using project6::inspection::PrivDirectParameterKind;
using project6::inspection::PrivDirectRootParameter;

using Bytes = std::vector<std::byte>;

Bytes bytes(std::initializer_list<unsigned> values) {
    Bytes result;
    result.reserve(values.size());
    for (const auto value : values) {
        result.push_back(static_cast<std::byte>(value));
    }
    return result;
}

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void rejects(const Bytes& payload, const char* message) {
    try {
        (void)decode_priv_direct_root_signature(payload);
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error(message);
}

void verify_direct_records() {
    // Authored payloads with distinct cache bytes, direct register encodings,
    // and varying lengths in the verified zero-padding field.
    const auto payload = bytes({0xdc, 0xe2, 3, 1, 0, 0x5f, 0xa7, 0, 0xd1, 0x7f, 0x32, 0, 0xe3, 0x9a, 0, 0, 0});
    const auto decoded = decode_priv_direct_root_signature(payload);
    const std::vector<PrivDirectRootParameter> expected{
        {PrivDirectParameterKind::Constants32, 255, 0, 20},
        {PrivDirectParameterKind::ShaderResource, 0, 3},
        {PrivDirectParameterKind::UnorderedAccess, 619, 2},
    };
    require(decoded.allow_input_assembler && decoded.parameters == expected, "Direct PRIV parameters did not decode");

    const auto empty = decode_priv_direct_root_signature(bytes({0xdc, 0xe2, 0, 0, 0, 0x23, 0x7a, 0}));
    require(!empty.allow_input_assembler && empty.parameters.empty(), "Empty compact root signature did not decode");

    const auto limit = bytes({0xdc, 0xe2, 3, 0, 0, 0, 0, 0, 0x7d, 0, 0x7d, 1, 0x02, 0});
    require(decode_priv_direct_root_signature(limit).parameters.size() == 3, "Rejected an exactly 64-DWORD signature");
}

void verify_rejections() {
    const auto valid = bytes({0xdc, 0xe2, 1, 0, 0, 0x26, 0x83, 0, 0x32, 0, 0, 0});
    for (std::size_t length = 0; length < 10; ++length) {
        rejects(Bytes(valid.begin(), valid.begin() + length), "Accepted truncated compact PRIV data");
    }

    const auto reject_changed = [&](std::size_t offset, std::byte value, const char* label) {
        auto payload = valid;
        payload[offset] = value;
        rejects(payload, label);
    };
    reject_changed(1, std::byte{0xc2}, "Accepted invalid compact PRIV magic");
    reject_changed(3, std::byte{2}, "Accepted an unsupported root signature flag");
    reject_changed(4, std::byte{1}, "Accepted high root signature flag bits");
    reject_changed(7, std::byte{1}, "Accepted an unsupported static sampler");
    reject_changed(8, std::byte{0x30}, "Accepted an unsupported descriptor table");
    reject_changed(8, std::byte{0x3e}, "Accepted unverified root descriptor bits");
    reject_changed(8, std::byte{1}, "Accepted zero root constants");
    reject_changed(10, std::byte{1}, "Accepted nonzero trailing data");

    auto long_tail = valid;
    long_tail.resize(valid.size() + 2);
    rejects(long_tail, "Accepted a trailing field longer than three padding bytes");
    rejects(bytes({0xdc, 0xe2, 3, 0, 0, 0, 0, 0, 0x7d, 0, 0x7d, 1, 0x0d, 2}),
            "Accepted a root signature exceeding the 64-DWORD limit");
}

} // namespace

int main() {
    try {
        verify_direct_records();
        verify_rejections();
        std::cout << "Verified compact PRIV root SRV, UAV, and 32-bit constant decoding\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
