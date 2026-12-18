// 实际日志追加先核完整磁盘历史，拒绝时保留全部字节并释放真实文件锁。
#include <worldloom/kernel/world_persistence.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kAddress{941, 1};
const std::filesystem::path kDirectory = "jn-file";
unsigned checks = 0, failures = 0;

void Check(bool value, const char* reason) {
    ++checks;
    if (!value) {
        ++failures;
        std::fprintf(stderr, "FAIL check=%u reason=%s\n", checks, reason);
    }
}
void Require(bool value, const char* reason) {
    Check(value, reason);
    if (!value) std::exit(1);
}
std::vector<u8> Encode(const WorldCheckpoint& point) {
    std::vector<u8> bytes;
    Require(WorldCheckpointCodec::Encode(point, &bytes) == ErrorCode::SUCCESS,
        "正式检查点完整编码");
    return bytes;
}
void Put32(std::vector<u8>& bytes, u32 value) {
    for (unsigned shift = 0; shift != 32; shift += 8)
        bytes.push_back(static_cast<u8>(value >> shift));
}
void Put64(std::vector<u8>& bytes, u64 value) {
    for (unsigned shift = 0; shift != 64; shift += 8)
        bytes.push_back(static_cast<u8>(value >> shift));
}
// 独立构造公开小端外头，坏前缀不能通过受测追加入口生成。
std::vector<u8> Frame(const WorldCheckpoint& point, std::span<const u8> payload) {
    u64 checksum = 14695981039346656037ull;
    for (const auto value : payload) {
        checksum ^= value;
        checksum *= 1099511628211ull;
    }
    std::vector<u8> frame;
    Put32(frame, kWorldCheckpointJournalMagic);
    Put32(frame, point.schema_version);
    Put64(frame, point.revision);
    Put64(frame, payload.size());
    Put64(frame, checksum);
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}
std::vector<u8> Joined(std::span<const u8> first, std::span<const u8> second) {
    std::vector<u8> result(first.begin(), first.end());
    result.insert(result.end(), second.begin(), second.end());
    return result;
}
std::vector<u8> Read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(input.is_open(), "打开实际日志文件读取");
    const std::vector<u8> result{std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    Require(!input.bad(), "实际日志文件读取完整");
    return result;
}
void Write(const std::filesystem::path& path, std::span<const u8> bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    Require(output.is_open(), "打开实际日志文件写入");
    if (!bytes.empty())
        output.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
    output.close();
    Require(!output.fail(), "独立参考日志字节写入真实文件");
}
void Bind(WorldRuntime& world) {
    Require(world.RegisterRule(41, [](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        if (!snapshot.HasEntity(snapshot.request.actor) || !snapshot.HasEntity(snapshot.request.target)) {
            result.state = ActionState::REJECTED;
            result.reason = "行动参与者不存在";
        } else if (snapshot.request.requested_state == ActionState::COMPLETED) {
            result.state = ActionState::COMPLETED;
            result.mutations.push_back({snapshot.request.target, 1, MutationOp::SET,
                PropertyValue(i64{9})});
        } else {
            result.state = ActionState::RUNNING;
            result.reservation_mutations.push_back({snapshot.request.actor, 1, MutationOp::ADD,
                PropertyValue(i64{-2})});
        }
        return result;
    }) == ErrorCode::SUCCESS, "安装真实预约和完成规则");
}
struct Fixture {
    WorldCheckpoint pending, completed;
    std::vector<u8> first, last, first_frame, last_frame;
};
Fixture MakeFixture() {
    WorldRuntime source(kAddress);
    Require(source.CreateEntity({9}, {{1, PropertyValue(i64{7})},
        {2, PropertyValue(std::string(211, 'h'))}}).Succeeded(), "正式创建预约主体及非空文本");
    Require(source.CreateEntity({10}, {{1, PropertyValue(i64{0})}}).Succeeded(),
        "正式创建完成效果目标");
    Bind(source);
    const ActionRequest request{source.GetAddress(), {9}, {10}, 41, 900, 0, WorldTime{0},
        "预约后完成", 0, ActionState::PREPARED};
    const auto started = source.StartLongAction(request);
    Require(started.Succeeded(), "正式开始含实际资源预约的行动");
    Fixture result;
    result.pending = source.ExportCheckpoint();
    Require(source.AdvanceLongAction(started.action_id, ActionState::COMPLETED, 2, 901).Succeeded(),
        "正式完成并消费实际预约");
    result.completed = source.ExportCheckpoint();
    Require(WorldRuntime::CheckCheckpoint(result.pending) == ErrorCode::SUCCESS &&
        WorldRuntime::CheckCheckpoint(result.completed) == ErrorCode::SUCCESS &&
        !result.pending.entities.empty() && !result.pending.active_actions.empty() &&
        result.completed.active_actions.empty() && !result.completed.receipts.empty() &&
        !result.completed.events.empty() && result.completed.revision > result.pending.revision,
        "预约和终态构成真实非空合法连续边界");
    result.first = Encode(result.pending);
    result.last = Encode(result.completed);
    result.first_frame = Frame(result.pending, result.first);
    result.last_frame = Frame(result.completed, result.last);
    return result;
}
std::unique_ptr<WorldRuntime> Runtime(const WorldCheckpoint& point) {
    auto result = std::make_unique<WorldRuntime>(point.address, point.time_domain, point.time,
        point.definition_version, point.time_domain_version);
    Bind(*result);
    Require(result->RestoreCheckpoint(point) == ErrorCode::SUCCESS && result->ExportCheckpoint() == point,
        "实际源世界完整恢复指定合法边界");
    return result;
}
void CheckLockFree(const std::string& path) {
    const bool acquired = worldloom::core::AcquireExclusiveLock(path + ".lock");
    Check(acquired, "返回后实际文件锁可立即重新获取");
    if (acquired) Check(worldloom::core::ReleaseExclusiveLock(path + ".lock"), "核验后释放真实文件锁");
}
enum class SyncFailure { NONE, FILE_FALSE, FILE_THROW, DIRECTORY_FALSE, DIRECTORY_THROW };
enum class ReleaseFailure { NONE, RETURN_FALSE, THROW };
struct Stages {
    unsigned files = 0, directories = 0, acquired = 0, released = 0;
    std::string order;

    CheckpointPersistReceipt Save(const WorldRuntime& world, const std::string& path,
        SyncFailure failure = SyncFailure::NONE, const WorldJournalReadOptions& options = {},
        const std::vector<u8>* acquired_prefix = nullptr, ReleaseFailure release_failure = ReleaseFailure::NONE) {
        return WorldEventJournal::SaveToFile(world, path,
            [&](std::string* diagnostic) {
                ++files;
                order += 'F';
                if (failure == SyncFailure::FILE_FALSE) return false;
                if (failure == SyncFailure::FILE_THROW) throw std::runtime_error("日志文件同步中断");
                return worldloom::core::SyncFileSync(path, diagnostic);
            },
            [&](const std::string& directory, std::string*) {
                ++directories;
                order += 'D';
                Check(directory == kDirectory.string(), "同步实际日志父目录");
                if (failure == SyncFailure::DIRECTORY_FALSE) return false;
                if (failure == SyncFailure::DIRECTORY_THROW) throw std::runtime_error("日志目录同步中断");
                return worldloom::core::SyncDirectory(directory);
            },
            [&](const std::string& lock, std::string*) {
                ++acquired;
                order += 'A';
                Check(lock == path + ".lock", "获取目标实际日志文件锁");
                const bool owned = worldloom::core::AcquireExclusiveLock(lock);
                if (owned && acquired_prefix != nullptr) {
                    Check(!worldloom::core::AcquireExclusiveLock(lock), "锁回调改写目标期间真实锁保持互斥");
                    Write(path, *acquired_prefix);
                }
                return owned;
            },
            [&](const std::string& lock, std::string*) {
                ++released;
                order += 'L';
                const bool free = worldloom::core::ReleaseExclusiveLock(lock);
                Check(free, "释放回调先关闭真实文件锁");
                if (release_failure == ReleaseFailure::RETURN_FALSE) return false;
                if (release_failure == ReleaseFailure::THROW) throw std::runtime_error("日志文件锁释放确认中断");
                return free;
            }, options);
    }
};
void RejectFile(const WorldRuntime& source, const std::vector<u8>& prefix, const char* reason) {
    const auto path = (kDirectory / "reject.wlj").string();
    Write(path, prefix);
    const auto before = source.ExportCheckpoint();
    Stages stages;
    const auto receipt = stages.Save(source, path);
    Check(receipt.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && !receipt.persisted &&
        !receipt.synced_file && !receipt.synced_dir && receipt.lock_acquired && receipt.lock_released, reason);
    Check(stages.acquired == 1 && stages.released == 1 && stages.files == 0 && stages.directories == 0 &&
        stages.order == "AL", "拒绝磁盘前缀不进入文件或目录同步");
    Check(Read(path) == prefix && source.ExportCheckpoint() == before,
        "拒绝追加保留实际全部磁盘字节和源完整边界");
    CheckLockFree(path);
}
void InvalidExistingFiles(const Fixture& fixture) {
    auto completed = Runtime(fixture.completed);
    auto pending = Runtime(fixture.pending);
    auto bad = fixture.first_frame;
    bad.at(24) ^= 1;
    RejectFile(*completed, bad, "拒绝完整坏校验值的真实前缀");
    RejectFile(*completed, Joined(bad, fixture.last_frame), "末合法记录不能掩盖较早完整坏帧");
    RejectFile(*pending, fixture.last_frame, "拒绝向实际较新磁盘边界追加倒退修订");

    auto changed = fixture.completed;
    changed.entities.at({9}).fields.at(2) = PropertyValue(std::string(211, 'z'));
    Require(WorldRuntime::CheckCheckpoint(changed) == ErrorCode::SUCCESS,
        "同修订不同字段的候选自身具有完整有效语义");
    auto alternate = Runtime(changed);
    Require(Encode(changed) != fixture.last, "同修订候选的真实载荷不同");
    RejectFile(*alternate, fixture.last_frame, "拒绝同修订不同有效载荷追加");

    const auto complete = Joined(fixture.first_frame, fixture.last_frame);
    for (const auto clipped : {std::size_t{1}, std::size_t{31},
        kWorldCheckpointJournalHeaderBytes, fixture.last_frame.size() - 1}) {
        const auto truncated = Joined(fixture.first_frame,
            std::span<const u8>(fixture.last_frame).first(clipped));
        const auto read = WorldEventJournal::ReadLatest(truncated);
        Require(read.Succeeded() && read.truncated_tail && read.payload == fixture.first,
            "可读截断尾仍能交付真实最后完整预约边界");
        RejectFile(*completed, truncated, "可读截断尾必须拒绝继续文件追加");
    }
    auto backwards = Joined(fixture.last_frame, fixture.first_frame);
    RejectFile(*completed, backwards, "已有磁盘历史中的倒退不能被新合法记录掩盖");
    const auto different_frame = Frame(changed, Encode(changed));
    RejectFile(*completed, Joined(complete, different_frame),
        "已有磁盘同修订异载荷不能被新合法记录掩盖");
}
void LegalFiles(const Fixture& fixture) {
    auto pending = Runtime(fixture.pending);
    auto completed = Runtime(fixture.completed);
    for (const bool exists : {false, true}) {
        const auto path = (kDirectory / (exists ? "empty.wlj" : "absent.wlj")).string();
        std::filesystem::remove(path);
        if (exists) Write(path, {});
        Require(std::filesystem::exists(path) == exists, "首帧控制具有真实不存在或空文件状态");
        Stages first;
        const auto saved = first.Save(*pending, path);
        Check(saved.Succeeded() && saved.encoded && saved.persisted && saved.synced_file && saved.synced_dir &&
            saved.lock_acquired && saved.lock_released && saved.revision == fixture.pending.revision &&
            saved.bytes == fixture.first.size() && first.files == 1 && first.directories == 1 &&
            first.acquired == 1 && first.released == 1 && first.order == "AFDL" && Read(path) == fixture.first_frame,
            "不存在或真实空文件通过完整实际首帧保存与同步");
        Stages second;
        const auto next = second.Save(*completed, path);
        const auto both = Joined(fixture.first_frame, fixture.last_frame);
        Check(next.Succeeded() && next.synced_file && next.synced_dir && second.order == "AFDL" && Read(path) == both,
            "完整连续文件历史合法追加下一真实边界");
        Stages duplicate;
        const auto repeated = duplicate.Save(*completed, path);
        Check(repeated.Succeeded() && repeated.synced_file && repeated.synced_dir && duplicate.order == "AFDL" &&
            Read(path) == Joined(both, fixture.last_frame), "同修订原字节重复保留完整帧且真实再次同步");
        WorldRuntime restored(kAddress);
        Bind(restored);
        bool truncated = true;
        Check(WorldEventJournal::ReplayLatestFromFile(restored, path, &truncated) == ErrorCode::SUCCESS &&
            !truncated && restored.ExportCheckpoint() == fixture.completed,
            "真实完整文件恢复实体、行动、预约终态、回执和事件");
        const auto before = restored.ExportCheckpoint();
        const auto retried = restored.AdvanceLongAction(fixture.completed.actions.begin()->first,
            ActionState::COMPLETED, 2, 901);
        Check(retried.Succeeded() && restored.ExportCheckpoint() == before,
            "实际文件恢复后原请求重试不重复消费预约或采用完成效果");
        CheckLockFree(path);
    }
    Check(pending->ExportCheckpoint() == fixture.pending && completed->ExportCheckpoint() == fixture.completed,
        "合法文件保存保持两个实际源世界");
}
void SyncFailures(const Fixture& fixture) {
    auto source = Runtime(fixture.completed);
    unsigned index = 0;
    for (const auto failure : {SyncFailure::FILE_FALSE, SyncFailure::FILE_THROW,
        SyncFailure::DIRECTORY_FALSE, SyncFailure::DIRECTORY_THROW}) {
        const auto path = (kDirectory / ("sync-" + std::to_string(index++) + ".wlj")).string();
        Write(path, fixture.first_frame);
        const bool file_failure = failure == SyncFailure::FILE_FALSE || failure == SyncFailure::FILE_THROW;
        Stages failed;
        const auto receipt = failed.Save(*source, path, failure);
        const auto written = Joined(fixture.first_frame, fixture.last_frame);
        Check(receipt.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED && receipt.encoded &&
            receipt.persisted && !receipt.synced_dir && receipt.synced_file == !file_failure &&
            receipt.lock_acquired && receipt.lock_released && failed.files == 1 &&
            failed.directories == (file_failure ? 0u : 1u) && failed.acquired == 1 && failed.released == 1 &&
            failed.order == (file_failure ? "AFL" : "AFDL") && Read(path) == written,
            "文件或目录同步拒绝及异常保留已经实际追加的完整字节");
        CheckLockFree(path);
        Stages retry;
        const auto retried = retry.Save(*source, path);
        Check(retried.Succeeded() && retried.synced_file && retried.synced_dir && retried.lock_acquired &&
            retried.lock_released && retry.order == "AFDL" && Read(path) == Joined(written, fixture.last_frame) &&
            source->ExportCheckpoint() == fixture.completed,
            "同步故障关闭后同原字节立即追加重复完整帧并真实同步成功");
        CheckLockFree(path);
    }
}
void FilePaths(const Fixture& fixture) {
    const auto path = (kDirectory / "paths.wlj").string();
    const auto journal = Joined(fixture.first_frame, fixture.last_frame);
    Write(path, journal);
    const std::array<std::string, 4> paths{path + std::string(1, '\0') + "suffix",
        path + std::string(1, '\0'), std::string(1, '\0') + path, ""};
    auto source = Runtime(fixture.completed);
    for (const auto& invalid : paths) {
        WorldRuntime target(kAddress);
        Bind(target);
        Require(target.CreateEntity({99}, {{1, PropertyValue(i64{17})},
            {2, PropertyValue(std::string(173, 'o'))}}).Succeeded(),
            "非法读路径控制保有非空旧正式实体和文本");
        const auto before = target.ExportCheckpoint();
        bool truncated = true;
        std::string diagnostic;
        Check(WorldEventJournal::ReplayLatestFromFile(target, invalid, &truncated, &diagnostic) ==
            ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && !truncated && target.ExportCheckpoint() == before,
            "文件恢复拒绝空路径和NUL截断并保护完整非空旧世界");
        Check(Read(path) == journal, "非法读路径不能改变合法前缀磁盘文件");
        Stages rejected;
        const auto saved = rejected.Save(*source, invalid);
        Check(saved.error_code != ErrorCode::SUCCESS && !saved.persisted && !saved.synced_file &&
            !saved.synced_dir && !saved.lock_acquired && !saved.lock_released && rejected.files == 0 &&
            rejected.directories == 0 && rejected.acquired == 0 && rejected.released == 0 &&
            rejected.order.empty() && Read(path) == journal && source->ExportCheckpoint() == fixture.completed,
            "非法写路径在取得锁之前拒绝并保护实际文件和源完整边界");
        Check(WorldEventJournal::ReplayLatestFromFile(target, path, &truncated, &diagnostic) ==
            ErrorCode::SUCCESS && !truncated && target.ExportCheckpoint() == fixture.completed,
            "非法路径拒绝后立即以合法文件恢复完整边界");
    }
    CheckLockFree(path);
}
void SameRevisionRawFile() {
    WorldRuntime negative({949, 1}, 7, 0, 2, 3), positive({949, 1}, 7, 0, 2, 3);
    Require(negative.CreateEntity({1}, {{1, PropertyValue(-0.0)},
        {2, PropertyValue(std::string(139, 'z'))}}).Succeeded() &&
        positive.CreateEntity({1}, {{1, PropertyValue(0.0)},
        {2, PropertyValue(std::string(139, 'z'))}}).Succeeded(), "实际文件正负零控制正式生成完整来源");
    const auto first = negative.ExportCheckpoint(), last = positive.ExportCheckpoint();
    const auto first_bytes = Encode(first), last_bytes = Encode(last);
    const auto& negative_value = first.entities.at({1}).fields.at(1);
    const auto& positive_value = last.entities.at({1}).fields.at(1);
    Require(std::get<f64>(negative_value.StorageValue()) == std::get<f64>(positive_value.StorageValue()) &&
        negative_value != positive_value && first != last && first_bytes != last_bytes && first.revision == last.revision,
        "实际文件正负零底层实数数值相等，属性和检查点按位不同且原编码不同");
    const auto first_frame = Frame(first, first_bytes), last_frame = Frame(last, last_bytes);
    RejectFile(positive, first_frame, "同修订正负零数值相等仍不能追加不同位模式和原字节");
    const auto path = (kDirectory / "raw-zero.wlj").string();
    const auto conflict = Joined(first_frame, last_frame);
    Write(path, conflict);
    WorldRuntime target({949, 1}, 7, 0, 2, 3);
    Require(target.RestoreCheckpoint(first) == ErrorCode::SUCCESS, "文件正负零恢复控制保有真实非空旧边界");
    bool truncated = true;
    Check(WorldEventJournal::ReplayLatestFromFile(target, path, &truncated) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
        !truncated && Encode(target.ExportCheckpoint()) == first_bytes && Read(path) == conflict,
        "实际文件全历史恢复按原字节拒绝正负零冲突，不能改写旧负零位模式");
    Check(Encode(negative.ExportCheckpoint()) == first_bytes && Encode(positive.ExportCheckpoint()) == last_bytes,
        "实际正负零文件拒绝保护两个完整来源的原编码");
    CheckLockFree(path);
}
u64 Little(std::span<const u8> bytes, std::size_t offset, unsigned width) {
    Require(width <= 8 && offset <= bytes.size() && width <= bytes.size() - offset,
        "实际原载荷独立小端读取范围有效");
    u64 value = 0;
    for (unsigned index = 0; index != width; ++index)
        value |= static_cast<u64>(bytes[offset + index]) << (8 * index);
    return value;
}
std::vector<u8> ReorderedScalarFields(const WorldCheckpoint& point, const std::vector<u8>& canonical) {
    // schema2固定语境为76B；首实体的数量、身份和字段数量各为8B，signed字段记录为13B。
    constexpr std::size_t entities = kWorldCheckpointHeaderBytes + 9 * 8 + 4;
    constexpr std::size_t fields = entities + 3 * 8;
    constexpr std::size_t field_bytes = 4 + 1 + 8;
    Require(point.profile == WorldRuntimeProfile::SCALAR && point.schema_version == 2 &&
        canonical.size() >= fields + 2 * field_bytes && Little(canonical, 4, 4) == 2 &&
        Little(canonical, 8, 8) == canonical.size() - kWorldCheckpointHeaderBytes &&
        Little(canonical, entities, 8) == 1 && Little(canonical, entities + 8, 8) == 1 &&
        Little(canonical, entities + 16, 8) == 2,
        "真实文件schema2参考布局确认为一个实体和两个字段");
    Require(Little(canonical, fields, 4) == 31 && canonical.at(fields + 4) == 2 &&
        Little(canonical, fields + 5, 8) == 11 && Little(canonical, fields + field_bytes, 4) == 67 &&
        canonical.at(fields + field_bytes + 4) == 2 && Little(canonical, fields + field_bytes + 5, 8) == 19,
        "独立核对实际文件来源两个不同signed字段和值");
    auto reordered = canonical;
    for (std::size_t index = 0; index != field_bytes; ++index) {
        const auto value = reordered[fields + index];
        reordered[fields + index] = reordered[fields + field_bytes + index];
        reordered[fields + field_bytes + index] = value;
    }
    u64 checksum = 14695981039346656037ull;
    for (std::size_t index = kWorldCheckpointHeaderBytes; index != reordered.size(); ++index) {
        checksum ^= reordered[index]; checksum *= 1099511628211ull;
    }
    for (unsigned index = 0; index != 8; ++index)
        reordered[16 + index] = static_cast<u8>(checksum >> (8 * index));
    WorldCheckpoint decoded;
    Require(WorldCheckpointCodec::Decode(reordered, &decoded) == ErrorCode::SUCCESS &&
        WorldRuntime::CheckCheckpoint(decoded) == ErrorCode::SUCCESS && decoded == point &&
        Encode(decoded) == canonical && reordered != canonical,
        "实际乱序字段原载荷完整解码合法，状态相等但原字节与规范编码不同");
    return reordered;
}
void SameStateDifferentRawFile() {
    WorldRuntime source({953, 1}, 7, 0, 2, 3);
    Require(source.CreateEntity({1}, {{31, PropertyValue(i64{11})}, {67, PropertyValue(i64{19})}}).Succeeded(),
        "实际文件原载荷次序控制正式生成完整实体");
    const auto point = source.ExportCheckpoint();
    const auto canonical = Encode(point), reordered = ReorderedScalarFields(point, canonical);
    const auto canonical_frame = Frame(point, canonical), reordered_frame = Frame(point, reordered);
    RejectFile(source, reordered_frame,
        "同修订完整状态相等也不能向不同原字段次序的实际文件追加规范编码");
    const auto path = (kDirectory / "raw-order.wlj").string();
    Write(path, reordered_frame);
    const auto single = WorldEventJournal::ReadLatest(Read(path));
    Check(single.Succeeded() && !single.truncated_tail && single.payload == reordered && single.revision == point.revision,
        "单个合法乱序字段实际文件读取保留完整原字节");
    WorldRuntime target({953, 1}, 7, 0, 2, 3);
    Require(target.CreateEntity({99}, {{1, PropertyValue(i64{7})}}).Succeeded(), "实际原载荷成功恢复控制具有非空旧世界");
    bool truncated = true;
    Check(WorldEventJournal::ReplayLatestFromFile(target, path, &truncated) == ErrorCode::SUCCESS &&
        !truncated && target.ExportCheckpoint() == point && Encode(target.ExportCheckpoint()) == canonical &&
        Read(path) == reordered_frame, "真实文件合法非规范原载荷完整恢复，磁盘仍保持原次序");
    const auto boundary = target.CaptureAdoptionBoundary();
    const auto conflict = Joined(canonical_frame, reordered_frame);
    Write(path, conflict);
    Check(WorldEventJournal::ReplayLatestFromFile(target, path, &truncated) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
        !truncated && target.ExportCheckpoint() == point && target.MatchesAdoptionBoundary(boundary) && Read(path) == conflict,
        "实际文件拒绝状态相等但同修订原字节冲突，不能悄然重新采用相同状态");
    Check(Encode(source.ExportCheckpoint()) == canonical && reordered != canonical,
        "实际原载荷次序拒绝保护完整正式来源和两份原编码");
    CheckLockFree(path);
}
void LockBoundaryFiles(const Fixture& fixture) {
    auto source = Runtime(fixture.completed);
    auto bad = fixture.first_frame;
    bad.at(24) ^= 1;
    const auto expected = Joined(fixture.first_frame, fixture.last_frame);
    const auto path = (kDirectory / "lock-boundary.wlj").string();
    for (const bool corrected : {false, true}) {
        Write(path, corrected ? bad : fixture.first_frame);
        const auto& acquired = corrected ? fixture.first_frame : bad;
        Stages stages;
        const auto receipt = stages.Save(*source, path, SyncFailure::NONE, {}, &acquired);
        Check(receipt.error_code == (corrected ? ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_EVENT_LOG_INVALID) &&
            receipt.encoded && receipt.persisted == corrected && receipt.synced_file == corrected &&
            receipt.synced_dir == corrected && receipt.lock_acquired && receipt.lock_released &&
            stages.acquired == 1 && stages.released == 1 && stages.files == (corrected ? 1u : 0u) &&
            stages.directories == (corrected ? 1u : 0u) && stages.order == (corrected ? "AFDL" : "AL"),
            "实际获取锁后重新核验磁盘，合法变坏拒绝且坏变合法成功");
        Check(Read(path) == (corrected ? expected : bad) && source->ExportCheckpoint() == fixture.completed &&
            Encode(source->ExportCheckpoint()) == fixture.last,
            "获取锁回调的实际前缀是追加依据，不能使用锁前缓存或改写源世界");
        CheckLockFree(path);
    }
}
void FileOptions(const Fixture& fixture) {
    auto source = Runtime(fixture.completed);
    const auto expected = Joined(fixture.first_frame, fixture.last_frame);
    struct Case { const char* label; WorldJournalReadOptions options; bool permitted; };
    const std::array<Case, 8> cases{{
        {"exact-bytes-and-frames", {static_cast<u64>(expected.size()), 2}, true},
        {"one-byte-short", {static_cast<u64>(expected.size() - 1), 2}, false},
        {"zero-total-bytes", {0, 2}, false},
        {"zero-frames", {static_cast<u64>(expected.size()), 0}, false},
        {"zero-both", {0, 0}, false},
        {"existing-frame-fills-budget", {static_cast<u64>(expected.size()), 1}, false},
        {"existing-prefix-over-total", {static_cast<u64>(fixture.first_frame.size() - 1), 2}, false},
        {"u64-maxima", {std::numeric_limits<u64>::max(), std::numeric_limits<u64>::max()}, true}
    }};
    const auto path = (kDirectory / "options.wlj").string();
    for (const auto& scenario : cases) {
        Write(path, fixture.first_frame);
        Stages stages;
        const auto receipt = stages.Save(*source, path, SyncFailure::NONE, scenario.options);
        Check(receipt.error_code == (scenario.permitted ? ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_EVENT_LOG_INVALID) &&
            receipt.encoded && receipt.persisted == scenario.permitted && receipt.synced_file == scenario.permitted &&
            receipt.synced_dir == scenario.permitted && receipt.lock_acquired && receipt.lock_released &&
            receipt.revision == fixture.completed.revision && receipt.bytes == fixture.last.size(),
            "实际文件追加按显式总字节和帧预算精确接受或拒绝");
        Check(stages.acquired == 1 && stages.released == 1 && stages.files == (scenario.permitted ? 1u : 0u) &&
            stages.directories == (scenario.permitted ? 1u : 0u) && stages.order == (scenario.permitted ? "AFDL" : "AL") &&
            Read(path) == (scenario.permitted ? expected : fixture.first_frame) &&
            source->ExportCheckpoint() == fixture.completed && Encode(source->ExportCheckpoint()) == fixture.last,
            "文件额度拒绝保护实际旧磁盘和完整源边界，并停止后续同步");
        CheckLockFree(path);
        std::printf("file_options_case=%s permitted=%u\n", scenario.label, scenario.permitted ? 1u : 0u);
    }
    const auto repeated = Joined(fixture.first_frame, fixture.first_frame);
    Write(path, repeated);
    WorldJournalReadOptions options{static_cast<u64>(repeated.size() + fixture.last_frame.size()), 2};
    Stages full;
    const auto rejected = full.Save(*source, path, SyncFailure::NONE, options);
    Check(rejected.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && !rejected.persisted &&
        full.files == 0 && full.directories == 0 && full.order == "AL" && Read(path) == repeated,
        "相同原字节重复文件帧各占实际预算，帧满拒绝保留全部字节");
    CheckLockFree(path);
    ++options.max_frames;
    Stages retry;
    const auto retried = retry.Save(*source, path, SyncFailure::NONE, options);
    Check(retried.Succeeded() && retried.synced_file && retried.synced_dir && retry.order == "AFDL" &&
        Read(path) == Joined(repeated, fixture.last_frame) && source->ExportCheckpoint() == fixture.completed,
        "提高真实文件帧预算后立即追加成功且保留已有重复帧");
    CheckLockFree(path);

    const auto absent = (kDirectory / "options-absent.wlj").string();
    std::filesystem::remove(absent);
    Require(!std::filesystem::exists(absent), "无目标额度拒绝控制具有真实不存在文件");
    Stages empty_reject;
    const auto empty_failed = empty_reject.Save(*source, absent, SyncFailure::NONE, {0, 1});
    Check(empty_failed.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && !empty_failed.persisted &&
        empty_failed.lock_acquired && empty_failed.lock_released && empty_reject.order == "AL" &&
        empty_reject.files == 0 && empty_reject.directories == 0 && !std::filesystem::exists(absent),
        "零总额度拒绝不能提前创建不存在的实际日志目标");
    CheckLockFree(absent);
    Stages empty_retry;
    const auto empty_saved = empty_retry.Save(*source, absent, SyncFailure::NONE,
        {static_cast<u64>(fixture.last_frame.size()), 1});
    Check(empty_saved.Succeeded() && empty_saved.synced_file && empty_saved.synced_dir && empty_retry.order == "AFDL" &&
        Read(absent) == fixture.last_frame && source->ExportCheckpoint() == fixture.completed,
        "不存在文件提高到精确首帧预算后实际保存成功");
    CheckLockFree(absent);
}
void NonReadableTargets(const Fixture& fixture) {
    auto source = Runtime(fixture.completed);
    const auto directory = kDirectory / "target-dir";
    std::filesystem::create_directory(directory);
    const auto sentinel = directory / "keep";
    const std::vector<u8> sentinel_bytes{9, 2, 1};
    Write(sentinel, sentinel_bytes);
    const auto path = directory.string();
    Stages stages;
    const auto receipt = stages.Save(*source, path);
    Check(receipt.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && !receipt.persisted &&
        !receipt.synced_file && !receipt.synced_dir && receipt.lock_acquired && receipt.lock_released &&
        stages.order == "AL" && stages.files == 0 && stages.directories == 0 &&
        std::filesystem::is_directory(directory) && Read(sentinel) == sentinel_bytes &&
        source->ExportCheckpoint() == fixture.completed,
        "实际既有目录不能被当作不存在或可追加日志，保留目录内真实文件");
    CheckLockFree(path);
    Require(std::filesystem::remove(sentinel) && std::filesystem::remove(directory), "释放实际目录拒绝控制的自有文件");
#if defined(_WIN32)
    const auto held_path = (kDirectory / "read-held.wlj").string();
    Write(held_path, fixture.first_frame);
    const auto native = worldloom::core::PlatformPath(held_path);
    const auto holder = ::CreateFileW(native.c_str(), GENERIC_WRITE, FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(holder != INVALID_HANDLE_VALUE, "实际共享句柄允许写入但禁止其他读取句柄");
    std::error_code status_error;
    const auto status = std::filesystem::status(native, status_error);
    Require(!status_error && std::filesystem::is_regular_file(status), "读取拒绝控制仍是实际既有普通文件");
    std::ifstream denied(native, std::ios::binary);
    Require(!denied.is_open(), "真实Windows共享政策确实拒绝普通文件读取");
    std::ofstream writable(native, std::ios::binary | std::ios::app);
    Require(writable.is_open(), "读取拒绝控制仍能实际打开追加写入句柄");
    writable.close();
    Require(!writable.fail(), "零字节写入控制关闭真实可写句柄");
    Stages blocked;
    const auto rejected = blocked.Save(*source, held_path);
    Check(rejected.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && !rejected.persisted &&
        !rejected.synced_file && !rejected.synced_dir && rejected.lock_acquired && rejected.lock_released &&
        blocked.order == "AL" && blocked.files == 0 && blocked.directories == 0,
        "存在且可写但真实无法读取的文件必须拒绝，不能当作空日志追加");
    Check(::CloseHandle(holder) != FALSE, "关闭真实读取拒绝控制句柄");
    Check(Read(held_path) == fixture.first_frame && source->ExportCheckpoint() == fixture.completed,
        "真实读取拒绝保持完整旧文件和正式来源");
    CheckLockFree(held_path);
    Stages reopened;
    const auto retried = reopened.Save(*source, held_path);
    Check(retried.Succeeded() && retried.synced_file && retried.synced_dir && reopened.order == "AFDL" &&
        Read(held_path) == Joined(fixture.first_frame, fixture.last_frame),
        "真实共享读取阻塞关闭后立即依据完整前缀追加成功");
    CheckLockFree(held_path);
    std::printf("file_access_case=windows-read-sharing-denial\n");
#else
    const auto loop = kDirectory / "status-loop";
    std::filesystem::remove(loop);
    std::error_code link_error;
    std::filesystem::create_symlink("status-loop", loop, link_error);
    Require(!link_error, "实际建立循环符号链接状态查询控制");
    std::error_code status_error;
    (void)std::filesystem::status(loop, status_error);
    Require(status_error && status_error != std::errc::no_such_file_or_directory,
        "真实循环链接产生状态查询错误，不能归类为文件不存在");
    Stages failed;
    const auto rejected = failed.Save(*source, loop.string());
    Check(rejected.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && !rejected.persisted &&
        !rejected.synced_file && !rejected.synced_dir && rejected.lock_acquired && rejected.lock_released &&
        failed.order == "AL" && failed.files == 0 && failed.directories == 0 &&
        std::filesystem::is_symlink(std::filesystem::symlink_status(loop)) &&
        std::filesystem::read_symlink(loop) == std::filesystem::path("status-loop") &&
        source->ExportCheckpoint() == fixture.completed,
        "实际状态查询错误拒绝追加与同步并保留原符号链接");
    CheckLockFree(loop.string());
    Require(std::filesystem::remove(loop), "仅清理状态错误控制的自有链接");
    std::printf("file_access_case=posix-status-link-loop\n");
#endif
    Check(source->ExportCheckpoint() == fixture.completed && Encode(source->ExportCheckpoint()) == fixture.last,
        "目标状态和实际打开拒绝控制保持完整正式来源原字节");
}
void ReleaseFailures(const Fixture& fixture) {
    auto source = Runtime(fixture.completed);
    const auto appended = Joined(fixture.first_frame, fixture.last_frame);
    auto bad = fixture.first_frame;
    bad.at(24) ^= 1;
    const auto path = (kDirectory / "release.wlj").string();
    for (const auto release : {ReleaseFailure::RETURN_FALSE, ReleaseFailure::THROW}) {
        for (unsigned body = 0; body != 4; ++body) {
            Write(path, body == 1 ? bad : fixture.first_frame);
            const auto failure = body == 2 ? SyncFailure::FILE_FALSE
                : body == 3 ? SyncFailure::DIRECTORY_FALSE : SyncFailure::NONE;
            Stages stages;
            const auto receipt = stages.Save(*source, path, failure, {}, nullptr, release);
            const auto expected_code = body == 0 ? ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED
                : body == 1 ? ErrorCode::ERR_WORLD_EVENT_LOG_INVALID : ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
            Check(receipt.error_code == expected_code && receipt.encoded && receipt.persisted == (body != 1) &&
                receipt.synced_file == (body == 0 || body == 3) && receipt.synced_dir == (body == 0) &&
                receipt.lock_acquired && !receipt.lock_released && stages.acquired == 1 && stages.released == 1 &&
                stages.files == (body == 1 ? 0u : 1u) && stages.directories == (body == 0 || body == 3 ? 1u : 0u) &&
                stages.order == (body == 1 ? "AL" : body == 2 ? "AFL" : "AFDL"),
                "真实释放后确认拒绝或异常仅覆盖成功主体，保留已有历史或同步错误");
            Check(Read(path) == (body == 1 ? bad : appended) && source->ExportCheckpoint() == fixture.completed &&
                Encode(source->ExportCheckpoint()) == fixture.last,
                "释放确认失败保持实际已可见完整帧或原坏前缀，且源世界不受影响");
            CheckLockFree(path);
            if (body == 1) Write(path, fixture.first_frame);
            Stages retry;
            const auto retried = retry.Save(*source, path);
            const auto expected = body == 1 ? appended : Joined(appended, fixture.last_frame);
            Check(retried.Succeeded() && retried.synced_file && retried.synced_dir && retried.lock_acquired &&
                retried.lock_released && retry.order == "AFDL" && Read(path) == expected &&
                source->ExportCheckpoint() == fixture.completed,
                "释放确认故障关闭后真实重取锁，按实际完整前缀立即重试成功");
            CheckLockFree(path);
            std::printf("file_release_case=body-%u confirmation=%s\n", body,
                release == ReleaseFailure::THROW ? "throw" : "false");
        }
    }
}
RelationOptions RelationConfig() {
    RelationOptions result;
    result.limits.source = {"journal-file-limits", 1, 9511};
    RelationTypeDefinition type;
    type.key = {100, 1};
    type.meaning = "保管";
    type.source = {"journal-file-custody", 1, 9512};
    type.roles = {{1, "物件", 1, 1, true}, {2, "保管人", 1, 1, false}};
    result.types.emplace(type.key, type);
    return result;
}
RuleDefinition RelationRule(RuleId id) {
    RuleDefinition result;
    result.source = {"journal-file-rule", id, 9600 + id};
    result.evaluator = [id](const ActionSnapshot& snapshot) {
        ActionEvaluation value;
        if (!snapshot.HasEntity({1}) || !snapshot.HasEntity({2}) ||
            !snapshot.HasEntity({3}) || !snapshot.HasEntity({4})) {
            value.state = ActionState::REJECTED;
            value.reason = "保管参与者不存在";
            return value;
        }
        RelationFactSpec spec;
        spec.type = {100, 1};
        spec.begin = snapshot.time;
        spec.endpoints = {{1, {1}}, {2, {id == 52 ? 3ull : 2ull}}};
        value.state = ActionState::COMPLETED;
        if (id == 51) value.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
        if (id == 52 || id == 53)
            value.relation_effects = {{RelationEffectKind::CLOSE, {id == 52 ? 1ull : 2ull}, {}},
                {RelationEffectKind::CREATE, {}, spec}};
        if (id == 61) {
            value.state = snapshot.request.action_id == 0 ? ActionState::PREPARED : snapshot.request.requested_state;
            if (snapshot.request.action_id == 0) {
                value.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-2})}};
                spec.endpoints = {{1, {4}}, {2, {2}}};
                spec.begin = 10;
                spec.planned_end = 30;
                value.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
            } else if (snapshot.request.requested_state == ActionState::CANCELLED) {
                value.relation_effects = {{RelationEffectKind::CLOSE, {3}, {}}};
            }
        }
        return value;
    };
    return result;
}
void BindRelations(WorldRuntime& world) {
    for (auto id : {51ull, 52ull, 53ull, 61ull})
        Require(world.RegisterRuleSet(id, RelationRule(id)) == ErrorCode::SUCCESS,
            "实际安装保管、移交和活动预约规则");
}
ActionRequest RelationRequest(const WorldRuntime& world, RuleId id, u64 key) {
    return {.address = world.GetAddress(), .actor = {2}, .target = {1}, .rule_id = id,
        .request_id = key, .expected_revision = world.GetRevision(), .at_time = world.GetWorldTime()};
}
std::unique_ptr<WorldRuntime> RelationSource(WorldAddress address = {951, 1},
    TimeDomainId domain = 7, DefinitionVersion definition = 2, TimeDomainVersion time_version = 3,
    const RelationOptions& options = RelationConfig()) {
    auto world = std::make_unique<WorldRuntime>(address, domain, 0, definition, time_version, options);
    for (u64 id = 1; id <= 4; ++id)
        Require(world->CreateEntity({id}, {{1, PropertyValue(i64{10})},
            {2, PropertyValue(std::string(169, 'r'))}}).Succeeded(), "正式创建完整关系参与者");
    BindRelations(*world);
    Require(world->SubmitAction(RelationRequest(*world, 51, 511)).Succeeded(), "正式建立初始保管关系");
    return world;
}
WorldRuntimeInstallation RelationInstallation(const WorldCheckpoint& point) {
    WorldRuntimeInstallation result;
    result.address = point.address;
    result.profile = point.profile;
    result.time_domain = point.time_domain;
    result.definition_version = point.definition_version;
    result.time_domain_version = point.time_domain_version;
    result.relations = point.relations.Get()->options;
    for (auto id : {51ull, 52ull, 53ull, 61ull}) result.rules.emplace(id, RelationRule(id));
    return result;
}
std::unique_ptr<WorldRuntime> RelationRuntime(const WorldCheckpoint& point) {
    Require(WorldRuntime::CheckCheckpoint(point) == ErrorCode::SUCCESS, "关系来源单独完整有效");
    std::unique_ptr<WorldRuntime> result;
    Require(WorldRuntime::CreateFromCheckpoint(point, RelationInstallation(point), &result) ==
        ErrorCode::SUCCESS && result && result->ExportCheckpoint() == point,
        "按真实安装契约恢复完整关系来源");
    return result;
}
struct RelationFixture {
    WorldCheckpoint first, last, child_first, child_last;
};
RelationFixture MakeRelationFixture() {
    auto source = RelationSource();
    RelationFixture result;
    result.first = source->ExportCheckpoint();
    Require(source->AdvanceTime(5) == ErrorCode::SUCCESS, "正式推进关系移交时刻");
    Require(source->SubmitAction(RelationRequest(*source, 52, 512)).Succeeded(), "正式关闭旧保管并移交");
    auto start = RelationRequest(*source, 61, 611);
    start.requested_state = ActionState::PREPARED;
    Require(source->StartLongAction(start).Succeeded(),
        "正式采用活动资源预约和未来事实");
    result.last = source->ExportCheckpoint();
    std::unique_ptr<WorldRuntime> child;
    Require(source->CloneForBranch({951, 2}, &child) == ErrorCode::SUCCESS,
        "真实完整根边界形成子分支");
    result.child_first = child->ExportCheckpoint();
    const auto running = child->AdvanceLongAction(result.last.active_actions.begin()->first, ActionState::RUNNING, 6, 612);
    if (!running.Succeeded()) std::fprintf(stderr, "FAIL stage=relation-child-running code=%u reason=%s\n",
        static_cast<unsigned>(running.error_code), running.reason.c_str());
    Require(running.Succeeded(),
        "子分支正式推进祖先活动预约行动");
    result.child_last = child->ExportCheckpoint();
    Require(result.first.revision < result.last.revision && result.child_first.revision < result.child_last.revision &&
        result.last.active_actions.size() == 1 && result.last.relations.Get()->facts.at({1}).closed.has_value() &&
        result.last.active_actions.begin()->second.state == ActionState::PREPARED &&
        result.child_last.active_actions.size() == 1 &&
        result.child_last.active_actions.begin()->second.state == ActionState::RUNNING &&
        result.last.relations.Get()->facts.at({3}).spec.begin == 10 &&
        result.child_last.branch.Get()->forks.size() == 1,
        "根和子分支来源包含过去终止、未来事实、活动预约及祖先链");
    for (const auto* point : {&result.first, &result.last, &result.child_first, &result.child_last})
        Require(WorldRuntime::CheckCheckpoint(*point) == ErrorCode::SUCCESS,
            "每个实际关系文件边界单独有效");
    return result;
}
void ContinueRelationFile(WorldRuntime& world) {
    const auto before = world.ExportCheckpoint();
    Require(before.active_actions.size() == 1, "恢复活动预约仍完整存在");
    const auto action = before.active_actions.begin()->first;
    const auto cancel = world.AdvanceLongAction(action, ActionState::CANCELLED, 7, 613);
    Check(cancel.Succeeded(), "实际文件恢复后正式取消原活动预约");
    if (!cancel.Succeeded()) return;
    const auto cancelled = world.ExportCheckpoint();
    Check(cancelled.active_actions.empty() && cancelled.relations.Get()->facts.at({3}).IsCancelled() &&
        cancelled.entities.at({2}).fields.at(1) == PropertyValue(i64{10}),
        "取消保留未来事实历史并准确释放一次资源预约");
    Check(world.AdvanceLongAction(action, ActionState::CANCELLED, 7, 613) == cancel &&
        world.ExportCheckpoint() == cancelled, "恢复后原取消请求幂等保持完整边界");
    const auto request = RelationRequest(world, 53, 513);
    const auto transfer = world.SubmitAction(request);
    Check(transfer.Succeeded(), "实际文件恢复后再次正式移交物件");
    if (!transfer.Succeeded()) return;
    const auto after = world.ExportCheckpoint();
    Check(after.relations.Get()->facts.size() == 4 && after.relations.Get()->next_relation_id == 5 &&
        after.relations.Get()->facts.at({2}).closed.has_value() &&
        WorldRuntime::CheckCheckpoint(after) == ErrorCode::SUCCESS,
        "恢复后的正式移交新增事实且保持完整祖先和发布历史");
    Check(world.SubmitAction(request) == transfer && world.ExportCheckpoint() == after,
        "恢复后原移交请求不重复采用正式效果");
}
void RelationFiles(const RelationFixture& fixture) {
    for (const bool child : {false, true}) {
        const auto& first = child ? fixture.child_first : fixture.first;
        const auto& last = child ? fixture.child_last : fixture.last;
        const auto first_bytes = Encode(first), last_bytes = Encode(last);
        const auto log = Joined(Frame(first, first_bytes), Frame(last, last_bytes));
        const auto path = (kDirectory / (child ? "relation-child.wlj" : "relation-root.wlj")).string();
        Write(path, {});
        auto initial = RelationRuntime(first), latest = RelationRuntime(last);
        Stages first_stages, last_stages;
        const auto saved_first = first_stages.Save(*initial, path);
        const auto saved_last = last_stages.Save(*latest, path);
        Check(saved_first.Succeeded() && saved_last.Succeeded() && saved_first.synced_file &&
            saved_first.synced_dir && saved_last.synced_file && saved_last.synced_dir &&
            saved_first.lock_acquired && saved_first.lock_released && saved_last.lock_acquired &&
            saved_last.lock_released && saved_first.revision == first.revision && saved_last.revision == last.revision &&
            saved_first.bytes == first_bytes.size() && saved_last.bytes == last_bytes.size() &&
            first_stages.files == 1 && first_stages.directories == 1 && first_stages.acquired == 1 && first_stages.released == 1 &&
            last_stages.files == 1 && last_stages.directories == 1 && last_stages.acquired == 1 && last_stages.released == 1 &&
            first_stages.order == "AFDL" && last_stages.order == "AFDL" && Read(path) == log,
            "根和子分支各自完整真实文件连续保存及同步");
        auto target = RelationRuntime(first);
        bool truncated = true;
        Check(WorldEventJournal::ReplayLatestFromFile(*target, path, &truncated) == ErrorCode::SUCCESS &&
            !truncated && target->ExportCheckpoint() == last, "真实安装关系目标从文件恢复全部完整边界");
        if (target->ExportCheckpoint() == last) ContinueRelationFile(*target);

        const auto read = WorldEventJournal::ReadLatest(Read(path));
        Check(read.Succeeded() && !read.truncated_tail && read.payload == last_bytes,
            "实际关系文件完整读取交付原末帧字节");
        auto owner = RelationSource();
        const auto old_owner = owner.get();
        const auto old_boundary = owner->ExportCheckpoint();
        const auto installation = RelationInstallation(last);
        Check(WorldPersistenceStore::CreateFromBytes(read.payload, installation, &owner) == ErrorCode::SUCCESS &&
            owner.get() != old_owner && owner->ExportCheckpoint() == last,
            "日志末帧按显式实际规则安装交付完整新实例");
        if (owner->ExportCheckpoint() == last) ContinueRelationFile(*owner);
        else Check(owner.get() == old_owner && owner->ExportCheckpoint() == old_boundary,
            "新实例交付失败保护完整非空旧所有者");
        Check(initial->ExportCheckpoint() == first && latest->ExportCheckpoint() == last && Read(path) == log,
            "文件恢复与正式后续行动保持两个完整来源及磁盘字节");
        CheckLockFree(path);
    }
}
void RejectRelationFile(const WorldCheckpoint& before, const WorldCheckpoint& after) {
    Require(after.revision > before.revision && WorldRuntime::CheckCheckpoint(before) == ErrorCode::SUCCESS &&
        WorldRuntime::CheckCheckpoint(after) == ErrorCode::SUCCESS,
        "跨段控制两端单独合法且修订递增");
    const auto prefix = Frame(before, Encode(before));
    auto source = after.profile == WorldRuntimeProfile::RELATIONS ? RelationRuntime(after) : Runtime(after);
    RejectFile(*source, prefix, "真实关系文件拒绝安装版本、配置、profile或世界段切换");
}
void RelationSegments(const RelationFixture& fixture) {
    auto changed = fixture.last;
    ++changed.definition_version;
    RejectRelationFile(fixture.first, changed);
    changed = fixture.last;
    ++changed.time_domain_version;
    RejectRelationFile(fixture.first, changed);
    changed = fixture.last;
    ++changed.relations.Get()->options.limits.source.content_fingerprint;
    RejectRelationFile(fixture.first, changed);
    changed = fixture.last;
    ++changed.relations.Get()->options.limits.max_facts;
    RejectRelationFile(fixture.first, changed);
    changed = fixture.last;
    ++changed.relations.Get()->options.types.at({100, 1}).source.content_fingerprint;
    RejectRelationFile(fixture.first, changed);
    RejectRelationFile(fixture.first, fixture.child_last);
    for (const auto context : {0u, 1u}) {
        auto different = RelationSource(context == 0 ? WorldAddress{952, 1} : WorldAddress{951, 1},
            context == 0 ? TimeDomainId{7} : TimeDomainId{8});
        Require(different->CreateEntity({5}, {{1, PropertyValue(i64{15})}}).Succeeded(),
            "不同世界或时域控制正式产生较高修订");
        RejectRelationFile(fixture.first, different->ExportCheckpoint());
    }
    WorldRuntime scalar({951, 1}, 7, 0, 2, 3);
    for (u64 id = 1; id <= fixture.first.revision + 1; ++id)
        Require(scalar.CreateEntity({id}, {{1, PropertyValue(i64{5})}}).Succeeded(),
            "跨profile标量控制正式产生较高修订");
    const auto scalar_point = scalar.ExportCheckpoint();
    RejectRelationFile(fixture.first, scalar_point);
    RejectRelationFile(scalar_point, fixture.last);
    auto latest = RelationRuntime(fixture.last);
    const auto first_frame = Frame(fixture.first, Encode(fixture.first));
    auto bad = first_frame;
    bad.at(24) ^= 1;
    const auto last_frame = Frame(fixture.last, Encode(fixture.last));
    RejectFile(*latest, Joined(bad, last_frame), "较早完整坏关系帧不能被较新合法末帧掩盖");
    for (const auto clipped : {std::size_t{1}, kWorldCheckpointJournalHeaderBytes, last_frame.size() - 1}) {
        const auto partial = Joined(first_frame, std::span<const u8>(last_frame).first(clipped));
        const auto read = WorldEventJournal::ReadLatest(partial);
        Require(read.Succeeded() && read.truncated_tail && read.payload == Encode(fixture.first),
            "关系文件截断控制仍可读取完整保管前缀");
        RejectFile(*latest, partial, "关系可读截断尾拒绝继续真实文件追加");
    }
}
void RelationInstallationFailures(const RelationFixture& fixture) {
    const auto log = Joined(Frame(fixture.first, Encode(fixture.first)), Frame(fixture.last, Encode(fixture.last)));
    const auto path = (kDirectory / "relation-install.wlj").string();
    Write(path, log);
    for (unsigned mode = 0; mode != 7; ++mode) {
        auto options = RelationConfig();
        if (mode == 4) ++options.limits.source.content_fingerprint;
        if (mode == 5) ++options.limits.max_facts;
        auto target = mode == 6 ? std::make_unique<WorldRuntime>(WorldAddress{951, 1}, 7, 0, 2, 3)
            : RelationSource(mode == 0 ? WorldAddress{952, 1} : WorldAddress{951, 1},
                mode == 1 ? TimeDomainId{8} : TimeDomainId{7},
                mode == 2 ? DefinitionVersion{3} : DefinitionVersion{2},
                mode == 3 ? TimeDomainVersion{4} : TimeDomainVersion{3}, options);
        if (mode == 6) Require(target->CreateEntity({99}, {{1, PropertyValue(i64{17})}}).Succeeded(),
            "标量目标安装拒绝控制具有真实非空旧世界");
        const auto before = target->ExportCheckpoint();
        const auto boundary = target->CaptureAdoptionBoundary();
        bool truncated = true;
        Check(WorldEventJournal::ReplayLatestFromFile(*target, path, &truncated) != ErrorCode::SUCCESS &&
            !truncated && target->ExportCheckpoint() == before && target->MatchesAdoptionBoundary(boundary) &&
            Read(path) == log, "实际安装世界、时域、版本、配置或profile不匹配保护完整旧世界和磁盘");
    }
    const std::array<std::string, 4> invalid_paths{path + std::string(1, '\0') + "suffix",
        path + std::string(1, '\0'), std::string(1, '\0') + path, ""};
    for (const auto& invalid : invalid_paths) {
        auto target = RelationRuntime(fixture.first);
        const auto before = target->ExportCheckpoint();
        bool truncated = true;
        Check(WorldEventJournal::ReplayLatestFromFile(*target, invalid, &truncated) ==
            ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && !truncated && target->ExportCheckpoint() == before &&
            Read(path) == log, "非法关系恢复路径保护非空已知保管历史和合法前缀文件");
    }
    auto latest = RelationRuntime(fixture.last);
    const auto path_before = Read(path);
    auto changed_installation = RelationInstallation(fixture.last);
    ++changed_installation.definition_version;
    const auto old_owner = latest.get();
    const auto old_boundary = latest->ExportCheckpoint();
    Check(WorldPersistenceStore::CreateFromBytes(Encode(fixture.last), changed_installation, &latest) !=
        ErrorCode::SUCCESS && latest.get() == old_owner && latest->ExportCheckpoint() == old_boundary &&
        Read(path) == path_before, "日志完整末帧不能代替实际安装版本核验且工厂拒绝保护非空旧所有者");
    const auto past_path = (kDirectory / "relation-past.wlj").string();
    const auto past = Frame(fixture.first, Encode(fixture.first));
    Write(past_path, past);
    const auto known = latest->CaptureAdoptionBoundary();
    bool truncated = true;
    Check(WorldEventJournal::ReplayLatestFromFile(*latest, past_path, &truncated) != ErrorCode::SUCCESS &&
        !truncated && latest->ExportCheckpoint() == old_boundary && latest->MatchesAdoptionBoundary(known) &&
        Read(past_path) == past && Read(path) == path_before,
        "实际存活目标拒绝文件恢复删除已知未来行动、预约和终止事实");
    CheckLockFree(past_path);
    CheckLockFree(path);
}
} // namespace

int main() {
    std::filesystem::create_directory(kDirectory);
    const auto fixture = MakeFixture();
    InvalidExistingFiles(fixture);
    LegalFiles(fixture);
    SyncFailures(fixture);
    FilePaths(fixture);
    SameRevisionRawFile();
    SameStateDifferentRawFile();
    LockBoundaryFiles(fixture);
    FileOptions(fixture);
    NonReadableTargets(fixture);
    ReleaseFailures(fixture);
    const auto relations = MakeRelationFixture();
    RelationFiles(relations);
    RelationSegments(relations);
    RelationInstallationFailures(relations);
    std::printf("world journal file checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
