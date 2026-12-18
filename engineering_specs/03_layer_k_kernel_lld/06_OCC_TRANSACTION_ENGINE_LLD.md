# [WorldLoom-SPEC-LLD-K06] Layer-K 乐观并发事务引擎详细设计说明书 (OCC Transaction Engine - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-K06`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/03-kernel-world-algebra.md`, `docs/design/15-persistence-replay-versioning.md`, `docs/design/21-time-causality-model.md`, `docs/design/26-protocol-normative-specification.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-K07]`, `[Ref: WorldLoom-SPEC-REQ-003 §4]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-LLD-K01 §1~§3]`  

---

## 1. OCC 乐观并发事务代数模型与幺半群定理 (OCC Formal Algebra & Transformation Monoid)

### 1.1 事务状态变换参考表示

本页采用经典状态参考配置描述事务的状态变换，合法输入、组合条件及失败后的边界由[世界代数概览](../../docs/design/03-kernel-world-algebra.md)和[规则契约](../../docs/design/24-rule-constraint-authority-model.md)解释。在声明了闭合组合与幺元的配置中，可用变换复合及恒等映射组织状态推导。

状态投影、观察、完整历史及采用记录分别声明比较范围。状态补丁通过完整候选检查后，由运行所有者在声明边界采用，事务仲裁与世界结果各自交付其真实阶段。

### 1.2 完整依赖及有范围的等价比较

并发候选按完整读取、写入和共同约束判断独立性，覆盖共享资源、关系、集合成员及缺失条件、随机及外部输入、时间、定义及模型和后续事件。原生实体组件读取和写入键进入过滤器，其他必要依赖由运行所有者按相应模式及版本核对。

完整依赖及约束独立时，在所声明的状态或查询投影上比较交换结果。操作身份、观察及历史顺序按各自契约记录，实际采用关联其真实先后和来源。原生 Bloom 判定为可能冲突时按其保守结果处理，完整候选继续满足世界规则和采用条件。

---

## 2. 读写集 256 位 Bloom Filter 空间与内存排布 (Read/Write Set & Bloom Filter Layout)

### 2.1 事务执行上下文结构体 (TransactionContext: 128 Bytes)

```cpp
enum class TransactionState : uint8_t {
    TX_STATE_PENDING    = 0x01, // 事务排队等待中
    TX_STATE_VALIDATING = 0x02, // 正在执行读写冲突验证
    TX_STATE_COMMITTED  = 0x03, // 仲裁通过并提交本管理器记录
    TX_STATE_ABORTED    = 0x04  // 发生冲突回滚
};

#pragma pack(push, 1)
struct alignas(64) TransactionContext {
    uint64_t         tx_id;                 // 事务标识 (8B)
    uint64_t         base_world_revision;   // 事务所基于的历史世界版本号 (8B)
    std::array<uint64_t, 4> read_bloom;     // 读取集 256 位 Bloom Filter (32B)
    std::array<uint64_t, 4> write_bloom;    // 写入集 256 位 Bloom Filter (32B)
    uint16_t         read_entries_count;    // 读取项实体总数 (2B)
    uint16_t         write_entries_count;   // 写入项实体总数 (2B)
    TransactionState state;                 // 事务状态枚举 (1B)
    uint8_t          reserved_flags[3];     // 对齐填充 (3B)
    uint32_t         patches_offset;        // 关联补丁在帧缓冲区中的起始偏移 (4B)
    uint32_t         patches_len;           // 关联补丁总字节数 (4B)
    uint8_t          reserved_padding[28];  // 严格对齐填充至 128 字节 (28B)
};
#pragma pack(pop)
static_assert(sizeof(TransactionContext) == 128, "TransactionContext must be exactly 128 bytes");
static_assert(alignof(TransactionContext) == 64, "TransactionContext must have 64-byte alignment");
```

### 2.2 256 位过滤器接口

当前实现见 [occ_transaction.hpp](../../src/kernel/include/worldloom/kernel/occ_transaction.hpp)。过滤键由实体索引和组件类型构成，经混合后设置 256 位数组中的两个位置。

| 入口 | 行为 |
|---|---|
| `BloomFilter256::Insert` | 将实体组件键加入位图 |
| `Contains` | 检查该键所对应的位是否存在 |
| `Intersects` | 对四组 64 位字作按位求交，交集非零时返回 true |
| `Clear` | 清空位图 |

位图记录实际依赖的过滤信息，代际、集合范围、语义约束及精确依赖由相应世界候选继续检查。误报按所选策略重新读取或重建候选，结果保留实际判定和来源。

---

## 3. 冲突仲裁、因果偏序提交与回滚流水线 (Conflict Arbitration & Commit/Rollback)

### 3.1 历史覆盖与基线检查

`RecentWriteHistoryTracker<64>` 保存确切修订及对应写入位图。基线等于当前修订时无需检查历史区间，空读取位图按该过滤器的快路径处理。非空读取所需间隔超过 64，或窗口中的任一槽位缺少对应修订时，返回冲突。

覆盖完整时，检查基线之后至当前修订的各次写入。循环按有界修订距离遍历，末端修订按其实际范围处理。未来基线由外层验证及提交入口拒绝，完整世界的前置条件和共享约束由运行所有者继续检查。

### 3.2 当前原生入口及职责

| 入口 | 实际行为及结果 |
|---|---|
| `BeginTransaction(tx, custom_tx_id)` | 建立当前基线、事务身份、空读写位图和待处理状态 |
| `RecordRead`、`RecordWrite` | 在合法待处理上下文中记录实际实体组件键及饱和计数 |
| `ValidateTransaction(tx)` | 在管理器锁内检查当前基线、上下文资格和历史冲突，返回实际验证结果 |
| `CommitTransaction(tx, out_new_revision)` | 重新仲裁基线和依赖，检查修订耗尽，成功后推进本管理器修订、记录写历史并交付新修订 |
| `RollbackTransaction(tx)` | 将待处理或验证中的上下文标为已放弃，已提交记录按原结果查询 |

`TransactionContext` 由单个调用者持有。验证与正式提交分别核对当前条件，终态上下文再次提交返回验证错误。业务操作的重试通过上层稳定身份读取已有结果。

原生 `CommitTransaction` 接收事务上下文及可选修订输出，其职责为仲裁及本管理器修订和写历史。完整状态、事件、行动、预约和回执由实际世界运行所有者准备及共同采用，持久保存另按保存契约确认。使用该仲裁能力的集成配置声明其协调、失败和恢复边界，运行入口见[运行 API](../../docs/api/runtime.md)。

---

## 4. 错误及恢复范围

| 原生返回值或阶段 | 条件及结果 | 对应处理 |
|---|---|---|
| `ERR_OCC_CONFLICT` | 历史写入与读取位图相交，或所需窗口覆盖缺失 | 读取当前边界并重新形成完整候选，保存原尝试结果 |
| `ERR_OCC_VALIDATION_FAILED` | 非待处理上下文、无效事务身份或未来基线 | 按实际上下文和原业务操作核对资格及已有结果 |
| `ERR_WORLD_REVISION_EXHAUSTED` | 提交时当前修订已达表示上界 | 保留有效边界，返回所需接续或迁移条件 |
| 世界前置条件未满足 | 规则、资源、关系或其他候选检查失败 | 按相应世界规则交付具体原因及有效状态 |
| 调度队列及等待预算 | 参考队列额度为 16,384，等待预算为 200ms | 按已声明运行及资源政策限流或处理过期，已接纳工作按其实际阶段恢复 |

错误信息及冲突解释按实际接收者视图交付。事务放弃、预约清理、已采用效果的修正和外部补偿分别调用其对应流程，并核对已有结果。

---

## 5. 测试用例与环境 (Conformance Test Fixtures)

### 5.1 真实并发写冲突拦截与无损回滚测试夹具 (Test Fixture: OCC Stale Read Invariant)
- **测试配置**：
  1. 初始状态：世界版本号 $R=100$，实体 $E_1$ 的 `Health.current = 100`；
  2. 事务 $T_A$（基于版本 100 读取 $E_1$）提交修改 `Health.current = 90`，成功提交使世界版本推进至 $R=101$；
  3. 并发事务 $T_B$（仍基于版本 100 读取 $E_1$）试图提交修改 `Health.current = 80`；
- **断言门禁**：
  1. $T_B$ 被 `OCCTransactionEngine` 按该读取冲突拦截，返回 `ERR_OCC_CONFLICT`；
  2. $E_1$ 的状态完好保持为 90（$T_A$ 的提交结果），无任何脏写穿透或状态损坏。

### 5.2 256 位 Bloom Filter 位图快速求交基准测试 (Test Fixture: Bloom Fast Path Benchmark)
- **测试配置**：
  - 构造 1,000,000 对由实际实体组件键生成的 256 位读写集位图，保存原始键集，固定集合规模、重叠比例和随机种子；
  - 循环执行 `BloomFilter256::Intersects()`；
- **断言门禁**：
  1. 单次位图求交与冲突判定平均耗时严格 $\le 8.0\,\text{ns}$；
  2. 误报率（False Positive Rate）严格 $\le 0.01\%$，无任何假阴性（False Negative 恒为 0）。

### 5.3 真实 10,000 TPS 混合事务高通量并发压测门禁 (Test Fixture: 10k TPS OCC Stress)
- **测试配置**：
  - 启动 8 个并发工作线程持续提交非冲突移动与交易事务；
- **断言门禁**：
  1. 系统维持 $\ge 10,000\,\text{TPS}$ 稳定吞吐量；
  2. 单个事务仲裁与版本推进平均耗时 $\le 0.08\,\text{ms}$，P99 延迟 $\le 0.50\,\text{ms}$；
  3. 内存常驻稳定在 $\le 16.0\text{MB}$，零内存碎片与泄漏（AddressSanitizer 检出为 0 字节）。

按[共同采用场景](../../docs/design/30-contrasting-world-specifications.md#25-共同采用与阶段反馈场景)核对完整候选、历史覆盖、未来基线、共享约束及实际阶段，仲裁、世界采用与保存分别交付结果。
