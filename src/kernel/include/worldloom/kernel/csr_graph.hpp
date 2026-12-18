#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_relations.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <queue>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace worldloom::kernel {

/**
 * @brief Generic edge input for building a DynamicCsrGraph over arbitrary u64 node IDs.
 */
template <typename TEdgePayload>
struct DynamicEdgeInput {
    u64 src = 0;
    u64 dst = 0;
    TEdgePayload payload{};
};

/**
 * @brief Heap-backed bi-directional Compressed Sparse Row (CSR) graph over dynamic u64 node IDs.
 *
 * Replaces fixed-capacity static arrays and hardcoded domain enums with unbounded,
 * cache-contiguous outgoing/incoming slices built in O(V + E).
 */
template <typename TEdgePayload>
class DynamicCsrGraph {
public:
    using EdgeInput = DynamicEdgeInput<TEdgePayload>;

    void Clear() noexcept {
        node_ids_.clear();
        id_to_dense_.clear();
        out_offsets_.clear();
        in_offsets_.clear();
        out_dst_dense_.clear();
        out_dst_ids_.clear();
        out_payloads_.clear();
        in_src_dense_.clear();
        in_src_ids_.clear();
        in_payloads_.clear();
    }

    [[nodiscard]] usize NodeCount() const noexcept { return node_ids_.size(); }
    [[nodiscard]] usize EdgeCount() const noexcept { return out_dst_ids_.size(); }
    [[nodiscard]] std::span<const u64> NodeIds() const noexcept { return node_ids_; }

    [[nodiscard]] std::optional<u32> FindDenseIndex(u64 node_id) const noexcept {
        const auto it = id_to_dense_.find(node_id);
        if (it == id_to_dense_.end()) return std::nullopt;
        return it->second;
    }

    [[nodiscard]] bool BuildFromEdges(std::span<const EdgeInput> edges) noexcept {
        if (edges.empty()) {
            Clear();
            return true;
        }
        try {
            DynamicCsrGraph candidate;
            candidate.node_ids_.reserve(edges.size() * 2);
            for (const auto& edge : edges) {
                if (!candidate.id_to_dense_.contains(edge.src)) {
                    const u32 idx = static_cast<u32>(candidate.node_ids_.size());
                    candidate.id_to_dense_.emplace(edge.src, idx);
                    candidate.node_ids_.push_back(edge.src);
                }
                if (!candidate.id_to_dense_.contains(edge.dst)) {
                    const u32 idx = static_cast<u32>(candidate.node_ids_.size());
                    candidate.id_to_dense_.emplace(edge.dst, idx);
                    candidate.node_ids_.push_back(edge.dst);
                }
            }

            const usize n = candidate.node_ids_.size();
            const usize m = edges.size();
            std::vector<u32> out_deg(n, 0);
            std::vector<u32> in_deg(n, 0);
            for (const auto& edge : edges) {
                ++out_deg[candidate.id_to_dense_.at(edge.src)];
                ++in_deg[candidate.id_to_dense_.at(edge.dst)];
            }

            candidate.out_offsets_.assign(n + 1, 0);
            candidate.in_offsets_.assign(n + 1, 0);
            for (usize i = 0; i < n; ++i) {
                candidate.out_offsets_[i + 1] = candidate.out_offsets_[i] + out_deg[i];
                candidate.in_offsets_[i + 1] = candidate.in_offsets_[i] + in_deg[i];
            }

            candidate.out_dst_dense_.resize(m);
            candidate.out_dst_ids_.resize(m);
            candidate.out_payloads_.resize(m);
            candidate.in_src_dense_.resize(m);
            candidate.in_src_ids_.resize(m);
            candidate.in_payloads_.resize(m);

            std::vector<u32> out_cur = candidate.out_offsets_;
            std::vector<u32> in_cur = candidate.in_offsets_;
            for (const auto& edge : edges) {
                const u32 s = candidate.id_to_dense_.at(edge.src);
                const u32 d = candidate.id_to_dense_.at(edge.dst);
                const u32 o = out_cur[s]++;
                const u32 i = in_cur[d]++;
                candidate.out_dst_dense_[o] = d;
                candidate.out_dst_ids_[o] = edge.dst;
                candidate.out_payloads_[o] = edge.payload;
                candidate.in_src_dense_[i] = s;
                candidate.in_src_ids_[i] = edge.src;
                candidate.in_payloads_[i] = edge.payload;
            }

            *this = std::move(candidate);
            return true;
        } catch (const std::bad_alloc&) {
            return false;
        }
    }

    [[nodiscard]] std::span<const u64> GetOutgoingTargets(u64 src_id) const noexcept {
        const auto dense = FindDenseIndex(src_id);
        if (!dense) return {};
        const u32 begin = out_offsets_[*dense];
        const u32 end = out_offsets_[*dense + 1];
        return std::span<const u64>(out_dst_ids_.data() + begin, end - begin);
    }

    [[nodiscard]] std::span<const TEdgePayload> GetOutgoingPayloads(u64 src_id) const noexcept {
        const auto dense = FindDenseIndex(src_id);
        if (!dense) return {};
        const u32 begin = out_offsets_[*dense];
        const u32 end = out_offsets_[*dense + 1];
        return std::span<const TEdgePayload>(out_payloads_.data() + begin, end - begin);
    }

    [[nodiscard]] std::span<const u64> GetIncomingSources(u64 dst_id) const noexcept {
        const auto dense = FindDenseIndex(dst_id);
        if (!dense) return {};
        const u32 begin = in_offsets_[*dense];
        const u32 end = in_offsets_[*dense + 1];
        return std::span<const u64>(in_src_ids_.data() + begin, end - begin);
    }

    [[nodiscard]] std::span<const TEdgePayload> GetIncomingPayloads(u64 dst_id) const noexcept {
        const auto dense = FindDenseIndex(dst_id);
        if (!dense) return {};
        const u32 begin = in_offsets_[*dense];
        const u32 end = in_offsets_[*dense + 1];
        return std::span<const TEdgePayload>(in_payloads_.data() + begin, end - begin);
    }

    template <typename Predicate>
    [[nodiscard]] std::vector<u64> FindShortestPath(
        u64 start_id,
        u64 target_id,
        Predicate&& edge_allowed
    ) const {
        if (!FindDenseIndex(start_id) || !FindDenseIndex(target_id)) return {};
        if (start_id == target_id) return {start_id};

        const usize n = node_ids_.size();
        const u32 start_dense = *FindDenseIndex(start_id);
        const u32 target_dense = *FindDenseIndex(target_id);
        std::vector<u32> parent(n, UINT32_MAX);
        std::queue<u32> q;
        parent[start_dense] = start_dense;
        q.push(start_dense);

        while (!q.empty()) {
            const u32 curr = q.front();
            q.pop();
            if (curr == target_dense) {
                std::vector<u64> rev;
                u32 walk = target_dense;
                while (true) {
                    rev.push_back(node_ids_[walk]);
                    if (walk == start_dense) break;
                    walk = parent[walk];
                }
                std::reverse(rev.begin(), rev.end());
                return rev;
            }
            const u32 begin = out_offsets_[curr];
            const u32 end = out_offsets_[curr + 1];
            for (u32 idx = begin; idx < end; ++idx) {
                if (!edge_allowed(out_payloads_[idx])) continue;
                const u32 next = out_dst_dense_[idx];
                if (parent[next] == UINT32_MAX) {
                    parent[next] = curr;
                    q.push(next);
                }
            }
        }
        return {};
    }

private:
    std::vector<u64> node_ids_;
    std::unordered_map<u64, u32> id_to_dense_;
    std::vector<u32> out_offsets_;
    std::vector<u32> in_offsets_;
    std::vector<u32> out_dst_dense_;
    std::vector<u64> out_dst_ids_;
    std::vector<TEdgePayload> out_payloads_;
    std::vector<u32> in_src_dense_;
    std::vector<u64> in_src_ids_;
    std::vector<TEdgePayload> in_payloads_;
};

/**
 * @brief Schema-driven CSR edge record bound directly to WorldRelations facts.
 */
struct RelationCsrEdge {
    RelationIdentity relation_id{};
    RelationTypeKey type{};
    u64 self_role_id = 0;
    u64 peer_role_id = 0;
    PersistentIdentity peer{};
    WorldTime begin = 0;
    std::optional<WorldTime> planned_end;
    std::optional<f64> weight;
};

/**
 * @brief WorldRuntime / RelationState CSR acceleration index.
 *
 * Indexes active RelationFacts from RelationState, WorldSnapshot, or WorldRuntime into
 * contiguous O(1) adjacency slices keyed by PersistentIdentity and schema RelationTypeKey.
 */
class RelationCsrGraph {
public:
    void Clear() noexcept {
        graph_.Clear();
        by_type_.clear();
        active_fact_count_ = 0;
    }

    [[nodiscard]] bool BuildFromRelationState(
        const RelationState& state,
        std::optional<WorldTime> active_at = std::nullopt,
        u32 weight_attribute_id = 0
    ) {
        std::vector<DynamicEdgeInput<RelationCsrEdge>> edges;
        std::map<RelationTypeKey, std::vector<RelationIdentity>> type_index;
        usize active_facts = 0;

        for (const auto& [identity, fact] : state.facts) {
            if (!IsFactActiveAt(fact, active_at)) continue;
            ++active_facts;
            type_index[fact.spec.type].push_back(identity);

            std::optional<f64> weight;
            if (weight_attribute_id != 0) {
                if (const auto attr = fact.spec.attributes.find(weight_attribute_id);
                    attr != fact.spec.attributes.end()) {
                    if (const auto* r = std::get_if<f64>(&attr->second.StorageValue())) {
                        if (std::isfinite(*r)) weight = *r;
                    } else if (const auto* s = std::get_if<i64>(&attr->second.StorageValue())) {
                        weight = static_cast<f64>(*s);
                    } else if (const auto* u = std::get_if<u64>(&attr->second.StorageValue())) {
                        weight = static_cast<f64>(*u);
                    }
                }
            }

            const auto& eps = fact.spec.endpoints;
            if (eps.size() < 2) continue;
            for (usize i = 0; i < eps.size(); ++i) {
                for (usize j = 0; j < eps.size(); ++j) {
                    if (i == j) continue;
                    RelationCsrEdge payload{};
                    payload.relation_id = identity;
                    payload.type = fact.spec.type;
                    payload.self_role_id = eps[i].role_id;
                    payload.peer_role_id = eps[j].role_id;
                    payload.peer = eps[j].entity;
                    payload.begin = fact.spec.begin;
                    payload.planned_end = fact.spec.planned_end;
                    payload.weight = weight;
                    edges.push_back({eps[i].entity.value, eps[j].entity.value, payload});
                }
            }
        }

        if (!graph_.BuildFromEdges(edges)) return false;
        by_type_ = std::move(type_index);
        active_fact_count_ = active_facts;
        return true;
    }

    [[nodiscard]] bool BuildFromSnapshot(
        const WorldSnapshot& snapshot,
        std::optional<WorldTime> active_at = std::nullopt,
        u32 weight_attribute_id = 0
    ) {
        if (!snapshot.relations.IsPresent() || snapshot.relations.Get() == nullptr) {
            Clear();
            return true;
        }
        return BuildFromRelationState(*snapshot.relations.Get(), active_at, weight_attribute_id);
    }

    [[nodiscard]] bool BuildFromRuntime(
        const WorldRuntime& runtime,
        std::optional<WorldTime> active_at = std::nullopt,
        u32 weight_attribute_id = 0
    ) {
        return BuildFromSnapshot(runtime.Snapshot(), active_at, weight_attribute_id);
    }

    [[nodiscard]] std::span<const RelationCsrEdge> GetIncidentEdges(PersistentIdentity entity) const noexcept {
        if (!entity.IsValid()) return {};
        return graph_.GetOutgoingPayloads(entity.value);
    }

    [[nodiscard]] std::vector<RelationCsrEdge> QueryNeighbors(
        PersistentIdentity entity,
        std::optional<RelationTypeKey> type_filter = std::nullopt,
        std::optional<u64> self_role_filter = std::nullopt,
        std::optional<u64> peer_role_filter = std::nullopt
    ) const {
        std::vector<RelationCsrEdge> result;
        for (const auto& edge : GetIncidentEdges(entity)) {
            if (type_filter && edge.type != *type_filter) continue;
            if (self_role_filter && edge.self_role_id != *self_role_filter) continue;
            if (peer_role_filter && edge.peer_role_id != *peer_role_filter) continue;
            result.push_back(edge);
        }
        return result;
    }

    [[nodiscard]] std::span<const RelationIdentity> QueryRelationsByType(RelationTypeKey type) const noexcept {
        const auto it = by_type_.find(type);
        if (it == by_type_.end()) return {};
        return it->second;
    }

    [[nodiscard]] bool HasRelationBetween(
        PersistentIdentity a,
        PersistentIdentity b,
        RelationTypeKey type
    ) const noexcept {
        for (const auto& edge : GetIncidentEdges(a)) {
            if (edge.peer == b && edge.type == type) return true;
        }
        return false;
    }

    [[nodiscard]] std::vector<PersistentIdentity> FindShortestPath(
        PersistentIdentity start,
        PersistentIdentity target,
        std::optional<RelationTypeKey> type_filter = std::nullopt
    ) const {
        if (!start.IsValid() || !target.IsValid()) return {};
        const auto ids = graph_.FindShortestPath(start.value, target.value, [&](const RelationCsrEdge& edge) {
            return !type_filter.has_value() || edge.type == *type_filter;
        });
        std::vector<PersistentIdentity> out;
        out.reserve(ids.size());
        for (const u64 id : ids) out.push_back(PersistentIdentity{id});
        return out;
    }

    [[nodiscard]] usize ActiveFactCount() const noexcept { return active_fact_count_; }
    [[nodiscard]] usize NodeCount() const noexcept { return graph_.NodeCount(); }
    [[nodiscard]] usize DirectedEdgeCount() const noexcept { return graph_.EdgeCount(); }

private:
    [[nodiscard]] static bool IsFactActiveAt(
        const RelationFact& fact,
        std::optional<WorldTime> at
    ) noexcept {
        if (fact.IsCancelled()) return false;
        if (!at.has_value()) {
            return !fact.closed.has_value();
        }
        if (*at < fact.spec.begin) return false;
        if (fact.spec.planned_end.has_value() && *at >= *fact.spec.planned_end) return false;
        if (fact.closed.has_value() && *at >= fact.closed->time) return false;
        return true;
    }

    DynamicCsrGraph<RelationCsrEdge> graph_;
    std::map<RelationTypeKey, std::vector<RelationIdentity>> by_type_;
    usize active_fact_count_ = 0;
};

} // namespace worldloom::kernel
