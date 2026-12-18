# [WorldLoom-SPEC-ICD-002] Spec 26 命令与 RPC 交互协议接口控制说明书 (Spec 26 Command & RPC Protocol - Interface Control Document)

> **文档唯一编号**：`WorldLoom-SPEC-ICD-002`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/26-protocol-normative-specification.md`, `docs/design/11-command-and-creator-system.md`, `docs/design/13-mcp-and-external-agent.md`, `docs/design/17-reference-api-and-schema.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-P01, FR-X04]`, `[Ref: WorldLoom-SPEC-REQ-002 §3.1, §3.5]`, `[Ref: WorldLoom-SPEC-ICD-001 §1~§3]`  

---

## 1. 命令与 RPC 交互架构及状态机模型 (Command & RPC Interaction Model & FSM)

### 1.1 交互架构与信令分类 (Interaction Classification)
Spec 26 命令与 RPC 协议运行于底层 20 字节 Spec 26 二进制帧头（`Spec26Header`）的 Payload 之上，分为两类核心信令模式：
1. **单向异步命令（One-Way Command）**：如玩家移动输入、视角朝向、环境粗粒度触发，服务端收到后直接并入当前帧流水线，无需显式返回点对点响应；
2. **两阶段事务 RPC（Two-Way Transaction RPC）**：如 OCC 事务提交、实体创建/销毁、类版本注册、空间交互，必须携带全局唯一的 `correlation_id`，服务端在完成 OCC 仲裁或状态推导后返回确定的 `PDU_TRANSACTION_COMMIT_ACK` 或 `PDU_TRANSACTION_ABORT_NACK`。

```
[ 客户端 / AI Agent ]                                             [ WorldLoom 权威 Dedicated Server ]
         │                                                                      │
         │ 1. 发送 RPC 请求 (correlation_id = K, BaseRev = R)                   │
         ├─────────────────────────────────────────────────────────────────────►│ 2. io_uring 收包与反序列化
         │   Spec26Header (PDU_TRANSACTION_SUBMIT) + CommandPduHeader           │
         │                                                                      │ 3. Layer-K OCC 冲突检测
         │                                                                      │    ├─ 无冲突: 推进版本 R+1
         │                                                                      │    └─ 有冲突: 原子回滚
         │ 4. 接收 RPC 响应 (correlation_id = K)                                │
         │◄─────────────────────────────────────────────────────────────────────┤ 5. 组装响应包并写回网络
         │   Spec26Header (PDU_TRANSACTION_COMMIT_ACK) + RpcResponseHeader      │
```

### 1.2 RPC 生命周期有限状态机 (RPC Lifecycle FSM)

```
[ 0. 客户端发起 (IDLE) ] ──► [ 1. 排队中 (PENDING_IN_RINGBUFFER) ] ──► [ 2. OCC 冲突仲裁 (IN_OCC_PIPELINE) ]
                                                                                   │
                                           ┌───────────────────────────────────────┴───────────────────────────────────────┐
                                           ▼                                                                               ▼
                        [ 3. 提交成功 (COMMITTED_ACK) ]                                                 [ 4. 冲突回滚 (ABORTED_NACK) ]
                                           │ (返回 CommitAck, Revision R+1)                                                │ (返回 AbortNack & ConflictReport)
                                           └───────────────────────────────────────┬───────────────────────────────────────┘
                                                                                   ▼
                                                                     [ 5. 关联会话终结 (RETIRED) ]
```

---

## 2. 命令帧与 RPC Payload 二进制内存布局 (Command & RPC Binary Payload Layout)

### 2.1 通用命令头排布 (CommandPduHeader: 24 Bytes)
所有载荷为命令或 RPC 请求的 Spec 26 数据包，Payload 起始位置必须包含定长 24 字节的通用命令头：

```cpp
#pragma pack(push, 1)
struct CommandPduHeader {
    uint16_t rpc_method_id;          // RPC 方法编号 (如: METHOD_MOVE, METHOD_SUBMIT_TX) (2B)
    uint16_t call_flags;             // 调用标记位 (0x01: SYNC_ACK, 0x02: IDEMPOTENT) (2B)
    uint32_t correlation_id;         // 请求关联 ID (用于异步匹配响应) (4B)
    uint32_t sender_actor_idx;       // 发起主体实体索引 (4B)
    uint32_t sender_actor_gen;       // 发起主体实体代际 (4B)
    uint32_t timeout_ticks;          // 超时最大有效 Tick 跨度 (4B)
    uint32_t payload_checksum;       // 方法专有参数校验和 (4B)
};
#pragma pack(pop)
static_assert(sizeof(CommandPduHeader) == 24, "CommandPduHeader must be exactly 24 bytes");
```

### 2.2 核心命令方法专有数据载荷规范 (Specific Command Payloads)

#### 1. `CMD_MOVE_INTENT` (方法 ID: `0x0101`, 载荷大小: 16 Bytes)
- 对应实体高频物理移动意图输入：
  ```cpp
  #pragma pack(push, 1)
  struct CmdMoveIntentPayload {
      float target_velocity[2]; // 期望移动速度向量 (8B)
      float target_heading_rad; // 目标朝向弧度 (4B)
      float sprint_effort;      // 冲刺精力分配标量 [0.0, 1.0] (4B)
  };
  #pragma pack(pop)
  static_assert(sizeof(CmdMoveIntentPayload) == 16, "CmdMoveIntentPayload must be 16 bytes");
  ```

#### 2. `CMD_SUBMIT_TRANSACTION` (方法 ID: `0x0102`, 变长载荷)
- 对应原子 OCC 事务提交：
  ```cpp
  #pragma pack(push, 1)
  struct CmdSubmitTxPayloadHeader {
      uint64_t base_world_revision;    // 事务所依据的历史基准版本号 (8B)
      uint16_t read_set_count;         // 读取集坐标项数量 (2B)
      uint16_t write_set_count;        // 写入集坐标项数量 (2B)
      uint32_t patch_bytes_len;        // 补丁流总字节数 (4B)
  };
  #pragma pack(pop)
  static_assert(sizeof(CmdSubmitTxPayloadHeader) == 16, "CmdSubmitTxPayloadHeader must be 16 bytes");
  ```

#### 3. `CMD_SPAWN_ENTITY` (方法 ID: `0x0103`, 载荷大小: 48 Bytes)
- 对应创作者或逻辑系统的实体实例化指令：
  ```cpp
  #pragma pack(push, 1)
  struct CmdSpawnEntityPayload {
      uint8_t  class_revision_hash[32]; // 不可变类快照 SHA-256 哈希标识 (32B)
      float    initial_position[3];     // 初始空间物理三维坐标 (12B)
      uint32_t owner_player_id;         // 归属玩家/Agent ID (4B)
  };
  #pragma pack(pop)
  static_assert(sizeof(CmdSpawnEntityPayload) == 48, "CmdSpawnEntityPayload must be 48 bytes");
  ```

---

## 3. RPC 响应与异步事务回调格式 (RPC Response & Transaction Callback Formats)

### 3.1 通用响应头排布 (RpcResponseHeader: 24 Bytes)
所有对 RPC 请求的响应回复，Payload 起始位置统一为定长 24 字节的响应头：

```cpp
#pragma pack(push, 1)
struct RpcResponseHeader {
    uint32_t correlation_id;         // 对应请求的 correlation_id (4B)
    uint16_t response_code;          // 执行状态码 (0: SUCCESS, 其它见 Spec 28 错误码) (2B)
    uint16_t reserved_flags;         // 预留标记 (2B)
    uint64_t committed_revision;     // 提交后的全局世界版本号 (8B)
    uint32_t execution_duration_us;  // 服务端内核执行耗时 (微秒) (4B)
    uint32_t detail_payload_len;     // 附加错误或详情 Payload 长度 (4B)
  };
#pragma pack(pop)
static_assert(sizeof(RpcResponseHeader) == 24, "RpcResponseHeader must be exactly 24 bytes");
```

### 3.2 事务冲突详情报告载荷 (ConflictReportPayload: 24 Bytes)
当 `response_code == ERR_TRANSACTION_CONFLICT_STALE_READ` 时，附加的冲突详情结构体：

```cpp
#pragma pack(push, 1)
struct ConflictReportPayload {
    uint32_t conflict_entity_idx;    // 发生读写冲突的实体索引 (4B)
    uint16_t conflict_comp_type_id;  // 发生冲突的组件类型 ID (2B)
    uint16_t conflict_field_id;      // 发生冲突的具体字段 ID (2B)
    uint64_t transaction_read_rev;   // 事务读取时引用的版本号 (8B)
    uint64_t current_world_rev;      // 内核当前的最新版本号 (8B)
};
#pragma pack(pop)
static_assert(sizeof(ConflictReportPayload) == 24, "ConflictReportPayload must be 24 bytes");
```

---

## 4. 零拷贝命令编解码算法与幂等性保障 (Zero-Copy Codec & Idempotency Pipeline)

### 4.1 幂等性去重环形滑动窗口 (Idempotency Sliding Window)

```cpp
template <uint32_t kWindowSize = 1024>
class alignas(64) IdempotencyFilter {
public:
    struct Entry {
        uint32_t correlation_id = 0;
        uint32_t sender_actor_idx = 0;
        uint64_t executed_tick = 0;
        RpcResponseHeader cached_response{};
    };

    [[nodiscard]] bool CheckAndRecord(const CommandPduHeader& cmd, RpcResponseHeader& out_cached_resp) noexcept {
        if ((cmd.call_flags & 0x02) == 0) {
            return false; // 非幂等指令，正常放行
        }

        uint32_t slot = cmd.correlation_id % kWindowSize;
        const auto& entry = table_[slot];

        if (entry.correlation_id == cmd.correlation_id &&
            entry.sender_actor_idx == cmd.sender_actor_idx) {
            out_cached_resp = entry.cached_response;
            return true; // 命中间隙重试，返回缓存的先前应答
        }

        return false;
    }

    void CommitEntry(const CommandPduHeader& cmd, const RpcResponseHeader& resp, uint64_t current_tick) noexcept {
        uint32_t slot = cmd.correlation_id % kWindowSize;
        table_[slot] = Entry{
            .correlation_id = cmd.correlation_id,
            .sender_actor_idx = cmd.sender_actor_idx,
            .executed_tick = current_tick,
            .cached_response = resp
        };
    }

private:
    std::array<Entry, kWindowSize> table_{};
};
```

### 4.2 零拷贝命令解析算法 (Zero-Copy Command Parser)

```cpp
struct ParsedCommand {
    CommandPduHeader header;
    std::span<const uint8_t> method_payload;
};

[[nodiscard]] Result<ParsedCommand, ErrorCode> ParseCommandPayload(std::span<const uint8_t> pdu_payload) noexcept {
    if (pdu_payload.size() < sizeof(CommandPduHeader)) [[unlikely]] {
        return MakeError(ErrorCode::ERR_MALFORMED_PDU);
    }

    CommandPduHeader header{};
    std::memcpy(&header, pdu_payload.data(), sizeof(CommandPduHeader));

    // 转换大端字节序
    header.rpc_method_id     = BigEndianToHost16(header.rpc_method_id);
    header.call_flags        = BigEndianToHost16(header.call_flags);
    header.correlation_id    = BigEndianToHost32(header.correlation_id);
    header.sender_actor_idx  = BigEndianToHost32(header.sender_actor_idx);
    header.sender_actor_gen  = BigEndianToHost32(header.sender_actor_gen);
    header.timeout_ticks     = BigEndianToHost32(header.timeout_ticks);
    header.payload_checksum  = BigEndianToHost32(header.payload_checksum);

    std::span<const uint8_t> method_payload = pdu_payload.subspan(sizeof(CommandPduHeader));
    return ParsedCommand{ .header = header, .payload = method_payload };
}
```

---

## 5. 错误矩阵、安全鉴权与速率限制 (Error Matrix, Auth & Rate Limiting)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_AUTHORITY_PERMISSION_DENIED` | 发起者角色未具备执行该命令的权限掩码 | Layer-X / Auth Guard | P1 (High) | 拦截命令，向客户端发送权限拒绝响应，记录安全审计日志。 |
| `ERR_TRANSACTION_CONFLICT_STALE_READ` | OCC 读写集与并发已提交事务重叠 | Layer-K / OCC Engine | P2 (Medium) | 原子回滚事务，返回携带 `ConflictReportPayload` 的 NACK。 |
| `ERR_RPC_TIMEOUT` | 请求在服务队列等待超过 `timeout_ticks` | Layer-X / RPC Manager | P2 (Medium) | 放弃执行并丢弃该过期请求，向调用方返回超时终止响应。 |
| `ERR_COMMAND_PAYLOAD_INVALID` | 载荷长度与方法结构体定义不符 | Layer-X / CommandCodec | P1 (High) | 立即丢弃损坏命令帧，记录解码错误指标。 |
| `ERR_AUTHORITY_RATE_LIMIT_EXCEEDED` | 发起主体命令调用频率 $> 100\text{ops/s}$ | Layer-X / TokenBucket | P2 (Medium) | 令牌耗尽拒绝，触发 $1.0\text{s}$ 冷却惩罚。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实十六进制 OCC 事务提交与 ACK 响应夹具 (Test Fixture: Transaction RPC Hex)
- **原始命令数据包（20B Spec26Header + 24B CommandPduHeader + 16B CmdSubmitTxPayloadHeader）**：
  ```
  00000000: 47 57 45 31 00 01 00 10 00 00 03 e9 00 00 00 28  WLM1...........(
  00000010: a1 b2 c3 d4 01 02 00 03 00 00 07 d0 00 00 00 2a  ...............*
  00000020: 00 00 00 01 00 00 00 3c 00 00 00 00 00 00 00 00  .......<........
  00000030: 00 00 00 64 00 02 00 01 00 00 00 10              ...d........
  ```
  - 解析验证：`pdu_type == 0x0010` (PDU_TRANSACTION_SUBMIT), `rpc_method_id == 0x0102` (CMD_SUBMIT_TRANSACTION), `correlation_id == 2000`, `base_world_revision == 100`。
- **断言门禁**：
  1. 正常提交返回 `response_code == 0` (SUCCESS) 且 `committed_revision == 101`；
  2. 模拟版本过旧（如当前内核已是版本 105），精确返回 `response_code == ERR_TRANSACTION_CONFLICT_STALE_READ` 与详细冲突坐标。

### 6.2 真实幂等性重复请求过滤夹具 (Test Fixture: Idempotent Retries)
- **测试配置**：
  - 连续向服务端发送 100 次携带相同 `correlation_id = 8888` 与 `call_flags = 0x02` 的实体扣费事务；
- **断言门禁**：
  1. 服务端内核仅实际执行 1 次状态扣减（世界代数状态无损）；
  2. 其余 99 次请求在 $5\,\mu\text{s}$ 内直接命中滑动窗口并返回先前缓存的 `RpcResponseHeader`。

### 6.3 真实 10,000 TPS 高通量并发 RPC 压测门禁 (Test Fixture: 10k TPS RPC Stress)
- **测试配置**：
  - 1,024 个并发客户端持续发起非冲突移动与交互 RPC 命令；
- **断言门禁**：
  1. 系统稳定维持 $\ge 10,000\,\text{TPS}$ 吞吐量；
  2. 单个 RPC 请求端到端处理耗时 P99 延迟严格 $\le 1.50\text{ms}$，内存常驻稳定在配额以内，内存泄漏恒为 0 字节。
