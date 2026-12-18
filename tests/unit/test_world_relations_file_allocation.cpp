// 完整关系存档逐分配失败保持正式边界、旧所有者和文件阶段，关闭注入后立即重试。
#include <worldloom/kernel/world_persistence.hpp>
#include "../support/relations_checkpoint_schema3_golden.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <malloc.h>
#include <process.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0;
enum class AllocationPhase { Preparation, Acquire, FileBody, Flush, Replace, Directory, Cleanup, Release };
thread_local AllocationPhase allocation_phase = AllocationPhase::Preparation;
thread_local AllocationPhase injected_phase = AllocationPhase::Preparation;
const char* stage = "initial";
const char* mode = "single";
std::size_t offset = 0, checks = 0;
bool core_completed = false, measure_only = false, single_offset = false;
std::size_t requested_offset = 0;
std::string_view requested_mode = "all";

void Disarm() noexcept { armed = false; }
void Arm(std::size_t point) noexcept {
    remaining = point;
    calls = 0;
    injected = false;
    core_completed = false;
    allocation_phase = AllocationPhase::Preparation;
    injected_phase = AllocationPhase::Preparation;
    armed = true;
}
void ObserveAllocation() {
    if (!armed) return;
    ++calls;
    if (remaining == 0) {
        injected = true;
        injected_phase = allocation_phase;
        if (!persistent) Disarm();
        throw std::bad_alloc();
    }
    --remaining;
}
}

#if defined(_MSC_VER)
#define WORLDLOOM_TEST_ALLOCATOR_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_TEST_ALLOCATOR_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new(std::size_t size) {
    ObserveAllocation();
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment) {
    ObserveAllocation();
    const auto align = static_cast<std::size_t>(alignment);
#if defined(_WIN32)
    if (auto* value = ::_aligned_malloc(size == 0 ? 1 : size, align)) return value;
#else
    const auto bytes = size == 0 ? align : size;
    if (bytes > std::numeric_limits<std::size_t>::max() - (align - 1)) throw std::bad_alloc();
    const auto rounded = (bytes + align - 1) / align * align;
    if (auto* value = std::aligned_alloc(align, rounded)) return value;
#endif
    throw std::bad_alloc();
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment) {
    return ::operator new(size, alignment);
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(value);
#else
    std::free(value);
#endif
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new(size); } catch (...) { return nullptr; }
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size); } catch (...) { return nullptr; }
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value, const std::nothrow_t&) noexcept { ::operator delete(value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value, const std::nothrow_t&) noexcept { ::operator delete[](value); }
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new(size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete(void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_TEST_ALLOCATOR_NOINLINE void operator delete[](void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    ::operator delete[](value, alignment);
}
#undef WORLDLOOM_TEST_ALLOCATOR_NOINLINE

namespace {
using namespace worldloom::kernel;
namespace reference = worldloom::tests::relations_checkpoint_schema3_golden;
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();
constexpr std::string_view kPath = "relation-allocation/checkpoint.wlc";

void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        Disarm();
        std::fprintf(stderr, "FAIL stage=%s mode=%s offset=%zu injected=%d core_completed=%d reason=%s\n",
            stage, mode, offset, injected, core_completed, reason);
        std::exit(1);
    }
}
enum class Operation { SaveWriter, SaveStream, SaveFile, RestoreBytes, RestoreStream, RestoreFile,
                       CreateBytes, CreateStream, CreateFile };
enum class Rejection { None, Writer, Replace, Directory, Release, Input, Installation };
struct Case {
    const char* name;
    Operation operation;
    bool diagnostic = false;
    Rejection rejection = Rejection::None;
    [[nodiscard]] bool Saving() const noexcept { return operation <= Operation::SaveFile; }
    [[nodiscard]] bool Factory() const noexcept { return operation >= Operation::CreateBytes; }
    [[nodiscard]] bool File() const noexcept {
        return operation == Operation::SaveFile || operation == Operation::RestoreFile || operation == Operation::CreateFile;
    }
};
constexpr std::array kCases{
    Case{"save_writer", Operation::SaveWriter},
    Case{"save_stream", Operation::SaveStream},
    Case{"save_file", Operation::SaveFile},
    Case{"restore_bytes", Operation::RestoreBytes},
    Case{"restore_bytes_diagnostic", Operation::RestoreBytes, true},
    Case{"restore_stream", Operation::RestoreStream},
    Case{"restore_stream_diagnostic", Operation::RestoreStream, true},
    Case{"restore_file", Operation::RestoreFile},
    Case{"restore_file_diagnostic", Operation::RestoreFile, true},
    Case{"create_bytes", Operation::CreateBytes},
    Case{"create_bytes_diagnostic", Operation::CreateBytes, true},
    Case{"create_stream", Operation::CreateStream},
    Case{"create_stream_diagnostic", Operation::CreateStream, true},
    Case{"create_file", Operation::CreateFile},
    Case{"create_file_diagnostic", Operation::CreateFile, true},
    Case{"save_writer_rejected", Operation::SaveWriter, false, Rejection::Writer},
    Case{"save_file_replace_rejected", Operation::SaveFile, false, Rejection::Replace},
    Case{"save_file_directory_rejected", Operation::SaveFile, false, Rejection::Directory},
    Case{"save_file_release_rejected", Operation::SaveFile, false, Rejection::Release},
    Case{"restore_bytes_invalid", Operation::RestoreBytes, true, Rejection::Input},
    Case{"restore_stream_invalid", Operation::RestoreStream, true, Rejection::Input},
    Case{"restore_file_invalid", Operation::RestoreFile, true, Rejection::Input},
    Case{"create_bytes_installation", Operation::CreateBytes, true, Rejection::Installation},
    Case{"create_stream_installation", Operation::CreateStream, true, Rejection::Installation},
    Case{"create_file_installation", Operation::CreateFile, true, Rejection::Installation}
};
struct Result {
    std::size_t allocations = 0;
    bool threw = false;
    bool retried = false;
    bool replaced = false;
    bool temporary_retained = false;
};

RuleDefinition Rule() {
    RuleDefinition rule;
    rule.source = {"golden-custody-rule", 2, 78011};
    rule.evaluator = [](const ActionSnapshot& view) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.reason = "保管建立";
        RelationFactSpec spec;
        spec.type = {100, 1};
        spec.endpoints = {{1, view.request.target}, {2, view.request.actor}};
        spec.attributes.emplace(31, PropertyValue(view.request.parameters));
        spec.begin = view.time;
        evaluation.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
        return evaluation;
    };
    return rule;
}
WorldRuntimeInstallation Installation() {
    WorldRuntimeInstallation installation;
    installation.address = reference::address;
    installation.time_domain = 4;
    installation.definition_version = 2;
    installation.time_domain_version = 3;
    installation.profile = WorldRuntimeProfile::RELATIONS;
    installation.relations = reference::Options();
    installation.rules.emplace(11, Rule());
    return installation;
}
std::unique_ptr<WorldRuntime> LiveTarget() {
    auto target = std::make_unique<WorldRuntime>(reference::address, 4, 0, 2, 3, reference::Options());
    Require(target->CreateEntity({}, {{1, PropertyValue(i64{9})}}).Succeeded() &&
        target->CreateEntity({}, {{1, PropertyValue(i64{17})}}).Succeeded(), "非空旧正式世界有真实实体与出生历史");
    Require(target->RegisterRuleSet(11, Rule()) == ErrorCode::SUCCESS, "旧正式世界安装真实保管规则");
    return target;
}
bool SameBytes(std::span<const u8> left, std::span<const u8> right) {
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin());
}
std::string Text(std::span<const u8> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}
void Write(const std::string& path, std::span<const u8> bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    Require(output.is_open(), "旧文件可打开");
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    Require(!output.fail(), "非空旧文件真实完整写入");
}
std::vector<u8> Read(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    Require(input.is_open(), "正式文件可打开");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

Result Run(const Case& test, std::size_t point, const WorldRuntime& source,
           const WorldCheckpoint& expected, const std::vector<u8>& golden) {
    auto target = LiveTarget();
    auto owner = reference::RebuildRuntime();
    Require(owner->AdvanceTime(17) == ErrorCode::SUCCESS, "非空旧工厂所有者已有独立未来");
    auto* old_owner = owner.get();
    const auto before_target = target->ExportCheckpoint();
    const auto before_owner = owner->ExportCheckpoint();
    auto installation = Installation();
    if (test.rejection == Rejection::Installation) ++installation.definition_version;
    const auto before_relations = installation.relations;
    const auto before_rule_source = installation.rules.at(11).source;
    std::vector<u8> input = golden;
    if (test.rejection == Rejection::Input) input.back() ^= 1;
    const auto before_input = input;
    std::vector<u8> output(173, 0x5a), written(193, 0x6b);
    const auto before_output = output, before_written = written;
    const auto path = std::string(kPath);
    const auto temporary = path + ".tmp", lock = path + ".lock";
    if (test.File()) Write(path, test.Saving() ? before_written : input);
    std::istringstream input_stream(Text(input), std::ios::in | std::ios::binary);
    std::ostringstream output_stream(std::ios::out | std::ios::binary);
    std::string diagnostic;
    auto* error = test.diagnostic ? &diagnostic : nullptr;
    unsigned writer_calls = 0, replace_calls = 0, flush_calls = 0, directory_calls = 0,
        acquire_calls = 0, release_calls = 0;
    bool replaced = false, acquired = false, released = false;
    const WorldPersistenceStore::WriteCallback writer = [&](std::span<const u8> bytes) {
        ++writer_calls;
        std::vector<u8> prepared(bytes.begin(), bytes.end());
        written.swap(prepared);
        return SameBytes(written, golden) && test.rejection != Rejection::Writer
            ? ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED;
    };
    const WorldPersistenceStore::ReplaceCallback replace = [&](const std::string& from, const std::string& to) {
        allocation_phase = AllocationPhase::Replace;
        ++replace_calls;
        if (test.rejection == Rejection::Replace) {
            allocation_phase = AllocationPhase::Cleanup;
            return false;
        }
        replaced = worldloom::core::AtomicReplaceFile(from, to);
        return replaced;
    };
    const WorldPersistenceStore::FlushCallback flush = [&](std::string* message) {
        allocation_phase = AllocationPhase::Flush;
        ++flush_calls;
        return worldloom::core::SyncFileSync(temporary, message);
    };
    const WorldPersistenceStore::DirectorySyncCallback directory = [&](const std::string& parent, std::string* message) {
        allocation_phase = AllocationPhase::Directory;
        ++directory_calls;
        const bool synced = worldloom::core::SyncDirectory(parent);
        if (test.rejection == Rejection::Directory && synced) {
            *message = "检查点目录同步确认未交付";
            return false;
        }
        return synced;
    };
    const WorldPersistenceStore::LockAcquireCallback acquire = [&](const std::string& name, std::string*) {
        allocation_phase = AllocationPhase::Acquire;
        ++acquire_calls;
        acquired = worldloom::core::AcquireExclusiveLock(name);
        allocation_phase = AllocationPhase::FileBody;
        return acquired;
    };
    const WorldPersistenceStore::LockReleaseCallback release = [&](const std::string& name, std::string* message) {
        allocation_phase = AllocationPhase::Release;
        ++release_calls;
        released = worldloom::core::ReleaseExclusiveLock(name);
        if (test.rejection == Rejection::Release && released) {
            *message = "检查点文件锁释放确认未交付";
            return false;
        }
        return released;
    };
    CheckpointPersistReceipt receipt;
    auto code = ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    bool threw = false;
    auto invoke = [&] {
        switch (test.operation) {
        case Operation::SaveWriter: receipt = WorldPersistenceStore::Save(source, writer, &output); break;
        case Operation::SaveStream: receipt = WorldPersistenceStore::SaveToStream(source, output_stream, &output); break;
        case Operation::SaveFile:
            receipt = WorldPersistenceStore::SaveToFile(source, path, &output, replace, flush, directory, acquire, release);
            break;
        case Operation::RestoreBytes: code = WorldPersistenceStore::Restore(*target, input, error); break;
        case Operation::RestoreStream: code = WorldPersistenceStore::RestoreFromStream(*target, input_stream, error); break;
        case Operation::RestoreFile: code = WorldPersistenceStore::RestoreFromFile(*target, path, error); break;
        case Operation::CreateBytes: code = WorldPersistenceStore::CreateFromBytes(input, installation, &owner, error); break;
        case Operation::CreateStream: code = WorldPersistenceStore::CreateFromStream(input_stream, installation, &owner, error); break;
        case Operation::CreateFile: code = WorldPersistenceStore::CreateFromFile(path, installation, &owner, error); break;
        }
    };
    Arm(point);
    try { invoke(); core_completed = true; }
    catch (const std::bad_alloc&) { threw = true; }
    catch (...) { Disarm(); Require(false, "入口仅允许本次分配异常传播"); }
    Disarm();
    const auto allocation_count = calls;
    const bool succeeded = !threw && (test.Saving() ? receipt.Succeeded() : code == ErrorCode::SUCCESS);
    Require(!threw || injected, "传播异常来自实际分配注入");
    Require(succeeded == (!injected && test.rejection == Rejection::None), "真实故障点拒绝，合法末尾哨兵成功");
    Require(source.ExportCheckpoint() == expected && input == before_input, "完整来源世界与原始字节保持");
    Require(installation.relations == before_relations && installation.rules.at(11).source == before_rule_source &&
        installation.address == reference::address && installation.definition_version ==
        (test.rejection == Rejection::Installation ? 3u : 2u), "实际安装声明与规则来源保持");
    if (!test.Saving()) {
        Require(output == before_output && written == before_written, "恢复不修改无关非空字节输出");
        Require(target->ExportCheckpoint() == (!test.Factory() && succeeded ? expected : before_target),
            "已有正式世界全部成功才采用完整边界");
        Require(owner->ExportCheckpoint() == (test.Factory() && succeeded ? expected : before_owner),
            "新实例工厂全部成功才交付完整独立预期");
        Require(test.Factory() && succeeded ? owner.get() != old_owner : owner.get() == old_owner,
            "失败不提前销毁或替换非空旧实例");
    } else {
        Require(target->ExportCheckpoint() == before_target && owner.get() == old_owner &&
            owner->ExportCheckpoint() == before_owner, "所有保存入口不修改其他正式世界");
        Require(output == before_output || output == golden, "旧编码输出保持或交付完整已编码边界");
        if (succeeded || writer_calls != 0 || (!threw && receipt.encoded))
            Require(output == golden, "成功编码后的写入确认失败仍保留完整编码字节");
        if (test.operation == Operation::SaveWriter) {
            Require(writer_calls <= 1 && (written == before_written || written == golden), "宿主只调用一次且不交付残缺字节");
            if (succeeded) Require(writer_calls == 1 && written == golden, "宿主写入真实完整预期字节");
        }
        if (test.operation == Operation::SaveStream && succeeded)
            Require(output_stream.str() == Text(golden), "真实输出流完整接受参考字节");
    }
    bool temporary_retained = false;
    if (test.File()) {
        Require(Read(path) == (test.Saving() ? (replaced ? golden : before_written) : input),
            "替换前旧文件保持，替换后新文件保留");
        temporary_retained = std::filesystem::exists(temporary);
        if (test.Saving()) {
            Require(acquire_calls <= 1 && release_calls <= 1 && flush_calls <= 1 && replace_calls <= 1 && directory_calls <= 1,
                "文件阶段每轮最多执行一次");
            Require(!acquired || (release_calls == 1 && released), "获得原生文件锁后异常展开亦真实释放");
            Require(!replaced || (flush_calls == 1 && replace_calls == 1), "只有文件同步成功后才能替换");
            Require(!temporary_retained || (injected && !replaced &&
                (persistent || injected_phase == AllocationPhase::Cleanup)),
                "临时文件仅可因清理自身分配失败或持续不足保留，不能覆盖目标");
            if (succeeded) Require(receipt.synced_file && receipt.synced_dir && receipt.lock_acquired &&
                receipt.lock_released && replaced && directory_calls == 1, "成功回执覆盖实际同步、替换和锁阶段");
            Require(worldloom::core::AcquireExclusiveLock(lock), "失败或成功后原生锁可再次获取");
            Require(worldloom::core::ReleaseExclusiveLock(lock), "核验锁真实释放");
        } else Require(!temporary_retained, "读取不创建临时文件");
    }
    if (!injected && test.rejection != Rejection::None) {
        Require(!threw, "无分配故障的业务拒绝正常返回");
        if (test.rejection == Rejection::Replace) Require(receipt.error_code == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED &&
            receipt.encoded && !receipt.persisted && receipt.synced_file && !replaced, "替换拒绝保留编码及临时文件同步阶段");
        if (test.rejection == Rejection::Directory) Require(receipt.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED &&
            receipt.persisted && receipt.synced_file && !receipt.synced_dir && replaced, "目录确认拒绝保留新目标和已完成同步");
        if (test.rejection == Rejection::Release) Require(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED &&
            receipt.synced_file && receipt.synced_dir && !receipt.lock_released && replaced, "释放确认拒绝保留新目标和目录同步");
        if (test.rejection == Rejection::Input)
            Require(code == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID && !diagnostic.empty(), "非法字节拒绝并交付独立诊断");
        if (test.rejection == Rejection::Installation)
            Require(code == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION, "实际安装版本不匹配返回明确拒绝");
    }
    const bool initially_replaced = replaced;
    bool retried = false;
    if (!succeeded) {
        retried = true;
        input_stream.clear(); input_stream.seekg(0);
        output_stream.str({}); output_stream.clear();
        writer_calls = replace_calls = flush_calls = directory_calls = acquire_calls = release_calls = 0;
        replaced = acquired = released = false;
        invoke();
        const bool retry_success = test.Saving() ? receipt.Succeeded() : code == ErrorCode::SUCCESS;
        Require(retry_success == (test.rejection == Rejection::None), "关闭注入后同一输入立即成功，业务拒绝保持");
        if (test.rejection == Rejection::Input)
            Require(code == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID && !diagnostic.empty(), "重复非法输入仍拒绝并交付诊断");
        if (test.rejection == Rejection::Installation)
            Require(code == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION, "重复实际安装不匹配仍返回版本拒绝");
        Require(source.ExportCheckpoint() == expected && input == before_input, "重试保持完整来源和原始输入");
        Require(target->ExportCheckpoint() == (!test.Saving() && !test.Factory() && retry_success ? expected : before_target),
            "重试完整恢复或保持旧正式边界");
        Require(owner->ExportCheckpoint() == (test.Factory() && retry_success ? expected : before_owner) &&
            (test.Factory() && retry_success ? owner.get() != old_owner : owner.get() == old_owner),
            "重试完整交付或保持非空旧所有者");
        if (test.Saving()) Require(output == golden, "重试保留完整已编码字节");
        if (test.File()) {
            Require(!std::filesystem::exists(temporary), "重试清理本轮或持续不足遗留的临时文件");
            Require(Read(path) == (test.Saving() ? (replaced ? golden : before_written) : input), "重试文件可见状态对应实际替换");
        }
    }
    if (temporary_retained)
        std::printf("allocation_cleanup stage=%s mode=%s offset=%zu calls=%zu target=old lock_reusable=1 retry_removed=1\n",
            stage, mode, offset, allocation_count);
    return {allocation_count, threw, retried, initially_replaced, temporary_retained};
}

std::size_t ColdRegistryAllocationPoints() {
    persistent = false;
    Arm(kMeasure);
    { worldloom::core::lock_detail::Registry control; }
    Disarm();
    Require(!injected && calls <= 32, "同类型锁注册表的初始化分配计数有效");
    return calls;
}

void CheckColdLock(std::size_t point, bool continuous, const WorldRuntime& source,
                   const WorldCheckpoint& expected) {
    stage = "cold_lock"; mode = continuous ? "persistent" : "single";
    persistent = continuous; offset = point;
    const std::string cold_lock = "relation-allocation/cold.lock";
    Arm(point);
    allocation_phase = AllocationPhase::Acquire;
    const bool acquired = worldloom::core::AcquireExclusiveLock(cold_lock);
    Disarm();
    Require(injected && calls == point + 1 && !acquired, "冷启动锁获取的真实分配失败明确拒绝");
    Require(worldloom::core::AcquireExclusiveLock(cold_lock), "冷启动失败后原生锁立即重取成功");
    Require(worldloom::core::ReleaseExclusiveLock(cold_lock), "冷启动重试真实释放原生锁");
    Require(source.ExportCheckpoint() == expected, "冷启动失败和重试保持来源世界");
    std::printf("allocation_cold_lock offset=%zu mode=%s injected=1 retry_acquired=1 released=1 status=passed\n",
        point, mode);
}

void CheckColdChildren([[maybe_unused]] const char* argument, std::size_t points) {
#if defined(_WIN32)
    std::vector<wchar_t> module_path(32768);
    const DWORD length = ::GetModuleFileNameW(nullptr, module_path.data(), static_cast<DWORD>(module_path.size()));
    Require(length != 0 && length < module_path.size(), "读取实际模块路径成功且没有截断");
    const std::filesystem::path executable(std::wstring(module_path.data(), length));
    const std::wstring quoted_argument = L"\"" + executable.native() + L"\"";
#elif defined(__linux__)
    const auto executable = std::filesystem::read_symlink("/proc/self/exe");
    Require(executable.is_absolute(), "冷启动子进程绑定实际模块路径");
#else
    const auto executable = std::filesystem::absolute(worldloom::core::PlatformPath(std::string(argument)));
#endif
    const auto previous = std::filesystem::current_path();
    for (std::size_t point = 0; point < points; ++point) {
        for (const bool continuous : {false, true}) {
            if (point == 0 && !continuous) continue;
            const auto number = std::to_string(point);
            const char* fault_mode = continuous ? "persistent" : "single";
            const auto directory = previous / ("cold-" + number + "-" + fault_mode);
            std::filesystem::create_directories(directory);
            Require(std::filesystem::is_directory(directory), "冷启动子进程使用独立目录");
            std::filesystem::current_path(directory);
            int code = -1;
#if defined(_WIN32)
            const auto wide_number = std::to_wstring(point);
            const std::wstring wide_mode = continuous ? L"persistent" : L"single";
            code = static_cast<int>(::_wspawnl(_P_WAIT, executable.c_str(), quoted_argument.c_str(),
                L"--cold-lock-offset", wide_number.c_str(), L"--cold-lock-mode", wide_mode.c_str(),
                static_cast<const wchar_t*>(nullptr)));
#else
            const auto child = ::fork();
            if (child == 0) {
                ::execl(executable.c_str(), executable.c_str(), "--cold-lock-offset", number.c_str(),
                    "--cold-lock-mode", fault_mode, static_cast<const char*>(nullptr));
                std::_Exit(127);
            }
            if (child > 0) {
                int status = 0;
                pid_t waited;
                do { waited = ::waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
                if (waited == child && WIFEXITED(status)) code = WEXITSTATUS(status);
            }
#endif
            std::filesystem::current_path(previous);
            Require(code == 0, "每个注册表冷启动故障点在独立进程内拒绝并立即重试成功");
            std::printf("allocation_cold_subprocess offset=%zu mode=%s exit=%d status=passed\n", point, fault_mode, code);
        }
    }
}

void Scan(const Case& test, const WorldRuntime& source, const WorldCheckpoint& expected, const std::vector<u8>& golden) {
    stage = test.name;
    offset = kMeasure;
    const auto measured = Run(test, kMeasure, source, expected, golden);
    Require(measured.allocations != 0 && !injected && !measured.threw, "无故障控制测得真实准备和返回分配点");
    const auto repeated = Run(test, kMeasure, source, expected, golden);
    Require(repeated.allocations == measured.allocations && !injected && !repeated.threw,
        "连续控制的逐调用分配点一致");
    const auto points = measured.allocations;
    if (measure_only) {
        std::printf("allocation_group=%s mode=%s points=%zu measure_only=1\n", stage, mode, points);
        return;
    }
    Require(!single_offset || requested_offset <= points, "指定偏移在实际分配或末尾哨兵范围");
    std::size_t rejected = 0, propagated = 0, retried = 0, sentinels = 0, replaced_count = 0, temporary_count = 0;
    const auto first = single_offset ? requested_offset : std::size_t{0};
    const auto last = single_offset ? requested_offset : points;
    for (offset = first; offset <= last; ++offset) {
        const auto result = Run(test, offset, source, expected, golden);
        Require(injected == (offset < points), "全部实测分配点均触发，末尾哨兵没有注入");
        rejected += injected; propagated += result.threw; retried += result.retried;
        sentinels += !injected; replaced_count += result.replaced; temporary_count += result.temporary_retained;
    }
    std::printf("allocation_group=%s mode=%s points=%zu injected_rejections=%zu propagated=%zu retries=%zu sentinels=%zu replacements=%zu temporary_retained=%zu status=passed\n",
        stage, mode, points, rejected, propagated, retried, sentinels, replaced_count, temporary_count);
}
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        Disarm();
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s mode=%s offset=%zu injected=%d core_completed=%d\n",
            stage, mode, offset, injected, core_completed);
        std::_Exit(86);
    });
    std::string_view requested_stage = "all";
    bool cold_only = false, cold_persistent = false, cold_mode_set = false, ordinary_options = false;
    std::size_t cold_offset = 0;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        ordinary_options = ordinary_options || argument == "--measure" || argument == "--stage" ||
            argument == "--mode" || argument == "--offset";
        if (argument == "--cold-lock-offset" && index + 1 < argc) {
            if (cold_only) return 2;
            const std::string_view number = argv[++index];
            const auto parsed = std::from_chars(number.data(), number.data() + number.size(), cold_offset);
            if (number.empty() || parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size()) return 2;
            cold_only = true;
        } else if (argument == "--cold-lock-mode" && index + 1 < argc) {
            if (cold_mode_set) return 2;
            const std::string_view selected = argv[++index];
            if (selected != "single" && selected != "persistent") return 2;
            cold_persistent = selected == "persistent";
            cold_mode_set = true;
        } else if (argument == "--measure") measure_only = true;
        else if (argument == "--stage" && index + 1 < argc) requested_stage = argv[++index];
        else if (argument == "--mode" && index + 1 < argc) requested_mode = argv[++index];
        else if (argument == "--offset" && index + 1 < argc) {
            if (single_offset) return 2;
            const std::string_view number = argv[++index];
            const auto parsed = std::from_chars(number.data(), number.data() + number.size(), requested_offset);
            if (number.empty() || parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size()) return 2;
            single_offset = true;
        } else { std::fprintf(stderr, "unknown argument\n"); return 2; }
    }
    if ((cold_only && ordinary_options) || (cold_mode_set && !cold_only)) return 2;
    if (measure_only && single_offset) return 2;
    if (requested_mode != "all" && requested_mode != "single" && requested_mode != "persistent") return 2;
    std::filesystem::create_directories(std::filesystem::path(kPath).parent_path());
    const auto source = reference::RebuildRuntime();
    const auto expected = reference::ExpectedCheckpoint();
    const std::vector<u8> golden(reference::ownership_created.begin(), reference::ownership_created.end());
    Require(source->ExportCheckpoint() == expected && golden.size() == 2700 &&
        expected.relations.Get()->facts.size() == 1 && expected.actions.size() == 1 && expected.receipts.size() == 1,
        "实际非空保管场景与独立完整预期和参考字节相符");
    const auto cold_points = ColdRegistryAllocationPoints();
    std::printf("allocation_cold_registry points=%zu\n", cold_points);
    if (cold_only) {
        Require(cold_offset < cold_points || (cold_points == 0 && cold_offset == 0), "冷启动偏移属于实际初始化分配范围");
        CheckColdLock(cold_offset, cold_persistent, *source, expected);
        return 0;
    }
    // 首次注册表构造的每个分配点独立失败并立即重试，逐调用扫描保持稳定计数。
    CheckColdLock(0, false, *source, expected);
    CheckColdChildren(argv[0], cold_points);
    bool found = false;
    for (const auto& test : kCases) {
        if (requested_stage != "all" && requested_stage != test.name) continue;
        found = true;
        for (const auto* fault_mode : {"single", "persistent"}) {
            if (requested_mode != "all" && requested_mode != fault_mode) continue;
            mode = fault_mode; persistent = std::string_view(mode) == "persistent";
            Scan(test, *source, expected, golden);
        }
    }
    if (!found) { std::fprintf(stderr, "unknown stage\n"); return 2; }
    std::printf("world_relations_file_allocation checks=%zu measure_only=%d status=passed\n", checks, measure_only);
    return 0;
}
