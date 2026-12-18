#include <worldloom/kernel/branch_history_lifecycle_service.hpp>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::kernel;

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

CommonRequestContext MakeCtx(std::string bk) {
    CommonRequestContext ctx;
    ctx.scope.project = CommonResourceRef{"worldloom.local", "project", "P-BHL"};
    ctx.service_profile = CommonVersionRef{
        CommonResourceRef{"worldloom.local", "service_profile", "p1"}, "1", "sha256:p1"};
    ctx.purpose = "branch_history_lifecycle_test";
    ctx.business_key = std::move(bk);
    return ctx;
}

void TestExBranch01To07() {
    BranchAndAdoptionService bs("worldloom.local");
    const CommonPrincipalRef actor{"worldloom.local", "branch-admin"};
    const CommonScope wild{CommonResourceRef{"worldloom.local", "project", "P-BHL"},
                           std::nullopt, std::nullopt, std::nullopt, std::nullopt};
    bs.Authorization().GrantPermission(actor, "branch:adopt", wild);
    bs.Authorization().GrantPermission(actor, "operation:deliver", wild);

    // EX-BRANCH-01 & 03: Source t=0, C=10 -> advance to t=1, C=11; start action cost 2 duration 2 at t=0.
    BranchContextState main_b;
    main_b.stable_branch_id = "br-main";
    main_b.metadata_slot = 0;
    main_b.t = 0;
    main_b.c = 10;
    main_b.definition_version = "V1";
    main_b.x = 2;
    main_b.resource_r = 8; // 10 - 2 at t=0
    main_b.actions.push_back(InFlightBranchAction{"act-0", 0, 2, 2, false, "br-main"});
    bs.SeedSourceBranch(main_b);

    bs.AdvanceBranchCounter("br-main", 1); // source at t=1, C=11
    const auto br_a = bs.CreateBranchFromBoundary(
        "br-main", "br-a", 1, 1, "V1", "manual_confirm", true, true, true, true);
    Require(br_a.has_value() && br_a->t == 1 && br_a->c == 11, "fork branch A at t=1, C=11");

    bs.AdvanceBranchCounter("br-main", 2); // source reaches t=3, C=13 (action completes t=2, R=8)
    bs.AdvanceBranchCounter("br-a", 1);    // branch A reaches t=2, C=12 (action completes t=2, R=8)
    const auto main_after = bs.GetBranchByStableRef("br-main");
    const auto a_after = bs.GetBranchByStableRef("br-a");
    Check(main_after->t == 3 && main_after->c == 13 &&
              a_after->t == 2 && a_after->c == 12 &&
              main_after->actions.front().completed && a_after->actions.front().completed &&
              a_after->resource_r == 8 && bs.QueryY("br-a") == 2,
          "EX-BRANCH-01/02/03: Source advances t=3/C=13, fork advances t=2/C=12, inherited action completes R=8, V1 y=2");

    // EX-BRANCH-02: Target branch V2 without mapping vs with explicit migration/policy -> y=4.
    CommonServiceError br_err;
    Check(!bs.CreateBranchFromBoundary("br-main", "br-bad-pol", 2, 1, "V1", "", false, true, true, false, &br_err).has_value() &&
              br_err.code == ServiceErrorCode::WL_RULE_REJECTED,
          "EX-BRANCH-02: Missing branch policy rejects cleanly");
    Check(!bs.CreateBranchFromBoundary("br-main", "br-bad-mig", 2, 1, "V2", "auto", true, false, true, false, &br_err).has_value() &&
              br_err.code == ServiceErrorCode::WL_CAPABILITY_MISSING,
          "EX-BRANCH-02: Missing V1->V2 migration rejected cleanly");
    const auto br_v2 = bs.CreateBranchFromBoundary(
        "br-main", "br-v2", 2, 1, "V2", "auto", true, true, true, false);
    Check(br_v2.has_value() && bs.QueryY("br-v2") == 4,
          "EX-BRANCH-02: Explicit V2 migration yields y=4");

    // EX-BRANCH-04: Base Gold=100, Stock=30; -20 -20 -> -10 rejected; +20/+30 issuance yields Gold=150.
    const auto over_stock = bs.CombineBranchStockTransfers("br-a", {{20, -20}, {20, -20}}, false, actor, MakeCtx("bk-st-over"));
    Check(!over_stock.Succeeded() && over_stock.error->code == ServiceErrorCode::WL_RULE_REJECTED &&
              bs.GetBranchByStableRef("br-a")->stock == 30 && bs.GetBranchByStableRef("br-a")->gold == 100,
          "EX-BRANCH-04: Combined -20,-20 violating Stock>=0 preserves original boundary");
    const auto issued_ok = bs.CombineBranchStockTransfers("br-a", {{20, 0}, {30, 0}}, true, actor, MakeCtx("bk-st-issue"));
    const auto issued_replay = bs.CombineBranchStockTransfers("br-a", {{20, 0}, {30, 0}}, true, actor, MakeCtx("bk-st-issue"));
    Check(issued_ok.Succeeded() && issued_replay.Succeeded() &&
              issued_replay.operation->operation == issued_ok.operation->operation &&
              bs.GetBranchByStableRef("br-a")->gold == 150,
          "EX-BRANCH-04/07: Independent +20,+30 budgets produce Gold=150 & replay cleanly by business_key");

    // EX-BRANCH-05: Identity, origin, unit/type & SET vs ADD conflicts.
    const SlotCandidateDelta s_id1{"k", "id-1", "orig-1", "gold", "int", SlotOpKind::ADD_DELTA, 4};
    const SlotCandidateDelta s_id2{"k", "id-2", "orig-2", "gold", "int", SlotOpKind::ADD_DELTA, 4};
    Check(!BranchAndAdoptionService::EvaluateSlotMerge(3, s_id1, s_id2).ok,
          "EX-BRANCH-05: Distinct persistent identities collide cleanly");
    const SlotCandidateDelta s_set{"k", "id-1", "orig-1", "gold", "int", SlotOpKind::SET_EXACT, 4};
    const SlotMergeResult op_conflict = BranchAndAdoptionService::EvaluateSlotMerge(3, s_set, s_id1);
    Check(!op_conflict.ok && op_conflict.error->code == ServiceErrorCode::WL_RULE_REJECTED,
          "EX-BRANCH-05: SET 4 vs ADD 4 without op composition rule returns WL_RULE_REJECTED");

    // EX-BRANCH-06: Empty, target-only 2, source-only 2, shared+tails, capacity, duplicate, stale recheck.
    Check(BranchAndAdoptionService::MergeFieldFixtures({}, {}, 4, true, false).merged_fields.empty(),
          "EX-BRANCH-06: Empty merge fixture yields empty map");
    const auto tail_m = BranchAndAdoptionService::MergeFieldFixtures(
        {{"c", "t"}, {"t_tail", "1"}}, {{"c", "s"}, {"s_tail", "2"}}, 4, true, false);
    Check(tail_m.ok && tail_m.merged_fields.size() == 3u &&
              tail_m.merged_fields.at("t_tail") == "1" && tail_m.merged_fields.at("s_tail") == "2",
          "EX-BRANCH-06: Preserves both target & source tail entries");
    Check(!BranchAndAdoptionService::MergeFieldFixtures(
              {{"a", "1"}, {"b", "2"}}, {{"c", "3"}}, 2, true, false).ok,
          "EX-BRANCH-06: Capacity exceeded rejected cleanly");
    Check(!BranchAndAdoptionService::MergeFieldFixtures(
              {{"a", "1"}}, {{"a", "2"}}, 4, true, true).ok,
          "EX-BRANCH-06: Post-candidate obligation change forces re-check");

    // EX-BRANCH-07: Recycled metadata slot still resolves stable branch ref; missing source returns exact error.
    bs.RecycleMetadataSlotForNewBranch(1, "br-unrelated");
    Check(bs.GetBranchByStableRef("br-a")->stable_branch_id == "br-a",
          "EX-BRANCH-07: Stable branch reference resolves after metadata slot reuse");
    bs.SetSourceArchiveAvailable("br-a", false);
    CommonServiceError miss_src;
    Check(!bs.GetBranchByStableRef("br-a", &miss_src).has_value() &&
              miss_src.code == ServiceErrorCode::WL_PERSISTENCE_FAILED,
          "EX-BRANCH-07: Unavailable source archive returns specific persistence error");
}

void TestExHistory01To08() {
    HistoryAndRecomputeService hs("worldloom.local");
    const CommonPrincipalRef actor{"worldloom.local", "hist-admin"};
    const CommonScope wild{CommonResourceRef{"worldloom.local", "project", "P-BHL"},
                           std::nullopt, std::nullopt, std::nullopt, std::nullopt};
    hs.Authorization().GrantPermission(actor, "history:adopt", wild);
    hs.Authorization().GrantPermission(actor, "operation:deliver", wild);

    // EX-HISTORY-01: r1 created at t=10 with founded_time=2, resource=3, obligation due t=12.
    const auto r1 = hs.AtRevision(1);
    Check(r1.world_time == 10 && r1.founded_time == 2 && r1.resource == 3 && r1.obligation_due_time == 12 &&
              !r1.a_birthplace.has_value(),
          "EX-HISTORY-01: r1 answers historical founded@t2 & current resource=3/due=t12");

    // EX-HISTORY-02: Unknown birthplace completed as North City at r2 (clock stays 10); B learns at t=11 -> r3.
    Require(hs.CompleteBirthplace("North City", "completion:r2", false), "complete birthplace -> North City");
    hs.RecordActorBLearnedBirthplace(11); // r3
    Check(!hs.AtRevision(1).a_birthplace.has_value() &&
              *hs.AtRevision(2).a_birthplace == "North City" &&
              hs.AtRevision(2).world_time == 10 &&
              !hs.QueryActorBKnowledgeOfT2(3, true).has_value() &&
              hs.QueryActorBKnowledgeOfT2(3, false) == "North City",
          "EX-HISTORY-02: r1@t2 stays unknown, r2@t2 is North City, B@t2 under r3 is unknown while current is North City");

    // EX-HISTORY-03: Confirmed birthplace conflict preserves original vs explicit revision override.
    CommonServiceError hconf;
    Check(!hs.CompleteBirthplace("South City", "bad", false, &hconf) &&
              hconf.code == ServiceErrorCode::WL_CONTENT_CONFLICT &&
              *hs.Current().a_birthplace == "North City",
          "EX-HISTORY-03: Confirmed history conflict preserves existing North City");
    Require(hs.CompleteBirthplace("South City", "branch-rev", true), "explicit history revision override");
    Check(*hs.Current().a_birthplace == "South City" && *hs.AtRevision(2).a_birthplace == "North City",
          "EX-HISTORY-03: Both historical explanations remain queryable across revisions");

    // EX-HISTORY-04 & 05: Archival description leaves runtime resource=3 untouched; r2 eligibility boundary.
    hs.SetArchiveDistrictDescription("Old Quarter");
    Check(hs.Current().archive_old_district_name == "Old Quarter" && hs.Current().resource == 3,
          "EX-HISTORY-04: Archive note leaves runtime resource=3 intact");
    hs.RegisterInheritanceEligibility();
    Check(!hs.AtRevision(1).a_eligible_registered && hs.Current().a_eligible_registered,
          "EX-HISTORY-05: Eligibility registered from latest boundary without rewriting past r1");

    // EX-HISTORY-06, 07, 08: Recompute preview N=6 keeping N=4; completed external op O executed once; dep change conflict & replay recovery.
    hs.SeedCompletedExternalOp("ext-op-O");
    const auto prev = hs.PreviewHistoricalAddition(2);
    Check(prev.source_n == 4 && prev.preview_n == 6 && hs.Current().n_accumulated == 4 &&
              hs.ExternalExecutionCount() == 1u,
          "EX-HISTORY-06/07: Isolated recompute previews N=6 while keeping source N=4 and external count 1");

    const std::uint64_t stale_dep = prev.captured_dep_rev;
    hs.AdvanceDependencyRevision();
    const auto stale_adopt = hs.AdoptRecomputeCandidate(6, stale_dep, actor, MakeCtx("bk-hist-stale"));
    Check(!stale_adopt.Succeeded() && stale_adopt.error->code == ServiceErrorCode::WL_REVISION_CONFLICT &&
              hs.Current().n_accumulated == 4,
          "EX-HISTORY-08: Stale dependency revision blocks history adoption keeping N=4");

    const auto fresh_prev = hs.PreviewHistoricalAddition(2);
    const auto ok_adopt = hs.AdoptRecomputeCandidate(6, fresh_prev.captured_dep_rev, actor, MakeCtx("bk-hist-ok"));
    const auto ok_replay = hs.AdoptRecomputeCandidate(6, fresh_prev.captured_dep_rev, actor, MakeCtx("bk-hist-ok"));
    Check(ok_adopt.Succeeded() && ok_replay.Succeeded() &&
              ok_replay.operation->operation == ok_adopt.operation->operation &&
              hs.Current().n_accumulated == 6 && hs.ExternalExecutionCount() == 1u,
          "EX-HISTORY-07/08: Fresh recompute adopts N=6, replays cleanly, and preserves external count 1");
}

void TestExLifecycle01To03() {
    EntityLifecycleAndTopologyService es("worldloom.local");
    const CommonPrincipalRef actor{"worldloom.local", "entity-admin"};
    const CommonScope wild{CommonResourceRef{"worldloom.local", "project", "P-BHL"},
                           std::nullopt, std::nullopt, std::nullopt, std::nullopt};
    es.Authorization().GrantPermission(actor, "entity:split", wild);
    es.Authorization().GrantPermission(actor, "entity:merge", wild);
    es.Authorization().GrantPermission(actor, "operation:deliver", wild);

    const CommonResourceRef ent_a{"worldloom.local", "entity", "A"};
    const CommonResourceRef ent_p{"worldloom.local", "entity", "P"};
    const CommonResourceRef ent_s1{"worldloom.local", "entity", "S1"};
    const CommonResourceRef ent_s2{"worldloom.local", "entity", "S2"};
    const CommonResourceRef ent_m{"worldloom.local", "entity", "M"};

    // EX-LIFECYCLE-01: Decommissioning entity with active dependencies rejected until handled; historical ref persists.
    es.UpsertEntity(EntityRecord{ent_a, false, 5, {}, {"ob-1"}, {"act-1"}, {"res-1"}, {"ctrl-1"}});
    CommonServiceError derr;
    Check(!es.TryDecommissionEntity(ent_a, false, false, false, false, &derr) &&
              derr.code == ServiceErrorCode::WL_RULE_REJECTED &&
              !es.ResolveEntityHistorical(ent_a)->decommissioned,
          "EX-LIFECYCLE-01: Active obligation/action/reservation blocks decommission");
    Check(es.TryDecommissionEntity(ent_a, true, true, true, true) &&
              es.ResolveEntityHistorical(ent_a)->decommissioned,
          "EX-LIFECYCLE-01: Handled dependencies allow decommission while historical ref resolves");

    // EX-LIFECYCLE-02: Split P (R=7, X) -> S1 (4, X), S2 (3); duplicate X rejected; idempotent replay; merge restores P->M.
    es.UpsertEntity(EntityRecord{ent_p, false, 7, {"X"}, {"ob-p"}, {}, {}, {}});
    const auto dup_x = es.SplitEntity(
        ent_p, {{ent_s1, 4, {"X"}}, {ent_s2, 3, {"X"}}}, actor, MakeCtx("bk-split-dup"));
    Check(!dup_x.Succeeded() && dup_x.error->code == ServiceErrorCode::WL_CONTENT_CONFLICT &&
              !es.ResolveEntityHistorical(ent_p)->decommissioned,
          "EX-LIFECYCLE-02: Assigning unique item X to both split targets rejected with WL_CONTENT_CONFLICT");

    const auto split_ok = es.SplitEntity(
        ent_p, {{ent_s1, 4, {"X"}}, {ent_s2, 3, {}}}, actor, MakeCtx("bk-split-ok"));
    const auto split_replay = es.SplitEntity(
        ent_p, {{ent_s1, 4, {"X"}}, {ent_s2, 3, {}}}, actor, MakeCtx("bk-split-ok"));
    Check(split_ok.Succeeded() && split_replay.Succeeded() &&
              split_replay.operation->operation == split_ok.operation->operation &&
              es.ResolveEntityHistorical(ent_p)->decommissioned &&
              es.ResolveEntityHistorical(ent_s1)->resource == 4 &&
              es.ResolveEntityHistorical(ent_s1)->unique_items.contains("X") &&
              es.ResolveEntityHistorical(ent_s2)->resource == 3,
          "EX-LIFECYCLE-02: Split transfers R=4+X and R=3 atomically and replays idempotently");

    const auto merge_ok = es.MergeEntities({ent_s1, ent_s2}, ent_m, actor, MakeCtx("bk-merge-ok"));
    Check(merge_ok.Succeeded() &&
              es.ResolveEntityHistorical(ent_m)->resource == 7 &&
              es.ResolveEntityHistorical(ent_m)->unique_items.contains("X") &&
              es.ResolveEntityHistorical(ent_m)->active_obligations.contains("ob-p"),
          "EX-LIFECYCLE-02: Merge consolidates resources, unique items, and obligations onto target entity");

    // EX-LIFECYCLE-03: Multi-fact relation facts R1, R2 aggregated into single topology edge.
    const CommonResourceRef u{"worldloom.local", "entity", "U"};
    const CommonResourceRef v{"worldloom.local", "entity", "V"};
    es.AddRelationFact({"R1", "alliance", u, v, true, 1, std::nullopt});
    es.AddRelationFact({"R2", "alliance", u, v, true, 2, std::nullopt});
    Check(es.FactCountForPair(u, v, true) == 2u && es.QueryTopologyEdge(u, v).has_edge &&
              es.QueryTopologyEdge(u, v).backing_facts.size() == 2u,
          "EX-LIFECYCLE-03: R1 & R2 aggregate into 1 binary topology edge");

    es.CloseRelationFact("R1", 3);
    Check(es.FactCountForPair(u, v, true) == 1u && es.QueryTopologyEdge(u, v).has_edge &&
              es.QueryTopologyEdge(u, v).backing_facts == std::vector<std::string>{"R2"},
          "EX-LIFECYCLE-03: Closing R1 preserves topology edge via active R2");

    es.CloseRelationFact("R2", 4, false); // stale check before projection rebuild
    Check(es.QueryTopologyEdge(u, v).stale_projection,
          "EX-LIFECYCLE-03: Unrebuilt topology reports stale_projection with revision mismatch");
    es.RebuildTopologyProjection();
    Check(!es.QueryTopologyEdge(u, v).has_edge && !es.QueryTopologyEdge(u, v).stale_projection,
          "EX-LIFECYCLE-03: After R2 closed & projection rebuilt, topology edge removed");
}

} // namespace

int main() {
    TestExBranch01To07();
    TestExHistory01To08();
    TestExLifecycle01To03();

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %u/%u checks\n", g_failures, g_checks);
        return 1;
    }
    std::printf("status=passed suite=branch_history_and_lifecycle checks=%u\n", g_checks);
    return 0;
}
