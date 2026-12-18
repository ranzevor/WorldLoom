#include <worldloom/kernel/occ_transaction.hpp>
#include <worldloom/kernel/sparse_set.hpp>
#include <worldloom/observability/time_travel_fork_tree.hpp>
#include <worldloom/external/sharding_2pc_handoff.hpp>

#include <array>
#include <iostream>
#include <limits>
#include <string_view>
#include <thread>
#include <cstring>

using namespace worldloom::core;
namespace k = worldloom::kernel;
namespace o = worldloom::observability;
namespace x = worldloom::external;

namespace {
u32 failures = 0;
u32 checks = 0;

void Check(bool condition, const char* message) {
    ++checks;
    if (!condition) ++failures;
    std::cout << (condition ? "PASS " : "FAIL ") << message << '\n';
}

void TestOCCLifecycle() {
    k::OCCTransactionEngine engine(100);
    k::TransactionContext tx{};
    engine.BeginTransaction(tx);
    k::OCCTransactionEngine::RollbackTransaction(tx);
    u64 output = 999;
    Check(engine.CommitTransaction(tx, &output) != ErrorCode::SUCCESS,
          "occ: aborted transaction cannot commit");
    Check(engine.GetCurrentRevision() == 100 && output == 999,
          "occ: invalid commit preserves revision and output");

    engine.BeginTransaction(tx);
    Check(engine.CommitTransaction(tx, &output) == ErrorCode::SUCCESS,
          "occ: pending transaction commits");
    const u64 revision = engine.GetCurrentRevision();
    const u64 transactions = engine.GetStats().total_transactions.load();
    const u64 commits = engine.GetStats().total_commits.load();
    output = 777;
    Check(engine.CommitTransaction(tx, &output) != ErrorCode::SUCCESS,
          "occ: duplicate commit is rejected");
    Check(engine.GetCurrentRevision() == revision && output == 777 &&
          engine.GetStats().total_transactions.load() == transactions &&
          engine.GetStats().total_commits.load() == commits,
          "occ: duplicate commit has no adoption or statistics side effects");
    k::OCCTransactionEngine::RollbackTransaction(tx);
    Check(tx.state == k::TransactionState::TX_STATE_COMMITTED,
          "occ: rollback cannot relabel a committed transaction");
    const auto read_bloom = tx.read_bloom;
    k::OCCTransactionEngine::RecordRead(tx, 12, 1);
    Check(tx.read_bloom == read_bloom, "occ: terminal context cannot gain reads");

    k::TransactionContext invalid{};
    Check(engine.ValidateTransaction(invalid) != ErrorCode::SUCCESS,
          "occ: uninitialized context cannot validate");
    engine.BeginTransaction(invalid);
    invalid.base_world_revision = engine.GetCurrentRevision() + 1;
    Check(engine.CommitTransaction(invalid) != ErrorCode::SUCCESS,
          "occ: future base revision is rejected");

    k::OCCTransactionEngine exhausted(std::numeric_limits<u64>::max());
    exhausted.BeginTransaction(invalid);
    output = 123;
    Check(exhausted.CommitTransaction(invalid, &output) != ErrorCode::SUCCESS &&
          exhausted.GetCurrentRevision() == std::numeric_limits<u64>::max() && output == 123,
          "occ: exhausted revision cannot wrap");

    k::RecentWriteHistoryTracker<4> history;
    std::array<u64, 4> reads{}, writes{};
    k::BloomFilter256::Insert(reads, 1, 1);
    k::BloomFilter256::Insert(writes, 2, 1);
    history.RecordCommit(std::numeric_limits<u64>::max() - 1, writes);
    history.RecordCommit(std::numeric_limits<u64>::max(), writes);
    Check(!history.HasConflict(std::numeric_limits<u64>::max() - 2, std::numeric_limits<u64>::max(), reads),
          "occ: history traversal terminates at maximum revision");
    engine.BeginTransaction(invalid);
    invalid.read_entries_count = invalid.write_entries_count = std::numeric_limits<u16>::max();
    k::OCCTransactionEngine::RecordRead(invalid, 4, 1);
    k::OCCTransactionEngine::RecordWrite(invalid, 5, 1);
    Check(invalid.read_entries_count == std::numeric_limits<u16>::max() &&
          invalid.write_entries_count == std::numeric_limits<u16>::max() &&
          k::BloomFilter256::Contains(invalid.read_bloom, 4, 1), "occ: counters saturate while bloom retains reads");

    k::OCCTransactionEngine concurrent(100);
    concurrent.BeginTransaction(invalid);
    std::array<ErrorCode, 2> results{};
    std::thread first([&] { results[0] = concurrent.CommitTransaction(invalid); });
    std::thread second([&] { results[1] = concurrent.CommitTransaction(invalid); });
    first.join(); second.join();
    Check((results[0] == ErrorCode::SUCCESS) != (results[1] == ErrorCode::SUCCESS) &&
          concurrent.GetCurrentRevision() == 101 && concurrent.GetStats().total_commits.load() == 1,
          "occ: concurrent duplicate submissions adopt exactly once");
}

void TestSparseGeneration() {
    k::PagedSparseSet<u32, 2> table;
    const k::PersistentIdentity invalid{}, first{1}, second{2}, high{50000};
    Check(!table.Emplace(invalid, 10) && table.Size() == 0, "sparse: invalid identity is rejected");
    Check(table.Emplace(first, 10) && table.Emplace(second, 30) && table.Emplace(high, 70),
          "sparse: initial and paged entries inserted");
    Check(table.Remove(first) && !table.Contains(first) && !table.Remove(first),
          "sparse: explicit removal cleans identity cleanly");
    Check(*table.Get(second) == 30 && *table.Get(high) == 70,
          "sparse: remaining entries survive swap-and-pop");
    bool reachable = true;
    for (const auto id : table.Keys()) reachable &= table.Get(id) != nullptr;
    Check(reachable && table.Size() == table.Values().size(), "sparse: every dense entry is queryable");

    Check(table.Emplace(second, 31) && table.Size() == 2 && *table.Get(second) == 31,
          "sparse: existing identity update retains size");
}

void TestBranchLifecycle() {
    o::WorldBranchForkTree tree;
    k::WorldRuntime trunk(k::WorldAddress{1, 1});
    Check(trunk.CreateEntity(k::PersistentIdentity{1}).Succeeded(), "fork: trunk entity created");
    Check(tree.InitTrunk(trunk) == ErrorCode::SUCCESS, "fork: trunk initialized");
    Check(tree.ForkBranch(trunk, 2, 50) == ErrorCode::SUCCESS, "fork: branch forked from trunk");

    k::WorldCheckpoint cp2;
    Check(trunk.ExportCheckpointForBranch(k::WorldAddress{1, 2}, &cp2) == ErrorCode::SUCCESS, "fork: branch checkpoint exported");
    k::WorldRuntime branch(k::WorldAddress{1, 2});
    Check(branch.RestoreCheckpoint(cp2) == ErrorCode::SUCCESS, "fork: branch restored from trunk");
    Check(branch.AdvanceTime(20) == ErrorCode::SUCCESS && tree.SyncBranchHead(branch) == ErrorCode::SUCCESS,
          "fork: branch advances within budget");
    Check(branch.AdvanceTime(60) == ErrorCode::SUCCESS &&
          tree.SyncBranchHead(branch) == ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED &&
          tree.GetNode(k::WorldAddress{1, 2})->head_time == 20 &&
          tree.GetNode(k::WorldAddress{1, 2})->status == o::BranchStatus::BRANCH_FROZEN,
          "fork: budget overflow freezes without adopting excessive time");
    Check(tree.MarkBranchMerged(k::WorldAddress{1, 2}) && tree.ActiveBranchCount() == 1,
          "fork: first merge releases active count");
    Check(!tree.MarkBranchMerged(k::WorldAddress{1, 2}) && tree.ActiveBranchCount() == 1,
          "fork: repeated merge cannot decrement count");
    Check(tree.PruneBranch(k::WorldAddress{1, 2}) && tree.ActiveBranchCount() == 1,
          "fork: pruning merged metadata does not release count twice");

    o::WorldBranchForkTree nested;
    k::WorldRuntime r1(k::WorldAddress{2, 1});
    Check(nested.InitTrunk(r1) == ErrorCode::SUCCESS, "fork: nested trunk initialized");
    Check(nested.ForkBranch(r1, 2) == ErrorCode::SUCCESS, "fork: parent branch created");
    k::WorldCheckpoint cp22;
    Check(r1.ExportCheckpointForBranch(k::WorldAddress{2, 2}, &cp22) == ErrorCode::SUCCESS, "fork: child branch checkpoint exported");
    k::WorldRuntime r2(k::WorldAddress{2, 2});
    Check(r2.RestoreCheckpoint(cp22) == ErrorCode::SUCCESS, "fork: child restored from parent");
    Check(nested.ForkBranch(r2, 3) == ErrorCode::SUCCESS, "fork: child branch created");
    Check(!nested.PruneBranch(k::WorldAddress{2, 2}), "fork: live child prevents ancestor prune");
    Check(nested.PruneBranch(k::WorldAddress{2, 3}) && nested.PruneBranch(k::WorldAddress{2, 2}),
          "fork: leaf-first pruning releases ancestor safely");
    Check(nested.GetAncestorChain(k::WorldAddress{2, 99}).empty(), "fork: unused address has no ancestry");
}

x::EntityMigrationPayloadPOD Payload() {
    x::EntityMigrationPayloadPOD payload{};
    payload.class_revision_id = 123;
    payload.spatial_pos[0] = 1025.0f;
    return payload;
}

void TestHandoffBoundaries() {
    x::Sharding2PCHandoffEngine<4, 4> source(1), target(2);
    auto payload = Payload();
    x::TwoPhaseCommitPacketPOD prepare{}, ack{}, commit{};
    auto final_state = x::EntityAuthorityState::PREALLOCATED_READY;
    commit.phase_type = x::TwoPCPhase::PHASE_COMMIT;
    commit.transaction_id = 999;
    Check(!target.ReceiveCommit(commit, final_state) && final_state == x::EntityAuthorityState::PREALLOCATED_READY,
          "2pc: unprepared commit is rejected and output preserved");
    Check(source.InitiateHandoff(EntityHandle(1, 1), 55, 2, payload, 1000, 900, prepare),
          "2pc: valid source prepares");
    const auto protected_prepare = prepare;
    Check(target.ReceivePrepareRequest(prepare, payload, ack) && target.GetActiveTxCount() == 1,
          "2pc: target reserves prepare state");
    bool committed = false;
    Check(source.HandlePrepareAck(ack, commit, committed) && committed && source.GetActiveTxCount() == 1,
          "2pc: source retains commit decision for retransmission");
    Check(commit.wal_sequence_num == 900, "2pc: commit preserves prepared WAL identity");

    x::Sharding2PCHandoffEngine<4, 4> timeout_source(1);
    x::TwoPhaseCommitPacketPOD second{};
    Check(timeout_source.InitiateHandoff(EntityHandle(1, 1), 77, 2, payload, 1000, 1, prepare) &&
          timeout_source.InitiateHandoff(EntityHandle(2, 1), 78, 2, payload, 1000, 2, second),
          "2pc: two pending sources initialized");
    std::array<x::TwoPhaseCommitPacketPOD, 1> packets{};
    std::array<EntityHandle, 1> handles{};
    Check(timeout_source.TickTimeoutCheck(900, packets, handles) == 0 && timeout_source.GetActiveTxCount() == 2,
          "2pc: clock regression cannot abort transactions");
    Check(timeout_source.TickTimeoutCheck(1501, packets, {}) == 0 && timeout_source.GetActiveTxCount() == 2,
          "2pc: no handle capacity retains pending transactions");
    Check(timeout_source.TickTimeoutCheck(1501, packets, handles) == 1 && timeout_source.GetActiveTxCount() == 1,
          "2pc: short buffers deliver only one timeout without losing another");
    Check(timeout_source.TickTimeoutCheck(1501, packets, handles) == 1 && timeout_source.GetActiveTxCount() == 0,
          "2pc: retained timeout is delivered on next call");

    x::Sharding2PCHandoffEngine<4, 4> validation_target(2);
    const f32 position[3]{1020.0f, 0.0f, 0.0f};
    Check(validation_target.UpsertGhostProxy(55, 1, position, 1, 9), "2pc: validation ghost created");
    payload.local_delta_data[0] = 1;
    Check(!validation_target.ReceivePrepareRequest(protected_prepare, payload, ack) &&
          validation_target.FindGhostProxy(55) != nullptr && validation_target.GetActiveTxCount() == 0,
          "2pc: corrupted payload cannot remove ghost or reserve target");
    Check(validation_target.FindGhostProxy(0) == nullptr && !validation_target.RemoveGhostProxy(0) &&
          validation_target.GetGhostProxyCount() == 1,
          "2pc: empty ghost slots cannot be queried or removed");
}

void TestHandoffConfirmationAndIdentity() {
    using Engine = x::Sharding2PCHandoffEngine<4, 4>;
    Engine source(1), target(2);
    auto payload = Payload();
    payload.local_delta_data[0] = 42;
    x::TwoPhaseCommitPacketPOD prepare{}, ack{}, commit{}, retry{}, confirmation{};
    Check(source.InitiateHandoff(EntityHandle(1, 1), 55, 2, payload, 1000, 900, prepare) &&
          target.ReceivePrepareRequest(prepare, payload, ack), "2pc: confirmation flow prepares real payload");
    const auto saved_ack = ack;
    Check(target.ReceivePrepareRequest(prepare, payload, ack) && target.GetActiveTxCount() == 1 &&
          std::memcmp(&saved_ack, &ack, sizeof(ack)) == 0, "2pc: repeated prepare returns identical ACK once");
    const auto* stored_payload = target.GetIncomingPayload(1, prepare.transaction_id);
    Check(stored_payload && stored_payload->local_delta_data[0] == 42, "2pc: target retains independent prepared snapshot");
    payload.local_delta_data[0] = 99;
    auto altered_prepare = prepare;
    altered_prepare.spec26_header.checksum = Engine::ComputePacketChecksum(altered_prepare, &payload);
    Check(!target.ReceivePrepareRequest(altered_prepare, payload, retry) && stored_payload &&
          stored_payload->local_delta_data[0] == 42 && target.GetActiveTxCount() == 1,
          "2pc: changed payload cannot overwrite existing preparation");

    bool decided = false;
    Check(source.HandlePrepareAck(ack, commit, decided) && decided, "2pc: source makes irrevocable commit decision");
    for (u32 mutation = 0; mutation < 7; ++mutation) {
        auto bad_ack = ack;
        if (mutation == 0) ++bad_ack.entity_global_guid;
        if (mutation == 1) ++bad_ack.wal_sequence_num;
        if (mutation == 2) ++bad_ack.source_shard_id;
        if (mutation == 3) ++bad_ack.target_shard_id;
        if (mutation == 4) bad_ack.phase_type = x::TwoPCPhase::PHASE_ABORT;
        if (mutation == 5) bad_ack.status_code = static_cast<x::TwoPCStatusCode>(255);
        if (mutation == 6) bad_ack.status_code = x::TwoPCStatusCode::STATUS_ERR_SHARD_REJECT;
        bad_ack.spec26_header.checksum = Engine::ComputePacketChecksum(bad_ack);
        retry.entity_global_guid = 777;
        decided = false;
        Check(!source.HandlePrepareAck(bad_ack, retry, decided) && source.GetActiveTxCount() == 1 &&
              retry.entity_global_guid == 777 && !decided, "2pc: mismatched or late rejection ACK preserves commit decision");
    }
    std::array<x::TwoPhaseCommitPacketPOD, 2> timeouts{};
    std::array<EntityHandle, 2> handles{};
    Check(source.TickTimeoutCheck(999999, timeouts, handles) == 0 && source.GetActiveTxCount() == 1,
          "2pc: commit decision never times out into restored source authority");
    Check(source.RetransmitCommit(prepare.transaction_id, retry) && std::memcmp(&commit, &retry, sizeof(commit)) == 0,
          "2pc: lost commit is retransmitted byte-for-byte");
    auto state = x::EntityAuthorityState::PREALLOCATED_READY;
    Check(target.ReceiveCommit(retry, state, confirmation) && state == x::EntityAuthorityState::AUTHORITATIVE_ACTIVE &&
          target.GetActiveTxCount() == 0, "2pc: prepared target adopts and confirms commit");
    const auto saved_confirmation = confirmation;
    Check(target.ReceiveCommit(commit, state, confirmation) && target.GetActiveTxCount() == 0 &&
          std::memcmp(&confirmation, &saved_confirmation, sizeof(confirmation)) == 0,
          "2pc: duplicate commit reissues ACK without reactivation");
    auto bad_confirmation = confirmation;
    ++bad_confirmation.wal_sequence_num;
    bad_confirmation.spec26_header.checksum = Engine::ComputePacketChecksum(bad_confirmation);
    Check(!source.HandleCommitAck(bad_confirmation) && source.GetActiveTxCount() == 1,
          "2pc: mismatched confirmation cannot release source state");
    Check(source.HandleCommitAck(confirmation) && source.GetActiveTxCount() == 0,
          "2pc: target confirmation releases source state");
    Check(!source.HandleCommitAck(confirmation) && source.GetActiveTxCount() == 0,
          "2pc: duplicate confirmation cannot release state twice");
    retry.entity_global_guid = 888;
    Check(!source.RetransmitCommit(prepare.transaction_id, retry) && retry.entity_global_guid == 888,
          "2pc: closed transaction cannot resend and preserves output");

    Engine left(1), right(3), combined(2);
    payload = Payload();
    x::TwoPhaseCommitPacketPOD left_prepare{}, right_prepare{}, left_ack{}, right_ack{};
    Check(left.InitiateHandoff(EntityHandle(1, 1), 101, 2, payload, 0, 1, left_prepare) &&
          right.InitiateHandoff(EntityHandle(2, 1), 103, 2, payload, 0, 2, right_prepare) &&
          left_prepare.transaction_id == right_prepare.transaction_id &&
          combined.ReceivePrepareRequest(left_prepare, payload, left_ack) &&
          combined.ReceivePrepareRequest(right_prepare, payload, right_ack) && combined.GetActiveTxCount() == 2,
          "2pc: identical transaction numbers from different sources remain isolated");
    Check(left.HandlePrepareAck(left_ack, commit, decided) && right.HandlePrepareAck(right_ack, retry, decided),
          "2pc: both isolated sources decide independently");
    auto crossed = commit;
    crossed.source_shard_id = 3;
    crossed.spec26_header.checksum = Engine::ComputePacketChecksum(crossed);
    Check(!combined.ReceiveCommit(crossed, state, confirmation) && combined.GetActiveTxCount() == 2,
          "2pc: cross-source commit cannot adopt another entity");
    Check(combined.ReceiveCommit(commit, state, confirmation) && left.HandleCommitAck(confirmation) &&
          combined.ReceiveCommit(retry, state, confirmation) && right.HandleCommitAck(confirmation) &&
          combined.GetActiveTxCount() == 0, "2pc: isolated handoffs both close normally");
}

void TestHandoffAbortAndCapacity() {
    using Engine = x::Sharding2PCHandoffEngine<4, 4>;
    Engine source(1), target(2);
    const auto payload = Payload();
    x::TwoPhaseCommitPacketPOD prepare{}, ack{};
    Check(source.InitiateHandoff(EntityHandle(1, 1), 55, 2, payload, 1000, 900, prepare) &&
          target.ReceivePrepareRequest(prepare, payload, ack), "2pc: abort flow prepared");
    std::array<x::TwoPhaseCommitPacketPOD, 1> aborted{};
    std::array<EntityHandle, 1> handles{};
    Check(source.TickTimeoutCheck(1499, aborted, handles) == 0 && source.GetActiveTxCount() == 1,
          "2pc: source retains preparation until deadline");
    Check(source.TickTimeoutCheck(1500, aborted, handles) == 1 && target.ReceiveAbort(aborted[0]) &&
          target.GetActiveTxCount() == 0 && target.GetIncomingPayload(1, prepare.transaction_id) == nullptr,
          "2pc: exact deadline releases target reservation through abort");
    Check(target.ReceiveAbort(aborted[0]) && target.GetActiveTxCount() == 0,
          "2pc: duplicate abort has no count side effects");
    auto late_commit = aborted[0];
    late_commit.phase_type = x::TwoPCPhase::PHASE_COMMIT;
    late_commit.status_code = x::TwoPCStatusCode::STATUS_SUCCESS;
    late_commit.spec26_header.pdu_type = static_cast<u16>(worldloom::protocol::PduType::PDU_SHARD_HANDOFF_COMMIT);
    late_commit.spec26_header.checksum = Engine::ComputePacketChecksum(late_commit);
    auto state = x::EntityAuthorityState::PREALLOCATED_READY;
    Check(!target.ReceiveCommit(late_commit, state) && !target.ReceivePrepareRequest(prepare, payload, ack) &&
          state == x::EntityAuthorityState::PREALLOCATED_READY && target.GetActiveTxCount() == 0,
          "2pc: aborted transaction cannot be revived by late commit or prepare");

    Engine many_sources(1);
    x::Sharding2PCHandoffEngine<1, 1> bounded(2);
    x::TwoPhaseCommitPacketPOD first{}, second{}, commit{}, confirmation{};
    Check(many_sources.InitiateHandoff(EntityHandle(1, 1), 101, 2, payload, 0, 1, first) &&
          many_sources.InitiateHandoff(EntityHandle(2, 1), 102, 2, payload, 0, 2, second) &&
          bounded.ReceivePrepareRequest(first, payload, ack), "2pc: bounded target prepared one entity");
    Check(!bounded.ReceivePrepareRequest(second, payload, confirmation) &&
          confirmation.status_code == x::TwoPCStatusCode::STATUS_ERR_SHARD_REJECT && bounded.GetActiveTxCount() == 1,
          "2pc: target capacity failure preserves first reservation");
    bool decided = true;
    Check(many_sources.HandlePrepareAck(confirmation, commit, decided) && !decided && many_sources.GetActiveTxCount() == 1,
          "2pc: valid capacity rejection releases only rejected source");
    Check(many_sources.HandlePrepareAck(ack, commit, decided) && bounded.ReceiveCommit(commit, state, confirmation) &&
          many_sources.HandleCommitAck(confirmation), "2pc: bounded target commits original entity");
    Check(!bounded.ReceivePrepareRequest(second, payload, ack) && bounded.GetActiveTxCount() == 0 &&
          bounded.GetIncomingPayload(1, first.transaction_id) != nullptr,
          "2pc: retained completion capacity fails explicitly without evicting ownership");
    Check(bounded.ReceiveCommit(commit, state, confirmation), "2pc: capacity pressure preserves duplicate commit confirmation");
}

void TestHandoffMalformedInputs() {
    using Engine = x::Sharding2PCHandoffEngine<4, 4>;
    Engine source(1), target(2);
    const auto payload = Payload();
    x::TwoPhaseCommitPacketPOD prepare{}, ack{};
    Check(source.InitiateHandoff(EntityHandle(1, 1), 55, 2, payload, 1000, 900, prepare),
          "2pc: malformed-input fixture has a real valid frame");
    const f32 position[3]{1020.0f, 0.0f, 0.0f};
    Check(target.UpsertGhostProxy(55, 1, position, 10, 9), "2pc: malformed-input fixture retains ghost");
    for (u32 mutation = 0; mutation < 10; ++mutation) {
        auto bad_prepare = prepare;
        if (mutation == 0) bad_prepare.spec26_header.magic = 0;
        if (mutation == 1) ++bad_prepare.spec26_header.version;
        if (mutation == 2) ++bad_prepare.spec26_header.sequence_id;
        if (mutation == 3) ++bad_prepare.spec26_header.payload_len;
        if (mutation == 4) ++bad_prepare.payload_len;
        if (mutation == 5) bad_prepare.phase_type = x::TwoPCPhase::PHASE_COMMIT;
        if (mutation == 6) bad_prepare.target_shard_id = 3;
        if (mutation == 7) bad_prepare.entity_global_guid = 0;
        if (mutation == 8) bad_prepare.reserved_padding[0] = 1;
        if (mutation != 9) bad_prepare.spec26_header.checksum = Engine::ComputePacketChecksum(bad_prepare, &payload);
        else bad_prepare.spec26_header.checksum ^= 1;
        Check(!target.ReceivePrepareRequest(bad_prepare, payload, ack) && target.GetActiveTxCount() == 0 &&
              target.FindGhostProxy(55) != nullptr, "2pc: malformed frame cannot mutate reservation or ghost");
    }
    auto bad_payload = payload;
    bad_payload.linear_vel[1] = std::numeric_limits<f32>::quiet_NaN();
    auto bad_prepare = prepare;
    bad_prepare.spec26_header.checksum = Engine::ComputePacketChecksum(bad_prepare, &bad_payload);
    Check(!target.ReceivePrepareRequest(bad_prepare, bad_payload, ack) &&
          ack.status_code == x::TwoPCStatusCode::STATUS_ERR_SCHEMA_FAIL && target.FindGhostProxy(55) != nullptr,
          "2pc: finite-value validation rejects checksum-valid NaN without side effects");
    Check(!source.InitiateHandoff(EntityHandle(2, 1), 56, 2, bad_payload, 1000, 1, ack),
          "2pc: malformed payload cannot start source migration");
    ack.entity_global_guid = 777;
    Check(!source.InitiateHandoff(EntityHandle(1, 1), 55, 2, payload, 1000, 1, ack) &&
          source.GetActiveTxCount() == 1 && ack.entity_global_guid == 777,
          "2pc: repeated source identity is rejected without changing output");
    Check(!source.InitiateHandoff(EntityHandle::Null(), 56, 2, payload, 1000, 1, ack) &&
          !source.InitiateHandoff(EntityHandle(2, 1), 0, 2, payload, 1000, 1, ack) &&
          !source.InitiateHandoff(EntityHandle(2, 1), 56, 1, payload, 1000, 1, ack),
          "2pc: invalid handle, GUID and self-target are rejected");
    Check(!target.UpsertGhostProxy(0, 1, position, 1, 1) &&
          !target.UpsertGhostProxy(56, 1, nullptr, 1, 1) &&
          !target.UpsertGhostProxy(55, 1, position, 9, 9) && target.GetGhostProxyCount() == 1,
          "2pc: invalid or stale ghost updates preserve current proxy");
    Engine highest(std::numeric_limits<u16>::max()), lowest(0);
    u16 neighbor = 999;
    Check(!highest.HasCrossedBorder(1025.0f, neighbor) && !highest.IsInGhostMargin(1020.0f, neighbor) &&
          !lowest.IsInGhostMargin(0.0f, neighbor) && neighbor == 999,
          "2pc: linear shard boundaries cannot wrap into another identity");
}
} // namespace

int main(int argc, char** argv) {
    const std::string_view suite = argc > 1 ? argv[1] : "all";
    if (suite == "all" || suite == "occ") TestOCCLifecycle();
    if (suite == "all" || suite == "sparse") TestSparseGeneration();
    if (suite == "all" || suite == "fork") TestBranchLifecycle();
    if (suite == "all" || suite == "2pc") {
        TestHandoffBoundaries();
        TestHandoffConfirmationAndIdentity();
        TestHandoffAbortAndCapacity();
        TestHandoffMalformedInputs();
    }
    if (!checks) return 2;
    std::cout << "checks=" << checks << " failures=" << failures << '\n';
    return failures ? 1 : 0;
}
