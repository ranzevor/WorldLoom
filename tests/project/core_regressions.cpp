#include <worldloom/qa/deterministic_replay.hpp>
#include <worldloom/driver/boids_flocking.hpp>
#include <worldloom/driver/cellular_wildfire.hpp>
#include <worldloom/driver/driver_abi.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

static std::atomic<bool> count_allocations{false};
static std::atomic<std::size_t> allocation_count{0};
void* operator new(std::size_t n) {
    if (count_allocations.load()) ++allocation_count;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}

using namespace worldloom;
static int failures = 0, checks = 0;
static void Check(bool value, const char* name) {
    ++checks;
    if (!value) { ++failures; std::cerr << "FAIL " << name << '\n'; }
}

static qa::StateSnapshot State() {
    qa::StateSnapshot s;
    s.tick = 7;
    s.patch_count = 3;
    s.flags = 2;
    s.entities.push_back({17, 0, 0, 0, 0, 0, 0, 100});
    return s;
}

static void ReplayMetadata() {
    auto s = State();
    auto recorded = qa::DeterministicReplayHarness::RecordSnapshot(7, s);
    qa::DivergenceReportPOD report{};
    qa::DeterministicReplayHarness harness;
    Check(harness.VerifyFrameTick(7, s, recorded, report), "replay legal baseline");
    const auto reject = [&](core::u64 tick, const qa::StateSnapshot& live, const qa::ReplayFrameSnapshotPOD& frame, const char* name) {
        harness.Reset();
        Check(!harness.VerifyFrameTick(tick, live, frame, report), name);
        Check(harness.HasDiverged(), "replay rejection latches divergence");
    };
    reject(8, s, recorded, "replay call tick binding");
    auto live = s;
    live.tick = 8;
    reject(7, live, recorded, "replay live tick binding");
    auto changed = recorded;
    changed.current_tick = 8;
    changed.crc32_checksum = protocol::Spec26CRC32::Compute({reinterpret_cast<const core::u8*>(&changed), 48});
    reject(7, s, changed, "replay recorded tick binding");
    live = s;
    ++live.patch_count;
    reject(7, live, recorded, "replay patch count binding");
    live = s;
    ++live.flags;
    reject(7, live, recorded, "replay flags binding");
    changed = recorded;
    changed.crc32_checksum ^= 1;
    reject(7, s, changed, "replay CRC validation");
    auto same = s;
    same.entities.front().health = 99;
    reject(7, same, recorded, "replay entity mismatch");
}

static void ReplayVelocity() {
    const auto expected = State();
    for (int axis = 1; axis <= 2; ++axis) {
        auto actual = expected;
        if (axis == 1) actual.entities[0].vel_y = 1;
        else actual.entities[0].vel_z = 1;
        qa::DivergenceReportPOD report{};
        Check(qa::DeterministicReplayHarness::LocateFirstDivergence(7, actual, expected, report),
              "velocity Y/Z located");
        Check(report.entity_idx == 17 && report.component_type_id == 2 && report.field_offset == axis * 4 &&
              report.divergence_type == 2 && report.expected_raw_bits == 0 && report.actual_raw_bits == 0x3f800000u,
              "velocity report exact bits");
    }
    qa::DivergenceReportPOD report{};
    Check(!qa::DeterministicReplayHarness::LocateFirstDivergence(7, expected, expected, report),
          "equal velocity neighbor");
}

static std::array<core::u8, 32> ReferenceMerkle(const qa::StateSnapshot& s) {
    if (s.entities.empty()) return kernel::SHA256::Hash("WORLDLOOM_EMPTY_STATE_MERKLE_ROOT").bytes;
    std::vector<std::array<core::u8, 32>> level;
    for (const auto& e : s.entities) {
        level.push_back(kernel::SHA256::Hash({reinterpret_cast<const core::u8*>(&e), sizeof(e)}).bytes);
    }
    while (level.size() > 1) {
        std::vector<std::array<core::u8, 32>> next;
        for (std::size_t i = 0; i < level.size(); i += 2) {
            std::array<core::u8, 64> pair{};
            std::copy(level[i].begin(), level[i].end(), pair.begin());
            const auto& right = level[std::min(i + 1, level.size() - 1)];
            std::copy(right.begin(), right.end(), pair.begin() + 32);
            next.push_back(kernel::SHA256::Hash(pair).bytes);
        }
        level.swap(next);
    }
    return level.front();
}

static void MerkleAllocation() {
    for (std::size_t count = 0; count <= 33; ++count) {
        qa::StateSnapshot s;
        for (std::size_t i = 0; i < count; ++i) {
            s.entities.push_back({static_cast<core::u32>(i), float(i), 2, 3, 4, 5, 6, 100});
        }
        const auto reference = ReferenceMerkle(s);
        allocation_count = 0;
        count_allocations = true;
        const auto actual = qa::DeterministicReplayHarness::ComputeStateMerkleRoot(s);
        count_allocations = false;
        Check(actual == reference, "Merkle original tree compatibility");
        Check(allocation_count == 0, "no allocation in noexcept Merkle");
    }
}

static void BoidsContracts() {
    driver::DynamicBoidsFlockingSolver solver;
    driver::BoidsFlockingConfig c;
    c.separation_weight = 1;
    c.alignment_weight = 0;
    c.cohesion_weight = 0;
    c.target_weight = 0;
    c.obstacle_weight = 0;
    c.separation_radius = 8.0f;
    c.neighbor_radius = 8.0f;
    c.cell_size = 1.0f; // solver enforces >= neighbor_radius internally
    Check(solver.SetConfig(c), "Boids config accepted");

    driver::BoidAgent a{kernel::PersistentIdentity{1}, {0.25f, 0.25f, 0.25f}, {0, 0, 0}, 1, 0};
    driver::BoidAgent b{kernel::PersistentIdentity{2}, {2.25f, 0.25f, 0.25f}, {0, 0, 0}, 1, 0};
    Check(solver.AddBoid(a) && solver.AddBoid(b), "Boids multi-cell neighbor insertion");
    driver::WorldPatchBatch patches;
    Check(solver.StepSimulation(0.1f, {0, 0, 0}, &patches), "Boids step");
    Check(patches.Size() == 12, "Boids emits 6 field patches per agent");
    // Repulsion pushed agent 1 toward -X and agent 2 toward +X
    Check(solver.GetBoids()[0].vel.x < 0.0f && solver.GetBoids()[1].vel.x > 0.0f,
          "Boids separation spans multiple cells cleanly");
}

static void ContextExtensionBounds() {
    driver::WorldDriverContext ctx{};
    Check(ctx.GetExtension<core::u64>("missing") == nullptr, "missing context extension returns nullptr");
    const core::u64 val = 42;
    ctx.SetExtension("present", &val);
    Check(ctx.GetExtension<core::u64>("present") == &val, "registered context extension resolves");
}

struct Control {
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false, released = false, shutdown = false, violation = false;
};

class BlockingDriver final : public driver::IWorldDriver {
    std::shared_ptr<Control> state_;
public:
    explicit BlockingDriver(std::shared_ptr<Control> state) : state_(std::move(state)) {}
    core::ErrorCode Initialize(const driver::WorldDriverInitParams&) noexcept override {
        return core::ErrorCode::SUCCESS;
    }
    core::ErrorCode Step(const driver::WorldDriverContext&, driver::WorldPatchBatch&) noexcept override {
        const auto state = state_;
        std::unique_lock lock(state->mutex);
        state->entered = true;
        state->changed.notify_all();
        state->changed.wait_for(lock, std::chrono::seconds(2), [&] { return state->released; });
        return core::ErrorCode::SUCCESS;
    }
    core::ErrorCode Shutdown() noexcept override {
        std::lock_guard lock(state_->mutex);
        state_->violation = state_->entered && !state_->released;
        state_->shutdown = true;
        return core::ErrorCode::SUCCESS;
    }
    std::string_view GetCapabilityKey() const noexcept override { return "test.blocking"; }
    core::u32 GetPriority() const noexcept override { return 1; }
    std::string_view GetDriverName() const noexcept override { return "bounded-lifecycle"; }
};

static void DriverLifecycle() {
    driver::WorldDriverHost host;
    auto old = std::make_shared<Control>(), next = std::make_shared<Control>();
    Check(host.RegisterOrHotSwap(std::make_unique<BlockingDriver>(old), {}), "driver initial registration");
    driver::WorldPatchBatch patches;
    std::thread active([&] { static_cast<void>(host.ExecuteStep({}, patches)); });
    {
        std::unique_lock lock(old->mutex);
        Check(old->changed.wait_for(lock, std::chrono::seconds(2), [&] { return old->entered; }),
              "driver step entered");
    }
    Check(host.RegisterOrHotSwap(std::make_unique<BlockingDriver>(next), {}), "driver replacement");
    {
        std::lock_guard lock(old->mutex);
        Check(!old->violation && !old->shutdown, "driver shutdown waits for active lease");
        old->released = true;
    }
    old->changed.notify_all();
    active.join();
    {
        std::lock_guard lock(old->mutex);
        Check(old->shutdown && !old->violation, "driver releases old instance after step");
    }
    host.Shutdown();
    Check(next->shutdown, "driver final shutdown");
}

static void WildfireBounds() {
    driver::ChunkedCellularFireSolver solver(16, 20.0f);
    driver::ChunkedWildfireDriver module(solver);
    driver::WorldPatchBatch patches;
    Check(module.Initialize({}) == core::ErrorCode::SUCCESS, "wildfire initialization");
    driver::WorldDriverContext ctx{};
    ctx.delta_time = -0.01;
    Check(module.Step(ctx, patches) != core::ErrorCode::SUCCESS && patches.Empty(),
          "wildfire rejects non-positive dt without mutating patches");
}

int main() {
    ReplayMetadata();
    ReplayVelocity();
    MerkleAllocation();
    BoidsContracts();
    ContextExtensionBounds();
    DriverLifecycle();
    WildfireBounds();
    std::cout << "checks=" << checks << " failures=" << failures << "\n";
    return failures ? 1 : 0;
}
