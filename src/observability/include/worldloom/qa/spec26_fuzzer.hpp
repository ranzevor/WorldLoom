#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/external/command_validator.hpp>
#include <array>
#include <span>
#include <vector>
#include <cstdint>
#include <cstring>
#include <random>
#include <cmath>
#include <limits>
#include <algorithm>

namespace worldloom::qa {

using namespace worldloom::core;
using namespace worldloom::external;

#pragma pack(push, 1)
// 64 字节紧凑 Fuzzer 运行配置结构体 (严格 64 字节对齐) (LLD-QA-004 §3.1)
struct alignas(64) FuzzerTargetConfigPOD {
    uint32_t max_mutation_len{4096};         // 单次变异最大字节数 (4B)
    uint64_t mutation_seed{123456789ULL};    // 随机变异种子 (8B)
    uint32_t exec_timeout_us{500};           // 单次执行超时微秒 (默认 500μs) (4B)
    uint16_t fuzz_mode_flags{0x01};          // 模式位 (0x01: CORPUS_MUTATE, 0x02: DICTIONARY) (2B)
    uint64_t total_executions{0};            // 累计执行总轮数 (8B)
    uint32_t unique_crashes{0};              // 捕获的不重复崩溃计数 (4B)
    uint32_t unique_hangs{0};                // 捕获的超时卡死计数 (4B)
    uint8_t  reserved_padding[30]{0};        // 严格填充补齐至 64 字节 (30B)
};
static_assert(sizeof(FuzzerTargetConfigPOD) == 64, "FuzzerTargetConfigPOD must be exactly 64 bytes");
static_assert(alignof(FuzzerTargetConfigPOD) == 64, "FuzzerTargetConfigPOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<FuzzerTargetConfigPOD>, "FuzzerTargetConfigPOD must be POD");

// Fuzzer 崩溃报告结构体 (LLD-QA-004 §3.1)
struct FuzzerCrashReportPOD {
    uint64_t crash_sample_hash{0};           // 导致崩溃的变异样本哈希 (8B)
    uint32_t triggered_signal{0};            // 捕获的异常信号 (4B)
    uint32_t sample_size_bytes{0};           // 样本字节长度 (4B)
    uint8_t  minimized_sample[256]{0};       // 最小化复现字节片段 (256B)
};
#pragma pack(pop)

// 协议变异算子引擎 (Mutation Operator Engine - LLD-QA-004 §1.2)
class Spec26MutationEngine {
public:
    explicit Spec26MutationEngine(uint64_t seed = 42) noexcept : rng_(seed) {}

    void SetSeed(uint64_t seed) noexcept {
        rng_.seed(seed);
    }

    // 1. 位与字节反转算子 (Bit/Byte Flip)
    void MutateBitByteFlip(std::vector<uint8_t>& data) noexcept {
        if (data.empty()) return;
        std::uniform_int_distribution<size_t> pos_dist(0, data.size() - 1);
        std::uniform_int_distribution<int> bit_dist(0, 7);
        size_t pos = pos_dist(rng_);
        int bit = bit_dist(rng_);
        data[pos] ^= (1u << bit);
    }

    // 2. 边界极值整数注入算子 (Boundary Integer Injection)
    void MutateBoundaryInteger(std::vector<uint8_t>& data) noexcept {
        if (data.size() < 4) return;
        static const uint32_t kInterestingInts[] = {
            0x00000000u, 0x00000001u, 0x0000007Fu, 0x00000080u, 0x000000FFu,
            0x00007FFFu, 0x00008000u, 0x0000FFFFu, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu
        };
        std::uniform_int_distribution<size_t> val_dist(0, std::size(kInterestingInts) - 1);
        std::uniform_int_distribution<size_t> pos_dist(0, data.size() - 4);
        uint32_t val = kInterestingInts[val_dist(rng_)];
        size_t pos = pos_dist(rng_);
        std::memcpy(data.data() + pos, &val, 4);
    }

    // 3. 畸形浮点数注入算子 (Malformed IEEE 754 Floats)
    void MutateMalformedFloat(std::vector<uint8_t>& data) noexcept {
        if (data.size() < 4) return;
        static const uint32_t kInterestingFloats[] = {
            0x7F800001u, // Signaling NaN (SNaN)
            0x7FC00000u, // Quiet NaN (QNaN)
            0x7F800000u, // +Infinity
            0xFF800000u, // -Infinity
            0x00000001u, // Subnormal Min
            0x007FFFFFu, // Subnormal Max
            0x80000000u, // -0.0f
            0x7F7FFFFFu  // Float Max
        };
        std::uniform_int_distribution<size_t> val_dist(0, std::size(kInterestingFloats) - 1);
        std::uniform_int_distribution<size_t> pos_dist(0, data.size() - 4);
        uint32_t val = kInterestingFloats[val_dist(rng_)];
        size_t pos = pos_dist(rng_);
        std::memcpy(data.data() + pos, &val, 4);
    }

    // 4. 变长块截断、插入与拼接算子 (Chunk Splice & Resize)
    void MutateChunkSplice(std::vector<uint8_t>& data, size_t max_size = 4096) noexcept {
        std::uniform_int_distribution<int> action_dist(0, 2);
        int action = action_dist(rng_);

        if (action == 0 && data.size() > sizeof(CommandPduHeaderPOD)) {
            // 随机截断
            std::uniform_int_distribution<size_t> shrink_dist(sizeof(CommandPduHeaderPOD), data.size());
            data.resize(shrink_dist(rng_));
        } else if (action == 1 && data.size() + 16 <= max_size) {
            // 随机膨胀填充
            std::uniform_int_distribution<size_t> expand_dist(1, 64);
            size_t expand = std::min(expand_dist(rng_), max_size - data.size());
            for (size_t i = 0; i < expand; ++i) {
                data.push_back(static_cast<uint8_t>(rng_() & 0xFF));
            }
        } else if (action == 2 && !data.empty()) {
            // 随机字节覆盖
            std::uniform_int_distribution<size_t> pos_dist(0, data.size() - 1);
            data[pos_dist(rng_)] = static_cast<uint8_t>(rng_() & 0xFF);
        }
    }

    // 组合变异算子
    void ApplyRandomMutation(std::vector<uint8_t>& data, size_t max_size = 4096) noexcept {
        std::uniform_int_distribution<int> op_dist(0, 3);
        int op = op_dist(rng_);
        switch (op) {
            case 0: MutateBitByteFlip(data); break;
            case 1: MutateBoundaryInteger(data); break;
            case 2: MutateMalformedFloat(data); break;
            case 3: MutateChunkSplice(data, max_size); break;
            default: break;
        }
    }

private:
    std::mt19937_64 rng_;
};

// Spec 26 协议 Fuzzer 运行器 (Spec26ProtocolFuzzerRunner - LLD-QA-004 §4)
class Spec26ProtocolFuzzerRunner {
public:
    Spec26ProtocolFuzzerRunner() noexcept = default;

    [[nodiscard]] bool TestOneInput(
        std::span<const uint8_t> raw_stream,
        CommandDeserializerValidator& validator,
        ParsedCommandContextPOD& out_ctx
    ) noexcept {
        if (raw_stream.empty()) return true;

        bool is_valid = validator.DeserializeAndValidate(raw_stream, 1, out_ctx);

        if (is_valid) {
            // 深度校验通过后的数据物理合法性
            if (out_ctx.header.GetCommandType() == CommandType::CMD_MOVE_INTENT) {
                auto move = CommandDeserializerValidator::DecodeMoveIntent(out_ctx);
                if (std::isnan(move.dx) || std::isnan(move.dy) || std::isnan(move.target_angle_rad)) {
                    return false; // 非法浮点穿透
                }
                if (std::isinf(move.dx) || std::isinf(move.dy) || std::isinf(move.target_angle_rad)) {
                    return false; // 非法浮点穿透
                }
                if ((move.dx * move.dx + move.dy * move.dy) > 144.0001f) {
                    return false; // 超速穿透
                }
            }
        }

        return true; // 正常完成解析/拦截，无崩溃
    }
};

} // namespace worldloom::qa
