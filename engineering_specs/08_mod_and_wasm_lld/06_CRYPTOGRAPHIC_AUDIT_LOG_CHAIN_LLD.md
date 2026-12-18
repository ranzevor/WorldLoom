# [WorldLoom-SPEC-LLD-M06] Layer-M SHA-256 审计链、篡改检测与持久化集成详细设计说明书

> **文档唯一编号**：`WorldLoom-SPEC-LLD-M06`  
> **文档修订**：`v1.2.0`  
> **WorldLoom 设计依据**：`docs/design/16-observability-benchmark-security.md`, `docs/design/15-persistence-replay-versioning.md`, `docs/design/12-mod-plugin-world-package.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-O03]`, `[Ref: WorldLoom-SPEC-REQ-002 §5]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-001 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-K08 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-M05 §1~§4]`  

---

## 1. 审计流与记录身份

`CryptographicAuditLedger` 为创作者注册类、管理员覆盖、Wasm 安全故障、跨分片事务及系统配置变更构造链式记录。源码入口为 [cryptographic_audit.hpp](../../src/observability/include/worldloom/observability/cryptographic_audit.hpp)。

每个账本实例维护自己的追加序号和上一记录摘要。构造与 `Reset` 将序号置零，并采用 `SHA256("WORLDLOOM_GENESIS_AUDIT_ROOT_2026")` 的前 16 字节作为创世前缀；下一次追加发行序号 1。宿主为不同审计流及重置后的新链保存独立流身份。同一实例的追加与重置串行执行，多生产者事件由宿主汇入对应追加序列。

## 2. 紧凑布局与摘要输入

`AuditLogEntryPOD` 长度为 64 字节，并按 64 字节对齐：

| 字段 | 字节数 | 内容 |
| --- | --- | --- |
| `sequence_id` | 8 | 当前实例的追加序号 |
| `timestamp_tick` | 4 | 调用方提供的世界 Tick |
| `action_opcode` | 2 | 操作类型 |
| `payload_bytes_len` | 2 | 输入载荷长度转换为 16 位值的结果 |
| `actor_guid` | 8 | 调用方提供的主体标识 |
| `payload_sha_half` | 16 | 完整输入载荷 SHA-256 的前 16 字节 |
| `prev_entry_hash_prefix` | 16 | 前一记录摘要的前 16 字节 |
| `entry_hash_prefix` | 8 | 本记录摘要的前 8 字节 |

追加过程先计算完整输入载荷的 SHA-256，再将载荷摘要前缀和前序前缀写入记录，最后对该紧凑记录的前 56 字节计算 SHA-256。设 `prefix_n` 为取前 n 字节：

```text
P_k = SHA256(payload_k)
record_k.payload_sha_half = prefix_16(P_k)
record_k.prev_entry_hash_prefix = prefix_16(H_(k-1))
H_k = SHA256(bytes(record_k)[0:56])
record_k.entry_hash_prefix = prefix_8(H_k)
```

记录摘要使用该实现对象布局的字段顺序与字节序。跨进程保存或传递时，接入双方保持对应布局与字节序。原始载荷在宿主审计存储中与条目关联，载荷核验时重新计算 SHA-256 并比较存储的 16 字节前缀。

## 3. 链校验与返回结果

`VerifyChainIntegrity` 顺序扫描给定记录，核对首条记录的创世前缀、每条记录自身的 8 字节摘要前缀、相邻序号连续性，以及后继记录引用的前序 16 字节摘要前缀。n 条记录的扫描复杂度为 O(n)。

返回类型 `VerificationResult` 包含：

- `valid`：所有实际校验项均通过时为 true，空链返回 true。
- `corrupted_seq_id`：首个不匹配条目的记录序号。
- `corrupted_index`：该条目在输入中的零起始位置。
- `error_code`：通过时为 `SUCCESS`，不匹配时为 `ERR_AUDIT_HASH_CHAIN_MISMATCH`。

宿主通过返回位置定位原记录、保留输入并组织审计告警。该入口读取记录中的载荷摘要；原始载荷的读取和摘要比较在载荷存储接入中执行。

## 4. 宿主持久化与聚合设计

`AuditSectorPOD<64>` 将 64 条记录组成 4,096 字节、按 4,096 字节对齐的存储块。持久化接入采用双缓冲批量组织记录，将刷盘移出状态采用的关键路径。POSIX Direct I/O 设计使用 `O_DIRECT | O_DSYNC`，固定目标文件系统、对齐、同步及失败恢复条件。

存储空间不足时，宿主停止本次写入并保留原日志，释放空间后重试；读取格式或校验失败时，保留出错位置，从已授权的集群备份恢复并重新核对链与载荷。审计流的访问、轮换、保留和可信锚由宿主审计存储配置管理。

长历史分片与批次汇总的扩展设计使用 Merkle 聚合，将批次根与对应审计流、序号区间及发布修订关联。聚合根、线性记录链与原载荷分别保存各自的核验入口。

完整载荷关联世界及分支、原操作、定义与模型、实际输入、规则条件、采用结果和恢复步骤。紧凑审计条目引用对应原载荷及流身份，来源查询按实际授权读取完整记录，再执行相应语义与约束检查。

后台追加或落盘时，世界采用与恢复所需材料先进入对应的可恢复操作存储，待追加审计项关联原操作。审计存储分别返回已接纳、已追加和已持久化阶段，恢复核对原操作、载荷及流中的既有结果后继续。详细采样的覆盖和审计轮换按各自政策处理，必要恢复记录的保留范围由[16 号契约](../../docs/design/16-observability-benchmark-security.md#6-记录保存与运行度量)定义。

### 4.1 载荷生命周期与核验范围

原载荷按[作者数据保留政策](../../docs/design/32-world-runtime-persistence-contract.md#数据保留归档与删除)处置，计划核对仍有效的采用、恢复、查询、业务去重及其他依赖。归档先验证载荷、确切依赖和取回入口，再切换索引及处理在线副本。实际删除分别记录载荷、索引、受控缓存、副本和备份阶段，处置记录按其用途及同一数据范围审查。

载荷清除后，获准保留的链条目按原内容继续核验，处置结果通过新的关联操作记录保存。查询分别返回链校验实际范围、载荷是否可用、载荷摘要是否已比对和语义检查实际结果。`VerifyChainIntegrity` 的现有输入及检查项见第 3 节，原载荷缺失时由存储接入交付具体缺项。保留窗口改变后，历史能力按实际可取回范围及接入契约交付，场景见 [EX-RETENTION-07](../../docs/design/30-contrasting-world-specifications.md#ex-retention-07--链完整性与载荷可用性)。

## 5. 功能夹具与性能目标

功能入口为 [test_metrics_and_audit.cpp](../../tests/unit/test_metrics_and_audit.cpp)：顺序追加并校验 1,000 条记录；翻转第 500 条记录的 `action_opcode` 后检查不匹配结果，再恢复该位并复验；顺序构造 50,000 条记录，校验后打包为 782 个存储块。

单条追加与 SHA-256 摘要计算的性能目标为 45 纳秒。Direct I/O 集成负载由并发生产者提交 50,000 条记录，追加与落盘总耗时目标为 0.85 秒，吞吐目标为每秒 58,000 条，常驻内存目标为 4.0MB，AddressSanitizer 内存检查要求泄漏为 0 字节。

测量按[验证指南](../../docs/VALIDATION.md)固定载荷长度、硬件、编译配置、生产者数量、存储介质、同步方式和统计方法；追加、校验、存储块打包与实际落盘分别记录结果。
