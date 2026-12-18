#include <worldloom/external/deltablock_broadcast.hpp>
#include "../support/performance_check.hpp"

#include <array>
#include <cassert>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::external;
using namespace worldloom::kernel;

namespace {

void TestQuantizationAndVarintCodec() {
    std::cout << "[Test 1] Running TestQuantizationAndVarintCodec...\n";
    assert(std::abs(Dequantize16(Quantize16(12.3456f)) - 12.3456f) <= 0.001f);
    assert(std::abs(Dequantize16(Quantize16(-4.5678f)) - (-4.5678f)) <= 0.001f);
    assert(std::abs(Dequantize8(Quantize8(0.78539f)) - 0.78539f) <= 0.025f);

    assert(VarintCodec::DecodeZigZag32(VarintCodec::EncodeZigZag32(-42)) == -42);
    assert(VarintCodec::DecodeZigZag64(VarintCodec::EncodeZigZag64(-1000000000000LL)) == -1000000000000LL);

    std::array<u8, 16> buf{};
    for (const u32 v : {0u, 127u, 128u, 16384u, 0xFFFFFFFFu}) {
        buf.fill(0);
        const usize w = VarintCodec::WriteVarint32(v, buf);
        u32 out = 0;
        const usize r = VarintCodec::ReadVarint32(std::span(buf.data(), w), out);
        assert(w > 0 && w == r && out == v);
    }
}

void TestSchemaDeltaCodecWld3RoundTripAndCorruption() {
    std::cout << "[Test 2] Running TestSchemaDeltaCodecWld3RoundTripAndCorruption...\n";

    const std::vector<StateMutation> muts{
        {PersistentIdentity{100}, 1, MutationOp::SET, PropertyValue(true)},
        {PersistentIdentity{100}, 2, MutationOp::ADD, PropertyValue(i64{-77})},
        {PersistentIdentity{200}, 3, MutationOp::SET, PropertyValue(u64{9876543210ULL})},
        {PersistentIdentity{300}, 4, MutationOp::SET, PropertyValue(3.25)},
        {PersistentIdentity{400}, 5, MutationOp::SET, PropertyValue(std::string("copper_ore"))}
    };

    std::vector<u8> wire;
    assert(SchemaDeltaCodec::Encode(42, muts, wire) == ErrorCode::SUCCESS);

    SchemaDeltaPacket decoded{};
    assert(SchemaDeltaCodec::Decode(wire, decoded) == ErrorCode::SUCCESS);
    assert(decoded.revision == 42 && decoded.mutations.size() == 5);
    assert(std::get<bool>(decoded.mutations[0].value.StorageValue()) == true);
    assert(std::get<i64>(decoded.mutations[1].value.StorageValue()) == -77);
    assert(std::get<u64>(decoded.mutations[2].value.StorageValue()) == 9876543210ULL);
    assert(std::get<f64>(decoded.mutations[3].value.StorageValue()) == 3.25);
    assert(std::get<std::string>(decoded.mutations[4].value.StorageValue()) == "copper_ore");

    // Flip CRC/payload byte -> CRC mismatch
    auto corrupt = wire;
    corrupt[6] ^= 0xFFu;
    assert(SchemaDeltaCodec::Decode(corrupt, decoded) == ErrorCode::ERR_WAL_CRC_MISMATCH);
}

void TestChunkPaletteRleCodecWlc4() {
    std::cout << "[Test 3] Running TestChunkPaletteRleCodecWlc4...\n";

    std::vector<u32> chunk(4096, 1u); // stone
    for (usize i = 0; i < 512; ++i) chunk[i] = 0u; // air
    chunk[1000] = 49u; // obsidian

    std::vector<u8> encoded;
    assert(ChunkPaletteRleCodec::EncodeChunk(chunk, encoded) == ErrorCode::SUCCESS);
    assert(encoded.size() < 128); // tight RLE compression

    std::vector<u32> decoded;
    assert(ChunkPaletteRleCodec::DecodeChunk(encoded, 4096, decoded) == ErrorCode::SUCCESS);
    assert(decoded == chunk);
}

} // namespace

int main() {
    TestQuantizationAndVarintCodec();
    TestSchemaDeltaCodecWld3RoundTripAndCorruption();
    TestChunkPaletteRleCodecWlc4();
    std::cout << "ALL SCHEMA DELTABLOCK & PALETTE CODEC TESTS PASSED!\n";
    return 0;
}
