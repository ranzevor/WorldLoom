#pragma once

#include "worldloom/core/types.hpp"
#include "worldloom/core/error_codes.hpp"
#include "worldloom/kernel/class_revision.hpp" // For worldloom::kernel::SHA256
#include "worldloom/protocol/crc32.hpp"        // For Spec26CRC32 calculation
#include <span>
#include <array>
#include <vector>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <limits>

namespace worldloom::qa {

#pragma pack(push, 1)
struct alignas(64) ReplayFrameSnapshotPOD {
    core::u64 current_tick;               // 世界 Tick 序号 (8B)
    std::array<core::u8, 32> merkle_root_hash; // 全局状态 Merkle 树根 SHA-256 哈希 (32B)
    core::u32 active_entities_count;      // 活跃实体总数 (4B)
    core::u32 patch_count;                // 单帧生成的原子补丁总数 (4B)
    core::u32 crc32_checksum;             // 快照内存校验码 (4B)
    core::u16 flags;                      // 标志位 (2B)
    std::array<core::u8, 10> reserved_padding; // 严格填充补齐至 64 字节 (10B)
};
static_assert(sizeof(ReplayFrameSnapshotPOD) == 64, "ReplayFrameSnapshotPOD must be exactly 64 bytes");
static_assert(alignof(ReplayFrameSnapshotPOD) == 64, "ReplayFrameSnapshotPOD must have 64-byte alignment");

struct alignas(64) DivergenceReportPOD {
    core::u64 divergence_tick;            // 分歧产生的首个 Tick (8B)
    core::u32 entity_idx;                 // 发生分歧的目标实体索引 (4B)
    core::u16 component_type_id;          // 目标组件 ID (2B)
    core::u16 field_offset;               // 目标字段偏移 (2B)
    core::u64 expected_raw_bits;          // 录制端期望的原始二进制比特 (8B)
    core::u64 actual_raw_bits;            // 重放端实际计算的二进制比特 (8B)
    core::u8  divergence_type;            // 分歧类型 (1: POS, 2: VEL, 3: HEALTH, 4: EVENT) (1B)
    std::array<core::u8, 31> reserved_padding; // 严格填充补齐至 64 字节 (31B)
};
static_assert(sizeof(DivergenceReportPOD) == 64, "DivergenceReportPOD must be exactly 64 bytes");
static_assert(alignof(DivergenceReportPOD) == 64, "DivergenceReportPOD must have 64-byte alignment");

struct alignas(32) SimulatedEntityStatePOD {
    core::u32 entity_idx;                 // 实体索引 (4B)
    float     pos_x, pos_y, pos_z;        // 位置坐标 (12B)
    float     vel_x, vel_y, vel_z;        // 速度矢量 (12B)
    float     health;                     // 生命值 (4B)
    // Total = 32 Bytes
};
static_assert(sizeof(SimulatedEntityStatePOD) == 32, "SimulatedEntityStatePOD must be 32 bytes");
static_assert(alignof(SimulatedEntityStatePOD) == 32, "SimulatedEntityStatePOD must be 32-byte aligned");
#pragma pack(pop)

struct StateSnapshot {
    core::u64 tick = 0;
    std::vector<SimulatedEntityStatePOD> entities;
    core::u32 patch_count = 0;
    core::u16 flags = 0;
};

class DeterministicReplayHarness {
public:
    DeterministicReplayHarness() noexcept : diverged_(false) {}

    // 二叉树按原有奇数节点复制规则折叠；固定层栈使 noexcept 路径不分配。
    [[nodiscard]] static std::array<core::u8, 32> ComputeStateMerkleRoot(const StateSnapshot& snap) noexcept {
        if (snap.entities.empty()) return kernel::SHA256::Hash("WORLDLOOM_EMPTY_STATE_MERKLE_ROOT").bytes;
        using Hash = std::array<core::u8, 32>;
        constexpr core::usize depth = std::numeric_limits<core::usize>::digits;
        std::array<Hash, depth> peaks{};
        std::array<bool, depth> occupied{};
        const auto combine = [](const Hash& left, const Hash& right) noexcept {
            std::array<core::u8, 64> bytes{};
            std::memcpy(bytes.data(), left.data(), 32);
            std::memcpy(bytes.data() + 32, right.data(), 32);
            return kernel::SHA256::Hash(bytes).bytes;
        };
        for (const auto& entity : snap.entities) {
            auto node = kernel::SHA256::Hash(std::span<const core::u8>(
                reinterpret_cast<const core::u8*>(&entity), sizeof(entity))).bytes;
            core::usize level = 0;
            while (occupied[level]) {
                node = combine(peaks[level], node);
                occupied[level] = false;
                ++level;
            }
            peaks[level] = node;
            occupied[level] = true;
        }
        Hash result{};
        core::usize height = 0;
        bool present = false;
        for (core::usize level = 0; level < depth; ++level) {
            if (!occupied[level]) continue;
            if (!present) { result = peaks[level]; height = level; present = true; continue; }
            while (height < level) { result = combine(result, result); ++height; }
            result = combine(peaks[level], result);
            ++height;
        }
        return result;
    }

    // 生成当前帧的重放快照描述符
    [[nodiscard]] static ReplayFrameSnapshotPOD RecordSnapshot(core::u64 tick, const StateSnapshot& snap) noexcept {
        ReplayFrameSnapshotPOD pod{};
        pod.current_tick = tick;
        pod.merkle_root_hash = ComputeStateMerkleRoot(snap);
        pod.active_entities_count = static_cast<core::u32>(snap.entities.size());
        pod.patch_count = snap.patch_count;
        pod.flags = snap.flags;

        // 计算快照校验码
        pod.crc32_checksum = protocol::Spec26CRC32::Compute(
            std::span<const core::u8>(reinterpret_cast<const core::u8*>(&pod), 48)
        );

        return pod;
    }

    // 单帧验证先核记录校验码、三方帧号和语义元数据，再比对实体树根。
    [[nodiscard]] bool VerifyFrameTick(
        core::u64 tick,
        const StateSnapshot& live_state,
        const ReplayFrameSnapshotPOD& recorded_snapshot,
        DivergenceReportPOD& out_divergence
    ) noexcept {
        out_divergence = {};
        const auto reject = [&](core::u16 offset, core::u64 expected, core::u64 actual) noexcept {
            out_divergence.divergence_tick = tick;
            out_divergence.entity_idx = 0xFFFFFFFFu;
            out_divergence.field_offset = offset;
            out_divergence.expected_raw_bits = expected;
            out_divergence.actual_raw_bits = actual;
            out_divergence.divergence_type = 4;
            diverged_ = true;
            return false;
        };
        const auto crc = protocol::Spec26CRC32::Compute(std::span<const core::u8>(
            reinterpret_cast<const core::u8*>(&recorded_snapshot), 48));
        if (crc != recorded_snapshot.crc32_checksum) return reject(48, recorded_snapshot.crc32_checksum, crc);
        if (recorded_snapshot.current_tick != tick) return reject(0, recorded_snapshot.current_tick, tick);
        if (live_state.tick != tick) return reject(0, tick, live_state.tick);
        if (live_state.patch_count != recorded_snapshot.patch_count)
            return reject(44, recorded_snapshot.patch_count, live_state.patch_count);
        if (live_state.flags != recorded_snapshot.flags) return reject(52, recorded_snapshot.flags, live_state.flags);

        // 1. 验证实体总数
        if (live_state.entities.size() != recorded_snapshot.active_entities_count) {
            out_divergence.divergence_tick = tick;
            out_divergence.divergence_type = 4; // EVENT / ENTITY_COUNT
            out_divergence.entity_idx = 0xFFFFFFFFu;
            out_divergence.expected_raw_bits = recorded_snapshot.active_entities_count;
            out_divergence.actual_raw_bits = live_state.entities.size();
            diverged_ = true;
            return false;
        }

        // 2. 计算当前实时状态的 Merkle 根哈希
        std::array<core::u8, 32> current_merkle = ComputeStateMerkleRoot(live_state);

        // 3. 比特级完全一致性校验
        if (std::memcmp(current_merkle.data(), recorded_snapshot.merkle_root_hash.data(), 32) != 0) {
            out_divergence.divergence_tick = tick;
            out_divergence.divergence_type = 1; // 状态分歧
            out_divergence.entity_idx = 0xFFFFFFFFu;
            diverged_ = true;
            return false;
        }

        return true;
    }

    // 细粒度实体分歧定位算子 (逐字段精确定位首个分歧字段、组件及比特差异)
    [[nodiscard]] static bool LocateFirstDivergence(
        core::u64 tick,
        const StateSnapshot& live_state,
        const StateSnapshot& expected_state,
        DivergenceReportPOD& out_report
    ) noexcept {
        if (live_state.entities.size() != expected_state.entities.size()) {
            out_report.divergence_tick = tick;
            out_report.entity_idx = 0xFFFFFFFFu;
            out_report.component_type_id = 0;
            out_report.field_offset = 0;
            out_report.expected_raw_bits = expected_state.entities.size();
            out_report.actual_raw_bits = live_state.entities.size();
            out_report.divergence_type = 4;
            return true;
        }

        for (core::usize i = 0; i < live_state.entities.size(); ++i) {
            const auto& act = live_state.entities[i];
            const auto& exp = expected_state.entities[i];

            if (act.entity_idx != exp.entity_idx) {
                out_report.divergence_tick = tick;
                out_report.entity_idx = exp.entity_idx;
                out_report.component_type_id = 0x0000;
                out_report.field_offset = 0;
                out_report.expected_raw_bits = exp.entity_idx;
                out_report.actual_raw_bits = act.entity_idx;
                out_report.divergence_type = 4;
                return true;
            }

            // 1. 位置分歧检查 (Component 0x0001: Transform, Offsets 0, 4, 8)
            core::u32 act_px, exp_px;
            std::memcpy(&act_px, &act.pos_x, 4);
            std::memcpy(&exp_px, &exp.pos_x, 4);
            if (act_px != exp_px) {
                out_report.divergence_tick = tick;
                out_report.entity_idx = act.entity_idx;
                out_report.component_type_id = 0x0001;
                out_report.field_offset = 0;
                out_report.expected_raw_bits = exp_px;
                out_report.actual_raw_bits = act_px;
                out_report.divergence_type = 1; // POS
                return true;
            }

            core::u32 act_py, exp_py;
            std::memcpy(&act_py, &act.pos_y, 4);
            std::memcpy(&exp_py, &exp.pos_y, 4);
            if (act_py != exp_py) {
                out_report.divergence_tick = tick;
                out_report.entity_idx = act.entity_idx;
                out_report.component_type_id = 0x0001;
                out_report.field_offset = 4;
                out_report.expected_raw_bits = exp_py;
                out_report.actual_raw_bits = act_py;
                out_report.divergence_type = 1; // POS
                return true;
            }

            core::u32 act_pz, exp_pz;
            std::memcpy(&act_pz, &act.pos_z, 4);
            std::memcpy(&exp_pz, &exp.pos_z, 4);
            if (act_pz != exp_pz) {
                out_report.divergence_tick = tick;
                out_report.entity_idx = act.entity_idx;
                out_report.component_type_id = 0x0001;
                out_report.field_offset = 8;
                out_report.expected_raw_bits = exp_pz;
                out_report.actual_raw_bits = act_pz;
                out_report.divergence_type = 1; // POS
                return true;
            }

            // 2. 速度分歧检查 (Component 0x0002: Velocity, Offsets 0, 4, 8)
            core::u32 act_vx, exp_vx;
            std::memcpy(&act_vx, &act.vel_x, 4);
            std::memcpy(&exp_vx, &exp.vel_x, 4);
            if (act_vx != exp_vx) {
                out_report.divergence_tick = tick;
                out_report.entity_idx = act.entity_idx;
                out_report.component_type_id = 0x0002;
                out_report.field_offset = 0;
                out_report.expected_raw_bits = exp_vx;
                out_report.actual_raw_bits = act_vx;
                out_report.divergence_type = 2; // VEL
                return true;
            }

            core::u32 act_vy, exp_vy;
            std::memcpy(&act_vy, &act.vel_y, 4);
            std::memcpy(&exp_vy, &exp.vel_y, 4);
            if (act_vy != exp_vy) {
                out_report = {};
                out_report.divergence_tick = tick;
                out_report.entity_idx = act.entity_idx;
                out_report.component_type_id = 0x0002;
                out_report.field_offset = 4;
                out_report.expected_raw_bits = exp_vy;
                out_report.actual_raw_bits = act_vy;
                out_report.divergence_type = 2;
                return true;
            }

            core::u32 act_vz, exp_vz;
            std::memcpy(&act_vz, &act.vel_z, 4);
            std::memcpy(&exp_vz, &exp.vel_z, 4);
            if (act_vz != exp_vz) {
                out_report = {};
                out_report.divergence_tick = tick;
                out_report.entity_idx = act.entity_idx;
                out_report.component_type_id = 0x0002;
                out_report.field_offset = 8;
                out_report.expected_raw_bits = exp_vz;
                out_report.actual_raw_bits = act_vz;
                out_report.divergence_type = 2;
                return true;
            }

            // 3. 生命值分歧检查 (Component 0x0003: Health, Offset 0)
            core::u32 act_hp, exp_hp;
            std::memcpy(&act_hp, &act.health, 4);
            std::memcpy(&exp_hp, &exp.health, 4);
            if (act_hp != exp_hp) {
                out_report.divergence_tick = tick;
                out_report.entity_idx = act.entity_idx;
                out_report.component_type_id = 0x0003;
                out_report.field_offset = 0;
                out_report.expected_raw_bits = exp_hp;
                out_report.actual_raw_bits = act_hp;
                out_report.divergence_type = 3; // HEALTH
                return true;
            }
        }

        return false;
    }

    [[nodiscard]] bool HasDiverged() const noexcept { return diverged_; }
    void Reset() noexcept { diverged_ = false; }

private:
    bool diverged_;
};

} // namespace worldloom::qa
