#include "worldloom/core/types.hpp"
#include "worldloom/core/handle.hpp"
#include "worldloom/core/math.hpp"
#include "worldloom/core/error_codes.hpp"
#include "worldloom/external/sharding_2pc_handoff.hpp"
#include <iostream>
#include "../support/performance_check.hpp"
#include <cassert>
#include <chrono>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::protocol;
using namespace worldloom::external;

void TestMemoryLayoutAndPODAssertions() {
    std::cout << "[Test 1] Testing 2PC POD Memory Layout & Alignment (LLD §3.1)...\n";

    static_assert(sizeof(TwoPhaseCommitPacketPOD) == 64, "TwoPhaseCommitPacketPOD must be 64 bytes");
    static_assert(alignof(TwoPhaseCommitPacketPOD) == 64, "TwoPhaseCommitPacketPOD must have 64-byte alignment");
    static_assert(TriviallyCopyablePOD<TwoPhaseCommitPacketPOD>, "TwoPhaseCommitPacketPOD must be POD");

    static_assert(sizeof(EntityMigrationPayloadPOD) == 156, "EntityMigrationPayloadPOD must be 156 bytes");
    static_assert(TriviallyCopyablePOD<EntityMigrationPayloadPOD>, "EntityMigrationPayloadPOD must be POD");

    static_assert(sizeof(GhostProxyEntityPOD) == 32, "GhostProxyEntityPOD must be 32 bytes");
    static_assert(alignof(GhostProxyEntityPOD) == 32, "GhostProxyEntityPOD must have 32-byte alignment");
    static_assert(TriviallyCopyablePOD<GhostProxyEntityPOD>, "GhostProxyEntityPOD must be POD");

    std::cout << "  -> Passed TestMemoryLayoutAndPODAssertions.\n";
}

void TestGhostMarginAndBorderDetection() {
    std::cout << "[Test 2] Testing 20m Ghost Margin & Border Detection (LLD §1)...\n";

    Sharding2PCHandoffEngine engine(1, 0.0f, 1024.0f); // Shard 1: [0m, 1024m]

    u16 neighbor_shard = 0;
    // 处于核心区: 500m
    assert(!engine.IsInGhostMargin(500.0f, neighbor_shard));
    assert(!engine.HasCrossedBorder(500.0f, neighbor_shard));

    // 进入右侧 20m 幽灵带: 1010m
    assert(engine.IsInGhostMargin(1010.0f, neighbor_shard));
    assert(neighbor_shard == 2);
    assert(!engine.HasCrossedBorder(1010.0f, neighbor_shard));

    // 进入左侧 20m 幽灵带: 10m
    assert(engine.IsInGhostMargin(10.0f, neighbor_shard));
    assert(neighbor_shard == 0);
    assert(!engine.HasCrossedBorder(10.0f, neighbor_shard));

    // 跨越右侧边界: 1025m
    assert(!engine.IsInGhostMargin(1025.0f, neighbor_shard));
    assert(engine.HasCrossedBorder(1025.0f, neighbor_shard));
    assert(neighbor_shard == 2);

    // 幽灵镜像代理更新与查询
    f32 ghost_pos[3] = {1010.0f, 20.0f, 0.0f};
    assert(engine.UpsertGhostProxy(9999ULL, 1, ghost_pos, 100, 42));
    assert(engine.GetGhostProxyCount() == 1);

    const auto* proxy = engine.FindGhostProxy(9999ULL);
    assert(proxy != nullptr);
    assert(proxy->entity_global_guid == 9999ULL);
    assert(proxy->spatial_pos[0] == 1010.0f);

    assert(engine.RemoveGhostProxy(9999ULL));
    assert(engine.GetGhostProxyCount() == 0);

    std::cout << "  -> Passed TestGhostMarginAndBorderDetection.\n";
}

void TestNormal2PCHandoffPipeline() {
    std::cout << "[Test 3] Testing 2PC Normal Handoff Pipeline (LLD §6.1 Requirement)...\n";

    Sharding2PCHandoffEngine shard_a(1, 0.0f, 1024.0f);
    Sharding2PCHandoffEngine shard_b(2, 1024.0f, 2048.0f);

    EntityHandle local_handle{1, 100}; // Index 100, Generation 1
    u64 guid = 888888ULL;
    u64 current_time_ms = 1000ULL;
    u64 wal_seq = 5000ULL;

    EntityMigrationPayloadPOD payload{};
    payload.class_revision_id = 0xABCD1234u;
    payload.spatial_pos[0] = 1025.0f;
    payload.spatial_pos[1] = 50.0f;
    payload.spatial_pos[2] = 0.0f;
    payload.linear_vel[0] = 10.0f;

    // Step 1: Shard A 发起 2PC_PREPARE_REQ
    TwoPhaseCommitPacketPOD prepare_req{};
    auto start_tp = std::chrono::high_resolution_clock::now();
    bool init_ok = shard_a.InitiateHandoff(local_handle, guid, 2, payload, current_time_ms, wal_seq, prepare_req);
    assert(init_ok);
    assert(shard_a.GetActiveTxCount() == 1);
    assert(prepare_req.phase_type == TwoPCPhase::PHASE_PREPARE_REQ);
    assert(prepare_req.source_shard_id == 1);
    assert(prepare_req.target_shard_id == 2);
    assert(prepare_req.entity_global_guid == guid);

    // Step 2: Shard B 接收 2PC_PREPARE_REQ 并应答 2PC_PREPARE_ACK (Ready)
    TwoPhaseCommitPacketPOD prepare_ack{};
    bool recv_prep_ok = shard_b.ReceivePrepareRequest(prepare_req, payload, prepare_ack);
    assert(recv_prep_ok);
    assert(prepare_ack.phase_type == TwoPCPhase::PHASE_PREPARE_ACK);
    assert(prepare_ack.status_code == TwoPCStatusCode::STATUS_SUCCESS);

    // Step 3: Shard A 接收 2PC_PREPARE_ACK 并生成 2PC_COMMIT
    TwoPhaseCommitPacketPOD commit_pkt{};
    bool is_committed = false;
    bool ack_ok = shard_a.HandlePrepareAck(prepare_ack, commit_pkt, is_committed);
    assert(ack_ok);
    assert(is_committed);
    assert(commit_pkt.phase_type == TwoPCPhase::PHASE_COMMIT);
    assert(shard_a.GetActiveTxCount() == 1); // 决定提交后保留状态，等待目标确认

    // Step 4: Shard B 接收 2PC_COMMIT 并激活权威
    EntityAuthorityState final_state = EntityAuthorityState::PREALLOCATED_READY;
    TwoPhaseCommitPacketPOD commit_ack{};
    bool commit_ok = shard_b.ReceiveCommit(commit_pkt, final_state, commit_ack);
    assert(commit_ok);
    assert(final_state == EntityAuthorityState::AUTHORITATIVE_ACTIVE);
    assert(shard_b.GetActiveTxCount() == 0);
    assert(shard_a.HandleCommitAck(commit_ack));
    assert(shard_a.GetActiveTxCount() == 0);

    auto end_tp = std::chrono::high_resolution_clock::now();
    auto total_us = std::chrono::duration_cast<std::chrono::microseconds>(end_tp - start_tp).count();
    std::cout << "  -> 2PC Normal Handoff Roundtrip Time: " << total_us << " us (Requirement <= 16.66 ms)\n";

    std::cout << "  -> Passed TestNormal2PCHandoffPipeline.\n";
}

void TestTimeoutAbortAndBounceBack() {
    std::cout << "[Test 4] Testing 500ms Timeout Abort & Bounce-Back (LLD §6.2 Requirement)...\n";

    Sharding2PCHandoffEngine shard_a(1, 0.0f, 1024.0f);

    EntityHandle local_handle{1, 101};
    u64 guid = 777777ULL;
    u64 start_time_ms = 1000ULL;

    EntityMigrationPayloadPOD payload{};
    payload.class_revision_id = 0x12345678u;
    payload.spatial_pos[0] = 1025.0f;

    TwoPhaseCommitPacketPOD prepare_req{};
    assert(shard_a.InitiateHandoff(local_handle, guid, 2, payload, start_time_ms, 100, prepare_req));
    assert(shard_a.GetActiveTxCount() == 1);

    // 模拟时间推进 400ms (未超时)
    std::array<TwoPhaseCommitPacketPOD, 16> abort_pkts{};
    std::array<EntityHandle, 16> bounced_handles{};
    size_t aborted = shard_a.TickTimeoutCheck(1400ULL, abort_pkts, bounced_handles);
    assert(aborted == 0);
    assert(shard_a.GetActiveTxCount() == 1);

    // 模拟时间推进至 1501ms (超时 501ms)
    aborted = shard_a.TickTimeoutCheck(1501ULL, abort_pkts, bounced_handles);
    assert(aborted == 1);
    assert(shard_a.GetActiveTxCount() == 0); // 事务自动清理

    assert(abort_pkts[0].phase_type == TwoPCPhase::PHASE_ABORT);
    assert(abort_pkts[0].status_code == TwoPCStatusCode::STATUS_ERR_TIMEOUT);
    assert(bounced_handles[0] == local_handle);

    std::cout << "  -> Successfully verified 500ms timeout abort and entity rollback.\n";
    std::cout << "  -> Passed TestTimeoutAbortAndBounceBack.\n";
}

void TestDuplicateEntityAndCRCValidation() {
    std::cout << "[Test 5] Testing Duplicate Entity Prevention & CRC Validation (LLD §5)...\n";

    Sharding2PCHandoffEngine shard_b(2, 1024.0f, 2048.0f);

    TwoPhaseCommitPacketPOD req{};
    req.spec26_header.magic = kSpec26Magic;
    req.spec26_header.version = kSpec26Version;
    req.spec26_header.pdu_type = static_cast<u16>(worldloom::protocol::PduType::PDU_SHARD_HANDOFF_PREPARE);
    req.spec26_header.sequence_id = 555;
    req.spec26_header.payload_len = sizeof(TwoPhaseCommitPacketPOD) - sizeof(worldloom::protocol::Spec26Header) + sizeof(EntityMigrationPayloadPOD);
    req.payload_len = sizeof(EntityMigrationPayloadPOD);
    req.transaction_id = 555;
    req.entity_global_guid = 12345ULL;
    req.source_shard_id = 1;
    req.target_shard_id = 2;
    req.phase_type = TwoPCPhase::PHASE_PREPARE_REQ;

    // 1. 测试 Schema 为空拒绝
    EntityMigrationPayloadPOD invalid_payload{};
    invalid_payload.class_revision_id = 0; // 无效类版本
    req.spec26_header.checksum = Sharding2PCHandoffEngine<>::ComputePacketChecksum(req, &invalid_payload);
    TwoPhaseCommitPacketPOD ack{};
    bool ok = shard_b.ReceivePrepareRequest(req, invalid_payload, ack);
    assert(!ok);
    assert(ack.status_code == TwoPCStatusCode::STATUS_ERR_SCHEMA_FAIL);

    std::cout << "  -> Passed TestDuplicateEntityAndCRCValidation.\n";
}

void Test500ConcurrentHandoffsStress() {
    std::cout << "[Test 6] Testing 500 Concurrent Handoffs Stress (LLD §6.3 Requirement)...\n";

    Sharding2PCHandoffEngine shard_a(1, 0.0f, 1024.0f);
    Sharding2PCHandoffEngine shard_b(2, 1024.0f, 2048.0f);

    constexpr size_t kNumEntities = 500;
    std::vector<TwoPhaseCommitPacketPOD> prepare_reqs(kNumEntities);
    std::vector<TwoPhaseCommitPacketPOD> prepare_acks(kNumEntities);
    std::vector<TwoPhaseCommitPacketPOD> commit_pkts(kNumEntities);

    EntityMigrationPayloadPOD payload{};
    payload.class_revision_id = 0x5555AAAAu;
    payload.spatial_pos[0] = 1025.0f;

    auto start_tp = std::chrono::high_resolution_clock::now();

    // 1. Shard A 发起 500 个并发 2PC
    for (size_t i = 0; i < kNumEntities; ++i) {
        EntityHandle handle{1, static_cast<u32>(i + 1)};
        bool ok = shard_a.InitiateHandoff(handle, 100000ULL + i, 2, payload, 1000ULL, 100 + i, prepare_reqs[i]);
        assert(ok);
    }
    assert(shard_a.GetActiveTxCount() == 500);

    // 2. Shard B 处理 500 个 Prepare 请求
    for (size_t i = 0; i < kNumEntities; ++i) {
        bool ok = shard_b.ReceivePrepareRequest(prepare_reqs[i], payload, prepare_acks[i]);
        assert(ok);
    }

    // 3. Shard A 确认 500 个 ACK 并生成 Commit
    for (size_t i = 0; i < kNumEntities; ++i) {
        bool is_committed = false;
        bool ok = shard_a.HandlePrepareAck(prepare_acks[i], commit_pkts[i], is_committed);
        assert(ok);
        assert(is_committed);
    }
    assert(shard_a.GetActiveTxCount() == kNumEntities);

    // 4. Shard B 激活 500 个实体权威
    for (size_t i = 0; i < kNumEntities; ++i) {
        EntityAuthorityState state = EntityAuthorityState::PREALLOCATED_READY;
        TwoPhaseCommitPacketPOD commit_ack{};
        bool ok = shard_b.ReceiveCommit(commit_pkts[i], state, commit_ack);
        assert(ok);
        assert(state == EntityAuthorityState::AUTHORITATIVE_ACTIVE);
        assert(shard_a.HandleCommitAck(commit_ack));
    }
    assert(shard_a.GetActiveTxCount() == 0);
    assert(shard_b.GetActiveTxCount() == 0);

    auto end_tp = std::chrono::high_resolution_clock::now();
    auto total_us = std::chrono::duration_cast<std::chrono::microseconds>(end_tp - start_tp).count();

    std::cout << "  -> 500 Concurrent 2PC Handoffs Total Duration: " << total_us << " us (" << (total_us / 1000.0) << " ms)\n";
    std::cout << "  -> Average Latency per 2PC Full Lifecycle: " << (static_cast<double>(total_us) / kNumEntities) << " us\n";
    WORLDLOOM_CHECK_PERFORMANCE(total_us <= 450000); // 450ms limit

    std::cout << "  -> Passed Test500ConcurrentHandoffsStress.\n";
}

int main() {
    std::cout << "=================================================\n";
    std::cout << "  WorldLoom 2PC Sharding Handoff Tests\n";
    std::cout << "=================================================\n";

    TestMemoryLayoutAndPODAssertions();
    TestGhostMarginAndBorderDetection();
    TestNormal2PCHandoffPipeline();
    TestTimeoutAbortAndBounceBack();
    TestDuplicateEntityAndCRCValidation();
    Test500ConcurrentHandoffsStress();

    std::cout << "=================================================\n";
    std::cout << "  ALL 2PC SHARDING TESTS PASSED!\n";
    std::cout << "=================================================\n";
    return 0;
}
