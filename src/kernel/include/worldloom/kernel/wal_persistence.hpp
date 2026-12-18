#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/handle.hpp>
#include <worldloom/core/patch_semantics.hpp>
#include <worldloom/core/file_persistence.hpp>
#include <worldloom/protocol/crc32.hpp>
#include <worldloom/kernel/occ_transaction.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <array>
#include <atomic>
#include <filesystem>
#include <map>
#include <span>
#include <vector>
#include <memory>
#include <mutex>
#include <cstring>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#if defined(_WIN32)
#include <io.h>
#include <malloc.h>
#else
#include <unistd.h>
#endif
#include <chrono>
#include <new>
#include <stdexcept>

namespace worldloom::kernel {

using worldloom::core::u8;
using worldloom::core::u16;
using worldloom::core::u32;
using worldloom::core::u64;
using worldloom::core::i32;
using worldloom::core::i64;
using worldloom::core::f32;
using worldloom::core::f64;
using worldloom::core::ErrorCode;
using worldloom::core::EntityHandle;

// ============================================================================
// 1. WAL 预写日志记录类型枚举与常量定义
// ============================================================================

enum class WalRecordType : u16 {
    WAL_REC_TX_COMMIT        = 0x0001, // 权威事务原子提交记录
    WAL_REC_CHECKPOINT_START = 0x0002, // 全量快照检查点开始
    WAL_REC_CHECKPOINT_END   = 0x0003, // 全量快照检查点完成
    WAL_REC_FORK_BRANCH      = 0x0004, // 时空推演分叉创建标记
    WAL_REC_HEARTBEAT_SYNC   = 0x0005, // 持久化同步心跳
    WAL_REC_WORLD_DELTA      = 0x0006, // WMD1 scalar mutations from older writers
    WAL_REC_WORLD_BOUNDARY   = 0x0007, // complete adopted WLC1 boundary
    WAL_REC_WORLD_STATE_DELTA = 0x0008 // WLJ delta including actions, receipts, events and relations
};

enum class WalReadStatus : u8 {
    RECORD_OK         = 0x00, // 成功读取一条完整且校验合法的记录
    END_OF_FILE       = 0x01, // 已读至文件末尾 (Clean EOF)
    CORRUPTED_CRC     = 0x02, // CRC32 校验和不匹配
    CORRUPTED_HEADER  = 0x03, // 帧头 Magic、长度或对齐非法
    IO_ERROR          = 0x04, // 物理 I/O 读取失败
    CLOSED            = 0x05,
    ALLOCATION_FAILED = 0x06,
    CAPACITY_EXCEEDED = 0x07
};

inline constexpr u32 kWalMagicNumber = 0x57414C31u; // 'WAL1' (0x57, 0x41, 0x4C, 0x31)
inline constexpr size_t kWalMaxRecordBytes = 2 * 1024 * 1024;
inline constexpr size_t kWalSectorSize = 4096;      // WAL1编码使用4KiB块边界

namespace wal_detail {

inline void* AllocateAligned(size_t bytes) noexcept {
#if defined(_WIN32)
    return ::_aligned_malloc(bytes, kWalSectorSize);
#else
    void* result = nullptr;
    return ::posix_memalign(&result, kWalSectorSize, bytes) == 0 ? result : nullptr;
#endif
}

inline void FreeAligned(void* memory) noexcept {
#if defined(_WIN32)
    ::_aligned_free(memory);
#else
    std::free(memory);
#endif
}

inline bool CloseFile(int fd) noexcept {
#if defined(_WIN32)
    return ::_close(fd) == 0;
#else
    return ::close(fd) == 0;
#endif
}

inline bool GetFileSize(int fd, u64& size) noexcept {
#if defined(_WIN32)
    struct _stat64 info{};
    if (::_fstat64(fd, &info) != 0 || info.st_size < 0) return false;
#else
    struct stat info{};
    if (::fstat(fd, &info) != 0 || info.st_size < 0) return false;
#endif
    size = static_cast<u64>(info.st_size);
    return true;
}

// 每个读写器独占自己的描述符；Windows 使用 64 位定位的二进制 CRT I/O。
inline i64 WriteAt(int fd, const u8* bytes, size_t count, u64 offset) noexcept {
    if (offset > static_cast<u64>((std::numeric_limits<i64>::max)())) return -1;
#if defined(_WIN32)
    if (::_lseeki64(fd, static_cast<__int64>(offset), SEEK_SET) < 0) return -1;
    const auto chunk = static_cast<unsigned int>((std::min)(count,
        static_cast<size_t>((std::numeric_limits<int>::max)())));
    return ::_write(fd, bytes, chunk);
#else
    ssize_t result;
    do {
        result = ::pwrite(fd, bytes, count, static_cast<off_t>(offset));
    } while (result < 0 && errno == EINTR);
    return static_cast<i64>(result);
#endif
}

inline bool ReadAt(int fd, void* bytes, size_t count, u64 offset) noexcept {
    size_t completed = 0;
    while (completed < count) {
        if (offset > static_cast<u64>((std::numeric_limits<i64>::max)()) - completed) return false;
#if defined(_WIN32)
        if (::_lseeki64(fd, static_cast<__int64>(offset + completed), SEEK_SET) < 0) return false;
        const auto chunk = static_cast<unsigned int>((std::min)(count - completed,
            static_cast<size_t>((std::numeric_limits<int>::max)())));
        const auto result = ::_read(fd, static_cast<u8*>(bytes) + completed, chunk);
#else
        ssize_t result;
        do {
            result = ::pread(fd, static_cast<u8*>(bytes) + completed, count - completed,
                             static_cast<off_t>(offset + completed));
        } while (result < 0 && errno == EINTR);
#endif
        if (result <= 0) return false;
        completed += static_cast<size_t>(result);
    }
    return true;
}

inline bool SyncFile(int fd) noexcept {
    return worldloom::core::SyncFileDescriptor(fd);
}

} // namespace wal_detail

// ============================================================================
// 2. 紧凑日志帧头结构体 (WalLogRecordHeader: 48 Bytes, alignas(16))
// ============================================================================

#pragma pack(push, 1)
struct alignas(16) WalLogRecordHeader {
    u32           magic;                 // 魔数 0x57414C31 ('WAL1') (4B)
    WalRecordType record_type;           // 记录类型枚举 (2B)
    u16           record_flags;          // WAL1 当前必须为0 (2B)
    u64           transaction_id;        // 文件内单调事务身份 (8B)
    u64           world_revision;        // 提交后的世界版本时钟 (8B)
    u64           timestamp_utc_ns;      // UTC来源时刻，不作为版本顺序 (8B)
    u32           payload_bytes_len;     // 紧随其后的有效补丁载荷字节数 (4B)
    u32           aligned_block_len;     // 包含头部与填充的 4KB 对齐总字节数 (4B)
    u32           checksum_crc32;        // 覆盖 Header(前 36 字节) 与 Payload 的 CRC32 (4B)
    u32           reserved_padding;      // 严格对齐填充 (4B)
};
#pragma pack(pop)
static_assert(sizeof(WalLogRecordHeader) == 48, "WalLogRecordHeader must be exactly 48 bytes");
static_assert(alignof(WalLogRecordHeader) == 16, "WalLogRecordHeader must align to 16 bytes");

// 计算并填充 WalLogRecordHeader 校验和 (覆盖 Header 前 36 字节 + Payload)
[[nodiscard]] inline u32 ComputeWalRecordCRC32(
    const WalLogRecordHeader& header,
    std::span<const u8> payload
) noexcept {
    const auto* header_bytes = reinterpret_cast<const u8*>(&header);
    std::span<const u8> header_prefix(header_bytes, 36);
    u32 running_crc = worldloom::protocol::Spec26CRC32::ComputeStream(header_prefix, 0xFFFFFFFFu);
    if (!payload.empty()) {
        running_crc = worldloom::protocol::Spec26CRC32::ComputeStream(payload, running_crc);
    }
    return running_crc ^ 0xFFFFFFFFu;
}

// 验证 WalLogRecordHeader 校验和
[[nodiscard]] inline bool VerifyWalRecordCRC32(
    const WalLogRecordHeader& header,
    std::span<const u8> payload
) noexcept {
    u32 expected_crc = ComputeWalRecordCRC32(header, payload);
    return header.checksum_crc32 == expected_crc;
}

// ============================================================================
// 3. WAL1块对齐双缓冲容器 (AlignedDirectIOBuffer)
// ============================================================================

template <size_t kBufferSize = 2 * 1024 * 1024> // 单缓冲区 2.0MB
class alignas(4096) AlignedDirectIOBuffer {
    static_assert(kBufferSize >= kWalSectorSize &&
                  kBufferSize <= (std::numeric_limits<u32>::max)() &&
                  kBufferSize % kWalSectorSize == 0);
public:
    AlignedDirectIOBuffer() noexcept {
        void* ptr_a = wal_detail::AllocateAligned(kBufferSize);
        void* ptr_b = wal_detail::AllocateAligned(kBufferSize);
        if (!ptr_a || !ptr_b) {
            wal_detail::FreeAligned(ptr_a);
            wal_detail::FreeAligned(ptr_b);
            return;
        }
        buffer_a_ = static_cast<u8*>(ptr_a);
        buffer_b_ = static_cast<u8*>(ptr_b);
        std::memset(buffer_a_, 0, kBufferSize);
        std::memset(buffer_b_, 0, kBufferSize);
        active_buf_ = buffer_a_;
        flush_buf_ = buffer_b_;
        write_cursor_ = 0;
    }

    ~AlignedDirectIOBuffer() {
        wal_detail::FreeAligned(buffer_a_);
        wal_detail::FreeAligned(buffer_b_);
    }

    AlignedDirectIOBuffer(const AlignedDirectIOBuffer&) = delete;
    AlignedDirectIOBuffer& operator=(const AlignedDirectIOBuffer&) = delete;
    AlignedDirectIOBuffer(AlignedDirectIOBuffer&& other) noexcept
        : buffer_a_(other.buffer_a_), buffer_b_(other.buffer_b_),
          active_buf_(other.active_buf_), flush_buf_(other.flush_buf_),
          write_cursor_(other.write_cursor_) {
        other.buffer_a_ = nullptr;
        other.buffer_b_ = nullptr;
        other.active_buf_ = nullptr;
        other.flush_buf_ = nullptr;
        other.write_cursor_ = 0;
    }

    [[nodiscard]] bool IsAllocated() const noexcept { return active_buf_ != nullptr; }

    // 追加一条按WAL1块边界对齐的记录
    [[nodiscard]] bool AppendRecord(
        const WalLogRecordHeader& header,
        std::span<const u8> payload
    ) noexcept {
        if (!active_buf_ || payload.size() > kBufferSize - sizeof(WalLogRecordHeader)) return false;
        size_t required_bytes = sizeof(WalLogRecordHeader) + payload.size();
        size_t aligned_bytes = (required_bytes + (kWalSectorSize - 1)) & ~(kWalSectorSize - 1);

        if (write_cursor_ + aligned_bytes > kBufferSize) [[unlikely]] {
            return false; // 缓冲区容量不足，需触发刷盘切换
        }

        // 1. 拷贝头部
        std::memcpy(active_buf_ + write_cursor_, &header, sizeof(WalLogRecordHeader));
        // 2. 拷贝 Payload
        if (!payload.empty()) {
            std::memcpy(active_buf_ + write_cursor_ + sizeof(WalLogRecordHeader), payload.data(), payload.size());
        }
        // 3. 填充对齐空洞
        size_t padding_len = aligned_bytes - required_bytes;
        if (padding_len > 0) {
            std::memset(active_buf_ + write_cursor_ + required_bytes, 0, padding_len);
        }

        write_cursor_ += static_cast<u32>(aligned_bytes);
        return true;
    }

    // 切换活动与待写缓冲，返回待刷盘切片
    [[nodiscard]] std::span<const u8> SwapAndGetFlushSpan() noexcept {
        u32 bytes_to_flush = write_cursor_;
        std::swap(active_buf_, flush_buf_);
        write_cursor_ = 0;
        return std::span<const u8>(flush_buf_, bytes_to_flush);
    }

    [[nodiscard]] size_t GetActiveBytes() const noexcept {
        return write_cursor_;
    }

    void Clear() noexcept {
        write_cursor_ = 0;
        if (buffer_a_) std::memset(buffer_a_, 0, kBufferSize);
        if (buffer_b_) std::memset(buffer_b_, 0, kBufferSize);
    }

private:
    u8* buffer_a_{nullptr};
    u8* buffer_b_{nullptr};
    u8* active_buf_{nullptr};
    u8* flush_buf_{nullptr};
    u32 write_cursor_{0};
};

// ============================================================================
// 4. WAL 预写日志写入器 (WalWriter)
// ============================================================================

struct ParsedWalRecord {
    WalLogRecordHeader header{};
    // 显式大小构造让MSVC Debug代理分配异常进入入口catch。
    std::vector<u8> payload = std::vector<u8>(size_t{0});
    bool is_valid{false};
};

struct WalRecoveryOptions {
    u64 base_revision = 0;
    u64 checkpoint_byte_lsn = 0;
    u64 max_file_bytes = 256 * 1024 * 1024;
    u64 max_records = 65536;
    u64 max_patches = 1048576;
};

class WalReader {
public:
    WalReader() noexcept = default;
    ~WalReader() { Close(); }
    WalReader(const WalReader&) = delete;
    WalReader& operator=(const WalReader&) = delete;
    WalReader(WalReader&& other) noexcept;

    // 新描述符与文件大小均取得后才替换旧Reader；失败保留旧读取位置。
    [[nodiscard]] ErrorCode Open(const char* filepath) noexcept;

    void Close() noexcept;

    // 只有完整记录成功才采用输出和游标；失败/EOF保留旧借用地址。
    [[nodiscard]] WalReadStatus ReadNextRecord(ParsedWalRecord& out_record) noexcept;

    void SeekToStart() noexcept { read_cursor_ = 0; }
    [[nodiscard]] u64 GetReadCursor() const noexcept { return read_cursor_; }
    [[nodiscard]] u64 GetFileSize() const noexcept { return file_size_; }
private:
    int fd_ = -1;
    u64 file_size_ = 0;
    u64 read_cursor_ = 0;
};

namespace wal_detail {
[[nodiscard]] inline ErrorCode ReadError(WalReadStatus status) noexcept {
    if (status == WalReadStatus::CORRUPTED_CRC) return ErrorCode::ERR_WAL_CRC_MISMATCH;
    if (status == WalReadStatus::ALLOCATION_FAILED) return ErrorCode::ERR_WAL_ALLOCATION_FAILED;
    if (status == WalReadStatus::CAPACITY_EXCEEDED) return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;
    return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
}

// 只持有上一唯一TX；元数据打断物理相邻重发资格，身份仍严格单调。
class SequenceState {
public:
    [[nodiscard]] ErrorCode Check(const ParsedWalRecord& record, bool& duplicate) const noexcept {
        duplicate = false;
        if (record.header.record_type != WalRecordType::WAL_REC_TX_COMMIT) return ErrorCode::SUCCESS;
        if (record.header.transaction_id == last_id_) {
            duplicate = adjacent_tx_ && std::memcmp(&record.header, &previous_.header, sizeof(record.header)) == 0 &&
                record.payload == previous_.payload;
            return duplicate ? ErrorCode::SUCCESS : ErrorCode::ERR_WAL_SEQUENCE_INVALID;
        }
        if (record.header.transaction_id < last_id_ || record.header.world_revision <= last_revision_)
            return ErrorCode::ERR_WAL_SEQUENCE_INVALID;
        return ErrorCode::SUCCESS;
    }
    void Accept(ParsedWalRecord& record, bool duplicate) noexcept {
        adjacent_tx_ = record.header.record_type == WalRecordType::WAL_REC_TX_COMMIT;
        if (!adjacent_tx_ || duplicate) return;
        last_id_ = record.header.transaction_id;
        last_revision_ = record.header.world_revision;
        previous_.header = record.header;
        previous_.payload.swap(record.payload);
    }
    [[nodiscard]] u64 LastRevision() const noexcept { return last_revision_; }
    [[nodiscard]] u64 RetryTimestamp(u64 id) const noexcept {
        return adjacent_tx_ && id == last_id_ ? previous_.header.timestamp_utc_ns : 0;
    }
private:
    ParsedWalRecord previous_{};
    u64 last_id_ = 0;
    u64 last_revision_ = 0;
    bool adjacent_tx_ = false;
};
} // namespace wal_detail

struct WalFinalizationReceipt {
    ErrorCode last_error = ErrorCode::SUCCESS;
    u64 confirmed_offset = 0;
    u64 unconfirmed_bytes = 0;
    bool closed = true;
    bool discarded_unconfirmed = false;
};

class WalWriter {
public:
    // receipt为借用，必须覆盖本对象及移动后所有者的整个寿命。
    explicit WalWriter(WalFinalizationReceipt* receipt = nullptr) noexcept : receipt_(receipt) {}
    ~WalWriter();
    WalWriter(const WalWriter&) = delete;
    WalWriter& operator=(const WalWriter&) = delete;
    WalWriter(WalWriter&& other) noexcept;

    [[nodiscard]] ErrorCode Open(const char* filepath, bool force_truncate = false) noexcept;

    // Flush失败不释放fd或缓冲；native close失败不重试可能已经复用的整数fd。
    [[nodiscard]] ErrorCode Finish() noexcept;
    [[nodiscard]] ErrorCode Close() noexcept { return Finish(); }

    // 显式资源处置：返回被放弃批次的数量，不提供耐久成功确认。
    [[nodiscard]] WalFinalizationReceipt Abandon() noexcept;
    // 写入标准原子事务记录 (包含原子补丁流)
    [[nodiscard]] ErrorCode WriteTransaction(
        u64 tx_id,
        u64 world_revision,
        std::span<const AtomicComponentPatch> patches,
        u64 timestamp_ns = 0
    ) noexcept;

    // 写入任意载荷 WAL1 帧（遵循同一 CRC32 与 4KiB 扇区对齐规则）
    [[nodiscard]] ErrorCode WriteRawRecord(
        WalRecordType record_type,
        u64 tx_id,
        u64 world_revision,
        std::span<const u8> payload,
        u64 timestamp_ns = 0
    ) noexcept;

    // 写入检查点记录
    [[nodiscard]] ErrorCode WriteCheckpoint(
        u64 checkpoint_revision,
        std::span<const u8> checkpoint_metadata,
        bool is_start
    ) noexcept;


    [[nodiscard]] ErrorCode Flush() noexcept;
    [[nodiscard]] u64 GetFileOffset() const noexcept {
        return file_offset_ + pending_flush_.size() + buffer_.GetActiveBytes();
    }
    [[nodiscard]] u64 GetConfirmedOffset() const noexcept { return confirmed_offset_; }
    [[nodiscard]] bool IsDirectIO() const noexcept { return is_direct_io_; }
    [[nodiscard]] bool IsOpen() const noexcept { return fd_ >= 0; }
private:
    void UpdateReceipt(bool discarded) noexcept;
    static constexpr size_t kBufferSize = kWalMaxRecordBytes;
    int fd_ = -1;
    u64 file_offset_ = 0;
    u64 confirmed_offset_ = 0;
    bool is_direct_io_ = false;
    AlignedDirectIOBuffer<kBufferSize> buffer_{};
    std::span<const u8> pending_flush_{};
    WalFinalizationReceipt* receipt_ = nullptr;
    ErrorCode last_error_ = ErrorCode::SUCCESS;
    ErrorCode finish_error_ = ErrorCode::SUCCESS;
    wal_detail::SequenceState sequence_;
};

// ============================================================================
// 5. WAL 预写日志读取与重放解析器 (WalReader)
// ============================================================================

// ============================================================================
// 6. 确定性重放与崩溃恢复引擎 (WalRecoveryEngine)
// ============================================================================

class WalRecoveryEngine {
public:
    struct RecoveryResult {
        u64 starting_revision = 0;
        u64 recovered_revision = 0;
        u64 total_transactions_replayed = 0;
        u64 valid_bytes_processed = 0;
        ErrorCode error_code = ErrorCode::SUCCESS;
        bool output_published = false;
        u64 transactions_skipped = 0;
        u64 duplicates_skipped = 0;
    };

    // 失败字段仅描述已验证前缀；只有SUCCESS和output_published才交付新输出。
    [[nodiscard]] static RecoveryResult RecoverAndReplay(
        const char* wal_filepath, std::vector<AtomicComponentPatch>& out_replayed_patches,
        const WalRecoveryOptions& options
    ) noexcept;

    [[nodiscard]] static RecoveryResult RecoverAndReplay(
        const char* wal_filepath, std::vector<AtomicComponentPatch>& out_replayed_patches,
        u64 base_revision = 0
    ) noexcept;
};

// ============================================================================
// 7. 时空分叉 (Fork Tree) 与三方合并 (3-Way Merge Engine)
// ============================================================================

class ThreeWayMergeEngine {
    struct TaggedScope {
        worldloom::core::PatchFieldIdentity identity;
        u32 end;
        u8 side;
    };

    // 本入口只允许两侧写入正交作用域；同侧序列仍按原顺序执行。
    // 验证不要求输入有序，按完整身份排序的范围扫描为 O(N log N)。
    [[nodiscard]] static ErrorCode CheckDisjointInputs(
        std::span<const AtomicComponentPatch> trunk,
        std::span<const AtomicComponentPatch> fork
    ) noexcept;

public:
    // 兼容索引不含代际，也不描述字节范围，不能用于冲突判定。
    [[nodiscard]] static constexpr u64 MakePatchScopeKey(const AtomicComponentPatch& p) noexcept {
        return (static_cast<u64>(p.target_entity_idx) << 32) |
               (static_cast<u64>(p.component_type_id) << 16) |
               static_cast<u64>(p.field_offset);
    }

    [[nodiscard]] static bool DetectMergeConflict(
        std::span<const AtomicComponentPatch> trunk_patches,
        std::span<const AtomicComponentPatch> fork_patches
    ) noexcept;

    [[nodiscard]] static ErrorCode MergeForkIntoTrunk(
        std::span<const AtomicComponentPatch> trunk_patches,
        std::span<const AtomicComponentPatch> fork_patches,
        std::vector<AtomicComponentPatch>& out_merged_patches
    ) noexcept;
};

// ============================================================================
// 8. WorldRuntime StateMutation 增量 WAL1 持久化与回放桥 (WorldDeltaWalBridge)
// ============================================================================

struct WorldWalDeltaRecord {
    Revision world_revision = 0;
    u64 tx_id = 0;
    std::vector<StateMutation> mutations;
};

class WorldDeltaWalBridge {
public:
    static constexpr u32 kWorldDeltaPayloadMagic = 0x574D4431u; // "WMD1"

    [[nodiscard]] static ErrorCode EncodeMutations(
        std::span<const StateMutation> mutations,
        std::vector<u8>& out_bytes
    );

    [[nodiscard]] static ErrorCode DecodeMutations(
        std::span<const u8> bytes,
        std::vector<StateMutation>& out_mutations
    );

    [[nodiscard]] static ErrorCode AppendWorldMutations(
        WalWriter& writer,
        Revision world_revision,
        u64 tx_id,
        std::span<const StateMutation> mutations,
        u64 timestamp_ns = 0
    );

    [[nodiscard]] static ErrorCode ReadWorldMutations(
        const char* wal_filepath,
        Revision base_revision,
        std::vector<WorldWalDeltaRecord>& out_records
    );

private:
    static void PutU32(std::vector<u8>& out, u32 v);
    static void PutU64(std::vector<u8>& out, u64 v) {
        for (int i = 0; i < 8; ++i) out.push_back(static_cast<u8>((v >> (i * 8)) & 0xFFu));
    }
    static bool ReadU8(std::span<const u8> in, size_t& pos, u8& out) noexcept;
    static bool ReadU32(std::span<const u8> in, size_t& pos, u32& out) noexcept;
    static bool ReadU64(std::span<const u8> in, size_t& pos, u64& out) noexcept;
};

// ============================================================================
// 9. 单世界统一崩溃一致持久化存储 (WorldDurableStore: .wlc1 + WAL1)
// ============================================================================

struct WorldDurableRecoveryReport {
    bool has_checkpoint = false;
    Revision checkpoint_revision = 0;
    Revision recovered_revision = 0;
    std::size_t replayed_delta_records = 0;
    std::size_t truncated_tail_bytes = 0;
};

struct WorldWalBoundaryMetrics {
    u64 boundaries{};
    u64 rotations{};
    u64 record_bytes{};
    u64 write_and_sync_ns{};
    u64 rotation_ns{};
    u64 pending_boundaries{};
    u64 failed_writers{};
};

class WorldDurableStore {
public:
    WorldDurableStore();
    ~WorldDurableStore();
    WorldDurableStore(const WorldDurableStore&) = delete;
    WorldDurableStore& operator=(const WorldDurableStore&) = delete;

    [[nodiscard]] ErrorCode Open(
        const std::filesystem::path& world_dir,
        std::string* error_message = nullptr
    );

    void Close() noexcept;

    [[nodiscard]] bool IsOpen() const noexcept { return open_; }
    [[nodiscard]] WorldWalBoundaryMetrics BoundaryMetrics() const noexcept;
    [[nodiscard]] const std::filesystem::path& WorldDir() const noexcept { return world_dir_; }
    [[nodiscard]] std::filesystem::path CheckpointPath() const { return world_dir_ / "checkpoint.wlc1"; }
    [[nodiscard]] std::filesystem::path WalPath() const { return world_dir_ / "journal.wal1"; }

    // 增量提交写入 WAL_REC_WORLD_DELTA 并同步刷盘 (SyncFileDescriptor)
    [[nodiscard]] ErrorCode AppendDelta(
        Revision world_revision,
        std::span<const StateMutation> mutations,
        u64 timestamp_ns = 0,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode AppendBoundary(const WorldRuntime& runtime, std::string* error_message = nullptr);
    // Capture this exact boundary for ordered writing. WaitForBoundaries confirms all accepted writes.
    [[nodiscard]] ErrorCode QueueBoundary(const WorldRuntime& runtime, std::string* error_message = nullptr);
    [[nodiscard]] ErrorCode WaitForBoundaries(std::string* error_message = nullptr);

    // 写入 WAL_REC_CHECKPOINT_START -> 原子替换 checkpoint.wlc1 -> 写入 WAL_REC_CHECKPOINT_END -> 轮转截断 WAL
    [[nodiscard]] ErrorCode RotateCheckpoint(
        const WorldCheckpoint& checkpoint,
        std::string* error_message = nullptr
    );
    // Return the exact WLC1 document committed by this rotation, only on success.
    [[nodiscard]] ErrorCode RotateCheckpointAndExport(
        const WorldCheckpoint& checkpoint,
        std::vector<u8>& committed_document,
        std::string* error_message = nullptr
    );

    // 冷启动恢复：读取 checkpoint.wlc1，扫描 journal.wal1 并安全截断末尾半写残帧 (LLD-K08)
    [[nodiscard]] ErrorCode Recover(
        WorldCheckpoint& out_base_checkpoint,
        std::vector<WorldWalDeltaRecord>& out_tail_deltas,
        WorldDurableRecoveryReport* out_report = nullptr,
        std::string* error_message = nullptr
    );

    // 将恢复出的增量 StateMutation 重放至活体 WorldRuntime
    [[nodiscard]] static ErrorCode ReplayDeltasOntoRuntime(
        WorldRuntime& runtime,
        const std::vector<WorldWalDeltaRecord>& deltas,
        std::string* error_message = nullptr
    );

private:
    struct BoundaryRecord;
    class BoundaryWriter;
    [[nodiscard]] ErrorCode SubmitBoundary(const WorldRuntime& runtime, bool wait, std::string* error_message);
    [[nodiscard]] ErrorCode WriteBoundaryBatch(std::span<const BoundaryRecord> records, std::size_t& confirmed, std::string* error_message);
    [[nodiscard]] ErrorCode WriteRotatedCheckpoint(Revision revision, std::span<const u8> encoded, std::string* error_message);
    std::filesystem::path world_dir_{};
    std::optional<WorldCheckpoint> last_boundary_{};
    std::map<PartitionId, WorldPartitionChunk> last_partitions_{};
    WorldWalBoundaryMetrics boundary_metrics_{};
    mutable std::mutex metrics_mutex_;
    std::shared_ptr<const detail::WorldRuntimeAuthorityTag> last_authority_{};
    u64 last_generation_{};
    WalWriter writer_{};
    std::unique_ptr<BoundaryWriter> boundary_writer_;
    u64 queued_file_offset_{};
    u64 next_tx_id_ = 1;
    std::atomic<bool> open_{false};
};

} // namespace worldloom::kernel
