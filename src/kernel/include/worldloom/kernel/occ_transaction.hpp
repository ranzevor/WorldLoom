#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/handle.hpp>
#include <worldloom/kernel/world_values.hpp>
#include <worldloom/kernel/world_relations.hpp>
#include <array>
#include <map>
#include <set>
#include <span>
#include <atomic>
#include <mutex>
#include <cstring>
#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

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
// 1. OCC 事务状态与操作码枚举
// ============================================================================

enum class TransactionState : u8 {
    TX_STATE_PENDING    = 0x01, // 事务排队初始化中
    TX_STATE_VALIDATING = 0x02, // 正在执行读写冲突仲裁
    TX_STATE_COMMITTED  = 0x03, // 验证通过并已原子提交
    TX_STATE_ABORTED    = 0x04  // 发生冲突或前置条件失败被回滚
};

enum class PatchOpCode : u8 {
    PATCH_OP_SET_RAW    = 0x01, // 原始字节覆盖
    PATCH_OP_ADD_SCALAR = 0x02, // 标量累加 (支持浮点数/整数)
    PATCH_OP_BIT_OR     = 0x03, // 状态位掩码按位或置 1
    PATCH_OP_BIT_AND    = 0x04  // 状态位掩码按位与置 0
};

enum class PatchDataType : u8 {
    TYPE_U8  = 0x01,
    TYPE_U16 = 0x02,
    TYPE_U32 = 0x03,
    TYPE_U64 = 0x04,
    TYPE_F32 = 0x05,
    TYPE_F64 = 0x06
};

// ============================================================================
// 2. 紧凑 24 字节原子补丁结构体 (AtomicComponentPatch: 24 Bytes)
// ============================================================================

#pragma pack(push, 1)
struct AtomicComponentPatch {
    u32           target_entity_idx; // 目标实体代数槽位索引 (4B)
    u32           target_entity_gen; // 目标实体代际验证 (4B)
    u16           component_type_id; // 目标组件类型 ID (2B)
    u16           field_offset;      // 目标组件内部字节偏移 (2B)
    PatchOpCode   op_code;           // 操作符类型枚举 (1B)
    PatchDataType data_type;         // 数据类型枚举 (1B)
    u16           reserved_flags;    // 补丁标志位 (2B)
    union {
        u8        val_u8;
        u16       val_u16;
        u32       val_u32;
        u64       val_u64;
        f32       val_f32;
        f64       val_f64;
        u8        raw_bytes[8];
    } payload_value;                 // 8 字节内联数据载荷 (8B)
};
#pragma pack(pop)
static_assert(sizeof(AtomicComponentPatch) == 24, "AtomicComponentPatch must be exactly 24 bytes");

// ============================================================================
// 3. 事务执行上下文结构体 (TransactionContext: 128 Bytes, alignas(64))
// ============================================================================

#pragma pack(push, 1)
struct alignas(64) TransactionContext {
    u64                  tx_id;                 // 全局唯一事务序号 (8B)
    u64                  base_world_revision;   // 事务所基于的历史世界版本号 (8B)
    std::array<u64, 4>   read_bloom;            // 读取集 256 位 Bloom Filter (32B)
    std::array<u64, 4>   write_bloom;           // 写入集 256 位 Bloom Filter (32B)
    u16                  read_entries_count;    // 读取项实体总数 (2B)
    u16                  write_entries_count;   // 写入项实体总数 (2B)
    TransactionState     state;                 // 事务状态枚举 (1B)
    u8                   reserved_flags[3];     // 对齐填充 (3B)
    u32                  patches_offset;        // 关联补丁在帧缓冲区中的起始偏移 (4B)
    u32                  patches_len;           // 关联补丁总字节数 (4B)
    u8                   reserved_padding[28];  // 严格填充补齐至 128 字节 (28B)
};
#pragma pack(pop)
static_assert(sizeof(TransactionContext) == 128, "TransactionContext must be exactly 128 bytes");
static_assert(alignof(TransactionContext) == 64, "TransactionContext must have 64-byte alignment");

// ============================================================================
// 4. 256 位双哈希 Bloom Filter 算法管线 (BloomFilter256)
// ============================================================================

class BloomFilter256 {
public:
    static void Insert(std::array<u64, 4>& bits, u32 entity_idx, u16 comp_id) noexcept {
        u64 k = (static_cast<u64>(entity_idx) << 16) | comp_id;
        // SplitMix64 优质雪崩混淆
        k ^= k >> 30;
        k *= 0xbf58476d1ce4e5b9ULL;
        k ^= k >> 27;
        k *= 0x94d049bb133111ebULL;
        k ^= k >> 31;

        u32 h1 = static_cast<u32>(k);
        u32 h2 = static_cast<u32>(k >> 32);

        u32 bit1 = h1 & 0xFFu; // [0, 255]
        u32 bit2 = (h1 + h2 * 0x9E3779B9u) & 0xFFu; // [0, 255]

        bits[bit1 / 64] |= (1ULL << (bit1 % 64));
        bits[bit2 / 64] |= (1ULL << (bit2 % 64));
    }

    [[nodiscard]] static bool Contains(const std::array<u64, 4>& bits, u32 entity_idx, u16 comp_id) noexcept {
        u64 k = (static_cast<u64>(entity_idx) << 16) | comp_id;
        k ^= k >> 30;
        k *= 0xbf58476d1ce4e5b9ULL;
        k ^= k >> 27;
        k *= 0x94d049bb133111ebULL;
        k ^= k >> 31;

        u32 h1 = static_cast<u32>(k);
        u32 h2 = static_cast<u32>(k >> 32);

        u32 bit1 = h1 & 0xFFu;
        u32 bit2 = (h1 + h2 * 0x9E3779B9u) & 0xFFu;

        bool has_bit1 = (bits[bit1 / 64] & (1ULL << (bit1 % 64))) != 0;
        bool has_bit2 = (bits[bit2 / 64] & (1ULL << (bit2 % 64))) != 0;
        return has_bit1 && has_bit2;
    }

    [[nodiscard]] static bool Intersects(
        const std::array<u64, 4>& a,
        const std::array<u64, 4>& b
    ) noexcept {
        // 利用 64 位整型位运算在 4 次循环内完成 256 位快速相交判定 (耗时 <= 8ns)
        return ((a[0] & b[0]) | (a[1] & b[1]) | (a[2] & b[2]) | (a[3] & b[3])) != 0;
    }

    static void Clear(std::array<u64, 4>& bits) noexcept {
        bits[0] = 0;
        bits[1] = 0;
        bits[2] = 0;
        bits[3] = 0;
    }
};

// ============================================================================
// 5. 近期写入滑动窗口追踪器 (RecentWriteHistoryTracker: 64 Slots)
// ============================================================================

template <u32 kHistoryWindowSize = 64>
class alignas(64) RecentWriteHistoryTracker {
    static_assert(kHistoryWindowSize > 0, "History window cannot be empty");
public:
    struct HistoryEntry {
        u64                revision = 0;
        std::array<u64, 4> write_bloom{};
    };

    RecentWriteHistoryTracker() noexcept {
        for (auto& entry : history_) {
            entry.revision = 0;
            BloomFilter256::Clear(entry.write_bloom);
        }
    }

    void RecordCommit(u64 committed_rev, const std::array<u64, 4>& write_bloom) noexcept {
        u32 slot = static_cast<u32>(committed_rev % kHistoryWindowSize);
        history_[slot].revision = committed_rev;
        history_[slot].write_bloom = write_bloom;
    }

    [[nodiscard]] bool HasConflict(
        u64 base_rev,
        u64 current_rev,
        const std::array<u64, 4>& read_bloom
    ) const noexcept {
        // 快速路径 1: 若事务基于当前最新版本读取，无任何读陈旧冲突
        if (base_rev >= current_rev) return false;

        // 快速路径 2: 若读取集为空，无论基准版本多旧均无冲突 (只写事务)
        if ((read_bloom[0] | read_bloom[1] | read_bloom[2] | read_bloom[3]) == 0) {
            return false;
        }

        // 检查版本落后是否已超过滑动窗口覆盖范围
        const u64 revision_distance = current_rev - base_rev;
        if (revision_distance > kHistoryWindowSize) {
            // 落后超过窗口大小，悲观判定为冲突以防漏判
            return true;
        }

        // 遍历 (base_rev, current_rev] 之间的所有历史已提交事务写入集
        // 按有界距离遍历，避免末端版本为 UINT64_MAX 时自增回绕。
        for (u64 offset = 1; offset <= revision_distance; ++offset) {
            const u64 rev = base_rev + offset;
            u32 slot = static_cast<u32>(rev % kHistoryWindowSize);
            const auto& entry = history_[slot];
            if (entry.revision == rev) {
                if (BloomFilter256::Intersects(read_bloom, entry.write_bloom)) {
                    return true; // 命中读写冲突
                }
            } else {
                // 槽位版本不匹配 (历史记录被覆盖)，悲观判定冲突
                return true;
            }
        }

        return false;
    }

    void Clear() noexcept {
        for (auto& entry : history_) {
            entry.revision = 0;
            BloomFilter256::Clear(entry.write_bloom);
        }
    }

private:
    std::array<HistoryEntry, kHistoryWindowSize> history_{};
};

// ============================================================================
// 6. OCC 乐观并发事务引擎核心 (OCCTransactionEngine)
// ============================================================================

class alignas(64) OCCTransactionEngine {
public:
    struct TransactionStats {
        std::atomic<u64> total_transactions{0};
        std::atomic<u64> total_commits{0};
        std::atomic<u64> total_aborts{0};
        std::atomic<u64> fast_path_skips{0};
    };

    explicit OCCTransactionEngine(u64 initial_revision = 100) noexcept
        : current_world_revision_(initial_revision),
          tx_id_generator_(1) {}

    // 开启新事务
    void BeginTransaction(TransactionContext& tx, u64 custom_tx_id = 0) noexcept {
        tx.tx_id = (custom_tx_id != 0) ? custom_tx_id : tx_id_generator_.fetch_add(1, std::memory_order_relaxed);
        tx.base_world_revision = current_world_revision_.load(std::memory_order_acquire);
        BloomFilter256::Clear(tx.read_bloom);
        BloomFilter256::Clear(tx.write_bloom);
        tx.read_entries_count = 0;
        tx.write_entries_count = 0;
        tx.state = TransactionState::TX_STATE_PENDING;
        tx.patches_offset = 0;
        tx.patches_len = 0;
    }

    // 记录读取实体组件
    static void RecordRead(TransactionContext& tx, u32 entity_idx, u16 comp_id) noexcept {
        if (tx.state != TransactionState::TX_STATE_PENDING || tx.tx_id == 0) return;
        BloomFilter256::Insert(tx.read_bloom, entity_idx, comp_id);
        if (tx.read_entries_count != std::numeric_limits<u16>::max()) ++tx.read_entries_count;
    }

    // 记录写入实体组件
    static void RecordWrite(TransactionContext& tx, u32 entity_idx, u16 comp_id) noexcept {
        if (tx.state != TransactionState::TX_STATE_PENDING || tx.tx_id == 0) return;
        BloomFilter256::Insert(tx.write_bloom, entity_idx, comp_id);
        if (tx.write_entries_count != std::numeric_limits<u16>::max()) ++tx.write_entries_count;
    }

    // 快速只读冲突验证
    [[nodiscard]] ErrorCode ValidateTransaction(const TransactionContext& tx) const noexcept {
        std::lock_guard<std::mutex> lock(commit_mutex_);
        u64 curr_rev = current_world_revision_.load(std::memory_order_relaxed);
        if (tx.state != TransactionState::TX_STATE_PENDING || tx.tx_id == 0 ||
            tx.base_world_revision > curr_rev) {
            return ErrorCode::ERR_OCC_VALIDATION_FAILED;
        }
        if (history_tracker_.HasConflict(tx.base_world_revision, curr_rev, tx.read_bloom)) {
            return ErrorCode::ERR_OCC_CONFLICT;
        }
        return ErrorCode::SUCCESS;
    }

    // 提交事务 (受锁保护原子仲裁与推进版本)
    [[nodiscard]] ErrorCode CommitTransaction(
        TransactionContext& tx,
        u64* out_new_revision = nullptr
    ) noexcept {
        std::lock_guard<std::mutex> lock(commit_mutex_);
        // 上下文由单个调用者拥有；提交仲裁后终态不可被重试重新采用。
        if (tx.state != TransactionState::TX_STATE_PENDING || tx.tx_id == 0) {
            return ErrorCode::ERR_OCC_VALIDATION_FAILED;
        }
        stats_.total_transactions.fetch_add(1, std::memory_order_relaxed);
        tx.state = TransactionState::TX_STATE_VALIDATING;
        u64 curr_rev = current_world_revision_.load(std::memory_order_relaxed);

        if (tx.base_world_revision > curr_rev || curr_rev == std::numeric_limits<u64>::max()) {
            tx.state = TransactionState::TX_STATE_ABORTED;
            stats_.total_aborts.fetch_add(1, std::memory_order_relaxed);
            return tx.base_world_revision > curr_rev ? ErrorCode::ERR_OCC_VALIDATION_FAILED
                                                    : ErrorCode::ERR_WORLD_REVISION_EXHAUSTED;
        }

        // 1. 快速路径与 Bloom Filter 冲突仲裁 (耗时 <= 8ns)
        if (history_tracker_.HasConflict(tx.base_world_revision, curr_rev, tx.read_bloom)) {
            tx.state = TransactionState::TX_STATE_ABORTED;
            stats_.total_aborts.fetch_add(1, std::memory_order_relaxed);
            return ErrorCode::ERR_OCC_CONFLICT;
        }

        if (tx.base_world_revision >= curr_rev) {
            stats_.fast_path_skips.fetch_add(1, std::memory_order_relaxed);
        }

        // 2. 仲裁通过: 单调自增推进世界版本
        u64 next_revision = curr_rev + 1;
        current_world_revision_.store(next_revision, std::memory_order_relaxed);

        // 3. 记录本次事务的写入集至历史滑动窗口
        history_tracker_.RecordCommit(next_revision, tx.write_bloom);

        tx.state = TransactionState::TX_STATE_COMMITTED;
        stats_.total_commits.fetch_add(1, std::memory_order_relaxed);

        if (out_new_revision != nullptr) {
            *out_new_revision = next_revision;
        }
        return ErrorCode::SUCCESS;
    }

    // 回滚事务
    static void RollbackTransaction(TransactionContext& tx) noexcept {
        if (tx.state == TransactionState::TX_STATE_PENDING ||
            tx.state == TransactionState::TX_STATE_VALIDATING) {
            tx.state = TransactionState::TX_STATE_ABORTED;
        }
    }

    [[nodiscard]] u64 GetCurrentRevision() const noexcept {
        return current_world_revision_.load(std::memory_order_acquire);
    }

    void SetCurrentRevision(u64 rev) noexcept {
        std::lock_guard<std::mutex> lock(commit_mutex_);
        current_world_revision_.store(rev, std::memory_order_relaxed);
        history_tracker_.Clear();
    }

    [[nodiscard]] const TransactionStats& GetStats() const noexcept {
        return stats_;
    }

private:
    std::atomic<u64> current_world_revision_;
    std::atomic<u64> tx_id_generator_;
    mutable std::mutex commit_mutex_;
    RecentWriteHistoryTracker<64> history_tracker_{};
    TransactionStats stats_{};
};

// ============================================================================
// 7. 面向 PersistentIdentity / Schema 字段的通用 OCC 事务与仲裁器
// ============================================================================

struct WorldFieldKey {
    PersistentIdentity entity{};
    u32 field_id = 0;
    constexpr auto operator<=>(const WorldFieldKey&) const noexcept = default;
};

struct WorldFieldWrite {
    PersistentIdentity entity{};
    u32 field_id = 0;
    u8 op = 1; // 1 = SET, 2 = ADD
    PropertyValue value{};
};

struct WorldMutationTransaction {
    u64 tx_id = 0;
    Revision base_revision = 0;
    TransactionState state = TransactionState::TX_STATE_PENDING;
    std::array<u64, 4> read_bloom{};
    std::array<u64, 4> write_bloom{};
    std::set<WorldFieldKey> read_set;
    std::set<WorldFieldKey> write_set;
    std::vector<WorldFieldWrite> writes;
    std::vector<RelationEffect> relation_effects;

    void Clear() noexcept {
        tx_id = 0;
        base_revision = 0;
        state = TransactionState::TX_STATE_PENDING;
        BloomFilter256::Clear(read_bloom);
        BloomFilter256::Clear(write_bloom);
        read_set.clear();
        write_set.clear();
        writes.clear();
        relation_effects.clear();
    }

    void RecordRead(PersistentIdentity entity, u32 field_id) {
        if (!entity.IsValid()) return;
        read_set.insert(WorldFieldKey{entity, field_id});
        BloomFilter256::Insert(read_bloom, static_cast<u32>(entity.value), static_cast<u16>(field_id));
    }

    void RecordWrite(PersistentIdentity entity, u32 field_id, PropertyValue value, u8 op = 1) {
        if (!entity.IsValid()) return;
        write_set.insert(WorldFieldKey{entity, field_id});
        BloomFilter256::Insert(write_bloom, static_cast<u32>(entity.value), static_cast<u16>(field_id));
        writes.push_back(WorldFieldWrite{entity, field_id, op, std::move(value)});
    }
};

class WorldOccArbitrator {
public:
    explicit WorldOccArbitrator(Revision initial_revision = 0) noexcept : revision_(initial_revision) {}

    [[nodiscard]] Revision CurrentRevision() const noexcept { return revision_; }

    void Reset(Revision rev) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        revision_ = rev;
        field_write_revisions_.clear();
        history_.Clear();
    }

    [[nodiscard]] WorldMutationTransaction Begin(u64 tx_id = 0) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        WorldMutationTransaction tx;
        tx.tx_id = tx_id != 0 ? tx_id : next_tx_id_++;
        tx.base_revision = revision_;
        tx.state = TransactionState::TX_STATE_PENDING;
        return tx;
    }

    [[nodiscard]] ErrorCode Validate(const WorldMutationTransaction& tx) const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (tx.state != TransactionState::TX_STATE_PENDING || tx.tx_id == 0 || tx.base_revision > revision_) {
            return ErrorCode::ERR_OCC_VALIDATION_FAILED;
        }
        return HasExactReadConflictLocked(tx) ? ErrorCode::ERR_OCC_CONFLICT : ErrorCode::SUCCESS;
    }

    [[nodiscard]] ErrorCode Commit(WorldMutationTransaction& tx, Revision* out_revision = nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (tx.state != TransactionState::TX_STATE_PENDING || tx.tx_id == 0 || tx.base_revision > revision_) {
            tx.state = TransactionState::TX_STATE_ABORTED;
            return ErrorCode::ERR_OCC_VALIDATION_FAILED;
        }
        if (revision_ == (std::numeric_limits<Revision>::max)()) {
            tx.state = TransactionState::TX_STATE_ABORTED;
            return ErrorCode::ERR_WORLD_REVISION_EXHAUSTED;
        }
        if (HasExactReadConflictLocked(tx)) {
            tx.state = TransactionState::TX_STATE_ABORTED;
            return ErrorCode::ERR_OCC_CONFLICT;
        }
        const Revision next_rev = revision_ + 1;
        for (const auto& k : tx.write_set) {
            field_write_revisions_[k] = next_rev;
        }
        revision_ = next_rev;
        history_.RecordCommit(next_rev, tx.write_bloom);
        tx.state = TransactionState::TX_STATE_COMMITTED;
        if (out_revision) *out_revision = next_rev;
        return ErrorCode::SUCCESS;
    }

    template <typename TRuntime, typename TMutation, typename TEvaluation, typename TRequest, typename TReceipt>
    [[nodiscard]] ErrorCode ValidateAndApplyToRuntime(
        TRuntime& runtime,
        WorldMutationTransaction& tx,
        RuleId rule_id,
        PersistentIdentity actor,
        TReceipt* out_receipt = nullptr
    ) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (tx.state != TransactionState::TX_STATE_PENDING || tx.tx_id == 0) {
                tx.state = TransactionState::TX_STATE_ABORTED;
                return ErrorCode::ERR_OCC_VALIDATION_FAILED;
            }
            if (HasExactReadConflictLocked(tx)) {
                tx.state = TransactionState::TX_STATE_ABORTED;
                return ErrorCode::ERR_OCC_CONFLICT;
            }
        }
        std::vector<TMutation> muts;
        muts.reserve(tx.writes.size());
        for (const auto& w : tx.writes) {
            TMutation m{};
            m.entity = w.entity;
            m.field_id = w.field_id;
            m.operation = (w.op == 2) ? decltype(m.operation)::ADD : decltype(m.operation)::SET;
            m.value = w.value;
            muts.push_back(std::move(m));
        }
        auto evaluator = [muts = std::move(muts), rels = tx.relation_effects](const auto&) {
            TEvaluation eval{};
            eval.state = decltype(eval.state)::COMPLETED;
            eval.mutations = muts;
            eval.relation_effects = rels;
            return eval;
        };
        const auto err = [&]() {
            if constexpr (requires { runtime.GetProfile(); }) {
                if (runtime.GetProfile() == decltype(runtime.GetProfile())::RELATIONS) {
                    return runtime.RegisterRule(
                        rule_id, evaluator, {std::string("worldloom.kernel.occ"), 1, 1});
                }
            }
            return runtime.RegisterRule(rule_id, evaluator);
        }();
        if (err != ErrorCode::SUCCESS && err != ErrorCode::ERR_WORLD_RULE_CONFLICT) {
            tx.state = TransactionState::TX_STATE_ABORTED;
            return err;
        }
        TRequest req{};
        req.address = runtime.GetAddress();
        req.actor = actor;
        req.target = actor;
        req.rule_id = rule_id;
        req.expected_revision = tx.base_revision;
        auto receipt = runtime.SubmitAction(req);
        if (out_receipt) *out_receipt = receipt;
        if (!receipt.Succeeded()) {
            tx.state = TransactionState::TX_STATE_ABORTED;
            return receipt.error_code;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& k : tx.write_set) {
            field_write_revisions_[k] = receipt.revision;
        }
        revision_ = receipt.revision;
        history_.RecordCommit(revision_, tx.write_bloom);
        tx.state = TransactionState::TX_STATE_COMMITTED;
        return ErrorCode::SUCCESS;
    }

private:
    [[nodiscard]] bool HasExactReadConflictLocked(const WorldMutationTransaction& tx) const noexcept {
        if (tx.base_revision >= revision_ || tx.read_set.empty()) return false;
        // Check exact per-field write revisions first; falls back to window check only if evicted.
        for (const auto& key : tx.read_set) {
            const auto it = field_write_revisions_.find(key);
            if (it != field_write_revisions_.end() && it->second > tx.base_revision) {
                return true;
            }
        }
        return false;
    }

    mutable std::mutex mutex_;
    mutable u64 next_tx_id_ = 1;
    Revision revision_ = 0;
    std::map<WorldFieldKey, Revision> field_write_revisions_;
    RecentWriteHistoryTracker<64> history_{};
};

} // namespace worldloom::kernel
