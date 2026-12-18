#include <worldloom/core/time.hpp>
#include <worldloom/driver/cellular_wildfire.hpp>
#include <worldloom/external/master_tick_scheduler.hpp>
#include <worldloom/protocol/crc32.hpp>

#include <array>
#include <bit>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <thread>
#include <utility>

namespace {

using namespace worldloom::core;
using namespace worldloom::protocol;

// 固定格式样本：帧头前 16 字节，以及包含零值和高位字节的 5 字节载荷。
constexpr std::array<u8, 16> kHeaderPrefix{
    0x57, 0x4C, 0x4D, 0x31, 0x00, 0x01, 0x00, 0x32,
    0x01, 0x23, 0x45, 0x67, 0x00, 0x00, 0x00, 0x05
};
constexpr std::array<u8, 5> kPayload{0x00, 0xFF, 0x80, 0x7F, 0x42};
constexpr u32 kExpectedPacketCrc = 0x0AF90D0Bu;
constexpr Spec26Header kWireHeader{
    .magic = HostToBigEndian32(0x574C4D31u),
    .version = HostToBigEndian16(0x0001u),
    .pdu_type = HostToBigEndian16(0x0032u),
    .sequence_id = HostToBigEndian32(0x01234567u),
    .payload_len = HostToBigEndian32(5u),
    .checksum = 0xA5A5A5A5u
};

// 直接以固定结果证明公开包校验接口能参与 C++20 常量求值。
static_assert(Spec26CRC32::ComputePacketCRC32(kWireHeader, kPayload) == kExpectedPacketCrc);

constexpr std::array<u8, 2> kBigEndian16{0x12, 0x34};
constexpr std::array<u8, 4> kBigEndian32{0x12, 0x34, 0x56, 0x78};
constexpr std::array<u8, 8> kBigEndian64{0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
static_assert(std::bit_cast<std::array<u8, 2>>(HostToBigEndian16(0x1234u)) == kBigEndian16);
static_assert(std::bit_cast<std::array<u8, 4>>(HostToBigEndian32(0x12345678u)) == kBigEndian32);
static_assert(std::bit_cast<std::array<u8, 8>>(HostToBigEndian64(0x0123456789ABCDEFULL)) == kBigEndian64);
static_assert(BigEndianToHost16(std::bit_cast<u16>(kBigEndian16)) == 0x1234u);
static_assert(BigEndianToHost32(std::bit_cast<u32>(kBigEndian32)) == 0x12345678u);
static_assert(BigEndianToHost64(std::bit_cast<u64>(kBigEndian64)) == 0x0123456789ABCDEFULL);

void TestPacketCrcCoversOriginalByteRange() {
    Spec26Header header = kWireHeader;
    std::array<u8, kHeaderPrefix.size() + kPayload.size()> covered_bytes{};
    // 参考路径读取原始结构体字节，不复用待验证接口的逐字段组合方式。
    std::memcpy(covered_bytes.data(), &header, kHeaderPrefix.size());
    std::memcpy(covered_bytes.data() + kHeaderPrefix.size(), kPayload.data(), kPayload.size());
    assert(std::memcmp(covered_bytes.data(), kHeaderPrefix.data(), kHeaderPrefix.size()) == 0);
    const u32 original_range_crc = Spec26CRC32::Compute(covered_bytes);
    assert(original_range_crc == kExpectedPacketCrc);
    assert(Spec26CRC32::ComputePacketCRC32(header, kPayload) == original_range_crc);

    // checksum 不属于覆盖范围；填写或重写该字段不应改变待写入的校验值。
    for (const u32 checksum : {0u, 0xFFFFFFFFu, 0x12345678u}) {
        header.checksum = checksum;
        assert(Spec26CRC32::ComputePacketCRC32(header, kPayload) == original_range_crc);
    }

    header.payload_len = 0;
    std::array<u8, 16> empty_payload_prefix{};
    std::memcpy(empty_payload_prefix.data(), &header, empty_payload_prefix.size());
    assert(Spec26CRC32::ComputePacketCRC32(header, {}) == Spec26CRC32::Compute(empty_payload_prefix));
}

void TestRuntimeEndianKnownValues() {
    const u16 value16 = HostToBigEndian16(0x1234u);
    const u32 value32 = HostToBigEndian32(0x12345678u);
    const u64 value64 = HostToBigEndian64(0x0123456789ABCDEFULL);
    assert(std::memcmp(&value16, kBigEndian16.data(), kBigEndian16.size()) == 0);
    assert(std::memcmp(&value32, kBigEndian32.data(), kBigEndian32.size()) == 0);
    assert(std::memcmp(&value64, kBigEndian64.data(), kBigEndian64.size()) == 0);
    assert(BigEndianToHost16(value16) == 0x1234u);
    assert(BigEndianToHost32(value32) == 0x12345678u);
    assert(BigEndianToHost64(value64) == 0x0123456789ABCDEFULL);
}

void TestMonotonicClockAndSchedulerShareTimeDomain() {
    auto previous = GetMonotonicTimeNs();
    const auto first = previous;
    for (int sample = 0; sample < 512; ++sample) {
        const auto scheduler_now = worldloom::external::HighPrecisionRateLimiter::GetCurrentMonotonicNs();
        const auto core_now = GetMonotonicTimeNs();
        assert(scheduler_now >= previous);
        assert(core_now >= scheduler_now);
        previous = core_now;
    }

    // 只验证时钟会前进，不约束调度唤醒耗时或机器性能。
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    assert(GetMonotonicTimeNs() > first);

    worldloom::external::HighPrecisionRateLimiter limiter(1000);
    const auto epoch = GetMonotonicTimeNs();
    limiter.ResetEpochAtTime(epoch, 500);
    const auto before = GetMonotonicTimeNs();
    limiter.SyncFrameEnd(0);
    const auto after = GetMonotonicTimeNs();
    const auto budget = static_cast<i64>(limiter.GetFrameBudgetNs());
    const auto drift = limiter.GetAccumulatedDriftNs();
    assert(limiter.GetCurrentTick() == 501);
    assert(drift >= static_cast<i64>(before - epoch) - budget);
    assert(drift <= static_cast<i64>(after - epoch) - budget);
}

void TestAlignedGridBuffersSurviveSwapAndMove() {
    using worldloom::driver::ChunkedCellularFireSolver;
    using worldloom::driver::CellularStatePOD;
    ChunkedCellularFireSolver solver(8, 20.0f);
    assert(solver.Ignite(2, 3, 600.0f, 10.0f, 5));
    assert(solver.Step(0.1f));
    const u16 heated_temp = solver.GetCell(2, 3).temperature_packed;
    assert(solver.ChunkCount() >= 1);

    ChunkedCellularFireSolver moved(std::move(solver));
    assert(moved.GetCell(2, 3).temperature_packed == heated_temp);

    ChunkedCellularFireSolver destination;
    destination = std::move(moved);
    assert(destination.GetCell(2, 3).temperature_packed == heated_temp);
    assert(destination.Step(0.1f));
}

} // namespace

int main() {
    TestPacketCrcCoversOriginalByteRange();
    TestRuntimeEndianKnownValues();
    TestMonotonicClockAndSchedulerShareTimeDomain();
    TestAlignedGridBuffersSurviveSwapAndMove();
    std::cout << "Platform primitive regressions passed.\n";
}
