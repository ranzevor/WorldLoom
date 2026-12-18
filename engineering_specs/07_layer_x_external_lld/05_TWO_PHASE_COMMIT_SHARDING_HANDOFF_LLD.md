# [WorldLoom-SPEC-LLD-X05] Layer-X 分布式空间分片两阶段提交 (2PC) 跨服漫游详细设计说明书 (2PC Distributed Sharding Handoff - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-X05`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/14-server-and-network.md`, `docs/design/26-protocol-normative-specification.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/03-kernel-world-algebra.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-X05]`, `[Ref: WorldLoom-SPEC-REQ-007 §5]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-001 §1~§4]`, `[Ref: WorldLoom-SPEC-ICD-007 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-K01 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-X01 §1~§3]`  

---

## 1. 分布式空间分片与 20m 幽灵镜像带拓扑代数模型 (Distributed Sharding & Ghost Margin Formalism)

### 1.1 分片边界与全局唯一权威性公理 (Authority Invariant)
在 WorldLoom 分布式架构中，无缝大世界由多个 $1024\text{m} \times 1024\text{m}$ 的独立服务端节点（Shard Node）网格化拼接。为了消除跨服边界处的物理感知割裂与瞬移顿挫，在分片接壤边缘内侧设立 **20.0m 幽灵镜像带（Ghost Margin）**：

- **全局权威性公理**：在任意世界时钟时刻 $t$，全局对实体 $e$ 的写权威（Write Authority）严格有且仅有一个 Shard 拥有：
  $$|\text{AuthoritativeOwners}(e, t)| \equiv 1 \quad \forall e \in \text{Entities}, \ \forall t \in \text{Ticks}$$
- **幽灵镜像投影**：当实体处于 Shard A 的 $[X_{\text{border}} - 20\text{m}, X_{\text{border}}]$ 幽灵带时，Shard A 每帧向 Shard B 推送只读幽灵副本（Ghost Proxy），Shard B 仅将其用于本地只读物理碰撞与视野感知，严禁在 Shard B 上直接执行写事务。

```
+───────────────────────────────────────────────┬───────────────────────────────────────────────+
|                  Shard A 节点 (权威主控)       │               Shard B 节点 (接壤邻居)         |
|              [ 核心区域 ]  [ 20m 幽灵带 ]     │     [ 20m 幽灵带 ]  [ 核心区域 ]              |
|                             (实体 e 进入) ───►│ (生成只读 Ghost 副本)                        |
|                                       X_border│                                               |
+───────────────────────────────────────────────┴───────────────────────────────────────────────+
```

---

## 2. 跨服漫游两阶段提交 (2PC) 协议与状态机 (2PC Protocol & State Machine)

### 2.1 2PC 跨服状态迁移时序图 (Two-Phase Commit Sequence)

```
       Shard A (源节点)                                           Shard B (目标节点)
              │                                                           │
 (实体跨越 X_border 边界)                                                 │
 1. 锁定本地实体写权限 (LOCKED)                                          │
 2. 发送 2PC_PREPARE_REQ ───────────────────────────────────────────────► │
    (携带 ClassRevision + LocalDelta + WAL Seq)                            │ 3. 校验 Schema 与状态合法性
              │                                                           │ 4. 分配本地实体槽位与句柄
              │ ◄────────────────────────────── 2PC_PREPARE_ACK (Ready) ──┤ (进入预分配就绪态)
              │                                                           │
 5. 校验 ACK 响应正常                                                      │
 6. 原子销毁本地源实体 (放回空闲队列)                                      │
 7. 发送 2PC_COMMIT ─────────────────────────────────────────────────────►│
              │                                                           │ 8. 激活实体为权威主控状态 (AUTHORITATIVE)
              │                                                           │ 9. 开始接收客户端输入并推进 60Hz 模拟
```

---

## 3. 紧凑数据结构与内存排布 (2PC Memory Layout & Protocol PODs)

### 3.1 2PC 协议网络帧与状态快照结构体 (64-Byte POD Layout)

```cpp
enum class TwoPCPhase : uint8_t {
    PHASE_PREPARE_REQ = 0x01, // 准备请求 (包含全量状态快照)
    PHASE_PREPARE_ACK = 0x02, // 准备就绪确认 (Ready / Abort)
    PHASE_COMMIT      = 0x03, // 正式提交生效 (源端已销毁)
    PHASE_ABORT       = 0x04  // 事务中止回滚 (超时或冲突)
};

#pragma pack(push, 1)
struct alignas(64) TwoPhaseCommitPacketPOD {
    Spec26FrameHeader spec26_header;     // Spec 26 20 字节定长帧头 (20B)
    uint64_t          transaction_id;    // 2PC 事务唯一全局编号 (8B)
    uint64_t          entity_global_guid;// 实体跨服全局唯一 GUID (8B)
    uint16_t          source_shard_id;   // 源分片编号 (2B)
    uint16_t          target_shard_id;   // 目标分片编号 (2B)
    TwoPCPhase        phase_type;        // 2PC 协议阶段枚举 (1B)
    uint8_t           status_code;       // 状态响应码 (0: SUCCESS, 1: TIMEOUT, 2: REJECT) (1B)
    uint16_t          payload_len;       // 后续状态载荷有效字节数 (2B)
    uint64_t          wal_sequence_num;  // 源端最后提交的 WAL 日志序号 (8B)
    uint8_t           reserved_padding[12];// 严格填充补齐至 64 字节 (12B)
};
static_assert(sizeof(TwoPhaseCommitPacketPOD) == 64, "TwoPhaseCommitPacketPOD must be 64 bytes");
static_assert(alignof(TwoPhaseCommitPacketPOD) == 64, "TwoPhaseCommitPacketPOD must have 64-byte alignment");

struct EntityMigrationPayloadPOD {
    uint32_t class_revision_id;          // 不可变类版本哈希 (4B)
    float    spatial_pos[3];             // 空间坐标 (12B)
    float    linear_vel[3];              // 线性速度 (12B)
    uint8_t  local_delta_data[128];      // LocalDelta 差分脏组件数据 (128B)
};
#pragma pack(pop)
```

---

## 4. 500ms 超时回滚与自愈控制算法 (500ms Timeout & Abort Rollback)

```cpp
struct ActiveHandoffTransaction {
    uint64_t transaction_id;
    uint32_t local_entity_idx;
    uint16_t target_shard_id;
    uint64_t start_time_ms;
    TwoPCPhase current_phase;
};

class ShardingHandoffManager {
public:
    ShardingHandoffManager() : active_tx_count_(0) {}

    // 每帧检查活跃 2PC 事务，超时 500ms 强制触发 ABORT 回滚
    void TickTimeoutCheck(uint64_t current_time_ms) noexcept {
        for (size_t i = 0; i < active_tx_count_; ++i) {
            auto& tx = active_transactions_[i];
            if (current_time_ms - tx.start_time_ms > 500) { // 500ms 超时
                // 1. 发送 2PC_ABORT 终止目标端预分配
                Send2PCAbort(tx.transaction_id, tx.target_shard_id);

                // 2. 解除本地实体写锁定 (恢复主控权威)
                UnlockLocalEntity(tx.local_entity_idx);

                // 3. 沿法向施加反向回弹位移 (弹回边界内侧 1.0m 安全区)
                BounceBackEntity(tx.local_entity_idx);

                // 4. 移除事务并记录告警
                active_transactions_[i] = active_transactions_[--active_tx_count_];
                --i;
            }
        }
    }

private:
    std::array<ActiveHandoffTransaction, 64> active_transactions_;
    size_t active_tx_count_;
};
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_2PC_TIMEOUT_ABORT_ROLLBACK` | 2PC 流程超过 500ms 未收到确认 | Layer-X / Sharding | P1 (High) | 自动触发 ABORT，解冻源实体写权限并弹回安全区。 |
| `ERR_2PC_DUPLICATE_ENTITY_REJECTED` | 目标端检测到相同 GUID 权威已存在 | Layer-X / Sharding | P0 (Critical) | 拒绝转移并销毁副本，杜绝幽灵双重控制。 |
| `ERR_2PC_PAYLOAD_CRC_FAILED` | 跨服状态快照 CRC 校验不匹配 | Layer-X / Network | P0 (Critical) | 立即丢弃损坏包并请求源端重发或回滚。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 跨服漫游 2PC 正常流转与零丢帧原子迁移测试夹具 (Test Fixture: 2PC Normal Handoff)
- **测试配置**：
  - 角色以 $10.0\text{m/s}$ 穿越 $X = 1024.0\,\text{m}$ 边界，Shard A 与 Shard B 建立回环 Socket 连接；
- **断言门禁**：
  1. 2PC 完整流转（Prepare $\to$ ACK $\to$ Commit）总耗时严格 $\le 16.66\,\text{ms}$（1 个物理帧内完成）；
  2. Shard A 销毁时戳与 Shard B 激活时戳严格连续，全局权威所有权无瞬间重叠或真空。

### 6.2 目标分片网络假死触发 500ms 超时回滚夹具 (Test Fixture: 2PC Timeout Recovery)
- **测试配置**：
  - 漫游开始后，人为切断 Shard B 的网络应答；
- **断言门禁**：
  1. Shard A 在第 500ms 瞬间捕获超时，触发 `2PC_ABORT`；
  2. 角色写权限瞬间恢复，并平滑弹回至 $X = 1023.0\,\text{m}$，角色状态数据 100% 完整无损。

### 6.3 500 实体并发跨服漫游高通量压测门禁 (Test Fixture: 500 Handoffs Stress)
- **测试配置**：
  - 500 个动态实体同时跨越 20m 幽灵边界，触发并发 2PC 事务处理；
- **断言门禁**：
  1. 500 个并发 2PC 状态打包与解包总耗时严格 $\le 0.45\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 4.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
