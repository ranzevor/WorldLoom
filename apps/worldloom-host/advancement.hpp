#pragma once

#include "studio_support.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"
#include "../worldloom-runtime/population.hpp"
#include "simulation_budget.hpp"
#include <worldloom/package/objective.hpp>

namespace worldloom::apps {

inline kernel::WorldSnapshot ObjectiveSnapshot(const RuntimeWorld& world,const core::CommonPrincipalRef& principal,bool author) {
    auto snapshot=world.ActiveRuntime()->Snapshot();
    if (!author) {
        const auto observer=!world.UsesRoleActions() && principal.subject.starts_with("player:")?
            runtime_detail::FindPlayerEntityByName(world,snapshot,principal.subject.substr(7)):blueprint_play::Observer(world,principal);
        runtime_detail::RestrictParticipantSnapshot(snapshot,world,observer,blueprint_play::ObserverRole(world,principal));
    } else if (!world.definition_session) {
        std::erase_if(snapshot.entities,[&](const auto& row) {
            const auto label=world.entity_labels.find(row.first);
            return population::Retired(row.second) || (label!=world.entity_labels.end() && label->second.retired);
        });
        for (auto& [_,row]:snapshot.entities)
            std::erase_if(row.fields,[](const auto& field){return population::Internal(field.first);});
        if (auto* links=snapshot.relations.Get())
            std::erase_if(links->facts,[&](const auto& row){
                return std::any_of(row.second.spec.endpoints.begin(),row.second.spec.endpoints.end(),
                    [&](const auto& endpoint){return !snapshot.HasEntity(endpoint.entity);});
            });
    }
    return snapshot;
}

class Advancement {
    std::vector<package::ObjectiveCondition> conditions_;
    std::optional<core::Value> reference_;
    std::string criteria_id_;
    bool any_{};
    bool actor_{};
    std::vector<bool> matches_;
public:
    core::u64 limit{1000};
    std::string reason;
    std::string detail;
    bool satisfied{};

    bool Read(const core::Value& input,bool author,std::string& message) {
        if (core::Member(input,"max_steps") &&
            (!sub_detail::ReadU64Json(input,"max_steps",limit) || !limit || limit>100000)) {
            message="请指定 1 到 100000 之间的单次推进上限";
            return false;
        }
        const auto* stop=core::Member(input,"until");
        if (!stop) return true;
        const auto* spec=std::get_if<core::Value::Object>(&stop->data);
        if (!spec || std::any_of(spec->begin(),spec->end(),[](const auto& field){
                return field.first!="mode" && field.first!="view" && field.first!="conditions";
            })) {
            message="停止条件支持 mode、view 和 conditions";
            return false;
        }
        package::WorldObjective objective;
        if (author) objective.view="author";
        if (!objective.Read(*stop,conditions_,message)) return false;
        if (!author && objective.view=="author") {message="需要当前世界的作者视角";return false;}
        if (const auto* version=core::Member(input,"objective")) reference_=*version;
        if (!core::ComputeValueContentId(objective.Definition(),criteria_id_)) {
            message="无法锁定这份停止条件";
            return false;
        }
        any_=objective.mode=="any";
        actor_=objective.view=="actor";
        return true;
    }

    bool AtBoundary(const HostedWorldSession& session,const core::CommonPrincipalRef& principal) {
        if (conditions_.empty()) return false;
        const auto state=ObjectiveSnapshot(session,principal,!actor_);
        matches_.clear();
        bool met=!any_;
        for (const auto& item:conditions_) {
            const auto match=item.ReadAt(state);
            if (!match) {
                reason="condition_unavailable";
                detail="停止条件 "+std::to_string(matches_.size()+1)+" 在当前视角缺少匹配的属性或数值";
                return true;
            }
            matches_.push_back(match->decision.satisfied);
            met=any_ ? met || match->decision.satisfied : met && match->decision.satisfied;
        }
        satisfied=met;
        if (met) reason="condition_met";
        return met;
    }

    void Describe(core::Value::Object& result,const SimulationBudget& budget,kernel::WorldTime start,
                  kernel::WorldTime target,kernel::WorldTime end,core::u64 start_revision) const {
        result.emplace_back("started_at",core::Value(std::to_string(start)));
        result.emplace_back("started_revision",core::Value(core::FormatRevisionU64(start_revision)));
        result.emplace_back("target_time",core::Value(std::to_string(target)));
        result.emplace_back("advanced_steps",sub_detail::DecU64(budget.advanced));
        result.emplace_back("complete",core::Value((satisfied || end==target) &&
            (reason.empty() || reason=="condition_met" || reason=="target_time")));
        result.emplace_back("stopped",core::Value(reason.empty() ? (end==target?"target_time":"step_limit") : reason));
        if (!detail.empty()) result.emplace_back("reason",core::Value(detail));
        if (!conditions_.empty()) {
            if (reference_) result.emplace_back("objective",*reference_);
            result.emplace_back("criteria_id",core::Value(criteria_id_));
            core::Value::Array matches;
            for (bool value:matches_) matches.emplace_back(value);
            result.emplace_back("conditions",core::Value(std::move(matches)));
            result.emplace_back("satisfied",core::Value(satisfied));
        }
        if (!budget.reservation.empty()) {
            result.emplace_back("reservation_id",core::Value(budget.reservation));
            result.emplace_back("charged_steps",sub_detail::DecU64(budget.advanced));
        }
    }
};

} // namespace worldloom::apps
