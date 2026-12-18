#pragma once

#include <worldloom/kernel/world_migration_source.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace worldloom::tests {

inline kernel::SHA256::Digest IndependentSHA256(std::span<const kernel::u8> input) {
    using kernel::u8;
    using u32 = std::uint32_t;
    constexpr std::array<u32, 64> round{
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    auto rotate = [](u32 value, unsigned bits) { return (value >> bits) | (value << (32 - bits)); };
    std::vector<u8> message(input.begin(), input.end());
    const std::uint64_t bit_length = static_cast<std::uint64_t>(message.size()) * 8u;
    message.push_back(0x80u);
    while (message.size() % 64 != 56) message.push_back(0);
    for (int shift = 56; shift >= 0; shift -= 8)
        message.push_back(static_cast<u8>(bit_length >> shift));

    std::array<u32, 8> state{
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    for (std::size_t offset = 0; offset < message.size(); offset += 64) {
        std::array<u32, 64> words{};
        for (std::size_t index = 0; index < 16; ++index) {
            const std::size_t at = offset + index * 4;
            words[index] = (static_cast<u32>(message[at]) << 24)
                | (static_cast<u32>(message[at + 1]) << 16)
                | (static_cast<u32>(message[at + 2]) << 8)
                | static_cast<u32>(message[at + 3]);
        }
        for (std::size_t index = 16; index < words.size(); ++index) {
            const u32 s0 = rotate(words[index - 15], 7) ^ rotate(words[index - 15], 18) ^ (words[index - 15] >> 3);
            const u32 s1 = rotate(words[index - 2], 17) ^ rotate(words[index - 2], 19) ^ (words[index - 2] >> 10);
            words[index] = words[index - 16] + s0 + words[index - 7] + s1;
        }
        u32 a = state[0], b = state[1], c = state[2], d = state[3];
        u32 e = state[4], f = state[5], g = state[6], h = state[7];
        for (std::size_t index = 0; index < words.size(); ++index) {
            const u32 sum1 = rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25);
            const u32 choose = (e & f) ^ (~e & g);
            const u32 temporary1 = h + sum1 + choose + round[index] + words[index];
            const u32 sum0 = rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22);
            const u32 majority = (a & b) ^ (a & c) ^ (b & c);
            const u32 temporary2 = sum0 + majority;
            h = g; g = f; f = e; e = d + temporary1;
            d = c; c = b; b = a; a = temporary1 + temporary2;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    }
    kernel::SHA256::Digest result;
    for (std::size_t index = 0; index < state.size(); ++index) {
        result.bytes[index * 4] = static_cast<u8>(state[index] >> 24);
        result.bytes[index * 4 + 1] = static_cast<u8>(state[index] >> 16);
        result.bytes[index * 4 + 2] = static_cast<u8>(state[index] >> 8);
        result.bytes[index * 4 + 3] = static_cast<u8>(state[index]);
    }
    return result;
}

inline kernel::SHA256::Digest IndependentSHA256(std::string_view input) {
    return IndependentSHA256(std::span<const kernel::u8>(
        reinterpret_cast<const kernel::u8*>(input.data()), input.size()));
}

}  // namespace worldloom::tests
