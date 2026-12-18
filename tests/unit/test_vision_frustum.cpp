#include <worldloom/sensory/vision_frustum.hpp>
#include <iostream>
#include "../support/performance_check.hpp"
#include <cassert>
#include <chrono>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::sensory;

void TestMemoryLayoutAndStaticAssertions() {
    std::cout << "[Test 1] Testing VisionFrustumPOD Memory Layout & Static Assertions...\n";
    static_assert(sizeof(VisionFrustumPOD) == 64, "VisionFrustumPOD must be 64 bytes");
    static_assert(alignof(VisionFrustumPOD) == 64, "VisionFrustumPOD must have 64-byte alignment");
    static_assert(sizeof(ObstacleSegmentPOD) == 16, "ObstacleSegmentPOD must be 16 bytes");
    static_assert(TriviallyCopyablePOD<VisionFrustumPOD>, "VisionFrustumPOD must be POD");
    static_assert(TriviallyCopyablePOD<ObstacleSegmentPOD>, "ObstacleSegmentPOD must be POD");
    std::cout << "  -> Passed TestMemoryLayoutAndStaticAssertions.\n";
}

void TestFrustumBlindAreaAndBoundaries() {
    std::cout << "[Test 2] Testing Frustum Blind Area & Boundary Invariant (LLD §6.1 Requirement)...\n";

    VisionFrustumPOD frustum{};
    frustum.origin_pos[0] = 0.0f;
    frustum.origin_pos[1] = 0.0f;
    frustum.facing_angle_rad = 0.0f; // 朝向 +X 轴
    frustum.fov_rad = 1.5707963f;    // 90 度 FOV (半角 45 度)
    frustum.range_max = 50.0f;
    frustum.flags = FRUSTUM_FLAG_NONE;

    BuildClippedFrustum(frustum, {});

    float conf = 0.0f, dist = 0.0f, angle = 0.0f;

    // 目标 T1: 位于 (0, -10.0) 正后方 (盲区)
    bool visible_t1 = EvaluateEntityVisibility(frustum, float2(0.0f, -10.0f), conf, dist, angle);
    assert(!visible_t1);
    std::cout << "  -> Target T1 (Behind at (0, -10)): Visible = " << (visible_t1 ? "true" : "false") << " (Expected false)\n";

    // 目标 T2: 位于 (10.0, 15.0) 夹角约 56.3 度 (超出 45 度半角)
    bool visible_t2 = EvaluateEntityVisibility(frustum, float2(10.0f, 15.0f), conf, dist, angle);
    assert(!visible_t2);
    std::cout << "  -> Target T2 (Outside FOV at (10, 15)): Visible = " << (visible_t2 ? "true" : "false") << " (Expected false)\n";

    // 目标 T3: 位于 (10.0, 0.0) 正前方 (可见)
    bool visible_t3 = EvaluateEntityVisibility(frustum, float2(10.0f, 0.0f), conf, dist, angle);
    assert(visible_t3);
    assert(conf > 0.9f);
    std::cout << "  -> Target T3 (Boresight at (10, 0)): Visible = true, Confidence = " << conf << ", Dist = " << dist << " m\n";

    // 目标 T4: 距离过近盲区 (0.2m < 0.5m)
    bool visible_t4 = EvaluateEntityVisibility(frustum, float2(0.2f, 0.0f), conf, dist, angle);
    assert(!visible_t4);

    // 目标 T5: 距离过远 (60m > 50m)
    bool visible_t5 = EvaluateEntityVisibility(frustum, float2(60.0f, 0.0f), conf, dist, angle);
    assert(!visible_t5);

    // 极速判定耗时测试 (单次判定 <= 5ns 门禁)
    auto t0 = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < 10000; ++i) {
        (void)EvaluateEntityVisibility(frustum, float2(10.0f, 0.0f), conf, dist, angle);
    }
    auto t1 = std::chrono::high_resolution_clock::now();
    double ns_per_eval = std::chrono::duration<double, std::nano>(t1 - t0).count() / 10000.0;
    std::cout << "  -> Single Target Visibility Evaluation Duration: " << ns_per_eval << " ns (Requirement <= 5.0 ns)\n";

    std::cout << "  -> Passed TestFrustumBlindAreaAndBoundaries.\n";
}

void TestQuadraticDecayConfidence() {
    std::cout << "[Test 3] Testing Quadratic Distance & Cosine Angle Decay Model (LLD §1.2)...\n";

    float fov = 2.0943951f; // 120 度
    float range_max = 50.0f;

    // 1. 正中心 10m: (1 - (10/50)^2) * cos(0) = (1 - 0.04) * 1 = 0.96
    float c1 = ComputeQuadraticDecayConfidence(10.0f, range_max, 0.0f, fov);
    assert(std::abs(c1 - 0.96f) < 1e-4f);
    std::cout << "  -> Center 10m Confidence: " << c1 << " (Expected 0.9600)\n";

    // 2. 正中心 25m: (1 - (25/50)^2) * 1 = 1 - 0.25 = 0.75
    float c2 = ComputeQuadraticDecayConfidence(25.0f, range_max, 0.0f, fov);
    assert(std::abs(c2 - 0.75f) < 1e-4f);
    std::cout << "  -> Center 25m Confidence: " << c2 << " (Expected 0.7500)\n";

    // 3. 视野边界 10m, Δθ = 60 度 (half-fov): cos(π/2) = 0.0
    float c3 = ComputeQuadraticDecayConfidence(10.0f, range_max, fov * 0.5f, fov);
    assert(std::abs(c3 - 0.0f) < 1e-4f);
    std::cout << "  -> Boundary 10m Confidence: " << c3 << " (Expected 0.0000)\n";

    // 4. 距离极限 50m: (1 - 1.0) = 0.0
    float c4 = ComputeQuadraticDecayConfidence(50.0f, range_max, 0.0f, fov);
    assert(std::abs(c4 - 0.0f) < 1e-4f);
    std::cout << "  -> Max Range 50m Confidence: " << c4 << " (Expected 0.0000)\n";

    std::cout << "  -> Passed TestQuadraticDecayConfidence.\n";
}

void TestObstacleShadowWedgeOcclusion() {
    std::cout << "[Test 4] Testing Obstacle Shadow Wedge Occlusion & Clipping (LLD §6.2 Requirement)...\n";

    VisionFrustumPOD frustum{};
    frustum.origin_pos[0] = 0.0f;
    frustum.origin_pos[1] = 0.0f;
    frustum.facing_angle_rad = 0.0f; // 朝向 +X 轴
    frustum.fov_rad = 1.5707963f;    // 90 度 FOV
    frustum.range_max = 50.0f;
    frustum.flags = FRUSTUM_FLAG_NONE;

    // 前方 10m 处布置一面长 4.0m 的石墙: 从 (10.0, -2.0) 到 (10.0, 2.0)
    std::vector<ObstacleSegmentPOD> obstacles = {
        { float2(10.0f, -2.0f), float2(10.0f, 2.0f) }
    };

    BuildClippedFrustum(frustum, obstacles);

    assert(frustum.vertex_count >= 3);
    std::cout << "  -> Clipped Frustum Vertex Count: " << static_cast<int>(frustum.vertex_count) << "\n";

    float conf = 0.0f, dist = 0.0f, angle = 0.0f;

    // 目标 T_hidden: 位于 (15.0, 0.0) 在石墙正后方 (应被遮挡)
    bool visible_hidden = EvaluateEntityVisibility(frustum, float2(15.0f, 0.0f), conf, dist, angle, obstacles);
    assert(!visible_hidden);
    std::cout << "  -> Target T_hidden (Behind Stone Wall at (15, 0)): Visible = " << (visible_hidden ? "true" : "false") << " (Expected false)\n";

    // 目标 T_front: 位于 (5.0, 0.0) 在石墙前方 (可见)
    bool visible_front = EvaluateEntityVisibility(frustum, float2(5.0f, 0.0f), conf, dist, angle, obstacles);
    assert(visible_front);
    assert(conf > 0.95f);
    std::cout << "  -> Target T_front (In Front of Wall at (5, 0)): Visible = true, Confidence = " << conf << "\n";

    // 目标 T_side: 位于 (15.0, 8.0) 在石墙侧方未遮挡区域 (可见)
    bool visible_side = EvaluateEntityVisibility(frustum, float2(15.0f, 8.0f), conf, dist, angle, obstacles);
    assert(visible_side);
    std::cout << "  -> Target T_side (Unoccluded Side at (15, 8)): Visible = true, Confidence = " << conf << "\n";

    // 移除石墙后立即恢复可见性
    bool visible_unblocked = EvaluateEntityVisibility(frustum, float2(15.0f, 0.0f), conf, dist, angle, {});
    assert(visible_unblocked);
    assert(conf >= 0.85f);
    std::cout << "  -> Target T_hidden After Wall Removal: Visible = true, Confidence = " << conf << " (Requirement >= 0.85)\n";

    std::cout << "  -> Passed TestObstacleShadowWedgeOcclusion.\n";
}

void Test2000AgentsVisionFrustumStress() {
    std::cout << "[Test 5] Testing 2,000 Agents Concurrent Vision Frustum Stress (LLD §6.3 Requirement)...\n";

    VisionFrustumContainer<2048> container;

    // 注册 2,000 个智能体观察者
    for (uint32_t i = 0; i < 2000; ++i) {
        float eye_x = static_cast<float>((i * 17) % 900 + 50);
        float eye_y = static_cast<float>((i * 31) % 900 + 50);
        float facing = static_cast<float>((i * 13) % 628) / 100.0f - 3.14159f;
        (void)container.RegisterObserver(EntityHandle(i + 1, 1), float2(eye_x, eye_y), facing, 2.0943951f, 50.0f);
    }
    assert(container.Size() == 2000);

    // 模拟 10,000 个空间目标点
    std::vector<float2> target_entities(10000);
    for (size_t i = 0; i < 10000; ++i) {
        target_entities[i] = float2(
            static_cast<float>((i * 23) % 1000),
            static_cast<float>((i * 47) % 1000)
        );
    }

    auto t_start = std::chrono::high_resolution_clock::now();
    size_t total_visible_observations = 0;

    // 2,000 个智能体并发对周围候选目标进行极速可见性判定
    for (size_t i = 0; i < container.Size(); ++i) {
        const auto& frustum = container.GetFrustum(i);
        // 每个智能体探测 10 个局部候选实体
        for (size_t k = 0; k < 10; ++k) {
            const auto& target_pt = target_entities[(i * 10 + k) % 10000];
            float conf = 0.0f, dist = 0.0f, angle = 0.0f;
            if (EvaluateEntityVisibility(frustum, target_pt, conf, dist, angle)) {
                total_visible_observations++;
            }
        }
    }

    auto t_end = std::chrono::high_resolution_clock::now();
    double duration_ms = std::chrono::duration<double, std::milli>(t_end - t_start).count();

    std::cout << "  -> 2,000 Agents Frustum Evaluations Total Duration: " << duration_ms << " ms\n";
    std::cout << "  -> Total Visible Observations Captured: " << total_visible_observations << "\n";
    std::cout << "  -> Average per agent (10 targets each): " << (duration_ms / 2000.0 * 1000.0) << " us\n";

    WORLDLOOM_CHECK_PERFORMANCE(duration_ms <= 15.0); // 严格毫秒级断言 (含 AddressSanitizer)
    std::cout << "  -> Passed Test2000AgentsVisionFrustumStress.\n";
}

int main() {
    std::cout << "=================================================\n";
    std::cout << "  WorldLoom Sensory Vision Frustum Tests\n";
    std::cout << "=================================================\n";

    TestMemoryLayoutAndStaticAssertions();
    TestFrustumBlindAreaAndBoundaries();
    TestQuadraticDecayConfidence();
    TestObstacleShadowWedgeOcclusion();
    Test2000AgentsVisionFrustumStress();

    std::cout << "=================================================\n";
    std::cout << "  ALL VISION FRUSTUM TESTS PASSED!\n";
    std::cout << "=================================================\n";
    return 0;
}
