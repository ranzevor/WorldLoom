/**
 * @file test_csr_graph.cpp
 * @brief Conformance Test Suite for Dynamic CSR Graph & RelationCsrGraph
 */

#include <worldloom/kernel/csr_graph.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <cassert>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <vector>

using namespace worldloom;
using namespace worldloom::kernel;

namespace {

struct TestEdgePayload {
    u32 kind = 0;
    f32 weight = 1.0f;
};

void TestDynamicCsrSymmetryAndBfs() {
    std::cout << "[Test] Running TestDynamicCsrSymmetryAndBfs...\n";

    DynamicCsrGraph<TestEdgePayload> graph;
    std::vector<DynamicEdgeInput<TestEdgePayload>> edges = {
        {1, 42, {10, 1.0f}},
        {2, 42, {10, 2.0f}},
        {42, 77, {20, 0.5f}},
        {77, 1000000001ULL, {20, 1.5f}},
        {1, 77, {99, 9.0f}}, // distracter kind
    };

    assert(graph.BuildFromEdges(edges));
    assert(graph.NodeCount() == 5);
    assert(graph.EdgeCount() == 5);

    const auto out1 = graph.GetOutgoingTargets(1);
    const auto out1_p = graph.GetOutgoingPayloads(1);
    assert(out1.size() == 2 && out1_p.size() == 2);

    const auto in42 = graph.GetIncomingSources(42);
    const auto in42_p = graph.GetIncomingPayloads(42);
    assert(in42.size() == 2 && in42_p.size() == 2);
    assert((in42[0] == 1 && in42[1] == 2) || (in42[0] == 2 && in42[1] == 1));

    const auto path = graph.FindShortestPath(1, 1000000001ULL, [](const TestEdgePayload& p) {
        return p.kind == 10 || p.kind == 20;
    });
    assert(path.size() == 4);
    assert(path[0] == 1 && path[1] == 42 && path[2] == 77 && path[3] == 1000000001ULL);

    const auto self_path = graph.FindShortestPath(42, 42, [](const TestEdgePayload&) { return true; });
    assert(self_path.size() == 1 && self_path[0] == 42);

    const auto no_path = graph.FindShortestPath(1000000001ULL, 1, [](const TestEdgePayload&) { return true; });
    assert(no_path.empty());

    std::cout << "  -> Passed TestDynamicCsrSymmetryAndBfs.\n";
}

void TestRelationCsrGraphIntegration() {
    std::cout << "[Test] Running TestRelationCsrGraphIntegration...\n";

    RelationState state;
    state.options.limits.source = {"test.csr", 1, 1};
    RelationTypeDefinition alliance{};
    alliance.key = RelationTypeKey{1, 1};
    alliance.meaning = "alliance";
    alliance.source = {"test.csr", 1, 1};
    alliance.roles = {RelationRoleDefinition{1, "member", 0, 2, false}};
    state.options.types.emplace(alliance.key, alliance);

    const PersistentIdentity e1{101}, e2{202}, e3{303};

    RelationFact f12{};
    f12.spec.type = RelationTypeKey{1, 1};
    f12.spec.begin = 10;
    f12.spec.endpoints = {{1, e1}, {1, e2}};
    f12.spec.attributes.emplace(50, PropertyValue(0.75));
    state.facts.emplace(RelationIdentity{1}, f12);

    RelationFact f23{};
    f23.spec.type = RelationTypeKey{1, 1};
    f23.spec.begin = 20;
    f23.spec.planned_end = 100;
    f23.spec.endpoints = {{1, e2}, {1, e3}};
    state.facts.emplace(RelationIdentity{2}, f23);

    RelationCsrGraph csr_t15;
    assert(csr_t15.BuildFromRelationState(state, 15, 50));
    assert(csr_t15.ActiveFactCount() == 1);
    assert(csr_t15.HasRelationBetween(e1, e2, RelationTypeKey{1, 1}));
    assert(!csr_t15.HasRelationBetween(e2, e3, RelationTypeKey{1, 1}));
    const auto edges_e1 = csr_t15.QueryNeighbors(e1, RelationTypeKey{1, 1});
    assert(edges_e1.size() == 1 && edges_e1[0].weight.has_value() && *edges_e1[0].weight == 0.75);

    RelationCsrGraph csr_t50;
    assert(csr_t50.BuildFromRelationState(state, 50, 50));
    assert(csr_t50.ActiveFactCount() == 2);
    const auto path = csr_t50.FindShortestPath(e1, e3, RelationTypeKey{1, 1});
    assert(path.size() == 3 && path[0] == e1 && path[1] == e2 && path[2] == e3);

    RelationCsrGraph csr_t100;
    assert(csr_t100.BuildFromRelationState(state, 100, 50));
    assert(csr_t100.ActiveFactCount() == 1);

    std::cout << "  -> Passed TestRelationCsrGraphIntegration.\n";
}

void TestLargeScaleDenseGraphStress() {
    std::cout << "[Test] Running TestLargeScaleDenseGraphStress (100,000 nodes, 500,000 edges)...\n";

    constexpr u32 kNodes = 100000;
    constexpr u32 kEdges = 500000;

    DynamicCsrGraph<u32> graph;
    std::vector<DynamicEdgeInput<u32>> edges;
    edges.reserve(kEdges);
    for (u32 i = 0; i < kEdges; ++i) {
        const u64 src = (i % kNodes) + 1;
        const u64 dst = ((i * 7 + 13) % kNodes) + 1;
        edges.push_back({src, dst, i});
    }

    const auto t0 = std::chrono::high_resolution_clock::now();
    assert(graph.BuildFromEdges(edges));
    const auto t1 = std::chrono::high_resolution_clock::now();
    assert(graph.EdgeCount() == kEdges);

    u64 acc = 0;
    const auto s0 = std::chrono::high_resolution_clock::now();
    for (const u64 nid : graph.NodeIds()) {
        for (const u64 dst : graph.GetOutgoingTargets(nid)) {
            acc += dst;
        }
    }
    const auto s1 = std::chrono::high_resolution_clock::now();
    assert(acc > 0);
    std::cout << "  -> Built in "
              << std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count()
              << " ms, scanned in "
              << std::chrono::duration_cast<std::chrono::microseconds>(s1 - s0).count()
              << " us.\n";
}

} // namespace

int main() {
    std::cout << "=================================================\n";
    std::cout << "  WorldLoom Kernel Dynamic CSR Graph Tests\n";
    std::cout << "=================================================\n";

    TestDynamicCsrSymmetryAndBfs();
    TestRelationCsrGraphIntegration();
    TestLargeScaleDenseGraphStress();

    std::cout << "=================================================\n";
    std::cout << "  ALL CSR GRAPH TESTS PASSED!\n";
    std::cout << "=================================================\n";
    return 0;
}
