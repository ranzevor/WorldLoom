#include <worldloom/narrative/episodic_memory_store.hpp>
#include "consumer_checks.hpp"
#include <limits>
using namespace worldloom::narrative;
int main() {
    try {
        DynamicAgentMemoryStore store(2);
        EpisodicMemoryRecord first{};
        first.memory_id = 1;
        first.significance = 0.8f;
        first.primary_actor = worldloom::kernel::PersistentIdentity{3};
        first.flags = MEMORY_FLAG_PERMANENT;
        first.context_feature_hash = 0x55;
        CHECK(store.InsertMemory(first) == 0);

        auto second = first;
        second.memory_id = 2;
        second.significance = 0.2f;
        second.primary_actor = worldloom::kernel::PersistentIdentity{7};
        second.flags = MEMORY_FLAG_NONE;
        CHECK(store.InsertMemory(second) == 1 && store.IsFull());

        MemoryRetrievalQuery query;
        query.query_actor = worldloom::kernel::PersistentIdentity{3};
        query.query_feature_hash = 0x55;
        const auto top = store.QueryTopK(1, query);
        CHECK(!top.empty() && top[0].slot_idx == 0 && store.GetRecord(top[0].slot_idx)->memory_id == 1);

        auto replacement = second;
        replacement.memory_id = 3;
        replacement.significance = 0.5f;
        CHECK(store.InsertMemory(replacement) == 1 &&
              store.GetRecord(0)->memory_id == 1 &&
              store.GetRecord(1)->memory_id == 3);

        replacement.significance = std::numeric_limits<float>::quiet_NaN();
        CHECK(store.InsertMemory(replacement) == SIZE_MAX && store.Size() == 2);

        store.GetRecord(1)->flags = MEMORY_FLAG_PERMANENT;
        replacement.significance = 1.0f;
        CHECK(store.InsertMemory(replacement) == SIZE_MAX && store.GetRecord(0)->memory_id == 1);

        store.Clear();
        CHECK(store.Size() == 0 && store.GetRecord(0) == nullptr);
        CHECK(store.InsertMemory(first) == 0);
        return consumer::Finish();
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
