#pragma once

#include "../worldloom-runtime/observation.hpp"
#include "../worldloom-runtime/spatial_neighbors.hpp"
#include "../worldloom-runtime/typed_expression.hpp"
#include <worldloom/core/operation_progress.hpp>
#include <chrono>
#include <cmath>
#include <limits>

namespace worldloom::apps::reading {

using namespace core;
using namespace kernel;
using sub_detail::DecU64;
using sub_detail::ReadU64Json;
using blueprint_play::observation::ViewQuery;

inline std::string Text(const Value& row,const char* key) {
    return ViewQuery::ReadText(row,key);
}

inline bool Error(std::string& diagnostic,std::string reason) {
    diagnostic=std::move(reason);
    return false;
}

inline Value QueryDescriptor(const package::DefinitionRuntimeSession::QueryOption& selection) {
    const auto& spec=selection.contract;
    const auto& ref=selection.model;
    const auto kind=spec.kind==PropertyValueKind::SIGNED_INTEGER?"int":
        spec.kind==PropertyValueKind::UNSIGNED_INTEGER?"uint":spec.kind==PropertyValueKind::REAL?"real":
        spec.kind==PropertyValueKind::BOOLEAN?"bool":spec.kind==PropertyValueKind::TEXT?"text":"none";
    Value::Object result{{"model_id",Value(ref.resource.id)},{"authority",Value(ref.resource.authority)},
        {"content_id",Value(ref.content_id)},{"version",Value(ref.version)},{"query_id",Value(spec.id)},
        {"meaning",Value(spec.meaning)},{"unit",Value(spec.unit)},{"kind",Value(kind)}};
    if (selection.binding) {
        result.emplace_back("capability_id",Value(selection.binding->id));
        result.emplace_back("binding",package::native_definition_detail::QueryBindingValue(*selection.binding));
    }
    return Value(std::move(result));
}

inline bool Types(const RuntimeWorld& scene,const WorldSnapshot& state,const Value& query,
                  Value::Object& result,std::string& issue,const std::atomic_bool* cancelled) {
    u64 object{},limit=32;
    if ((Member(query,"entity_id") && (!ReadU64Json(query,"entity_id",object) || !object)) ||
        (Member(query,"limit") && (!ReadU64Json(query,"limit",limit) || !limit || limit>512)))
        return Error(issue,"请指定有效的对象编号和 1 到 512 的显示数量");
    Value::Array versions;
    if (scene.rule_bridge && scene.rule_bridge->semantics &&
        !computation::DescribeTypes(*scene.rule_bridge->semantics,state,scene.rule_bridge->Categories(),
            object,limit,versions,issue,cancelled)) return false;
    result.emplace_back("types",Value(std::move(versions)));
    return true;
}

inline void DescribeModels(const RuntimeWorld& scene,Value::Object& result) {
    if (!scene.definition_session) return;
    Value::Array options;
    for (const auto& choice:scene.definition_session->QueryOptions()) options.push_back(QueryDescriptor(choice));
    if (!options.empty()) result.emplace_back("model_queries",Value(std::move(options)));
}

inline bool ObserveModel(const RuntimeWorld& scene,const WorldSnapshot& snapshot,const Value& request,
                         Value::Object& result,std::string& issue) {
    const auto* runtime=scene.definition_session.get();
    if (!runtime) return Error(issue,"请选择声明了查询的世界包");
    const auto* spec=Member(request,"query");
    if (!spec) return Error(issue,"请从 model_queries 选择模型与查询");
    const auto id=Text(*spec,"model_id"),content=Text(*spec,"content_id"),name=Text(*spec,"query_id");
    const auto capability=Text(*spec,"capability_id");
    const auto options=runtime->QueryOptions();
    const auto match=std::find_if(options.begin(),options.end(),[&](const auto& entry){
        return entry.model.resource.id==id && entry.model.content_id==content && entry.contract.id==name &&
            (entry.binding?capability==entry.binding->id:capability.empty()) &&
            (!Member(*spec,"version") || Text(*spec,"version")==entry.model.version) &&
            (!Member(*spec,"authority") || Text(*spec,"authority")==entry.model.resource.authority);
    });
    if (match==options.end()) return Error(issue,"选择的模型版本或能力绑定不属于当前世界");
    PersistentIdentity subject{runtime->WorldDefinition().authority};
    if ((Member(request,"entity_id") && !ReadU64Json(request,"entity_id",subject.value)) ||
        !snapshot.HasEntity(subject)) return Error(issue,"请选择已存在的查询对象");
    std::shared_ptr<const package::WorldModelQueryResult> observation;
    std::shared_ptr<const package::NativeCapabilityQueryResult> projected;
    if (match->binding) {
        if (runtime->QueryCapability(capability,subject,&projected,&issue)!=ErrorCode::SUCCESS || !projected || !projected->native)
            return Error(issue,issue.empty()?"未能读取绑定能力":issue);
        observation=projected->native;
    } else if (runtime->Query(match->model,subject,name,&observation,&issue)!=ErrorCode::SUCCESS || !observation)
        return Error(issue,issue.empty()?"模型查询未能完成":issue);
    if (observation->revision!=snapshot.revision || observation->time!=snapshot.time)
        return Error(issue,"模型读取时世界修订已改变");
    const auto& answer=*observation;
    const auto state=answer.knowledge==package::WorldModelKnowledge::KNOWN?"known":
        answer.knowledge==package::WorldModelKnowledge::UNKNOWN?"unknown":"unsupported";
    auto descriptor=QueryDescriptor(*match);
    auto& body=std::get<Value::Object>(descriptor.data);
    body.emplace_back("knowledge",Value(state));
    body.emplace_back("entity_id",Value(std::to_string(subject.value)));
    body.emplace_back("source",Value(answer.source));
    body.emplace_back("reason",Value(answer.reason));
    body.emplace_back("revision",Value(FormatRevisionU64(answer.revision)));
    body.emplace_back("world_time",Value(std::to_string(answer.time)));
    if (projected) {
        if (projected->value) body.emplace_back("value",*projected->value);
        body.emplace_back("check_id",Value(projected->check_id));
    } else if (answer.value) body.emplace_back("value",sub_detail::PropToJson(*answer.value));
    result.emplace_back("model_reading",std::move(descriptor));
    return true;
}

struct Metric {
    std::string id,method;
    u32 field{};
};

struct Statistic {
    u64 count{};
    double mean{},second{},low{},high{},sum{},compensation{};
    std::optional<i64> exact{0};

    bool Include(const PropertyValue* value,const std::string& method) {
        if (method=="count") {++count;return true;}
        if (!value || !value->IsPresent()) return true;
        if (method=="present") {++count;return true;}
        const auto& raw=value->StorageValue();
        if (method=="true_count") {
            const auto* flag=std::get_if<bool>(&raw);
            if (!flag) return false;
            if (*flag) ++count;
            return true;
        }
        double number{};
        if (const auto* n=std::get_if<i64>(&raw)) {
            number=static_cast<double>(*n);
            if (exact) {
                if ((*n>0 && *exact>(std::numeric_limits<i64>::max)()-*n) ||
                    (*n<0 && *exact<(std::numeric_limits<i64>::min)()-*n)) exact.reset();
                else *exact+=*n;
            }
        } else {
            exact.reset();
            if (const auto* real=std::get_if<f64>(&raw)) number=*real;
            else if (const auto* positive=std::get_if<u64>(&raw)) number=static_cast<double>(*positive);
            else return false;
        }
        if (!count) low=high=number;
        low=(std::min)(low,number);high=(std::max)(high,number);
        const double delta=number-mean;
        mean+=delta/static_cast<double>(++count);
        second+=delta*(number-mean);
        const auto y=number-compensation;
        const auto next=sum+y;
        compensation=(next-sum)-y;
        sum=next;
        return std::isfinite(mean) && std::isfinite(sum) && std::isfinite(second);
    }

    Value Result(const std::string& method) const {
        if (method=="present" || method=="count" || method=="true_count") return DecU64(count);
        if (!count) return {};
        if (method=="sum" && exact) {
            if (*exact>computation::typed::exact || *exact< -computation::typed::exact) return Value(std::to_string(*exact));
            return sub_detail::DecI64(*exact);
        }
        const auto result=method=="min"?low:method=="max"?high:method=="sum"?sum:method=="mean"?mean:
            std::sqrt((std::max)(0.,second/static_cast<double>(count)));
        return computation::typed::ToJson(PropertyValue(result));
    }
};

struct Group {
    Value key;
    bool present{};
    u64 size{};
    std::vector<Statistic> stats;
};

struct Grouping {
    bool category{};
    u32 field{};
    std::vector<Metric> operations;
    std::map<std::string,Group> bins;

    bool Read(const Value& query,const RuntimeWorld& session,const auto& allowed,std::string& issue) {
        const auto* items=Member(query,"measures");
        const auto* list=items?std::get_if<Value::Array>(&items->data):nullptr;
        if (!list || list->empty() || list->size()>32) return Error(issue,"请声明 1 至 32 项统计量");
        if (Member(query,"group_by")) {
            category=Text(query,"group_by")=="category";
            u64 id{};
            if (!category && (!ReadU64Json(query,"group_by",id) || !id || !std::in_range<u32>(id) ||
                !allowed(static_cast<u32>(id)))) return Error(issue,"请选择可读取的分组属性或 category");
            field=static_cast<u32>(id);
        }
        std::set<std::string> names;
        for (const auto& item:*list) {
            auto& metric=operations.emplace_back();
            metric.method=Text(item,"op");metric.id=Text(item,"id");
            if (metric.id.empty() || !ValidUtf8(metric.id,96) || !names.insert(metric.id).second)
                return Error(issue,"统计量的名称需要唯一");
            if (metric.method=="count") {
                if (Member(item,"field_id")) return Error(issue,"count 统计对象总数，统计非空属性请用 present");
                continue;
            }
            u64 id{};
            if (!ReadU64Json(item,"field_id",id) || !std::in_range<u32>(id) || !allowed(static_cast<u32>(id)))
                return Error(issue,"统计量需要当前视角有权读取的属性");
            metric.field=static_cast<u32>(id);
            const auto& kind=session.field_defs.at(metric.field).kind;
            if (metric.method=="present" || (metric.method=="true_count" && kind=="bool")) continue;
            if ((kind!="int" && kind!="real" && kind!="uint") || (metric.method!="sum" && metric.method!="mean" &&
                metric.method!="min" && metric.method!="max" && metric.method!="deviation"))
                return Error(issue,"统计方法与所选属性的类型不匹配");
        }
        if (!category && !field) bins[""].stats.resize(operations.size());
        return true;
    }

    bool Include(const auto& properties,const std::string& label,std::string& issue) {
        std::string key;
        Value classification;
        bool present=false;
        if (category) {classification=Value(label);present=true;}
        else if (field) {
            if (const auto at=properties.find(field);at!=properties.end()) {
                classification=ClientValue(at->second);
                present=true;
            }
        }
        if (present && SerializeCanonicalJson(classification,key)!=JsonError::NONE) return Error(issue,"分组属性无法表示");
        auto& bin=bins[key];
        if (!bin.size) {
            bin.present=present;
            bin.key=std::move(classification);
            bin.stats.resize(operations.size());
        }
        ++bin.size;
        for (std::size_t i=0;i<operations.size();++i) {
            const auto& metric=operations[i];
            const auto at=properties.find(metric.field);
            if (!bin.stats[i].Include(at==properties.end()?nullptr:&at->second,metric.method))
                return Error(issue,"统计量「"+metric.id+"」读取到类型不符或数值溢出的值");
        }
        return true;
    }

    Value Row(const Group& bin) const {
        Value::Object values;
        for (std::size_t i=0;i<operations.size();++i)
            values.emplace_back(operations[i].id,bin.stats[i].Result(operations[i].method));
        return Value(Value::Object{{"key",bin.key},{"present",Value(bin.present)},
            {"objects",DecU64(bin.size)},{"values",Value(std::move(values))}});
    }
};


struct ReadSet {
    using Clock=std::chrono::steady_clock;
    struct Row {u64 id;std::string text;};
    Clock::time_point expires;
    std::string signature,owner,epoch,name;
    std::vector<Row> rows;
    std::size_t bytes{};
    u64 visible{},matched{},revision{},origin_revision{};
    WorldTime time{};
    Value local_times;
    std::weak_ptr<const HostRuleRuntimeBridge> program;
    const WorldRuntime* source{};
    static constexpr std::size_t page_bytes=1536*1024;
    static constexpr std::size_t cache_bytes=96*1024*1024;
    static constexpr auto duration=std::chrono::seconds(120);

    bool Add(u64 id,const Value& row,std::string& issue) {
        std::string data;
        if (SerializeCanonicalJson(row,data)!=JsonError::NONE || data.size()>page_bytes)
            return Error(issue,"单项记录超过可交付范围，请缩小属性范围");
        bytes+=data.size()+sizeof(Row);
        if (bytes>cache_bytes) return Error(issue,"固定读取超出驻留空间，请限制对象或字段范围，或选择 live 逐页读取");
        rows.push_back({id,std::move(data)});
        return true;
    }
    bool Read(u64 after,u64 limit,Value::Array& items,u64& last,bool& more,std::string& issue) const {
        const auto first=std::upper_bound(rows.begin(),rows.end(),after,[](u64 number,const Row& row){return number<row.id;});
        std::size_t size{};
        more=false;
        for (auto it=first;it!=rows.end();++it) {
            if (items.size()>=limit || size+it->text.size()>page_bytes) {more=true;break;}
            if (ParseJson(it->text,items.emplace_back())!=JsonError::NONE) return Error(issue,"不能读取该批次");
            size+=it->text.size();
            last=it->id;
        }
        return true;
    }
};

class Reads {
    std::map<std::string,std::shared_ptr<const ReadSet>> entries_;
    std::size_t bytes_{};
    u64 sequence_{};
    void Release(std::map<std::string,std::shared_ptr<const ReadSet>>::iterator at) {
        bytes_-=at->second->bytes;
        entries_.erase(at);
    }
public:
    void Reclaim() {
        const auto now=ReadSet::Clock::now();
        for (auto it=entries_.begin();it!=entries_.end();) {
            if (it->second->expires<=now) {auto old=it++;Release(old);}
            else ++it;
        }
    }
    std::string Keep(const std::shared_ptr<ReadSet>& set) {
        Reclaim();
        if (set->bytes>ReadSet::cache_bytes) return {};
        while (bytes_+set->bytes>ReadSet::cache_bytes || entries_.size()>=256) {
            const auto it=std::min_element(entries_.begin(),entries_.end(),[](const auto& x,const auto& y){
                return x.second->expires<y.second->expires;
            });
            if (it==entries_.end()) return {};
            Release(it);
        }
        set->expires=ReadSet::Clock::now()+ReadSet::duration;
        auto key=Sha256::HashPrefixedHex(set->signature+"@"+std::to_string(set->revision)+"/"+
            std::to_string(++sequence_)+"/"+std::to_string(set->expires.time_since_epoch().count()));
        entries_.insert_or_assign(key,set);
        bytes_+=set->bytes;
        return key;
    }
    std::shared_ptr<const ReadSet> Open(const std::string& id,std::string_view signature,
                                      std::string_view epoch,const RuntimeWorld& world) {
        Reclaim();
        const auto at=entries_.find(id);
        if (at==entries_.end()) return {};
        const auto& record=*at->second;
        if (record.signature!=signature || record.epoch!=epoch || record.source!=world.ActiveRuntime() ||
            record.program.lock()!=world.rule_bridge || record.origin_revision>world.ActiveRuntime()->GetRevision()) return {};
        return at->second;
    }
    void Clear() {entries_.clear();bytes_=0;}
};

inline std::string ViewEpoch(const RuntimeWorld& session,const WorldSnapshot& state,
    const blueprint_play::Role* observer,bool author) {
    Value::Array key{Value(std::to_string(session.ActiveRuntime()->GetDefinitionVersion())),
        Value(observer?observer->id:""),Value(observer?observer->memory_scope:"")};
    if (!author && (session.definition_session || (observer && observer->vision))) {
        std::string observed;
        for (const auto& [id,_]:state.entities) {
            observed+=std::to_string(id.value);
            observed.push_back('/');
        }
        key.emplace_back(Sha256::HashPrefixedHex(observed));
    }
    std::string id;
    if (CanonicalJsonSha256Hex(Value(std::move(key)),id)!=JsonError::NONE) return {};
    return id;
}

inline std::set<u64> Neighbors(const RuntimeWorld& session,const WorldSnapshot& state,const ViewQuery& query) {
    std::set<u64> result;
    const auto* graph=state.relations.Get();
    if (!query.adjacent || !graph || !state.HasEntity(PersistentIdentity{query.adjacent->entity})) return result;
    for (const auto& [id,fact]:graph->facts) {
        if (RelationModel::Query(*graph,id,state.time).status!=RelationQueryStatus::ACTIVE) continue;
        const auto& spec=*query.adjacent;
        if (!spec.label.empty() && blueprint_play::RelationLabel(session,fact)!=spec.label) continue;
        u64 source{},target{};
        for (const auto& part:fact.spec.endpoints) {
            if (part.role_id==1) source=part.entity.value;
            if (part.role_id==2) target=part.entity.value;
        }
        if (!state.HasEntity(PersistentIdentity{source}) || !state.HasEntity(PersistentIdentity{target})) continue;
        if (spec.direction!="out" && target==spec.entity) result.insert(source);
        if (spec.direction!="in" && source==spec.entity) result.insert(target);
    }
    return result;
}

inline bool Populate(ReadSet& result,const RuntimeWorld& world,const WorldSnapshot& state,
                     const Value& query,const std::string& op,bool author,const blueprint_play::Role* role,
                     const blueprint_play::Perception& sight,bool live,u64 after,u64 limit,
                     const std::atomic_bool* cancelled,std::string& issue,bool measure_only=false) {
    result.time=state.time;
    result.revision=state.revision;
    if (world.Timeline()) result.local_times=world.LocalTimes(state.time);
    const auto include=[&](u64 id) {
        return !measure_only && (!live || (id>after && result.rows.size()<=limit && result.bytes<2*ReadSet::page_bytes));
    };
    const auto progress=[&](u64 index,u64 size) {
        if (cancelled && cancelled->load()) return Error(issue,"查询已取消");
        if (index && !(index%128)) OperationProgress::Report("读取对象与关系",index,size);
        return true;
    };
    if (op=="relations") {
        result.name="relations";
        const auto* graph=state.relations.Get();
        if (!graph) return true;
        u64 subject{},other{},type{};
        const auto label=Text(query,"label");
        const auto direction=Member(query,"direction")?Text(query,"direction"):"both";
        const auto phase=Member(query,"stage")?Text(query,"stage"):"active";
        if (phase!="active" && ((!author && (!sight.Scheduled() || (phase!="scheduled" && phase!="open"))) || (phase!="scheduled" && phase!="open" && phase!="expired" &&
            phase!="cancelled" && phase!="closed" && phase!="all"))) return Error(issue,"当前视角无法选择这个关系阶段");
        if ((Member(query,"entity_id") && (!ReadU64Json(query,"entity_id",subject) || !subject)) ||
            (Member(query,"other_id") && (!subject || !ReadU64Json(query,"other_id",other) || !other)) ||
            (Member(query,"type_id") && (!ReadU64Json(query,"type_id",type) || !type)) ||
            (direction!="both" && direction!="out" && direction!="in") || (!subject && direction!="both"))
            return Error(issue,"关系查询需要有效的对象编号、类型或方向");
        u64 scanned{};
        for (const auto& [id,fact]:graph->facts) {
            if (!progress(++scanned,graph->facts.size())) return false;
            if (phase=="open" ? !RelationTerm::Open(fact,state.time) :
                phase!="all" && RelationTerm::Stage(fact,state.time)!=phase) continue;
            bool disclosed=true,match=!subject,related=!other;
            for (const auto& endpoint:fact.spec.endpoints) {
                if (!state.HasEntity(endpoint.entity)) {disclosed=false;break;}
                if (subject==endpoint.entity.value && (direction=="both" || (direction=="out" && endpoint.role_id==1) ||
                    (direction=="in" && endpoint.role_id==2))) match=true;
                if (other==endpoint.entity.value) related=true;
            }
            if (!disclosed) continue;
            ++result.visible;
            if ((type && type!=fact.spec.type.type_id) || !match || !related) continue;
            const auto name=blueprint_play::RelationLabel(world,fact);
            if (!label.empty() && label!=name) continue;
            ++result.matched;
            if (!include(id.value)) continue;
            Value::Array endpoints;
            for (const auto& endpoint:fact.spec.endpoints) endpoints.emplace_back(Value::Object{
                {"role_id",DecU64(endpoint.role_id)},{"entity_id",Value(std::to_string(endpoint.entity.value))}});
            Value::Object attributes;
            for (const auto& [key,value]:fact.spec.attributes) attributes.emplace_back(std::to_string(key),ClientValue(value));
            Value::Object row{{"relation_id",Value(std::to_string(id.value))},{"label",Value(name)},
                {"type_id",DecU64(fact.spec.type.type_id)},{"endpoints",Value(std::move(endpoints))},
                {"attributes",Value(std::move(attributes))}};
            RelationTerm::Describe(row,fact,state.time,state.relations.Get());
            if (author) {
                row.emplace_back("created_revision",Value(std::to_string(fact.created.revision)));
                row.emplace_back("created_by",DecU64(fact.created.rule_id));
                if (fact.closed) row.emplace_back("closed_revision",Value(std::to_string(fact.closed->revision)));
            }
            if (!result.Add(id.value,Value(std::move(row)),issue)) return false;
        }
        return true;
    }

    const bool summarize=op=="aggregate";
    result.name=summarize?"groups":"entities";
    ViewQuery filter;
    if (const auto* conditions=Member(query,"filter")) {
        if (!filter.Read(*conditions,issue)) return false;
        if (filter.rule || filter.space || Member(*conditions,"limit") || Member(*conditions,"after") ||
            Member(*conditions,"link_limit") || Member(*conditions,"link_after"))
            return Error(issue,"filter 只接受对象和属性条件，分页请使用外层游标和 limit");
    }
    bool retired=false;
    if (Member(query,"retired") && !common_detail::ReadBool(query,"retired",retired))
        return Error(issue,"retired 应为开关");
    const auto known=[&](u32 number) {
        const auto field=world.field_defs.find(number);
        if (field==world.field_defs.end() || (!world.definition_session && population::Internal(number))) return false;
        if (author) return true;
        if (field->second.visibility=="public" && sight.Field(number)) return true;
        return std::any_of(state.entities.begin(),state.entities.end(),[&](const auto& item){
            return (world.definition_session || (role && item.first.value==role->actor)) && item.second.fields.contains(number);
        });
    };
    for (const auto id:filter.fields) if (!known(id)) return Error(issue,"属性不在当前视图中");
    for (const auto& test:filter.conditions) {
        if (!known(test.field)) return Error(issue,"属性条件引用了当前视图以外的字段");
        if (test.operation=="present" || test.operation=="absent") continue;
        PropertyValue expected;
        const auto& kind=world.field_defs.at(test.field).kind;
        if (!sub_detail::JsonToProp(kind,test.value,expected) ||
            ((kind=="bool" || kind=="text") && test.operation!="eq" && test.operation!="ne"))
            return Error(issue,"属性条件的比较方式或类型无效");
    }
    const bool nearby=op=="neighbors" || (summarize && Member(query,"space"));
    std::map<u64,std::pair<u64,double>> distances;
    if (nearby) {
        const auto* spec=Member(query,"space");
        u64 anchor{};
        if (!spec || !ReadU64Json(query,"entity_id",anchor) || !anchor || live || Member(query,"retired"))
            return Error(issue,"空间查询需要固定边界、中心对象和空间定义");
        spatial::Neighborhood neighborhood;
        if (!neighborhood.Read(*spec,issue)) return false;
        std::map<u32,std::string> visible;
        for (const auto& [id,field]:world.field_defs) if (known(id)) visible.emplace(id,field.kind);
        if (!neighborhood.References(visible,issue)) return false;
        spatial::SpatialIndex index;
        std::vector<spatial::Match> ordered;
        if (!index.Build(neighborhood,state,issue) || !index.Find(state,PersistentIdentity{anchor},ordered,issue))
            return false;
        u64 position{};
        for (const auto& item:ordered) distances.emplace(item.entity,std::make_pair(++position,item.distance));
    }
    const auto neighbors=Neighbors(world,state,filter);
    Grouping grouping;
    if (summarize && !grouping.Read(query,world,known,issue)) return false;
    std::size_t scanned{};
    for (const auto& [entity,item]:state.entities) {
        if (!progress(++scanned,state.entities.size())) return false;
        const auto label=world.entity_labels.find(entity);
        const bool born=!world.definition_session && entity.value>=population::first_identity;
        const bool gone=!world.definition_session && ((label!=world.entity_labels.end() && label->second.retired) ||
            population::Retired(item));
        if (!author && gone) continue;
        ++result.visible;
        if (Member(query,"retired") && retired!=gone) continue;
        if (nearby && (gone || !distances.contains(entity.value))) continue;
        auto title=label==world.entity_labels.end() ? std::string{}:label->second.name;
        auto category=label==world.entity_labels.end() ? std::string{}:label->second.category;
        if (born && population::Generated(item)) {
            title=population::Text(item,population::label_field);
            category=population::Text(item,population::category_field);
        }
        if (world.definition_session && !author) {
            const auto displayed=[&](u32 property) {
                const auto it=item.fields.find(property);
                const auto* value=it==item.fields.end()?nullptr:std::get_if<std::string>(&it->second.StorageValue());
                return value?*value:std::string{};
            };
            title=displayed(package::ObjectMetadata::Name);
            category=displayed(package::ObjectMetadata::ClassTag);
        }
        const auto readable=[&](u32 id) {
            return author || world.definition_session || (role && role->actor==entity.value) ||
                (world.field_defs.at(id).visibility=="public" && sight.Field(id));
        };
        if (!filter.MatchesObject(entity.value,title,category,born,neighbors) ||
            !filter.MatchesFields(world,item.fields,readable)) continue;
        ++result.matched;
        if (summarize) {
            if (grouping.field && !readable(grouping.field)) {--result.matched;continue;}
            if (!grouping.Include(item.fields,category,issue)) return false;
            continue;
        }
        if (!include(entity.value)) continue;
        Value::Object properties;
        for (const auto& [field,value]:item.fields) if ((world.definition_session || !population::Internal(field)) &&
            (filter.fields.empty() || filter.fields.contains(field))) properties.emplace_back(std::to_string(field),ClientValue(value));
        Value::Object row{{"entity_id",Value(std::to_string(entity.value))},{"fields",Value(std::move(properties))},
            {"retired",Value(gone)},{"generated",Value(born)}};
        if (author && born) row.emplace_back("birth_id",Value(population::BirthId(item)));
        if (!title.empty()) row.emplace_back("name",Value(std::move(title)));
        if (!category.empty()) row.emplace_back("category",Value(std::move(category)));
        u64 order=entity.value;
        if (nearby) {
            const auto [rank,distance]=distances.at(entity.value);
            order=rank;
            row.emplace_back("distance",computation::typed::ToJson(PropertyValue(distance)));
            row.emplace_back("rank",DecU64(rank));
        }
        if (!result.Add(order,Value(std::move(row)),issue)) return false;
    }
    if (nearby && !summarize)
        std::sort(result.rows.begin(),result.rows.end(),[](const auto& a,const auto& b) {return a.id<b.id;});
    u64 sequence{};
    for (const auto& [_,group]:grouping.bins) if (!result.Add(++sequence,grouping.Row(group),issue)) return false;
    return true;
}


struct Page {
    std::string cursor,revision;
    WorldTime time{};
    Value::Object rows;
    std::string reason;
    bool conflict{};

    bool Read(Reads& cache,const RuntimeWorld& live,const RuntimeWorld& scene,const WorldSnapshot& state,
              const Value& query,const std::string& op,const std::string& signature,const std::string& source,
              const std::string& expected,bool author,const blueprint_play::Role* observer,
              const blueprint_play::Perception& sight,const std::atomic_bool* cancelled) {
        const auto fail=[&](std::string text,bool stale=false) {
            conflict=stale;
            return Error(reason,std::move(text));
        };
        const auto consistency=Member(query,"consistency")?Text(query,"consistency"):"pinned";
        const bool follow=consistency=="live";
        if (consistency!="pinned" && !follow) return fail("consistency 可选 pinned 或 live");
        if (follow && (source=="checkpoint" || op=="aggregate" || op=="neighbors"))
            return fail("按分组、距离或历史边界读取时请使用 pinned");
        u64 count=128u;
        if (Member(query,"limit") && (!ReadU64Json(query,"limit",count) || !count || count>512))
            return fail("每批交付 1 至 512 行");
        if (signature.empty()) return fail("无法固定查询所需的上下文");
        const auto epoch=ViewEpoch(scene,state,observer,author);
        if (epoch.empty()) return fail("无法确定当前的对象视野");
        const std::string prefix=follow?"live/":source=="checkpoint"?"history/":source=="trial"?"trial/":"pin/";
        u64 first{};
        std::string token;
        std::shared_ptr<const ReadSet> dataset;
        std::shared_ptr<ReadSet> fresh;
        if (Member(query,"cursor")) {
            const auto value=Text(query,"cursor");
            const auto slash=value.rfind('/');
            if (!value.starts_with(prefix) || slash==value.npos || slash<=prefix.size() ||
                !ParseRevisionU64(std::string_view(value).substr(slash+1),first) || !first)
                return fail("请使用此查询返回的游标");
            token=value.substr(prefix.size(),slash-prefix.size());
            if (follow) {
                if (token!=signature) return fail("实时读取的条件、视角或定义已变化",true);
            } else {
                dataset=cache.Open(token,signature,epoch,live);
                if (!dataset) return fail("固定读取已过期、已释放或视野发生变化，请清除 cursor 重新读取",true);
                if (expected!="0" && expected!=FormatRevisionU64(dataset->revision))
                    return fail("续读需要首次查询使用的修订",true);
            }
        }
        if (!dataset) {
            if (expected!="0" && expected!=FormatRevisionU64(state.revision))
                return fail("读取基线已变化，请重新选择修订",true);
            fresh=std::make_shared<ReadSet>();
            fresh->signature=signature;
            fresh->epoch=epoch;
            fresh->source=live.ActiveRuntime();
            fresh->origin_revision=live.ActiveRuntime()->GetRevision();
            fresh->program=live.rule_bridge;
            if (!Populate(*fresh,scene,state,query,op,author,observer,sight,follow,first,count,cancelled,reason)) return false;
            dataset=fresh;
        }
        if (cancelled && cancelled->load()) return fail("查询已取消",true);
        Value::Array items;
        u64 last{};
        bool more{};
        if (!dataset->Read(first,count,items,last,more,reason)) return false;
        if (more) {
            if (follow) token=signature;
            else if (fresh) token=cache.Keep(fresh);
            if (token.empty()) return fail("无法保留固定读取，请缩小读取范围",true);
            cursor=prefix+token+"/"+FormatRevisionU64(last);
        }
        revision=FormatRevisionU64(dataset->revision);
        time=dataset->time;
        const auto delivered=items.size();
        rows={{"world_key",Value(live.world_key)},{"title",Value(scene.title)},
            {"world_time",Value(std::to_string(time))},{"revision",Value(revision)},
            {"source",Value(source)},{"consistency",Value(consistency)},
            {"order",Value(op=="aggregate"?"group_key":op=="neighbors"?"distance_then_identity":"identity")},{"complete",Value(!more)},
            {"visible",DecU64(dataset->visible)},{"matched",DecU64(dataset->matched)},
            {"delivered",DecU64(delivered)},{dataset->name,Value(std::move(items))}};
        if (op=="aggregate") rows.emplace_back("group_count",DecU64(dataset->rows.size()));
        if (!std::holds_alternative<std::monostate>(dataset->local_times.data)) rows.emplace_back("local_times",dataset->local_times);
        if (more && !follow) {
            const auto seconds=std::chrono::duration_cast<std::chrono::seconds>(
                dataset->expires-ReadSet::Clock::now()).count();
            rows.emplace_back("remaining_seconds",sub_detail::DecI64((std::max<i64>)(0,seconds)));
        }
        return true;
    }
};

} // namespace worldloom::apps::reading
