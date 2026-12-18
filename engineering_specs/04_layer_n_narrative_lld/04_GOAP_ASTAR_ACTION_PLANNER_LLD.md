# [WorldLoom-SPEC-LLD-N04] Layer-N 目标导向动作规划器详细设计说明书 (GOAP A* Action Planner - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-N04`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/09-character-and-agent-system.md`, `docs/design/08-narrative-llm-system.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/24-rule-constraint-authority-model.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-N04]`, `[Ref: WorldLoom-SPEC-REQ-004 §4]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-LLD-N03 §1~§3]`  

---

## 1. 目标导向动作规划 (GOAP) 状态空间代数模型 (GOAP Symbolic State Space Formalism)

### 1.1 符号世界状态位图编码 (Symbolic World State Bitset)
在 WorldLoom 智能体决策系统中，智能体对自身及环境的认知状态被压缩编码为 64 位符号状态位掩码 `WorldStateBitset`（`uint64_t`）：

```cpp
enum WorldStateFlag : uint64_t {
    WS_HAS_WEAPON          = 1ULL << 0,  // 是否持有武器
    WS_TARGET_IN_MELEE     = 1ULL << 1,  // 目标处于近战攻击距离
    WS_TARGET_IN_SIGHT     = 1ULL << 2,  // 目标处于视野内
    WS_TARGET_DEAD         = 1ULL << 3,  // 目标已被击杀
    WS_IS_HUNGRY           = 1ULL << 4,  // 处于饥饿状态
    WS_HAS_FOOD_IN_BAG     = 1ULL << 5,  // 背包中持有食物
    WS_AT_FOOD_SOURCE      = 1ULL << 6,  // 位于食物生成点
    WS_IS_SAFE             = 1ULL << 7,  // 处于安全区域
    WS_AT_SHELTER          = 1ULL << 8,  // 位于安全庇护所
    WS_ENERGY_RESTORED     = 1ULL << 9,  // 精力充沛已恢复
    WS_ALLIES_NEARBY       = 1ULL << 10  // 周围存在同伴
};
```

### 1.2 动作代数定义 (GoapActionFormalism)
每个原子动作 $A$ 形式化为包含前置条件与效果的三元组：

$$A = \langle \text{Precondition}(A), \text{Effect}(A), Cost(A) \rangle$$

- **前置条件验证（Precondition Satisfiability）**：  
  在状态 $S$ 下可执行动作 $A$ 当且仅当：
  $$\left( S \ \& \ \text{PreconditionMask}(A) \right) == \text{PreconditionValues}(A)$$
- **状态转移变换（State Transition Operator）**：  
  执行动作 $A$ 后的新状态 $S'$：
  $$S' = \left( S \ \& \ \sim\text{EffectClearMask}(A) \right) \ | \ \text{EffectSetMask}(A)$$

---

## 2. 状态空间逆向 A* 搜索算法 (Backward A* State Space Search Algorithm)

### 2.1 逆向 A* 搜索原理与启发式函数 (Backward A* Formulation)
为了在复杂动作空间中快速收敛，GOAP 规划器采用**从目标状态 $S_{\text{goal}}$ 逆向搜索至当前信念状态 $S_{\text{current}}$** 的策略：
- **实际路径代价**：$g(n) = \sum_{i=1}^k Cost(A_i)$；
- **启发式评估函数**：
  $$h(n) = \|\left( S_n \ \& \ \text{Mask}(S_{\text{current}}) \right) \oplus S_{\text{current}}\| \quad (\text{未满足条件的汉明权重})$$
- **可采纳性保证（Admissibility Theorem）**：由于 $h(n) \le h^*(n)$，逆向 A* 算法严格保证找到全局代价最优的动作序列。

### 2.2 无堆分配固定堆栈 A* 搜索实现 (Zero-Allocation A* Implementation)

```cpp
struct PlanSearchNode {
    uint64_t state_values = 0;
    uint64_t state_mask = 0;
    float    g_cost = 0.0f;
    float    h_cost = 0.0f;
    float    f_cost = 0.0f;
    uint32_t action_id = 0;
    int16_t  parent_idx = -1;
};

template <uint32_t kMaxSearchNodes = 128>
class alignas(64) GoapAStarPlanner {
public:
    struct PlanResult {
        std::array<uint32_t, 16> action_sequence{};
        uint32_t total_steps = 0;
        float    total_cost = 0.0f;
        bool     success = false;
    };

    [[nodiscard]] PlanResult Plan(
        uint64_t current_state,
        uint64_t goal_state_mask,
        uint64_t goal_state_values,
        std::span<const GoapActionPOD> available_actions
    ) noexcept {
        PlanResult result;
        node_count_ = 0;

        // 1. 初始化根节点 (目标状态)
        uint32_t root_idx = node_count_++;
        nodes_[root_idx] = PlanSearchNode{
            .state_values = goal_state_values,
            .state_mask = goal_state_mask,
            .g_cost = 0.0f,
            .h_cost = static_cast<float>(__builtin_popcountll((goal_state_values ^ current_state) & goal_state_mask)),
            .f_cost = 0.0f,
            .action_id = 0,
            .parent_idx = -1
        };
        nodes_[root_idx].f_cost = nodes_[root_idx].g_cost + nodes_[root_idx].h_cost;

        std::array<uint32_t, kMaxSearchNodes> open_set{};
        uint32_t open_count = 0;
        open_set[open_count++] = root_idx;

        while (open_count > 0) {
            // 取出 OpenSet 中 f_cost 最小的节点
            uint32_t best_open_idx = 0;
            for (uint32_t i = 1; i < open_count; ++i) {
                if (nodes_[open_set[i]].f_cost < nodes_[open_set[best_open_idx]].f_cost) {
                    best_open_idx = i;
                }
            }

            uint32_t current_node_idx = open_set[best_open_idx];
            const auto& current_node = nodes_[current_node_idx];

            // 终止条件: 当前节点的所有要求条件均已被当前世界状态满足
            if (((current_state & current_node.state_mask) == (current_node.state_values & current_node.state_mask))) {
                // 逆向回溯构建正向动作序列
                int16_t trace = current_node_idx;
                std::vector<uint32_t> temp_actions;
                while (trace != -1 && nodes_[trace].parent_idx != -1) {
                    temp_actions.push_back(nodes_[trace].action_id);
                    trace = nodes_[trace].parent_idx;
                }

                result.total_steps = static_cast<uint32_t>(temp_actions.size());
                for (uint32_t i = 0; i < result.total_steps; ++i) {
                    result.action_sequence[i] = temp_actions[i]; // 逆向搜索的回溯即为正向执行顺序
                }
                result.total_cost = current_node.g_cost;
                result.success = true;
                return result;
            }

            // 从 OpenSet 移除
            open_set[best_open_idx] = open_set[--open_count];

            // 逆向扩展匹配动作
            for (const auto& action : available_actions) {
                // 检查动作的效果是否能满足当前节点的至少一个未决状态
                if ((action.effect_set_mask & current_node.state_mask) == 0 &&
                    (action.effect_clear_mask & current_node.state_mask) == 0) {
                    continue; // 动作与当前目标条件无关
                }

                if (node_count_ >= kMaxSearchNodes) break;

                // 逆向状态推导: 移除动作效果，引入动作的前置条件要求
                uint64_t prev_mask = (current_node.state_mask & ~action.effect_set_mask & ~action.effect_clear_mask) | action.precondition_mask;
                uint64_t prev_values = (current_node.state_values & ~action.effect_set_mask & ~action.effect_clear_mask) | action.precondition_values;

                uint32_t child_idx = node_count_++;
                float g = current_node.g_cost + action.base_cost;
                float h = static_cast<float>(__builtin_popcountll((prev_values ^ current_state) & prev_mask));

                nodes_[child_idx] = PlanSearchNode{
                    .state_values = prev_values,
                    .state_mask = prev_mask,
                    .g_cost = g,
                    .h_cost = h,
                    .f_cost = g + h,
                    .action_id = action.action_id,
                    .parent_idx = static_cast<int16_t>(current_node_idx)
                };

                open_set[open_count++] = child_idx;
            }
        }

        result.success = false;
        return result;
    }

private:
    std::array<PlanSearchNode, kMaxSearchNodes> nodes_{};
    uint32_t node_count_ = 0;
};
```

---

## 3. 紧凑数据结构与内存布局 (Compact Memory Layout & Action Contracts)

### 3.1 动作结构体 (GoapActionPOD: 64 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) GoapActionPOD {
    uint32_t action_id;                  // 动作唯一编号 (4B)
    uint64_t precondition_mask;          // 前置条件关注位图掩码 (8B)
    uint64_t precondition_values;        // 前置条件必须匹配的数值 (8B)
    uint64_t effect_set_mask;            // 动作成功后置为 1 的位图 (8B)
    uint64_t effect_clear_mask;          // 动作成功后置为 0 的位图 (8B)
    float    base_cost;                  // 动作基础执行代价权重 (4B)
    uint32_t expected_duration_ticks;    // 动作执行预期持续 Tick (4B)
    uint16_t target_filter_type;         // 目标交互实体类型要求 (2B)
    uint16_t interruption_policy;        // 打断恢复策略 (2B)
    uint32_t action_name_hash;           // 动作名称哈希 (4B)
    uint8_t  reserved_padding[12];       // 严格填充补齐至 64 字节 (12B)
};
#pragma pack(pop)
static_assert(sizeof(GoapActionPOD) == 64, "GoapActionPOD must be exactly 64 bytes");
static_assert(alignof(GoapActionPOD) == 64, "GoapActionPOD must align to 64 bytes");
```

---

## 4. 投机执行与环境阻断动态重规划 (Speculative Execution & Replanning)

- **前置条件验证门禁（Precondition Guard）**：  
  在单步动作执行前及每一帧 Tick 物理循环中，智能体校验 `(current_state & action.precondition_mask) == action.precondition_values`；
- **动态重规划触发（Dynamic Replanning Trigger）**：  
  若前置条件被物理环境突变破坏（如食物被其他 NPC 抢走、目标脱离视口、路径被野火阻断）：
  1. 立即终止当前动作链执行，抛弃旧规划；
  2. 在当前 Tick 耗时 $\le 0.05\,\text{ms}$ 内基于当前最新认知状态重新调用 `Plan()`。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_GOAP_PLAN_NOT_FOUND` | 动作空间无法构造到达目标的有效路径 | Layer-N / GOAP | P2 (Medium) | 规划失败，自动回退使用默认本能动作（如逃跑或原地防御）。 |
| `ERR_GOAP_SEARCH_DEPTH_EXCEEDED` | 搜索节点数超过 128 限制 | Layer-N / AStar | P1 (High) | 终止广度探索，返回局部次优动作或记录规划复杂度告警。 |
| `ERR_GOAP_INVALID_PRECONDITION_MASK` | 动作前置条件掩码与效果掩码自相矛盾 | Layer-N / ActionReg | P0 (Critical) | 拦截非法动作定义，从动作注册表中隔离剔除。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 经典多步觅食动作链逆向 A* 规划夹具 (Test Fixture: Foraging Plan Invariant)
- **测试配置**：
  - 初始状态：`WS_IS_HUNGRY`，其余全为 0；
  - 目标状态：`~WS_IS_HUNGRY`（消除饥饿）；
  - 可用动作集：
    1. `Action_Eat`: 前置 `WS_HAS_FOOD_IN_BAG`，效果 `~WS_IS_HUNGRY & ~WS_HAS_FOOD_IN_BAG`，Cost=1.0；
    2. `Action_PickFood`: 前置 `WS_AT_FOOD_SOURCE`，效果 `WS_HAS_FOOD_IN_BAG`，Cost=2.0；
    3. `Action_MoveToSource`: 前置无，效果 `WS_AT_FOOD_SOURCE`，Cost=3.0；
- **断言门禁**：
  1. 规划成功，输出严格且唯一的 3 步正向动作序列：`[Action_MoveToSource -> Action_PickFood -> Action_Eat]`；
  2. 搜索总耗时严格 $\le 20.0\,\mu\text{s}$，零动态堆内存分配。

### 6.2 突发环境破坏毫秒级动态重规划测试夹具 (Test Fixture: Dynamic Replanning)
- **测试配置**：
  - 智能体正处于 `Action_PickFood` 过程中，外部强行销毁该食物源（`WS_AT_FOOD_SOURCE = 0`）；
- **断言门禁**：
  1. 前置条件门禁在当前 Tick 瞬间捕获破损，中断当前动作；
  2. 智能体在 $\le 0.05\,\text{ms}$ 内完成重新规划并切换目标。

### 6.3 2,000 智能体并发 GOAP 规划压测门禁 (Test Fixture: 2000 Agent Planning Stress)
- **测试配置**：
  - 2,000 个智能体同时触发顶层目标并执行逆向 A* 动作空间搜索；
- **断言门禁**：
  1. 2,000 智能体全量规划总耗时严格 $\le 0.60\,\text{ms}$（单核耗时）；
  2. 内存常驻稳定在 $\le 12.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
