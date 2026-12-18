# [WorldLoom-SPEC-ICD-005] Layer-S 感知层与 Layer-N 认知层接口控制说明书 (Layer-S & Layer-N Narrative Interface - Interface Control Document)

> **文档唯一编号**：`WorldLoom-SPEC-ICD-005`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/10-sensory-layer.md`, `docs/design/08-narrative-llm-system.md`, `docs/design/22-epistemic-knowledge-model.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/26-protocol-normative-specification.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-005, AXIOM-007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-S04, FR-N01]`, `[Ref: WorldLoom-SPEC-REQ-004 §1]`, `[Ref: WorldLoom-SPEC-REQ-006 §4]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`  

---

## 1. S-N 跨层单向观测流与认知事件注入模型 (Layer-S to Layer-N Interface Topology)

### 1.1 单向因果流动拓扑 (Unidirectional Ingestion Topology)
依据 AXIOM-007 单向协议防火墙公理与 AXIOM-005 真实/认知物理隔离公理，Layer-S（空间感知层）输出的多模态感知刺激作为 Layer-N（叙事与认知层）的主观事实输入源：
1. **单向事件流**：Layer-S 在完成视锥多边形裁剪、BVH 视线遮挡及声学对数衰减后，将有效刺激封装为二进制 `ObservationEventPDU`，批量推入无锁 SPSC 环形队列；
2. **零逆向依赖**：Layer-N 严禁反向持有 Layer-S 的空间几何树或视锥定义，仅对接收到的观测包进行纯认知维度的信念图谱修正与情境记忆沉淀；
3. **最高裁决权**：携带 `is_direct_observation = true` 的一手感知事件具有不可推翻的证据效力，在注入认知图谱时强制覆盖低置信度的传闻并触发辟谣纠偏。

```
+---------------------------------------------------------------------------------------------------+
| [Layer-S: 空间感知计算层]                                                                         |
| 1. 视锥多边形裁剪 (Frustum) ──► 2. BVH 射线遮挡 (LOS) ──► 3. 声学对数衰减 (Acoustic Decay)        |
+------------------------------------+--------------------------------------------------------------+
                                     │ 输出多模态感知观测包 ObservationEventPDU
                                     ▼
+---------------------------------------------------------------------------------------------------+
| [S-N 跨层无锁环形管道] SensoryToNarrativeQueue<4096> (64B Cache对齐 SPSC Lock-Free RingBuffer)     |
+------------------------------------+--------------------------------------------------------------+
                                     │ Layer-N 单向批量消费 (Batch Ingestion)
                                     ▼
+---------------------------------------------------------------------------------------------------+
| [Layer-N: 叙事与认知智能层]                                                                       |
| 1. 贝叶斯置信度递推更新 (Bayesian Fusion)                                                         |
| 2. 传闻冲突检测与辟谣纠偏 (Fact-Based Debunking)                                                  |
| 3. 显著性评估与情境记忆自动沉淀 (Episodic Memory Ingestion)                                        |
| 4. 动机激发与 GOAP 动态重规划 (Goal Replanning)                                                   |
+---------------------------------------------------------------------------------------------------+
```

---

## 2. 二进制接口数据结构与内存布局 (Binary Memory Layout & Data Contracts)

### 2.1 观测事件结构体 (ObservationEventPDU: 64 Bytes)

```cpp
enum class StimulusType : uint16_t {
    STIMULUS_ENTITY_APPEARED   = 0x0001, // 实体初次进入视野
    STIMULUS_ENTITY_DISAPPEARED= 0x0002, // 实体离开视野
    STIMULUS_COMBAT_ATTACK     = 0x0003, // 目击战斗/攻击动作
    STIMULUS_EXPLOSION_HAZARD  = 0x0004, // 目击/听到爆炸危险
    STIMULUS_ACOUSTIC_NOISE    = 0x0005, // 听到未见声源的异常声响
    STIMULUS_SOCIAL_STATEMENT  = 0x0006, // 听到邻近 NPC 社交声称对话
    STIMULUS_ITEM_DROPPED      = 0x0007  // 目击物品掉落/宝箱开启
};

#pragma pack(push, 1)
struct alignas(64) ObservationEventPDU {
    uint32_t     observer_handle_idx;    // 观察者实体索引 (4B)
    uint32_t     observer_handle_gen;    // 观察者实体代际 (4B)
    uint32_t     target_entity_idx;      // 被观测目标实体索引 (4B)
    uint32_t     target_entity_gen;      // 被观测目标实体代际 (4B)
    float        estimated_position[2];  // 观测推断坐标 (含声学弥散误差) (8B)
    float        confidence;             // 融合置信度 c ∈ [0.0f, 1.0f] (4B)
    float        perceived_decibels;     // 感知声级 (dB SPL, 无声音时为 0.0) (4B)
    uint16_t     sensory_modality_flags; // 模态位图 (0x01: VISUAL, 0x02: AUDIO, 0x04: DIRECT) (2B)
    StimulusType stimulus_type;          // 刺激类型枚举 (2B)
    uint64_t     observation_tick;       // 观测发生时的世界 Tick 时钟 (8B)
    uint32_t     evidence_fact_id;       // 绑定的底层物理事实 ID (一手观测非0) (4B)
    uint8_t      has_direct_los;         // 是否具有无遮挡直视视线 (1B)
    uint8_t      reserved_padding[19];   // 严格填充补齐至 64 字节 (19B)
};
#pragma pack(pop)
static_assert(sizeof(ObservationEventPDU) == 64, "ObservationEventPDU must be exactly 64 bytes");
static_assert(alignof(ObservationEventPDU) == 64, "ObservationEventPDU must have 64-byte alignment");
```

### 2.2 S-N 跨层无锁单向环形队列 (SensoryToNarrativeQueue)

```cpp
template <uint32_t kCapacity = 4096>
class alignas(64) SensoryToNarrativeQueue {
public:
    static_assert((kCapacity & (kCapacity - 1)) == 0, "Capacity must be a power of 2");

    SensoryToNarrativeQueue() : head_(0), tail_(0) {}

    [[nodiscard]] bool Push(const ObservationEventPDU& event) noexcept {
        const uint32_t current_tail = tail_.load(std::memory_order_relaxed);
        const uint32_t current_head = head_.load(std::memory_order_acquire);

        if ((current_tail - current_head) >= kCapacity) [[unlikely]] {
            return false; // 队列满溢
        }

        buffer_[current_tail & kMask] = event;
        tail_.store(current_tail + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool Pop(ObservationEventPDU& event) noexcept {
        const uint32_t current_head = head_.load(std::memory_order_relaxed);
        const uint32_t current_tail = tail_.load(std::memory_order_acquire);

        if (current_head == current_tail) {
            return false; // 队列空
        }

        event = buffer_[current_head & kMask];
        head_.store(current_head + 1, std::memory_order_release);
        return true;
    }

private:
    static constexpr uint32_t kMask = kCapacity - 1;
    alignas(64) std::atomic<uint32_t> head_;
    alignas(64) std::atomic<uint32_t> tail_;
    std::array<ObservationEventPDU, kCapacity> buffer_;
};
```

---

## 3. 认知图谱信念注入与贝叶斯融合推导算法 (Belief Ingestion & Bayesian Inference Pipeline)

### 3.1 认知图谱观测摄入与辟谣纠偏算法 (Belief Ingestion Algorithm)

```cpp
void IngestObservationToAgentCognition(
    const ObservationEventPDU& obs,
    AgentCognitiveContext& agent_ctx,
    uint64_t current_tick
) noexcept {
    // 1. 句柄合法性与代际校验
    if (obs.observer_handle_idx != agent_ctx.self_handle.index ||
        obs.observer_handle_gen != agent_ctx.self_handle.generation) [[unlikely]] {
        return;
    }

    EntityHandle target_handle{ .index = obs.target_entity_idx, .generation = obs.target_entity_gen };
    uint16_t predicate_id = static_cast<uint16_t>(obs.stimulus_type);

    // 2. 检索当前智能体认知图谱中关于 target_handle 的已有信念
    auto* existing_belief = agent_ctx.belief_graph.FindBelief(target_handle, predicate_id);

    if (existing_belief != nullptr) {
        // 场景 A: 存在已有信念
        if (obs.has_direct_los && obs.evidence_fact_id != 0) {
            // 一手物理事实直接目击: 具有最高裁决权
            if (existing_belief->is_debunked_flag || !existing_belief->is_direct_observation) {
                // 强制辟谣纠偏: 覆盖旧传闻
                existing_belief->confidence = obs.confidence;
                existing_belief->is_direct_observation = 1;
                existing_belief->is_debunked_flag = 0;
                existing_belief->source_fact_id = obs.evidence_fact_id;
                existing_belief->value_payload.val_float = obs.estimated_position[0];
            } else {
                // 贝叶斯递推增强: Noisy-OR 模型
                existing_belief->confidence = 1.0f - (1.0f - existing_belief->confidence) * (1.0f - obs.confidence);
            }
        } else {
            // 传闻或模糊声学证据: 指数递推更新
            existing_belief->confidence = std::max(existing_belief->confidence, obs.confidence * 0.8f);
        }
        existing_belief->last_observed_tick = current_tick;
    } else {
        // 场景 B: 插入新信念节点
        EpistemicBeliefNode new_node{
            .subject_handle_idx = obs.target_entity_idx,
            .subject_handle_gen = obs.target_entity_gen,
            .predicate_id = predicate_id,
            .claim_value_type = 0x01, // 空间坐标类型
            .value_payload = { .val_float = obs.estimated_position[0] },
            .confidence = obs.confidence,
            .decay_lambda = 0.05f,
            .last_observed_tick = current_tick,
            .source_actor_idx = obs.observer_handle_idx,
            .source_fact_id = obs.evidence_fact_id,
            .is_direct_observation = static_cast<uint8_t>(obs.has_direct_los ? 1 : 0),
            .is_debunked_flag = 0,
            .reserved_padding = {0}
        };
        agent_ctx.belief_graph.InsertBelief(new_node);
    }

    // 3. 显著性评估与情境记忆沉淀
    float significance = ComputeStimulusSignificance(obs.stimulus_type, obs.confidence, obs.perceived_decibels);
    if (significance >= 0.40f) {
        EpisodicMemoryNode mem_node{
            .memory_id = agent_ctx.memory_seq++,
            .timestamp_tick = current_tick,
            .spatial_pos = {obs.estimated_position[0], obs.estimated_position[1], 0.0f},
            .significance = significance,
            .primary_actor_idx = obs.target_entity_idx,
            .event_type_id = static_cast<uint32_t>(obs.stimulus_type),
            .context_feature_hash = static_cast<uint32_t>(obs.stimulus_type) ^ (obs.target_entity_idx * 2654435761u),
            .summary_tokens = {0}
        };
        agent_ctx.memory_store.InsertMemory(mem_node);
    }
}
```

---

## 4. 错误矩阵、队列限流与自愈策略 (Error Matrix & Overflow Self-Healing)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_NARRATIVE_QUEUE_OVERFLOW` | S-N 队列积压元素 $> 4096$ | Layer-S $\to$ Layer-N | P1 (High) | 立即丢弃置信度 $c < 0.30$ 的非直视声学微弱事件，保障直视一手事实下发。 |
| `ERR_BELIEF_INGEST_INVALID_HANDLE` | 观测包中目标句柄在内核已彻底消亡 | Layer-N / Ingestion | P2 (Medium) | 标记该信念节点关联实体已死亡，阻断无效动作寻路。 |
| `ERR_SENSORY_FACT_ID_CORRUPTED` | 一手观测携带的 `evidence_fact_id` 在事实库不存在 | Layer-N / Security | P1 (High) | 降级该观测为普通传闻处理（$c \leftarrow c \times 0.5$），记录异常审计日志。 |
| `ERR_NARRATIVE_MEMORY_INGEST_FULL` | 智能体 128 槽位记忆库满 | Layer-N / MemoryStore | P2 (Medium) | 依据激活度评分，自动环形覆盖得分最低的陈旧记忆（零堆分配）。 |

---

## 5. 测试用例与环境 (Conformance Test Fixtures)

### 5.1 真实视听刺激注入贝叶斯融合夹具 (Test Fixture: Bayesian Fusion Validation)
- **测试配置**：
  - 观察者 NPC-1 先收到对目标 Target-A 的声学刺激（$c_1 = 0.50$），建立初始信念；
  - 同一 Tick 内收到对 Target-A 的视觉直接观测（$c_2 = 0.70$）；
- **断言门禁**：
  1. 融合后信念置信度严格等于 $1.0 - (1.0 - 0.50) \times (1.0 - 0.70) = 0.85$（误差 $\le 0.001$）；
  2. 模态标记包含 `VISUAL | AUDIO | DIRECT`。

### 5.2 真实一手目击辟谣与情境记忆沉淀夹具 (Test Fixture: Fact Debunking & Memory Capture)
- **测试配置**：
  - 观察者预先存入虚假传闻信念 `Belief("Camp_Fire", IS_BURNING, true, conf=0.6, is_direct=0)`；
  - 观察者移动至该坐标，Layer-S 产生一手直视观测 `Observation("Camp_Fire", IS_BURNING, false, conf=1.0, fact_id=999)`；
- **断言门禁**：
  1. 虚假信念置信度瞬时重置，真实信念置信度置为 $1.0$，`is_debunked_flag == 0`；
  2. 智能体情境记忆库自动新增 1 条关于该事件的高显著性记忆（$Significance \ge 0.40$）。

### 5.3 真实 2,000 智能体 S-N 跨层高通量压测门禁 (Test Fixture: 2000 Agent S-N Stress)
- **测试配置**：
  - 单帧产生 5,000 条 `ObservationEventPDU`，分发至 2,000 个活跃智能体认知上下文；
- **断言门禁**：
  1. 5,000 条观测包全量无锁入队、出队、贝叶斯更新及记忆沉淀总耗时严格 $\le 0.60\text{ms}$（单核耗时）；
  2. 内存常驻保持稳定在 $\le 16.0\text{MB}$，零堆内存动态分配，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
