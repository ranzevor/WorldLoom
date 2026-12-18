// 完整关系日志逐分配验证旧边界、拥有型交付和真实文件追加，关闭注入后立即重试。
#include <worldloom/kernel/world_persistence.hpp>

#include <algorithm>
#include <array>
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
#include <malloc.h>
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0;
enum class AllocationPhase { Preparation, Acquire, FileBody, Flush, Directory, Release };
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
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();
constexpr std::string_view kPath = "journal-allocation/history.wlj";

void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        Disarm();
        std::fprintf(stderr, "FAIL stage=%s mode=%s offset=%zu injected=%d core_completed=%d reason=%s\n",
            stage, mode, offset, injected, core_completed, reason);
        std::exit(1);
    }
}
enum class Operation {
    History, Read, ReadStream, ReadForward, ReadStreamForward, Append, AppendAlias, Save,
    SaveForward, SaveStream, SaveFile, Replay, ReplayStream, ReplayFile
};
enum class Rejection { None, Input, History, Prefix, FileSync, DirectorySync, Release };
struct Case {
    const char* name;
    Operation operation;
    bool child = false;
    bool diagnostic = false;
    Rejection rejection = Rejection::None;
    bool first_file = false;
    [[nodiscard]] bool Reading() const noexcept {
        return operation >= Operation::Read && operation <= Operation::ReadStreamForward;
    }
    [[nodiscard]] bool Replaying() const noexcept { return operation >= Operation::Replay; }
    [[nodiscard]] bool MemoryWrite() const noexcept {
        return operation == Operation::Append || operation == Operation::AppendAlias ||
            operation == Operation::Save || operation == Operation::SaveForward;
    }
    [[nodiscard]] bool Saving() const noexcept {
        return operation == Operation::Save || operation == Operation::SaveForward ||
            operation == Operation::SaveStream || operation == Operation::SaveFile;
    }
    [[nodiscard]] bool File() const noexcept {
        return operation == Operation::SaveFile || operation == Operation::ReplayFile;
    }
};
constexpr std::array kCases{
    Case{"history_root", Operation::History},
    Case{"history_child", Operation::History, true},
    Case{"history_invalid_diagnostic", Operation::History, true, true, Rejection::History},
    Case{"read_root", Operation::Read},
    Case{"read_child", Operation::Read, true},
    Case{"read_stream_root", Operation::ReadStream},
    Case{"read_stream_child", Operation::ReadStream, true},
    Case{"read_forward_root", Operation::ReadForward},
    Case{"read_forward_child", Operation::ReadForward, true},
    Case{"read_stream_forward_root", Operation::ReadStreamForward},
    Case{"read_stream_forward_child", Operation::ReadStreamForward, true},
    Case{"read_invalid", Operation::Read, false, false, Rejection::Input},
    Case{"read_stream_invalid", Operation::ReadStream, true, false, Rejection::Input},
    Case{"append_root", Operation::Append},
    Case{"append_child", Operation::Append, true},
    Case{"append_alias_root", Operation::AppendAlias},
    Case{"append_alias_child", Operation::AppendAlias, true},
    Case{"append_invalid_diagnostic", Operation::Append, true, true, Rejection::Prefix},
    Case{"save_root", Operation::Save},
    Case{"save_child", Operation::Save, true},
    Case{"save_forward_root", Operation::SaveForward},
    Case{"save_forward_child", Operation::SaveForward, true},
    Case{"save_stream_root", Operation::SaveStream},
    Case{"save_stream_child", Operation::SaveStream, true},
    Case{"save_file_first", Operation::SaveFile, false, false, Rejection::None, true},
    Case{"save_file_root", Operation::SaveFile},
    Case{"save_file_child", Operation::SaveFile, true},
    Case{"save_file_invalid_prefix", Operation::SaveFile, true, false, Rejection::Prefix},
    Case{"save_file_sync_rejected", Operation::SaveFile, false, false, Rejection::FileSync},
    Case{"save_file_directory_rejected", Operation::SaveFile, false, false, Rejection::DirectorySync},
    Case{"save_file_release_rejected", Operation::SaveFile, true, false, Rejection::Release},
    Case{"replay_root", Operation::Replay},
    Case{"replay_child", Operation::Replay, true},
    Case{"replay_diagnostic", Operation::Replay, true, true},
    Case{"replay_stream_root", Operation::ReplayStream},
    Case{"replay_stream_child", Operation::ReplayStream, true},
    Case{"replay_stream_diagnostic", Operation::ReplayStream, true, true},
    Case{"replay_file_root", Operation::ReplayFile},
    Case{"replay_file_child", Operation::ReplayFile, true},
    Case{"replay_file_diagnostic", Operation::ReplayFile, true, true},
    Case{"replay_invalid_diagnostic", Operation::Replay, true, true, Rejection::Input},
    Case{"replay_stream_invalid_diagnostic", Operation::ReplayStream, true, true, Rejection::Input},
    Case{"replay_file_invalid_diagnostic", Operation::ReplayFile, true, true, Rejection::Input}
};
struct Scenario {
    std::unique_ptr<WorldRuntime> source;
    WorldCheckpoint first;
    WorldCheckpoint last;
    ActionId active = 0;
    ActionReceipt running_receipt;
    std::vector<u8> first_frame, last_frame, latest_payload, journal;
};
struct Result {
    std::size_t allocations = 0;
    bool threw = false;
    bool retried = false;
    bool visible_append = false;
};

RelationOptions Options() {
    RelationOptions result;
    result.limits.source = {"journal-allocation-capacity", 1, 9531};
    RelationTypeDefinition type;
    type.key = {100, 1}; type.meaning = "保管";
    type.source = {"journal-allocation-custody", 1, 9532};
    type.roles = {{1, "物件", 1, 1, true}, {2, "保管人", 1, 1, false}};
    type.attributes = {{31, {31, PropertyValueKind::TEXT, true, "移交说明", "字节"}}};
    result.types.emplace(type.key, type);
    return result;
}
RelationFactSpec Spec(u64 object, u64 custodian, WorldTime begin) {
    RelationFactSpec result;
    result.type = {100, 1}; result.endpoints = {{1, {object}}, {2, {custodian}}};
    result.begin = begin;
    result.attributes = {{31, PropertyValue(std::string(257, 'c'))}};
    return result;
}
RuleDefinition Rule(RuleId id) {
    RuleDefinition rule;
    rule.source = {"journal-allocation-rule", id == 11 ? 1ull : id == 12 ? 2ull : 3ull, 9540 + id};
    rule.evaluator = [id](const ActionSnapshot& view) {
        ActionEvaluation result;
        if (!view.HasEntity(PersistentIdentity{1}) || !view.HasEntity(PersistentIdentity{2}) ||
            !view.HasEntity(PersistentIdentity{3}) || !view.HasEntity(PersistentIdentity{4})) {
            result.state = ActionState::REJECTED; result.reason = "保管参与者不存在"; return result;
        }
        result.state = view.request.action_id == 0 && id != 31
            ? ActionState::COMPLETED : view.request.requested_state;
        result.reason = "保管边界已采用";
        if (id == 11) result.relation_effects = {{RelationEffectKind::CREATE, {}, Spec(1, 2, view.time)}};
        if (id == 12) result.relation_effects = {{RelationEffectKind::CLOSE, {1}, {}},
            {RelationEffectKind::CREATE, {}, Spec(1, 3, view.time)}};
        if (id == 31 && view.request.action_id == 0) {
            result.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-2})}};
            auto planned = Spec(4, 2, 10); planned.planned_end = 30;
            result.relation_effects = {{RelationEffectKind::CREATE, {}, planned}};
        }
        if (id == 31 && view.request.action_id != 0 && view.request.requested_state == ActionState::CANCELLED)
            result.relation_effects = {{RelationEffectKind::CLOSE, {3}, {}}};
        return result;
    };
    return rule;
}
void Bind(WorldRuntime& world) {
    for (const auto id : {11ull, 12ull, 31ull})
        Require(world.RegisterRuleSet(id, Rule(id)) == ErrorCode::SUCCESS, "安装真实关系与预约规则");
}
ActionRequest Request(const WorldRuntime& world, RuleId rule, u64 key) {
    return {.address = world.GetAddress(), .actor = {2}, .target = {1}, .rule_id = rule,
        .request_id = key, .expected_revision = world.GetRevision(), .at_time = world.GetWorldTime(),
        .parameters = std::string(173, 'r')};
}
std::unique_ptr<WorldRuntime> Initial() {
    auto result = std::make_unique<WorldRuntime>(WorldAddress{953, 1}, 4, 0, 2, 3, Options());
    for (u64 id = 1; id <= 4; ++id)
        Require(result->CreateEntity({id}, {{1, PropertyValue(i64{10})},
            {2, PropertyValue(std::string(240, 'e'))}}).Succeeded(), "正式创建非空保管实体");
    Bind(*result);
    Require(result->SubmitAction(Request(*result, 11, 111)).Succeeded(), "正式建立初始保管");
    Require(result->AdvanceTime(5) == ErrorCode::SUCCESS, "正式推进移交时刻");
    Require(result->SubmitAction(Request(*result, 12, 112)).Succeeded(), "正式保留旧保管终止并建立新来源");
    Require(result->StartLongAction(Request(*result, 31, 131)).Succeeded(), "正式采用活动预约与未来保管");
    return result;
}
void CompleteScenario(Scenario* result) {
    result->first = result->source->ExportCheckpoint();
    result->active = result->first.active_actions.begin()->first;
    result->running_receipt = result->source->AdvanceLongAction(result->active, ActionState::RUNNING, 6, 132);
    Require(result->running_receipt.Succeeded(), "正式推进已有预约行动阶段");
    Require(result->source->CreateEntity({5}, {{1, PropertyValue(i64{19})},
        {2, PropertyValue(std::string(180, 'n'))}}).Succeeded(), "正式新增具有出生来源的实体");
    result->last = result->source->ExportCheckpoint();
    Require(WorldRuntime::CheckCheckpointHistory(result->first, result->last) == ErrorCode::SUCCESS &&
        result->last.active_actions.size() == 1 && !result->last.active_actions.begin()->second.reservations.empty() &&
        result->last.actions.size() == 3 && result->last.receipts.size() == 4 &&
        result->last.relations.Get()->facts.size() == 3 && result->last.relations.Get()->facts.at({1}).closed.has_value(),
        "完整有效历史包含终止关系、多个规则来源、出生历史和非空活动预约");
    Require(WorldCheckpointCodec::Encode(result->last, &result->latest_payload) == ErrorCode::SUCCESS,
        "正式编码完整后边界");
    auto previous = std::make_unique<WorldRuntime>(result->first.address, 4, result->first.time, 2, 3, Options());
    Bind(*previous);
    Require(previous->RestoreCheckpoint(result->first) == ErrorCode::SUCCESS, "实际规则目标恢复前边界");
    Require(WorldEventJournal::Save(*previous, &result->first_frame).Succeeded() &&
        WorldEventJournal::Save(*result->source, &result->last_frame).Succeeded(), "真实成功控制建立两个独立完整帧");
    result->journal = result->first_frame;
    Require(WorldEventJournal::Save(*result->source, &result->journal).Succeeded() &&
        result->journal.size() == result->first_frame.size() + result->last_frame.size() &&
        WorldEventJournal::ReadLatest(result->journal).payload == result->latest_payload,
        "连续成功控制交付两帧完整历史和原始末帧载荷");
}
std::array<Scenario, 2> Scenarios() {
    std::array<Scenario, 2> result;
    result[0].source = Initial();
    Require(result[0].source->CloneForBranch({953, 2}, &result[1].source) == ErrorCode::SUCCESS,
        "真实非空根边界形成子分支");
    CompleteScenario(&result[0]); CompleteScenario(&result[1]);
    Require(result[0].last.branch.Get()->forks.empty() && result[1].last.branch.Get()->forks.size() == 1 &&
        result[1].last.relations.Get()->facts.at({1}).created.address == result[0].last.address &&
        result[1].last.events.back().origin.address == result[1].last.address,
        "根与子分支分别保留自身历史和真实祖先关系来源");
    return result;
}
std::unique_ptr<WorldRuntime> Target(const WorldCheckpoint& point) {
    auto result = std::make_unique<WorldRuntime>(point.address, point.time_domain, point.time,
        point.definition_version, point.time_domain_version, Options());
    Bind(*result);
    Require(result->RestoreCheckpoint(point) == ErrorCode::SUCCESS &&
        result->ExportCheckpoint() == point, "非空旧目标具有相同实际安装与已知正式历史");
    return result;
}
std::string Text(std::span<const u8> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}
void Write(const std::string& path, std::span<const u8> bytes) {
    std::ofstream stream(worldloom::core::PlatformPath(path), std::ios::binary | std::ios::trunc);
    Require(stream.is_open(), "实际日志文件可打开");
    stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    stream.close();
    Require(!stream.fail(), "旧日志前缀完整写入实际文件");
}
std::vector<u8> ReadFile(const std::string& path) {
    std::ifstream stream(worldloom::core::PlatformPath(path), std::ios::binary);
    Require(stream.is_open(), "实际日志文件可读取");
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
void CheckLock(const std::string& lock) {
    Require(worldloom::core::AcquireExclusiveLock(lock), "真实日志锁可获取");
    Require(worldloom::core::ReleaseExclusiveLock(lock), "真实日志锁可释放");
}
std::vector<u8> Joined(std::span<const u8> prefix, std::span<const u8> frame) {
    std::vector<u8> result(prefix.begin(), prefix.end());
    result.insert(result.end(), frame.begin(), frame.end());
    return result;
}
// 普通包装函数的局部返回必须在关闭NRVO时仍能拒绝或传播分配失败。
WorldJournalReadResult ForwardRead(std::span<const u8> input) {
    auto result = WorldEventJournal::ReadLatest(input);
    return result;
}
WorldJournalReadResult ForwardReadStream(std::istream& input) {
    auto result = WorldEventJournal::ReadLatestFromStream(input);
    return result;
}
CheckpointPersistReceipt ForwardSave(const WorldRuntime& source, std::vector<u8>* output) {
    auto result = WorldEventJournal::Save(source, output);
    return result;
}

Result Run(const Case& test, std::size_t point, const Scenario& scenario) {
    auto target = Target(scenario.first);
    const auto before_target = target->ExportCheckpoint();
    const auto before_first = scenario.first, before_last = scenario.last;
    std::vector<u8> input = scenario.journal;
    if (test.rejection == Rejection::Input) input[0] ^= 1;
    const auto before_input = input;
    std::vector<u8> journal = test.operation == Operation::AppendAlias ? scenario.journal : scenario.first_frame;
    if (test.rejection == Rejection::Prefix) journal[0] ^= 1;
    const auto before_journal = journal;
    const auto expected_journal = Joined(
        test.operation == Operation::AppendAlias ? scenario.journal : scenario.first_frame, scenario.last_frame);
    std::vector<u8> output(173, 0x5a);
    const auto before_output = output;
    const auto prefix_text = Text(scenario.first_frame);
    const auto expected_stream_text = Text(Joined(scenario.first_frame, scenario.last_frame));
    std::istringstream input_stream(Text(input), std::ios::in | std::ios::binary);
    std::ostringstream output_stream(prefix_text, std::ios::out | std::ios::binary | std::ios::ate);
    std::string diagnostic(0, '\0');
    auto* error = test.diagnostic ? &diagnostic : nullptr;
    const std::string path(kPath), lock = path + ".lock";
    std::vector<u8> file_before, file_expected;
    if (test.File()) {
        if (test.operation == Operation::ReplayFile) {
            file_before = input; file_expected = input; Write(path, input);
        } else {
            file_before = test.first_file ? std::vector<u8>{} : journal;
            file_expected = test.first_file ? scenario.last_frame : Joined(scenario.first_frame, scenario.last_frame);
            if (test.first_file) {
                std::error_code removal_error;
                (void)std::filesystem::remove(worldloom::core::PlatformPath(path), removal_error);
                Require(!removal_error && !std::filesystem::exists(worldloom::core::PlatformPath(path)),
                    "首帧控制使用真实不存在的目标文件");
            } else Write(path, file_before);
        }
        // 逐调用扫描前真实暖锁；注册表冷初始化由独立存档回归逐进程验证。
        CheckLock(lock);
    }
    unsigned acquire_calls = 0, release_calls = 0, flush_calls = 0, directory_calls = 0;
    bool acquired = false, released = false, rejecting = test.rejection != Rejection::None;
    bool native_file_synced = false, native_directory_synced = false;
    const WorldEventJournal::LockAcquireCallback acquire = [&](const std::string& name, std::string*) {
        allocation_phase = AllocationPhase::Acquire;
        ++acquire_calls;
        acquired = worldloom::core::AcquireExclusiveLock(name);
        allocation_phase = AllocationPhase::FileBody;
        return acquired;
    };
    const WorldEventJournal::LockReleaseCallback release = [&](const std::string& name, std::string* message) {
        allocation_phase = AllocationPhase::Release;
        ++release_calls;
        released = worldloom::core::ReleaseExclusiveLock(name);
        if (released && rejecting && test.rejection == Rejection::Release) {
            *message = "日志锁释放确认未交付";
            return false;
        }
        return released;
    };
    const PersistenceFlushCallback flush = [&](std::string* message) {
        allocation_phase = AllocationPhase::Flush;
        ++flush_calls;
        native_file_synced = worldloom::core::SyncFileSync(path, message);
        if (native_file_synced && rejecting && test.rejection == Rejection::FileSync) {
            *message = "日志文件同步确认未交付";
            return false;
        }
        return native_file_synced;
    };
    const PersistenceDirectorySyncCallback directory = [&](const std::string& parent, std::string* message) {
        allocation_phase = AllocationPhase::Directory;
        ++directory_calls;
        native_directory_synced = worldloom::core::SyncDirectory(parent);
        if (native_directory_synced && rejecting && test.rejection == Rejection::DirectorySync) {
            *message = "日志目录同步确认未交付";
            return false;
        }
        return native_directory_synced;
    };
    CheckpointPersistReceipt receipt;
    auto code = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    bool truncated_tail = true, read_success = false, read_rejected_empty = false, read_reason = false;
    Revision read_revision = 0;
    auto invoke = [&] {
        switch (test.operation) {
        case Operation::History:
            code = WorldRuntime::CheckCheckpointHistory(
                rejecting ? scenario.last : scenario.first, rejecting ? scenario.first : scenario.last, error);
            break;
        case Operation::Read:
        case Operation::ReadStream:
        case Operation::ReadForward:
        case Operation::ReadStreamForward: {
            auto read = test.operation == Operation::Read ? WorldEventJournal::ReadLatest(input) :
                test.operation == Operation::ReadStream ? WorldEventJournal::ReadLatestFromStream(input_stream) :
                test.operation == Operation::ReadForward ? ForwardRead(input) : ForwardReadStream(input_stream);
            code = read.error_code; read_success = read.Succeeded(); truncated_tail = read.truncated_tail;
            read_revision = read.revision; read_rejected_empty = read.payload.empty(); read_reason = !read.reason.empty();
            if (read_success) output.swap(read.payload);
            break;
        }
        case Operation::Append:
            code = WorldEventJournal::Append(scenario.last.revision, scenario.latest_payload, &journal, error);
            break;
        case Operation::AppendAlias: {
            const std::span<const u8> payload(journal.data() + journal.size() - scenario.latest_payload.size(),
                scenario.latest_payload.size());
            code = WorldEventJournal::Append(scenario.last.revision, payload, &journal, error);
            break;
        }
        case Operation::Save: receipt = WorldEventJournal::Save(*scenario.source, &journal); break;
        case Operation::SaveForward: receipt = ForwardSave(*scenario.source, &journal); break;
        case Operation::SaveStream: receipt = WorldEventJournal::SaveToStream(*scenario.source, output_stream); break;
        case Operation::SaveFile:
            receipt = WorldEventJournal::SaveToFile(*scenario.source, path, flush, directory, acquire, release);
            break;
        case Operation::Replay: code = WorldEventJournal::ReplayLatest(*target, input, &truncated_tail, error); break;
        case Operation::ReplayStream:
            code = WorldEventJournal::ReplayLatestFromStream(*target, input_stream, &truncated_tail, error);
            break;
        case Operation::ReplayFile:
            code = WorldEventJournal::ReplayLatestFromFile(*target, path, &truncated_tail, error);
            break;
        }
    };
    Arm(point);
    bool threw = false;
    try { invoke(); core_completed = true; }
    catch (const std::bad_alloc&) { threw = true; }
    catch (...) { Disarm(); Require(false, "入口仅允许实际分配异常传播"); }
    Disarm();
    const auto allocation_count = calls;
    const bool succeeded = !threw && (test.Saving() ? receipt.Succeeded() :
        test.Reading() ? read_success : code == ErrorCode::SUCCESS);
    Require(!threw || injected, "传播异常来自实际分配注入");
    Require(succeeded == (!injected && !rejecting), "全部实际故障点拒绝，合法末尾哨兵完整成功");
    Require(scenario.source->ExportCheckpoint() == before_last && scenario.first == before_first &&
        scenario.last == before_last && input == before_input, "完整来源世界、两端历史和借用输入原字节保持");
    Require(target->ExportCheckpoint() == (test.Replaying() && succeeded ? scenario.last : before_target),
        "恢复全部成功才采用完整新边界，其他入口保持非空旧目标");
    if (test.Reading()) {
        Require(output == (succeeded ? scenario.latest_payload : before_output),
            "拥有型交付失败保持非空旧输出，成功只交付完整末帧");
        if (succeeded) Require(read_revision == scenario.last.revision && !truncated_tail,
            "拥有型结果交付真实修订和完整尾部");
        if (!threw && !succeeded) Require(read_rejected_empty && read_reason,
            "读取拒绝不交付残缺载荷并保留实际原因");
    } else Require(output == before_output, "非读取入口保持无关非空旧字节输出");
    Require(journal == (test.MemoryWrite() && succeeded ? expected_journal : before_journal),
        "内存追加成功交付完整新历史，拒绝保持全部旧字节");
    if (test.operation == Operation::SaveStream) {
        const auto actual = output_stream.str();
        Require(actual.size() >= prefix_text.size() && actual.size() <= expected_stream_text.size() &&
            std::equal(actual.begin(), actual.end(), expected_stream_text.begin()),
            "真实流保留旧前缀，故障只可留下本帧已消费前缀");
        if (succeeded) Require(actual == expected_stream_text, "输出流成功完整接受独立关系帧");
    } else Require(output_stream.str() == prefix_text, "其他入口保持已有真实输出流字节");
    bool visible_append = false;
    if (test.File()) {
        const bool exists = std::filesystem::exists(worldloom::core::PlatformPath(path));
        const auto actual = exists ? ReadFile(path) : std::vector<u8>{};
        if (test.operation == Operation::SaveFile) {
            visible_append = actual == file_expected;
            Require(actual == file_before || visible_append,
                "实际文件写前保持旧前缀，写后只可呈现完整新帧");
            Require(!succeeded || visible_append, "文件成功回执对应真实完整追加");
            Require(acquire_calls <= 1 && release_calls <= 1 && flush_calls <= 1 && directory_calls <= 1,
                "同一文件尝试的各阶段最多调用一次");
            Require(!acquired || (release_calls == 1 && released), "异常展开后真实释放已经获取的日志锁");
            Require(flush_calls == 0 || visible_append, "只有完整帧真实可见后才执行文件同步");
            Require(directory_calls == 0 || native_file_synced, "目录同步只在原生文件同步之后执行");
            if (test.rejection == Rejection::Prefix)
                Require(actual == file_before && flush_calls == 0 && directory_calls == 0,
                    "非法真实前缀不能追加、同步文件或目录");
            if (succeeded) Require(receipt.lock_acquired && receipt.lock_released && receipt.synced_file &&
                receipt.synced_dir && native_file_synced && native_directory_synced,
                "文件成功覆盖真实锁、文件同步和目录同步");
        } else Require(actual == file_before && exists, "文件恢复保持完整来源文件");
        CheckLock(lock);
    }
    if (!injected && rejecting) {
        Require(!threw, "业务拒绝在无分配故障时正常返回");
        if (test.rejection == Rejection::History)
            Require(code == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID && !diagnostic.empty(),
                "公开历史拒绝真实修订倒退并交付独立诊断");
        if (test.rejection == Rejection::Input)
            Require(code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
                (!test.diagnostic || !diagnostic.empty()), "完整非法输入拒绝并交付独立诊断");
        if (test.rejection == Rejection::Prefix)
            Require((test.Saving() ? receipt.error_code : code) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
                (!test.diagnostic || !diagnostic.empty()), "真实非法前缀保持并返回明确诊断");
        if (test.rejection == Rejection::FileSync)
            Require(receipt.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED &&
                receipt.persisted && !receipt.synced_file && visible_append,
                "文件同步确认拒绝保留实际完整新帧");
        if (test.rejection == Rejection::DirectorySync)
            Require(receipt.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED &&
                receipt.persisted && receipt.synced_file && !receipt.synced_dir && visible_append,
                "目录同步确认拒绝保留完整新帧和文件同步阶段");
        if (test.rejection == Rejection::Release)
            Require(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED &&
                receipt.persisted && receipt.synced_file && receipt.synced_dir && !receipt.lock_released && visible_append,
                "释放确认拒绝保留完整新帧和两次实际同步");
    }
    bool retried = false;
    if (!succeeded) {
        retried = true;
        rejecting = false;
        if (test.rejection == Rejection::Input) {
            input = scenario.journal;
            if (test.operation == Operation::ReplayFile) Write(path, input);
        }
        if (test.rejection == Rejection::Prefix) {
            journal = scenario.first_frame;
            if (test.operation == Operation::SaveFile) Write(path, scenario.first_frame);
        }
        input_stream.str(Text(input)); input_stream.clear();
        output_stream.str(prefix_text); output_stream.clear(); output_stream.seekp(0, std::ios::end);
        acquire_calls = release_calls = flush_calls = directory_calls = 0;
        acquired = released = native_file_synced = native_directory_synced = false;
        truncated_tail = true; read_success = false;
        invoke();
        const bool retry_success = test.Saving() ? receipt.Succeeded() :
            test.Reading() ? read_success : code == ErrorCode::SUCCESS;
        Require(retry_success, "关闭注入并提供合法前缀后立即重试成功");
        Require(scenario.source->ExportCheckpoint() == before_last && scenario.first == before_first &&
            scenario.last == before_last &&
            target->ExportCheckpoint() == (test.Replaying() ? scenario.last : before_target),
            "重试保持来源并完整恢复或保护非空旧目标");
        Require(output == (test.Reading() ? scenario.latest_payload : before_output),
            "重试完整交付拥有型载荷，其他入口保持旧字节输出");
        if (test.MemoryWrite()) Require(journal == expected_journal, "立即重试完整追加真实内存历史");
        if (test.operation == Operation::SaveStream)
            Require(output_stream.str() == expected_stream_text, "流重试完整交付原前缀和独立新帧");
        if (test.operation == Operation::SaveFile) {
            const auto initial_valid_prefix = test.first_file ? std::vector<u8>{} : scenario.first_frame;
            const auto expected = visible_append ? Joined(file_expected, scenario.last_frame) :
                Joined(initial_valid_prefix, scenario.last_frame);
            Require(ReadFile(path) == expected && receipt.synced_file && receipt.synced_dir &&
                receipt.lock_acquired && receipt.lock_released && native_file_synced && native_directory_synced,
                "立即重试核真实磁盘前缀，完整已写帧允许同字节重复并实际同步");
            Require(WorldEventJournal::ReadLatest(ReadFile(path)).payload == scenario.latest_payload,
                "重试后的完整文件仍可验证全部真实历史");
        }
        if (test.operation == Operation::ReplayFile)
            Require(ReadFile(path) == input, "重试保持合法输入日志文件完整字节");
        if (test.File()) CheckLock(lock);
    }
    if (test.Replaying()) {
        Require(target->AdvanceLongAction(scenario.active, ActionState::RUNNING, 6, 132) == scenario.running_receipt &&
            target->ExportCheckpoint() == scenario.last, "完整恢复后的原阶段请求只返回原回执");
        Require(target->AdvanceLongAction(scenario.active, ActionState::CANCELLED, 7, 133).Succeeded(),
            "恢复后正式继续活动行动并解除预约");
        const auto continued = target->ExportCheckpoint();
        Require(continued.active_actions.empty() && continued.relations.Get()->facts.at({3}).IsCancelled() &&
            continued.entities.at({2}).fields.at(1) == PropertyValue(i64{10}) &&
            scenario.source->ExportCheckpoint() == scenario.last,
            "后续行动取消未来关系、归还预约资源并保持来源世界");
    }
    return {allocation_count, threw, retried, visible_append};
}

void Scan(const Case& test, const Scenario& scenario) {
    stage = test.name; offset = kMeasure;
    const auto measured = Run(test, kMeasure, scenario);
    Require(measured.allocations != 0 && !injected && !measured.threw, "无故障控制测得真实准备、读取和交付分配点");
    const auto repeated = Run(test, kMeasure, scenario);
    Require(repeated.allocations == measured.allocations && !injected && !repeated.threw,
        "两个无故障控制的逐调用分配计数一致");
    const auto points = measured.allocations;
    if (measure_only) {
        std::printf("allocation_group=%s mode=%s points=%zu measure_only=1\n", stage, mode, points);
        return;
    }
    Require(!single_offset || requested_offset <= points, "指定偏移属于真实分配或末尾哨兵范围");
    std::size_t rejected = 0, propagated = 0, retried = 0, sentinels = 0, visible = 0;
    const auto first = single_offset ? requested_offset : std::size_t{0};
    const auto last = single_offset ? requested_offset : points;
    for (offset = first; offset <= last; ++offset) {
        const auto result = Run(test, offset, scenario);
        Require(injected == (offset < points), "全部实测分配点均触发且末尾哨兵不注入");
        rejected += injected; propagated += result.threw; retried += result.retried;
        sentinels += !injected; visible += result.visible_append;
    }
    std::printf("allocation_group=%s mode=%s points=%zu injected_rejections=%zu propagated=%zu retries=%zu sentinels=%zu visible_appends=%zu status=passed\n",
        stage, mode, points, rejected, propagated, retried, sentinels, visible);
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
    bool stage_set = false, mode_set = false;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        if (argument == "--measure") {
            if (measure_only) return 2;
            measure_only = true;
        } else if (argument == "--stage" && index + 1 < argc) {
            if (stage_set) return 2;
            requested_stage = argv[++index]; stage_set = true;
        } else if (argument == "--mode" && index + 1 < argc) {
            if (mode_set) return 2;
            requested_mode = argv[++index]; mode_set = true;
        } else if (argument == "--offset" && index + 1 < argc) {
            if (single_offset) return 2;
            const std::string_view number = argv[++index];
            const auto parsed = std::from_chars(number.data(), number.data() + number.size(), requested_offset);
            if (number.empty() || parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size()) return 2;
            single_offset = true;
        } else { std::fprintf(stderr, "unknown argument\n"); return 2; }
    }
    if ((measure_only && single_offset) ||
        (requested_mode != "all" && requested_mode != "single" && requested_mode != "persistent")) return 2;
    bool found = false;
    for (const auto& test : kCases) found = found || requested_stage == "all" || requested_stage == test.name;
    if (!found) { std::fprintf(stderr, "unknown stage\n"); return 2; }
    std::filesystem::create_directories(std::filesystem::path(kPath).parent_path());
    const auto scenarios = Scenarios();
    std::size_t groups = 0;
    for (const auto& test : kCases) {
        if (requested_stage != "all" && requested_stage != test.name) continue;
        for (const auto* fault_mode : {"single", "persistent"}) {
            if (requested_mode != "all" && requested_mode != fault_mode) continue;
            mode = fault_mode; persistent = std::string_view(mode) == "persistent";
            Scan(test, scenarios[test.child ? 1 : 0]);
            ++groups;
        }
    }
    std::printf("world_relations_journal_allocation groups=%zu checks=%zu measure_only=%d status=passed\n",
        groups, checks, measure_only);
    return 0;
}
