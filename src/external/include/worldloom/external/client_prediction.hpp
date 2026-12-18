#pragma once

#include "worldloom/core/types.hpp"
#include "worldloom/core/handle.hpp"
#include "worldloom/core/math.hpp"
#include "worldloom/core/error_codes.hpp"
#include <array>
#include <span>
#include <cstring>
#include <cmath>
#include <algorithm>

namespace worldloom::external {

using namespace worldloom::core;

// ============================================================================
// 1. 紧凑数据结构定义 (Compact POD Structures - LLD §2.1 & §4)
// ============================================================================

#pragma pack(push, 1)

// 客户端输入采样帧 (ClientInputFramePOD: 32 Bytes, alignas(32))
struct alignas(32) ClientInputFramePOD {
    u32 input_sequence_id{0};    // 客户端输入单调自增序号 (4B)
    u32 client_tick{0};          // 采样发生时的客户端 Tick (4B)
    f32 move_intent_x{0.0f};     // X 轴移动意图分量 [-1.0, 1.0] (4B)
    f32 move_intent_y{0.0f};     // Y 轴移动意图分量 [-1.0, 1.0] (4B)
    u32 action_button_mask{0};   // 动作/技能按键位掩码 (4B)
    f32 facing_angle_rad{0.0f};  // 观察视角朝向弧度 [-π, +π] (4B)
    u64 client_timestamp_ns{0};  // 采样发生时的高精单调时钟纳秒 (8B)
};
static_assert(sizeof(ClientInputFramePOD) == 32, "ClientInputFramePOD must be exactly 32 bytes");
static_assert(alignof(ClientInputFramePOD) == 32, "ClientInputFramePOD must have 32-byte alignment");
static_assert(TriviallyCopyablePOD<ClientInputFramePOD>, "ClientInputFramePOD must be POD");

// 客户端物理预测历史状态记录 (PredictedStateHistoryPOD: 32 Bytes, alignas(32))
struct alignas(32) PredictedStateHistoryPOD {
    u32 input_sequence_id{0};    // 对应应用后的客户端输入序号 (4B)
    f32 predicted_pos[3]{0.0f, 0.0f, 0.0f}; // 预测出的三维绝对空间坐标 (12B)
    f32 predicted_vel[3]{0.0f, 0.0f, 0.0f}; // 预测出的三维线速度矢量 (12B)
    u32 state_flags{0};          // 预测出的状态位 (0x01: ON_GROUND, 0x02: SPRINTING) (4B)
};
static_assert(sizeof(PredictedStateHistoryPOD) == 32, "PredictedStateHistoryPOD must be exactly 32 bytes");
static_assert(alignof(PredictedStateHistoryPOD) == 32, "PredictedStateHistoryPOD must have 32-byte alignment");
static_assert(TriviallyCopyablePOD<PredictedStateHistoryPOD>, "PredictedStateHistoryPOD must be POD");

// 权威对齐同步载荷结构体 (ReconciliationPayloadPOD: 64 Bytes, alignas(64))
struct alignas(64) ReconciliationPayloadPOD {
    u32 last_acked_input_seq{0}; // 服务端已确认并应用的最新客户端输入序号 (4B)
    u32 auth_server_tick{0};     // 服务端权威快照的世界 Tick (4B)
    f32 auth_position[3]{0.0f, 0.0f, 0.0f}; // 服务端权威位置坐标 (12B)
    f32 auth_velocity[3]{0.0f, 0.0f, 0.0f}; // 服务端权威速度矢量 (12B)
    u32 auth_state_flags{0};     // 服务端权威状态位 (4B)
    f32 error_magnitude{0.0f};   // 预测位置误差标量 ||P_pred - P_auth|| (4B)
    u16 replay_frames_count{0};  // 回滚重放的物理帧数 (2B)
    u16 reconciliation_flags{0}; // 状态对齐标志 (0x01: REPLAY_TRIGGERED, 0x02: HARD_SNAP) (2B)
    u8  reserved_padding[20]{0}; // 严格对齐补齐填充 (20B)
};
static_assert(sizeof(ReconciliationPayloadPOD) == 64, "ReconciliationPayloadPOD must be exactly 64 bytes");
static_assert(alignof(ReconciliationPayloadPOD) == 64, "ReconciliationPayloadPOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<ReconciliationPayloadPOD>, "ReconciliationPayloadPOD must be POD");

#pragma pack(pop)

// ============================================================================
// 2. 简易障碍物碰撞体定义 (用于客户端与服务端同构物理步进)
// ============================================================================

struct AABBObstacle {
    f32 min_x{0.0f};
    f32 max_x{0.0f};
    f32 min_y{0.0f};
    f32 max_y{0.0f};

    [[nodiscard]] constexpr bool Contains(f32 px, f32 py) const noexcept {
        return px >= min_x && px <= max_x && py >= min_y && py <= max_y;
    }
};

// ============================================================================
// 3. 客户端预测与权威对齐引擎 (ClientPredictionEngine - LLD §3 & §4)
// ============================================================================

template <size_t kRingCapacity = 128>
class alignas(64) ClientPredictionEngine {
public:
    static constexpr f32 kNominalSpeed = 6.0f;           // 标准跑步移动速度 6.0 m/s
    static constexpr f32 kDriftThresholdMeters = 0.05f;  // 预测误差回滚阈值 0.05m (5cm)
    static constexpr f32 kSevereDesyncMeters = 10.0f;    // 严重失步硬瞬移阈值 10.0m
    static constexpr f32 kVisualSmoothingLambda = 15.0f; // 视觉误差指数衰减率 λ = 15.0 s^-1
    static constexpr f32 kDefaultDeltaTime = 0.016666667f; // 60Hz 标称帧时间

    ClientPredictionEngine() noexcept
        : current_logic_pos_{0.0f, 0.0f, 0.0f},
          current_logic_vel_{0.0f, 0.0f, 0.0f},
          visual_error_offset_{0.0f, 0.0f, 0.0f},
          unacked_count_(0),
          head_(0),
          tail_(0),
          last_acked_seq_(0),
          total_reconciliations_(0),
          total_replays_(0) {
        input_ring_.fill(ClientInputFramePOD{});
        state_history_.fill(PredictedStateHistoryPOD{});
    }

    // 重置物理状态与输入队列
    void Reset(const float3& initial_pos, const float3& initial_vel = {0.0f, 0.0f, 0.0f}) noexcept {
        current_logic_pos_ = initial_pos;
        current_logic_vel_ = initial_vel;
        visual_error_offset_ = float3{0.0f, 0.0f, 0.0f};
        unacked_count_ = 0;
        head_ = 0;
        tail_ = 0;
        last_acked_seq_ = 0;
        input_ring_.fill(ClientInputFramePOD{});
        state_history_.fill(PredictedStateHistoryPOD{});
    }

    // ------------------------------------------------------------------------
    // 1. 本地输入捕获与前向物理预测 (Prediction Forward)
    // ------------------------------------------------------------------------
    [[nodiscard]] bool PushInputAndPredict(
        const ClientInputFramePOD& input,
        f32 dt = kDefaultDeltaTime,
        std::span<const AABBObstacle> obstacles = {}
    ) noexcept {
        if (unacked_count_ >= kRingCapacity) [[unlikely]] {
            return false; // 输入缓冲环满溢
        }

        // 1. 本地物理步进推进
        StepPhysics(current_logic_pos_, current_logic_vel_, input, dt, obstacles);

        // 2. 存入未确认输入环
        input_ring_[tail_] = input;

        // 3. 记录预测历史
        state_history_[tail_] = PredictedStateHistoryPOD{
            .input_sequence_id = input.input_sequence_id,
            .predicted_pos = {current_logic_pos_.x, current_logic_pos_.y, current_logic_pos_.z},
            .predicted_vel = {current_logic_vel_.x, current_logic_vel_.y, current_logic_vel_.z},
            .state_flags = 0x01
        };

        tail_ = (tail_ + 1) % kRingCapacity;
        unacked_count_++;
        return true;
    }

    // ------------------------------------------------------------------------
    // 2. 权威快照对齐与回滚重放 (Reconciliation & Rollback Replay)
    // ------------------------------------------------------------------------
    [[nodiscard]] bool ReconcileAuthoritativeState(
        u32 acked_input_seq,
        const float3& auth_pos,
        const float3& auth_vel,
        ReconciliationPayloadPOD* out_report = nullptr,
        f32 dt = kDefaultDeltaTime,
        std::span<const AABBObstacle> obstacles = {}
    ) noexcept {
        if (acked_input_seq <= last_acked_seq_ && last_acked_seq_ != 0) {
            return true; // 忽略重复或陈旧的 ACK
        }
        last_acked_seq_ = acked_input_seq;
        total_reconciliations_++;

        // 1. 在滑动窗口中查找对应已确认输入的历史预测记录
        int32_t match_idx = -1;
        for (size_t i = 0; i < unacked_count_; ++i) {
            size_t idx = (head_ + i) % kRingCapacity;
            if (state_history_[idx].input_sequence_id == acked_input_seq) {
                match_idx = static_cast<int32_t>(idx);
                break;
            }
        }

        // 若历史记录未找到 (延迟过大已脱出窗口)，强制硬同步
        if (match_idx == -1) {
            float3 old_pred_pos = current_logic_pos_;
            current_logic_pos_ = auth_pos;
            current_logic_vel_ = auth_vel;
            visual_error_offset_ = old_pred_pos - auth_pos;
            unacked_count_ = 0;
            head_ = 0;
            tail_ = 0;

            if (out_report != nullptr) {
                out_report->last_acked_input_seq = acked_input_seq;
                out_report->auth_position[0] = auth_pos.x;
                out_report->auth_position[1] = auth_pos.y;
                out_report->auth_position[2] = auth_pos.z;
                out_report->auth_velocity[0] = auth_vel.x;
                out_report->auth_velocity[1] = auth_vel.y;
                out_report->auth_velocity[2] = auth_vel.z;
                out_report->error_magnitude = Length(visual_error_offset_);
                out_report->replay_frames_count = 0;
                out_report->reconciliation_flags = 0x02; // HARD_SNAP
            }
            return true;
        }

        // 2. 计算历史预测位置与服务端权威位置的欧氏空间误差
        const auto& historical_pred = state_history_[match_idx];
        f32 dx = historical_pred.predicted_pos[0] - auth_pos.x;
        f32 dy = historical_pred.predicted_pos[1] - auth_pos.y;
        f32 dz = historical_pred.predicted_pos[2] - auth_pos.z;
        f32 err_sq = dx * dx + dy * dy + dz * dz;
        f32 err_mag = std::sqrt(err_sq);

        // 3. 释放已确认的旧输入 (O(1) 移动 head 指针)
        while (unacked_count_ > 0 && input_ring_[head_].input_sequence_id <= acked_input_seq) {
            head_ = (head_ + 1) % kRingCapacity;
            unacked_count_--;
        }

        // 4. 若误差在微小容忍度内 (<= 0.05m)，预测精准，无需物理回滚
        if (err_sq <= (kDriftThresholdMeters * kDriftThresholdMeters)) {
            if (out_report != nullptr) {
                out_report->last_acked_input_seq = acked_input_seq;
                out_report->auth_position[0] = auth_pos.x;
                out_report->auth_position[1] = auth_pos.y;
                out_report->auth_position[2] = auth_pos.z;
                out_report->auth_velocity[0] = auth_vel.x;
                out_report->auth_velocity[1] = auth_vel.y;
                out_report->auth_velocity[2] = auth_vel.z;
                out_report->error_magnitude = err_mag;
                out_report->replay_frames_count = 0;
                out_report->reconciliation_flags = 0x00; // NO_REPLAY_ACCURATE
            }
            return true;
        }

        // 5. 发生显著分歧 (> 0.05m): 触发物理状态回滚与链式重放 (Rollback & Replay)
        total_replays_++;
        float3 old_predicted_tip = current_logic_pos_;
        float3 replay_pos = auth_pos;
        float3 replay_vel = auth_vel;

        u16 replayed_count = 0;
        for (size_t i = 0; i < unacked_count_; ++i) {
            size_t ring_idx = (head_ + i) % kRingCapacity;
            const auto& input = input_ring_[ring_idx];

            // 重新按序执行物理步进
            StepPhysics(replay_pos, replay_vel, input, dt, obstacles);

            // 更新历史状态记录
            state_history_[ring_idx].predicted_pos[0] = replay_pos.x;
            state_history_[ring_idx].predicted_pos[1] = replay_pos.y;
            state_history_[ring_idx].predicted_pos[2] = replay_pos.z;
            state_history_[ring_idx].predicted_vel[0] = replay_vel.x;
            state_history_[ring_idx].predicted_vel[1] = replay_vel.y;
            state_history_[ring_idx].predicted_vel[2] = replay_vel.z;

            replayed_count++;
        }

        // 6. 更新物理逻辑状态与注入视觉平滑偏移量
        current_logic_pos_ = replay_pos;
        current_logic_vel_ = replay_vel;

        // 视觉偏移 D_visual = P_old_tip - P_reconciled_logic
        visual_error_offset_ = old_predicted_tip - current_logic_pos_;

        if (out_report != nullptr) {
            out_report->last_acked_input_seq = acked_input_seq;
            out_report->auth_position[0] = auth_pos.x;
            out_report->auth_position[1] = auth_pos.y;
            out_report->auth_position[2] = auth_pos.z;
            out_report->auth_velocity[0] = auth_vel.x;
            out_report->auth_velocity[1] = auth_vel.y;
            out_report->auth_velocity[2] = auth_vel.z;
            out_report->error_magnitude = err_mag;
            out_report->replay_frames_count = replayed_count;
            out_report->reconciliation_flags = 0x01; // REPLAY_TRIGGERED
        }

        return true;
    }

    // ------------------------------------------------------------------------
    // 3. 视觉误差指数衰减平滑更新 (Visual Smoothing Update - LLD §3)
    // ------------------------------------------------------------------------
    [[nodiscard]] float3 UpdateVisualSmoothing(f32 dt = kDefaultDeltaTime) noexcept {
        // D_visual(t + dt) = D_visual(t) * exp(-λ * dt)
        f32 decay = std::exp(-kVisualSmoothingLambda * dt);
        visual_error_offset_ = visual_error_offset_ * decay;

        // 当偏移微小时直接截断归零
        if (Dot(visual_error_offset_, visual_error_offset_) < 1e-6f) {
            visual_error_offset_ = float3{0.0f, 0.0f, 0.0f};
        }

        // P_render = P_logic + D_visual
        return current_logic_pos_ + visual_error_offset_;
    }

    // ------------------------------------------------------------------------
    // 4. 查询与访问接口
    // ------------------------------------------------------------------------
    [[nodiscard]] constexpr const float3& GetCurrentLogicPos() const noexcept { return current_logic_pos_; }
    [[nodiscard]] constexpr const float3& GetCurrentLogicVel() const noexcept { return current_logic_vel_; }
    [[nodiscard]] constexpr const float3& GetVisualErrorOffset() const noexcept { return visual_error_offset_; }
    [[nodiscard]] float3 GetRenderPos() const noexcept { return current_logic_pos_ + visual_error_offset_; }
    [[nodiscard]] constexpr size_t GetUnackedCount() const noexcept { return unacked_count_; }
    [[nodiscard]] constexpr u32 GetLastAckedSeq() const noexcept { return last_acked_seq_; }
    [[nodiscard]] constexpr u64 GetTotalReconciliations() const noexcept { return total_reconciliations_; }
    [[nodiscard]] constexpr u64 GetTotalReplays() const noexcept { return total_replays_; }

public:
    // 单步物理推进纯函数 (可供服务端与客户端共享调用)
    static void StepPhysics(
        float3& pos,
        float3& vel,
        const ClientInputFramePOD& input,
        f32 dt,
        std::span<const AABBObstacle> obstacles = {}
    ) noexcept {
        f32 mx = input.move_intent_x;
        f32 my = input.move_intent_y;
        f32 len_sq = mx * mx + my * my;
        if (len_sq > 1.0f) {
            f32 inv_len = 1.0f / std::sqrt(len_sq);
            mx *= inv_len;
            my *= inv_len;
        }

        vel.x = mx * kNominalSpeed;
        vel.y = my * kNominalSpeed;
        vel.z = 0.0f;

        f32 target_x = pos.x + vel.x * dt;
        f32 target_y = pos.y + vel.y * dt;

        // 障碍物碰撞阻挡检测
        for (const auto& obs : obstacles) {
            if (obs.Contains(target_x, target_y)) {
                // 发生碰撞，沿侵入方向阻止位移 (简易刚体滑动响应)
                if (!obs.Contains(pos.x, target_y)) {
                    target_x = pos.x; // 限制 X
                } else if (!obs.Contains(target_x, pos.y)) {
                    target_y = pos.y; // 限制 Y
                } else {
                    target_x = pos.x;
                    target_y = pos.y;
                }
            }
        }

        pos.x = target_x;
        pos.y = target_y;
    }

private:
    float3 current_logic_pos_;
    float3 current_logic_vel_;
    float3 visual_error_offset_;

    std::array<ClientInputFramePOD, kRingCapacity> input_ring_;
    std::array<PredictedStateHistoryPOD, kRingCapacity> state_history_;
    size_t unacked_count_;
    size_t head_;
    size_t tail_;

    u32 last_acked_seq_;
    u64 total_reconciliations_;
    u64 total_replays_;
};

} // namespace worldloom::external
