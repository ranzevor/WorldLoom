#pragma once

#include "worldloom/core/types.hpp"
#include "worldloom/core/handle.hpp"
#include "worldloom/core/math.hpp"
#include "worldloom/core/error_codes.hpp"
#include "worldloom/protocol/header.hpp"
#include "worldloom/protocol/crc32.hpp"
#include <array>
#include <span>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <atomic>
#include <limits>

namespace worldloom::external {

using namespace worldloom::core;
using namespace worldloom::protocol;

// ============================================================================
// 1. 协议枚举与常量定义 (Protocol Enums & Constants - LLD §1 & §3)
// ============================================================================

// 空间分片几何参数常量
inline constexpr f32 kShardSizeMeters = 1024.0f;  // 单分片空间跨度 1024m
inline constexpr f32 kGhostMarginMeters = 20.0f;   // 幽灵镜像带宽度 20m
inline constexpr u64 kHandoffTimeoutMs = 500ULL;  // 2PC 跨服漫游超时时间 500ms
inline constexpr f32 kSafetyBounceDistance = 1.0f;// 超时回退安全弹回距离 1.0m

// 2PC 两阶段提交协议信令阶段枚举 (TwoPCPhase - LLD §3.1)
enum class TwoPCPhase : u8 {
    PHASE_PREPARE_REQ = 0x01, // 第一阶段: 跨服漫游准备请求 (携带状态快照)
    PHASE_PREPARE_ACK = 0x02, // 第一阶段响应: 目标分片就绪确认 (Ready / Reject)
    PHASE_COMMIT      = 0x03, // 第二阶段: 源端停止权威写入后正式提交
    PHASE_ABORT       = 0x04, // 事务中止回滚: 仅在提交决定前恢复源端
    PHASE_COMMIT_ACK  = 0x05  // 目标已采用提交，源端可释放重发状态
};

// 2PC 响应状态码枚举
enum class TwoPCStatusCode : u8 {
    STATUS_SUCCESS           = 0x00, // 正常就绪或提交成功
    STATUS_ERR_TIMEOUT       = 0x01, // 目标分片超时未应答
    STATUS_ERR_DUPLICATE     = 0x02, // 目标分片已存在同 GUID 实体 (防重)
    STATUS_ERR_SCHEMA_FAIL   = 0x03, // 类版本 ClassRevision 校验不匹配
    STATUS_ERR_CRC_FAIL      = 0x04, // 状态快照数据 CRC 损坏
    STATUS_ERR_SHARD_REJECT  = 0x05  // 目标分片负载超限拒绝接收
};

// 实体权威所有权状态枚举
enum class EntityAuthorityState : u8 {
    AUTHORITATIVE_ACTIVE   = 0x01, // 本地权威主控 (允许写入与物理演化)
    MIGRATING_LOCKED       = 0x02, // 正在漫游锁定态 (冻结写入，等待 2PC 裁决)
    PREALLOCATED_READY     = 0x03, // 目标端预分配就绪态 (待 Commit 激活)
    GHOST_PROXY_READONLY   = 0x04, // 幽灵镜像只读代理 (仅用于感知与碰撞)
    DESTROYED_TOMBSTONE    = 0x05  // 已交接销毁墓碑态 (句柄归还空闲队列)
};

// ============================================================================
// 2. 紧凑协议数据结构定义 (2PC POD Data Structures - LLD §3.1)
// ============================================================================

#pragma pack(push, 1)

// 2PC 跨服漫游网络控制帧 (TwoPhaseCommitPacketPOD: 定长 64 Bytes, alignas(64))
struct alignas(64) TwoPhaseCommitPacketPOD {
    Spec26Header    spec26_header;       // Spec 26 20 字节标准帧头 (20B)
    u64             transaction_id{0};   // 2PC 全局事务唯一 ID (8B)
    u64             entity_global_guid{0};// 实体跨服全局唯一 64 位 GUID (8B)
    u16             source_shard_id{0};  // 源分片节点 ID (2B)
    u16             target_shard_id{0};  // 目标分片节点 ID (2B)
    TwoPCPhase      phase_type{TwoPCPhase::PHASE_PREPARE_REQ}; // 阶段枚举 (1B)
    TwoPCStatusCode status_code{TwoPCStatusCode::STATUS_SUCCESS}; // 状态响应码 (1B)
    u16             payload_len{0};      // 后续有效状态载荷长度 (2B)
    u64             wal_sequence_num{0}; // 源端最后提交的 WAL 日志序号 (8B)
    u8              reserved_padding[12]{0}; // 严格对齐填充至 64 字节 (12B)
};
static_assert(sizeof(TwoPhaseCommitPacketPOD) == 64, "TwoPhaseCommitPacketPOD must be exactly 64 bytes");
static_assert(alignof(TwoPhaseCommitPacketPOD) == 64, "TwoPhaseCommitPacketPOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<TwoPhaseCommitPacketPOD>, "TwoPhaseCommitPacketPOD must be POD");

// 实体全量迁移状态载荷 (EntityMigrationPayloadPOD: 156 Bytes)
struct EntityMigrationPayloadPOD {
    u32 class_revision_id{0};            // 不可变类版本 SHA-256 前 32 位标识 (4B)
    f32 spatial_pos[3]{0.0f, 0.0f, 0.0f};// 三维物理空间坐标 (12B)
    f32 linear_vel[3]{0.0f, 0.0f, 0.0f}; // 刚体三维线性速度 (12B)
    u8  local_delta_data[128]{0};        // LocalDelta 三层推导差分脏组件数据 (128B)
};
static_assert(sizeof(EntityMigrationPayloadPOD) == 156, "EntityMigrationPayloadPOD must be 156 bytes");
static_assert(TriviallyCopyablePOD<EntityMigrationPayloadPOD>, "EntityMigrationPayloadPOD must be POD");

// 幽灵镜像代理实体数据结构 (GhostProxyEntityPOD: 32 Bytes, alignas(32))
struct alignas(32) GhostProxyEntityPOD {
    u64 entity_global_guid{0};           // 全局 GUID (8B)
    u16 owner_shard_id{0};               // 当前所属的权威源分片 ID (2B)
    u16 reserved_flags{0};               // 标志位 (2B)
    f32 spatial_pos[3]{0.0f, 0.0f, 0.0f};// 镜像空间位置 (12B)
    u32 last_update_tick{0};             // 最后更新时钟 (4B)
    u32 local_proxy_handle_idx{0};       // 本地代理句柄索引 (4B)
};
static_assert(sizeof(GhostProxyEntityPOD) == 32, "GhostProxyEntityPOD must be exactly 32 bytes");
static_assert(alignof(GhostProxyEntityPOD) == 32, "GhostProxyEntityPOD must have 32-byte alignment");
static_assert(TriviallyCopyablePOD<GhostProxyEntityPOD>, "GhostProxyEntityPOD must be POD");

#pragma pack(pop)

// ============================================================================
// 3. 活跃漫游事务状态跟踪结构体 (Active Handoff Transaction)
// ============================================================================

struct ActiveHandoffTransaction {
    u64                    transaction_id{0};
    u64                    entity_global_guid{0};
    EntityHandle           local_handle{};
    u16                    source_shard_id{0};
    u16                    target_shard_id{0};
    u64                    start_time_ms{0};
    u64                    wal_sequence_num{0};
    TwoPCPhase             current_phase{TwoPCPhase::PHASE_PREPARE_REQ};
    EntityAuthorityState   local_state{EntityAuthorityState::AUTHORITATIVE_ACTIVE};
    EntityMigrationPayloadPOD saved_payload{};
    bool                   is_active{false};
};

// ============================================================================
// 4. 2PC 跨服漫游与幽灵镜像管理引擎 (Sharding2PCHandoffEngine - LLD §4)
// ============================================================================

template <size_t kMaxConcurrentHandoffs = 512, size_t kMaxGhostProxies = 4096>
class alignas(64) Sharding2PCHandoffEngine {
public:
    // 控制对象与迁移载荷共同参与校验。保持 64B/156B 布局，校验覆盖扩展
    // 要求通信两端一起升级；此进程内 POD 接口不替代传输层端序编码。
    [[nodiscard]] static u32 ComputePacketChecksum(
        const TwoPhaseCommitPacketPOD& packet,
        const EntityMigrationPayloadPOD* payload = nullptr
    ) noexcept {
        constexpr size_t body_size = sizeof(TwoPhaseCommitPacketPOD) - sizeof(Spec26Header);
        std::array<u8, body_size + sizeof(EntityMigrationPayloadPOD)> bytes{};
        std::memcpy(bytes.data(), reinterpret_cast<const u8*>(&packet) + sizeof(Spec26Header), body_size);
        if (payload != nullptr) std::memcpy(bytes.data() + body_size, payload, sizeof(*payload));
        return Spec26CRC32::ComputePacketCRC32(packet.spec26_header,
            std::span<const u8>(bytes.data(), body_size + (payload ? sizeof(*payload) : 0)));
    }

    explicit Sharding2PCHandoffEngine(u16 local_shard_id, f32 border_x_min = 0.0f, f32 border_x_max = 1024.0f) noexcept
        : local_shard_id_(local_shard_id),
          border_x_min_(border_x_min),
          border_x_max_(border_x_max),
          active_tx_count_(0),
          ghost_proxy_count_(0),
          next_tx_id_(1000ULL) {
        for (auto& tx : active_transactions_) tx = ActiveHandoffTransaction{};
        for (auto& tx : incoming_transactions_) tx = ActiveHandoffTransaction{};
        for (auto& g : ghost_proxies_) g = GhostProxyEntityPOD{};
    }

    // ------------------------------------------------------------------------
    // 幽灵镜像带判定与只读镜像投影 (LLD §1)
    // ------------------------------------------------------------------------

    // 检查实体是否进入 20m 幽灵镜像带
    [[nodiscard]] inline bool IsInGhostMargin(f32 pos_x, u16& out_neighbor_shard) const noexcept {
        if (!std::isfinite(pos_x)) return false;
        if (local_shard_id_ != std::numeric_limits<u16>::max() &&
            pos_x >= (border_x_max_ - kGhostMarginMeters) && pos_x <= border_x_max_) {
            out_neighbor_shard = static_cast<u16>(local_shard_id_ + 1);
            return true;
        }
        if (local_shard_id_ > 0 && pos_x >= border_x_min_ && pos_x <= (border_x_min_ + kGhostMarginMeters)) {
            out_neighbor_shard = static_cast<u16>(local_shard_id_ - 1);
            return true;
        }
        return false;
    }

    // 检查实体是否已越过物理边界，触发 2PC 跨服漫游
    [[nodiscard]] inline bool HasCrossedBorder(f32 pos_x, u16& out_target_shard) const noexcept {
        if (!std::isfinite(pos_x)) return false;
        if (pos_x > border_x_max_ && local_shard_id_ != std::numeric_limits<u16>::max()) {
            out_target_shard = static_cast<u16>(local_shard_id_ + 1);
            return true;
        }
        if (pos_x < border_x_min_ && local_shard_id_ > 0) {
            out_target_shard = static_cast<u16>(local_shard_id_ - 1);
            return true;
        }
        return false;
    }

    // ------------------------------------------------------------------------
    // 源分片端 2PC 跨服发起与流转 (Source Shard 2PC Pipeline - LLD §2)
    // ------------------------------------------------------------------------

    // 发起第一阶段并记录锁定状态；实体写权限由宿主执行，实例需串行调用。
    [[nodiscard]] bool InitiateHandoff(
        EntityHandle entity_handle,
        u64 entity_global_guid,
        u16 target_shard_id,
        const EntityMigrationPayloadPOD& payload,
        u64 current_time_ms,
        u64 wal_seq,
        TwoPhaseCommitPacketPOD& out_packet
    ) noexcept {
        if (active_tx_count_ >= kMaxConcurrentHandoffs || !entity_handle.IsValid() ||
            entity_global_guid == 0 || target_shard_id == local_shard_id_ || !ValidPayload(payload) ||
            next_tx_id_ == std::numeric_limits<u64>::max()) {
            return false; // 并发事务满溢
        }
        for (const auto& existing : active_transactions_) {
            if (existing.is_active && (existing.entity_global_guid == entity_global_guid ||
                existing.local_handle == entity_handle)) return false;
        }
        size_t slot = FindFreeTxSlot();
        if (slot >= kMaxConcurrentHandoffs) return false;
        const u64 tx_id = next_tx_id_++;

        auto& tx = active_transactions_[slot];
        tx.transaction_id = tx_id;
        tx.entity_global_guid = entity_global_guid;
        tx.local_handle = entity_handle;
        tx.source_shard_id = local_shard_id_;
        tx.target_shard_id = target_shard_id;
        tx.start_time_ms = current_time_ms;
        tx.wal_sequence_num = wal_seq;
        tx.current_phase = TwoPCPhase::PHASE_PREPARE_REQ;
        tx.local_state = EntityAuthorityState::MIGRATING_LOCKED; // 锁定本地写权限
        tx.saved_payload = payload;
        tx.is_active = true;
        active_tx_count_++;

        // 封装 2PC_PREPARE_REQ 数据包
        out_packet = TwoPhaseCommitPacketPOD{};
        out_packet.spec26_header.magic = kSpec26Magic;
        out_packet.spec26_header.version = kSpec26Version;
        out_packet.spec26_header.pdu_type = static_cast<u16>(PduType::PDU_SHARD_HANDOFF_PREPARE);
        out_packet.spec26_header.sequence_id = static_cast<u32>(tx_id & 0xFFFFFFFFu);
        out_packet.spec26_header.payload_len = sizeof(TwoPhaseCommitPacketPOD) - sizeof(Spec26Header) + sizeof(EntityMigrationPayloadPOD);
        
        out_packet.transaction_id = tx_id;
        out_packet.entity_global_guid = entity_global_guid;
        out_packet.source_shard_id = local_shard_id_;
        out_packet.target_shard_id = target_shard_id;
        out_packet.phase_type = TwoPCPhase::PHASE_PREPARE_REQ;
        out_packet.status_code = TwoPCStatusCode::STATUS_SUCCESS;
        out_packet.payload_len = sizeof(EntityMigrationPayloadPOD);
        out_packet.wal_sequence_num = wal_seq;

        // 计算 CRC32 校验
        out_packet.spec26_header.checksum = ComputePacketChecksum(out_packet, &payload);

        return true;
    }

    // 源端收到目标端 2PC_PREPARE_ACK 响应
    [[nodiscard]] bool HandlePrepareAck(
        const TwoPhaseCommitPacketPOD& ack_packet,
        TwoPhaseCommitPacketPOD& out_commit_or_abort_packet,
        bool& out_is_committed
    ) noexcept {
        auto* tx = FindActiveTx(ack_packet.transaction_id);
        if (tx == nullptr || !ValidControl(ack_packet, TwoPCPhase::PHASE_PREPARE_ACK,
                PduType::PDU_SHARD_HANDOFF_PREPARE_ACK) || !Matches(*tx, ack_packet) ||
            static_cast<u8>(ack_packet.status_code) > static_cast<u8>(TwoPCStatusCode::STATUS_ERR_SHARD_REJECT)) {
            return false;
        }
        if (tx->current_phase == TwoPCPhase::PHASE_COMMIT) {
            // 提交决定不可被迟到拒绝撤销；重复就绪确认只重发相同提交。
            if (ack_packet.status_code != TwoPCStatusCode::STATUS_SUCCESS) return false;
            out_commit_or_abort_packet = CreateControlPacket(*tx, TwoPCPhase::PHASE_COMMIT,
                TwoPCStatusCode::STATUS_SUCCESS);
            out_is_committed = true;
            return true;
        }
        if (tx->current_phase != TwoPCPhase::PHASE_PREPARE_REQ) return false;
        if (ack_packet.status_code == TwoPCStatusCode::STATUS_SUCCESS) {
            tx->current_phase = TwoPCPhase::PHASE_COMMIT;
            tx->local_state = EntityAuthorityState::DESTROYED_TOMBSTONE; // 宿主按提交决定停止源权威写入
            out_commit_or_abort_packet = CreateControlPacket(*tx, TwoPCPhase::PHASE_COMMIT,
                TwoPCStatusCode::STATUS_SUCCESS);
            out_is_committed = true;
            return true;
        }

        // 目标端拒绝: 触发 ABORT
        tx->current_phase = TwoPCPhase::PHASE_ABORT;
        tx->local_state = EntityAuthorityState::AUTHORITATIVE_ACTIVE; // 解除写锁定
        
        out_commit_or_abort_packet = CreateControlPacket(*tx, TwoPCPhase::PHASE_ABORT, ack_packet.status_code);
        out_is_committed = false;
        tx->is_active = false;
        active_tx_count_--;
        return true;
    }

    // 返回不可撤销的提交决定，调用方负责重发调度；输出不足时不丢状态。
    [[nodiscard]] bool RetransmitCommit(u64 transaction_id, TwoPhaseCommitPacketPOD& out_packet) const noexcept {
        for (const auto& tx : active_transactions_) {
            if (tx.is_active && tx.transaction_id == transaction_id && tx.current_phase == TwoPCPhase::PHASE_COMMIT) {
                out_packet = CreateControlPacket(tx, TwoPCPhase::PHASE_COMMIT, TwoPCStatusCode::STATUS_SUCCESS);
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool HandleCommitAck(const TwoPhaseCommitPacketPOD& packet) noexcept {
        auto* tx = FindActiveTx(packet.transaction_id);
        if (tx == nullptr || tx->current_phase != TwoPCPhase::PHASE_COMMIT ||
            !ValidControl(packet, TwoPCPhase::PHASE_COMMIT_ACK, PduType::PDU_SHARD_HANDOFF_COMMIT) ||
            packet.status_code != TwoPCStatusCode::STATUS_SUCCESS || !Matches(*tx, packet)) return false;
        tx->is_active = false;
        --active_tx_count_;
        return true;
    }

    // ------------------------------------------------------------------------
    // 目标分片端 2PC 接收与权威激活 (Target Shard 2PC Pipeline)
    // ------------------------------------------------------------------------

    // 保留完整入站载荷和准备状态；实体注册/类版本存在性由后续宿主契约校验。
    [[nodiscard]] bool ReceivePrepareRequest(
        const TwoPhaseCommitPacketPOD& req_packet,
        const EntityMigrationPayloadPOD& payload,
        TwoPhaseCommitPacketPOD& out_ack_packet
    ) noexcept {
        if (req_packet.target_shard_id != local_shard_id_ || req_packet.source_shard_id == local_shard_id_ ||
            req_packet.transaction_id == 0 || req_packet.entity_global_guid == 0) return false;
        ActiveHandoffTransaction candidate{};
        candidate.transaction_id = req_packet.transaction_id;
        candidate.entity_global_guid = req_packet.entity_global_guid;
        candidate.source_shard_id = req_packet.source_shard_id;
        candidate.target_shard_id = local_shard_id_;
        candidate.wal_sequence_num = req_packet.wal_sequence_num;
        candidate.saved_payload = payload;
        const auto reject = [&](TwoPCStatusCode reason) {
            out_ack_packet = CreateControlPacket(candidate, TwoPCPhase::PHASE_PREPARE_ACK, reason);
            return false;
        };
        if (!ValidPacket(req_packet, TwoPCPhase::PHASE_PREPARE_REQ, PduType::PDU_SHARD_HANDOFF_PREPARE, &payload) ||
            req_packet.status_code != TwoPCStatusCode::STATUS_SUCCESS) return reject(TwoPCStatusCode::STATUS_ERR_CRC_FAIL);
        if (!ValidPayload(payload)) return reject(TwoPCStatusCode::STATUS_ERR_SCHEMA_FAIL);

        if (const auto* existing = FindIncomingTx(req_packet.source_shard_id, req_packet.transaction_id)) {
            if (!Matches(*existing, req_packet) || existing->current_phase == TwoPCPhase::PHASE_ABORT ||
                std::memcmp(&existing->saved_payload, &payload, sizeof(payload)) != 0) {
                return reject(TwoPCStatusCode::STATUS_ERR_DUPLICATE);
            }
            out_ack_packet = CreateControlPacket(*existing, TwoPCPhase::PHASE_PREPARE_ACK, TwoPCStatusCode::STATUS_SUCCESS);
            return true;
        }
        for (const auto& existing : incoming_transactions_) {
            if (existing.entity_global_guid == req_packet.entity_global_guid &&
                (existing.is_active || existing.local_state == EntityAuthorityState::AUTHORITATIVE_ACTIVE)) {
                return reject(TwoPCStatusCode::STATUS_ERR_DUPLICATE);
            }
        }
        for (const auto& existing : active_transactions_) {
            if (existing.is_active && existing.entity_global_guid == req_packet.entity_global_guid &&
                existing.local_state != EntityAuthorityState::DESTROYED_TOMBSTONE) {
                return reject(TwoPCStatusCode::STATUS_ERR_DUPLICATE);
            }
        }
        size_t slot = kMaxConcurrentHandoffs;
        for (size_t i = 0; i < kMaxConcurrentHandoffs; ++i) {
            if (incoming_transactions_[i].transaction_id == 0) { slot = i; break; }
        }
        if (slot == kMaxConcurrentHandoffs || active_tx_count_ >= kMaxConcurrentHandoffs) {
            return reject(TwoPCStatusCode::STATUS_ERR_SHARD_REJECT);
        }
        candidate.current_phase = TwoPCPhase::PHASE_PREPARE_REQ;
        candidate.local_state = EntityAuthorityState::PREALLOCATED_READY;
        candidate.is_active = true;
        incoming_transactions_[slot] = candidate;
        ++active_tx_count_;
        // 幽灵保持只读，只有真正提交后才移除；拒绝准备不得破坏镜像。
        out_ack_packet = CreateControlPacket(candidate, TwoPCPhase::PHASE_PREPARE_ACK, TwoPCStatusCode::STATUS_SUCCESS);
        return true;
    }

    // 目标端接收 2PC_COMMIT 正式激活实体为权威主控
    [[nodiscard]] bool ReceiveCommit(
        const TwoPhaseCommitPacketPOD& commit_packet,
        EntityAuthorityState& out_final_state
    ) noexcept {
        TwoPhaseCommitPacketPOD ack{};
        return ReceiveCommit(commit_packet, out_final_state, ack);
    }

    [[nodiscard]] bool ReceiveCommit(
        const TwoPhaseCommitPacketPOD& commit_packet,
        EntityAuthorityState& out_final_state,
        TwoPhaseCommitPacketPOD& out_ack_packet
    ) noexcept {
        auto* tx = FindIncomingTx(commit_packet.source_shard_id, commit_packet.transaction_id);
        if (tx == nullptr || !ValidControl(commit_packet, TwoPCPhase::PHASE_COMMIT, PduType::PDU_SHARD_HANDOFF_COMMIT) ||
            commit_packet.status_code != TwoPCStatusCode::STATUS_SUCCESS || !Matches(*tx, commit_packet) ||
            tx->current_phase == TwoPCPhase::PHASE_ABORT) return false;
        if (tx->is_active) {
            tx->is_active = false;
            tx->current_phase = TwoPCPhase::PHASE_COMMIT;
            tx->local_state = EntityAuthorityState::AUTHORITATIVE_ACTIVE;
            --active_tx_count_;
            static_cast<void>(RemoveGhostProxy(tx->entity_global_guid));
        }
        out_final_state = EntityAuthorityState::AUTHORITATIVE_ACTIVE;
        out_ack_packet = CreateControlPacket(*tx, TwoPCPhase::PHASE_COMMIT_ACK, TwoPCStatusCode::STATUS_SUCCESS);
        return true;
    }

    [[nodiscard]] bool ReceiveAbort(const TwoPhaseCommitPacketPOD& packet) noexcept {
        auto* tx = FindIncomingTx(packet.source_shard_id, packet.transaction_id);
        if (tx == nullptr || !ValidControl(packet, TwoPCPhase::PHASE_ABORT, PduType::PDU_SHARD_HANDOFF_ABORT) ||
            !Matches(*tx, packet) || tx->current_phase == TwoPCPhase::PHASE_COMMIT ||
            packet.status_code == TwoPCStatusCode::STATUS_SUCCESS ||
            static_cast<u8>(packet.status_code) > static_cast<u8>(TwoPCStatusCode::STATUS_ERR_SHARD_REJECT)) return false;
        if (tx->is_active) {
            tx->is_active = false;
            tx->current_phase = TwoPCPhase::PHASE_ABORT;
            tx->local_state = EntityAuthorityState::DESTROYED_TOMBSTONE;
            --active_tx_count_;
        }
        return true;
    }

    [[nodiscard]] const EntityMigrationPayloadPOD* GetIncomingPayload(u16 source_shard, u64 transaction_id) const noexcept {
        const auto* tx = FindIncomingTx(source_shard, transaction_id);
        return tx && tx->current_phase != TwoPCPhase::PHASE_ABORT ? &tx->saved_payload : nullptr;
    }

    // ------------------------------------------------------------------------
    // 500ms 超时回滚与自愈算子 (LLD §4 & §5)
    // ------------------------------------------------------------------------

    // 仅未决定提交的源端可超时回滚；容量不足保留事务供下一次交付。
    size_t TickTimeoutCheck(
        u64 current_time_ms,
        std::span<TwoPhaseCommitPacketPOD> out_abort_packets_buffer,
        std::span<EntityHandle> out_bounced_handles_buffer
    ) noexcept {
        size_t aborted_count = 0;
        for (size_t i = 0; i < kMaxConcurrentHandoffs; ++i) {
            auto& tx = active_transactions_[i];
            if (tx.is_active && tx.current_phase == TwoPCPhase::PHASE_PREPARE_REQ &&
                current_time_ms >= tx.start_time_ms && current_time_ms - tx.start_time_ms >= kHandoffTimeoutMs) {
                if (aborted_count >= out_abort_packets_buffer.size() ||
                    aborted_count >= out_bounced_handles_buffer.size()) break;
                // 1. 产生 2PC_ABORT 数据包
                if (aborted_count < out_abort_packets_buffer.size()) {
                    out_abort_packets_buffer[aborted_count] = CreateControlPacket(tx, TwoPCPhase::PHASE_ABORT,
                        TwoPCStatusCode::STATUS_ERR_TIMEOUT);
                }

                // 2. 解冻本地实体写权限 (恢复权威控制)
                tx.local_state = EntityAuthorityState::AUTHORITATIVE_ACTIVE;
                tx.current_phase = TwoPCPhase::PHASE_ABORT;

                // 3. 记录需要反向弹回的实体句柄
                if (aborted_count < out_bounced_handles_buffer.size()) {
                    out_bounced_handles_buffer[aborted_count] = tx.local_handle;
                }

                // 4. 释放事务
                tx.is_active = false;
                active_tx_count_--;
                aborted_count++;
            }
        }
        return aborted_count;
    }

    // ------------------------------------------------------------------------
    // 幽灵镜像代理管理 (Ghost Proxy Management - LLD §1.1)
    // ------------------------------------------------------------------------

    [[nodiscard]] bool UpsertGhostProxy(
        u64 entity_global_guid,
        u16 owner_shard_id,
        const f32 pos[3],
        u32 current_tick,
        u32 local_proxy_idx
    ) noexcept {
        if (entity_global_guid == 0 || pos == nullptr || !std::isfinite(pos[0]) ||
            !std::isfinite(pos[1]) || !std::isfinite(pos[2])) return false;
        auto* existing = FindGhostProxy(entity_global_guid);
        if (existing != nullptr) {
            if (current_tick < existing->last_update_tick) return false;
            existing->owner_shard_id = owner_shard_id;
            existing->local_proxy_handle_idx = local_proxy_idx;
            existing->spatial_pos[0] = pos[0];
            existing->spatial_pos[1] = pos[1];
            existing->spatial_pos[2] = pos[2];
            existing->last_update_tick = current_tick;
            return true;
        }

        if (ghost_proxy_count_ >= kMaxGhostProxies) return false;

        for (size_t i = 0; i < kMaxGhostProxies; ++i) {
            if (ghost_proxies_[i].entity_global_guid == 0) {
                ghost_proxies_[i].entity_global_guid = entity_global_guid;
                ghost_proxies_[i].owner_shard_id = owner_shard_id;
                ghost_proxies_[i].spatial_pos[0] = pos[0];
                ghost_proxies_[i].spatial_pos[1] = pos[1];
                ghost_proxies_[i].spatial_pos[2] = pos[2];
                ghost_proxies_[i].last_update_tick = current_tick;
                ghost_proxies_[i].local_proxy_handle_idx = local_proxy_idx;
                ghost_proxy_count_++;
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool RemoveGhostProxy(u64 entity_global_guid) noexcept {
        if (entity_global_guid == 0) return false;
        for (size_t i = 0; i < kMaxGhostProxies; ++i) {
            if (ghost_proxies_[i].entity_global_guid == entity_global_guid) {
                ghost_proxies_[i] = GhostProxyEntityPOD{};
                ghost_proxy_count_--;
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] const GhostProxyEntityPOD* FindGhostProxy(u64 entity_global_guid) const noexcept {
        if (entity_global_guid == 0) return nullptr;
        for (size_t i = 0; i < kMaxGhostProxies; ++i) {
            if (ghost_proxies_[i].entity_global_guid == entity_global_guid) {
                return &ghost_proxies_[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] GhostProxyEntityPOD* FindGhostProxy(u64 entity_global_guid) noexcept {
        if (entity_global_guid == 0) return nullptr;
        for (size_t i = 0; i < kMaxGhostProxies; ++i) {
            if (ghost_proxies_[i].entity_global_guid == entity_global_guid) {
                return &ghost_proxies_[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] size_t GetActiveTxCount() const noexcept { return active_tx_count_; }
    [[nodiscard]] size_t GetGhostProxyCount() const noexcept { return ghost_proxy_count_; }

private:
    [[nodiscard]] static bool ValidPayload(const EntityMigrationPayloadPOD& payload) noexcept {
        if (payload.class_revision_id == 0) return false;
        for (size_t axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(payload.spatial_pos[axis]) || !std::isfinite(payload.linear_vel[axis])) return false;
        }
        return true;
    }

    [[nodiscard]] static bool ValidPacket(const TwoPhaseCommitPacketPOD& packet, TwoPCPhase phase,
        PduType type, const EntityMigrationPayloadPOD* payload = nullptr) noexcept {
        const size_t payload_size = payload ? sizeof(*payload) : 0;
        return packet.transaction_id != 0 && packet.entity_global_guid != 0 &&
            packet.source_shard_id != packet.target_shard_id && packet.phase_type == phase &&
            packet.spec26_header.magic == kSpec26Magic && packet.spec26_header.version == kSpec26Version &&
            packet.spec26_header.pdu_type == static_cast<u16>(type) &&
            packet.spec26_header.sequence_id == static_cast<u32>(packet.transaction_id) &&
            packet.payload_len == payload_size && packet.spec26_header.payload_len ==
                sizeof(TwoPhaseCommitPacketPOD) - sizeof(Spec26Header) + payload_size &&
            std::all_of(std::begin(packet.reserved_padding), std::end(packet.reserved_padding),
                [](u8 value) { return value == 0; }) &&
            packet.spec26_header.checksum == ComputePacketChecksum(packet, payload);
    }

    [[nodiscard]] static bool ValidControl(const TwoPhaseCommitPacketPOD& packet, TwoPCPhase phase, PduType type) noexcept {
        return ValidPacket(packet, phase, type);
    }

    [[nodiscard]] static bool Matches(const ActiveHandoffTransaction& tx, const TwoPhaseCommitPacketPOD& packet) noexcept {
        return tx.transaction_id == packet.transaction_id && tx.entity_global_guid == packet.entity_global_guid &&
            tx.source_shard_id == packet.source_shard_id && tx.target_shard_id == packet.target_shard_id &&
            tx.wal_sequence_num == packet.wal_sequence_num;
    }

    [[nodiscard]] ActiveHandoffTransaction* FindIncomingTx(u16 source_shard, u64 transaction_id) noexcept {
        for (auto& tx : incoming_transactions_) {
            if (tx.transaction_id != 0 && tx.transaction_id == transaction_id && tx.source_shard_id == source_shard) return &tx;
        }
        return nullptr;
    }

    [[nodiscard]] const ActiveHandoffTransaction* FindIncomingTx(u16 source_shard, u64 transaction_id) const noexcept {
        for (const auto& tx : incoming_transactions_) {
            if (tx.transaction_id != 0 && tx.transaction_id == transaction_id && tx.source_shard_id == source_shard) return &tx;
        }
        return nullptr;
    }

    [[nodiscard]] size_t FindFreeTxSlot() const noexcept {
        for (size_t i = 0; i < kMaxConcurrentHandoffs; ++i) {
            if (!active_transactions_[i].is_active) return i;
        }
        return kMaxConcurrentHandoffs;
    }

    [[nodiscard]] ActiveHandoffTransaction* FindActiveTx(u64 tx_id) noexcept {
        for (size_t i = 0; i < kMaxConcurrentHandoffs; ++i) {
            if (active_transactions_[i].is_active && active_transactions_[i].transaction_id == tx_id) {
                return &active_transactions_[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] static TwoPhaseCommitPacketPOD CreateControlPacket(
        const ActiveHandoffTransaction& tx, TwoPCPhase phase, TwoPCStatusCode reason
    ) noexcept {
        TwoPhaseCommitPacketPOD packet{};
        packet.spec26_header.magic = kSpec26Magic;
        packet.spec26_header.version = kSpec26Version;
        const PduType type = phase == TwoPCPhase::PHASE_PREPARE_ACK ? PduType::PDU_SHARD_HANDOFF_PREPARE_ACK :
            phase == TwoPCPhase::PHASE_ABORT ? PduType::PDU_SHARD_HANDOFF_ABORT : PduType::PDU_SHARD_HANDOFF_COMMIT;
        packet.spec26_header.pdu_type = static_cast<u16>(type);
        packet.spec26_header.sequence_id = static_cast<u32>(tx.transaction_id);
        packet.spec26_header.payload_len = sizeof(TwoPhaseCommitPacketPOD) - sizeof(Spec26Header);
        
        packet.transaction_id = tx.transaction_id;
        packet.entity_global_guid = tx.entity_global_guid;
        packet.source_shard_id = tx.source_shard_id;
        packet.target_shard_id = tx.target_shard_id;
        packet.wal_sequence_num = tx.wal_sequence_num;
        packet.phase_type = phase;
        packet.status_code = reason;

        packet.spec26_header.checksum = ComputePacketChecksum(packet);
        return packet;
    }

    u16 local_shard_id_;
    f32 border_x_min_;
    f32 border_x_max_;
    size_t active_tx_count_;
    size_t ghost_proxy_count_;
    u64 next_tx_id_;

    std::array<ActiveHandoffTransaction, kMaxConcurrentHandoffs> active_transactions_;
    // 入站完成/中止记录不自动淘汰，防止重放重新激活；满额显式拒绝。
    // 与真实权威实体注册表、持久化交接日志的整合须由宿主另行集成。
    std::array<ActiveHandoffTransaction, kMaxConcurrentHandoffs> incoming_transactions_;
    std::array<GhostProxyEntityPOD, kMaxGhostProxies> ghost_proxies_;
};

} // namespace worldloom::external
