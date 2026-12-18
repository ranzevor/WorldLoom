#include "worldloom/core/types.hpp"
#include "worldloom/core/error_codes.hpp"
#include "worldloom/core/handle.hpp"
#include "worldloom/core/math.hpp"
#include "worldloom/core/time.hpp"

#include <iostream>
#include <cassert>
#include <cmath>

using namespace worldloom::core;

void TestTypesAndSizes() {
    std::cout << "[Test] Running TestTypesAndSizes..." << std::endl;
    static_assert(sizeof(u8) == 1, "u8 size");
    static_assert(sizeof(u16) == 2, "u16 size");
    static_assert(sizeof(u32) == 4, "u32 size");
    static_assert(sizeof(u64) == 8, "u64 size");
    static_assert(sizeof(i8) == 1, "i8 size");
    static_assert(sizeof(i16) == 2, "i16 size");
    static_assert(sizeof(i32) == 4, "i32 size");
    static_assert(sizeof(i64) == 8, "i64 size");
    static_assert(sizeof(f32) == 4, "f32 size");
    static_assert(sizeof(f64) == 8, "f64 size");

    static_assert(kCacheLineSize == 64, "Cache line 64B");
    static_assert(kMaxEntitiesPerShard == 131072, "Max entities 131072");
    static_assert(kLeafCellSizeMeters == 16.0f, "Leaf cell size 16m");
    std::cout << "  -> Passed TestTypesAndSizes." << std::endl;
}

void TestEntityHandle() {
    std::cout << "[Test] Running TestEntityHandle..." << std::endl;
    EntityHandle null_handle;
    assert(!null_handle.IsValid());
    assert(null_handle.index == 0xFFFFFFFFu);
    assert(null_handle.generation == 0);

    EntityHandle h1(42, 1);
    assert(h1.IsValid());
    assert(h1.index == 42);
    assert(h1.generation == 1);

    u64 u64_val = h1.ToUint64();
    EntityHandle h2 = EntityHandle::FromUint64(u64_val);
    assert(h1 == h2);
    assert(h2.index == 42);
    assert(h2.generation == 1);

    EntityHandle h3(42, 2);
    assert(h1 != h3);
    assert(h1 < h3);

    std::cout << "  -> Passed TestEntityHandle." << std::endl;
}

void TestVectorMath() {
    std::cout << "[Test] Running TestVectorMath..." << std::endl;
    float2 v1{3.0f, 4.0f};
    assert(std::abs(Length(v1) - 5.0f) < 1e-5f);

    float2 v1_norm = Normalize(v1);
    assert(std::abs(Length(v1_norm) - 1.0f) < 1e-5f);
    assert(std::abs(v1_norm.x - 0.6f) < 1e-5f);
    assert(std::abs(v1_norm.y - 0.8f) < 1e-5f);

    float2 v2{1.0f, 2.0f};
    assert(std::abs(Dot(v1, v2) - 11.0f) < 1e-5f);
    assert(std::abs(Cross2D(v1, v2) - (3.0f * 2.0f - 4.0f * 1.0f)) < 1e-5f);

    float3 p1{1.0f, 0.0f, 0.0f};
    float3 p2{0.0f, 1.0f, 0.0f};
    float3 p3 = Cross3D(p1, p2);
    assert(std::abs(p3.x) < 1e-5f);
    assert(std::abs(p3.y) < 1e-5f);
    assert(std::abs(p3.z - 1.0f) < 1e-5f);

    float3 clamped = ClampMagnitude(float3{10.0f, 0.0f, 0.0f}, 5.0f);
    assert(std::abs(Length(clamped) - 5.0f) < 1e-5f);
    assert(std::abs(clamped.x - 5.0f) < 1e-5f);

    std::cout << "  -> Passed TestVectorMath." << std::endl;
}

void TestErrorCodes() {
    std::cout << "[Test] Running TestErrorCodes..." << std::endl;
    assert(GetErrorMessage(ErrorCode::SUCCESS) == "Success");
    assert(GetErrorMessage(ErrorCode::ERR_HANDLE_INVALID_INDEX) == "Invalid EntityHandle slot index");
    assert(GetErrorMessage(ErrorCode::ERR_OCC_CONFLICT) == "OCC transaction conflict detected during commit");
    assert(GetErrorMessage(ErrorCode::ERR_WAL_CRC_MISMATCH) == "WAL log record CRC32 checksum mismatch");
    assert(GetErrorMessage(ErrorCode::ERR_CCD_PENETRATION_TOO_DEEP) == "CCD solver encountered excessive penetration depth");
    assert(GetErrorMessage(ErrorCode::ERR_2PC_TIMEOUT_ABORT_ROLLBACK) == "Distributed sharding 2PC handoff timed out and aborted");

    std::cout << "  -> Passed TestErrorCodes." << std::endl;
}

void TestMonotonicTime() {
    std::cout << "[Test] Running TestMonotonicTime..." << std::endl;
    TimePointNs t1 = GetMonotonicTimeNs();
    assert(t1 > 0);
    TimePointNs t2 = GetMonotonicTimeNs();
    assert(t2 >= t1);
    std::cout << "  -> Monotonic time measured: " << t1 << " ns -> " << t2 << " ns." << std::endl;
    std::cout << "  -> Passed TestMonotonicTime." << std::endl;
}

int main() {
    std::cout << "=================================================" << std::endl;
    std::cout << "  WorldLoom Core Types & Math Unit Test Suite" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestTypesAndSizes();
    TestEntityHandle();
    TestVectorMath();
    TestErrorCodes();
    TestMonotonicTime();

    std::cout << "=================================================" << std::endl;
    std::cout << "  ALL TESTS PASSED SUCCESSFULLY!" << std::endl;
    std::cout << "=================================================" << std::endl;
    return 0;
}
