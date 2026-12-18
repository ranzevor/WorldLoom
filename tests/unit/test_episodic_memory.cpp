#include <worldloom/narrative/episodic_memory_store.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <iostream>
#include <limits>

using namespace worldloom::core;
using namespace worldloom::narrative;
using worldloom::kernel::PersistentIdentity;

namespace {

void TestDecayEvictionAndJsonRoundTrip() {
    std::cout << "[Test 1] Running TestDecayEvictionAndJsonRoundTrip...\n";

    DynamicAgentMemoryStore store(3, 1.0);
    const PersistentIdentity hero{100}, goblin{200};

    EpisodicMemoryRecord m1{};
    m1.memory_id = 1;
    m1.timestamp = 0;
    m1.spatial_pos = {10, 10, 0};
    m1.significance = 0.9f;
    m1.primary_actor = hero;
    m1.context_feature_hash = 0xAAAAAAAAu;
    m1.summary = "slain elder wolf";
    m1.flags = MEMORY_FLAG_PERMANENT;
    assert(store.InsertMemory(m1) == 0);

    EpisodicMemoryRecord m2 = m1;
    m2.memory_id = 2;
    m2.timestamp = 500;
    m2.significance = 0.3f;
    m2.flags = MEMORY_FLAG_NONE;
    m2.summary = "minor breeze";
    assert(store.InsertMemory(m2) == 1);

    EpisodicMemoryRecord m3 = m1;
    m3.memory_id = 3;
    m3.timestamp = 995;
    m3.significance = 0.85f;
    m3.flags = MEMORY_FLAG_NONE;
    m3.primary_actor = goblin;
    m3.summary = "ambush at gate";
    assert(store.InsertMemory(m3) == 2 && store.IsFull());

    MemoryRetrievalQuery q{};
    q.query_pos = {10, 10, 0};
    q.query_actor = hero;
    q.query_feature_hash = 0xAAAAAAAAu;
    q.current_time = 1000;
    const auto top = store.QueryTopK(2, q, false);
    assert(top.size() == 2 && store.GetRecord(top[0].slot_idx)->memory_id == 3);

    // Permanent m1 is protected on capacity eviction; weakest non-permanent m2 is evicted
    EpisodicMemoryRecord m4 = m3;
    m4.memory_id = 4;
    m4.summary = "found shrine";
    assert(store.InsertMemory(m4) == 1);
    assert(store.GetRecord(0)->memory_id == 1);
    assert(store.GetRecord(1)->memory_id == 4);

    // Reject NaN significance
    m4.significance = std::numeric_limits<f32>::quiet_NaN();
    assert(store.InsertMemory(m4) == SIZE_MAX);

    const std::string json = store.SerializeToJson();
    DynamicAgentMemoryStore restored(3, 1.0);
    assert(restored.DeserializeFromJson(json));
    assert(restored.Size() == 3);
    assert(restored.GetRecord(0)->summary == "slain elder wolf");
    assert(restored.GetRecord(1)->summary == "found shrine");
}

} // namespace

int main() {
    TestDecayEvictionAndJsonRoundTrip();
    std::cout << "ALL DYNAMIC EPISODIC MEMORY TESTS PASSED!\n";
    return 0;
}
