# [WorldLoom-SPEC-REQ-004] 叙事智能体与认知演化功能需求规格说明书 (Narrative Agent & Cognitive Evolution - Functional Requirements)

> **文档唯一编号**：`WorldLoom-SPEC-REQ-004`  
> **文档修订**：`v1.4.0`  
> **WorldLoom 设计依据**：`docs/design/08-narrative-llm-system.md`, `docs/design/09-character-and-agent-system.md`, `docs/design/22-epistemic-knowledge-model.md`, `docs/design/11-command-and-creator-system.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-005]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-N01~N06]`, `[Ref: WorldLoom-SPEC-REQ-002 §3.4]`  

---

本规约的角色心智配置与创作、演化任务按实际职责接入模型服务。平台意图及任务的共同要求见下节，固定认知结构和规划算法继续按其参考配置解释。

## 0. 创作任务与演化目标

跨步骤任务按[11 号契约](../../docs/design/11-command-and-creator-system.md)保存原始意图、有效目标和标准、计划、角色、约束、预算及实际子操作。缺失模型的开发、构建、测试、注册和回到原任务分别关联对应产物，任务完成按所需世界结果及应用交付判断。

演化目标按[08 号契约](../../docs/design/08-narrative-llm-system.md#7-持续演化目标与执行方式)配置观察评估、提出候选或自动执行，实际操作沿用世界法则和类别采用政策。模型可提出目标及评价标准变化，采用依据当前政策、授权及真实差异，评价绑定目标与标准版本。

数值、领域判据、结构检查及作者审阅使用声明的评价能力。有限目标与区间维持目标分别保存实际边界、覆盖范围、依据和判断，执行失败、未执行及未满足各自交付阶段。目标冲突、预算、停止与接续按计划及原操作处理，既有副作用继续保留其真实结果。

验收入口为 [EX-GOAL-01 至 08](../../docs/design/30-contrasting-world-specifications.md#10-意图任务与演化目标场景)，检查参与方式、完整任务、目标和标准变更、保留约束、停止、持续评价及原步骤恢复。

### 0.1 控制、资源预算与结果复用

同一主体的多来源意图按作者声明的独占、协作或优先方式处理，控制绑定记录实际来源、范围、政策和有效修订。交接核对排队意图、进行中行动、模型任务及后续反馈，控制资格、观察范围和创作权限分别检查，语义见[22 号契约](../../docs/design/22-epistemic-knowledge-model.md#7-多来源控制与交接)。

模型计算与工程工作关联实际预算来源，父子任务及并发执行按[预留与结算契约](../../docs/design/11-command-and-creator-system.md#7-资源预算预留与结算)检查额度和当前授权。共享工作、取消、重试及计量待核对分别保存真实执行和消耗责任。

计算结果复用按[完整语义输入契约](../../docs/design/07-driver-algorithm-framework.md#8-计算缓存与跨语境复用)核对解析材料、依赖、模型状态、有效期及用途。内部计算和接收者交付使用各自授权，目标候选及实际采用继续原流程，内容及产物按其实际许可和使用范围交付。

验收采用 EX-CONTROL-01 至 05、EX-BUDGET-01 至 05 与 EX-REUSE-01 至 05，输入和预期由[30 号规格](../../docs/design/30-contrasting-world-specifications.md)维护。

## 1. 模态认知图谱与主观信念演化状态机 (Modal Epistemic BeliefGraph & Evolution State Machine)

### 1.1 观察、认知与行动反馈

主体按其感知和心智模型读取观察、形成记忆与信念，提出意图或声称。调查、推理和交流提供有来源的认知输入，心智模型声明融合与纠错条件。世界中的实际效果由规则和采用政策结算。

```mermaid
flowchart LR
    W[指定语境的已采用世界] --> O[按能力取得观察]
    O --> B[记忆与信念]
    B --> I[意图或声称]
    I --> R[世界裁定与交流事件]
    R --> W
    R --> O
```

本规约中的固定槽位、指数衰减、生理动机和 GOAP 是参考心智配置，角色可选择生成式心智或其他模型。生成参与范围和采用政策由[生成契约](../../docs/design/08-narrative-llm-system.md)定义。

### 1.2 信念节点二进制内存布局 (Belief Node Binary Memory Layout)

```cpp
// 严格符合 64 字节 Cache-Line 边界对齐的主体信念结构体
struct alignas(64) EpistemicBeliefNode {
    uint32_t subject_handle_idx;     // 信念主词实体索引 (4B)
    uint32_t subject_handle_gen;     // 信念主词实体代际 (4B)
    uint16_t predicate_id;           // 谓词类型枚举 (如: IS_ALIVE, OWNS_ITEM, LOCATION_AT) (2B)
    uint16_t claim_value_type;       // 取值数据类型标识 (2B)
    union {
        int64_t  val_int;
        double   val_float;
        uint32_t val_entity_idx;
        uint8_t  val_raw[16];
    } value_payload;                 // 16 字节通用值载荷 (16B)
    float    confidence;             // 信念置信度 c ∈ [0.0f, 1.0f] (4B)
    float    decay_lambda;           // 时间遗忘衰减系数 (4B)
    uint64_t last_observed_tick;     // 最后一次观测/接收的世界 Tick 时钟 (8B)
    uint32_t source_actor_idx;       // 信息来源实体索引 (直接观测为自身 Index) (4B)
    uint32_t source_fact_id;         // 关联的客观物理事实 ID (传闻时为 0) (4B)
    uint8_t  is_direct_observation;  // 是否来自该主体直接观察 (1B)
    uint8_t  is_debunked_flag;        // 是否已被事实判定为虚假谎言 (1B)
    uint8_t  reserved_padding[10];    // 填充至 64 字节 (10B)
};
static_assert(sizeof(EpistemicBeliefNode) == 64, "EpistemicBeliefNode must be 64 bytes");
static_assert(alignof(EpistemicBeliefNode) == 64, "EpistemicBeliefNode must align to 64 bytes");
```

### 1.3 贝叶斯观测更新与传闻衰减方程 (Bayesian Update & Rumor Decay)
1. **直接观测贝叶斯融合（Direct Observation Fusion）**：  
   当主体 $i$ 在当前帧对已有信念事实 $\phi$ 获得新的物理观测 $O$（置信度为 $c_o \in (0, 1]$）时，置信度依据 Noisy-OR 贝叶斯模型递推增强：
   $$c_{\text{new}}(\phi) = 1.0 - (1.0 - c_{\text{old}}(\phi)) \cdot (1.0 - c_o)$$
2. **时间指数自然遗忘（Temporal Exponential Decay）**：  
   在无新观测激发的静默期，信念置信度随物理时间呈指数衰减：
   $$c(t) = c(t_0) \cdot \exp(-\lambda_{\text{belief}} \cdot \Delta t)$$
3. **社交传闻加权与多跳衰减（Social Rumor Propagation）**：  
   当主体 $i$ 从主体 $j$ 处接收到声称事件 $\text{Claim}_j(\phi)$ 时，注入信念图谱的初始置信度经由社交信任矩阵与传播跳数连续惩罚：
   $$c_{\text{injected}}(\phi) = c_{\text{sender}}(j) \cdot \text{TrustMatrix}(i, j) \cdot \gamma_{\text{hop}}^{k_{\text{hops}}}$$
   其中 $\gamma_{\text{hop}} = 0.75$ 为单跳置信度衰减因子，$k_{\text{hops}}$ 为传闻传递链长度。

---

## 2. 时间指数衰减情境记忆库与 Top-K 检索算法 (Episodic Memory Store & Top-K Retrieval)

### 2.1 记忆切片数据结构与固定内存池 (Episodic Memory Layout)

```cpp
struct alignas(64) EpisodicMemoryNode {
    uint64_t memory_id;              // 记忆全局自增流水号 (8B)
    uint64_t timestamp_tick;         // 事件发生时的全局 Tick (8B)
    float    spatial_pos[3];         // 事件发生三维物理坐标 (12B)
    float    significance;           // 情绪/生存重要性权重 S ∈ [0.0f, 1.0f] (4B)
    uint32_t primary_actor_idx;      // 关键参与者实体索引 (4B)
    uint32_t event_type_id;          // 事件类别 (如: COMBAT, TRADE, DIALOGUE, DISASTER) (4B)
    uint32_t context_feature_hash;   // 语义上下文特征 SimHash (用于 O(1) 相关度初筛) (4B)
    uint8_t  summary_tokens[20];     // 紧凑语义摘要 Token ID 序列 (20B)
};
static_assert(sizeof(EpisodicMemoryNode) == 64, "EpisodicMemoryNode must be 64 bytes");

template <uint32_t kMaxMemories = 128>
class alignas(64) FixedAgentMemoryStore {
public:
    FixedAgentMemoryStore() : count_(0), next_slot_(0) {}

    void InsertMemory(const EpisodicMemoryNode& node) noexcept {
        if (count_ < kMaxMemories) {
            memories_[count_++] = node;
        } else {
            // 环形覆盖淘汰最陈旧记忆 (零堆分配)
            memories_[next_slot_] = node;
            next_slot_ = (next_slot_ + 1) % kMaxMemories;
        }
    }

    [[nodiscard]] uint32_t Size() const noexcept { return count_; }
    [[nodiscard]] const EpisodicMemoryNode* Data() const noexcept { return memories_.data(); }

private:
    std::array<EpisodicMemoryNode, kMaxMemories> memories_;
    uint32_t count_;
    uint32_t next_slot_;
};
```

### 2.2 情境记忆综合激活度评分方程 (Memory Activation Scoring)
检索与当前上下文 $Q = \langle \text{Location}, \text{Actor}, \text{ContextHash}, t_{\text{current}} \rangle$ 最相关的记忆时，计算综合激活分：

$$Score(ep, Q) = Significance(ep) \cdot \frac{1}{1 + \lambda_{\text{mem}} \cdot (t_{\text{current}} - t_{ep})} \cdot \left[ w_s \cdot \text{SpatialSim}(ep, Q) + w_a \cdot \text{ActorMatch}(ep, Q) + w_c \cdot \text{SimHashMatch}(ep, Q) \right]$$

- **权重分配**：$w_s = 0.25$, $w_a = 0.35$, $w_c = 0.40$；
- **时空复杂度**：单智能体 128 个记忆槽位执行全量 SIMD 向量化打分与最小堆维护，Top-K ($K=5$) 检索严格耗时 $\le 25\,\mu\text{s}$。

---

## 3. 生理动机稳态状态机与需求仲裁 (Homeostatic Drives FSM & Goal Arbitration)

### 3.1 四维动机连续动力学方程 (Four-Dimensional Homeostatic Dynamics)
智能体维持饥饿（Hunger $H$）、精力（Energy $E$）、安全（Safety $S$）、社交（Social $C$）四维连续生理标量，取值空间均为 $[0.0, 100.0]$：

$$\frac{dH}{dt} = +\kappa_h \cdot (1.0 + \text{ActivityIntensity}), \quad \frac{dE}{dt} = -\kappa_e \cdot (1.0 + \text{ActivityIntensity}), \quad \frac{dC}{dt} = -\kappa_c$$

```cpp
struct alignas(16) HomeostaticDrives {
    float hunger;    // 饥饿度 (0.0: 饱腹, 100.0: 濒死饥饿)
    float energy;    // 精力值 (100.0: 充沛, 0.0: 极度衰竭)
    float safety;    // 安全感知 (100.0: 绝对安全, 0.0: 面临致命威胁)
    float social;    // 社交满足 (100.0: 充分, 0.0: 极度孤独)

    [[nodiscard]] constexpr float ComputeUrgency(float value, float critical_threshold) const noexcept {
        if (value < critical_threshold) {
            float deficit = critical_threshold - value;
            return deficit * deficit; // 二次幂爆炸激增紧急度
        }
        return 0.0f;
    }
};
static_assert(sizeof(HomeostaticDrives) == 16, "HomeostaticDrives must be 16 bytes");
```

### 3.2 马斯洛需求层级与最高优先级目标仲裁 (Maslow Goal Arbitration)

```
                       [ 紧急威胁检查: Safety < 20.0 ] ────► 生成目标: GOAL_FLEE_OR_DEFEND (权重: 1000.0)
                                      │ (否)
                       [ 极端饥饿检查: Hunger > 85.0 ] ────► 生成目标: GOAL_ACQUIRE_FOOD   (权重: 500.0)
                                      │ (否)
                       [ 极端疲劳检查: Energy < 15.0 ] ────► 生成目标: GOAL_REST_AND_SLEEP (权重: 300.0)
                                      │ (否)
                       [ 社交匮乏检查: Social < 25.0 ] ────► 生成目标: GOAL_SOCIAL_SEEK    (权重: 100.0)
                                      │ (否)
                       [ 处于稳态平衡区间 ]            ────► 生成目标: GOAL_IDLE_WANDER    (权重: 10.0)
```

---

## 4. GOAP A* 动作空间规划器算法与状态流转 (GOAP Action Planner in State Space)

### 4.1 紧凑原子动作定义与位掩码表示 (Atomic Action Representation)

```cpp
// 64 位布尔世界状态位掩码 (用于 O(1) 前置条件求交与效果叠加)
using WorldStateBitmask = uint64_t;

struct alignas(64) GoapActionDef {
    uint32_t action_id;                  // 动作唯一编号 (4B)
    float    base_cost;                  // 动作基础开销 (4B)
    WorldStateBitmask precondition_mask; // 必须关心的前置状态键掩码 (8B)
    WorldStateBitmask precondition_vals; // 前置状态期望值位图 (8B)
    WorldStateBitmask effect_mask;       // 动作改变的状态键掩码 (8B)
    WorldStateBitmask effect_vals;       // 动作应用后的状态值位图 (8B)
    uint16_t execution_duration_ticks;   // 执行持续时间 Tick (2B)
    uint8_t  is_interruptible;           // 是否可被更高优先级需求打断 (1B)
    uint8_t  reserved[25];               // 填充至 64 字节 (25B)

    [[nodiscard]] constexpr bool IsSatisfied(WorldStateBitmask current_state) const noexcept {
        return (current_state & precondition_mask) == (precondition_vals & precondition_mask);
    }

    [[nodiscard]] constexpr WorldStateBitmask ApplyEffect(WorldStateBitmask current_state) const noexcept {
        return (current_state & ~effect_mask) | (effect_vals & effect_mask);
    }
};
static_assert(sizeof(GoapActionDef) == 64, "GoapActionDef must be 64 bytes");
```

### 4.2 状态空间逆向 A* 搜索算法 (Backward A* State Space Planner)

以下 `GoapPlanResult.success` 记录找到规划解的阶段结果，候选动作序列按主体实际能力及世界条件逐步提交。执行读取真实行动、成本和后果，再按有效目标与评价标准判断进展及完成情况。

```cpp
struct GoapPlanResult {
    std::array<uint32_t, 16> action_sequence; // 最大支持 16 步原子动作链
    uint32_t step_count = 0;
    float total_cost = 0.0f;
    bool success = false;
};

// 预分配固定内存池的无动态堆分配 GOAP 规划器
class alignas(64) FixedGoapPlanner {
public:
    static constexpr uint32_t kMaxSearchNodes = 256;

    [[nodiscard]] GoapPlanResult Plan(
        WorldStateBitmask start_state,
        WorldStateBitmask goal_state,
        WorldStateBitmask goal_mask,
        std::span<const GoapActionDef> actions
    ) noexcept {
        GoapPlanResult result;
        if ((start_state & goal_mask) == (goal_state & goal_mask)) {
            result.success = true;
            return result; // 初始状态已满足目标
        }

        // 逆向 A* 搜索: 从目标状态逆推至初始状态
        uint32_t open_count = 0;
        nodes_[open_count++] = SearchNode{
            .state = goal_state,
            .mask = goal_mask,
            .g_cost = 0.0f,
            .h_cost = ComputeHeuristic(goal_state, start_state, goal_mask),
            .parent_idx = UINT32_MAX,
            .action_id = 0
        };

        uint32_t iterations = 0;
        while (open_count > 0 && iterations++ < kMaxSearchNodes) {
            // 挑选 f = g + h 最小的节点
            uint32_t best_idx = 0;
            float min_f = nodes_[0].g_cost + nodes_[0].h_cost;
            for (uint32_t i = 1; i < open_count; ++i) {
                float f = nodes_[i].g_cost + nodes_[i].h_cost;
                if (f < min_f) {
                    min_f = f;
                    best_idx = i;
                }
            }

            SearchNode current = nodes_[best_idx];
            // 从 OpenList 移除
            nodes_[best_idx] = nodes_[--open_count];

            // 终止条件: 当前目标已被初始状态完全覆盖
            if ((start_state & current.mask) == (current.state & current.mask)) {
                // 重构正向行动序列
                return ReconstructPath(current);
            }

            // 扩展所有能达成当前未满足条件的动作
            for (const auto& action : actions) {
                if ((action.effect_mask & current.mask) == 0) continue;
                if ((action.effect_vals & action.effect_mask & current.mask) !=
                    (current.state & action.effect_mask & current.mask)) continue;

                // 逆推前置状态要求
                WorldStateBitmask new_mask = (current.mask & ~action.effect_mask) | action.precondition_mask;
                WorldStateBitmask new_state = (current.state & ~action.effect_mask) | action.precondition_vals;

                if (open_count < kMaxSearchNodes) {
                    nodes_[open_count++] = SearchNode{
                        .state = new_state,
                        .mask = new_mask,
                        .g_cost = current.g_cost + action.base_cost,
                        .h_cost = ComputeHeuristic(new_state, start_state, new_mask),
                        .parent_idx = best_idx,
                        .action_id = action.action_id
                    };
                }
            }
        }

        result.success = false;
        return result; // 规划失败或超出步数预算
    }

private:
    struct SearchNode {
        WorldStateBitmask state;
        WorldStateBitmask mask;
        float g_cost;
        float h_cost;
        uint32_t parent_idx;
        uint32_t action_id;
    };

    static float ComputeHeuristic(WorldStateBitmask current, WorldStateBitmask start, WorldStateBitmask mask) noexcept {
        // 计算未匹配比特位汉明距离
        uint64_t diff = (current ^ start) & mask;
        return static_cast<float>(std::popcount(diff)) * 1.0f;
    }

    GoapPlanResult ReconstructPath(const SearchNode& goal_node) noexcept {
        GoapPlanResult res;
        // 提取正向序列逻辑 (省略栈回溯代码)
        res.success = true;
        return res;
    }

    std::array<SearchNode, kMaxSearchNodes> nodes_;
};
```

---

## 5. 最小充分叙事树与上下文编译器 (MSNT & Context Compiler Pipeline)

### 5.1 最小充分叙事树结构拓扑 (MSNT Graph Topology)
- **状态与历史锚点（Fact Anchor Nodes）**：引用指定世界、分支、时间和修订的已采用状态或历史，保留读取范围和来源。
- **未决情节分支（Unresolved Threads）**：维护包含前置因果条件、悬疑因子（Suspense Score）及候选分支解的剧情状态机；
- **输出类别检查**：作者定义、行动意图、声称、叙述和世界补全使用各自的检查与采用路径。角色误解与谎言可成为声称，实际世界效果和新增事实经对应规则结算。

### 5.2 Token 预算驱动的上下文编译器 (Token-Budgeted Context Compiler)
上下文按任务角色、输出模式和获授权视图装配，标注状态、观察、信念、声称及未采用提案。必需的规则、义务和输入条件先按任务声明保留，其余内容按配置选择。容量不足以容纳必需条件时，返回具体缺项并缩小任务或调整获授权预算。

参考心智配置可使用 40% 观察、40% 记忆与未决情节、20% 交流材料的分配，以及 $5.0\text{ms}$ 的装配预算。其他模型与任务分别声明其上下文和资源要求。

### 5.3 创作、行为、叙事与持续补全

生成式 AI 通过模型任务和 MCP 作者工具参与创作、角色、叙事及持续演化。任务携带确切版本、读取依赖、有效期、实际变化类别和采用政策。作者为内容、法则、模型、绑定及语义配置分别配置自动采用或人工确认，各领域模型提供对应能力。

补全遵循已有身份、资源、义务及历史约束，法则和模型变化声明源与目标以及迁移保留项。适用政策依据模式及实际差异确定，采用前检查当前基线和授权，保存政策、开发验证、审核及实际结果。任务、模式与恢复字段见[N-X 接口](../02_architecture_and_icd/07_LAYER_N_NARRATIVE_EXTERNAL_ICD.md)。

---

## 6. 前置/后置条件、错误矩阵与自愈策略 (Pre/Post Conditions & Error Matrix)

| 错误代码 (Spec 28) | 触发前置判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_BELIEF_CONFLICT_CYCLE` | 信念推演出现循环因果依赖 | Layer-N / BeliefGraph | P1 (High) | 截断环路中的最低置信度边，强制回退至时间最新的直接观测节点。 |
| `ERR_GOAP_NO_VIABLE_PLAN` | 动作空间 A* 搜索超出 256 步未收敛 | Layer-N / GoapPlanner | P2 (Medium) | 放弃复杂长链规划，回退执行兜底反射动作（如原地徘徊或随机微避障）。 |
| `ERR_MEMORY_BUFFER_FULL` | 智能体瞬时记忆写入峰值溢出 | Layer-N / MemoryStore | P2 (Medium) | 依据综合激活度评分，立即丢弃得分最低的 10% 陈旧低价值记忆。 |
| `ERR_CONTEXT_TOKEN_OVERFLOW` | 结构化上下文超过所声明预算 | Layer-N / ContextCompiler | P1 (High) | 按配置减少可选材料，保留必需条件。仍无法容纳时返回具体缺项，缩小任务或调整获授权预算。 |
| `ERR_MSNT_FACT_MUTATION_ILLEGAL` | 叙事生成尝试非法覆写物理事实库 | Layer-N / MSNT Firewall | P0 (Critical) | 拦截并丢弃该大模型生成 Payload，返回冲突命题和对应事实，保留原世界状态。 |

---

## 7. 测试用例与环境 (Conformance Test Fixtures)

### 7.1 真实谎言传播与客观实地调查辟谣夹具 (Test Fixture: Epistemic Debunking)
- **测试序列**：
  1. NPC-A 生成虚假声称 `Claim("Chest_42", IS_OPEN, true)` 并向社交总线广播；
  2. NPC-B 收到传闻，依据信任系数 $0.8$ 将信念 `Belief("Chest_42", IS_OPEN, true)` 置信度更新为 $0.60$；
  3. 断言底层物理事实库 `FactStore` 中 `Chest_42` 的真实状态保持为 `IS_OPEN == false`，事实条数无任何增加；
  4. NPC-B 移动至宝箱物理位置，Layer-S 产生真实直接观测 `Observation("Chest_42", IS_OPEN, false, conf=1.0)`；
  5. 触发贝叶斯强制修正，断言 NPC-B 的虚假信念置信度瞬时坍缩至 $0.0$，客观真实信念置信度置为 $1.0$。

### 7.2 真实 1,000 NPC 并发 GOAP 动作空间规划压测夹具 (Test Fixture: 1000 NPC GOAP Stress)
- **测试配置**：
  - 在无动态堆内存分配环境下实例化 1,000 个带生理动机与 32 个原子动作库的真实 NPC；
  - 随机注入饥饿、安全等极端扰动，触发全量 NPC 并发调用 `FixedGoapPlanner::Plan()`；
- **断言门禁**：
  1. 1,000 个 NPC 完成全量逆向 A* 动作链搜索总耗时严格 $\le 2.0\text{ms}$（单核耗时）；
  2. 单次规划搜索迭代步数严格 $\le 256$ 步，无任何死循环挂起；
  3. 内存常驻严格 $\le 32.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 0 字节。
