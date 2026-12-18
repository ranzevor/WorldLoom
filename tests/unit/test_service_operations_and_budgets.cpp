#include <worldloom/core/service_operations.hpp>

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using namespace worldloom::core;

unsigned g_checks = 0;
unsigned g_failures = 0;

void Check(bool condition, const char* message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAILURE #%u: %s\n", g_failures, message);
    }
}

void Require(bool condition, const char* message) {
    Check(condition, message);
    if (!condition) {
        std::fprintf(stderr, "ABORTING due to failed requirement: %s\n", message);
        std::exit(1);
    }
}

std::string MakeHashId(std::string_view tag) {
    return Sha256::HashPrefixedHex(tag);
}

CommonVersionRef MakeVersionRef(std::string kind, std::string id, std::string version = "1") {
    const std::string tag = kind + ":" + id + ":" + version;
    return CommonVersionRef{
        CommonResourceRef{"worldloom.local", std::move(kind), std::move(id)},
        std::move(version),
        MakeHashId(tag)};
}

CommonScope MakeScope(std::string world_id = "w1") {
    CommonScope s;
    s.project = CommonResourceRef{"worldloom.local", "project", "proj-1"};
    s.world = CommonResourceRef{"worldloom.local", "world", std::move(world_id)};
    s.instance = CommonResourceRef{"worldloom.local", "instance", "inst-1"};
    return s;
}

CommonRequestContext MakeContext(
    const CommonScope& scope,
    std::optional<std::string> business_key,
    std::string purpose = "test_mutation"
) {
    CommonRequestContext ctx;
    ctx.scope = scope;
    ctx.service_profile = MakeVersionRef("service_profile", "default");
    ctx.expected = {CommonSnapshotRef{
        CommonResourceRef{"worldloom.local", "world", scope.world ? scope.world->id : "w1"}, "1"}};
    ctx.purpose = std::move(purpose);
    ctx.business_key = std::move(business_key);
    return ctx;
}

std::filesystem::path MakeTempDir(std::string_view name) {
    const auto p = std::filesystem::temp_directory_path() / "worldloom_m3_tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
    std::filesystem::create_directories(p, ec);
    Require(!ec, "Failed to create temporary test directory");
    return p;
}

void RemoveTempDir(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
}

void AssertValidSnapshot(const CommonOperationSnapshot& snap, const char* context_label) {
    SchemaViolation viol;
    if (!ValidateCommonDefinition("OperationSnapshot", snap.ToValue(), &viol)) {
        std::fprintf(stderr, "Schema violation on OperationSnapshot (%s) at %s: %s\n",
                     context_label, viol.instance_path.c_str(), viol.message.c_str());
        Require(false, "OperationSnapshot must conform to common schema");
    }
}

void AssertValidToolResult(const CommonToolResult& res, const char* context_label) {
    SchemaViolation viol;
    if (!ValidateCommonDefinition("ToolResult", res.ToValue(), &viol)) {
        std::fprintf(stderr, "Schema violation on ToolResult (%s) at %s: %s\n",
                     context_label, viol.instance_path.c_str(), viol.message.c_str());
        Require(false, "ToolResult must conform to common schema");
    }
}

void AssertValidAuthDecision(const CommonAuthorizationDecision& dec, const char* context_label) {
    SchemaViolation viol;
    if (!ValidateCommonDefinition("AuthorizationDecision", dec.ToValue(), &viol)) {
        std::fprintf(stderr, "Schema violation on AuthorizationDecision (%s) at %s: %s\n",
                     context_label, viol.instance_path.c_str(), viol.message.c_str());
        Require(false, "AuthorizationDecision must conform to common schema");
    }
}

void TestContentIdentitiesAndRevisions() {
    std::uint64_t rev = 0;
    Check(ParseRevisionU64("0", rev) && rev == 0, "ParseRevisionU64 zero");
    Check(ParseRevisionU64("42", rev) && rev == 42, "ParseRevisionU64 positive");
    Check(!ParseRevisionU64("01", rev), "ParseRevisionU64 rejects leading zero");
    Check(!ParseRevisionU64("", rev), "ParseRevisionU64 rejects empty");
    Check(FormatRevisionU64(42) == "42", "FormatRevisionU64");

    const CommonPrincipalRef actor{"worldloom.local", "alice"};
    const CommonScope scope = MakeScope();
    auto ctx1 = MakeContext(scope, "bk-1");
    auto ctx2 = MakeContext(scope, "bk-2");

    Value input_a(Value::Object{{"z", Value(Decimal{"10"})}, {"a", Value("hello")}});
    Value input_b(Value::Object{{"a", Value("hello")}, {"z", Value(Decimal{"10"})}});

    std::string id1, id2;
    Require(ComputeOperationInputIdentity("world.edit", "1", actor, ctx1, input_a, id1), "input id 1");
    Require(ComputeOperationInputIdentity("world.edit", "1", actor, ctx2, input_b, id2), "input id 2");
    Check(id1.rfind("sha256:", 0) == 0 && id1.size() == 71, "input identity sha256 format");
    Check(id1 == id2, "input identity ignores business_key and map insertion order");

    CommonAuthorizationRequest areq1{
        CommonResourceRef{"worldloom.local", "operation", "op-1"},
        actor,
        "world:mutate",
        {scope.project},
        scope,
        "edit",
        id1,
        AuthorizationPhase::ACCEPT};
    CommonAuthorizationRequest areq2 = areq1;
    std::string rid1, rid2;
    Require(ComputeAuthorizationRequestIdentity(areq1, rid1), "auth req id 1");
    Require(ComputeAuthorizationRequestIdentity(areq2, rid2), "auth req id 2");
    Check(rid1 == rid2 && rid1 != id1, "auth request identity deterministic and domain-separated");
}

void TestAuthorizationServiceAndPersistence() {
    const auto dir = MakeTempDir("auth_service");
    const std::string file_path = (dir / "auth_state.json").string();

    AuthorizationService auth("worldloom.local");
    const CommonPrincipalRef alice{"worldloom.local", "alice"};
    const CommonPrincipalRef bob{"worldloom.local", "bob"};
    const CommonScope scope = MakeScope();

    const CommonSnapshotRef alice_ev{
        CommonResourceRef{"worldloom.local", "auth_evidence", "cred-alice-1"}, "3"};
    auth.RegisterPrincipalCredential("tok-alice", alice, alice_ev);

    CommonPrincipalRef resolved;
    CommonSnapshotRef resolved_ev;
    Check(auth.ResolvePrincipal("tok-alice", resolved, &resolved_ev) &&
              resolved == alice && resolved_ev == alice_ev,
          "ResolvePrincipal binds credential token to principal and evidence");
    Check(!auth.ResolvePrincipal("tok-unknown", resolved), "Unknown token rejected");

    const std::uint64_t grant_rev = auth.GrantPermission(
        alice, "world:mutate", scope, "2026-12-01T00:00:00Z");
    Check(grant_rev == auth.AuthorityRevision() && grant_rev > 1, "Grant advances authority revision");

    const CommonAuthorizationRequest req{
        CommonResourceRef{"worldloom.local", "operation", "op-auth-1"},
        alice,
        "world:mutate",
        {scope.project},
        scope,
        "mutate",
        MakeHashId("in-1"),
        AuthorizationPhase::ACCEPT};

    const auto allowed_dec = auth.EvaluateAuthorization(req, "2026-11-18T00:00:00Z");
    AssertValidAuthDecision(allowed_dec, "allowed");
    Check(allowed_dec.outcome == AuthorizationOutcome::ALLOWED, "Grant allows before expiry");
    Check(allowed_dec.authority_revision == FormatRevisionU64(grant_rev), "Decision records revision");
    Check(allowed_dec.evidence == alice_ev, "Decision carries registered evidence");

    const auto expired_dec = auth.EvaluateAuthorization(req, "2026-12-01T00:00:00Z");
    AssertValidAuthDecision(expired_dec, "expired");
    Check(expired_dec.outcome == AuthorizationOutcome::DENIED &&
              expired_dec.error && expired_dec.error->code == ServiceErrorCode::WL_AUTH_DENIED,
          "Expired grant returns DENIED with WL_AUTH_DENIED");

    CommonAuthorizationRequest bob_req = req;
    bob_req.principal = bob;
    const auto denied_dec = auth.EvaluateAuthorization(bob_req, "2026-11-18T00:00:00Z");
    AssertValidAuthDecision(denied_dec, "denied");
    Check(denied_dec.outcome == AuthorizationOutcome::DENIED, "Unprivileged principal denied");

    auth.SetAvailable(false);
    const auto unavail_dec = auth.EvaluateAuthorization(req, "2026-11-18T00:00:00Z");
    AssertValidAuthDecision(unavail_dec, "unavailable");
    Check(unavail_dec.outcome == AuthorizationOutcome::UNAVAILABLE &&
              !unavail_dec.authority_revision.has_value() &&
              unavail_dec.last_known_authority_revision == FormatRevisionU64(grant_rev) &&
              unavail_dec.error && unavail_dec.error->code == ServiceErrorCode::WL_AUTH_UNAVAILABLE,
          "Unavailable auth omits authority_revision and sets last_known_authority_revision");
    auth.SetAvailable(true);

    // Pre-commit vs post-commit authorization boundary.
    (void)auth.RevokePermission(alice, "world:mutate", scope);
    const auto pre_commit_after_revoke = auth.ValidateAuthorizationBoundary(
        allowed_dec.decision, bob, "world:mutate", scope, {scope.project},
        AdoptionStage::NOT_DECIDED, "2026-11-18T00:00:00Z");
    AssertValidAuthDecision(pre_commit_after_revoke, "pre_commit_after_revoke");
    Check(pre_commit_after_revoke.outcome == AuthorizationOutcome::DENIED,
          "Revocation before decision blocks commit");

    (void)auth.GrantPermission(bob, "world:mutate", scope);
    const auto post_decision_recover = auth.ValidateAuthorizationBoundary(
        allowed_dec.decision, bob, "world:mutate", scope, {scope.project},
        AdoptionStage::DECIDED, "2026-11-18T00:00:00Z");
    AssertValidAuthDecision(post_decision_recover, "post_decision_recover");
    Check(post_decision_recover.outcome == AuthorizationOutcome::ALLOWED,
          "Post-decision recovery succeeds for authorized executor even if prior proposer lost grant");

    std::vector<CommonResourceRef> recorded_decisions;
    for (unsigned i = 0; i < 4097; ++i) {
        const auto decision = auth.EvaluateAuthorization(bob_req, "2026-11-18T00:00:00Z");
        Require(decision.outcome == AuthorizationOutcome::ALLOWED, "Normal operation retained its authorization");
        recorded_decisions.push_back(decision.decision);
    }
    Require(auth.SaveToFile(file_path), "AuthorizationService SaveToFile");
    AuthorizationService reloaded("other");
    Require(reloaded.LoadFromFile(file_path), "AuthorizationService LoadFromFile");
    Check(reloaded.AuthorityRevision() == auth.AuthorityRevision(), "Reloaded revision matches");
    Check(reloaded.GetDecision(allowed_dec.decision) == allowed_dec, "Reloaded decision matches");
    for (const auto& ref : recorded_decisions)
        Check(reloaded.GetDecision(ref) == auth.GetDecision(ref), "Every persisted decision retains its original result");
    CommonPrincipalRef reloaded_p;
    Check(reloaded.ResolvePrincipal("tok-alice", reloaded_p) && reloaded_p == alice,
          "Reloaded credential binding matches");

    RemoveTempDir(dir);
}

void TestOperationLifecycleAndRecovery() {
    const auto dir = MakeTempDir("op_service");
    const CommonScope scope = MakeScope();
    const CommonPrincipalRef alice{"worldloom.local", "alice"};
    const CommonPrincipalRef bob{"worldloom.local", "bob"};
    const CommonVersionRef result_schema = MakeVersionRef("schema", "mutation-result");
    const CommonVersionRef profile = MakeVersionRef("service_profile", "durable");

    AuthorizationService auth("worldloom.local");
    auth.GrantPermission(alice, "world:mutate", scope);
    auth.GrantPermission(alice, "operation:deliver", scope);
    auth.GrantPermission(alice, "operation:read", scope);
    auth.GrantPermission(alice, "operation:recover", scope);
    auth.GrantPermission(bob, "world:mutate", scope);

    OperationService ops("worldloom.local");
    Require(ops.SetPersistenceDirectory(dir.string()), "SetPersistenceDirectory");

    const Value input_v1(Value::Object{{"delta", Value(Decimal{"5"})}});
    const Value input_v2(Value::Object{{"delta", Value(Decimal{"9"})}});

    // Missing business_key rejected cleanly.
    const auto bad_req = ops.SubmitOrReplayMutation(
        "world.apply", alice, MakeContext(scope, std::nullopt), input_v1, auth,
        "world:mutate", {scope.project});
    AssertValidToolResult(bad_req, "missing_bkey");
    Check(!bad_req.Succeeded() && bad_req.error->code == ServiceErrorCode::WL_SCHEMA_INVALID,
          "Mutation without business_key fails schema check");

    // Accepted mutation -> queued.
    const auto ctx1 = MakeContext(scope, "bk-mut-1");
    const auto accepted = ops.SubmitOrReplayMutation(
        "world.apply", alice, ctx1, input_v1, auth, "world:mutate", {scope.project});
    AssertValidToolResult(accepted, "accepted");
    Require(accepted.Succeeded() && accepted.operation.has_value(), "Accepted mutation returns operation");
    AssertValidSnapshot(*accepted.operation, "accepted_snap");
    Check(accepted.operation->status == OperationStatus::QUEUED &&
              accepted.operation->revision == "1" &&
              accepted.operation->adoption.stage == AdoptionStage::NOT_DECIDED,
          "Accepted operation starts QUEUED, rev 1, NOT_DECIDED");
    const auto op1_ref = accepted.operation->operation;

    // Differing input with same business_key -> WL_IDEMPOTENCY_CONFLICT.
    const auto conflict = ops.SubmitOrReplayMutation(
        "world.apply", alice, ctx1, input_v2, auth, "world:mutate", {scope.project});
    AssertValidToolResult(conflict, "idempotency_conflict");
    Check(!conflict.Succeeded() && conflict.error->code == ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT,
          "Same business_key with different input triggers WL_IDEMPOTENCY_CONFLICT");

    // Waiting condition -> running.
    CommonToolResult wait_res;
    const CommonWaitCondition wcond{
        CommonServiceError::Make(
            ServiceErrorCode::WL_RULE_REJECTED, "wait", "Needs approval", {op1_ref}),
        CommonResourceRef{"worldloom.local", "review", "rev-1"}};
    Require(ops.TransitionStatus(op1_ref, OperationStatus::WAITING, wcond, std::nullopt, std::nullopt, {}, &wait_res),
            "Transition to WAITING");
    AssertValidToolResult(wait_res, "waiting");
    AssertValidSnapshot(*wait_res.operation, "waiting_snap");
    Check(wait_res.operation->status == OperationStatus::WAITING && wait_res.operation->wait.has_value(),
          "Waiting operation preserves WaitCondition");

    // Cancel before decision with cleanup confirmed -> CANCELLED.
    const auto cancel_ctx = MakeContext(scope, "bk-cancel-op1");
    const auto cancel_op_accepted = ops.SubmitOrReplayMutation(
        "operation.cancel", alice, cancel_ctx, Value(Value::Object{{"target", op1_ref.ToValue()}}),
        auth, "world:mutate", {op1_ref});
    Require(cancel_op_accepted.Succeeded() && cancel_op_accepted.operation.has_value(), "Cancel op accepted");
    const auto cancelled = ops.RequestCancel(op1_ref, cancel_op_accepted.operation->operation, true);
    AssertValidToolResult(cancelled, "cancelled_pre_decision");
    AssertValidSnapshot(*cancelled.operation, "cancelled_snap");
    Check(cancelled.Succeeded() && cancelled.operation->status == OperationStatus::CANCELLED &&
              cancelled.operation->cancel_requested &&
              cancelled.operation->cancel_operation == cancel_op_accepted.operation->operation,
          "Pre-decision cancel succeeds");

    // Second operation: adoption applied with persistence hook failure -> APPLIED + FAILED, then RecoverOperation completes it.
    const auto ctx2 = MakeContext(scope, "bk-mut-2");
    const auto accepted2 = ops.SubmitOrReplayMutation(
        "world.apply", alice, ctx2, input_v1, auth, "world:mutate", {scope.project});
    Require(accepted2.Succeeded() && accepted2.operation.has_value(), "Op2 accepted");
    const auto op2_ref = accepted2.operation->operation;
    Require(ops.TransitionStatus(op2_ref, OperationStatus::RUNNING), "Op2 RUNNING");

    const CommonResourceRef dec2_ref{"worldloom.local", "adoption_decision", "ad-2"};
    Check(ops.RecordAdoptionDecision(op2_ref, dec2_ref), "Op2 decision recorded");

    // Post-decision cancel must be rejected without aborting adoption.
    const auto post_cancel = ops.RequestCancel(
        op2_ref, CommonResourceRef{"worldloom.local", "operation", "op-late-cancel"}, true);
    AssertValidToolResult(post_cancel, "post_cancel_rejected");
    Check(!post_cancel.Succeeded() && post_cancel.error->code == ServiceErrorCode::WL_RULE_REJECTED &&
              post_cancel.operation->adoption.stage == AdoptionStage::DECIDED,
          "Post-decision cancel rejected while keeping DECIDED stage");

    ops.SetPersistFailureHook([&](const CommonOperationSnapshot& snap) {
        return !(snap.operation == op2_ref);
    });
    const CommonTypedValue applied_data{result_schema, Value(Value::Object{{"applied", Value(true)}})};
    const std::vector<CommonSnapshotRef> boundaries{
        CommonSnapshotRef{CommonResourceRef{"worldloom.local", "world", "w1"}, "2"}};
    const std::vector<CommonResourceRef> receipts{
        CommonResourceRef{"worldloom.local", "receipt", "rcpt-2"}};
    const std::vector<CommonVersionRef> artifacts{
        MakeVersionRef("world_release", "rel-2", "2")};
    const std::vector<CommonPersistenceReceipt> p_receipts{
        CommonPersistenceReceipt{
            CommonSnapshotRef{op2_ref, "2"},
            profile,
            PersistenceLevel::DURABLE,
            PersistenceStatus::CONFIRMED,
            CommonResourceRef{"worldloom.local", "persistence_receipt", "pr-2"}}};

    const auto apply_persist_fail = ops.RecordAdoptionApplied(
        op2_ref, dec2_ref, boundaries, receipts, artifacts, applied_data, p_receipts);
    AssertValidToolResult(apply_persist_fail, "apply_persist_fail");
    AssertValidSnapshot(*apply_persist_fail.operation, "apply_persist_fail_snap");
    Check(!apply_persist_fail.Succeeded() &&
              apply_persist_fail.error->code == ServiceErrorCode::WL_PERSISTENCE_FAILED &&
              apply_persist_fail.operation->status == OperationStatus::FAILED &&
              apply_persist_fail.operation->adoption.stage == AdoptionStage::APPLIED &&
              !apply_persist_fail.data.has_value(),
          "Adoption applied + persist failure reports WL_PERSISTENCE_FAILED with APPLIED stage");

    ops.SetPersistFailureHook({});
    const auto recovered2 = ops.RecoverOperation(
        CommonOperationLookup{op2_ref, std::nullopt, std::nullopt}, alice, auth);
    AssertValidToolResult(recovered2, "recovered2");
    AssertValidSnapshot(*recovered2.operation, "recovered2_snap");
    Check(recovered2.Succeeded() &&
              recovered2.operation->status == OperationStatus::COMPLETED &&
              recovered2.operation->adoption.stage == AdoptionStage::APPLIED &&
              recovered2.data == applied_data,
          "RecoverOperation confirms persistence and delivers applied data");

    // Cold reload from disk preserves completed snapshot & revision.
    OperationService reloaded("worldloom.local");
    Require(reloaded.LoadFromDirectory(dir.string()), "OperationService LoadFromDirectory");
    const auto after_reload = reloaded.GetOperation(
        CommonOperationLookup{op2_ref, std::nullopt, std::nullopt}, alice, auth);
    AssertValidToolResult(after_reload, "after_reload");
    Check(after_reload.Succeeded() &&
              after_reload.operation == recovered2.operation &&
              after_reload.data == applied_data,
          "Cold disk reload restores completed operation snapshot and result data");

    // Revoking DELIVER permission returns operation snapshot without leaking result data.
    (void)auth.RevokePermission(alice, "operation:deliver", scope);
    const auto replay_denied = reloaded.SubmitOrReplayMutation(
        "world.apply", alice, ctx2, input_v1, auth, "world:mutate", {scope.project});
    AssertValidToolResult(replay_denied, "replay_deliver_denied");
    Check(!replay_denied.Succeeded() &&
              replay_denied.error->code == ServiceErrorCode::WL_AUTH_DENIED &&
              replay_denied.operation == recovered2.operation &&
              !replay_denied.data.has_value(),
          "Replay with revoked DELIVER permission fails WL_AUTH_DENIED without data leak");

    // Result unknown -> verifier recovery, and FAILED retry -> linked recovery_operation.
    const auto ctx3 = MakeContext(scope, "bk-mut-3");
    const auto accepted3 = ops.SubmitOrReplayMutation(
        "world.apply", alice, ctx3, input_v1, auth, "world:mutate", {scope.project});
    Require(accepted3.Succeeded() && accepted3.operation.has_value(), "Op3 accepted");
    const auto op3_ref = accepted3.operation->operation;
    Require(ops.TransitionStatus(op3_ref, OperationStatus::RUNNING), "Op3 RUNNING");
    Require(ops.MarkResultUnknown(op3_ref, "RPC timeout during apply"), "Op3 RESULT_UNKNOWN");

    const auto recovered3 = ops.RecoverOperation(
        CommonOperationLookup{std::nullopt, std::string("bk-mut-3"), std::string("world.apply")},
        alice,
        auth,
        [&](const CommonOperationSnapshot&, std::optional<CommonTypedValue>& data_out,
            std::optional<CommonServiceError>& err_out) {
            err_out = CommonServiceError::Make(
                ServiceErrorCode::WL_EXECUTION_FAILED, "execute", "Downstream execution failed");
            (void)data_out;
            return OperationStatus::FAILED;
        });
    AssertValidToolResult(recovered3, "recovered3_failed");
    AssertValidSnapshot(*recovered3.operation, "recovered3_failed_snap");
    Check(recovered3.operation->status == OperationStatus::FAILED, "Verifier transitions RESULT_UNKNOWN to FAILED");

    const auto retried3 = ops.RecoverOperation(
        CommonOperationLookup{op3_ref, std::nullopt, std::nullopt},
        alice,
        auth,
        {},
        std::string("bk-mut-3-retry"));
    AssertValidToolResult(retried3, "retried3");
    Check(retried3.Succeeded() && retried3.operation &&
              !(retried3.operation->operation == op3_ref) &&
              retried3.operation->status == OperationStatus::QUEUED,
          "Retrying terminal FAILED operation spawns a new QUEUED recovery operation");
    const auto parent_after_retry = ops.GetOperation(
        CommonOperationLookup{op3_ref, std::nullopt, std::nullopt}, alice, auth);
    Check(parent_after_retry.operation &&
              parent_after_retry.operation->status == OperationStatus::FAILED &&
              parent_after_retry.operation->recovery_operation == retried3.operation->operation,
          "Original FAILED snapshot preserves status and records linked recovery_operation");

    RemoveTempDir(dir);
}

void TestExBudget01PreallocatedShare() {
    BudgetService svc;
    const CommonResourceRef src{"worldloom.local", "quota_source", "pool-main"};
    const CommonResourceRef parent{"worldloom.local", "budget", "parent-01"};
    const CommonResourceRef child_a{"worldloom.local", "budget", "child-a"};
    const CommonResourceRef child_b{"worldloom.local", "budget", "child-b"};

    Require(svc.CreateRootBudget(parent, src, "units", 10), "Create parent budget 10");
    Require(svc.DeriveChildBudget(child_a, parent, BudgetDerivationMode::PREALLOCATED_SHARE, 6),
            "Derive child_a preallocated 6");
    Check(svc.GetBudget(parent)->Available() == 4, "Parent available drops to 4 after child_a=6");

    CommonServiceError err;
    Check(!svc.DeriveChildBudget(child_b, parent, BudgetDerivationMode::PREALLOCATED_SHARE, 6, &err) &&
              err.code == ServiceErrorCode::WL_BUDGET_EXHAUSTED,
          "EX-BUDGET-01: child_b=6 rejected while only 4 remains on parent");

    const CommonResourceRef op_a{"worldloom.local", "operation", "op-a"};
    Require(svc.ReserveBudget("res-a", child_a, op_a, 6), "Reserve 6 from child_a");
    Require(svc.MarkReservationInFlight("res-a", "exec-a"), "Mark res-a in flight");
    Require(svc.SettleReservation("res-a", 4, CommonResourceRef{"worldloom.local", "receipt", "m-a"}),
            "Settle res-a with actual consumed 4");

    const auto parent_mid = svc.GetBudget(parent);
    Check(parent_mid->consumed == 4 &&
              parent_mid->child_preallocated_reserved == 2 &&
              parent_mid->Available() == 4,
          "EX-BUDGET-01: consumed=4, child hold=2, available=4 while child_a still open");

    Require(svc.CloseChildBudget(child_a), "Close child_a releases remaining preallocation 2");
    const auto parent_after = svc.GetBudget(parent);
    Check(parent_after->consumed == 4 &&
              parent_after->child_preallocated_reserved == 0 &&
              parent_after->Available() == 6,
          "EX-BUDGET-01: parent available rises to 6 after closing child_a");

    Require(svc.DeriveChildBudget(child_b, parent, BudgetDerivationMode::PREALLOCATED_SHARE, 6),
            "EX-BUDGET-01: child_b=6 now succeeds");
}

void TestExBudget02SharedParentQuota() {
    BudgetService svc;
    const CommonResourceRef src{"worldloom.local", "quota_source", "pool-shared"};
    const CommonResourceRef parent{"worldloom.local", "budget", "parent-02"};
    const CommonResourceRef child1{"worldloom.local", "budget", "shared-c1"};
    const CommonResourceRef child2{"worldloom.local", "budget", "shared-c2"};

    Require(svc.CreateRootBudget(parent, src, "units", 10), "Create parent 10");
    Require(svc.DeriveChildBudget(child1, parent, BudgetDerivationMode::SHARED_PARENT_QUOTA, 6), "child1");
    Require(svc.DeriveChildBudget(child2, parent, BudgetDerivationMode::SHARED_PARENT_QUOTA, 6), "child2");
    Check(svc.GetBudget(parent)->Available() == 10,
          "EX-BUDGET-02: SHARED_PARENT_QUOTA derivation does not pre-occupy parent capacity");

    BudgetReservation r1, r2;
    Require(svc.ReserveBudget("sres-1", child1, {"worldloom.local", "operation", "op-1"}, 6,
                              AdmissionShortfallPolicy::REJECT_IMMEDIATELY, "bk-s1", &r1),
            "First reservation 6 succeeds");
    CommonServiceError err2;
    Check(!svc.ReserveBudget("sres-2", child2, {"worldloom.local", "operation", "op-2"}, 6,
                             AdmissionShortfallPolicy::WAIT_FOR_CAPACITY, "bk-s2", &r2, &err2) &&
              r2.state == ReservationState::WAITING_CAPACITY,
          "EX-BUDGET-02: Second concurrent reservation 6 placed in WAITING_CAPACITY");

    Require(svc.MarkReservationInFlight("sres-1", "exec-1"), "sres-1 in flight");
    Require(svc.SettleReservation("sres-1", 4, {"worldloom.local", "receipt", "mr-1"}), "sres-1 consume 4");
    Check(svc.GetBudget(parent)->consumed == 4 && svc.GetBudget(parent)->Available() == 6,
          "Parent reflects consumed=4, available=6 after sres-1 settles");

    BudgetReservation r3;
    Require(svc.ReserveBudget("sres-3", child2, {"worldloom.local", "operation", "op-2b"}, 6,
                              AdmissionShortfallPolicy::REJECT_IMMEDIATELY, "bk-s3", &r3),
            "EX-BUDGET-02: Second reservation 6 succeeds after first releases unused 2");
    Check(svc.GetBudget(parent)->consumed == 4 && svc.GetBudget(parent)->direct_reserved == 6,
          "EX-BUDGET-02: Parent records consumed=4 and pending direct_reserved=6");
}

void TestExBudget03CancelAndPendingVerification() {
    BudgetService svc;
    const CommonResourceRef src{"worldloom.local", "quota_source", "pool-3"};
    const CommonResourceRef b{"worldloom.local", "budget", "b-03"};
    Require(svc.CreateRootBudget(b, src, "units", 10), "Create budget 10");

    BudgetReservation pre_r;
    Require(svc.ReserveBudget("res-unsent", b, {"worldloom.local", "operation", "op-u"}, 6,
                              AdmissionShortfallPolicy::REJECT_IMMEDIATELY, "bk-res-u", &pre_r),
            "Reserve 6 unsent");
    Check(svc.GetBudget(b)->Available() == 4, "Available drops to 4");
    Require(svc.CancelReservation("res-unsent", "bk-cancel-u", &pre_r), "Cancel before send");
    Check(pre_r.state == ReservationState::RELEASED_UNUSED && svc.GetBudget(b)->Available() == 10,
          "EX-BUDGET-03: Pre-send cancel immediately restores available=10");

    BudgetReservation inflight_r;
    Require(svc.ReserveBudget("res-fly", b, {"worldloom.local", "operation", "op-f"}, 6,
                              AdmissionShortfallPolicy::REJECT_IMMEDIATELY, "bk-res-f", &inflight_r),
            "Reserve 6 in-flight");
    Require(svc.MarkReservationInFlight("res-fly", "exec-f"), "In flight");
    Require(svc.CancelReservation("res-fly", "bk-cancel-f", &inflight_r), "Cancel while timeout/in-flight");
    Check(inflight_r.state == ReservationState::METERING_PENDING_VERIFICATION &&
              svc.GetBudget(b)->Available() == 4,
          "EX-BUDGET-03: Cancel while response unknown keeps reservation=6 held as METERING_PENDING_VERIFICATION");

    BudgetReservation cancel_replay;
    Require(svc.CancelReservation("res-fly", "bk-cancel-f", &cancel_replay) &&
              cancel_replay == inflight_r,
            "EX-BUDGET-03: Repeated cancel reads original state cleanly");

    BudgetReservation settled;
    Require(svc.SettleReservation("res-fly", 4, {"worldloom.local", "receipt", "mr-f"},
                                  "bk-settle-f", &settled),
            "Reconcile actual usage=4");
    Check(settled.state == ReservationState::SETTLED &&
              svc.GetBudget(b)->consumed == 4 &&
              svc.GetBudget(b)->Available() == 6,
          "EX-BUDGET-03: Reconciliation settles 4 and releases unused 2");

    BudgetReservation settle_replay;
    Require(svc.SettleReservation("res-fly", 4, {"worldloom.local", "receipt", "mr-f"},
                                  "bk-settle-f", &settle_replay) &&
              settle_replay == settled,
            "EX-BUDGET-03: Repeated settle reads original settled record");
}

void TestExBudget04SharedWorkExecution() {
    BudgetService svc;
    const CommonResourceRef src{"worldloom.local", "quota_source", "pool-4"};
    const CommonResourceRef shared{"worldloom.local", "budget", "shared-exec-pool"};
    Require(svc.CreateRootBudget(shared, src, "units", 10), "Create shared budget 10");

    const std::string input_key = MakeHashId("canonical-shared-input");
    const CommonVersionRef semantics = MakeVersionRef("semantics", "shared-model");
    const CommonResourceRef req_a{"worldloom.local", "operation", "req-A"};
    const CommonResourceRef req_b{"worldloom.local", "operation", "req-B"};

    SharedExecutionRecord exec_rec;
    Require(svc.RegisterOrJoinSharedWork(
                "exec-shared-1", input_key, semantics, shared, req_a, 6, true, &exec_rec),
            "Request A registers shared execution");
    Require(svc.RegisterOrJoinSharedWork(
                "exec-shared-ignored", input_key, semantics, shared, req_b, 6, true, &exec_rec),
            "Request B deduplicates onto existing shared execution");
    Check(exec_rec.execution_id == "exec-shared-1" && exec_rec.beneficiaries.size() == 2 &&
              svc.GetBudget(shared)->direct_reserved == 6,
          "EX-BUDGET-04: Both beneficiaries share 1 execution and 1 reserve hold of 6");

    Require(svc.CancelSharedBeneficiary("exec-shared-1", req_b, &exec_rec), "B cancels waiting");
    Check(exec_rec.status == OperationStatus::RUNNING,
          "EX-BUDGET-04: Shared execution continues while beneficiary A remains active");

    Require(svc.CompleteSharedWork(
                "exec-shared-1", 4, {"worldloom.local", "receipt", "mr-shared-1"},
                Value("shared-output"), &exec_rec),
            "Shared work settles 4");
    Check(exec_rec.status == OperationStatus::COMPLETED &&
              exec_rec.actual_consumed == 4 &&
              svc.GetBudget(shared)->consumed == 4 &&
              svc.GetBudget(shared)->Available() == 6 &&
              exec_rec.beneficiaries[0].delivered &&
              !exec_rec.beneficiaries[1].delivered,
          "EX-BUDGET-04: A receives result, B stays un-delivered, pool charged once for 4 units");
}

void TestExBudget05QuotaAdjustmentLeaseAndBranches() {
    const auto dir = MakeTempDir("budget_service");
    const std::string file_path = (dir / "budgets.json").string();

    BudgetService svc;
    const CommonResourceRef src{"worldloom.local", "quota_source", "pool-5"};
    const CommonResourceRef b{"worldloom.local", "budget", "b-05"};
    Require(svc.CreateRootBudget(b, src, "units", 10), "Create budget 10");

    // Pre-consume 4 units first, leaving 6 available.
    Require(svc.ReserveBudget("r-done", b, {"worldloom.local", "operation", "op-done"}, 4), "r-done");
    Require(svc.MarkReservationInFlight("r-done", "exec-done"), "r-done in flight");
    Require(svc.SettleReservation("r-done", 4, {"worldloom.local", "receipt", "mr-done"}), "consumed=4");

    // Unsent reservation for remaining 6.
    Require(svc.ReserveBudget("r-unsent", b, {"worldloom.local", "operation", "op-unsent"}, 6), "r-unsent");

    // Reduce limit from 10 to 8 with authorization to cancel unsent reservation.
    const auto plan = svc.PlanAndApplyQuotaAdjustment(b, 8, true, "bk-adj-1");
    Check(plan.occupancy_deficit == 2 &&
              plan.cancellable_unsent_reservations == std::vector<std::string>{"r-unsent"} &&
              plan.applied && plan.post_limit == 8 &&
              svc.GetBudget(b)->consumed == 4 &&
              svc.GetBudget(b)->Available() == 4,
          "EX-BUDGET-05: Plan reports deficit=2, cancels unsent hold, resulting in limit=8 consumed=4 available=4");

    // Lease expiration on an in-flight retry keeps previous hold in METERING_PENDING_VERIFICATION while new reserve acquires fresh capacity.
    Require(svc.ReserveBudget("r-try1", b, {"worldloom.local", "operation", "op-retry"}, 2), "r-try1=2");
    Require(svc.MarkReservationInFlight("r-try1", "exec-try1"), "r-try1 in flight");
    BudgetReservation expired_try1;
    Require(svc.ExpireReservationLease("r-try1", &expired_try1), "Expire lease on try1");
    Check(expired_try1.lease_expired &&
              expired_try1.state == ReservationState::METERING_PENDING_VERIFICATION &&
              svc.GetBudget(b)->Available() == 2,
          "EX-BUDGET-05: Lease expiry preserves old attempt as METERING_PENDING_VERIFICATION");

    BudgetReservation try2;
    Require(svc.ReserveBudget("r-try2", b, {"worldloom.local", "operation", "op-retry"}, 2,
                              AdmissionShortfallPolicy::REJECT_IMMEDIATELY, "bk-try2", &try2),
            "EX-BUDGET-05: New attempt performs independent reserve from remaining capacity 2");

    // Child world branch shares cumulative source tracking.
    Require(svc.ForkWorldBudgetView(b, MakeScope("w1-branch-a")), "ForkWorldBudgetView");
    Check(svc.GetBudget(b)->bound_world_branches.size() == 1, "Branch bound to budget");

    Require(svc.SaveToFile(file_path), "BudgetService SaveToFile");
    BudgetService reloaded;
    Require(reloaded.LoadFromFile(file_path), "BudgetService LoadFromFile");

    const auto plan_replay = reloaded.PlanAndApplyQuotaAdjustment(b, 8, true, "bk-adj-1");
    Check(plan_replay == plan, "EX-BUDGET-05: Takeover replays exact adjustment plan after cold reload");
    BudgetReservation try2_replay;
    Require(reloaded.ReserveBudget("r-try2-other", b, {"worldloom.local", "operation", "op-retry"}, 2,
                                   AdmissionShortfallPolicy::REJECT_IMMEDIATELY, "bk-try2", &try2_replay) &&
              try2_replay.reservation_id == "r-try2",
            "Reloaded reserve_bkeys replays r-try2 cleanly");

    RemoveTempDir(dir);
}

} // namespace

int main() {
    TestContentIdentitiesAndRevisions();
    TestAuthorizationServiceAndPersistence();
    TestOperationLifecycleAndRecovery();
    TestExBudget01PreallocatedShare();
    TestExBudget02SharedParentQuota();
    TestExBudget03CancelAndPendingVerification();
    TestExBudget04SharedWorkExecution();
    TestExBudget05QuotaAdjustmentLeaseAndBranches();

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %u/%u checks\n", g_failures, g_checks);
        return 1;
    }
    std::printf("status=passed suite=service_operations_and_budgets checks=%u\n", g_checks);
    return 0;
}
