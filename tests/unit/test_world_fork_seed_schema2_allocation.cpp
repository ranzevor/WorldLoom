#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/world_migration_execution_schema2_strong_fixtures.hpp"
#include "../support/world_migration_execution_schema2_strong_exact_fixtures.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0;
const char* stage = "initial";
const char* mode = "single";
std::size_t checks = 0;
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();
void Observe() {
    if (!armed) return;
    ++calls;
    if (remaining == 0) {
        injected = true;
        if (!persistent) armed = false;
        throw std::bad_alloc();
    }
    --remaining;
}
void Arm(std::size_t point) noexcept { remaining = point; calls = 0; injected = false; armed = true; }
}

#if defined(_MSC_VER)
#define WORLDLOOM_ALLOC_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_ALLOC_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size) {
    Observe();
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment) {
    Observe();
    const auto align = static_cast<std::size_t>(alignment);
#if defined(_WIN32)
    if (auto* value = ::_aligned_malloc(size == 0 ? 1 : size, align)) return value;
#else
    const auto bytes = size == 0 ? align : size;
    if (bytes > std::numeric_limits<std::size_t>::max() - (align - 1)) throw std::bad_alloc();
    if (auto* value = std::aligned_alloc(align, (bytes + align - 1) / align * align)) return value;
#endif
    throw std::bad_alloc();
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment) { return ::operator new(size, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(value);
#else
    std::free(value);
#endif
}
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new(size); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, const std::nothrow_t&) noexcept { ::operator delete(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, const std::nothrow_t&) noexcept { ::operator delete[](value); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new(size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept { ::operator delete[](value, alignment); }
#undef WORLDLOOM_ALLOC_NOINLINE

namespace {
using namespace worldloom::kernel;
namespace rich = worldloom::tests::migration_execution_schema2_strong;
namespace exact = worldloom::tests::migration_execution_schema2_strong_exact;
std::size_t offset = 0, propagated = 0;
void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        armed = false;
        std::fprintf(stderr, "FAIL seed2 allocation stage=%s mode=%s offset=%zu reason=%s\n", stage, mode, offset, reason);
        std::exit(1);
    }
}
template<class Calls>
bool SameCalls(const Calls& a, const Calls& b) {
    return a.old_primary == b.old_primary && a.old_companion == b.old_companion && a.old_reaction == b.old_reaction &&
        a.new_primary == b.new_primary && a.new_companion == b.new_companion && a.new_reaction == b.new_reaction;
}
enum class Operation { EXPORT, CLONE, SELF_CLONE };

template<class Scenario>
struct PreparedCase {
    Scenario scenario;
    WorldForkSeed seed;
    WorldCheckpoint original, expected, old_output, parent;
    WorldMigrationCapture installed;
    WorldAdoptionBoundary boundary;
    WorldAddress child, prior_child;
    template<class Sample>
    explicit PreparedCase(const Sample& sample) : scenario(sample) {
        original = scenario.owner->ExportCheckpoint();
        child = {original.address.world_id, original.address.branch_id + 100};
        prior_child = {original.address.world_id, original.address.branch_id + 101};
        Require(scenario.owner->CaptureForkSeed(&seed) == ErrorCode::SUCCESS,
            "真实非空源捕获旧seed");
        std::unique_ptr<WorldRuntime> control;
        Require(scenario.owner->CloneForBranch(child, seed, &control) == ErrorCode::SUCCESS,
            "升级前实际成功控制交付完整旧分支");
        expected = control->ExportCheckpoint();
        Require(scenario.owner->ExportCheckpointForBranch(prior_child, seed, &old_output) == ErrorCode::SUCCESS &&
            old_output != expected, "非空旧检查点与目标分支完整不同");
        WorldPreparedMigration prepared;
        Require(WorldMigrationExecution::Prepare(*scenario.owner, scenario.source, scenario.plan_bytes, scenario.inputs, &prepared) ==
            ErrorCode::SUCCESS && WorldMigrationExecution::Adopt(*scenario.owner, prepared).Applied(),
            "实际Plan2准备及封闭采用成功");
        parent = scenario.owner->ExportCheckpoint();
        Require(parent == scenario.target && parent.relations.Get()->options != original.relations.Get()->options,
            "DEFAULT和EXACT均实际完成Options演化");
        Require(scenario.owner->CaptureMigrationBoundary(&installed) == ErrorCode::SUCCESS,
            "保存父完整当前状态和安装");
        boundary = scenario.owner->CaptureAdoptionBoundary();
    }
};

template<class Scenario>
std::size_t Trial(PreparedCase<Scenario>& test, Operation operation, bool diagnostic, std::size_t point) {
    auto& owner = *test.scenario.owner;
    const auto* owner_pointer = test.scenario.owner.get();
    const auto* seed_pointer = test.seed.View();
    const auto called = test.scenario.rules;
    WorldCheckpoint output(test.old_output);
    std::unique_ptr<WorldRuntime> old_instance;
    Require(owner.CloneForBranch(test.prior_child, test.seed, &old_instance) == ErrorCode::SUCCESS,
        "每个真实故障点都有非空不同旧实例");
    const auto* old_pointer = old_instance.get();
    std::string reason;
    auto code = ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    bool escaped = false;
    Arm(point);
    try {
        if (operation == Operation::EXPORT)
            code = owner.ExportCheckpointForBranch(test.child, test.seed, &output, diagnostic ? &reason : nullptr);
        else if (operation == Operation::CLONE)
            code = owner.CloneForBranch(test.child, test.seed, &old_instance, diagnostic ? &reason : nullptr);
        else
            code = owner.CloneForBranch(test.child, test.seed, &test.scenario.owner, diagnostic ? &reason : nullptr);
    } catch (const std::bad_alloc&) { escaped = true; }
    armed = false;
    const auto count = calls;
    const auto fault = injected;
    propagated += escaped;
    const bool success = code == ErrorCode::SUCCESS;
    Require(success == !fault && (!escaped || diagnostic),
        "每个实际失败点拒绝；独立诊断分配仅在提供诊断输出时可传播");
    Require(success || code == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
        "分支准备失败保持明确的原检查点错误分类");
    Require(test.seed.View() == seed_pointer && *test.seed.View() == test.original && SameCalls(test.scenario.rules, called),
        "故障和成功均保护封闭seed、实际规则调用次数");
    if (operation != Operation::SELF_CLONE || !success) {
        Require(test.scenario.owner.get() == owner_pointer && test.scenario.owner->MatchesAdoptionBoundary(test.boundary) &&
            test.scenario.owner->MatchesMigrationBoundary(test.installed) && test.scenario.owner->ExportCheckpoint() == test.parent,
            "失败及独立输出成功保持完整父、安装、代数和所有权");
    }
    if (operation == Operation::EXPORT)
        Require(output == (success ? test.expected : test.old_output), "检查点成功完整交付，失败保护非空旧输出");
    else if (operation == Operation::CLONE)
        Require(old_instance->ExportCheckpoint() == (success ? test.expected : test.old_output) &&
            (success || old_instance.get() == old_pointer), "实例成功完整交付，失败保护旧实例身份和状态");
    else
        Require(test.scenario.owner->ExportCheckpoint() == (success ? test.expected : test.parent),
            "来源实例作为旧输出时，成功交付旧分支或失败完整保持升级父");
    if (!success) {
        const auto retry = operation == Operation::EXPORT ? owner.ExportCheckpointForBranch(test.child, test.seed, &output) :
            operation == Operation::CLONE ? owner.CloneForBranch(test.child, test.seed, &old_instance) :
            owner.CloneForBranch(test.child, test.seed, &test.scenario.owner);
        Require(retry == ErrorCode::SUCCESS, "同来源、同seed、同非空输出失败后立即重试成功");
        Require((operation == Operation::EXPORT ? output :
            operation == Operation::CLONE ? old_instance->ExportCheckpoint() : test.scenario.owner->ExportCheckpoint()) == test.expected,
            "立即重试交付完整原seed目标分支");
    }
    return count;
}

template<class Scenario, class Sample>
void Scan(const Sample& sample, Operation operation, bool diagnostic) {
    for (const bool lasting : {false, true}) {
        persistent = lasting;
        mode = lasting ? "persistent" : "single";
        std::unique_ptr<PreparedCase<Scenario>> reusable;
        if (operation != Operation::SELF_CLONE) reusable = std::make_unique<PreparedCase<Scenario>>(sample);
        const auto invoke = [&](std::size_t point) {
            if (reusable) return Trial(*reusable, operation, diagnostic, point);
            PreparedCase<Scenario> test(sample);
            return Trial(test, operation, diagnostic, point);
        };
        offset = kMeasure;
        const auto points = invoke(kMeasure);
        Require(points != 0 && invoke(kMeasure) == points, "两次真实成功测量具有相同非零分配点");
        const auto previous_propagated = propagated;
        for (offset = 0; offset <= points; ++offset) invoke(offset);
        std::printf("seed2_allocation_group case=%s operation=%u diagnostic=%u mode=%s points=%zu propagated=%zu success_controls=2 status=passed\n",
            std::string(sample.name).c_str(), static_cast<unsigned>(operation), static_cast<unsigned>(diagnostic), mode, points,
            propagated - previous_propagated);
    }
}
template<class Scenario, class Sample>
void All(const Sample& sample) {
    const std::string label(sample.name);
    stage = label.c_str();
    for (const auto operation : {Operation::EXPORT, Operation::CLONE, Operation::SELF_CLONE})
        for (const bool diagnostic : {false, true}) Scan<Scenario>(sample, operation, diagnostic);
}
}

int main() {
    try {
        const auto before = std::find_if(std::begin(rich::samples), std::end(rich::samples), [](const auto& sample) {
            return !sample.removed && sample.state == ActionState::PREPARED && sample.current_branch == sample.issued_branch;
        });
        const auto exact_before = std::find_if(std::begin(exact::samples), std::end(exact::samples), [](const auto& sample) {
            return !sample.removed && sample.state == ActionState::PREPARED && sample.current_branch == sample.issued_branch;
        });
        Require(before != std::end(rich::samples) && exact_before != std::end(exact::samples),
            "两分派采用已核独立非空完整源");
        All<rich::Scenario>(*before);
        All<exact::Scenario>(*exact_before);
    } catch (const std::exception& error) {
        armed = false;
        std::fprintf(stderr, "SETUP_FAILURE seed2 allocation reason=%s\n", error.what());
        return 2;
    }
    std::printf("world_fork_seed_schema2_allocation checks=%zu propagated=%zu status=passed\n", checks, propagated);
    return 0;
}
