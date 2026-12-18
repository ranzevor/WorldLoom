#pragma once

#include "worldloom/core/types.hpp"
#include <bit>
#include <concepts>
#include <cstddef>
#include <string_view>

namespace worldloom::protocol {

using namespace worldloom::core;

// 协议魔数与主版本号常量
inline constexpr u32 kSpec26Magic = 0x574C4D31u; // ASCII 'WLM1'
inline constexpr u16 kSpec26Version = 0x0001u;   // v1.0
inline constexpr u32 kMaxPayloadSize = 65536u;   // 单包有效载荷上限 64KB

// 大端序与主机序互转内联辅助函数
[[nodiscard]] constexpr u16 HostToBigEndian16(u16 val) noexcept {
    if constexpr (std::endian::native == std::endian::little) {
#if defined(__cpp_lib_byteswap)
        return std::byteswap(val);
#else
        return static_cast<u16>((val << 8) | (val >> 8));
#endif
    } else {
        return val;
    }
}

[[nodiscard]] constexpr u16 BigEndianToHost16(u16 val) noexcept {
    return HostToBigEndian16(val);
}

[[nodiscard]] constexpr u32 HostToBigEndian32(u32 val) noexcept {
    if constexpr (std::endian::native == std::endian::little) {
#if defined(__cpp_lib_byteswap)
        return std::byteswap(val);
#else
        return ((val & 0x000000FFu) << 24) |
               ((val & 0x0000FF00u) << 8) |
               ((val & 0x00FF0000u) >> 8) |
               ((val & 0xFF000000u) >> 24);
#endif
    } else {
        return val;
    }
}

[[nodiscard]] constexpr u32 BigEndianToHost32(u32 val) noexcept {
    return HostToBigEndian32(val);
}

[[nodiscard]] constexpr u64 HostToBigEndian64(u64 val) noexcept {
    if constexpr (std::endian::native == std::endian::little) {
#if defined(__cpp_lib_byteswap)
        return std::byteswap(val);
#else
        return (static_cast<u64>(HostToBigEndian32(static_cast<u32>(val))) << 32) |
               static_cast<u64>(HostToBigEndian32(static_cast<u32>(val >> 32)));
#endif
    } else {
        return val;
    }
}

[[nodiscard]] constexpr u64 BigEndianToHost64(u64 val) noexcept {
    return HostToBigEndian64(val);
}

// 强类型 PDU Type 消息枚举 (Spec 26 权威注册表)
enum class PduType : u16 {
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

[[nodiscard]] constexpr std::string_view GetPduTypeName(PduType type) noexcept {
    switch (type) {
        case PduType::PDU_HANDSHAKE_REQ: return "PDU_HANDSHAKE_REQ";
        case PduType::PDU_HANDSHAKE_RESP: return "PDU_HANDSHAKE_RESP";
        case PduType::PDU_HEARTBEAT_PING: return "PDU_HEARTBEAT_PING";
        case PduType::PDU_HEARTBEAT_PONG: return "PDU_HEARTBEAT_PONG";
        case PduType::PDU_DISCONNECT: return "PDU_DISCONNECT";
        case PduType::PDU_TRANSACTION_SUBMIT: return "PDU_TRANSACTION_SUBMIT";
        case PduType::PDU_TRANSACTION_COMMIT_ACK: return "PDU_TRANSACTION_COMMIT_ACK";
        case PduType::PDU_TRANSACTION_ABORT_NACK: return "PDU_TRANSACTION_ABORT_NACK";
        case PduType::PDU_ENTITY_SPAWN: return "PDU_ENTITY_SPAWN";
        case PduType::PDU_ENTITY_DESPAWN: return "PDU_ENTITY_DESPAWN";
        case PduType::PDU_DELTABLOCK_BROADCAST: return "PDU_DELTABLOCK_BROADCAST";
        case PduType::PDU_OBSERVATION_STREAM: return "PDU_OBSERVATION_STREAM";
        case PduType::PDU_SHARD_HANDOFF_PREPARE: return "PDU_SHARD_HANDOFF_PREPARE";
        case PduType::PDU_SHARD_HANDOFF_PREPARE_ACK: return "PDU_SHARD_HANDOFF_PREPARE_ACK";
        case PduType::PDU_SHARD_HANDOFF_COMMIT: return "PDU_SHARD_HANDOFF_COMMIT";
        case PduType::PDU_SHARD_HANDOFF_ABORT: return "PDU_SHARD_HANDOFF_ABORT";
        case PduType::PDU_REGISTER_CLASS_REVISION_REQ: return "PDU_REGISTER_CLASS_REVISION_REQ";
        case PduType::PDU_REGISTER_CLASS_REVISION_RESP: return "PDU_REGISTER_CLASS_REVISION_RESP";
        case PduType::PDU_ERROR_NOTIFICATION: return "PDU_ERROR_NOTIFICATION";
        case PduType::PDU_TELEMETRY_METRICS_REPORT: return "PDU_TELEMETRY_METRICS_REPORT";
        default: return "PDU_UNKNOWN";
    }
}

#pragma pack(push, 1)
// Spec 26 定长 20 字节二进制帧头结构体 (Packed 1-Byte Alignment)
struct Spec26Header {
    u32 magic;        // 0x00..0x03: 0x574C4D31 ('WLM1')
    u16 version;      // 0x04..0x05: 协议主版本号 (0x0001)
    u16 pdu_type;     // 0x06..0x07: 消息类型枚举
    u32 sequence_id;  // 0x08..0x0B: 消息流水序号
    u32 payload_len;  // 0x0C..0x0F: 有效载荷字节数
    u32 checksum;     // 0x10..0x13: IEEE 802.3 CRC32 校验和

    [[nodiscard]] constexpr bool IsMagicValid() const noexcept {
        return magic == kSpec26Magic;
    }

    [[nodiscard]] constexpr bool IsVersionValid() const noexcept {
        return version == kSpec26Version;
    }

    [[nodiscard]] constexpr PduType GetPduType() const noexcept {
        return static_cast<PduType>(pdu_type);
    }
};
#pragma pack(pop)

static_assert(sizeof(Spec26Header) == 20, "Spec26Header must be exactly 20 bytes");
static_assert(offsetof(Spec26Header, magic) == 0, "magic offset must be 0");
static_assert(offsetof(Spec26Header, version) == 4, "version offset must be 4");
static_assert(offsetof(Spec26Header, pdu_type) == 6, "pdu_type offset must be 6");
static_assert(offsetof(Spec26Header, sequence_id) == 8, "sequence_id offset must be 8");
static_assert(offsetof(Spec26Header, payload_len) == 12, "payload_len offset must be 12");
static_assert(offsetof(Spec26Header, checksum) == 16, "checksum offset must be 16");
static_assert(TriviallyCopyablePOD<Spec26Header>, "Spec26Header must be a standard-layout trivially copyable POD");

} // namespace worldloom::protocol
