# [WorldLoom-SPEC-LLD-N05] Layer-N 最小充分叙事树详细设计说明书 (Minimum Sufficient Narrative Tree - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-N05`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/08-narrative-llm-system.md`, `docs/design/22-epistemic-knowledge-model.md`, `docs/design/09-character-and-agent-system.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-005]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-N05]`, `[Ref: WorldLoom-SPEC-REQ-004 §5]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-006 §1~§3]`  

---

## 1. 最小充分叙事树 (MSNT) 拓扑模型与事实根节点架构 (MSNT Topology & Fact-Rooted Hierarchy)

### 1.1 树拓扑层次结构与节点分类 (Hierarchy & Node Types)
叙事层使用最小充分叙事树（Minimum Sufficient Narrative Tree, MSNT）组织局部状态与历史锚点、未决分支和候选结果。世界依赖和情节来源可形成图，树视图保留所引用世界、分支、修订及读取范围。

```
[ Root Fact Nodes (物理事实根节点) ] ── (只读锚定 Layer-K FactStore: 如国王遇刺、城堡沦陷)
                    │
                    ├─────────────────────────────────────────────┐
                    ▼                                             ▼
[ Branch Choice Node A: 和平谈判未决分支 ]     [ Branch Choice Node B: 密谋复仇未决分支 ]
(前置事实约束: 使节存活 IS_ALIVE == true)       (前置事实约束: 拥有金币 WEALTH >= 500)
                    │                                             │
                    ▼ (满足触发条件)                               ▼ (条件被物理破坏: 使节被杀)
[ Leaf Outcome Node: 达成停火协议 ]             [ Pruned Branch: 分支自动修剪灭活 ]
                    │
                    ▼ (事实坍缩: 提交 OCC 生成新 Fact)
[ 新的固化事实根节点 New Root Fact ]
```

### 1.2 输出类别与采用条件

生成任务声明作者提案、角色意图、声称、叙述或世界补全模式。角色可以表达误解和谎言，交流事件保存发言者、受众与来源。玩家已发生结果叙述依据获授权的采用结果，世界变化经规则结算。

新人物、地点及事件按作者配置的类别政策自动采用或人工确认，保留已有身份、资源、规则与历史。检查失败返回具体冲突，候选保持原模式。采用路径见[生成契约](../../docs/design/08-narrative-llm-system.md)。

---

## 2. 未决剧情分支状态机与紧凑内存排布 (Unresolved Threads FSM & Memory Layout)

### 2.1 紧凑叙事树节点结构体 (MSNTNodePOD: 64 Bytes)

```cpp
enum class MSNTNodeType : uint8_t {
    NODE_ROOT_FACT       = 0x01, // 指定语境的已采用状态或历史锚点
    NODE_BRANCH_CHOICE   = 0x02, // 未决剧情选择与冲突分支
    NODE_LEAF_OUTCOME    = 0x03, // 候选结局节点 (满足条件可坍缩)
    NODE_PRUNED_INACTIVE = 0x04  // 物理条件破坏已修剪灭活节点
};

enum class MSNTNodeState : uint8_t {
    STATE_ACTIVE         = 0x01, // 分支活跃正在推演
    STATE_PENDING_COMMIT = 0x02, // 结局已触发等待 OCC 事务提交
    STATE_COMMITTED_FACT = 0x03, // 已坍缩固化为权威事实
    STATE_PRUNED_DEAD    = 0x04  // 已被修剪废弃
};

#pragma pack(push, 1)
struct alignas(64) MSNTNodePOD {
    uint32_t     node_id;                // 节点全局唯一编号 (4B)
    uint32_t     parent_node_id;         // 父节点编号 (根节点为 UINT32_MAX) (4B)
    MSNTNodeType node_type;              // 节点类型枚举 (1B)
    MSNTNodeState state;                 // 节点状态枚举 (1B)
    uint16_t     required_facts_count;   // 前置必要事实约束数量 (2B)
    float        branch_prior_prob;      // 分支先验概率分布权重 (4B)
    uint32_t     associated_fact_id;     // 关联的底层物理事实 ID (4B)
    uint64_t     premise_condition_mask; // 前置符号条件位掩码 (8B)
    std::array<uint16_t, 12> summary_tokens; // 剧情梗概紧凑 Token 序列 (24B)
    uint64_t     created_world_rev;      // 节点创建时的世界版本时钟 (8B)
    uint32_t     reserved_padding;       // 对齐填充 (4B)
};
#pragma pack(pop)
static_assert(sizeof(MSNTNodePOD) == 64, "MSNTNodePOD must be exactly 64 bytes");
static_assert(alignof(MSNTNodePOD) == 64, "MSNTNodePOD must have 64-byte alignment");
```

### 2.2 定长 256 节点叙事树容器 (MSNTTreeContainer)

```cpp
template <uint32_t kMaxNodes = 256>
class alignas(64) MSNTTreeContainer {
public:
    MSNTTreeContainer() : count_(0) {}

    [[nodiscard]] MSNTNodePOD* FindNode(uint32_t node_id) noexcept {
        for (uint32_t i = 0; i < count_; ++i) {
            if (nodes_[i].node_id == node_id) return &nodes_[i];
        }
        return nullptr;
    }

    [[nodiscard]] bool AddNode(const MSNTNodePOD& node) noexcept {
        if (count_ >= kMaxNodes) return false;
        nodes_[count_++] = node;
        return true;
    }

    [[nodiscard]] std::span<MSNTNodePOD> GetNodes() noexcept {
        return std::span<MSNTNodePOD>(nodes_.data(), count_);
    }

private:
    std::array<MSNTNodePOD, kMaxNodes> nodes_;
    uint32_t count_;
};
```

---

## 3. 剧情分支评估、修剪与事实坍缩算法 (Branch Evaluation, Pruning & Fact Collapse)

### 3.1 叙事分支遍历与物理条件修剪算法 (Branch Pruning Algorithm)

```cpp
void EvaluateAndPruneBranches(
    MSNTTreeContainer<256>& tree,
    uint64_t current_world_state_mask,
    uint64_t current_world_state_values
) noexcept {
    auto nodes = tree.GetNodes();

    for (auto& node : nodes) {
        if (node.state != MSNTNodeState::STATE_ACTIVE) continue;

        if (node.node_type == MSNTNodeType::NODE_BRANCH_CHOICE) {
            // 校验分支的前提条件是否仍然与当前物理世界状态兼容
            uint64_t mask = node.premise_condition_mask;
            if ((current_world_state_values & mask) != (current_world_state_mask & mask)) {
                // 物理前提条件已被破坏 (如关键 NPC 死亡、关键道具损坏) -> 触发递归修剪
                PruneBranchSubtree(tree, node.node_id);
            }
        }
    }
}

void PruneBranchSubtree(MSNTTreeContainer<256>& tree, uint32_t root_node_id) noexcept {
    auto nodes = tree.GetNodes();
    for (auto& node : nodes) {
        if (node.node_id == root_node_id || node.parent_node_id == root_node_id) {
            node.node_type = MSNTNodeType::NODE_PRUNED_INACTIVE;
            node.state = MSNTNodeState::STATE_PRUNED_DEAD;
        }
    }
}
```

### 3.2 候选结局与世界采用

| 阶段 | 处理与结果 |
|---|---|
| 候选就绪 | 叶节点引用生成任务、输出类别、基础修订和所需变化 |
| 检查与审核 | 按当前依赖、权限、规则及内容类别政策处理，必要时等待人工确认 |
| 提交 | 使用稳定业务键将类型化候选或行动意图交给世界运行时 |
| 结算结果 | 读取实际采用回执，取得真实世界、分支、结果修订与事件引用 |
| 更新叙事状态 | 仅已采用结果建立对应历史锚点，被拒绝、等待与未知结果保持各自状态 |

重复处理原业务键读取已有回执。内存树中的紧凑事实索引指向完整的世界语境和事件记录，保存恢复时保留该映射与生成采用结果。

---

## 4. 模式化上下文与来源

上下文分别标注已采用状态、历史、观察、角色信念、声称和未采用候选。每项记录保留其世界、分支、时间、修订与来源，并按任务和接收者过滤。

角色对白可依据角色认知表达国王仍然活着，世界状态继续保存实际结果。玩家已发生结果叙述只描述其视角可知的结果。作者要求新人物或地区时，生成任务读取保留约束并提出候选，再按内容政策采用。模型选择、预算和超时语义见[模型契约](../../docs/design/07-driver-algorithm-framework.md)。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_MSNT_FACT_CONTRADICTION` | 当前输出模式下的候选与已确定含义冲突 | Layer-N / MSNT Guard | P2 (Medium) | 返回冲突对象、语境与来源，保留世界状态，按配置修改候选或选择替代反馈。 |
| `ERR_MSNT_TREE_DEPTH_EXCEEDED` | 参考树配置的分支深度超过 8 级 | Layer-N / MSNT | P1 (High) | 保留因果引用，形成可展开的叙事摘要或拒绝新增视图节点，世界义务继续按原记录处理。 |
| `ERR_MSNT_NODE_CAPACITY_EXCEEDED` | 单叙事树节点总数达到 256 上限 | Layer-N / MSNT | P1 (High) | 清理已灭活的 PRUNED 节点，释放槽位供新分支使用。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实剧情分支依据物理事实自动修剪夹具 (Test Fixture: Dynamic Branch Pruning)
- **测试配置**：
  1. 创建根事实：`Mission_Target` 处于存活状态；
  2. 挂载未决分支 `Branch_A`（前提：`Target_Alive == 1`，目标：谈判结盟）；
  3. 模拟底层物理战斗使 `Mission_Target` 死亡（`Target_Alive = 0`）；
  4. 调用 `EvaluateAndPruneBranches()`；
- **断言门禁**：
  - `Branch_A.node_type == NODE_PRUNED_INACTIVE` 且 `state == STATE_PRUNED_DEAD`；
  - 修剪判定耗时严格 $\le 5.0\,\mu\text{s}$。

### 6.2 事实坍缩与 OCC 事务联动固化测试夹具 (Test Fixture: Fact Collapse Invariant)
- **测试配置**：
  - 触发叶结局节点 `Leaf_PeaceAccord`，调用 `CollapseLeafOutcomeToFact()`；
- **断言门禁**：
  1. 已采用结果的叶节点关联实际事件与结果修订，再转为 `NODE_ROOT_FACT` 与 `STATE_COMMITTED_FACT`。
  2. 世界拒绝或结果未知时保持对应状态，重复处理原业务键不重复采用。
  3. 保存恢复后，紧凑锚点仍能解析到同一世界、分支、修订和历史记录。

### 6.3 100 棵叙事树高频并发评估压测门禁 (Test Fixture: 100 MSNT Trees Stress)
- **测试配置**：
  - 同时维护 100 棵真实剧情树（每棵 64 个活跃分支节点，总内存常驻 $100 \times 16\text{KB} = 1.6\text{MB}$）；
  - 单帧执行全量 100 棵树的条件匹配与修剪评估；
- **断言门禁**：
  1. 100 棵树全量评估总耗时严格 $\le 0.30\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 4.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
