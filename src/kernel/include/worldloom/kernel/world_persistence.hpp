#pragma once

#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/core/file_persistence.hpp>
#include <worldloom/core/platform_paths.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <fstream>
#include <istream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace worldloom::kernel {

using worldloom::core::ErrorCode;
using worldloom::core::f64;
using worldloom::core::i64;
using worldloom::core::u8;
using worldloom::core::u32;
using worldloom::core::u64;

inline constexpr u32 kWorldCheckpointMagic = 0x31434C57u; // 小端字节为 "WLC1"
inline constexpr std::size_t kWorldCheckpointHeaderBytes = 24;
inline constexpr u64 kWorldCheckpointMaxPayloadBytes = 256ull * 1024ull * 1024ull;
inline constexpr u64 kWorldCheckpointMaxCollectionItems = 1'000'000ull;
inline constexpr u64 kWorldCheckpointMaxStringBytes = 16ull * 1024ull * 1024ull;

// WorldCheckpoint 的确定性内存编解码器。它使用固定小端字段和轻量校验值，
// 只负责检查点字节格式；线缆协议仍由 worldloom-protocol 负责。
class WorldCheckpointCodec {
public:
    // 同步借用源，schema3先核完整语义；成功才替换字节，失败保持源与旧输出。
    // 诊断必须独立于源和输出内部文本；诊断分配异常可传播，不交付候选字节。
    [[nodiscard]] static ErrorCode Encode(
        const WorldCheckpoint& checkpoint,
        std::vector<u8>* output,
        std::string* error_message = nullptr
    );

    // 同步借用字节，可借用旧输出内部文本；完整解析与schema3检查成功才交换。
    // 失败保护旧输出；成功后旧输出内部借用失效。诊断独立，分配异常可传播。
    [[nodiscard]] static ErrorCode Decode(
        std::span<const u8> input,
        WorldCheckpoint* output,
        std::string* error_message = nullptr
    );

private:
    friend class WorldPersistenceStore;
    friend struct CheckpointRecordCodec;
    friend class WorldCheckpointStreamCodec;
    friend class WorldDeltaJournal;
    friend class WorldPersistenceCoordinator;

    class ByteWriter {
    public:
        explicit ByteWriter(std::size_t limit = std::numeric_limits<std::size_t>::max()) : limit_(limit) {}
        std::vector<u8> bytes = std::vector<u8>(0);

        [[nodiscard]] bool PutU8(u8 value) {
            if (!CanAppend(1)) return false;
            bytes.push_back(value);
            return true;
        }

        [[nodiscard]] bool PutU32(u32 value) {
            if (!CanAppend(4)) return false;
            for (unsigned int shift = 0; shift < 32; shift += 8) {
                bytes.push_back(static_cast<u8>((value >> shift) & 0xFFu));
            }
            return true;
        }

        [[nodiscard]] bool PutU64(u64 value) {
            if (!CanAppend(8)) return false;
            for (unsigned int shift = 0; shift < 64; shift += 8) {
                bytes.push_back(static_cast<u8>((value >> shift) & 0xFFull));
            }
            return true;
        }

        [[nodiscard]] bool PutBytes(std::span<const u8> input) {
            if (!CanAppend(input.size())) return false;
            bytes.insert(bytes.end(), input.begin(), input.end());
            return true;
        }

        [[nodiscard]] bool PutString(const std::string& value) {
            if (value.size() > kWorldCheckpointMaxStringBytes || !CanAppend(8) ||
                value.size() > limit_ - bytes.size() - 8 ||
                !PutU64(static_cast<u64>(value.size()))) {
                return false;
            }
            const auto* data = reinterpret_cast<const u8*>(value.data());
            return PutBytes(std::span<const u8>(data, value.size()));
        }
    private:
        [[nodiscard]] bool CanAppend(std::size_t count) const noexcept {
            return bytes.size() <= limit_ && count <= limit_ - bytes.size();
        }
        std::size_t limit_;
    };

    class ByteReader {
    public:
        explicit ByteReader(std::span<const u8> input, bool strict = false) : input_(input), strict_(strict) {}

        [[nodiscard]] bool ReadU8(u8* value) {
            if (value == nullptr || !Ensure(1)) return false;
            *value = input_[offset_++];
            return true;
        }

        [[nodiscard]] bool ReadU32(u32* value) {
            if (value == nullptr || !Ensure(4)) return false;
            u32 result = 0;
            for (unsigned int shift = 0; shift < 32; shift += 8) {
                result |= static_cast<u32>(input_[offset_++]) << shift;
            }
            *value = result;
            return true;
        }

        [[nodiscard]] bool ReadU64(u64* value) {
            if (value == nullptr || !Ensure(8)) return false;
            u64 result = 0;
            for (unsigned int shift = 0; shift < 64; shift += 8) {
                result |= static_cast<u64>(input_[offset_++]) << shift;
            }
            *value = result;
            return true;
        }

        [[nodiscard]] bool ReadI64(i64* value) {
            u64 bits = 0;
            if (value == nullptr || !ReadU64(&bits)) return false;
            std::memcpy(value, &bits, sizeof(bits));
            return true;
        }

        [[nodiscard]] bool ReadF64(f64* value) {
            u64 bits = 0;
            if (value == nullptr || !ReadU64(&bits)) return false;
            std::memcpy(value, &bits, sizeof(bits));
            return true;
        }

        [[nodiscard]] bool ReadString(std::string* value) {
            u64 length = 0;
            if (value == nullptr || !ReadU64(&length) ||
                length > kWorldCheckpointMaxStringBytes ||
                length > static_cast<u64>(std::numeric_limits<std::size_t>::max()) ||
                !Ensure(static_cast<std::size_t>(length))) {
                return false;
            }
            const auto* data = reinterpret_cast<const char*>(input_.data() + offset_);
            value->assign(data, static_cast<std::size_t>(length));
            offset_ += static_cast<std::size_t>(length);
            return true;
        }

        // v3在任何reserve或集合循环前，按实际剩余字节与最小元素宽拒绝伪造数量。
        [[nodiscard]] bool ReadCount(std::size_t* count, std::size_t minimum_bytes = 1) {
            u64 encoded = 0;
            if (count == nullptr || !ReadU64(&encoded) ||
                encoded > kWorldCheckpointMaxCollectionItems ||
                encoded > static_cast<u64>(std::numeric_limits<std::size_t>::max()) ||
                (strict_ && (minimum_bytes == 0 || encoded > (input_.size() - offset_) / minimum_bytes))) {
                return false;
            }
            *count = static_cast<std::size_t>(encoded);
            return true;
        }

        [[nodiscard]] bool Done() const noexcept { return offset_ == input_.size(); }
        [[nodiscard]] std::size_t Remaining() const noexcept { return input_.size() - offset_; }

        [[nodiscard]] bool AcceptKey(u64 key, std::optional<u64>* previous) const noexcept {
            if (strict_ && previous->has_value() && key <= **previous) return false;
            *previous = key;
            return true;
        }

    private:
        [[nodiscard]] bool Ensure(std::size_t bytes) const noexcept {
            return bytes <= input_.size() - offset_;
        }

        std::span<const u8> input_;
        std::size_t offset_ = 0;
        bool strict_;
    };

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    );

    // 内存与流入口共用外头政策；载荷校验和完整语义仍由 Decode 执行。
    [[nodiscard]] static ErrorCode ReadHeader(
        std::span<const u8> input, u32* version, u64* payload_bytes,
        u64* checksum, std::string* error_message
    );

    [[nodiscard]] static u64 Checksum(std::span<const u8> bytes) noexcept;

    [[nodiscard]] static i64 DecodeSigned(u64 bits) noexcept;

    [[nodiscard]] static bool PutCount(std::size_t count, ByteWriter* writer);

    [[nodiscard]] static bool WriteProperty(
        const PropertyValue& value,
        ByteWriter* writer
    );

    [[nodiscard]] static bool ReadProperty(
        ByteReader* reader,
        PropertyValue* value
    );

    [[nodiscard]] static bool WriteRequest(
        const ActionRequest& request,
        ByteWriter* writer
    );

    [[nodiscard]] static bool ReadRequest(
        ByteReader* reader,
        ActionRequest* request
    );

    [[nodiscard]] static bool WriteMutation(
        const StateMutation& mutation,
        ByteWriter* writer
    );

    [[nodiscard]] static bool ReadMutation(
        ByteReader* reader,
        StateMutation* mutation
    );

    [[nodiscard]] static bool WritePhase(
        const ActionPhaseRecord& phase,
        ByteWriter* writer
    );

    [[nodiscard]] static bool ReadPhase(
        ByteReader* reader,
        ActionPhaseRecord* phase
    );

    [[nodiscard]] static bool WriteReceipt(
        const ActionReceipt& receipt,
        ByteWriter* writer
    );

    [[nodiscard]] static bool ReadReceipt(
        ByteReader* reader,
        ActionReceipt* receipt
    );

    [[nodiscard]] static bool WriteAddress(WorldAddress address, ByteWriter* writer) {
        return writer->PutU64(address.world_id) && writer->PutU64(address.branch_id);
    }
    [[nodiscard]] static bool ReadAddress(ByteReader* reader, WorldAddress* address) {
        return reader->ReadU64(&address->world_id) && reader->ReadU64(&address->branch_id);
    }
    [[nodiscard]] static bool ReadBool(ByteReader* reader, bool* value);
    // 来源按85字节原值保存；kind0的完整absent由其具体位置的世界校验决定。
    [[nodiscard]] static bool WriteOrigin(const PublicationOrigin& value, ByteWriter* writer);
    [[nodiscard]] static bool ReadOrigin(ByteReader* reader, PublicationOrigin* value);
    template<class Source>
    [[nodiscard]] static bool WriteSource(const Source& value, ByteWriter* writer) {
        return writer->PutString(value.id) && writer->PutU64(value.version) && writer->PutU64(value.content_fingerprint);
    }
    template<class Source>
    [[nodiscard]] static bool ReadSource(ByteReader* reader, Source* value) {
        return reader->ReadString(&value->id) && reader->ReadU64(&value->version) &&
            reader->ReadU64(&value->content_fingerprint);
    }
    template<class Phase>
    [[nodiscard]] static bool WriteMetadata(const Phase& value, ByteWriter* writer) {
        if (!WriteSource(value.rule_source, writer) || !writer->PutU32(value.relation_effect_count) ||
            !PutCount(value.relation_changes.size(), writer)) return false;
        for (const auto& change : value.relation_changes)
            if (!writer->PutU8(static_cast<u8>(change.kind)) || !writer->PutU64(change.identity.value)) return false;
        if (!PutCount(value.relation_contributions.size(), writer)) return false;
        for (const auto& contribution : value.relation_contributions)
            if (!writer->PutU8(static_cast<u8>(contribution.role)) || !writer->PutU32(contribution.evaluator_index) ||
                !writer->PutU32(contribution.round) || !writer->PutU32(contribution.effect_begin) ||
                !writer->PutU32(contribution.effect_count)) return false;
        return WriteOrigin(value.origin, writer);
    }
    template<class Phase>
    [[nodiscard]] static bool ReadMetadata(ByteReader* reader, Phase* value) {
        std::size_t count = 0;
        if (!ReadSource(reader, &value->rule_source) || !reader->ReadU32(&value->relation_effect_count) ||
            !reader->ReadCount(&count, 9)) return false;
        value->relation_changes.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            RelationChange change;
            u8 kind = 0;
            if (!reader->ReadU8(&kind) || !reader->ReadU64(&change.identity.value)) return false;
            change.kind = static_cast<RelationEffectKind>(kind);
            value->relation_changes.push_back(change);
        }
        if (!reader->ReadCount(&count, 17)) return false;
        value->relation_contributions.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            RelationContribution contribution;
            u8 role = 0;
            if (!reader->ReadU8(&role) || !reader->ReadU32(&contribution.evaluator_index) ||
                !reader->ReadU32(&contribution.round) || !reader->ReadU32(&contribution.effect_begin) ||
                !reader->ReadU32(&contribution.effect_count)) return false;
            contribution.role = static_cast<RelationEvaluatorRole>(role);
            value->relation_contributions.push_back(contribution);
        }
        return ReadOrigin(reader, &value->origin);
    }
    [[nodiscard]] static bool WriteSettlement(const RelationSettlement& value, ByteWriter* writer) {
        return WriteAddress(value.address, writer) && writer->PutU64(value.revision) &&
            writer->PutU64(static_cast<u64>(value.time)) && writer->PutU64(value.action_id) && writer->PutU64(value.rule_id);
    }
    [[nodiscard]] static bool ReadSettlement(ByteReader* reader, RelationSettlement* value) {
        return ReadAddress(reader, &value->address) && reader->ReadU64(&value->revision) &&
            reader->ReadI64(&value->time) && reader->ReadU64(&value->action_id) && reader->ReadU64(&value->rule_id);
    }
    [[nodiscard]] static bool WriteSpec(const RelationFactSpec& value, ByteWriter* writer);
    [[nodiscard]] static bool ReadSpec(ByteReader* reader, RelationFactSpec* value);
    [[nodiscard]] static bool WriteRelationOptions(const RelationOptions& value, ByteWriter* writer);
    [[nodiscard]] static bool ReadRelationOptions(ByteReader* reader, RelationOptions* value);
    [[nodiscard]] static bool WriteRelationExtension(const WorldCheckpoint& value, ByteWriter* writer);
    [[nodiscard]] static bool ReadMatchedCount(ByteReader* reader, std::size_t expected, std::size_t minimum_bytes) {
        std::size_t count = 0;
        return reader->ReadCount(&count, minimum_bytes) && count == expected;
    }
    // 扩展逐项绑定公共段的确切键，不能丢字段、搜索替代键或补造过去。
    [[nodiscard]] static bool ReadRelationExtension(ByteReader* reader, WorldCheckpoint* value);

    [[nodiscard]] static bool WriteCheckpointPayload(
        const WorldCheckpoint& checkpoint,
        ByteWriter* writer
    );

    [[nodiscard]] static bool ReadCheckpointPayload(
        ByteReader* reader,
        WorldCheckpoint* checkpoint
    );
};

// SaveToFile 系列共用的 fsync 注入类型。放在命名空间级别以便
// WorldPersistenceStore 与 WorldEventJournal 都引用同一对签名。
using PersistenceFlushCallback = worldloom::core::PersistenceFlushCallback;
using PersistenceDirectorySyncCallback = worldloom::core::PersistenceDirectorySyncCallback;

struct CheckpointPersistReceipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    Revision revision = 0;
    std::size_t bytes = 0;
    bool encoded = false;
    // 兼容字段：Save 表示写入器已确认，SaveToStream 表示流已接受字节。
    // SaveToFile 沿用流写入确认，写入/替换失败撤销确认；文件同步失败时
    // persisted 仍可能为 true，不能据此判断目标已替换或目录已同步。
    // 完整文件保存还需 error_code == SUCCESS 及两个 synced 字段均为 true。
    bool persisted = false;
    // 临时文件 fsync 成功；追加日志对应目标文件同步成功。
    bool synced_file = false;
    // 目标目录 fsync 成功；替换式保存只在文件替换后执行。
    bool synced_dir = false;
    // 跨进程文件锁状态。
    // 两个 Store 的 Load/Read 路径都不提升 .tmp，因此 recovered 保持 false。
    bool lock_acquired = false;
    bool lock_released = false;
    bool recovered     = false;

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && encoded && persisted;
    }
};

// 保留内核已有辅助入口，平台实现属于基础层。
using worldloom::core::SyncFileSync;

// 将检查点编码与宿主写入确认分开。写入器可以接入文件、数据库或测试存储，
// 但只有写入器返回成功时 persisted 才为真。
class WorldPersistenceStore {
public:
    using WriteCallback = std::function<ErrorCode(std::span<const u8>)>;
    // 可选的文件替换注入点只用于宿主适配和故障测试；省略时使用平台默认的
    // 写穿替换。回调返回 false 或抛出异常都表示替换未确认，旧目标不得被视为已更新。
    using ReplaceCallback = worldloom::core::FileReplaceCallback;
    // 可选的临时文件 fsync 注入点。省略时使用 worldloom::core::SyncFileDescriptor。
    // 返回 false 表示临时文件刷盘未确认，receipt.synced_file 保持 false。
    using FlushCallback = PersistenceFlushCallback;
    // 可选的目标目录 fsync 注入点。省略时使用 worldloom::core::SyncDirectory。
    // 返回 false 表示目录刷盘未确认；此时目标文件已被替换但不做自动回滚，
    // 宿主通过 receipt.synced_file / synced_dir 和错误码识别同步阶段。
    using DirectorySyncCallback = PersistenceDirectorySyncCallback;
    // 跨进程锁注入点。省略时使用 worldloom::core::Acquire/ReleaseExclusiveLock。
    using LockAcquireCallback = worldloom::core::PersistenceLockCallback;
    using LockReleaseCallback = worldloom::core::PersistenceLockCallback;

    // 显式释放填写回执，意外异常由基础层作用域自动清理。
    using LockScope = worldloom::core::PersistenceLockScope<CheckpointPersistReceipt>;

    [[nodiscard]] static CheckpointPersistReceipt Save(
        const WorldRuntime& runtime,
        const WriteCallback& writer,
        std::vector<u8>* encoded_output = nullptr
    );

    [[nodiscard]] static CheckpointPersistReceipt SaveToStream(
        const WorldRuntime& runtime,
        std::ostream& stream,
        std::vector<u8>* encoded_output = nullptr
    );

    [[nodiscard]] static CheckpointPersistReceipt SaveToFile(
        const WorldRuntime& runtime,
        const std::string& path,
        std::vector<u8>* encoded_output = nullptr,
        const ReplaceCallback& replace_callback = {},
        const FlushCallback& flush_callback = {},
        const DirectorySyncCallback& dir_sync_callback = {},
        const LockAcquireCallback& lock_acquire_callback = {},
        const LockReleaseCallback& lock_release_callback = {}
    );

    [[nodiscard]] static ErrorCode Restore(
        WorldRuntime& runtime,
        std::span<const u8> encoded,
        std::string* error_message = nullptr
    );

    // 同步借用字节与实际安装；独立工厂全部成功才替换旧实例。
    // 诊断须独立于输入和旧实例，诊断分配异常可传播。
    [[nodiscard]] static ErrorCode CreateFromBytes(
        std::span<const u8> encoded,
        const WorldRuntimeInstallation& installation,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode RestoreFromStream(
        WorldRuntime& runtime,
        std::istream& stream,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode RestoreFromFile(
        WorldRuntime& runtime,
        const std::string& path,
        std::string* error_message = nullptr
    );

    // 完整读取与实际安装检查成功才交付；失败不回退输入流，也不关闭流。
    [[nodiscard]] static ErrorCode CreateFromStream(
        std::istream& stream,
        const WorldRuntimeInstallation& installation,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode CreateFromFile(
        const std::string& path,
        const WorldRuntimeInstallation& installation,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message = nullptr
    );

private:
    friend class WorldMigrationSourceCapture;
    [[nodiscard]] static ErrorCode ReadEncoded(
        std::istream& stream, std::vector<u8>* output, std::string* error_message,
        u64 max_document_bytes = kWorldCheckpointMaxPayloadBytes + kWorldCheckpointHeaderBytes
    );
};

inline constexpr u32 kWorldCheckpointJournalMagic = 0x314A4C57u; // 小端字节为 "WLJ1"
inline constexpr std::size_t kWorldCheckpointJournalHeaderBytes = 32;
// WLJ1 的载荷是完整 WLC1 文档，含 24B 外头；内部载荷额度不包含该外头。
inline constexpr u64 kWorldCheckpointJournalMaxDocumentBytes =
    kWorldCheckpointMaxPayloadBytes + kWorldCheckpointHeaderBytes;

struct WorldJournalReadResult {
    // 普通包装函数返回局部结果也必须可传播分配失败，不能依赖 NRVO。
    // 显式析构抑制隐式 noexcept 移动，并保留公开聚合初始化。
    ~WorldJournalReadResult() = default;
    ErrorCode error_code = ErrorCode::SUCCESS;
    Revision revision = 0;
    bool truncated_tail = false;
    std::vector<u8> payload = std::vector<u8>(0);
    std::string reason = std::string(0, '\0');

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && !payload.empty();
    }
};

struct WorldJournalReadOptions {
    u64 max_total_bytes = 512ull * 1024 * 1024;
    // 非空帧尝试包含未完成的尾帧；额度后只探测一个字节。
    u64 max_frames = 4096;
};

// 追加完整检查点帧；普通段保持语境，版本迁移使用显式新段。
class WorldEventJournal {
public:
    using LockAcquireCallback = worldloom::core::PersistenceLockCallback;
    using LockReleaseCallback = worldloom::core::PersistenceLockCallback;
    using LockScope = worldloom::core::PersistenceLockScope<CheckpointPersistReceipt>;

    // 借用载荷；准备独立帧后采用，拒绝不改写既有日志。
    [[nodiscard]] static ErrorCode Append(
        Revision revision, std::span<const u8> checkpoint_payload, std::vector<u8>* journal,
        std::string* error_message = nullptr, const WorldJournalReadOptions& options = {}
    );

    [[nodiscard]] static CheckpointPersistReceipt Save(
        const WorldRuntime& runtime, std::vector<u8>* journal, const WorldJournalReadOptions& options = {}
    );

    // 编码并写入本次帧；调用者在追加前校验外部流中的既有日志。
    [[nodiscard]] static CheckpointPersistReceipt SaveToStream(
        const WorldRuntime& runtime, std::ostream& stream, const WorldJournalReadOptions& options = {}
    );

    [[nodiscard]] static CheckpointPersistReceipt SaveToFile(
        const WorldRuntime& runtime, const std::string& path,
        const PersistenceFlushCallback& flush_callback = {},
        const PersistenceDirectorySyncCallback& dir_sync_callback = {},
        const LockAcquireCallback& lock_acquire_callback = {},
        const LockReleaseCallback& lock_release_callback = {},
        const WorldJournalReadOptions& options = {}
    );

    [[nodiscard]] static WorldJournalReadResult ReadLatest(
        std::span<const u8> journal, const WorldJournalReadOptions& options = {}
    );

    // 借用无寻址流；逐帧读取，不回退、不关闭，拥有型结果独立于输入。
    [[nodiscard]] static WorldJournalReadResult ReadLatestFromStream(
        std::istream& stream, const WorldJournalReadOptions& options = {}
    );

    [[nodiscard]] static ErrorCode ReplayLatest(
        WorldRuntime& runtime, std::span<const u8> journal, bool* truncated_tail = nullptr,
        std::string* error_message = nullptr, const WorldJournalReadOptions& options = {}
    );

    [[nodiscard]] static ErrorCode ReplayLatestFromStream(
        WorldRuntime& runtime, std::istream& stream, bool* truncated_tail = nullptr,
        std::string* error_message = nullptr, const WorldJournalReadOptions& options = {}
    );

    [[nodiscard]] static ErrorCode ReplayLatestFromFile(
        WorldRuntime& runtime, const std::string& path, bool* truncated_tail = nullptr,
        std::string* error_message = nullptr, const WorldJournalReadOptions& options = {}
    );

private:
    friend class WorldMigrationSourceCapture;
    struct Header { u32 schema = 0; u64 revision = 0, bytes = 0, checksum = 0; };
    // 仅封闭来源捕获接收实际读取与已验收帧；普通读取不计算摘要。
    struct SourceCaptureHooks {
        void* context = nullptr;
        void (*consume)(void*, std::span<const u8>) noexcept = nullptr;
        void (*complete)(void*, std::span<const u8>, std::span<const u8>) = nullptr;
    };
    struct ReaderState {
        WorldJournalReadResult result;
        WorldCheckpoint previous;
        u64 frames = 0, bytes = 0;
        bool found = false;
        const SourceCaptureHooks* capture = nullptr;
    };
    static void CaptureInput(ReaderState* state, std::span<const u8> bytes) noexcept {
        if (state->capture != nullptr) state->capture->consume(state->capture->context, bytes);
    }
    static void CaptureComplete(ReaderState* state, std::span<const u8> header, std::span<const u8> payload) {
        if (state->capture != nullptr) state->capture->complete(state->capture->context, header, payload);
    }
    static bool Reject(ReaderState* state, ErrorCode code, const char* reason) {
        state->result.payload.clear(); state->result.revision = 0; state->result.truncated_tail = false;
        state->result.error_code = code; state->result.reason = reason; return false;
    }
    static bool OptionsValid(const WorldJournalReadOptions& options, ReaderState* state) {
        return (options.max_total_bytes != 0 && options.max_frames != 0) ||
            Reject(state, ErrorCode::ERR_WORLD_EVENT_LOG_INVALID, "事件日志读取额度必须非零");
    }
    static bool Finish(ReaderState* state, bool truncated, bool allow_empty = false);
    static bool ParseHeader(std::span<const u8> input, Header* header, ReaderState* state);
    static ErrorCode DecodePayload(std::span<const u8> payload, Revision revision, WorldCheckpoint* checkpoint);
    static bool Continuous(const WorldCheckpoint& before, const WorldCheckpoint& after,
        std::span<const u8> before_bytes, std::span<const u8> after_bytes);
    static bool Accept(std::span<const u8> payload, const Header& header, ReaderState* state);
    static bool ReadSpan(std::span<const u8> journal, const WorldJournalReadOptions& options, ReaderState* state);
    // 正常短读可以设置fail/eof或抛EOF异常，真实读错误始终传播到拒绝边界。
    static std::size_t ReadChunk(std::istream& stream, u8* output, std::size_t count);
    static bool ProbeLimit(std::istream& stream, ReaderState* state, const char* reason);
    static bool ReadStream(std::istream& stream, const WorldJournalReadOptions& options,
        ReaderState* state, bool allow_empty);
    static bool CanAppend(const ReaderState& prefix, const WorldCheckpoint& checkpoint,
        std::span<const u8> encoded, const WorldJournalReadOptions& options);
    static std::vector<u8> MakeFrame(const WorldCheckpoint& checkpoint, std::span<const u8> payload);
    static ErrorCode RestoreRead(WorldRuntime& runtime, const WorldJournalReadResult& read,
        bool* truncated_tail, std::string* error_message);
    static ErrorCode Fail(ErrorCode code, const char* message, std::string* error_message) {
        if (error_message != nullptr) *error_message = message;
        return code;
    }
    static WorldJournalReadResult Failure(ErrorCode code, const char* reason) {
        WorldJournalReadResult result; result.error_code = code; result.reason = reason;
        return WorldJournalReadResult(static_cast<const WorldJournalReadResult&>(result));
    }
    static void PutU32(u8* output, u32 value) noexcept {
        for (unsigned shift = 0; shift < 32; shift += 8) output[shift / 8] = static_cast<u8>(value >> shift);
    }
    static void PutU64(u8* output, u64 value) noexcept {
        for (unsigned shift = 0; shift < 64; shift += 8) output[shift / 8] = static_cast<u8>(value >> shift);
    }
    static bool ReadU32(std::span<const u8> input, std::size_t offset, u32* value) noexcept;
    static bool ReadU64(std::span<const u8> input, std::size_t offset, u64* value) noexcept;
    static u64 Checksum(std::span<const u8> bytes) noexcept;
};

inline constexpr u32 kWorldStreamCheckpointMagic = 0x32534C57u; // "WLS2"
inline constexpr std::size_t kWorldStreamHeaderBytes = 40;
inline constexpr std::size_t kWorldStreamChunkHeaderBytes = 16;
inline constexpr std::size_t kWorldStreamDefaultChunkBytes = 64u * 1024u;
inline constexpr std::size_t kWorldStreamMaxFrameBytes = 16u * 1024u * 1024u;

inline constexpr u32 kWorldDeltaJournalMagic = 0x32444C57u; // "WLD2"
inline constexpr std::size_t kWorldDeltaFrameHeaderBytes = 64;

struct CheckpointRecordCodec {
    using ByteWriter = WorldCheckpointCodec::ByteWriter;
    using ByteReader = WorldCheckpointCodec::ByteReader;

    static void UpdateChecksum(u64* hash, std::span<const u8> bytes) noexcept;

    static void WriteU32At(std::vector<u8>& bytes, std::size_t offset, u32 value) noexcept;

    static void WriteU64At(std::vector<u8>& bytes, std::size_t offset, u64 value) noexcept;

    [[nodiscard]] static bool IsValidPath(const std::string& path) noexcept {
        return !path.empty() && path.find('\0') == std::string::npos;
    }

    [[nodiscard]] static bool WriteEntityRecord(
        bool relations, PersistentIdentity id, const EntityState& entity, ByteWriter* writer
    );

    [[nodiscard]] static bool ReadEntityRecord(
        bool relations, ByteReader* reader, PersistentIdentity* out_id, EntityState* out_entity
    );

    [[nodiscard]] static bool WriteActionRecord(
        bool relations, ActionId id, const ActionRecord& action, ByteWriter* writer
    );

    [[nodiscard]] static bool ReadActionRecord(
        bool relations, ByteReader* reader, ActionId* out_id, ActionRecord* out_action
    );

    [[nodiscard]] static bool WriteActiveActionRecord(
        bool relations, ActionId id, const ActiveLongAction& active, ByteWriter* writer
    );

    [[nodiscard]] static bool ReadActiveActionRecord(
        bool relations, ByteReader* reader, ActionId* out_id, ActiveLongAction* out_active
    );

    [[nodiscard]] static bool WriteReceiptRecord(
        bool relations, u64 request_id, const CachedRequestReceipt& cached, ByteWriter* writer
    );

    [[nodiscard]] static bool ReadReceiptRecord(
        bool relations, ByteReader* reader, u64* out_request_id, CachedRequestReceipt* out_cached
    );

    [[nodiscard]] static bool WriteEventRecord(
        bool relations, const WorldEvent& event, ByteWriter* writer
    );

    [[nodiscard]] static bool ReadEventRecord(
        bool relations, ByteReader* reader, WorldEvent* out_event
    );

    [[nodiscard]] static bool WriteRelationFactRecord(
        RelationIdentity id, const RelationFact& fact, ByteWriter* writer
    );

    [[nodiscard]] static bool ReadRelationFactRecord(
        ByteReader* reader, RelationIdentity* out_id, RelationFact* out_fact
    );

    [[nodiscard]] static bool WriteBranchOrigin(const BranchOriginState& state, ByteWriter* writer);

    [[nodiscard]] static bool ReadBranchOrigin(ByteReader* reader, BranchOriginState* out_state);

    [[nodiscard]] static bool WriteCheckpointMeta(const WorldCheckpoint& cp, ByteWriter* writer);

    [[nodiscard]] static bool ReadCheckpointMeta(ByteReader* reader, WorldCheckpoint* cp);
};

struct WorldStreamCodecOptions {
    std::size_t target_chunk_bytes = kWorldStreamDefaultChunkBytes;
    std::size_t max_frame_bytes = kWorldStreamMaxFrameBytes;
    u64 max_total_bytes = kWorldCheckpointMaxPayloadBytes + 16ull * 1024ull * 1024ull;
    u64 max_chunks = 2'000'000ull;
};

struct WorldStreamWriteStats {
    u64 chunks_written = 0;
    u64 data_bytes = 0;
    u64 total_bytes = 0;
    std::size_t peak_chunk_bytes = 0;
};

class WorldCheckpointStreamCodec {
    enum class SectionTag : u8 {
        META = 1,
        ENTITIES = 2,
        ACTIONS = 3,
        ACTIVE_ACTIONS = 4,
        RECEIPTS = 5,
        EVENTS = 6,
        RELATIONS_META = 7,
        RELATION_FACTS = 8,
        BRANCH_ORIGIN = 9,
        END = 0xFF
    };

    struct StreamExceptionGuard {
        std::istream& stream;
        std::ios::iostate saved_exceptions;
        explicit StreamExceptionGuard(std::istream& input) noexcept
            : stream(input), saved_exceptions(input.exceptions()) {
            try { stream.exceptions(std::ios::goodbit); } catch (...) {}
        }
        void Restore() noexcept {
            if (saved_exceptions == std::ios::goodbit) return;
            try {
                if ((stream.rdstate() & saved_exceptions) == 0) {
                    stream.exceptions(saved_exceptions);
                }
            } catch (...) {}
        }
    };

public:
    [[nodiscard]] static ErrorCode WriteToStream(
        const WorldCheckpoint& checkpoint,
        std::ostream& output,
        const WorldStreamCodecOptions& options = {},
        WorldStreamWriteStats* out_stats = nullptr,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode ReadFromStream(
        std::istream& input,
        WorldCheckpoint* out_checkpoint,
        const WorldStreamCodecOptions& options = {},
        std::string* error_message = nullptr
    );

    [[nodiscard]] static CheckpointPersistReceipt SaveRuntimeToFile(
        const WorldRuntime& runtime,
        const std::string& path,
        const WorldStreamCodecOptions& options = {},
        WorldStreamWriteStats* out_stats = nullptr,
        const PersistenceFlushCallback& flush_callback = {},
        const PersistenceDirectorySyncCallback& dir_sync_callback = {}
    );

    [[nodiscard]] static ErrorCode RestoreRuntimeFromFile(
        WorldRuntime& runtime,
        const std::string& path,
        const WorldStreamCodecOptions& options = {},
        std::string* error_message = nullptr
    );
};

struct WorldStateDelta {
    ~WorldStateDelta() = default;
    u32 schema_version = kWorldCheckpointSchemaVersion;
    WorldRuntimeProfile profile = WorldRuntimeProfile::SCALAR;
    WorldAddress address{};
    TimeDomainId time_domain = 0;
    DefinitionVersion definition_version = 0;
    TimeDomainVersion time_domain_version = 0;
    Revision base_revision = 0;
    Revision target_revision = 0;
    WorldTime time = 0;
    u64 next_identity = 1;
    ActionId next_action_id = 1;
    EventId next_event_id = 1;

    std::vector<PersistentIdentity> erased_entities = std::vector<PersistentIdentity>(0);
    std::vector<EntityState> upserted_entities = std::vector<EntityState>(0);

    std::vector<ActionId> erased_actions = std::vector<ActionId>(0);
    std::vector<ActionRecord> upserted_actions = std::vector<ActionRecord>(0);

    std::vector<ActionId> erased_active_actions = std::vector<ActionId>(0);
    std::vector<ActiveLongAction> upserted_active_actions = std::vector<ActiveLongAction>(0);

    std::vector<u64> erased_receipts = std::vector<u64>(0);
    std::vector<std::pair<u64, CachedRequestReceipt>> upserted_receipts =
        std::vector<std::pair<u64, CachedRequestReceipt>>(0);

    bool replace_events = false;
    std::vector<WorldEvent> events = std::vector<WorldEvent>(0);

    bool has_relations_update = false;
    bool replace_relation_options = false;
    RelationOptions relation_options{};
    u64 next_relation_id = 1;
    std::vector<RelationIdentity> erased_facts = std::vector<RelationIdentity>(0);
    std::vector<std::pair<RelationIdentity, RelationFact>> upserted_facts =
        std::vector<std::pair<RelationIdentity, RelationFact>>(0);
    bool has_branch_update = false;
    BranchOriginState branch_state{};

    [[nodiscard]] bool operator==(const WorldStateDelta&) const = default;
};

struct WorldDeltaJournalOptions {
    u64 max_segment_bytes = 256ull * 1024ull;
    u64 max_frames_per_segment = 256;
    u64 max_total_bytes = 512ull * 1024ull * 1024ull;
    u64 max_frames = 65536;
    bool truncate_short_tail_on_recover = true;
    bool truncate_torn_tail_on_recover = false;
};

struct WorldDeltaAppendReceipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    u64 frame_seq = 0;
    u64 segment_index = 0;
    Revision target_revision = 0;
    u64 bytes = 0;
    bool appended = false;
    bool duplicate_ignored = false;
    bool rotated_segment = false;
    bool synced_file = false;
    bool synced_dir = false;

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS;
    }
};

struct WorldDeltaRecoveryReport {
    u64 base_checkpoint_revision = 0;
    u64 frames_replayed = 0;
    u64 segments_scanned = 0;
    u64 recovered_revision = 0;
    u64 truncated_bytes = 0;
    bool used_base_checkpoint = false;
    bool had_short_write_tail = false;
    bool had_torn_tail = false;
};

class WorldDeltaJournal {
public:
    enum class FrameKind : u8 {
        BASE_CHECKPOINT = 1,
        DELTA = 2
    };

    [[nodiscard]] static ErrorCode ComputeDelta(
        const WorldCheckpoint& before,
        const WorldCheckpoint& after,
        WorldStateDelta* out_delta,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode ApplyDelta(
        WorldCheckpoint* checkpoint,
        const WorldStateDelta& delta,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode EncodeDeltaFrame(
        const WorldStateDelta& delta,
        u64 frame_seq,
        std::vector<u8>* out_frame,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode DecodeDeltaFrame(
        std::span<const u8> frame, u64 expected_sequence, WorldStateDelta* delta);

    [[nodiscard]] static ErrorCode EncodeBaseFrame(
        const WorldCheckpoint& checkpoint,
        u64 frame_seq,
        std::vector<u8>* out_frame,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode DecodeDeltaPayload(
        std::span<const u8> payload,
        u32 schema_version,
        WorldRuntimeProfile profile,
        WorldStateDelta* out_delta
    );

    [[nodiscard]] static WorldDeltaAppendReceipt AppendFrameToDirectory(
        const std::string& directory,
        std::span<const u8> frame,
        const WorldDeltaJournalOptions& options = {},
        const PersistenceFlushCallback& flush_callback = {},
        const PersistenceDirectorySyncCallback& dir_sync_callback = {}
    );

    [[nodiscard]] static ErrorCode RecoverFromDirectory(
        const std::string& directory,
        WorldCheckpoint* out_checkpoint,
        WorldDeltaRecoveryReport* out_report = nullptr,
        const WorldDeltaJournalOptions& options = {},
        const WorldStreamCodecOptions& stream_options = {},
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode RecoverAndRestore(
        const std::string& directory,
        WorldRuntime& runtime,
        WorldDeltaRecoveryReport* out_report = nullptr,
        const WorldDeltaJournalOptions& options = {},
        const WorldStreamCodecOptions& stream_options = {},
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode ReadNextFrameSequence(
        const std::string& directory,
        u64* out_next_seq,
        Revision* out_last_revision
    );

    [[nodiscard]] static std::vector<std::string> ListSegmentPaths(const std::string& directory);

private:
    struct ParsedHeader {
        u32 schema_version = 0;
        FrameKind kind = FrameKind::DELTA;
        WorldRuntimeProfile profile = WorldRuntimeProfile::SCALAR;
        u16 flags = 0;
        u64 frame_seq = 0;
        Revision base_revision = 0;
        Revision target_revision = 0;
        u64 payload_bytes = 0;
        u64 payload_checksum = 0;
    };

    struct TailSummary {
        bool valid = false;
        ErrorCode error_code = ErrorCode::SUCCESS;
        bool has_frame = false;
        u64 active_segment = 0;
        u64 active_bytes = 0;
        u64 active_frames = 0;
        u64 last_seq = 0;
        Revision last_revision = 0;
        u64 last_payload_checksum = 0;
        FrameKind last_kind = FrameKind::DELTA;
    };

    template<class Fn>
    static bool SafeCallback(Fn&& fn) noexcept {
        try { return fn(); } catch (...) { return false; }
    }

    [[nodiscard]] static std::string SegmentPath(const std::string& directory, u64 index);

    [[nodiscard]] static std::vector<std::pair<u64, std::string>> ListSegmentsLocked(const std::string& directory);

    [[nodiscard]] static std::vector<u8> WrapFrame(
        FrameKind kind, u32 schema_version, WorldRuntimeProfile profile,
        u64 frame_seq, Revision base_revision, Revision target_revision,
        std::span<const u8> payload
    );

    [[nodiscard]] static bool ParseHeader(std::span<const u8> input, ParsedHeader* out_header) noexcept;

    [[nodiscard]] static TailSummary InspectTailLocked(const std::string& directory);
};

class WorldPersistenceCoordinator {
public:
    using FrameWriteHook = std::function<ErrorCode(std::span<const u8>)>;

    explicit WorldPersistenceCoordinator(
        std::string directory,
        WorldDeltaJournalOptions delta_options = {},
        WorldStreamCodecOptions stream_options = {}
    );

    void SetFailureHooks(
        FrameWriteHook frame_hook = {},
        PersistenceFlushCallback flush_callback = {},
        PersistenceDirectorySyncCallback dir_sync_callback = {}
    );

    [[nodiscard]] Revision AdoptedRevision() const noexcept { return adopted_revision_; }
    [[nodiscard]] Revision DurableRevision() const noexcept { return durable_revision_; }
    [[nodiscard]] bool HasUnpersistedChanges() const noexcept { return adopted_revision_ > durable_revision_; }
    [[nodiscard]] u64 PendingSaveFailures() const noexcept { return pending_save_failures_; }
    [[nodiscard]] ErrorCode LastError() const noexcept { return last_error_; }
    [[nodiscard]] const std::optional<WorldCheckpoint>& LastDurableCheckpoint() const noexcept {
        return last_durable_checkpoint_;
    }

    [[nodiscard]] ErrorCode Initialize(
        const WorldRuntime& runtime,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode SyncAdoptedState(
        const WorldRuntime& runtime,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode RetryPendingSave(
        const WorldRuntime& runtime,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode CompactBaseCheckpoint(
        const WorldRuntime& runtime,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode RecoverAndRestore(
        WorldRuntime& runtime,
        WorldDeltaRecoveryReport* out_report = nullptr,
        std::string* error_message = nullptr
    );

private:
    std::string directory_;
    WorldDeltaJournalOptions delta_options_{};
    WorldStreamCodecOptions stream_options_{};
    FrameWriteHook frame_hook_{};
    PersistenceFlushCallback flush_callback_{};
    PersistenceDirectorySyncCallback dir_sync_callback_{};
    std::optional<WorldCheckpoint> last_durable_checkpoint_{};
    Revision adopted_revision_ = 0;
    Revision durable_revision_ = 0;
    u64 pending_save_failures_ = 0;
    ErrorCode last_error_ = ErrorCode::SUCCESS;
};

} // namespace worldloom::kernel
