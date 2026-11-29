#include "project6/descriptor_writes.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace project6::rhi {

namespace {

constexpr std::uint32_t slots_per_word = std::numeric_limits<std::uint64_t>::digits;

void append_slot(std::vector<DescriptorRange>& ranges, std::uint32_t slot) {
    if (!ranges.empty() && ranges.back().first + ranges.back().count == slot) {
        ++ranges.back().count;
    } else {
        ranges.push_back({slot, 1});
    }
}

bool valid_range(DescriptorRange range, std::uint32_t capacity) {
    return range.count && range.first < capacity && range.count <= capacity - range.first;
}

} // namespace

DescriptorWrites::DescriptorWrites(std::uint32_t capacity)
    : capacity_(capacity),
      words_(capacity / slots_per_word + (capacity % slots_per_word != 0)) {
    if (capacity == 0) {
        throw std::invalid_argument("A descriptor table must have at least one slot");
    }
    dirty_words_.reserve(words_.size());
}

void DescriptorWrites::notify(DescriptorRange range) {
    if (!valid_range(range, capacity_)) {
        throw std::out_of_range("Descriptor notification range is empty or out of bounds");
    }
    const std::lock_guard lock(mutex_);
    while (range.count) {
        const auto word_index = range.first / slots_per_word;
        const auto start = range.first % slots_per_word;
        const auto count = std::min(range.count, slots_per_word - start);
        auto& word = words_[word_index];
        if (!word) {
            dirty_words_.push_back(word_index);
        }
        const auto mask = std::numeric_limits<std::uint64_t>::max() >> (slots_per_word - count);
        word |= mask << start;
        range.first += count;
        range.count -= count;
    }
}

std::vector<DescriptorRange> DescriptorWrites::take() {
    const std::lock_guard lock(mutex_);
    std::sort(dirty_words_.begin(), dirty_words_.end());
    std::vector<DescriptorRange> ranges;
    ranges.reserve(dirty_words_.size());
    for (const auto index : dirty_words_) {
        for (auto bits = words_[index]; bits; bits &= bits - 1) {
            const auto slot = index * slots_per_word + std::countr_zero(bits);
            append_slot(ranges, static_cast<std::uint32_t>(slot));
        }
    }
    for (const auto index : dirty_words_) {
        words_[index] = 0;
    }
    dirty_words_.clear();
    return ranges;
}

std::vector<DescriptorRange> find_unreported_descriptor_writes(
    std::span<const std::byte> before, std::span<const std::byte> after,
    std::size_t bytes_per_slot, std::span<const DescriptorRange> reported) {
    if (!bytes_per_slot || before.size() != after.size() ||
        before.size() % bytes_per_slot || before.size() / bytes_per_slot > UINT32_MAX) {
        throw std::invalid_argument("Descriptor snapshots must have matching complete records");
    }
    const auto capacity = static_cast<std::uint32_t>(before.size() / bytes_per_slot);
    std::uint32_t end = 0;
    for (auto range : reported) {
        if (!valid_range(range, capacity) || range.first < end) {
            throw std::invalid_argument("Descriptor notification ranges must be ordered and disjoint");
        }
        end = range.first + range.count;
    }

    std::vector<DescriptorRange> missing;
    auto report = reported.begin();
    for (std::uint32_t slot = 0; slot < capacity; ++slot) {
        if (report != reported.end() && slot == report->first + report->count) {
            ++report;
        }
        if (report != reported.end() && slot >= report->first) {
            continue;
        }
        const auto offset = slot * bytes_per_slot;
        if (std::memcmp(before.data() + offset, after.data() + offset, bytes_per_slot) != 0) {
            append_slot(missing, slot);
        }
    }
    return missing;
}

} // namespace project6::rhi
