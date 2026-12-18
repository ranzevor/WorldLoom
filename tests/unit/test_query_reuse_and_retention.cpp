#include <worldloom/kernel/query_reuse_retention_service.hpp>
#include <chrono>
#include <fstream>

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

void TestQuery01To05() {
    // EX-QUERY-01: Fixed snapshot r10={A,B,C} vs continuous evolving r11={A,C,D}
    {
        ComposedQueryPaginationService svc;
        svc.SetSnapshotItems(10, {"A", "B", "C"});
        const QueryCursorContext ctx{"app1", "main", "v1", ""};

        auto fixed_p1 = svc.StartQuery(ctx, PaginationMode::FIXED_SNAPSHOT, 10, 2);
        Check(fixed_p1.ok && fixed_p1.items == std::vector<std::string>{"A", "B"} && fixed_p1.has_more,
              "EX-QUERY-01 fixed snapshot p1 at r10 returns A,B");

        svc.SetSnapshotItems(11, {"A", "C", "D"});
        auto fixed_p2 = svc.NextPage(fixed_p1.next_cursor_id, ctx);
        Check(fixed_p2.ok && fixed_p2.items == std::vector<std::string>{"C"} && !fixed_p2.has_more &&
                  fixed_p2.observed_revisions[0] == 10,
              "EX-QUERY-01 fixed snapshot p2 continues at r10 returning C despite r11 changes");

        ComposedQueryPaginationService evo;
        evo.SetSnapshotItems(10, {"A", "B", "C"});
        auto evo_p1 = evo.StartQuery(ctx, PaginationMode::CONTINUOUS_EVOLVING, 10, 2);
        evo.SetSnapshotItems(11, {"A", "C", "D"});
        auto evo_p2 = evo.NextPage(evo_p1.next_cursor_id, ctx);
        Check(evo_p1.items == std::vector<std::string>{"A", "B"} && evo_p1.observed_revisions[0] == 10 &&
                  evo_p2.items == std::vector<std::string>{"C", "D"} && evo_p2.observed_revisions[0] == 11,
              "EX-QUERY-01 continuous evolving mode reports page 1 at r10 {A,B} and page 2 at r11 {C,D}");
    }

    // EX-QUERY-02 & 03: Cursor context conflicts, view filtering, expiry, empty vs failed/missing
    {
        ComposedQueryPaginationService svc;
        svc.SetSnapshotItems(10, {"A", "B", "C", "D"});
        const QueryCursorContext ctx{"P", "A", "v1", ""};
        auto p1 = svc.StartQuery(ctx, PaginationMode::FIXED_SNAPSHOT, 10, 2, 5);
        Check(p1.ok && !p1.next_cursor_id.empty(), "EX-QUERY-02 cursor issued");

        auto wrong_br = svc.NextPage(p1.next_cursor_id, QueryCursorContext{"P", "B", "v1", ""});
        auto wrong_app = svc.NextPage(p1.next_cursor_id, QueryCursorContext{"Q", "A", "v1", ""});
        auto wrong_flt = svc.NextPage(p1.next_cursor_id, QueryCursorContext{"P", "A", "v1", "X"});
        Check(!wrong_br.ok && wrong_br.error && wrong_br.error->code == ServiceErrorCode::WL_CONTENT_CONFLICT &&
                  !wrong_app.ok && !wrong_flt.ok,
              "EX-QUERY-02 wrong branch, app, or filter rejected with conflict & recovery entrypoint");

        // View permission changes before page 2
        svc.SetViewPermissions("P", "v1", {"C"});
        auto p2 = svc.NextPage(p1.next_cursor_id, ctx);
        Check(p2.ok && p2.items == std::vector<std::string>{"D"},
              "EX-QUERY-02 revoked item C filtered under live view permissions");

        // Expiry check (EX-QUERY-03)
        auto exp_p1 = svc.StartQuery(ctx, PaginationMode::FIXED_SNAPSHOT, 10, 1, 5);
        svc.AdvanceCurrentTick(10);
        auto expired = svc.NextPage(exp_p1.next_cursor_id, ctx);
        Check(!expired.ok && expired.eval_status == QueryEvalStatus::EXPIRED_CURSOR &&
                  expired.required_source == "revision:10",
              "EX-QUERY-03 expired cursor reports expiry and required revision 10");

        // Empty complete vs incomplete vs execution fail vs missing source
        svc.SetSnapshotItems(12, {});
        auto empty_ok = svc.StartQuery(QueryCursorContext{"P", "empty-ok", "v1", ""}, PaginationMode::FIXED_SNAPSHOT, 12, 2);
        Check(empty_ok.ok && empty_ok.complete_coverage && empty_ok.items.empty(),
              "EX-QUERY-03 completed empty query reports complete_coverage=true");

        svc.SetWorldEvaluationState("br-inc", QueryEvalStatus::EVALUATION_INCOMPLETE);
        svc.SetWorldEvaluationState("br-fail", QueryEvalStatus::EXECUTION_FAILED);
        svc.SetWorldEvaluationState("br-miss", QueryEvalStatus::MISSING_REQUIRED_SOURCE, "src-r99");
        Check(svc.StartQuery(QueryCursorContext{"P", "br-inc", "v1", ""}, PaginationMode::FIXED_SNAPSHOT, 12, 2).eval_status ==
                  QueryEvalStatus::EVALUATION_INCOMPLETE,
              "EX-QUERY-03 incomplete evaluation distinguished");
        Check(svc.StartQuery(QueryCursorContext{"P", "br-fail", "v1", ""}, PaginationMode::FIXED_SNAPSHOT, 12, 2).eval_status ==
                  QueryEvalStatus::EXECUTION_FAILED,
              "EX-QUERY-03 failed evaluation distinguished");
        auto miss = svc.StartQuery(QueryCursorContext{"P", "br-miss", "v1", ""}, PaginationMode::FIXED_SNAPSHOT, 12, 2);
        Check(!miss.ok && miss.eval_status == QueryEvalStatus::MISSING_REQUIRED_SOURCE &&
                  miss.required_source == "src-r99",
              "EX-QUERY-03 missing source reports src-r99 and recovery");
    }

    // EX-QUERY-04 & 05: Multi-world composed boundary; completion-triggered pagination pinned to r11
    {
        ComposedQueryPaginationService svc;
        svc.ConfigureComposedWorld(WorldBoundaryView{"A", "def-A", 10, 21, 5}, false, false);
        svc.ConfigureComposedWorld(WorldBoundaryView{"B", "def-B", 7, 9, 8}, false, false);

        auto indep = svc.QueryComposedWorlds({"A", "B"}, false);
        Check(indep.ok && indep.per_world_results.size() == 2 &&
                  indep.per_world_results[0].revision == 21 && indep.per_world_results[0].value == 5 &&
                  indep.per_world_results[1].revision == 9 && indep.per_world_results[1].value == 8,
              "EX-QUERY-04 composed independent read preserves A r21/N=5 and B r9/N=8");

        auto need_common = svc.QueryComposedWorlds({"A", "B"}, true);
        Check(!need_common.ok && !need_common.common_boundary_supported &&
                  !need_common.missing_condition.empty(),
              "EX-QUERY-04 uncoordinated common boundary request returns missing coordination condition");

        svc.ConfigureComposedWorld(WorldBoundaryView{"A", "def-A", 10, 21, 5}, true, true);
        svc.ConfigureComposedWorld(WorldBoundaryView{"B", "def-B", 10, 9, 8}, true, true);
        auto ok_common = svc.QueryComposedWorlds({"A", "B"}, true);
        Check(ok_common.ok && ok_common.common_boundary_supported,
              "EX-QUERY-04 configured and verified common boundary succeeds");

        svc.SetSnapshotItems(10, {"A"});
        svc.SetSnapshotItems(11, {"A", "E", "F"});
        const QueryCursorContext ctx{"P", "main", "v1", ""};
        auto trig = svc.TriggerCompletionAndPaginate(ctx, "trig-E-1", "E", 11, 2);
        auto replay = svc.TriggerCompletionAndPaginate(ctx, "trig-E-1", "E", 11, 2);
        auto hist_r10 = svc.StartQuery(ctx, PaginationMode::FIXED_SNAPSHOT, 10, 5);
        Check(trig.ok && trig.items == std::vector<std::string>{"A", "E"} &&
                  trig.trigger_object_id == "E" && !trig.trigger_receipt_id.empty() &&
                  replay.replayed_idempotent && replay.trigger_receipt_id == trig.trigger_receipt_id &&
                  hist_r10.items == std::vector<std::string>{"A"},
              "EX-QUERY-05 trigger adopts E at r11, pins pages, replays idempotently, keeps r10 separate");
    }
}

void TestReuse01To05() {
    // EX-REUSE-01 & 02: Full material digest key prevents index-7 collision; cached view filtering
    {
        ContentAndComputationReuseService svc;
        auto a = svc.EvaluateIndexedMaterial(IndexedMaterialRequest{7, "key_in_north_tower", "m1", "narr", "wA"});
        auto b = svc.EvaluateIndexedMaterial(IndexedMaterialRequest{7, "key_in_south_tower", "m1", "narr", "wA"});
        auto b_again = svc.EvaluateIndexedMaterial(IndexedMaterialRequest{7, "key_in_south_tower", "m1", "narr", "wA"});
        auto missing = svc.EvaluateIndexedMaterial(IndexedMaterialRequest{7, std::nullopt, "m1", "narr", "wA"});
        Check(a.ok && b.ok && a.material_digest != b.material_digest &&
                  a.output != b.output && !b.reused_from_cache &&
                  b_again.reused_from_cache && b_again.computation_id == b.computation_id,
              "EX-REUSE-01 identical index 7 with distinct materials does not cross-hit cache");
        Check(!missing.ok && missing.missing_item == "resolved_material_for_index:7",
              "EX-REUSE-01 missing resolution record reports exact missing item");

        svc.StoreInternalDoorComputation(InternalComputationEntry{
            "door-1", "broken_latch_inside", "door_closed", {"actor1"}});
        std::string vis, cause;
        CommonServiceError err;
        Check(svc.QueryCachedDoorView("door-1", "author", true, vis, cause) &&
                  vis == "door_closed" && cause == "broken_latch_inside",
              "EX-REUSE-02 author sees visible state and hidden cause");
        Check(svc.QueryCachedDoorView("door-1", "actor1", false, vis, cause) &&
                  vis == "door_closed" && cause.empty(),
              "EX-REUSE-02 actor receives only door_closed");
        svc.RevokeActorObservation("door-1", "actor1");
        Check(!svc.QueryCachedDoorView("door-1", "actor1", false, vis, cause, &err) &&
                  err.code == ServiceErrorCode::WL_AUTH_DENIED,
              "EX-REUSE-02 revoked actor denied subsequent read");
    }

    // EX-REUSE-03, 04, 05: Stateless reuse + dep invalidation; counterpart review; license scopes
    {
        ContentAndComputationReuseService svc;
        auto v1_a = svc.EvaluateWithDependencyCheck(StatelessEvalRequest{"v1", 3, true, true, "p1", 10, "e1"});
        auto v1_b = svc.EvaluateWithDependencyCheck(StatelessEvalRequest{"v1", 3, true, true, "p1", 10, "e1"});
        auto v2 = svc.EvaluateWithDependencyCheck(StatelessEvalRequest{"v2", 3, true, true, "p1", 10, "e1"});
        auto dep_changed = svc.EvaluateWithDependencyCheck(StatelessEvalRequest{"v1", 3, true, true, "p2", 10, "e1"});
        Check(v1_a.ok && v1_a.y == 6 && !v1_a.reused_from_cache &&
                  v1_b.reused_from_cache && v1_b.source_computation_id == v1_a.computation_id &&
                  v2.y == 9 && !dep_changed.reused_from_cache,
              "EX-REUSE-03 stateless v1 reuse yields 6, v2 computes 9, dep change recomputes");

        auto cand = svc.CreateCounterpartCandidate(
            "world-B", ReusableCharacterBundle{"world-A", "npc-knight", "Sir Rowan", true, "hist-rcpt-1"}, "copyB");
        TargetAdoptionCandidate adopted;
        Check(!svc.ApproveAndAdoptCounterpart(cand.candidate_id, false, true, adopted),
              "EX-REUSE-04 manual review required before adopting counterpart in B");
        Check(svc.ApproveAndAdoptCounterpart(cand.candidate_id, true, true, adopted) &&
                  adopted.adopted && adopted.target_character_id == "copyB:npc-knight" &&
                  adopted.historical_receipt_id == "hist-rcpt-1" &&
                  !adopted.target_adoption_receipt.empty(),
              "EX-REUSE-04 approved counterpart adopts with distinct B identity and provenance");

        svc.RegisterArtifactLicense(ArtifactLicenseSpec{"solver-art", "1.0.0", "P", {"P:authoring", "P:runtime"}});
        auto deny_q = svc.CheckArtifactReuseScope("solver-art", "1.0.0", "Q", "runtime");
        Check(deny_q.semantic_compatible && !deny_q.authorized &&
                  deny_q.missing_scopes == std::vector<std::string>{"Q:runtime"},
              "EX-REUSE-05 semantically compatible artifact rejected for missing Q:runtime license");

        svc.GrantSupplementaryLicenseScope("solver-art", "1.0.0", "Q:runtime");
        auto ok_q = svc.CheckArtifactReuseScope("solver-art", "1.0.0", "Q", "runtime");
        auto deny_train = svc.CheckArtifactReuseScope("solver-art", "1.0.0", "Q", "training");
        Check(ok_q.authorized && !ok_q.license_chain.empty() && !deny_train.authorized &&
                  deny_train.missing_scopes == std::vector<std::string>{"Q:training"},
              "EX-REUSE-05 supplementary Q:runtime granted while Q:training still enforced separately");
    }
}

void TestRetention01To08() {
    // EX-RETENTION-01 & 02: Dependency blockers (commitment, dedup receipt, sub cursor) -> resolve & archive
    {
        DataRetentionAndDisposalService svc;
        svc.AppendNumericEvent(1, 1);
        auto blocked = svc.PlanAndExecuteEventDisposal(1, EventDisposalBlockers{true, true, true}, "op-O", false, true);
        Check(!blocked.ok && blocked.outcome == DisposalOutcome::BLOCKED_ACTIVE_DEPENDENCIES &&
                  blocked.blockers.size() == 3,
              "EX-RETENTION-02 disposal lists all 3 active blockers and retains online event");

        auto unauth = svc.PlanAndExecuteEventDisposal(1, EventDisposalBlockers{false, false, false}, "op-O", true, false);
        Check(!unauth.ok && unauth.outcome == DisposalOutcome::DENIED_AUTH_OR_POLICY,
              "EX-RETENTION-01 physical purge requires authorization");

        auto ok = svc.PlanAndExecuteEventDisposal(1, EventDisposalBlockers{false, true, true}, "op-O", true, true);
        auto arch_rcpt = svc.LookupArchivedDedupReceipt("op-O");
        Check(ok.ok && ok.outcome == DisposalOutcome::COMPLETED && arch_rcpt.has_value(),
              "EX-RETENTION-02 cleared commitment + verified archive allows online purge and keeps dedup receipt");
    }

    // EX-RETENTION-03 & 04: Post-plan new branch ref blocks cp purge; archive index verify fails then passes
    {
        DataRetentionAndDisposalService svc;
        auto plan = svc.PlanCheckpointPurge("cp1");
        svc.AttachActiveBranchOrLease("cp1", "branch-new");
        auto blocked = svc.AdoptCheckpointPurge("cp1", plan.storage_revision, false);
        Check(!blocked.ok && blocked.outcome == DisposalOutcome::BLOCKED_NEW_REFERENCES &&
                  svc.IsCheckpointOnlineReadable("cp1"),
              "EX-RETENTION-03 post-plan branch blocks checkpoint purge and keeps cp1 readable");

        auto remapped = svc.AdoptCheckpointPurge("cp1", blocked.storage_revision, true);
        Check(remapped.ok && !svc.IsCheckpointOnlineReadable("cp1"),
              "EX-RETENTION-03 remapped branch allows checkpoint purge");

        auto miss_idx = svc.ArchiveAndVerifyArtifacts("b1", "model-v1", false, true);
        Check(!miss_idx.ok && miss_idx.outcome == DisposalOutcome::ARCHIVE_VERIFICATION_FAILED,
              "EX-RETENTION-04 missing artifact v1 in archive index keeps online copy");
        auto ok_idx = svc.ArchiveAndVerifyArtifacts("b1", "model-v1", true, true);
        Check(ok_idx.ok && ok_idx.outcome == DisposalOutcome::COMPLETED,
              "EX-RETENTION-04 verified archive switches index and purges online source");
        auto out_err = svc.ArchiveAndVerifyArtifacts("b1", "model-v1", true, false);
        Check(!out_err.ok && !out_err.blockers.empty(),
              "EX-RETENTION-04 unreachable archive reports exact retrieval failure");
    }

    // EX-RETENTION-05, 06, 07, 08: Summary vs replay, replica retry + restore re-disposal, audit chain, budget
    {
        DataRetentionAndDisposalService svc;
        svc.AppendNumericEvent(1, 1);
        svc.AppendNumericEvent(2, 1);
        Check(!svc.PurgeRawEventsAfterSummaryApproval(false), "EX-RETENTION-05 unresolved event app blocks purge");
        Check(svc.PurgeRawEventsAfterSummaryApproval(true), "EX-RETENTION-05 approved purge removes raw payloads");
        std::vector<std::int64_t> deltas;
        std::string miss_range;
        Check(svc.QuerySummaryState() == 2 && !svc.ReplayRawEvents(deltas, miss_range) && miss_range == "1..2",
              "EX-RETENTION-05 summary N=2 intact while raw replay reports missing 1..2");

        const auto replica_dir = std::filesystem::temp_directory_path() /
            ("worldloom-replica-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        svc.ConfigureDiskBacking(replica_dir, replica_dir / "index.json");
        const std::vector<worldloom::core::u8> original{3, 1, 4};
        for (const auto* location : {"online", "derived_cache", "backup_B"}) {
            Check(svc.StoreControlledReplica("objD", location, original) &&
                  svc.ReadControlledReplica("objD", location) == original, "registered controlled bytes are readable");
        }
        auto part = svc.ExecuteReplicaDisposal("objD", true);
        Check(!part.ok && part.outcome == DisposalOutcome::PARTIAL_BACKUP_RETRY_PENDING &&
                  part.completed_replicas.size() == 2 && part.retained_replicas[0] == "backup_B",
              "EX-RETENTION-06 partial replica disposal retains backup_B with pending retry");
        auto done_rep = svc.ExecuteReplicaDisposal("objD", false);
        bool accessible = true;
        Check(done_rep.ok && svc.RestorePrePurgeBackupReapplyingDisposal("objD", accessible) && !accessible,
              "EX-RETENTION-06 backup restore reapplies objD disposal before opening access");

        const auto backup_path = replica_dir / "replicas" / worldloom::core::Sha256::HashPrefixedHex("objD").substr(7) /
                                 worldloom::core::Sha256::HashPrefixedHex("backup_B").substr(7);
        Check(!std::filesystem::exists(backup_path), "backup bytes physically removed");
        { std::ofstream restored(backup_path, std::ios::binary); restored.put('x'); }
        DataRetentionAndDisposalService reopened;
        reopened.ConfigureDiskBacking(replica_dir, replica_dir / "index.json");
        Check(reopened.LoadDiskIndex() && !std::filesystem::exists(backup_path) &&
              !reopened.ReadControlledReplica("objD", "backup_B"), "old replica physically removed on recovery");
        std::filesystem::remove_all(replica_dir);

        svc.AppendAuditRecord("L1", "payload-L1");
        svc.AppendAuditRecord("L2", "payload-L2");
        svc.DisposeAuditPayload("L1");
        bool deleted_flag = false;
        std::string gap_msg;
        Check(svc.VerifyAuditChainIntegrity() &&
                  !svc.CheckPayloadDigestAvailability("L1", deleted_flag, gap_msg) && deleted_flag,
              "EX-RETENTION-07 audit hash chain remains valid after L1 payload deletion");

        svc.SetStorageBudget(10, 8);
        auto low_bud = svc.StageArchiveWithBudget("job1", 4, true);
        Check(!low_bud.ok && low_bud.outcome == DisposalOutcome::BUDGET_INSUFFICIENT && low_bud.space_shortage == 2,
              "EX-RETENTION-08 storage capacity 10 used 8 staging 4 reports shortage 2");

        svc.SetStorageBudget(16, 8);
        auto staged = svc.StageArchiveWithBudget("job1", 4, true);
        Check(staged.ok && staged.stage == "INDEX_SWITCHED_CLEANUP_PENDING",
              "EX-RETENTION-08 lost cleanup response keeps pending replica purge");
        auto denied_takeover = svc.TakeoverPendingStorageJob("job1", false);
        Check(!denied_takeover.ok && denied_takeover.outcome == DisposalOutcome::DENIED_AUTH_OR_POLICY,
              "EX-RETENTION-08 takeover rechecks changed policy/auth before remaining cleanup");
        auto ok_takeover = svc.TakeoverPendingStorageJob("job1", true);
        Check(ok_takeover.ok && ok_takeover.stage == "COMPLETED_AFTER_TAKEOVER",
              "EX-RETENTION-08 authorized takeover completes remaining cleanup step");
    }
}

} // namespace

int main() {
    TestQuery01To05();
    TestReuse01To05();
    TestRetention01To08();

    std::printf("Query, reuse, and retention contract checks: %u/%u passed\n",
                g_checks - g_failures, g_checks);
    return g_failures == 0 ? 0 : 1;
}
