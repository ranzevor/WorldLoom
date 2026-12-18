#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace worldloom::core {

struct Sha256Digest {
    std::array<std::uint8_t, 32> bytes{};

    [[nodiscard]] bool operator==(const Sha256Digest&) const noexcept = default;
    [[nodiscard]] auto operator<=>(const Sha256Digest&) const noexcept = default;
};

class Sha256 {
public:
    Sha256() noexcept { Reset(); }

    void Reset() noexcept {
        state_ = {
            0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
        };
        bit_length_ = 0;
        buffer_len_ = 0;
    }

    void Update(std::span<const std::uint8_t> data) noexcept {
        const std::uint8_t* ptr = data.data();
        std::size_t rem = data.size();
        if (rem == 0 || ptr == nullptr) {
            return;
        }
        bit_length_ += static_cast<std::uint64_t>(rem) * 8u;
        if (buffer_len_ > 0) {
            const std::size_t take = std::min<std::size_t>(64u - buffer_len_, rem);
            for (std::size_t i = 0; i < take; ++i) {
                buffer_[buffer_len_ + i] = ptr[i];
            }
            buffer_len_ += take;
            ptr += take;
            rem -= take;
            if (buffer_len_ < 64u) return;
            CompressBlock(buffer_.data());
            buffer_len_ = 0;
        }
        while (rem >= 64u) {
            CompressBlock(ptr);
            ptr += 64u;
            rem -= 64u;
        }
        for (std::size_t i = 0; i < rem; ++i) {
            buffer_[i] = ptr[i];
        }
        buffer_len_ = rem;
    }

    void Update(std::string_view text) noexcept {
        Update(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(text.data()),
            text.size()
        ));
    }

    [[nodiscard]] Sha256Digest Finalize() noexcept {
        std::array<std::uint8_t, 64> block{};
        for (std::size_t i = 0; i < buffer_len_; ++i) {
            block[i] = buffer_[i];
        }
        block[buffer_len_] = 0x80u;
        if (buffer_len_ >= 56u) {
            CompressBlock(block.data());
            block.fill(0);
        }
        for (std::size_t i = 0; i < 8u; ++i) {
            block[56u + i] = static_cast<std::uint8_t>(bit_length_ >> ((7u - i) * 8u));
        }
        CompressBlock(block.data());

        Sha256Digest out;
        for (std::size_t i = 0; i < 8u; ++i) {
            out.bytes[i * 4u + 0u] = static_cast<std::uint8_t>(state_[i] >> 24u);
            out.bytes[i * 4u + 1u] = static_cast<std::uint8_t>(state_[i] >> 16u);
            out.bytes[i * 4u + 2u] = static_cast<std::uint8_t>(state_[i] >> 8u);
            out.bytes[i * 4u + 3u] = static_cast<std::uint8_t>(state_[i]);
        }
        return out;
    }

    [[nodiscard]] static Sha256Digest Hash(std::span<const std::uint8_t> data) noexcept {
        Sha256 ctx;
        ctx.Update(data);
        return ctx.Finalize();
    }

    [[nodiscard]] static Sha256Digest Hash(std::string_view text) noexcept {
        Sha256 ctx;
        ctx.Update(text);
        return ctx.Finalize();
    }

    [[nodiscard]] static std::string ToHex(const Sha256Digest& digest) {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out(64u, '0');
        for (std::size_t i = 0; i < 32u; ++i) {
            out[i * 2u] = kHex[(digest.bytes[i] >> 4u) & 0x0Fu];
            out[i * 2u + 1u] = kHex[digest.bytes[i] & 0x0Fu];
        }
        return out;
    }

    [[nodiscard]] static std::string ToPrefixedHex(const Sha256Digest& digest) {
        return "sha256:" + ToHex(digest);
    }

    [[nodiscard]] static std::string HashPrefixedHex(std::span<const std::uint8_t> data) {
        return ToPrefixedHex(Hash(data));
    }

    [[nodiscard]] static std::string HashPrefixedHex(std::string_view text) {
        return ToPrefixedHex(Hash(text));
    }

    [[nodiscard]] static bool ParsePrefixedHex(std::string_view text, Sha256Digest& out) noexcept {
        constexpr std::string_view kPrefix = "sha256:";
        if (text.size() != kPrefix.size() + 64u || !text.starts_with(kPrefix)) {
            return false;
        }
        const auto hex = text.substr(kPrefix.size());
        auto nibble = [](char ch) noexcept -> int {
            if (ch >= '0' && ch <= '9') return ch - '0';
            if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
            if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
            return -1;
        };
        for (std::size_t i = 0; i < 32u; ++i) {
            const int hi = nibble(hex[i * 2u]);
            const int lo = nibble(hex[i * 2u + 1u]);
            if (hi < 0 || lo < 0) {
                return false;
            }
            out.bytes[i] = static_cast<std::uint8_t>((hi << 4) | lo);
        }
        return true;
    }

private:
    static constexpr std::uint32_t Rotr(std::uint32_t x, std::uint32_t n) noexcept {
        return (x >> n) | (x << (32u - n));
    }

    void CompressBlock(const std::uint8_t* block) noexcept {
        static constexpr std::array<std::uint32_t, 64> kRound = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
            0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
            0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
            0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
            0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
            0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
            0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
            0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };

        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0; i < 16u; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4u + 0u]) << 24u) |
                   (static_cast<std::uint32_t>(block[i * 4u + 1u]) << 16u) |
                   (static_cast<std::uint32_t>(block[i * 4u + 2u]) << 8u) |
                   static_cast<std::uint32_t>(block[i * 4u + 3u]);
        }
        for (std::size_t i = 16u; i < 64u; ++i) {
            const std::uint32_t s0 = Rotr(w[i - 15u], 7u) ^ Rotr(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
            const std::uint32_t s1 = Rotr(w[i - 2u], 17u) ^ Rotr(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
            w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (std::size_t i = 0; i < 64u; ++i) {
            const std::uint32_t s1 = Rotr(e, 6u) ^ Rotr(e, 11u) ^ Rotr(e, 25u);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + s1 + ch + kRound[i] + w[i];
            const std::uint32_t s0 = Rotr(a, 2u) ^ Rotr(a, 13u) ^ Rotr(a, 22u);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + maj;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<std::uint32_t, 8> state_{};
    std::uint64_t bit_length_{0};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffer_len_{0};
};

} // namespace worldloom::core
