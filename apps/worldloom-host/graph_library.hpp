#pragma once

#include "authoring_plan.hpp"
#include "../worldloom-runtime/calculation_registry.hpp"
#include "authoring_schema.hpp"
#include "authoring_source.hpp"
#include <worldloom/core/sha256.hpp>
#include <algorithm>
#include <map>
#include <set>

namespace worldloom::apps::authoring {

// References in a graph are explicit typed ports. A transfer walks only these
// addresses. It never rewrites formulas, literals or the model's own names.
class GraphLibrary {
    using Value=core::Value;
    using Object=Value::Object;
    using Array=Value::Array;
    using Names=std::set<std::string>;
    using Id=core::u64;
    static std::string Text(const Value& row,std::string_view key) {return authoring_schema::Str(row,key);}
    static const Array& Rows(const Value& row,std::string_view name) {
        static const Array none;
        const auto* value=core::Member(row,name);
        const auto* list=value?std::get_if<Array>(&value->data):nullptr;
        return list?*list:none;
    }
    static Value* Field(Value& owner,std::string_view name) {
        auto* fields=std::get_if<Object>(&owner.data);
        if (fields) for (auto& [key,v]:*fields) if (key==name) return &v;
        return nullptr;
    }
    static void Set(Value& owner,std::string name,Value value) {
        if (auto* v=Field(owner,name)) *v=std::move(value);
        else std::get<Object>(owner.data).emplace_back(std::move(name),std::move(value));
    }
    static std::string IdText(const Value& ref) {
        if (const auto* n=std::get_if<core::Decimal>(&ref.data)) return n->text;
        if (const auto* value=std::get_if<std::string>(&ref.data)) return *value;
        return {};
    }
    static std::string Kind(const Value& field) {
        const auto type=Text(field,"kind");
        return type.empty()?"int":type;
    }
    static std::map<std::string,Value> Members(const Value& source,std::string_view family) {
        std::map<std::string,Value> result;
        if (family=="fields" || family=="attributes") {
            Id index{};
            for (const auto& field:Rows(source,family=="fields"?"fields":"relation_fields")) {
                const auto name=Text(field,"name");
                auto id=family=="fields"?std::to_string(++index):name;
                Object detail{{"name",Value(name)},{"kind",Value(Kind(field))},{"unit",Value(Text(field,"unit"))}};
                for (const auto* key:{"label","semantic","visibility"})
                    if (const auto* value=core::Member(field,key)) detail.emplace_back(key,*value);
                result.emplace(std::move(id),Value(std::move(detail)));
            }
        } else if (family=="objects") {
            Id index{};
            for (const auto& entry:Rows(source,"entities"))
                result.emplace(std::to_string(++index),Value(Object{{"name",Value(Text(entry,"name"))},
                    {"category",Value(Text(entry,"category"))}}));
            for (const auto& batch:Rows(source,"population")) for (const auto& row:Rows(batch,"roster")) {
                Id id{};
                if (sub_detail::ReadU64Json(row,"id",id)) result.emplace(std::to_string(id),
                    Value(Object{{"name",Value(Text(row,"name"))},{"category",Value(Text(batch,"kind"))}}));
            }
        }
        return result;
    }
    static bool Compatible(const Value& a,const Value& b,bool explicit_id) {
        if (Kind(a)!=Kind(b) || Text(a,"unit")!=Text(b,"unit")) return false;
        if (explicit_id) return true;
        const auto semantic=Text(a,"semantic");
        return !semantic.empty()?Text(b,"semantic")==semantic:Text(a,"name")==Text(b,"name");
    }

    struct Mapping {
        std::map<std::string,std::map<std::string,std::string>> values;
        std::string prefix;
        std::string Local(std::string_view old) const {
            if (prefix.empty()) return std::string(old);
            auto id=prefix+"."+std::string(old);
            if (id.size()>96) id=id.substr(0,70)+"."+core::Sha256::HashPrefixedHex(id).substr(7,24);
            return id;
        }
        std::string At(const std::string& family,std::string key) {
            if (key.empty()) return key;
            const auto [it,_]=values[family].try_emplace(key,key);
            return it->second;
        }
        void Key(Value& entry,const char* key,const std::string& family) {
            auto* field=Field(entry,key);
            if (!field) return;
            const auto name=IdText(*field);
            if (family=="objects" && (name=="actor" || name=="target")) return;
            const auto target=At(family,name);
            if (family=="fields" || family=="objects") *field=Value(core::Decimal{target});
            else *field=Value(target);
        }
        void LocalId(Value& entry,const char* key) const {
            if (auto* id=Field(entry,key)) *id=Value(Local(IdText(*id)));
        }
        std::string Port(const std::string& input) {
            const auto colon=input.find(':');
            if (colon==input.npos) return input;
            const auto head=input.substr(0,colon),rest=input.substr(colon+1);
            if (head=="literal" || head=="const") return input;
            const auto lead=head+":";
            if (head=="result" || head=="state" || head=="layer") return lead+Local(rest);
            if (head=="self" || head=="actor" || head=="target") return lead+At("fields",rest);
            if (head=="argument") return lead+At("arguments",rest);
            const auto split=rest.find(':');
            const auto first=rest.substr(0,split);
            const auto tail=split==rest.npos?std::string{}:rest.substr(split+1);
            if (head=="clock") return lead+At("clocks",first)+":"+tail;
            if (head=="entity") return lead+At("objects",first)+":"+At("fields",tail);
            if (head=="sample") {
                const auto mid=tail.find(':');
                if (mid==tail.npos) return input;
                return lead+Local(first)+":"+At("fields",tail.substr(0,mid))+":"+At("fields",tail.substr(mid+1));
            }
            if (head=="near" || head.starts_with("near.")) return lead+At("fields",first)+":"+Local(tail);
            if (head=="in" || head=="out" || head.starts_with("in.") || head.starts_with("out.")) {
                const auto dot=head.find('.');
                const auto metric=dot==head.npos?"sum":head.substr(dot+1);
                if (metric.starts_with("edge.") || metric.starts_with("scheduled."))
                    return lead+At("attributes",first)+":"+At("relations",tail);
                if (metric=="degree" || metric=="pending" || metric=="age" || metric=="wait" || metric=="remaining" ||
                    metric=="active" || metric=="booked" || metric=="expiring") return lead+At("relations",rest);
                return lead+At("fields",first)+":"+At("relations",tail);
            }
            return input;
        }
        void Inputs(Value& row) {
            if (auto* raw=Field(row,"inputs")) if (auto* list=std::get_if<Array>(&raw->data))
                for (auto& input:*list) input=Value(Port(IdText(input)));
            if (auto* guard=Field(row,"guard")) *guard=Value(Port(IdText(*guard)));
        }
        static void Each(Value& owner,const char* key,const auto& fn) {
            if (auto* rows=Field(owner,key))
                if (auto* items=std::get_if<Array>(&rows->data)) for (auto& item:*items) fn(item);
        }
        void Convert(Value& graph) {
            Each(graph,"bindings",[&](Value& binding) {
                LocalId(binding,"id");
                Key(binding,"entity","objects");
                Key(binding,"field","fields");
                Inputs(binding);
                if (auto* schedule=Field(binding,"schedule")) Key(*schedule,"domain","clocks");
                if (auto* evolution=Field(binding,"evolution")) LocalId(*evolution,"group");
                if (auto* settings=Field(binding,"adaptation")) {
                    for (const auto* key:{"observation","revision","enabled","sample","consumed"}) Key(*settings,key,"fields");
                    Each(*settings,"terms",[&](Value& term){Key(term,"field","fields");});
                }
            });
            Each(graph,"layers",[&](Value& layer) {
                LocalId(layer,"id");
                if (auto* style=Field(layer,"style")) LocalId(*style,"light");
                Inputs(layer);
                Each(layer,"regions",[&](Value& region) {
                    for (const auto* key:{"center","value","extent"}) if (auto* value=Field(region,key)) {
                        Key(*value,"entity","objects");
                        Key(*value,"population","categories");
                        for (const auto* name:{"field","x_field","y_field"}) Key(*value,name,"fields");
                    }
                });
            });
            Each(graph,"neighborhoods",[&](Value& area) {
                LocalId(area,"id");
                for (const auto* name:{"x_field","y_field","z_field"}) Key(area,name,"fields");
                if (auto* where=Field(area,"where")) Key(*where,"field","fields");
            });
        }
    };

    static const Value* Lookup(const Array& library,const Value& input) {
        const auto pin=Text(input,"content_id");
        for (const auto& entry:library) if (Text(entry,"content_id")==pin) return &entry;
        return nullptr;
    }
    static bool Bind(const Value& asset,const Value& input,const Value& target,Mapping& binding,
                     Value& slots,std::string& error) {
        const auto fail=[&](std::string reason){error=std::move(reason);return false;};
        binding.prefix=Text(input,"prefix");
        if (binding.prefix.size()>48 || binding.prefix.find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")!=std::string::npos)
            return fail("引用前缀最多 48 个字符，使用英文、数字、点、横线和下划线");
        Object chosen;
        const auto* required=core::Member(asset,"references");
        if (!required) return fail("计算来源缺少引用信息");
        for (const auto* family:{"fields","objects","attributes","categories","relations","arguments","clocks"}) {
            const auto* aliases=core::Member(input,family);
            const auto* map=aliases?std::get_if<Object>(&aliases->data):nullptr;
            if (aliases && !map) return fail(std::string(family)+" 需要按来源标识提供映射");
            const auto& rows=Rows(*required,family);
            if (map) for (const auto& [key,_]:*map)
                if (std::none_of(rows.begin(),rows.end(),[&](const auto& item){return Text(item,"id")==key;}))
                    return fail("来源中没有这项引用 "+std::string(family)+" · "+key);
            if (rows.empty()) continue;
            const auto candidates=Members(target,family);
            const auto typed=std::string_view(family)=="objects" || std::string_view(family)=="fields" ||
                std::string_view(family)=="attributes";
            auto& ports=binding.values[family];
            Object mapping;
            for (const auto& row:rows) {
                const auto key=Text(row,"id");
                const auto* assigned=aliases?core::Member(*aliases,key):nullptr;
                auto value=assigned?IdText(*assigned):std::string{};
                if (assigned && authoring_schema::Empty(value)) return fail("请提供有效的映射 "+key);
                if (!typed) {
                    if (!assigned) value=key;
                } else {
                    const bool exact=assigned && candidates.contains(value);
                    std::string match;
                    for (const auto& [id,descriptor]:candidates) {
                        if (assigned && (exact?id:Text(descriptor,"name"))!=value) continue;
                        if (!Compatible(row,descriptor,assigned!=nullptr)) continue;
                        if (!match.empty())
                            return fail("存在多个可用目标，请为 "+Text(row,"name")+" 指定唯一编号");
                        match=id;
                    }
                    if (match.empty()) return fail("无法连接 "+std::string(family)+" · "+Text(row,"name")+
                        (Text(row,"unit").empty()?std::string{}:" · "+Text(row,"unit")));
                    value=match;
                }
                ports.emplace(key,value);
                mapping.emplace_back(key,Value(value));
            }
            chosen.emplace_back(family,Value(std::move(mapping)));
        }
        slots=Value(std::move(chosen));
        return true;
    }

    static bool Append(Value& destination,const Value& section,std::string& error) {
        for (const auto* group:{"models","bindings","layers","neighborhoods"}) {
            const auto& values=Rows(section,group);
            if (values.empty()) continue;
            auto items=Rows(destination,group);
            for (const auto& value:values) {
                if (std::string_view(group)=="models") {
                    if (std::find(items.begin(),items.end(),value)!=items.end()) continue;
                } else {
                    for (const auto& existing:items) {
                        if (Text(existing,"id")==Text(value,"id")) {
                            error="已有相同的 "+std::string(group)+" 标识 "+Text(value,"id")+"，请为引用设置前缀";
                            return false;
                        }
                        if (std::string_view(group)!="bindings") continue;
                        const auto candidate=[](const Value& item) {
                            const auto* flag=core::Member(item,"candidate");
                            return flag && *flag==Value(true);
                        };
                        if (candidate(value) || candidate(existing)) continue;
                        if (const auto* entity=core::Member(existing,"entity");entity && core::Member(existing,"field") &&
                            *entity==*core::Member(value,"entity") && *core::Member(existing,"field")==*core::Member(value,"field")) {
                            error="已有写入 "+Text(existing,"id")+"，与引用中的 "+Text(value,"id")+
                                " 对应同一对象和属性。请调整映射或明确替换整个计算图";
                            return false;
                        }
                    }
                }
                items.push_back(value);
            }
            Set(destination,group,Value(std::move(items)));
        }
        return true;
    }

public:
    static Array Collect(const Value& state) {
        Array assets;
        Names seen;
        for (const auto& row:Rows(state,"drafts")) {
            const auto* draft=core::Member(row,"draft");
            const auto* content=core::Member(row,"content");
            const auto* world=content?core::Member(*content,"value"):nullptr;
            if (!world || !draft || core::Member(*world,"package_source") || core::Member(*world,"instance_edits")) continue;
            const auto& rules=Rows(*world,"rules");
            if (std::none_of(rules.begin(),rules.end(),[](const auto& rule) {
                if (core::Member(rule,"computation")) return true;
                for (const auto& change:Rows(rule,"population")) if (core::Member(change,"computation")) return true;
                return false;
            })) continue;
            Value source(Object{});
            for (const auto* k:{"title","fields","entities"}) if (const auto* value=core::Member(*world,k)) Set(source,k,*value);
            for (const auto& relation:Rows(*world,"relation_types")) {
                Id type{};
                if (sub_detail::ReadU64Json(relation,"type_id",type) && type==1)
                    Set(source,"relation_fields",Value(Rows(relation,"attributes")));
            }
            std::string problem;
            package::native::Dependencies work;
            if (!package::native::Local()->Resolve(*world,work,problem,false)) continue;
            const auto add=[&](const Value& container,const std::string& action,Id position,
                               const Array& locks,std::size_t first) {
                const auto* calculation=core::Member(container,"computation");
                if (!calculation || (position && Text(container,"op")=="match")) return;
                Value graph=*calculation;
                Array pins,models;
                for (const auto& model:Rows(graph,"models")) {
                    if (first>=locks.size() || !core::Member(model,"version")) return;
                    const auto* stored=std::get_if<std::string>(&locks[first++].data);
                    if (!stored) return;
                    const auto& pin=*stored;
                    models.emplace_back(Object{{"content_id",Value(pin)}});
                    pins.emplace_back(Object{{"content_id",Value(pin)},{"model",Value(Text(model,"id"))},
                        {"version",*core::Member(model,"version")}});
                }
                if (models.empty()) return;
                Set(graph,"models",Value(std::move(models)));
                Mapping slots;
                slots.Convert(graph);
                Object references;
                for (const auto& [family,values]:slots.values) {
                    const auto available=Members(source,family);
                    Array items;
                    for (const auto& [key,_]:values) {
                        const auto it=available.find(key);
                        if (it==available.end() && (family=="fields" || family=="objects" || family=="attributes")) return;
                        auto entry=it==available.end()?Value(Object{{"name",Value(key)}}):it->second;
                        Set(entry,"id",Value(key));
                        items.push_back(std::move(entry));
                    }
                    references.emplace_back(family,Value(std::move(items)));
                }
                const auto trigger=position?"population":action.empty()?"step":"action";
                Value asset(Object{{"trigger",Value(trigger)},{"action",Value(action)},
                    {"references",Value(std::move(references))},{"models",Value(std::move(pins))},
                    {"graph",std::move(graph)}});
                std::string title=action.empty()?"每步计算":action;
                if (position) {
                    Set(asset,"population",sub_detail::DecU64(position));
                    title+=" · "+std::to_string(position)+" · "+Text(container,"op");
                    if (!Text(container,"kind").empty()) title+=" · "+Text(container,"kind");
                }
                computation::IncludeDependencies(std::get<Object>(asset.data),*calculation,work);
                const auto encoded=authoring_schema::Json(asset);
                if (encoded.empty()) return;
                const auto digest=core::Sha256::HashPrefixedHex(encoded);
                if (!seen.insert(digest).second) return;
                Set(asset,"draft",*draft);
                Set(asset,"project",Value(Text(source,"title")));
                Set(asset,"title",Value(title));
                Set(asset,"content_id",Value(digest));
                assets.push_back(std::move(asset));
            };
            for (const auto& rule:rules) {
                const bool step=Text(rule,"activation")=="advance";
                const std::string action=step?std::string{}:Text(rule,"title");
                if (step) Set(source,"population",Value(Rows(rule,"population")));
                add(rule,action,0,Rows(rule,"model_lock"),0);
                Id position{};
                std::size_t offset=0;
                for (const auto& op:Rows(rule,"population")) {
                    add(op,action,++position,Rows(rule,"population_lock"),offset);
                    if (const auto* graph=core::Member(op,"computation")) offset+=Rows(*graph,"models").size();
                }
            }
        }
        return assets;
    }

    static bool Assemble(const Array& selection,const Array& library,ComputationPlan& plan,std::string& error) {
        const auto fail=[&](std::string issue){error=std::move(issue);return false;};
        if (selection.empty()) return true;
        if (Text(plan.proposal,"kind")!="blueprint") return fail("计算图需要一个通用世界定义");
        std::set<std::pair<std::string,Id>> touched;
        for (const auto& input:selection) {
            const auto* asset=Lookup(library,input);
            if (!asset) return fail("指定的计算图修订不可用，请重新选择来源");
            const auto* current=package::native::Scope::Current();
            if (!computation::AcceptsDependencies(*asset,current?*current:package::native::Dependencies{}))
                return fail("请先在作品中声明所选计算图使用的原生扩展及版本");
            const auto* origin=core::Member(*asset,"graph");
            if (!origin) return fail("来源没有可用的计算图");
            Mapping mapping;
            Value slots;
            if (!Bind(*asset,input,plan.proposal,mapping,slots,error)) return false;
            Value graph=*origin;
            mapping.Convert(graph);
            const auto mode=Text(input,"mode");
            if (!mode.empty() && mode!="append" && mode!="replace") return fail("计算图的接入方式应为 append 或 replace");
            auto* target=&plan.proposal;
            const auto action=core::Member(input,"action")?Text(input,"action"):Text(*asset,"action");
            if (!action.empty()) {
                auto* actions=Field(*target,"actions");
                auto* records=actions?std::get_if<Array>(&actions->data):nullptr;
                if (!records) return fail("目标作品中尚未定义计算行动 "+action);
                const auto at=std::find_if(records->begin(),records->end(),[&](const auto& item){return Text(item,"name")==action;});
                if (at==records->end()) return fail("找不到目标计算行动 "+action);
                target=&*at;
            }
            Id slot{};
            if (core::Member(input,"population")) {
                auto* population=Field(*target,"population");
                auto* rows=population?std::get_if<Array>(&population->data):nullptr;
                if (!rows || !sub_detail::ReadU64Json(input,"population",slot) || !slot || slot>rows->size())
                    return fail("请指定有效的对象变化位置");
                target=&(*rows)[static_cast<std::size_t>(slot-1)];
                const auto operation=Text(*target,"op");
                if (operation!="spawn" && operation!="materialize" && operation!="evolve")
                    return fail("该对象变化没有可接入的计算位置");
            }
            const auto trigger=slot?"population":action.empty()?"step":"action";
            if (Text(*asset,"trigger")!=trigger) return fail("目标计算位置应与来源同属每步计算、行动或逐对象计算");
            if (!touched.emplace(action,slot).second && mode=="replace")
                return fail("不能覆盖本次规划中刚接入的计算图");
            auto* prior=Field(*target,"computation");
            if (mode=="replace" && !prior) return fail("这个位置没有可替换的计算图");
            const auto before=prior?Rows(*prior,"bindings").size():0;
            if (!prior || mode=="replace") Set(*target,"computation",std::move(graph));
            else if (!Append(*prior,graph,error)) return false;
            Object details{{"content_id",Value(Text(input,"content_id"))},{"source",Value(Text(*asset,"project"))},
                {"draft",*core::Member(*asset,"draft")},{"trigger",Value(trigger)},{"action",Value(action)},
                {"prefix",Value(mapping.prefix)},{"mode",Value(mode=="replace"?"replace":"append")},
                {"prior_bindings",sub_detail::DecU64(before)},{"mapping",std::move(slots)},
                {"models",*core::Member(*asset,"models")}};
            if (slot) details.emplace_back("population",sub_detail::DecU64(slot));
            const auto summary=(mode=="replace"?"替换计算图 · ":"复用计算图 · ")+Text(*asset,"project")+" / "+Text(*asset,"title");
            plan.operations.emplace_back(Object{{"kind",Value("graph")},{"trigger",Value(action)},
                {"summary",Value(summary)},{"details",Value(std::move(details))}});
        }
        return true;
    }
};

} // namespace worldloom::apps::authoring
