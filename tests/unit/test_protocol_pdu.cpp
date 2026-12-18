#include "worldloom/protocol/header.hpp"
#include "worldloom/protocol/crc32.hpp"
#include "worldloom/protocol/codec.hpp"

#include <iostream>
#include <cassert>
#include <vector>
#include <cstring>
#include <chrono>

using namespace worldloom::core;
using namespace worldloom::protocol;

void TestHeaderLayoutAndOffsets() {
    std::cout << "[Test] Running TestHeaderLayoutAndOffsets..." << std::endl;
    static_assert(sizeof(Spec26Header) == 20, "Spec26Header must be exactly 20 bytes");
    static_assert(offsetof(Spec26Header, magic) == 0, "magic offset 0");
    static_assert(offsetof(Spec26Header, version) == 4, "version offset 4");
    static_assert(offsetof(Spec26Header, pdu_type) == 6, "pdu_type offset 6");
    static_assert(offsetof(Spec26Header, sequence_id) == 8, "sequence_id offset 8");
    static_assert(offsetof(Spec26Header, payload_len) == 12, "payload_len offset 12");
    static_assert(offsetof(Spec26Header, checksum) == 16, "checksum offset 16");

    Spec26Header h{};
    h.magic = kSpec26Magic;
    h.version = kSpec26Version;
    h.pdu_type = static_cast<u16>(PduType::PDU_HANDSHAKE_REQ);
    assert(h.IsMagicValid());
    assert(h.IsVersionValid());
    assert(h.GetPduType() == PduType::PDU_HANDSHAKE_REQ);
    assert(GetPduTypeName(h.GetPduType()) == "PDU_HANDSHAKE_REQ");
    std::cout << "  -> Passed TestHeaderLayoutAndOffsets." << std::endl;
}

void TestEndiannessConversion() {
    std::cout << "[Test] Running TestEndiannessConversion..." << std::endl;
    u16 v16 = 0x1234;
    u16 be16 = HostToBigEndian16(v16);
    assert(BigEndianToHost16(be16) == v16);

    u32 v32 = 0x12345678;
    u32 be32 = HostToBigEndian32(v32);
    assert(BigEndianToHost32(be32) == v32);

    u64 v64 = 0x123456789ABCDEF0ULL;
    u64 be64 = HostToBigEndian64(v64);
    assert(BigEndianToHost64(be64) == v64);

    // 显式校验大端序字节排布
    u8 bytes32[4];
    std::memcpy(bytes32, &be32, 4);
    assert(bytes32[0] == 0x12);
    assert(bytes32[1] == 0x34);
    assert(bytes32[2] == 0x56);
    assert(bytes32[3] == 0x78);

    std::cout << "  -> Passed TestEndiannessConversion." << std::endl;
}

void TestCRC32StandardVectors() {
    std::cout << "[Test] Running TestCRC32StandardVectors..." << std::endl;
    // 国际标准测试向量: ASCII "123456789" 的 IEEE 802.3 CRC32 严格为 0xCBF43926
    const char* test_str = "123456789";
    std::span<const u8> test_span(reinterpret_cast<const u8*>(test_str), 9);
    u32 crc_val = Spec26CRC32::Compute(test_span);
    assert(crc_val == 0xCBF43926u);

    // 空数据块 CRC32 为 0x00000000
    std::span<const u8> empty_span{};
    assert(Spec26CRC32::Compute(empty_span) == 0x00000000u);

    // 流式增量计算与一次性计算一致性
    u32 stream_crc = Spec26CRC32::ComputeStream(test_span.subspan(0, 4), 0xFFFFFFFFu);
    stream_crc = Spec26CRC32::ComputeStream(test_span.subspan(4), stream_crc) ^ 0xFFFFFFFFu;
    assert(stream_crc == 0xCBF43926u);

    std::cout << "  -> Passed TestCRC32StandardVectors." << std::endl;
}

void TestEncodeDecodeRoundtrip() {
    std::cout << "[Test] Running TestEncodeDecodeRoundtrip..." << std::endl;
    std::array<u8, 512> out_buffer{};
    const char* sample_payload = "WORLDLOOM_OCC_TX_PAYLOAD_TEST_DATA_2026";
    const usize payload_size = std::strlen(sample_payload);
    std::span<const u8> payload_span(reinterpret_cast<const u8*>(sample_payload), payload_size);

    auto encode_res = EncodeSpec26Frame(1001, PduType::PDU_TRANSACTION_SUBMIT, payload_span, out_buffer);
    assert(encode_res.IsOk());
    assert(encode_res.Value() == sizeof(Spec26Header) + payload_size);

    std::span<const u8> wire_span(out_buffer.data(), encode_res.Value());
    auto parse_res = ParseSpec26Frame(wire_span);
    assert(parse_res.IsOk());

    const auto& pdu = parse_res.Value();
    assert(pdu.header.magic == kSpec26Magic);
    assert(pdu.header.version == kSpec26Version);
    assert(pdu.header.GetPduType() == PduType::PDU_TRANSACTION_SUBMIT);
    assert(pdu.header.sequence_id == 1001);
    assert(pdu.header.payload_len == payload_size);
    assert(pdu.payload.size() == payload_size);
    assert(std::memcmp(pdu.payload.data(), sample_payload, payload_size) == 0);

    std::cout << "  -> Passed TestEncodeDecodeRoundtrip." << std::endl;
}

void TestCorruptedPacketInterception() {
    std::cout << "[Test] Running TestCorruptedPacketInterception..." << std::endl;
    std::array<u8, 128> out_buffer{};
    const u8 payload_bytes[4] = {0xAA, 0xBB, 0xCC, 0xDD};
    auto encode_res = EncodeSpec26Frame(42, PduType::PDU_DELTABLOCK_BROADCAST, payload_bytes, out_buffer);
    assert(encode_res.IsOk());

    const usize frame_size = encode_res.Value();

    // 1. 翻转 Magic 字段测试
    {
        std::array<u8, 128> corrupted = out_buffer;
        corrupted[0] ^= 0xFF; // 篡改 magic
        auto res = ParseSpec26Frame(std::span<const u8>(corrupted.data(), frame_size));
        assert(res.IsError());
        assert(res.Error() == ErrorCode::ERR_CMD_MAGIC_MISMATCH);
    }

    // 2. 翻转 Version 字段测试
    {
        std::array<u8, 128> corrupted = out_buffer;
        corrupted[4] ^= 0x01; // 篡改 version
        auto res = ParseSpec26Frame(std::span<const u8>(corrupted.data(), frame_size));
        assert(res.IsError());
        assert(res.Error() == ErrorCode::ERR_PROTOCOL_VERSION_MISMATCH);
    }

    // 3. 翻转 Checksum 字段测试
    {
        std::array<u8, 128> corrupted = out_buffer;
        corrupted[16] ^= 0x01; // 篡改 checksum
        auto res = ParseSpec26Frame(std::span<const u8>(corrupted.data(), frame_size));
        assert(res.IsError());
        assert(res.Error() == ErrorCode::ERR_PROTOCOL_CHECKSUM_FAILED);
    }

    // 4. 翻转 Payload 内容测试
    {
        std::array<u8, 128> corrupted = out_buffer;
        corrupted[20] ^= 0x01; // 篡改 payload 第一个字节
        auto res = ParseSpec26Frame(std::span<const u8>(corrupted.data(), frame_size));
        assert(res.IsError());
        assert(res.Error() == ErrorCode::ERR_PROTOCOL_CHECKSUM_FAILED);
    }

    // 5. 截断包测试 (不足 20 字节)
    {
        auto res = ParseSpec26Frame(std::span<const u8>(out_buffer.data(), 19));
        assert(res.IsError());
        assert(res.Error() == ErrorCode::ERR_PROTOCOL_MALFORMED_PDU);
    }

    // 6. 载荷截断测试 (声明 4 字节但只提供 3 字节)
    {
        auto res = ParseSpec26Frame(std::span<const u8>(out_buffer.data(), sizeof(Spec26Header) + 3));
        assert(res.IsError());
        assert(res.Error() == ErrorCode::ERR_PROTOCOL_MALFORMED_PDU);
    }

    std::cout << "  -> Passed TestCorruptedPacketInterception." << std::endl;
}

void TestHighThroughputCodecStress() {
    std::cout << "[Test] Running TestHighThroughputCodecStress (1,000,000 iterations)..." << std::endl;
    std::array<u8, 128> buffer{};
    const u8 test_data[8] = {1, 2, 3, 4, 5, 6, 7, 8};

    auto start_time = std::chrono::high_resolution_clock::now();

    for (u32 i = 0; i < 1'000'000; ++i) {
        auto enc = EncodeSpec26Frame(i, PduType::PDU_HEARTBEAT_PING, test_data, buffer);
        assert(enc.IsOk());

        auto dec = ParseSpec26Frame(std::span<const u8>(buffer.data(), enc.Value()));
        assert(dec.IsOk());
        assert(dec.Value().header.sequence_id == i);
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time).count();
    std::cout << "  -> Completed 1,000,000 codec iterations in " << elapsed_ms << " ms." << std::endl;
    std::cout << "  -> Throughput: " << (1'000'000.0 / (elapsed_ms / 1000.0)) << " ops/sec." << std::endl;
    std::cout << "  -> Passed TestHighThroughputCodecStress." << std::endl;
}

int main() {
    std::cout << "=================================================" << std::endl;
    std::cout << "  WorldLoom Protocol Spec 26 Binary PDU & CRC32 Test Suite" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestHeaderLayoutAndOffsets();
    TestEndiannessConversion();
    TestCRC32StandardVectors();
    TestEncodeDecodeRoundtrip();
    TestCorruptedPacketInterception();
    TestHighThroughputCodecStress();

    std::cout << "=================================================" << std::endl;
    std::cout << "  ALL PROTOCOL TESTS PASSED!" << std::endl;
    std::cout << "=================================================" << std::endl;
    return 0;
}
