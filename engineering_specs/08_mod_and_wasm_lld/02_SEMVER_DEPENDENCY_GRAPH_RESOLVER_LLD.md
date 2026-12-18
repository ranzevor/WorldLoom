# [WorldLoom-SPEC-LLD-M02] Layer-M SemVer 语义化版本约束求解器与依赖拓扑解析详细设计说明书 (SemVer Dependency Graph Resolver & Topological Sorter - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-M02`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/12-mod-plugin-world-package.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/07-driver-algorithm-framework.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-M01]`, `[Ref: WorldLoom-SPEC-REQ-002 §3.1]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-003 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-M01 §1~§4]`  

---

## 1. SemVer 语义化版本约束代数模型 (SemVer Constraint Algebra)

本文定义三元版本区间与无环加载依赖的参考解析。目录候选按实际可用版本及所选版本的全部依赖求解，运行读取确切锁定集，语义匹配与共同约束按[27 号契约](../../docs/design/27-world-composition-and-conformance.md#4-使用方的能力需求)检查。

固定锁定集核对确切版本、内容身份及其依赖。草稿求解按声明的选择政策处理完整依赖，需要时回退到其他候选赋值。缺少目录版本、约束冲突及本加载配置不支持的依赖结构分别返回实际原因。模型运行反馈和耦合按[模型协作契约](../../docs/design/07-driver-algorithm-framework.md#5-模型组合与依赖)组织。

具体候选、方向、适配、报告及升级轨迹见 [EX-COMPAT-01 至 09](../../docs/design/30-contrasting-world-specifications.md#11-语义兼容与应用升级场景)。

### 1.1 版本元组与全序关系代数形式化 (SemVer Ordering Axiom)
在 WorldLoom 扩展层（Layer-M），每个 Mod 插件声明其唯一标识 $ModID \in \mathbb{N}$ 与语义版本号 $v = \langle M, m, p \rangle \in \mathbb{N}^3$（主版本号 Major、次版本号 Minor、修订号 Patch）：

- **全序偏序比较公理**：
  $$v_1 < v_2 \iff (M_1 < M_2) \lor (M_1 = M_2 \land m_1 < m_2) \lor (M_1 = M_2 \land m_1 = m_2 \land p_1 < p_2)$$
- **语义化版本区间谓词（Constraint Range Predicates）**：
  1. **精确版本（`= v_0`）**：$\mathcal{R}(= v_0) = \{ v \mid v = v_0 \}$；
  2. 使用 **最小版本（`>= v_0`）** 时，范围为 $\mathcal{R}(\ge v_0) = \{ v \mid v \ge v_0 \}$。
  3. 使用 **Caret 候选区间（`^v_0`）** 时，按以下范围选择。
     $$\mathcal{R}(\hat{} \langle M, m, p \rangle) = \begin{cases} \{ v \mid \langle M, m, p \rangle \le v < \langle M+1, 0, 0 \rangle \}, & M > 0 \\ \{ v \mid \langle 0, m, p \rangle \le v < \langle 0, m+1, 0 \rangle \}, & M = 0, m > 0 \\ \{ v \mid \langle 0, 0, p \rangle = v \}, & M = 0, m = 0 \end{cases}$$
  4. 使用 **Tilde 候选区间（`~v_0`）** 时，按以下范围选择。
     $$\mathcal{R}(\sim \langle M, m, p \rangle) = \{ v \mid \langle M, m, p \rangle \le v < \langle M, m+1, 0 \rangle \}$$

- **依赖约束闭包交集（Constraint Intersection）**：
  对于被多个上游 Mod 依赖的目标 Mod $X$，其有效版本必须满足所有依赖约束的交集：
  $$\mathcal{R}_{\text{valid}}(X) = \bigcap_{k=1}^K \mathcal{R}_k(X)$$
  逐项约束交集确定各包候选范围。解析从实际目录为全部相关包选择版本，使所选版本的依赖约束和本配置加载条件共同成立。缺失候选或无法形成相容赋值时，返回具体依赖及版本冲突。

---

## 2. 有向无环图 (DAG) 依赖求解与 Kahn 拓扑排序算法 (Kahn DAG Resolution Pipeline)

```
[ 所有已启用的 Mod 清单与依赖声明 ]
                 │
                 ▼ Step 1: 约束传播与版本交集求解 (PubGrub Constraint Propagation)
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 校验所有 Mod 依赖交集: R_valid(X) != ∅ ──► 选择依赖相容的实际版本 Version_selected            |
+────────────────┬──────────────────────────────────────────────────────────────────────────────────+
                 │ 构造依赖有向图 G = (V, E)
                 ▼ Step 2: 计算各节点入度 InDegree[V]
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 节点入度统计: 依赖其他 Mod 的节点入度 > 0，被依赖的基础 Mod 入度 = 0 (如 Core 核心库)              |
+────────────────┬──────────────────────────────────────────────────────────────────────────────────+
                 │ 将所有 InDegree == 0 的节点压入无锁队列 ZeroInDegreeQueue
                 ▼ Step 3: 执行 Kahn 拓扑排序迭代
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 依次出队并追加至加载序列 LoadOrder，将其指向的下游节点入度减 1; 若减至 0 则入队...               |
+────────────────┬──────────────────────────────────────────────────────────────────────────────────+
                 │ 排序终止判定
                 ▼
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 判定已排序节点数: Count(LoadOrder) == |V| ──► 成功输出标准加载序列 (LoadOrder Pipeline)           |
| 若 Count(LoadOrder) < |V| ──► 存在循环加载依赖 触发 ERR_MOD_CYCLIC_DEPENDENCY 拦截拒绝启动       |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
```

---

## 3. 紧凑数据结构与内存排布 (SemVer Memory Layout & POD Structures)

### 3.1 版本结构体与 Mod 节点清单 (SemVer POD Layout: 64 Bytes Context)

```cpp
#pragma pack(push, 1)
struct SemVerVersionPOD {
    uint32_t major;                      // 主版本号 (4B)
    uint32_t minor;                      // 次版本号 (4B)
    uint32_t patch;                      // 修订版本号 (4B)

    [[nodiscard]] constexpr bool operator<(const SemVerVersionPOD& o) const noexcept {
        if (major != o.major) return major < o.major;
        if (minor != o.minor) return minor < o.minor;
        return patch < o.patch;
    }
    [[nodiscard]] constexpr bool operator==(const SemVerVersionPOD& o) const noexcept {
        return major == o.major && minor == o.minor && patch == o.patch;
    }
    [[nodiscard]] constexpr bool operator<=(const SemVerVersionPOD& o) const noexcept {
        return *this < o || *this == o;
    }
};
static_assert(sizeof(SemVerVersionPOD) == 12, "SemVerVersionPOD must be 12 bytes");

enum class ConstraintOp : uint8_t {
    OP_EXACT = 0x01, // =
    OP_GTE   = 0x02, // >=
    OP_CARET = 0x03, // ^
    OP_TILDE = 0x04  // ~
};

struct ModDependencyEdgePOD {
    uint32_t         target_mod_id;      // 被依赖的目标 Mod 唯一 ID (4B)
    ConstraintOp     constraint_op;      // 约束操作符 (1B)
    uint8_t          reserved_pad[3];    // 对齐填充 (3B)
    SemVerVersionPOD target_version;     // 声明的目标版本 (12B)
};
static_assert(sizeof(ModDependencyEdgePOD) == 20, "ModDependencyEdgePOD must be 20 bytes");

struct alignas(64) ModManifestNodePOD {
    uint32_t            mod_id;          // 本 Mod 唯一 ID (4B)
    SemVerVersionPOD    version;         // 本 Mod 语义版本 (12B)
    uint16_t            dependency_count;// 依赖项数量 (最大 8) (2B)
    uint16_t            load_priority;   // 加载优先级 (2B)
    std::array<ModDependencyEdgePOD, 8> dependencies; // 8 项固定依赖槽位 (160B)
    uint8_t             reserved_padding[36]; // 严格对齐补齐 (36B)
};
#pragma pack(pop)
```

---

## 4. 已选清单检查与加载顺序契约

版本候选求解交付本配置下每个包标识的确切版本及内容引用。加载顺序接口读取已选清单，检查目标依赖、版本谓词及有向加载图，完整服务继续执行语义检查和锁定采用。

| 参考接口 | 输入及结果契约 |
|---|---|
| `SemVerDependencyResolver<kMaxMods>` | 默认容量 256，持有本次已选清单及有界解析工作区，调用方按实例寿命管理 |
| `AddModManifest(node)` | 检查容量、包标识唯一性、依赖数量和约束格式，成功接纳清单，失败交付对应参数或容量原因 |
| `ResolveLoadOrder(out_load_order, out_order_count)` | 对全部已选依赖检查后执行 Kahn 排序，成功交付完整顺序及数量，失败关联缺失依赖、版本冲突或循环加载的具体原因 |
| `CheckVersionConstraint(actual, op, required)` | 按第 1 节的精确、最小、Caret 和 Tilde 谓词计算，不支持的约束类型交付明确错误 |

解析步骤遵循以下条件。

1. 固定本次清单及版本引用，逐项验证依赖格式、数量和目标存在。
2. 对同一目标的全部版本约束共同检查，重复加载边去重后计入度。
3. 依赖先于使用方加载，入度为零的节点进入有界工作队列。互不依赖节点的顺序按配置固定。
4. 排序覆盖全部节点后交付成功结果，未覆盖时定位本加载配置中的依赖环及受影响清单。
5. 检查阶段、候选顺序、语义判定及锁定采用分别记录，已有发布及有效锁定集按其采用边界保留。

零主版本 Caret 依次核对主版本、次版本及对应下界，Tilde 核对主版本、次版本和补丁下界。比较按三元版本定义执行，输入越界或不支持的操作返回具体错误。版本候选赋值、已选清单排序和世界实际采用分别使用其结果及回执。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_MOD_CYCLIC_DEPENDENCY` | Kahn 拓扑排序后存在未解闭环 | Layer-M / Dependency | P0 (Critical) | 拒绝加载形成闭环的全部 Mod，保障服务端启动安全。 |
| `ERR_MOD_VERSION_CONFLICT_UNSAT` | 实际目录及所选版本依赖无法形成满足约束的完整赋值 | Layer-M / SemVer | P1 (High) | 返回冲突版本、缺失候选及依赖来源，保留有效锁定集。 |
| `ERR_MOD_DEPENDENCY_MISSING` | 所声明的目标 `target_mod_id` 未安装 | Layer-M / Registry | P1 (High) | 拒绝加载依赖缺失的 Mod，防止运行时符号未定义。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 多层依赖与 Caret `^` 版本区间检查夹具 (Test Fixture: Caret Constraint Resolution)
- **测试配置**：
  - Mod A 声明依赖 `Core ^1.2.0`；
  - Mod B 声明依赖 `Core ^1.3.0`；
  - 场景中安装 `Core v1.3.4`；
  - 调用 `ResolveLoadOrder()`；
- **断言门禁**：
  1. 判定版本约束成功满足（$1.3.4$ 同时处于 $[1.2.0, 2.0.0)$ 与 $[1.3.0, 2.0.0)$ 交集内）；
  2. 输出加载序列严格为 `Core -> Mod A, Mod B`（Core 位于最前），耗时 $\le 10.0\,\mu\text{s}$。

### 6.2 循环加载依赖检查夹具 (Test Fixture: Cyclic Dependency Invariant)
- **测试配置**：
  - 构造循环依赖：Mod 1 $\to$ Mod 2 $\to$ Mod 3 $\to$ Mod 1；
- **断言门禁**：
  1. `ResolveLoadOrder()` 严格返回 `false`；
  2. 结果定位形成加载环的依赖及清单，保留实际检查阶段。

### 6.3 256 Mod 随机复杂有向拓扑全量压测门禁 (Test Fixture: 256 Mods Resolution Stress)
- **测试配置**：
  - 构造包含 256 个节点、平均每个节点 4 条依赖边的复杂合法 DAG 图；
- **断言门禁**：
  1. 256 个 Mod 全量版本约束校验与 Kahn 拓扑排序总耗时严格 $\le 0.15\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 1.0\text{MB}$，零动态堆内存分配，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
