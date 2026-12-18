#include <worldloom/kernel/handle_allocator.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/driver/boids_flocking.hpp>
#include <worldloom/driver/cellular_wildfire.hpp>
#include <worldloom/driver/hydrology_swe.hpp>
#include <worldloom/external/command_validator.hpp>
#include <worldloom/external/deltablock_broadcast.hpp>
#include <worldloom/external/quadtree_aoi.hpp>
#include <worldloom/package/host_ffi_binding.hpp>
#include <worldloom/narrative/episodic_memory_store.hpp>
#include <worldloom/narrative/epistemic_belief_graph.hpp>
#include <worldloom/narrative/goap_action_planner.hpp>
#include <worldloom/sensory/vision_frustum.hpp>
#include <worldloom/observability/metrics_telemetry.hpp>
#include <worldloom/qa/performance_profiler.hpp>

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <thread>
#include <vector>

static std::atomic<bool> fail_next_allocation{false};
void* operator new(std::size_t n) {
    if (fail_next_allocation.exchange(false)) throw std::bad_alloc();
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}

using namespace worldloom;
using core::ErrorCode;
using kernel::PersistentIdentity;
using kernel::PropertyValue;

static int checks = 0, failures = 0;
static void Check(bool v, const char* label) {
    ++checks;
    if (!v) {
        ++failures;
        std::cerr << "FAIL " << label << '\n';
    }
}
static bool Good(ErrorCode e) { return e == ErrorCode::SUCCESS; }

static void BoidsBridge() {
    driver::DynamicBoidsFlockingSolver solver;
    driver::BoidsFlockingConfig c;
    c.max_acceleration = 0;
    c.max_speed = 100;
    Check(solver.SetConfig(c), "Boids config");
    driver::BoidAgent b{};
    b.entity = PersistentIdentity{7};
    b.vel = {1, 2, 3};
    Check(solver.AddBoid(b), "Boids binding");
    Check(!solver.StepSimulation(0.0f, {0, 0, 0}, nullptr), "Boids zero dt rejected");

    driver::WorldPatchBatch out;
    Check(solver.StepSimulation(0.1f, {0, 0, 0}, &out), "Boids legal bridge");
    Check(out.Size() == 6, "Boids exact six fields");
    const double values[6] = {0.1, 0.2, 0.3, 1.0, 2.0, 3.0};
    for (std::size_t i = 0; i < 6 && i < out.Size(); ++i) {
        const auto& p = out.Patches()[i];
        Check(p.entity == PersistentIdentity{7} && p.field_id == static_cast<core::u32>(i + 1) &&
              std::abs(std::get<core::f64>(p.value.StorageValue()) - values[i]) < 1e-5,
              "Boids complete field values and PersistentIdentity");
    }
}

static void Wildfire() {
    driver::ChunkedCellularFireSolver fire(16, 20.0f);
    Check(fire.Ignite(10, 10, 800, 15, 0), "wildfire ignite");
    driver::ChunkedWildfireDriver drv(fire);
    Check(Good(drv.Initialize({})), "wildfire init");

    kernel::WorldRuntime rt(kernel::WorldAddress{1, 1});
    const PersistentIdentity h{12};
    static_cast<void>(rt.CreateEntity(h));
    static_cast<void>(rt.RegisterRule(1, [&](const kernel::ActionSnapshot&) {
        kernel::ActionEvaluation ev;
        ev.state = kernel::ActionState::COMPLETED;
        ev.mutations.push_back({h, 1, kernel::MutationOp::SET, PropertyValue(10.5)});
        ev.mutations.push_back({h, 3, kernel::MutationOp::SET, PropertyValue(10.5)});
        return ev;
    }));
    static_cast<void>(rt.SubmitAction(kernel::ActionRequest{kernel::WorldAddress{1, 1}, h, h, 1}));
    const auto snap = rt.Snapshot();

    driver::WorldPatchBatch out;
    driver::WorldDriverContext ctx{};
    ctx.BindFromSnapshot(snap, std::numeric_limits<double>::infinity(), 1);
    Check(!Good(drv.Step(ctx, out)) && out.Empty(), "wildfire nonfinite dt reject preserves patches");

    ctx.delta_time = 0.01;
    Check(Good(drv.Step(ctx, out)) && out.Size() == 2, "wildfire emits temp + thermal damage patches");
    Check(!fire.Step(0.0f), "wildfire direct zero step rejected");
}

static void Hydrology() {
    driver::ChunkedHydrologySolver solver(16);
    driver::HydrologyCellPOD water{};
    water.water_height_packed = driver::PackWaterHeight(3);
    water.velocity_v_packed = driver::PackVelocity(5);
    Check(solver.SetCell(100, 100, water), "hydrology set cell");
    Check(!solver.Step(-0.01f), "hydrology negative dt rejected");
    Check(solver.Step(0.016f), "hydrology positive dt succeeds");
    Check(!solver.SetTerrainHeight(0, 0, std::numeric_limits<float>::quiet_NaN()),
          "hydrology nonfinite terrain reject");
}

static void Handles() {
    using A = kernel::GenerationalHandleAllocator<8>;
    Check(A::SequenceDifference(0x80000000u, 0x7fffffffu) == 1, "sequence signed boundary");
    Check(A::SequenceDifference(0u, 0xffffffffu) == 1, "sequence wrap forward");
    Check(A::SequenceDifference(0xffffffffu, 0u) == -1, "sequence wrap behind");
    auto a = std::make_unique<A>();
    auto old = a->AllocateHandle();
    Check(old.has_value(), "handle allocate");
    Check(Good(a->FreeHandle(*old)), "handle release");
    std::vector<core::EntityHandle> live;
    while (auto h = a->AllocateHandle()) live.push_back(*h);
    auto replacement = std::find_if(live.begin(), live.end(), [&](auto h) { return h.index == old->index; });
    Check(replacement != live.end() && replacement->generation != old->generation, "same slot new generation");
    Check(!Good(a->FreeHandle(*old)) && a->IsAlive(*replacement), "stale release preserves new owner");
    for (auto h : live) static_cast<void>(a->FreeHandle(h));
    std::array<std::atomic<int>, 8> owners{};
    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    for (int id = 1; id <= 4; ++id) {
        threads.emplace_back([&, id] {
            for (int i = 0; i < 200; ++i) {
                std::optional<core::EntityHandle> h;
                for (int tries = 0; tries < 100000 && !(h = a->AllocateHandle()); ++tries) std::this_thread::yield();
                if (!h) { ++bad; return; }
                int zero = 0;
                if (!owners[h->index].compare_exchange_strong(zero, id)) ++bad;
                if (!a->IsAlive(*h)) ++bad;
                owners[h->index] = 0;
                if (!Good(a->FreeHandle(*h))) ++bad;
            }
        });
    }
    for (auto& thread : threads) thread.join();
    Check(bad == 0 && a->GetFreeCount() == 8, "bounded concurrent ownership and conservation");
}

static void Commands() {
    external::CommandDeserializerValidator v;
    external::ParsedCommandContextPOD parsed{};
    external::CommandPduHeaderPOD hdr{};
    hdr.magic = v.kMagicWord;
    hdr.version = 1;
    hdr.cmd_type = 1;
    hdr.seq_id = 42;
    hdr.sender_guid = 7;
    hdr.payload_len = 16;
    std::array<core::u8, 41> bytes{};
    external::ParsedMoveIntent move{};
    const auto frame = [&] {
        std::memcpy(bytes.data() + 25, &move, sizeof(move));
        hdr.checksum_crc16 = v.ComputeCRC16(std::span<const core::u8>(bytes.data() + 25, hdr.payload_len));
        std::memcpy(bytes.data() + 1, &hdr, sizeof(hdr));
        return std::span<const core::u8>(bytes.data() + 1, 40);
    };
    move.dx = std::numeric_limits<float>::quiet_NaN();
    Check(!v.DeserializeAndValidate(frame(), 1, parsed), "command nonfinite rejected");
    move.dx = 0;
    Check(v.DeserializeAndValidate(frame(), 1, parsed), "failed command sequence retry");
    Check(!v.DeserializeAndValidate(frame(), 1, parsed) &&
          parsed.GetStatus() == external::CommandValidationStatus::ERR_REPLAY_DUPLICATE,
          "accepted retry deduplicated");
    Check(v.DeserializeAndValidate(frame(), 2, parsed), "independent session sequence");
    hdr.sender_guid = 8;
    Check(v.DeserializeAndValidate(frame(), 1, parsed), "independent sender sequence");
    hdr.cmd_type = 65535;
    hdr.seq_id = 43;
    Check(!v.DeserializeAndValidate(frame(), 1, parsed) &&
          parsed.GetStatus() == external::CommandValidationStatus::ERR_UNKNOWN_COMMAND,
          "unknown command rejected");
}

struct Provider final : package::IEntityStateSnapshotProvider {
    mutable unsigned calls = 0;
    bool invalid = false;
    package::ComponentTransformPOD transform{1.0, 2.0, 3.0};
    bool GetPosition(PersistentIdentity, package::ComponentTransformPOD& out) const noexcept override {
        out = transform;
        return true;
    }
    std::size_t QueryEntitiesInRadius(double, double, double, std::span<core::u64> out) const noexcept override {
        ++calls;
        if (invalid) return out.size() + 1;
        if (out.empty()) return 0;
        out[0] = 1;
        return 1;
    }
};

static void Sandbox() {
    package::WasmLinearMemory memory(1, 3);
    memory.Data()[0] = 42;
    const auto* old = memory.Data();
    fail_next_allocation = true;
    const auto failed = memory.GrowPages(1);
    fail_next_allocation = false;
    Check(failed == -1 && memory.AllocatedPages() == 1 && memory.Data() == old && memory.Data()[0] == 42,
          "Wasm failed growth preserves memory");
    Check(memory.GrowPages(1) == 1 && memory.AllocatedPages() == 2 && memory.Data()[0] == 42,
          "Wasm successful growth neighbor");
    package::WasmSandboxInstance sandbox(1, 1, 1);
    Provider provider;
    driver::WorldPatchBatch patches;
    package::WasmFFIBindingManager ffi(sandbox, patches, &provider);
    Check(ffi.HostQuerySpatialEntities(0, 0, 1, 0, 0x20000000u) == -1 && provider.calls == 0,
          "FFI overflow rejected before allocation/provider");
    provider.invalid = true;
    Check(ffi.HostQuerySpatialEntities(0, 0, 1, 0, 1) == -1, "FFI over-report rejected");
    provider.invalid = false;
    Check(ffi.HostQuerySpatialEntities(0, 0, 1, 0, 1) == 1, "FFI legal query");
    Check(sandbox.GetMemory().GrowPages(1) == 1, "FFI memory growth");
    Check(ffi.HostGetTransform(1, 65536) == 0, "FFI refreshes grown memory");
    package::ComponentTransformPOD actual{};
    Check(sandbox.GetMemory().ReadBytes(65536, &actual, sizeof(actual)) && actual.y == 2.0,
          "FFI writes current allocation");
}

static void MemoryAndPlans() {
    narrative::DynamicAgentMemoryStore memory(1);
    narrative::EpisodicMemoryRecord node{};
    node.memory_id = 1;
    node.flags = narrative::MEMORY_FLAG_PERMANENT;
    node.significance = 1.0f;
    Check(memory.InsertMemory(node) == 0, "permanent memory insertion");
    node.memory_id = 2;
    node.flags = 0;
    Check(memory.InsertMemory(node) == SIZE_MAX && memory.GetRecord(0)->memory_id == 1,
          "all permanent capacity rejects without loss");
    narrative::MemoryRetrievalQuery query{};
    Check(memory.QueryTopK(1, query, false).empty(), "permanent exclusion honored");
    narrative::TopKMemoryCollector<0> top;
    top.Consider(0, 1);
    Check(top.GetResults().empty(), "zero TopK capacity");

    narrative::EpistemicBeliefStore graph(1);
    Check(!graph.InsertOrUpdate({}), "invalid belief rejected");

    std::vector<narrative::GoapActionDef> chain;
    for (core::u64 i = 0; i < 20; ++i) {
        chain.push_back({static_cast<core::u32>(i + 1), "step",
                         {{i + 1, narrative::GoapCompareOp::EQ, PropertyValue(true)}},
                         {{i + 2, kernel::MutationOp::SET, PropertyValue(true)}},
                         1.0f, 1, PersistentIdentity{1}});
    }
    const narrative::GoapState init{{1, PropertyValue(true)}};
    const std::vector<narrative::GoapCondition> goal{{21, narrative::GoapCompareOp::EQ, PropertyValue(true)}};
    const auto plan = narrative::DynamicGoapPlanner::Plan(init, goal, chain, 512);
    Check(plan.success && plan.steps.size() == 20, "GOAP plans past 16-step dynamic chains");
}

static void SpatialAndTelemetry() {
    external::ChunkedSpatialAoiIndex aoi(16.0f, true, 1, 1);
    static_cast<void>(aoi.UpsertEntity(PersistentIdentity{1}, {1, 1, 1}));
    Check(aoi.EntityCount() == 1, "AOI contains one identity");
    static_cast<void>(aoi.UpsertEntity(PersistentIdentity{1}, {std::numeric_limits<float>::quiet_NaN(), 1, 1}));
    Check(aoi.QueryEntitiesInRadius({1, 1, 1}, 2.0f).size() == 1, "AOI nonfinite move rejected");
    Check(aoi.RemoveEntity(PersistentIdentity{1}) && aoi.EntityCount() == 0, "AOI removal no orphan");

    const float huge = 1e20f;
    Check(std::isfinite(sensory::NormalizeAngle(huge)) && std::abs(sensory::NormalizeAngle(huge)) <= 3.141593f,
          "bounded large angle normalization");
    Check(std::isnan(sensory::NormalizeAngle(std::numeric_limits<float>::infinity())),
          "invalid angle has no false value");
    const auto q = external::Quantize8(huge);
    Check(std::abs(external::Dequantize8(q)) <= 3.141593f, "bounded large angle quantization");

    observability::SynchronizedTelemetryRing<2> ring;
    observability::TelemetryMetricSamplePOD sample{};
    for (core::u32 i = 1; i <= 3; ++i) {
        sample.metric_id = i;
        ring.RecordSample(sample);
    }
    std::array<observability::TelemetryMetricSamplePOD, 3> read{};
    core::u64 cursor = 0;
    Check(ring.ReadBatch(cursor, read) == 2 && read[0].metric_id == 2 && read[1].metric_id == 3 && cursor == 3,
          "telemetry overrun keeps ordered newest samples");
    qa::BenchmarkReportPOD report{};
    Check(!qa::HighPrecisionProfiler<>::ValidateConformance(report, 0), "empty benchmark is unverified");
    report.total_sampled_frames = 1;
    Check(!qa::HighPrecisionProfiler<>::ValidateConformance(report, std::numeric_limits<double>::quiet_NaN()),
          "nonfinite benchmark rejected");
}

static void Varints() {
    using C = external::VarintCodec;
    core::u32 a = 17;
    core::u64 b = 19;
    const std::array<core::u8, 5> bad32{0x80, 0x80, 0x80, 0x80, 0x10}, max32{0xff, 0xff, 0xff, 0xff, 0x0f};
    const std::array<core::u8, 10> bad64{0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x02},
        max64{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01};
    Check(C::ReadVarint32(bad32, a) == 0 && a == 17, "overflow varint32 rejected without output mutation");
    Check(C::ReadVarint64(bad64, b) == 0 && b == 19, "overflow varint64 rejected without output mutation");
    Check(C::ReadVarint32(max32, a) == 5 && a == UINT32_MAX, "maximum varint32 accepted");
    Check(C::ReadVarint64(max64, b) == 10 && b == UINT64_MAX, "maximum varint64 accepted");
    std::array<core::u8, 1> short_buffer{7};
    Check(C::WriteVarint32(128, short_buffer) == 0 && short_buffer[0] == 7, "short varint32 output preserves bytes");
    Check(C::WriteVarint64(128, short_buffer) == 0 && short_buffer[0] == 7, "short varint64 output preserves bytes");
    Check(external::Quantize16(std::numeric_limits<float>::quiet_NaN()) == 0 &&
          external::Quantize16(32.767f) == 32767,
          "quantize finite endpoint and explicit nonfinite fallback");
}

int main() {
    Varints();
    BoidsBridge();
    Wildfire();
    Hydrology();
    Handles();
    Commands();
    Sandbox();
    MemoryAndPlans();
    SpatialAndTelemetry();
    std::cout << "checks=" << checks << " failures=" << failures << '\n';
    return failures ? 1 : 0;
}
