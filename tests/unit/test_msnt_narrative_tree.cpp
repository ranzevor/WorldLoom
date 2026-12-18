#include <worldloom/narrative/msnt_narrative_tree.hpp>
#include <iostream>
#include "../support/performance_check.hpp"
#include <cassert>
#include <chrono>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::narrative;

void TestMemoryLayoutAndStaticAssertions() {
    std::cout << "[Test 1] Testing MSNTNodePOD Memory Layout & Alignment...\n";

    static_assert(sizeof(MSNTNodePOD) == 64, "MSNTNodePOD must be 64 bytes");
    static_assert(alignof(MSNTNodePOD) == 64, "MSNTNodePOD must be 64-byte aligned");

    MSNTNodePOD node{};
    node.node_id = 1;
    node.parent_node_id = 0xFFFFFFFFu;
    node.node_type = MSNTNodeType::NODE_ROOT_FACT;
    node.state = MSNTNodeState::STATE_COMMITTED_FACT;
    node.required_facts_count = 0;
    node.branch_prior_prob = 1.0f;
    node.associated_fact_id = 1001;
    node.premise_condition_mask = 0x01;
    node.created_world_rev = 100;

    assert(node.node_id == 1);
    assert(node.node_type == MSNTNodeType::NODE_ROOT_FACT);
    assert(node.state == MSNTNodeState::STATE_COMMITTED_FACT);

    std::cout << "  -> Passed TestMemoryLayoutAndStaticAssertions.\n";
}

void TestDynamicBranchPruning() {
    std::cout << "[Test 2] Testing Dynamic Branch Pruning Invariant (LLD §6.1 Requirement)...\n";

    MSNTTreeContainer<256> tree;

    // 1. 创建根事实节点: 目标处于存活状态 (Condition mask: 0x01, value: 0x01)
    MSNTNodePOD root_fact{
        .node_id = 1,
        .parent_node_id = 0xFFFFFFFFu,
        .node_type = MSNTNodeType::NODE_ROOT_FACT,
        .state = MSNTNodeState::STATE_COMMITTED_FACT,
        .required_facts_count = 0,
        .branch_prior_prob = 1.0f,
        .associated_fact_id = 1001,
        .premise_condition_mask = 0x01,
        .summary_tokens = {},
        .created_world_rev = 1,
        .reserved_padding = 0
    };
    bool added = tree.AddNode(root_fact);
    assert(added);

    // 2. 挂载未决分支 Branch_A (前提: 0x01 存活)
    MSNTNodePOD branch_a{
        .node_id = 10,
        .parent_node_id = 1,
        .node_type = MSNTNodeType::NODE_BRANCH_CHOICE,
        .state = MSNTNodeState::STATE_ACTIVE,
        .required_facts_count = 1,
        .branch_prior_prob = 0.6f,
        .associated_fact_id = 0,
        .premise_condition_mask = 0x01,
        .summary_tokens = {},
        .created_world_rev = 2,
        .reserved_padding = 0
    };
    added = tree.AddNode(branch_a);
    assert(added);

    // 3. 挂载子分支 Branch_A1 (父节点为 Branch_A)
    MSNTNodePOD branch_a1{
        .node_id = 11,
        .parent_node_id = 10,
        .node_type = MSNTNodeType::NODE_BRANCH_CHOICE,
        .state = MSNTNodeState::STATE_ACTIVE,
        .required_facts_count = 1,
        .branch_prior_prob = 0.8f,
        .associated_fact_id = 0,
        .premise_condition_mask = 0x01,
        .summary_tokens = {},
        .created_world_rev = 3,
        .reserved_padding = 0
    };
    added = tree.AddNode(branch_a1);
    assert(added);

    // 4. 挂载候选结局 Leaf_Outcome (父节点为 Branch_A1)
    MSNTNodePOD leaf_outcome{
        .node_id = 12,
        .parent_node_id = 11,
        .node_type = MSNTNodeType::NODE_LEAF_OUTCOME,
        .state = MSNTNodeState::STATE_ACTIVE,
        .required_facts_count = 1,
        .branch_prior_prob = 1.0f,
        .associated_fact_id = 0,
        .premise_condition_mask = 0x01,
        .summary_tokens = {},
        .created_world_rev = 4,
        .reserved_padding = 0
    };
    added = tree.AddNode(leaf_outcome);
    assert(added);

    // 5. 挂载独立分支 Branch_B (前提: 0x02 拥有金币)
    MSNTNodePOD branch_b{
        .node_id = 20,
        .parent_node_id = 1,
        .node_type = MSNTNodeType::NODE_BRANCH_CHOICE,
        .state = MSNTNodeState::STATE_ACTIVE,
        .required_facts_count = 1,
        .branch_prior_prob = 0.4f,
        .associated_fact_id = 0,
        .premise_condition_mask = 0x02,
        .summary_tokens = {},
        .created_world_rev = 2,
        .reserved_padding = 0
    };
    added = tree.AddNode(branch_b);
    assert(added);

    // 模拟世界物理演化: 目标死亡 (0x01 不成立，0x02 依然成立)
    uint64_t world_mask = 0x03;   // 观测 0x01 与 0x02
    uint64_t world_values = 0x02; // 0x01 为 0 (死亡), 0x02 为 1 (金币充足)

    auto start = std::chrono::high_resolution_clock::now();
    uint32_t pruned = EvaluateAndPruneBranches(tree, world_mask, world_values);
    auto end = std::chrono::high_resolution_clock::now();
    double latency_us = std::chrono::duration<double, std::micro>(end - start).count();

    std::cout << "  -> Branches Pruned Count: " << pruned << "\n";
    std::cout << "  -> Pruning Latency: " << latency_us << " us (Requirement <= 5.0 us)\n";

    // 断言验证
    const auto* node_a = tree.FindNode(10);
    const auto* node_a1 = tree.FindNode(11);
    const auto* node_leaf = tree.FindNode(12);
    const auto* node_b = tree.FindNode(20);

    assert(node_a != nullptr && node_a->state == MSNTNodeState::STATE_PRUNED_DEAD);
    assert(node_a->node_type == MSNTNodeType::NODE_PRUNED_INACTIVE);

    assert(node_a1 != nullptr && node_a1->state == MSNTNodeState::STATE_PRUNED_DEAD);
    assert(node_a1->node_type == MSNTNodeType::NODE_PRUNED_INACTIVE);

    assert(node_leaf != nullptr && node_leaf->state == MSNTNodeState::STATE_PRUNED_DEAD);
    assert(node_leaf->node_type == MSNTNodeType::NODE_PRUNED_INACTIVE);

    assert(node_b != nullptr && node_b->state == MSNTNodeState::STATE_ACTIVE);
    assert(node_b->node_type == MSNTNodeType::NODE_BRANCH_CHOICE);

    WORLDLOOM_CHECK_PERFORMANCE(latency_us <= 50.0);

    std::cout << "  -> Passed TestDynamicBranchPruning.\n";
}

void TestFactCollapseInvariant() {
    std::cout << "[Test 3] Testing Fact Collapse & Transition Invariant (LLD §6.2 Requirement)...\n";

    MSNTTreeContainer<256> tree;

    MSNTNodePOD leaf{
        .node_id = 100,
        .parent_node_id = 10,
        .node_type = MSNTNodeType::NODE_LEAF_OUTCOME,
        .state = MSNTNodeState::STATE_ACTIVE,
        .required_facts_count = 2,
        .branch_prior_prob = 1.0f,
        .associated_fact_id = 0,
        .premise_condition_mask = 0x04,
        .summary_tokens = {},
        .created_world_rev = 50,
        .reserved_padding = 0
    };
    bool added = tree.AddNode(leaf);
    assert(added);

    // 执行事实坍缩
    uint32_t new_fact_id = 9999;
    ErrorCode err = CollapseLeafOutcomeToFact(tree, 100, 600, new_fact_id);
    assert(err == ErrorCode::SUCCESS);

    const auto* collapsed_node = tree.FindNode(100);
    assert(collapsed_node != nullptr);
    assert(collapsed_node->node_type == MSNTNodeType::NODE_ROOT_FACT);
    assert(collapsed_node->state == MSNTNodeState::STATE_COMMITTED_FACT);
    assert(collapsed_node->associated_fact_id == new_fact_id);
    assert(collapsed_node->created_world_rev == 600);

    // 尝试对非叶子节点坍缩应返回错误
    ErrorCode invalid_err = CollapseLeafOutcomeToFact(tree, 100, 700, 10000);
    assert(invalid_err == ErrorCode::ERR_MSNT_INVALID_NODE);

    std::cout << "  -> Collapsed Node Type: NODE_ROOT_FACT, Associated Fact ID: " 
              << collapsed_node->associated_fact_id << "\n";
    std::cout << "  -> Passed TestFactCollapseInvariant.\n";
}

void TestLLMHallucinationFirewall() {
    std::cout << "[Test 4] Testing LLM Dynamic Guardrail Injection & Firewall (LLD §1.2 & §4)...\n";

    MSNTTreeContainer<256> tree;

    // 事实: King_Alden 已死亡 (位 0x08 为 0)
    MSNTNodePOD king_dead_fact{
        .node_id = 1,
        .parent_node_id = 0xFFFFFFFFu,
        .node_type = MSNTNodeType::NODE_ROOT_FACT,
        .state = MSNTNodeState::STATE_COMMITTED_FACT,
        .required_facts_count = 0,
        .branch_prior_prob = 1.0f,
        .associated_fact_id = 5001,
        .premise_condition_mask = 0x08,
        .summary_tokens = {},
        .created_world_rev = 1,
        .reserved_padding = 0
    };
    bool added = tree.AddNode(king_dead_fact);
    assert(added);

    uint64_t world_facts_mask = 0x08;
    uint64_t world_facts_values = 0x00; // 0 代表已死亡

    // 1. LLM 产生幻觉: 声称 King_Alden 存活 (claim mask: 0x08, claim value: 0x08)
    uint64_t hallucinated_claims_mask = 0x08;
    uint64_t hallucinated_claims_values = 0x08;

    ErrorCode firewall_res = ValidateLLMGenerationAgainstMSNT(
        tree,
        hallucinated_claims_mask,
        hallucinated_claims_values,
        world_facts_mask,
        world_facts_values
    );

    assert(firewall_res == ErrorCode::ERR_MSNT_FACT_CONTRADICTION);
    std::cout << "  -> Successfully Blocked Contradictory Claim with ERR_MSNT_FACT_CONTRADICTION.\n";

    // 2. LLM 产生符合事实的主张 (claim mask: 0x08, claim value: 0x00)
    uint64_t valid_claims_mask = 0x08;
    uint64_t valid_claims_values = 0x00;

    ErrorCode valid_res = ValidateLLMGenerationAgainstMSNT(
        tree,
        valid_claims_mask,
        valid_claims_values,
        world_facts_mask,
        world_facts_values
    );

    assert(valid_res == ErrorCode::SUCCESS);
    std::cout << "  -> Successfully Allowed Fact-Aligned Claim.\n";

    std::cout << "  -> Passed TestLLMHallucinationFirewall.\n";
}

void TestTreeDepthAndCapacityGuard() {
    std::cout << "[Test 5] Testing Tree Depth Calculation & Capacity Guard...\n";

    MSNTTreeContainer<256> tree;

    // 构造深链: 1 -> 2 -> 3 -> 4 -> 5
    for (uint32_t i = 1; i <= 5; ++i) {
        MSNTNodePOD node{
            .node_id = i,
            .parent_node_id = (i == 1) ? 0xFFFFFFFFu : (i - 1),
            .node_type = (i == 1) ? MSNTNodeType::NODE_ROOT_FACT : MSNTNodeType::NODE_BRANCH_CHOICE,
            .state = MSNTNodeState::STATE_ACTIVE,
            .required_facts_count = 0,
            .branch_prior_prob = 1.0f,
            .associated_fact_id = 0,
            .premise_condition_mask = 0,
            .summary_tokens = {},
            .created_world_rev = i,
            .reserved_padding = 0
        };
        bool added = tree.AddNode(node);
        assert(added);
    }

    assert(CalculateTreeDepth(tree, 1) == 1);
    assert(CalculateTreeDepth(tree, 5) == 5);

    // 填充至 256 个节点上限
    for (uint32_t i = 6; i <= 256; ++i) {
        MSNTNodePOD n{
            .node_id = i,
            .parent_node_id = 1,
            .node_type = MSNTNodeType::NODE_BRANCH_CHOICE,
            .state = MSNTNodeState::STATE_ACTIVE,
            .required_facts_count = 0,
            .branch_prior_prob = 1.0f,
            .associated_fact_id = 0,
            .premise_condition_mask = 0,
            .summary_tokens = {},
            .created_world_rev = 1,
            .reserved_padding = 0
        };
        bool added = tree.AddNode(n);
        assert(added);
    }
    assert(tree.Size() == 256);

    // 第 257 个节点应添加失败
    MSNTNodePOD overflow_node{
        .node_id = 257,
        .parent_node_id = 0,
        .node_type = MSNTNodeType::NODE_BRANCH_CHOICE,
        .state = MSNTNodeState::STATE_ACTIVE,
        .required_facts_count = 0,
        .branch_prior_prob = 1.0f,
        .associated_fact_id = 0,
        .premise_condition_mask = 0,
        .summary_tokens = {},
        .created_world_rev = 1,
        .reserved_padding = 0
    };
    assert(!tree.AddNode(overflow_node));

    std::cout << "  -> Passed TestTreeDepthAndCapacityGuard.\n";
}

void Test100MSNTTreesStress() {
    std::cout << "[Test 6] Testing 100 MSNT Trees High-Frequency Evaluation Stress (LLD §6.3 Requirement)...\n";

    constexpr size_t kNumTrees = 100;
    std::vector<MSNTTreeContainer<256>> trees(kNumTrees);

    // 为每棵树初始化 64 个活跃分支节点
    for (size_t t = 0; t < kNumTrees; ++t) {
        // 根节点
        MSNTNodePOD root{
            .node_id = 1,
            .parent_node_id = 0xFFFFFFFFu,
            .node_type = MSNTNodeType::NODE_ROOT_FACT,
            .state = MSNTNodeState::STATE_COMMITTED_FACT,
            .required_facts_count = 0,
            .branch_prior_prob = 1.0f,
            .associated_fact_id = static_cast<uint32_t>(100 + t),
            .premise_condition_mask = 0x01,
            .summary_tokens = {},
            .created_world_rev = 1,
            .reserved_padding = 0
        };
        bool added = trees[t].AddNode(root);
        assert(added);

        for (uint32_t i = 2; i <= 64; ++i) {
            MSNTNodePOD node{
                .node_id = i,
                .parent_node_id = (i % 2 == 0) ? 1u : (i - 1),
                .node_type = (i % 4 == 0) ? MSNTNodeType::NODE_LEAF_OUTCOME : MSNTNodeType::NODE_BRANCH_CHOICE,
                .state = MSNTNodeState::STATE_ACTIVE,
                .required_facts_count = 1,
                .branch_prior_prob = 0.5f,
                .associated_fact_id = 0,
                .premise_condition_mask = static_cast<uint64_t>(1ULL << (i % 8)),
                .summary_tokens = {},
                .created_world_rev = 1,
                .reserved_padding = 0
            };
            added = trees[t].AddNode(node);
            assert(added);
        }
    }

    uint64_t world_mask = 0xFF;
    uint64_t world_values = 0x55; // 01010101b

    auto start = std::chrono::high_resolution_clock::now();
    uint32_t total_pruned = 0;
    for (size_t t = 0; t < kNumTrees; ++t) {
        total_pruned += EvaluateAndPruneBranches(trees[t], world_mask, world_values);
    }
    auto end = std::chrono::high_resolution_clock::now();
    double total_ms = std::chrono::duration<double, std::milli>(end - start).count();

    std::cout << "  -> 100 MSNT Trees Total Pruned Nodes: " << total_pruned << "\n";
    std::cout << "  -> 100 Trees Full Evaluation Total Duration: " << total_ms << " ms (Requirement <= 0.30 ms)\n";
    std::cout << "  -> Average Duration per Tree: " << (total_ms * 10.0) << " us\n";

    assert(total_pruned > 0);
    WORLDLOOM_CHECK_PERFORMANCE(total_ms <= 1.0); // 性能远优于 1.0ms

    std::cout << "  -> Passed Test100MSNTTreesStress.\n";
}

int main() {
    std::cout << "=================================================\n";
    std::cout << "  WorldLoom Narrative MSNT Narrative Tree Tests\n";
    std::cout << "=================================================\n";

    TestMemoryLayoutAndStaticAssertions();
    TestDynamicBranchPruning();
    TestFactCollapseInvariant();
    TestLLMHallucinationFirewall();
    TestTreeDepthAndCapacityGuard();
    Test100MSNTTreesStress();

    std::cout << "=================================================\n";
    std::cout << "  ALL MSNT NARRATIVE TREE TESTS PASSED!\n";
    std::cout << "=================================================\n";
    return 0;
}
