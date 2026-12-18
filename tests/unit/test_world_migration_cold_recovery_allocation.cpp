#include <worldloom/kernel/world_migration_cold_recovery.hpp>
#include "../support/world_migration_cold_recovery_failures.hpp"
#include "../support/world_migration_cold_recovery_files.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0;
const char* stage = "setup";
const char* mode = "single";
std::size_t point = 0, checks = 0, fault_points = 0, propagated = 0;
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
void Arm(std::size_t offset) noexcept { remaining = offset; calls = 0; injected = false; armed = true; }
}
#if defined(_MSC_VER)
#define WORLDLOOM_COLD_ALLOC_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_COLD_ALLOC_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_COLD_ALLOC_NOINLINE void* operator new(std::size_t size) {
    Observe();
    if (auto* ptr = std::malloc(size == 0 ? 1 : size)) return ptr;
    throw std::bad_alloc();
}
WORLDLOOM_COLD_ALLOC_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_COLD_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment) {
    Observe();
    const auto align = static_cast<std::size_t>(alignment);
#if defined(_WIN32)
    if (auto* ptr = ::_aligned_malloc(size == 0 ? 1 : size, align)) return ptr;
#else
    const auto bytes = size == 0 ? align : size;
    if (bytes > std::numeric_limits<std::size_t>::max() - (align - 1)) throw std::bad_alloc();
    if (auto* ptr = std::aligned_alloc(align, (bytes + align - 1) / align * align)) return ptr;
#endif
    throw std::bad_alloc();
}
WORLDLOOM_COLD_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment) {
    return ::operator new(size, alignment);
}
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(value);
#else
    std::free(value);
#endif
}
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_COLD_ALLOC_NOINLINE void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new(size); } catch (...) { return nullptr; }
}
WORLDLOOM_COLD_ALLOC_NOINLINE void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size); } catch (...) { return nullptr; }
}
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete(void* ptr, const std::nothrow_t&) noexcept { ::operator delete(ptr); }
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete[](void* ptr, const std::nothrow_t&) noexcept { ::operator delete[](ptr); }
WORLDLOOM_COLD_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    try { return ::operator new(size, align); } catch (...) { return nullptr; }
}
WORLDLOOM_COLD_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size, align); } catch (...) { return nullptr; }
}
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete(void* ptr, std::align_val_t align, const std::nothrow_t&) noexcept {
    ::operator delete(ptr, align);
}
WORLDLOOM_COLD_ALLOC_NOINLINE void operator delete[](void* ptr, std::align_val_t align, const std::nothrow_t&) noexcept {
    ::operator delete[](ptr, align);
}
#undef WORLDLOOM_COLD_ALLOC_NOINLINE

namespace {
using namespace worldloom::kernel;
namespace cold = worldloom::tests::migration_cold_recovery;
namespace files = worldloom::examples::migration;
using Code = ErrorCode;
void Require(bool passed, const char* reason) {
    ++checks;
    if (!passed) {
        armed = false;
        std::fprintf(stderr, "FAIL stage=%s mode=%s point=%zu injected=%d calls=%zu reason=%s\n",
            stage, mode, point, injected, calls, reason);
        std::exit(1);
    }
}
struct Attempt {
    Code code = Code::ERR_WORLD_CHECKPOINT_INVALID;
    bool threw = false;
    bool other_exception = false;
    bool fault = false;
    std::size_t points = 0;
};
template<class Invoke>
Attempt Run(Invoke&& invoke, std::size_t offset, std::string* diagnostic = nullptr) {
    if (diagnostic) std::string{}.swap(*diagnostic);
    Attempt result;
    Arm(offset);
    try { result.code = invoke(); }
    catch (const std::bad_alloc&) { result.threw = true; }
    catch (...) { result.other_exception = true; }
    armed = false;
    result.points = calls;
    result.fault = injected;
    return result;
}
void Passed(const Attempt& result) {
    Require(!result.fault && !result.threw && !result.other_exception && result.code == Code::SUCCESS,
        "无故障调用全部成功且不抛异常");
}
void Failed(const Attempt& result) {
    Require(result.fault && !result.other_exception && (result.threw || result.code != Code::SUCCESS),
        "单次或持续故障必须实际注入且不得成功交付");
    if (result.threw) ++propagated;
    ++fault_points;
}

struct PairCase {
    cold::RecoveryFixture fixture;
    WorldRuntimeInstallation source;
    WorldRuntimeCatalogInstallation source_catalog;
    WorldRuntimeCatalogInstallation target;
    WorldMigrationRuntimeShape source_shape;
    const bool catalog;
    std::shared_ptr<cold::CopyLife> source_life = std::make_shared<cold::CopyLife>();
    std::shared_ptr<cold::CopyLife> target_life = std::make_shared<cold::CopyLife>();
    explicit PairCase(bool journal, bool enabled)
        : fixture(cold::rich::samples[0], journal), source(fixture.source_installation),
          target(fixture.target_installation), source_shape(fixture.source_shape), catalog(enabled) {
        source.rules.at(11).evaluator = cold::TrackedEvaluator(source_life, source.rules.at(11).evaluator);
        target.installation.rules.at(11).evaluator = cold::TrackedEvaluator(target_life,
            target.installation.rules.at(11).evaluator);
        target.historical.front().definition.evaluator = cold::TrackedEvaluator(target_life,
            target.historical.front().definition.evaluator);
        if (catalog) {
            source_catalog.installation = source;
            source_catalog.limits = WorldRuntimeCatalogLimits{37, 113, 8192};
            source_shape.catalog_limits = source_catalog.limits;
        }
    }
    WorldMigrationInstallationView Source() const {
        if (catalog) return std::cref(source_catalog);
        return std::cref(source);
    }
    Code Prepare(WorldColdRecoveredMigration* result, std::string* diagnostic, bool borrow) const {
        const auto plan = borrow ? result->PlanBytes() : std::span<const u8>(fixture.scenario.plan_bytes);
        const auto& source_arg = borrow ? *result->SourceShape() : source_shape;
        const auto& target_arg = borrow ? *result->TargetShape() : fixture.target_shape;
        return WorldMigrationColdRecovery::Prepare(fixture.scenario.source, fixture.target, fixture.link, plan,
            source_arg, Source(), target_arg, std::cref(target), result, diagnostic);
    }
    Code Recover(WorldColdRecoveredMigration* result) const {
        return WorldMigrationColdRecovery::Prepare(fixture.scenario.source, fixture.target, fixture.link,
            fixture.scenario.plan_bytes, source_shape, Source(), fixture.target_shape, std::cref(target), result);
    }
};

void ScanPair(const char* name, bool journal, bool catalog, bool diagnostic, bool borrow) {
    stage = name;
    PairCase setup(journal, catalog);
    WorldColdRecoveredMigration output;
    Require(setup.Recover(&output) == Code::SUCCESS && output.HasValue(), "初始化真实非空共同输出");
    const worldloom::tests::migration_execution_schema2::SavedSource source_before(setup.fixture.scenario.source);
    const worldloom::tests::migration_execution_schema2::SavedSource target_before(setup.fixture.target);
    const auto source_original = setup.fixture.scenario.source_raw;
    const auto plan_original = setup.fixture.scenario.plan_bytes;
    const auto source_cp = setup.fixture.source_cp, target_cp = setup.fixture.scenario.target;
    std::string independent_diagnostic;
    auto call = [&]() {
        return setup.Prepare(&output, diagnostic ? &independent_diagnostic : nullptr, borrow);
    };
    const auto control1 = Run(call, kMeasure, &independent_diagnostic), control2 = Run(call, kMeasure, &independent_diagnostic);
    Passed(control1); Passed(control2);
    Require(control1.points == control2.points && control1.points != 0,
        "两次真实成对冷恢复可重现相同分配点数");
    std::printf("allocation_begin=%s points=%zu\n", name, control1.points);
    for (const char* scan_mode : {"single", "persistent"}) {
        mode = scan_mode;
        persistent = mode[0] == 'p';
        std::size_t group_propagated = 0;
        for (point = 0; point < control1.points; ++point) {
            if (point % 250 == 0) std::printf("allocation_progress=%s mode=%s point=%zu\n", name, mode, point);
            const cold::SavedColdPair saved(output);
            const auto source_live = setup.source_life->live, target_live = setup.target_life->live;
            const auto result = Run(call, point, &independent_diagnostic);
            Failed(result);
            group_propagated += result.threw;
            Require(saved.Matches(output) && setup.source_life->live == source_live &&
                setup.target_life->live == target_live,
                "故障保持两个旧实例身份、完整状态与所有描述，并释放全部新规则副本");
            Require(source_before.Matches(setup.fixture.scenario.source), "故障未改变source完整输入视图");
            Require(target_before.Matches(setup.fixture.target), "故障未改变target完整输入视图");
            Require(setup.fixture.scenario.source_raw == source_original &&
                setup.fixture.scenario.plan_bytes == plan_original &&
                output.SourceRuntime()->ExportCheckpoint() == source_cp &&
                output.TargetRuntime()->ExportCheckpoint() == target_cp,
                "故障保护实际输入及两侧完整非空检查点");
            Require(setup.Prepare(&output, nullptr, borrow) == Code::SUCCESS && output.HasValue() &&
                output.SourceRuntime()->ExportCheckpoint() == source_cp &&
                output.TargetRuntime()->ExportCheckpoint() == target_cp,
                "同一输出解除故障后立即重试成对交付成功");
        }
        point = control1.points;
        Passed(Run(call, point, &independent_diagnostic));
        std::printf("allocation_group=%s mode=%s points=%zu propagated=%zu status=passed\n",
            name, mode, control1.points, group_propagated);
    }
    persistent = false;
}

struct ExactPairCase {
    cold::exact::Scenario scenario{cold::exact::samples[1]};
    WorldCheckpoint source_cp;
    WorldMigrationRuntimeShape source_shape, target_shape;
    WorldRuntimeCatalogInstallation source_installation, target_installation;
    WorldMigrationSource target;
    WorldMigrationLink link;
    std::shared_ptr<cold::CopyLife> source_life = std::make_shared<cold::CopyLife>();
    std::shared_ptr<cold::CopyLife> target_life = std::make_shared<cold::CopyLife>();
    explicit ExactPairCase(bool journal) {
        source_cp = scenario.owner->ExportCheckpoint();
        source_shape = cold::RuntimeShape(source_cp, *scenario.owner);
        source_installation = cold::exact::TargetInstall(source_cp, scenario.rules);
        source_installation.limits = *source_shape.catalog_limits;
        if (journal) {
            std::vector<u8> real_source;
            Require(WorldEventJournal::Save(*scenario.owner, &real_source).error_code == Code::SUCCESS &&
                WorldMigrationSourceCapture::CaptureJournal(real_source, &scenario.source) == Code::SUCCESS,
                "EXACT来源真实日志发布与重新捕获");
        }
        const auto& descriptor = *scenario.source.Describe();
        scenario.plan.source_bytes = {descriptor.checkpoint_bytes, descriptor.complete_prefix_bytes,
            descriptor.actual_bytes, descriptor.checkpoint_sha256, descriptor.complete_prefix_sha256, descriptor.actual_sha256};
        scenario.plan.manual_items.clear();
        scenario.inputs.registrations.clear(); scenario.inputs.decisions.clear();
        scenario.AddDecision(); scenario.BindExecutors();
        WorldPreparedMigration prepared;
        std::string diagnostic;
        const auto prepared_code = WorldMigrationExecution::Prepare(*scenario.owner, scenario.source, scenario.plan_bytes,
            scenario.inputs, &prepared, &diagnostic);
        if (prepared_code != Code::SUCCESS) std::fprintf(stderr, "EXACT_PREPARE_CODE=%u diagnostic=%s\n",
            static_cast<unsigned>(prepared_code), diagnostic.c_str());
        Require(prepared_code == Code::SUCCESS, "EXACT来源的正式Plan2迁移准备");
        const auto adoption = WorldMigrationExecution::Adopt(*scenario.owner, prepared);
        if (!adoption.Applied()) std::fprintf(stderr, "EXACT_ADOPT_CODE=%u state=%u\n",
            static_cast<unsigned>(adoption.error_code), static_cast<unsigned>(adoption.state));
        Require(adoption.Applied(), "EXACT来源的正式Plan2迁移采用");
        Require(scenario.owner->ExportCheckpoint() == scenario.target, "EXACT恢复使用真实采用目标");
        target_shape = cold::RuntimeShape(scenario.target, *scenario.owner);
        target_installation = cold::exact::TargetInstall(scenario.target, scenario.rules);
        target_installation.limits = *target_shape.catalog_limits;
        std::vector<u8> bytes;
        Require(WorldEventJournal::Save(*scenario.owner, &bytes).error_code == Code::SUCCESS &&
            WorldMigrationSourceCapture::CaptureJournal(bytes, &target) == Code::SUCCESS &&
            WorldMigrationLinkBuilder::Build(scenario.source, target, scenario.plan, &link) == Code::SUCCESS,
            "EXACT目标实际首帧与指定迁移关联完成");
        auto track = [](WorldRuntimeCatalogInstallation& installation, const auto& life) {
            auto& current = installation.installation.rules.at(11);
            current.evaluator = cold::TrackedEvaluator(life, current.evaluator);
            auto& previous = installation.historical.front().definition;
            previous.evaluator = cold::TrackedEvaluator(life, previous.evaluator);
        };
        track(source_installation, source_life);
        track(target_installation, target_life);
    }
    Code Recover(WorldColdRecoveredMigration* output, std::string* diagnostic = nullptr, bool borrow = false) const {
        const auto& source_arg = borrow ? *output->SourceShape() : source_shape;
        const auto& target_arg = borrow ? *output->TargetShape() : target_shape;
        const auto plan = borrow ? output->PlanBytes() : std::span<const u8>(scenario.plan_bytes);
        return WorldMigrationColdRecovery::Prepare(scenario.source, target, link, plan,
            source_arg, std::cref(source_installation), target_arg, std::cref(target_installation), output, diagnostic);
    }
};

void ScanExact() {
    stage = "pair-exact-wlc";
    ExactPairCase setup(false);
    WorldColdRecoveredMigration output;
    Require(setup.Recover(&output) == Code::SUCCESS, "EXACT三source形状真实组合入口成功");
    const auto source_cp = setup.source_cp, target_cp = setup.scenario.target;
    const worldloom::tests::migration_execution_schema2::SavedSource old_source(setup.scenario.source), old_target(setup.target);
    auto call = [&] { return setup.Recover(&output, nullptr, true); };
    const auto baseline1 = Run(call, kMeasure), baseline2 = Run(call, kMeasure);
    Passed(baseline1); Passed(baseline2);
    Require(baseline1.points == baseline2.points && baseline1.points != 0,
        "EXACT目录来源双基线分配一致且输入自借用");
    std::printf("allocation_begin=%s points=%zu\n", stage, baseline1.points);
    for (const char* selected : {"single", "persistent"}) {
        mode = selected; persistent = mode[0] == 'p';
        for (point = 0; point < baseline1.points; ++point) {
            if (point % 250 == 0) std::printf("allocation_progress=%s mode=%s point=%zu\n", stage, mode, point);
            const cold::SavedColdPair saved(output);
            const auto source_live = setup.source_life->live, target_live = setup.target_life->live;
            const auto result = Run(call, point);
            Failed(result);
            Require(saved.Matches(output) && setup.source_life->live == source_live &&
                setup.target_life->live == target_live &&
                old_source.Matches(setup.scenario.source) && old_target.Matches(setup.target),
                "EXACT逐分配失败保护两端所有权、完整输入和全部借用视图");
            Require(setup.Recover(&output, nullptr, true) == Code::SUCCESS &&
                output.SourceRuntime()->ExportCheckpoint() == source_cp &&
                output.TargetRuntime()->ExportCheckpoint() == target_cp,
                "EXACT目录输入自借用故障后同一输出立即恢复");
        }
        point = baseline1.points;
        Passed(Run(call, point));
        std::printf("allocation_group=%s mode=%s points=%zu status=passed\n", stage, mode, baseline1.points);
    }
    persistent = false;
}

struct FileCase {
    PairCase pair;
    files::MigrationFileRequest request;
    files::MigrationFileReadLimits limits;
    std::array<std::vector<u8>, 4> originals;
    explicit FileCase(bool journal) : pair(journal, false) {
        request.source_kind = pair.fixture.scenario.source.Describe()->kind;
        const auto root = std::filesystem::current_path() /
            ((journal ? std::string("cold2-allocation-journal-") : std::string("cold2-allocation-checkpoint-")) +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Require(std::filesystem::create_directory(root), "单独真实文件工作目录首次创建成功");
        request.source = root / "source.raw"; request.target = root / "target.wlj";
        request.link = root / "link.wlm"; request.plan = root / "plan.raw";
        originals[0] = pair.fixture.source_bytes;
        originals[1] = pair.fixture.target_bytes;
        Require(WorldMigrationLinkCodec::Encode(pair.fixture.link, &originals[2]) == Code::SUCCESS,
            "实际迁移关联WLM原字节完整编码");
        originals[3] = pair.fixture.scenario.plan_bytes;
        const std::array paths{request.source, request.target, request.link, request.plan};
        for (std::size_t index = 0; index < paths.size(); ++index)
            cold::WriteClosed(paths[index], originals[index], Require);
        limits.source.max_total_bytes = originals[0].size();
        limits.source.max_frames = pair.fixture.scenario.source.Describe()->journal ?
            pair.fixture.scenario.source.Describe()->journal->frame_attempts : 1;
        limits.target.max_total_bytes = originals[1].size();
        limits.target.max_frames = pair.fixture.target.Describe()->journal->frame_attempts;
        limits.link_bytes = originals[2].size(); limits.plan_bytes = originals[3].size();
    }
    Code Recover(files::MigrationRecoveredFiles* result, std::string* diagnostic, bool borrow) const {
        const auto& source_arg = borrow ? *result->Recovery()->SourceShape() : pair.source_shape;
        const auto& target_arg = borrow ? *result->Recovery()->TargetShape() : pair.fixture.target_shape;
        return files::MigrationFileHost::Recover(request, source_arg, pair.Source(), target_arg,
            std::cref(pair.target), result, diagnostic, limits);
    }
};

void ScanFile(const char* name, bool journal, bool diagnostic, bool borrow) {
    stage = name;
    FileCase setup(journal);
    files::MigrationRecoveredFiles output;
    Require(setup.Recover(&output, nullptr, false) == Code::SUCCESS && output.HasValue(),
        "四真实文件得到完整非空旧结果");
    std::string independent_diagnostic;
    auto invoke = [&]() {
        return setup.Recover(&output, diagnostic ? &independent_diagnostic : nullptr, borrow);
    };
    const auto first = Run(invoke, kMeasure, &independent_diagnostic), second = Run(invoke, kMeasure, &independent_diagnostic);
    Passed(first); Passed(second);
    Require(first.points == second.points && first.points != 0, "文件宿主两次真实恢复分配点一致");
    const auto source_cp = setup.pair.fixture.source_cp, target_cp = setup.pair.fixture.scenario.target;
    std::printf("allocation_begin=%s points=%zu\n", name, first.points);
    for (const char* selected : {"single", "persistent"}) {
        mode = selected; persistent = mode[0] == 'p';
        std::size_t group_propagated = 0;
        for (point = 0; point < first.points; ++point) {
            if (point % 250 == 0) std::printf("allocation_progress=%s mode=%s point=%zu\n", name, mode, point);
            const cold::SavedFileRecovery old(output);
            const auto source_live = setup.pair.source_life->live, target_live = setup.pair.target_life->live;
            const auto result = Run(invoke, point, &independent_diagnostic);
            Failed(result);
            group_propagated += result.threw;
            Require(old.Matches(output) && setup.pair.source_life->live == source_live &&
                setup.pair.target_life->live == target_live,
                "文件故障保留旧完整两实例、描述、四份原字节与资源引用");
            const std::array disk{setup.request.source, setup.request.target, setup.request.link, setup.request.plan};
            for (std::size_t i = 0; i < disk.size(); ++i) {
                std::ifstream input(disk[i], std::ios::binary);
                const std::vector<u8> disk_bytes((std::istreambuf_iterator<char>(input)), {});
                Require(input.eof() || input.good(), "原输入文件重新读回有效");
                Require(disk_bytes == setup.originals[i], "故障未更改四个真实原档字节");
            }
            Require(setup.Recover(&output, nullptr, borrow) == Code::SUCCESS &&
                output.Recovery()->SourceRuntime()->ExportCheckpoint() == source_cp &&
                output.Recovery()->TargetRuntime()->ExportCheckpoint() == target_cp,
                "相同文件与同一输出在解除故障后立即重试成功");
        }
        point = first.points;
        Passed(Run(invoke, point, &independent_diagnostic));
        std::printf("allocation_group=%s mode=%s points=%zu propagated=%zu status=passed\n",
            name, mode, first.points, group_propagated);
    }
    persistent = false;
}

void TargetFailureAndLateReport() {
    stage = "target-factory"; mode = "normal"; persistent = false;
    PairCase setup(false, false);
    WorldColdRecoveredMigration output;
    Require(setup.Recover(&output) == Code::SUCCESS, "target故障前真实旧对");
    const cold::SavedColdPair saved(output);
    auto broken = setup.target;
    broken.historical.clear();
    const auto copies = setup.source_life->copies;
    const auto source_live = setup.source_life->live;
    const auto target_live = setup.target_life->live;
    const auto code = WorldMigrationColdRecovery::Prepare(setup.fixture.scenario.source, setup.fixture.target,
        setup.fixture.link, setup.fixture.scenario.plan_bytes, setup.source_shape, setup.Source(),
        setup.fixture.target_shape, std::cref(broken), &output);
    Require(code == Code::ERR_WORLD_RULE_NOT_FOUND && setup.source_life->copies > copies &&
        setup.source_life->live == source_live && setup.target_life->live == target_live && saved.Matches(output),
        "source成功恢复后target缺旧历史失败，并全部销毁本次候选");
    Require(setup.Recover(&output) == Code::SUCCESS, "target原历史恢复后同一输出成功重试");

    stage = "late-report-allocation"; mode = "single";
    const auto baseline = Run([&] { return setup.Prepare(&output, nullptr, false); }, kMeasure);
    Passed(baseline);
    const auto report_copies = setup.target_life->copies;
    const cold::SavedColdPair before(output);
    point = baseline.points - 1;
    const auto late = Run([&] { return setup.Prepare(&output, nullptr, false); }, point);
    Failed(late);
    Require(setup.target_life->copies > report_copies && before.Matches(output),
        "最后报告原块复制失败发生于target真实规则准备之后，并保护旧对");
    Require(setup.Recover(&output) == Code::SUCCESS, "末尾报告故障解除后可立即重试");
}

void DiagnosticRejection() {
    stage = "diagnostic-rejection";
    PairCase setup(false, false);
    WorldColdRecoveredMigration output;
    Require(setup.Recover(&output) == Code::SUCCESS, "独立诊断控制的非空旧对");
    const cold::SavedColdPair saved(output);
    auto wrong_plan = setup.fixture.scenario.plan_bytes;
    wrong_plan.back() ^= 0x20;
    std::string diagnostic;
    auto invoke = [&]() {
        return WorldMigrationColdRecovery::Prepare(setup.fixture.scenario.source, setup.fixture.target,
            setup.fixture.link, wrong_plan, setup.source_shape, setup.Source(), setup.fixture.target_shape,
            std::cref(setup.target), &output, &diagnostic);
    };
    const auto baseline = Run(invoke, kMeasure, &diagnostic);
    Require(!baseline.fault && !baseline.threw && !baseline.other_exception &&
        baseline.code == Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH && baseline.points != 0,
        "原错误诊断是独立的实际分配入口");
    for (const char* selected : {"single", "persistent"}) {
        mode = selected; persistent = mode[0] == 'p';
        for (point = 0; point < baseline.points; ++point) {
            const auto result = Run(invoke, point, &diagnostic);
            Require(result.fault && !result.threw && !result.other_exception &&
                result.code == Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH && diagnostic.empty() &&
                saved.Matches(output),
                "诊断分配故障当次须保留原拒绝码、空诊断与旧共同输出");
            Require(invoke() == Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH &&
                diagnostic.find("指定计划原块与迁移关联不同") != std::string::npos &&
                saved.Matches(output),
                "诊断故障解除后非法Plan仍按原分类拒绝并恢复诊断");
        }
        std::printf("diagnostic_group mode=%s points=%zu status=passed\n", mode, baseline.points);
    }
    persistent = false;
}
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 2) return 2;
    const auto selected = [&](const char* name) { return argc == 1 || std::strcmp(argv[1], name) == 0; };
    if (argc == 2 && std::strcmp(argv[1], "setup") != 0 &&
        std::strcmp(argv[1], "pair-wlc") != 0 &&
        std::strcmp(argv[1], "pair-wlj") != 0 &&
        std::strcmp(argv[1], "pair-exact") != 0 &&
        std::strcmp(argv[1], "file-wlc") != 0 &&
        std::strcmp(argv[1], "file-wlj") != 0) return 2;
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s mode=%s point=%zu\n", stage, mode, point);
        std::_Exit(86);
    });
    if (selected("setup")) { TargetFailureAndLateReport(); DiagnosticRejection(); }
    if (selected("pair-wlc")) ScanPair("pair-wlc", false, false, false, false);
    if (selected("pair-wlj")) ScanPair("pair-wlj-catalog-diagnostic-alias", true, true, true, true);
    if (selected("pair-exact")) ScanExact();
    if (selected("file-wlc")) ScanFile("file-wlc", false, false, false);
    if (selected("file-wlj")) ScanFile("file-wlj-diagnostic-alias", true, true, true);
    std::printf("world_migration_cold_recovery_allocation fault_points=%zu propagated=%zu checks=%zu status=passed\n",
        fault_points, propagated, checks);
    return 0;
}
