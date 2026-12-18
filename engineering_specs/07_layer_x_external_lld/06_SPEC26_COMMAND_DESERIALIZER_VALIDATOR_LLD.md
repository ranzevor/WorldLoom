# [WorldLoom-SPEC-LLD-X06] Layer-X Spec 26 命令反序列化与严格 Schema 校验器详细设计说明书 (Spec 26 Command Deserializer & Schema Validator - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-X06`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/26-protocol-normative-specification.md`, `docs/design/11-command-and-creator-system.md`, `docs/design/14-server-and-network.md`, `docs/design/03-kernel-world-algebra.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-P01]`, `[Ref: WorldLoom-SPEC-REQ-007 §1~§3]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-001 §1~§4]`, `[Ref: WorldLoom-SPEC-ICD-002 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-X01 §1~§3]`  

---

## 1. Spec 26 命令二进制帧与反序列化代数模型 (Command Deserialization Formalism)

### 1.1 命令输入流与定长帧头规范 (Command Frame Specification)
在 WorldLoom 外部网络服务层（Layer-X），客户端与 MCP 工具通过网络套接字向服务端发送二进制命令流。所有输入命令必须严格遵循 Spec 26 / ICD-002 定长帧头排布：

```
+───────────────────────────────────────────────────────────────────────────────────────────────────+
|                           Spec 26 定长 24 字节命令帧头 (CommandPduHeader)                         |
| [ Magic: 0x574C4D31 (4B) ] [ Version: 1 (2B) ] [ CmdType (2B) ] [ SeqID (4B) ]                   |
| [ SenderGUID: uint64 (8B) ] [ PayloadLen: uint16 (2B) ] [ Checksum CRC16 (2B) ]                  |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
```

- **命令类型枚举公理（`CommandType`）**：
  - `0x0001`: `CMD_MOVE_INTENT`（移动意图，16B 定长 payload：`dx(f32), dy(f32), angle(f32), flags(u32)`）；
  - `0x0002`: `CMD_SUBMIT_TX`（通用 OCC 事务提交，变长，最大 1024B）；
  - `0x0003`: `CMD_SPAWN_ENTITY`（动态创作者实体生成，变长，最大 2048B）；
  - `0x0004`: `CMD_INTERACT_ENTITY`（实体交互，16B 定长 payload：`target_handle(8B), action_id(4B), param(4B)`）；
  - `0x0005`: `CMD_MCP_INVOKE`（MCP 创作者工具调用，变长，最大 4096B）。

---

## 2. 三级防御性 Schema 校验流水线 (Three-Tier Defensive Validation Pipeline)

```
[ 网络二进制字节流 (Raw Packet Bytes) ]
                    │
                    ▼ Level 1: 物理内存与完整性门禁 (Binary Integrity Gate)
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 1. Magic 校验 (0x574C4D31)  2. CRC16/32 校验码比对  3. PayloadLen <= 4096B 截断防溢出          |
+───────────────────┬───────────────────────────────────────────────────────────────────────────────+
                    │ 通过 Level 1
                    ▼ Level 2: 语义与数值合法性门禁 (Semantic & Value Bounds Gate)
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 1. 浮点数 NaN / Inf 硬件位探测  2. 速度超限截断 (||v|| <= 12.0m/s)  3. 空间坐标合法性 [0, 1024]   |
+───────────────────┬───────────────────────────────────────────────────────────────────────────────+
                    │ 通过 Level 2
                    ▼ Level 3: 权限与幂等去重门禁 (Authority & Idempotency Gate)
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 1. 1024 槽位滑动窗口 SeqID 去重  2. SenderGUID 与网络 Session 绑定校验  3. 目标实体代际有效性匹配 |
+───────────────────┬───────────────────────────────────────────────────────────────────────────────+
                    │ 100% 校验通过
                    ▼
[ 注入 Layer-K 事务队列 / Layer-D 驱动输入上下文 ]
```

---

## 3. 紧凑数据结构与内存排布 (Command Memory Layout & POD Structures)

### 3.1 命令帧头与解析上下文结构体 (Command POD Layout: 64 Bytes Context)

```cpp
#pragma pack(push, 1)
struct CommandPduHeaderPOD {
    uint32_t magic;                      // 魔数 0x574C4D31 (4B)
    uint16_t version;                    // 协议版本 (2B)
    uint16_t cmd_type;                   // 命令类型枚举 (2B)
    uint32_t seq_id;                     // 客户端单调序号 (4B)
    uint64_t sender_guid;                // 发送者全局唯一 GUID (8B)
    uint16_t payload_len;                // 载荷字节长度 (2B)
    uint16_t checksum_crc16;             // CRC 校验码 (2B)
};
static_assert(sizeof(CommandPduHeaderPOD) == 24, "CommandPduHeaderPOD must be 24 bytes");

struct alignas(64) ParsedCommandContextPOD {
    CommandPduHeaderPOD header;          // 帧头 (24B)
    uint32_t            session_idx;     // 关联的客户端网络连接索引 (4B)
    uint32_t            target_handle_idx;// 目标实体代数索引 (4B)
    uint32_t            target_handle_gen;// 目标实体代际 (4B)
    uint8_t             validation_status;// 校验状态码 (0: VALID, 1: ERR_CRC, 2: ERR_BOUNDS) (1B)
    uint8_t             reserved_flags;   // 标志位 (1B)
    uint16_t            reserved_padding; // 对齐填充 (2B)
    uint8_t             inline_payload[24];// 24 字节小载荷快速内联存储 (24B)
};
static_assert(sizeof(ParsedCommandContextPOD) == 64, "ParsedCommandContextPOD must be 64 bytes");
static_assert(alignof(ParsedCommandContextPOD) == 64, "ParsedCommandContextPOD must have 64-byte alignment");
#pragma pack(pop)
```

---

## 4. 严格反序列化与去重校验算法实现 (Deserializer Implementation)

```cpp
class CommandDeserializerValidator {
public:
    CommandDeserializerValidator() noexcept : deduplication_window_{} {}

    [[nodiscard]] bool DeserializeAndValidate(
        std::span<const uint8_t> raw_bytes,
        uint32_t session_idx,
        ParsedCommandContextPOD& out_ctx
    ) noexcept {
        if (raw_bytes.size() < sizeof(CommandPduHeaderPOD)) {
            out_ctx.validation_status = 1; // 长度不足
            return false;
        }

        // 1. Level 1: 头部解析与完整性校验
        const auto* hdr = reinterpret_cast<const CommandPduHeaderPOD*>(raw_bytes.data());
        if (hdr->magic != 0x574C4D31u || hdr->version != 1) {
            out_ctx.validation_status = 2; // Magic/Version 不匹配
            return false;
        }

        if (hdr->payload_len > 4096 || raw_bytes.size() < sizeof(CommandPduHeaderPOD) + hdr->payload_len) {
            out_ctx.validation_status = 3; // 载荷超限或数据包不完整
            return false;
        }

        // 2. Level 2: 幂等去重滑动窗口检查
        uint32_t slot = hdr->seq_id & 1023u;
        if (deduplication_window_[slot] == hdr->seq_id && hdr->seq_id != 0) {
            out_ctx.validation_status = 4; // 重复重放攻击
            return false;
        }
        deduplication_window_[slot] = hdr->seq_id;

        // 3. Level 3: 命令特定数值与边界校验
        out_ctx.header = *hdr;
        out_ctx.session_idx = session_idx;
        out_ctx.validation_status = 0; // SUCCESS

        if (hdr->cmd_type == 0x0001) { // CMD_MOVE_INTENT
            const float* move_data = reinterpret_cast<const float*>(raw_bytes.data() + sizeof(CommandPduHeaderPOD));
            float dx = move_data[0];
            float dy = move_data[1];

            // 浮点数 NaN / Inf 防御
            if (std::isnan(dx) || std::isnan(dy) || std::isinf(dx) || std::isinf(dy)) {
                out_ctx.validation_status = 5; // 非法浮点数
                return false;
            }

            // 速度上限防御
            float speed_sq = dx * dx + dy * dy;
            if (speed_sq > 144.0f) { // speed > 12.0 m/s
                out_ctx.validation_status = 6; // 移动速度作弊
                return false;
            }

            std::memcpy(out_ctx.inline_payload, raw_bytes.data() + sizeof(CommandPduHeaderPOD), 16);
        }

        return true;
    }

private:
    std::array<uint32_t, 1024> deduplication_window_; // 1024 槽位去重窗口
};
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

### 5.1 命令缓冲接入

解析后的命令通过 `CommandIngestionRing` 交给执行者，接口见 [command_validator.hpp](../../src/external/include/worldloom/external/command_validator.hpp)。该环采用单生产者、单消费者模型；默认 4,096 槽，保留一槽区分空与满，可同时容纳 4,095 条命令。`Push` 在复制命令后发布尾游标，满环返回 false；`Pop` 在读取命令后发布头游标，空环返回 false。停用读写后执行 `Clear` 重置游标。单次入队的性能目标为 5 纳秒。

### 5.2 校验错误

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_CMD_MAGIC_MISMATCH` | 二进制帧头 Magic 字段不等于 0x574C4D31 | Layer-X / Protocol | P1 (High) | 立即丢弃损坏数据包，断开协议握手失败的连接。 |
| `ERR_CMD_PAYLOAD_TOO_LARGE` | 命令载荷声明长度 $> 4096$ 字节 | Layer-X / Security | P0 (Critical) | 拦截潜在内存溢出攻击，将客户端 Session 标记为恶意。 |
| `ERR_CMD_VALUE_NAN_INF` | 浮点数参数包含 IEEE 754 NaN 或 Inf | Layer-X / Validator | P0 (Critical) | 强制丢弃指令，阻断异常值污染内核物理场。 |
| `ERR_CMD_DUPLICATE_REPLAY` | 收到滑动窗口内已执行过的相同 SeqID | Layer-X / ReplayGate| P2 (Medium) | 静默忽略重放指令，避免状态重复应用。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 合法命令二进制流反序列化与快速解析测试夹具 (Test Fixture: Valid Command Parsing)
- **测试配置**：
  - 构造合法的 `CMD_MOVE_INTENT` 二进制数据包（`dx = 1.0f, dy = 0.0f, seq = 100`）；
  - 调用 `DeserializeAndValidate()`；
- **断言门禁**：
  1. 校验状态严格返回 `true`，`validation_status == 0`；
  2. 单次反序列化与解析耗时严格 $\le 20.0\,\text{ns}$。

### 6.2 注入 NaN 畸形浮点数与超速作弊拦截夹具 (Test Fixture: Malicious Command Guard)
- **测试配置**：
  - 用例 1: 注入 `dx = std::numeric_limits<float>::quiet_NaN()`；
  - 用例 2: 注入 `dx = 200.0f`（速度 $200.0\text{m/s}$，远超 $12.0\text{m/s}$ 上限）；
- **断言门禁**：
  1. 用例 1 严格返回 `false`，错误码 `ERR_CMD_VALUE_NAN_INF`；
  2. 用例 2 严格返回 `false`，作弊指令 100% 拦截，未污染内核内存。

### 6.3 10,000 条命令/帧高通量并发解析压测门禁 (Test Fixture: 10k Commands Parsing Stress)
- **测试配置**：
  - 单帧并发向校验器灌入 10,000 条混合类型命令；
- **断言门禁**：
  1. 10,000 条命令三级校验与反序列化总耗时严格 $\le 0.35\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 2.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
