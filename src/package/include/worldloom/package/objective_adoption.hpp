#pragma once

#include <worldloom/package/adoption_proposal.hpp>
#include <worldloom/package/objective.hpp>
#include <set>

namespace worldloom::package::adoption {

class ObjectiveRevision {
    using Value=core::Value;
    using Object=Value::Object;
    using Array=Value::Array;
public:
    static bool Category(std::string_view category) {
        return category=="objective_title" || category=="objective_standard";
    }

    static std::string Key(const core::CommonScope& scope,std::string_view name) {
        std::string digest;
        if (name.empty() || !core::ComputeValueContentId(Value(Array{scope.ToValue(),Value(std::string(name))}),digest)) return {};
        return "objective/"+digest;
    }

    static std::optional<Value> Current(AdoptionPolicyService& service,const core::CommonScope& scope,
                                        std::string_view name) {
        const auto key=Key(scope,name);
        return key.empty()?std::nullopt:service.GetWorldStateValue(key);
    }

    static std::optional<core::CommonVersionRef> Reference(const std::optional<Value>& active) {
        core::CommonVersionRef ref;
        if (!active || !core::common_detail::ReadStruct(*active,"objective",ref)) return {};
        return ref;
    }

    static bool Build(const WorldObjective& proposed,const std::optional<Value>& previous,
                      const core::CommonPrincipalRef& actor,bool model,const core::CommonResourceRef& operation,
                      AdoptionCandidateRecord& candidate,std::string& error) {
        const auto& scope=proposed.scope;
        const auto& ref=proposed.reference;
        const auto key=Key(scope,ref.resource.id);
        if (key.empty()) {error="目标名称无效";return false;}
        const auto criteria=proposed.Definition();
        const auto changed=[&](const char* field,const Value& value){
            if (!previous) return true;
            const auto* old=core::Member(*previous,field);
            return !old || *old!=value;
        };
        const bool label=changed("title",Value(proposed.title));
        const bool standard=changed("criteria",criteria);
        if (!label && !standard) {error="当前目标与选择的版本具有相同的名称和判据";return false;}
        std::string identity;
        if (!core::ComputeValueContentId(Value(Array{operation.ToValue(),ref.ToValue(),previous.value_or(Value{})}),identity)) {
            error="无法生成目标修订标识";return false;
        }
        candidate.candidate_ref=Candidate(scope,"objective",identity);
        candidate.validation_evidence_id=ref.content_id;
        auto body=proposed.ToValue();
        auto& details=std::get<Object>(body.data);
        details.emplace_back("adoption_candidate",candidate.candidate_ref.ToValue());
        details.emplace_back("proposed_by",actor.ToValue());
        details.emplace_back("operation",operation.ToValue());
        // Parts are reviewed independently. They advance a single active version
        // together, with the same exact predecessor, even after a rollback.
        const auto add=[&](const char* category) {
            auto& part=candidate.parts.emplace_back();
            part.category=category;
            part.part_id=category;
            part.proposed_by_model=model;
            part.target_scope_id=Scope(scope);
            part.source_baseline_value=previous.value_or(Value{});
            part.proposed_value=body;
            part.dependency_keys.push_back(key);
            part.RecomputeDiffDigest();
        };
        if (label) add("objective_title");
        if (standard) add("objective_standard");
        return true;
    }

    static bool Ready(const AdoptionCandidateRecord& candidate,const WorldObjective& item,
                      AdoptionPolicyService& policies,std::string& error) {
        if (candidate.parts.empty() || candidate.parts.size()>2) {error="目标修订不完整";return false;}
        const auto& body=candidate.parts.front().proposed_value;
        core::CommonPrincipalRef actor;
        core::CommonResourceRef operation;
        if (!core::common_detail::ReadStruct(body,"proposed_by",actor) ||
            !core::common_detail::ReadStruct(body,"operation",operation)) {
            error="目标修订的来源不完整";return false;
        }
        AdoptionCandidateRecord expected;
        if (!Build(item,Current(policies,item.scope,item.reference.resource.id),actor,
                candidate.parts.front().proposed_by_model,operation,expected,error)) return false;
        if (candidate.candidate_ref!=expected.candidate_ref || candidate.parts!=expected.parts ||
            candidate.validation_evidence_id!=item.reference.content_id) {
            error="目标的有效版本或差异已更新，请按当前版本重新提出变更";return false;
        }
        return true;
    }
};

} // namespace worldloom::package::adoption
