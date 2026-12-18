#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/kernel/csr_graph.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace worldloom::kernel {

namespace detail_bhl {

inline constexpr PersistentIdentity kBranchRootEntity{1};
inline constexpr u32 kBranchFieldTime = 1;
inline constexpr u32 kBranchFieldCounter = 2;
inline constexpr u32 kBranchFieldInputX = 3;
inline constexpr u32 kBranchFieldResourceR = 4;
inline constexpr u32 kBranchFieldGold = 5;
inline constexpr u32 kBranchFieldStock = 6;
inline constexpr u32 kBranchFieldDefVersion = 7;

inline constexpr RuleId kRuleBranchSeed = 1;
inline constexpr RuleId kRuleBranchStep = 2;
inline constexpr RuleId kRuleBranchLongAction = 3;
inline constexpr RuleId kRuleBranchStockTransfer = 4;
inline constexpr RuleId kRuleBranchSlotDelta = 5;

inline constexpr PersistentIdentity kHistRootEntity{1};
inline constexpr u32 kHistFieldWorldTime = 1;
inline constexpr u32 kHistFieldFoundedTime = 2;
inline constexpr u32 kHistFieldTownName = 3;
inline constexpr u32 kHistFieldResource = 4;
inline constexpr u32 kHistFieldDueTime = 5;
inline constexpr u32 kHistFieldBirthplace = 6;
inline constexpr u32 kHistFieldBirthplaceSource = 7;
inline constexpr u32 kHistFieldBKnowsBirthplace = 8;
inline constexpr u32 kHistFieldBLearnedTime = 9;
inline constexpr u32 kHistFieldArchiveDistrict = 10;
inline constexpr u32 kHistFieldEligible = 11;
inline constexpr u32 kHistFieldNAccumulated = 12;
inline constexpr u32 kHistFieldDepRev = 13;

inline constexpr RuleId kRuleHistSync = 1;
inline constexpr RuleId kRuleHistAddAccumulated = 2;

inline constexpr u32 kLifeFieldDecommissioned = 1;
inline constexpr u32 kLifeFieldResource = 2;
inline constexpr u32 kLifeFieldRefKey = 3;

inline constexpr RuleId kRuleLifeUpsert = 1;
inline constexpr RuleId kRuleLifeDecommission = 2;
inline constexpr RuleId kRuleLifeSplit = 3;
inline constexpr RuleId kRuleLifeMerge = 4;
inline constexpr RuleId kRuleLifeAddRelation = 5;
inline constexpr RuleId kRuleLifeCloseRelation = 6;

inline constexpr RelationTypeKey kTopologyRelationType{1, 1};

[[nodiscard]] inline std::optional<i64> ReadI64Field(
    const WorldSnapshot& snap,
    PersistentIdentity id,
    u32 field_id
) noexcept {
    const auto v = snap.ReadField(id, field_id);
    if (!v.has_value()) return std::nullopt;
    if (const auto* s = std::get_if<i64>(&v->StorageValue())) return *s;
    if (const auto* u = std::get_if<u64>(&v->StorageValue())) return static_cast<i64>(*u);
    return std::nullopt;
}

[[nodiscard]] inline std::optional<std::string> ReadTextField(
    const WorldSnapshot& snap,
    PersistentIdentity id,
    u32 field_id
) {
    const auto v = snap.ReadField(id, field_id);
    if (!v.has_value()) return std::nullopt;
    if (const auto* t = std::get_if<std::string>(&v->StorageValue())) return *t;
    return std::nullopt;
}

[[nodiscard]] inline bool ParseTwoI64(std::string_view params, i64& a, i64& b) noexcept {
    const size_t sep = params.find('|');
    if (sep == std::string_view::npos) return false;
    const auto p1 = params.substr(0, sep);
    const auto p2 = params.substr(sep + 1);
    const auto r1 = std::from_chars(p1.data(), p1.data() + p1.size(), a);
    const auto r2 = std::from_chars(p2.data(), p2.data() + p2.size(), b);
    return r1.ec == std::errc{} && r1.ptr == p1.data() + p1.size() &&
           r2.ec == std::errc{} && r2.ptr == p2.data() + p2.size();
}

[[nodiscard]] inline bool ParseSingleI64(std::string_view params, i64& out) noexcept {
    if (params.empty()) return false;
    const auto res = std::from_chars(params.data(), params.data() + params.size(), out);
    return res.ec == std::errc{} && res.ptr == params.data() + params.size();
}

inline void InstallBranchRules(WorldRuntime& rt) {
    static_cast<void>(rt.RegisterRule(kRuleBranchSeed, [](const ActionSnapshot& snap) -> ActionEvaluation {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        i64 c = 10, x = 2;
        if (ParseTwoI64(snap.request.parameters, c, x)) {
            ev.mutations.push_back({kBranchRootEntity, kBranchFieldCounter, MutationOp::SET, PropertyValue(c)});
            ev.mutations.push_back({kBranchRootEntity, kBranchFieldInputX, MutationOp::SET, PropertyValue(x)});
        }
        return ev;
    }));
    static_cast<void>(rt.RegisterRule(kRuleBranchStep, [](const ActionSnapshot& snap) -> ActionEvaluation {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        i64 step_delta = 1;
        if (!snap.request.parameters.empty()) {
            i64 parsed = 1;
            if (ParseSingleI64(snap.request.parameters, parsed)) step_delta = parsed;
        }
        ev.mutations.push_back({kBranchRootEntity, kBranchFieldCounter, MutationOp::ADD, PropertyValue(step_delta)});
        ev.mutations.push_back({kBranchRootEntity, kBranchFieldTime, MutationOp::ADD, PropertyValue(i64{1})});
        ev.resulting_time = snap.time + 1;
        return ev;
    }));
    static_cast<void>(rt.RegisterRule(kRuleBranchLongAction, [](const ActionSnapshot& snap) -> ActionEvaluation {
        ActionEvaluation ev;
        if (snap.request.requested_state == ActionState::COMPLETED) {
            ev.state = ActionState::COMPLETED;
            i64 reward_c = 0;
            if (!snap.request.parameters.empty()) {
                i64 cost = 0;
                if (ParseTwoI64(snap.request.parameters, cost, reward_c) && reward_c != 0) {
                    ev.mutations.push_back({kBranchRootEntity, kBranchFieldCounter, MutationOp::ADD, PropertyValue(reward_c)});
                }
            }
            return ev;
        }
        if (snap.request.requested_state == ActionState::CANCELLED ||
            snap.request.requested_state == ActionState::INTERRUPTED) {
            ev.state = snap.request.requested_state;
            return ev;
        }
        i64 cost = 0, reward_c = 0;
        if (ParseTwoI64(snap.request.parameters, cost, reward_c) && cost > 0) {
            const auto cur_r = ReadI64Field(snap, kBranchRootEntity, kBranchFieldResourceR).value_or(0);
            if (cur_r < cost) {
                ev.state = ActionState::REJECTED;
                ev.reason = "insufficient_resource_r";
                return ev;
            }
            ev.mutations.push_back({kBranchRootEntity, kBranchFieldResourceR, MutationOp::ADD, PropertyValue(-cost)});
        }
        ev.state = ActionState::RUNNING;
        return ev;
    }));
    static_cast<void>(rt.RegisterRule(kRuleBranchStockTransfer, [](const ActionSnapshot& snap) -> ActionEvaluation {
        ActionEvaluation ev;
        i64 gold_delta = 0, stock_delta = 0;
        if (!ParseTwoI64(snap.request.parameters, gold_delta, stock_delta)) {
            ev.state = ActionState::REJECTED;
            ev.reason = "invalid_transfer_params";
            return ev;
        }
        const i64 cur_stock = ReadI64Field(snap, kBranchRootEntity, kBranchFieldStock).value_or(0);
        if (cur_stock + stock_delta < 0) {
            ev.state = ActionState::REJECTED;
            ev.reason = "negative_stock";
            return ev;
        }
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({kBranchRootEntity, kBranchFieldGold, MutationOp::ADD, PropertyValue(gold_delta)});
        ev.mutations.push_back({kBranchRootEntity, kBranchFieldStock, MutationOp::ADD, PropertyValue(stock_delta)});
        return ev;
    }));
}

[[nodiscard]] inline WorldRuntimeInstallation MakeBranchInstallation(const WorldCheckpoint& cp) {
    WorldRuntimeInstallation inst;
    inst.address = cp.address;
    inst.time_domain = cp.time_domain;
    inst.definition_version = cp.definition_version;
    inst.time_domain_version = cp.time_domain_version;
    inst.profile = cp.profile;

    // Register exact rule evaluators for CreateFromCheckpoint
    inst.rules[kRuleBranchSeed] = RuleDefinition{.evaluator = [](const ActionSnapshot& snap) -> ActionEvaluation {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        i64 c = 10, x = 2;
        if (ParseTwoI64(snap.request.parameters, c, x)) {
            ev.mutations.push_back({kBranchRootEntity, kBranchFieldCounter, MutationOp::SET, PropertyValue(c)});
            ev.mutations.push_back({kBranchRootEntity, kBranchFieldInputX, MutationOp::SET, PropertyValue(x)});
        }
        return ev;
    }};
    inst.rules[kRuleBranchStep] = RuleDefinition{.evaluator = [](const ActionSnapshot& snap) -> ActionEvaluation {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        i64 step_delta = 1;
        if (!snap.request.parameters.empty()) {
            i64 parsed = 1;
            if (ParseSingleI64(snap.request.parameters, parsed)) step_delta = parsed;
        }
        ev.mutations.push_back({kBranchRootEntity, kBranchFieldCounter, MutationOp::ADD, PropertyValue(step_delta)});
        ev.mutations.push_back({kBranchRootEntity, kBranchFieldTime, MutationOp::ADD, PropertyValue(i64{1})});
        ev.resulting_time = snap.time + 1;
        return ev;
    }};
    inst.rules[kRuleBranchLongAction] = RuleDefinition{.evaluator = [](const ActionSnapshot& snap) -> ActionEvaluation {
        ActionEvaluation ev;
        if (snap.request.requested_state == ActionState::COMPLETED) {
            ev.state = ActionState::COMPLETED;
            i64 cost = 0, reward_c = 0;
            if (!snap.request.parameters.empty() && ParseTwoI64(snap.request.parameters, cost, reward_c) && reward_c != 0) {
                ev.mutations.push_back({kBranchRootEntity, kBranchFieldCounter, MutationOp::ADD, PropertyValue(reward_c)});
            }
            return ev;
        }
        if (snap.request.requested_state == ActionState::CANCELLED ||
            snap.request.requested_state == ActionState::INTERRUPTED) {
            ev.state = snap.request.requested_state;
            return ev;
        }
        i64 cost = 0, reward_c = 0;
        if (ParseTwoI64(snap.request.parameters, cost, reward_c) && cost > 0) {
            const auto cur_r = ReadI64Field(snap, kBranchRootEntity, kBranchFieldResourceR).value_or(0);
            if (cur_r < cost) {
                ev.state = ActionState::REJECTED;
                ev.reason = "insufficient_resource_r";
                return ev;
            }
            ev.mutations.push_back({kBranchRootEntity, kBranchFieldResourceR, MutationOp::ADD, PropertyValue(-cost)});
        }
        ev.state = ActionState::RUNNING;
        return ev;
    }};
    inst.rules[kRuleBranchStockTransfer] = RuleDefinition{.evaluator = [](const ActionSnapshot& snap) -> ActionEvaluation {
        ActionEvaluation ev;
        i64 gold_delta = 0, stock_delta = 0;
        if (!ParseTwoI64(snap.request.parameters, gold_delta, stock_delta)) {
            ev.state = ActionState::REJECTED;
            ev.reason = "invalid_transfer_params";
            return ev;
        }
        const i64 cur_stock = ReadI64Field(snap, kBranchRootEntity, kBranchFieldStock).value_or(0);
        if (cur_stock + stock_delta < 0) {
            ev.state = ActionState::REJECTED;
            ev.reason = "negative_stock";
            return ev;
        }
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({kBranchRootEntity, kBranchFieldGold, MutationOp::ADD, PropertyValue(gold_delta)});
        ev.mutations.push_back({kBranchRootEntity, kBranchFieldStock, MutationOp::ADD, PropertyValue(stock_delta)});
        return ev;
    }};
    return inst;
}

inline void InstallHistoryRules(WorldRuntime& rt) {
    static_cast<void>(rt.RegisterRule(kRuleHistSync, [](const ActionSnapshot&) -> ActionEvaluation {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        return ev;
    }));
    static_cast<void>(rt.RegisterRule(kRuleHistAddAccumulated, [](const ActionSnapshot& snap) -> ActionEvaluation {
        ActionEvaluation ev;
        i64 delta = 0;
        if (!ParseSingleI64(snap.request.parameters, delta)) {
            ev.state = ActionState::REJECTED;
            ev.reason = "invalid_delta_n";
            return ev;
        }
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({kHistRootEntity, kHistFieldNAccumulated, MutationOp::ADD, PropertyValue(delta)});
        return ev;
    }));
}

[[nodiscard]] inline WorldRuntimeInstallation MakeHistoryInstallation(const WorldCheckpoint& cp) {
    WorldRuntimeInstallation inst;
    inst.address = cp.address;
    inst.time_domain = cp.time_domain;
    inst.definition_version = cp.definition_version;
    inst.time_domain_version = cp.time_domain_version;
    inst.profile = cp.profile;
    inst.rules[kRuleHistSync] = RuleDefinition{.evaluator = [](const ActionSnapshot&) -> ActionEvaluation {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        return ev;
    }};
    inst.rules[kRuleHistAddAccumulated] = RuleDefinition{.evaluator = [](const ActionSnapshot& snap) -> ActionEvaluation {
        ActionEvaluation ev;
        i64 delta = 0;
        if (!ParseSingleI64(snap.request.parameters, delta)) {
            ev.state = ActionState::REJECTED;
            ev.reason = "invalid_delta_n";
            return ev;
        }
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({kHistRootEntity, kHistFieldNAccumulated, MutationOp::ADD, PropertyValue(delta)});
        return ev;
    }};
    return inst;
}

[[nodiscard]] inline RelationOptions MakeLifecycleRelationOptions() {
    RelationOptions opts;
    opts.limits.source = {"worldloom.lifecycle.relations", 1, 1};
    opts.limits.max_facts = 4096;
    RelationTypeDefinition def;
    def.key = kTopologyRelationType;
    def.meaning = "entity_topology_fact";
    def.source = {"worldloom.lifecycle.relations", 1, 1};
    def.roles = {
        RelationRoleDefinition{1, "from", 0, 1, false},
        RelationRoleDefinition{2, "to", 0, 1, false},
    };
    def.attributes.emplace(1, RelationAttributeDefinition{1, PropertyValueKind::TEXT, false, "fact_id", ""});
    def.attributes.emplace(2, RelationAttributeDefinition{2, PropertyValueKind::TEXT, false, "kind", ""});
    def.allow_entity_across_roles = true;
    opts.types.emplace(def.key, std::move(def));
    return opts;
}

} // namespace detail_bhl

// ============================================================================
// 1. Branch Creation & Outcome Adoption (EX-BRANCH-01..07, DS3-TIME-10..12)
// ============================================================================

struct InFlightBranchAction {
    std::string action_id{};
    std::int64_t start_time{0};
    std::int64_t duration{2};
    std::int64_t cost_paid{2};
    bool completed{false};
    std::string origin_source{};
    ActionId kernel_action_id{0};
};

struct BranchContextState {
    std::string stable_branch_id{};
    std::uint64_t metadata_slot{0};
    std::string source_branch_id{};
    std::uint64_t source_revision{0};
    std::int64_t t{0};
    std::int64_t c{10};
    std::string definition_version{"V1"}; // "V1" -> y=x, "V2" -> y=2x
    std::int64_t x{2};
    std::string completion_policy{"manual_confirm"};
    std::int64_t resource_r{10};
    std::int64_t gold{100};
    std::int64_t stock{30};
    bool source_archive_available{true};
    std::vector<InFlightBranchAction> actions{};
    std::vector<std::string> step_log{};
};

enum class SlotOpKind : std::uint8_t {
    SET_EXACT = 1,
    ADD_DELTA = 2,
};

struct SlotCandidateDelta {
    std::string slot_key{};
    std::string persistent_identity{};
    std::string birth_origin{};
    std::string unit{};
    std::string value_type{"int"};
    SlotOpKind op_kind{SlotOpKind::SET_EXACT};
    std::int64_t operand{0};
};

struct SlotMergeResult {
    bool ok{false};
    std::int64_t merged_value{0};
    std::optional<core::CommonServiceError> error{};
};

struct FieldMergeOutcome {
    bool ok{false};
    std::map<std::string, std::string> merged_fields{};
    std::vector<std::string> sources{};
    std::optional<core::CommonServiceError> error{};
};

struct RuntimeBranchAdoptionPlan {
    bool compatible{false};
    std::vector<StateMutation> candidate_mutations{};
    std::vector<std::string> conflicts{};
    std::optional<core::CommonServiceError> error{};
};

class BranchAndAdoptionService {
public:
    explicit BranchAndAdoptionService(std::string authority = "worldloom.local")
        : authority_(std::move(authority)), auth_(authority_), ops_(authority_) {}

    [[nodiscard]] core::AuthorizationService& Authorization() noexcept { return auth_; }
    [[nodiscard]] core::OperationService& Operations() noexcept { return ops_; }

    void SeedSourceBranch(BranchContextState b);

    void UnbindLiveWorldRuntime(const std::string& id) {
        branches_.erase(id);
        std::erase_if(slot_to_branch_,[&](const auto& slot){return slot.second==id;});
    }

    void BindLiveWorldRuntime(
        std::string stable_branch_id,
        WorldRuntime* live_runtime,
        std::uint64_t metadata_slot = 0
    );

    [[nodiscard]] std::optional<BranchContextState> CreateBranchFromRuntime(
        std::string_view src_branch_id,
        std::string new_branch_id,
        WorldAddress child_address,
        std::unique_ptr<WorldRuntime>* out_cloned_runtime = nullptr,
        core::CommonServiceError* err_out = nullptr
    );

    [[nodiscard]] RuntimeBranchAdoptionPlan PlanRuntimeBranchAdoption(
        std::string_view target_branch_id,
        std::string_view source_branch_id
    ) const;

    [[nodiscard]] bool ApplyRuntimeBranchAdoption(
        std::string_view target_branch_id,
        std::string_view source_branch_id,
        core::CommonServiceError* err_out = nullptr
    );

    [[nodiscard]] const WorldRuntime* GetBranchRuntime(std::string_view stable_branch_id) const noexcept;

    [[nodiscard]] WorldRuntime* GetBranchRuntime(std::string_view stable_branch_id) noexcept;

    [[nodiscard]] bool ExportBranchCheckpoint(
        std::string_view stable_branch_id,
        WorldCheckpoint* out_checkpoint,
        std::vector<u8>* out_wlc1 = nullptr
    ) const;

    [[nodiscard]] std::optional<BranchContextState> GetBranchByStableRef(
        std::string_view stable_branch_id,
        core::CommonServiceError* err_out = nullptr
    ) const;

    void RecycleMetadataSlotForNewBranch(std::uint64_t slot, std::string new_stable_branch_id) {
        slot_to_branch_[slot] = std::move(new_stable_branch_id);
    }

    void SetSourceArchiveAvailable(std::string_view stable_branch_id, bool avail);

    [[nodiscard]] std::int64_t QueryY(std::string_view stable_branch_id) const;

    [[nodiscard]] bool StartBranchLongAction(
        std::string_view stable_branch_id,
        std::string action_id,
        std::int64_t duration,
        std::int64_t cost_r,
        std::int64_t reward_c = 0
    );

    void AdvanceBranchCounter(std::string_view stable_branch_id, std::int64_t delta_ticks);

    // EX-BRANCH-01, EX-BRANCH-02, EX-BRANCH-03
    [[nodiscard]] std::optional<BranchContextState> CreateBranchFromBoundary(
        std::string_view src_branch_id,
        std::string new_branch_id,
        std::uint64_t slot,
        std::uint64_t fixed_rev,
        std::string target_def_version,
        std::string target_policy,
        bool has_policy_selected,
        bool has_required_migration,
        bool authorized,
        bool inherit_world_actions,
        core::CommonServiceError* err_out = nullptr
    );

    // EX-BRANCH-04: Commutative delta & shared inventory non-negative check via WorldRuntime OCC/Rule adoption
    [[nodiscard]] core::CommonToolResult CombineBranchStockTransfers(
        std::string_view target_branch_id,
        const std::vector<std::pair<std::int64_t, std::int64_t>>& gold_stock_deltas, // (+gold, -stock_delta)
        bool independent_issuance,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx
    );

    // Native three-way merge evaluator over live WorldRuntime entity fields
    [[nodiscard]] SlotMergeResult EvaluateRuntimeFieldMerge(
        std::string_view base_branch_id,
        std::string_view left_branch_id,
        std::string_view right_branch_id,
        PersistentIdentity entity,
        u32 field_id
    ) const;

    // EX-BRANCH-05: Persistent identity, origin, unit/type & SET vs ADD operation conflict check
    [[nodiscard]] static SlotMergeResult EvaluateSlotMerge(
        std::int64_t base_value,
        const SlotCandidateDelta& left,
        const SlotCandidateDelta& right,
        bool has_identity_mapping = false,
        bool has_op_composition_rule = false
    );

    // EX-BRANCH-06: Tail preservation, duplicate key handling, capacity & stale dependency re-check
    [[nodiscard]] static FieldMergeOutcome MergeFieldFixtures(
        const std::vector<std::pair<std::string, std::string>>& target_items,
        const std::vector<std::pair<std::string, std::string>>& source_items,
        std::size_t max_capacity,
        bool reject_duplicate_keys,
        bool obligation_changed_since_candidate
    );

private:
    struct BranchEntry {
        BranchContextState state{};
        std::unique_ptr<WorldRuntime> runtime{};
        WorldRuntime* live_runtime{nullptr};
        std::optional<WorldCheckpoint> fork_base_checkpoint{};
        std::map<std::uint64_t, WorldCheckpoint> boundary_checkpoints{};

        [[nodiscard]] WorldRuntime* ActiveRuntime() noexcept {
            return live_runtime != nullptr ? live_runtime : runtime.get();
        }
        [[nodiscard]] const WorldRuntime* ActiveRuntime() const noexcept {
            return live_runtime != nullptr ? live_runtime : runtime.get();
        }
    };

    static void SyncCachedFromRuntime(BranchEntry& entry);

    [[nodiscard]] static BranchContextState ProjectBranchState(const BranchEntry& entry);

    std::string authority_;
    core::AuthorizationService auth_;
    core::OperationService ops_;
    u64 world_id_{1};
    u64 next_branch_seq_{0};
    std::map<std::string, BranchEntry> branches_;
    std::map<std::uint64_t, std::string> slot_to_branch_;
};

// ============================================================================
// 2. History Authoring, Completion & Recomputation (EX-HISTORY-01..08)
// ============================================================================

struct HistoryRevisionSnapshot {
    std::uint64_t revision{1};
    std::int64_t world_time{10};
    std::int64_t founded_time{2};
    std::string town_name{"Southhaven"};
    std::int64_t resource{3};
    std::int64_t obligation_due_time{12};
    std::optional<std::string> a_birthplace{};
    std::string a_birthplace_source{};
    std::optional<std::string> b_knows_birthplace{};
    std::optional<std::int64_t> b_learned_at_time{};
    std::string archive_old_district_name{};
    bool a_eligible_registered{false};
    std::int64_t n_accumulated{4};
    std::uint64_t dependency_rev{10};
};

class HistoryAndRecomputeService {
public:
    explicit HistoryAndRecomputeService(std::string authority = "worldloom.local");

    [[nodiscard]] core::AuthorizationService& Authorization() noexcept { return auth_; }
    [[nodiscard]] core::OperationService& Operations() noexcept { return ops_; }
    [[nodiscard]] const WorldRuntime* GetWorldRuntime() const noexcept {
        return live_runtime_ != nullptr ? live_runtime_ : runtime_.get();
    }
    void BindLiveWorldRuntime(WorldRuntime* live_runtime) noexcept { live_runtime_ = live_runtime; }

    [[nodiscard]] std::optional<std::vector<u8>> GetEncodedCheckpoint(std::uint64_t rev) const;

    [[nodiscard]] const HistoryRevisionSnapshot& Current() const {
        return revisions_.at(latest_rev_);
    }

    [[nodiscard]] const HistoryRevisionSnapshot& AtRevision(std::uint64_t rev) const {
        return revisions_.at(rev);
    }

    [[nodiscard]] std::optional<std::string> QueryActorBKnowledgeOfT2(
        std::uint64_t rev,
        bool query_historic_state_at_t2
    ) const;

    // EX-HISTORY-02 & EX-HISTORY-03: Complete unknown birthplace or detect conflict with confirmed history.
    [[nodiscard]] bool CompleteBirthplace(
        std::string city,
        std::string source_note,
        bool allow_conflict_override,
        core::CommonServiceError* err_out = nullptr
    );

    // Actor B learns A's birthplace at world time 11 -> r3 (EX-HISTORY-02 para 3).
    void RecordActorBLearnedBirthplace(std::int64_t learned_at_t);

    // EX-HISTORY-04: Supplemental archive description does not mutate runtime identity or resources.
    void SetArchiveDistrictDescription(std::string old_name);

    // EX-HISTORY-05: Register eligibility boundary r2 effective for present & future while past r1 preserved.
    void RegisterInheritanceEligibility();

    void AdvanceDependencyRevision();

    // EX-HISTORY-06, EX-HISTORY-07, EX-HISTORY-08
    struct RecomputePreview {
        std::int64_t preview_n{0};
        std::int64_t source_n{0};
        std::uint64_t external_op_executions{0};
        std::uint64_t captured_dep_rev{0};
    };

    [[nodiscard]] RecomputePreview PreviewHistoricalAddition(std::int64_t added_n) const;

    void SeedCompletedExternalOp(std::string op_id);

    [[nodiscard]] std::uint64_t ExternalExecutionCount() const noexcept { return external_exec_count_; }

    void RunCorrectiveExternalOp(std::string op_id);

    [[nodiscard]] core::CommonToolResult AdoptRecomputeCandidate(
        std::int64_t target_n,
        std::uint64_t expected_dep_rev,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx
    );

private:
    void RecordCheckpointLocked(std::uint64_t rev, HistoryRevisionSnapshot snap_view);

    std::string authority_;
    core::AuthorizationService auth_;
    core::OperationService ops_;
    std::unique_ptr<WorldRuntime> runtime_;
    WorldRuntime* live_runtime_{nullptr};
    std::map<std::uint64_t, WorldCheckpoint> revision_checkpoints_;
    std::map<std::uint64_t, std::vector<u8>> revision_wlc1_;
    std::map<std::uint64_t, HistoryRevisionSnapshot> revisions_;
    std::uint64_t latest_rev_{0};
    std::set<std::string> completed_external_ops_;
    std::uint64_t external_exec_count_{0};
};

// ============================================================================
// 3. Entity Lifecycle & Relation Projection (EX-LIFECYCLE-01..03)
// ============================================================================

struct EntityRecord {
    core::CommonResourceRef entity_ref{};
    bool decommissioned{false};
    std::int64_t resource{0};
    std::set<std::string> unique_items{};
    std::set<std::string> active_obligations{};
    std::set<std::string> in_flight_actions{};
    std::set<std::string> reservations{};
    std::set<std::string> control_bindings{};
};

struct RelationFactRecord {
    std::string fact_id{};
    std::string kind{};
    core::CommonResourceRef from{};
    core::CommonResourceRef to{};
    bool active{true};
    std::uint64_t created_rev{1};
    std::optional<std::uint64_t> closed_rev{};
};

class EntityLifecycleAndTopologyService {
public:
    explicit EntityLifecycleAndTopologyService(std::string authority = "worldloom.local");

    [[nodiscard]] core::AuthorizationService& Authorization() noexcept { return auth_; }
    [[nodiscard]] core::OperationService& Operations() noexcept { return ops_; }
    [[nodiscard]] const WorldRuntime* GetWorldRuntime() const noexcept {
        return live_runtime_ != nullptr ? live_runtime_ : runtime_.get();
    }
    [[nodiscard]] const RelationCsrGraph& GetRelationCsrGraph() const noexcept { return csr_graph_; }

    void BindLiveWorldRuntime(WorldRuntime* live_runtime) noexcept { live_runtime_ = live_runtime; }

    enum class LifecycleOpKind : u8 { RETIRE = 1, SPLIT = 2, MERGE = 3 };

    struct LiveLifecycleOutcome {
        bool ok{false};
        LifecycleOpKind op{LifecycleOpKind::RETIRE};
        std::vector<std::string> blockers{};
        std::vector<PersistentIdentity> created_entities{};
        std::optional<core::CommonServiceError> error{};
    };

    [[nodiscard]] LiveLifecycleOutcome ExecuteLifecycleOperation(
        LifecycleOpKind op,
        PersistentIdentity primary_entity,
        const std::vector<PersistentIdentity>& secondary_entities = {},
        bool obligations_handled = false,
        bool actions_handled = false,
        bool controls_handled = false,
        u32 decommissioned_field_id = 0
    );

    void UpsertEntity(EntityRecord rec);

    [[nodiscard]] std::optional<EntityRecord> ResolveEntityHistorical(const core::CommonResourceRef& ref) const;

    // EX-LIFECYCLE-01: Reject decommissioning when active obligations/actions/reservations/controls lack disposition.
    [[nodiscard]] bool TryDecommissionEntity(
        const core::CommonResourceRef& target,
        bool obligations_handled,
        bool actions_handled,
        bool reservations_handled,
        bool controls_handled,
        core::CommonServiceError* err_out = nullptr
    );

    // EX-LIFECYCLE-02: Split & merge conservation with unique item exclusion and idempotent replay.
    struct SplitTargetSpec {
        core::CommonResourceRef target{};
        std::int64_t resource_share{0};
        std::vector<std::string> unique_items{};
    };

    [[nodiscard]] core::CommonToolResult SplitEntity(
        const core::CommonResourceRef& source_entity,
        const std::vector<SplitTargetSpec>& targets,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx
    );

    // EX-LIFECYCLE-02 part 2: Merge multiple active entities into target transferring resources, items, obligations.
    [[nodiscard]] core::CommonToolResult MergeEntities(
        const std::vector<core::CommonResourceRef>& source_entities,
        const core::CommonResourceRef& target_entity,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx
    );

    // EX-LIFECYCLE-03: Multiple relation facts backed by WorldRuntime RELATIONS & projected to RelationCsrGraph.
    void AddRelationFact(RelationFactRecord fact, bool rebuild_projection = true);

    void CloseRelationFact(std::string_view fact_id, std::uint64_t closed_rev, bool rebuild_projection = true);

    void RebuildTopologyProjection();

    [[nodiscard]] std::size_t FactCountForPair(
        const core::CommonResourceRef& u,
        const core::CommonResourceRef& v,
        bool active_only
    ) const;

    struct TopologyQueryView {
        bool has_edge{false};
        std::vector<std::string> backing_facts{};
        std::uint64_t projection_revision{0};
        std::uint64_t authoritative_facts_revision{0};
        bool stale_projection{false};
    };

    [[nodiscard]] TopologyQueryView QueryTopologyEdge(
        const core::CommonResourceRef& u,
        const core::CommonResourceRef& v
    ) const;

private:
    struct PendingFact {
        PersistentIdentity from_pid{};
        PersistentIdentity to_pid{};
        std::string fact_id{};
        std::string kind{};
    };

    [[nodiscard]] PersistentIdentity AllocateIdentity(const core::CommonResourceRef& ref);

    [[nodiscard]] PersistentIdentity EnsureEntityInRuntime(
        const core::CommonResourceRef& ref,
        i64 resource,
        bool decommissioned
    );

    std::string authority_;
    core::AuthorizationService auth_;
    core::OperationService ops_;
    std::unique_ptr<WorldRuntime> runtime_;
    WorldRuntime* live_runtime_{nullptr};
    RelationCsrGraph csr_graph_;
    u64 next_pid_{1};
    std::map<core::CommonResourceRef, PersistentIdentity> ref_to_pid_;
    std::map<PersistentIdentity, core::CommonResourceRef> pid_to_ref_;
    std::map<std::string, RelationIdentity> fact_id_to_rel_id_;
    std::shared_ptr<std::optional<PendingFact>> pending_fact_ = std::make_shared<std::optional<PendingFact>>();
    std::shared_ptr<RelationIdentity> pending_close_id_ = std::make_shared<RelationIdentity>();

    std::map<core::CommonResourceRef, EntityRecord> entities_;
    std::vector<RelationFactRecord> facts_;
    std::uint64_t facts_rev_{0};
    std::uint64_t projection_rev_{0};
    std::map<std::pair<core::CommonResourceRef, core::CommonResourceRef>, std::vector<std::string>> projected_edges_;
};

} // namespace worldloom::kernel
