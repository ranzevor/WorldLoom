#pragma once

#include "header.hpp"
#include "crc32.hpp"
#include "worldloom/core/error_codes.hpp"
#include <cstring>
#include <optional>
#include <span>

namespace worldloom::protocol {

using namespace worldloom::core;

// 解析后的 PDU 视图结构 (零拷贝)
struct ParsedPDU {
    Spec26Header             header;  // 主机序解包帧头
    std::span<const u8>      payload; // 零拷贝指向有效载荷切片
};

// 紧凑无堆内存分配的 Result 结果类型
template <typename T, typename E = ErrorCode>
class Result {
public:
    constexpr Result(const T& val) noexcept : value_(val), error_(ErrorCode::SUCCESS), has_val_(true) {}
    constexpr Result(T&& val) noexcept : value_(std::move(val)), error_(ErrorCode::SUCCESS), has_val_(true) {}
    constexpr Result(E err) noexcept : value_{}, error_(err), has_val_(false) {}

    [[nodiscard]] constexpr bool IsOk() const noexcept { return has_val_ && error_ == ErrorCode::SUCCESS; }
    [[nodiscard]] constexpr bool IsError() const noexcept { return !IsOk(); }
    [[nodiscard]] constexpr E Error() const noexcept { return error_; }
    [[nodiscard]] constexpr const T& Value() const noexcept { return value_; }
    [[nodiscard]] constexpr T& ValueMut() noexcept { return value_; }

private:
    T value_;
    E error_;
    bool has_val_;
};

// 编码 Spec 26 二进制帧 (向输出缓冲区写入大端序帧头与 Payload)
[[nodiscard]] inline Result<usize, ErrorCode> EncodeSpec26Frame(
    u32 sequence_id,
    PduType pdu_type,
    std::span<const u8> payload,
    std::span<u8> out_buffer
) noexcept {
    const usize total_frame_size = sizeof(Spec26Header) + payload.size();
    if (payload.size() > kMaxPayloadSize) [[unlikely]] {
        return Result<usize, ErrorCode>(ErrorCode::ERR_PROTOCOL_PAYLOAD_EXCEEDED);
    }
    if (out_buffer.size() < total_frame_size) [[unlikely]] {
        return Result<usize, ErrorCode>(ErrorCode::ERR_PROTOCOL_BUFFER_TOO_SMALL);
    }

    // 1. 构建大端序排布的临时帧头 (排除 checksum)
    Spec26Header wire_header{};
    wire_header.magic       = HostToBigEndian32(kSpec26Magic);
    wire_header.version     = HostToBigEndian16(kSpec26Version);
    wire_header.pdu_type    = HostToBigEndian16(static_cast<u16>(pdu_type));
    wire_header.sequence_id = HostToBigEndian32(sequence_id);
    wire_header.payload_len = HostToBigEndian32(static_cast<u32>(payload.size()));

    // 2. 计算覆盖帧头前 16 字节 + 全量 Payload 的 CRC32
    u32 computed_crc = Spec26CRC32::ComputePacketCRC32(wire_header, payload);
    wire_header.checksum = HostToBigEndian32(computed_crc);

    // 3. 零内存碎片写入输出缓冲区
    std::memcpy(out_buffer.data(), &wire_header, sizeof(Spec26Header));
    if (!payload.empty()) {
        std::memcpy(out_buffer.data() + sizeof(Spec26Header), payload.data(), payload.size());
    }

    return Result<usize, ErrorCode>(total_frame_size);
}

// 解析 Spec 26 二进制帧 (严格校验 Magic/Version/CRC32 并零拷贝切片)
[[nodiscard]] inline Result<ParsedPDU, ErrorCode> ParseSpec26Frame(
    std::span<const u8> raw_buffer
) noexcept {
    // 1. 最小长度门禁校验 (必须至少包含 20 字节帧头)
    if (raw_buffer.size() < sizeof(Spec26Header)) [[unlikely]] {
        return Result<ParsedPDU, ErrorCode>(ErrorCode::ERR_PROTOCOL_MALFORMED_PDU);
    }

    // 2. 提取大端序帧头
    Spec26Header wire_header{};
    std::memcpy(&wire_header, raw_buffer.data(), sizeof(Spec26Header));

    // 3. 转换为主机序解析字段
    Spec26Header host_header{};
    host_header.magic       = BigEndianToHost32(wire_header.magic);
    host_header.version     = BigEndianToHost16(wire_header.version);
    host_header.pdu_type    = BigEndianToHost16(wire_header.pdu_type);
    host_header.sequence_id = BigEndianToHost32(wire_header.sequence_id);
    host_header.payload_len = BigEndianToHost32(wire_header.payload_len);
    host_header.checksum    = BigEndianToHost32(wire_header.checksum);

    // 4. 魔数与协议版本校验
    if (!host_header.IsMagicValid()) [[unlikely]] {
        return Result<ParsedPDU, ErrorCode>(ErrorCode::ERR_CMD_MAGIC_MISMATCH);
    }
    if (!host_header.IsVersionValid()) [[unlikely]] {
        return Result<ParsedPDU, ErrorCode>(ErrorCode::ERR_PROTOCOL_VERSION_MISMATCH);
    }

    // 5. Payload 长度上限与缓冲区完整性校验
    if (host_header.payload_len > kMaxPayloadSize) [[unlikely]] {
        return Result<ParsedPDU, ErrorCode>(ErrorCode::ERR_PROTOCOL_PAYLOAD_EXCEEDED);
    }
    const usize required_total_size = sizeof(Spec26Header) + host_header.payload_len;
    if (raw_buffer.size() < required_total_size) [[unlikely]] {
        return Result<ParsedPDU, ErrorCode>(ErrorCode::ERR_PROTOCOL_MALFORMED_PDU);
    }

    // 6. 构造 Payload 只读切片 (零拷贝)
    std::span<const u8> payload_slice = raw_buffer.subspan(sizeof(Spec26Header), host_header.payload_len);

    // 7. IEEE 802.3 CRC32 完整性校验拦截
    u32 expected_crc = Spec26CRC32::ComputePacketCRC32(wire_header, payload_slice);
    if (host_header.checksum != expected_crc) [[unlikely]] {
        return Result<ParsedPDU, ErrorCode>(ErrorCode::ERR_PROTOCOL_CHECKSUM_FAILED);
    }

    return Result<ParsedPDU, ErrorCode>(ParsedPDU{
        .header  = host_header,
        .payload = payload_slice
    });
}

} // namespace worldloom::protocol
