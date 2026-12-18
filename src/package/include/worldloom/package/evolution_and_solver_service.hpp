#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/driver/patch_compaction.hpp>
#include <worldloom/kernel/m1_ode_solver.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_relations.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/narrative/goap_action_planner.hpp>
#include <worldloom/package/adoption_policy_service.hpp>
#include <worldloom/package/model_execution_service.hpp>
#include <worldloom/core/platform_paths.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace worldloom::package {

namespace evo_detail {

[[nodiscard]] inline std::string EncodeHexBytes(const std::vector<core::u8>& bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const core::u8 b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

[[nodiscard]] inline bool DecodeHexBytes(std::string_view hex, std::vector<core::u8>& out) {
    if ((hex.size() & 1u) != 0u) return false;
    out.clear();
    out.reserve(hex.size() / 2);
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int hi = nib(hex[i]);
        const int lo = nib(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<core::u8>((hi << 4) | lo));
    }
    return true;
}

[[nodiscard]] inline std::optional<core::i64> ReadEvoI64(
    const kernel::WorldSnapshot& snap,
    kernel::PersistentIdentity id,
    core::u32 field_id
) noexcept {
    const auto v = snap.ReadField(id, field_id);
    if (!v.has_value()) return std::nullopt;
    if (const auto* s = std::get_if<core::i64>(&v->StorageValue())) return *s;
    if (const auto* u = std::get_if<core::u64>(&v->StorageValue())) return static_cast<core::i64>(*u);
    return std::nullopt;
}

[[nodiscard]] inline std::optional<double> ReadEvoF64(
    const kernel::WorldSnapshot& snap,
    kernel::PersistentIdentity id,
    core::u32 field_id
) noexcept {
    const auto v = snap.ReadField(id, field_id);
    if (!v.has_value()) return std::nullopt;
    if (const auto* d = std::get_if<double>(&v->StorageValue())) return *d;
    if (const auto* s = std::get_if<core::i64>(&v->StorageValue())) return static_cast<double>(*s);
    if (const auto* u = std::get_if<core::u64>(&v->StorageValue())) return static_cast<double>(*u);
    return std::nullopt;
}

} // namespace evo_detail

// ============================================================================
// 1. Multi-Model Composition, Coupled Solver, Diagnostics & Cache Recovery
//    (EX-MODEL-01..10, DS3-MODEL-01..10, DS3-OBS-01..06)
// ============================================================================

enum class ModelCompositionRole : std::uint8_t {
    ACTIVE_EVALUATOR = 1,
    COMPARISON_ONLY = 2,
    FALLBACK = 3,
    VALIDATOR = 4,
};

struct ModelRoleBinding {
    std::string query_id{};
    core::CommonVersionRef model_ref{};
    ModelCompositionRole role{ModelCompositionRole::ACTIVE_EVALUATOR};
    std::string purpose{"primary_eval"};
    std::function<double(double)> eval_fn{};
};

struct RoleCompositionReport {
    bool valid{false};
    std::optional<core::CommonVersionRef> active_model{};
    std::optional<double> active_value{};
    std::vector<std::pair<core::CommonVersionRef, double>> comparison_results{};
    std::optional<core::CommonServiceError> error{};
};

[[nodiscard]] inline RoleCompositionReport EvaluateRoleComposition(
    std::string_view query_id,
    double input_x,
    const std::vector<ModelRoleBinding>& bindings,
    bool explicit_selection_policy = false
) {
    RoleCompositionReport rep;
    std::vector<const ModelRoleBinding*> actives;
    for (const auto& b : bindings) {
        if (b.query_id != query_id) continue;
        if (b.role == ModelCompositionRole::ACTIVE_EVALUATOR) {
            actives.push_back(&b);
        }
    }
    if (actives.size() > 1u && !explicit_selection_policy) {
        std::vector<core::CommonResourceRef> targets;
        for (const auto* a : actives) targets.push_back(a->model_ref.resource);
        rep.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CONTENT_CONFLICT,
            "check",
            "Multiple active evaluators bound to query '" + std::string(query_id) + "' without composition policy",
            std::move(targets));
        return rep;
    }
    if (actives.empty()) {
        rep.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CAPABILITY_MISSING,
            "check",
            "No active evaluator registered for query '" + std::string(query_id) + "'",
            {});
        return rep;
    }

    const ModelRoleBinding* primary = actives.front();
    rep.active_model = primary->model_ref;
    if (primary->eval_fn) rep.active_value = primary->eval_fn(input_x);

    for (const auto& b : bindings) {
        if (b.query_id == query_id && b.role == ModelCompositionRole::COMPARISON_ONLY && b.eval_fn) {
            rep.comparison_results.emplace_back(b.model_ref, b.eval_fn(input_x));
        }
    }
    std::sort(
        rep.comparison_results.begin(), rep.comparison_results.end(),
        [](const auto& a, const auto& b) { return a.first < b.first; });
    rep.valid = true;
    return rep;
}

// EX-MODEL-02: Explicit Unit & Time-Domain Mapping
struct UnitDomainSpec {
    std::string unit{};
    std::string time_domain{"discrete_tick"};
    core::CommonSnapshotRef boundary{};
};

struct UnitMappingSpec {
    core::CommonVersionRef mapping_ref{};
    std::string source_unit{};
    std::string target_unit{};
    double scale{1.0};
    double offset{0.0};
    std::string source_time_domain{};
    std::string target_time_domain{};
};

struct UnitMappingEvaluation {
    bool valid{false};
    double mapped_input{0.0};
    double output_value{0.0};
    std::vector<core::CommonVersionRef> provenance_mappings{};
    core::CommonSnapshotRef input_boundary{};
    std::optional<core::CommonServiceError> error{};
};

[[nodiscard]] inline UnitMappingEvaluation EvaluateMappedUnitPipeline(
    double source_value,
    const UnitDomainSpec& src_spec,
    const UnitDomainSpec& dst_spec,
    const std::optional<UnitMappingSpec>& mapping,
    const std::function<double(double)>& consumer_fn
) {
    UnitMappingEvaluation out;
    out.input_boundary = src_spec.boundary;
    if (src_spec.unit != dst_spec.unit) {
        if (!mapping.has_value() ||
            mapping->source_unit != src_spec.unit ||
            mapping->target_unit != dst_spec.unit) {
            out.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CAPABILITY_MISSING,
                "check",
                "Missing unit mapping from '" + src_spec.unit + "' to '" + dst_spec.unit + "'",
                {src_spec.boundary.resource});
            return out;
        }
        out.mapped_input = source_value * mapping->scale + mapping->offset;
        out.provenance_mappings.push_back(mapping->mapping_ref);
    } else {
        out.mapped_input = source_value;
    }

    if (src_spec.time_domain != dst_spec.time_domain) {
        if (!mapping.has_value() ||
            mapping->source_time_domain != src_spec.time_domain ||
            mapping->target_time_domain != dst_spec.time_domain) {
            out.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CAPABILITY_MISSING,
                "check",
                "Missing time-domain mapping from '" + src_spec.time_domain + "' to '" + dst_spec.time_domain + "'",
                {src_spec.boundary.resource});
            return out;
        }
    }

    out.output_value = consumer_fn ? consumer_fn(out.mapped_input) : out.mapped_input;
    out.valid = true;
    return out;
}

// EX-MODEL-03 & EX-MODEL-04: Synchronous Coupled Fixed-Point Solver with Residual & Iteration Budget
struct CoupledSolverConfig {
    double initial_x{0.0};
    double initial_y{0.0};
    std::uint32_t max_rounds{64};
    double max_residual{1e-7};
    bool require_non_negative{true};
    core::CommonVersionRef solver_ref{};
};

struct CoupledSolveOutcome {
    bool converged{false};
    bool adopted{false};
    double x{0.0};
    double y{0.0};
    double final_residual_x{0.0};
    double final_residual_y{0.0};
    std::uint32_t rounds_executed{0};
    double boundary_x{0.0};
    double boundary_y{0.0};
    std::vector<std::pair<double, double>> temp_candidates{};
    std::optional<core::CommonServiceError> error{};
};

class CoupledSolverService {
public:
    [[nodiscard]] static CoupledSolveOutcome SolveSynchronous(
        const CoupledSolverConfig& cfg,
        const std::function<double(double)>& eval_x_from_y,
        const std::function<double(double)>& eval_y_from_x,
        double prev_boundary_x = 0.0,
        double prev_boundary_y = 0.0
    );

    [[nodiscard]] static CoupledSolveOutcome SolveOnWorldRuntime(
        kernel::WorldRuntime& rt,
        kernel::PersistentIdentity entity,
        core::u32 field_x,
        core::u32 field_y,
        const CoupledSolverConfig& cfg,
        const std::function<double(double)>& eval_x_from_y,
        const std::function<double(double)>& eval_y_from_x
    );

    [[nodiscard]] static core::ErrorCode IntegrateOdeOnWorldRuntime(
        kernel::WorldRuntime& rt,
        kernel::PersistentIdentity actor,
        const kernel::WorldOdeBinding& binding,
        double dt,
        const kernel::OdeDerivativeFn& deriv,
        double max_substep_dt = 0.0
    );
};

// EX-MODEL-05: Shared Resource Constraint Arbitration for Joint Atomic Adoption
struct ModelResourceContribution {
    core::CommonVersionRef model_ref{};
    std::int64_t requested_consume{0};
};

struct JointConstraintOutcome {
    bool adopted{false};
    std::int64_t available_after{0};
    std::int64_t total_consumed{0};
    std::vector<ModelResourceContribution> contributions{};
    std::optional<core::CommonResourceRef> joint_receipt{};
    std::optional<core::CommonServiceError> error{};
};

class SharedConstraintArbiter {
public:
    explicit SharedConstraintArbiter(std::int64_t initial_available, std::string authority = "worldloom.local");

    void BindWorldRuntime(
        kernel::WorldRuntime* live_runtime,
        kernel::PersistentIdentity resource_entity,
        core::u32 available_field_id
    );

    [[nodiscard]] const kernel::WorldRuntime* Runtime() const noexcept {return live_runtime_;}
    [[nodiscard]] std::int64_t Available() const noexcept { return available_; }

    [[nodiscard]] JointConstraintOutcome ArbitrateAndAdoptJointly(
        const std::vector<ModelResourceContribution>& proposals,
        std::string_view receipt_id
    );

    [[nodiscard]] JointConstraintOutcome TryJointAdopt(
        kernel::WorldRuntime& target_rt,
        std::span<const kernel::StateMutation> mutations,
        std::string_view receipt_id,
        std::optional<std::pair<kernel::PersistentIdentity, core::u32>> budget_field = std::nullopt,
        std::int64_t required_budget = 0
    );

private:
    std::int64_t available_{0};
    std::string authority_;
    kernel::WorldRuntime* live_runtime_{};
    kernel::PersistentIdentity bound_entity_{};
    core::u32 bound_field_id_{};
};

// EX-MODEL-06: Dynamic Set/Existence Dependency Validation Before Adoption
struct DynamicRestrictionGuardResult {
    bool adopted{false};
    bool approved{false};
    std::uint64_t read_dependency_rev{0};
    std::uint64_t current_dependency_rev{0};
    std::optional<core::CommonResourceRef> new_restriction{};
    std::optional<core::CommonServiceError> error{};
};

class DynamicDependencyAdoptionGuard {
public:
    explicit DynamicDependencyAdoptionGuard(std::string authority = "worldloom.local") : authority_(std::move(authority)) {}
    [[nodiscard]] std::uint64_t RestrictionRevision() const noexcept { return restriction_rev_; }
    [[nodiscard]] bool IsApproved() const noexcept { return approved_; }
    [[nodiscard]] std::size_t ActiveRestrictionCount() const noexcept { return restrictions_.size(); }

    void AddRestriction(const core::CommonResourceRef& restriction_ref);
    void RemoveRestriction(const core::CommonResourceRef& restriction_ref);

    [[nodiscard]] std::pair<std::uint64_t, std::size_t> ReadActiveRestrictionsForCandidate() const {
        return {restriction_rev_, restrictions_.size()};
    }

    [[nodiscard]] DynamicRestrictionGuardResult TryAdoptApproval(
        std::uint64_t candidate_read_rev,
        std::size_t candidate_observed_count
    );

private:
    std::string authority_;
    std::set<core::CommonResourceRef> restrictions_{};
    std::uint64_t restriction_rev_{1};
    bool approved_{false};
};

// EX-MODEL-10: Cache Anomaly Inspection, Rebuild & Required/Optional Payload Recovery
struct AnomalyRecoveryReport {
    bool anomaly_detected{false};
    bool rebuilt_ok{false};
    std::int64_t available_after{0};
    std::int64_t reserved_after{0};
    std::string sampling_coverage{};
    std::optional<core::CommonServiceError> error{};
};

class AnomalyCacheRecoveryService {
public:
    struct Balance {
        kernel::Revision revision{};
        std::int64_t available{}, reserved{};
        bool operator==(const Balance&) const = default;
    };
    [[nodiscard]] std::optional<Balance> Query(kernel::PersistentIdentity resource, core::u32 field) const;
    [[nodiscard]] AnomalyRecoveryReport Rebuild(const kernel::WorldCheckpoint& boundary, kernel::PersistentIdentity resource,
                                                core::u32 field, bool authorized, const core::CommonResourceRef& target);

private:
    std::map<std::pair<kernel::PersistentIdentity, core::u32>, Balance> balances_;
};

// ============================================================================
// 2. Evolution Policies & Rule/Model/Semantics Changes (EX-EVOLVE-01..07)
// ============================================================================

class EvolutionChangeCoordinator {
public:
    // EX-EVOLVE-03: Detect actual change categories regardless of candidate label.
    struct CompoundChangeClassification {
        std::vector<std::string> actual_categories{};
        bool requires_manual_confirmation{false};
        bool adopted{false};
    };

    [[nodiscard]] static CompoundChangeClassification ClassifyAndCheckCompoundChange(
        bool touches_content,
        bool touches_model_binding,
        const std::map<std::string, AdoptionMode>& policy_by_category,
        bool manual_confirmed
    );

    // EX-EVOLVE-04: Unique resource & active reservation preservation invariant during evolution.
    [[nodiscard]] static std::optional<core::CommonServiceError> ValidateEvolutionPreservation(
        const std::set<std::string>& existing_unique_items,
        const std::set<std::string>& candidate_new_unique_items,
        const std::set<std::string>& active_reservations,
        const std::set<std::string>& candidate_retained_reservations,
        const core::CommonResourceRef& target
    );
};

} // namespace worldloom::package
