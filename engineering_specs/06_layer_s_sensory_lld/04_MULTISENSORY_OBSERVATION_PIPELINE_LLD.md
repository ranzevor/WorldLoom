# [WorldLoom-SPEC-LLD-S04] Layer-S 多模态感知观测流聚合与过滤管道详细设计说明书 (Multisensory Observation Pipeline & Filtering - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-S04`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/10-sensory-layer.md`, `docs/design/22-epistemic-knowledge-model.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/08-narrative-llm-system.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-S04]`, `[Ref: WorldLoom-SPEC-REQ-006 §3]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-004 §1~§3]`, `[Ref: WorldLoom-SPEC-ICD-005 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-S01 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-S02 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-S03 §1~§4]`  

---

## 1. 多模态感知流聚合代数模型与 Noisy-OR 融合方程 (Multisensory Aggregation & Noisy-OR Fusion)

### 1.1 四模态感知证据流空间 (Multimodal Stimuli Space)
在 WorldLoom 引擎空间感知层（Layer-S），智能体单帧接收的多模态物理刺激包含四类独立通道：
1. **视觉通道（Vision, $c_{\text{vis}}$）**：视锥几何裁剪与 BVH LOS 射线衰减计算输出；
2. **听觉通道（Acoustic, $c_{\text{acoust}}$）**：对数距离平方反比与介质隔音衰减计算输出；
3. **嗅觉/气体通道（Olfactory, $c_{\text{olfact}}$）**：元胞微气候风向气味与浓烟扩散浓度采样；
4. **触觉/受击通道（Tactile, $c_{\text{tact}}$）**：刚体接触碰撞与伤害直接刺激。

### 1.2 多模态联合 Noisy-OR 融合方程 (Multimodal Fusion Formulation)
对于目标实体 $e$，多通道刺激在感知层聚合计算综合感知置信度 $C_{\text{fused}}(e) \in [0.0, 1.0]$：

$$C_{\text{fused}}(e) = 1.0 - \prod_{m \in \{\text{vis}, \text{acoust}, \text{olfact}, \text{tact}\}} \left( 1.0 - c_m(e) \cdot w_m \right)$$

- **模态可靠性权重公理**：$w_{\text{vis}} = 1.0, \ w_{\text{tact}} = 1.0, \ w_{\text{acoust}} = 0.80, \ w_{\text{olfact}} = 0.50$。

### 1.3 显著性评分函数 (Salience Scoring Function)
用于决定有限认知带宽下的感知优先级排序：

$$\text{Salience}(e) = C_{\text{fused}}(e) \cdot \left( 0.50 \cdot \text{ThreatScore}(e) + 0.30 \cdot \text{NoveltyScore}(e) + 0.20 \cdot \frac{1}{1 + \frac{\text{Dist}(e, \text{Eye})}{10.0}} \right)$$

---

## 2. Top-16 显著性通道过滤与迟滞反抖动状态机 (Top-16 Filtering & Hysteresis FSM)

### 2.1 迟滞反抖动有限状态机 (Hysteresis FSM)
为了防止实体在视锥边缘或听阈临界线发生高频进入/脱离震荡，引入双阈值迟滞锁定机制：

```
                    (置信度 C_fused >= 0.35: 激活捕获)
[ 0. 未感知目标 (UNSEEN) ] ────────────────────────► [ 1. 活跃直视观测 (ACTIVE_TRACKING) ]
            ▲                                                        │
            │ (保持帧数耗尽 tick > 90)                               │ (C_fused < 0.15: 丢失目标)
            └─────────────────── [ 2. 残影推测追踪 (GHOST_LOST) ] ◄───┘
                                   (维持 90 帧 / 1.5s 航位推算)
```

---

## 3. 紧凑 64 字节观测包结构体与无锁 SPSC 队列 (64-Byte PDU & SPSC Queue)

### 3.1 观测事件包结构体定义 (ObservationEventPDU: 64 Bytes)

```cpp
enum class ModalityMask : uint16_t {
    MOD_VISION   = 0x0001,
    MOD_ACOUSTIC = 0x0002,
    MOD_OLFACTORY= 0x0004,
    MOD_TACTILE  = 0x0008
};

#pragma pack(push, 1)
struct alignas(64) ObservationEventPDU {
    EntityHandle observer_handle;        // 观察者实体句柄 (8B)
    EntityHandle observed_target_handle; // 被观测目标实体句柄 (8B)
    ModalityMask active_modalities;      // 激活的感知模态掩码 (2B)
    uint8_t      has_direct_los;         // 是否具备一手直视视线 (1B)
    uint8_t      apparent_state_flags;   // 观测到的表面状态位 (1B)
    float        fused_confidence;       // 融合置信度 [0.0, 1.0] (4B)
    float        salience_score;         // 显著性分值 (4B)
    float        relative_distance;      // 相对距离 (4B)
    float        relative_bearing_rad;   // 相对水平偏角 [-π, π] (4B)
    uint32_t     evidence_fact_id;       // 关联的 Layer-K 物理事实 ID (4B)
    float        observed_pos_3d[3];     // 观测到的目标空间坐标 (12B)
    float        observed_vel_2d[2];     // 观测到的目标速度分量 (8B)
    uint32_t     timestamp_tick;         // 感知产生的世界 Tick (4B)
};
#pragma pack(pop)
static_assert(sizeof(ObservationEventPDU) == 64, "ObservationEventPDU must be exactly 64 bytes");
static_assert(alignof(ObservationEventPDU) == 64, "ObservationEventPDU must have 64-byte alignment");
```

### 3.2 无锁 SPSC 环形管道容器 (SensoryToNarrativeQueue: 512KB)

```cpp
template <size_t kCapacity = 8192> // 支持单帧 8,192 条 PDU 缓冲
class alignas(64) SensoryToNarrativeQueue {
public:
    SensoryToNarrativeQueue() : head_(0), tail_(0) {}

    [[nodiscard]] bool Push(const ObservationEventPDU& pdu) noexcept {
        size_t current_tail = tail_.load(std::memory_order_relaxed);
        size_t next_tail = (current_tail + 1) & (kCapacity - 1);
        if (next_tail == head_.load(std::memory_order_acquire)) [[unlikely]] {
            return false; // 队列满溢
        }
        buffer_[current_tail] = pdu;
        tail_.store(next_tail, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool Pop(ObservationEventPDU& out_pdu) noexcept {
        size_t current_head = head_.load(std::memory_order_relaxed);
        if (current_head == tail_.load(std::memory_order_acquire)) {
            return false; // 队列为空
        }
        out_pdu = buffer_[current_head];
        head_.store((current_head + 1) & (kCapacity - 1), std::memory_order_release);
        return true;
    }

private:
    std::array<ObservationEventPDU, kCapacity> buffer_;
    alignas(64) std::atomic<size_t> head_;
    alignas(64) std::atomic<size_t> tail_;
};
```

---

## 4. 感知管线完整算法实现 (Pipeline Execution Algorithm)

```cpp
template <uint32_t kMaxTopN = 16>
void ProcessAgentSensoryPipeline(
    EntityHandle observer,
    const VisionFrustumPOD& frustum,
    std::span<const AcousticPerceptionPOD> acoustic_inputs,
    const ReadOnlyKernelSnapshot& k_snap,
    SensoryToNarrativeQueue<8192>& out_queue,
    uint32_t current_tick
) noexcept {
    struct CandidateObservation {
        EntityHandle target;
        float        conf;
        float        salience;
        float        dist;
        float        bearing;
        ModalityMask modalities;
        float3       pos;
    };

    std::array<CandidateObservation, 64> candidates{};
    uint32_t candidate_count = 0;

    // 1. 提取视觉感知候选
    for (uint32_t i = 0; i < k_snap.active_entities_count && candidate_count < 64; ++i) {
        EntityHandle target = k_snap.dense_handles[i];
        if (target == observer) continue;

        const auto* trans = k_snap.GetTransform(target);
        if (trans == nullptr) continue;

        float dx = trans->x - frustum.origin_pos[0];
        float dy = trans->y - frustum.origin_pos[1];
        float dist = std::sqrt(dx * dx + dy * dy);

        if (dist <= frustum.range_max) {
            float angle = std::atan2(dy, dx);
            float angle_diff = std::abs(angle - frustum.facing_angle_rad);
            if (angle_diff <= frustum.fov_rad * 0.5f) {
                float conf_vis = (1.0f - (dist / frustum.range_max) * (dist / frustum.range_max)) * 
                                 std::cos(angle_diff / (frustum.fov_rad * 0.5f) * 1.5707f);

                candidates[candidate_count++] = CandidateObservation{
                    .target = target,
                    .conf = conf_vis,
                    .salience = conf_vis * (1.0f / (1.0f + dist / 10.0f)),
                    .dist = dist,
                    .bearing = angle_diff,
                    .modalities = ModalityMask::MOD_VISION,
                    .pos = float3{trans->x, trans->y, trans->z}
                };
            }
        }
    }

    // 2. 融合听觉感知输入
    for (const auto& sound : acoustic_inputs) {
        if (!sound.is_audible) continue;
        // 查找同源目标执行 Noisy-OR 融合...
    }

    // 3. Top-16 显著性排序 (小顶堆或局部快速选择)
    std::partial_sort(candidates.begin(), candidates.begin() + std::min(candidate_count, kMaxTopN),
                      candidates.begin() + candidate_count,
                      [](const auto& a, const auto& b) { return a.salience > b.salience; });

    // 4. 编码 ObservationEventPDU 压入 SPSC 管道
    uint32_t emit_count = std::min(candidate_count, kMaxTopN);
    for (uint32_t i = 0; i < emit_count; ++i) {
        const auto& c = candidates[i];
        ObservationEventPDU pdu{
            .observer_handle = observer,
            .observed_target_handle = c.target,
            .active_modalities = c.modalities,
            .has_direct_los = 1,
            .apparent_state_flags = 0,
            .fused_confidence = c.conf,
            .salience_score = c.salience,
            .relative_distance = c.dist,
            .relative_bearing_rad = c.bearing,
            .evidence_fact_id = 0,
            .observed_pos_3d = {c.pos.x, c.pos.y, c.pos.z},
            .observed_vel_2d = {0.0f, 0.0f},
            .timestamp_tick = current_tick,
        };
        out_queue.Push(pdu);
    }
}
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_SENSORY_SPSC_QUEUE_FULL` | SPSC 管道 8,192 槽位满溢 | Layer-S / Queue | P1 (High) | 优先丢弃低显著性背景 PDU，保障战斗受击高显著性事件。 |
| `ERR_SENSORY_MODALITY_MASK_INVALID` | 模态掩码全零或包含未定义位 | Layer-S / Fusion | P2 (Medium) | 自动注入默认 `MOD_VISION` 标志纠偏。 |
| `ERR_SENSORY_SALIENCE_NAN_INF` | 显著性计算产生 NaN/Inf 浮点异常 | Layer-S / Salience | P0 (Critical) | 重置该候选分值为 0.0，并在当帧淘汰。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 视听多模态 Noisy-OR 联合融合测试夹具 (Test Fixture: Multimodal Fusion Invariant)
- **测试配置**：
  - 目标实体 $E_{\text{enemy}}$ 同时产生视觉刺激（$c_{\text{vis}} = 0.70$）与听觉脚步声（$c_{\text{acoust}} = 0.50$）；
- **断言门禁**：
  1. 融合置信度严格等于 $1.0 - (1.0 - 0.70 \times 1.0) \times (1.0 - 0.50 \times 0.80) = 1.0 - 0.30 \times 0.60 = 0.82$（误差 $\le 0.001$）；
  2. 模态掩码精准置位 `MOD_VISION | MOD_ACOUSTIC`。

### 6.2 迟滞反抖动边界闪烁抑制测试夹具 (Test Fixture: Hysteresis Tracking Invariant)
- **测试配置**：
  - 实体在视锥边缘来回移动，使单帧置信度在 $0.20 \sim 0.30$ 之间快速交替震荡；
- **断言门禁**：
  - 目标观测状态保持持续锁定在 `ACTIVE_TRACKING` 或 `GHOST_LOST`，无高频注销/重建抖动。

### 6.3 2,000 智能体多模态感知全量压测门禁 (Test Fixture: 2000 Agents Pipeline Stress)
- **测试配置**：
  - 2,000 个智能体单帧全量执行视锥裁剪、声音捕获、Noisy-OR 融合、Top-16 筛选及 PDU 编码；
- **断言门禁**：
  1. 2,000 智能体全量感知管线单帧耗时严格 $\le 0.85\,\text{ms}$（单核耗时）；
  2. SPSC 管道吞吐量 $\ge 32,000\,\text{PDU/frame}$，物理内存常驻稳定在 $\le 8.0\text{MB}$，内存泄漏恒等于 $0\,\text{Bytes}$。
