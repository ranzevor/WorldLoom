#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_values.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/protocol/crc32.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace worldloom::external {

using namespace worldloom::core;
using namespace worldloom::protocol;

// ============================================================================
// 1. Stateless Quantization & LEB128 Varint/ZigZag Codecs
// ============================================================================

[[nodiscard]] inline constexpr i16 Quantize16(f32 delta_meters) noexcept {
    if (delta_meters != delta_meters || delta_meters > (std::numeric_limits<f32>::max)() ||
        delta_meters < -(std::numeric_limits<f32>::max)()) {
        return 0;
    }
    const f32 clamped = std::clamp(delta_meters, -32.767f, 32.767f);
    return static_cast<i16>(clamped >= 0.0f ? (clamped * 1000.0f + 0.5f) : (clamped * 1000.0f - 0.5f));
}

[[nodiscard]] inline constexpr f32 Dequantize16(i16 quantized_val) noexcept {
    return static_cast<f32>(quantized_val) * 0.001f;
}

[[nodiscard]] inline constexpr u8 Quantize8(f32 angle_rad) noexcept {
    constexpr f32 kPi = 3.14159265358979323846f;
    constexpr f32 kTwoPi = 2.0f * kPi;
    if (angle_rad != angle_rad || angle_rad > (std::numeric_limits<f32>::max)() ||
        angle_rad < -(std::numeric_limits<f32>::max)()) {
        return 0;
    }
    const f32 normalized = (angle_rad >= -kPi && angle_rad <= kPi)
        ? angle_rad : std::remainder(angle_rad, kTwoPi);
    const f32 mapped = ((normalized + kPi) / kTwoPi) * 255.0f;
    return static_cast<u8>(std::clamp(mapped + 0.5f, 0.0f, 255.0f));
}

[[nodiscard]] inline constexpr f32 Dequantize8(u8 quantized_val) noexcept {
    constexpr f32 kPi = 3.14159265358979323846f;
    constexpr f32 kTwoPi = 2.0f * kPi;
    return (static_cast<f32>(quantized_val) / 255.0f) * kTwoPi - kPi;
}

class VarintCodec {
public:
    [[nodiscard]] static constexpr u32 EncodeZigZag32(i32 n) noexcept {
        return (static_cast<u32>(n) << 1) ^ (u32{0} - static_cast<u32>(n < 0));
    }
    [[nodiscard]] static constexpr i32 DecodeZigZag32(u32 n) noexcept {
        return static_cast<i32>((n >> 1) ^ (~(n & 1) + 1));
    }
    [[nodiscard]] static constexpr u64 EncodeZigZag64(i64 n) noexcept {
        return (static_cast<u64>(n) << 1) ^ (u64{0} - static_cast<u64>(n < 0));
    }
    [[nodiscard]] static constexpr i64 DecodeZigZag64(u64 n) noexcept {
        return static_cast<i64>((n >> 1) ^ (~(n & 1) + 1));
    }

    static usize WriteVarint32(u32 value, std::span<u8> dest) noexcept {
        usize needed = 1;
        for (u32 r = value; r >= 0x80u; r >>= 7) ++needed;
        if (dest.size() < needed) return 0;
        usize written = 0;
        while (value >= 0x80u) {
            dest[written++] = static_cast<u8>((value & 0x7Fu) | 0x80u);
            value >>= 7;
        }
        dest[written++] = static_cast<u8>(value & 0x7Fu);
        return written;
    }

    static usize ReadVarint32(std::span<const u8> src, u32& out_value) noexcept {
        u32 candidate = 0;
        for (usize i = 0; i < src.size() && i < 5; ++i) {
            const u8 byte = src[i];
            if (i == 4 && byte > 0x0Fu) return 0;
            candidate |= static_cast<u32>(byte & 0x7Fu) << (i * 7);
            if ((byte & 0x80u) == 0) {
                out_value = candidate;
                return i + 1;
            }
        }
        return 0;
    }

    static usize WriteVarint64(u64 value, std::span<u8> dest) noexcept {
        usize needed = 1;
        for (u64 r = value; r >= 0x80ULL; r >>= 7) ++needed;
        if (dest.size() < needed) return 0;
        usize written = 0;
        while (value >= 0x80ULL) {
            dest[written++] = static_cast<u8>((value & 0x7FULL) | 0x80ULL);
            value >>= 7;
        }
        dest[written++] = static_cast<u8>(value & 0x7FULL);
        return written;
    }

    static usize ReadVarint64(std::span<const u8> src, u64& out_value) noexcept {
        u64 candidate = 0;
        for (usize i = 0; i < src.size() && i < 10; ++i) {
            const u8 byte = src[i];
            if (i == 9 && byte > 0x01u) return 0;
            candidate |= static_cast<u64>(byte & 0x7Fu) << (i * 7);
            if ((byte & 0x80u) == 0) {
                out_value = candidate;
                return i + 1;
            }
        }
        return 0;
    }

    static void AppendVarint32(u32 v, std::vector<u8>& out) {
        while (v >= 0x80u) {
            out.push_back(static_cast<u8>((v & 0x7Fu) | 0x80u));
            v >>= 7;
        }
        out.push_back(static_cast<u8>(v & 0x7Fu));
    }

    static void AppendVarint64(u64 v, std::vector<u8>& out) {
        while (v >= 0x80ULL) {
            out.push_back(static_cast<u8>((v & 0x7FULL) | 0x80ULL));
            v >>= 7;
        }
        out.push_back(static_cast<u8>(v & 0x7FULL));
    }
};

// ============================================================================
// 2. Schema-Driven Delta Broadcast Codec ("WLD3": arbitrary PersistentIdentity & PropertyValue)
// ============================================================================

struct SchemaDeltaPacket {
    kernel::Revision revision = 0;
    std::vector<kernel::StateMutation> mutations;
};

class SchemaDeltaCodec {
public:
    static constexpr u32 kMagic = 0x574C4433u; // "WLD3"

    [[nodiscard]] static ErrorCode Encode(
        kernel::Revision revision,
        std::span<const kernel::StateMutation> mutations,
        std::vector<u8>& out_bytes
    ) {
        std::vector<u8> buf;
        PutU32(buf, kMagic);
        VarintCodec::AppendVarint64(revision, buf);
        VarintCodec::AppendVarint32(static_cast<u32>(mutations.size()), buf);

        for (const auto& m : mutations) {
            if (!m.entity.IsValid() || m.field_id == 0 || !m.value.IsPresent()) {
                return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
            }
            VarintCodec::AppendVarint64(m.entity.value, buf);
            VarintCodec::AppendVarint32(m.field_id, buf);
            buf.push_back(static_cast<u8>(m.operation));
            buf.push_back(static_cast<u8>(m.value.Kind()));
            switch (m.value.Kind()) {
                case kernel::PropertyValueKind::BOOLEAN:
                    buf.push_back(std::get<bool>(m.value.StorageValue()) ? 1u : 0u);
                    break;
                case kernel::PropertyValueKind::SIGNED_INTEGER:
                    VarintCodec::AppendVarint64(
                        VarintCodec::EncodeZigZag64(std::get<i64>(m.value.StorageValue())), buf);
                    break;
                case kernel::PropertyValueKind::UNSIGNED_INTEGER:
                    VarintCodec::AppendVarint64(std::get<u64>(m.value.StorageValue()), buf);
                    break;
                case kernel::PropertyValueKind::REAL: {
                    const f64 d = std::get<f64>(m.value.StorageValue());
                    if (!std::isfinite(d)) return ErrorCode::ERR_PATCH_NONFINITE_VALUE;
                    u64 bits = 0;
                    std::memcpy(&bits, &d, sizeof(bits));
                    PutU64(buf, bits);
                    break;
                }
                case kernel::PropertyValueKind::TEXT: {
                    const auto& s = std::get<std::string>(m.value.StorageValue());
                    VarintCodec::AppendVarint32(static_cast<u32>(s.size()), buf);
                    buf.insert(buf.end(), s.begin(), s.end());
                    break;
                }
                default:
                    return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
            }
        }
        const u32 crc = Spec26CRC32::Compute(buf);
        PutU32(buf, crc);
        out_bytes.swap(buf);
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] static ErrorCode Decode(
        std::span<const u8> encoded,
        SchemaDeltaPacket& out_packet
    ) {
        if (encoded.size() < 8) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        const auto payload = encoded.first(encoded.size() - 4);
        u32 expected_crc = 0;
        if (!ReadU32(encoded.subspan(encoded.size() - 4), 0, expected_crc) ||
            Spec26CRC32::Compute(payload) != expected_crc) {
            return ErrorCode::ERR_WAL_CRC_MISMATCH;
        }
        u32 magic = 0;
        if (!ReadU32(payload, 0, magic) || magic != kMagic) {
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
        usize pos = 4;
        SchemaDeltaPacket cand;
        const usize rev_bytes = VarintCodec::ReadVarint64(payload.subspan(pos), cand.revision);
        if (rev_bytes == 0) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        pos += rev_bytes;

        u32 count = 0;
        const usize cnt_bytes = VarintCodec::ReadVarint32(payload.subspan(pos), count);
        if (cnt_bytes == 0) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        pos += cnt_bytes;

        cand.mutations.reserve(count);
        for (u32 i = 0; i < count; ++i) {
            kernel::StateMutation m{};
            const usize e_len = VarintCodec::ReadVarint64(payload.subspan(pos), m.entity.value);
            if (e_len == 0 || !m.entity.IsValid()) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            pos += e_len;

            const usize f_len = VarintCodec::ReadVarint32(payload.subspan(pos), m.field_id);
            if (f_len == 0 || m.field_id == 0) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            pos += f_len;

            if (pos + 2 > payload.size()) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            const u8 op = payload[pos++];
            const u8 kind = payload[pos++];
            if (op != static_cast<u8>(kernel::MutationOp::SET) &&
                op != static_cast<u8>(kernel::MutationOp::ADD)) {
                return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            }
            m.operation = static_cast<kernel::MutationOp>(op);

            switch (static_cast<kernel::PropertyValueKind>(kind)) {
                case kernel::PropertyValueKind::BOOLEAN: {
                    if (pos >= payload.size() || payload[pos] > 1) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                    m.value = kernel::PropertyValue(payload[pos++] != 0);
                    break;
                }
                case kernel::PropertyValueKind::SIGNED_INTEGER: {
                    u64 zz = 0;
                    const usize nb = VarintCodec::ReadVarint64(payload.subspan(pos), zz);
                    if (nb == 0) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                    pos += nb;
                    m.value = kernel::PropertyValue(VarintCodec::DecodeZigZag64(zz));
                    break;
                }
                case kernel::PropertyValueKind::UNSIGNED_INTEGER: {
                    u64 u = 0;
                    const usize nb = VarintCodec::ReadVarint64(payload.subspan(pos), u);
                    if (nb == 0) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                    pos += nb;
                    m.value = kernel::PropertyValue(u);
                    break;
                }
                case kernel::PropertyValueKind::REAL: {
                    u64 bits = 0;
                    if (!ReadU64(payload, pos, bits)) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                    pos += 8;
                    f64 d = 0.0;
                    std::memcpy(&d, &bits, sizeof(d));
                    if (!std::isfinite(d)) return ErrorCode::ERR_PATCH_NONFINITE_VALUE;
                    m.value = kernel::PropertyValue(d);
                    break;
                }
                case kernel::PropertyValueKind::TEXT: {
                    u32 slen = 0;
                    const usize nb = VarintCodec::ReadVarint32(payload.subspan(pos), slen);
                    if (nb == 0) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                    pos += nb;
                    if (pos + slen > payload.size()) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                    m.value = kernel::PropertyValue(
                        std::string(reinterpret_cast<const char*>(payload.data() + pos), slen));
                    pos += slen;
                    break;
                }
                default:
                    return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            }
            cand.mutations.push_back(std::move(m));
        }
        if (pos != payload.size()) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        out_packet = std::move(cand);
        return ErrorCode::SUCCESS;
    }

private:
    static void PutU32(std::vector<u8>& out, u32 v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>((v >> (i * 8)) & 0xFFu));
    }
    static void PutU64(std::vector<u8>& out, u64 v) {
        for (int i = 0; i < 8; ++i) out.push_back(static_cast<u8>((v >> (i * 8)) & 0xFFu));
    }
    static bool ReadU32(std::span<const u8> in, usize pos, u32& out) noexcept {
        if (pos + 4 > in.size()) return false;
        u32 v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<u32>(in[pos + i]) << (i * 8);
        out = v;
        return true;
    }
    static bool ReadU64(std::span<const u8> in, usize pos, u64& out) noexcept {
        if (pos + 8 > in.size()) return false;
        u64 v = 0;
        for (int i = 0; i < 8; ++i) v |= static_cast<u64>(in[pos + i]) << (i * 8);
        out = v;
        return true;
    }
};

// ============================================================================
// 3. Palette + Varint RLE Chunk Block/Tile Streaming Codec ("WLC4")
// ============================================================================

class ChunkPaletteRleCodec {
public:
    static constexpr u32 kMagic = 0x574C4334u; // "WLC4"

    [[nodiscard]] static ErrorCode EncodeChunk(
        std::span<const u32> blocks,
        std::vector<u8>& out_bytes
    ) {
        std::vector<u32> palette;
        std::unordered_map<u32, u32> to_idx;
        for (const u32 b : blocks) {
            if (!to_idx.contains(b)) {
                const u32 idx = static_cast<u32>(palette.size());
                to_idx.emplace(b, idx);
                palette.push_back(b);
            }
        }

        std::vector<u8> buf;
        PutU32(buf, kMagic);
        VarintCodec::AppendVarint32(static_cast<u32>(blocks.size()), buf);
        VarintCodec::AppendVarint32(static_cast<u32>(palette.size()), buf);
        for (const u32 b : palette) VarintCodec::AppendVarint32(b, buf);

        usize i = 0;
        while (i < blocks.size()) {
            const u32 pid = to_idx.at(blocks[i]);
            u32 run = 1;
            while (i + run < blocks.size() && blocks[i + run] == blocks[i]) ++run;
            VarintCodec::AppendVarint32(pid, buf);
            VarintCodec::AppendVarint32(run, buf);
            i += run;
        }
        const u32 crc = Spec26CRC32::Compute(buf);
        PutU32(buf, crc);
        out_bytes.swap(buf);
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] static ErrorCode DecodeChunk(
        std::span<const u8> encoded,
        usize expected_blocks,
        std::vector<u32>& out_blocks
    ) {
        if (encoded.size() < 8) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        const auto payload = encoded.first(encoded.size() - 4);
        u32 expected_crc = 0;
        for (int i = 0; i < 4; ++i) {
            expected_crc |= static_cast<u32>(encoded[encoded.size() - 4 + i]) << (i * 8);
        }
        if (Spec26CRC32::Compute(payload) != expected_crc) return ErrorCode::ERR_WAL_CRC_MISMATCH;

        u32 magic = 0;
        for (int i = 0; i < 4; ++i) magic |= static_cast<u32>(payload[i]) << (i * 8);
        if (magic != kMagic) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;

        usize pos = 4;
        u32 block_count = 0, palette_size = 0;
        const usize bc = VarintCodec::ReadVarint32(payload.subspan(pos), block_count);
        if (bc == 0 || (expected_blocks != 0 && block_count != expected_blocks)) {
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
        pos += bc;

        const usize ps = VarintCodec::ReadVarint32(payload.subspan(pos), palette_size);
        if (ps == 0 || palette_size > block_count + 1) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        pos += ps;

        std::vector<u32> palette(palette_size);
        for (u32 p = 0; p < palette_size; ++p) {
            const usize nb = VarintCodec::ReadVarint32(payload.subspan(pos), palette[p]);
            if (nb == 0) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            pos += nb;
        }

        std::vector<u32> out;
        out.reserve(block_count);
        while (pos < payload.size()) {
            u32 pid = 0, run = 0;
            const usize p_nb = VarintCodec::ReadVarint32(payload.subspan(pos), pid);
            if (p_nb == 0 || pid >= palette_size) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            pos += p_nb;
            const usize r_nb = VarintCodec::ReadVarint32(payload.subspan(pos), run);
            if (r_nb == 0 || run == 0 || out.size() + run > block_count) {
                return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            }
            pos += r_nb;
            out.insert(out.end(), run, palette[pid]);
        }
        if (out.size() != block_count) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        out_blocks.swap(out);
        return ErrorCode::SUCCESS;
    }

private:
    static void PutU32(std::vector<u8>& out, u32 v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>((v >> (i * 8)) & 0xFFu));
    }
};

} // namespace worldloom::external
