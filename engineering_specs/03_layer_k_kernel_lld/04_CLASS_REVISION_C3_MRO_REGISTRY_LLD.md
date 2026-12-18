# [WorldLoom-SPEC-LLD-K04] Layer-K 不可变类版本与 C3 线性化 MRO 注册表详细设计说明书 (Immutable Class Revision & C3 MRO Registry - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-K04`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/04-world-class-evolution.md`, `docs/design/20-world-meta-model.md`, `docs/design/03-kernel-world-algebra.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-K04]`, `[Ref: WorldLoom-SPEC-REQ-003 §2]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`  

---

## 1. 不可变类版本 (ClassRevision) 内容寻址与内存排布 (ClassRevision Memory Layout)

本规约定义类模式的内容身份及注册适配，完整定义、确切依赖与采用结果遵循[共同定义契约](../../docs/design/20-world-meta-model.md#7-可扩展定义的共同契约)及[第一批逻辑接口](../../docs/design/17-reference-api-and-schema.md#第一批逻辑接口与采用条件)。

### 1.1 内容身份与确切依赖

类定义变更形成新的不可变版本。规范化内容覆盖模式版本、稳定类身份、确切父类与 Trait 修订及其组合顺序、字段类型与单位、默认值及覆写、全部约束、行为、规则和模型绑定。

$$\text{RevisionHash} = \text{SHA256}(\text{CanonicalEncoding}(\text{CompleteDefinition},\ \text{ExactDependencies}))$$

执行时间和请求身份作为来源元数据保存，机器填充字节按适配规则处理。完整定义拥有其字段、依赖和约束记录，注册表中的紧凑元数据引用该定义。发布后内容保持只读，旧定义在其世界、历史和进行中工作仍引用时保持可解析。

### 1.2 紧凑类快照结构体定义 (ClassRevisionPOD: 192 Bytes)

192 字节布局保留现有紧凑适配的字段和容量。确切修订、字段覆写及约束由 §4 的完整定义记录保存。

```cpp
#pragma pack(push, 1)
struct alignas(64) ClassRevisionPOD {
    uint8_t       revision_hash[32];     // 规范内容 SHA-256 哈希标识 (32B)
    uint32_t      class_id;              // 类的逻辑 ID (全局唯一编号) (4B)
    uint16_t      parent_count;          // 直接父类数量 (最大 8) (2B)
    uint16_t      trait_count;           // 混入 Trait 数量 (最大 8) (2B)
    uint16_t      mro_count;             // C3 线性化后继承链总长度 (2B)
    uint16_t      flags;                 // 标志位 (0x01: ABSTRACT, 0x02: FINAL) (2B)
    uint32_t      alignment_pad;         // 对齐填充 (4B)
    ArchetypeMask component_mask;        // 该类挂载的组件原型 256 位位图 (32B)
    std::array<uint32_t, 8> direct_parents; // 直接父类 class_id 列表 (32B)
    std::array<uint32_t, 16> mro_sequence;  // C3 继承顺序列表 (64B)
    uint64_t      created_tick;          // 注册的世界 Tick 时间戳 (8B)
    std::array<uint8_t, 8> reserved_padding; // 保留填充 (8B)
};
#pragma pack(pop)
static_assert(sizeof(ClassRevisionPOD) == 192, "ClassRevisionPOD must be 192 bytes");
static_assert(alignof(ClassRevisionPOD) == 64);
```

---

## 2. C3 超类线性化 (C3 Linearization) 算法形式化推导与实现 (C3 MRO Algorithm)

### 2.1 形式化数学定义与单调性公理 (Formal Definition & Monotonicity)
设类 $C$ 继承自直接基类序列 $B_1, B_2, \dots, B_n$。类 $C$ 的方法解析顺序（Method Resolution Order, MRO）$L(C)$ 定义为包含自身及父类线性化结果的有序列表：

$$L(C) = [C] + \text{merge}\left( L(B_1), L(B_2), \dots, L(B_n), [B_1, B_2, \dots, B_n] \right)$$

- **Merge 算子执行规则**：
  1. 考察候选列表中首个列表的头部元素（head）；
  2. 若该元素未出现在任一工作列表的尾部（tail，即除首元素外的其余部分），则选中并追加到 $L(C)$ 尾部。
  3. 从所有包含该元素的列表中移除该元素；
  4. 重复上述步骤直至所有列表为空（计算成功）或无法找到合法头部元素（判定存在环路或继承歧义，抛出 `ERR_CLASS_MRO_INCONSISTENT`）。

### 2.2 确切修订与有界 C3 计算

完整接口以确切修订引用作为线性化元素。编译读取固定目录快照，取得每个父类与 Trait 的完整依赖及已验证 MRO，再按 §2.1 的 merge 规则计算。Trait 参与组合的顺序保留语义。

紧凑参考适配使用最多 8 个直接来源和 16 个 MRO 元素，基础父类和全部 Trait 共同计入容量。进入工作数组前检查来源数量、每个已有 MRO 长度、目标身份和重复来源，追加候选前检查结果容量。缺失依赖、循环、不一致顺序及容量不足均返回具体诊断，保留调用方原输出。

紧凑布局中的逻辑类标识通过编译上下文映射到唯一确切修订。遇到同一逻辑标识对应多个修订等无法表达的组合时，使用版本化完整接口或返回模式错误。实例化和恢复始终取得完整依赖记录。

---

## 3. 字段约束收紧法则与模式校验 (Constraint Subtyping & Validation)

### 3.1 形式化数学约束 (Subtype Constraint Axiom)
在类继承谱系中，子类字段取值域必须包含于所有适用父类与 Trait 约束的交集。

$$\text{Domain}_{\text{child}}(f) \subseteq \bigcap_{P \in \text{Parents}(C)\cup\text{Traits}(C)} \text{Domain}_{P}(f)$$

- **数值区间收紧**：若父类约束 $f \in [0, 100]$，则子类仅能收紧为 $[10, 80]$，严禁扩大至 $[-10, 150]$；
- **枚举集合收紧**：若父类约束 $f \in \{\text{FIRE}, \text{WATER}, \text{EARTH}\}$，子类仅能重写为子集 $\{\text{FIRE}\}$；
- **违反处理**：若创作者提交的类定义扩大了约束范围，模式校验器立即拦截并返回 `ERR_CONSTRAINT_VIOLATION`。

---

## 4. 类版本注册与快照读取

注册输入为拥有型完整定义、规范化内容、内容标识和对应紧凑元数据。注册按以下顺序完成。

1. 固定并验证全部依赖，检查完整字段、覆写、约束、MRO、规则与模型绑定。
2. 重新计算规范化内容标识，核对提交标识及紧凑元数据与完整定义的对应关系。
3. 在注册发布边界检查同标识记录。完整规范化内容相同则返回已有定义，不同则返回内容冲突并保留原记录。
4. 新记录检查定义存储、依赖索引和紧凑注册容量，准备全部拥有型内容。
5. 原子发布定义、依赖及索引，成功后更新可见目录修订。失败释放本次准备并保留既有注册表。

并发读者取得不可变目录快照或相应读取保护，写者在发布边界串行化并重新检查去重。查询返回与该快照及定义生命周期绑定的引用。完整规范化内容的比较用于内容标识命中后的确认，注册时间等来源元数据按其独立用途保存。

按内容标识查询得到确切定义。按逻辑类标识选择最新修订用于作者的版本选择，调用者将选择结果锁定后再编译。世界恢复、实例化和历史读取使用原确切修订。更换父类或 Trait 修订时重新编译子类，再由草稿发布及实例迁移流程采用。

紧凑注册入口 `RegisterRevision` 校验数组容量，并在标识命中时比较类标识、数量、标志、组件掩码和有效父类及 MRO 元素。创建时间、填充及未使用槽位不参与该比较，冲突返回 `ERR_CLASS_REVISION_CONTENT_CONFLICT`。完整定义的规范化内容比较继续由本节的完整注册接口承担。

紧凑读取可将 `GetCount()` 返回值传入 `FindLatestByClassId(class_id, published_count)`，取得该发布范围内的最新记录。追加版本不改变旧范围的查询结果，`FindByHash` 和最新版本查询只返回已发布记录。`Clear` 仅在没有并发读写者和有效引用时调用。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_CLASS_MRO_INCONSISTENT` | 类的多重继承结构无法通过 C3 线性化 | Layer-K / ClassLoader | P1 (High) | 拒绝该类注册，返回继承冲突节点链报告。 |
| `ERR_CONSTRAINT_VIOLATION` | 子类字段约束或覆写违反任一适用父类或 Trait 约束 | Layer-K / SchemaValidator | P1 (High) | 拦截类注册，拒绝载入非法的 ClassRevision。 |
| `ERR_CLASS_NOT_FOUND` | 查询的内容哈希在注册表中不存在 | Layer-K / Registry | P2 (Medium) | 返回空指针，阻断关联实体的实例化。 |
| `ERR_CLASS_REVISION_CONTENT_CONFLICT` | 紧凑注册入口收到同一内容标识对应的不同有效元数据 | Layer-K / Registry | P1 (High) | 拒绝本次注册，保留已有记录。 |
| `ERR_CLASS_REGISTRY_CAPACITY_EXCEEDED` | 注册类版本总数超过 4,096 静态上限 | Layer-K / Registry | P0 (Critical) | 拦截新类发布，触发告警并维持既有类稳定运行。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 经典菱形多重继承 C3 线性化测试夹具 (Test Fixture: Diamond Inheritance MRO)
- **测试配置**：
  - 构造类继承关系：`O`（基类），`A(O)`，`B(O)`，`C(A, B)`；
  - 调用 `ComputeC3Linearization(C, [A, B])`；
- **断言门禁**：
  1. `MROResult.success == true` 且 `count == 4`；
  2. 输出解析顺序严格为 `[C, A, B, O]`（误差 0，完全符合 Python/C3 规范标准）。

### 6.2 约束收紧法则校验测试夹具 (Test Fixture: Constraint Subtyping Validation)
- **测试配置**：
  - 父类 `ParentClass` 定义字段 `health` 范围为 $[0, 100]$；
  - 子类 `SubClass_Invalid` 试图重写 `health` 范围为 $[-10, 100]$；
- **断言门禁**：
  - 模式校验器精准判定越界，返回 `ERR_CONSTRAINT_VIOLATION`，拒绝注册。

### 6.3 4,096 类版本大容量注册表高通量并发查询压测 (Test Fixture: 4096 Class Registry Stress)
- **测试配置**：
  - 装填 4,096 个真实 `ClassRevisionPOD` 快照；
  - 8 线程并发执行 1,000,000 次按哈希与 ClassId 查找；
- **断言门禁**：
  1. 单次查询平均耗时严格 $\le 30.0\,\text{ns}$；
  2. 物理内存常驻稳定在 $\le 8.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。

### 6.4 Trait 约束与依赖身份

- 基础类允许字段范围 0–100、Trait 允许 0–10，子类要求 0–80 时拒绝，要求 0–5 时通过相应检查。
- 显式选择父类新修订后，子类的内容标识反映组件、约束和行为等有效定义变化。旧实例保留其原锁定集。
- 同标识相同规范化内容重复注册返回已有定义，同标识不同内容返回冲突。
- 并发注册相同内容只发布一个定义，容量不足或分配失败保留原目录。
- 覆写、约束、确切依赖和模型绑定经过保存恢复后保持一致。
- 验证 8 个直接来源、16 个 MRO 元素的合法边界及超容量输入，完整接口按自身配置处理更大定义。

产品场景见 [EX-CREATE-08](../../docs/design/30-contrasting-world-specifications.md)，编译入口见 [N07](../04_layer_n_narrative_lld/07_NATURAL_LANGUAGE_CLASS_COMPILER_LLD.md)。
