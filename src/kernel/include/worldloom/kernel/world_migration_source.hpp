#pragma once

#include <worldloom/kernel/class_revision.hpp>
#include <worldloom/kernel/world_persistence.hpp>

#include <istream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace worldloom::kernel {

inline constexpr u64 kWorldMigrationSourceMaxBytes = std::numeric_limits<u64>::max() / 8;

enum class WorldMigrationSourceKind : u8 {
    WLC1_DOCUMENT = 1,
    WLJ1_SEGMENT = 2
};

struct WorldMigrationSourceReadOptions {
    u64 max_total_bytes = 512ull * 1024 * 1024;
    u64 max_frames = 4096;
};

struct WorldCapturedJournalFrameBoundary {
    u64 begin = 0, end = 0;
    u32 schema_version = 0;
    Revision revision = 0;
    [[nodiscard]] bool operator==(const WorldCapturedJournalFrameBoundary&) const = default;
};

struct WorldCapturedJournalFrameView {
    u64 begin = 0, end = 0;
    u32 schema_version = 0;
    Revision revision = 0;
    std::span<const u8> bytes;
    std::span<const u8> checkpoint_bytes;
};

struct WorldCapturedJournalSegment {
    WorldCapturedJournalFrameBoundary first, last;
    u64 complete_frames = 0, frame_attempts = 0;
    bool truncated_tail = false;
    [[nodiscard]] bool operator==(const WorldCapturedJournalSegment&) const = default;
};

struct WorldMigrationSourceDescriptor {
    WorldMigrationSourceKind kind = WorldMigrationSourceKind::WLC1_DOCUMENT;
    u32 schema_version = 0;
    WorldRuntimeProfile profile = WorldRuntimeProfile::SCALAR;
    WorldAddress address{};
    TimeDomainId time_domain = 0;
    DefinitionVersion definition_version = 0;
    TimeDomainVersion time_domain_version = 0;
    Revision revision = 0;
    WorldTime time = 0;
    // 长度单位为字节；完整前缀及全部实际输入均从本次调用起点计算。
    u64 checkpoint_bytes = 0, complete_prefix_bytes = 0, actual_bytes = 0;
    SHA256::Digest checkpoint_sha256, complete_prefix_sha256, actual_sha256;
    std::optional<WorldCapturedJournalSegment> journal;
    [[nodiscard]] bool operator==(const WorldMigrationSourceDescriptor&) const = default;
};

// 只持有实际验收的来源；视图有效至拥有者销毁或Swap替换，不赋予运行时采用权。
// 单所有者同步调用，成功捕获才共同替换旧payload；输入可以借用旧视图。
class WorldMigrationSource {
    struct Frame {
        WorldCapturedJournalFrameBoundary boundary;
        std::vector<u8> bytes = std::vector<u8>(0);
    };
    struct Payload {
        WorldMigrationSourceDescriptor descriptor;
        WorldCheckpoint checkpoint;
        std::vector<u8> document = std::vector<u8>(0);
        std::unique_ptr<Frame> first, last;
    };
public:
    WorldMigrationSource() noexcept = default;
    ~WorldMigrationSource() = default;
    WorldMigrationSource(const WorldMigrationSource&) = delete;
    WorldMigrationSource& operator=(const WorldMigrationSource&) = delete;

    void Swap(WorldMigrationSource& other) noexcept { payload_.swap(other.payload_); }
    [[nodiscard]] bool HasValue() const noexcept { return payload_ != nullptr; }
    [[nodiscard]] const WorldMigrationSourceDescriptor* Describe() const noexcept {
        return payload_ ? &payload_->descriptor : nullptr;
    }
    [[nodiscard]] const WorldCheckpoint* Checkpoint() const noexcept {
        return payload_ ? &payload_->checkpoint : nullptr;
    }
    [[nodiscard]] std::span<const u8> CheckpointBytes() const noexcept {
        if (!payload_) return {};
        if (payload_->first) return LastFrame()->checkpoint_bytes;
        return payload_->document;
    }
    [[nodiscard]] std::optional<WorldCapturedJournalFrameView> FirstFrame() const noexcept {
        return payload_ && payload_->first ? View(*payload_->first) : std::nullopt;
    }
    [[nodiscard]] std::optional<WorldCapturedJournalFrameView> LastFrame() const noexcept {
        if (!payload_ || !payload_->first) return std::nullopt;
        return View(payload_->last ? *payload_->last : *payload_->first);
    }
private:
    static std::optional<WorldCapturedJournalFrameView> View(const Frame& frame) noexcept {
        const auto& bound = frame.boundary;
        return WorldCapturedJournalFrameView{bound.begin, bound.end, bound.schema_version, bound.revision,
            frame.bytes, std::span<const u8>(frame.bytes).subspan(kWorldCheckpointJournalHeaderBytes)};
    }
    std::unique_ptr<Payload> payload_;
    friend class WorldMigrationSourceCapture;
    friend class WorldMigrationExecution;
};

class WorldMigrationSourceCapture {
public:
    // 同步借用实际WLC1；完整源校验后复制原字节，不重新编码。失败保护旧输出。
    [[nodiscard]] static ErrorCode CaptureCheckpoint(
        std::span<const u8> input, WorldMigrationSource* output,
        std::string* error_message = nullptr, const WorldMigrationSourceReadOptions& options = {}
    ) {
        const auto code = Validate(output, options, false, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        if (input.size() > options.max_total_bytes)
            return Fail(false, "检查点来源超过读取字节额度", error_message);
        try {
            WorldMigrationSource candidate;
            candidate.payload_ = std::make_unique<WorldMigrationSource::Payload>();
            auto& captured = *candidate.payload_;
            const auto decoded = WorldCheckpointCodec::Decode(input, &captured.checkpoint, error_message);
            if (decoded != ErrorCode::SUCCESS) return decoded;
            const auto checked = WorldRuntime::CheckCheckpoint(captured.checkpoint, error_message);
            if (checked != ErrorCode::SUCCESS) return checked;
            captured.document.assign(input.begin(), input.end());
            SetBoundary(&captured.descriptor, captured.checkpoint);
            auto& descriptor = captured.descriptor;
            descriptor.checkpoint_bytes = descriptor.complete_prefix_bytes = descriptor.actual_bytes = input.size();
            descriptor.checkpoint_sha256 = descriptor.complete_prefix_sha256 = descriptor.actual_sha256 = SHA256::Hash(input);
            output->Swap(candidate);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(false, "检查点来源捕获准备失败", error_message);
        }
    }

    // 从调用时流位置读取一份文档；不定位、不回退、不关闭，失败不回退已消费字节。
    [[nodiscard]] static ErrorCode CaptureCheckpointFromStream(
        std::istream& input, WorldMigrationSource* output,
        std::string* error_message = nullptr, const WorldMigrationSourceReadOptions& options = {}
    ) {
        const auto code = Validate(output, options, false, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        try {
            std::vector<u8> encoded(0);
            const auto read = WorldPersistenceStore::ReadEncoded(input, &encoded, error_message, options.max_total_bytes);
            if (read != ErrorCode::SUCCESS) return read;
            return CaptureCheckpoint(encoded, output, error_message, options);
        } catch (...) {
            return Fail(false, "检查点来源读取准备失败", error_message);
        }
    }

    // 完整历史及普通段锁由同一日志读取器核对；保留首末原帧和真实截断尾摘要。
    [[nodiscard]] static ErrorCode CaptureJournal(
        std::span<const u8> input, WorldMigrationSource* output,
        std::string* error_message = nullptr, const WorldMigrationSourceReadOptions& options = {}
    ) {
        const auto code = Validate(output, options, true, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        return CaptureJournalImpl(&input, nullptr, output, error_message, options);
    }

    [[nodiscard]] static ErrorCode CaptureJournalFromStream(
        std::istream& input, WorldMigrationSource* output,
        std::string* error_message = nullptr, const WorldMigrationSourceReadOptions& options = {}
    ) {
        const auto code = Validate(output, options, true, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        return CaptureJournalImpl(nullptr, &input, output, error_message, options);
    }
private:
    struct Collector {
        WorldMigrationSource::Payload* payload;
        SHA256 actual, prefix;
        u64 actual_bytes = 0, prefix_bytes = 0, complete_frames = 0;
        explicit Collector(WorldMigrationSource::Payload* target) noexcept : payload(target) {}
    };
    static void Consume(void* context, std::span<const u8> bytes) noexcept {
        auto& collector = *static_cast<Collector*>(context);
        // 读取器已限制实际总长度；配置上限保证SHA位长度及此加法不环绕。
        collector.actual.Update(bytes);
        collector.actual_bytes += bytes.size();
    }
    static void Complete(void* context, std::span<const u8> header, std::span<const u8> payload) {
        auto& collector = *static_cast<Collector*>(context);
        auto frame = std::make_unique<WorldMigrationSource::Frame>();
        WorldEventJournal::Header decoded;
        (void)WorldEventJournal::ReadU32(header, 4, &decoded.schema);
        (void)WorldEventJournal::ReadU64(header, 8, &decoded.revision);
        frame->boundary = {collector.actual_bytes - header.size() - payload.size(), collector.actual_bytes,
            decoded.schema, decoded.revision};
        frame->bytes.reserve(header.size() + payload.size());
        frame->bytes.insert(frame->bytes.end(), header.begin(), header.end());
        frame->bytes.insert(frame->bytes.end(), payload.begin(), payload.end());
        if (collector.complete_frames == 0) collector.payload->first.swap(frame);
        else collector.payload->last.swap(frame);
        ++collector.complete_frames;
        collector.prefix = collector.actual;
        collector.prefix_bytes = collector.actual_bytes;
    }
    static ErrorCode CaptureJournalImpl(const std::span<const u8>* bytes, std::istream* stream,
        WorldMigrationSource* output, std::string* error_message, const WorldMigrationSourceReadOptions& options) {
        try {
            WorldMigrationSource candidate;
            candidate.payload_ = std::make_unique<WorldMigrationSource::Payload>();
            Collector collector(candidate.payload_.get());
            const WorldEventJournal::SourceCaptureHooks hooks{&collector, Consume, Complete};
            WorldEventJournal::ReaderState state;
            state.capture = &hooks;
            const WorldJournalReadOptions journal_options{options.max_total_bytes, options.max_frames};
            const bool read = bytes != nullptr ? WorldEventJournal::ReadSpan(*bytes, journal_options, &state) :
                WorldEventJournal::ReadStream(*stream, journal_options, &state, false);
            if (!read) {
                if (error_message != nullptr) *error_message = state.result.reason;
                return state.result.error_code;
            }
            auto& captured = *candidate.payload_;
            captured.checkpoint.Swap(state.previous);
            auto& descriptor = captured.descriptor;
            SetBoundary(&descriptor, captured.checkpoint);
            descriptor.kind = WorldMigrationSourceKind::WLJ1_SEGMENT;
            const auto last = candidate.LastFrame();
            descriptor.checkpoint_bytes = last->checkpoint_bytes.size();
            descriptor.checkpoint_sha256 = SHA256::Hash(last->checkpoint_bytes);
            descriptor.complete_prefix_bytes = collector.prefix_bytes;
            auto prefix_sha = collector.prefix;
            descriptor.complete_prefix_sha256 = prefix_sha.Finalize();
            descriptor.actual_bytes = collector.actual_bytes;
            auto actual_sha = collector.actual;
            descriptor.actual_sha256 = actual_sha.Finalize();
            descriptor.journal = WorldCapturedJournalSegment{captured.first->boundary,
                captured.last ? captured.last->boundary : captured.first->boundary,
                collector.complete_frames, state.frames, state.result.truncated_tail};
            output->Swap(candidate);
            return ErrorCode::SUCCESS;
        } catch (const std::bad_alloc&) {
            if (error_message != nullptr) *error_message = "日志来源捕获分配失败";
            return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
        } catch (...) {
            return Fail(true, "日志来源捕获或读取准备失败", error_message);
        }
    }
    static void SetBoundary(WorldMigrationSourceDescriptor* descriptor, const WorldCheckpoint& checkpoint) noexcept {
        descriptor->schema_version = checkpoint.schema_version;
        descriptor->profile = checkpoint.profile;
        descriptor->address = checkpoint.address;
        descriptor->time_domain = checkpoint.time_domain;
        descriptor->definition_version = checkpoint.definition_version;
        descriptor->time_domain_version = checkpoint.time_domain_version;
        descriptor->revision = checkpoint.revision;
        descriptor->time = checkpoint.time;
    }
    static ErrorCode Validate(WorldMigrationSource* output, const WorldMigrationSourceReadOptions& options,
        bool journal, std::string* error_message) {
        if (output == nullptr) return Fail(journal, "来源捕获输出为空", error_message);
        if (options.max_frames == 0 || options.max_total_bytes == 0 ||
            options.max_total_bytes > kWorldMigrationSourceMaxBytes)
            return Fail(journal, "来源读取额度必须非零且不超过SHA位长度上限", error_message);
        return ErrorCode::SUCCESS;
    }
    static ErrorCode Fail(bool journal, const char* message, std::string* error_message) {
        if (error_message != nullptr) *error_message = message;
        return journal ? ErrorCode::ERR_WORLD_EVENT_LOG_INVALID : ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
};

} // namespace worldloom::kernel
