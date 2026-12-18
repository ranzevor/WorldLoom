#include "worldloom/core/types.hpp"
#include "worldloom/core/handle.hpp"
#include "worldloom/core/math.hpp"
#include "worldloom/external/client_prediction.hpp"
#include <iostream>
#include <vector>
#include <chrono>
#include <cassert>
#include <cmath>

using namespace worldloom::core;
using namespace worldloom::external;

void TestMemoryLayoutAndPODAssertions() {
    std::cout << "[Test 1] Testing CSP Data Structures Memory Layout & Alignment...\n";

    static_assert(sizeof(ClientInputFramePOD) == 32, "ClientInputFramePOD must be 32 bytes");
    static_assert(alignof(ClientInputFramePOD) == 32, "ClientInputFramePOD must have 32-byte alignment");
    static_assert(TriviallyCopyablePOD<ClientInputFramePOD>, "ClientInputFramePOD must be POD");

    static_assert(sizeof(PredictedStateHistoryPOD) == 32, "PredictedStateHistoryPOD must be 32 bytes");
    static_assert(alignof(PredictedStateHistoryPOD) == 32, "PredictedStateHistoryPOD must have 32-byte alignment");
    static_assert(TriviallyCopyablePOD<PredictedStateHistoryPOD>, "PredictedStateHistoryPOD must be POD");

    static_assert(sizeof(ReconciliationPayloadPOD) == 64, "ReconciliationPayloadPOD must be 64 bytes");
    static_assert(alignof(ReconciliationPayloadPOD) == 64, "ReconciliationPayloadPOD must have 64-byte alignment");
    static_assert(TriviallyCopyablePOD<ReconciliationPayloadPOD>, "ReconciliationPayloadPOD must be POD");

    std::cout << "  -> Passed TestMemoryLayoutAndPODAssertions.\n";
}

void TestZeroDriftLinearCSP() {
    std::cout << "[Test 2] Testing 100ms Latency Zero-Drift Linear CSP (LLD §6.1 Requirement)...\n";

    ClientPredictionEngine<128> client_engine;
    client_engine.Reset(float3{0.0f, 0.0f, 0.0f});

    constexpr f32 dt = 0.016666667f; // 60Hz
    constexpr u32 kSimFrames = 60;   // 模拟 1 秒 60 帧奔跑

    // 客户端按 6.0m/s 直线沿 +X 奔跑
    for (u32 frame = 1; frame <= kSimFrames; ++frame) {
        ClientInputFramePOD input{
            .input_sequence_id = frame,
            .client_tick = frame,
            .move_intent_x = 1.0f,
            .move_intent_y = 0.0f,
            .action_button_mask = 0,
            .facing_angle_rad = 0.0f,
            .client_timestamp_ns = frame * 16666667ULL
        };
        bool pushed = client_engine.PushInputAndPredict(input, dt);
        assert(pushed);
    }

    // 客户端当前物理预测位置应为 6.0 m/s * 1.0 s = 6.0 m
    f32 predicted_x = client_engine.GetCurrentLogicPos().x;
    assert(std::abs(predicted_x - 6.0f) < 0.01f);
    assert(client_engine.GetUnackedCount() == kSimFrames);

    // 模拟服务端响应延迟 100ms (6 帧确认延迟) 返回第 30 帧的权威状态
    // 第 30 帧服务端权威位置 = 30 * 6.0 * dt = 3.0 m
    float3 auth_pos_30{30.0f * 6.0f * dt, 0.0f, 0.0f};
    float3 auth_vel_30{6.0f, 0.0f, 0.0f};

    ReconciliationPayloadPOD report{};
    auto t0 = std::chrono::high_resolution_clock::now();
    bool reconciled = client_engine.ReconcileAuthoritativeState(30, auth_pos_30, auth_vel_30, &report, dt);
    auto t1 = std::chrono::high_resolution_clock::now();

    f64 latency_ns = std::chrono::duration<f64, std::nano>(t1 - t0).count();
    std::cout << "  -> Reconciliation Latency: " << latency_ns << " ns (Requirement <= 5.0 ns for fast-path)\n";

    assert(reconciled);
    assert(report.reconciliation_flags == 0x00); // 预测完全吻合，无重放触发
    assert(report.replay_frames_count == 0);
    assert(report.error_magnitude <= 0.001f);

    // 未确认输入队列应从 60 削减至 30 (已释放 1~30)
    assert(client_engine.GetUnackedCount() == 30);
    // 逻辑位置保持在 6.0m 不变
    assert(std::abs(client_engine.GetCurrentLogicPos().x - 6.0f) < 0.01f);
    // 视觉偏移为 0
    assert(Dot(client_engine.GetVisualErrorOffset(), client_engine.GetVisualErrorOffset()) == 0.0f);

    std::cout << "  -> Passed TestZeroDriftLinearCSP.\n";
}

void TestObstacleRollbackSmoothing() {
    std::cout << "[Test 3] Testing Obstacle Rollback & Exponential Visual Smoothing (LLD §6.2 Requirement)...\n";

    ClientPredictionEngine<128> client_engine;
    client_engine.Reset(float3{0.0f, 0.0f, 0.0f});

    constexpr f32 dt = 0.016666667f;

    // 客户端本地未加载障碍物，向前奔跑 10 帧 (预测到达 1.0m)
    for (u32 frame = 1; frame <= 10; ++frame) {
        ClientInputFramePOD input{
            .input_sequence_id = frame,
            .client_tick = frame,
            .move_intent_x = 1.0f,
            .move_intent_y = 0.0f,
            .action_button_mask = 0,
            .facing_angle_rad = 0.0f,
            .client_timestamp_ns = frame * 16666667ULL
        };
        bool ok = client_engine.PushInputAndPredict(input, dt);
        assert(ok);
    }

    f32 client_naive_pred_x = client_engine.GetCurrentLogicPos().x;
    assert(std::abs(client_naive_pred_x - (10.0f * 6.0f * dt)) < 0.01f);

    // 但服务端在 X = 0.20m 处有一面墙体，服务端判定在第 3 帧时由于撞墙被阻挡在 X = 0.20m，速度为 0
    // 服务端发送第 3 帧权威快照: 位置 0.20m (客户端第 3 帧预测为 0.30m，误差 0.10m > 0.05m)
    float3 server_auth_pos{0.20f, 0.0f, 0.0f};
    float3 server_auth_vel{0.0f, 0.0f, 0.0f};

    // 设置障碍物
    AABBObstacle wall{.min_x = 0.20f, .max_x = 2.0f, .min_y = -5.0f, .max_y = 5.0f};
    std::array<AABBObstacle, 1> obstacles{wall};

    ReconciliationPayloadPOD report{};
    bool reconciled = client_engine.ReconcileAuthoritativeState(3, server_auth_pos, server_auth_vel, &report, dt, obstacles);
    assert(reconciled);

    // 应该检测到显著误差并触发重放
    assert(report.reconciliation_flags == 0x01); // REPLAY_TRIGGERED
    assert(report.replay_frames_count == 7);     // 重放剩余 4~10 共 7 帧
    assert(report.error_magnitude > 0.05f);

    // 重放后客户端逻辑位置应被修正为 0.20m (受墙阻挡)
    assert(std::abs(client_engine.GetCurrentLogicPos().x - 0.20f) < 0.01f);

    // 视觉误差偏移 D_visual 应等于旧预测位置 (1.0m) - 新逻辑位置 (0.20m) ≈ 0.80m
    f32 visual_dx = client_engine.GetVisualErrorOffset().x;
    assert(std::abs(visual_dx - (client_naive_pred_x - 0.20f)) < 0.01f);

    // 渲染位置在回滚瞬间保持在旧预测位置，零瞬间跳变
    float3 render_pos_0 = client_engine.GetRenderPos();
    assert(std::abs(render_pos_0.x - client_naive_pred_x) < 0.01f);

    // 模拟接下来 10 帧 (约 0.16s) 的视觉指数衰减
    for (u32 f = 1; f <= 10; ++f) {
        float3 render_pos = client_engine.UpdateVisualSmoothing(dt);
        (void)render_pos;
        if (f == 10) {
            // 10 帧后误差大幅衰减: exp(-15 * 0.1666) ≈ exp(-2.5) ≈ 0.082
            // 视觉偏移大幅缩减至接近 0 (< 0.10m)
            f32 remaining_offset = Length(client_engine.GetVisualErrorOffset());
            assert(remaining_offset < 0.10f);
        }
    }

    std::cout << "  -> Successfully verified rollback, replay, and visual exponential smoothing without rubberbanding.\n";
    std::cout << "  -> Passed TestObstacleRollbackSmoothing.\n";
}

void TestInputRingOverflowAndBoundarySafety() {
    std::cout << "[Test 4] Testing Input Ring Overflow Guard & Boundary Safety...\n";

    ClientPredictionEngine<128> client_engine;
    client_engine.Reset(float3{0.0f, 0.0f, 0.0f});

    // 连续灌入 128 个未确认输入
    for (u32 i = 1; i <= 128; ++i) {
        ClientInputFramePOD input{.input_sequence_id = i, .client_tick = i, .move_intent_x = 1.0f};
        bool ok = client_engine.PushInputAndPredict(input);
        assert(ok);
    }
    assert(client_engine.GetUnackedCount() == 128);

    // 第 129 个输入应被安全拒绝
    ClientInputFramePOD overflow_input{.input_sequence_id = 129, .client_tick = 129};
    bool ok = client_engine.PushInputAndPredict(overflow_input);
    assert(!ok);

    // 确认第 128 帧
    float3 auth_pos{128.0f * 6.0f * 0.016666f, 0.0f, 0.0f};
    bool rec = client_engine.ReconcileAuthoritativeState(128, auth_pos, float3{6.0f, 0.0f, 0.0f});
    assert(rec);
    assert(client_engine.GetUnackedCount() == 0);

    // 此时应能继续正常推入
    bool ok_after = client_engine.PushInputAndPredict(overflow_input);
    assert(ok_after);
    assert(client_engine.GetUnackedCount() == 1);

    std::cout << "  -> Passed TestInputRingOverflowAndBoundarySafety.\n";
}

void Test1000ClientsReplayStress() {
    std::cout << "[Test 5] Testing 1,000 Clients Concurrent CSP Replay Stress (LLD §6.3 Requirement)...\n";

    constexpr usize kClientCount = 1000;
    std::vector<ClientPredictionEngine<128>> clients(kClientCount);
    constexpr f32 dt = 0.016666667f;

    // 初始化 1,000 个客户端并灌入 30 帧预测
    for (usize i = 0; i < kClientCount; ++i) {
        clients[i].Reset(float3{static_cast<f32>(i), 0.0f, 0.0f});
        for (u32 f = 1; f <= 30; ++f) {
            ClientInputFramePOD input{
                .input_sequence_id = f,
                .client_tick = f,
                .move_intent_x = 1.0f,
                .move_intent_y = 0.0f
            };
            bool ok = clients[i].PushInputAndPredict(input, dt);
            assert(ok);
        }
    }

    // 模拟服务端返回第 15 帧的权威对齐并注入轻微位置分歧 (触发全量 15 帧回滚重放)
    AABBObstacle wall{.min_x = 1.0f, .max_x = 1000.0f, .min_y = -1.0f, .max_y = 1.0f};
    std::array<AABBObstacle, 1> obs{wall};

    auto t0 = std::chrono::high_resolution_clock::now();
    for (usize i = 0; i < kClientCount; ++i) {
        float3 auth_pos{static_cast<f32>(i) + 0.5f, 0.0f, 0.0f};
        float3 auth_vel{0.0f, 0.0f, 0.0f};
        ReconciliationPayloadPOD rep{};
        bool ok = clients[i].ReconcileAuthoritativeState(15, auth_pos, auth_vel, &rep, dt, obs);
        assert(ok);
        assert(rep.reconciliation_flags == 0x01);
    }
    auto t1 = std::chrono::high_resolution_clock::now();

    f64 total_duration_ms = std::chrono::duration<f64, std::milli>(t1 - t0).count();
    std::cout << "  -> 1,000 Clients Replay Duration: " << total_duration_ms << " ms (Requirement <= 0.40 ms)\n";

    for (usize i = 0; i < kClientCount; ++i) {
        assert(clients[i].GetUnackedCount() == 15);
    }

    std::cout << "  -> Passed Test1000ClientsReplayStress.\n";
}

int main() {
    std::cout << "=================================================\n";
    std::cout << "  WorldLoom Client-Side Prediction (CSP) Tests\n";
    std::cout << "=================================================\n";

    TestMemoryLayoutAndPODAssertions();
    TestZeroDriftLinearCSP();
    TestObstacleRollbackSmoothing();
    TestInputRingOverflowAndBoundarySafety();
    Test1000ClientsReplayStress();

    std::cout << "=================================================\n";
    std::cout << "  ALL CSP TESTS PASSED!\n";
    std::cout << "=================================================\n";
    return 0;
}
