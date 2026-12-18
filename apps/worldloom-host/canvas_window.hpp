#pragma once

#include "authoring_pipeline.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"
#include <deque>
#include <set>

namespace worldloom::apps::authoring {

class CanvasWindow {
    using Value=core::Value;
    using u64=core::u64;
    using Identity=kernel::PersistentIdentity;
    u64 limit_{384},after_{},center_{},depth_{1},last_{},total_{},matched_{},first_{},previous_{};
    u64 link_total_{},beyond_{},offset_{},delivered_{};
    std::string name_,category_,relation_;
    std::set<u64> pins_;
    Value::Array neighboring_;
    std::set<u64> exits_;
    bool active_{},more_{};

    static std::string Fold(std::string value) {
        for (auto& ch:value) if (ch>='A' && ch<='Z') ch=static_cast<char>(ch-'A'+'a');
        return value;
    }
    static bool Active(const kernel::WorldSnapshot& state,u64 id) {
        const auto it=state.entities.find(Identity{id});
        return it!=state.entities.end() && !population::Retired(it->second);
    }
    static std::string Label(const RuntimeWorld& world,const kernel::EntityState& item,bool kind) {
        if (population::Generated(item)) return population::Text(item,kind?population::category_field:population::label_field);
        const auto it=world.entity_labels.find(item.identity);
        if (it!=world.entity_labels.end()) return kind?it->second.category:it->second.name;
        return kind?"entity":"#"+std::to_string(item.identity.value);
    }
    std::set<u64> Vicinity(const RuntimeWorld& world,const kernel::WorldSnapshot& state) const {
        std::set<u64> found;
        if (!center_ || !Active(state,center_)) return found;
        found.insert(center_);
        const auto* graph=state.relations.Get();
        if (!graph) return found;
        std::set<u64> frontier=found;
        for (u64 hop=0;hop<depth_ && !frontier.empty();++hop) {
            std::set<u64> next;
            for (const auto& [_,fact]:graph->facts) {
                if (!RelationTerm::Open(fact,state.time) ||
                    (!relation_.empty() && blueprint_play::RelationLabel(world,fact)!=relation_)) continue;
                if (std::none_of(fact.spec.endpoints.begin(),fact.spec.endpoints.end(),
                    [&](const auto& endpoint){return frontier.contains(endpoint.entity.value);})) continue;
                for (const auto& endpoint:fact.spec.endpoints) {
                    const auto id=endpoint.entity.value;
                    if (!found.contains(id) && Active(state,id)) next.insert(id);
                }
            }
            found.insert(next.begin(),next.end());
            frontier.swap(next);
        }
        return found;
    }
public:
    std::set<u64> selected;

    bool Read(const Value& request) {
        const auto* settings=core::Member(request,"view");
        const auto* window=settings?core::Member(*settings,"objects"):nullptr;
        if (!window) return true;
        active_=true;
        const auto* spec=std::get_if<Value::Object>(&window->data);
        if (!spec) return false;
        for (const auto& [key,value]:*spec) {
            if (key=="search" || key=="category" || key=="relation") {
                const auto* text=std::get_if<std::string>(&value.data);
                if (!text || !core::ValidUtf8(*text,256)) return false;
                if (key=="search") name_=Fold(*text);
                else if (key=="category") category_=*text;
                else relation_=*text;
            } else if (key=="pins") {
                const auto* items=std::get_if<Value::Array>(&value.data);
                if (!items || items->size()>32) return false;
                for (const auto& item:*items) {
                    u64 id{};
                    if (!sub_detail::ReadU64Json(Value(Value::Object{{"id",item}}),"id",id) || !id) return false;
                    pins_.insert(id);
                }
            } else {
                u64 number{};
                if (!sub_detail::ReadU64Json(*window,key.c_str(),number)) return false;
                if (key=="limit" && number && number<=1024) limit_=number;
                else if (key=="after") after_=number;
                else if (key=="focus" && number) center_=number;
                else if (key=="depth" && number && number<=4) depth_=number;
                else if (key=="link_after") offset_=number;
                else return false;
            }
        }
        return true;
    }

    void Select(const RuntimeWorld& world,const kernel::WorldSnapshot& state) {
        if (!active_) return;
        for (const auto id:pins_) if (Active(state,id)) selected.insert(id);
        const auto near_ids=Vicinity(world,state);
        if (near_ids.contains(center_)) selected.insert(center_);
        std::deque<u64> preceding;
        for (const auto& [id,item]:state.entities) {
            if (population::Retired(item)) continue;
            const auto meta=world.entity_labels.find(id);
            if (!population::Generated(item) && meta!=world.entity_labels.end() && meta->second.retired) continue;
            ++total_;
            if (pins_.contains(id.value) || (center_ && (id.value==center_ || !near_ids.contains(id.value))) ||
                (!category_.empty() && category_!=Label(world,item,true))) continue;
            if (!name_.empty() && name_!=std::to_string(id.value) &&
                Fold(Label(world,item,false)).find(name_)==std::string::npos) continue;
            ++matched_;
            if (id.value<=after_) {
                preceding.push_back(id.value);
                if (preceding.size()>limit_+1) preceding.pop_front();
                ++first_;
                continue;
            }
            if (delivered_>=limit_) {more_=true;continue;}
            selected.insert(id.value);
            ++delivered_;
            last_=id.value;
        }
        if (preceding.size()>limit_) previous_=preceding.front();
    }

    bool IncludeLink(const RuntimeWorld& world,const kernel::WorldSnapshot& state,u64 from,u64 to,
                     const std::string& relation) {
        if (!active_) return true;
        const bool a=selected.contains(from),b=selected.contains(to);
        if (a && b) {
            ++link_total_;
            return link_total_>offset_ && link_total_-offset_<=4096;
        }
        if (a==b) return false;
        ++beyond_;
        if (neighboring_.size()>=32) return false;
        const auto other=a?to:from;
        if (!exits_.insert(other).second || !Active(state,other)) return false;
        neighboring_.emplace_back(Value::Object{{"entity",Value(std::to_string(other))},
            {"name",Value(Label(world,state.entities.at(Identity{other}),false))},
            {"source",Value(std::to_string(a?from:to))},{"label",Value(relation)},{"direction",Value(a?"out":"in")}});
        return false;
    }

    bool Enabled() const noexcept {return active_;}
    Value Describe() {
        using sub_detail::DecU64;
        Value::Object info{{"active",DecU64(total_)},{"matches",DecU64(matched_)},{"offset",DecU64(first_)},
            {"returned",DecU64(delivered_)},{"shown",DecU64(selected.size())},{"links",DecU64(link_total_)},
            {"outside_links",DecU64(beyond_)},{"neighbors",Value(std::move(neighboring_))}};
        if (more_) info.emplace_back("next",Value(std::to_string(last_)));
        if (after_) info.emplace_back("previous",Value(std::to_string(previous_)));
        if (offset_ && link_total_) info.emplace_back("previous_link",DecU64(offset_>4096?offset_-4096:0));
        if (offset_<link_total_ && link_total_-offset_>4096) info.emplace_back("next_link",DecU64(offset_+4096));
        return Value(std::move(info));
    }
};
} // namespace worldloom::apps::authoring
