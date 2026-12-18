#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/handle.hpp>
#include <array>
#include <span>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cmath>

namespace worldloom::narrative {

using namespace worldloom::core;

enum class MSNTNodeType : uint8_t {
    NODE_ROOT_FACT       = 0x01, // 客观不可推翻物理事实根节点
    NODE_BRANCH_CHOICE   = 0x02, // 未决剧情选择与冲突分支
    NODE_LEAF_OUTCOME    = 0x03, // 候选结局节点 (满足条件可坍缩)
    NODE_PRUNED_INACTIVE = 0x04  // 物理条件破坏已修剪灭活节点
};

enum class MSNTNodeState : uint8_t {
    STATE_ACTIVE         = 0x01, // 分支活跃正在推演
    STATE_PENDING_COMMIT = 0x02, // 结局已触发等待 OCC 事务提交
    STATE_COMMITTED_FACT = 0x03, // 已坍缩固化为权威事实
    STATE_PRUNED_DEAD    = 0x04  // 已被修剪废弃
};

#pragma pack(push, 1)
struct alignas(64) MSNTNodePOD {
    uint32_t     node_id;                // 节点全局唯一编号 (4B)
    uint32_t     parent_node_id;         // 父节点编号 (根节点为 0xFFFFFFFF) (4B)
    MSNTNodeType node_type;              // 节点类型枚举 (1B)
    MSNTNodeState state;                 // 节点状态枚举 (1B)
    uint16_t     required_facts_count;   // 前置必要事实约束数量 (2B)
    float        branch_prior_prob;      // 分支先验概率分布权重 (4B)
    uint32_t     associated_fact_id;     // 关联的底层物理事实 ID (4B)
    uint64_t     premise_condition_mask; // 前置符号条件位掩码 (8B)
    std::array<uint16_t, 12> summary_tokens; // 剧情梗概紧凑 Token 序列 (24B)
    uint64_t     created_world_rev;      // 节点创建时的世界版本时钟 (8B)
    uint32_t     reserved_padding;       // 对齐填充 (4B)
};
#pragma pack(pop)
static_assert(sizeof(MSNTNodePOD) == 64, "MSNTNodePOD must be exactly 64 bytes");
static_assert(alignof(MSNTNodePOD) == 64, "MSNTNodePOD must have 64-byte alignment");

template <uint32_t kMaxNodes = 256>
class alignas(64) MSNTTreeContainer {
public:
    MSNTTreeContainer() noexcept : count_(0) {
        nodes_.fill(MSNTNodePOD{});
    }

    [[nodiscard]] const MSNTNodePOD* FindNode(uint32_t node_id) const noexcept {
        for (uint32_t i = 0; i < count_; ++i) {
            if (nodes_[i].node_id == node_id) return &nodes_[i];
        }
        return nullptr;
    }

    [[nodiscard]] MSNTNodePOD* FindNodeMut(uint32_t node_id) noexcept {
        for (uint32_t i = 0; i < count_; ++i) {
            if (nodes_[i].node_id == node_id) return &nodes_[i];
        }
        return nullptr;
    }

    [[nodiscard]] bool AddNode(const MSNTNodePOD& node) noexcept {
        if (count_ >= kMaxNodes) return false;
        nodes_[count_++] = node;
        return true;
    }

    [[nodiscard]] std::span<const MSNTNodePOD> GetNodes() const noexcept {
        return std::span<const MSNTNodePOD>(nodes_.data(), count_);
    }

    [[nodiscard]] std::span<MSNTNodePOD> GetNodesMut() noexcept {
        return std::span<MSNTNodePOD>(nodes_.data(), count_);
    }

    [[nodiscard]] uint32_t Size() const noexcept { return count_; }
    void Clear() noexcept { count_ = 0; }

private:
    std::array<MSNTNodePOD, kMaxNodes> nodes_;
    uint32_t count_;
};

// 递归修剪特定子树
template <uint32_t kMaxNodes = 256>
void PruneBranchSubtree(MSNTTreeContainer<kMaxNodes>& tree, uint32_t root_node_id) noexcept {
    auto nodes = tree.GetNodesMut();
    size_t count = nodes.size();

    for (size_t i = 0; i < count; ++i) {
        if (nodes[i].node_id == root_node_id) {
            nodes[i].node_type = MSNTNodeType::NODE_PRUNED_INACTIVE;
            nodes[i].state = MSNTNodeState::STATE_PRUNED_DEAD;
            break;
        }
    }

    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t i = 0; i < count; ++i) {
            auto& node = nodes[i];
            if (node.state != MSNTNodeState::STATE_PRUNED_DEAD && node.parent_node_id != 0xFFFFFFFFu) {
                const auto* parent = tree.FindNode(node.parent_node_id);
                if (parent != nullptr && parent->state == MSNTNodeState::STATE_PRUNED_DEAD) {
                    node.node_type = MSNTNodeType::NODE_PRUNED_INACTIVE;
                    node.state = MSNTNodeState::STATE_PRUNED_DEAD;
                    changed = true;
                }
            }
        }
    }
}

// 依据物理事实对分支进行评估与单遍级联修剪
template <uint32_t kMaxNodes = 256>
uint32_t EvaluateAndPruneBranches(
    MSNTTreeContainer<kMaxNodes>& tree,
    uint64_t current_world_state_mask,
    uint64_t current_world_state_values
) noexcept {
    uint32_t pruned_count = 0;
    auto nodes = tree.GetNodesMut();
    size_t count = nodes.size();

    // 1. 快速标记直接物理条件失效的活跃节点
    for (size_t i = 0; i < count; ++i) {
        auto& node = nodes[i];
        if (node.state != MSNTNodeState::STATE_ACTIVE) continue;

        if (node.node_type == MSNTNodeType::NODE_BRANCH_CHOICE || 
            node.node_type == MSNTNodeType::NODE_LEAF_OUTCOME) {
            
            uint64_t mask = node.premise_condition_mask;
            if (mask != 0 && ((current_world_state_values & mask) != (current_world_state_mask & mask))) {
                node.node_type = MSNTNodeType::NODE_PRUNED_INACTIVE;
                node.state = MSNTNodeState::STATE_PRUNED_DEAD;
                pruned_count++;
            }
        }
    }

    // 2. 级联向下修剪所有失效分支的后代节点
    bool changed = (pruned_count > 0);
    while (changed) {
        changed = false;
        for (size_t i = 0; i < count; ++i) {
            auto& node = nodes[i];
            if (node.state != MSNTNodeState::STATE_PRUNED_DEAD && node.parent_node_id != 0xFFFFFFFFu) {
                const auto* parent = tree.FindNode(node.parent_node_id);
                if (parent != nullptr && parent->state == MSNTNodeState::STATE_PRUNED_DEAD) {
                    node.node_type = MSNTNodeType::NODE_PRUNED_INACTIVE;
                    node.state = MSNTNodeState::STATE_PRUNED_DEAD;
                    pruned_count++;
                    changed = true;
                }
            }
        }
    }

    return pruned_count;
}

// 事实坍缩算子：将候选结局固化为不可推翻的事实根节点
template <uint32_t kMaxNodes = 256>
[[nodiscard]] ErrorCode CollapseLeafOutcomeToFact(
    MSNTTreeContainer<kMaxNodes>& tree,
    uint32_t leaf_node_id,
    uint64_t current_tick,
    uint32_t new_fact_id
) noexcept {
    auto* leaf = tree.FindNodeMut(leaf_node_id);
    if (leaf == nullptr || leaf->node_type != MSNTNodeType::NODE_LEAF_OUTCOME) {
        return ErrorCode::ERR_MSNT_INVALID_NODE;
    }

    if (leaf->state != MSNTNodeState::STATE_ACTIVE && leaf->state != MSNTNodeState::STATE_PENDING_COMMIT) {
        return ErrorCode::ERR_MSNT_INVALID_NODE;
    }

    // 1. 将叶节点置为待提交状态
    leaf->state = MSNTNodeState::STATE_PENDING_COMMIT;

    // 2. 固化叶节点为新的客观物理事实根节点
    leaf->node_type = MSNTNodeType::NODE_ROOT_FACT;
    leaf->state = MSNTNodeState::STATE_COMMITTED_FACT;
    leaf->associated_fact_id = new_fact_id;
    leaf->created_world_rev = current_tick;

    return ErrorCode::SUCCESS;
}

// 大模型生成内容硬边界防御门禁 (LLM Hallucination Firewall)
template <uint32_t kMaxNodes = 256>
[[nodiscard]] ErrorCode ValidateLLMGenerationAgainstMSNT(
    const MSNTTreeContainer<kMaxNodes>& tree,
    uint64_t generated_claims_mask,
    uint64_t generated_claims_values,
    uint64_t world_facts_mask,
    uint64_t world_facts_values
) noexcept {
    // 1. 检验大模型生成主张是否与底层权威事实冲突
    uint64_t overlap_mask = generated_claims_mask & world_facts_mask;
    if ((generated_claims_values & overlap_mask) != (world_facts_values & overlap_mask)) {
        return ErrorCode::ERR_MSNT_FACT_CONTRADICTION;
    }

    // 2. 检验大模型生成主张是否与树上已固化的所有 ROOT_FACT 事实根节点相符
    auto nodes = tree.GetNodes();
    for (const auto& node : nodes) {
        if (node.node_type == MSNTNodeType::NODE_ROOT_FACT && 
            node.state == MSNTNodeState::STATE_COMMITTED_FACT) {
            
            uint64_t fact_mask = node.premise_condition_mask;
            uint64_t claim_overlap = generated_claims_mask & fact_mask;
            if (claim_overlap != 0) {
                if ((generated_claims_values & claim_overlap) != (world_facts_values & claim_overlap)) {
                    return ErrorCode::ERR_MSNT_FACT_CONTRADICTION;
                }
            }
        }
    }

    return ErrorCode::SUCCESS;
}

// 树深度计算与层级硬限制门禁 (Depth Guard <= 8)
template <uint32_t kMaxNodes = 256>
[[nodiscard]] uint32_t CalculateTreeDepth(
    const MSNTTreeContainer<kMaxNodes>& tree,
    uint32_t node_id
) noexcept {
    uint32_t depth = 1;
    uint32_t current_id = node_id;

    while (true) {
        const auto* node = tree.FindNode(current_id);
        if (node == nullptr || node->parent_node_id == 0xFFFFFFFFu) {
            break;
        }
        current_id = node->parent_node_id;
        depth++;
        if (depth > 64) break; // 环路防御
    }

    return depth;
}

} // namespace worldloom::narrative
