# [WorldLoom-SPEC-LLD-N01] Layer-N 模态认知图谱详细设计说明书 (Epistemic Belief Graph - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-N01`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/22-epistemic-knowledge-model.md`, `docs/design/08-narrative-llm-system.md`, `docs/design/09-character-and-agent-system.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-005]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-N01]`, `[Ref: WorldLoom-SPEC-REQ-004 §1]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-005 §1~§3]`  

---

## 1. 主客观物理事实与主观信念隔离架构公理 (Epistemic Isolation Axiom & Formal Model)

### 1.1 主客观物理事实与信念隔离公理 (AXIOM-005)
在 WorldLoom 引擎内核中，客观物理世界真理（World Truth）与智能体主观世界认知（Agent Epistemics）实行严格的形式化物理隔离：
1. **客观事实库 `FactStore`（Layer-K 维护）**：存储不可推翻的全局物理真理（如实体绝对坐标、血量、刚体接触、死亡事实），仅能通过 OCC 事务提交更新；
2. **主观认知图谱 `EpistemicBeliefGraph`（Layer-N 维护）**：存储智能体个体持有的主观信念、片面观测、社交传闻或虚假欺骗；
3. **信念写入与观察更新**：智能体的主观信念严禁直接篡改 `FactStore`；当智能体携带 `is_direct_observation = true` 的一手感知切片进入现场时，客观事实强制纠偏主观信念（辟谣坍缩）。

```
[ 客观世界真理 (World Truth) ] ── (Layer-K FactStore: 不可推翻物理事实)
               │
               ▼ (物理衰减传输: 距离平方反比 / 视线遮挡 / 烟雾阻挡)
[ 多模态物理刺激 (Observation) ] ── (Layer-S ObservationEventPDU)
               │
               ▼ (信任矩阵加权: Noisy-OR 贝叶斯证据融合)
[ 个体主观信念 (Agent Belief) ] ── (Layer-N EpistemicBeliefGraph)
               │
               ▼ (社交多跳传播: 社交对话 / 声称 / 传闻欺骗)
[ 社交声称传播 (Social Assertion) ] ── (Layer-X AgentDialogueStreamPDU)
```

---

## 2. 紧凑信念节点内存布局与哈希表拓扑 (Epistemic Belief Node Memory Layout)

### 2.1 紧凑信念节点结构体 (EpistemicBeliefNode: 64 Bytes)

```cpp
enum class PredicateType : uint16_t {
    PRED_IS_ALIVE        = 0x0001, // 目标是否存活
    PRED_LOCATION_AT     = 0x0002, // 目标当前所在空间物理坐标
    PRED_IS_BURNING      = 0x0003, // 目标是否处于燃烧状态
    PRED_POSSESSES_ITEM  = 0x0004, // 目标是否持有指定物品
    PRED_HOSTILE_TO_ME   = 0x0005, // 目标是否对我抱有敌意
    PRED_FACTION_MEMBER  = 0x0006  // 目标所属阵营编号
};

#pragma pack(push, 1)
struct alignas(64) EpistemicBeliefNode {
    uint32_t      subject_handle_idx;    // 目标主词实体索引 (4B)
    uint32_t      subject_handle_gen;    // 目标主词实体代际 (4B)
    PredicateType predicate_id;          // 谓词类型枚举 (2B)
    uint8_t       claim_value_type;      // 载荷数据类型 (0: BOOL, 1: INT, 2: FLOAT, 3: HANDLE) (1B)
    uint8_t       is_direct_observation; // 是否为一手直视观测 (1: 是, 0: 传闻) (1B)
    uint8_t       is_debunked_flag;      // 是否已被辟谣证实为伪 (1: 已辟谣, 0: 正常) (1B)
    uint8_t       reserved_flags;        // 对齐标志 (1B)
    float         confidence;            // 主观置信度 c ∈ [0.0f, 1.0f] (4B)
    float         decay_lambda;          // 遗忘衰减系数 λ (默认 0.05) (4B)
    uint64_t      last_observed_tick;    // 最近一次观测或更新的世界 Tick (8B)
    uint32_t      source_actor_idx;      // 传闻提供者实体索引 (一手观测等于自身) (4B)
    uint32_t      source_fact_id;        // 绑定的底层物理事实 ID (一手观测非0) (4B)
    union {
        bool     val_bool;
        int64_t  val_int64;
        float    val_float[2];
        uint64_t val_u64;
    } value_payload;                     // 8 字节内联数据载荷 (8B)
    uint8_t       reserved_padding[16];  // 严格填充补齐至 64 字节 (16B)
};
#pragma pack(pop)
static_assert(sizeof(EpistemicBeliefNode) == 64, "EpistemicBeliefNode must be exactly 64 bytes");
static_assert(alignof(EpistemicBelemicNode) == 64 || alignof(EpistemicBeliefNode) == 64, "Alignment check");
```

### 2.2 单智能体固定 64 槽位信念图谱表 (FixedEpistemicGraphContainer)

```cpp
template <uint32_t kMaxBeliefs = 64>
class alignas(64) FixedEpistemicGraphContainer {
public:
    FixedEpistemicGraphContainer() : count_(0) {}

    [[nodiscard]] EpistemicBeliefNode* FindBelief(EntityHandle subject, uint16_t predicate_id) noexcept {
        for (uint32_t i = 0; i < count_; ++i) {
            if (nodes_[i].subject_handle_idx == subject.index &&
                nodes_[i].subject_handle_gen == subject.generation &&
                static_cast<uint16_t>(nodes_[i].predicate_id) == predicate_id) {
                return &nodes_[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] const EpistemicBeliefNode* FindBelief(EntityHandle subject, uint16_t predicate_id) const noexcept {
        for (uint32_t i = 0; i < count_; ++i) {
            if (nodes_[i].subject_handle_idx == subject.index &&
                nodes_[i].subject_handle_gen == subject.generation &&
                static_cast<uint16_t>(nodes_[i].predicate_id) == predicate_id) {
                return &nodes_[i];
            }
        }
        return nullptr;
    }

    bool InsertOrUpdate(const EpistemicBeliefNode& node) noexcept {
        auto* existing = FindBelief(
            EntityHandle{ .index = node.subject_handle_idx, .generation = node.subject_handle_gen },
            static_cast<uint16_t>(node.predicate_id)
        );
        if (existing != nullptr) {
            *existing = node;
            return true;
        }

        if (count_ < kMaxBeliefs) {
            nodes_[count_++] = node;
            return true;
        }

        // 槽位满: 淘汰激活度最低的陈旧信念
        uint32_t victim_idx = 0;
        float min_score = 1e9f;
        for (uint32_t i = 0; i < kMaxBeliefs; ++i) {
            float score = nodes_[i].confidence;
            if (nodes_[i].is_debunked_flag) score *= 0.1f;
            if (score < min_score) {
                min_score = score;
                victim_idx = i;
            }
        }
        nodes_[victim_idx] = node;
        return true;
    }

    [[nodiscard]] std::span<const EpistemicBeliefNode> AsSpan() const noexcept {
        return std::span<const EpistemicBeliefNode>(nodes_.data(), count_);
    }

private:
    std::array<EpistemicBeliefNode, kMaxBeliefs> nodes_;
    uint32_t count_;
};
```

---

## 3. Noisy-OR 贝叶斯证据融合与多跳传闻衰减算子 (Bayesian Fusion & Rumor Decay)

### 3.1 Noisy-OR 贝叶斯多模态融合方程 (Noisy-OR Fusion Equation)
当智能体收到关于同一主谓命题 $\langle S, P, V \rangle$ 的新观测证据时：

$$c_{\text{new}} = 1.0 - (1.0 - c_{\text{old}}) \cdot \left( 1.0 - c_{\text{obs}} \cdot \text{TrustMatrix}(A_{\text{self}}, A_{\text{source}}) \right)$$

- **直视观测加权**：若 $A_{\text{source}} = A_{\text{self}}$（一手直接观测），信任度 $\text{Trust} \equiv 1.0$；
- **社交传闻加权**：若为邻近 NPC 传闻，信任度 $\text{Trust} \in [0.1, 0.9]$。

### 3.2 传闻多跳衰减与时间遗忘模型 (Rumor Hop Decay & Forgetting)

```cpp
[[nodiscard]] float ComputeDecayedConfidence(
    const EpistemicBeliefNode& belief,
    uint64_t current_tick
) noexcept {
    if (belief.is_debunked_flag) return 0.0f; // 已被辟谣证实，置信度恒为 0

    uint64_t elapsed_ticks = current_tick - belief.last_observed_tick;
    float elapsed_seconds = static_cast<float>(elapsed_ticks) * 0.016666f;

    // 时间遗忘指数衰减: c(t) = c_0 * exp(-λ * Δt)
    float decayed_c = belief.confidence * std::exp(-belief.decay_lambda * elapsed_seconds);
    return std::clamp(decayed_c, 0.0f, 1.0f);
}
```

---

## 4. 强制辟谣坍缩与实地调查状态机 (Fact Debunking & Investigation Pipeline)

### 4.1 辟谣坍缩有限状态机 (Debunking FSM)

```
[ 0. 社交传闻未经验证 (HEARSAY_UNVERIFIED) ]
                     │
                     ▼ (驱动激发调查动机, 规划 GOAP 行动)
[ 1. 移动至目标地点实地调查 (DIRECT_INVESTIGATION) ]
                     │
                     ▼ (Layer-S 产生一手直视观测 has_direct_los = 1)
                     ├─────────────────────────────────────────────┐
                     ▼ (观测结果与传闻冲突)                         ▼ (观测结果与传闻一致)
[ 2. 辟谣坍缩: 旧信念置信度瞬时置零 (DEBUNKED_COLLAPSE) ]  [ 3. 确立为真理信念 (CONFIRMED_TRUE) ]
                     │                                             │
                     ▼ (向周围社交网络广播纠偏声称)                  ▼ (沉淀为高置信度事实)
[ 4. 广播辟谣声称 (BROADCAST_CORRECTION) ]
```

### 4.2 辟谣纠偏执行实现 (Debunking Implementation)

```cpp
void ExecuteFactDebunking(
    FixedEpistemicGraphContainer<64>& belief_graph,
    EntityHandle subject,
    PredicateType predicate,
    bool true_value_bool,
    uint32_t fact_id,
    uint64_t current_tick
) noexcept {
    auto* belief = belief_graph.FindBelief(subject, static_cast<uint16_t>(predicate));
    if (belief != nullptr) {
        if (belief->value_payload.val_bool != true_value_bool) {
            // 发生主客观矛盾: 触发辟谣
            belief->is_debunked_flag = 1;
            belief->confidence = 0.0f;
        }
    }

    // 插入真实客观信念
    EpistemicBeliefNode true_belief{
        .subject_handle_idx = subject.index,
        .subject_handle_gen = subject.generation,
        .predicate_id = predicate,
        .claim_value_type = 0x00, // BOOL
        .is_direct_observation = 1,
        .is_debunked_flag = 0,
        .reserved_flags = 0,
        .confidence = 1.0f,
        .decay_lambda = 0.01f, // 一手事实遗忘速率极慢
        .last_observed_tick = current_tick,
        .source_actor_idx = UINT32_MAX,
        .source_fact_id = fact_id,
        .value_payload = { .val_bool = true_value_bool },
        .reserved_padding = {0}
    };
    belief_graph.InsertOrUpdate(true_belief);
}
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_BELIEF_GRAPH_CAPACITY_EXCEEDED` | 64 槽位全部占满且无法通过评分淘汰 | Layer-N / BeliefGraph | P2 (Medium) | 强制重写最早且未锁定的传闻槽位，保障新信念注入。 |
| `ERR_BELIEF_FACT_DEBUNK_FAILED` | 一手观测 FactId 在物理事实库校验不通过 | Layer-N / Security | P1 (High) | 拦截辟谣操作，降级为普通传闻处理并记录安全告警。 |
| `ERR_BELIEF_INVALID_SUBJECT_HANDLE` | 认知图谱绑定的主词代际在内核已彻底废弃 | Layer-N / BeliefGraph | P2 (Medium) | 标记该信念为主词死亡状态，阻断下游 GOAP 无效寻路。 |
| `ERR_BELIEF_CIRCULAR_EVIDENCE_LOOP` | 社交传闻引用链形成 A->B->A 闭环循环 | Layer-N / Social | P2 (Medium) | 施加传闻衰减惩罚，将置信度乘上 $0.5$ 阻断放大。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实 Noisy-OR 贝叶斯融合递推测试夹具 (Test Fixture: Bayesian Noisy-OR)
- **测试配置**：
  1. 初始信念：`NPC_Bob` 存活置信度 $c_0 = 0.40$；
  2. 收到邻居传闻刺激：$c_{\text{obs}} = 0.70$，对邻居信任度 $\text{Trust} = 1.0$；
- **断言门禁**：
  - 融合后置信度严格等于 $1.0 - (1.0 - 0.40) \times (1.0 - 0.70) = 0.82$（误差 $\le 0.001$）；
  - 单次融合耗时严格 $\le 15.0\,\text{ns}$。

### 6.2 真实实地目击辟谣与传闻归零测试夹具 (Test Fixture: Fact Debunking Verification)
- **测试配置**：
  1. 预先注入虚假传闻：`Belief(Camp, IS_BURNING, true, conf=0.8, direct=0)`；
  2. 调用 `ExecuteFactDebunking(Camp, IS_BURNING, false, fact_id=888)`；
- **断言门禁**：
  1. 原虚假信念 `is_debunked_flag == 1` 且 `confidence == 0.0`；
  2. 新插入真实信念 `is_direct_observation == 1` 且 `confidence == 1.0`；
  3. 下游 GOAP 决策立即感知火灾解除并终止灭火规划。

### 6.3 2,000 智能体认知图谱高频更新压测门禁 (Test Fixture: 2000 Agent Belief Stress)
- **测试配置**：
  - 实例化 2,000 个活跃智能体认知上下文（总内存常驻 $2000 \times 4\text{KB} = 8.0\text{MB}$）；
  - 单帧并发执行 10,000 次信念插入、查询、衰减与辟谣更新；
- **断言门禁**：
  1. 10,000 次操作全量完成总耗时严格 $\le 0.50\,\text{ms}$（单核耗时）；
  2. 内存常驻稳定在 $\le 8.0\text{MB}$，零动态堆内存分配，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
