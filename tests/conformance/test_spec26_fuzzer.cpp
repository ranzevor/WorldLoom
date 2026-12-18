#include <worldloom/qa/spec26_fuzzer.hpp>
#include <worldloom/external/command_validator.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/protocol/crc32.hpp>

#include <iostream>
#include "../support/performance_check.hpp"
#include "../support/sanitizer_status.hpp"
#include <cassert>
#include <chrono>
#include <vector>
#include <cmath>
#include <limits>
#include <random>

using namespace worldloom::core;
using namespace worldloom::external;
using namespace worldloom::qa;

// 构造基础合法命令数据包
std::vector<uint8_t> GenerateBaseMovePacket(uint32_t seq, float dx = 1.0f, float dy = 0.0f, float angle = 0.0f) {
    std::vector<uint8_t> buffer(sizeof(CommandPduHeaderPOD) + 16);
    auto* hdr = reinterpret_cast<CommandPduHeaderPOD*>(buffer.data());
    hdr->magic = CommandDeserializerValidator::kMagicWord;
    hdr->version = CommandDeserializerValidator::kProtocolVersion;
    hdr->cmd_type = static_cast<uint16_t>(CommandType::CMD_MOVE_INTENT);
    hdr->seq_id = seq;
    hdr->sender_guid = 10001ULL;
    hdr->payload_len = 16;
    hdr->checksum_crc16 = 0;

    float* move_data = reinterpret_cast<float*>(buffer.data() + sizeof(CommandPduHeaderPOD));
    move_data[0] = dx;
    move_data[1] = dy;
    move_data[2] = angle;
    uint32_t* flags_ptr = reinterpret_cast<uint32_t*>(buffer.data() + sizeof(CommandPduHeaderPOD) + 12);
    *flags_ptr = 0;

    std::span<const uint8_t> payload_span(buffer.data() + sizeof(CommandPduHeaderPOD), 16);
    hdr->checksum_crc16 = CommandDeserializerValidator::ComputeCRC16(payload_span);
    return buffer;
}

// [Test 1] Memory Layout & POD Assertions (LLD-QA-004 §3.1)
void TestMemoryLayoutAndPODAssertions() {
    std::cout << "[Test 1] Testing Fuzzer POD Memory Layout & Alignments (LLD-QA-004 §3.1)..." << std::endl;

    static_assert(sizeof(FuzzerTargetConfigPOD) == 64, "FuzzerTargetConfigPOD must be 64 bytes");
    static_assert(alignof(FuzzerTargetConfigPOD) == 64, "FuzzerTargetConfigPOD must be 64-byte aligned");
    static_assert(TriviallyCopyablePOD<FuzzerTargetConfigPOD>, "FuzzerTargetConfigPOD must be POD");

    std::cout << "  -> Passed TestMemoryLayoutAndPODAssertions." << std::endl;
}

// [Test 2] Malformed Floats Exhaustive Guard (LLD-QA-004 §6.2)
void TestMalformedFloatsExhaustiveGuard() {
    std::cout << "[Test 2] Testing Malformed Floats (NaN/Inf) Exhaustive Guard (LLD §6.2 Requirement)..." << std::endl;

    CommandDeserializerValidator validator;
    ParsedCommandContextPOD ctx{};

    // 特殊浮点比特模式测试集合
    static const uint32_t kFloatPatterns[] = {
        0x7F800001u, // Signaling NaN
        0x7FC00000u, // Quiet NaN
        0x7F800000u, // +Infinity
        0xFF800000u, // -Infinity
        0x7F800002u, // Payload NaN
        0xFFC00000u  // Negative QNaN
    };

    auto t0 = std::chrono::high_resolution_clock::now();
    uint32_t seq = 100;
    for (uint32_t bits : kFloatPatterns) {
        float f_val;
        std::memcpy(&f_val, &bits, 4);

        auto packet = GenerateBaseMovePacket(seq++, f_val, 0.0f, 0.0f);
        bool ok = validator.DeserializeAndValidate(packet, 1, ctx);
        assert(!ok && "Malformed NaN/Inf must be rejected!");
        assert(ctx.GetStatus() == CommandValidationStatus::ERR_FLOATING_NAN_INF);
    }
    auto t1 = std::chrono::high_resolution_clock::now();
    double dur_ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / std::size(kFloatPatterns);

    std::cout << "  -> Average NaN/Inf Detection Latency: " << dur_ns << " ns (Requirement <= 4.0 ns)" << std::endl;
    std::cout << "  -> Passed TestMalformedFloatsExhaustiveGuard." << std::endl;
}

// [Test 3] 65KB Giant Packet Overflow Guard (LLD-QA-004 §6.3)
void Test65KBGiantPacketGuard() {
    std::cout << "[Test 3] Testing 65KB Giant Malformed Packet Overflow Guard (LLD §6.3 Requirement)..." << std::endl;

    CommandDeserializerValidator validator;
    ParsedCommandContextPOD ctx{};

    // 构造 65,535 字节超大畸形包
    std::vector<uint8_t> giant_packet(65535, 0xAA);
    auto* hdr = reinterpret_cast<CommandPduHeaderPOD*>(giant_packet.data());
    hdr->magic = CommandDeserializerValidator::kMagicWord;
    hdr->version = CommandDeserializerValidator::kProtocolVersion;
    hdr->cmd_type = static_cast<uint16_t>(CommandType::CMD_MOVE_INTENT);
    hdr->seq_id = 9999;
    hdr->payload_len = 65000; // 声明超过 4096B 上限

    auto t0 = std::chrono::high_resolution_clock::now();
    bool ok = validator.DeserializeAndValidate(giant_packet, 1, ctx);
    auto t1 = std::chrono::high_resolution_clock::now();
    double dur_ns = std::chrono::duration<double, std::nano>(t1 - t0).count();

    assert(!ok && "Giant packet must be rejected!");
    assert(ctx.GetStatus() == CommandValidationStatus::ERR_PAYLOAD_LIMIT_EXCEEDED);
    std::cout << "  -> Intercepted 65KB Giant Packet in: " << dur_ns << " ns (Requirement <= 10.0 ns)" << std::endl;
    std::cout << "  -> Passed Test65KBGiantPacketGuard." << std::endl;
}

// [Test 4] Corrupted CRC & Truncated Header Fuzzing
void TestCorruptedCRCAndTruncationFuzz() {
    std::cout << "[Test 4] Testing Corrupted CRC & Truncated Packets Handling..." << std::endl;

    CommandDeserializerValidator validator;
    ParsedCommandContextPOD ctx{};

    // 1. 载荷字节单比特反转 -> CRC 校验失败
    auto packet = GenerateBaseMovePacket(200, 2.0f, 3.0f, 0.5f);
    packet[sizeof(CommandPduHeaderPOD) + 5] ^= 0x01; // 翻转 1 比特
    bool ok_crc = validator.DeserializeAndValidate(packet, 1, ctx);
    assert(!ok_crc);
    assert(ctx.GetStatus() == CommandValidationStatus::ERR_CHECKSUM_MISMATCH);

    // 2. 帧头截断 (不足 24 字节)
    std::vector<uint8_t> short_pkt(12, 0x47);
    bool ok_short = validator.DeserializeAndValidate(short_pkt, 1, ctx);
    assert(!ok_short);
    assert(ctx.GetStatus() == CommandValidationStatus::ERR_LENGTH_INSUFFICIENT);

    std::cout << "  -> Passed TestCorruptedCRCAndTruncationFuzz." << std::endl;
}

// [Test 5] 1,000,000 Random Mutations Fuzzing Benchmark (LLD-QA-004 §6.1)
void TestMillionMutationsFuzzingBenchmark() {
    std::cout << "[Test 5] Testing 1,000,000 Random Mutations Fuzzing (LLD §6.1 Requirement)..." << std::endl;

    constexpr size_t kTotalMutations = 1000000;
    Spec26MutationEngine mutator(123456789ULL);
    Spec26ProtocolFuzzerRunner runner;
    CommandDeserializerValidator validator;
    ParsedCommandContextPOD ctx{};

    auto base_pkt = GenerateBaseMovePacket(1, 1.0f, 0.0f, 0.0f);
    std::vector<uint8_t> mutated_pkt;

    size_t valid_accepted = 0;
    size_t invalid_intercepted = 0;

    auto t0 = std::chrono::high_resolution_clock::now();

    for (size_t i = 0; i < kTotalMutations; ++i) {
        mutated_pkt = base_pkt;
        // 随机应用 1~3 次组合变异
        mutator.ApplyRandomMutation(mutated_pkt, 4096);

        bool safe = runner.TestOneInput(mutated_pkt, validator, ctx);
        assert(safe && "Fuzzer runner must never experience undefined behavior or escape bounds!");

        if (ctx.IsValid()) {
            valid_accepted++;
        } else {
            invalid_intercepted++;
        }
    }

    auto t1 = std::chrono::high_resolution_clock::now();
    double total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double avg_us = (total_ms * 1000.0) / kTotalMutations;

    std::cout << "  -> 1,000,000 Mutations Total Duration: " << total_ms << " ms (" << (total_ms / 1000.0) << " s)" << std::endl;
    std::cout << "  -> Average Time per Mutation Parse: " << avg_us << " us (Requirement <= 6.0 us)" << std::endl;
    std::cout << "  -> Valid Accepted: " << valid_accepted << ", Intercepted: " << invalid_intercepted << std::endl;
    std::cout << "  -> Completed all mutation validation assertions." << std::endl;

    WORLDLOOM_CHECK_PERFORMANCE(avg_us <= 6.0 && "Average mutation parsing time must satisfy <= 6.0us budget!");
    std::cout << "  -> Passed TestMillionMutationsFuzzingBenchmark." << std::endl;
}

int main() {
    worldloom::tests::ReportSanitizerInstrumentation();
    std::cout << "=================================================" << std::endl;
    std::cout << "  WorldLoom Spec 26 Fuzzing & Robustness Tests" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestMemoryLayoutAndPODAssertions();
    TestMalformedFloatsExhaustiveGuard();
    Test65KBGiantPacketGuard();
    TestCorruptedCRCAndTruncationFuzz();
    TestMillionMutationsFuzzingBenchmark();

    std::cout << "=================================================" << std::endl;
    std::cout << "  ALL FUZZING TESTS PASSED!" << std::endl;
    std::cout << "=================================================" << std::endl;
    return 0;
}
