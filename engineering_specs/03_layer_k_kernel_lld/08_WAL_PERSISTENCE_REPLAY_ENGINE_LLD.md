# [WorldLoom-SPEC-LLD-K08] Layer-K WAL 预写日志与确定性重放引擎详细设计说明书 (WAL Persistence & Deterministic Replay Engine - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-K08`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/15-persistence-replay-versioning.md`, `docs/design/03-kernel-world-algebra.md`, `docs/design/16-observability-benchmark-security.md`, `docs/design/21-time-causality-model.md`, `docs/design/32-world-runtime-persistence-contract.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-K10]`, `[Ref: WorldLoom-SPEC-REQ-002 §2.1, §4]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §3]`, `[Ref: WorldLoom-SPEC-LLD-K06 §1~§3]`  

---

## 0. 格式、配置与采用边界

本页规定原生 `WAL1` 标量补丁日志参考配置，公开入口见 [wal_persistence.hpp](../../src/kernel/include/worldloom/kernel/wal_persistence.hpp)。保存服务为实际世界选择确切格式、版本、检查点来源、I/O 模式及恢复额度，并保留相应世界、分支、定义与操作关联。

| 格式与配置 | 保存及读取对象 | 恢复结果与边界 |
|---|---|---|
| `WAL1` 原生补丁日志 | 本页的原生帧头、标量 `AtomicComponentPatch` 和检查点元数据 | 完整扫描成功后交付补丁候选和恢复修订，正式世界采用由运行所有者执行 |
| `WLC1` 世界检查点 | 所选 `SCALAR` 或 `RELATIONS` 配置的完整检查点 | 解码并核对语义及实际安装后恢复完整边界，具体字段与版本见[持久化 API](../../docs/api/persistence.md#2-版本化格式) |
| `WLJ1` 世界事件日志 | 每条记录包含完整 `WLC1`，按相同世界、分支和时间域解释 | 逐条验证后恢复最后完整记录，合法未完成尾与完整坏帧分别处理，见[日志契约](../../docs/api/persistence.md#3-保存确认和内存边界) |

`WAL1` 当前按原生 POD 布局处理帧及标量补丁，目标 ABI 和字节序进入该配置的格式兼容条件。跨格式或跨表示使用具名编解码及迁移适配，保留源版本、完整世界含义和恢复检查。所选保存能力同时覆盖[世界保存契约](../../docs/design/32-world-runtime-persistence-contract.md)要求的行动、预约、回执、来源及未决过程，补丁流与检查点元数据分别关联其实际保存范围。

世界采用、日志缓冲接纳、文件写入、同步确认和应用交付分别记录。运行配置声明它们的协调、失败及恢复边界，事务仲裁按[OCC 规格](06_OCC_TRANSACTION_ENGINE_LLD.md#32-当前原生入口及职责)处理，完整采用由世界运行所有者负责。

## 1. WAL 预写日志二进制物理帧格式与 4KB 扇区对齐 (WAL Binary Frame Layout & 4KB Alignment)

### 1.1 NVMe 物理扇区对齐架构公理 (Direct I/O Sector Alignment Invariant)
`WAL1` 帧采用 4096 字节块边界。刷盘缓冲区起始地址、完整帧写入偏移及块长按该边界对齐，帧尾以 `0x00` 填充，并在头部保存有效载荷长度和对齐块长。

POSIX 写入器在平台支持时尝试 `O_DIRECT`，并在可用时使用 `O_DSYNC`，直接 I/O 打开失败后可以按当前原生配置使用普通文件 I/O。Windows 使用二进制 CRT 文件 I/O，文件同步由公共平台能力执行。宿主读取 `IsDirectIO()` 及同步结果，所需能力和性能验收绑定实际 I/O 模式。第 6.1 节固定在真实 POSIX 直接 I/O 配置下测量。

### 1.2 紧凑日志帧头结构体 (WalLogRecordHeader: 48 Bytes)

```cpp
enum class WalRecordType : uint16_t {
    WAL_REC_TX_COMMIT        = 0x0001, // 权威事务原子提交记录
    WAL_REC_CHECKPOINT_START = 0x0002, // 全量快照检查点开始
    WAL_REC_CHECKPOINT_END   = 0x0003, // 全量快照检查点完成
    WAL_REC_FORK_BRANCH      = 0x0004, // 保留枚举值
    WAL_REC_HEARTBEAT_SYNC   = 0x0005  // 保留枚举值
};

#pragma pack(push, 1)
struct alignas(16) WalLogRecordHeader {
    uint32_t      magic;                 // 魔数 0x57414C31 ('WAL1') (4B)
    WalRecordType record_type;           // 记录类型枚举 (2B)
    uint16_t      record_flags;          // 当前格式必须为 0 (2B)
    uint64_t      transaction_id;        // 文件内事务身份 (8B)
    uint64_t      world_revision;        // 提交后的世界版本时钟 (8B)
    uint64_t      timestamp_utc_ns;      // UTC 来源时刻 (8B)
    uint32_t      payload_bytes_len;     // 紧随其后的有效补丁载荷字节数 (4B)
    uint32_t      aligned_block_len;     // 包含头部与填充的 4KB 对齐总字节数 (4B)
    uint32_t      checksum_crc32;        // 覆盖 Header 前 36 字节与 Payload (4B)
    uint32_t      reserved_padding;      // 当前格式必须为 0 (4B)
};
#pragma pack(pop)
static_assert(sizeof(WalLogRecordHeader) == 48, "WalLogRecordHeader must be exactly 48 bytes");
static_assert(alignof(WalLogRecordHeader) == 16, "WalLogRecordHeader must align to 16 bytes");
```

读取器接受事务、检查点开始和检查点结束记录。世界实例还可写入 WMD1 字段增量（0x0006）、WLC1 完整边界（0x0007）及包含实体、关系、行动、回执与事件的状态增量（0x0008）。恢复状态增量时核对事务序号、实例地址、基准修订和目标修订。事务身份及修订为非零值，检查点记录的事务身份为零。事务载荷按 `AtomicComponentPatch` 大小整除，并逐项检查类型、运算及保留位。

`ComputeWalRecordCRC32` 对头部前 36 字节与有效载荷计算校验，块长和保留字段另外执行结构检查。`timestamp_utc_ns` 保存来源时刻，版本顺序使用事务及修订规则。当前记录上限为 2 MiB，对齐块长必须与头部及有效载荷计算出的规范块长相等。

---

## 2. 环形双缓冲异步刷盘流水线 (Asynchronous Double-Buffered Direct I/O)

### 2.1 4KB 物理对齐双缓冲区容器 (AlignedDoubleBuffer)

`AlignedDirectIOBuffer<2097152>` 持有两个各 2 MiB 的 4096 字节对齐缓冲区。构造失败后 `IsAllocated()` 返回 false，已取得的内存释放。复制禁用，移动转移缓冲区所有权。

`AppendRecord` 先检查分配状态、载荷容量和对齐后的剩余容量，通过后复制完整帧并填充尾部。失败保留当前游标。`SwapAndGetFlushSpan` 切换活动缓冲区并返回待写切片，调用者在相关缓冲区复用前完成使用。单个缓冲区和 `WalWriter` 由其实际执行所有者串行使用。

### 2.2 写入、刷盘与确认

| 原生入口 | 行为及确认范围 |
|---|---|
| `Open(path, force_truncate=false)` | 打开并完整检查既有文件及序列后建立追加状态。显式截断参数仅用于已获授权的新建或处置操作 |
| `WriteTransaction(tx_id, revision, patches, timestamp)` | 检查标量补丁、容量和序列，构造完整帧并接纳到缓冲区，容量不足时可能执行刷盘 |
| `WriteCheckpoint(revision, metadata, is_start)` | 追加检查点元数据记录并调用刷盘，实际完整检查点通过对应保存服务取得 |
| `Flush()` | 写完待写批次并同步文件，成功后推进确认偏移。失败保留待写批次、描述符和原确认偏移 |
| `GetConfirmedOffset()`、`WalFinalizationReceipt` | 交付已确认偏移、未确认字节、错误及关闭或放弃阶段 |
| `Finish()`、`Close()` | 先刷盘再关闭，刷盘失败时保留可恢复的写入状态。关闭失败单独报告 |
| `Abandon()` | 显式关闭并处置未确认缓冲，回执保留被放弃字节和原错误，调用资格由保存及数据处置政策确定 |

原生 `Flush()` 在调用线程执行写入和同步。宿主选择异步写入时，由独立执行所有者串行调用这些入口，并通过有界队列及保存回执衔接世界运行。队列接纳、缓冲接纳与文件同步各有其实际阶段，文件创建及目录耐久性由所选保存服务另外确认。

写入失败可能留下实际可见的文件前缀，接管先读取原操作、确认偏移和文件内容，再恢复同一批次或形成明确的修复计划。校验失败的已有文件通过独立处置流程处理，正常打开与恢复保留原文件。

---

## 3. 确定性重放与崩溃恢复流水线 (Deterministic Replay & Recovery Pipeline)

### 3.1 崩溃恢复两阶段扫描算法 (Two-Phase Crash Recovery Algorithm)

1. 保存服务固定世界、分支、确切定义与检查点，校验检查点并取得 `base_revision` 和对应文件边界。`WalRecoveryOptions` 同时固定 `checkpoint_byte_lsn`、文件字节、记录数及补丁数额度。
2. `WalRecoveryEngine::RecoverAndReplay(path, out_patches, options)` 从文件起始位置扫描，逐条检查完整头部、规范块长、类型、保留位、CRC 及标量载荷，检查点之前保留的记录也经过检查。
3. 事务身份及修订按文件序列核对，物理相邻且头部与载荷完全相同的事务重发可跳过。身份重复但内容不同、非相邻重复或修订倒退返回序列错误。
4. 指定的检查点 LSN 对应完整记录边界。基线之前的已保存事务按条件跳过，基线之后的唯一事务修订从 `base_revision + 1` 连续推进，补丁追加到独立候选。
5. 到达合法文件结尾且所需边界与额度检查通过后，交换交付完整补丁候选，返回 `output_published=true`、恢复修订、有效字节及跳过计数。失败保留调用者旧输出，结果字段说明已验证前缀及实际错误。
6. 世界运行所有者按固定检查点构造完整恢复候选，核对状态、关系、行动、预约、回执及来源，再共同采用。补丁解析完成、完整世界恢复和持久保存分别返回其结果。

当前默认额度为文件 256 MiB、65,536 条记录和 1,048,576 个补丁，单帧上限为 2 MiB。超过额度时返回具体容量错误，扩大窗口通过显式恢复配置与资源准入处理。

`WAL1` 读取及恢复对完整坏帧、截断帧、序列错误和 I/O 失败返回实际错误，并保留原文件。`WLJ1` 使用自身的完整检查点日志契约，存在合法完整前缀时可以恢复受支持且额度内的不完整尾，并标记 `truncated_tail`。完整坏帧始终返回错误。选择、复制或截断文件属于单独获授权的恢复与数据处置步骤，保留源文件、影响范围和实际结果。

### 3.2 确定性状态演化代数公理 (Deterministic Replay Invariant)
在固定定义、原生表示、补丁应用规则和已验证检查点的 `WAL1` 配置中，已采用事务序列 $\mathcal{H} = [T_1, T_2, \dots, T_N]$ 保存其实际结果。按对应顺序恢复这些补丁后，比较完整恢复候选与所记录边界：

$$W_0 \oplus \bigoplus_{i=1}^N \text{PatchSet}(T_i) \equiv W_N \quad (\text{逐位精确 100\% 一致})$$

比较所需的完整状态及来源由保存配置提供。历史结果恢复、同配置重演和跨配置语义比较分别按[时间契约](../../docs/design/21-time-causality-model.md#6-重放恢复与规则改变)处理，模型重新求值使用对应的重演配置及必要输入。

---

## 4. 时空分叉 (Fork Tree) 与三方合并 (3-Way Merge)

### 4.1 写时复制（CoW）推演分叉架构 (Fork Tree Topology)
创作者或 AI Agent 按[分支创建政策](../../docs/design/21-time-causality-model.md#8-分支创建政策与执行语境)建立推演分支。

1. 分支 $B_{\text{fork}}$ 固定来源世界、分支、基准修订 $R_{\text{base}}$、定义及来源证明，按契约共享不可变定义与只读快照，建立目标政策及实际执行资格。
2. 分支日志使用独立目标，世界过程、预约、模型状态及待办分别建立目标对应关系。创建结果和来源引用随分支保存，读取和保留与实际存储协调。分支创建的业务记录由服务保存，当前 `WAL1` 保留枚举值的接入按第 1.2 节处理。

### 4.2 三方语义 Patch 合并算法 (3-Way Merge Algorithm)
当推演分支请求采用到主干世界时，先固定源、目标和共同基线，形成两侧差异：

$$\Delta_{\text{trunk}} = W_{\text{trunk}} \ominus W_{\text{base}}, \quad \Delta_{\text{fork}} = W_{\text{fork}} \ominus W_{\text{base}}$$

原生 `ThreeWayMergeEngine` 的正交补丁入口使用以下条件检查字段候选资格：

$$\text{Scope}(\Delta_{\text{trunk}}) \cap \text{Scope}(\Delta_{\text{fork}}) = \emptyset$$

作用域使用完整实体身份、代际、组件和字段字节范围。`MergeForkIntoTrunk(trunk, fork, out_patches)` 检查标量补丁与两侧范围，成功时交付主干后接分支的拥有型补丁序列，同侧操作保持原顺序。两侧范围重叠返回 `ERR_TIME_TRAVEL_MERGE_CONFLICT`，验证、容量或分配失败保护旧输出。布尔兼容入口 `DetectMergeConflict` 将检查失败一并返回 true，需要具体原因时调用返回错误码的入口。

字段候选形成后继续以下步骤。

1. 采用计划固定采纳方式、目标当前基线、身份映射、定义与模型版本、相关政策、检查能力及恢复条件，解释补丁序列的应用基线和已发生效果。
2. 完整候选检查相关查询、共享资源及来源额度、独有身份、关系、生命周期、预约、义务、因果和持续过程。字段不相交的两项变化仍核对共同约束，同字段组合通过具名规则及对应合并能力处理。
3. 采用服务在正式边界重新核对目标基线、依赖、有效决定及真实授权，再共同采用完整状态、历史、行动及回执。仲裁、世界采用、日志确认和交付分别记录，失败与恢复沿原操作及实际阶段处理。

完整算法和检查责任由[三方语义合并规格](../09_persistence_and_ops_lld/02_THREE_WAY_SEMANTIC_PATCH_MERGE_LLD.md#4-候选构造与正式采用算法契约)及[成果采用计划](../../docs/design/21-time-causality-model.md#9-成果采用计划与共同约束)定义。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 原生返回值或条件 | 触发判定 | 处理及保护范围 |
|---|---|---|
| `ERR_WAL_CRC_MISMATCH` | 完整帧的 CRC 与实际头部前缀及载荷不符 | 返回校验失败，保留源文件和调用者旧输出，保存实际验证范围 |
| `ERR_WAL_REPLAY_CORRUPTED` | 非法或截断头部、块长、载荷、保留位或文件读取失败 | 按具体读取阶段定位，正常恢复保留源文件及旧输出 |
| `ERR_WAL_SEQUENCE_INVALID` | 事务身份、重复内容、修订顺序或检查点 LSN 不符合配置 | 返回原序列及基线条件，准备确切来源或显式修复计划 |
| `ERR_WAL_CAPACITY_EXCEEDED`、`ERR_WAL_ALLOCATION_FAILED` | 帧、文件、记录或补丁额度不足，或分配失败 | 保留有效边界和旧输出，按实际资源条件重新准入 |
| `ERR_WAL_WRITE_FAILED`、`ERR_WAL_CLOSE_FAILED` | 文件打开、写入、同步或关闭失败 | 核对确认偏移、未确认字节和最终回执，按第 2.2 节恢复 |
| 标量补丁验证错误 | 类型、运算、字段范围或保留位不符合标量配置 | 返回实际错误及对象，正式采用继续保留完整世界边界 |
| `ERR_TIME_TRAVEL_MERGE_CONFLICT` | 原生正交补丁入口检测到两侧字段范围重叠 | 返回字段冲突，使用已声明的裁定或迁移流程形成后续候选 |
| `ERR_MERGE_CAPACITY_EXCEEDED`、`ERR_MERGE_ALLOCATION_FAILED` | 字段合并容量或分配失败 | 保留旧候选及目标世界，按预算恢复原操作 |
| 世界语义检查或恢复比较失败 | 共同约束、实际安装、历史来源或完整结果与保存契约不符 | 保留正式世界边界，按受影响范围交付原因及恢复入口 |

磁盘剩余空间 500 MB 是本参考部署的低水位触发条件。保存服务按有效预算、保留政策和依赖计划准备检查点、归档及空间处置，实际处理先核对活动分支、恢复窗口、行动与历史来源。低水位、清理、文件截断和能力变化分别记录其授权及完成阶段，所需空间不足时保留当前有效边界并交付具体等待或失败。

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实 POSIX `O_DIRECT` 4KB 对齐刷盘测试夹具 (Test Fixture: Direct I/O Alignment)
- **测试配置**：
  - 使用 `open(..., O_DIRECT | O_DSYNC | O_CREAT | O_RDWR, 0644)` 打开真实日志文件；
  - 写入 1,000 条 `WalLogRecordHeader` + 补丁流；
- **断言门禁**：
  1. 所有 `pwrite64()` 写入调用严格返回 4096 的整数倍且无任何 `EINVAL` 错误；
  2. Direct I/O Worker 单次刷盘延迟 P99 严格 $\le 0.80\,\text{ms}$。

### 6.2 真实模拟断电宕机崩溃恢复测试夹具 (Test Fixture: Crash Recovery & Determinism)
- **测试配置**：
  1. 固定检查点、世界配置、文件模式及额度，生成 10,000 笔连续事务并取得对应 WAL 文件同步确认；
  2. 记录完整已确认边界后，使用 `_exit(1)` 结束进程；
  3. 重启服务端，调用 `WalRecoveryEngine::RecoverAndReplay` 取得补丁候选，再由世界运行所有者校验并恢复完整边界；
- **断言门禁**：
  1. 10,000 笔事务 100% 完整无损重放；
  2. 重放后世界代数状态哈希 $\text{SHA256}(W_{\text{recovered}})$ 与崩溃前 $\text{SHA256}(W_{\text{pre-crash}})$ 逐位 100% 完全一致。

### 6.3 100,000 事务高通量持续持久化压测 (Test Fixture: 100k WAL Throughput Stress)
- **测试配置**：
  - 连续提交 100,000 笔事务，由明确的异步执行所有者调用双缓冲写入器，记录平台、I/O 模式、补丁负载、队列及确认范围；
  - 以实际对齐写入字节计算吞吐，运行前分配所需容量。日志分段或恢复额度覆盖实际字节及记录数，全部确认后再核对恢复结果；
- **断言门禁**：
  1. 日志生成与异步刷盘总吞吐量严格 $\ge 200.0\,\text{MB/s}$；
  2. 物理内存常驻稳定在 $\le 8.0\text{MB}$，零动态堆内存扩展，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。

### 6.4 格式恢复与完整采用边界

| 输入及操作 | 预期结果 |
|---|---|
| 合法 `WAL1` 文件及固定检查点，恢复输出预先持有非空内容 | 成功后完整交换补丁输出，恢复修订、跳过数及 `output_published` 与实际扫描相符 |
| 分别破坏 CRC、头部、块长、序列或尾部完整性 | 各自返回真实错误，旧输出、正式世界和源文件保持原边界，验证前缀作为失败诊断交付 |
| `WLJ1` 合法完整前缀后跟受支持且额度内的不完整尾 | 按 `WLJ1` 契约恢复完整前缀并标记 `truncated_tail`，完整坏帧及首条不完整分别返回对应错误 |
| 相邻完全相同的事务重发，以及身份相同但内容不同或非相邻的重发 | 前者只恢复一次效果，后两者返回序列错误，重试读取原操作及已有结果 |
| 改变检查点 LSN、恢复额度或注入候选分配失败 | 检查实际边界及容量，失败保护非空旧输出，满足原操作条件后可重新恢复 |
| 两侧分别写不同字段，各从共同来源额度 10 分配 6 | 原生字段候选可构造，完整候选因合计 12 超出共同额度而拒绝采用，目标世界保持原边界 |
| 相同配置下，两侧分别分配 3 和 4，相关身份、义务及政策均满足 | 完整候选通过共同约束，采用前重新核对当前依赖并一次采用，结果总占用为 7 |

这些夹具分别验证原生字段处理、格式恢复、完整世界采用和文件确认。第 6.1 至 6.3 节的时延、吞吐和内存数值作为相应配置的验收目标，实测固定实际平台、负载、工作集与统计方法。
