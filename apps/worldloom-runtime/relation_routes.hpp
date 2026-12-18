#pragma once

#include "blueprint_play.hpp"
#include "relation_term.hpp"

#include <algorithm>
#include <limits>
#include <queue>
#include <tuple>

namespace worldloom::apps::relational {

using core::u64;
using core::Value;

struct Request {
    u64 from{},to{},depth{64};
    std::string direction{"out"};
    std::string label;
    std::map<std::string,u64> costs;
    std::string cost_property;
    std::string timing{"snapshot"};
    core::i64 depart_after{};
    std::set<u64> excluded;
    u64 maximum{(std::numeric_limits<u64>::max)()};
    bool present{true},throughout{};

    bool Read(const Value& input,std::string& error) {
        using sub_detail::ReadU64Json;
        const auto bad=[&](const std::string& message){error=message;return false;};
        if (!ReadU64Json(input,"from",from) || !from || !ReadU64Json(input,"to",to) || !to ||
            (core::Member(input,"depth") && (!ReadU64Json(input,"depth",depth) || !depth || depth>512)) ||
            (core::Member(input,"max_cost") && !ReadU64Json(input,"max_cost",maximum)) ||
            (core::Member(input,"direction") && (!core::common_detail::ReadString(input,"direction",direction) ||
                (direction!="out" && direction!="in" && direction!="both"))) ||
            (core::Member(input,"label") && (!core::common_detail::ReadString(input,"label",label) ||
                label.empty() || !core::ValidUtf8(label,96))) ||
            (core::Member(input,"present") && !core::common_detail::ReadBool(input,"present",present)) ||
            (core::Member(input,"throughout") && !core::common_detail::ReadBool(input,"throughout",throughout)))
            return bad("关系路径需要两个对象、方向和 1 至 512 的深度");
        if ((core::Member(input,"timing") && (!core::common_detail::ReadString(input,"timing",timing) ||
            (timing!="earliest" && timing!="snapshot"))) ||
            (core::Member(input,"depart_after") && (timing!="earliest" ||
                !sub_detail::ReadI64Json(input,"depart_after",depart_after) || depart_after<0)))
            return bad("时间路径使用 earliest，出发延迟需为非负整数");
        if (const auto* raw=core::Member(input,"exclude")) {
            const auto* items=std::get_if<Value::Array>(&raw->data);
            if (!items || items->size()>512) return bad("请列出需要绕开的对象编号");
            for (const auto& item:*items) {
                u64 id{};
                if (!ReadU64Json(Value(Value::Object{{"id",item}}),"id",id) || !id || id==from || id==to ||
                    !excluded.insert(id).second) return bad("绕行对象不能重复或包含起终点");
            }
        }
        if (core::Member(input,"cost_property") &&
            (!core::common_detail::ReadString(input,"cost_property",cost_property) ||
             cost_property.empty() || !core::ValidUtf8(cost_property,64) || core::Member(input,"costs")))
            return bad("请指定整数关系属性名，属性成本与分类型定价不能同时使用");
        if (const auto* raw=core::Member(input,"costs")) {
            const auto* values=std::get_if<Value::Object>(&raw->data);
            if (!values || values->empty() || values->size()>128 || !label.empty())
                return bad("请指定关系名，或为可以经过的关系分别设置成本");
            for (const auto& [key,value]:*values) {
                u64 cost{};
                if (key.empty() || !core::ValidUtf8(key,96) ||
                    !ReadU64Json(Value(Value::Object{{"cost",value}}),"cost",cost) ||
                    !costs.emplace(key,cost).second) return bad("请按关系名指定非负整数成本");
            }
        }
        return true;
    }
};

struct Leg {
    u64 from{},to{},edge{},cost{};
    std::string label;
    bool reversed{};
    kernel::WorldTime begin{},leave{},arrive{};
    std::optional<kernel::WorldTime> until{};
    u64 waiting{};
};

struct Route {
    u64 cost{},examined{};
    kernel::WorldTime start{},arrival{};
    bool reached{};
    std::vector<Leg> legs;

    Value Describe(const Request& request) const {
        Value::Array segment;
        for (const auto& step:legs) {
            Value::Object part{{"from",Value(std::to_string(step.from))},{"to",Value(std::to_string(step.to))},
                {"relation_id",Value(std::to_string(step.edge))},{"label",Value(step.label)},
                {"reversed",Value(step.reversed)},{"cost",Value(std::to_string(step.cost))},
                {"begin",sub_detail::DecI64(step.begin)}};
            if (step.until) part.emplace_back("until",sub_detail::DecI64(*step.until));
            if (request.timing=="earliest") {
                part.emplace_back("depart",sub_detail::DecI64(step.leave));
                part.emplace_back("arrival",sub_detail::DecI64(step.arrive));
                part.emplace_back("wait",Value(std::to_string(step.waiting)));
            }
            segment.emplace_back(std::move(part));
        }
        Value::Object row{{"from",Value(std::to_string(request.from))},{"to",Value(std::to_string(request.to))},
            {"found",Value(reached)},{"matches",Value(reached==request.present)},{"depth",sub_detail::DecU64(request.depth)},
            {"total_cost",reached?Value(std::to_string(cost)):Value{}},{"examined",sub_detail::DecU64(examined)},
            {"timing",Value(request.timing)},{"legs",Value(std::move(segment))}};
        if (!request.cost_property.empty()) row.emplace_back("cost_property",Value(request.cost_property));
        if (request.timing=="earliest") {
            row.emplace_back("depart",sub_detail::DecI64(start));
            if (reached) row.emplace_back("arrival",sub_detail::DecI64(arrival));
        }
        return Value(std::move(row));
    }
};

class Network {
    std::map<u64,std::vector<Leg>> edges_;
    std::map<std::string,std::map<u64,u64>> weights_;
    std::set<u64> vertices_;
    kernel::WorldTime time_{};
    static bool Shift(kernel::WorldTime start,u64 elapsed,kernel::WorldTime& finish) {
        constexpr auto last=(std::numeric_limits<kernel::WorldTime>::max)();
        if (elapsed>static_cast<u64>(last)-static_cast<u64>(start)) return false;
        finish=static_cast<kernel::WorldTime>(static_cast<u64>(start)+elapsed);
        return true;
    }
public:
    bool Build(const RuntimeWorld& world,const kernel::WorldSnapshot& snapshot,
               const blueprint_play::Perception* sight,const std::atomic_bool* stop,std::string& error) {
        edges_.clear();
        weights_.clear();
        vertices_.clear();
        time_=snapshot.time;
        for (const auto& [id,entity]:snapshot.entities) {
            if (sight && !sight->Entity(id.value)) continue;
            if (!world.definition_session && population::Retired(entity)) continue;
            const auto at=world.entity_labels.find(id);
            if (at!=world.entity_labels.end() && at->second.retired) continue;
            vertices_.insert(id.value);
        }
        const auto* graph=snapshot.relations.Get();
        if (!graph) return true;
        std::map<kernel::RelationTypeKey,std::map<core::u32,std::string>> costs;
        for (const auto& [type,declaration]:graph->options.types) {
            for (const auto& [index,attribute]:declaration.attributes) {
                if (index<=1 || attribute.kind!=kernel::PropertyValueKind::SIGNED_INTEGER) continue;
                costs[type].emplace(index,attribute.meaning);
                weights_.try_emplace(attribute.meaning);
            }
        }
        for (const auto& [id,fact]:graph->facts) {
            if (stop && stop->load()) {error="关系查询已取消";return false;}
            if (!RelationTerm::Open(fact,snapshot.time) || (sight && fact.spec.begin>snapshot.time && !sight->Scheduled())) continue;
            u64 from{},to{};
            bool valid=true;
            for (const auto& endpoint:fact.spec.endpoints) {
                if (!vertices_.contains(endpoint.entity.value)) {valid=false;break;}
                if (endpoint.role_id==1) {
                    if (from) {valid=false;break;}
                    from=endpoint.entity.value;
                }
                if (endpoint.role_id==2) {
                    if (to) {valid=false;break;}
                    to=endpoint.entity.value;
                }
            }
            if (!valid || !from || !to || to==from) continue;
            const auto name=blueprint_play::RelationLabel(world,fact);
            if (sight && !sight->Link(from,to,name)) continue;
            if (const auto kind=costs.find(fact.spec.type);kind!=costs.end())
                for (const auto& [index,val]:fact.spec.attributes) {
                    const auto name_it=kind->second.find(index);
                    if (name_it==kind->second.end()) continue;
                    const auto* price=std::get_if<core::i64>(&val.StorageValue());
                    if (price && *price>=0) weights_.at(name_it->second).emplace(id.value,static_cast<u64>(*price));
                }
            auto limit=fact.spec.planned_end;
            if (fact.closed && (!limit || *limit>fact.closed->time)) limit=fact.closed->time;
            edges_[from].push_back({from,to,id.value,1,name,false,fact.spec.begin,0,0,limit,0});
            edges_[to].push_back({to,from,id.value,1,name,true,fact.spec.begin,0,0,limit,0});
        }
        return true;
    }

    bool Find(const Request& request,Route& result,std::string& error,const std::atomic_bool* stop=nullptr) const {
        if (!vertices_.contains(request.from) || !vertices_.contains(request.to)) {
            error="路径的起点与终点必须是当前可见的在场对象";
            return false;
        }
        const auto rates=weights_.find(request.cost_property);
        if (!request.cost_property.empty() && rates==weights_.end()) {
            error="路径成本需要已声明的整数关系属性 "+request.cost_property;
            return false;
        }
        struct Step {u64 cost,depth;std::size_t parent;const Leg* edge;u64 value;bool retired;};
        using Rank=std::tuple<u64,u64,std::size_t>;
        std::priority_queue<Rank,std::vector<Rank>,std::greater<Rank>> queue;
        std::vector<Step> nodes;
        std::map<u64,std::vector<std::size_t>> frontier;
        nodes.push_back({0,0,0,nullptr,0,false});
        queue.emplace(0,0,0);
        frontier[request.from].push_back(0);
        result={};
        const bool timed=request.timing=="earliest";
        if (!Shift(time_,static_cast<u64>(request.depart_after),result.start)) {
            error="出发时刻超出世界时间范围";
            return false;
        }
        while (!queue.empty()) {
            if (stop && stop->load()) {error="关系查询已取消";return false;}
            const auto [cost,depth,index]=queue.top();
            queue.pop();
            if (nodes[index].retired) continue;
            ++result.examined;
            const auto vertex=index?nodes[index].edge->to:request.from;
            if (vertex==request.to) {
                result.reached=true;
                result.cost=cost;
                if (timed && !Shift(result.start,cost,result.arrival)) {error="到达时刻超出世界时间范围";return false;}
                for (auto at=index;at;at=nodes[at].parent) {
                    result.legs.push_back(*nodes[at].edge);
                    auto& segment=result.legs.back();
                    segment.cost=nodes[at].value;
                    if (timed) {
                        const auto leave=nodes[at].cost-segment.cost;
                        segment.waiting=leave-nodes[nodes[at].parent].cost;
                        if (!Shift(result.start,leave,segment.leave) || !Shift(result.start,nodes[at].cost,segment.arrive)) {
                            error="路径时刻超出可表示范围";
                            return false;
                        }
                    }
                }
                std::reverse(result.legs.begin(),result.legs.end());
                break;
            }
            if (depth>=request.depth) continue;
            const auto it=edges_.find(vertex);
            if (it==edges_.end()) continue;
            for (const auto& link:it->second) {
                if ((link.reversed && request.direction=="out") || (!link.reversed && request.direction=="in") ||
                    request.excluded.contains(link.to) || (!request.label.empty() && request.label!=link.label)) continue;
                const auto weight=request.costs.find(link.label);
                if (!request.costs.empty() && weight==request.costs.end()) continue;
                u64 value=weight==request.costs.end()?1:weight->second;
                if (rates!=weights_.end()) {
                    const auto attribute=rates->second.find(link.edge);
                    if (attribute==rates->second.end()) continue;
                    value=attribute->second;
                }
                // Waiting is permitted at every visible vertex. An earlier
                // arrival with no more legs can use every later departure.
                u64 depart=cost;
                if (timed && link.begin>result.start)
                    depart=(std::max)(depart,static_cast<u64>(link.begin)-static_cast<u64>(result.start));
                if ((!timed && link.begin>time_) || depart>request.maximum || value>request.maximum-depart) continue;
                const auto next=depart+value;
                if (timed) {
                    kernel::WorldTime at{},finish{};
                    if (!Shift(result.start,depart,at) || !Shift(result.start,next,finish) ||
                        (link.until && (at>=*link.until || finish>*link.until))) continue;
                }
                const auto length=depth+1;
                auto& paths=frontier[link.to];
                if (std::any_of(paths.begin(),paths.end(),[&](std::size_t old){
                    return nodes[old].cost<=next && nodes[old].depth<=length;
                })) continue;
                std::erase_if(paths,[&](std::size_t old) {
                    if (next>nodes[old].cost || length>nodes[old].depth) return false;
                    nodes[old].retired=true;
                    return true;
                });
                if (nodes.size()>=1048576u) {error="搜索范围过大，请限制深度或关系类型";return false;}
                paths.push_back(nodes.size());
                queue.emplace(next,length,nodes.size());
                nodes.push_back({next,length,index,&link,value,false});
            }
        }
        return true;
    }
};

} // namespace worldloom::apps::relational
