#pragma once

#include "../worldloom-runtime/player_runtime.hpp"
#include "../worldloom-runtime/population.hpp"
#include <worldloom/package/objective.hpp>
#include <algorithm>
#include <atomic>
#include <set>

namespace worldloom::apps {

// A range covers the actual committed states in [start, end). Distinct
// decisions at the same instant remain separate readings.
class ObjectiveHistory {
    using Value=core::Value;
    using Object=Value::Object;
    using Array=Value::Array;
    using u64=core::u64;
    using Time=kernel::WorldTime;
    using Id=kernel::PersistentIdentity;
    using Condition=package::ObjectiveCondition;
    struct Delta {
        struct Field {
            Id owner;
            core::u32 field{};
            std::optional<kernel::PropertyValue> previous;
        };
        u64 prior{},action{},rule{};
        Time time{},before{};
        std::vector<Field> fields;
        std::vector<std::pair<Id,std::string>> membership;

        bool Copy(const HostEventAuditRecord& event) {
            if (!event.reversible || !core::ParseJsonInteger(event.prior_revision,prior) ||
                prior>=event.revision || event.prior_time>event.world_time) return false;
            time=event.world_time;
            before=event.prior_time;
            action=event.action_id;
            rule=event.rule_id;
            for (const auto& item:event.membership) {
                u64 id{};
                std::string change;
                if (!sub_detail::ReadU64Json(item,"entity_id",id) || !id ||
                    !core::common_detail::ReadString(item,"change",change)) return false;
                membership.emplace_back(Id{id},std::move(change));
            }
            fields.reserve(event.field_changes.size());
            for (const auto& change:event.field_changes) {
                auto& row=fields.emplace_back();
                row.owner=Id{change.entity_id};
                row.field=change.field_id;
                if (change.prior_kind.empty()) {
                    if (change.before!=Value{}) return false;
                } else if (change.prior_kind=="uint") {
                    u64 n{};
                    if (!sub_detail::ReadU64Json(Value(Object{{"v",change.before}}),"v",n)) return false;
                    row.previous.emplace(n);
                } else if (!sub_detail::JsonToProp(change.prior_kind,change.before,row.previous.emplace())) return false;
            }
            return true;
        }
    };
    kernel::WorldSnapshot state_;
    std::set<Id> hidden_;
    std::map<u64,Delta> changes_;

    bool Previous(const Delta& entry) {
        if (entry.time!=state_.time) return false;
        for (const auto& [id,change]:entry.membership) {
            if (change=="removed" || change=="removed_inactive") {
                auto [where,made]=state_.entities.try_emplace(id);
                if (!made) return false;
                where->second.identity=id;
                if (change=="removed_inactive") hidden_.insert(id);
            } else if (change=="hidden") hidden_.erase(id);
            else if (change=="visible") hidden_.insert(id);
            else if (change!="added") return false;
        }
        for (const auto& field:entry.fields) {
            const auto owner=state_.entities.find(field.owner);
            if (owner==state_.entities.end()) return false;
            auto& fields=owner->second.fields;
            if (field.previous) fields.insert_or_assign(field.field,*field.previous);
            else fields.erase(field.field);
        }
        for (const auto& [id,change]:entry.membership) if (change=="added") {
            state_.entities.erase(id);
            hidden_.erase(id);
        }
        if (auto* links=state_.relations.Get()) {
            std::erase_if(links->facts,[&](const auto& pair){return pair.second.created.revision>entry.prior;});
            for (auto& [_,fact]:links->facts)
                if (fact.closed && fact.closed->revision>entry.prior) fact.closed.reset();
        }
        state_.revision=entry.prior;
        state_.time=entry.before;
        return true;
    }
public:
    Time start{},end{};
    std::optional<u64> start_revision;
    bool once{};
    bool Read(const Value& interval,std::string& error) {
        if (!sub_detail::ReadI64Json(interval,"start",start) || !sub_detail::ReadI64Json(interval,"end",end) ||
            end<=start || (core::Member(interval,"start_revision") &&
                !sub_detail::ReadU64Json(interval,"start_revision",start_revision.emplace()))) {
            error="区间需要起始时刻、其后的截止时刻和可选的起始修订";
            return false;
        }
        std::string mode="all";
        if ((core::Member(interval,"mode") && !core::common_detail::ReadString(interval,"mode",mode)) ||
            (mode!="all" && mode!="any")) {
            error="区间可要求每次提交均达标，或至少一次达标";
            return false;
        }
        once=mode=="any";
        return true;
    }

    void Capture(const RuntimeWorld& world) {
        state_=world.ActiveRuntime()->Snapshot();
        if (!world.definition_session) for (auto& [id,entity]:state_.entities) {
            const auto label=world.entity_labels.find(id);
            if (population::Retired(entity) || (label!=world.entity_labels.end() && label->second.retired))
                hidden_.insert(id);
            std::erase_if(entity.fields,[](const auto& slot){return population::Internal(slot.first);});
        }
        auto revision=state_.revision;
        while (!start_revision || revision>*start_revision) {
            const auto item=world.event_audits.find(revision);
            if (item==world.event_audits.end() || item->second.world_time<start) break;
            Delta delta;
            if (!delta.Copy(item->second)) break;
            const auto prior=delta.prior;
            changes_.emplace(revision,std::move(delta));
            revision=prior;
        }
    }

    bool Evaluate(const std::vector<Condition>& criteria,bool any,Value& result,std::string& error,
                  const std::atomic_bool* cancel) {
        const auto boundary=state_.revision;
        const auto now=state_.time;
        bool anchored=false;
        u64 known{},matched{},unknown{};
        Array points;
        std::string gap;
        const auto include=[&](Id id){return !hidden_.contains(id);};
        for (;;) {
            if (cancel && cancel->load()) {error="已停止读取区间";return false;}
            const auto found=changes_.find(state_.revision);
            if (state_.time<start) {
                anchored=!start_revision;
                break;
            }
            if (start_revision && state_.revision<*start_revision) break;
            if (state_.time<end) {
                Array readings;
                bool has_true=false,has_false=false,missing=false;
                for (const auto& condition:criteria) {
                    if (cancel && cancel->load()) {error="已停止读取区间";return false;}
                    const auto reading=condition.ReadAt(state_,include);
                    if (!reading) {
                        readings.emplace_back(Object{{"available",Value(false)}});
                        missing=true;
                        continue;
                    }
                    const auto met=reading->decision.satisfied;
                    has_true=has_true || met;
                    has_false=has_false || !met;
                    readings.emplace_back(Object{{"available",Value(true)},{"actual",sub_detail::PropToJson(reading->actual)},
                        {"included",sub_detail::DecU64(reading->included)},{"satisfied",Value(met)}});
                }
                const bool settled=!missing || (any?has_true:has_false);
                Object point{{"time",Value(std::to_string(state_.time))},{"revision",Value(std::to_string(state_.revision))},
                    {"complete",Value(settled)},{"conditions",Value(std::move(readings))}};
                if (settled) {
                    const bool pass=any?has_true:!has_false;
                    if (pass) ++matched;
                    ++known;
                    point.emplace_back("satisfied",Value(pass));
                } else ++unknown;
                if (found!=changes_.end()) {
                    point.emplace_back("rule_id",Value(std::to_string(found->second.rule)));
                    point.emplace_back("action_id",Value(std::to_string(found->second.action)));
                }
                points.emplace_back(std::move(point));
            }
            if (start_revision && state_.revision==*start_revision) {
                anchored=state_.time==start;
                break;
            }
            if (found==changes_.end()) {
                anchored=!start_revision && !state_.revision && state_.time==start;
                break;
            }
            if (!Previous(found->second)) {gap="missing_change";break;}
        }
        std::reverse(points.begin(),points.end());
        if (now<end) gap="end_pending";
        else if (!anchored && gap.empty()) gap=start_revision?"missing_revision":"history_gap";
        else if (points.empty() && gap.empty()) gap="no_record";
        else if (unknown && gap.empty()) gap="missing_reading";
        Object coverage{{"start",Value(std::to_string(start))},{"end",Value(std::to_string(end))},
            {"kind",Value("commits")},{"mode",Value(once?"any":"all")},{"anchored",Value(anchored)},
            {"end_reached",Value(now>=end)},{"known",sub_detail::DecU64(known)},{"unknown",sub_detail::DecU64(unknown)}};
        if (!points.empty()) {
            coverage.emplace_back("first_revision",*core::Member(points.front(),"revision"));
            coverage.emplace_back("last_revision",*core::Member(points.back(),"revision"));
        }
        if (start_revision) coverage.emplace_back("start_revision",Value(std::to_string(*start_revision)));
        Object report{{"revision",Value(std::to_string(boundary))},{"evaluated_time",Value(std::to_string(now))},
            {"interval",Value(std::move(coverage))},{"points",Value(std::move(points))},
            {"matched",Value(std::to_string(matched))},{"complete",Value(gap.empty())}};
        if (gap.empty()) report.emplace_back("satisfied",Value(once?matched>0:matched==known));
        else report.emplace_back("incomplete_reason",Value(gap));
        result=Value(std::move(report));
        return true;
    }
};

} // namespace worldloom::apps
