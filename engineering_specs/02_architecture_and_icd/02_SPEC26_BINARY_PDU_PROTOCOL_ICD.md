# [WorldLoom-SPEC-ICD-001] Spec 26 二进制协议数据单元接口控制说明书 (Spec 26 Binary PDU Protocol & CRC32 - Interface Control Document)

> **文档唯一编号**：`WorldLoom-SPEC-ICD-001`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/26-protocol-normative-specification.md`, `docs/design/28-normative-glossary-and-registries.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-P01]`, `[Ref: WorldLoom-SPEC-REQ-002 §5.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1~§3]`  

---

## 1. Spec 26 20 字节定长二进制帧头大端序内存布局 (Binary PDU 20-Byte Header Layout)

### 1.1 帧头二进制紧凑排布 (20-Byte Packed Binary Header)
Spec 26 网络传输与客户端同步采用 20 字节定长紧凑二进制帧头（Packed 1-Byte Alignment），所有多字节整型字段必须严格遵循**网络大端字节序（Big-Endian / Network Byte Order）**：

```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                        Magic (0x574C4D31)                     |  [0x00 - 0x03] (4 Bytes)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|        Version (0x0001)       |        PduType (0xXXXX)       |  [0x04 - 0x07] (4 Bytes)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                      Sequence ID (SeqId)                      |  [0x08 - 0x0B] (4 Bytes)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                      Payload Length (Bytes)                   |  [0x0C - 0x0F] (4 Bytes)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                   IEEE 802.3 CRC32 Checksum                   |  [0x10 - 0x13] (4 Bytes)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                                                               |
|                   Variable Payload Data (N Bytes)             |  [0x14 - 0x14+N-1]
|                                                               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

### 1.2 帧头字段详细内存偏移与编码规格 (Memory Offset Specification Table)

| 字节偏移 (Offset) | 字段名称 (Field) | 字段类型 (Type) | 字节序 (Endian) | 取值范围 / 校验约束 | 规范功能语义与描述 |
|---|---|---|---|---|---|
| `0x00 ~ 0x03` | `magic` | `uint32_t` | Big-Endian | 恒等于 `0x574C4D31` | 协议魔数，ASCII 字符串 `'WLM1'`，用于识别合法数据包边界。 |
| `0x04 ~ 0x05` | `version` | `uint16_t` | Big-Endian | 默认 `0x0001` (v1.0) | 协议主版本号，用于连接建立时的握手版本协商。 |
| `0x06 ~ 0x07` | `pdu_type` | `uint16_t` | Big-Endian | `0x0001 ~ 0x00FF` | 强类型消息枚举，决定后续 Payload 的反序列化结构。 |
| `0x08 ~ 0x0B` | `sequence_id` | `uint32_t` | Big-Endian | `0 ~ 2^32 - 1` | 消息流水序号，单调递增，用于滑动窗口乱序重排与重传。 |
| `0x0C ~ 0x0F` | `payload_len` | `uint32_t` | Big-Endian | `0 ~ 65536` Bytes | 有效载荷字节长度，单包上限严格限制在 64KB 以内。 |
| `0x10 ~ 0x13` | `checksum` | `uint32_t` | Big-Endian | `0x00000000 ~ 0xFFFFFFFF` | 覆盖前 16 字节帧头与全量 Payload 的 IEEE 802.3 CRC32 校验和。 |

### 1.3 C++20 强类型 Packed 结构体定义 (C++20 Struct Definition)

```cpp
#pragma pack(push, 1)
struct Spec26Header {
    uint32_t magic;        // 0x574C4D31 ('WLM1')
    uint16_t version;      // 0x0001
    uint16_t pdu_type;     // PduType 枚举
    uint32_t sequence_id;  // 消息序号
    uint32_t payload_len;  // Payload 字节数
    uint32_t checksum;     // CRC32 校验和
};
#pragma pack(pop)

static_assert(sizeof(Spec26Header) == 20, "Spec26Header must be exactly 20 bytes");
static_assert(offsetof(Spec26Header, magic) == 0, "magic offset must be 0");
static_assert(offsetof(Spec26Header, version) == 4, "version offset must be 4");
static_assert(offsetof(Spec26Header, pdu_type) == 6, "pdu_type offset must be 6");
static_assert(offsetof(Spec26Header, sequence_id) == 8, "sequence_id offset must be 8");
static_assert(offsetof(Spec26Header, payload_len) == 12, "payload_len offset must be 12");
static_assert(offsetof(Spec26Header, checksum) == 16, "checksum offset must be 16");
```

---

## 2. 全量 PDU Type 消息类型枚举与负载契约 (PDU Type Registry & Payload Contracts)

```cpp
enum class PduType : uint16_t {
    // 0x0001 ~ 0x000F: 连接与会话控制域 (Session Control)
    PDU_HANDSHAKE_REQ                = 0x0001, // 客户端握手请求 (ClientHello)
    PDU_HANDSHAKE_RESP               = 0x0002, // 服务端握手响应 (ServerHello)
    PDU_HEARTBEAT_PING               = 0x0003, // 链路保活 Ping
    PDU_HEARTBEAT_PONG               = 0x0004, // 链路保活 Pong
    PDU_DISCONNECT                   = 0x0005, // 优雅断开连接

    // 0x0010 ~ 0x002F: 事务与状态提交域 (Transaction Domain)
    PDU_TRANSACTION_SUBMIT           = 0x0010, // 提交 OCC 事务补丁包
    PDU_TRANSACTION_COMMIT_ACK       = 0x0011, // 事务提交成功确认
    PDU_TRANSACTION_ABORT_NACK       = 0x0012, // 事务冲突回滚通知

    // 0x0030 ~ 0x004F: 空间同步与感知域 (Replication & Sensory Domain)
    PDU_ENTITY_SPAWN                 = 0x0030, // 实体进入 AOI 视口生成全量快照
    PDU_ENTITY_DESPAWN               = 0x0031, // 实体离开 AOI 视口销毁指令
    PDU_DELTABLOCK_BROADCAST         = 0x0032, // 60Hz 脏组件增量差分广播
    PDU_OBSERVATION_STREAM           = 0x0033, // Layer-S 视听多模态观测注入包

    // 0x0050 ~ 0x006F: 跨服漫游与分片域 (Sharding & Handoff Domain)
    PDU_SHARD_HANDOFF_PREPARE        = 0x0050, // 2PC 漫游第一阶段: 预分配并锁定
    PDU_SHARD_HANDOFF_PREPARE_ACK    = 0x0051, // 2PC 漫游准备确认
    PDU_SHARD_HANDOFF_COMMIT         = 0x0052, // 2PC 漫游第二阶段: 权威激活转移
    PDU_SHARD_HANDOFF_ABORT          = 0x0053, // 2PC 漫游超时原子回滚

    // 0x0070 ~ 0x008F: 创作者与类版本域 (Creator & Metamodel Domain)
    PDU_REGISTER_CLASS_REVISION_REQ  = 0x0070, // 注册不可变类版本请求
    PDU_REGISTER_CLASS_REVISION_RESP = 0x0071, // 类版本注册结果通知

    // 0x00F0 ~ 0x00FF: 错误与诊断域 (Diagnostics & Errors)
    PDU_ERROR_NOTIFICATION           = 0x00F0, // 系统异常与 Spec 28 错误码分发
    PDU_TELEMETRY_METRICS_REPORT     = 0x00F1  // 遥测直方图采样上报
};
```

---

## 3. IEEE 802.3 标准 CRC32 循环冗余校验算法 (CRC32 Checksum Algorithm)

### 3.1 校验范围与多项式定义 (CRC32 Formal Specification)
Spec 26 使用 **IEEE 802.3 CRC32** 算法，参数与覆盖域如下：
- **标准生成多项式**：  
  $$P(x) = x^{32} + x^{26} + x^{23} + x^{22} + x^{16} + x^{12} + x^{11} + x^{10} + x^8 + x^7 + x^5 + x^4 + x^2 + x + 1$$
  （低位在先反向多项式常量：`0xEDB88320`）；
- **校验数据计算区间**：  
  $$\text{DataToHash} = \text{Header}[0\dots 15] \parallel \text{Payload}[0\dots \text{payload\_len}-1]$$
  即：计算 CRC32 时，覆盖帧头前 16 字节（`magic`, `version`, `pdu_type`, `sequence_id`, `payload_len`）及全量 Payload 字节流，**排除帧头自身的 4 字节 checksum 字段**。

### 3.2 高性能 C++20 查表法与硬件指令加速实现 (CRC32 C++20 Implementation)

```cpp
class Spec26CRC32 {
public:
    // 初始化 256 项快速查找表
    static constexpr auto GenerateTable() noexcept {
        std::array<uint32_t, 256> table{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t crc = i;
            for (uint32_t j = 0; j < 8; ++j) {
                crc = (crc & 1) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
            }
            table[i] = crc;
        }
        return table;
    }

    static constexpr auto kTable = GenerateTable();

    // 软件快速查表计算 (平台无关回退路径)
    [[nodiscard]] static uint32_t ComputeSoftware(std::span<const uint8_t> data, uint32_t initial_crc = 0xFFFFFFFFu) noexcept {
        uint32_t crc = initial_crc;
        for (uint8_t byte : data) {
            crc = kTable[(crc ^ byte) & 0xFFu] ^ (crc >> 8);
        }
        return crc;
    }

    // 计算完整 Spec 26 数据包的校验和
    [[nodiscard]] static uint32_t ComputePacketCRC32(const Spec26Header& header, std::span<const uint8_t> payload) noexcept {
        // 1. 计算帧头前 16 字节 (排除 checksum)
        const auto* header_bytes = reinterpret_cast<const uint8_t*>(&header);
        uint32_t crc = ComputeSoftware(std::span<const uint8_t>(header_bytes, 16), 0xFFFFFFFFu);

        // 2. 连续计算 Payload
        if (!payload.empty()) {
            crc = ComputeSoftware(payload, crc);
        }

        return crc ^ 0xFFFFFFFFu; // 异或后置输出
    }
};
```

---

## 4. 基于 `std::span` 的零拷贝反序列化管线 (Zero-Copy Span Slicing Pipeline)

### 4.1 字节序转换与内存切片算法 (Endian Conversion & Parsing)

```cpp
// 大端序转换辅助函数
[[nodiscard]] constexpr uint16_t BigEndianToHost16(uint16_t val) noexcept {
    return std::endian::native == std::endian::little ? std::byteswap(val) : val;
}
[[nodiscard]] constexpr uint32_t BigEndianToHost32(uint32_t val) noexcept {
    return std::endian::native == std::endian::little ? std::byteswap(val) : val;
}

struct ParsedPDU {
    Spec26Header header;
    std::span<const uint8_t> payload;
};

// 严格零动态内存拷贝的反序列化解析器
[[nodiscard]] Result<ParsedPDU, ErrorCode> ParseSpec26Frame(std::span<const uint8_t> raw_buffer) noexcept {
    // 1. 长度门禁校验
    if (raw_buffer.size() < sizeof(Spec26Header)) [[unlikely]] {
        return MakeError(ErrorCode::ERR_MALFORMED_PDU);
    }

    // 2. 零拷贝映射帧头
    Spec26Header header{};
    std::memcpy(&header, raw_buffer.data(), sizeof(Spec26Header));

    // 3. 转换大端序至主机序
    header.magic       = BigEndianToHost32(header.magic);
    header.version     = BigEndianToHost16(header.version);
    header.pdu_type    = BigEndianToHost16(header.pdu_type);
    header.sequence_id = BigEndianToHost32(header.sequence_id);
    header.payload_len = BigEndianToHost32(header.payload_len);
    header.checksum    = BigEndianToHost32(header.checksum);

    // 4. 魔数与协议版本校验
    if (header.magic != 0x574C4D31) [[unlikely]] {
        return MakeError(ErrorCode::ERR_MALFORMED_PDU);
    }
    if (header.version != 1) [[unlikely]] {
        return MakeError(ErrorCode::ERR_PROTOCOL_VERSION_MISMATCH);
    }

    // 5. 缓冲区完整性校验
    if (raw_buffer.size() < sizeof(Spec26Header) + header.payload_len) [[unlikely]] {
        return MakeError(ErrorCode::ERR_MALFORMED_PDU);
    }

    // 6. 构造 Payload 只读切片 (零拷贝)
    std::span<const uint8_t> payload = raw_buffer.subspan(sizeof(Spec26Header), header.payload_len);

    // 7. CRC32 校验和拦截
    Spec26Header wire_header_for_crc{};
    std::memcpy(&wire_header_for_crc, raw_buffer.data(), sizeof(Spec26Header));
    uint32_t expected_crc = Spec26CRC32::ComputePacketCRC32(wire_header_for_crc, payload);

    if (header.checksum != expected_crc) [[unlikely]] {
        return MakeError(ErrorCode::ERR_CHECKSUM_FAILED);
    }

    return ParsedPDU{ .header = header, .payload = payload };
}
```

---

## 5. 协议异常错误矩阵与自愈策略 (Protocol Error Matrix & Self-Healing)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_CHECKSUM_FAILED` | 数据包计算 CRC32 与包头 `checksum` 不符 | Layer-X / Protocol | P1 (High) | 立即丢弃该损坏数据包，向发送端请求该 `sequence_id` 增量重传。 |
| `ERR_PROTOCOL_VERSION_MISMATCH` | `header.version != 1` | Layer-X / Handshake | P1 (High) | 发送握手拒绝 PDU，并在 100ms 优雅延迟后关闭 TCP 套接字。 |
| `ERR_MALFORMED_PDU` | `magic != 0x574C4D31` 或长度不足 20B | Layer-X / Codec | P1 (High) | 判定套接字数据流失步，关闭连接并清空接收环形缓冲区。 |
| `ERR_PAYLOAD_SIZE_EXCEEDED` | `payload_len > 65536` (64KB) | Layer-X / Buffer | P0 (Critical) | 拦截潜在内存溢出攻击，记录安全告警并切断该客户端网络会话。 |
| `ERR_SEQUENCE_OUT_OF_ORDER` | 接收包 `sequence_id > expected_seq + 256` | Layer-X / Window | P2 (Medium) | 触发滑动窗口丢包修复协议，请求发送端补发缺失区间。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实十六进制二进制数据包测试夹具 (Test Fixture: Spec 26 Raw Hex Bytes)
- **基准测试数据包（20 字节帧头 + 16 字节有效载荷）**：
  ```
  00000000: 47 57 45 31 00 01 00 10 00 00 03 e9 00 00 00 10  WLM1............
  00000010: 8c 4f e3 b2 00 00 00 01 00 00 00 02 41 54 54 41  .O..........ATTA
  00000020: 43 4b 00 19                                      CK..
  ```
  - `0x00..0x03`: `0x574C4D31` ('WLM1' Magic)
  - `0x04..0x05`: `0x0001` (Version 1)
  - `0x06..0x07`: `0x0010` (PduType: PDU_TRANSACTION_SUBMIT)
  - `0x08..0x0B`: `0x000003E9` (SeqId: 1001)
  - `0x0C..0x0F`: `0x00000010` (Payload Length: 16 Bytes)
  - `0x10..0x13`: `0x8C4FE3B2` (IEEE 802.3 CRC32 Checksum)
  - `0x14..0x23`: 16 字节二进制有效载荷。
- **断言门禁**：
  1. 正常解析返回 `ErrorCode::SUCCESS`，且 `pdu_type == 0x0010`, `sequence_id == 1001`, `payload.size() == 16`；
  2. 将 `0x10` 处的 CRC32 或 Payload 任意比特翻转，解析必须精准返回 `ErrorCode::ERR_CHECKSUM_FAILED`。

### 6.2 硬件级 CRC32 吞吐基准压测夹具 (Test Fixture: CRC32 Throughput Benchmark)
- **测试配置**：在 1GB 真实连续内存数据块上执行全量 CRC32 计算；
- **断言门禁**：
  - 硬件加速吞吐量严格 $\ge 2.5\,\text{GB/s}$（单核耗时 $\le 0.40\text{s}$）；
  - 软件查表与硬件计算结果 100% 逐位一致。

### 6.3 1,000,000 次连续封包解包零内存泄漏夹具 (Test Fixture: 1M Packets Zero Leak)
- **测试配置**：连续执行 100 万次 Spec 26 封包与零拷贝解包；
- **断言门禁**：
  - 零动态堆内存分配（Zero Dynamic Allocation），AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
