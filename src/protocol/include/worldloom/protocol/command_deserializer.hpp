#pragma once

#include "command.hpp"
#include "codec.hpp"
#include "worldloom/core/types.hpp"
#include "worldloom/core/error_codes.hpp"
#include <array>
#include <cmath>
#include <cstring>
#include <span>

namespace worldloom::protocol {

using namespace worldloom::core;

// 解析后的命令上下文结构体 (定长 64 字节，Cache-Line 对齐)
#pragma pack(push, 1)
struct alignas(64) ParsedCommandContextPOD {
    CommandPduHeader header;              // 0x00..0x17: 24 字节命令头 (24B)
    u32              session_idx;         // 0x18..0x1B: 关联的客户端网络连接索引 (4B)
    u32              target_handle_idx;   // 0x1C..0x1F: 目标实体槽位索引 (4B)
    u32              target_handle_gen;   // 0x20..0x23: 目标实体代际 (4B)
    u8               validation_status;   // 0x24: 校验状态码 (0: VALID, 其它为错误代码) (1B)
    u8               reserved_flags;      // 0x25: 标志位 (1B)
    u16              reserved_padding;    // 0x26..0x27: 对齐填充 (2B)
    u8               inline_payload[24];  // 0x28..0x3F: 24 字节小载荷快速内联存储 (24B)
};
#pragma pack(pop)

static_assert(sizeof(ParsedCommandContextPOD) == 64, "ParsedCommandContextPOD must be exactly 64 bytes");
static_assert(alignof(ParsedCommandContextPOD) == 64, "ParsedCommandContextPOD must have 64-byte alignment");

// 1024 槽位幂等性去重环形滑动窗口
template <u32 kWindowSize = 1024>
class alignas(64) IdempotencyFilter {
public:
    struct Entry {
        u32               correlation_id = 0;
        u32               sender_actor_idx = 0;
        u64               executed_tick = 0;
        RpcResponseHeader cached_response{};
    };

    IdempotencyFilter() noexcept {
        table_.fill(Entry{});
    }

    [[nodiscard]] bool CheckAndRecord(const CommandPduHeader& cmd, RpcResponseHeader& out_cached_resp) noexcept {
        if (!HasFlag(cmd.GetCallFlags(), CommandCallFlags::FLAG_IDEMPOTENT)) {
            return false; // 非幂等指令，正常放行
        }

        u32 slot = cmd.correlation_id % kWindowSize;
        const auto& entry = table_[slot];

        if (entry.correlation_id == cmd.correlation_id &&
            entry.sender_actor_idx == cmd.sender_actor_idx &&
            entry.correlation_id != 0) {
            out_cached_resp = entry.cached_response;
            return true; // 命中间隙重试，返回缓存的先前应答
        }

        return false;
    }

    void CommitEntry(const CommandPduHeader& cmd, const RpcResponseHeader& resp, u64 current_tick) noexcept {
        if (!HasFlag(cmd.GetCallFlags(), CommandCallFlags::FLAG_IDEMPOTENT)) {
            return;
        }
        u32 slot = cmd.correlation_id % kWindowSize;
        table_[slot] = Entry{
            .correlation_id = cmd.correlation_id,
            .sender_actor_idx = cmd.sender_actor_idx,
            .executed_tick = current_tick,
            .cached_response = resp
        };
    }

    void Reset() noexcept {
        table_.fill(Entry{});
    }

private:
    std::array<Entry, kWindowSize> table_{};
};

// 解析后的命令视图 (零拷贝)
struct ParsedCommand {
    CommandPduHeader    header;
    std::span<const u8> payload;
};

// 解析后的 RPC 响应视图 (零拷贝)
struct ParsedRpcResponse {
    RpcResponseHeader   header;
    std::span<const u8> detail_payload;
};

// 编码 CommandPduHeader 与专用方法 Payload
[[nodiscard]] inline Result<usize, ErrorCode> EncodeCommandPayload(
    const CommandPduHeader& host_header,
    std::span<const u8> method_payload,
    std::span<u8> out_buffer
) noexcept {
    const usize total_size = sizeof(CommandPduHeader) + method_payload.size();
    if (out_buffer.size() < total_size) [[unlikely]] {
        return Result<usize, ErrorCode>(ErrorCode::ERR_PROTOCOL_BUFFER_TOO_SMALL);
    }
    if (method_payload.size() > 4096) [[unlikely]] {
        return Result<usize, ErrorCode>(ErrorCode::ERR_PROTOCOL_PAYLOAD_EXCEEDED);
    }

    CommandPduHeader wire_header{};
    wire_header.rpc_method_id    = HostToBigEndian16(host_header.rpc_method_id);
    wire_header.call_flags       = HostToBigEndian16(host_header.call_flags);
    wire_header.correlation_id   = HostToBigEndian32(host_header.correlation_id);
    wire_header.sender_actor_idx = HostToBigEndian32(host_header.sender_actor_idx);
    wire_header.sender_actor_gen = HostToBigEndian32(host_header.sender_actor_gen);
    wire_header.timeout_ticks    = HostToBigEndian32(host_header.timeout_ticks);
    wire_header.payload_checksum = HostToBigEndian32(host_header.payload_checksum);

    std::memcpy(out_buffer.data(), &wire_header, sizeof(CommandPduHeader));
    if (!method_payload.empty()) {
        std::memcpy(out_buffer.data() + sizeof(CommandPduHeader), method_payload.data(), method_payload.size());
    }

    return Result<usize, ErrorCode>(total_size);
}

// 零拷贝命令解析器
[[nodiscard]] inline Result<ParsedCommand, ErrorCode> ParseCommandPayload(
    std::span<const u8> raw_payload
) noexcept {
    if (raw_payload.size() < sizeof(CommandPduHeader)) [[unlikely]] {
        return Result<ParsedCommand, ErrorCode>(ErrorCode::ERR_PROTOCOL_MALFORMED_PDU);
    }

    CommandPduHeader wire_header{};
    std::memcpy(&wire_header, raw_payload.data(), sizeof(CommandPduHeader));

    CommandPduHeader host_header{};
    host_header.rpc_method_id    = BigEndianToHost16(wire_header.rpc_method_id);
    host_header.call_flags       = BigEndianToHost16(wire_header.call_flags);
    host_header.correlation_id   = BigEndianToHost32(wire_header.correlation_id);
    host_header.sender_actor_idx = BigEndianToHost32(wire_header.sender_actor_idx);
    host_header.sender_actor_gen = BigEndianToHost32(wire_header.sender_actor_gen);
    host_header.timeout_ticks    = BigEndianToHost32(wire_header.timeout_ticks);
    host_header.payload_checksum = BigEndianToHost32(wire_header.payload_checksum);

    std::span<const u8> method_slice = raw_payload.subspan(sizeof(CommandPduHeader));
    return Result<ParsedCommand, ErrorCode>(ParsedCommand{
        .header = host_header,
        .payload = method_slice
    });
}

// 编码 RpcResponseHeader 与附加详情
[[nodiscard]] inline Result<usize, ErrorCode> EncodeRpcResponse(
    const RpcResponseHeader& host_header,
    std::span<const u8> detail_payload,
    std::span<u8> out_buffer
) noexcept {
    const usize total_size = sizeof(RpcResponseHeader) + detail_payload.size();
    if (out_buffer.size() < total_size) [[unlikely]] {
        return Result<usize, ErrorCode>(ErrorCode::ERR_PROTOCOL_BUFFER_TOO_SMALL);
    }

    RpcResponseHeader wire_header{};
    wire_header.correlation_id        = HostToBigEndian32(host_header.correlation_id);
    wire_header.response_code         = HostToBigEndian16(host_header.response_code);
    wire_header.reserved_flags        = HostToBigEndian16(host_header.reserved_flags);
    wire_header.committed_revision    = HostToBigEndian64(host_header.committed_revision);
    wire_header.execution_duration_us = HostToBigEndian32(host_header.execution_duration_us);
    wire_header.detail_payload_len    = HostToBigEndian32(static_cast<u32>(detail_payload.size()));

    std::memcpy(out_buffer.data(), &wire_header, sizeof(RpcResponseHeader));
    if (!detail_payload.empty()) {
        std::memcpy(out_buffer.data() + sizeof(RpcResponseHeader), detail_payload.data(), detail_payload.size());
    }

    return Result<usize, ErrorCode>(total_size);
}

// 零拷贝 RPC 响应解析器
[[nodiscard]] inline Result<ParsedRpcResponse, ErrorCode> ParseRpcResponse(
    std::span<const u8> raw_payload
) noexcept {
    if (raw_payload.size() < sizeof(RpcResponseHeader)) [[unlikely]] {
        return Result<ParsedRpcResponse, ErrorCode>(ErrorCode::ERR_PROTOCOL_MALFORMED_PDU);
    }

    RpcResponseHeader wire_header{};
    std::memcpy(&wire_header, raw_payload.data(), sizeof(RpcResponseHeader));

    RpcResponseHeader host_header{};
    host_header.correlation_id        = BigEndianToHost32(wire_header.correlation_id);
    host_header.response_code         = BigEndianToHost16(wire_header.response_code);
    host_header.reserved_flags        = BigEndianToHost16(wire_header.reserved_flags);
    host_header.committed_revision    = BigEndianToHost64(wire_header.committed_revision);
    host_header.execution_duration_us = BigEndianToHost32(wire_header.execution_duration_us);
    host_header.detail_payload_len    = BigEndianToHost32(wire_header.detail_payload_len);

    std::span<const u8> detail_slice = raw_payload.subspan(sizeof(RpcResponseHeader));
    return Result<ParsedRpcResponse, ErrorCode>(ParsedRpcResponse{
        .header = host_header,
        .detail_payload = detail_slice
    });
}

// Spec 26 命令反序列化与三级防御性 Schema 校验器
class CommandDeserializerValidator {
public:
    CommandDeserializerValidator() noexcept : idempotency_filter_{} {}

    // 三级防御性反序列化与校验接口
    [[nodiscard]] ErrorCode DeserializeAndValidate(
        std::span<const u8> raw_payload,
        u32 session_idx,
        ParsedCommandContextPOD& out_ctx
    ) noexcept {
        // Level 1: 物理内存与完整性门禁
        if (raw_payload.size() < sizeof(CommandPduHeader)) [[unlikely]] {
            out_ctx.validation_status = static_cast<u8>(ErrorCode::ERR_PROTOCOL_MALFORMED_PDU);
            return ErrorCode::ERR_PROTOCOL_MALFORMED_PDU;
        }

        auto parse_res = ParseCommandPayload(raw_payload);
        if (parse_res.IsError()) [[unlikely]] {
            out_ctx.validation_status = static_cast<u8>(parse_res.Error());
            return parse_res.Error();
        }

        const auto& parsed = parse_res.Value();
        const auto& hdr = parsed.header;

        // 载荷上限防溢出 (<= 4096 字节)
        if (parsed.payload.size() > 4096) [[unlikely]] {
            out_ctx.validation_status = static_cast<u8>(ErrorCode::ERR_PROTOCOL_PAYLOAD_EXCEEDED);
            return ErrorCode::ERR_PROTOCOL_PAYLOAD_EXCEEDED;
        }

        // 初始化上下文基本字段
        out_ctx.header = hdr;
        out_ctx.session_idx = session_idx;
        out_ctx.target_handle_idx = hdr.sender_actor_idx;
        out_ctx.target_handle_gen = hdr.sender_actor_gen;
        out_ctx.validation_status = 0; // VALID
        out_ctx.reserved_flags = 0;
        out_ctx.reserved_padding = 0;

        // Level 2: 语义与数值合法性门禁
        if (hdr.GetMethodId() == RpcMethodId::METHOD_MOVE_INTENT) {
            if (parsed.payload.size() < sizeof(CmdMoveIntentPayload)) [[unlikely]] {
                out_ctx.validation_status = static_cast<u8>(ErrorCode::ERR_PROTOCOL_MALFORMED_PDU);
                return ErrorCode::ERR_PROTOCOL_MALFORMED_PDU;
            }

            CmdMoveIntentPayload move_payload{};
            std::memcpy(&move_payload, parsed.payload.data(), sizeof(CmdMoveIntentPayload));

            f32 vx = move_payload.target_velocity[0];
            f32 vy = move_payload.target_velocity[1];
            f32 heading = move_payload.target_heading_rad;
            f32 effort = move_payload.sprint_effort;

            // 浮点数 NaN / Inf 硬件位探测
            if (std::isnan(vx) || std::isnan(vy) || std::isinf(vx) || std::isinf(vy) ||
                std::isnan(heading) || std::isinf(heading) ||
                std::isnan(effort) || std::isinf(effort)) [[unlikely]] {
                out_ctx.validation_status = static_cast<u8>(ErrorCode::ERR_CMD_VALUE_NAN_INF);
                return ErrorCode::ERR_CMD_VALUE_NAN_INF;
            }

            // 速度超限截断防御 (||v|| <= 12.0 m/s, ||v||^2 <= 144.0)
            f32 speed_sq = vx * vx + vy * vy;
            if (speed_sq > 144.0001f) [[unlikely]] {
                out_ctx.validation_status = static_cast<u8>(ErrorCode::ERR_CMD_VALUE_NAN_INF);
                return ErrorCode::ERR_CMD_VALUE_NAN_INF;
            }

            // 内联存储 16 字节移动载荷
            std::memcpy(out_ctx.inline_payload, parsed.payload.data(), sizeof(CmdMoveIntentPayload));
        }

        // Level 3: 幂等性去重滑动窗口检查
        RpcResponseHeader cached_resp{};
        if (idempotency_filter_.CheckAndRecord(hdr, cached_resp)) {
            out_ctx.validation_status = static_cast<u8>(ErrorCode::ERR_CMD_DUPLICATE_REPLAY);
            return ErrorCode::ERR_CMD_DUPLICATE_REPLAY; // 命中幂等重放
        }

        return ErrorCode::SUCCESS;
    }

    // 记录幂等完成条目
    void RecordIdempotentResponse(const CommandPduHeader& cmd, const RpcResponseHeader& resp, u64 current_tick) noexcept {
        idempotency_filter_.CommitEntry(cmd, resp, current_tick);
    }

    void ResetIdempotency() noexcept {
        idempotency_filter_.Reset();
    }

private:
    IdempotencyFilter<1024> idempotency_filter_;
};

} // namespace worldloom::protocol
