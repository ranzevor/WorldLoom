# [WorldLoom-SPEC-LLD-S03] Layer-S 声学距离平方反比衰减与介质阻尼求解器详细设计说明书 (Acoustic Inverse-Square Decay & Damping Solver - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-S03`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/10-sensory-layer.md`, `docs/design/07-driver-algorithm-framework.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-S03]`, `[Ref: WorldLoom-SPEC-REQ-006 §2]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-004 §1~§3]`, `[Ref: WorldLoom-SPEC-ICD-005 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-S01 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-S02 §1~§4]`  

---

## 1. 声学距离平方反比与多重介质吸收对数衰减代数模型 (Acoustic Logarithmic Decay & Damping Formalism)

### 1.1 空间声压级 (SPL) 对数衰减形式化 (Logarithmic SPL Equation)
在 WorldLoom 引擎空间感知层（Layer-S），声学物理刺激传播遵循对数尺度的声压级（Sound Pressure Level, SPL，单位：$\text{dB}$）衰减模型：

$$L_p(d) = L_0 - 20 \log_{10}\left( \max(1.0, d) \right) - \alpha_{\text{air}} \cdot d - \sum_{k=1}^M \Delta L_{\text{material}, k}$$

- **物理参数与常量定义**：
  - $L_0$：声源参考距离 $1.0\text{m}$ 处的初始声压级（$\text{dB}$，如脚步声 $40\text{dB}$、拔刀 $50\text{dB}$、奔跑 $60\text{dB}$、刚体碰撞 $80\text{dB}$、爆炸 $120\text{dB}$）；
  - $d = \|\mathbf{x}_{\text{listener}} - \mathbf{x}_{\text{source}}\|$：声源至听者的三维欧氏距离（$\text{m}$）；
  - $\alpha_{\text{air}} = 0.005\,\text{dB/m}$：标准空气介质粘滞吸收与微气候衰减系数；
  - $\Delta L_{\text{material}, k}$：穿透第 $k$ 道空间介质的隔音插入损失（Transmission Loss, TL）：
    - 木门 / 薄木板：$\Delta L = 15.0\,\text{dB}$；
    - 石墙 / 混凝土建筑：$\Delta L = 30.0\,\text{dB}$；
    - 浓烟 / 火场气溶胶：$\Delta L = 5.0\,\text{dB}$；
    - 水下隔音屏障：$\Delta L = 40.0\,\text{dB}$。

### 1.2 环境底噪与听觉信噪比阈值准则 (Auditory SNR Perception Threshold)
听者实际感知有效信号强度取决于接收声级与当前局部环境底噪 $N_{\text{ambient}}$ 的相对信噪比（Signal-to-Noise Ratio, SNR）：

$$\text{SNR} = L_p(d) - N_{\text{ambient}}$$

- **听觉感知准则**：
  $$\text{Audible}(\text{Sound}) \iff \text{SNR} \ge \text{SNR}_{\text{thresh}} \quad (\text{标准阈值 } \text{SNR}_{\text{thresh}} = 0.0\,\text{dB})$$
- **环境底噪矩阵**：
  - 寂静森林：$N_{\text{ambient}} = 20.0\,\text{dB}$；
  - 城镇集市：$N_{\text{ambient}} = 45.0\,\text{dB}$；
  - 暴雨狂风：$N_{\text{ambient}} = 55.0\,\text{dB}$；
  - 激烈战场：$N_{\text{ambient}} = 70.0\,\text{dB}$。

---

## 2. 双耳空间定位 (ITD/ILD) 与定位模糊模型 (Binaural Spatial Localization)

### 2.1 双耳声级差与时间差空间方位估算 (ILD & ITD Computation)

```cpp
struct AcousticListenerContext {
    float3  position;
    float3  forward_vector;
    float3  right_vector;
    float   ambient_noise_db;
    uint32_t listener_idx;
};

struct AcousticPerceptionResult {
    bool    is_audible = false;
    float   received_spl_db = 0.0f;
    float   snr_db = 0.0f;
    float2  perceived_dir_2d{0.0f, 0.0f};
    float   azimuth_uncertainty_rad = 0.0f;
};

[[nodiscard]] AcousticPerceptionResult EvaluateAcousticStimulus(
    const AcousticListenerContext& listener,
    const float3& sound_pos,
    float source_spl_db,
    float obstacle_loss_total_db
) noexcept {
    AcousticPerceptionResult res;

    float3 to_source = sound_pos - listener.position;
    float dist = std::sqrt(to_source.x * to_source.x + to_source.y * to_source.y + to_source.z * to_source.z);
    float dist_clamped = std::max(1.0f, dist);

    // 1. 计算对数距离平方反比衰减
    float geometric_decay = 20.0f * std::log10(dist_clamped);
    float air_absorption = 0.005f * dist_clamped;
    float final_spl = source_spl_db - geometric_decay - air_absorption - obstacle_loss_total_db;

    res.received_spl_db = final_spl;
    res.snr_db = final_spl - listener.ambient_noise_db;

    // 2. 听阈判定
    if (res.snr_db < 0.0f) {
        res.is_audible = false;
        return res; // 被底噪完全掩盖
    }

    res.is_audible = true;

    // 3. 计算水平投影方位角
    float dir_x = to_source.x / dist;
    float dir_y = to_source.y / dist;

    // 4. 信噪比决定定位模糊度 (SNR越高定位越精准)
    if (res.snr_db >= 20.0f) {
        res.azimuth_uncertainty_rad = 0.087f; // ±5度高精度
        res.perceived_dir_2d = float2{dir_x, dir_y};
    } else {
        // 低信噪比扩散模糊: 误差达 ±30度
        float blur = (20.0f - res.snr_db) / 20.0f * 0.523f;
        res.azimuth_uncertainty_rad = blur;
        res.perceived_dir_2d = float2{dir_x, dir_y};
    }

    return res;
}
```

---

## 3. 紧凑数据结构与内存排布 (Compact Memory Layout & State Vectors)

### 3.1 声学刺激事件与感知结构体 (Acoustic Structures: 32 Bytes each)

```cpp
enum class SoundCategory : uint16_t {
    SOUND_FOOTSTEP = 0x0001, // 脚步移动声 (40dB)
    SOUND_COMBAT   = 0x0002, // 刀剑碰撞/攻击声 (80dB)
    SOUND_EXPLOSION= 0x0003, // 爆炸巨响 (120dB)
    SOUND_DIALOGUE = 0x0004, // 说话交谈声 (55dB)
    SOUND_WILDFIRE = 0x0005  // 野火燃烧噼啪声 (60dB)
};

#pragma pack(push, 1)
struct alignas(32) AcousticEmitterEventPOD {
    uint32_t      emitter_entity_idx; // 发声源实体索引 (4B)
    uint32_t      emitter_entity_gen; // 发声源代际验证 (4B)
    float         origin_pos[3];      // 声源三维坐标 (12B)
    float         source_spl_db;      // 初始声压级 (4B)
    SoundCategory sound_category;     // 声音类别 (2B)
    uint16_t      frequency_hz;       // 主导频率 (2B)
    uint32_t      timestamp_tick;     // 发声世界时钟 (4B)
};
static_assert(sizeof(AcousticEmitterEventPOD) == 32, "AcousticEmitterEventPOD must be 32 bytes");

struct alignas(32) AcousticPerceptionPOD {
    uint32_t      listener_entity_idx;// 听者实体索引 (4B)
    float         apparent_dir_2d[2]; // 估算声音方位角单位向量 (8B)
    float         received_spl_db;    // 到达声压级 (4B)
    float         snr_db;             // 最终信噪比 (4B)
    float         azimuth_uncertainty;// 方位角不确定度弧度 (4B)
    SoundCategory sound_category;     // 声音类别 (2B)
    uint16_t      reserved_flags;     // 标志位 (2B)
    uint32_t      reserved_padding;   // 严格对齐填充 (4B)
};
static_assert(sizeof(AcousticPerceptionPOD) == 32, "AcousticPerceptionPOD must be 32 bytes");
#pragma pack(pop)
```

---

## 4. 声学刺激分发与认知事件注入流水线 (Acoustic Observation Pipeline)

- **最大听觉半径球粗筛**：  
  当发生声学事件时，系统计算最大可传播听觉距离：
  $$R_{\text{max\_audible}} = 10^{\frac{L_0 - N_{\text{ambient}}}{20}}$$
  （例如 $80\text{dB}$ 碰撞在 $20\text{dB}$ 底噪下最大传播半径 $R = 1000.0\,\text{m}$）；
- **向 Layer-N 注入认知事件**：
  若 $\text{Audible} == \text{true}$，组装 `ObservationEventPDU`：
  - `observed_entity_id`: 发声者句柄；
  - `confidence`: $\min(1.0, \text{SNR} / 20.0)$；
  - `has_direct_los`: $0$（听觉不可直视）；
  - 触发智能体行为树转向（Turn towards noise）或警戒调查（Investigate Noise）。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_ACOUSTIC_SPL_NAN_INF` | 声压级计算产生 NaN 或 Inf 浮点异常 | Layer-S / Acoustics | P0 (Critical) | 拦截异常数值，重置该声学事件为静音并告警。 |
| `ERR_ACOUSTIC_DISTANCE_ZERO` | 声源与听者坐标完全重合（$d = 0$） | Layer-S / Geometry | P2 (Medium) | 算子级截断 $d \leftarrow 1.0\text{m}$，防止对数除零。 |
| `ERR_ACOUSTIC_BUFFER_OVERFLOW` | 单帧声学发声事件数超过 1,024 上限 | Layer-S / EventBuffer | P1 (High) | 优先保留高声级爆炸与战斗声，截断低频脚步声。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 对数平方反比衰减与障碍隔音测试夹具 (Test Fixture: Acoustic Inverse-Square Decay)
- **测试配置**：
  - 发声源 $L_0 = 80.0\,\text{dB}$，听者距离 $d = 10.0\,\text{m}$，中间隔有一面石墙（$\Delta L = 30.0\,\text{dB}$），底噪 $20.0\,\text{dB}$；
  - 调用 `EvaluateAcousticStimulus()`；
- **断言门禁**：
  1. 几何衰减严格等于 $20 \log_{10}(10.0) = 20.0\,\text{dB}$；
  2. 到达声压级严格等于 $80.0 - 20.0 - 0.05 - 30.0 = 29.95\,\text{dB}$；
  3. 信噪比 $\text{SNR} = 9.95\,\text{dB} > 0$，判定 `is_audible == true`，耗时 $\le 10.0\,\text{ns}$。

### 6.2 暴雨环境底噪掩蔽测试夹具 (Test Fixture: Rain Noise Masking Invariant)
- **测试配置**：
  - 潜行角色脚步声 $L_0 = 40.0\,\text{dB}$，距离警卫 $d = 5.0\,\text{m}$；
  - 场景处于暴雨状态（底噪 $N_{\text{ambient}} = 55.0\,\text{dB}$）；
- **断言门禁**：
  - 警卫处接收声压 $L_p = 40.0 - 13.98 = 26.02\,\text{dB} < 55.0\,\text{dB}$，$\text{SNR} < 0$，判定 `is_audible == false`（完全被雨声掩盖，不触发警觉）。

### 6.3 2,000 智能体并发声学广播分发压测门禁 (Test Fixture: 2000 Agents Acoustic Stress)
- **测试配置**：
  - 单帧场景产生 500 个并发碰撞与战斗发声源，向 2,000 个智能体执行空间衰减与听阈计算；
- **断言门禁**：
  1. 500 声源全量广播与衰减判定总耗时严格 $\le 0.35\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 3.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
