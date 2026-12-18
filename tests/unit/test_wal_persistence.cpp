#include <worldloom/kernel/wal_persistence.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <cassert>
#include <iostream>
#include <vector>
#include <string>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <stdexcept>

using namespace worldloom::core;
using namespace worldloom::kernel;

// 在 CTest 分配的工作目录内独占创建夹具目录，不读取或覆盖现有同名文件。
class ScopedWalTestDirectory {
public:
    ScopedWalTestDirectory() : original_(std::filesystem::current_path()) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned int attempt = 0; attempt < 100; ++attempt) {
            directory_ = original_ / ("wal-fixture-" + std::to_string(stamp) + "-" + std::to_string(attempt));
            if (std::filesystem::create_directory(directory_)) {
                std::filesystem::current_path(directory_);
                return;
            }
        }
        throw std::runtime_error("Cannot create an exclusive WAL test directory");
    }

    ~ScopedWalTestDirectory() {
        std::error_code error;
        std::filesystem::current_path(original_, error);
        // 只删除已经为空的自建目录；失败测试的夹具保留用于诊断。
        std::filesystem::remove(directory_, error);
    }

private:
    std::filesystem::path original_;
    std::filesystem::path directory_;
};

void TestDirectIOWriteAndRead() {
    std::cout << "[Test 1] 4KB Aligned WAL Direct-IO Write & Read CRC32 Verification..." << std::endl;
    const char* test_file = "test_wal_direct_io.bin";
    std::filesystem::remove(test_file);

    WalWriter writer;
    ErrorCode err = writer.Open(test_file, true);
    assert(err == ErrorCode::SUCCESS);

    std::vector<AtomicComponentPatch> test_patches;
    for (u32 i = 0; i < 5; ++i) {
        AtomicComponentPatch p{};
        p.target_entity_idx = 100 + i;
        p.target_entity_gen = 1;
        p.component_type_id = 10;
        p.field_offset = 0;
        p.op_code = PatchOpCode::PATCH_OP_ADD_SCALAR;
        p.data_type = PatchDataType::TYPE_F32;
        p.payload_value.val_f32 = 1.5f * static_cast<float>(i + 1);
        test_patches.push_back(p);
    }

    err = writer.WriteTransaction(1, 101, test_patches, 1000000ULL);
    assert(err == ErrorCode::SUCCESS);

    err = writer.Flush();
    assert(err == ErrorCode::SUCCESS);
    assert(writer.GetFileOffset() >= 4096);
    assert(writer.GetFileOffset() % 4096 == 0);
    assert(writer.Close() == ErrorCode::SUCCESS);

    // 读取并验证
    WalReader reader;
    err = reader.Open(test_file);
    assert(err == ErrorCode::SUCCESS);
    assert(reader.GetFileSize() >= 4096);

    ParsedWalRecord rec;
    WalReadStatus status = reader.ReadNextRecord(rec);
    assert(status == WalReadStatus::RECORD_OK);
    assert(rec.is_valid);
    assert(rec.header.magic == kWalMagicNumber);
    assert(rec.header.transaction_id == 1);
    assert(rec.header.world_revision == 101);
    assert(rec.header.payload_bytes_len == test_patches.size() * sizeof(AtomicComponentPatch));
    assert(rec.header.aligned_block_len == 4096);

    for (u32 i = 0; i < 5; ++i) {
        AtomicComponentPatch read_patch{};
        std::memcpy(&read_patch, rec.payload.data() + i * sizeof(AtomicComponentPatch), sizeof(read_patch));
        assert(read_patch.target_entity_idx == 100 + i);
        assert(read_patch.payload_value.val_f32 == 1.5f * static_cast<float>(i + 1));
    }

    status = reader.ReadNextRecord(rec);
    assert(status == WalReadStatus::END_OF_FILE);
    reader.Close();

    std::filesystem::remove(test_file);
    std::cout << " -> Passed!" << std::endl;
}

void TestCrashRecoveryAndReplay() {
    std::cout << "[Test 2] Crash Recovery and Deterministic Replay Verification..." << std::endl;
    const char* test_file = "test_wal_crash_recovery.bin";
    std::filesystem::remove(test_file);

    WalWriter writer;
    ErrorCode err = writer.Open(test_file, true);
    assert(err == ErrorCode::SUCCESS);

    std::vector<AtomicComponentPatch> all_written_patches;
    // 写入 100 笔连续事务
    for (u64 tx = 1; tx <= 100; ++tx) {
        std::vector<AtomicComponentPatch> patches;
        AtomicComponentPatch p{};
        p.target_entity_idx = static_cast<u32>(tx);
        p.target_entity_gen = 1;
        p.component_type_id = 20;
        p.field_offset = 4;
        p.op_code = PatchOpCode::PATCH_OP_SET_RAW;
        p.data_type = PatchDataType::TYPE_U64;
        p.payload_value.val_u64 = tx * 1000ULL;
        patches.push_back(p);
        all_written_patches.push_back(p);

        err = writer.WriteTransaction(tx, 500 + tx, patches);
        assert(err == ErrorCode::SUCCESS);
    }

    err = writer.Flush();
    assert(err == ErrorCode::SUCCESS);
    assert(writer.Close() == ErrorCode::SUCCESS); // 验证显式刷盘、正常关闭后的重新打开与恢复。

    // 执行恢复
    std::vector<AtomicComponentPatch> replayed_patches;
    auto res = WalRecoveryEngine::RecoverAndReplay(test_file, replayed_patches, 500);

    assert(res.error_code == ErrorCode::SUCCESS);
    assert(res.starting_revision == 500);
    assert(res.recovered_revision == 600);
    assert(res.total_transactions_replayed == 100);
    assert(replayed_patches.size() == all_written_patches.size());

    // 逐位校验 100% 确定性
    for (size_t i = 0; i < replayed_patches.size(); ++i) {
        assert(replayed_patches[i].target_entity_idx == all_written_patches[i].target_entity_idx);
        assert(replayed_patches[i].payload_value.val_u64 == all_written_patches[i].payload_value.val_u64);
    }

    std::filesystem::remove(test_file);
    std::cout << " -> Passed!" << std::endl;
}

void TestCorruptedTailDetection() {
    std::cout << "[Test 3] Corrupted Tail & CRC Mismatch Detection..." << std::endl;
    const char* test_file = "test_wal_corrupt.bin";
    std::filesystem::remove(test_file);

    WalWriter writer;
    ErrorCode err = writer.Open(test_file, true);
    assert(err == ErrorCode::SUCCESS);

    std::vector<AtomicComponentPatch> patches;
    AtomicComponentPatch p{};
    p.target_entity_idx = 42;
    p.target_entity_gen = 1;
    p.component_type_id = 1;
    p.field_offset = 0;
    p.op_code = PatchOpCode::PATCH_OP_ADD_SCALAR;
    p.data_type = PatchDataType::TYPE_F32;
    p.payload_value.val_f32 = 100.0f;
    patches.push_back(p);

    err = writer.WriteTransaction(1, 10, patches);
    assert(err == ErrorCode::SUCCESS);
    err = writer.WriteTransaction(2, 11, patches);
    assert(err == ErrorCode::SUCCESS);
    err = writer.Flush();
    assert(err == ErrorCode::SUCCESS);
    assert(writer.Close() == ErrorCode::SUCCESS);

    // 人为破坏文件尾部 (修改第 2 个 4KB 扇区中的字节破坏 CRC32)
    {
        std::fstream file(test_file, std::ios::in | std::ios::out | std::ios::binary);
        assert(file.is_open());
        file.seekp(4096 + 50);
        file.put(static_cast<char>(0xFF));
        file.flush();
        assert(file.good());
    }

    std::vector<AtomicComponentPatch> replayed;
    auto res = WalRecoveryEngine::RecoverAndReplay(test_file, replayed, 9);
    assert(res.total_transactions_replayed == 1); // 成功恢复前 1 个事务
    assert(res.recovered_revision == 10);
    assert(res.error_code == ErrorCode::ERR_WAL_CRC_MISMATCH);

    std::filesystem::remove(test_file);
    std::cout << " -> Passed!" << std::endl;
}

void TestThreeWayMergeEngine() {
    std::cout << "[Test 4] Three-Way Merge Engine (Orthogonal vs Conflict)..." << std::endl;

    // Case 1: 正交无冲突
    std::vector<AtomicComponentPatch> trunk_patches;
    AtomicComponentPatch p1{};
    p1.target_entity_idx = 10;
    p1.target_entity_gen = 1;
    p1.op_code = PatchOpCode::PATCH_OP_SET_RAW;
    p1.data_type = PatchDataType::TYPE_U64;
    p1.payload_value.val_u64 = 10;
    p1.component_type_id = 1;
    p1.field_offset = 0;
    trunk_patches.push_back(p1);

    std::vector<AtomicComponentPatch> fork_patches;
    AtomicComponentPatch p2 = p1;
    p2.target_entity_idx = 20; // 不同实体
    p2.component_type_id = 1;
    p2.field_offset = 0;
    fork_patches.push_back(p2);

    assert(!ThreeWayMergeEngine::DetectMergeConflict(trunk_patches, fork_patches));
    std::vector<AtomicComponentPatch> merged;
    ErrorCode err = ThreeWayMergeEngine::MergeForkIntoTrunk(trunk_patches, fork_patches, merged);
    assert(err == ErrorCode::SUCCESS);
    assert(merged.size() == 2);

    // Case 2: 同实体同组件同偏移 -> 发生写冲突
    std::vector<AtomicComponentPatch> conflict_fork;
    AtomicComponentPatch p3 = p1;
    p3.target_entity_idx = 10; // 相同实体
    p3.component_type_id = 1;  // 相同组件
    p3.field_offset = 0;       // 相同偏移
    conflict_fork.push_back(p3);

    assert(ThreeWayMergeEngine::DetectMergeConflict(trunk_patches, conflict_fork));
    err = ThreeWayMergeEngine::MergeForkIntoTrunk(trunk_patches, conflict_fork, merged);
    assert(err == ErrorCode::ERR_TIME_TRAVEL_MERGE_CONFLICT);

    std::cout << " -> Passed!" << std::endl;
}

void TestHighThroughputPersistenceStress() {
    std::cout << "[Test 5] 10,000 Transactions High-Throughput Direct-IO Persistence Stress..." << std::endl;
    const char* test_file = "test_wal_stress.bin";
    std::filesystem::remove(test_file);

    WalWriter writer;
    ErrorCode err = writer.Open(test_file, true);
    assert(err == ErrorCode::SUCCESS);

    std::vector<AtomicComponentPatch> patches(4);
    for (size_t i = 0; i < 4; ++i) {
        patches[i].target_entity_idx = static_cast<u32>(i);
        patches[i].target_entity_gen = 1;
        patches[i].component_type_id = 100;
        patches[i].field_offset = static_cast<u16>(i * 4);
        patches[i].op_code = PatchOpCode::PATCH_OP_ADD_SCALAR;
        patches[i].data_type = PatchDataType::TYPE_F32;
        patches[i].payload_value.val_f32 = 1.0f;
    }

    for (u64 tx = 1; tx <= 10000; ++tx) {
        err = writer.WriteTransaction(tx, tx, patches);
        assert(err == ErrorCode::SUCCESS);
    }
    err = writer.Flush();
    assert(err == ErrorCode::SUCCESS);
    assert(writer.Close() == ErrorCode::SUCCESS);

    std::vector<AtomicComponentPatch> replayed;
    auto res = WalRecoveryEngine::RecoverAndReplay(test_file, replayed, 0);
    assert(res.error_code == ErrorCode::SUCCESS);
    assert(res.total_transactions_replayed == 10000);
    assert(res.recovered_revision == 10000);
    assert(replayed.size() == 40000);

    std::filesystem::remove(test_file);
    std::cout << " -> Passed!" << std::endl;
}

void TestBinaryCheckpointAndAppend() {
    std::cout << "[Test 6] Binary Checkpoint, Reopen Append, and Writer Move..." << std::endl;
    const char* test_file = "test_wal_checkpoint.bin";
    const std::vector<u8> metadata{0, '\r', '\n', 0x1A, 0xFF, 0x80};
    WalWriter writer;
    assert(writer.Open(test_file, true) == ErrorCode::SUCCESS);
#if defined(_WIN32)
    assert(!writer.IsDirectIO());
#endif
    assert(writer.WriteCheckpoint(7, metadata, true) == ErrorCode::SUCCESS);
    assert(std::filesystem::file_size(test_file) == kWalSectorSize);
    assert(writer.Close() == ErrorCode::SUCCESS);
    assert(writer.Open(test_file) == ErrorCode::SUCCESS);
    assert(writer.GetFileOffset() == kWalSectorSize);
    assert(writer.WriteTransaction(8, 8, {}, 8) == ErrorCode::SUCCESS);
    WalWriter moved(std::move(writer));
    assert(moved.Flush() == ErrorCode::SUCCESS);
    assert(moved.WriteCheckpoint(8, metadata, false) == ErrorCode::SUCCESS);
    assert(moved.GetFileOffset() == 3 * kWalSectorSize);
    assert(moved.Close() == ErrorCode::SUCCESS);

    WalReader reader;
    assert(reader.Open(test_file) == ErrorCode::SUCCESS);
    ParsedWalRecord record;
    assert(reader.ReadNextRecord(record) == WalReadStatus::RECORD_OK);
    assert(record.header.record_type == WalRecordType::WAL_REC_CHECKPOINT_START);
    assert(record.payload == metadata);
    assert(reader.ReadNextRecord(record) == WalReadStatus::RECORD_OK);
    assert(record.header.transaction_id == 8);
    assert(record.payload.empty());
    assert(reader.ReadNextRecord(record) == WalReadStatus::RECORD_OK);
    assert(record.header.record_type == WalRecordType::WAL_REC_CHECKPOINT_END);
    assert(record.payload == metadata);
    assert(reader.ReadNextRecord(record) == WalReadStatus::END_OF_FILE);
    reader.Close();
    std::filesystem::remove(test_file);
    std::cout << " -> Passed!" << std::endl;
}

void TestRecordSizeAndAlignment() {
    std::cout << "[Test 7] Aligned Allocation and Record Capacity Boundaries..." << std::endl;
    AlignedDirectIOBuffer<kWalSectorSize> buffer;
    WalLogRecordHeader header{};
    std::vector<u8> payload(kWalSectorSize - sizeof(WalLogRecordHeader), 0x1A);
    assert(buffer.AppendRecord(header, payload));
    assert(!buffer.AppendRecord(header, {}));
    const auto bytes = buffer.SwapAndGetFlushSpan();
    assert(bytes.size() == kWalSectorSize);
    assert(reinterpret_cast<std::uintptr_t>(bytes.data()) % kWalSectorSize == 0);
    assert(std::equal(payload.begin(), payload.end(), bytes.begin() + sizeof(WalLogRecordHeader)));
    payload.push_back(0);
    assert(!buffer.AppendRecord(header, payload));
    assert(buffer.GetActiveBytes() == 0);

    const char* test_file = "test_wal_capacity.bin";
    WalWriter writer;
    assert(writer.Open(test_file, true) == ErrorCode::SUCCESS);
    const std::vector<u8> oversized(2 * 1024 * 1024, 1);
    assert(writer.WriteCheckpoint(1, oversized, true) == ErrorCode::ERR_WAL_CAPACITY_EXCEEDED);
    assert(writer.GetFileOffset() == 0);
    assert(writer.WriteTransaction(1, 1, {}, 1) == ErrorCode::SUCCESS);
    assert(writer.Flush() == ErrorCode::SUCCESS);
    assert(writer.Close() == ErrorCode::SUCCESS);
    assert(std::filesystem::file_size(test_file) == kWalSectorSize);
    std::filesystem::remove(test_file);
    std::cout << " -> Passed!" << std::endl;
}

void TestMalformedLengthsAndIncompleteTail() {
    std::cout << "[Test 8] Invalid Payload Lengths and Incomplete Tail Recovery..." << std::endl;
    const char* test_file = "test_wal_lengths.bin";
    for (const u32 payload_length : {static_cast<u32>(kWalSectorSize), 1u}) {
        WalLogRecordHeader header{};
        header.magic = kWalMagicNumber;
        header.record_type = WalRecordType::WAL_REC_TX_COMMIT;
        header.aligned_block_len = static_cast<u32>(kWalSectorSize);
        header.payload_bytes_len = payload_length;
        std::vector<u8> bytes(kWalSectorSize, 0);
        std::memcpy(bytes.data(), &header, sizeof(header));
        {
            std::ofstream file(test_file, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            file.flush();
            assert(file.good());
        }
        WalReader reader;
        assert(reader.Open(test_file) == ErrorCode::SUCCESS);
        ParsedWalRecord record;
        assert(reader.ReadNextRecord(record) == WalReadStatus::CORRUPTED_HEADER);
        assert(!record.is_valid && record.payload.empty());
        assert(reader.GetReadCursor() == 0);
    }

    WalWriter writer;
    assert(writer.Open(test_file, true) == ErrorCode::SUCCESS);
    assert(writer.WriteTransaction(1, 1, {}, 1) == ErrorCode::SUCCESS);
    assert(writer.WriteTransaction(2, 2, {}, 2) == ErrorCode::SUCCESS);
    assert(writer.Flush() == ErrorCode::SUCCESS);
    assert(writer.Close() == ErrorCode::SUCCESS);
    std::filesystem::resize_file(test_file, kWalSectorSize + sizeof(WalLogRecordHeader) - 1);
    std::vector<AtomicComponentPatch> recovered;
    const auto result = WalRecoveryEngine::RecoverAndReplay(test_file, recovered);
    assert(result.error_code == ErrorCode::ERR_WAL_REPLAY_CORRUPTED);
    assert(result.total_transactions_replayed == 1);
    assert(result.recovered_revision == 1);
    assert(result.valid_bytes_processed == kWalSectorSize);
    std::filesystem::remove(test_file);
    std::cout << " -> Passed!" << std::endl;
}

void TestWorldDeltaWalBridge() {
    std::cout << "[Test 9] WorldDeltaWalBridge Mutation Encode/Decode & Replay..." << std::endl;
    const char* test_file = "test_world_delta_wal.bin";
    std::filesystem::remove(test_file);

    const std::vector<StateMutation> m1{
        {PersistentIdentity{10}, 1, MutationOp::SET, PropertyValue(static_cast<i64>(-42))},
        {PersistentIdentity{10}, 2, MutationOp::ADD, PropertyValue(3.5)},
        {PersistentIdentity{20}, 3, MutationOp::SET, PropertyValue(true)},
        {PersistentIdentity{20}, 4, MutationOp::SET, PropertyValue(std::string("oak_gate"))},
        {PersistentIdentity{30}, 5, MutationOp::SET, PropertyValue(static_cast<u64>(0x123456789ABCDEF0ULL))}
    };
    const std::vector<StateMutation> m2{
        {PersistentIdentity{10}, 1, MutationOp::ADD, PropertyValue(static_cast<i64>(10))}
    };

    {
        WalWriter writer;
        assert(writer.Open(test_file, false) == ErrorCode::SUCCESS);
        assert(WorldDeltaWalBridge::AppendWorldMutations(writer, 10, 1001, m1, 500) == ErrorCode::SUCCESS);
        assert(WorldDeltaWalBridge::AppendWorldMutations(writer, 11, 1002, m2, 600) == ErrorCode::SUCCESS);
        assert(writer.Flush() == ErrorCode::SUCCESS);
        assert(writer.Close() == ErrorCode::SUCCESS);
    }

    std::vector<WorldWalDeltaRecord> replayed_all;
    assert(WorldDeltaWalBridge::ReadWorldMutations(test_file, 0, replayed_all) == ErrorCode::SUCCESS);
    assert(replayed_all.size() == 2);
    assert(replayed_all[0].world_revision == 10 && replayed_all[0].mutations.size() == 5);
    assert(std::get<i64>(replayed_all[0].mutations[0].value.StorageValue()) == -42);
    assert(std::get<double>(replayed_all[0].mutations[1].value.StorageValue()) == 3.5);
    assert(std::get<bool>(replayed_all[0].mutations[2].value.StorageValue()) == true);
    assert(std::get<std::string>(replayed_all[0].mutations[3].value.StorageValue()) == "oak_gate");
    assert(std::get<u64>(replayed_all[0].mutations[4].value.StorageValue()) == 0x123456789ABCDEF0ULL);

    std::vector<WorldWalDeltaRecord> replayed_tail;
    assert(WorldDeltaWalBridge::ReadWorldMutations(test_file, 10, replayed_tail) == ErrorCode::SUCCESS);
    assert(replayed_tail.size() == 1 && replayed_tail[0].world_revision == 11);
    assert(replayed_tail[0].mutations.size() == 1 &&
           replayed_tail[0].mutations[0].operation == MutationOp::ADD);

    std::filesystem::remove(test_file);
    std::cout << " -> Passed!" << std::endl;
}

void TestChangedAndUnchangedPartitionPagesRecover() {
    WorldRuntime runtime(WorldAddress{41, 1});
    WorldDurableStore store;
    std::string error;
    assert(store.Open("partition-pages", &error) == ErrorCode::SUCCESS);
    for (u64 id : {1ULL, 2ULL, 1025ULL, 8193ULL})
        assert(runtime.CreateEntityInPartition(id == 8193 ? 2 : 1, PersistentIdentity{id},
            {{1, PropertyValue(static_cast<i64>(id))}}).Succeeded());
    assert(store.AppendBoundary(runtime, &error) == ErrorCode::SUCCESS);
    auto change = runtime.BeginTransaction();
    assert(runtime.SetFieldInTx(change, {2}, 1, PropertyValue(i64{313})) == ErrorCode::SUCCESS);
    assert(runtime.CommitTransaction(change) == ErrorCode::SUCCESS);
    assert(store.AppendBoundary(runtime, &error) == ErrorCode::SUCCESS);
    assert(runtime.CreateEntityInPartition(2, {9000}, {{2, PropertyValue("new")}}).Succeeded());
    assert(store.AppendBoundary(runtime, &error) == ErrorCode::SUCCESS);
    assert(runtime.AdvanceTime(42) == ErrorCode::SUCCESS);
    assert(store.AppendBoundary(runtime, &error) == ErrorCode::SUCCESS);
    const auto metrics = store.BoundaryMetrics();
    assert(metrics.boundaries == 4 && metrics.rotations == 0 && metrics.record_bytes > 0);
    const auto expected = runtime.ExportCheckpoint();
    store.Close();
    assert(store.Open("partition-pages", &error) == ErrorCode::SUCCESS);
    WorldCheckpoint actual;
    std::vector<WorldWalDeltaRecord> tail;
    assert(store.Recover(actual, tail, nullptr, &error) == ErrorCode::SUCCESS);
    assert(tail.empty() && actual == expected);
}

void TestIncrementalRequestReceiptsRecover() {
    WorldRuntime runtime(WorldAddress{43, 1});
    assert(runtime.CreateEntity({1}, {}).Succeeded());
    assert(runtime.RegisterRule(11, [](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        const auto requested = snapshot.request.requested_state;
        result.state = requested == ActionState::PROPOSED ? ActionState::COMPLETED : requested;
        return result;
    }) == ErrorCode::SUCCESS);
    const auto request = [&](u64 key) {
        return ActionRequest{.address = runtime.GetAddress(), .actor = {1}, .rule_id = 11, .request_id = key};
    };
    WorldDurableStore store;
    std::string error;
    assert(store.Open("incremental-requests", &error) == ErrorCode::SUCCESS);
    assert(runtime.SubmitAction(request(500)).Succeeded());
    assert(store.AppendBoundary(runtime, &error) == ErrorCode::SUCCESS);
    assert(runtime.SubmitAction(request(77)).Succeeded());
    assert(runtime.SubmitAction(request(0)).Succeeded());
    assert(runtime.SubmitAction(request(11)).Succeeded());
    const auto first = runtime.StartLongAction(request(30));
    assert(first.Succeeded());
    assert(store.QueueBoundary(runtime, &error) == ErrorCode::SUCCESS);
    assert(runtime.AdvanceLongAction(first.action_id, ActionState::RUNNING, 1, 45).Succeeded());
    assert(runtime.AdvanceLongAction(first.action_id, ActionState::COMPLETED, 2, 8).Succeeded());
    assert(store.QueueBoundary(runtime, &error) == ErrorCode::SUCCESS);
    const auto second = runtime.StartLongAction(request(93));
    assert(second.Succeeded());
    assert(runtime.AdvanceLongAction(second.action_id, ActionState::RUNNING, 3, 92).Succeeded());
    assert(store.AppendBoundary(runtime, &error) == ErrorCode::SUCCESS);
    assert(runtime.SubmitAction(request(38)).Succeeded());
    assert(store.AppendBoundary(runtime, &error) == ErrorCode::SUCCESS);
    const auto expected = runtime.ExportCheckpoint();
    assert(expected.receipts.size() == 9);
    store.Close();
    assert(store.Open("incremental-requests", &error) == ErrorCode::SUCCESS);
    WorldCheckpoint recovered;
    std::vector<WorldWalDeltaRecord> tail;
    assert(store.Recover(recovered, tail, nullptr, &error) == ErrorCode::SUCCESS);
    assert(tail.empty() && recovered == expected);
}

void TestQueuedBoundariesConfirmExactState() {
    WorldRuntime runtime(WorldAddress{42, 1});
    const PersistentIdentity id{18};
    assert(runtime.CreateEntity(id, {{1, PropertyValue("initial")}}).Succeeded());
    WorldDurableStore store;
    std::string error;
    assert(store.Open("queued-boundaries", &error) == ErrorCode::SUCCESS);
    const auto set_value = [&](std::string value) {
        auto tx = runtime.BeginTransaction();
        assert(runtime.SetFieldInTx(tx, id, 1, PropertyValue(std::move(value))) == ErrorCode::SUCCESS);
        assert(runtime.CommitTransaction(tx) == ErrorCode::SUCCESS);
    };
    for (unsigned index = 0; index < 182; ++index) {
        set_value(std::string(96 * 1024, static_cast<char>('a' + index % 26)));
        assert(store.QueueBoundary(runtime, &error) == ErrorCode::SUCCESS);
    }
    const auto captured = runtime.ExportCheckpoint();
    set_value("next player action");
    assert(store.WaitForBoundaries(&error) == ErrorCode::SUCCESS);
    const auto metrics = store.BoundaryMetrics();
    assert(metrics.boundaries == 182 && metrics.rotations > 0 && metrics.pending_boundaries == 0 && metrics.failed_writers == 0);
    WorldCheckpoint recovered;
    std::vector<WorldWalDeltaRecord> tail;
    assert(store.Recover(recovered, tail, nullptr, &error) == ErrorCode::SUCCESS);
    assert(tail.empty() && recovered == captured);
    assert(store.AppendBoundary(runtime, &error) == ErrorCode::SUCCESS);
    store.Close();
    assert(store.Open("queued-boundaries", &error) == ErrorCode::SUCCESS);
    assert(store.Recover(recovered, tail, nullptr, &error) == ErrorCode::SUCCESS);
    assert(tail.empty() && recovered == runtime.ExportCheckpoint());

    // A host save must be able to use the exact committed document.
    std::vector<u8> document, expected;
    assert(WorldCheckpointCodec::Encode(recovered, &expected, &error) == ErrorCode::SUCCESS);
    assert(store.RotateCheckpointAndExport(recovered, document, &error) == ErrorCode::SUCCESS);
    assert(document == expected && std::filesystem::file_size(store.CheckpointPath()) == document.size());
    std::ifstream checkpoint(store.CheckpointPath(), std::ios::binary);
    std::vector<u8> bytes(document.size());
    assert(checkpoint.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
    assert(bytes == document);
    checkpoint.close();
    set_value("after rotation");
    assert(store.QueueBoundary(runtime, &error) == ErrorCode::SUCCESS);
    assert(store.WaitForBoundaries(&error) == ErrorCode::SUCCESS);
    assert(store.Recover(recovered, tail, nullptr, &error) == ErrorCode::SUCCESS);
    assert(tail.empty() && recovered == runtime.ExportCheckpoint());

    WorldDurableStore failing;
    assert(failing.Open("queued-failure", &error) == ErrorCode::SUCCESS);
    assert(std::filesystem::create_directory(failing.CheckpointPath()));
    set_value(std::string(kWalMaxRecordBytes + 128, 'q'));
    assert(failing.QueueBoundary(runtime, &error) == ErrorCode::SUCCESS);
    assert(failing.WaitForBoundaries(&error) != ErrorCode::SUCCESS && !error.empty());
    assert(failing.BoundaryMetrics().failed_writers == 1 && failing.BoundaryMetrics().boundaries == 0);
    assert(failing.AppendBoundary(runtime, &error) != ErrorCode::SUCCESS);
    assert(failing.RotateCheckpointAndExport(runtime.ExportCheckpoint(), document, &error) != ErrorCode::SUCCESS);
    assert(document == expected);
}

int main() {
    const ScopedWalTestDirectory test_directory;
    std::cout << "=================================================" << std::endl;
    std::cout << "Running WorldLoom Layer-K WAL Persistence Engine Tests" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestDirectIOWriteAndRead();
    TestCrashRecoveryAndReplay();
    TestCorruptedTailDetection();
    TestThreeWayMergeEngine();
    TestHighThroughputPersistenceStress();
    TestBinaryCheckpointAndAppend();
    TestRecordSizeAndAlignment();
    TestMalformedLengthsAndIncompleteTail();
    TestWorldDeltaWalBridge();
    TestChangedAndUnchangedPartitionPagesRecover();
    TestIncrementalRequestReceiptsRecover();
    TestQueuedBoundariesConfirmExactState();

    std::cout << "=================================================" << std::endl;
    std::cout << "All WAL Persistence Engine Tests Passed Successfully!" << std::endl;
    std::cout << "=================================================" << std::endl;
    return 0;
}
