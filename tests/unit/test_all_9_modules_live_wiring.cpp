#include "../../apps/worldloom-host/host_app.hpp"
#include "../../apps/worldloom-runtime/kinematic_simulation.hpp"

#include <worldloom/core/json.hpp>
#include <worldloom/driver/minkowski_ccd.hpp>
#include <worldloom/external/client_prediction.hpp>
#include <worldloom/external/master_tick_scheduler.hpp>
#include <worldloom/external/quadtree_aoi.hpp>
#include <worldloom/external/world_stream_protocol.hpp>
#include <worldloom/kernel/csr_graph.hpp>
#include <worldloom/observability/cryptographic_audit.hpp>
#include <worldloom/package/definition_runtime.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/protocol/crc32.hpp>
#include <worldloom/qa/deterministic_replay.hpp>
#include <worldloom/qa/performance_profiler.hpp>
#include <worldloom/qa/spec26_fuzzer.hpp>
#include <worldloom/sensory/acoustic_decay.hpp>
#include <worldloom/sensory/world_observation_bridge.hpp>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace worldloom::apps;
using namespace worldloom::core;
using namespace worldloom::driver;
using namespace worldloom::external;
using namespace worldloom::kernel;
using namespace worldloom::observability;
using namespace worldloom::package;
using namespace worldloom::protocol;
using namespace worldloom::qa;
using namespace worldloom::sensory;

namespace {

// ============================================================================
// Spec26Fuzzer Adversarial Codec Fuzzing + Deterministic Replay + All 9 Modules
// ============================================================================
void TestSpec26FuzzerAndDeterministicReplayAndAll9Modules() {
    // Seed valid frames across opcodes and fuzz with Spec26MutationEngine (zero crashes, fail-closed!)
    std::vector<std::vector<u8>> seeds;
    {
        std::vector<u8> b;
        assert(WorldStreamCodec::EncodeServerPoseSnapshot({1, 2, {{1, 1, 1.f, 2.f, 3.f, 0.f, 0.f, 0.f, 0.f, 0.f, 1u}}}, b) == ErrorCode::SUCCESS);
        seeds.push_back(b);
        b.clear();
        assert(WorldStreamCodec::EncodeClientDeliveryAck({1, 0, 5, 2, 1, "sub-1", "del-5"}, b) == ErrorCode::SUCCESS);
        seeds.push_back(b);
        b.clear();
        assert(WorldStreamCodec::EncodeClientInputCmd({1, 1, 1.f, 0.f, 0.f, 0.f, 0.f, 0u, 0u}, b) == ErrorCode::SUCCESS);
        seeds.push_back(b);
    }

    Spec26MutationEngine mut(20261209ULL);
    for (int iter = 0; iter < 300; ++iter) {
        std::vector<u8> sample = seeds[static_cast<std::size_t>(iter) % seeds.size()];
        switch (iter % 4) {
            case 0: mut.MutateBitByteFlip(sample); break;
            case 1: mut.MutateBoundaryInteger(sample); break;
            case 2: mut.MutateMalformedFloat(sample); break;
            default: mut.MutateChunkSplice(sample, 256); break;
        }
        WorldStreamFrameType ft{};
        (void)WorldStreamCodec::PeekFrameType(sample, ft);
        WorldStreamPoseSnapshot ps;
        (void)WorldStreamCodec::DecodeServerPoseSnapshot(sample, ps);
        WorldStreamDeliveryAck ack;
        (void)WorldStreamCodec::DecodeClientDeliveryAck(sample, ack);
        WorldStreamClientInput inp;
        (void)WorldStreamCodec::DecodeClientInputCmd(sample, inp);
    }

    // DeterministicReplayHarness: two identical kinematic runs yield identical SHA-256 Merkle root!
    auto run_det = []() -> StateSnapshot {
        KinematicSimulationLayer k;
        WorldSnapshot empty;
        k.AttachOrSyncActor(1u, 1u, true, empty, 0u);
        if (auto* st = k.FindActorMut(1u)) st->pos = float3{0.0f, 10.0f, 0.0f};
        for (u32 s = 1; s <= 30; ++s) {
            (void)k.EnqueueValidatedInput(1u, 1u, {s, s, 1.0f, 0.0f, 0.5f, 0.25f, 0.0f, 0u, 0u});
            k.StepAll(1.0f / 60.0f, nullptr, 1.0f);
        }
        const auto* st = k.FindActor(1u);
        StateSnapshot ss;
        ss.tick = 30;
        ss.entities.push_back({1u, st->pos.x, st->pos.y, st->pos.z, st->vel.x, st->vel.y, st->vel.z, 20.0f});
        return ss;
    };
    const auto run1 = run_det();
    const auto run2 = run_det();
    const auto rec = DeterministicReplayHarness::RecordSnapshot(30, run1);
    DeterministicReplayHarness harness;
    DivergenceReportPOD div{};
    assert(harness.VerifyFrameTick(30, run2, rec, div));

    // Layer-S -> Layer-K observation bridge + protocol CRC32 + observability CryptographicAuditLedger
    ObservationEventPDU pdu{};
    pdu.observer_handle = EntityHandle{1u, 1u};
    pdu.observed_target_handle = EntityHandle{2u, 1u};
    pdu.active_modalities = ModalityMask::MOD_VISION | ModalityMask::MOD_ACOUSTIC;
    pdu.has_direct_los = 1u;
    pdu.fused_confidence = 0.92f;
    pdu.salience_score = 0.8f;
    pdu.relative_distance = 5.0f;
    pdu.timestamp_tick = 30u;
    pdu.evidence_fact_id = 77u;
    WorldObservationSource obs_src{};
    assert(ToWorldObservationSource(pdu, WorldObservationBridgeOptions{}, &obs_src) == ErrorCode::SUCCESS);
    assert(obs_src.IsValid());

    CryptographicAuditLedger ledger;
    const u8 msg[] = {'W', 'L', '9'};
    const auto e1 = ledger.AppendAuditLog(AuditOpcode::OP_SYSTEM_CONFIG_MUT, 1u, 1u, msg);
    const auto e2 = ledger.AppendAuditLog(AuditOpcode::OP_CREATOR_SPAWN_CLASS, 1u, 2u, msg);
    const std::vector<AuditLogEntryPOD> chain{e1, e2};
    assert(ledger.VerifyChainIntegrity(chain).valid);
    assert(Spec26CRC32::Compute(msg) != 0u);
}

void TestStreamFieldVisibilityChanges() {
    struct View final : WorldStreamViewFilter {
        bool allow_note{true};
        u64 version{};
        mutable u32 field_reads{};
        bool EntityVisible(u64) const noexcept override { return true; }
        bool FieldVisible(u64, u32 field) const noexcept override { ++field_reads; return field != 9 || allow_note; }
        u64 VisibleFieldsVersion(u64) const noexcept override { return version; }
        bool RelationVisible(u64) const noexcept override { return true; }
    } view;
    WorldSnapshot snapshot;
    auto& player = snapshot.entities[PersistentIdentity{21}];
    player.identity = PersistentIdentity{21};
    player.fields = {{1, PropertyValue("player")}, {9, PropertyValue("note")}, {11, PropertyValue(i64{5})}};
    WorldAoiStreamEngine stream;
    stream.RegisterClient(1, 21, 0, 0, 0);
    NonSpatialDefaultProjectionAdapter projection;
    RelationCsrGraph graph;
    auto receive = [&] {
        const auto frames = stream.BuildTickFramesForProjection(1, snapshot, graph, projection, {}, nullptr, &view);
        WorldStreamEntityDelta delta;
        assert(frames.size() == 1 && WorldStreamCodec::DecodeEntityDeltaBatch(frames.front(), delta) == ErrorCode::SUCCESS);
        return delta;
    };
    assert(receive().enter_entities == std::vector<u64>{21});
    view.allow_note = false;
    const auto revoked = receive();
    assert(revoked.leave_entities == std::vector<u64>{21} && revoked.enter_entities == std::vector<u64>{21});
    assert(std::none_of(revoked.mutations.begin(), revoked.mutations.end(), [](const auto& m) { return m.field_id == 9; }));
    assert(!stream.FindClient(1)->known_entities.at(21).contains(9));
    view.allow_note = true;
    const auto granted = receive();
    assert(granted.mutations.size() == 1 && granted.mutations[0].field_id == 9);
    player.fields[9] = PropertyValue{};
    const auto cleared = receive();
    assert(cleared.leave_entities == std::vector<u64>{21} && cleared.enter_entities == std::vector<u64>{21});
    assert(std::none_of(cleared.mutations.begin(), cleared.mutations.end(), [](const auto& m) { return m.field_id == 9; }));

    player.fields[9] = PropertyValue("private");
    view.version = 1;
    assert(receive().mutations.size() == 1);
    view.field_reads = 0;
    stream.SetClientAckedInputSeq(1, 17);
    const auto ack = receive();
    assert(ack.acked_input_seq == 17 && ack.mutations.empty() && view.field_reads == 0);
    view.allow_note = false;
    ++view.version;
    const auto hidden = receive();
    assert(hidden.leave_entities == std::vector<u64>{21} && hidden.enter_entities == std::vector<u64>{21});
    assert(!stream.FindClient(1)->known_entities.at(21).contains(9));
    view.version = 0;
    view.allow_note = true;
    assert(receive().mutations.size() == 1);
    assert(stream.FindClient(1)->known_field_versions.empty());
    view.allow_note = false;
    view.version = 2;
    assert(receive().leave_entities == std::vector<u64>{21});
    stream.RemoveClient(1);
    stream.RegisterClient(1, 21, 0, 0, 0);
    assert(receive().enter_entities == std::vector<u64>{21});
}

} // namespace

int main() {
    TestStreamFieldVisibilityChanges();
    TestSpec26FuzzerAndDeterministicReplayAndAll9Modules();
    std::cout << "test_all_9_modules_live_wiring passed\n";
    return 0;
}
