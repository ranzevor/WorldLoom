# [WorldLoom-SPEC-LLD-P02] Layer-P 三方语义 Patch 合并与因果冲突仲裁引擎详细设计说明书 (Three-Way Semantic Patch Merge & Causal Conflict Arbitration Engine - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-P02`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/15-persistence-replay-versioning.md`, `docs/design/21-time-causality-model.md`, `docs/design/03-kernel-world-algebra.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-003 §4]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-LLD-K06 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-P01 §1~§4]`  

---

## 1. 三方语义 Patch 合并代数模型 (Three-Way Semantic Diff & Monoid Merge Formalism)

### 1.1 状态代数差分与合流方程 (Three-Way State Fusion Formalism)
设主干分支（Trunk）与推演分支（Branch）源自共同的历史祖先快照 $S_{\text{base}}$，在各自独立演化 $T_{\text{trunk}}$ 与 $T_{\text{branch}}$ 时间步后，两分支相对于基准的语义差异补丁集分别为：

$$\Delta_{\text{trunk}} = S_{\text{trunk}} \ominus S_{\text{base}}, \quad \Delta_{\text{branch}} = S_{\text{branch}} \ominus S_{\text{base}}$$

三方语义合并的目标是求得一致的目标合流状态 $S_{\text{merged}}$：

$$S_{\text{merged}} = S_{\text{base}} \oplus \text{Merge}\left( \Delta_{\text{trunk}}, \Delta_{\text{branch}} \right)$$

```
                                [ 基准快照 S_base ]
                                         │
                   ┌─────────────────────┴─────────────────────┐
                   ▼                                           ▼
       [ 主干演化 S_trunk ]                       [ 平行推演 S_branch ]
       (Δ_trunk = S_trunk ⊖ S_base)               (Δ_branch = S_branch ⊖ S_base)
                   │                                           │
                   └─────────────────────┬─────────────────────┘
                                         ▼
                 [ 三方语义合并算子 Merge(Δ_trunk, Δ_branch) ]
                                         │
                                         ▼
                            [ 最终合流状态 S_merged ]
```

---

该合流方程构造候选。来源、目标、共同基线及差分使用确切世界语境和定义版本，正式采用按[分支成果契约](../../docs/design/21-time-causality-model.md#9-成果采用计划与共同约束)检查完整依赖、身份、资源、预约、义务及因果。字段处理结果、世界语义检查和正式采用分别交付。

## 2. 字段候选分类与适用条件

对于实体 $e$ 的组件 $C$ 内部字段偏移 $f$：

| 主干变更 | 分支变更 | 字段适用条件 | 候选处理 | 继续检查 |
|---|---|---|---|---|
| 修改为目标值 | 未修改 | 模式、身份和源前提有效 | 生成目标侧字段候选 | 相关查询、约束及来源 |
| 未修改 | 修改为目标值 | 模式、身份和源前提有效 | 生成来源侧字段候选 | 目标当前条件及保留项 |
| 增量一 | 增量二 | 字段显式允许对应加法配置 | 按声明的类型、单位、顺序及溢出规则组合增量 | 来源独立性、资源额度、预约及共同约束 |
| 位或掩码一 | 位或掩码二 | 字段显式声明位或及各位含义 | 形成位或候选 | 互斥位、生命周期和共同约束 |
| 覆盖目标值一 | 覆盖目标值二 | 同一模式下类型、单位及值相等 | 合并值并保留双方来源 | 身份、因果及各来源义务 |
| 覆盖目标值一 | 覆盖目标值二 | 同一模式下目标值不同 | 按显式裁定配置形成候选或冲突 | 裁定范围及世界约束 |
| 字段修改 | 对侧销毁实体 | 核对持久身份及生命周期 | 形成生命周期冲突或具名迁移候选 | 身份映射、相关关系与义务 |


---

## 3. 紧凑数据结构与内存排布 (Merge Structures & Memory Layout)

### 3.1 补丁项与合并结果头结构体 (PatchMergeItemPOD: 32 Bytes)

```cpp
enum class MergeActionType : uint8_t {
    ACTION_ACCEPT_TRUNK   = 0x01, // 采纳主干修改
    ACTION_ACCEPT_BRANCH  = 0x02, // 采纳分支修改
    ACTION_MONOID_ADD     = 0x03, // 可交换标量累加
    ACTION_BITWISE_OR     = 0x04, // 状态位掩码合并
    ACTION_HARD_CONFLICT  = 0x05  // 硬冲突 (需仲裁或中止)
};

#pragma pack(push, 1)
struct alignas(32) PatchMergeItemPOD {
    uint32_t        entity_idx;          // 目标实体槽位索引 (4B)
    uint32_t        entity_gen;          // 实体代际验证 (4B)
    uint16_t        component_type_id;   // 组件类型 ID (2B)
    uint16_t        field_offset;        // 字段字节偏移 (2B)
    MergeActionType action_type;         // 合并操作分类 (1B)
    uint8_t         conflict_reason;     // 冲突原因枚举 (0: NONE, 1: VALUE_DIVERGE, 2: DELETE_MODIFY) (1B)
    uint16_t        reserved_flags;      // 标志位 (2B)
    union {
        float       val_f32;
        int64_t     val_i64;
        uint64_t    val_u64;
    } merged_value;                      // 合并后计算出的数值载荷 (8B)
    uint8_t         reserved_padding[8]; // 填充补齐至 32 字节 (8B)
};
static_assert(sizeof(PatchMergeItemPOD) == 32, "PatchMergeItemPOD must be exactly 32 bytes");
static_assert(alignof(PatchMergeItemPOD) == 32, "PatchMergeItemPOD must have 32-byte alignment");

struct alignas(64) MergeResultHeaderPOD {
    uint64_t base_checkpoint_id;         // 共同基准快照 ID (8B)
    uint64_t trunk_checkpoint_id;        // 主干快照 ID (8B)
    uint64_t branch_checkpoint_id;       // 分支快照 ID (8B)
    uint32_t total_diff_items;           // 涉及的差异字段总数 (4B)
    uint32_t auto_resolved_items;        // 自动成功合并字段数 (4B)
    uint32_t hard_conflict_items;        // 硬冲突字段数 (4B)
    uint8_t  final_merge_status;         // 合并状态 (0: SUCCESS, 1: CONFLICT_ABORT) (1B)
    uint8_t  reserved_padding[27];       // 严格填充补齐至 64 字节 (27B)
};
static_assert(sizeof(MergeResultHeaderPOD) == 64, "MergeResultHeaderPOD must be exactly 64 bytes");
#pragma pack(pop)
```

---

## 4. 候选构造与正式采用算法契约

字段合并器按完整输入构造拥有型候选，采用由世界服务完成。

1. 固定源、目标、共同基线、定义及字段模式、身份映射和所选组合政策，检查相应引用与读取权限。
2. 按持久对象身份和字段语义引用组织键。紧凑槽位通过实际语境及代际映射解析，类型、单位、运算与原始载荷分别核对。
3. 核对排序、键唯一性和同字段操作序列。重复键按声明方法归一化或返回具体错误，数值运算按字段类型处理有限性、溢出、取整及顺序。
4. 预先核对输出容量及大小运算，在独立候选中处理双方公共项和各自全部尾部。空输入、单侧输入及容量失败有明确结果，失败保护旧候选和目标世界。
5. 按第 2 节生成字段候选，保存双方操作及来源。相同载荷按各自模式与运算解释，SET、ADD 及其他操作保留其差异。
6. 形成完整目标候选，检查相关查询、资源来源及额度、预约、关系、义务、对象生命周期和因果条件。需要领域能力时调用确切检查能力，冲突定位到实际含义。
7. 返回字段处理、世界语义检查和准备阶段。采用服务再核对目标当前基线、相关依赖、有效政策、决定及权限，记录实际采用决定、世界结果和保存阶段。

紧凑结构中的字段处理状态对应其声明的阶段，完整语义报告及世界采用回执另行关联。紧凑载荷超出其类型或表示范围时，选择支持该模式的完整候选接口或返回具体缺项。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_MERGE_HARD_CONFLICT_DETECTED` | 双方覆盖值不同且所声明配置无法裁定 | Layer-P / Merger | P1 (High) | 返回字段冲突及来源，保留目标已采用边界。 |
| `ERR_MERGE_BASE_ANCESTOR_MISMATCH` | 声明的共同基线与任一侧的实际历史或定义语境不相容 | Layer-P / VersionTree | P0 (Critical) | 返回具体来源或语境冲突，保留双方边界。 |
| `ERR_MERGE_DELETE_MODIFY_CONFLICT` | 字段修改与对侧实体生命周期差异缺少可用映射或裁定 | Layer-P / Merger | P1 (High) | 返回实际身份、生命周期及关联约束，保留目标边界。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 无冲突独立字段三方合并测试夹具 (Test Fixture: Clean Disjoint Merge)

本夹具声明两项变化在完整依赖上独立，定义相容、相关约束及采用条件满足。`ExecuteMerge` 的紧凑状态表示字段处理结果，正式采用另取世界回执。

- **测试配置**：
  - Base 状态：`Health = 100, Position = (0, 0)`；
  - Trunk 演化：`Health = 80, Position = (0, 0)`；
  - Branch 演化：`Health = 100, Position = (10, 20)`；
  - 执行 `ExecuteMerge()`；
- **断言门禁**：
  1. 合流候选精确包含 `Health = 80` 与 `Position = (10, 20)`。
  2. `hard_conflict_items == 0`，`final_merge_status == 0`（SUCCESS）。

### 6.2 标量增量加法幺半群自动合流测试夹具 (Test Fixture: Monoid Additive Fusion)

本夹具使用精确整数，字段显式允许相加，世界允许导入两笔独立发行来源的金币增量，来源额度、总量及其他约束满足，类别政策配置为自动采用。

- **测试配置**：
  - Base 状态：`Gold = 100`；
  - Trunk 演化：追加 `ADD_SCALAR: +20`（Trunk 状态 120）；
  - Branch 演化：追加 `ADD_SCALAR: +30`（Branch 状态 130）；
- **断言门禁**：
  1. 合流状态 `Gold` 精准等于 $100 + 20 + 30 = 150$；
  2. 字段候选标记 `ACTION_MONOID_ADD`，保存独立来源及共同检查，实际采用记录有效政策及世界结果。

在另一夹具中，公共基线为 `Gold=100`、库存 30，两个分支各从库存转出 20，分别为 `Gold=120`、库存 10。叠加候选为 `Gold=140`、库存 -10，违反库存非负约束。语义检查返回资源冲突，目标实际边界为 `Gold=120`、库存 10。

### 6.3 硬冲突严格拦截与诊断报告测试夹具 (Test Fixture: Hard Conflict Abort)

本夹具对不同阵营覆盖值配置为冲突，并记录共同基线及双方完整来源。

- **测试配置**：
  - Trunk 将角色阵营覆盖修改为 `FACTION_A`；
  - Branch 将角色阵营覆盖修改为 `FACTION_B`；
- **断言门禁**：
  1. `ExecuteMerge()` 严格返回 `final_merge_status == 1`（CONFLICT_ABORT）；
  2. `hard_conflict_items == 1`，报告实际冲突及双方来源，目标已采用边界可继续查询。

### 6.4 10,000 实体差分补丁流式三方合并压测门禁 (Test Fixture: 10k Patches Merge Stress)
- **测试配置**：
  - Trunk 包含 5,000 条实体补丁，Branch 包含 5,000 条实体补丁（混合无冲突与标量增量）；
- **断言门禁**：
  1. 10,000 条补丁流式三方合并全量比对与合流总耗时严格 $\le 0.45\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 4.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。

本性能夹具固定字段模式、独立来源和有界约束，目标覆盖其实际检查范围。新增共享查询或领域能力时，在对应世界负载下固定预算。边界夹具覆盖空输入、单侧尾部、容量不足、重复键、不同字段类型、SET 与 ADD 的同载荷差异、句柄槽位复用及采用前相关依赖变化，来源和目标结果按真实阶段核对。
