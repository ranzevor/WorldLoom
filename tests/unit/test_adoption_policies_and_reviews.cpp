#include <worldloom/package/adoption_policy_service.hpp>

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using namespace worldloom::core;
using namespace worldloom::package;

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

CommonVersionRef MakePolicyRef(std::string id, std::string version) {
    return CommonVersionRef{
        CommonResourceRef{"worldloom.local", "adoption_policy", std::move(id)},
        version,
        Sha256::HashPrefixedHex("policy:" + version)};
}

CommonScope MakeScope(std::string world_id = "w1") {
    CommonScope s;
    s.project = CommonResourceRef{"worldloom.local", "project", "proj-policy"};
    s.world = CommonResourceRef{"worldloom.local", "world", std::move(world_id)};
    s.instance = CommonResourceRef{"worldloom.local", "instance", "inst-1"};
    return s;
}

std::filesystem::path MakeTempDir(std::string_view name) {
    const auto p = std::filesystem::temp_directory_path() / "worldloom_m3_policy_tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
    std::filesystem::create_directories(p, ec);
    Require(!ec, "Failed to create policy temp directory");
    return p;
}

void RemoveTempDir(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
}

void GrantAllPolicyActions(
    AuthorizationService& auth,
    const CommonPrincipalRef& principal,
    const CommonScope& scope
) {
    auth.GrantPermission(principal, "policy:adopt", scope);
    auth.GrantPermission(principal, "policy:review", scope);
    auth.GrantPermission(principal, "policy:revoke_review", scope);
    auth.GrantPermission(principal, "policy:admin", scope);
    auth.GrantPermission(principal, "world:create", scope);
}

void TestExPolicy01() {
    const CommonScope scope = MakeScope();
    const CommonPrincipalRef executor{"worldloom.local", "model-runner"};
    const CommonPrincipalRef reviewer{"worldloom.local", "author"};
    AuthorizationService auth;
    GrantAllPolicyActions(auth, executor, scope);
    GrantAllPolicyActions(auth, reviewer, scope);

    AdoptionPolicyService svc("worldloom.local");

    ScopedPolicyDefinition p1;
    p1.policy_ref = MakePolicyRef("p-policy", "1");
    p1.scope_id = "world:default";
    CategoryPolicyRule r1;
    r1.category = "policy_change";
    r1.adoption_mode = AdoptionMode::AUTO_ADOPT;
    r1.single_budget_limit = 5;
    r1.auto_adopt_max_budget = 6;
    r1.max_allowed_budget = 6;
    r1.allow_model_proposal = true;
    p1.categories.emplace("policy_change", r1);
    CategoryPolicyRule completion_rule;
    completion_rule.category = "completion";
    completion_rule.adoption_mode = AdoptionMode::AUTO_ADOPT;
    completion_rule.single_budget_limit = 5;
    p1.categories.emplace("completion", completion_rule);
    svc.InstallPolicyDirect(p1);

    // P2 raises budget to 6 (within max=6, auto_adopt_max=6).
    ScopedPolicyDefinition p2 = p1;
    p2.policy_ref = MakePolicyRef("p-policy", "2");
    p2.categories["completion"].single_budget_limit = 6;
    p2.categories["policy_change"].single_budget_limit = 6;

    AdoptionCandidateRecord cand_p2;
    cand_p2.candidate_ref = {"worldloom.local", "candidate", "cand-p2"};
    CandidatePart part_p2;
    part_p2.part_id = "p2";
    part_p2.category = "policy_change";
    part_p2.target_scope_id = "world:default";
    part_p2.source_baseline_value = Value(Decimal{"5"});
    part_p2.proposed_value = Value(Decimal{"6"});
    part_p2.proposed_by_model = true;
    part_p2.proposed_policy_budget_limit = 6;
    part_p2.proposed_policy_definition = p2;
    part_p2.RecomputeDiffDigest();
    cand_p2.parts = {part_p2};
    Require(svc.SubmitOrEditCandidate(cand_p2), "Submit P2");

    const auto res_p2 = svc.DecideAndAdoptCandidate(
        cand_p2.candidate_ref, svc.WorldRevision(), executor, scope, auth, "bk-pol01-p2");
    Check(res_p2.Adopted() &&
              res_p2.applied_source_policies == std::vector<CommonVersionRef>{p1.policy_ref} &&
              res_p2.applied_target_policies.back() == p2.policy_ref &&
              res_p2.applied_modes == std::vector<AdoptionMode>{AdoptionMode::AUTO_ADOPT},
          "EX-POLICY-01: Model proposal of budget=6 auto-adopts cleanly under P1 -> P2");

    const auto eff_comp = svc.ResolveEffectivePolicy("completion", "world:default");
    Check(eff_comp.effective_budget == 6 && eff_comp.matched_sources.front() == p2.policy_ref,
          "EX-POLICY-01: Subsequent completion resolves effective budget=6 from active P2");

    // Trajectory 2: Independent instance rejects budget=7 conflict while preserving P1.
    AdoptionPolicyService svc_conflict("worldloom.local");
    svc_conflict.InstallPolicyDirect(p1);
    AdoptionCandidateRecord cand_p7 = cand_p2;
    cand_p7.candidate_ref = {"worldloom.local", "candidate", "cand-p7"};
    cand_p7.parts.front().proposed_value = Value(Decimal{"7"});
    cand_p7.parts.front().proposed_policy_budget_limit = 7;
    cand_p7.parts.front().RecomputeDiffDigest();
    Require(svc_conflict.SubmitOrEditCandidate(cand_p7), "Submit P7");
    const auto res_p7 = svc_conflict.DecideAndAdoptCandidate(
        cand_p7.candidate_ref, svc_conflict.WorldRevision(), executor, scope, auth, "bk-pol01-p7");
    Check(res_p7.outcome == AdoptionOutcomeKind::REJECTED_CONFLICT &&
              svc_conflict.ResolveEffectivePolicy("completion", "world:default").effective_budget == 5,
          "EX-POLICY-01: Budget=7 returns REJECTED_CONFLICT preserving P1 budget=5");

    // Trajectory 3: Manual confirmation mode waits then activates P2 once reviewed.
    AdoptionPolicyService svc_manual("worldloom.local");
    ScopedPolicyDefinition p1_man = p1;
    p1_man.categories["policy_change"].adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    svc_manual.InstallPolicyDirect(p1_man);
    Require(svc_manual.SubmitOrEditCandidate(cand_p2), "Submit P2 under manual confirm");
    const auto wait_p2 = svc_manual.DecideAndAdoptCandidate(
        cand_p2.candidate_ref, svc_manual.WorldRevision(), executor, scope, auth, "bk-pol01-wait");
    Check(wait_p2.outcome == AdoptionOutcomeKind::WAITING_CONFIRMATION &&
              wait_p2.remaining_approvals_needed == 1,
          "EX-POLICY-01: Manual policy_change waits for confirmation");
    Require(svc_manual.SubmitReviewDecision(
                cand_p2.candidate_ref, {"p2"}, reviewer, scope, auth, "bk-pol01-rev"),
            "Approve P2");
    const auto done_p2 = svc_manual.DecideAndAdoptCandidate(
        cand_p2.candidate_ref, svc_manual.WorldRevision(), executor, scope, auth, "bk-pol01-done");
    Check(done_p2.Adopted() &&
              svc_manual.ResolveEffectivePolicy("completion", "world:default").effective_budget == 6,
          "EX-POLICY-01: Confirmed P2 activates and governs subsequent completions");
}

void TestExPolicy02() {
    const CommonScope scope = MakeScope();
    const CommonPrincipalRef author{"worldloom.local", "author"};
    AuthorizationService auth;
    GrantAllPolicyActions(auth, author, scope);

    ScopedPolicyDefinition p1;
    p1.policy_ref = MakePolicyRef("p-joint", "1");
    p1.scope_id = "world:default";
    CategoryPolicyRule pc;
    pc.category = "policy_change";
    pc.adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    CategoryPolicyRule ch;
    ch.category = "character_completion";
    ch.adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    p1.categories.emplace("policy_change", pc);
    p1.categories.emplace("character_completion", ch);

    ScopedPolicyDefinition p2 = p1;
    p2.policy_ref = MakePolicyRef("p-joint", "2");
    p2.categories["character_completion"].adoption_mode = AdoptionMode::AUTO_ADOPT;

    // Joint boundary: P2 + Character A both resolve under source P1 and adopt atomically after review.
    AdoptionPolicyService svc("worldloom.local");
    svc.InstallPolicyDirect(p1);
    AdoptionCandidateRecord cand_joint;
    cand_joint.candidate_ref = {"worldloom.local", "candidate", "cand-joint"};
    CandidatePart part_pol;
    part_pol.part_id = "part-policy";
    part_pol.category = "policy_change";
    part_pol.target_scope_id = "world:default";
    part_pol.source_baseline_value = Value("manual");
    part_pol.proposed_value = Value("auto");
    part_pol.proposed_policy_definition = p2;
    part_pol.RecomputeDiffDigest();

    CandidatePart part_char;
    part_char.part_id = "part-char-a";
    part_char.category = "character_completion";
    part_char.target_scope_id = "world:default";
    part_char.source_baseline_value = Value{};
    part_char.proposed_value = Value("Character A");
    part_char.dependency_keys = {"character:A"};
    part_char.RecomputeDiffDigest();

    cand_joint.parts = {part_pol, part_char};
    Require(svc.SubmitOrEditCandidate(cand_joint), "Submit joint candidate");

    const auto wait_joint = svc.DecideAndAdoptCandidate(
        cand_joint.candidate_ref, svc.WorldRevision(), author, scope, auth, "bk-j1");
    Check(wait_joint.outcome == AdoptionOutcomeKind::WAITING_CONFIRMATION &&
              wait_joint.resolutions.size() == 2 &&
              wait_joint.resolutions[1].effective_mode == AdoptionMode::MANUAL_CONFIRM,
          "EX-POLICY-02: Before adoption, character_completion part resolves under P1 (MANUAL_CONFIRM)");

    Require(svc.SubmitReviewDecision(
                cand_joint.candidate_ref, {"part-policy", "part-char-a"}, author, scope, auth, "bk-jrev"),
            "Review both parts under P1");
    const auto adopted_joint = svc.DecideAndAdoptCandidate(
        cand_joint.candidate_ref, svc.WorldRevision(), author, scope, auth, "bk-j2");
    Check(adopted_joint.Adopted() &&
              adopted_joint.applied_source_policies ==
                  std::vector<CommonVersionRef>{p1.policy_ref, p1.policy_ref} &&
              svc.GetWorldStateValue("character:A") == Value("Character A") &&
              svc.ResolveEffectivePolicy("character_completion", "world:default").effective_mode ==
                  AdoptionMode::AUTO_ADOPT,
          "EX-POLICY-02: Joint adoption activates P2 and Character A together");

    // Trajectory 2: Adopt P2 first, then subsequent character auto-adopts under P2.
    AdoptionPolicyService svc_seq("worldloom.local");
    svc_seq.InstallPolicyDirect(p1);
    AdoptionCandidateRecord cand_p2_only;
    cand_p2_only.candidate_ref = {"worldloom.local", "candidate", "cand-p2-only"};
    cand_p2_only.parts = {part_pol};
    Require(svc_seq.SubmitOrEditCandidate(cand_p2_only), "Submit P2 only");
    Require(svc_seq.SubmitReviewDecision(
                cand_p2_only.candidate_ref, {"part-policy"}, author, scope, auth, "bk-p2o-rev"),
            "Review P2 only");
    Require(svc_seq.DecideAndAdoptCandidate(
                cand_p2_only.candidate_ref, svc_seq.WorldRevision(), author, scope, auth, "bk-p2o-adopt").Adopted(),
            "Adopt P2");

    AdoptionCandidateRecord cand_char_auto;
    cand_char_auto.candidate_ref = {"worldloom.local", "candidate", "cand-char-b"};
    part_char.part_id = "part-char-b";
    part_char.proposed_value = Value("Character B");
    part_char.dependency_keys = {"character:B"};
    part_char.RecomputeDiffDigest();
    cand_char_auto.parts = {part_char};
    Require(svc_seq.SubmitOrEditCandidate(cand_char_auto), "Submit Character B");
    const auto auto_b = svc_seq.DecideAndAdoptCandidate(
        cand_char_auto.candidate_ref, svc_seq.WorldRevision(), author, scope, auth, "bk-b-auto");
    Check(auto_b.Adopted() &&
              auto_b.applied_source_policies == std::vector<CommonVersionRef>{p2.policy_ref} &&
              auto_b.applied_modes == std::vector<AdoptionMode>{AdoptionMode::AUTO_ADOPT} &&
              svc_seq.GetWorldStateValue("character:B") == Value("Character B"),
          "EX-POLICY-02: Subsequent character auto-adopts referencing activated P2");
}

void TestExPolicy03And04() {
    const CommonScope scope = MakeScope();
    const CommonPrincipalRef author{"worldloom.local", "author"};
    AuthorizationService auth;
    GrantAllPolicyActions(auth, author, scope);

    AdoptionPolicyService svc("worldloom.local");
    svc.SetScopeParent("region:north", "world:default");

    ScopedPolicyDefinition w;
    w.policy_ref = MakePolicyRef("world-pol", "1");
    w.scope_id = "world:default";
    CategoryPolicyRule w_rule;
    w_rule.category = "general_content";
    w_rule.adoption_mode = AdoptionMode::AUTO_ADOPT;
    w_rule.single_budget_limit = 10;
    w_rule.content_constraints = {"safe_lore", "canon_names"};
    w.categories.emplace("general_content", w_rule);

    ScopedPolicyDefinition r;
    r.policy_ref = MakePolicyRef("region-north-pol", "1");
    r.scope_id = "region:north";
    r.inherits_from = w.policy_ref;
    r.inherited_fields = {"content_constraints"};
    r.overridden_fields = {"adoption_mode"};
    r.budget_composition = BudgetCompositionRule::MIN_WITH_PARENT;
    CategoryPolicyRule r_rule;
    r_rule.category = "general_content";
    r_rule.adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    r_rule.single_budget_limit = 6;
    r.categories.emplace("general_content", r_rule);

    svc.InstallPolicyDirect(w);
    svc.InstallPolicyDirect(r);

    const auto resolved = svc.ResolveEffectivePolicy("general_content", "region:north");
    Check(resolved.status == PolicyResolutionStatus::RESOLVED &&
              resolved.effective_mode == AdoptionMode::MANUAL_CONFIRM &&
              resolved.effective_budget == 6 &&
              resolved.effective_constraints == std::vector<std::string>{"safe_lore", "canon_names"} &&
              resolved.matched_sources == std::vector<CommonVersionRef>{w.policy_ref, r.policy_ref} &&
              resolved.composition_methods_trace.at("budget") == "min",
          "EX-POLICY-03: Explicit inheritance merges W constraints, min budget=6, override MANUAL_CONFIRM");

    AdoptionCandidateRecord cand_over;
    cand_over.candidate_ref = {"worldloom.local", "candidate", "cand-north"};
    CandidatePart part_over;
    part_over.part_id = "north-1";
    part_over.category = "general_content";
    part_over.target_scope_id = "region:north";
    part_over.source_baseline_value = Value("old");
    part_over.proposed_value = Value("new");
    part_over.required_compute_budget = 7;
    part_over.RecomputeDiffDigest();
    cand_over.parts = {part_over};
    Require(svc.SubmitOrEditCandidate(cand_over), "Submit budget=7 north candidate");

    const auto over_res = svc.DecideAndAdoptCandidate(
        cand_over.candidate_ref, svc.WorldRevision(), author, scope, auth, "bk-n-over");
    Check(over_res.outcome == AdoptionOutcomeKind::REJECTED_CONSTRAINT &&
              over_res.error->code == ServiceErrorCode::WL_BUDGET_EXHAUSTED,
          "EX-POLICY-03: Budget=7 rejected against effective min budget=6");

    // Preview resolution preserves preview flag cleanly.
    auto r_preview = r;
    r_preview.categories["general_content"].single_budget_limit = 8;
    const auto prev = svc.ResolveEffectivePolicy(
        "general_content", "region:north", std::vector<ScopedPolicyDefinition>{w, r_preview});
    Check(prev.is_preview && prev.effective_budget == 8,
          "EX-POLICY-03: Preview configuration isolates preview context and returns budget=8");

    // EX-POLICY-04: Undeclared conflict when R lacks inherits_from link to W.
    AdoptionPolicyService svc4("worldloom.local");
    svc4.SetScopeParent("region:north", "world:default");
    ScopedPolicyDefinition pc_pol;
    pc_pol.policy_ref = MakePolicyRef("pc-pol", "1");
    pc_pol.scope_id = "world:default";
    CategoryPolicyRule pcr;
    pcr.category = "policy_change";
    pcr.adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    pc_pol.categories.emplace("policy_change", pcr);
    svc4.InstallPolicyDirect(pc_pol);
    svc4.InstallPolicyDirect(w);

    ScopedPolicyDefinition r_unlinked = r;
    r_unlinked.inherits_from.reset();
    r_unlinked.inherited_fields.clear();
    r_unlinked.overridden_fields.clear();
    r_unlinked.budget_composition = BudgetCompositionRule::NONE;
    svc4.InstallPolicyDirect(r_unlinked);

    AdoptionCandidateRecord cand4;
    cand4.candidate_ref = {"worldloom.local", "candidate", "cand-ex4"};
    cand4.validation_passed = true;
    cand4.validation_evidence_id = "val-4";
    part_over.required_compute_budget = 4;
    part_over.dependency_keys = {"north:state"};
    part_over.RecomputeDiffDigest();
    cand4.parts = {part_over};
    Require(svc4.SubmitOrEditCandidate(cand4), "Submit cand4");

    const auto conflict_res = svc4.DecideAndAdoptCandidate(
        cand4.candidate_ref, svc4.WorldRevision(), author, scope, auth, "bk-c4-wait");
    Check(conflict_res.outcome == AdoptionOutcomeKind::REJECTED_POLICY_CONFLICT &&
              !conflict_res.resolutions.empty() &&
              conflict_res.resolutions.front().status == PolicyResolutionStatus::PENDING_POLICY_CONFLICT &&
              svc4.GetCandidate(cand4.candidate_ref)->validation_evidence_id == "val-4",
          "EX-POLICY-04: Unlinked W+R returns PENDING_POLICY_CONFLICT while retaining candidate & validation");

    // Author configures explicit W -> R relation via policy_change, then adopts cand4.
    ScopedPolicyDefinition r_fixed = r;
    r_fixed.policy_ref = MakePolicyRef("region-north-pol", "2");
    AdoptionCandidateRecord cand_fix_pol;
    cand_fix_pol.candidate_ref = {"worldloom.local", "candidate", "cand-fix-pol"};
    CandidatePart fix_part;
    fix_part.part_id = "fix-r";
    fix_part.category = "policy_change";
    fix_part.target_scope_id = "world:default";
    fix_part.source_baseline_value = Value("unlinked");
    fix_part.proposed_value = Value("linked");
    fix_part.proposed_policy_definition = r_fixed;
    fix_part.RecomputeDiffDigest();
    cand_fix_pol.parts = {fix_part};
    Require(svc4.SubmitOrEditCandidate(cand_fix_pol), "Submit R fix");
    Require(svc4.SubmitReviewDecision(
                cand_fix_pol.candidate_ref, {"fix-r"}, author, scope, auth, "bk-fix-rev"),
            "Review R fix");
    Require(svc4.DecideAndAdoptCandidate(
                cand_fix_pol.candidate_ref, svc4.WorldRevision(), author, scope, auth, "bk-fix-adopt").Adopted(),
            "Adopt R fix");

    Require(svc4.SubmitReviewDecision(
                cand4.candidate_ref, {"north-1"}, author, scope, auth, "bk-c4-rev"),
            "Review cand4 under resolved R");
    const auto ok4 = svc4.DecideAndAdoptCandidate(
        cand4.candidate_ref, svc4.WorldRevision(), author, scope, auth, "bk-c4-adopt");
    Check(ok4.Adopted() && ok4.reused_validation &&
              svc4.GetWorldStateValue("north:state") == Value("new"),
          "EX-POLICY-04: Pending candidate resolves & adopts reusing preserved validation");

    // Inheritance cycle detection.
    ScopedPolicyDefinition cyc_a;
    cyc_a.policy_ref = MakePolicyRef("cyc-a", "1");
    cyc_a.scope_id = "scope:cycle";
    cyc_a.inherits_from = MakePolicyRef("cyc-b", "1");
    cyc_a.categories.emplace("general_content", r_rule);
    ScopedPolicyDefinition cyc_b;
    cyc_b.policy_ref = MakePolicyRef("cyc-b", "1");
    cyc_b.scope_id = "scope:cycle";
    cyc_b.inherits_from = MakePolicyRef("cyc-a", "1");
    const auto cyc_res = svc4.ResolveEffectivePolicy(
        "general_content", "scope:cycle", std::vector<ScopedPolicyDefinition>{cyc_a, cyc_b});
    Check(cyc_res.status == PolicyResolutionStatus::POLICY_CYCLE_DETECTED &&
              cyc_res.cycle_or_conflict_path.size() >= 3 &&
              cyc_res.affected_scope == "scope:cycle",
          "EX-POLICY-04: Inheritance cycle reports POLICY_CYCLE_DETECTED with path and affected scope");
}

void TestExPolicy05ReviewBoundContent() {
    const CommonScope scope = MakeScope();
    const CommonPrincipalRef alice{"worldloom.local", "alice"};
    const CommonPrincipalRef author{"worldloom.local", "author"};
    AuthorizationService auth;
    GrantAllPolicyActions(auth, alice, scope);
    GrantAllPolicyActions(auth, author, scope);

    AdoptionPolicyService svc("worldloom.local");
    ScopedPolicyDefinition p;
    p.policy_ref = MakePolicyRef("p-rev", "1");
    p.scope_id = "world:default";
    CategoryPolicyRule r;
    r.category = "gameplay";
    r.adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    p.categories.emplace("gameplay", r);
    svc.InstallPolicyDirect(p);

    AdoptionCandidateRecord cand;
    cand.candidate_ref = {"worldloom.local", "candidate", "cand-r"};
    cand.revision = 1;
    CandidatePart pa;
    pa.part_id = "part-A";
    pa.category = "gameplay";
    pa.target_scope_id = "world:default";
    pa.source_baseline_value = Value(Decimal{"2"});
    pa.proposed_value = Value(Decimal{"3"});
    pa.dependency_keys = {"cost:A"};
    pa.RecomputeDiffDigest();
    const std::string digest_r1 = pa.diff_digest;

    CandidatePart pb;
    pb.part_id = "part-B";
    pb.category = "gameplay";
    pb.target_scope_id = "world:default";
    pb.source_baseline_value = Value(Decimal{"10"});
    pb.proposed_value = Value(Decimal{"11"});
    pb.dependency_keys = {"cost:B"};
    pb.RecomputeDiffDigest();

    cand.parts = {pa, pb};
    Require(svc.SubmitOrEditCandidate(cand), "Submit composite r1");

    ReviewDecisionRecord rev_a;
    Require(svc.SubmitReviewDecision(
                cand.candidate_ref, {"part-A"}, alice, scope, auth, "bk-rev-a", 1, true, std::nullopt, &rev_a),
            "Alice approves part-A at r1");
    ReviewDecisionRecord rev_b;
    Require(svc.SubmitReviewDecision(
                cand.candidate_ref, {"part-B"}, alice, scope, auth, "bk-rev-b", 1, true, std::nullopt, &rev_b),
            "Alice approves part-B at r1");

    // Edit only part-B in r2 (11 -> 12); part-A stays unchanged.
    cand.revision = 2;
    cand.parts[1].proposed_value = Value(Decimal{"12"});
    cand.parts[1].RecomputeDiffDigest();
    Require(svc.SubmitOrEditCandidate(cand), "Edit part-B -> r2");

    // Original r1 approval preserves exact approved digest; part-B needs new review, while part-A approval stays valid.
    Check(svc.GetReviewDecision(rev_a.decision_ref)->approved_part_diff_digests.at("part-A") == digest_r1,
          "EX-POLICY-05: Original r1 decision preserves approved digest");
    const auto wait_r2 = svc.DecideAndAdoptCandidate(
        cand.candidate_ref, svc.WorldRevision(), author, scope, auth, "bk-r2-wait");
    Check(wait_r2.outcome == AdoptionOutcomeKind::WAITING_CONFIRMATION &&
              wait_r2.remaining_approvals_needed == 1,
          "EX-POLICY-05: Edited part-B requires new confirmation");

    // Revoking Alice's review authority proves part-A didn't need a new approval if only part-B gets reviewed.
    Require(svc.SubmitReviewDecision(
                cand.candidate_ref, {"part-B"}, author, scope, auth, "bk-rev-b-new", 2),
            "New approval covers edited part-B while reusing Alice approval on unchanged part-A");
    const auto adopted = svc.DecideAndAdoptCandidate(
        cand.candidate_ref, svc.WorldRevision(), author, scope, auth, "bk-r2-adopt");
    Check(adopted.Adopted() &&
              svc.GetWorldStateValue("cost:A") == Value(Decimal{"3"}) &&
              svc.GetWorldStateValue("cost:B") == Value(Decimal{"12"}),
          "EX-POLICY-05: Unchanged part-A reuses prior review while edited part-B uses new review");
}

void TestExPolicy06UnrelatedVsRelatedBaseline() {
    const CommonScope scope = MakeScope();
    const CommonPrincipalRef alice{"worldloom.local", "alice"};
    AuthorizationService auth;
    GrantAllPolicyActions(auth, alice, scope);

    ScopedPolicyDefinition p;
    p.policy_ref = MakePolicyRef("p-dep", "1");
    p.scope_id = "world:default";
    CategoryPolicyRule r;
    r.category = "gameplay";
    r.adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    p.categories.emplace("gameplay", r);

    // Trajectory 1: Unrelated region advances world_revision cleanly -> review & validation reused.
    AdoptionPolicyService svc1("worldloom.local");
    svc1.InstallPolicyDirect(p);
    svc1.SetWorldStateValue("startup_cost", Value(Decimal{"2"}), false);
    AdoptionCandidateRecord cand;
    cand.candidate_ref = {"worldloom.local", "candidate", "cand-dep"};
    cand.validation_passed = true;
    CandidatePart part;
    part.part_id = "cost";
    part.category = "gameplay";
    part.target_scope_id = "world:default";
    part.source_baseline_value = Value(Decimal{"2"});
    part.proposed_value = Value(Decimal{"3"});
    part.dependency_keys = {"startup_cost"};
    part.RecomputeDiffDigest();
    cand.parts = {part};
    Require(svc1.SubmitOrEditCandidate(cand), "Submit dep cand");
    Require(svc1.SubmitReviewDecision(
                cand.candidate_ref, {"cost"}, alice, scope, auth, "bk-d1-rev"),
            "Approve cost 2->3");

    svc1.SetWorldStateValue("unrelated:weather", Value("rain"), true);
    const auto ok1 = svc1.DecideAndAdoptCandidate(
        cand.candidate_ref, svc1.WorldRevision(), alice, scope, auth, "bk-d1-adopt");
    Check(ok1.Adopted() && ok1.reused_existing_review && ok1.reused_validation &&
              svc1.GetWorldStateValue("startup_cost") == Value(Decimal{"3"}),
          "EX-POLICY-06: Unrelated world advance reuses review and validation cleanly");

    // Trajectory 2: Related source startup_cost legitimately changed from 2 to 4 -> rebase & reject stale review.
    AdoptionPolicyService svc2("worldloom.local");
    svc2.InstallPolicyDirect(p);
    svc2.SetWorldStateValue("startup_cost", Value(Decimal{"2"}), false);
    Require(svc2.SubmitOrEditCandidate(cand), "Submit dep cand in svc2");
    ReviewDecisionRecord old_rev;
    Require(svc2.SubmitReviewDecision(
                cand.candidate_ref, {"cost"}, alice, scope, auth, "bk-d2-rev", 1, true, std::nullopt, &old_rev),
            "Approve cost 2->3 in svc2");

    svc2.SetWorldStateValue("startup_cost", Value(Decimal{"4"}), true);
    const auto stale_res = svc2.DecideAndAdoptCandidate(
        cand.candidate_ref, svc2.WorldRevision(), alice, scope, auth, "bk-d2-stale");
    Check(stale_res.outcome == AdoptionOutcomeKind::REJECTED_STALE_REVISION &&
              stale_res.error->code == ServiceErrorCode::WL_CONTENT_CONFLICT &&
              stale_res.revised_candidate.has_value() &&
              stale_res.revised_candidate->revision == 2 &&
              stale_res.revised_candidate->parts.front().source_baseline_value == Value(Decimal{"4"}) &&
              svc2.GetReviewDecision(old_rev.decision_ref)->approved_source_values.at("cost") == Value(Decimal{"2"}),
          "EX-POLICY-06: Related dependency change rebases candidate to source=4 while keeping prior 2->3 review record");
}

void TestExPolicy07QualificationAndExecutorAuth() {
    const CommonScope scope = MakeScope();
    const CommonPrincipalRef alice{"worldloom.local", "alice"};
    const CommonPrincipalRef bob{"worldloom.local", "bob"};
    const CommonPrincipalRef executor{"worldloom.local", "executor"};

    ScopedPolicyDefinition pol_a;
    pol_a.policy_ref = MakePolicyRef("p-qual-a", "1");
    pol_a.scope_id = "world:default";
    CategoryPolicyRule ra;
    ra.category = "gameplay";
    ra.adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    ra.reviewer_qualification = ReviewerQualificationRule::VALID_AT_DECISION_WITHIN_TTL;
    pol_a.categories.emplace("gameplay", ra);

    AdoptionCandidateRecord cand;
    cand.candidate_ref = {"worldloom.local", "candidate", "cand-qual"};
    CandidatePart part;
    part.part_id = "q1";
    part.category = "gameplay";
    part.target_scope_id = "world:default";
    part.source_baseline_value = Value("old");
    part.proposed_value = Value("new");
    part.dependency_keys = {"k:qual"};
    part.RecomputeDiffDigest();
    cand.parts = {part};

    // Instance A: VALID_AT_DECISION_WITHIN_TTL retains review after alice loses reviewer role; removing executor fails auth.
    AuthorizationService auth_a;
    GrantAllPolicyActions(auth_a, alice, scope);
    GrantAllPolicyActions(auth_a, executor, scope);
    AdoptionPolicyService svc_a("worldloom.local");
    svc_a.InstallPolicyDirect(pol_a);
    Require(svc_a.SubmitOrEditCandidate(cand), "Submit cand in svc_a");
    ReviewDecisionRecord alice_dec;
    Require(svc_a.SubmitReviewDecision(
                cand.candidate_ref, {"q1"}, alice, scope, auth_a, "bk-qa-rev", 1, true,
                std::string("2026-12-31T00:00:00Z"), &alice_dec),
            "Alice approves within TTL");
    (void)auth_a.RevokePermission(alice, "policy:review", scope);
    (void)auth_a.RevokePermission(executor, "policy:adopt", scope);

    const auto no_exec = svc_a.DecideAndAdoptCandidate(
        cand.candidate_ref, svc_a.WorldRevision(), executor, scope, auth_a, "bk-qa-noexec");
    Check(no_exec.outcome == AdoptionOutcomeKind::REJECTED_AUTH &&
              no_exec.error->code == ServiceErrorCode::WL_AUTH_DENIED,
          "EX-POLICY-07: Missing adoption executor authority fails REJECTED_AUTH");

    auth_a.GrantPermission(executor, "policy:adopt", scope);
    const auto adopted_a = svc_a.DecideAndAdoptCandidate(
        cand.candidate_ref, svc_a.WorldRevision(), executor, scope, auth_a, "bk-qa-ok");
    Check(adopted_a.Adopted() &&
              svc_a.GetReviewDecision(alice_dec.decision_ref)->permission_fact_at_review.outcome ==
                  AuthorizationOutcome::ALLOWED,
          "EX-POLICY-07: Instance A adopts with prior valid review after alice loses role");

    // Instance B: REQUIRE_CURRENT_ROLE_UNTIL_ADOPTION rejects stale reviewer role and supports adding a second distinct reviewer.
    AuthorizationService auth_b;
    GrantAllPolicyActions(auth_b, alice, scope);
    GrantAllPolicyActions(auth_b, bob, scope);
    GrantAllPolicyActions(auth_b, executor, scope);

    ScopedPolicyDefinition pol_b = pol_a;
    pol_b.policy_ref = MakePolicyRef("p-qual-b", "1");
    pol_b.categories["gameplay"].reviewer_qualification =
        ReviewerQualificationRule::REQUIRE_CURRENT_ROLE_UNTIL_ADOPTION;
    AdoptionPolicyService svc_b("worldloom.local");
    svc_b.InstallPolicyDirect(pol_b);
    Require(svc_b.SubmitOrEditCandidate(cand), "Submit cand in svc_b");
    ReviewDecisionRecord alice_b_dec;
    Require(svc_b.SubmitReviewDecision(
                cand.candidate_ref, {"q1"}, alice, scope, auth_b, "bk-qb-rev", 1, true,
                std::string("2026-12-31T00:00:00Z"), &alice_b_dec),
            "Alice approves in svc_b");
    (void)auth_b.RevokePermission(alice, "policy:review", scope);

    const auto need_replacement = svc_b.DecideAndAdoptCandidate(
        cand.candidate_ref, svc_b.WorldRevision(), executor, scope, auth_b, "bk-qb-wait");
    Check(need_replacement.outcome == AdoptionOutcomeKind::WAITING_CONFIRMATION &&
              svc_b.GetReviewDecision(alice_b_dec.decision_ref)->permission_fact_at_review.outcome ==
                  AuthorizationOutcome::ALLOWED,
          "EX-POLICY-07: Instance B demands replacement review while preserving Alice review permission fact");

    // Policy now requires 2 distinct approvals -> Bob's first approval leaves remaining=1 until Charlie approves too.
    pol_b.categories["gameplay"].required_approvals = 2;
    svc_b.InstallPolicyDirect(pol_b);
    Require(svc_b.SubmitReviewDecision(
                cand.candidate_ref, {"q1"}, bob, scope, auth_b, "bk-qb-bob"),
            "Bob approves");
    // Even if Bob submits a second review with another business key, distinct reviewer count stays 1!
    Require(svc_b.SubmitReviewDecision(
                cand.candidate_ref, {"q1"}, bob, scope, auth_b, "bk-qb-bob-dup"),
            "Bob duplicate review");
    const auto still_short = svc_b.DecideAndAdoptCandidate(
        cand.candidate_ref, svc_b.WorldRevision(), executor, scope, auth_b, "bk-qb-short");
    Check(still_short.outcome == AdoptionOutcomeKind::WAITING_CONFIRMATION &&
              still_short.remaining_approvals_needed == 1,
          "EX-POLICY-07: Required second distinct reviewer reports remaining_approvals_needed == 1");
}

void TestExPolicy08And09OrderingRecoveryAndReload() {
    const auto dir = MakeTempDir("policy_08_09");
    const CommonScope scope = MakeScope();
    const CommonPrincipalRef author{"worldloom.local", "author"};
    AuthorizationService auth;
    GrantAllPolicyActions(auth, author, scope);

    ScopedPolicyDefinition p;
    p.policy_ref = MakePolicyRef("p-ord", "1");
    p.scope_id = "world:default";
    CategoryPolicyRule r;
    r.category = "gameplay";
    r.adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    p.categories.emplace("gameplay", r);

    // Trajectory 1: Revocation commits BEFORE adoption decision.
    AdoptionPolicyService svc1("worldloom.local");
    svc1.InstallPolicyDirect(p);
    AdoptionCandidateRecord cand1;
    cand1.candidate_ref = {"worldloom.local", "candidate", "cand-ord-1"};
    CandidatePart part1;
    part1.part_id = "o1";
    part1.category = "gameplay";
    part1.target_scope_id = "world:default";
    part1.source_baseline_value = Value("1");
    part1.proposed_value = Value("2");
    part1.dependency_keys = {"k:ord1"};
    part1.RecomputeDiffDigest();
    cand1.parts = {part1};
    Require(svc1.SubmitOrEditCandidate(cand1), "Submit cand1");
    ReviewDecisionRecord d1;
    Require(svc1.SubmitReviewDecision(
                cand1.candidate_ref, {"o1"}, author, scope, auth, "bk-o1-rev", 1, true, std::nullopt, &d1),
            "Record review d1");

    const auto revoked_pre = svc1.RevokeReviewDecision(
        d1.decision_ref, author, scope, auth, "bk-o1-revoke");
    Check(revoked_pre.revoked && revoked_pre.effective_scope == "pre_decision_revoked",
          "EX-POLICY-08: Pre-decision revocation succeeds cleanly");
    const auto wait_after_revoke = svc1.DecideAndAdoptCandidate(
        cand1.candidate_ref, svc1.WorldRevision(), author, scope, auth, "bk-o1-try");
    Check(wait_after_revoke.outcome == AdoptionOutcomeKind::WAITING_CONFIRMATION,
          "EX-POLICY-08: Candidate keeps waiting when confirmation revoked first");

    // Trajectory 2: Adoption decision commits BEFORE revocation, persists across cold reload, and completes recovery.
    AdoptionPolicyService svc2("worldloom.local");
    Require(svc2.SetPersistenceDirectory(dir.string()), "SetPersistenceDirectory");
    svc2.InstallPolicyDirect(p);
    AdoptionCandidateRecord cand2 = cand1;
    cand2.candidate_ref = {"worldloom.local", "candidate", "cand-ord-2"};
    Require(svc2.SubmitOrEditCandidate(cand2), "Submit cand2");

    ReviewDecisionRecord d2;
    Require(svc2.SubmitReviewDecision(
                cand2.candidate_ref, {"o1"}, author, scope, auth, "bk-o2-rev", 1, true, std::nullopt, &d2),
            "Record review d2");
    // Retry review with same business_key reads identical record.
    ReviewDecisionRecord d2_replay;
    Require(svc2.SubmitReviewDecision(
                cand2.candidate_ref, {"o1"}, author, scope, auth, "bk-o2-rev", 1, true, std::nullopt, &d2_replay) &&
                d2_replay == d2,
            "EX-POLICY-09: Review retry replays identical decision record");

    // Different input with same business_key -> WL_IDEMPOTENCY_CONFLICT.
    CommonServiceError idemp_err;
    Check(!svc2.SubmitReviewDecision(
              cand2.candidate_ref, {"o1"}, author, scope, auth, "bk-o2-rev", 1, false, std::nullopt, nullptr, &idemp_err) &&
              idemp_err.code == ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT,
          "EX-POLICY-09: Same review business_key with conflicting input rejected");

    // Simulate interruption right after ADOPTION_DECIDED.
    const auto mid_decided = svc2.DecideAndAdoptCandidate(
        cand2.candidate_ref, svc2.WorldRevision(), author, scope, auth, "bk-o2-adopt", true);
    Check(mid_decided.adoption_stage == AdoptionStage::DECIDED &&
              mid_decided.decision_ref.has_value(),
          "EX-POLICY-08: Adoption decision commits durably before application");

    // Post-decision revocation fails to abort committed adoption.
    const auto post_rev = svc2.RevokeReviewDecision(
        d2.decision_ref, author, scope, auth, "bk-o2-late-revoke");
    Check(!post_rev.revoked &&
              post_rev.observed_adoption_stage == AdoptionStage::DECIDED &&
              post_rev.effective_scope == "post_decision_no_retroactive_abort",
          "EX-POLICY-08: Post-decision revocation reports observed stage and does not abort");

    // Cold reload from disk, check temporary order-store unavailability, then recover adoption to APPLIED!
    AdoptionPolicyService reloaded("worldloom.local");
    Require(reloaded.LoadFromDirectory(dir.string()), "Cold reload svc2");

    reloaded.SetOrderStoreAvailable(false);
    const auto unavail_adopt = reloaded.DecideAndAdoptCandidate(
        cand2.candidate_ref, reloaded.WorldRevision(), author, scope, auth, "bk-o2-adopt");
    Check(unavail_adopt.outcome == AdoptionOutcomeKind::RESULT_UNKNOWN &&
              unavail_adopt.error->code == ServiceErrorCode::WL_RESULT_UNKNOWN,
          "EX-POLICY-09: Order store unavailability returns RESULT_UNKNOWN preserving state");

    reloaded.SetOrderStoreAvailable(true);
    const auto finished_reloaded = reloaded.DecideAndAdoptCandidate(
        cand2.candidate_ref, reloaded.WorldRevision(), author, scope, auth, "bk-o2-adopt");
    Check(finished_reloaded.Adopted() &&
              finished_reloaded.recovered_from_existing &&
              finished_reloaded.decision_ref == mid_decided.decision_ref &&
              reloaded.GetWorldStateValue("k:ord1") == Value("2"),
          "EX-POLICY-08/09: Reloaded service completes decided adoption via original business_key");

    // Edit race: submit review with expected_candidate_revision=1 after candidate edited to r2 -> WL_REVISION_CONFLICT.
    AdoptionCandidateRecord cand_race = cand2;
    cand_race.candidate_ref = {"worldloom.local", "candidate", "cand-race"};
    cand_race.revision = 1;
    Require(reloaded.SubmitOrEditCandidate(cand_race), "Submit race r1");
    cand_race.revision = 2;
    cand_race.parts.front().proposed_value = Value("3");
    cand_race.parts.front().RecomputeDiffDigest();
    Require(reloaded.SubmitOrEditCandidate(cand_race), "Edit race -> r2");

    CommonServiceError race_err;
    AdoptionCandidateRecord latest_cand;
    Check(!reloaded.SubmitReviewDecision(
              cand_race.candidate_ref, {"o1"}, author, scope, auth, "bk-race-r1",
              1, true, std::nullopt, nullptr, &race_err, &latest_cand) &&
              race_err.code == ServiceErrorCode::WL_REVISION_CONFLICT &&
              latest_cand.revision == 2,
          "EX-POLICY-09: Stale expected_candidate_revision returns WL_REVISION_CONFLICT and current candidate r2");

    RemoveTempDir(dir);
}

void TestExPolicy10And11Bootstrap() {
    const auto dir = MakeTempDir("policy_10_11");
    const CommonScope scope = MakeScope("w-boot");
    const CommonPrincipalRef author{"worldloom.local", "author"};
    const CommonPrincipalRef unpriv_model{"worldloom.local", "model-provider"};
    AuthorizationService auth;
    GrantAllPolicyActions(auth, author, scope);

    // EX-POLICY-10: Create instance WITH policy_change initial policy.
    ScopedPolicyDefinition init_pc;
    init_pc.policy_ref = MakePolicyRef("p-init-pc", "1");
    init_pc.scope_id = "world:default";
    CategoryPolicyRule init_rule;
    init_rule.category = "policy_change";
    init_rule.adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    init_pc.categories.emplace("policy_change", init_rule);

    const CommonVersionRef rel_with_pc = MakePolicyRef("world-release", "1.0.0");
    AdoptionPolicyService svc_init("worldloom.local");
    WorldPolicyBootstrapState boot_ok;
    CommonServiceError err;
    Require(svc_init.CreateInstanceWithReleasePolicies(
                scope, rel_with_pc, {init_pc}, author, auth, &boot_ok, &err),
            "EX-POLICY-10: Authorized creator initializes instance with release policy_change");
    Check(boot_ok.policy_change_initialized &&
              boot_ok.initial_release_ref == rel_with_pc &&
              boot_ok.creation_auth_fact.has_value() &&
              svc_init.ResolveEffectivePolicy("policy_change", "world:default").effective_mode ==
                  AdoptionMode::MANUAL_CONFIRM,
          "EX-POLICY-10: Receipt records policy_change_initialized=true and creation auth fact");

    // Unauthorized model fails creation.
    Check(!svc_init.CreateInstanceWithReleasePolicies(
              scope, rel_with_pc, {init_pc}, unpriv_model, auth, nullptr, &err) &&
              err.code == ServiceErrorCode::WL_AUTH_DENIED,
          "EX-POLICY-10: Unprivileged model denied world creation");

    // EX-POLICY-10 + EX-POLICY-11: Instance WITHOUT policy_change policy -> uninitialized -> explicit author bootstrap confirmation.
    AdoptionPolicyService svc_boot("worldloom.local");
    Require(svc_boot.SetPersistenceDirectory(dir.string()), "SetPersistenceDirectory boot");
    Require(svc_boot.CreateInstanceWithReleasePolicies(
                scope, MakePolicyRef("world-release-bare", "1.0.0"), {}, author, auth, &boot_ok, &err) &&
                !boot_ok.policy_change_initialized,
            "EX-POLICY-10: Bare release leaves policy_change uninitialized");

    ScopedPolicyDefinition p0;
    p0.policy_ref = MakePolicyRef("p0", "1");
    p0.scope_id = "world:default";
    CategoryPolicyRule p0_pc = init_rule;
    p0.categories.emplace("policy_change", p0_pc);

    AdoptionCandidateRecord cand_p0;
    cand_p0.candidate_ref = {"worldloom.local", "candidate", "cand-p0"};
    CandidatePart part_p0;
    part_p0.part_id = "boot-p0";
    part_p0.category = "policy_change";
    part_p0.target_scope_id = "world:default";
    part_p0.source_baseline_value = Value{};
    part_p0.proposed_value = Value("P0");
    part_p0.proposed_by_model = true;
    part_p0.proposed_policy_definition = p0;
    part_p0.RecomputeDiffDigest();
    cand_p0.parts = {part_p0};
    Require(svc_boot.SubmitOrEditCandidate(cand_p0), "Submit P0 candidate");

    const auto uninit_reject = svc_boot.DecideAndAdoptCandidate(
        cand_p0.candidate_ref, svc_boot.WorldRevision(), author, scope, auth, "bk-p0-normal");
    Check(uninit_reject.outcome == AdoptionOutcomeKind::REJECTED_UNINITIALIZED_POLICY &&
              uninit_reject.error->code == ServiceErrorCode::WL_CAPABILITY_MISSING &&
              !uninit_reject.resolutions.empty() &&
              uninit_reject.resolutions.front().status == PolicyResolutionStatus::UNINITIALIZED_POLICY_CATEGORY,
          "EX-POLICY-10: Normal policy_change returns REJECTED_UNINITIALIZED_POLICY and bootstrap recovery action");

    // Author confirms exact P0 via bootstrap confirmation.
    BootstrapConfirmationRecord conf;
    Require(svc_boot.RecordAuthorBootstrapConfirmation(
                cand_p0.candidate_ref, author, scope, auth, &conf, &err),
            "EX-POLICY-11: Author records explicit bootstrap confirmation for P0");

    // Unprivileged model calling InitializeFirstPolicyChangeRule is denied.
    const auto model_denied = svc_boot.InitializeFirstPolicyChangeRule(
        cand_p0.candidate_ref, conf.confirmation_ref, true, unpriv_model, scope, auth, "bk-boot-denied");
    Check(model_denied.outcome == AdoptionOutcomeKind::REJECTED_AUTH &&
              model_denied.error->code == ServiceErrorCode::WL_AUTH_DENIED,
          "EX-POLICY-11: Model lacking policy:admin denied initialization");

    // Invalid confirmation ref is rejected.
    const auto bad_conf = svc_boot.InitializeFirstPolicyChangeRule(
        cand_p0.candidate_ref, {"worldloom.local", "bootstrap_confirmation", "nonexistent"},
        true, author, scope, auth, "bk-boot-badconf");
    Check(bad_conf.outcome == AdoptionOutcomeKind::REJECTED_CONSTRAINT &&
              bad_conf.error->code == ServiceErrorCode::WL_SCHEMA_INVALID,
          "EX-POLICY-11: Unverifiable confirmation_ref rejected cleanly");

    // Unreadable history triggers RESULT_UNKNOWN; restoring history enables bootstrap adoption.
    svc_boot.SetHistoryReadable(false);
    const auto unreadable_hist = svc_boot.InitializeFirstPolicyChangeRule(
        cand_p0.candidate_ref, conf.confirmation_ref, true, author, scope, auth, "bk-boot-unreadable");
    Check(unreadable_hist.outcome == AdoptionOutcomeKind::RESULT_UNKNOWN &&
              unreadable_hist.error->code == ServiceErrorCode::WL_RESULT_UNKNOWN,
          "EX-POLICY-11: Unreadable history returns RESULT_UNKNOWN");
    svc_boot.SetHistoryReadable(true);

    const auto boot_win = svc_boot.InitializeFirstPolicyChangeRule(
        cand_p0.candidate_ref, conf.confirmation_ref, true, author, scope, auth, "bk-boot-1");
    Check(boot_win.Adopted() &&
              boot_win.decision_ref.has_value() &&
              svc_boot.BootstrapState().policy_change_initialized &&
              svc_boot.BootstrapState().bootstrap_policy_ref == p0.policy_ref,
          "EX-POLICY-11: Initial bootstrap adopts P0 atomically and records initialized state");

    // Concurrent initialization request with different business_key expecting uninitialized gets REJECTED_STALE_REVISION.
    const auto boot_lose = svc_boot.InitializeFirstPolicyChangeRule(
        cand_p0.candidate_ref, conf.confirmation_ref, true, author, scope, auth, "bk-boot-2");
    Check(boot_lose.outcome == AdoptionOutcomeKind::REJECTED_STALE_REVISION &&
              boot_lose.error->code == ServiceErrorCode::WL_REVISION_CONFLICT &&
              boot_lose.decision_ref == boot_win.decision_ref,
          "EX-POLICY-11: Concurrent second initializer fails WL_REVISION_CONFLICT citing existing decision");

    // Replay with first business_key returns existing adoption result.
    const auto boot_replay = svc_boot.InitializeFirstPolicyChangeRule(
        cand_p0.candidate_ref, conf.confirmation_ref, true, author, scope, auth, "bk-boot-1");
    Check(boot_replay.Adopted() && boot_replay.recovered_from_existing &&
              boot_replay.decision_ref == boot_win.decision_ref,
          "EX-POLICY-11: Lost-response retry with original business_key replays identical P0 bootstrap");

    // Even if P0 is later deactivated, cold reload preserves initialized flag so bootstrap cannot re-run.
    svc_boot.DeactivatePolicy(p0.policy_ref);
    AdoptionPolicyService reloaded_boot("worldloom.local");
    Require(reloaded_boot.LoadFromDirectory(dir.string()), "Cold reload initialized world");
    Check(reloaded_boot.BootstrapState().policy_change_initialized,
          "EX-POLICY-11: Archived/reloaded state preserves policy_change_initialized even if P0 deactivated");

    RemoveTempDir(dir);
}

} // namespace

int main() {
    TestExPolicy01();
    TestExPolicy02();
    TestExPolicy03And04();
    TestExPolicy05ReviewBoundContent();
    TestExPolicy06UnrelatedVsRelatedBaseline();
    TestExPolicy07QualificationAndExecutorAuth();
    TestExPolicy08And09OrderingRecoveryAndReload();
    TestExPolicy10And11Bootstrap();

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %u/%u checks\n", g_failures, g_checks);
        return 1;
    }
    std::printf("status=passed suite=adoption_policies_and_reviews checks=%u\n", g_checks);
    return 0;
}
