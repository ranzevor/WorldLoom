#include <worldloom/kernel/occ_transaction.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include "../support/performance_check.hpp"
#include <cassert>
#include <iostream>
#include <vector>
#include <thread>
#include <chrono>
#include <random>

using namespace worldloom::core;
using namespace worldloom::kernel;

void TestTransactionContextLayoutAndAlignment() {
    std::cout << "[Test 1] Running TestTransactionContextLayoutAndAlignment..." << std::endl;
    
    assert(sizeof(TransactionContext) == 128);
    assert(alignof(TransactionContext) == 64);
    assert(sizeof(AtomicComponentPatch) == 24);

    TransactionContext ctx{};
    assert(reinterpret_cast<uintptr_t>(&ctx) % 64 == 0);

    std::cout << "  -> Passed TestTransactionContextLayoutAndAlignment." << std::endl;
}

void TestBloomFilter256Operations() {
    std::cout << "[Test 2] Running TestBloomFilter256Operations..." << std::endl;

    std::array<u64, 4> bloom_a{};
    std::array<u64, 4> bloom_b{};
    std::array<u64, 4> bloom_c{};

    BloomFilter256::Insert(bloom_a, 100, 1); // Entity 100, Component 1
    BloomFilter256::Insert(bloom_a, 100, 2); // Entity 100, Component 2
    BloomFilter256::Insert(bloom_a, 200, 1); // Entity 200, Component 1

    assert(BloomFilter256::Contains(bloom_a, 100, 1));
    assert(BloomFilter256::Contains(bloom_a, 100, 2));
    assert(BloomFilter256::Contains(bloom_a, 200, 1));
    assert(!BloomFilter256::Contains(bloom_a, 300, 1)); // Distinct hash bits

    BloomFilter256::Insert(bloom_b, 100, 1); // Intersects with A on (100, 1)
    assert(BloomFilter256::Intersects(bloom_a, bloom_b));

    BloomFilter256::Insert(bloom_c, 5000, 99); // Orthogonal
    assert(!BloomFilter256::Intersects(bloom_a, bloom_c));

    BloomFilter256::Clear(bloom_a);
    assert(!BloomFilter256::Contains(bloom_a, 100, 1));
    assert(!BloomFilter256::Intersects(bloom_a, bloom_b));

    std::cout << "  -> Passed TestBloomFilter256Operations." << std::endl;
}

void TestOCCStaleReadInvariant() {
    std::cout << "[Test 3] Running TestOCCStaleReadInvariant (LLD §5.1 Requirement)..." << std::endl;

    OCCTransactionEngine engine(100);
    assert(engine.GetCurrentRevision() == 100);

    // 1. Transaction A starts at revision 100
    TransactionContext tx_a{};
    engine.BeginTransaction(tx_a);
    assert(tx_a.base_world_revision == 100);
    OCCTransactionEngine::RecordRead(tx_a, 10, 1);   // Reads Entity 10, Comp 1 (e.g. Health)
    OCCTransactionEngine::RecordWrite(tx_a, 10, 1);  // Writes Entity 10, Comp 1

    // 2. Concurrent Transaction B also starts at revision 100
    TransactionContext tx_b{};
    engine.BeginTransaction(tx_b);
    assert(tx_b.base_world_revision == 100);
    OCCTransactionEngine::RecordRead(tx_b, 10, 1);   // Concurrent read of same entity/comp
    OCCTransactionEngine::RecordWrite(tx_b, 10, 1);  // Concurrent write intent

    // 3. Transaction A commits first
    u64 rev_a = 0;
    ErrorCode err_a = engine.CommitTransaction(tx_a, &rev_a);
    assert(err_a == ErrorCode::SUCCESS);
    assert(rev_a == 101);
    assert(tx_a.state == TransactionState::TX_STATE_COMMITTED);
    assert(engine.GetCurrentRevision() == 101);

    // 4. Transaction B tries to commit based on stale Rev 100 -> Must be rejected
    u64 rev_b = 0;
    ErrorCode err_b = engine.CommitTransaction(tx_b, &rev_b);
    assert(err_b == ErrorCode::ERR_OCC_CONFLICT);
    assert(tx_b.state == TransactionState::TX_STATE_ABORTED);
    assert(engine.GetCurrentRevision() == 101); // Revision not advanced by aborted tx

    std::cout << "  -> Passed TestOCCStaleReadInvariant." << std::endl;
}

void TestOrthogonalNonConflictingTransactions() {
    std::cout << "[Test 4] Running TestOrthogonalNonConflictingTransactions..." << std::endl;

    OCCTransactionEngine engine(100);

    // Tx 1: Read/Write Entity 1
    TransactionContext tx1{};
    engine.BeginTransaction(tx1);
    OCCTransactionEngine::RecordRead(tx1, 1, 1);
    OCCTransactionEngine::RecordWrite(tx1, 1, 1);

    // Tx 2: Read/Write Entity 2 (disjoint scope)
    TransactionContext tx2{};
    engine.BeginTransaction(tx2);
    OCCTransactionEngine::RecordRead(tx2, 2, 1);
    OCCTransactionEngine::RecordWrite(tx2, 2, 1);

    // Commit Tx1 -> Rev 101
    u64 rev1 = 0;
    assert(engine.CommitTransaction(tx1, &rev1) == ErrorCode::SUCCESS);
    assert(rev1 == 101);

    // Commit Tx2 -> Rev 102 (Orthogonal, so it succeeds even though base_rev=100 < curr_rev=101)
    u64 rev2 = 0;
    assert(engine.CommitTransaction(tx2, &rev2) == ErrorCode::SUCCESS);
    assert(rev2 == 102);

    std::cout << "  -> Passed TestOrthogonalNonConflictingTransactions." << std::endl;
}

void TestFastPathAndBlindWrites() {
    std::cout << "[Test 5] Running TestFastPathAndBlindWrites..." << std::endl;

    OCCTransactionEngine engine(200);

    // 1. Fast path: Tx starts at current revision
    TransactionContext tx_fast{};
    engine.BeginTransaction(tx_fast);
    OCCTransactionEngine::RecordRead(tx_fast, 50, 2);
    OCCTransactionEngine::RecordWrite(tx_fast, 50, 2);
    assert(engine.ValidateTransaction(tx_fast) == ErrorCode::SUCCESS);
    assert(engine.CommitTransaction(tx_fast) == ErrorCode::SUCCESS);
    assert(engine.GetCurrentRevision() == 201);

    // 2. Blind write: Tx with base_rev=100 (stale), but only writes (no reads)
    TransactionContext tx_blind{};
    engine.BeginTransaction(tx_blind);
    tx_blind.base_world_revision = 100; // Artificially set stale
    OCCTransactionEngine::RecordWrite(tx_blind, 99, 1); // Only write
    assert(engine.ValidateTransaction(tx_blind) == ErrorCode::SUCCESS);
    assert(engine.CommitTransaction(tx_blind) == ErrorCode::SUCCESS);
    assert(engine.GetCurrentRevision() == 202);

    std::cout << "  -> Passed TestFastPathAndBlindWrites." << std::endl;
}

void TestHistoryWindowOverflowPessimisticAbort() {
    std::cout << "[Test 6] Running TestHistoryWindowOverflowPessimisticAbort..." << std::endl;

    OCCTransactionEngine engine(100);

    // Stale transaction based on Rev 100
    TransactionContext stale_tx{};
    engine.BeginTransaction(stale_tx);
    OCCTransactionEngine::RecordRead(stale_tx, 1234, 1);

    // Advance engine by 70 commits (exceeding 64 window size)
    for (u32 i = 0; i < 70; ++i) {
        TransactionContext dummy{};
        engine.BeginTransaction(dummy);
        OCCTransactionEngine::RecordWrite(dummy, 9999 + i, 1);
        assert(engine.CommitTransaction(dummy) == ErrorCode::SUCCESS);
    }
    assert(engine.GetCurrentRevision() == 170);

    // Stale tx is 70 revisions behind (> 64), must pessimistically abort
    assert(engine.ValidateTransaction(stale_tx) == ErrorCode::ERR_OCC_CONFLICT);
    assert(engine.CommitTransaction(stale_tx) == ErrorCode::ERR_OCC_CONFLICT);
    assert(stale_tx.state == TransactionState::TX_STATE_ABORTED);

    std::cout << "  -> Passed TestHistoryWindowOverflowPessimisticAbort." << std::endl;
}

void TestBloomFilterPerformanceBenchmark() {
    std::cout << "[Test 7] Running TestBloomFilterPerformanceBenchmark (LLD §5.2 Requirement)..." << std::endl;

    constexpr size_t kIterations = 1'000'000;
    std::vector<std::array<u64, 4>> filters_a(kIterations);
    std::vector<std::array<u64, 4>> filters_b(kIterations);

    std::mt19937_64 rng(1337);
    for (size_t i = 0; i < kIterations; ++i) {
        BloomFilter256::Clear(filters_a[i]);
        BloomFilter256::Clear(filters_b[i]);

        BloomFilter256::Insert(filters_a[i], static_cast<u32>(rng() % 10000), static_cast<u16>(rng() % 32));
        BloomFilter256::Insert(filters_b[i], static_cast<u32>(rng() % 10000), static_cast<u16>(rng() % 32));
    }

    auto start_time = std::chrono::high_resolution_clock::now();
    size_t intersect_count = 0;
    for (size_t i = 0; i < kIterations; ++i) {
        if (BloomFilter256::Intersects(filters_a[i], filters_b[i])) {
            intersect_count++;
        }
    }
    auto end_time = std::chrono::high_resolution_clock::now();
    double total_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();
    double ns_per_op = (total_ms * 1'000'000.0) / static_cast<double>(kIterations);

    std::cout << "  -> Evaluated " << kIterations << " 256-bit Bloom Filter intersections in "
              << total_ms << " ms. (" << ns_per_op << " ns/op, Intersects: " << intersect_count << ")" << std::endl;

#if defined(__SANITIZE_ADDRESS__)
    WORLDLOOM_CHECK_PERFORMANCE(ns_per_op <= 120.0); // Sanitizer adds shadow memory check overhead
#else
    WORLDLOOM_CHECK_PERFORMANCE(ns_per_op <= 8.0); // Strict LLD §5.2 Gate: <= 8.0 ns
#endif

    std::cout << "  -> Passed TestBloomFilterPerformanceBenchmark." << std::endl;
}

void TestHighThroughputOCCStress() {
    std::cout << "[Test 8] Running TestHighThroughputOCCStress (LLD §5.3 Requirement - 8 Threads, 20,000 Tx)..." << std::endl;

    constexpr size_t kThreads = 8;
    constexpr size_t kTxPerThread = 2500;
    constexpr size_t kTotalTx = kThreads * kTxPerThread;

    OCCTransactionEngine engine(1000);
    std::atomic<size_t> completed_commits{0};
    std::atomic<size_t> completed_aborts{0};

    std::vector<std::thread> workers;
    workers.reserve(kThreads);

    auto start_time = std::chrono::high_resolution_clock::now();

    for (size_t t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t]() {
            std::mt19937 rng(42 + static_cast<unsigned int>(t));
            TransactionContext tx{};

            for (size_t i = 0; i < kTxPerThread; ++i) {
                engine.BeginTransaction(tx);

                u32 entity_id = static_cast<u32>(rng() % 500); // 500 shared entities
                u16 comp_id = static_cast<u16>(rng() % 8);

                OCCTransactionEngine::RecordRead(tx, entity_id, comp_id);
                OCCTransactionEngine::RecordWrite(tx, entity_id, comp_id);

                ErrorCode res = engine.CommitTransaction(tx);
                if (res == ErrorCode::SUCCESS) {
                    completed_commits.fetch_add(1, std::memory_order_relaxed);
                } else {
                    completed_aborts.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    for (auto& w : workers) {
        w.join();
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    double duration_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();
    double tps = (static_cast<double>(kTotalTx) / duration_ms) * 1000.0;

    std::cout << "  -> Completed " << kTotalTx << " OCC transactions in " << duration_ms << " ms." << std::endl;
    std::cout << "  -> Commits: " << completed_commits.load() << ", Aborts: " << completed_aborts.load() << std::endl;
    std::cout << "  -> Throughput: " << tps << " TPS." << std::endl;

    const auto& stats = engine.GetStats();
    assert(stats.total_transactions == kTotalTx);
    assert(stats.total_commits == completed_commits.load());
    assert(stats.total_aborts == completed_aborts.load());

    std::cout << "  -> Passed TestHighThroughputOCCStress." << std::endl;
}

void TestWorldOccArbitratorAndRuntime() {
    std::cout << "[Test 9] Running TestWorldOccArbitratorAndRuntime..." << std::endl;

    WorldRuntime runtime(WorldAddress{1, 1});
    assert(runtime.CreateEntity(PersistentIdentity{10}).Succeeded());
    assert(runtime.CreateEntity(PersistentIdentity{20}).Succeeded());

    WorldOccArbitrator arb(runtime.Snapshot().revision);
    auto tx1 = arb.Begin();
    auto tx2 = arb.Begin();
    assert(tx1.base_revision == tx2.base_revision);

    tx1.RecordRead(PersistentIdentity{10}, 1);
    tx1.RecordWrite(PersistentIdentity{10}, 1, PropertyValue(static_cast<i64>(50)));
    tx2.RecordRead(PersistentIdentity{10}, 1);
    tx2.RecordWrite(PersistentIdentity{10}, 1, PropertyValue(static_cast<i64>(80)));

    ActionReceipt receipt1{};
    const ErrorCode rc1 = arb.ValidateAndApplyToRuntime<
        WorldRuntime, StateMutation, ActionEvaluation, ActionRequest, ActionReceipt>(
        runtime, tx1, 101, PersistentIdentity{10}, &receipt1);
    assert(rc1 == ErrorCode::SUCCESS && receipt1.Succeeded());
    assert(tx1.state == TransactionState::TX_STATE_COMMITTED);
    assert(std::get<i64>(runtime.ReadField(PersistentIdentity{10}, 1)->StorageValue()) == 50);

    // tx2 read field 1 of entity 10 before tx1 committed -> conflict
    ActionReceipt receipt2{};
    const ErrorCode rc2 = arb.ValidateAndApplyToRuntime<
        WorldRuntime, StateMutation, ActionEvaluation, ActionRequest, ActionReceipt>(
        runtime, tx2, 102, PersistentIdentity{10}, &receipt2);
    assert(rc2 == ErrorCode::ERR_OCC_CONFLICT);
    assert(tx2.state == TransactionState::TX_STATE_ABORTED);

    // Orthogonal transaction on field 2 at base revision succeeds cleanly
    auto tx3 = arb.Begin();
    tx3.RecordWrite(PersistentIdentity{20}, 2, PropertyValue(true));
    assert((arb.ValidateAndApplyToRuntime<
        WorldRuntime, StateMutation, ActionEvaluation, ActionRequest, ActionReceipt>(
        runtime, tx3, 103, PersistentIdentity{20}) == ErrorCode::SUCCESS));
    assert(std::get<bool>(runtime.ReadField(PersistentIdentity{20}, 2)->StorageValue()) == true);

    std::cout << "  -> Passed TestWorldOccArbitratorAndRuntime." << std::endl;
}

int main() {
    std::cout << "=================================================" << std::endl;
    std::cout << "  WorldLoom Kernel OCC Transaction Engine Tests" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestTransactionContextLayoutAndAlignment();
    TestBloomFilter256Operations();
    TestOCCStaleReadInvariant();
    TestOrthogonalNonConflictingTransactions();
    TestFastPathAndBlindWrites();
    TestHistoryWindowOverflowPessimisticAbort();
    TestBloomFilterPerformanceBenchmark();
    TestHighThroughputOCCStress();
    TestWorldOccArbitratorAndRuntime();

    std::cout << "=================================================" << std::endl;
    std::cout << "  ALL OCC TESTS PASSED!" << std::endl;
    std::cout << "=================================================" << std::endl;

    return 0;
}
