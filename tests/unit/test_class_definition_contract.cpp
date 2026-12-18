#include "worldloom/kernel/class_revision.hpp"

#include <array>
#include <atomic>
#include <cassert>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

using namespace worldloom::core;
using namespace worldloom::kernel;

using Registry = ClassRevisionRegistry<4096>;

ClassRevisionPOD Root(u32 id, std::string_view name) {
    ClassRevisionPOD revision{};
    revision.class_id = id;
    revision.mro_count = 1;
    revision.mro_sequence[0] = id;
    revision.revision_hash = SHA256::Hash(name).bytes;
    return revision;
}

void Register(Registry& registry, const ClassRevisionPOD& revision) {
    assert(registry.RegisterRevision(revision) == ErrorCode::SUCCESS);
}

void TestRegistrationConflicts() {
    ClassRevisionRegistry<3> registry;
    auto original = Root(1, "registered");
    assert(registry.RegisterRevision(original) == ErrorCode::SUCCESS);
    auto equivalent = original;
    equivalent.created_tick = 99;
    equivalent.alignment_pad = 0xffffffff;
    equivalent.reserved_padding.fill(0xa5);
    equivalent.direct_parents[7] = 999;
    equivalent.mro_sequence[15] = 999;
    assert(registry.RegisterRevision(equivalent) == ErrorCode::SUCCESS);
    assert(registry.GetCount() == 1);
    assert(registry.FindLatestByClassId(0) == nullptr);
    assert(registry.FindLatestByClassId(9001) == nullptr);

    std::array<ClassRevisionPOD, 7> conflicts;
    conflicts.fill(original);
    conflicts[0].class_id = 2;
    conflicts[1].flags = 1;
    conflicts[2].parent_count = 1;
    conflicts[2].direct_parents[0] = 2;
    conflicts[3].trait_count = 1;
    conflicts[4].mro_count = 2;
    conflicts[4].mro_sequence[1] = 2;
    conflicts[5].mro_sequence[0] = 2;
    conflicts[6].component_mask.SetBit(3);
    for (const auto& conflict : conflicts) {
        assert(registry.RegisterRevision(conflict) == ErrorCode::ERR_CLASS_REVISION_CONTENT_CONFLICT);
        assert(registry.GetCount() == 1);
        assert(std::memcmp(registry.FindByHash(original.revision_hash), &original, sizeof(original)) == 0);
    }
    auto oversized = Root(2, "oversized");
    oversized.mro_count = 17;
    assert(registry.RegisterRevision(oversized) == ErrorCode::ERR_COMPILER_SCHEMA_VALIDATION_FAIL);
    oversized.mro_count = 1;
    oversized.parent_count = 9;
    assert(registry.RegisterRevision(oversized) == ErrorCode::ERR_COMPILER_SCHEMA_VALIDATION_FAIL);
    auto legacy = Root(2, "legacy");
    legacy.mro_count = 0;
    assert(registry.RegisterRevision(legacy) == ErrorCode::SUCCESS);
    assert(registry.FindByHash(legacy.revision_hash) != nullptr);
    auto third = Root(3, "third");
    assert(registry.RegisterRevision(third) == ErrorCode::SUCCESS);
    assert(registry.RegisterRevision(original) == ErrorCode::SUCCESS);
    assert(registry.RegisterRevision(conflicts[0]) == ErrorCode::ERR_CLASS_REVISION_CONTENT_CONFLICT);
    assert(registry.RegisterRevision(Root(4, "full")) == ErrorCode::ERR_COMPILER_SCHEMA_VALIDATION_FAIL);
    assert(registry.GetCount() == 3);
}

void TestC3BoundsAndInvalidSources() {
    std::array<u32, 17> chain{};
    for (u32 i = 0; i < chain.size(); ++i) chain[i] = i + 1;
    const std::array<u32, 1> parent{1};
    auto lookup = [&](u32) { return std::span<const u32>(chain).first(15); };
    auto result = ComputeC3Linearization(100, parent, lookup);
    assert(result.success && result.count == 16);
    assert(!ComputeC3Linearization(100, parent, [&](u32) { return std::span<const u32>(chain).first(16); }).success);
    assert(!ComputeC3Linearization(100, parent, [&](u32) { return std::span<const u32>(chain); }).success);
    assert(!ComputeC3Linearization(100, parent, [&](u32) { return std::span<const u32>(chain).subspan(1); }).success);
    assert(!ComputeC3Linearization(100, std::array<u32, 2>{1, 1}, lookup).success);

    chain[2] = 100;
    result = ComputeC3Linearization(100, parent, lookup);
    assert(!result.success && result.error_code == ErrorCode::ERR_MRO_CYCLIC_INHERITANCE);
    chain[2] = 1;
    assert(!ComputeC3Linearization(100, parent, lookup).success);
    assert(!ComputeC3Linearization(100, parent, [](u32) -> std::span<const u32> {
        throw std::runtime_error("MRO unavailable");
    }).success);
    assert(ComputeC3Linearization(100, std::span<const u32>{}, lookup).success);

    const std::array<u32, 1> maximum_id{std::numeric_limits<u32>::max()};
    result = ComputeC3Linearization(100, maximum_id, [&](u32) { return std::span<const u32>(maximum_id); });
    assert(result.success && result.sequence[1] == maximum_id[0]);
}

void TestConcurrentPublishedSnapshots() {
    auto registry = std::make_unique<Registry>();
    auto first = Root(1, "0");
    first.created_tick = 1;
    Register(*registry, first);
    std::atomic<bool> start{false};
    std::array<std::thread, 4> readers;
    for (auto& reader : readers) {
        reader = std::thread([&] {
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            for (u32 i = 0; i < 20000; ++i) {
                const auto count = registry->GetCount();
                const auto* revision = registry->FindLatestByClassId(1, count);
                assert(revision != nullptr && revision->created_tick == count);
                assert(registry->FindByHash(revision->revision_hash) == revision);
            }
        });
    }
    start.store(true, std::memory_order_release);
    for (u32 i = 1; i < 1000; ++i) {
        auto revision = Root(1, std::to_string(i));
        revision.created_tick = i + 1;
        Register(*registry, revision);
    }
    for (auto& reader : readers) reader.join();
    assert(registry->GetCount() == 1000);
}

int main() {
    TestRegistrationConflicts();
    TestC3BoundsAndInvalidSources();
    TestConcurrentPublishedSnapshots();
    std::cout << "status=passed suite=class_definition_contract scenarios=3\n";
}
