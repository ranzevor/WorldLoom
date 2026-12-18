# [WorldLoom-SPEC-ICD-007] 空间分片与 2PC 跨服漫游拓扑接口控制说明书 (Spatial Sharding & 2PC Handoff Topology - Interface Control Document)

> **文档唯一编号**：`WorldLoom-SPEC-ICD-007`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/14-server-and-network.md`, `docs/design/21-time-causality-model.md`, `docs/design/06-runtime-scheduler.md`, `docs/design/26-protocol-normative-specification.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-004, AXIOM-007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-X05]`, `[Ref: WorldLoom-SPEC-REQ-007 §4]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`  

---

## 1. 分布式空间网格分片与边界幽灵镜像带拓扑 (Spatial Sharding Topology & Ghost Margin)

### 1.1 空间网格划分与权威节点定义 (Grid Sharding Definition)
WorldLoom 分布式世界采用二维规则网格划分为若干对等的物理分片（Shards），单个分片服务器（Shard Server）承载基准 $1024\text{m} \times 1024\text{m}$ 的权威管理区域（Authoritative Zone）：

```
+───────────────────────────[ Shard-A 权威域 (X: 0~1024m) ]───────────────────────────+
│                                                                                       │
│                                        ┌───────── 20.0m 幽灵镜像重叠带 (Ghost Margin) ────────┐
│                                        │                                                     │
│                                        │  [ Shard-A: 权威实体 Master ]                       │
│                                        │        │ (60Hz 物理/OCC 运算)                        │
│                                        │        ▼ (60Hz Ghost 位置同步)                       │
│                                        │  [ Shard-B: 只读镜像 Ghost ]                        │
│                                        │                                                     │
+────────────────────────────────────────┼─────────────────────────────────────────────────────┼
                                         │                                                     │
+────────────────────────────────────────┴─────────────────────────────────────────────────────┴
│                                                                                               │
│                               [ Shard-B 权威域 (X: 1024~2048m) ]                              │
+───────────────────────────────────────────────────────────────────────────────────────────────+
```

### 1.2 边界 20.0m 幽灵镜像带物理规则 (Ghost Proxy Invariants)
1. **只读镜像复制（Read-Only Ghost Proxy）**：
   当实体进入距离分片边界 $\le 20.0\text{m}$ 区域时，主节点（Master Shard）自动在相邻分片节点（Ghost Shard）创建对应的只读影子镜像（Ghost Proxy）；
2. **轻量差分同步**：
   主节点以 60Hz 频率向影子节点单向广播 32 字节紧凑位置包 `GhostTransformSyncPDU`，仅用于满足跨边界视锥求交、LOS 射线遮挡与 CCD 连续碰撞检测，影子节点严禁对 Ghost Proxy 施加任何局部写事务；
3. **零实体丢失与零双重存在公理（No Orphan & No Duplicate Invariant）**：
   在全系统任意时刻 $t$，任意全局实体在全部分布式分片节点中有且仅有一个处于 `ACTIVE_AUTHORITY` 状态的 Master 实例。

---

## 2. 2PC 跨分片漫游协议信令与状态机时序 (Two-Phase Commit Entity Handoff Protocol)

### 2.1 两阶段提交信令详细时序 (Two-Phase Commit Sequence)

```
[ Shard-A: 源权威分片 ]                                         [ Shard-B: 目标接收分片 ]
          │                                                                 │
 实体坐标跨越边界 │ 1. 将实体标记为 HANDOFF_LOCKED                                   │
          │    (阻断客户端新操作输入与 OCC 写入)                            │
          ├────────────────────────────────────────────────────────────────►│ 2. 校验容量上限与内存配额
          │   PDU_SHARD_HANDOFF_PREPARE (FullSnapshot, BaseRev, Seq)        │    预分配目标槽位 EntityHandle_B
          │                                                                 │    进入 PENDING_ACTIVATE 状态
          │◄────────────────────────────────────────────────────────────────┤ 3. 返回准备成功确认
          │   PDU_SHARD_HANDOFF_PREPARE_ACK (Success = true, EntityHandle_B)│
          │                                                                 │
 4. 注销本地实体  │                                                                 │
    代际单调递增  │ 5. 发送最终提交确认并重定向客户端连接                           │
    回收槽位      ├────────────────────────────────────────────────────────────────►│ 6. 实体跃迁为 ACTIVE_AUTHORITY
          │   PDU_SHARD_HANDOFF_COMMIT (EntityHandle_A)                     │    启动 60Hz 权威物理循环
          │                                                                 │    接管客户端网络会话
```

### 2.2 跨服漫游有限状态机转移规约 (Handoff FSM Specification)

```cpp
enum class HandoffState : uint8_t {
    STATE_AUTHORITY_ACTIVE     = 0x00, // 本地权威正常运行
    STATE_GHOST_PROXY          = 0x01, // 边界只读影子镜像
    STATE_HANDOFF_LOCKED       = 0x02, // 漫游第一阶段: 本地冻结锁定
    STATE_PENDING_ACTIVATION   = 0x03, // 目标节点: 预分配等待提交
    STATE_RETIRED_MIGRATED     = 0x04  // 漫游完成: 本地注销回收
};
```

- **超时熔断与原子回滚机制（500ms Abort Guarantee）**：
  若 Shard-A 在发送 `PDU_SHARD_HANDOFF_PREPARE` 后持续 $500\text{ms}$ 未收到 `PREPARE_ACK`（或收到 Shard-B 返回容量超限 NACK）：
  1. Shard-A 立即发送 `PDU_SHARD_HANDOFF_ABORT`；
  2. Shard-A 将实体状态从 `STATE_HANDOFF_LOCKED` 恢复为 `STATE_AUTHORITY_ACTIVE`，解除输入冻结；
  3. Shard-B 释放预分配槽位 `EntityHandle_B`，彻底杜绝网络分区引发的实体卡死或丢失。

---

## 3. 二进制接口数据结构与内存布局 (Binary Memory Layout & PDU Formats)

### 3.1 漫游准备包结构 (HandoffPreparePDU: 定长 128 字节头 + 变长组件快照)

```cpp
#pragma pack(push, 1)
struct HandoffPrepareHeader {
    uint32_t source_shard_id;           // 源分片编号 (4B)
    uint32_t target_shard_id;           // 目标分片编号 (4B)
    EntityHandle source_entity_handle;  // 源实体句柄 (8B)
    uint8_t  class_revision_hash[32];   // 不可变类版本 SHA-256 哈希 (32B)
    uint64_t world_revision_at_handoff; // 漫游时刻源世界版本号 (8B)
    uint32_t snapshot_bytes_len;        // 组件与差分快照载荷长度 (4B)
    uint32_t client_connection_id;      // 关联客户端连接 ID (4B)
    uint32_t client_ip_addr;            // 客户端 IPv4 原始地址 (4B)
    uint16_t client_port;               // 客户端网络端口 (2B)
    uint16_t reserved_flags;            // 预留标志 (2B)
    uint64_t vector_clock_seq;          // 分布式向量时钟序列号 (8B)
    uint32_t payload_checksum;          // 快照载荷 CRC32 校验和 (4B)
    uint8_t  reserved_padding[44];      // 严格对齐至 128 字节 (44B)
};
#pragma pack(pop)
static_assert(sizeof(HandoffPrepareHeader) == 128, "HandoffPrepareHeader must be 128 bytes");
```

### 3.2 漫游确认响应包 (HandoffAckPDU: 32 Bytes)

```cpp
#pragma pack(push, 1)
struct HandoffAckPDU {
    uint32_t source_shard_id;           // 源分片编号 (4B)
    uint32_t target_shard_id;           // 目标分片编号 (4B)
    EntityHandle source_entity_handle;  // 源实体句柄 (8B)
    EntityHandle target_entity_handle;  // 目标节点预分配新句柄 (8B)
    uint16_t status_code;               // 状态码 (0: SUCCESS, 其它见 Spec 28) (2B)
    uint16_t reserved_padding;          // 对齐填充 (2B)
    uint32_t ack_checksum;              // 校验和 (4B)
};
#pragma pack(pop)
static_assert(sizeof(HandoffAckPDU) == 32, "HandoffAckPDU must be exactly 32 bytes");
```

### 3.3 幽灵镜像高频位置同步包 (GhostTransformSyncPDU: 32 Bytes)

```cpp
#pragma pack(push, 1)
struct GhostTransformSyncPDU {
    EntityHandle entity_handle;         // 实体句柄 (8B)
    float        position[3];           // 最新物理坐标 (12B)
    float        velocity[2];           // 当前速度向量 (8B)
    uint32_t     sync_tick;             // 同步世界 Tick (4B)
};
#pragma pack(pop)
static_assert(sizeof(GhostTransformSyncPDU) == 32, "GhostTransformSyncPDU must be 32 bytes");
```

---

## 4. 向量时钟因果单调性与因果变基定理 (Vector Clock Monotonicity & Causal Rebase)

### 4.1 分布式向量时钟演化公理 (Vector Clock Monotonicity)
设系统包含 $M$ 个空间分片节点。每个分片维持单调递增向量时钟 $V_k \in \mathbb{N}^M$。
- **本地事件推进**：在分片 $k$ 提交本地 OCC 事务时：
  $$V_k[k] \leftarrow V_k[k] + 1$$
- **跨服漫游合并**：目标分片 $B$ 接收来自源分片 $A$ 的实体状态与向量时钟 $V_A$ 时：
  $$\forall i \in [1, M]: \quad V_B[i] \leftarrow \max(V_B[i], V_A[i]), \quad V_B[B] \leftarrow V_B[B] + 1$$

### 4.2 迟到事务因果断裂拦截定理 (Causal Rebase Theorem)
若客户端或外部 Agent 发起的异步操作 $T_{\text{late}}$ 所携带的历史向量时钟 $V_{\text{req}}$ 满足：

$$\exists j: \quad V_{\text{req}}[j] < V_{\text{current}}[j] - \Delta_{\text{max\_lag\_window}}$$

系统判定该事务脱离因果光锥（Causal Cone Disruption），强制拒绝提交并抛出 `ERR_CAUSAL_DEPENDENCY_INVALIDATED`，杜绝因果倒流引发的状态覆盖。

---

## 5. 错误矩阵、脑裂防御与自愈策略 (Error Matrix & Split-Brain Prevention)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_SHARD_HANDOFF_TIMEOUT` | 2PC 跨服漫游等待 ACK 超时（$> 500\text{ms}$） | Layer-X / Sharding | P0 (Critical) | 发送 `ABORT_HANDOFF`，在源节点解除锁定并恢复权威控制。 |
| `ERR_SHARD_CAPACITY_EXCEEDED` | 目标分片实体总数达到 131,072 上限 | Layer-X / Allocator | P1 (High) | 拒绝接收漫游实体，源节点维持权威并触发空间避障反弹。 |
| `ERR_SHARD_SPLIT_BRAIN_DETECTED` | 同一实体在两个分片同时处于 MASTER 状态 | Layer-X / Lease Guard| P0 (Critical) | 基于分片租约（Lease）时戳仲裁，低版本节点强制降级为 Ghost。 |
| `ERR_CAUSAL_CLOCK_DESYNC` | 向量时钟偏序发生不可修复断裂 | Layer-K / Poset | P1 (High) | 触发快照权威对齐，客户端清空预测缓冲区全量拉取快照。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实 2PC 跨服漫游无损转移测试夹具 (Test Fixture: Live 2PC Migration)
- **测试配置**：
  - 启动两个真实服务端进程 Shard-1（端口 7777, X: 0~1024m）与 Shard-2（端口 7778, X: 1024~2048m）；
  - 驱动实体从 $(1020.0, 500.0)$ 以速度 $(10.0\text{m/s}, 0.0)$ 跨越 $X = 1024.0\text{m}$ 分界线；
- **断言门禁**：
  1. 实体在 $X = 1024.0\text{m}$ 处精准触发 2PC 漫游流程；
  2. Shard-1 释放与 Shard-2 激活的时间间隔严格 $\le 5.0\text{ms}$；
  3. 全生命周期内实体属性、血量及认知信念无损迁移，双节点实体总数恒等于 1。

### 6.2 真实网络分区 500ms 超时回滚自愈夹具 (Test Fixture: Network Partition Rollback)
- **测试配置**：
  - 在 Shard-1 发送 `PDU_SHARD_HANDOFF_PREPARE` 瞬间，通过 Linux `iptables` 丢弃所有发往 Shard-2 的数据包；
- **断言门禁**：
  1. Shard-1 在 $500\text{ms}$ 时钟超时后精准触发 `PDU_SHARD_HANDOFF_ABORT`；
  2. 实体在 Shard-1 本地自动解除锁定并恢复 60Hz 物理控制；
  3. 实体未发生丢失，未发生双重存在。

### 6.3 100 实体并发跨服漫游高通量压测门禁 (Test Fixture: 100 Concurrency Handoff Stress)
- **测试配置**：
  - 100 个真实物理实体同时成群跨越分片接壤边界；
- **断言门禁**：
  1. 100 个实体全部成功完成 2PC 漫游迁移，单分片处理漫游峰值耗时严格 $\le 1.0\text{ms}$；
  2. 内存常驻保持稳定在 $\le 24.0\text{MB}$，零堆内存扩容，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
