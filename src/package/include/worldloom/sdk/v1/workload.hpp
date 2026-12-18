#pragma once
#include <cstdint>
#include <type_traits>

namespace worldloom::apps::sdk {
enum class WorkPriority : std::uint8_t {Interactive,Normal,Background};
enum class WorkActivity : std::uint8_t {Active,Idle,Compact,Released};

// A listener receives the aggregate state of all active consumers of this
// module. The two queries refer only to the current synchronous invocation.
struct WorkloadV1 {
    using Listener=void (*)(WorkActivity) noexcept;
    void* context{};
    void (*listen)(void*,Listener) noexcept{};
    bool (*cancelled)() noexcept{};
    WorkPriority (*priority)() noexcept{};
};
static_assert(std::is_standard_layout_v<WorkloadV1>);
} // namespace worldloom::apps::sdk
