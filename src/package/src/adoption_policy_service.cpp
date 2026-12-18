#include <worldloom/package/adoption_policy_service.hpp>

namespace worldloom::package {

core::Value CategoryPolicyRule::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "category", core::Value{category});
    if (adoption_mode) {
        core::common_detail::PutField(
            e, "adoption_mode",
            core::Value{core::FormatRevisionU64(static_cast<std::uint64_t>(*adoption_mode))});
    }
    if (single_budget_limit) {
        core::common_detail::PutField(
            e, "single_budget_limit", core::Value{core::FormatRevisionU64(*single_budget_limit)});
    }
    if (auto_adopt_max_budget) {
        core::common_detail::PutField(
            e, "auto_adopt_max_budget", core::Value{core::FormatRevisionU64(*auto_adopt_max_budget)});
    }
    if (max_allowed_budget) {
        core::common_detail::PutField(
            e, "max_allowed_budget", core::Value{core::FormatRevisionU64(*max_allowed_budget)});
    }
    core::common_detail::PutField(e, "allow_model_proposal", core::Value{allow_model_proposal});
    core::common_detail::PutField(
        e, "content_constraints", core::op_detail::ToStringArray(content_constraints));
    core::common_detail::PutField(
        e, "required_approvals", core::Value{core::FormatRevisionU64(required_approvals)});
    core::common_detail::PutField(
        e, "required_reviewer_action", core::Value{required_reviewer_action});
    core::common_detail::PutField(
        e, "reviewer_qualification",
        core::Value{core::FormatRevisionU64(static_cast<std::uint64_t>(reviewer_qualification))});
    core::common_detail::PutField(
        e, "allow_review_revocation_before_decision",
        core::Value{allow_review_revocation_before_decision});
    return core::common_detail::MakeObject(std::move(e));
}

bool CategoryPolicyRule::FromValue(const core::Value& v, CategoryPolicyRule& out) {
    CategoryPolicyRule c;
    std::optional<std::string> mode_s, sbl_s, auto_s, max_s;
    std::uint64_t req_app = 0, qual_u64 = 0;
    if (!core::common_detail::ReadString(v, "category", c.category) ||
        !core::common_detail::ReadOptString(v, "adoption_mode", mode_s) ||
        !core::common_detail::ReadOptString(v, "single_budget_limit", sbl_s) ||
        !core::common_detail::ReadOptString(v, "auto_adopt_max_budget", auto_s) ||
        !core::common_detail::ReadOptString(v, "max_allowed_budget", max_s) ||
        !core::common_detail::ReadBool(v, "allow_model_proposal", c.allow_model_proposal) ||
        !core::op_detail::ReadStringArray(v, "content_constraints", c.content_constraints) ||
        !core::op_detail::ReadU64String(v, "required_approvals", req_app) ||
        !core::common_detail::ReadString(v, "required_reviewer_action", c.required_reviewer_action) ||
        !core::op_detail::ReadU64String(v, "reviewer_qualification", qual_u64) || qual_u64 > 1 ||
        !core::common_detail::ReadBool(
            v, "allow_review_revocation_before_decision", c.allow_review_revocation_before_decision)) {
        return false;
    }
    auto parse_opt = [](const std::optional<std::string>& s, std::optional<std::uint64_t>& dst) -> bool {
        if (!s) return true;
        std::uint64_t val = 0;
        if (!core::ParseRevisionU64(*s, val)) return false;
        dst = val;
        return true;
    };
    if (mode_s) {
        std::uint64_t m = 0;
        if (!core::ParseRevisionU64(*mode_s, m) || m > 1) return false;
        c.adoption_mode = static_cast<AdoptionMode>(m);
    }
    if (!parse_opt(sbl_s, c.single_budget_limit) ||
        !parse_opt(auto_s, c.auto_adopt_max_budget) ||
        !parse_opt(max_s, c.max_allowed_budget)) {
        return false;
    }
    c.required_approvals = static_cast<std::uint32_t>(req_app);
    c.reviewer_qualification = static_cast<ReviewerQualificationRule>(qual_u64);
    out = std::move(c);
    return true;
}

core::Value ScopedPolicyDefinition::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "policy_ref", policy_ref.ToValue());
    core::common_detail::PutField(e, "scope_id", core::Value{scope_id});
    if (inherits_from) core::common_detail::PutField(e, "inherits_from", inherits_from->ToValue());
    core::common_detail::PutField(e, "inherited_fields", core::op_detail::ToStringArray(inherited_fields));
    core::common_detail::PutField(e, "overridden_fields", core::op_detail::ToStringArray(overridden_fields));
    core::common_detail::PutField(
        e, "budget_composition",
        core::Value{core::FormatRevisionU64(static_cast<std::uint64_t>(budget_composition))});
    core::Value::Array cat_arr;
    for (const auto& [k, rule] : categories) {
        (void)k;
        cat_arr.push_back(rule.ToValue());
    }
    core::common_detail::PutField(e, "categories", core::Value{std::move(cat_arr)});
    core::common_detail::PutField(e, "active", core::Value{active});
    return core::common_detail::MakeObject(std::move(e));
}

bool ScopedPolicyDefinition::FromValue(const core::Value& v, ScopedPolicyDefinition& out) {
    ScopedPolicyDefinition c;
    std::uint64_t comp_u64 = 0;
    std::vector<CategoryPolicyRule> cat_vec;
    if (!core::common_detail::ReadStruct(v, "policy_ref", c.policy_ref) ||
        !core::common_detail::ReadString(v, "scope_id", c.scope_id) ||
        !core::common_detail::ReadOptStruct(v, "inherits_from", c.inherits_from) ||
        !core::op_detail::ReadStringArray(v, "inherited_fields", c.inherited_fields) ||
        !core::op_detail::ReadStringArray(v, "overridden_fields", c.overridden_fields) ||
        !core::op_detail::ReadU64String(v, "budget_composition", comp_u64) || comp_u64 > 2 ||
        !core::common_detail::ReadArray(v, "categories", cat_vec) ||
        !core::common_detail::ReadBool(v, "active", c.active)) {
        return false;
    }
    c.budget_composition = static_cast<BudgetCompositionRule>(comp_u64);
    for (auto& rule : cat_vec) {
        c.categories.emplace(rule.category, std::move(rule));
    }
    out = std::move(c);
    return true;
}

void CandidatePart::RecomputeDiffDigest() {
    core::Value::Object o;
    core::common_detail::PutField(o, "category", core::Value{category});
    core::common_detail::PutField(o, "target_scope_id", core::Value{target_scope_id});
    core::common_detail::PutField(o, "source_baseline_value", source_baseline_value);
    core::common_detail::PutField(o, "proposed_value", proposed_value);
    core::common_detail::PutField(o, "expansion_of_scope", core::Value{expansion_of_scope});
    if (proposed_policy_budget_limit) {
        core::common_detail::PutField(
            o, "proposed_policy_budget_limit",
            core::Value{core::FormatRevisionU64(*proposed_policy_budget_limit)});
    }
    if (proposed_policy_definition) {
        core::common_detail::PutField(o, "proposed_policy_definition", proposed_policy_definition->ToValue());
    }
    diff_digest = core::op_detail::MakeContentIdForValue(
        core::common_detail::MakeObject(std::move(o)), part_id);
}

core::Value CandidatePart::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "part_id", core::Value{part_id});
    core::common_detail::PutField(e, "category", core::Value{category});
    core::common_detail::PutField(e, "target_scope_id", core::Value{target_scope_id});
    core::common_detail::PutField(e, "source_baseline_value", source_baseline_value);
    core::common_detail::PutField(e, "proposed_value", proposed_value);
    core::common_detail::PutField(e, "diff_digest", core::Value{diff_digest});
    core::common_detail::PutField(e, "dependency_keys", core::op_detail::ToStringArray(dependency_keys));
    core::common_detail::PutField(
        e, "required_compute_budget",
        core::Value{core::FormatRevisionU64(required_compute_budget)});
    core::common_detail::PutField(e, "proposed_by_model", core::Value{proposed_by_model});
    core::common_detail::PutField(e, "expansion_of_scope", core::Value{expansion_of_scope});
    if (proposed_policy_budget_limit) {
        core::common_detail::PutField(
            e, "proposed_policy_budget_limit",
            core::Value{core::FormatRevisionU64(*proposed_policy_budget_limit)});
    }
    if (proposed_policy_definition) {
        core::common_detail::PutField(e, "proposed_policy_definition", proposed_policy_definition->ToValue());
    }
    return core::common_detail::MakeObject(std::move(e));
}

bool CandidatePart::FromValue(const core::Value& v, CandidatePart& out) {
    CandidatePart c;
    const core::Value* sb = core::Member(v, "source_baseline_value");
    const core::Value* pv = core::Member(v, "proposed_value");
    std::optional<std::string> pbl;
    if (!core::common_detail::ReadString(v, "part_id", c.part_id) ||
        !core::common_detail::ReadString(v, "category", c.category) ||
        !core::common_detail::ReadString(v, "target_scope_id", c.target_scope_id) ||
        sb == nullptr || pv == nullptr ||
        !core::common_detail::ReadString(v, "diff_digest", c.diff_digest) ||
        !core::op_detail::ReadStringArray(v, "dependency_keys", c.dependency_keys) ||
        !core::op_detail::ReadU64String(v, "required_compute_budget", c.required_compute_budget) ||
        !core::common_detail::ReadBool(v, "proposed_by_model", c.proposed_by_model) ||
        !core::common_detail::ReadBool(v, "expansion_of_scope", c.expansion_of_scope) ||
        !core::common_detail::ReadOptString(v, "proposed_policy_budget_limit", pbl) ||
        !core::common_detail::ReadOptStruct(v, "proposed_policy_definition", c.proposed_policy_definition)) {
        return false;
    }
    c.source_baseline_value = *sb;
    c.proposed_value = *pv;
    if (pbl) {
        std::uint64_t parsed = 0;
        if (!core::ParseRevisionU64(*pbl, parsed)) return false;
        c.proposed_policy_budget_limit = parsed;
    }
    out = std::move(c);
    return true;
}

core::Value AdoptionCandidateRecord::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "candidate_ref", candidate_ref.ToValue());
    core::common_detail::PutField(e, "revision", core::Value{core::FormatRevisionU64(revision)});
    core::common_detail::PutField(
        e, "submitted_world_revision",
        core::Value{core::FormatRevisionU64(submitted_world_revision)});
    core::common_detail::PutField(e, "parts", core::common_detail::ToValueArray(parts));
    core::common_detail::PutField(e, "validation_passed", core::Value{validation_passed});
    core::common_detail::PutField(e, "validation_evidence_id", core::Value{validation_evidence_id});
    core::common_detail::PutField(e, "pending", core::Value{pending});
    core::common_detail::PutField(e, "adopted", core::Value{adopted});
    if (preview_policy_context) {
        core::common_detail::PutField(e, "preview_policy_context", preview_policy_context->ToValue());
    }
    core::Value::Array hist_arr;
    for (const auto& [rev_num, rev_parts] : revision_history) {
        core::Value::Object h;
        core::common_detail::PutField(h, "revision", core::Value{core::FormatRevisionU64(rev_num)});
        core::common_detail::PutField(h, "parts", core::common_detail::ToValueArray(rev_parts));
        hist_arr.push_back(core::common_detail::MakeObject(std::move(h)));
    }
    core::common_detail::PutField(e, "revision_history", core::Value{std::move(hist_arr)});
    return core::common_detail::MakeObject(std::move(e));
}

bool AdoptionCandidateRecord::FromValue(const core::Value& v, AdoptionCandidateRecord& out) {
    AdoptionCandidateRecord c;
    const core::Value* hval = core::Member(v, "revision_history");
    const auto* harr = hval ? std::get_if<core::Value::Array>(&hval->data) : nullptr;
    if (!core::common_detail::ReadStruct(v, "candidate_ref", c.candidate_ref) ||
        !core::op_detail::ReadU64String(v, "revision", c.revision) ||
        !core::op_detail::ReadU64String(v, "submitted_world_revision", c.submitted_world_revision) ||
        !core::common_detail::ReadArray(v, "parts", c.parts) ||
        !core::common_detail::ReadBool(v, "validation_passed", c.validation_passed) ||
        !core::common_detail::ReadString(v, "validation_evidence_id", c.validation_evidence_id) ||
        !core::common_detail::ReadBool(v, "pending", c.pending) ||
        !core::common_detail::ReadBool(v, "adopted", c.adopted) ||
        !core::common_detail::ReadOptStruct(v, "preview_policy_context", c.preview_policy_context) ||
        harr == nullptr) {
        return false;
    }
    for (const auto& item : *harr) {
        std::uint64_t r = 0;
        std::vector<CandidatePart> ps;
        if (!core::op_detail::ReadU64String(item, "revision", r) ||
            !core::common_detail::ReadArray(item, "parts", ps)) {
            return false;
        }
        c.revision_history.emplace(r, std::move(ps));
    }
    out = std::move(c);
    return true;
}

core::Value ReviewDecisionRecord::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "decision_ref", decision_ref.ToValue());
    core::common_detail::PutField(e, "candidate_ref", candidate_ref.ToValue());
    core::common_detail::PutField(
        e, "candidate_revision", core::Value{core::FormatRevisionU64(candidate_revision)});
    core::common_detail::PutField(
        e, "covered_part_ids", core::op_detail::ToStringArray(covered_part_ids));
    core::Value::Array d_arr;
    for (const auto& [pid, dig] : approved_part_diff_digests) {
        core::Value::Object o;
        core::common_detail::PutField(o, "part_id", core::Value{pid});
        core::common_detail::PutField(o, "digest", core::Value{dig});
        d_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }
    core::common_detail::PutField(e, "approved_part_diff_digests", core::Value{std::move(d_arr)});
    core::Value::Array s_arr;
    for (const auto& [pid, sv] : approved_source_values) {
        core::Value::Object o;
        core::common_detail::PutField(o, "part_id", core::Value{pid});
        core::common_detail::PutField(o, "value", sv);
        s_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }
    core::common_detail::PutField(e, "approved_source_values", core::Value{std::move(s_arr)});
    core::common_detail::PutField(e, "reviewer", reviewer.ToValue());
    core::common_detail::PutField(e, "permission_fact_at_review", permission_fact_at_review.ToValue());
    core::common_detail::PutField(e, "approved", core::Value{approved});
    core::common_detail::PutField(e, "revoked", core::Value{revoked});
    core::common_detail::PutField(
        e, "recorded_order_seq", core::Value{core::FormatRevisionU64(recorded_order_seq)});
    if (revoked_order_seq) {
        core::common_detail::PutField(
            e, "revoked_order_seq", core::Value{core::FormatRevisionU64(*revoked_order_seq)});
    }
    if (expires_at) core::common_detail::PutField(e, "expires_at", core::Value{*expires_at});
    core::common_detail::PutField(e, "input_identity", core::Value{input_identity});
    return core::common_detail::MakeObject(std::move(e));
}

bool ReviewDecisionRecord::FromValue(const core::Value& v, ReviewDecisionRecord& out) {
    ReviewDecisionRecord c;
    std::optional<std::string> rev_seq_s;
    const core::Value* d_val = core::Member(v, "approved_part_diff_digests");
    const core::Value* s_val = core::Member(v, "approved_source_values");
    const auto* d_arr = d_val ? std::get_if<core::Value::Array>(&d_val->data) : nullptr;
    const auto* s_arr = s_val ? std::get_if<core::Value::Array>(&s_val->data) : nullptr;
    if (!core::common_detail::ReadStruct(v, "decision_ref", c.decision_ref) ||
        !core::common_detail::ReadStruct(v, "candidate_ref", c.candidate_ref) ||
        !core::op_detail::ReadU64String(v, "candidate_revision", c.candidate_revision) ||
        !core::op_detail::ReadStringArray(v, "covered_part_ids", c.covered_part_ids) ||
        d_arr == nullptr || s_arr == nullptr ||
        !core::common_detail::ReadStruct(v, "reviewer", c.reviewer) ||
        !core::common_detail::ReadStruct(v, "permission_fact_at_review", c.permission_fact_at_review) ||
        !core::common_detail::ReadBool(v, "approved", c.approved) ||
        !core::common_detail::ReadBool(v, "revoked", c.revoked) ||
        !core::op_detail::ReadU64String(v, "recorded_order_seq", c.recorded_order_seq) ||
        !core::common_detail::ReadOptString(v, "revoked_order_seq", rev_seq_s) ||
        !core::common_detail::ReadOptString(v, "expires_at", c.expires_at) ||
        !core::common_detail::ReadString(v, "input_identity", c.input_identity)) {
        return false;
    }
    for (const auto& item : *d_arr) {
        std::string pid, dig;
        if (!core::common_detail::ReadString(item, "part_id", pid) ||
            !core::common_detail::ReadString(item, "digest", dig)) return false;
        c.approved_part_diff_digests.emplace(std::move(pid), std::move(dig));
    }
    for (const auto& item : *s_arr) {
        std::string pid;
        const core::Value* val = core::Member(item, "value");
        if (!core::common_detail::ReadString(item, "part_id", pid) || val == nullptr) return false;
        c.approved_source_values.emplace(std::move(pid), *val);
    }
    if (rev_seq_s) {
        std::uint64_t parsed = 0;
        if (!core::ParseRevisionU64(*rev_seq_s, parsed)) return false;
        c.revoked_order_seq = parsed;
    }
    out = std::move(c);
    return true;
}

core::Value PolicyOrderEntry::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "seq", core::Value{core::FormatRevisionU64(seq)});
    core::common_detail::PutField(e, "kind", core::Value{kind});
    core::common_detail::PutField(e, "subject_ref", subject_ref.ToValue());
    core::common_detail::PutField(e, "detail", core::Value{detail});
    return core::common_detail::MakeObject(std::move(e));
}

bool PolicyOrderEntry::FromValue(const core::Value& v, PolicyOrderEntry& out) {
    PolicyOrderEntry c;
    if (!core::op_detail::ReadU64String(v, "seq", c.seq) ||
        !core::common_detail::ReadString(v, "kind", c.kind) ||
        !core::common_detail::ReadStruct(v, "subject_ref", c.subject_ref) ||
        !core::common_detail::ReadString(v, "detail", c.detail)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value BootstrapConfirmationRecord::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "confirmation_ref", confirmation_ref.ToValue());
    core::common_detail::PutField(e, "candidate_ref", candidate_ref.ToValue());
    core::common_detail::PutField(
        e, "candidate_revision", core::Value{core::FormatRevisionU64(candidate_revision)});
    core::common_detail::PutField(e, "policy_ref", policy_ref.ToValue());
    core::common_detail::PutField(e, "author", author.ToValue());
    core::common_detail::PutField(e, "permission_fact", permission_fact.ToValue());
    core::common_detail::PutField(e, "confirmed_content_id", core::Value{confirmed_content_id});
    return core::common_detail::MakeObject(std::move(e));
}

bool BootstrapConfirmationRecord::FromValue(const core::Value& v, BootstrapConfirmationRecord& out) {
    BootstrapConfirmationRecord c;
    if (!core::common_detail::ReadStruct(v, "confirmation_ref", c.confirmation_ref) ||
        !core::common_detail::ReadStruct(v, "candidate_ref", c.candidate_ref) ||
        !core::op_detail::ReadU64String(v, "candidate_revision", c.candidate_revision) ||
        !core::common_detail::ReadStruct(v, "policy_ref", c.policy_ref) ||
        !core::common_detail::ReadStruct(v, "author", c.author) ||
        !core::common_detail::ReadStruct(v, "permission_fact", c.permission_fact) ||
        !core::common_detail::ReadString(v, "confirmed_content_id", c.confirmed_content_id)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value WorldPolicyBootstrapState::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "policy_change_initialized", core::Value{policy_change_initialized});
    if (initial_release_ref) {
        core::common_detail::PutField(e, "initial_release_ref", initial_release_ref->ToValue());
    }
    if (bootstrap_policy_ref) {
        core::common_detail::PutField(e, "bootstrap_policy_ref", bootstrap_policy_ref->ToValue());
    }
    if (bootstrap_decision_ref) {
        core::common_detail::PutField(e, "bootstrap_decision_ref", bootstrap_decision_ref->ToValue());
    }
    if (creation_auth_fact) {
        core::common_detail::PutField(e, "creation_auth_fact", creation_auth_fact->ToValue());
    }
    return core::common_detail::MakeObject(std::move(e));
}

bool WorldPolicyBootstrapState::FromValue(const core::Value& v, WorldPolicyBootstrapState& out) {
    WorldPolicyBootstrapState c;
    if (!core::common_detail::ReadBool(v, "policy_change_initialized", c.policy_change_initialized) ||
        !core::common_detail::ReadOptStruct(v, "initial_release_ref", c.initial_release_ref) ||
        !core::common_detail::ReadOptStruct(v, "bootstrap_policy_ref", c.bootstrap_policy_ref) ||
        !core::common_detail::ReadOptStruct(v, "bootstrap_decision_ref", c.bootstrap_decision_ref) ||
        !core::common_detail::ReadOptStruct(v, "creation_auth_fact", c.creation_auth_fact)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value AdoptionAttemptResult::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(
        e, "outcome", core::Value{core::FormatRevisionU64(static_cast<std::uint64_t>(outcome))});
    core::common_detail::PutField(
        e, "adoption_stage", core::Value{std::string(core::ToString(adoption_stage))});
    if (decision_ref) core::common_detail::PutField(e, "decision_ref", decision_ref->ToValue());
    core::common_detail::PutField(
        e, "world_revision", core::Value{core::FormatRevisionU64(world_revision)});
    core::common_detail::PutField(
        e, "remaining_approvals_needed",
        core::Value{core::FormatRevisionU64(remaining_approvals_needed)});
    core::common_detail::PutField(e, "reused_existing_review", core::Value{reused_existing_review});
    core::common_detail::PutField(e, "reused_validation", core::Value{reused_validation});
    core::common_detail::PutField(e, "recovered_from_existing", core::Value{recovered_from_existing});
    core::common_detail::PutField(
        e, "applied_source_policies", core::common_detail::ToValueArray(applied_source_policies));
    core::common_detail::PutField(
        e, "applied_target_policies", core::common_detail::ToValueArray(applied_target_policies));
    core::Value::Array modes_arr;
    modes_arr.reserve(applied_modes.size());
    for (const auto m : applied_modes) {
        modes_arr.emplace_back(core::FormatRevisionU64(static_cast<std::uint64_t>(m)));
    }
    core::common_detail::PutField(e, "applied_modes", core::Value{std::move(modes_arr)});
    if (error) core::common_detail::PutField(e, "error", error->ToValue());
    if (revised_candidate) {
        core::common_detail::PutField(e, "revised_candidate", revised_candidate->ToValue());
    }
    return core::common_detail::MakeObject(std::move(e));
}

bool AdoptionAttemptResult::FromValue(const core::Value& v, AdoptionAttemptResult& out) {
    AdoptionAttemptResult c;
    std::uint64_t out_u64 = 0;
    std::string st_s;
    if (!core::op_detail::ReadU64String(v, "outcome", out_u64) || out_u64 > 8 ||
        !core::common_detail::ReadString(v, "adoption_stage", st_s) ||
        !core::ParseAdoptionStage(st_s, c.adoption_stage) ||
        !core::common_detail::ReadOptStruct(v, "decision_ref", c.decision_ref) ||
        !core::op_detail::ReadU64String(v, "world_revision", c.world_revision) ||
        !core::op_detail::ReadU64String(v, "remaining_approvals_needed", c.remaining_approvals_needed) ||
        !core::common_detail::ReadBool(v, "reused_existing_review", c.reused_existing_review) ||
        !core::common_detail::ReadBool(v, "reused_validation", c.reused_validation) ||
        !core::common_detail::ReadBool(v, "recovered_from_existing", c.recovered_from_existing) ||
        !core::common_detail::ReadArray(v, "applied_source_policies", c.applied_source_policies) ||
        !core::common_detail::ReadArray(v, "applied_target_policies", c.applied_target_policies) ||
        !core::common_detail::ReadOptStruct(v, "error", c.error) ||
        !core::common_detail::ReadOptStruct(v, "revised_candidate", c.revised_candidate)) {
        return false;
    }
    if (const core::Value* modes_val = core::Member(v, "applied_modes")) {
        const auto* modes_arr = std::get_if<core::Value::Array>(&modes_val->data);
        if (modes_arr == nullptr) return false;
        for (const auto& item : *modes_arr) {
            const auto* ms = std::get_if<std::string>(&item.data);
            std::uint64_t parsed = 0;
            if (ms == nullptr || !core::ParseRevisionU64(*ms, parsed) || parsed > 1) return false;
            c.applied_modes.push_back(static_cast<AdoptionMode>(parsed));
        }
    }
    c.outcome = static_cast<AdoptionOutcomeKind>(out_u64);
    out = std::move(c);
    return true;
}

bool AdoptionPolicyService::SetPersistenceDirectory(const std::string& dir) {
    if (!core::IsValidPathString(dir)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    directory_ = dir;
    std::error_code ec;
    std::filesystem::create_directories(::worldloom::core::PlatformPath(dir), ec);
    return !ec;
}

void AdoptionPolicyService::SetOrderStoreAvailable(bool available) {
    std::lock_guard<std::mutex> lock(mutex_);
    order_store_available_ = available;
}

void AdoptionPolicyService::SetHistoryReadable(bool readable) {
    std::lock_guard<std::mutex> lock(mutex_);
    history_readable_ = readable;
}

void AdoptionPolicyService::SetScopeParent(std::string scope_id, std::string parent_scope_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    scope_parents_.insert_or_assign(std::move(scope_id), std::move(parent_scope_id));
}

void AdoptionPolicyService::SetWorldStateValue(std::string state_key, core::Value val, bool advance_revision) {
    std::lock_guard<std::mutex> lock(mutex_);
    world_state_.insert_or_assign(std::move(state_key), std::move(val));
    if (advance_revision) ++world_revision_;
    (void)PersistLocked();
}

std::optional<core::Value> AdoptionPolicyService::GetWorldStateValue(std::string_view state_key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = world_state_.find(std::string(state_key));
    if (it == world_state_.end()) return std::nullopt;
    return it->second;
}

std::uint64_t AdoptionPolicyService::WorldRevision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return world_revision_;
}

void AdoptionPolicyService::InstallPolicyDirect(ScopedPolicyDefinition policy) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (policy.categories.contains("policy_change")) {
        bootstrap_state_.policy_change_initialized = true;
    }
    InsertOrReplacePolicyLocked(std::move(policy));
    (void)PersistLocked();
}

bool AdoptionPolicyService::InstallInitialPolicyIfMissing(ScopedPolicyDefinition policy) {
    std::lock_guard lock(mutex_);
    if (std::any_of(policies_.begin(), policies_.end(), [&](const auto& existing) { return existing.scope_id == policy.scope_id; }))
        return true;
    policies_.push_back(std::move(policy));
    if (PersistLocked()) return true;
    policies_.pop_back();
    return false;
}

void AdoptionPolicyService::DeactivatePolicy(const core::CommonVersionRef& policy_ref) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& p : policies_) {
        if (p.policy_ref == policy_ref) {
            p.active = false;
        }
    }
    (void)PersistLocked();
}

bool AdoptionPolicyService::CreateInstanceWithReleasePolicies(
        const core::CommonScope& instance_scope,
        const core::CommonVersionRef& release_ref,
        std::vector<ScopedPolicyDefinition> initial_policies,
        const core::CommonPrincipalRef& creator,
        core::AuthorizationService& auth,
        WorldPolicyBootstrapState* out_state,
        core::CommonServiceError* err_out,
        std::string_view now_timestamp) {
    std::string input_id;
    (void)core::ComputeValueContentId(release_ref.ToValue(), input_id);
    const auto auth_dec = auth.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            core::CommonResourceRef{authority_, "world_instance", instance_scope.project.id},
            creator,
            "world:create",
            {instance_scope.project},
            instance_scope,
            "create_world_instance_with_initial_policies",
            input_id,
            core::AuthorizationPhase::ACCEPT},
        now_timestamp);
    if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        if (err_out && auth_dec.error) *err_out = *auth_dec.error;
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    bool has_policy_change = false;
    for (auto& p : initial_policies) {
        if (p.active && p.categories.contains("policy_change")) {
            has_policy_change = true;
        }
        InsertOrReplacePolicyLocked(std::move(p));
    }
    bootstrap_state_.policy_change_initialized = has_policy_change;
    bootstrap_state_.initial_release_ref = release_ref;
    bootstrap_state_.creation_auth_fact = auth_dec;
    if (world_revision_ == 0) world_revision_ = 1;
    AppendOrderLocked("INSTANCE_CREATED", release_ref.resource, release_ref.version);
    (void)PersistLocked();
    if (out_state) *out_state = bootstrap_state_;
    return true;
}

ResolvedCategoryPolicy AdoptionPolicyService::ResolveEffectivePolicy(
        std::string_view category,
        std::string_view target_scope_id,
        const std::optional<std::vector<ScopedPolicyDefinition>>& preview_override_policies
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto& pool = preview_override_policies ? *preview_override_policies : policies_;
    auto res = ResolveCategoryPolicyInPoolLocked(pool, category, target_scope_id);
    res.is_preview = preview_override_policies.has_value();
    return res;
}

bool AdoptionPolicyService::SubmitOrEditCandidate(
        AdoptionCandidateRecord candidate,
        core::CommonServiceError* err_out) {
    if (candidate.parts.empty()) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID,
                "accept",
                "Candidate must contain at least one part",
                {candidate.candidate_ref});
        }
        return false;
    }
    for (auto& p : candidate.parts) {
        if (p.diff_digest.empty()) p.RecomputeDiffDigest();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = candidates_.find(candidate.candidate_ref);
    if (it == candidates_.end()) {
        candidate.submitted_world_revision = world_revision_;
        candidate.revision_history.emplace(candidate.revision, candidate.parts);
        AppendOrderLocked("CANDIDATE_SUBMITTED", candidate.candidate_ref,
                          core::FormatRevisionU64(candidate.revision));
        candidates_.emplace(candidate.candidate_ref, std::move(candidate));
        (void)PersistLocked();
        return true;
    }
    auto& existing = it->second;
    if (!existing.pending || existing.adopted || candidate_adoptions_.contains(candidate.candidate_ref)) {
        if (err_out) *err_out=core::CommonServiceError::Make(core::ServiceErrorCode::WL_REVISION_CONFLICT,
            "accept","已决定或已撤回的候选不能改写",{candidate.candidate_ref});
        return false;
    }
    if (candidate.revision <= existing.revision) {
        candidate.revision = existing.revision + 1;
    }
    existing.revision = candidate.revision;
    existing.parts = candidate.parts;
    existing.validation_passed = candidate.validation_passed;
    if (!candidate.validation_evidence_id.empty()) {
        existing.validation_evidence_id = candidate.validation_evidence_id;
    }
    existing.pending = true;
    existing.revision_history.emplace(existing.revision, existing.parts);
    AppendOrderLocked("CANDIDATE_EDITED", existing.candidate_ref,
                      core::FormatRevisionU64(existing.revision));
    (void)PersistLocked();
    return true;
}

std::optional<AdoptionCandidateRecord> AdoptionPolicyService::GetCandidate(
        const core::CommonResourceRef& candidate_ref
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = candidates_.find(candidate_ref);
    if (it == candidates_.end()) return std::nullopt;
    return it->second;
}

ResolvedCategoryPolicy AdoptionPolicyService::PreviewPolicy(const ScopedPolicyDefinition& proposal,
                                                             std::string_view category) const {
    std::lock_guard lock(mutex_);
    auto pool=policies_;
    std::erase_if(pool,[&](const ScopedPolicyDefinition& item){
        return item.scope_id==proposal.scope_id && item.policy_ref.resource==proposal.policy_ref.resource;
    });
    pool.push_back(proposal);
    auto result=ResolveCategoryPolicyInPoolLocked(pool,category,proposal.scope_id);
    result.is_preview=true;
    return result;
}

std::optional<ScopedPolicyDefinition> AdoptionPolicyService::ActivePolicy(
        std::string_view scope,std::string_view category) const {
    std::lock_guard lock(mutex_);
    for (const auto& policy:policies_) if (policy.active && policy.scope_id==scope &&
        policy.categories.contains(std::string(category))) return policy;
    return {};
}

core::Value AdoptionPolicyService::Candidates(std::string_view scope,std::string_view after,
                                               std::size_t limit,std::string_view status) const {
    std::lock_guard lock(mutex_);
    core::Value::Array rows;
    std::string cursor;
    const auto first=candidates_.upper_bound(core::CommonResourceRef{authority_,"adoption_candidate",std::string(after)});
    for (auto it=first;it!=candidates_.end();++it) {
        const auto& [id,candidate]=*it;
        if (id.authority!=authority_ || id.kind!="adoption_candidate" || candidate.parts.empty() ||
            !std::all_of(candidate.parts.begin(),candidate.parts.end(),
                [&](const auto& part){return part.target_scope_id==scope;})) continue;
        const std::string_view phase=candidate.adopted ? "adopted" : candidate.pending ? "pending" : "withdrawn";
        if (!status.empty() && phase!=status) continue;
        if (rows.size()==limit) break;
        rows.emplace_back(core::Value::Object{{"candidate",id.ToValue()},
            {"revision",core::Value(core::FormatRevisionU64(candidate.revision))},
            {"category",core::Value(candidate.parts.front().category)},
            {"state",core::Value(std::string(phase))},
            {"part_count",core::Value(core::FormatRevisionU64(candidate.parts.size()))}});
        cursor=id.id;
    }
    core::Value::Object page{{"scope",core::Value(std::string(scope))},
        {"policy_revision",core::Value(core::FormatRevisionU64(world_revision_))},
        {"initialized",core::Value(bootstrap_state_.policy_change_initialized)}};
    if (rows.size()==limit) page.emplace_back("next_cursor",core::Value(cursor));
    page.emplace_back("candidates",core::Value(std::move(rows)));
    return core::Value(std::move(page));
}

core::Value AdoptionPolicyService::CandidateDetails(const core::CommonResourceRef& candidate) const {
    std::lock_guard lock(mutex_);
    const auto it=candidates_.find(candidate);
    if (it==candidates_.end()) return {};
    auto result=it->second.ToValue();
    auto& body=std::get<core::Value::Object>(result.data);
    core::Value::Array history;
    for (const auto& [_,entry]:reviews_) if (entry.candidate_ref==candidate) history.push_back(entry.ToValue());
    body.emplace_back("reviews",core::Value(std::move(history)));
    body.emplace_back("policy_revision",core::Value(core::FormatRevisionU64(world_revision_)));
    if (const auto adoption=candidate_adoptions_.find(candidate);adoption!=candidate_adoptions_.end())
        body.emplace_back("adoption",adoption->second.ToValue());
    return result;
}

bool AdoptionPolicyService::WithdrawCandidate(const core::CommonResourceRef& candidate,std::uint64_t revision) {
    std::lock_guard lock(mutex_);
    const auto it=candidates_.find(candidate);
    if (it==candidates_.end() || it->second.revision!=revision || it->second.adopted ||
        candidate_adoptions_.contains(candidate)) return false;
    if (!it->second.pending) return true;
    it->second.pending=false;
    AppendOrderLocked("CANDIDATE_WITHDRAWN",candidate,core::FormatRevisionU64(revision));
    return PersistLocked();
}

bool AdoptionPolicyService::SubmitReviewDecision(
        const core::CommonResourceRef& candidate_ref,
        std::vector<std::string> part_ids,
        const core::CommonPrincipalRef& reviewer,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        const std::string& business_key,
        std::optional<std::uint64_t> expected_candidate_revision,
        bool approved,
        std::optional<std::string> expires_at,
        ReviewDecisionRecord* out_record,
        core::CommonServiceError* err_out,
        AdoptionCandidateRecord* out_current_candidate,
        std::string_view now_timestamp) {
    if (business_key.empty()) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID,
                "decide",
                "Review submission requires non-empty business_key");
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    auto cit = candidates_.find(candidate_ref);
    if (cit == candidates_.end()) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID,
                "decide",
                "Candidate not found",
                {candidate_ref});
        }
        return false;
    }
    const auto& cand = cit->second;
    std::sort(part_ids.begin(), part_ids.end());

    // Compute input identity covering candidate, expected revision, part_ids, and current diffs.
    core::Value::Object id_obj;
    core::common_detail::PutField(id_obj, "candidate_ref", candidate_ref.ToValue());
    core::common_detail::PutField(id_obj, "part_ids", core::op_detail::ToStringArray(part_ids));
    core::common_detail::PutField(id_obj, "approved", core::Value{approved});
    if (expected_candidate_revision) {
        core::common_detail::PutField(
            id_obj, "expected_rev",
            core::Value{core::FormatRevisionU64(*expected_candidate_revision)});
    }
    std::string input_identity;
    (void)core::ComputeDomainPrefixedContentId(
        "WorldLoomReview/1",
        core::common_detail::MakeObject(std::move(id_obj)),
        input_identity);

    const std::pair<std::string, std::string> bk{reviewer.subject, business_key};
    const auto bk_it = review_bkey_index_.find(bk);
    if (bk_it != review_bkey_index_.end()) {
        const auto& existing = reviews_.at(bk_it->second);
        if (existing.input_identity != input_identity) {
            if (err_out) {
                *err_out = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT,
                    "decide",
                    "Review business_key reused with different input",
                    {candidate_ref});
            }
            return false;
        }
        if (out_record) *out_record = existing;
        return true;
    }

    if (!cand.pending || cand.adopted || candidate_adoptions_.contains(candidate_ref) || part_ids.empty()) {
        if (err_out) *err_out=core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED,
            "decide","请选择仍在等待审核的候选及审阅范围",{candidate_ref});
        return false;
    }
    if (expected_candidate_revision && *expected_candidate_revision != cand.revision) {
        if (out_current_candidate) *out_current_candidate = cand;
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT,
                "decide",
                "Candidate revision changed to " + std::to_string(cand.revision),
                {candidate_ref},
                {core::CommonRecoveryAction{"read_candidate", candidate_ref, "candidate:read"}});
        }
        return false;
    }

    const auto auth_dec = auth.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            candidate_ref,
            reviewer,
            "policy:review",
            {candidate_ref},
            scope,
            "submit_adoption_review_decision",
            input_identity,
            core::AuthorizationPhase::DECIDE},
        now_timestamp);
    if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        if (err_out && auth_dec.error) *err_out = *auth_dec.error;
        return false;
    }

    ReviewDecisionRecord rec;
    rec.decision_ref = core::CommonResourceRef{
        authority_, "review_decision", "revdec-" + std::to_string(reviews_.size() + 1)};
    rec.candidate_ref = candidate_ref;
    rec.candidate_revision = cand.revision;
    rec.covered_part_ids = part_ids;
    for (const auto& pid : part_ids) {
        for (const auto& part : cand.parts) {
            if (part.part_id == pid) {
                rec.approved_part_diff_digests.emplace(pid, part.diff_digest);
                rec.approved_source_values.emplace(pid, part.source_baseline_value);
            }
        }
    }
    if (rec.approved_part_diff_digests.size() != part_ids.size()) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID,
                "decide",
                "One or more part_ids do not exist on candidate",
                {candidate_ref});
        }
        return false;
    }
    rec.reviewer = reviewer;
    rec.permission_fact_at_review = auth_dec;
    rec.approved = approved;
    rec.revoked = false;
    rec.recorded_order_seq = AppendOrderLocked(
        "REVIEW_RECORDED", rec.decision_ref, candidate_ref.id);
    rec.expires_at = std::move(expires_at);
    rec.input_identity = std::move(input_identity);

    reviews_.emplace(rec.decision_ref, rec);
    review_bkey_index_.emplace(bk, rec.decision_ref);
    (void)PersistLocked();
    if (out_record) *out_record = rec;
    return true;
}

std::optional<ReviewDecisionRecord> AdoptionPolicyService::GetReviewDecision(
        const core::CommonResourceRef& decision_ref
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = reviews_.find(decision_ref);
    if (it == reviews_.end()) return std::nullopt;
    return it->second;
}

ReviewRevocationResult AdoptionPolicyService::RevokeReviewDecision(
        const core::CommonResourceRef& decision_ref,
        const core::CommonPrincipalRef& principal,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        const std::string& business_key,
        std::string_view now_timestamp) {
    ReviewRevocationResult res;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto request_key=principal.subject+"/"+decision_ref.id+"/"+business_key;
    const auto bk_it = revoke_bkey_index_.find(request_key);
    if (bk_it != revoke_bkey_index_.end()) {
        const auto& dec = reviews_.at(bk_it->second);
        res.revoked = dec.revoked;
        res.observed_adoption_stage = AdoptionStageForCandidateLocked(dec.candidate_ref);
        if (res.observed_adoption_stage == core::AdoptionStage::APPLIED ||
            res.observed_adoption_stage == core::AdoptionStage::DECIDED) {
            res.effective_scope = "post_decision_no_retroactive_abort";
            const auto ait = candidate_adoptions_.find(dec.candidate_ref);
            if (ait != candidate_adoptions_.end()) res.existing_adoption = ait->second;
        } else {
            res.effective_scope = "pre_decision_revoked";
        }
        return res;
    }

    if (!order_store_available_) {
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RESULT_UNKNOWN,
            "decide",
            "Durable decision order store temporarily unavailable during revocation");
        return res;
    }

    auto rit = reviews_.find(decision_ref);
    if (rit == reviews_.end()) {
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "decide",
            "Review decision not found",
            {decision_ref});
        return res;
    }
    const auto auth_dec = auth.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            decision_ref,
            principal,
            "policy:revoke_review",
            {decision_ref},
            scope,
            "revoke_review_decision",
            rit->second.input_identity,
            core::AuthorizationPhase::DECIDE},
        now_timestamp);
    if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        res.error = auth_dec.error;
        return res;
    }

    auto& rec = rit->second;
    const auto stage = AdoptionStageForCandidateLocked(rec.candidate_ref);
    if (rec.revoked || rec.reviewer!=principal) {
        res.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED,
            "decide","只有当前决定的审阅人可以撤回未撤销的决定",{decision_ref});
        return res;
    }
    if (stage==core::AdoptionStage::NOT_DECIDED) {
        const auto candidate=candidates_.find(rec.candidate_ref);
        if (candidate!=candidates_.end()) for (const auto& part:candidate->second.parts) {
            if (!rec.approved_part_diff_digests.contains(part.part_id)) continue;
            const auto policy=ResolveCategoryPolicyInPoolLocked(policies_,part.category,part.target_scope_id);
            if (policy.status==PolicyResolutionStatus::RESOLVED && !policy.effective_rule.allow_review_revocation_before_decision) {
                res.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED,
                    "decide","当前策略不允许撤回本次审阅",{decision_ref});
                return res;
            }
        }
    }
    res.observed_adoption_stage = stage;
    if (stage == core::AdoptionStage::DECIDED || stage == core::AdoptionStage::APPLIED) {
        // Adoption already committed in durable order log prior to revocation.
        const std::uint64_t seq = AppendOrderLocked(
            "REVIEW_REVOCATION_POST_DECISION", decision_ref, rec.candidate_ref.id);
        (void)seq;
        res.revoked = false;
        res.effective_scope = "post_decision_no_retroactive_abort";
        const auto ait = candidate_adoptions_.find(rec.candidate_ref);
        if (ait != candidate_adoptions_.end()) res.existing_adoption = ait->second;
        revoke_bkey_index_.emplace(request_key, decision_ref);
        (void)PersistLocked();
        return res;
    }

    rec.revoked = true;
    rec.revoked_order_seq = AppendOrderLocked(
        "REVIEW_REVOKED", decision_ref, rec.candidate_ref.id);
    res.revoked = true;
    res.effective_scope = "pre_decision_revoked";
    revoke_bkey_index_.emplace(request_key, decision_ref);
    (void)PersistLocked();
    return res;
}

AdoptionAttemptResult AdoptionPolicyService::DecideAndAdoptCandidate(
        const core::CommonResourceRef& candidate_ref,
        std::uint64_t expected_world_revision,
        const core::CommonPrincipalRef& executor,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        const std::string& business_key,
        bool defer_application,
        std::string_view now_timestamp,
        std::optional<std::uint64_t> expected_candidate_revision) {
    AdoptionAttemptResult res;
    std::lock_guard<std::mutex> lock(mutex_);

    if (!order_store_available_) {
        res.outcome = AdoptionOutcomeKind::RESULT_UNKNOWN;
        res.adoption_stage = core::AdoptionStage::RESULT_UNKNOWN;
        res.world_revision = world_revision_;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RESULT_UNKNOWN,
            "decide",
            "Durable order log is temporarily unavailable; preserve pending state",
            {candidate_ref});
        return res;
    }

    const auto adoption_key=std::to_string(executor.subject.size())+"/"+executor.subject+"/"+
        std::to_string(candidate_ref.id.size())+"/"+candidate_ref.id+"/"+business_key;
    const auto bk_it = adopt_bkey_index_.find(adoption_key);
    if (bk_it != adopt_bkey_index_.end()) {
        const auto cit_prev = candidates_.find(candidate_ref);
        const auto prior_stage = AdoptionStageForCandidateLocked(candidate_ref);
        if (prior_stage == core::AdoptionStage::DECIDED && cit_prev != candidates_.end()) {
            // Recovery after crash right after ADOPTION_DECIDED.
            auto resumed = FinishDecidedAdoptionLocked(cit_prev->second, executor, scope, auth, now_timestamp);
            resumed.recovered_from_existing = true;
            adopt_bkey_index_.insert_or_assign(adoption_key, resumed);
            return resumed;
        }
        auto cached = bk_it->second;
        cached.recovered_from_existing = true;
        return cached;
    }

    auto cit = candidates_.find(candidate_ref);
    if (cit == candidates_.end()) {
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "decide",
            "Candidate not found",
            {candidate_ref});
        return res;
    }
    auto& cand = cit->second;

    if (expected_candidate_revision && *expected_candidate_revision!=cand.revision) {
        res.outcome=AdoptionOutcomeKind::REJECTED_STALE_REVISION;
        res.world_revision=world_revision_;
        res.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_REVISION_CONFLICT,
            "decide","候选内容已改变",{candidate_ref});
        return res;
    }
    if (const auto prior=candidate_adoptions_.find(candidate_ref);prior!=candidate_adoptions_.end()) {
        if (prior->second.adoption_stage==core::AdoptionStage::DECIDED)
            return FinishDecidedAdoptionLocked(cand,executor,scope,auth,now_timestamp);
        return prior->second;
    }
    if (!cand.pending || cand.adopted || !cand.validation_passed) {
        res.world_revision=world_revision_;
        res.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED,
            "decide","该候选已关闭或不符合采用条件",{candidate_ref});
        return res;
    }
    if (expected_world_revision != world_revision_) {
        res.outcome = AdoptionOutcomeKind::REJECTED_STALE_REVISION;
        res.world_revision = world_revision_;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_REVISION_CONFLICT,
            "decide",
            "Expected world revision does not match current baseline",
            {candidate_ref});
        return res;
    }

    // Check current adoption executor permission BEFORE mutating state (EX-POLICY-07).
    const auto exec_auth = auth.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            candidate_ref,
            executor,
            "policy:adopt",
            {candidate_ref},
            scope,
            "adopt_candidate",
            core::op_detail::MakeContentIdForValue(cand.ToValue(), candidate_ref.id),
            core::AuthorizationPhase::DECIDE},
        now_timestamp);
    if (exec_auth.outcome != core::AuthorizationOutcome::ALLOWED) {
        res.outcome = AdoptionOutcomeKind::REJECTED_AUTH;
        res.world_revision = world_revision_;
        res.error = exec_auth.error;
        return res;
    }

    for (const auto& part:cand.parts) {
        if (!part.proposed_policy_definition) continue;
        const auto& policy=*part.proposed_policy_definition;
        const auto prior=std::find_if(policies_.begin(),policies_.end(),[&](const ScopedPolicyDefinition& item){
            return item.active && item.scope_id==policy.scope_id && item.policy_ref.resource==policy.policy_ref.resource;
        });
        const auto baseline=prior==policies_.end()?core::Value{}:prior->ToValue();
        auto pool=policies_;
        std::erase_if(pool,[&](const ScopedPolicyDefinition& item) {
            return item.scope_id==policy.scope_id && item.policy_ref.resource==policy.policy_ref.resource;
        });
        pool.push_back(policy);
        for (const auto& [category,_]:policy.categories) {
            const auto projected=ResolveCategoryPolicyInPoolLocked(pool,category,policy.scope_id);
            if (projected.status!=PolicyResolutionStatus::RESOLVED) {
                res.outcome=AdoptionOutcomeKind::REJECTED_POLICY_CONFLICT;
                res.world_revision=world_revision_;
                res.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED,
                    "decide","候选引用的策略已失效或存在冲突",{candidate_ref});
                return res;
            }
        }
        if (part.source_baseline_value!=baseline) {
            res.outcome=AdoptionOutcomeKind::REJECTED_STALE_REVISION;
            res.world_revision=world_revision_;
            res.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_CONTENT_CONFLICT,
                "decide","策略基础版本已改变，请重新提交实际差异",{candidate_ref});
            return res;
        }
    }
    // Check if any part's source baseline diverged from current world_state_ (EX-POLICY-06 trajectory 2).
    for (const auto& part : cand.parts) {
        for (const auto& dep_key : part.dependency_keys) {
            const auto ws_it = world_state_.find(dep_key);
            if (ws_it != world_state_.end() && ws_it->second != part.source_baseline_value) {
                AdoptionCandidateRecord new_rev = cand;
                new_rev.revision = cand.revision + 1;
                for (auto& np : new_rev.parts) {
                    if (np.part_id == part.part_id) {
                        np.source_baseline_value = ws_it->second;
                        np.RecomputeDiffDigest();
                    }
                }
                new_rev.revision_history.emplace(new_rev.revision, new_rev.parts);
                cand = new_rev;
                (void)PersistLocked();

                res.outcome = AdoptionOutcomeKind::REJECTED_STALE_REVISION;
                res.world_revision = world_revision_;
                res.revised_candidate = cand;
                res.error = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_CONTENT_CONFLICT,
                    "decide",
                    "Source state for dependency '" + dep_key + "' changed before adoption; new review required for actual diff",
                    {candidate_ref});
                return res;
            }
        }
    }

    // Track if caller changed only unrelated regions cleanly (validation/reviews reusable!).
    const bool world_advanced_since_first = (world_revision_ > cand.submitted_world_revision);

    // Resolve policies for every part against currently effective policies BEFORE this boundary.
    std::vector<ResolvedCategoryPolicy> part_resolutions;
    for (const auto& part : cand.parts) {
        ResolvedCategoryPolicy rp = ResolveCategoryPolicyInPoolLocked(
            policies_, part.category, part.target_scope_id);
        if (part.category == "policy_change" && !bootstrap_state_.policy_change_initialized) {
            rp.status = PolicyResolutionStatus::UNINITIALIZED_POLICY_CATEGORY;
            rp.missing_configuration = "policy_change";
            part_resolutions.push_back(std::move(rp));
            res.outcome = AdoptionOutcomeKind::REJECTED_UNINITIALIZED_POLICY;
            res.world_revision = world_revision_;
            res.resolutions = std::move(part_resolutions);
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CAPABILITY_MISSING,
                "decide",
                "Category 'policy_change' is uninitialized; author confirmation bootstrap required",
                {candidate_ref},
                {core::CommonRecoveryAction{"initialize_first_policy", candidate_ref, "policy:admin"}});
            return res;
        }
        if (rp.status != PolicyResolutionStatus::RESOLVED) {
            part_resolutions.push_back(rp);
            res.outcome = AdoptionOutcomeKind::REJECTED_POLICY_CONFLICT;
            res.world_revision = world_revision_;
            res.resolutions = std::move(part_resolutions);
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED,
                "decide",
                rp.status == PolicyResolutionStatus::POLICY_CYCLE_DETECTED
                    ? "Policy inheritance cycle detected"
                    : (rp.status == PolicyResolutionStatus::MISSING_CATEGORY_POLICY
                        ? "Missing category policy configuration"
                        : "Undeclared overlapping policy conflict"),
                {candidate_ref},
                {core::CommonRecoveryAction{"configure_policy_relation", candidate_ref, "policy:adopt"}});
            return res;
        }

        // Constraint checks (EX-POLICY-01, EX-POLICY-03).
        if (part.proposed_by_model && !rp.effective_rule.allow_model_proposal) {
            res.outcome = AdoptionOutcomeKind::REJECTED_CONSTRAINT;
            res.world_revision = world_revision_;
            part_resolutions.push_back(rp);
            res.resolutions = std::move(part_resolutions);
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED,
                "decide",
                "Policy for category '" + part.category + "' does not allow model proposals",
                {candidate_ref});
            return res;
        }
        if (part.proposed_policy_budget_limit.has_value()) {
            if (rp.effective_rule.max_allowed_budget.has_value() &&
                *part.proposed_policy_budget_limit > *rp.effective_rule.max_allowed_budget) {
                res.outcome = AdoptionOutcomeKind::REJECTED_CONFLICT;
                res.world_revision = world_revision_;
                part_resolutions.push_back(rp);
                res.resolutions = std::move(part_resolutions);
                res.error = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_RULE_REJECTED,
                    "decide",
                    "Proposed budget limit " + std::to_string(*part.proposed_policy_budget_limit) +
                        " exceeds source policy max allowed budget " +
                        std::to_string(*rp.effective_rule.max_allowed_budget),
                    {candidate_ref});
                return res;
            }
            if (part.proposed_by_model && rp.effective_mode == AdoptionMode::AUTO_ADOPT &&
                rp.effective_rule.auto_adopt_max_budget.has_value() &&
                *part.proposed_policy_budget_limit > *rp.effective_rule.auto_adopt_max_budget) {
                rp.effective_mode = AdoptionMode::MANUAL_CONFIRM;
            }
        }
        if (rp.effective_mode==AdoptionMode::AUTO_ADOPT && rp.effective_rule.auto_adopt_max_budget &&
            part.required_compute_budget>*rp.effective_rule.auto_adopt_max_budget) rp.effective_mode=AdoptionMode::MANUAL_CONFIRM;
        if (rp.effective_budget > 0 && part.required_compute_budget > rp.effective_budget) {
            res.outcome = AdoptionOutcomeKind::REJECTED_CONSTRAINT;
            res.world_revision = world_revision_;
            part_resolutions.push_back(rp);
            res.resolutions = std::move(part_resolutions);
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_BUDGET_EXHAUSTED,
                "decide",
                "Required compute budget " + std::to_string(part.required_compute_budget) +
                    " exceeds effective resolved budget " + std::to_string(rp.effective_budget),
                {candidate_ref});
            return res;
        }
        part_resolutions.push_back(std::move(rp));
    }

    // Check manual confirmation coverage per part (EX-POLICY-02, EX-POLICY-05, EX-POLICY-07, EX-POLICY-08).
    bool any_reused_review = false;
    std::uint64_t max_shortfall = 0;
    for (std::size_t idx = 0; idx < cand.parts.size(); ++idx) {
        const auto& part = cand.parts[idx];
        const auto& rp = part_resolutions[idx];
        std::map<core::CommonPrincipalRef,const ReviewDecisionRecord*> latest;
        std::set<core::CommonPrincipalRef> distinct_reviewers;
        for (const auto& [dref, drec] : reviews_) {
            (void)dref;
            if (!(drec.candidate_ref == candidate_ref) || drec.revoked) continue;
            const auto dit = drec.approved_part_diff_digests.find(part.part_id);
            if (dit == drec.approved_part_diff_digests.end() || dit->second != part.diff_digest) continue;
            if (drec.expires_at.has_value() && *drec.expires_at <= now_timestamp) continue;

            if (rp.effective_rule.reviewer_qualification ==
                ReviewerQualificationRule::REQUIRE_CURRENT_ROLE_UNTIL_ADOPTION) {
                const auto still_ok = auth.ValidateAuthorizationBoundary(
                    drec.permission_fact_at_review.decision,
                    drec.reviewer,
                    rp.effective_rule.required_reviewer_action,
                    scope,
                    {candidate_ref},
                    core::AdoptionStage::NOT_DECIDED,
                    now_timestamp);
                if (still_ok.outcome != core::AuthorizationOutcome::ALLOWED) continue;
            }
            auto& last=latest[drec.reviewer];
            if (!last || drec.recorded_order_seq>last->recorded_order_seq) last=&drec;
        }
        for (const auto& [reviewer,review]:latest) {
            if (!review->approved) {
                res.outcome=AdoptionOutcomeKind::REJECTED_CONSTRAINT;
                res.world_revision=world_revision_;
                res.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED,
                    "decide","该部分仍有有效的退回决定 "+part.part_id,{candidate_ref,review->decision_ref});
                return res;
            }
            distinct_reviewers.insert(reviewer);
            if (world_advanced_since_first) any_reused_review=true;
        }
        if (rp.effective_mode!=AdoptionMode::MANUAL_CONFIRM) continue;
        if (distinct_reviewers.size() < rp.effective_rule.required_approvals) {
            const std::uint64_t need =
                rp.effective_rule.required_approvals - distinct_reviewers.size();
            if (need > max_shortfall) max_shortfall = need;
        }
    }

    res.resolutions = std::move(part_resolutions);
    res.reused_existing_review = any_reused_review;
    res.reused_validation = world_advanced_since_first && cand.validation_passed;

    if (max_shortfall > 0) {
        res.outcome = AdoptionOutcomeKind::WAITING_CONFIRMATION;
        res.adoption_stage = core::AdoptionStage::NOT_DECIDED;
        res.remaining_approvals_needed = max_shortfall;
        res.world_revision = world_revision_;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RULE_REJECTED,
            "decide",
            "Candidate requires " + std::to_string(max_shortfall) + " valid confirmation decision(s)",
            {candidate_ref});
        return res;
    }

    // Durable decision boundary!
    const core::CommonResourceRef decision_ref{
        authority_, "adoption_decision", "adopt-" + std::to_string(order_seq_ + 1)};
    AppendOrderLocked("ADOPTION_DECIDED", decision_ref, candidate_ref.id);
    AdoptionAttemptResult decided_res;
    decided_res.outcome = AdoptionOutcomeKind::WAITING_CONFIRMATION;
    decided_res.adoption_stage = core::AdoptionStage::DECIDED;
    decided_res.decision_ref = decision_ref;
    decided_res.world_revision = world_revision_;
    decided_res.resolutions = res.resolutions;
    decided_res.reused_existing_review = any_reused_review;
    decided_res.reused_validation = res.reused_validation;
    for (const auto& rp : decided_res.resolutions) {
        if (!rp.matched_sources.empty()) {
            decided_res.applied_source_policies.push_back(rp.matched_sources.back());
        }
        decided_res.applied_modes.push_back(rp.effective_mode);
    }
    candidate_adoptions_.insert_or_assign(candidate_ref, decided_res);
    (void)PersistLocked();

    if (defer_application) {
        adopt_bkey_index_.insert_or_assign(adoption_key, decided_res);
        (void)PersistLocked();
        return decided_res;
    }

    auto final_res = FinishDecidedAdoptionLocked(cand, executor, scope, auth, now_timestamp);
    final_res.reused_existing_review = any_reused_review;
    final_res.reused_validation = res.reused_validation;
    adopt_bkey_index_.insert_or_assign(adoption_key, final_res);
    (void)PersistLocked();
    return final_res;
}

bool AdoptionPolicyService::RecordAuthorBootstrapConfirmation(
        const core::CommonResourceRef& candidate_ref,
        const core::CommonPrincipalRef& author,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        BootstrapConfirmationRecord* out_conf,
        core::CommonServiceError* err_out,
        std::string_view now_timestamp) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto cit = candidates_.find(candidate_ref);
    if (cit == candidates_.end() || cit->second.parts.empty() ||
        !cit->second.parts.front().proposed_policy_definition.has_value()) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID,
                "decide",
                "Bootstrap candidate must define proposed policy P0",
                {candidate_ref});
        }
        return false;
    }
    const auto& cand = cit->second;
    const auto& p0 = *cand.parts.front().proposed_policy_definition;
    const auto dec = auth.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            candidate_ref,
            author,
            "policy:admin",
            {candidate_ref},
            scope,
            "confirm_first_policy_change_rule",
            p0.policy_ref.content_id,
            core::AuthorizationPhase::DECIDE},
        now_timestamp);
    if (dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        if (err_out && dec.error) *err_out = *dec.error;
        return false;
    }

    BootstrapConfirmationRecord rec;
    rec.confirmation_ref = core::CommonResourceRef{
        authority_, "bootstrap_confirmation", "bootconf-" + std::to_string(bootstrap_confirmations_.size() + 1)};
    rec.candidate_ref = candidate_ref;
    rec.candidate_revision = cand.revision;
    rec.policy_ref = p0.policy_ref;
    rec.author = author;
    rec.permission_fact = dec;
    rec.confirmed_content_id = p0.policy_ref.content_id;
    bootstrap_confirmations_.emplace(rec.confirmation_ref, rec);
    AppendOrderLocked("BOOTSTRAP_CONFIRMED", rec.confirmation_ref, p0.policy_ref.version);
    (void)PersistLocked();
    if (out_conf) *out_conf = rec;
    return true;
}

AdoptionAttemptResult AdoptionPolicyService::InitializeFirstPolicyChangeRule(
        const core::CommonResourceRef& candidate_ref,
        const core::CommonResourceRef& confirmation_ref,
        bool expected_uninitialized,
        const core::CommonPrincipalRef& caller,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        const std::string& business_key,
        std::string_view now_timestamp) {
    AdoptionAttemptResult res;
    std::lock_guard<std::mutex> lock(mutex_);

    const auto request_key=caller.subject+"/"+candidate_ref.id+"/"+confirmation_ref.id+"/"+business_key;
    const auto bk_it = bootstrap_bkey_index_.find(request_key);
    if (bk_it != bootstrap_bkey_index_.end()) {
        auto replay = bk_it->second;
        replay.recovered_from_existing = true;
        return replay;
    }

    if (!history_readable_) {
        res.outcome = AdoptionOutcomeKind::RESULT_UNKNOWN;
        res.adoption_stage = core::AdoptionStage::RESULT_UNKNOWN;
        res.world_revision = world_revision_;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RESULT_UNKNOWN,
            "decide",
            "Configuration history unreadable; provide history records to verify initialization eligibility",
            {candidate_ref},
            {core::CommonRecoveryAction{"restore_policy_config_history", candidate_ref, "policy:admin"}});
        return res;
    }

    const auto admin_dec = auth.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            candidate_ref,
            caller,
            "policy:admin",
            {candidate_ref},
            scope,
            "initialize_first_policy_change_rule",
            confirmation_ref.id,
            core::AuthorizationPhase::EXECUTE},
        now_timestamp);
    if (admin_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        res.outcome = AdoptionOutcomeKind::REJECTED_AUTH;
        res.world_revision = world_revision_;
        res.error = admin_dec.error;
        return res;
    }

    const auto conf_it = bootstrap_confirmations_.find(confirmation_ref);
    auto cit = candidates_.find(candidate_ref);
    if (conf_it == bootstrap_confirmations_.end() || cit == candidates_.end() ||
        cit->second.parts.size() != 1 ||
        cit->second.parts.front().category != "policy_change" ||
        !cit->second.parts.front().proposed_policy_definition.has_value()) {
        res.outcome = AdoptionOutcomeKind::REJECTED_CONSTRAINT;
        res.world_revision = world_revision_;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "decide",
            "Missing or unverifiable author confirmation record for initial policy candidate P0",
            {confirmation_ref, candidate_ref});
        return res;
    }

    const auto& conf = conf_it->second;
    const auto& p0 = *cit->second.parts.front().proposed_policy_definition;
    if (!cit->second.pending || cit->second.adopted || !cit->second.validation_passed ||
        conf.candidate_revision!=cit->second.revision || !(conf.policy_ref==p0.policy_ref) ||
        !p0.categories.contains("policy_change") || !(conf.candidate_ref == candidate_ref) ||
        conf.confirmed_content_id != p0.policy_ref.content_id ||
        conf.permission_fact.outcome != core::AuthorizationOutcome::ALLOWED) {
        res.outcome = AdoptionOutcomeKind::REJECTED_CONSTRAINT;
        res.world_revision = world_revision_;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RULE_REJECTED,
            "decide",
            "Confirmation record does not match exact candidate P0 or valid author permission",
            {confirmation_ref, candidate_ref});
        return res;
    }

    if (!expected_uninitialized || bootstrap_state_.policy_change_initialized) {
        res.outcome = AdoptionOutcomeKind::REJECTED_STALE_REVISION;
        res.world_revision = world_revision_;
        res.applied_target_policies = bootstrap_state_.bootstrap_policy_ref
            ? std::vector<core::CommonVersionRef>{*bootstrap_state_.bootstrap_policy_ref}
            : std::vector<core::CommonVersionRef>{};
        res.decision_ref = bootstrap_state_.bootstrap_decision_ref;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_REVISION_CONFLICT,
            "decide",
            "policy_change category is already initialized",
            {candidate_ref});
        return res;
    }

    const core::CommonResourceRef boot_decision{
        authority_, "bootstrap_adoption", "bootadopt-" + std::to_string(order_seq_ + 1)};
    InsertOrReplacePolicyLocked(p0);
    bootstrap_state_.policy_change_initialized = true;
    bootstrap_state_.bootstrap_policy_ref = p0.policy_ref;
    bootstrap_state_.bootstrap_decision_ref = boot_decision;
    ++world_revision_;
    cit->second.pending = false;
    cit->second.adopted = true;
    AppendOrderLocked("FIRST_POLICY_INITIALIZED", boot_decision, p0.policy_ref.version);

    res.outcome = AdoptionOutcomeKind::ADOPTED;
    res.adoption_stage = core::AdoptionStage::APPLIED;
    res.decision_ref = boot_decision;
    res.world_revision = world_revision_;
    res.applied_target_policies.push_back(p0.policy_ref);
    res.applied_modes.push_back(AdoptionMode::MANUAL_CONFIRM);
    candidate_adoptions_.insert_or_assign(candidate_ref, res);
    bootstrap_bkey_index_.insert_or_assign(request_key, res);
    (void)PersistLocked();
    return res;
}

bool AdoptionPolicyService::SaveToDirectory(const std::string& dir) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return SaveLocked(dir);
}

bool AdoptionPolicyService::LoadFromDirectory(const std::string& dir) {
    if (!core::IsValidPathString(dir)) return false;
    const std::string path = (::worldloom::core::PlatformPath(dir) / "adoption_policies.json").string();
    core::Value doc;
    if (!core::op_detail::ReadJsonFile(path, doc)) return false;
    return FromValue(doc, *this, dir);
}

std::vector<PolicyOrderEntry> AdoptionPolicyService::OrderLog() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return order_log_;
}

core::AdoptionStage AdoptionPolicyService::AdoptionStageForCandidateLocked(
        const core::CommonResourceRef& candidate_ref
    ) const {
    const auto it = candidate_adoptions_.find(candidate_ref);
    if (it == candidate_adoptions_.end()) return core::AdoptionStage::NOT_DECIDED;
    return it->second.adoption_stage;
}

void AdoptionPolicyService::InsertOrReplacePolicyLocked(ScopedPolicyDefinition p) {
    for (auto& existing : policies_) {
        if (existing.policy_ref.resource == p.policy_ref.resource &&
            existing.scope_id == p.scope_id) {
            existing = std::move(p);
            return;
        }
    }
    policies_.push_back(std::move(p));
}

bool AdoptionPolicyService::ScopeWithinLocked(std::string_view child, std::string_view ancestor) const {
    if (child == ancestor) return true;
    std::string cur(child);
    std::set<std::string> visited;
    while (visited.insert(cur).second) {
        const auto it = scope_parents_.find(cur);
        if (it == scope_parents_.end()) {
            if (!cur.starts_with("instance:")) return false;
            const auto separator=cur.rfind('@');
            if (separator==cur.npos || separator<=9) return false;
            cur="world:"+cur.substr(9,separator-9);
            if (cur==ancestor) return true;
            continue;
        }
        if (it->second == ancestor) return true;
        cur = it->second;
    }
    return false;
}

const ScopedPolicyDefinition* AdoptionPolicyService::FindPolicyByRefInPool(
        const std::vector<ScopedPolicyDefinition>& pool,
        const core::CommonVersionRef& ref
    ) const noexcept {
    for (const auto& p : pool) {
        if (p.policy_ref == ref) return &p;
    }
    return nullptr;
}

ResolvedCategoryPolicy AdoptionPolicyService::ResolveCategoryPolicyInPoolLocked(
        const std::vector<ScopedPolicyDefinition>& pool,
        std::string_view category,
        std::string_view target_scope_id
    ) const {
    ResolvedCategoryPolicy out;
    out.affected_scope = std::string(target_scope_id);

    std::vector<const ScopedPolicyDefinition*> active_covering;
    for (const auto& p : pool) {
        if (!p.active) continue;
        if (!p.categories.contains(std::string(category))) {
            std::set<core::CommonVersionRef> visited;
            const ScopedPolicyDefinition* cursor=&p;
            while (cursor && !cursor->categories.contains(std::string(category)) && cursor->inherits_from &&
                   visited.insert(cursor->policy_ref).second) cursor=FindPolicyByRefInPool(pool,*cursor->inherits_from);
            if (!cursor || !cursor->categories.contains(std::string(category))) continue;
        }
        if (ScopeWithinLocked(target_scope_id, p.scope_id)) {
            active_covering.push_back(&p);
        }
    }

    // Check for inheritance cycles anywhere reachable from covering policies.
    for (const auto* leaf : active_covering) {
        std::vector<std::string> chain{leaf->policy_ref.resource.id};
        std::set<core::CommonVersionRef> visited{leaf->policy_ref};
        const ScopedPolicyDefinition* cur = leaf;
        while (cur->inherits_from.has_value()) {
            const auto* parent = FindPolicyByRefInPool(pool, *cur->inherits_from);
            if (!parent || !parent->active || !ScopeWithinLocked(cur->scope_id,parent->scope_id)) {
                out.status=PolicyResolutionStatus::PENDING_POLICY_CONFLICT;
                out.missing_configuration="引用的上级策略版本已失效或不属于当前范围";
                out.cycle_or_conflict_path=chain;
                return out;
            }
            chain.push_back(parent->policy_ref.resource.id);
            if (!visited.insert(parent->policy_ref).second) {
                out.status = PolicyResolutionStatus::POLICY_CYCLE_DETECTED;
                out.cycle_or_conflict_path = std::move(chain);
                out.affected_scope = cur->scope_id;
                return out;
            }
            cur = parent;
        }
    }

    if (active_covering.empty()) {
        out.status = PolicyResolutionStatus::MISSING_CATEGORY_POLICY;
        out.missing_configuration = std::string(category);
        return out;
    }

    const auto nearest=std::find_if(active_covering.begin(),active_covering.end(),[&](const ScopedPolicyDefinition* item){
        return std::all_of(active_covering.begin(),active_covering.end(),[&](const ScopedPolicyDefinition* other) {
            return ScopeWithinLocked(item->scope_id,other->scope_id);
        });
    });
    const auto* closest=nearest==active_covering.end() ? active_covering.front() : *nearest;
    // Check for multiple covering policies that lack explicit inheritance/override linkage.
    if (active_covering.size() > 1) {
        // Find the most specific scope policy and verify every broader covering policy is in its explicit inheritance chain.
        const ScopedPolicyDefinition* most_specific = nullptr;
        for (const auto* p : active_covering) {
            if (p->scope_id == target_scope_id) {
                if (most_specific != nullptr) {
                    // Two sibling policies on the exact same scope without explicit composition -> conflict.
                    out.status = PolicyResolutionStatus::PENDING_POLICY_CONFLICT;
                    out.cycle_or_conflict_path = {
                        most_specific->policy_ref.resource.id, p->policy_ref.resource.id};
                    out.missing_configuration = "explicit inheritance or override relation";
                    return out;
                }
                most_specific = p;
            }
        }
        if (most_specific == nullptr) most_specific = closest;

        std::set<core::CommonVersionRef> chain_refs{most_specific->policy_ref};
        const ScopedPolicyDefinition* cur = most_specific;
        while (cur->inherits_from.has_value()) {
            chain_refs.insert(*cur->inherits_from);
            const auto* parent = FindPolicyByRefInPool(pool, *cur->inherits_from);
            if (!parent) break;
            cur = parent;
        }
        for (const auto* p : active_covering) {
            if (!chain_refs.contains(p->policy_ref)) {
                out.status = PolicyResolutionStatus::PENDING_POLICY_CONFLICT;
                out.cycle_or_conflict_path = {
                    p->policy_ref.resource.id, most_specific->policy_ref.resource.id};
                out.missing_configuration =
                    "explicit inheritance, override, and composition declaration";
                return out;
            }
        }
    }

    // Build ordered root-to-leaf inheritance chain from most_specific.
    const ScopedPolicyDefinition* leaf = nullptr;
    for (const auto* p : active_covering) {
        if (p->scope_id == target_scope_id) { leaf = p; break; }
    }
    if (!leaf) leaf = closest;

    std::vector<const ScopedPolicyDefinition*> root_to_leaf;
    for (const ScopedPolicyDefinition* cur = leaf; cur != nullptr;) {
        root_to_leaf.push_back(cur);
        cur = cur->inherits_from ? FindPolicyByRefInPool(pool, *cur->inherits_from) : nullptr;
    }
    std::reverse(root_to_leaf.begin(), root_to_leaf.end());

    CategoryPolicyRule merged;
    merged.category = std::string(category);
    bool initialized = false;
    std::uint64_t effective_budget = 0;

    for (const auto* node : root_to_leaf) {
        out.matched_sources.push_back(node->policy_ref);
        const auto cat_it = node->categories.find(std::string(category));
        if (cat_it == node->categories.end()) continue;
        const auto& r = cat_it->second;
        if (!initialized) {
            merged = r;
            effective_budget = r.single_budget_limit.value_or(0);
            initialized = true;
        } else {
            for (const auto& f : node->inherited_fields) out.inherited_fields_trace.push_back(f);
            for (const auto& f : node->overridden_fields) out.overridden_fields_trace.push_back(f);
            if (std::find(node->overridden_fields.begin(), node->overridden_fields.end(), "adoption_mode") !=
                node->overridden_fields.end() && r.adoption_mode.has_value()) {
                merged.adoption_mode = r.adoption_mode;
            }
            if (node->budget_composition == BudgetCompositionRule::MIN_WITH_PARENT &&
                r.single_budget_limit.has_value()) {
                effective_budget = (effective_budget == 0)
                    ? *r.single_budget_limit
                    : std::min(effective_budget, *r.single_budget_limit);
                merged.single_budget_limit = effective_budget;
                out.composition_methods_trace.insert_or_assign("budget", "min");
            } else if (node->budget_composition == BudgetCompositionRule::OVERRIDE_EXACT &&
                       r.single_budget_limit.has_value()) {
                effective_budget = *r.single_budget_limit;
                merged.single_budget_limit = effective_budget;
                out.composition_methods_trace.insert_or_assign("budget", "override");
            }
            if (std::find(node->inherited_fields.begin(), node->inherited_fields.end(), "content_constraints") ==
                node->inherited_fields.end() && !r.content_constraints.empty()) {
                merged.content_constraints = r.content_constraints;
            }
            merged.allow_model_proposal=merged.allow_model_proposal && r.allow_model_proposal;
            merged.allow_review_revocation_before_decision=merged.allow_review_revocation_before_decision &&
                r.allow_review_revocation_before_decision;
            if (r.reviewer_qualification==ReviewerQualificationRule::REQUIRE_CURRENT_ROLE_UNTIL_ADOPTION)
                merged.reviewer_qualification=r.reviewer_qualification;
            const auto constrain=[](auto& base,const auto& local) {
                if (local && (!base || *local<*base)) base=local;
            };
            constrain(merged.max_allowed_budget,r.max_allowed_budget);
            constrain(merged.auto_adopt_max_budget,r.auto_adopt_max_budget);
            if (r.required_approvals > merged.required_approvals) {
                merged.required_approvals = r.required_approvals;
            }
        }
    }

    if (!initialized || !merged.adoption_mode.has_value()) {
        out.status = PolicyResolutionStatus::MISSING_CATEGORY_POLICY;
        out.missing_configuration = std::string(category);
        return out;
    }
    out.status = PolicyResolutionStatus::RESOLVED;
    out.effective_mode = *merged.adoption_mode;
    out.effective_budget = effective_budget;
    out.effective_constraints = merged.content_constraints;
    out.effective_rule = std::move(merged);
    return out;
}

AdoptionAttemptResult AdoptionPolicyService::FinishDecidedAdoptionLocked(
        AdoptionCandidateRecord& cand,
        const core::CommonPrincipalRef& executor,
        const core::CommonScope& scope,
        core::AuthorizationService& auth,
        std::string_view now_timestamp
    ) {
    AdoptionAttemptResult out = candidate_adoptions_.at(cand.candidate_ref);
    const auto exec_auth = auth.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            cand.candidate_ref,
            executor,
            "policy:adopt",
            {cand.candidate_ref},
            scope,
            "finish_decided_adoption",
            cand.candidate_ref.id,
            core::AuthorizationPhase::RECOVER},
        now_timestamp);
    if (exec_auth.outcome != core::AuthorizationOutcome::ALLOWED) {
        out.outcome = AdoptionOutcomeKind::REJECTED_AUTH;
        out.error = exec_auth.error;
        return out;
    }

    ++world_revision_;
    for (const auto& part : cand.parts) {
        for (const auto& dk : part.dependency_keys) {
            world_state_.insert_or_assign(dk, part.proposed_value);
        }
        if (part.proposed_policy_definition.has_value()) {
            InsertOrReplacePolicyLocked(*part.proposed_policy_definition);
            out.applied_target_policies.push_back(part.proposed_policy_definition->policy_ref);
        }
    }
    cand.pending = false;
    cand.adopted = true;
    AppendOrderLocked("ADOPTION_APPLIED", cand.candidate_ref,
                      core::FormatRevisionU64(world_revision_));

    out.outcome = AdoptionOutcomeKind::ADOPTED;
    out.adoption_stage = core::AdoptionStage::APPLIED;
    out.world_revision = world_revision_;
    out.error.reset();
    candidate_adoptions_.insert_or_assign(cand.candidate_ref, out);
    (void)PersistLocked();
    return out;
}

std::uint64_t AdoptionPolicyService::AppendOrderLocked(
        std::string kind,
        core::CommonResourceRef subject,
        std::string detail
    ) {
    ++order_seq_;
    order_log_.push_back(PolicyOrderEntry{
        order_seq_, std::move(kind), std::move(subject), std::move(detail)});
    return order_seq_;
}

core::Value AdoptionPolicyService::ToValueLocked() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "authority", core::Value{authority_});
    core::common_detail::PutField(e, "world_revision", core::Value{core::FormatRevisionU64(world_revision_)});
    core::common_detail::PutField(e, "order_seq", core::Value{core::FormatRevisionU64(order_seq_)});
    core::common_detail::PutField(e, "bootstrap_state", bootstrap_state_.ToValue());
    core::common_detail::PutField(e, "policies", core::common_detail::ToValueArray(policies_));

    core::Value::Array sp_arr;
    for (const auto& [child, parent] : scope_parents_) {
        core::Value::Object sp;
        core::common_detail::PutField(sp, "scope", core::Value{child});
        core::common_detail::PutField(sp, "parent", core::Value{parent});
        sp_arr.push_back(core::common_detail::MakeObject(std::move(sp)));
    }
    core::common_detail::PutField(e, "scope_parents", core::Value{std::move(sp_arr)});

    core::Value::Array ws_arr;
    for (const auto& [k, v] : world_state_) {
        core::Value::Object ws;
        core::common_detail::PutField(ws, "key", core::Value{k});
        core::common_detail::PutField(ws, "value", v);
        ws_arr.push_back(core::common_detail::MakeObject(std::move(ws)));
    }
    core::common_detail::PutField(e, "world_state", core::Value{std::move(ws_arr)});

    std::vector<AdoptionCandidateRecord> cand_vec;
    for (const auto& [k, v] : candidates_) { (void)k; cand_vec.push_back(v); }
    core::common_detail::PutField(e, "candidates", core::common_detail::ToValueArray(cand_vec));

    std::vector<ReviewDecisionRecord> rev_vec;
    for (const auto& [k, v] : reviews_) { (void)k; rev_vec.push_back(v); }
    core::common_detail::PutField(e, "reviews", core::common_detail::ToValueArray(rev_vec));

    std::vector<BootstrapConfirmationRecord> bc_vec;
    for (const auto& [k, v] : bootstrap_confirmations_) { (void)k; bc_vec.push_back(v); }
    core::common_detail::PutField(e, "bootstrap_confirmations", core::common_detail::ToValueArray(bc_vec));

    core::common_detail::PutField(e, "order_log", core::common_detail::ToValueArray(order_log_));

    core::Value::Array ca_arr;
    for (const auto& [cref, ares] : candidate_adoptions_) {
        core::Value::Object o;
        core::common_detail::PutField(o, "candidate_ref", cref.ToValue());
        core::common_detail::PutField(o, "result", ares.ToValue());
        ca_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }
    core::common_detail::PutField(e, "candidate_adoptions", core::Value{std::move(ca_arr)});
    core::Value::Array rbk_arr;
    for (const auto& [k, dref] : review_bkey_index_) {
        core::Value::Object o;
        core::common_detail::PutField(o, "subject", core::Value{k.first});
        core::common_detail::PutField(o, "business_key", core::Value{k.second});
        core::common_detail::PutField(o, "decision_ref", dref.ToValue());
        rbk_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }
    core::common_detail::PutField(e, "review_bkeys", core::Value{std::move(rbk_arr)});

    core::Value::Array abk_arr;
    for (const auto& [bk, ares] : adopt_bkey_index_) {
        core::Value::Object o;
        core::common_detail::PutField(o, "business_key", core::Value{bk});
        core::common_detail::PutField(o, "result", ares.ToValue());
        abk_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }
    core::common_detail::PutField(e, "adopt_bkeys", core::Value{std::move(abk_arr)});

    core::Value::Array bbk_arr;
    for (const auto& [bk, ares] : bootstrap_bkey_index_) {
        core::Value::Object o;
        core::common_detail::PutField(o, "business_key", core::Value{bk});
        core::common_detail::PutField(o, "result", ares.ToValue());
        bbk_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }
    core::common_detail::PutField(e, "bootstrap_bkeys", core::Value{std::move(bbk_arr)});

    core::Value::Array revbk_arr;
    for (const auto& [bk, dref] : revoke_bkey_index_) {
        core::Value::Object o;
        core::common_detail::PutField(o, "business_key", core::Value{bk});
        core::common_detail::PutField(o, "decision_ref", dref.ToValue());
        revbk_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }
    core::common_detail::PutField(e, "revoke_bkeys", core::Value{std::move(revbk_arr)});
    return core::common_detail::MakeObject(std::move(e));
}

bool AdoptionPolicyService::FromValue(
        const core::Value& v,
        AdoptionPolicyService& out,
        std::string new_dir) {
    AdoptionPolicyService svc;
    svc.directory_ = std::move(new_dir);
    std::vector<AdoptionCandidateRecord> cand_vec;
    std::vector<ReviewDecisionRecord> rev_vec;
    std::vector<BootstrapConfirmationRecord> bc_vec;
    const core::Value* sp_val = core::Member(v, "scope_parents");
    const core::Value* ws_val = core::Member(v, "world_state");
    const core::Value* ca_val = core::Member(v, "candidate_adoptions");
    const core::Value* rbk_val = core::Member(v, "review_bkeys");
    const core::Value* abk_val = core::Member(v, "adopt_bkeys");
    const core::Value* bbk_val = core::Member(v, "bootstrap_bkeys");
    const core::Value* revbk_val = core::Member(v, "revoke_bkeys");
    const auto* sp_arr = sp_val ? std::get_if<core::Value::Array>(&sp_val->data) : nullptr;
    const auto* ws_arr = ws_val ? std::get_if<core::Value::Array>(&ws_val->data) : nullptr;
    const auto* ca_arr = ca_val ? std::get_if<core::Value::Array>(&ca_val->data) : nullptr;
    const auto* rbk_arr = rbk_val ? std::get_if<core::Value::Array>(&rbk_val->data) : nullptr;
    const auto* abk_arr = abk_val ? std::get_if<core::Value::Array>(&abk_val->data) : nullptr;
    const auto* bbk_arr = bbk_val ? std::get_if<core::Value::Array>(&bbk_val->data) : nullptr;
    const auto* revbk_arr = revbk_val ? std::get_if<core::Value::Array>(&revbk_val->data) : nullptr;

    if (!core::common_detail::ReadString(v, "authority", svc.authority_) ||
        !core::op_detail::ReadU64String(v, "world_revision", svc.world_revision_) ||
        !core::op_detail::ReadU64String(v, "order_seq", svc.order_seq_) ||
        !core::common_detail::ReadStruct(v, "bootstrap_state", svc.bootstrap_state_) ||
        !core::common_detail::ReadArray(v, "policies", svc.policies_) ||
        sp_arr == nullptr || ws_arr == nullptr || ca_arr == nullptr ||
        rbk_arr == nullptr || abk_arr == nullptr || bbk_arr == nullptr || revbk_arr == nullptr ||
        !core::common_detail::ReadArray(v, "candidates", cand_vec) ||
        !core::common_detail::ReadArray(v, "reviews", rev_vec) ||
        !core::common_detail::ReadArray(v, "bootstrap_confirmations", bc_vec) ||
        !core::common_detail::ReadArray(v, "order_log", svc.order_log_)) {
        return false;
    }
    for (const auto& item : *sp_arr) {
        std::string sc, par;
        if (!core::common_detail::ReadString(item, "scope", sc) ||
            !core::common_detail::ReadString(item, "parent", par)) return false;
        svc.scope_parents_.emplace(std::move(sc), std::move(par));
    }
    for (const auto& item : *ws_arr) {
        std::string k;
        const core::Value* wv = core::Member(item, "value");
        if (!core::common_detail::ReadString(item, "key", k) || wv == nullptr) return false;
        svc.world_state_.emplace(std::move(k), *wv);
    }
    for (auto& c : cand_vec) svc.candidates_.emplace(c.candidate_ref, std::move(c));
    for (auto& r : rev_vec) svc.reviews_.emplace(r.decision_ref, std::move(r));
    for (auto& b : bc_vec) svc.bootstrap_confirmations_.emplace(b.confirmation_ref, std::move(b));
    for (const auto& item : *ca_arr) {
        core::CommonResourceRef cref;
        AdoptionAttemptResult ares;
        if (!core::common_detail::ReadStruct(item, "candidate_ref", cref) ||
            !core::common_detail::ReadStruct(item, "result", ares)) return false;
        svc.candidate_adoptions_.emplace(std::move(cref), std::move(ares));
    }
    for (const auto& item : *rbk_arr) {
        std::string subj, bk;
        core::CommonResourceRef dref;
        if (!core::common_detail::ReadString(item, "subject", subj) ||
            !core::common_detail::ReadString(item, "business_key", bk) ||
            !core::common_detail::ReadStruct(item, "decision_ref", dref)) return false;
        svc.review_bkey_index_.emplace(std::make_pair(std::move(subj), std::move(bk)), std::move(dref));
    }
    for (const auto& item : *abk_arr) {
        std::string bk;
        AdoptionAttemptResult ares;
        if (!core::common_detail::ReadString(item, "business_key", bk) ||
            !core::common_detail::ReadStruct(item, "result", ares)) return false;
        svc.adopt_bkey_index_.emplace(std::move(bk), std::move(ares));
    }
    for (const auto& item : *bbk_arr) {
        std::string bk;
        AdoptionAttemptResult ares;
        if (!core::common_detail::ReadString(item, "business_key", bk) ||
            !core::common_detail::ReadStruct(item, "result", ares)) return false;
        svc.bootstrap_bkey_index_.emplace(std::move(bk), std::move(ares));
    }
    for (const auto& item : *revbk_arr) {
        std::string bk;
        core::CommonResourceRef dref;
        if (!core::common_detail::ReadString(item, "business_key", bk) ||
            !core::common_detail::ReadStruct(item, "decision_ref", dref)) return false;
        svc.revoke_bkey_index_.emplace(std::move(bk), std::move(dref));
    }

    out.TakeLoadedState(std::move(svc));
    return true;
}

void AdoptionPolicyService::TakeLoadedState(AdoptionPolicyService&& svc) {
    if (this == &svc) return;
    std::scoped_lock lock(mutex_, svc.mutex_);
    authority_ = std::move(svc.authority_);
    directory_ = std::move(svc.directory_);
    world_revision_ = svc.world_revision_;
    order_seq_ = svc.order_seq_;
    bootstrap_state_ = std::move(svc.bootstrap_state_);
    policies_ = std::move(svc.policies_);
    scope_parents_ = std::move(svc.scope_parents_);
    world_state_ = std::move(svc.world_state_);
    candidates_ = std::move(svc.candidates_);
    reviews_ = std::move(svc.reviews_);
    bootstrap_confirmations_ = std::move(svc.bootstrap_confirmations_);
    order_log_ = std::move(svc.order_log_);
    candidate_adoptions_ = std::move(svc.candidate_adoptions_);
    review_bkey_index_ = std::move(svc.review_bkey_index_);
    revoke_bkey_index_ = std::move(svc.revoke_bkey_index_);
    adopt_bkey_index_ = std::move(svc.adopt_bkey_index_);
    bootstrap_bkey_index_ = std::move(svc.bootstrap_bkey_index_);
}

bool AdoptionPolicyService::SaveLocked(const std::string& dir) const {
    if (!core::IsValidPathString(dir)) return false;
    const std::string path = (::worldloom::core::PlatformPath(dir) / "adoption_policies.json").string();
    return core::op_detail::WriteJsonFileAtomically(path, ToValueLocked());
}

bool AdoptionPolicyService::PersistLocked() const {
    if (directory_.empty()) return true;
    return SaveLocked(directory_);
}

core::Value AdoptionPolicyService::InspectPolicyState() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ToValueLocked();
}

} // namespace worldloom::package
