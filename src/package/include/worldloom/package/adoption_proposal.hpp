#pragma once

#include <worldloom/package/adoption_policy_service.hpp>
#include <worldloom/core/sha256.hpp>

#include <charconv>
#include <chrono>
#include <limits>

namespace worldloom::package::adoption {

inline std::string Scope(const core::CommonScope& scope) {
    if (scope.instance) return "instance:"+scope.instance->id;
    if (scope.world) return "world:"+scope.world->id;
    return scope.project.id;
}

inline bool Deadline(std::string_view value,std::string_view now) {
    if (value.size()!=20 || value.back()!='Z' || value[4]!='-' || value[7]!='-' ||
        value[10]!='T' || value[13]!=':' || value[16]!=':' || value<=now) return false;
    const auto part=[&](std::size_t start,std::size_t length) {
        unsigned result{};
        const auto* const first=value.data()+start;
        const auto* const end=first+length;
        const auto read=std::from_chars(first,end,result);
        return read.ec==std::errc{} && read.ptr==end ? result : 10000u;
    };
    const auto year=part(0,4),month=part(5,2),day=part(8,2);
    if (!year || year>9999 || !month || month>12 || !day || day>31 ||
        part(11,2)>23 || part(14,2)>59 || part(17,2)>59) return false;
    return std::chrono::year_month_day{std::chrono::year{static_cast<int>(year)},
        std::chrono::month{month},std::chrono::day{day}}.ok();
}

inline bool Belongs(const AdoptionCandidateRecord& candidate,const std::string& scope) {
    return !candidate.parts.empty() && std::all_of(candidate.parts.begin(),candidate.parts.end(),
        [&](const auto& part){return part.target_scope_id==scope;});
}

inline bool Proposal(const core::Value& input,const core::CommonScope& target,
                     const std::string& authority,AdoptionPolicyService& policies,
                     AdoptionCandidateRecord& candidate,std::string& error,const auto& read_number) {
    const auto fail=[&](std::string message){error=std::move(message);return false;};
    const auto scope=Scope(target);
    std::string category,mode;
    if (!core::common_detail::ReadString(input,"category",category) ||
        (category!="policy_change" && category!="creator_proposal" && category!="model_result" &&
         category!="objective_title" && category!="objective_standard"))
        return fail("策略类别支持 policy_change、creator_proposal、model_result、objective_title 与 objective_standard");
    if (!core::common_detail::ReadString(input,"mode",mode) || (mode!="manual_confirm" && mode!="auto_adopt"))
        return fail("请指定 manual_confirm 或 auto_adopt");
    const auto revision=policies.WorldRevision();
    core::u64 expected{};
    if (!read_number(input,"expected_policy_revision",expected) || revision!=expected ||
        revision==(std::numeric_limits<core::u64>::max)()) return fail("策略已更新，请重新读取策略修订");
    if (!policies.BootstrapState().policy_change_initialized && (target.instance || target.world || category!="policy_change"))
        return fail("请先由作者在项目中初始化策略变更规则");
    ScopedPolicyDefinition next;
    auto& rule=next.categories[category];
    rule.category=category;
    rule.adoption_mode=mode=="auto_adopt" ? AdoptionMode::AUTO_ADOPT : AdoptionMode::MANUAL_CONFIRM;
    core::u64 count=1;
    if (core::Member(input,"required_approvals") && (!read_number(input,"required_approvals",count) ||
        count==0 || count>1024)) return fail("审批人数应在 1 到 1024 之间");
    rule.required_approvals=static_cast<core::u32>(count);
    const auto read_flag=[&](const char* name,bool& flag) {
        return !core::Member(input,name) || core::common_detail::ReadBool(input,name,flag);
    };
    bool current=true;
    if (!read_flag("allow_model_proposal",rule.allow_model_proposal) ||
        !read_flag("allow_revocation",rule.allow_review_revocation_before_decision) ||
        !read_flag("require_current_role",current)) return fail("授权条件需要布尔值");
    rule.reviewer_qualification=current ? ReviewerQualificationRule::REQUIRE_CURRENT_ROLE_UNTIL_ADOPTION :
        ReviewerQualificationRule::VALID_AT_DECISION_WITHIN_TTL;
    const auto limit=[&](const char* key,std::optional<core::u64>& amount) {
        if (!core::Member(input,key)) return true;
        return read_number(input,key,amount.emplace()) && *amount;
    };
    if (!limit("single_budget_limit",rule.single_budget_limit) || !limit("max_allowed_budget",rule.max_allowed_budget) ||
        !limit("auto_adopt_max_budget",rule.auto_adopt_max_budget)) return fail("预算上限需要正整数");
    if (rule.single_budget_limit && rule.auto_adopt_max_budget &&
        *rule.auto_adopt_max_budget>*rule.single_budget_limit) return fail("自动采用上限不能超过单次预算");
    const auto prior=policies.ActivePolicy(scope,category);
    next.scope_id=scope;
    if (prior) {
        next.policy_ref.resource=prior->policy_ref.resource;
        if (prior->categories.size()>1) for (const auto& [name,other]:prior->categories)
            if (name!=category) next.categories.emplace(name,other);
    } else {
        next.policy_ref.resource={authority,"policy",category+"-"+core::Sha256::HashPrefixedHex(scope).substr(7)};
    }
    if (core::Member(input,"inherits_from")) {
        if (!core::common_detail::ReadStruct(input,"inherits_from",next.inherits_from.emplace()) ||
            next.inherits_from->resource.authority!=authority || next.inherits_from->resource.kind!="policy" ||
            next.inherits_from->resource==next.policy_ref.resource) return fail("需要上级策略的完整版本");
        next.inherited_fields={"content_constraints","required_approvals","allow_model_proposal"};
        next.overridden_fields={"adoption_mode"};
        next.budget_composition=BudgetCompositionRule::MIN_WITH_PARENT;
    }
    next.policy_ref.version=core::FormatRevisionU64(revision+1);
    const auto unsigned_definition=next.ToValue();
    if (core::CanonicalJsonSha256Hex(unsigned_definition,next.policy_ref.content_id)!=core::JsonError::NONE)
        return fail("无法生成策略内容标识");
    const auto projected=policies.PreviewPolicy(next,category);
    if (projected.status!=PolicyResolutionStatus::RESOLVED)
        return fail("策略范围冲突，请指定可继承的准确版本。"+projected.missing_configuration);
    if (revision!=policies.WorldRevision()) return fail("策略在编辑期间已改变");
    auto& part=candidate.parts.emplace_back();
    part.part_id=category;
    part.target_scope_id=scope;
    part.category="policy_change";
    if (prior) part.source_baseline_value=prior->ToValue();
    part.proposed_value=next.ToValue();
    part.proposed_policy_budget_limit=rule.single_budget_limit;
    part.proposed_policy_definition=next;
    part.RecomputeDiffDigest();
    candidate.validation_passed=true;
    candidate.validation_evidence_id=next.policy_ref.content_id;
    return true;
}

inline core::CommonResourceRef Candidate(const core::CommonScope& scope,std::string_view category,
                                          const std::string& identity) {
    return {scope.project.authority,"adoption_candidate",
        std::string(category)+"-"+core::Sha256::HashPrefixedHex(identity).substr(7)};
}

inline bool Track(AdoptionPolicyService& policies,const core::CommonScope& scope,const std::string& category,
                  const std::string& identity,const core::Value& baseline,const core::Value& proposal,
                  core::u64 budget,std::string& error) {
    const auto where=Scope(scope);
    const auto policy=policies.ResolveEffectivePolicy(category,where);
    if (policy.status==PolicyResolutionStatus::MISSING_CATEGORY_POLICY) return true;
    if (policy.status!=PolicyResolutionStatus::RESOLVED || !policy.effective_rule.allow_model_proposal) {
        error="当前采用策略不允许在此范围接收该类别的候选";
        return false;
    }
    if (policy.effective_budget && budget>policy.effective_budget) {
        error="提议的实际用量超过本类别的单次上限";
        return false;
    }
    AdoptionCandidateRecord record;
    record.candidate_ref=Candidate(scope,category,identity);
    record.validation_passed=true;
    record.validation_evidence_id=identity;
    auto& part=record.parts.emplace_back();
    part.category=category;
    part.target_scope_id=where;
    part.part_id=category;
    part.proposed_by_model=true;
    part.source_baseline_value=baseline;
    part.proposed_value=proposal;
    part.required_compute_budget=budget;
    part.RecomputeDiffDigest();
    if (const auto prior=policies.GetCandidate(record.candidate_ref)) {
        if ((prior->pending || prior->adopted) && prior->parts==record.parts) return true;
        error="候选已经撤回或内容与原始版本不同";
        return false;
    }
    core::CommonServiceError issue;
    if (policies.SubmitOrEditCandidate(record,&issue)) return true;
    error=issue.reason;
    return false;
}

inline bool Permit(AdoptionPolicyService& policies,core::AuthorizationService& auth,
                   const core::CommonPrincipalRef& actor,const core::CommonScope& scope,
                   const std::string& category,const std::string& identity,std::string_view now,
                   std::string& error) {
    const auto ref=Candidate(scope,category,identity);
    const auto candidate=policies.GetCandidate(ref);
    if (!candidate) {
        if (policies.ResolveEffectivePolicy(category,Scope(scope)).status==PolicyResolutionStatus::MISSING_CATEGORY_POLICY)
            return true;
        error="采用策略已改变，请按当前范围重新提交候选";
        return false;
    }
    if (!Belongs(*candidate,Scope(scope)) || candidate->validation_evidence_id!=identity) {
        error="候选与当前来源不一致";
        return false;
    }
    if (candidate->adopted) return true;
    if (!auth.HasActiveGrant(actor,"policy:adopt",scope,now)) {
        error="等待采用执行方处理候选 "+ref.id;
        return false;
    }
    const auto outcome=policies.DecideAndAdoptCandidate(ref,policies.WorldRevision(),actor,scope,auth,
        "accept-"+ref.id,false,now,candidate->revision);
    if (outcome.Adopted()) return true;
    error=outcome.remaining_approvals_needed ?
        "仍需 "+std::to_string(outcome.remaining_approvals_needed)+" 份独立审核决定" :
        outcome.error?outcome.error->reason:"采用条件未满足";
    return false;
}

inline bool Retire(AdoptionPolicyService& policies,const core::CommonScope& scope,
                   const std::string& category,const std::string& identity) {
    const auto candidate=policies.GetCandidate(Candidate(scope,category,identity));
    return !candidate || candidate->adopted || !candidate->pending ||
        policies.WithdrawCandidate(candidate->candidate_ref,candidate->revision);
}

} // namespace worldloom::package::adoption
