#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/handle.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/core/error_codes.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <span>
#include <limits>

namespace worldloom::sensory {

using namespace worldloom::core;

// 声音类别枚举定义 (LLD §3.1)
enum class SoundCategory : uint16_t {
    SOUND_FOOTSTEP = 0x0001, // 脚步移动声 (40dB)
    SOUND_COMBAT   = 0x0002, // 刀剑碰撞/攻击声 (80dB)
    SOUND_EXPLOSION= 0x0003, // 爆炸巨响 (120dB)
    SOUND_DIALOGUE = 0x0004, // 说话交谈声 (55dB)
    SOUND_WILDFIRE = 0x0005  // 野火燃烧噼啪声 (60dB)
};

// 介质隔音损失常量定义 (Transmission Loss in dB) (LLD §1.1)
namespace MaterialSoundLoss {
    constexpr float kAirPerMeter  = 0.005f; // 空气介质每米吸收衰减 (0.005 dB/m)
    constexpr float kWoodDoor     = 15.0f;  // 木门/薄木板隔音损失 (15 dB)
    constexpr float kStoneWall    = 30.0f;  // 石墙/混凝土隔音损失 (30 dB)
    constexpr float kDenseSmoke   = 5.0f;   // 浓烟/火场气溶胶阻尼 (5 dB)
    constexpr float kUnderwater   = 40.0f;  // 水下隔音屏障 (40 dB)
}

// 典型场景环境底噪预设 (LLD §1.2)
namespace AmbientNoisePreset {
    constexpr float kQuietForest  = 20.0f;  // 寂静森林 (20 dB)
    constexpr float kTownMarket   = 45.0f;  // 城镇集市 (45 dB)
    constexpr float kHeavyRain    = 55.0f;  // 暴雨狂风 (55 dB)
    constexpr float kBattlefield  = 70.0f;  // 激烈战场 (70 dB)
}

#pragma pack(push, 1)
// 定长 32 字节声学发声事件结构体 (严格 Cache-Line 32B 对齐) (LLD §3.1)
struct alignas(32) AcousticEmitterEventPOD {
    uint32_t      emitter_entity_idx{0}; // 发声源实体索引 (4B)
    uint32_t      emitter_entity_gen{0}; // 发声源代际验证 (4B)
    float         origin_pos[3]{0.0f, 0.0f, 0.0f}; // 声源三维世界坐标 (12B)
    float         source_spl_db{80.0f};  // 初始声压级 L0 (dB) (4B)
    SoundCategory sound_category{SoundCategory::SOUND_COMBAT}; // 声音类别 (2B)
    uint16_t      frequency_hz{1000};    // 主导特征频率 (Hz) (2B)
    uint32_t      timestamp_tick{0};     // 发声世界时钟 Tick (4B)
};
static_assert(sizeof(AcousticEmitterEventPOD) == 32, "AcousticEmitterEventPOD must be 32 bytes");
static_assert(alignof(AcousticEmitterEventPOD) == 32, "AcousticEmitterEventPOD must align to 32 bytes");
static_assert(TriviallyCopyablePOD<AcousticEmitterEventPOD>, "AcousticEmitterEventPOD must be POD");

// 定长 32 字节声学感知结果结构体 (严格 Cache-Line 32B 对齐) (LLD §3.1)
struct alignas(32) AcousticPerceptionPOD {
    uint32_t      listener_entity_idx{0}; // 听者实体索引 (4B)
    float         apparent_dir_2d[2]{0.0f, 0.0f}; // 估算声音水平方位角单位向量 (8B)
    float         received_spl_db{0.0f}; // 到达听者的实际声压级 (dB) (4B)
    float         snr_db{0.0f};          // 最终信噪比 (dB) (4B)
    float         azimuth_uncertainty{0.0f}; // 方位角不确定度弧度 (4B)
    SoundCategory sound_category{SoundCategory::SOUND_COMBAT}; // 声音类别 (2B)
    uint16_t      reserved_flags{0};     // 标志位 (2B)
    uint32_t      reserved_padding{0};   // 严格对齐填充 (4B)
};
static_assert(sizeof(AcousticPerceptionPOD) == 32, "AcousticPerceptionPOD must be 32 bytes");
static_assert(alignof(AcousticPerceptionPOD) == 32, "AcousticPerceptionPOD must align to 32 bytes");
static_assert(TriviallyCopyablePOD<AcousticPerceptionPOD>, "AcousticPerceptionPOD must be POD");
#pragma pack(pop)

// 听者上下文参数结构体 (LLD §2.1)
struct AcousticListenerContext {
    float3   position{0.0f, 0.0f, 0.0f};
    float3   forward_vector{1.0f, 0.0f, 0.0f};
    float3   right_vector{0.0f, 1.0f, 0.0f};
    float    ambient_noise_db{AmbientNoisePreset::kQuietForest};
    uint32_t listener_idx{0};
};

// 感知评估单体返回值结构体 (LLD §2.1)
struct AcousticPerceptionResult {
    bool    is_audible = false;
    float   received_spl_db = 0.0f;
    float   snr_db = 0.0f;
    float2  perceived_dir_2d{0.0f, 0.0f};
    float   azimuth_uncertainty_rad = 0.0f;
};

// 单发声源声学刺激评估算子 (对数平方反比衰减 + 介质损失 + 听阈 SNR 判定) (LLD §1.1, §2.1)
[[nodiscard]] inline AcousticPerceptionResult EvaluateAcousticStimulus(
    const AcousticListenerContext& listener,
    const float3& sound_pos,
    float source_spl_db,
    float obstacle_loss_total_db = 0.0f
) noexcept {
    AcousticPerceptionResult res;

    // 异常浮点数防护
    if (std::isnan(source_spl_db) || std::isinf(source_spl_db) ||
        std::isnan(obstacle_loss_total_db) || std::isinf(obstacle_loss_total_db)) {
        res.is_audible = false;
        return res;
    }

    float3 to_source = sound_pos - listener.position;
    float dist_sq = to_source.x * to_source.x + to_source.y * to_source.y + to_source.z * to_source.z;
    float dist = std::sqrt(dist_sq);
    float dist_clamped = std::max(1.0f, dist);

    // 1. 计算对数距离平方反比衰减: 20 * log10(d) (LLD §1.1)
    float geometric_decay = 20.0f * std::log10(dist_clamped);
    float air_absorption = MaterialSoundLoss::kAirPerMeter * dist_clamped;
    float final_spl = source_spl_db - geometric_decay - air_absorption - obstacle_loss_total_db;

    res.received_spl_db = final_spl;
    res.snr_db = final_spl - listener.ambient_noise_db;

    // 2. 听阈判定: SNR >= 0.0 dB (LLD §1.2)
    if (res.snr_db < 0.0f) {
        res.is_audible = false;
        return res; // 被环境底噪完全掩盖
    }

    res.is_audible = true;

    // 3. 计算水平投影方位角
    float horiz_dist = std::sqrt(to_source.x * to_source.x + to_source.y * to_source.y);
    if (horiz_dist > 1e-4f) {
        res.perceived_dir_2d.x = to_source.x / horiz_dist;
        res.perceived_dir_2d.y = to_source.y / horiz_dist;
    } else {
        res.perceived_dir_2d = float2{listener.forward_vector.x, listener.forward_vector.y};
    }

    // 4. 信噪比决定定位模糊度 (ITD/ILD 误差模型) (LLD §2.1)
    if (res.snr_db >= 20.0f) {
        res.azimuth_uncertainty_rad = 0.0872665f; // ±5 度高精度 (5 * π / 180)
    } else {
        // 低信噪比扩散模糊: SNR ∈ [0, 20] 时误差由 ±30度 线性收紧至 ±5度
        float t = (20.0f - res.snr_db) * 0.05f; // t ∈ [0, 1]
        res.azimuth_uncertainty_rad = 0.0872665f + t * (0.5235988f - 0.0872665f); // 最大 ±30度 (0.5236 rad)
    }

    return res;
}

// 计算最大可传播听觉距离 (LLD §4) 采用快速 exp 替代慢速 pow(10, x)
[[nodiscard]] inline float ComputeMaxAudibleDistance(float source_spl_db, float ambient_noise_db) noexcept {
    float spl_diff = source_spl_db - ambient_noise_db;
    if (spl_diff <= 0.0f) return 0.0f;
    return std::exp(spl_diff * 0.11512925464970228f); // (spl_diff / 20) * ln(10)
}

// 预分配零堆内存声学求解与广播管道 (支持 1024 个发声事件与 2048 智能体并发评估) (LLD §4, §6.3)
template <size_t kMaxEmitters = 1024, size_t kMaxListeners = 2048>
class alignas(64) AcousticDecaySolver {
public:
    AcousticDecaySolver() noexcept : emitter_count_(0), listener_count_(0) {
        emitters_.fill(AcousticEmitterEventPOD{});
    }

    void Clear() noexcept {
        emitter_count_ = 0;
        listener_count_ = 0;
    }

    [[nodiscard]] bool EmitSound(
        EntityHandle emitter,
        const float3& pos,
        float source_spl_db,
        SoundCategory category,
        uint16_t freq_hz = 1000,
        uint32_t tick = 0
    ) noexcept {
        if (emitter_count_ >= kMaxEmitters) return false;
        size_t idx = emitter_count_++;
        auto& e = emitters_[idx];
        e.emitter_entity_idx = emitter.index;
        e.emitter_entity_gen = emitter.generation;
        e.origin_pos[0] = pos.x;
        e.origin_pos[1] = pos.y;
        e.origin_pos[2] = pos.z;
        e.source_spl_db = source_spl_db;
        e.sound_category = category;
        e.frequency_hz = freq_hz;
        e.timestamp_tick = tick;
        return true;
    }

    [[nodiscard]] bool RegisterListener(
        uint32_t listener_idx,
        const float3& pos,
        const float3& forward,
        float ambient_noise_db
    ) noexcept {
        if (listener_count_ >= kMaxListeners) return false;
        size_t idx = listener_count_++;
        auto& l = listeners_[idx];
        l.listener_idx = listener_idx;
        l.position = pos;
        l.forward_vector = forward;
        l.ambient_noise_db = ambient_noise_db;
        return true;
    }

    // 全量执行声学刺激空间广播与衰减判定
    template <typename Callback>
    size_t EvaluateAllPerceptions(Callback&& callback) const noexcept {
        size_t total_perceived = 0;

        for (size_t i = 0; i < emitter_count_; ++i) {
            const auto& em = emitters_[i];
            float3 sound_pos(em.origin_pos[0], em.origin_pos[1], em.origin_pos[2]);

            for (size_t j = 0; j < listener_count_; ++j) {
                const auto& lis = listeners_[j];
                if (lis.listener_idx == em.emitter_entity_idx) continue; // 忽略自身发声

                // 距离平方初步粗筛
                float spl_diff = em.source_spl_db - lis.ambient_noise_db;
                if (spl_diff <= 0.0f) continue;
                float max_r = std::exp(spl_diff * 0.11512925464970228f);

                float3 diff = sound_pos - lis.position;
                float dist_sq = diff.x * diff.x + diff.y * diff.y + diff.z * diff.z;
                if (dist_sq > max_r * max_r) continue;

                float dist = std::sqrt(dist_sq);
                float dist_clamped = std::max(1.0f, dist);

                float geometric_decay = 20.0f * std::log10(dist_clamped);
                float air_absorption = MaterialSoundLoss::kAirPerMeter * dist_clamped;
                float final_spl = em.source_spl_db - geometric_decay - air_absorption;
                float snr = final_spl - lis.ambient_noise_db;

                if (snr >= 0.0f) {
                    AcousticPerceptionPOD pod;
                    pod.listener_entity_idx = lis.listener_idx;
                    float horiz_dist = std::sqrt(diff.x * diff.x + diff.y * diff.y);
                    if (horiz_dist > 1e-4f) {
                        pod.apparent_dir_2d[0] = diff.x / horiz_dist;
                        pod.apparent_dir_2d[1] = diff.y / horiz_dist;
                    } else {
                        pod.apparent_dir_2d[0] = lis.forward_vector.x;
                        pod.apparent_dir_2d[1] = lis.forward_vector.y;
                    }
                    pod.received_spl_db = final_spl;
                    pod.snr_db = snr;
                    if (snr >= 20.0f) {
                        pod.azimuth_uncertainty = 0.0872665f;
                    } else {
                        float t = (20.0f - snr) * 0.05f;
                        pod.azimuth_uncertainty = 0.0872665f + t * (0.5235988f - 0.0872665f);
                    }
                    pod.sound_category = em.sound_category;
                    pod.reserved_flags = 0;
                    pod.reserved_padding = 0;

                    callback(pod);
                    total_perceived++;
                }
            }
        }
        return total_perceived;
    }

    [[nodiscard]] size_t EmitterCount() const noexcept { return emitter_count_; }
    [[nodiscard]] size_t ListenerCount() const noexcept { return listener_count_; }

private:
    std::array<AcousticEmitterEventPOD, kMaxEmitters> emitters_;
    std::array<AcousticListenerContext, kMaxListeners> listeners_;
    size_t emitter_count_;
    size_t listener_count_;
};

} // namespace worldloom::sensory
