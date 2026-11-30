// Cooperative Windows host: installs the verified detours, feeds the passive
// session, and drives one game-created grcBuffer through BufferRouting,
// ScarlettRhiBridge and RendererTraceRecorder.
//
// The host is loaded by XCL after the pinned title image is mapped and before
// its entry point runs. It never edits the title file and never changes the
// original engine objects.

#include "project6/cooperative_host.hpp"
#include "project6/rage_runtime.hpp"
#include "project6/renderer_trace_recorder.hpp"
#include "project6/scarlett_rhi_adapter.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace project6;
using namespace project6::rage_runtime;
using namespace project6::scarlett_abi;

// Must match cooperative_hooks.asm (18 qwords, 0x90 bytes).
struct HookContext {
    std::uint64_t rax;
    std::uint64_t rcx;
    std::uint64_t rdx;
    std::uint64_t r8;
    std::uint64_t r9;
    std::uint64_t r10;
    std::uint64_t r11;
    std::uint64_t rsi;
    std::uint64_t rdi;
    std::uint64_t flags;
    std::uint64_t reserved[8];
};

constexpr std::uint32_t kBufferCreateCall = 0x4ec5491;
constexpr std::uint32_t kBufferCreateReturn = 0x4ec5496;
constexpr std::uint32_t kGraphicsRootSrvInstruction = 0x03230e;
constexpr std::uint32_t kGraphicsRootSrvCall = 0x032321;
constexpr std::uint32_t kGraphicsRootSrvResume = 0x032327;
constexpr std::array<std::uint32_t, 4> kReleaseCalls{0x4fafd7f, 0x1b4da37, 0x24736e8, 0x2496d42};
constexpr std::size_t kMaxCandidates = 8;
constexpr std::size_t kMinCandidateBytes = 1024;
constexpr std::size_t kMaxCandidateBytes = 256 * 1024;

extern "C" {
extern std::uint64_t p6_hook_create_target;
extern std::uint64_t p6_hook_release_target;
extern std::uint64_t p6_hook_create_resume;
extern std::uint64_t p6_hook_release_resume_0;
extern std::uint64_t p6_hook_release_resume_1;
extern std::uint64_t p6_hook_release_resume_2;
extern std::uint64_t p6_hook_release_resume_3;
extern std::uint64_t p6_hook_root_resume;
void p6_hook_create_stub();
void p6_hook_release_stub_0();
void p6_hook_release_stub_1();
void p6_hook_release_stub_2();
void p6_hook_release_stub_3();
void p6_hook_root_stub();
}

struct HostState {
    explicit HostState(project6::rhi::Adapter adapter, std::string trace_path, std::string capture_id)
        : device(adapter), bridge(device, options()), trace(std::move(trace_path), std::ios::binary),
          recorder(trace, recorder_options(std::move(capture_id))), host(device, bridge, recorder) {}

    static AdapterActivationOptions options() {
        AdapterActivationOptions value;
        value.opt_in_enabled = true;
        value.build_identity = {ScarlettBuildConstants::kTimeDateStamp, ScarlettBuildConstants::kImageBase,
                                ScarlettBuildConstants::kImageSize,
                                std::string(ScarlettBuildConstants::kSha256)};
        return value;
    }

    static RendererTraceRecorderOptions recorder_options(std::string capture_id) {
        RendererTraceRecorderOptions value;
        value.origin_kind = "live_session";
        value.session_id = "cooperative-live";
        value.origin_id = "xcl-cooperative-host";
        value.capture_run_id = std::move(capture_id);
        value.build_id = "sha256:" + std::string(ScarlettBuildConstants::kSha256);
        value.source = "xcl-cooperative-host:pinned-title";
        return value;
    }

    project6::rhi::Device device;
    ScarlettRhiBridge bridge;
    std::ofstream trace;
    RendererTraceRecorder recorder;
    cooperative::CooperativeHost host;
    const PassiveSession* session = nullptr;
    const std::uint8_t* base = nullptr;
    std::size_t candidates = 0;
    std::uint64_t root_observations = 0;
    std::uint64_t root_mismatches = 0;
    std::string last_root_error;
};

std::unique_ptr<HostState> g_state;
std::mutex g_callbacks;
std::ostream* g_log = nullptr;

void log_line(const std::string& text) {
    if (g_log != nullptr) {
        *g_log << text << '\n';
        g_log->flush();
    }
}

struct InstalledHook {
    std::uint8_t* site = nullptr;
    void* relay = nullptr;
    std::size_t length = 0;
    std::array<std::uint8_t, 8> original{};
};

std::vector<InstalledHook> g_hooks;

void* allocate_hook_relay(const std::uint8_t* next_instruction, const void* target) {
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto next = reinterpret_cast<std::uintptr_t>(next_instruction);
    const auto distance = static_cast<std::uintptr_t>((std::numeric_limits<std::int32_t>::max)());
    const auto minimum = reinterpret_cast<std::uintptr_t>(system.lpMinimumApplicationAddress);
    const auto maximum = reinterpret_cast<std::uintptr_t>(system.lpMaximumApplicationAddress);
    const auto lower = std::max(minimum, next > distance ? next - distance : minimum);
    const auto upper = std::min(maximum, next + distance);
    const auto granularity = static_cast<std::uintptr_t>(system.dwAllocationGranularity);
    for (auto cursor = lower; cursor <= upper;) {
        MEMORY_BASIC_INFORMATION region{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &region, sizeof(region)) == 0) break;
        const auto end = reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize;
        const auto address = (cursor + granularity - 1) & ~(granularity - 1);
        if (region.State == MEM_FREE && address <= upper && address < end &&
            end - address >= system.dwPageSize) {
            void* relay = VirtualAlloc(reinterpret_cast<void*>(address), system.dwPageSize,
                                       MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (relay) {
                // RIP-indirect jump preserves the original stack, arguments and flags.
                std::array<std::uint8_t, 14> code{0xff, 0x25};
                const auto destination = reinterpret_cast<std::uintptr_t>(target);
                std::memcpy(code.data() + 6, &destination, sizeof(destination));
                std::memcpy(relay, code.data(), code.size());
                DWORD previous = 0;
                if (VirtualProtect(relay, code.size(), PAGE_EXECUTE_READ, &previous) &&
                    FlushInstructionCache(GetCurrentProcess(), relay, code.size())) return relay;
                VirtualFree(relay, 0, MEM_RELEASE);
                return nullptr;
            }
        }
        if (end <= cursor) break;
        cursor = end;
    }
    return nullptr;
}

bool install_hook(std::uint32_t rva, void* stub, std::size_t length) {
    if (length < 5 || length > 8 || g_state == nullptr) {
        return false;
    }
    auto* site = const_cast<std::uint8_t*>(g_state->base + rva);
    if (length == 5) {
        std::int32_t original_displacement = 0;
        std::memcpy(&original_displacement, site + 1, sizeof(original_displacement));
        const auto destination = static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(site + 5)) +
            original_displacement;
        const auto expected = rva == kBufferCreateCall ? p6_hook_create_target : p6_hook_release_target;
        if (site[0] != 0xe8 || destination != static_cast<std::int64_t>(expected)) return false;
    } else {
        constexpr std::array<std::uint8_t, 6> root_call{0xff, 0x90, 0x60, 0x01, 0x00, 0x00};
        if (length != root_call.size() || std::memcmp(site, root_call.data(), length) != 0) return false;
    }
    const auto displacement_from_site = [&](const void* target) {
        return static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(target)) -
            static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(site + 5));
    };
    auto displacement64 = displacement_from_site(stub);
    InstalledHook hook;
    if (displacement64 < (std::numeric_limits<std::int32_t>::min)() ||
        displacement64 > (std::numeric_limits<std::int32_t>::max)()) {
        hook.relay = allocate_hook_relay(site + 5, stub);
        if (!hook.relay) {
            log_line("hook site " + std::to_string(rva) + ": no reachable relay for DLL stub");
            return false;
        }
        displacement64 = displacement_from_site(hook.relay);
    }
    hook.site = site;
    hook.length = length;
    std::memcpy(hook.original.data(), site, length);
    DWORD previous = 0;
    if (!VirtualProtect(site, length, PAGE_EXECUTE_READWRITE, &previous)) {
        if (hook.relay) VirtualFree(hook.relay, 0, MEM_RELEASE);
        return false;
    }
    site[0] = 0xE9;
    const auto displacement = static_cast<std::int32_t>(displacement64);
    std::memcpy(site + 1, &displacement, sizeof(displacement));
    for (std::size_t i = 5; i < length; ++i) {
        site[i] = 0x90;
    }
    DWORD ignored = 0;
    VirtualProtect(site, length, previous, &ignored);
    FlushInstructionCache(GetCurrentProcess(), site, length);
    g_hooks.push_back(hook);
    if (hook.relay) log_line("hook site " + std::to_string(rva) + ": reachable relay installed");
    return true;
}

void remove_hooks() {
    for (const auto& hook : g_hooks) {
        DWORD previous = 0;
        if (VirtualProtect(hook.site, hook.length, PAGE_EXECUTE_READWRITE, &previous)) {
            std::memcpy(hook.site, hook.original.data(), hook.length);
            DWORD ignored = 0;
            VirtualProtect(hook.site, hook.length, previous, &ignored);
            FlushInstructionCache(GetCurrentProcess(), hook.site, hook.length);
            if (hook.relay) VirtualFree(hook.relay, 0, MEM_RELEASE);
        }
    }
    g_hooks.clear();
}

struct PendingCreate {
    std::uint64_t invocation = 0;
    const void* object = nullptr;
};
thread_local PendingCreate tls_create;

struct PendingRelease {
    std::uint64_t invocation = 0;
    const void* object = nullptr;
    std::optional<HostResourceId> expected;
    std::uint32_t site = 0;
};
thread_local PendingRelease tls_release;

struct PendingRoot {
    std::uint64_t context = 0;
    std::uint64_t list = 0;
    std::uint64_t gpu = 0;
};
thread_local PendingRoot tls_root;

} // namespace

extern "C" {

static std::uint64_t g_create_calls = 0;

void p6_hook_create_pre(HookContext* context) {
    const std::lock_guard lock(g_callbacks);
    if (g_state == nullptr || context == nullptr || tls_create.invocation != 0) {
        return;
    }
    const auto call_index = ++g_create_calls;
    std::uint64_t invocation = 0;
    const auto status = p6_rage_begin_buffer_v1(g_state->session,
        g_state->base + kBufferCreateReturn, reinterpret_cast<const void*>(context->rcx),
        reinterpret_cast<const void*>(context->rdx), &invocation);
    if (call_index <= 8) {
        log_line("create begin #" + std::to_string(call_index) + " status=" +
                 std::to_string(static_cast<int>(status)));
    }
    if (status == BufferProbeStatus::Accepted) {
        tls_create.invocation = invocation;
        tls_create.object = reinterpret_cast<const void*>(context->rcx);
    }
}

void p6_hook_create_post(HookContext* context) {
    const std::lock_guard lock(g_callbacks);
    if (g_state == nullptr || tls_create.invocation == 0) {
        return;
    }
    const auto invocation = tls_create.invocation;
    const auto* object = tls_create.object;
    tls_create = {};
    if (g_state->host.has_selection() || g_state->candidates >= kMaxCandidates) {
        (void)p6_rage_cancel_buffer_v1(g_state->session, invocation);
        return;
    }
    BufferObservation observation{};
    BufferBinding binding{};
    const auto status = p6_rage_finish_buffer_with_binding_v1(g_state->session,
        g_state->base + kBufferCreateReturn, object, invocation,
        static_cast<std::uint8_t>(context->rax), &observation, &binding);
    static std::uint64_t finishes = 0;
    if (++finishes <= 8) {
        log_line("create finish #" + std::to_string(finishes) + " status=" +
                 std::to_string(static_cast<int>(status)) + " result=" +
                 std::to_string(static_cast<int>(observation.result)) + " bytes=" +
                 std::to_string(observation.backing_bytes) + " usage=" +
                 std::to_string(observation.usage_flags));
    }
    if (status != BufferProbeStatus::Accepted || observation.result != BufferResult::ResourceBearing ||
        observation.usage_flags != 0 || observation.backing_bytes < kMinCandidateBytes ||
        observation.backing_bytes > kMaxCandidateBytes ||
        observation.backing_bytes != observation.resource_width || binding.backing == 0 ||
        binding.gpu_address == 0) {
        return;
    }
    try {
        const auto* bytes = reinterpret_cast<const std::byte*>(static_cast<std::uintptr_t>(binding.backing));
        std::vector<std::byte> copy(observation.backing_bytes);
        std::memcpy(copy.data(), bytes, copy.size());
        const auto id = g_state->host.created(
            ObservedBufferBinding{reinterpret_cast<std::uintptr_t>(object), binding.resource,
                                  GuestCpuAddress{binding.backing}, GuestGpuAddress{binding.gpu_address}},
            copy, "0x4ec5496");
        if (id) {
            ++g_state->candidates;
            log_line("routed buffer object=" + std::to_string(reinterpret_cast<std::uintptr_t>(object)) +
                     " bytes=" + std::to_string(copy.size()) +
                     " resource=" + std::to_string(binding.resource) +
                     " gpu=" + std::to_string(binding.gpu_address));
        }
    } catch (const std::exception& error) {
        log_line(std::string("create routing failed: ") + error.what());
    }
}

void p6_hook_release_pre(HookContext* context, std::uint32_t site) {
    const std::lock_guard lock(g_callbacks);
    if (g_state == nullptr || context == nullptr || site >= kReleaseCalls.size() ||
        tls_release.invocation != 0) {
        return;
    }
    std::uint64_t invocation = 0;
    const auto status = p6_rage_begin_buffer_retirement_v1(g_state->session,
        g_state->base + kReleaseCalls[site] + 5, reinterpret_cast<const void*>(context->rcx),
        &invocation);
    if (status == BufferProbeStatus::Accepted) {
        tls_release.invocation = invocation;
        tls_release.object = reinterpret_cast<const void*>(context->rcx);
        tls_release.expected = g_state->bridge.find_observed_buffer(context->rcx);
        tls_release.site = site;
    }
}

void p6_hook_release_post(HookContext*) {
    const std::lock_guard lock(g_callbacks);
    if (g_state == nullptr || tls_release.invocation == 0) {
        return;
    }
    const auto invocation = tls_release.invocation;
    const auto* object = tls_release.object;
    const auto site = tls_release.site;
    const auto expected = tls_release.expected;
    tls_release = {};
    BufferRetirement retirement{};
    const auto status = p6_rage_finish_buffer_retirement_v1(g_state->session,
        g_state->base + kReleaseCalls[site] + 5, object, invocation, &retirement);
    if (status != BufferProbeStatus::Accepted) {
        return;
    }
    try {
        if (expected) {
            constexpr std::array<std::string_view, 4> return_rvas{
                "0x4fafd84", "0x1b4da3c", "0x24736ed", "0x2496d47"};
            g_state->host.released(*expected, return_rvas[site], 0, &retirement);
        }
    } catch (const std::exception& error) {
        log_line(std::string("release routing failed: ") + error.what());
    }
}

void p6_hook_root_pre(HookContext* context) {
    if (context == nullptr) {
        return;
    }
    tls_root.context = context->rsi;
    tls_root.list = context->rdi;
    tls_root.gpu = context->r8;
}

void p6_hook_root_post(HookContext*) {
    const std::lock_guard lock(g_callbacks);
    if (g_state == nullptr || g_state->host.has_selection()) {
        return;
    }
    const auto context = tls_root.context;
    const auto list = tls_root.list;
    const auto gpu = tls_root.gpu;
    tls_root = {};
    GraphicsRootSrvObservation observation{};
    const auto status = p6_rage_observe_first_graphics_root_srv_v1(g_state->session,
        g_state->base + kGraphicsRootSrvInstruction,
        reinterpret_cast<const void*>(static_cast<std::uintptr_t>(context)),
        reinterpret_cast<const void*>(static_cast<std::uintptr_t>(list)), 0, 0,
        gpu, &observation);
    if (status != DrawProbeStatus::Observed) {
        ++g_state->root_mismatches;
        return;
    }
    ++g_state->root_observations;
    try {
        if (g_state->host.bind(observation.guest_gpu_address)) {
            log_line("native bind selected gpu=" + std::to_string(observation.guest_gpu_address));
            g_state->recorder.flush();
        }
    } catch (const std::exception& error) {
        log_line(std::string("native bind failed: ") + error.what());
    }
}

__declspec(dllexport) int p6_cooperative_attach_v1(const wchar_t* title_path, const void* title_base,
                                                   const wchar_t* trace_path) {
    const std::lock_guard lock(g_callbacks);
    if (g_state || title_path == nullptr || title_base == nullptr || trace_path == nullptr) {
        return 1;
    }
    PassiveSession* session = nullptr;
    const auto rollback = [&] {
        remove_hooks();
        if (session) p6_rage_close_passive_session_v1(session);
        g_state.reset();
        g_log = nullptr;
    };
    try {
        ProbeReport report{};
        const auto status = p6_rage_open_passive_session_v1(title_path, title_base, &session, &report);
        if (status != ProbeStatus::Verified || session == nullptr) {
            return 100 + static_cast<int>(status);
        }
        const auto adapter = [] {
            const char* value = std::getenv("P6_COOPERATIVE_HARDWARE");
            return value != nullptr && std::strcmp(value, "1") == 0 ? project6::rhi::Adapter::Hardware
                                                                    : project6::rhi::Adapter::Warp;
        }();
        const auto* capture_env = std::getenv("P6_COOPERATIVE_CAPTURE_ID");
        const std::string capture_id = capture_env != nullptr ? capture_env : "capture-live-0001";
        const auto* log_env = std::getenv("P6_COOPERATIVE_LOG");
        const std::string log_path = log_env != nullptr ? log_env : std::string();
        auto state = std::make_unique<HostState>(adapter, std::filesystem::path(trace_path).string(),
                                                 capture_id);
        state->session = session;
        state->base = static_cast<const std::uint8_t*>(title_base);
        if (!state->trace.good()) {
            p6_rage_close_passive_session_v1(session);
            return 2;
        }
        state->recorder.flush();
        if (!log_path.empty()) {
            static std::ofstream log_file(log_path, std::ios::binary | std::ios::trunc);
            g_log = &log_file;
        }
        g_state = std::move(state);
        g_hooks.reserve(kReleaseCalls.size() + 2);

        const auto base = reinterpret_cast<std::uintptr_t>(title_base);
        if (std::getenv("P6_COOPERATIVE_NO_HOOKS") != nullptr) {
            log_line("attached without hooks (isolation mode)");
            return 0;
        }
        p6_hook_create_target = base + 0x4ec54f0;
        p6_hook_release_target = base + 0x4fafda0;
        p6_hook_create_resume = base + kBufferCreateReturn;
        p6_hook_release_resume_0 = base + kReleaseCalls[0] + 5;
        p6_hook_release_resume_1 = base + kReleaseCalls[1] + 5;
        p6_hook_release_resume_2 = base + kReleaseCalls[2] + 5;
        p6_hook_release_resume_3 = base + kReleaseCalls[3] + 5;
        p6_hook_root_resume = base + kGraphicsRootSrvResume;

        const char* only = std::getenv("P6_COOPERATIVE_HOOKS");
        const std::string mode = only != nullptr ? only : "all";
        const bool want_create = mode == "all" || mode.find("create") != std::string::npos;
        const bool want_root = mode == "all" || mode.find("root") != std::string::npos;
        const bool want_release = mode == "all" || mode.find("release") != std::string::npos;
        if (want_create && !install_hook(kBufferCreateCall, reinterpret_cast<void*>(&p6_hook_create_stub), 5)) {
            rollback();
            return 3;
        }
        if (want_root && !install_hook(kGraphicsRootSrvCall, reinterpret_cast<void*>(&p6_hook_root_stub), 6)) {
            rollback();
            return 3;
        }
        const std::array<void*, 4> release_stubs{reinterpret_cast<void*>(&p6_hook_release_stub_0),
                                                 reinterpret_cast<void*>(&p6_hook_release_stub_1),
                                                 reinterpret_cast<void*>(&p6_hook_release_stub_2),
                                                 reinterpret_cast<void*>(&p6_hook_release_stub_3)};
        if (want_release) {
            const auto* site_env = std::getenv("P6_COOPERATIVE_RELEASE_SITE");
            const int only_site = site_env != nullptr ? std::atoi(site_env) : -1;
            for (std::size_t i = 0; i < kReleaseCalls.size(); ++i) {
                // Site 1 (0x1b4da37, embedded-context cleanup) does not carry a
                // grcBuffer object in RCX and stalls the title; leave it out.
                if (only_site >= 0 && static_cast<int>(i) != only_site) {
                    continue;
                }
                if (i == 1) {
                    continue;
                }
                if (!install_hook(kReleaseCalls[i], release_stubs[i], 5)) {
                    rollback();
                    return 3;
                }
            }
        }
        log_line("attached base=0x" + std::to_string(base) + " adapter=" +
                 (adapter == project6::rhi::Adapter::Hardware ? "hardware" : "warp"));
        return 0;
    } catch (const std::exception& error) {
        rollback();
        return 90 + (error.what()[0] % 10);
    }
}

__declspec(dllexport) void p6_cooperative_shutdown_v1() {
    const std::lock_guard lock(g_callbacks);
    if (!g_state) {
        return;
    }
    try {
        g_state->host.flush();
        g_state->recorder.flush();
        g_state->trace.flush();
        log_line("shutdown candidates=" + std::to_string(g_state->candidates) +
                 " root_observations=" + std::to_string(g_state->root_observations) +
                 " root_mismatches=" + std::to_string(g_state->root_mismatches));
    } catch (...) {
    }
    remove_hooks();
    if (g_state->session) {
        p6_rage_close_passive_session_v1(const_cast<PassiveSession*>(g_state->session));
    }
    g_state.reset();
}

} // extern "C"
