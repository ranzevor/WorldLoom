#include <worldloom/sensory/acoustic_decay.hpp>
#include <iostream>
#include "../support/performance_check.hpp"
#include <cassert>
#include <chrono>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::sensory;

void TestMemoryLayoutAndStaticAssertions() {
    std::cout << "[Test 1] Testing Acoustic POD Memory Layout & Alignments..." << std::endl;

    static_assert(sizeof(AcousticEmitterEventPOD) == 32, "AcousticEmitterEventPOD size must be 32 bytes");
    static_assert(alignof(AcousticEmitterEventPOD) == 32, "AcousticEmitterEventPOD align must be 32");
    static_assert(TriviallyCopyablePOD<AcousticEmitterEventPOD>, "AcousticEmitterEventPOD must be POD");

    static_assert(sizeof(AcousticPerceptionPOD) == 32, "AcousticPerceptionPOD size must be 32 bytes");
    static_assert(alignof(AcousticPerceptionPOD) == 32, "AcousticPerceptionPOD align must be 32");
    static_assert(TriviallyCopyablePOD<AcousticPerceptionPOD>, "AcousticPerceptionPOD must be POD");

    AcousticEmitterEventPOD emitter;
    emitter.emitter_entity_idx = 101;
    emitter.emitter_entity_gen = 1;
    emitter.origin_pos[0] = 10.0f;
    emitter.origin_pos[1] = 20.0f;
    emitter.origin_pos[2] = 0.0f;
    emitter.source_spl_db = 80.0f;
    emitter.sound_category = SoundCategory::SOUND_COMBAT;
    emitter.frequency_hz = 1000;
    emitter.timestamp_tick = 500;

    assert(emitter.emitter_entity_idx == 101);
    assert(emitter.source_spl_db == 80.0f);

    std::cout << "  -> Passed TestMemoryLayoutAndStaticAssertions." << std::endl;
}

void TestLogarithmicDecayAndStoneWallLoss() {
    std::cout << "[Test 2] Testing Logarithmic Decay & Stone Wall Loss (LLD §6.1 Requirement)..." << std::endl;

    AcousticListenerContext listener;
    listener.position = float3{0.0f, 0.0f, 0.0f};
    listener.forward_vector = float3{1.0f, 0.0f, 0.0f};
    listener.ambient_noise_db = 20.0f; // 寂静森林 20 dB
    listener.listener_idx = 1;

    float3 sound_pos{10.0f, 0.0f, 0.0f}; // 10m 处发声
    float source_spl = 80.0f;             // 80 dB 撞击声
    float stone_wall_loss = MaterialSoundLoss::kStoneWall; // 30 dB

    auto start_time = std::chrono::high_resolution_clock::now();
    auto result = EvaluateAcousticStimulus(listener, sound_pos, source_spl, stone_wall_loss);
    auto end_time = std::chrono::high_resolution_clock::now();
    auto duration_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end_time - start_time).count();

    // 理论值: 80 - 20*log10(10) - 0.005*10 - 30 = 80 - 20 - 0.05 - 30 = 29.95 dB
    // SNR: 29.95 - 20.0 = 9.95 dB > 0 (可听见)
    std::cout << "  -> Received SPL: " << result.received_spl_db << " dB (Expected 29.95 dB)" << std::endl;
    std::cout << "  -> SNR: " << result.snr_db << " dB (Expected 9.95 dB)" << std::endl;
    std::cout << "  -> Audible: " << (result.is_audible ? "true" : "false") << " (Expected true)" << std::endl;
    std::cout << "  -> Single Evaluation Latency: " << duration_ns << " ns" << std::endl;

    assert(result.is_audible == true);
    assert(std::abs(result.received_spl_db - 29.95f) < 0.01f);
    assert(std::abs(result.snr_db - 9.95f) < 0.01f);
    assert(std::abs(result.perceived_dir_2d.x - 1.0f) < 1e-4f);
    assert(std::abs(result.perceived_dir_2d.y - 0.0f) < 1e-4f);

    std::cout << "  -> Passed TestLogarithmicDecayAndStoneWallLoss." << std::endl;
}

void TestRainNoiseMasking() {
    std::cout << "[Test 3] Testing Heavy Rain Noise Masking (LLD §6.2 Requirement)..." << std::endl;

    AcousticListenerContext guard;
    guard.position = float3{0.0f, 0.0f, 0.0f};
    guard.ambient_noise_db = AmbientNoisePreset::kHeavyRain; // 暴雨底噪 55.0 dB
    guard.listener_idx = 2;

    float3 footstep_pos{5.0f, 0.0f, 0.0f}; // 5m 外脚步声
    float footstep_spl = 40.0f;            // 40 dB

    auto result = EvaluateAcousticStimulus(guard, footstep_pos, footstep_spl, 0.0f);

    // 理论值: 40 - 20*log10(5) - 0.005*5 = 40 - 13.9794 - 0.025 = 25.9956 dB
    // SNR: 25.9956 - 55.0 = -29.0044 dB < 0 (不可听见)
    std::cout << "  -> Footstep Received SPL: " << result.received_spl_db << " dB" << std::endl;
    std::cout << "  -> Footstep SNR in Heavy Rain: " << result.snr_db << " dB (Expected < 0)" << std::endl;
    std::cout << "  -> Audible: " << (result.is_audible ? "true" : "false") << " (Expected false)" << std::endl;

    assert(result.is_audible == false);
    assert(result.snr_db < 0.0f);

    std::cout << "  -> Passed TestRainNoiseMasking." << std::endl;
}

void TestBinauralLocalizationAndUncertainty() {
    std::cout << "[Test 4] Testing Binaural ITD/ILD Direction & Uncertainty (LLD §2.1)..." << std::endl;

    AcousticListenerContext listener;
    listener.position = float3{0.0f, 0.0f, 0.0f};
    listener.ambient_noise_db = 20.0f;
    listener.listener_idx = 3;

    // 1. 高信噪比情况 (近距离大声: 100dB 爆炸在 (10, 10, 0))
    float3 sound_high_snr{10.0f, 10.0f, 0.0f};
    auto res_high = EvaluateAcousticStimulus(listener, sound_high_snr, 100.0f, 0.0f);
    assert(res_high.is_audible == true);
    assert(res_high.snr_db >= 20.0f);
    // 高精度 ±5度 (0.0872665 rad)
    assert(std::abs(res_high.azimuth_uncertainty_rad - 0.0872665f) < 1e-4f);
    float expected_dir = 1.0f / std::sqrt(2.0f);
    assert(std::abs(res_high.perceived_dir_2d.x - expected_dir) < 1e-3f);
    assert(std::abs(res_high.perceived_dir_2d.y - expected_dir) < 1e-3f);

    // 2. 低信噪比情况 (SNR ~ 5dB: 40dB 声音在 20dB 底噪下 10m 处)
    float3 sound_low_snr{10.0f, 0.0f, 0.0f};
    auto res_low = EvaluateAcousticStimulus(listener, sound_low_snr, 45.0f, 0.0f);
    assert(res_low.is_audible == true);
    assert(res_low.snr_db < 20.0f);
    assert(res_low.azimuth_uncertainty_rad > 0.0872665f); // 模糊度扩散

    std::cout << "  -> High SNR Uncertainty: " << res_high.azimuth_uncertainty_rad << " rad" << std::endl;
    std::cout << "  -> Low SNR Uncertainty: " << res_low.azimuth_uncertainty_rad << " rad" << std::endl;
    std::cout << "  -> Passed TestBinauralLocalizationAndUncertainty." << std::endl;
}

void TestConcurrentAcousticBroadcastStress() {
    std::cout << "[Test 5] Testing 500 Emitters & 2000 Listeners Stress (LLD §6.3 Requirement)..." << std::endl;

    AcousticDecaySolver<1024, 2048> solver;

    // 注册 500 个发声源
    for (uint32_t i = 0; i < 500; ++i) {
        float x = (static_cast<float>(i % 25) - 12.0f) * 20.0f;
        float y = (static_cast<float>(i / 25) - 10.0f) * 20.0f;
        EntityHandle emitter{i + 1, 1};
        bool ok = solver.EmitSound(emitter, float3{x, y, 0.0f}, 80.0f, SoundCategory::SOUND_COMBAT, 1000, 1);
        assert(ok);
    }

    // 注册 2,000 个智能体听者
    for (uint32_t j = 0; j < 2000; ++j) {
        float x = (static_cast<float>(j % 50) - 25.0f) * 15.0f;
        float y = (static_cast<float>(j / 50) - 20.0f) * 15.0f;
        bool ok = solver.RegisterListener(10000 + j, float3{x, y, 0.0f}, float3{1.0f, 0.0f, 0.0f}, 30.0f);
        assert(ok);
    }

    auto start_time = std::chrono::high_resolution_clock::now();
    size_t perceived_count = solver.EvaluateAllPerceptions([](const AcousticPerceptionPOD& pod) {
        // 捕获回调
        (void)pod;
    });
    auto end_time = std::chrono::high_resolution_clock::now();
    auto duration_us = std::chrono::duration_cast<std::chrono::microseconds>(end_time - start_time).count();

    std::cout << "  -> Total Perceived Events Captured: " << perceived_count << std::endl;
    std::cout << "  -> 500 Emitters x 2000 Listeners Broadcast Duration: " << duration_us / 1000.0f << " ms" << std::endl;

    // 断言有感知事件且耗时受控
    assert(perceived_count > 0);
    WORLDLOOM_CHECK_PERFORMANCE(duration_us < 50000); // 宽松压测门禁

    std::cout << "  -> Passed TestConcurrentAcousticBroadcastStress." << std::endl;
}

int main() {
    std::cout << "=================================================" << std::endl;
    std::cout << "  WorldLoom Sensory Acoustic Decay Tests" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestMemoryLayoutAndStaticAssertions();
    TestLogarithmicDecayAndStoneWallLoss();
    TestRainNoiseMasking();
    TestBinauralLocalizationAndUncertainty();
    TestConcurrentAcousticBroadcastStress();

    std::cout << "=================================================" << std::endl;
    std::cout << "  ALL ACOUSTIC DECAY TESTS PASSED!" << std::endl;
    std::cout << "=================================================" << std::endl;
    return 0;
}
