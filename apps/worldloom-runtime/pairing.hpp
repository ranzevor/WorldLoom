#pragma once

#include "player_runtime.hpp"
#include "computation.hpp"

#include <worldloom/package/objective.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace worldloom::apps::population {

// Bipartite allocation with separate capacities on each side. The same
// identity may occupy both roles. A reverse arc frees its exact prior choice.
class Pairing {
    using Id=kernel::PersistentIdentity;
    using Snapshot=kernel::ActionSnapshot;
    using Evaluation=kernel::ActionEvaluation;
    using Edge=std::pair<Id,Id>;
    using Value=core::Value;
    using Object=Value::Object;
    using Array=Value::Array;
    using Size=std::size_t;
    using i64=core::i64;
    using u64=core::u64;
    using u32=core::u32;
    static constexpr Size max_candidates=65536;
    static constexpr u64 max_links=4096;

    struct Side {
        std::set<u64> objects;
        std::string category;
        u32 slots{},group{},field{};
        u64 capacity{1};
        bool generated{};
        Value condition;
        std::string op;
    };
    struct Participant {
        Id id{};
        std::string category,group;
        u64 capacity{};
        Size node{};
        u64 taken{};
    };
    using Participants=std::map<Id,Participant>;

    struct Port {
        u32 from{},to{};
        std::string context;
        std::optional<Value> literal;
    };

    struct Arc {
        Size to{},reverse{};
        u64 capacity{};
        i64 price{};
    };
    struct Match {
        Size node{},offset{};
        Edge pair;
        i64 cost{};
    };
    struct Flow {
        std::vector<std::vector<Arc>> network;
        std::vector<Match> choices;
        explicit Flow(Size size):network(size) {}

        Size Add(Size a,Size b,u64 capacity,i64 price) {
            const Size index=network[a].size();
            const Size reverse=network[b].size();
            network[a].push_back({b,reverse,capacity,price});
            network[b].push_back({a,index,0,-price});
            return index;
        }

        // Reduced costs remain nonnegative, including on residual arcs.
        // Flow units are integral because the middle edges have unit capacity.
        bool Choose(u64 limit,std::map<Edge,i64>& selected,std::string& error) {
            using Key=std::pair<i64,Size>;
            static constexpr auto infinity=(std::numeric_limits<i64>::max)()/2;
            const auto n=network.size();
            std::vector<i64> potential(n),distance(n);
            std::vector<std::pair<Size,Size>> previous(n);
            u64 traversed{};
            for (u64 flow=0;flow<limit;++flow) {
                std::fill(distance.begin(),distance.end(),infinity);
                distance[0]=0;
                std::priority_queue<Key,std::vector<Key>,std::greater<Key>> queue;
                queue.emplace(0,0);
                while (!queue.empty()) {
                    const auto [cost,node]=queue.top();
                    queue.pop();
                    if (distance[node]!=cost) continue;
                    for (Size i=0;i<network[node].size();++i) {
                        const auto& arc=network[node][i];
                        if (!arc.capacity) continue;
                        if (++traversed>67108864u) {
                            error="本次连接组合过多，请按共同属性分组或缩小分配范围";
                            return false;
                        }
                        const auto price=arc.price+potential[node]-potential[arc.to];
                        if (price<0 || price>=infinity-cost) {
                            error="分配路径成本超出可计算范围";
                            return false;
                        }
                        const auto next=cost+price;
                        if (next>=distance[arc.to]) continue;
                        previous[arc.to]={node,i};
                        distance[arc.to]=next;
                        queue.emplace(next,arc.to);
                    }
                }
                if (distance[1]==infinity) break;
                for (Size node=0;node<n;++node) if (distance[node]!=infinity) {
                    if (potential[node]>infinity-distance[node]) {error="分配成本总量过大";return false;}
                    potential[node]+=distance[node];
                }
                for (Size node=1;node;) {
                    const auto [prior,i]=previous[node];
                    auto& arc=network[prior][i];
                    --arc.capacity;
                    ++network[node][arc.reverse].capacity;
                    node=prior;
                }
            }
            for (const auto& entry:choices)
                if (!network[entry.node][entry.offset].capacity) selected.emplace(entry.pair,entry.cost);
            return true;
        }
    };

    Side left_,right_;
    bool self_{},rebalance_{};
    std::string label_,digest_,cost_property_;
    RelationTerm term_;
    u64 low_{},high_{max_links};
    std::vector<Port> ports_;
    computation::ScalarCall price_;

    static bool Reject(std::string& error,std::string message) {error=std::move(message);return false;}
    static bool Only(const Value& value,std::initializer_list<std::string_view> keys) {
        const auto* fields=std::get_if<Object>(&value.data);
        return fields && std::all_of(fields->begin(),fields->end(),[&](const auto& field) {
            return std::find(keys.begin(),keys.end(),field.first)!=keys.end();
        });
    }
    static bool Name(const Value& row,const char* key,std::string& text) {
        return core::common_detail::ReadString(row,key,text) && core::ValidUtf8(text,96) &&
            text.find_first_not_of(" \t\r\n")!=text.npos;
    }
    static bool Field(const Value& row,const char* key,u32& field) {
        u64 n{};
        if (!sub_detail::ReadU64Json(row,key,n) || !n || !std::in_range<u32>(n) || Internal(static_cast<u32>(n))) return false;
        field=static_cast<u32>(n);
        return true;
    }
    static const Array* Items(const Value& row,const char* key) {
        const auto* raw=core::Member(row,key);
        return raw?std::get_if<Array>(&raw->data):nullptr;
    }

    static bool ReadSide(const Value& row,Side& side,std::string& error) {
        using core::Member;
        if (!Only(row,{"category","objects","capacity","capacity_field","key","where","generated_only"}) ||
            (!Member(row,"category") && !Member(row,"objects")) ||
            (Member(row,"category") && !Name(row,"category",side.category)) ||
            (Member(row,"generated_only") && !core::common_detail::ReadBool(row,"generated_only",side.generated)) ||
            (Member(row,"key") && !Field(row,"key",side.group)) ||
            (Member(row,"capacity_field") && (!Field(row,"capacity_field",side.slots) || Member(row,"capacity"))) ||
            (Member(row,"capacity") && (!sub_detail::ReadU64Json(row,"capacity",side.capacity) || side.capacity>max_links)))
            return Reject(error,"请选择类别或对象，容量可用整数或整数属性指定");
        if (Member(row,"objects")) {
            const auto* ids=Items(row,"objects");
            if (!ids || ids->empty() || ids->size()>512) return Reject(error,"请选择 1 至 512 个参与对象");
            for (const auto& value:*ids) {
                u64 id{};
                if (!sub_detail::ReadU64Json(Value(Object{{"id",value}}),"id",id) || !id || !side.objects.insert(id).second)
                    return Reject(error,"参与对象必须存在且不能重复");
            }
        }
        if (const auto* when=Member(row,"where")) {
            if (!Only(*when,{"field","op","value","tolerance"}) || !Member(*when,"value") ||
                !Field(*when,"field",side.field) || !Name(*when,"op",side.op))
                return Reject(error,"分配条件需要属性、比较方法和目标值");
            side.condition=*when;
        }
        return true;
    }

    static bool Select(const Snapshot& snapshot,const computation::Categories& names,
                       const Side& side,Participants& out,Size& next,std::string& error) {
        for (const auto& [number,category]:names) {
            const Id id{number};
            if ((!side.objects.empty() && !side.objects.contains(number)) ||
                (!side.category.empty() && category!=side.category)) continue;
            const auto row=snapshot.entities.find(id);
            if (row==snapshot.entities.end() || Retired(row->second) || (side.generated && !Generated(row->second))) continue;
            if (side.field) {
                const auto actual=snapshot.ReadField(id,side.field);
                if (!actual) continue;
                const auto match=package::Objective::Compare(*actual,side.condition,side.op);
                if (!match) return Reject(error,"分配条件不能比较这个属性的值");
                if (!match->satisfied) continue;
            }
            Participant record{id,category,{},side.capacity,next,0};
            if (side.slots) {
                const auto value=snapshot.ReadField(id,side.slots);
                if (!value) continue;
                const auto* capacity=std::get_if<i64>(&value->StorageValue());
                if (!capacity || *capacity<0) return Reject(error,"分配容量需要非负整数");
                record.capacity=(std::min)(max_links,static_cast<u64>(*capacity));
            }
            if (side.group) {
                const auto key=snapshot.ReadField(id,side.group);
                if (!key) continue;
                if (core::SerializeCanonicalJson(ClientValue(*key),record.group)!=core::JsonError::NONE)
                    return Reject(error,"分组属性无法读取");
            }
            if (next>2*max_candidates) return Reject(error,"请通过类别和条件缩小需要匹配的对象范围");
            ++next;
            out.emplace(id,std::move(record));
        }
        return true;
    }

    bool Price(const Snapshot& snapshot,const Participant& from,const Participant& to,bool linked,
               i64& cost,std::string& error) const {
        if (!price_) {cost=0;return true;}
        Array args;
        args.reserve(ports_.size());
        for (const auto& item:ports_) {
            if (item.literal) args.push_back(*item.literal);
            else if (item.from || item.to) {
                const auto key=item.from?from.id:to.id;
                const auto property=snapshot.ReadField(key,item.from?item.from:item.to);
                if (!property) return Reject(error,"候选对象 #"+std::to_string(key.value)+" 缺少计算配对成本的属性");
                args.push_back(ClientValue(*property));
            } else if (item.context=="time") args.push_back(sub_detail::DecI64(snapshot.time));
            else if (item.context=="from_id") args.push_back(sub_detail::DecU64(from.id.value));
            else if (item.context=="to_id") args.push_back(sub_detail::DecU64(to.id.value));
            else if (item.context=="from_category") args.emplace_back(from.category);
            else if (item.context=="to_category") args.emplace_back(to.category);
            else if (item.context=="linked") args.emplace_back(linked);
            else return Reject(error,"未知的配对成本来源");
        }
        Value answer;
        if (!price_(args,answer,error)) return false;
        if (const auto* ok=std::get_if<bool>(&answer.data)) {
            cost=*ok?0:-1;
            return true;
        }
        const auto* number=std::get_if<core::Decimal>(&answer.data);
        if (!number || !core::ParseJsonInteger(number->text,cost) || cost>2147483647)
            return Reject(error,"配对模型需要返回开关或不超过 2147483647 的整数成本，负数代表不允许连接");
        return true;
    }

    bool Endpoints(const kernel::RelationFactSpec& spec,Edge& edge) const {
        if (spec.type.type_id!=1) return false;
        const auto it=spec.attributes.find(1);
        if (it==spec.attributes.end()) return false;
        const auto* note=std::get_if<std::string>(&it->second.StorageValue());
        if (!note || *note!=label_) return false;
        for (const auto& endpoint:spec.endpoints) {
            if (endpoint.role_id==1) edge.first=endpoint.entity;
            if (endpoint.role_id==2) edge.second=endpoint.entity;
        }
        return edge.first.IsValid() && edge.second.IsValid();
    }

public:
    const std::string& Label() const noexcept {return label_;}
    const std::string& Digest() const noexcept {return digest_;}
    const RelationTerm& Term() const noexcept {return term_;}

    bool Read(const Value& row,std::string& error) {
        using core::Member;
        const auto* from=Member(row,"from");
        const auto* to=Member(row,"to");
        std::string policy;
        if (!Only(row,{"op","label","from","to","opening","limit","minimum","policy","allow_self","delay","duration",
                       "every","offset","domain","event","phase","computation","properties","cost_property"}) ||
            !from || !to || !Name(row,"label",label_) ||
            (Member(row,"policy") && (!Name(row,"policy",policy) || (policy!="extend" && policy!="rebalance"))) ||
            (Member(row,"allow_self") && !core::common_detail::ReadBool(row,"allow_self",self_)) ||
            (Member(row,"limit") && (!sub_detail::ReadU64Json(row,"limit",high_) || !high_ || high_>max_links)) ||
            (Member(row,"minimum") && (!sub_detail::ReadU64Json(row,"minimum",low_) || low_>high_)))
            return Reject(error,"分配需要关系名、两端选择条件、有效的分配方式和连接数量限制");
        rebalance_=policy=="rebalance";
        if (!term_.Read(row,error) || !ReadSide(*from,left_,error) || !ReadSide(*to,right_,error)) return false;
        if (bool(left_.group)!=bool(right_.group)) return Reject(error,"使用匹配分组时需指定两端的分组属性");
        const auto* calculation=Member(row,"computation");
        if (Member(row,"cost_property") && (!calculation || !Name(row,"cost_property",cost_property_) ||
            (Member(row,"properties") && Member(*Member(row,"properties"),cost_property_))))
            return Reject(error,"记录成本需要成本模型及一个没有重复赋值的关系属性");
        if (!calculation) return true;
        const auto* models=Items(*calculation,"models");
        const auto* inputs=Items(*calculation,"inputs");
        if (!Only(*calculation,{"models","inputs"}) || !models || models->size()!=1 || !inputs)
            return Reject(error,"分配成本需要一个确切模型和有序的端口来源");
        const auto& model=models->front();
        if (!computation::CompileScalar(model,price_,digest_,error)) return false;
        const auto* ports=Items(model,"inputs");
        if (!ports || ports->size()!=inputs->size()) return Reject(error,"成本模型与端口来源数量不一致");
        for (const auto& item:*inputs) {
            auto& source=ports_.emplace_back();
            const auto* fields=std::get_if<Object>(&item.data);
            if (!fields || fields->size()!=1) return Reject(error,"分配模型的每个端口需要一个来源");
            if (Member(item,"from") && Field(item,"from",source.from)) continue;
            if (Member(item,"to") && Field(item,"to",source.to)) continue;
            if (const auto* value=Member(item,"literal");value &&
                (std::holds_alternative<core::Decimal>(value->data) || std::holds_alternative<bool>(value->data) ||
                 std::holds_alternative<std::string>(value->data))) {
                source.literal=*value;
                continue;
            }
            if (!Name(item,"context",source.context) ||
                (source.context!="from_id" && source.context!="to_id" && source.context!="time" &&
                 source.context!="from_category" && source.context!="to_category" && source.context!="linked"))
                return Reject(error,"成本输入需要两端的属性、常量或配对上下文");
        }
        return true;
    }

    bool References(const std::map<u32,std::string>& fields,const std::set<u64>& objects,std::string& error) const {
        for (const auto* side:{&left_,&right_}) {
            for (const auto id:side->objects) if (!objects.contains(id))
                return Reject(error,"关系分配引用了不存在的对象");
            if ((side->slots && (!fields.contains(side->slots) || fields.at(side->slots)!="int")) ||
                (side->group && !fields.contains(side->group)))
                return Reject(error,"容量需要整数属性，分组需要有效的对象属性");
            if (side->field) {
                kernel::PropertyValue value;
                if (!fields.contains(side->field) ||
                    !sub_detail::JsonToProp(fields.at(side->field),*core::Member(side->condition,"value"),value) ||
                    !package::Objective::Compare(value,side->condition,side->op))
                    return Reject(error,"匹配条件与属性类型不符");
            }
        }
        if (left_.group && fields.at(left_.group)!=fields.at(right_.group)) return Reject(error,"两端分组属性的类型不一致");
        for (const auto& input:ports_)
            if ((input.from && !fields.contains(input.from)) || (input.to && !fields.contains(input.to)))
                return Reject(error,"分配成本引用了不存在的属性");
        return true;
    }

    bool Project(const Snapshot& snapshot,const computation::Categories& names,Evaluation& effects,
                 Size position,Array* trace,std::string& error) const {
        const auto* graph=snapshot.relations.Get();
        if (!graph) return Reject(error,"当前世界没有可分配的关系网络");
        const auto at=effects.resulting_time.value_or(snapshot.time);
        Size next=2;
        Participants left,right;
        if (!Select(snapshot,names,left_,left,next,error) || !Select(snapshot,names,right_,right,next,error)) return false;
        for (const auto& prior:effects.relation_effects) {
            const auto* spec=&prior.spec;
            if (prior.kind==kernel::RelationEffectKind::CLOSE) {
                const auto found=graph->facts.find(prior.identity);
                if (found==graph->facts.end()) return Reject(error,"关系变化的原事实不可用");
                spec=&found->second.spec;
            }
            Edge key;
            if (Endpoints(*spec,key) && (left.contains(key.first) || right.contains(key.second)))
                return Reject(error,"同次行动不能同时分配并手动修改相关的 "+label_+" 关系");
        }
        std::map<Edge,kernel::RelationIdentity> existing;
        std::map<Edge,i64> chosen;
        for (const auto& [id,fact]:graph->facts) {
            Edge edge;
            if (!RelationTerm::Open(fact,at) || !Endpoints(fact.spec,edge)) continue;
            auto a=left.find(edge.first),b=right.find(edge.second);
            if (a==left.end() && b==right.end()) continue;
            const bool local=a!=left.end() && b!=right.end();
            if (local && !existing.emplace(edge,id).second) return Reject(error,"无法区分同端点的重复关系 "+label_);
            if (local && rebalance_) continue;
            if (a!=left.end()) ++a->second.taken;
            if (b!=right.end()) ++b->second.taken;
            if (local) chosen.emplace(edge,0);
        }
        if (chosen.size()>high_) return Reject(error,"保留的关系数量已超过分配上限");
        const auto capacity=[](const Participant& node) {return node.capacity-(std::min)(node.capacity,node.taken);};
        Flow flow(next);
        std::map<std::string,std::vector<const Participant*>> groups;
        for (auto& [_,partner]:right) if (capacity(partner)) {
            groups[partner.group].push_back(&partner);
            flow.Add(partner.node,1,capacity(partner),0);
        }
        Size examined{};
        if (chosen.size()<high_) for (const auto& [id,source]:left) {
            if (!capacity(source)) continue;
            const auto group=groups.find(source.group);
            if (group==groups.end()) continue;
            flow.Add(0,source.node,capacity(source),0);
            for (const auto* destination:group->second) {
                if (!self_ && id==destination->id) continue;
                const Edge edge{id,destination->id};
                if (chosen.contains(edge)) continue;
                if (++examined>max_candidates)
                    return Reject(error,"请增加配对分组或筛选条件，单次可计算 65536 对候选");
                i64 cost{};
                const bool linked=existing.contains(edge);
                if (!Price(snapshot,source,*destination,linked,cost,error)) {
                    error="候选 #"+std::to_string(id.value)+" → #"+std::to_string(destination->id.value)+" · "+error;
                    return false;
                }
                if (cost<0) continue;
                const auto weighted=cost*static_cast<i64>(high_+1)+(linked?0:1);
                const auto link=flow.Add(source.node,destination->node,1,weighted);
                flow.choices.push_back({source.node,link,edge,cost});
            }
        }
        if (!flow.Choose(high_-chosen.size(),chosen,error)) return false;
        if (chosen.size()<low_) return Reject(error,label_+" 最多能安排 "+std::to_string(chosen.size())+
            " 条连接，未达到最低数量 "+std::to_string(low_));
        u64 retained{},added{},removed{};
        for (const auto& [edge,id]:existing) {
            if (chosen.contains(edge)) {++retained;continue;}
            auto& close=effects.relation_effects.emplace_back();
            close.kind=kernel::RelationEffectKind::CLOSE;
            close.identity=id;
            ++removed;
        }
        Array rows;
        i64 total{};
        for (const auto& [edge,cost]:chosen) {
            const bool held=existing.contains(edge);
            total+=cost;
            if (trace) {
                Object pair{{"from",Value(std::to_string(edge.first.value))},{"to",Value(std::to_string(edge.second.value))},
                    {"retained",Value(held)}};
                if (rebalance_ || !held) pair.emplace_back("cost",sub_detail::DecI64(cost));
                rows.emplace_back(std::move(pair));
            }
            if (held) continue;
            auto& create=effects.relation_effects.emplace_back();
            create.kind=kernel::RelationEffectKind::CREATE;
            create.spec.type=kernel::RelationTypeKey{1,1};
            create.spec.endpoints={{1,edge.first},{2,edge.second}};
            create.spec.attributes.emplace(1,kernel::PropertyValue(label_));
            if (!term_.Bind(at,create.spec,error) || !term_.Assign(snapshot.relations.Get(),create.spec,error)) return false;
            if (!cost_property_.empty()) {
                const auto* field=RelationField::Find(snapshot.relations.Get(),create.spec.type,cost_property_);
                if (!field || field->kind!=kernel::PropertyValueKind::SIGNED_INTEGER)
                    return Reject(error,"分配成本只能记录在整数关系属性 "+cost_property_);
                create.spec.attributes.insert_or_assign(field->attribute_id,kernel::PropertyValue(cost));
            }
            ++added;
        }
        if (trace) {
            Object summary{{"pairing",Value(label_)},{"population",sub_detail::DecU64(position)},
                {"examined",sub_detail::DecU64(examined)},{"eligible",sub_detail::DecU64(flow.choices.size())},
                {"retained",sub_detail::DecU64(retained)},{"added",sub_detail::DecU64(added)},{"removed",sub_detail::DecU64(removed)},
                {"cost",sub_detail::DecI64(total)},{"policy",Value(rebalance_?"rebalance":"extend")},
                {"time",sub_detail::DecI64(at)},{"pairs",Value(std::move(rows))}};
            if (!digest_.empty()) summary.emplace_back("content_id",Value(digest_));
            term_.Write(summary);
            if (!cost_property_.empty()) summary.emplace_back("cost_property",Value(cost_property_));
            trace->emplace_back(std::move(summary));
        }
        return true;
    }
};
} // namespace worldloom::apps::population
