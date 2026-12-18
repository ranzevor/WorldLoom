#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace worldloom::core {

enum class DeflateError {
    NONE = 0,
    TRUNCATED_INPUT,
    INVALID_HEADER,
    INVALID_BLOCK_TYPE,
    INVALID_STORED_LENGTH,
    INVALID_HUFFMAN_TREE,
    INVALID_SYMBOL,
    INVALID_DISTANCE,
    CHECKSUM_MISMATCH,
    OUTPUT_LIMIT_EXCEEDED,
};

[[nodiscard]] inline std::uint32_t ComputeAdler32(std::span<const std::uint8_t> data) noexcept {
    constexpr std::uint32_t kMod = 65521u;
    std::uint32_t a = 1u;
    std::uint32_t b = 0u;
    for (std::uint8_t byte : data) {
        a = (a + byte) % kMod;
        b = (b + a) % kMod;
    }
    return (b << 16) | a;
}

[[nodiscard]] inline std::uint32_t ComputeCrc32Ieee(std::span<const std::uint8_t> data) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::uint8_t byte : data) {
        crc ^= static_cast<std::uint32_t>(byte);
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = static_cast<std::uint32_t>(-(static_cast<std::int32_t>(crc & 1u)));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

namespace deflate_detail {

struct BitReader {
    std::span<const std::uint8_t> data{};
    std::size_t byte_pos{0};
    std::uint32_t bit_buf{0};
    int bit_count{0};

    [[nodiscard]] bool EnsureBits(int n) noexcept {
        while (bit_count < n) {
            if (byte_pos >= data.size()) return false;
            bit_buf |= static_cast<std::uint32_t>(data[byte_pos++]) << bit_count;
            bit_count += 8;
        }
        return true;
    }

    [[nodiscard]] bool ReadBits(int n, std::uint32_t& out) noexcept {
        if (n == 0) {
            out = 0;
            return true;
        }
        if (!EnsureBits(n)) return false;
        out = bit_buf & ((1u << n) - 1u);
        bit_buf >>= n;
        bit_count -= n;
        return true;
    }

    void AlignToByte() noexcept {
        const int discard = bit_count & 7;
        bit_buf >>= discard;
        bit_count -= discard;
    }

    [[nodiscard]] bool ReadAlignedBytes(std::uint8_t* dst, std::size_t count) noexcept {
        AlignToByte();
        std::size_t copied = 0;
        while (copied < count && bit_count >= 8) {
            dst[copied++] = static_cast<std::uint8_t>(bit_buf & 0xFFu);
            bit_buf >>= 8;
            bit_count -= 8;
        }
        const std::size_t rem = count - copied;
        if (byte_pos + rem > data.size()) return false;
        for (std::size_t i = 0; i < rem; ++i) {
            dst[copied + i] = data[byte_pos + i];
        }
        byte_pos += rem;
        return true;
    }

    [[nodiscard]] std::size_t ConsumedBytesAligned() const noexcept {
        return byte_pos - static_cast<std::size_t>(bit_count / 8);
    }
};

struct HuffmanTable {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::vector<std::uint16_t> symbols{};

    [[nodiscard]] bool Build(std::span<const std::uint8_t> lengths) {
        count.fill(0);
        for (std::uint8_t len : lengths) {
            if (len > kMaxBits) return false;
            if (len > 0) ++count[len];
        }
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }
        std::array<int, kMaxBits + 1> offsets{};
        for (int len = 1; len < kMaxBits; ++len) {
            offsets[len + 1] = offsets[len] + count[len];
        }
        symbols.assign(lengths.size(), 0u);
        for (std::size_t sym = 0; sym < lengths.size(); ++sym) {
            const std::uint8_t len = lengths[sym];
            if (len > 0) {
                symbols[static_cast<std::size_t>(offsets[len]++)] = static_cast<std::uint16_t>(sym);
            }
        }
        return true;
    }

    [[nodiscard]] bool Decode(BitReader& br, std::uint16_t& out_sym) const noexcept {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            std::uint32_t bit = 0;
            if (!br.ReadBits(1, bit)) return false;
            code |= static_cast<int>(bit);
            const int c = count[len];
            if (code - c < first) {
                const int idx = index + (code - first);
                if (idx < 0 || static_cast<std::size_t>(idx) >= symbols.size()) return false;
                out_sym = symbols[static_cast<std::size_t>(idx)];
                return true;
            }
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return false;
    }
};

struct BitWriter {
    std::vector<std::uint8_t> bytes{};
    std::uint32_t bit_buf{0};
    int bit_count{0};

    void WriteBits(std::uint32_t value, int n) {
        bit_buf |= (value << bit_count);
        bit_count += n;
        while (bit_count >= 8) {
            bytes.push_back(static_cast<std::uint8_t>(bit_buf & 0xFFu));
            bit_buf >>= 8;
            bit_count -= 8;
        }
    }

    void FlushToByte() {
        if (bit_count > 0) {
            bytes.push_back(static_cast<std::uint8_t>(bit_buf & 0xFFu));
            bit_buf = 0;
            bit_count = 0;
        }
    }
};

inline constexpr std::array<std::uint16_t, 29> kLenBase{{
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
}};

inline constexpr std::array<std::uint8_t, 29> kLenExtra{{
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
}};

inline constexpr std::array<std::uint16_t, 30> kDistBase{{
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
    8193, 12289, 16385, 24577
}};

inline constexpr std::array<std::uint8_t, 30> kDistExtra{{
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
}};

inline constexpr std::array<std::uint8_t, 19> kCodeLenOrder{{
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
}};

[[nodiscard]] inline DeflateError DecodeHuffmanBlock(
    BitReader& br,
    const HuffmanTable& lit_len,
    const HuffmanTable& dist,
    std::vector<std::uint8_t>& out,
    std::size_t max_output_bytes
) {
    for (;;) {
        std::uint16_t sym = 0;
        if (!lit_len.Decode(br, sym)) return DeflateError::INVALID_SYMBOL;
        if (sym < 256u) {
            if (out.size() >= max_output_bytes) return DeflateError::OUTPUT_LIMIT_EXCEEDED;
            out.push_back(static_cast<std::uint8_t>(sym));
        } else if (sym == 256u) {
            return DeflateError::NONE;
        } else {
            const std::size_t len_idx = static_cast<std::size_t>(sym - 257u);
            if (len_idx >= kLenBase.size()) return DeflateError::INVALID_SYMBOL;
            std::uint32_t extra = 0;
            if (!br.ReadBits(kLenExtra[len_idx], extra)) return DeflateError::TRUNCATED_INPUT;
            const std::size_t length = static_cast<std::size_t>(kLenBase[len_idx]) + extra;

            std::uint16_t dsym = 0;
            if (!dist.Decode(br, dsym)) return DeflateError::INVALID_DISTANCE;
            if (dsym >= kDistBase.size()) return DeflateError::INVALID_DISTANCE;
            std::uint32_t dextra = 0;
            if (!br.ReadBits(kDistExtra[dsym], dextra)) return DeflateError::TRUNCATED_INPUT;
            const std::size_t distance = static_cast<std::size_t>(kDistBase[dsym]) + dextra;
            if (distance == 0 || distance > out.size()) return DeflateError::INVALID_DISTANCE;
            if (out.size() + length > max_output_bytes) return DeflateError::OUTPUT_LIMIT_EXCEEDED;
            const std::size_t start = out.size() - distance;
            for (std::size_t i = 0; i < length; ++i) {
                out.push_back(out[start + i]);
            }
        }
    }
}

[[nodiscard]] inline std::uint32_t ReverseBits(std::uint32_t code, int bits) noexcept {
    std::uint32_t rev = 0;
    for (int i = 0; i < bits; ++i) {
        rev = (rev << 1) | (code & 1u);
        code >>= 1;
    }
    return rev;
}

inline void WriteFixedLitLen(BitWriter& bw, std::uint16_t sym) {
    if (sym <= 143u) {
        bw.WriteBits(ReverseBits(0x30u + sym, 8), 8);
    } else if (sym <= 255u) {
        bw.WriteBits(ReverseBits(0x190u + (sym - 144u), 9), 9);
    } else if (sym <= 279u) {
        bw.WriteBits(ReverseBits(sym - 256u, 7), 7);
    } else {
        bw.WriteBits(ReverseBits(0xC0u + (sym - 280u), 8), 8);
    }
}

} // namespace deflate_detail

// Raw RFC 1951 DEFLATE decompression.
[[nodiscard]] inline DeflateError DeflateDecompress(
    std::span<const std::uint8_t> input,
    std::vector<std::uint8_t>& output,
    std::size_t max_output_bytes = 64u * 1024u * 1024u,
    std::size_t* out_consumed_bytes = nullptr
) {
    output.clear();
    deflate_detail::BitReader br{input, 0, 0, 0};

    std::uint32_t bfinal = 0;
    do {
        std::uint32_t btype = 0;
        if (!br.ReadBits(1, bfinal) || !br.ReadBits(2, btype)) {
            return DeflateError::TRUNCATED_INPUT;
        }
        if (btype == 0u) {
            std::uint8_t hdr[4]{};
            if (!br.ReadAlignedBytes(hdr, 4)) return DeflateError::TRUNCATED_INPUT;
            const std::uint16_t len = static_cast<std::uint16_t>(hdr[0]) | (static_cast<std::uint16_t>(hdr[1]) << 8);
            const std::uint16_t nlen = static_cast<std::uint16_t>(hdr[2]) | (static_cast<std::uint16_t>(hdr[3]) << 8);
            if (static_cast<std::uint16_t>(len ^ 0xFFFFu) != nlen) {
                return DeflateError::INVALID_STORED_LENGTH;
            }
            if (output.size() + len > max_output_bytes) return DeflateError::OUTPUT_LIMIT_EXCEEDED;
            const std::size_t old_size = output.size();
            output.resize(old_size + len);
            if (len > 0 && !br.ReadAlignedBytes(output.data() + old_size, len)) {
                return DeflateError::TRUNCATED_INPUT;
            }
        } else if (btype == 1u) {
            std::array<std::uint8_t, 288> lit_lens{};
            for (std::size_t i = 0; i <= 143; ++i) lit_lens[i] = 8;
            for (std::size_t i = 144; i <= 255; ++i) lit_lens[i] = 9;
            for (std::size_t i = 256; i <= 279; ++i) lit_lens[i] = 7;
            for (std::size_t i = 280; i <= 287; ++i) lit_lens[i] = 8;
            std::array<std::uint8_t, 32> dist_lens{};
            dist_lens.fill(5);
            deflate_detail::HuffmanTable lit_tbl;
            deflate_detail::HuffmanTable dist_tbl;
            if (!lit_tbl.Build(lit_lens) || !dist_tbl.Build(dist_lens)) {
                return DeflateError::INVALID_HUFFMAN_TREE;
            }
            const auto err = deflate_detail::DecodeHuffmanBlock(br, lit_tbl, dist_tbl, output, max_output_bytes);
            if (err != DeflateError::NONE) return err;
        } else if (btype == 2u) {
            std::uint32_t hlit_raw = 0;
            std::uint32_t hdist_raw = 0;
            std::uint32_t hclen_raw = 0;
            if (!br.ReadBits(5, hlit_raw) || !br.ReadBits(5, hdist_raw) || !br.ReadBits(4, hclen_raw)) {
                return DeflateError::TRUNCATED_INPUT;
            }
            const std::size_t hlit = hlit_raw + 257u;
            const std::size_t hdist = hdist_raw + 1u;
            const std::size_t hclen = hclen_raw + 4u;
            if (hlit > 286u || hdist > 32u) return DeflateError::INVALID_HUFFMAN_TREE;

            std::array<std::uint8_t, 19> cl_lens{};
            for (std::size_t i = 0; i < hclen; ++i) {
                std::uint32_t bits = 0;
                if (!br.ReadBits(3, bits)) return DeflateError::TRUNCATED_INPUT;
                cl_lens[deflate_detail::kCodeLenOrder[i]] = static_cast<std::uint8_t>(bits);
            }
            deflate_detail::HuffmanTable cl_tbl;
            if (!cl_tbl.Build(cl_lens)) return DeflateError::INVALID_HUFFMAN_TREE;

            std::vector<std::uint8_t> combined(hlit + hdist, 0u);
            std::size_t idx = 0;
            while (idx < combined.size()) {
                std::uint16_t sym = 0;
                if (!cl_tbl.Decode(br, sym)) return DeflateError::INVALID_HUFFMAN_TREE;
                if (sym < 16u) {
                    combined[idx++] = static_cast<std::uint8_t>(sym);
                } else if (sym == 16u) {
                    if (idx == 0) return DeflateError::INVALID_HUFFMAN_TREE;
                    std::uint32_t extra = 0;
                    if (!br.ReadBits(2, extra)) return DeflateError::TRUNCATED_INPUT;
                    const std::size_t rep = 3u + extra;
                    if (idx + rep > combined.size()) return DeflateError::INVALID_HUFFMAN_TREE;
                    const std::uint8_t prev = combined[idx - 1u];
                    for (std::size_t r = 0; r < rep; ++r) combined[idx++] = prev;
                } else if (sym == 17u) {
                    std::uint32_t extra = 0;
                    if (!br.ReadBits(3, extra)) return DeflateError::TRUNCATED_INPUT;
                    const std::size_t rep = 3u + extra;
                    if (idx + rep > combined.size()) return DeflateError::INVALID_HUFFMAN_TREE;
                    for (std::size_t r = 0; r < rep; ++r) combined[idx++] = 0u;
                } else if (sym == 18u) {
                    std::uint32_t extra = 0;
                    if (!br.ReadBits(7, extra)) return DeflateError::TRUNCATED_INPUT;
                    const std::size_t rep = 11u + extra;
                    if (idx + rep > combined.size()) return DeflateError::INVALID_HUFFMAN_TREE;
                    for (std::size_t r = 0; r < rep; ++r) combined[idx++] = 0u;
                } else {
                    return DeflateError::INVALID_HUFFMAN_TREE;
                }
            }
            deflate_detail::HuffmanTable lit_tbl;
            deflate_detail::HuffmanTable dist_tbl;
            if (!lit_tbl.Build(std::span<const std::uint8_t>(combined.data(), hlit)) ||
                !dist_tbl.Build(std::span<const std::uint8_t>(combined.data() + hlit, hdist))) {
                return DeflateError::INVALID_HUFFMAN_TREE;
            }
            const auto err = deflate_detail::DecodeHuffmanBlock(br, lit_tbl, dist_tbl, output, max_output_bytes);
            if (err != DeflateError::NONE) return err;
        } else {
            return DeflateError::INVALID_BLOCK_TYPE;
        }
    } while (bfinal == 0u);

    br.AlignToByte();
    if (out_consumed_bytes != nullptr) {
        *out_consumed_bytes = br.ConsumedBytesAligned();
    }
    return DeflateError::NONE;
}

// Raw RFC 1951 DEFLATE compression using fixed Huffman + greedy LZ77 hash chain.
[[nodiscard]] inline std::vector<std::uint8_t> DeflateCompress(std::span<const std::uint8_t> input) {
    deflate_detail::BitWriter bw;
    bw.WriteBits(1u, 1); // BFINAL = 1
    bw.WriteBits(1u, 2); // BTYPE = 01 (Fixed Huffman)

    constexpr std::size_t kHashSize = 4096u;
    std::array<std::int32_t, kHashSize> head{};
    head.fill(-1);

    auto hash3 = [](const std::uint8_t* p) noexcept -> std::size_t {
        const std::uint32_t h = (static_cast<std::uint32_t>(p[0]) << 8) ^
            (static_cast<std::uint32_t>(p[1]) << 4) ^ static_cast<std::uint32_t>(p[2]);
        return static_cast<std::size_t>(h & (kHashSize - 1u));
    };

    std::size_t pos = 0;
    while (pos < input.size()) {
        std::size_t best_len = 0;
        std::size_t best_dist = 0;
        if (pos + 3u <= input.size()) {
            const std::size_t h = hash3(input.data() + pos);
            const std::int32_t prev = head[h];
            head[h] = static_cast<std::int32_t>(pos);
            if (prev >= 0) {
                const std::size_t dist = pos - static_cast<std::size_t>(prev);
                if (dist >= 1u && dist <= 32768u) {
                    const std::size_t max_len = std::min<std::size_t>(258u, input.size() - pos);
                    std::size_t len = 0;
                    while (len < max_len && input[static_cast<std::size_t>(prev) + len] == input[pos + len]) {
                        ++len;
                    }
                    if (len >= 3u) {
                        best_len = len;
                        best_dist = dist;
                    }
                }
            }
        }
        if (best_len >= 3u) {
            std::size_t li = 0;
            while (li + 1u < deflate_detail::kLenBase.size() &&
                   best_len >= deflate_detail::kLenBase[li + 1u]) {
                ++li;
            }
            deflate_detail::WriteFixedLitLen(bw, static_cast<std::uint16_t>(257u + li));
            if (deflate_detail::kLenExtra[li] > 0) {
                bw.WriteBits(static_cast<std::uint32_t>(best_len - deflate_detail::kLenBase[li]),
                             deflate_detail::kLenExtra[li]);
            }
            std::size_t di = 0;
            while (di + 1u < deflate_detail::kDistBase.size() &&
                   best_dist >= deflate_detail::kDistBase[di + 1u]) {
                ++di;
            }
            bw.WriteBits(deflate_detail::ReverseBits(static_cast<std::uint32_t>(di), 5), 5);
            if (deflate_detail::kDistExtra[di] > 0) {
                bw.WriteBits(static_cast<std::uint32_t>(best_dist - deflate_detail::kDistBase[di]),
                             deflate_detail::kDistExtra[di]);
            }
            for (std::size_t k = 1; k < best_len && pos + k + 3u <= input.size(); ++k) {
                head[hash3(input.data() + pos + k)] = static_cast<std::int32_t>(pos + k);
            }
            pos += best_len;
        } else {
            deflate_detail::WriteFixedLitLen(bw, input[pos]);
            ++pos;
        }
    }
    deflate_detail::WriteFixedLitLen(bw, 256u); // End of block
    bw.FlushToByte();
    return bw.bytes;
}

// RFC 1950 Zlib decompression and compression.
[[nodiscard]] inline DeflateError ZlibDecompress(
    std::span<const std::uint8_t> input,
    std::vector<std::uint8_t>& output,
    std::size_t max_output_bytes = 64u * 1024u * 1024u
) {
    if (input.size() < 6u) return DeflateError::TRUNCATED_INPUT;
    const std::uint8_t cmf = input[0];
    const std::uint8_t flg = input[1];
    if ((cmf & 0x0Fu) != 8u || ((cmf >> 4) > 7u)) return DeflateError::INVALID_HEADER;
    if (((static_cast<std::uint32_t>(cmf) * 256u + flg) % 31u) != 0u) return DeflateError::INVALID_HEADER;
    std::size_t offset = 2u;
    if ((flg & 0x20u) != 0u) {
        if (input.size() < 10u) return DeflateError::TRUNCATED_INPUT;
        offset += 4u; // FDICT preset dictionary ID
    }
    std::size_t consumed = 0;
    const auto err = DeflateDecompress(input.subspan(offset, input.size() - offset - 4u),
                                       output, max_output_bytes, &consumed);
    if (err != DeflateError::NONE) return err;
    const std::size_t trailer = offset + consumed;
    if (trailer + 4u > input.size()) return DeflateError::TRUNCATED_INPUT;
    const std::uint32_t expected =
        (static_cast<std::uint32_t>(input[trailer]) << 24) |
        (static_cast<std::uint32_t>(input[trailer + 1u]) << 16) |
        (static_cast<std::uint32_t>(input[trailer + 2u]) << 8) |
        static_cast<std::uint32_t>(input[trailer + 3u]);
    if (ComputeAdler32(output) != expected) return DeflateError::CHECKSUM_MISMATCH;
    return DeflateError::NONE;
}

[[nodiscard]] inline std::vector<std::uint8_t> ZlibCompress(std::span<const std::uint8_t> input) {
    std::vector<std::uint8_t> deflated = DeflateCompress(input);
    std::vector<std::uint8_t> out;
    out.reserve(2u + deflated.size() + 4u);
    out.push_back(0x78u);
    out.push_back(0x9Cu);
    out.insert(out.end(), deflated.begin(), deflated.end());
    const std::uint32_t adler = ComputeAdler32(input);
    out.push_back(static_cast<std::uint8_t>((adler >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((adler >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((adler >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(adler & 0xFFu));
    return out;
}

// RFC 1952 Gzip decompression and compression.
[[nodiscard]] inline DeflateError GzipDecompress(
    std::span<const std::uint8_t> input,
    std::vector<std::uint8_t>& output,
    std::size_t max_output_bytes = 64u * 1024u * 1024u
) {
    if (input.size() < 18u) return DeflateError::TRUNCATED_INPUT;
    if (input[0] != 0x1Fu || input[1] != 0x8Bu || input[2] != 0x08u) {
        return DeflateError::INVALID_HEADER;
    }
    const std::uint8_t flg = input[3];
    std::size_t offset = 10u;
    if ((flg & 0x04u) != 0u) { // FEXTRA
        if (offset + 2u > input.size()) return DeflateError::TRUNCATED_INPUT;
        const std::uint16_t xlen = static_cast<std::uint16_t>(input[offset]) |
            (static_cast<std::uint16_t>(input[offset + 1u]) << 8);
        offset += 2u + xlen;
        if (offset > input.size()) return DeflateError::TRUNCATED_INPUT;
    }
    if ((flg & 0x08u) != 0u) { // FNAME
        while (offset < input.size() && input[offset] != 0u) ++offset;
        if (offset >= input.size()) return DeflateError::TRUNCATED_INPUT;
        ++offset;
    }
    if ((flg & 0x10u) != 0u) { // FCOMMENT
        while (offset < input.size() && input[offset] != 0u) ++offset;
        if (offset >= input.size()) return DeflateError::TRUNCATED_INPUT;
        ++offset;
    }
    if ((flg & 0x02u) != 0u) { // FHCRC
        if (offset + 2u > input.size()) return DeflateError::TRUNCATED_INPUT;
        offset += 2u;
    }
    if (offset + 8u > input.size()) return DeflateError::TRUNCATED_INPUT;

    std::size_t consumed = 0;
    const auto err = DeflateDecompress(input.subspan(offset, input.size() - offset - 8u),
                                       output, max_output_bytes, &consumed);
    if (err != DeflateError::NONE) return err;
    const std::size_t trailer = offset + consumed;
    if (trailer + 8u > input.size()) return DeflateError::TRUNCATED_INPUT;
    const std::uint32_t expected_crc =
        static_cast<std::uint32_t>(input[trailer]) |
        (static_cast<std::uint32_t>(input[trailer + 1u]) << 8) |
        (static_cast<std::uint32_t>(input[trailer + 2u]) << 16) |
        (static_cast<std::uint32_t>(input[trailer + 3u]) << 24);
    const std::uint32_t expected_size =
        static_cast<std::uint32_t>(input[trailer + 4u]) |
        (static_cast<std::uint32_t>(input[trailer + 5u]) << 8) |
        (static_cast<std::uint32_t>(input[trailer + 6u]) << 16) |
        (static_cast<std::uint32_t>(input[trailer + 7u]) << 24);
    if (ComputeCrc32Ieee(output) != expected_crc ||
        static_cast<std::uint32_t>(output.size() & 0xFFFFFFFFu) != expected_size) {
        return DeflateError::CHECKSUM_MISMATCH;
    }
    return DeflateError::NONE;
}

[[nodiscard]] inline std::vector<std::uint8_t> GzipCompress(std::span<const std::uint8_t> input) {
    std::vector<std::uint8_t> deflated = DeflateCompress(input);
    std::vector<std::uint8_t> out;
    out.reserve(10u + deflated.size() + 8u);
    const std::array<std::uint8_t, 10> hdr{{0x1Fu, 0x8Bu, 0x08u, 0x00u, 0u, 0u, 0u, 0u, 0x00u, 0xFFu}};
    out.insert(out.end(), hdr.begin(), hdr.end());
    out.insert(out.end(), deflated.begin(), deflated.end());
    const std::uint32_t crc = ComputeCrc32Ieee(input);
    const std::uint32_t isize = static_cast<std::uint32_t>(input.size() & 0xFFFFFFFFu);
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((crc >> (8 * i)) & 0xFFu));
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((isize >> (8 * i)) & 0xFFu));
    return out;
}

} // namespace worldloom::core
