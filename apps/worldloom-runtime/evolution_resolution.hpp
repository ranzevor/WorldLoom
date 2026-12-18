#pragma once

#include "spatial_neighbors.hpp"
#include <worldloom/kernel/world_relations.hpp>

#include <deque>
#include <optional>

namespace worldloom::apps::population {

struct Resolution {
    using Value=core::Value;
    using u64=core::u64;
    using i64=core::i64;
    using u32=core::u32;
    using Object=Value::Object;
    using Array=Value::Array;
    using Snapshot=kernel::WorldSnapshot;
    using Scalar=computation::typed::Scalar;
    using Subjects=std::map<u64,std::string>;
    struct Band {
        double through{};
        i64 every{1},offset{};
        bool Read(const Value& row) {
            const auto read=[&](const char* key,i64& number) {
                const auto* raw=core::Member(row,key);
                const auto* encoded=raw?std::get_if<core::Decimal>(&raw->data):nullptr;
                return encoded && core::ParseJsonInteger(encoded->text,number) && number>=0 && number<=4294967295LL;
            };
            return read("every",every) && every && (!core::Member(row,"offset") || read("offset",offset)) && offset<every;
        }
    };
    struct Choice {
        u64 primary{},hops{};
        std::optional<double> measure;
        std::size_t band{};
        i64 period{},offset{};
        bool due{},reserved{};
        Value Describe() const {
            Object row{{"level",Value(core::Decimal{std::to_string(band)})},
                {"every",Value(core::Decimal{std::to_string(period)})},{"offset",Value(core::Decimal{std::to_string(offset)})},
                {"scheduled",Value(due)},{"reserved",Value(reserved)}};
            if (measure) row.emplace_back("measure",computation::typed::ToJson(Scalar(*measure)));
            if (primary) row.emplace_back("anchor",Value(std::to_string(primary)));
            if (hops) row.emplace_back("hops",Value(core::Decimal{std::to_string(hops)}));
            return Value(std::move(row));
        }
    };
    Band beyond;
    std::vector<Band> bands;
    std::optional<spatial::Neighborhood> space;
    u32 field{},stamp{};
    std::string direction,label,category;
    bool spread{};
    static bool Error(std::string& issue,std::string reason) {
        issue=std::move(reason);
        return false;
    }
    static bool Fields(const Value& value,std::initializer_list<std::string_view> names) {
        const auto* fields=std::get_if<Object>(&value.data);
        return fields && std::all_of(fields->begin(),fields->end(),[&](const auto& item){
            return std::find(names.begin(),names.end(),item.first)!=names.end();
        });
    }
    bool Read(const Value& value,std::string& issue) {
        const auto* region=core::Member(value,"space");
        const auto* graph=core::Member(value,"network");
        const auto* list=core::Member(value,"bands");
        const auto* levels=list?std::get_if<Array>(&list->data):nullptr;
        const bool property=core::Member(value,"field")!=nullptr;
        if (!Fields(value,{"space","network","field","bands","every","offset","stamp","spread"}) ||
            int(region!=nullptr)+int(graph!=nullptr)+int(property)!=1 || !beyond.Read(value) ||
            !levels || levels->empty() || levels->size()>32 ||
            (property && !spatial::Neighborhood::Number(value,"field",field)) ||
            (core::Member(value,"stamp") && !spatial::Neighborhood::Number(value,"stamp",stamp)) ||
            (core::Member(value,"spread") && !core::common_detail::ReadBool(value,"spread",spread)))
            return Error(issue,"分层演化需要一种度量、1 至 32 个区间和区间外的更新周期");
        for (const auto& row:*levels) {
            Band band;
            const auto* threshold=core::Member(row,"through");
            Scalar v;
            if (!Fields(row,{"through","every","offset"}) || !band.Read(row) || !threshold ||
                !computation::typed::FromJson(*threshold,v) || !v.IsNumeric()) return Error(issue,"请填写每档的界限、更新周期与偏移");
            band.through=computation::typed::Real(v);
            if (!std::isfinite(band.through) || (!property && band.through<0) ||
                (graph && (std::trunc(band.through)!=band.through || band.through>4096)) ||
                (!bands.empty() && bands.back().through>=band.through))
                return Error(issue,"演化区间的上界需要递增，关系层数应为不超过 4096 的非负整数");
            bands.push_back(band);
        }
        if (region) {
            auto& spec=space.emplace();
            if (!spec.Read(*region,issue)) return false;
            if (spec.reach<bands.back().through) return Error(issue,"空间范围未覆盖全部演化区间");
            spec.maximum=1;
            spec.reach=bands.back().through;
        } else if (graph) {
            if (!Fields(*graph,{"category","direction","label"}) ||
                !core::common_detail::ReadString(*graph,"category",category) ||
                category.find_first_not_of(" \t\r\n")==category.npos || !core::ValidUtf8(category,96) ||
                !core::common_detail::ReadString(*graph,"direction",direction) ||
                (direction!="out" && direction!="in" && direction!="both") ||
                (core::Member(*graph,"label") && (!core::common_detail::ReadString(*graph,"label",label) ||
                    label.empty() || !core::ValidUtf8(label,96))))
                return Error(issue,"关系层级需要起点类别、传播方向和可选的关系名称");
        }
        return true;
    }

    bool References(const std::map<u32,std::string>& types,std::string& issue) const {
        if (stamp && (!types.contains(stamp) || types.at(stamp)!="int"))
            return Error(issue,"分层演化的上次计算时刻需要整数属性");
        if (field && (!types.contains(field) || (types.at(field)!="real" && types.at(field)!="int")))
            return Error(issue,"演化分层依据必须是数值属性");
        return !space || space->References(types,issue);
    }

    static bool Slot(const chronology::Schedule& schedule,chronology::Moment& clocks,i64 tick,
                     i64& slot,std::string& error) {
        if (!schedule.domain.empty()) {
            const auto* local=clocks.Read(schedule.domain);
            if (!local) return Error(error,"分层演化的本地时刻超出范围");
            tick=local->tick;
        }
        slot=tick/schedule.every;
        if (tick%schedule.every<0) --slot;
        return true;
    }

    class Frame {
        struct Route {u64 source{},distance{},parent{},edge{};};
        std::map<u64,Route> paths_;
        spatial::SpatialIndex index_;
        const Resolution& spec_;
        const Snapshot& state_;
        std::vector<spatial::Match> found_;
    public:
        Frame(const Resolution& spec,const Snapshot& state):spec_(spec),state_(state) {}

        bool Build(const Subjects& subjects,std::string& issue) {
            if (spec_.space) return index_.Build(*spec_.space,state_,issue);
            if (spec_.field) return true;
            std::deque<u64> roots;
            for (const auto& [id,group]:subjects) {
                if (group!=spec_.category || !state_.HasEntity(kernel::PersistentIdentity{id})) continue;
                roots.push_back(id);
                paths_.emplace(id,Route{id,0,0,0});
            }
            const auto* graph=state_.relations.Get();
            const auto span=static_cast<u64>(spec_.bands.back().through);
            if (!graph || roots.empty() || !span) return true;
            using Edge=std::pair<u64,u64>;
            std::map<u64,std::vector<Edge>> adjacent;
            for (const auto& [id,fact]:graph->facts) {
                if (kernel::RelationModel::Query(*graph,id,state_.time).status!=kernel::RelationQueryStatus::ACTIVE) continue;
                if (!spec_.label.empty()) {
                    const auto it=fact.spec.attributes.find(1);
                    const auto* name=it==fact.spec.attributes.end()?nullptr:std::get_if<std::string>(&it->second.StorageValue());
                    if (!name || *name!=spec_.label) continue;
                }
                u64 from{},to{};
                bool binary=true;
                for (const auto& endpoint:fact.spec.endpoints) {
                    const auto n=endpoint.entity.value;
                    if (!subjects.contains(n)) {binary=false;break;}
                    if (endpoint.role_id==1 && !from) from=n;
                    else if (endpoint.role_id==2 && !to) to=n;
                    else {binary=false;break;}
                }
                if (!binary || !from || !to || from==to) continue;
                if (spec_.direction!="in") adjacent[from].emplace_back(to,id.value);
                if (spec_.direction!="out") adjacent[to].emplace_back(from,id.value);
            }
            while (!roots.empty()) {
                const auto from=roots.front();
                roots.pop_front();
                const auto& path=paths_.at(from);
                if (path.distance>=span) continue;
                const auto it=adjacent.find(from);
                if (it==adjacent.end()) continue;
                for (const auto& [to,edge]:it->second) {
                    if (paths_.emplace(to,Route{path.source,path.distance+1,from,edge}).second) roots.push_back(to);
                }
            }
            return true;
        }

        bool Pick(kernel::PersistentIdentity id,i64 slot,bool committed,Choice& choice,std::string& error) {
            if (spec_.space) {
                if (!index_.Find(state_,id,found_,error)) return false;
                if (!found_.empty()) {
                    choice.measure=found_.front().distance;
                    choice.primary=found_.front().entity;
                }
            } else if (spec_.field) {
                const auto observed=state_.ReadField(id,spec_.field);
                if (!observed || !observed->IsNumeric() || !computation::typed::Valid(*observed))
                    return Error(error,"分层对象缺少约定的数值属性 "+std::to_string(id.value));
                choice.measure=computation::typed::Real(*observed);
            } else if (const auto at=paths_.find(id.value);at!=paths_.end()) {
                choice.primary=at->second.source;
                choice.hops=at->second.distance;
                choice.measure=static_cast<double>(choice.hops);
            }
            const auto found=choice.measure?std::lower_bound(spec_.bands.begin(),spec_.bands.end(),*choice.measure,
                [](const Band& level,double value){return level.through<value;}):spec_.bands.end();
            choice.band=static_cast<std::size_t>(found-spec_.bands.begin())+1;
            const auto& band=found==spec_.bands.end()?spec_.beyond:*found;
            choice.reserved=committed;
            choice.period=committed?1:band.every;
            const auto stagger=spec_.spread?static_cast<i64>(id.value%static_cast<u64>(choice.period)):0;
            choice.offset=(band.offset+stagger)%choice.period;
            choice.due=(slot%choice.period+choice.period)%choice.period==choice.offset;
            return true;
        }

        Value Describe(kernel::PersistentIdentity id,const Choice& choice) const {
            Value result=choice.Describe();
            auto& row=std::get<Object>(result.data);
            const auto number=[&](const char* name,u32 n) {
                if (n) row.emplace_back(name,Value(core::Decimal{std::to_string(n)}));
            };
            number("stamp",spec_.stamp);
            if (spec_.field) number("field",spec_.field);
            else if (spec_.space) {
                number("x_field",spec_.space->x);
                number("y_field",spec_.space->y);
                number("z_field",spec_.space->z);
                number("where_field",spec_.space->where);
            } else if (choice.hops) {
                auto key=id.value;
                Array edges;
                while (key!=choice.primary && edges.size()<64) {
                    const auto& at=paths_.at(key);
                    edges.emplace_back(std::to_string(at.edge));
                    key=at.parent;
                }
                std::reverse(edges.begin(),edges.end());
                row.emplace_back("relation_ids",Value(std::move(edges)));
                if (key!=choice.primary) row.emplace_back("path_truncated",Value(true));
            }
            return result;
        }
    };
};

} // namespace worldloom::apps::population
