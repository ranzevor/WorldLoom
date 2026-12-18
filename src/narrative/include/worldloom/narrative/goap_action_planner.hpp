#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_values.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <queue>
#include <functional>
#include <stdexcept>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace worldloom::narrative {

using namespace worldloom::core;

using GoapState = std::map<u64, kernel::PropertyValue>;

enum class GoapCompareOp : u8 {
    EQ = 1,
    NE = 2,
    LT = 3,
    LE = 4,
    GT = 5,
    GE = 6
};

struct GoapCondition {
    u64 key = 0;
    GoapCompareOp op = GoapCompareOp::EQ;
    kernel::PropertyValue expected{};

    [[nodiscard]] bool Evaluate(const GoapState& state) const noexcept {
        const auto it = state.find(key);
        if (it == state.end()) return false;
        const auto& actual = it->second;
        if (op == GoapCompareOp::EQ) return actual == expected;
        if (op == GoapCompareOp::NE) return !(actual == expected);

        const auto a_num = ToDouble(actual);
        const auto b_num = ToDouble(expected);
        if (!a_num || !b_num) return false;
        switch (op) {
            case GoapCompareOp::LT: return *a_num < *b_num;
            case GoapCompareOp::LE: return *a_num <= *b_num;
            case GoapCompareOp::GT: return *a_num > *b_num;
            case GoapCompareOp::GE: return *a_num >= *b_num;
            default: return false;
        }
    }

private:
    [[nodiscard]] static std::optional<f64> ToDouble(const kernel::PropertyValue& v) noexcept {
        if (const auto* r = std::get_if<f64>(&v.StorageValue())) {
            return std::isfinite(*r) ? std::optional<f64>(*r) : std::nullopt;
        }
        if (const auto* s = std::get_if<i64>(&v.StorageValue())) return static_cast<f64>(*s);
        if (const auto* u = std::get_if<u64>(&v.StorageValue())) return static_cast<f64>(*u);
        return std::nullopt;
    }
};

struct GoapEffect {
    u64 key = 0;
    kernel::MutationOp op = kernel::MutationOp::SET;
    kernel::PropertyValue value{};
};

struct GoapActionDef {
    u32 action_id = 0;
    std::string name;
    std::vector<GoapCondition> preconditions;
    std::vector<GoapEffect> effects;
    f32 cost = 1.0f;
    u32 duration_ticks = 1;
    kernel::PersistentIdentity target_entity{};
};

struct GoapPlannedStep {
    u32 action_id = 0;
    std::string name;
    kernel::PersistentIdentity target_entity{};
    f32 cost = 1.0f;
};

struct GoapPlanResult {
    std::vector<GoapPlannedStep> steps;
    f32 total_cost = 0.0f;
    bool success = false;
    u32 expanded_nodes = 0;
    ErrorCode error_code = ErrorCode::SUCCESS;
    bool limited = false;
};

/**
 * @brief Schema-driven A* Goal-Oriented Action Planner with arbitrary PropertyValue predicates,
 *        numeric comparisons, target bindings, and dynamic action sequence length.
 */
class DynamicGoapPlanner {
public:
    [[nodiscard]] static bool CheckPreconditions(
        const GoapState& state,
        const GoapActionDef& action
    ) noexcept {
        for (const auto& pre : action.preconditions) {
            if (!pre.Evaluate(state)) return false;
        }
        return true;
    }

    [[nodiscard]] static bool ValidateAction(const GoapActionDef& action) noexcept {
        if (action.action_id == 0 || !std::isfinite(action.cost) || action.cost <= 0.0f) return false;
        for (const auto& eff : action.effects) {
            if (!eff.value.IsPresent() || (eff.op!=kernel::MutationOp::ADD && eff.op!=kernel::MutationOp::SET)) return false;
            if (eff.op == kernel::MutationOp::ADD && !eff.value.IsNumeric()) return false;
        }
        return true;
    }

    [[nodiscard]] static std::optional<GoapState> TryEffect(
        const GoapState& state,
        const GoapActionDef& action
    ) {
        GoapState next = state;
        for (const auto& eff : action.effects) {
            if (eff.op == kernel::MutationOp::SET || !next.contains(eff.key)) {
                next.insert_or_assign(eff.key, eff.value);
            } else {
                const auto& cur = next.at(eff.key);
                if (cur.Kind() == kernel::PropertyValueKind::SIGNED_INTEGER &&
                    eff.value.Kind() == kernel::PropertyValueKind::SIGNED_INTEGER) {
                    const i64 a = std::get<i64>(cur.StorageValue());
                    const i64 b = std::get<i64>(eff.value.StorageValue());
                    if ((b>0 && a>(std::numeric_limits<i64>::max)()-b) ||
                        (b<0 && a<(std::numeric_limits<i64>::min)()-b)) return std::nullopt;
                    next[eff.key] = kernel::PropertyValue(a + b);
                } else if (cur.Kind() == kernel::PropertyValueKind::UNSIGNED_INTEGER &&
                           eff.value.Kind() == kernel::PropertyValueKind::UNSIGNED_INTEGER) {
                    const u64 a = std::get<u64>(cur.StorageValue());
                    const u64 b = std::get<u64>(eff.value.StorageValue());
                    if (a>(std::numeric_limits<u64>::max)()-b) return std::nullopt;
                    next[eff.key] = kernel::PropertyValue(a + b);
                } else if (cur.Kind() == kernel::PropertyValueKind::REAL &&
                           eff.value.Kind() == kernel::PropertyValueKind::REAL) {
                    const f64 a = std::get<f64>(cur.StorageValue());
                    const f64 b = std::get<f64>(eff.value.StorageValue());
                    if (!std::isfinite(a+b)) return std::nullopt;
                    next[eff.key] = kernel::PropertyValue(a+b);
                } else return std::nullopt;
            }
        }
        return next;
    }

    [[nodiscard]] static GoapState ApplyActionEffect(const GoapState& state,const GoapActionDef& action) {
        auto next=TryEffect(state,action);
        if (!next) throw std::domain_error("Action effect cannot be represented");
        return std::move(*next);
    }

    [[nodiscard]] static GoapState BuildGoapStateFromSnapshot(
        const kernel::WorldSnapshot& snap,
        kernel::PersistentIdentity actor,
        std::span<const u32> field_ids
    ) {
        GoapState state;
        for (const u32 fid : field_ids) {
            if (const auto v = snap.ReadField(actor, fid)) {
                state.emplace(static_cast<u64>(fid), *v);
            }
        }
        return state;
    }

    [[nodiscard]] static GoapPlanResult Plan(
        const GoapState& initial_state,
        std::span<const GoapCondition> goals,
        std::span<const GoapActionDef> available_actions,
        u32 max_expansions = 1024,
        const std::function<bool(const GoapState&)>& admission={},
        u32 max_states=0
    ) {
        GoapPlanResult result;
        for (const auto& act : available_actions) {
            if (!ValidateAction(act)) {
                result.error_code = ErrorCode::ERR_GOAP_NO_VALID_PLAN;
                return result;
            }
        }
        if (SatisfiesGoals(initial_state, goals)) {
            result.success = true;
            return result;
        }

        // A single effect may satisfy several predicates. The cheapest action
        // capable of changing each unmet key is a lower bound, never their sum.
        std::map<u64,f32> minimum;
        for (const auto& action:available_actions) for (const auto& write:action.effects) {
            auto [at,first]=minimum.try_emplace(write.key,action.cost);
            if (!first && action.cost<at->second) at->second=action.cost;
        }
        const auto lower=[&](const GoapState& current) {
            f32 required{};
            for (const auto& goal:goals) {
                if (goal.Evaluate(current)) continue;
                const auto found=minimum.find(goal.key);
                if (found==minimum.end()) return std::numeric_limits<f32>::infinity();
                required=(std::max)(required,found->second);
            }
            return required;
        };
        struct SearchNode {
            GoapState state;
            f32 g_cost = 0.0f;
            f32 f_cost = 0.0f;
            i32 parent = -1;
            u32 action_idx = UINT32_MAX;
        };
        struct QueueEntry {
            f32 f;
            u32 node_idx;
            bool operator>(const QueueEntry& o) const noexcept { return f!=o.f?f>o.f:node_idx>o.node_idx; }
        };

        std::vector<SearchNode> nodes;
        nodes.push_back(SearchNode{
            initial_state,
            0.0f,
            lower(initial_state),
            -1,
            UINT32_MAX
        });

        struct GoapStateLess {
            [[nodiscard]] static int CmpProp(
                const kernel::PropertyValue& a,
                const kernel::PropertyValue& b
            ) noexcept {
                if (a.Kind() != b.Kind()) {
                    return static_cast<u8>(a.Kind()) < static_cast<u8>(b.Kind()) ? -1 : 1;
                }
                switch (a.Kind()) {
                    case kernel::PropertyValueKind::NONE: return 0;
                    case kernel::PropertyValueKind::BOOLEAN: {
                        const bool av = std::get<bool>(a.StorageValue());
                        const bool bv = std::get<bool>(b.StorageValue());
                        return av == bv ? 0 : (av < bv ? -1 : 1);
                    }
                    case kernel::PropertyValueKind::SIGNED_INTEGER: {
                        const i64 av = std::get<i64>(a.StorageValue());
                        const i64 bv = std::get<i64>(b.StorageValue());
                        return av == bv ? 0 : (av < bv ? -1 : 1);
                    }
                    case kernel::PropertyValueKind::UNSIGNED_INTEGER: {
                        const u64 av = std::get<u64>(a.StorageValue());
                        const u64 bv = std::get<u64>(b.StorageValue());
                        return av == bv ? 0 : (av < bv ? -1 : 1);
                    }
                    case kernel::PropertyValueKind::REAL: {
                        const u64 av = std::bit_cast<u64>(std::get<f64>(a.StorageValue()));
                        const u64 bv = std::bit_cast<u64>(std::get<f64>(b.StorageValue()));
                        return av == bv ? 0 : (av < bv ? -1 : 1);
                    }
                    case kernel::PropertyValueKind::TEXT: {
                        const auto& av = std::get<std::string>(a.StorageValue());
                        const auto& bv = std::get<std::string>(b.StorageValue());
                        if (av == bv) return 0;
                        return av < bv ? -1 : 1;
                    }
                }
                return 0;
            }

            [[nodiscard]] bool operator()(const GoapState& a, const GoapState& b) const noexcept {
                auto ia = a.begin();
                auto ib = b.begin();
                while (ia != a.end() && ib != b.end()) {
                    if (ia->first != ib->first) return ia->first < ib->first;
                    const int c = CmpProp(ia->second, ib->second);
                    if (c != 0) return c < 0;
                    ++ia;
                    ++ib;
                }
                return ia == a.end() && ib != b.end();
            }
        };

        std::map<GoapState, f32, GoapStateLess> best_g;
        best_g.emplace(initial_state, 0.0f);

        std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> open;
        open.push({nodes[0].f_cost, 0});

        while (!open.empty() && result.expanded_nodes < max_expansions) {
            const auto [f, curr_idx] = open.top();
            open.pop();
            if (!std::isfinite(f)) break;
            if (nodes[curr_idx].g_cost>best_g.at(nodes[curr_idx].state)) continue;
            ++result.expanded_nodes;

            if (SatisfiesGoals(nodes[curr_idx].state, goals)) {
                result.success = true;
                result.total_cost = nodes[curr_idx].g_cost;
                std::vector<GoapPlannedStep> rev;
                for (i32 walk = static_cast<i32>(curr_idx); walk > 0; walk = nodes[walk].parent) {
                    const auto& act = available_actions[nodes[walk].action_idx];
                    rev.push_back(GoapPlannedStep{act.action_id, act.name, act.target_entity, act.cost});
                }
                std::reverse(rev.begin(), rev.end());
                result.steps = std::move(rev);
                return result;
            }

            const GoapState curr_state = nodes[curr_idx].state;
            const f32 curr_g = nodes[curr_idx].g_cost;

            for (u32 ai = 0; ai < available_actions.size(); ++ai) {
                const auto& act = available_actions[ai];
                if (!CheckPreconditions(curr_state, act)) continue;
                auto candidate=TryEffect(curr_state,act);
                if (!candidate || (admission && !admission(*candidate))) continue;
                auto& next_state=*candidate;
                const f32 next_g = curr_g + act.cost;
                const auto it = best_g.find(next_state);
                if (it != best_g.end() && it->second <= next_g) continue;
                const f32 next_f=next_g+lower(next_state);
                if (!std::isfinite(next_f)) continue;
                if (nodes.size()>=static_cast<std::size_t>((std::numeric_limits<i32>::max)()) ||
                    (max_states && nodes.size()>=max_states)) {
                    result.limited=true;
                    continue;
                }
                best_g.insert_or_assign(next_state,next_g);
                const u32 child_idx = static_cast<u32>(nodes.size());
                nodes.push_back(SearchNode{
                    std::move(next_state), next_g, next_f, static_cast<i32>(curr_idx), ai});
                open.push({next_f, child_idx});
            }
        }
        if (!open.empty() && result.expanded_nodes>=max_expansions) result.limited=true;
        result.error_code = ErrorCode::ERR_GOAP_NO_VALID_PLAN;
        return result;
    }

private:
    [[nodiscard]] static u32 CountUnsatisfied(
        const GoapState& state,
        std::span<const GoapCondition> goals
    ) noexcept {
        u32 missing = 0;
        for (const auto& g : goals) {
            if (!g.Evaluate(state)) ++missing;
        }
        return missing;
    }

    [[nodiscard]] static bool SatisfiesGoals(
        const GoapState& state,
        std::span<const GoapCondition> goals
    ) noexcept {
        return CountUnsatisfied(state, goals) == 0;
    }
};

} // namespace worldloom::narrative
