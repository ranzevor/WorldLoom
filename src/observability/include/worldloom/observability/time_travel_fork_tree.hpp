#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/kernel/world_values.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace worldloom::observability {

using namespace worldloom::core;

enum class BranchStatus : u32 {
    BRANCH_UNUSED     = 0x0000,
    BRANCH_SIMULATING = 0x0001,
    BRANCH_FROZEN     = 0x0002,
    BRANCH_MERGED     = 0x0003,
    BRANCH_PRUNED     = 0x0004
};

struct WorldBranchNode {
    kernel::WorldAddress address{};
    kernel::WorldAddress parent_address{};
    kernel::Revision fork_revision{0};
    kernel::WorldTime fork_time{0};
    kernel::Revision head_revision{0};
    kernel::WorldTime head_time{0};
    BranchStatus status{BranchStatus::BRANCH_UNUSED};
    kernel::WorldTime max_time_budget{3600};
    u32 dirty_entity_count{0};
    std::optional<kernel::WorldCheckpoint> fork_base_checkpoint;
    std::optional<kernel::WorldCheckpoint> head_checkpoint;
};

/**
 * @brief WorldRuntime-integrated time-travel fork tree manager.
 *
 * Manages real kernel::WorldAddress branches backed by kernel::WorldCheckpoint
 * snapshots, enforcing causal ancestry, budget bounds, and leaf-to-root pruning.
 */
class WorldBranchForkTree {
public:
    WorldBranchForkTree() = default;

    void Clear() noexcept {
        trunk_address_ = {};
        nodes_.clear();
    }

    [[nodiscard]] ErrorCode InitTrunk(const kernel::WorldRuntime& trunk_runtime) {
        const auto addr = trunk_runtime.GetAddress();
        if (!addr.IsValid()) return ErrorCode::ERR_WORLD_INVALID_ID;
        const auto cp = trunk_runtime.ExportCheckpoint();
        WorldBranchNode trunk{};
        trunk.address = addr;
        trunk.parent_address = addr;
        trunk.fork_revision = cp.revision;
        trunk.fork_time = cp.time;
        trunk.head_revision = cp.revision;
        trunk.head_time = cp.time;
        trunk.status = BranchStatus::BRANCH_SIMULATING;
        trunk.max_time_budget = (std::numeric_limits<kernel::WorldTime>::max)();
        trunk.fork_base_checkpoint = cp;
        trunk.head_checkpoint = cp;
        trunk_address_ = addr;
        nodes_.clear();
        nodes_.emplace(addr, std::move(trunk));
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] ErrorCode ForkBranch(
        const kernel::WorldRuntime& parent_runtime,
        u64 new_branch_id,
        kernel::WorldTime time_budget = 3600
    ) {
        const auto parent_addr = parent_runtime.GetAddress();
        if (!parent_addr.IsValid() || new_branch_id == 0) return ErrorCode::ERR_WORLD_INVALID_ID;
        const auto pit = nodes_.find(parent_addr);
        if (pit == nodes_.end() ||
            (pit->second.status != BranchStatus::BRANCH_SIMULATING &&
             pit->second.status != BranchStatus::BRANCH_FROZEN)) {
            return ErrorCode::ERR_WORLD_INVALID_ID;
        }
        const kernel::WorldAddress child_addr{parent_addr.world_id, new_branch_id};
        if (child_addr == parent_addr || nodes_.contains(child_addr)) {
            return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
        }

        const auto parent_cp = parent_runtime.ExportCheckpoint();
        WorldBranchNode node{};
        node.address = child_addr;
        node.parent_address = parent_addr;
        node.fork_revision = parent_cp.revision;
        node.fork_time = parent_cp.time;
        node.head_revision = parent_cp.revision;
        node.head_time = parent_cp.time;
        node.status = BranchStatus::BRANCH_SIMULATING;
        node.max_time_budget = time_budget;
        node.fork_base_checkpoint = parent_cp;
        node.head_checkpoint = parent_cp;
        nodes_.emplace(child_addr, std::move(node));
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] ErrorCode SyncBranchHead(const kernel::WorldRuntime& branch_runtime) {
        const auto addr = branch_runtime.GetAddress();
        const auto it = nodes_.find(addr);
        if (it == nodes_.end() || it->second.status != BranchStatus::BRANCH_SIMULATING) {
            return ErrorCode::ERR_WORLD_INVALID_ID;
        }
        const auto cp = branch_runtime.ExportCheckpoint();
        if (cp.time < it->second.head_time) return ErrorCode::ERR_WORLD_TIME_REGRESSION;
        if (addr != trunk_address_ && (cp.time - it->second.fork_time) > it->second.max_time_budget) {
            it->second.status = BranchStatus::BRANCH_FROZEN;
            return ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED;
        }
        it->second.head_revision = cp.revision;
        it->second.head_time = cp.time;
        it->second.head_checkpoint = cp;
        if (it->second.fork_base_checkpoint.has_value()) {
            it->second.dirty_entity_count = CountDirtyEntities(
                *it->second.fork_base_checkpoint, cp);
        }
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] bool FreezeBranch(kernel::WorldAddress addr) noexcept {
        const auto it = nodes_.find(addr);
        if (it == nodes_.end() || addr == trunk_address_ ||
            it->second.status != BranchStatus::BRANCH_SIMULATING) {
            return false;
        }
        it->second.status = BranchStatus::BRANCH_FROZEN;
        return true;
    }

    [[nodiscard]] bool MarkBranchMerged(kernel::WorldAddress addr) noexcept {
        const auto it = nodes_.find(addr);
        if (it == nodes_.end() || addr == trunk_address_) return false;
        if (it->second.status != BranchStatus::BRANCH_SIMULATING &&
            it->second.status != BranchStatus::BRANCH_FROZEN) {
            return false;
        }
        it->second.status = BranchStatus::BRANCH_MERGED;
        return true;
    }

    [[nodiscard]] bool PruneBranch(kernel::WorldAddress addr) noexcept {
        const auto it = nodes_.find(addr);
        if (it == nodes_.end() || addr == trunk_address_ ||
            it->second.status == BranchStatus::BRANCH_PRUNED) {
            return false;
        }
        for (const auto& [cid, child] : nodes_) {
            if (cid != addr && child.parent_address == addr &&
                child.status != BranchStatus::BRANCH_PRUNED &&
                child.status != BranchStatus::BRANCH_UNUSED) {
                return false;
            }
        }
        it->second.status = BranchStatus::BRANCH_PRUNED;
        it->second.dirty_entity_count = 0;
        it->second.fork_base_checkpoint.reset();
        it->second.head_checkpoint.reset();
        return true;
    }

    [[nodiscard]] const WorldBranchNode* GetNode(kernel::WorldAddress addr) const noexcept {
        const auto it = nodes_.find(addr);
        return it == nodes_.end() ? nullptr : &it->second;
    }

    [[nodiscard]] kernel::WorldAddress TrunkAddress() const noexcept { return trunk_address_; }

    [[nodiscard]] usize ActiveBranchCount() const noexcept {
        usize cnt = 0;
        for (const auto& [addr, n] : nodes_) {
            (void)addr;
            if (n.status == BranchStatus::BRANCH_SIMULATING || n.status == BranchStatus::BRANCH_FROZEN) {
                ++cnt;
            }
        }
        return cnt;
    }

    [[nodiscard]] std::vector<kernel::WorldAddress> GetAncestorChain(kernel::WorldAddress addr) const {
        std::vector<kernel::WorldAddress> chain;
        kernel::WorldAddress curr = addr;
        for (usize guard = 0; guard <= nodes_.size(); ++guard) {
            const auto it = nodes_.find(curr);
            if (it == nodes_.end() || it->second.status == BranchStatus::BRANCH_PRUNED) break;
            chain.push_back(curr);
            if (curr == it->second.parent_address) break;
            curr = it->second.parent_address;
        }
        return chain;
    }

    [[nodiscard]] std::optional<kernel::WorldAddress> FindLowestCommonAncestor(
        kernel::WorldAddress a,
        kernel::WorldAddress b
    ) const {
        const auto chain_a = GetAncestorChain(a);
        const auto chain_b = GetAncestorChain(b);
        for (const auto& candidate : chain_a) {
            if (std::find(chain_b.begin(), chain_b.end(), candidate) != chain_b.end()) {
                return candidate;
            }
        }
        return std::nullopt;
    }

private:
    [[nodiscard]] static u32 CountDirtyEntities(
        const kernel::WorldCheckpoint& base,
        const kernel::WorldCheckpoint& head
    ) noexcept {
        u32 dirty = 0;
        for (const auto& [id, ent] : head.entities) {
            const auto bit = base.entities.find(id);
            if (bit == base.entities.end() || !(bit->second == ent)) ++dirty;
        }
        for (const auto& [id, ent] : base.entities) {
            (void)ent;
            if (!head.entities.contains(id)) ++dirty;
        }
        return dirty;
    }

    kernel::WorldAddress trunk_address_{};
    std::map<kernel::WorldAddress, WorldBranchNode> nodes_;
};

} // namespace worldloom::observability
