#pragma once

#include <utility>

namespace project6::rhi::detail {

// One-shot failure injection for the copy-queue regression tests.
enum class CopyTestFailure { None, BeforeExecute, Signal };
#if defined(PROJECT6_COPY_FAULT_TESTING)
inline thread_local CopyTestFailure copy_test_failure = CopyTestFailure::None;
inline CopyTestFailure take_copy_test_failure() noexcept {
    return std::exchange(copy_test_failure, CopyTestFailure::None);
}
#else
constexpr CopyTestFailure take_copy_test_failure() noexcept { return CopyTestFailure::None; }
#endif

} // namespace project6::rhi::detail
