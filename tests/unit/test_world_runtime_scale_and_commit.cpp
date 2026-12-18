#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/occ_transaction.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::kernel;

namespace {

constexpr u32 kResourceField = 1;
constexpr u32 kFlagField = 2;
constexpr u32 kAuxField = 3;

constexpr RuleId kScopedTransferRule = 101;
constexpr RuleId kCommitSpecRule = 102;
constexpr RuleId kLongReservationRule = 103;
constexpr RuleId kPostconditionRule = 104;

i64 AsInt(const std::optional<PropertyValue>& value) {
    assert(value.has_value());
    assert(value->Kind() == PropertyValueKind::SIGNED_INTEGER);
    return std::get<i64>(value->StorageValue());
}

void TestScaleAndScopedEvaluation() {
    std::cout << "[M2.state 1] 50,000 实体 / 1,000 分区与局部作用域推进..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 2001, .branch_id = 1}, 1, 0, 1, 1);

    constexpr u64 kPartitionCount = 1000;
    constexpr u64 kEntityCount = 50000;
    for (u64 i = 0; i < kEntityCount; ++i) {
        const PersistentIdentity id{i + 1};
        const PartitionId pid = (i % kPartitionCount) + 1;
        const EntityReceipt created = runtime.CreateEntityInPartition(
            pid,
            id,
            {
                {kResourceField, PropertyValue(i64{100})},
                {kFlagField, PropertyValue(i64{0})}
            }
        );
        assert(created.Succeeded());
    }

    assert(runtime.PartitionCount() == kPartitionCount);
    assert(runtime.HasPartition(1));
    assert(runtime.HasPartition(1000));
    assert(!runtime.HasPartition(1001));
    assert(runtime.PartitionEntityCount(1) == 50);
    assert(runtime.PartitionEntityCount(1000) == 50);
    assert(runtime.GetRevision() == kEntityCount);
    assert(runtime.PartitionOf(PersistentIdentity{1}) == 1);
    assert(runtime.PartitionOf(PersistentIdentity{1001}) == 1);
    assert(runtime.PartitionOf(PersistentIdentity{1000}) == 1000);

    RuleDefinition scoped_rule;
    scoped_rule.snapshot_scope = ActionSnapshotScope::ACCESSED_PARTITIONS;
    scoped_rule.evaluator = [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        const auto actor_res = snapshot.ReadField(snapshot.request.actor, kResourceField);
        if (!actor_res.has_value() || std::get<i64>(actor_res->StorageValue()) < 1 ||
            !snapshot.HasEntity(snapshot.request.target)) {
            evaluation.state = ActionState::REJECTED;
            return evaluation;
        }
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kResourceField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(i64{-1})
        });
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.target,
            .field_id = kResourceField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(i64{1})
        });
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.target,
            .field_id = kFlagField,
            .operation = MutationOp::SET,
            .value = PropertyValue(i64{1})
        });
        return evaluation;
    };
    assert(runtime.RegisterRuleSet(kScopedTransferRule, std::move(scoped_rule)) == ErrorCode::SUCCESS);

    const WorldRuntimeMetrics before_actions = runtime.GetRuntimeMetrics();
    assert(before_actions.full_world_copies == 0);
    assert(before_actions.full_checkpoint_checks == 0);

    constexpr u64 kScopedActionCount = 500;
    for (u64 i = 0; i < kScopedActionCount; ++i) {
        const PersistentIdentity actor{2 * i + 1};
        const PersistentIdentity target{2 * i + 2};
        const ActionReceipt receipt = runtime.SubmitScopedAction(
            ActionRequest{
                .address = runtime.GetAddress(),
                .actor = actor,
                .target = target,
                .rule_id = kScopedTransferRule,
                .request_id = 100000 + i,
                .at_time = i + 1
            },
            ActionScope{}
        );
        assert(receipt.Succeeded());
        assert(receipt.state == ActionState::COMPLETED);
        assert(receipt.effects_applied);
    }

    const WorldRuntimeMetrics after_actions = runtime.GetRuntimeMetrics();
    assert(after_actions.full_world_copies == 0);
    assert(after_actions.full_checkpoint_checks == 0);
    assert(after_actions.entities_copied_for_snapshots == 1000);
    assert(after_actions.incremental_commits - before_actions.incremental_commits == kScopedActionCount);
    assert(AsInt(runtime.ReadField(PersistentIdentity{1}, kResourceField)) == 99);
    assert(AsInt(runtime.ReadField(PersistentIdentity{2}, kResourceField)) == 101);
    assert(AsInt(runtime.ReadField(PersistentIdentity{2}, kFlagField)) == 1);

    // 验证 scoped partition 读取与事务批量推进
    const WorldRuntimeMetrics before_tx = runtime.GetRuntimeMetrics();
    constexpr u64 kTxCount = 100;
    for (u64 i = 0; i < kTxCount; ++i) {
        const PersistentIdentity id{2000 + i};
        WorldTransaction tx = runtime.BeginTransaction();
        const auto cur = runtime.ReadFieldInTx(tx, id, kResourceField);
        assert(cur.has_value());
        assert(runtime.AddFieldInTx(tx, id, kResourceField, PropertyValue(i64{5})) == ErrorCode::SUCCESS);
        assert(runtime.CommitTransaction(tx) == ErrorCode::SUCCESS);
    }
    const WorldRuntimeMetrics after_tx = runtime.GetRuntimeMetrics();
    assert(after_tx.full_world_copies == 0);
    assert(after_tx.full_checkpoint_checks == 0);
    assert(after_tx.occ_commits - before_tx.occ_commits == kTxCount);
    assert(AsInt(runtime.ReadField(PersistentIdentity{2000}, kResourceField)) == 105);

    std::cout << "  -> 50k 实体/1k 分区推进零全量世界复制与零全量检查点扫描。" << std::endl;
}

void TestPartitionBatchPublication() {
    WorldRuntime runtime(WorldAddress{2012, 1});
    auto create = runtime.BeginTransaction();
    for (u64 id : {1u, 2u, 3u, 63u, 64u, 128u, 4095u, 4096u, 8192u}) {
        assert(runtime.CreateEntityInTx(create, 7, {id}, {{kResourceField, PropertyValue(i64{10})}})
            == ErrorCode::SUCCESS);
    }
    assert(runtime.CommitTransaction(create) == ErrorCode::SUCCESS);
    const auto before = runtime.PartitionSnapshot(7);
    assert(before && before->entity_count == 9 && before->version == 9);

    auto tx = runtime.BeginTransaction();
    assert(runtime.CreateEntityInTx(tx, 7, {65}, {{kResourceField, PropertyValue(i64{20})}}) == ErrorCode::SUCCESS);
    for (u64 id : {4096u, 4095u, 64u, 63u, 2u, 1u, 1u})
        assert(runtime.AddFieldInTx(tx, {id}, kResourceField, PropertyValue(i64{1})) == ErrorCode::SUCCESS);
    assert(runtime.CommitTransaction(tx) == ErrorCode::SUCCESS);
    const auto after = runtime.PartitionSnapshot(7);
    assert(after->version == before->version + 7 && after->revision == runtime.GetRevision());
    assert(after->entity_count == 10 && !before->FindEntity({65}));
    assert(after->groups.at(2) == before->groups.at(2));
    assert(after->groups.at(0)->pages.at(2) == before->groups.at(0)->pages.at(2));
    assert(AsInt(before->ReadField({1}, kResourceField)) == 10);
    assert(AsInt(after->ReadField({1}, kResourceField)) == 12);
    assert(AsInt(after->ReadField({3}, kResourceField)) == 10);
    assert(AsInt(after->ReadField({65}, kResourceField)) == 20);

    assert(runtime.RegisterRule(43, [](const ActionSnapshot&) {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        for (u64 id : {2u, 63u, 64u, 4095u, 4096u})
            result.mutations.push_back({{id}, kResourceField, MutationOp::ADD, PropertyValue(i64{5})});
        return result;
    }) == ErrorCode::SUCCESS);
    assert(runtime.SubmitAction({.address = runtime.GetAddress(), .actor = {1}, .rule_id = 43}).Succeeded());
    const auto published = runtime.PartitionSnapshot(7);
    assert(published->version == after->version + 5 && published->revision == runtime.GetRevision());
    assert(published->entity_count == after->entity_count && published->groups.at(2) == after->groups.at(2));
    for (u64 id : {2u, 63u, 64u, 4095u, 4096u}) {
        assert(AsInt(after->ReadField({id}, kResourceField)) == 11);
        assert(AsInt(published->ReadField({id}, kResourceField)) == 16);
    }
    const auto current = runtime.Snapshot();
    for (const auto& [id, entity] : current.entities) {
        const auto* row = published->FindEntity(id);
        assert(row && *row == entity);
    }
}

void TestPartitionCowSharingAndLazyRestoreSync() {
    std::cout << "[M2.state 2] 分区 COW 不可变结构共享与 Restore 后延迟重建..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 2002, .branch_id = 1}, 1, 0, 1, 1);
    for (u64 i = 0; i < 1200; ++i) {
        const PartitionId pid = (i % 4) + 1;
        assert(runtime.CreateEntityInPartition(
            pid,
            PersistentIdentity{i + 1},
            {{kResourceField, PropertyValue(i64{50})}}
        ).Succeeded());
    }

    // 分区 1 内包含实体 1 (page 0) 和实体 1001 (page 15 = 1000 >> 6)
    assert(runtime.PartitionOf(PersistentIdentity{1}) == 1);
    assert(runtime.PartitionOf(PersistentIdentity{1001}) == 1);
    assert(runtime.PartitionOf(PersistentIdentity{2}) == 2);

    const WorldCheckpoint baseline_checkpoint = runtime.ExportCheckpoint();

    const WorldPartitionChunk p1_before = runtime.PartitionSnapshot(1);
    const WorldPartitionChunk p2_before = runtime.PartitionSnapshot(2);
    assert(p1_before && p2_before);

    const std::array<PartitionId, 2> target_partitions{1, 2};
    const PartitionedWorldSnapshot multi_before = runtime.PartitionedSnapshot(target_partitions);
    assert(multi_before.HasPartition(1) && multi_before.HasPartition(2));
    assert(multi_before.PartitionCount() == 2);
    assert(multi_before.EntityCount() == p1_before->entity_count + p2_before->entity_count);
    assert(multi_before.FindEntity(1, PersistentIdentity{1}) != nullptr);
    assert(multi_before.FindEntity(PersistentIdentity{2}) != nullptr);
    assert(AsInt(multi_before.ReadField(PersistentIdentity{1}, kResourceField)) == 50);

    WorldTransaction tx = runtime.BeginTransaction();
    assert(runtime.SetFieldInTx(tx, PersistentIdentity{1}, kResourceField, PropertyValue(i64{88})) == ErrorCode::SUCCESS);
    assert(runtime.CommitTransaction(tx) == ErrorCode::SUCCESS);

    const WorldPartitionChunk p1_after = runtime.PartitionSnapshot(1);
    const WorldPartitionChunk p2_after = runtime.PartitionSnapshot(2);
    assert(p1_after.get() != p1_before.get());
    assert(p1_after->version == p1_before->version + 1);
    assert(p2_after.get() == p2_before.get()); // 未修改分区共享同一不可变块
    assert(AsInt(p1_before->ReadField(PersistentIdentity{1}, kResourceField)) == 50);
    assert(AsInt(p1_after->ReadField(PersistentIdentity{1}, kResourceField)) == 88);

    // 同一分区内未修改页面也结构共享
    const u64 unmodified_page_idx = PersistentIdentity{1001}.value >> kPartitionPageShift;
    const u64 unmodified_group_idx = unmodified_page_idx >> kPartitionGroupShift;
    assert(p1_before->groups.at(unmodified_group_idx)->pages.at(unmodified_page_idx).get() ==
           p1_after->groups.at(unmodified_group_idx)->pages.at(unmodified_page_idx).get());

    // 在新分区创建实体，随后 RestoreCheckpoint 到基线并验证分区索引懒同步
    assert(runtime.CreateEntityInPartition(
        77,
        PersistentIdentity{9999},
        {{kResourceField, PropertyValue(i64{1})}}
    ).Succeeded());
    assert(runtime.HasPartition(77));
    assert(runtime.PartitionCount() == 5);

    std::string err;
    assert(runtime.RestoreCheckpoint(baseline_checkpoint, &err) == ErrorCode::SUCCESS);
    assert(runtime.PartitionCount() == 4);
    assert(!runtime.HasPartition(77));
    assert(runtime.PartitionOf(PersistentIdentity{9999}) == 0);
    const PartitionedWorldSnapshot restored_multi = runtime.PartitionedSnapshot(target_partitions);
    assert(AsInt(restored_multi.ReadField(PersistentIdentity{1}, kResourceField)) == 50);

    std::cout << "  -> COW 块指针共享、旧快照隔离及恢复后延迟同步全部符合预期。" << std::endl;
}

void TestGenerationalDynamicObjects() {
    std::cout << "[M2.state 3] 代际句柄动态对象与悬空代际拦截..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 2003, .branch_id = 1});
    assert(!runtime.DynamicPartitionSnapshot(42));

    const DynamicObjectReceipt first = runtime.SpawnDynamicObject(
        42,
        {{kResourceField, PropertyValue(i64{7})}, {kFlagField, PropertyValue(i64{1})}}
    );
    assert(first.Succeeded());
    assert(first.partition_id == 42);
    assert(runtime.HasDynamicObject(first.handle));

    EntityState fetched;
    PartitionId fetched_pid = 0;
    assert(runtime.GetDynamicObject(first.handle, &fetched, &fetched_pid) == ErrorCode::SUCCESS);
    assert(fetched_pid == 42);
    assert(fetched.identity == first.identity);
    assert(AsInt(runtime.ReadDynamicField(first.handle, kResourceField)) == 7);

    const WorldPartitionChunk dyn_chunk = runtime.DynamicPartitionSnapshot(42);
    assert(dyn_chunk && dyn_chunk->HasEntity(first.identity));
    const std::array<PartitionId, 1> dyn_pids{42};
    const PartitionedWorldSnapshot dyn_multi = runtime.DynamicPartitionedSnapshot(dyn_pids);
    assert(dyn_multi.HasEntity(first.identity));

    WorldRuntimeMetrics m = runtime.GetRuntimeMetrics();
    assert(m.dynamic_objects_spawned == 1);
    assert(m.dynamic_objects_alive == 1);
    assert(m.dynamic_objects_despawned == 0);

    assert(runtime.UpdateDynamicObject(
        first.handle,
        {{first.identity, kResourceField, MutationOp::ADD, PropertyValue(i64{5})}}
    ) == ErrorCode::SUCCESS);
    assert(AsInt(runtime.ReadDynamicField(first.handle, kResourceField)) == 12);

    assert(runtime.DespawnDynamicObject(first.handle) == ErrorCode::SUCCESS);
    assert(!runtime.HasDynamicObject(first.handle));
    assert(runtime.GetDynamicObject(first.handle, &fetched) == ErrorCode::ERR_HANDLE_GENERATION_MISMATCH);
    assert(runtime.UpdateDynamicObject(
        first.handle,
        {{first.identity, kResourceField, MutationOp::SET, PropertyValue(i64{1})}}
    ) == ErrorCode::ERR_HANDLE_GENERATION_MISMATCH);
    assert(runtime.DespawnDynamicObject(first.handle) == ErrorCode::ERR_HANDLE_GENERATION_MISMATCH);
    assert(!runtime.ReadDynamicField(first.handle, kResourceField).has_value());

    const WorldPartitionChunk after_despawn_chunk = runtime.DynamicPartitionSnapshot(42);
    assert(!after_despawn_chunk || !after_despawn_chunk->HasEntity(first.identity));

    m = runtime.GetRuntimeMetrics();
    assert(m.dynamic_objects_despawned == 1);
    assert(m.dynamic_objects_alive == 0);

    // 复用槽位后，代际自增，旧句柄依然被拒绝
    const DynamicObjectReceipt reused = runtime.SpawnDynamicObject(
        42,
        {{kResourceField, PropertyValue(i64{99})}}
    );
    assert(reused.Succeeded());
    assert(reused.handle.index == first.handle.index);
    assert(reused.handle.generation != first.handle.generation);
    assert(runtime.HasDynamicObject(reused.handle));
    assert(!runtime.HasDynamicObject(first.handle));
    assert(runtime.GetDynamicObject(first.handle, &fetched) == ErrorCode::ERR_HANDLE_GENERATION_MISMATCH);
    assert(AsInt(runtime.ReadDynamicField(reused.handle, kResourceField)) == 99);

    std::cout << "  -> 动态对象生成/更新/销毁/槽位复用与代际 UAF 拦截通过。" << std::endl;
}

void TestOCCWindowBoundaryAndTransactionContention() {
    std::cout << "[M2.state 4] OCC 滑窗边界 (64 vs 65) 与 WorldTransaction 冲突检测..." << std::endl;

    OCCTransactionEngine engine(100);

    // 精确窗口边界 64：不交集写入仍可验证提交
    TransactionContext tx_64{};
    engine.BeginTransaction(tx_64);
    OCCTransactionEngine::RecordRead(tx_64, 1, 1);
    OCCTransactionEngine::RecordWrite(tx_64, 1, 1);
    u32 disjoint_entity = 9000;
    while (true) {
        TransactionContext probe{};
        OCCTransactionEngine::RecordWrite(probe, disjoint_entity, 99);
        if (!BloomFilter256::Intersects(tx_64.read_bloom, probe.write_bloom)) break;
        ++disjoint_entity;
    }
    for (u32 i = 0; i < 64; ++i) {
        TransactionContext other{};
        engine.BeginTransaction(other);
        OCCTransactionEngine::RecordWrite(other, disjoint_entity, 99);
        assert(engine.CommitTransaction(other) == ErrorCode::SUCCESS);
    }
    assert(engine.GetCurrentRevision() == 164);
    assert(engine.ValidateTransaction(tx_64) == ErrorCode::SUCCESS);
    assert(engine.CommitTransaction(tx_64) == ErrorCode::SUCCESS);
    assert(engine.GetCurrentRevision() == 165);

    // 超过窗口 65：悲观冲突中止
    TransactionContext tx_65{};
    engine.BeginTransaction(tx_65);
    OCCTransactionEngine::RecordRead(tx_65, 2, 1);
    OCCTransactionEngine::RecordWrite(tx_65, 2, 1);
    for (u32 i = 0; i < 65; ++i) {
        TransactionContext other{};
        engine.BeginTransaction(other);
        OCCTransactionEngine::RecordWrite(other, disjoint_entity, 99);
        assert(engine.CommitTransaction(other) == ErrorCode::SUCCESS);
    }
    assert(engine.GetCurrentRevision() == 230);
    assert(engine.ValidateTransaction(tx_65) == ErrorCode::ERR_OCC_CONFLICT);
    assert(engine.CommitTransaction(tx_65) == ErrorCode::ERR_OCC_CONFLICT);
    assert(tx_65.state == TransactionState::TX_STATE_ABORTED);

    // 未来 base revision 校验失败
    TransactionContext tx_future{};
    engine.BeginTransaction(tx_future);
    tx_future.base_world_revision = engine.GetCurrentRevision() + 1;
    OCCTransactionEngine::RecordRead(tx_future, 3, 1);
    assert(engine.ValidateTransaction(tx_future) == ErrorCode::ERR_OCC_VALIDATION_FAILED);
    assert(engine.CommitTransaction(tx_future) == ErrorCode::ERR_OCC_VALIDATION_FAILED);

    // 空读集（盲写）即使落后 > 64 仍直接成功
    TransactionContext tx_blind{};
    engine.BeginTransaction(tx_blind);
    OCCTransactionEngine::RecordWrite(tx_blind, 55, 1);
    for (u32 i = 0; i < 70; ++i) {
        TransactionContext other{};
        engine.BeginTransaction(other);
        OCCTransactionEngine::RecordWrite(other, 20000 + i, 1);
        assert(engine.CommitTransaction(other) == ErrorCode::SUCCESS);
    }
    assert(engine.ValidateTransaction(tx_blind) == ErrorCode::SUCCESS);
    assert(engine.CommitTransaction(tx_blind) == ErrorCode::SUCCESS);

    // WorldTransaction: 写冲突、分区版本冲突、partition_id == 0 建实体与条件校验
    WorldRuntime runtime(WorldAddress{.world_id = 2004, .branch_id = 1});
    assert(runtime.CreateEntityInPartition(1, PersistentIdentity{10}, {{kResourceField, PropertyValue(i64{20})}}).Succeeded());
    assert(runtime.CreateEntityInPartition(1, PersistentIdentity{11}, {{kFlagField, PropertyValue(i64{0})}}).Succeeded());
    assert(runtime.CreateEntityInPartition(2, PersistentIdentity{20}, {
        {kResourceField, PropertyValue(i64{20})},
        {kFlagField, PropertyValue(i64{0})}
    }).Succeeded());

    WorldTransaction tx_part = runtime.BeginTransaction();
    assert(runtime.ReadPartitionInTx(tx_part, 1) != nullptr);
    assert(runtime.SetFieldInTx(tx_part, PersistentIdentity{11}, kFlagField, PropertyValue(i64{7})) == ErrorCode::SUCCESS);

    WorldTransaction tx_other = runtime.BeginTransaction();
    assert(runtime.SetFieldInTx(tx_other, PersistentIdentity{10}, kFlagField, PropertyValue(i64{5})) == ErrorCode::SUCCESS);
    assert(runtime.CommitTransaction(tx_other) == ErrorCode::SUCCESS);

    // 同一分区版本号变化，触发分区版本精确校验冲突
    assert(runtime.CommitTransaction(tx_part) == ErrorCode::ERR_OCC_CONFLICT);
    assert(AsInt(runtime.ReadField(PersistentIdentity{11}, kFlagField)) == 0);

    // partition_id == 0 解析为 DefaultPartitionFor
    WorldTransaction tx_create = runtime.BeginTransaction();
    const PersistentIdentity dyn_id{129};
    assert(runtime.CreateEntityInTx(tx_create, 0, dyn_id, {{kResourceField, PropertyValue(i64{11})}}) == ErrorCode::SUCCESS);
    assert(runtime.CommitTransaction(tx_create) == ErrorCode::SUCCESS);
    assert(runtime.PartitionOf(dyn_id) == WorldRuntime::DefaultPartitionFor(dyn_id));
    assert(AsInt(runtime.ReadField(dyn_id, kResourceField)) == 11);

    // RequireFieldEqualsInTx / RequireFieldAtLeastInTx 提交期校验失败整体回滚
    {
        WorldTransaction tx_eq = runtime.BeginTransaction();
        assert(runtime.SetFieldInTx(tx_eq, PersistentIdentity{20}, kFlagField, PropertyValue(i64{9})) == ErrorCode::SUCCESS);
        assert(runtime.RequireFieldEqualsInTx(tx_eq, PersistentIdentity{20}, kResourceField, PropertyValue(i64{999})) == ErrorCode::SUCCESS);
        assert(runtime.CommitTransaction(tx_eq) == ErrorCode::ERR_OCC_CONFLICT);
        assert(AsInt(runtime.ReadField(PersistentIdentity{20}, kFlagField)) == 0);

        WorldTransaction tx_min = runtime.BeginTransaction();
        assert(runtime.SetFieldInTx(tx_min, PersistentIdentity{20}, kFlagField, PropertyValue(i64{9})) == ErrorCode::SUCCESS);
        assert(runtime.RequireFieldAtLeastInTx(tx_min, PersistentIdentity{20}, kResourceField, PropertyValue(i64{25})) == ErrorCode::SUCCESS);
        assert(runtime.CommitTransaction(tx_min) == ErrorCode::ERR_OCC_CONFLICT);
        assert(AsInt(runtime.ReadField(PersistentIdentity{20}, kFlagField)) == 0);
    }

    std::cout << "  -> OCC 滑窗边界与分区/条件事务检验全部通过。" << std::endl;
}

void TestCommitSpecifications_EX_COMMIT_01_02_03() {
    std::cout << "[M2.state 5] EX-COMMIT-01..03 原子事务、共享资源竞争与长行动完整周期..." << std::endl;

    // EX-COMMIT-01: 多字段原子失败与成功
    {
        WorldRuntime rt(WorldAddress{.world_id = 2005, .branch_id = 1});
        assert(rt.CreateEntity(PersistentIdentity{1}, {
            {kResourceField, PropertyValue(i64{10})},
            {kFlagField, PropertyValue(i64{0})},
            {kAuxField, PropertyValue(i64{1})}
        }).Succeeded());

        assert(rt.RegisterRule(kCommitSpecRule, [](const ActionSnapshot& snapshot) {
            ActionEvaluation eval;
            eval.state = ActionState::COMPLETED;
            eval.mutations.push_back({snapshot.request.actor, kResourceField, MutationOp::SET, PropertyValue(i64{99})});
            eval.mutations.push_back({snapshot.request.actor, kFlagField, MutationOp::SET, PropertyValue(i64{99})});
            if (snapshot.request.parameters == "fail") {
                eval.mutations.push_back({PersistentIdentity{999999}, kAuxField, MutationOp::SET, PropertyValue(i64{1})});
            } else {
                eval.mutations.push_back({snapshot.request.actor, kAuxField, MutationOp::SET, PropertyValue(i64{2})});
            }
            return eval;
        }) == ErrorCode::SUCCESS);

        const Revision r0 = rt.GetRevision();
        const ActionReceipt failed = rt.SubmitAction(ActionRequest{
            .address = rt.GetAddress(),
            .actor = PersistentIdentity{1},
            .rule_id = kCommitSpecRule,
            .request_id = 3001,
            .parameters = "fail"
        });
        assert(failed.error_code == ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND);
        assert(rt.GetRevision() == r0);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kResourceField)) == 10);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kFlagField)) == 0);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kAuxField)) == 1);

        const ActionReceipt committed = rt.SubmitAction(ActionRequest{
            .address = rt.GetAddress(),
            .actor = PersistentIdentity{1},
            .rule_id = kCommitSpecRule,
            .request_id = 3002,
            .parameters = "ok"
        });
        assert(committed.Succeeded());
        assert(rt.GetRevision() == r0 + 1);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kResourceField)) == 99);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kFlagField)) == 99);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kAuxField)) == 2);
    }

    // EX-COMMIT-02: 共享资源 5，两次各消耗 3 并发/顺序竞争，仅留余 2 不得透支
    {
        WorldRuntime rt(WorldAddress{.world_id = 2006, .branch_id = 1});
        assert(rt.CreateEntity(PersistentIdentity{1}, {{kResourceField, PropertyValue(i64{5})}}).Succeeded());

        WorldTransaction t1 = rt.BeginTransaction();
        WorldTransaction t2 = rt.BeginTransaction();
        assert(rt.RequireFieldAtLeastInTx(t1, PersistentIdentity{1}, kResourceField, PropertyValue(i64{3})) == ErrorCode::SUCCESS);
        assert(rt.AddFieldInTx(t1, PersistentIdentity{1}, kResourceField, PropertyValue(i64{-3})) == ErrorCode::SUCCESS);
        assert(rt.RequireFieldAtLeastInTx(t2, PersistentIdentity{1}, kResourceField, PropertyValue(i64{3})) == ErrorCode::SUCCESS);
        assert(rt.AddFieldInTx(t2, PersistentIdentity{1}, kResourceField, PropertyValue(i64{-3})) == ErrorCode::SUCCESS);

        assert(rt.CommitTransaction(t1) == ErrorCode::SUCCESS);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kResourceField)) == 2);
        assert(rt.CommitTransaction(t2) == ErrorCode::ERR_OCC_CONFLICT);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kResourceField)) == 2);

        WorldTransaction t3 = rt.BeginTransaction();
        assert(rt.RequireFieldAtLeastInTx(t3, PersistentIdentity{1}, kResourceField, PropertyValue(i64{3})) == ErrorCode::SUCCESS);
        assert(rt.AddFieldInTx(t3, PersistentIdentity{1}, kResourceField, PropertyValue(i64{-3})) == ErrorCode::SUCCESS);
        assert(rt.CommitTransaction(t3) == ErrorCode::ERR_OCC_CONFLICT);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kResourceField)) == 2);
    }

    // EX-COMMIT-03: 长行动 PREPARED/RUNNING/WAITING、取消与过期预约释放、请求幂等、后置条件回滚
    {
        WorldRuntime rt(WorldAddress{.world_id = 2007, .branch_id = 1});
        assert(rt.CreateEntity(PersistentIdentity{1}, {
            {kResourceField, PropertyValue(i64{10})},
            {kFlagField, PropertyValue(i64{0})}
        }).Succeeded());

        RuleDefinition long_rule;
        long_rule.snapshot_scope = ActionSnapshotScope::ACCESSED_PARTITIONS;
        long_rule.evaluator = [](const ActionSnapshot& snapshot) {
            ActionEvaluation eval;
            eval.state = snapshot.request.requested_state;
            if (eval.state == ActionState::PREPARED) {
                eval.reservation_mutations.push_back({
                    snapshot.request.actor, kResourceField, MutationOp::ADD, PropertyValue(i64{-3})
                });
            } else if (eval.state == ActionState::COMPLETED && snapshot.request.parameters == "bad_post") {
                eval.mutations.push_back({
                    snapshot.request.actor, kFlagField, MutationOp::SET, PropertyValue(i64{99})
                });
            }
            return eval;
        };
        long_rule.postconditions.push_back([](const ActionSnapshot&, const WorldCheckpoint& candidate, std::string* reason) {
            const auto it = candidate.entities.find(PersistentIdentity{1});
            if (it != candidate.entities.end()) {
                const auto fit = it->second.fields.find(kFlagField);
                if (fit != it->second.fields.end() && std::get<i64>(fit->second.StorageValue()) == 99) {
                    if (reason != nullptr) *reason = "postcondition rejected flag=99";
                    return ErrorCode::ERR_WORLD_RULE_CONFLICT;
                }
            }
            return ErrorCode::SUCCESS;
        });
        assert(rt.RegisterRuleSet(kLongReservationRule, std::move(long_rule)) == ErrorCode::SUCCESS);

        // 实例 A: PREPARED -> RUNNING -> WAITING(含幂等缓存与冲突检测) -> CANCELLED 释放预约
        const ActionRequest start_a{
            .address = rt.GetAddress(),
            .actor = PersistentIdentity{1},
            .rule_id = kLongReservationRule,
            .request_id = 5001,
            .at_time = 1
        };
        const ActionReceipt a_prep = rt.StartScopedLongAction(start_a, ActionScope{});
        assert(a_prep.Succeeded() && a_prep.state == ActionState::PREPARED);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kResourceField)) == 7);

        const Revision rev_after_prep = rt.GetRevision();
        const ActionReceipt a_prep_dup = rt.StartScopedLongAction(start_a, ActionScope{});
        assert(a_prep_dup.Succeeded() && a_prep_dup.action_id == a_prep.action_id);
        assert(a_prep_dup.revision == rev_after_prep);
        assert(rt.GetRevision() == rev_after_prep);

        const ActionReceipt a_run = rt.AdvanceScopedLongAction(a_prep.action_id, ActionState::RUNNING, ActionScope{}, 2, 5002);
        assert(a_run.Succeeded() && a_run.state == ActionState::RUNNING);

        const ActionReceipt a_wait = rt.AdvanceScopedLongAction(a_prep.action_id, ActionState::WAITING, ActionScope{}, 3, 5003);
        assert(a_wait.Succeeded() && a_wait.state == ActionState::WAITING);
        assert(rt.GetActiveLongAction(a_prep.action_id).has_value());
        assert(rt.GetActiveLongAction(a_prep.action_id)->state == ActionState::WAITING);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kResourceField)) == 7);

        const Revision rev_after_wait = rt.GetRevision();
        const ActionReceipt a_wait_dup = rt.AdvanceScopedLongAction(a_prep.action_id, ActionState::WAITING, ActionScope{}, 3, 5003);
        assert(a_wait_dup.Succeeded() && a_wait_dup.revision == rev_after_wait);
        assert(rt.GetRevision() == rev_after_wait);
        const ActionReceipt a_wait_conflict = rt.AdvanceScopedLongAction(a_prep.action_id, ActionState::RUNNING, ActionScope{}, 3, 5003);
        assert(a_wait_conflict.error_code == ErrorCode::ERR_WORLD_REQUEST_CONFLICT);

        const ActionReceipt a_cancel = rt.AdvanceScopedLongAction(a_prep.action_id, ActionState::CANCELLED, ActionScope{}, 4, 5004);
        assert(a_cancel.Succeeded() && a_cancel.state == ActionState::CANCELLED);
        assert(!rt.GetActiveLongAction(a_prep.action_id).has_value());
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kResourceField)) == 10);

        // 实例 B: PREPARED -> RUNNING -> postcondition 回滚检查 -> EXPIRED 释放预约
        const ActionReceipt b_prep = rt.StartScopedLongAction(
            ActionRequest{
                .address = rt.GetAddress(),
                .actor = PersistentIdentity{1},
                .rule_id = kLongReservationRule,
                .request_id = 6001,
                .at_time = 5,
                .parameters = "bad_post"
            },
            ActionScope{}
        );
        assert(b_prep.Succeeded() && b_prep.state == ActionState::PREPARED);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kResourceField)) == 7);

        const ActionReceipt b_run = rt.AdvanceScopedLongAction(b_prep.action_id, ActionState::RUNNING, ActionScope{}, 6, 6002);
        assert(b_run.Succeeded() && b_run.state == ActionState::RUNNING);

        const Revision rev_before_bad_post = rt.GetRevision();
        const ActionReceipt b_bad = rt.AdvanceScopedLongAction(b_prep.action_id, ActionState::COMPLETED, ActionScope{}, 7, 6003);
        assert(b_bad.error_code == ErrorCode::ERR_WORLD_RULE_CONFLICT);
        assert(rt.GetRevision() == rev_before_bad_post);
        assert(rt.GetActiveLongAction(b_prep.action_id).has_value());
        assert(rt.GetActiveLongAction(b_prep.action_id)->state == ActionState::RUNNING);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kFlagField)) == 0);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kResourceField)) == 7);

        const ActionReceipt b_exp = rt.AdvanceScopedLongAction(b_prep.action_id, ActionState::EXPIRED, ActionScope{}, 8, 6004);
        assert(b_exp.Succeeded() && b_exp.state == ActionState::EXPIRED);
        assert(!rt.GetActiveLongAction(b_prep.action_id).has_value());
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kResourceField)) == 10);

        // 即时行动触发后置条件失败同样整体回滚
        RuleDefinition instant_post_rule;
        instant_post_rule.snapshot_scope = ActionSnapshotScope::ACCESSED_PARTITIONS;
        instant_post_rule.evaluator = [](const ActionSnapshot& snapshot) {
            ActionEvaluation eval;
            eval.state = ActionState::COMPLETED;
            eval.mutations.push_back({snapshot.request.actor, kFlagField, MutationOp::SET, PropertyValue(i64{99})});
            return eval;
        };
        instant_post_rule.postconditions.push_back([](const ActionSnapshot&, const WorldCheckpoint& candidate, std::string*) {
            const auto it = candidate.entities.find(PersistentIdentity{1});
            if (it != candidate.entities.end()) {
                const auto fit = it->second.fields.find(kFlagField);
                if (fit != it->second.fields.end() && std::get<i64>(fit->second.StorageValue()) == 99) {
                    return ErrorCode::ERR_WORLD_RULE_CONFLICT;
                }
            }
            return ErrorCode::SUCCESS;
        });
        assert(rt.RegisterRuleSet(kPostconditionRule, std::move(instant_post_rule)) == ErrorCode::SUCCESS);
        const Revision rev_before_instant_post = rt.GetRevision();
        const ActionReceipt instant_rejected = rt.SubmitScopedAction(
            ActionRequest{
                .address = rt.GetAddress(),
                .actor = PersistentIdentity{1},
                .rule_id = kPostconditionRule,
                .request_id = 7001,
                .at_time = 9
            },
            ActionScope{}
        );
        assert(instant_rejected.error_code == ErrorCode::ERR_WORLD_RULE_CONFLICT);
        assert(rt.GetRevision() == rev_before_instant_post);
        assert(AsInt(rt.ReadField(PersistentIdentity{1}, kFlagField)) == 0);
    }

    std::cout << "  -> EX-COMMIT-01..03 全部通过。" << std::endl;
}

void TestEvolutionRejectsRuleRebindingAndRestoresTime() {
    WorldRuntime runtime(WorldAddress{2010, 1});
    assert(runtime.CreateEntityInPartition(1, {10}, {}).Succeeded());
    const auto before = runtime.ExportCheckpoint();
    const auto result = runtime.RunAtomicEvolution([](WorldRuntime& candidate, std::string*) {
        const auto advanced = candidate.AdvanceTime(7);
        if (advanced != ErrorCode::SUCCESS) return advanced;
        return candidate.RegisterRule(41, [](const ActionSnapshot&) { return ActionEvaluation{}; });
    }, {});
    assert(result == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
    assert(runtime.ExportCheckpoint() == before);
    ActionRequest request;
    request.address = runtime.GetAddress();
    request.actor = PersistentIdentity{10};
    request.rule_id = 41;
    assert(runtime.SubmitAction(request).error_code == ErrorCode::ERR_WORLD_RULE_NOT_FOUND);
    assert(runtime.AdvanceTime(1) == ErrorCode::SUCCESS);
}

void TestCheckedDeltaOwnership() {
    WorldRuntime rt(WorldAddress{2012, 1});
    for (u64 id = 1; id <= 4; ++id)
        assert(rt.CreateEntityInPartition(1, {id}, {{kFlagField, PropertyValue(i64{7})},
            {kAuxField, PropertyValue(id != 1)}}).Succeeded());
    const auto original = rt.ExportCheckpoint();
    RuleDefinition rule;
    rule.entity_filter = SnapshotEntityFilter{{{kAuxField, PropertyValue(true)}}};
    rule.evaluator = [](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        result.created_entities.push_back({{5}, 2, {{kFlagField, PropertyValue(i64{12})}}});
        result.mutations.push_back({snapshot.request.actor, kFlagField, MutationOp::ADD, PropertyValue(i64{1})});
        result.mutations.push_back({{5}, kFlagField, MutationOp::ADD, PropertyValue(i64{3})});
        return result;
    };
    assert(rt.RegisterRuleSet(51, rule) == ErrorCode::SUCCESS);
    const auto check = [](const ActionSnapshot& before, const WorldCheckpoint& after, std::string*) {
        assert(before.entities.size() == 2 && after.entities.size() == 3);
        assert(AsInt(before.ReadField({1}, kFlagField)) == 7 && before.entities.contains({2}));
        assert(!before.entities.contains({5}) && before.entities.at({2}) == after.entities.at({2}));
        assert(std::get<i64>(after.entities.at({1}).fields.at(kFlagField).StorageValue()) == 8);
        assert(std::get<i64>(after.entities.at({5}).fields.at(kFlagField).StorageValue()) == 15);
        return ErrorCode::SUCCESS;
    };
    assert(rt.AddRuleChecksForDelta(51, {}, check) == ErrorCode::SUCCESS);
    ActionRequest request{.address = rt.GetAddress(), .actor = {1}, .target = {2}, .rule_id = 51, .request_id = 918};
    const std::array<PersistentIdentity, 1> required{{PersistentIdentity{3}}};
    std::shared_ptr<const ActionReceipt> receipt;
    bool reject = true;
    const auto validate = [&](WorldCheckpoint& view, std::span<const PersistentIdentity> touched, std::string*) {
        assert(touched.size() == 2 && touched[0].value == 5 && touched[1].value == 1);
        assert(view.entities.size() == (reject ? 5u : 4u) && view.entities.contains({4}) == reject);
        assert(view.entities.at({2}) == original.entities.at({2}) && view.entities.at({3}) == original.entities.at({3}));
        assert(std::get<i64>(view.entities.at({1}).fields.at(kFlagField).StorageValue()) == 8);
        assert(std::get<i64>(view.entities.at({5}).fields.at(kFlagField).StorageValue()) == 15);
        view.entities.clear();
        return reject ? ErrorCode::ERR_WORLD_RULE_CONFLICT : ErrorCode::SUCCESS;
    };
    assert(rt.SubmitActionWithDeltaValidator(request, validate, &receipt) == ErrorCode::ERR_WORLD_RULE_CONFLICT);
    assert(!receipt && rt.ExportCheckpoint() == original);
    reject = false;
    assert(rt.SubmitActionWithDeltaValidationScope(request, validate,
        std::span<const PersistentIdentity>(required), &receipt) == ErrorCode::SUCCESS);
    assert(receipt && receipt->Succeeded() && rt.Snapshot().entities.size() == 5);
    assert(AsInt(rt.ReadField({1}, kFlagField)) == 8 && AsInt(rt.ReadField({5}, kFlagField)) == 15);
    assert(rt.PartitionOf({5}) == 2 && rt.PartitionEntityCount(1) == 4);
}

void TestRuleEntitySelectionAndValidators() {
    WorldRuntime runtime(WorldAddress{2011, 1});
    for (u64 id = 1; id <= 5; ++id)
        assert(runtime.CreateEntityInPartition(1, {id}, {{kFlagField, PropertyValue(i64{7})}, {kAuxField, PropertyValue(id != 1)}}).Succeeded());
    const SnapshotEntityFilter select_first{{{kAuxField, PropertyValue(true)}}};
    assert(runtime.FilteredSnapshot(select_first).entities.size() == 1);
    PartitionedWorldSnapshot original;
    const auto selected = runtime.FilteredSnapshotWithPartitions(select_first, original);
    assert(selected.entities.size() == 1 && selected.revision == original.revision);
    assert(selected.address == original.address && selected.time == original.time && original.EntityCount() == 5);
    assert(!selected.HasEntity(PersistentIdentity{2}) && AsInt(original.ReadField({2}, kFlagField)) == 7);
    std::vector<u64> seen;
    bool allow_filter = true;
    RuleDefinition rule;
    rule.entity_filter = select_first;
    rule.can_filter_entities = [&] { return allow_filter; };
    rule.evaluator = [&](const ActionSnapshot& state) {
        seen.clear();
        for (const auto& [id, entity] : state.entities) { (void)entity; seen.push_back(id.value); }
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        result.mutations.push_back({state.request.actor, kFlagField, MutationOp::ADD, PropertyValue(i64{1})});
        return result;
    };
    assert(runtime.RegisterRuleSet(42, rule) == ErrorCode::SUCCESS);
    ActionRequest request{.address = runtime.GetAddress(), .actor = {2}, .target = {3}, .rule_id = 42};
    std::shared_ptr<const ActionReceipt> receipt;
    const auto validate_full = [](WorldCheckpoint& cp, std::span<const PersistentIdentity> touched, std::string*) {
        assert(cp.entities.size() == 5 && cp.entities.contains({5}));
        assert(touched.size() == 1 && touched.front().value == 2);
        return ErrorCode::SUCCESS;
    };
    assert(runtime.SubmitActionWithDeltaValidator(request, validate_full, &receipt) == ErrorCode::SUCCESS);
    assert((seen == std::vector<u64>{1, 2, 3}));
    PartitionedWorldSnapshot updated;
    const auto filtered = runtime.FilteredSnapshotWithPartitions(select_first, updated);
    assert(filtered.revision == updated.revision && filtered.revision > selected.revision);
    assert(!filtered.HasEntity(PersistentIdentity{2}) && AsInt(updated.ReadField({2}, kFlagField)) == 8);
    assert(AsInt(original.ReadField({2}, kFlagField)) == 7);
    const std::array<PersistentIdentity, 1> required{{PersistentIdentity{4}}};
    const auto validate_selected = [](WorldCheckpoint& cp, std::span<const PersistentIdentity>, std::string*) {
        assert(cp.entities.size() == 4 && cp.entities.contains({4}) && !cp.entities.contains({5}));
        return ErrorCode::SUCCESS;
    };
    assert(runtime.SubmitActionWithDeltaValidationScope(request, validate_selected,
        std::span<const PersistentIdentity>(required), &receipt) == ErrorCode::SUCCESS);
    assert((seen == std::vector<u64>{1, 2, 3, 4}));
    allow_filter = false;
    assert(runtime.SubmitActionWithDeltaValidator(request, validate_full, &receipt) == ErrorCode::SUCCESS);
    assert(seen.size() == 5);
    allow_filter = true;
    rule.preconditions.push_back([](const ActionSnapshot& state, std::string*) {
        assert(state.HasEntity(PersistentIdentity{5}));
        return ErrorCode::SUCCESS;
    });
    assert(runtime.RegisterRuleSet(43, rule) == ErrorCode::SUCCESS);
    request.rule_id = 43;
    assert(runtime.SubmitAction(request).Succeeded());
    assert(seen.size() == 5 && AsInt(runtime.ReadField({2}, kFlagField)) == 11);
    assert(runtime.Snapshot().entities.size() == 5);
    request.rule_id = 42;
    std::size_t checked_rows = 0;
    assert(runtime.AddRuleChecksForDelta(42, {}, [&](const ActionSnapshot& prior, const WorldCheckpoint& after, std::string*) {
        checked_rows = prior.entities.size();
        assert(prior.HasEntity(PersistentIdentity{2}) && prior.HasEntity(PersistentIdentity{3}));
        assert(AsInt(prior.ReadField({2}, kFlagField)) + 1 == std::get<i64>(after.entities.at({2}).fields.at(kFlagField).StorageValue()));
        return ErrorCode::SUCCESS;
    }) == ErrorCode::SUCCESS);
    assert(runtime.SubmitAction(request).Succeeded());
    assert(checked_rows == 2 && (seen == std::vector<u64>{1, 2, 3}));
    assert(runtime.AddRuleChecks(42, [](const ActionSnapshot& state, std::string*) {
        assert(state.HasEntity(PersistentIdentity{5}));
        return ErrorCode::SUCCESS;
    }, {}) == ErrorCode::SUCCESS);
    assert(runtime.SubmitAction(request).Succeeded());
    assert(checked_rows == 5 && seen.size() == 5);
    const auto saved = runtime.ExportCheckpoint();
    auto change = runtime.BeginTransaction();
    assert(runtime.SetFieldInTx(change, {5}, kAuxField, PropertyValue(false)) == ErrorCode::SUCCESS);
    assert(runtime.CommitTransaction(change) == ErrorCode::SUCCESS);
    const auto changed = runtime.FilteredSnapshot(select_first);
    assert(changed.entities.size() == 2 && changed.HasEntity(PersistentIdentity{5}));
    assert(runtime.RestoreCheckpoint(saved) == ErrorCode::SUCCESS);
    assert(runtime.FilteredSnapshot(select_first).entities.size() == 1 && changed.entities.size() == 2);
}

} // namespace

int main() {
    std::cout << "=================================================" << std::endl;
    std::cout << "  WorldLoom Kernel M2.state Scale & Commit Tests" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestScaleAndScopedEvaluation();
    TestPartitionBatchPublication();
    TestPartitionCowSharingAndLazyRestoreSync();
    TestGenerationalDynamicObjects();
    TestOCCWindowBoundaryAndTransactionContention();
    TestCommitSpecifications_EX_COMMIT_01_02_03();
    TestEvolutionRejectsRuleRebindingAndRestoresTime();
    TestCheckedDeltaOwnership();
    TestRuleEntitySelectionAndValidators();

    std::cout << "=================================================" << std::endl;
    std::cout << "  ALL M2.state TESTS PASSED!" << std::endl;
    std::cout << "=================================================" << std::endl;
    return 0;
}
