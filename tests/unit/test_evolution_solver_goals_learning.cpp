#include <worldloom/package/evolution_and_solver_service.hpp>
#include <worldloom/core/sha256.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::package;

namespace {

unsigned g_checks = 0;
unsigned g_failures = 0;

void Check(bool ok, const char* msg) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAILURE #%u: %s\n", g_failures, msg);
    }
}

void Require(bool ok, const char* msg) {
    Check(ok, msg);
    if (!ok) {
        std::fprintf(stderr, "ABORTING due to failed requirement: %s\n", msg);
        std::exit(1);
    }
}

CommonVersionRef MakeVer(std::string kind, std::string id, std::string ver = "1") {
    return CommonVersionRef{
        CommonResourceRef{"worldloom.local", std::move(kind), std::move(id)},
        ver,
        Sha256::HashPrefixedHex(ver + ":" + id)};
}

void TestExModel01To10() {
    // EX-MODEL-01: Two ACTIVE_EVALUATOR without policy conflict vs ACTIVE + COMPARISON_ONLY order invariance.
    const auto mA = MakeVer("model", "A-yx");
    const auto mB = MakeVer("model", "B-y2x");
    const RoleCompositionReport conflict_r = EvaluateRoleComposition("q.y", 2.0, {
        ModelRoleBinding{"q.y", mA, ModelCompositionRole::ACTIVE_EVALUATOR, "eval", [](double x) { return x; }},
        ModelRoleBinding{"q.y", mB, ModelCompositionRole::ACTIVE_EVALUATOR, "eval", [](double x) { return 2.0 * x; }},
    });
    Check(!conflict_r.valid && conflict_r.error->code == ServiceErrorCode::WL_CONTENT_CONFLICT,
          "EX-MODEL-01: Two active evaluators without policy return WL_CONTENT_CONFLICT");

    const RoleCompositionReport order_ab = EvaluateRoleComposition("q.y", 2.0, {
        ModelRoleBinding{"q.y", mA, ModelCompositionRole::ACTIVE_EVALUATOR, "eval", [](double x) { return x; }},
        ModelRoleBinding{"q.y", mB, ModelCompositionRole::COMPARISON_ONLY, "compare", [](double x) { return 2.0 * x; }},
    });
    const RoleCompositionReport order_ba = EvaluateRoleComposition("q.y", 2.0, {
        ModelRoleBinding{"q.y", mB, ModelCompositionRole::COMPARISON_ONLY, "compare", [](double x) { return 2.0 * x; }},
        ModelRoleBinding{"q.y", mA, ModelCompositionRole::ACTIVE_EVALUATOR, "eval", [](double x) { return x; }},
    });
    Check(order_ab.valid && order_ba.valid &&
              *order_ab.active_value == 2.0 && *order_ba.active_value == 2.0 &&
              order_ab.comparison_results.front().second == 4.0 &&
              order_ba.comparison_results.front().second == 4.0,
          "EX-MODEL-01: Active evaluator=2, comparison=4, invariant to completion order");

    // EX-MODEL-02: cm -> m missing mapping vs explicit versioned mapping 100cm -> 1m -> y=2m.
    const UnitDomainSpec src_cm{"cm", "discrete_tick", {CommonResourceRef{"worldloom.local", "world", "W"}, "1"}};
    const UnitDomainSpec dst_m{"m", "discrete_tick", {CommonResourceRef{"worldloom.local", "world", "W"}, "1"}};
    const auto add_one_m = [](double len_m) { return len_m + 1.0; };
    const UnitMappingEvaluation unmapped = EvaluateMappedUnitPipeline(100.0, src_cm, dst_m, std::nullopt, add_one_m);
    Check(!unmapped.valid && unmapped.error->code == ServiceErrorCode::WL_CAPABILITY_MISSING,
          "EX-MODEL-02: Missing cm->m mapping rejected");

    const UnitMappingSpec cm_to_m{
        MakeVer("mapping", "cm-to-m"), "cm", "m", 0.01, 0.0, "discrete_tick", "discrete_tick"};
    const UnitMappingEvaluation mapped = EvaluateMappedUnitPipeline(100.0, src_cm, dst_m, cm_to_m, add_one_m);
    Check(mapped.valid && std::abs(mapped.mapped_input - 1.0) < 1e-9 &&
              std::abs(mapped.output_value - 2.0) < 1e-9 && !mapped.provenance_mappings.empty(),
          "EX-MODEL-02: Bound cm->m mapping yields input 1m, output 2m with mapping provenance");

    // EX-MODEL-03: Coupled solver x=(y+2)/2, y=x/2 converging in <= 64 rounds within 1e-6 of (4/3, 2/3).
    CoupledSolverConfig scfg{0.0, 0.0, 64u, 1e-7, true, MakeVer("solver", "jacobi")};
    const auto eq_x = [](double y) { return (y + 2.0) / 2.0; };
    const auto eq_y = [](double x) { return x / 2.0; };
    const CoupledSolveOutcome solved = CoupledSolverService::SolveSynchronous(scfg, eq_x, eq_y);
    Check(solved.converged && solved.adopted &&
              std::abs(solved.x - 4.0 / 3.0) <= 1e-6 &&
              std::abs(solved.y - 2.0 / 3.0) <= 1e-6,
          "EX-MODEL-03: Synchronous coupled solver converges cleanly within 1e-6 of (4/3, 2/3)");

    // EX-MODEL-04: 1-round iteration budget hits x=1, y=0, residual 0.5, rejects budget & keeps unadopted.
    CoupledSolverConfig budget1{0.0, 0.0, 1u, 1e-7, true, MakeVer("solver", "jacobi")};
    const CoupledSolveOutcome exhausted = CoupledSolverService::SolveSynchronous(budget1, eq_x, eq_y, 0.0, 0.0);
    Check(!exhausted.converged && !exhausted.adopted &&
              std::abs(exhausted.x - 1.0) < 1e-9 && std::abs(exhausted.y - 0.0) < 1e-9 &&
              std::abs(exhausted.final_residual_y - 0.5) < 1e-9 &&
              exhausted.error->code == ServiceErrorCode::WL_BUDGET_EXHAUSTED,
          "EX-MODEL-04: 1-round iteration budget reports x=1, y=0, residual=0.5, unadopted");

    // EX-MODEL-05: Shared resource limit 10: 7+6 rejected preserving 10; 7+3 adopted leaving 0.
    SharedConstraintArbiter arbiter(10);
    const JointConstraintOutcome over = arbiter.ArbitrateAndAdoptJointly(
        {{mA, 7}, {mB, 6}}, "r-over");
    Check(!over.adopted && over.total_consumed == 13 && arbiter.Available() == 10 &&
              over.error->code == ServiceErrorCode::WL_BUDGET_EXHAUSTED,
          "EX-MODEL-05: 7+6=13 exceeds available 10 and preserves resource 10");
    const JointConstraintOutcome exact = arbiter.ArbitrateAndAdoptJointly(
        {{mA, 7}, {mB, 3}}, "r-exact");
    Check(exact.adopted && exact.total_consumed == 10 && arbiter.Available() == 0 &&
              exact.joint_receipt.has_value(),
          "EX-MODEL-05: Revised 7+3=10 atomically adopted with balance 0 and joint receipt");

    // EX-MODEL-06: Dynamic existence dependency invalidated by new restriction before adoption.
    DynamicDependencyAdoptionGuard dyn_guard;
    const auto [read_rev, read_cnt] = dyn_guard.ReadActiveRestrictionsForCandidate();
    dyn_guard.AddRestriction(CommonResourceRef{"worldloom.local", "restriction", "ban-1"});
    const DynamicRestrictionGuardResult stale = dyn_guard.TryAdoptApproval(read_rev, read_cnt);
    Check(!stale.adopted && !dyn_guard.IsApproved() &&
              stale.error->code == ServiceErrorCode::WL_REVISION_CONFLICT,
          "EX-MODEL-06: New restriction invalidates approval candidate preserving approved=false");

    const CommonResourceRef mref{"worldloom.local", "model", "res-model"};
    {
        using namespace worldloom::kernel;
        WorldRuntime live({680, 1});
        const auto actor = live.CreateEntity({}, {{1, PropertyValue(i64{10})}}).identity;
        RuleDefinition hold;
        hold.evaluator = [](const ActionSnapshot& s) {
            ActionEvaluation e;
            e.state = s.request.requested_state;
            if (s.request.action_id == 0) e.reservation_mutations = {{s.request.actor, 1, MutationOp::ADD, PropertyValue(i64{-3})}};
            return e;
        };
        Require(live.RegisterRuleSet(1, hold) == ErrorCode::SUCCESS, "install reservation rule");
        AnomalyCacheRecoveryService cache;
        Require(cache.Rebuild(live.ExportCheckpoint(), actor, 1, true, mref).rebuilt_ok, "populate balance cache");
        ActionRequest start; start.address = live.GetAddress(); start.actor = actor; start.rule_id = 1;
        const auto action = live.StartLongAction(start);
        Require(action.Succeeded() && cache.Query(actor, 1)->available == 10, "reservation changed authority while the old cache remains readable");
        const auto rebuilt = cache.Rebuild(live.ExportCheckpoint(), actor, 1, true, mref);
        const auto balance = cache.Query(actor, 1);
        Check(rebuilt.anomaly_detected && rebuilt.rebuilt_ok && balance && balance->available == 7 && balance->reserved == 3 &&
              live.ExportCheckpoint().active_actions.contains(action.action_id), "repair retained balance without consuming the in-flight reservation");
    }

}

void TestExEvolve01To07() {
    // EX-EVOLVE-03: Compound candidate changing both content (auto) & model_binding (manual) awaits review.
    const std::map<std::string, AdoptionMode> pols{
        {"content", AdoptionMode::AUTO_ADOPT}, {"model_binding", AdoptionMode::MANUAL_CONFIRM}};
    const auto c1 = EvolutionChangeCoordinator::ClassifyAndCheckCompoundChange(true, true, pols, false);
    const auto c2 = EvolutionChangeCoordinator::ClassifyAndCheckCompoundChange(true, true, pols, true);
    Check(c1.actual_categories.size() == 2u && c1.requires_manual_confirmation && !c1.adopted && c2.adopted,
          "EX-EVOLVE-03: Compound candidate classifies both categories and adopts only after confirmation");

    // EX-EVOLVE-04: Uniqueness & active reservation violation rejected cleanly.
    const CommonResourceRef world_target{"worldloom.local", "world", "W-EV4"};
    const auto dup_err = EvolutionChangeCoordinator::ValidateEvolutionPreservation(
        {"crystal-1"}, {"crystal-1"}, {"res-1"}, {"res-1"}, world_target);
    const auto drop_err = EvolutionChangeCoordinator::ValidateEvolutionPreservation(
        {"crystal-1"}, {}, {"res-1"}, {}, world_target);
    const auto clean_ok = EvolutionChangeCoordinator::ValidateEvolutionPreservation(
        {"crystal-1"}, {}, {"res-1"}, {"res-1"}, world_target);
    Check(dup_err.has_value() && dup_err->code == ServiceErrorCode::WL_CONTENT_CONFLICT &&
              drop_err.has_value() && drop_err->code == ServiceErrorCode::WL_RULE_REJECTED &&
              !clean_ok.has_value(),
          "EX-EVOLVE-04: Evolution rejects duplicate unique identity and dropped reservations cleanly");


}

} // namespace

int main() {
    TestExModel01To10();
    TestExEvolve01To07();

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %u/%u checks\n", g_failures, g_checks);
        return 1;
    }
    std::printf("status=passed suite=evolution_solver_goals_learning checks=%u\n", g_checks);
    return 0;
}
