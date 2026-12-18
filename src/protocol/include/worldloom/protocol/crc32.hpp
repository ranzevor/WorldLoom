#pragma once

#include "header.hpp"
#include <array>
#include <span>

namespace worldloom::protocol {

namespace detail {

// 编译期生成 256 项快速查找表
[[nodiscard]] constexpr std::array<u32, 256> GenerateSpec26Crc32Table() noexcept {
    constexpr u32 kPoly = 0xEDB88320u;
    std::array<u32, 256> table{};
    for (u32 i = 0; i < 256; ++i) {
        u32 crc = i;
        for (u32 j = 0; j < 8; ++j) {
            crc = (crc & 1) ? ((crc >> 1) ^ kPoly) : (crc >> 1);
        }
        table[i] = crc;
    }
    return table;
}

inline constexpr std::array<u32, 256> kCrc32LookupTable = GenerateSpec26Crc32Table();

} // namespace detail

class Spec26CRC32 {
public:
    static inline constexpr u32 kCrc32Polynomial = 0xEDB88320u;
    static inline constexpr auto& kTable = detail::kCrc32LookupTable;

    // 软件查表连续计算 (平台无关通用路径)
    [[nodiscard]] static constexpr u32 ComputeStream(std::span<const u8> data, u32 running_crc = 0xFFFFFFFFu) noexcept {
        u32 crc = running_crc;
        for (u8 byte : data) {
            crc = kTable[(crc ^ byte) & 0xFFu] ^ (crc >> 8);
        }
        return crc;
    }

    // 完整数据块一次性 CRC32 计算 (输入全量数据，返回最终异或值)
    [[nodiscard]] static constexpr u32 Compute(std::span<const u8> data) noexcept {
        return ComputeStream(data, 0xFFFFFFFFu) ^ 0xFFFFFFFFu;
    }

    // 计算完整 Spec 26 数据包校验和 (覆盖大端序帧头前 16 字节 + 全量 Payload)
    [[nodiscard]] static constexpr u32 ComputePacketCRC32(
        const Spec26Header& wire_header,
        std::span<const u8> payload
    ) noexcept {
        // 1. 覆盖帧头前 16 字节 (排除 checksum 自身)
        // 按布局顺序读取字段的对象字节；bit_cast 在 C++20 常量求值中也有效，
        // 并且不读取调用方尚未填充的 checksum 字段。
        u32 crc = ComputeStream(std::bit_cast<std::array<u8, 4>>(wire_header.magic), 0xFFFFFFFFu);
        crc = ComputeStream(std::bit_cast<std::array<u8, 2>>(wire_header.version), crc);
        crc = ComputeStream(std::bit_cast<std::array<u8, 2>>(wire_header.pdu_type), crc);
        crc = ComputeStream(std::bit_cast<std::array<u8, 4>>(wire_header.sequence_id), crc);
        crc = ComputeStream(std::bit_cast<std::array<u8, 4>>(wire_header.payload_len), crc);

        // 2. 连续计算 Payload 字节流
        if (!payload.empty()) {
            crc = ComputeStream(payload, crc);
        }

        // 3. 最终后置异或反转输出
        return crc ^ 0xFFFFFFFFu;
    }
};

} // namespace worldloom::protocol
