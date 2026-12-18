#pragma once

#include "../worldloom-runtime/player_runtime.hpp"
#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace worldloom::apps::causal {

// Each read belongs either to the action's starting state or to a producer
// inside that same action. Do not cross an unrecorded revision to find a writer.
class Explanation {
    using Value=core::Value;
    using u64=core::u64;
    using Object=Value::Object;
    using Array=Value::Array;
    struct Key {
        u64 revision{},entity{},field{};
        std::string binding{};
        u64 population{};
        auto operator<=>(const Key&) const=default;
    };
    using Event=HostEventAuditRecord;
    using History=std::map<u64,Event>;
    const History& history_;
    std::size_t capacity_{};
    u64 depth_{};
    bool clipped_{};
    Array nodes_;
    std::map<Key,std::size_t> index_;
    std::deque<std::pair<Key,u64>> pending_;
    std::map<Key,const HostFieldChangeDetail*> changes_;
    std::map<Key,const Value*> writers_;
    std::map<Key,std::vector<const Value*>> contributions_;
    std::map<std::pair<u64,u64>,const Value*> births_;
    std::map<u64,u64> previous_;
    std::size_t edges_{};

    static std::string Text(const Value& row,const char* name) {
        const auto* value=core::Member(row,name);
        const auto* text=value ? std::get_if<std::string>(&value->data) : nullptr;
        return text ? *text : std::string{};
    }

    static u64 Number(const Value& row,const char* name) {
        u64 out{};
        return sub_detail::ReadU64Json(row,name,out) ? out : 0;
    }

    static const Array& Rows(const Value& row,const char* name) {
        static const Array empty;
        const auto* value=core::Member(row,name);
        const auto* array=value ? std::get_if<Array>(&value->data) : nullptr;
        return array ? *array : empty;
    }

    void Index(u64 revision) {
        while (revision) {
            const auto found=history_.find(revision);
            if (found==history_.end()) break;
            const auto& event=found->second;
            for (const auto& field:event.field_changes)
                changes_.emplace(Key{revision,field.entity_id,field.field_id},&field);
            for (const auto& object:event.population_changes)
                if (Text(object,"change")=="created") births_.emplace(std::make_pair(revision,Number(object,"entity_id")),&object);
            for (const auto& calc:event.computations) {
                bool enabled{},candidate{};
                if (core::common_detail::ReadBool(calc,"candidate",candidate) && candidate) {
                    writers_.emplace(Key{revision,Number(calc,"entity"),Number(calc,"field"),Text(calc,"id"),
                        Number(calc,"population")},&calc);
                    continue;
                }
                if (!core::common_detail::ReadBool(calc,"executed",enabled) || !enabled) continue;
                if (core::Member(calc,"law")) {
                    contributions_[Key{revision,Number(calc,"entity"),Number(calc,"field")}].push_back(&calc);
                    continue;
                }
                if (core::Member(calc,"extension")) {
                    for (const auto& write:Rows(calc,"writes"))
                        writers_.emplace(Key{revision,Number(write,"entity"),Number(write,"field")},&calc);
                    continue;
                }
                const auto entity=Number(calc,"entity");
                writers_.emplace(Key{revision,entity,Number(calc,"field")},&calc);
                if (const auto* adaptive=core::Member(calc,"adaptation");adaptive && Text(*adaptive,"status")=="updated") {
                    const auto associate=[&](u64 field) {
                        const Key key{revision,entity,field};
                        if (field && changes_.contains(key)) writers_.emplace(key,&calc);
                    };
                    associate(Number(*adaptive,"revision_field"));
                    associate(Number(*adaptive,"consumed_field"));
                    for (const auto& term:Rows(*adaptive,"terms")) associate(Number(term,"field"));
                }
            }
            u64 prior{};
            if (!core::ParseJsonInteger(event.prior_revision,prior) || prior>=revision) break;
            previous_.emplace(revision,prior);
            revision=prior;
        }
    }

    u64 Before(u64 revision) const {
        const auto it=previous_.find(revision);
        return it==previous_.end()?0:it->second;
    }

    std::size_t Plan(const Key& key,u64 depth) {
        if (const auto found=index_.find(key);found!=index_.end()) return found->second;
        if (nodes_.size()>=capacity_ || depth>depth_) {
            clipped_=true;
            return 0;
        }
        nodes_.emplace_back();
        const auto n=nodes_.size();
        index_.emplace(key,n);
        pending_.emplace_back(key,depth);
        return n;
    }

    void Connect(Array& inputs,const std::string& port,u64 revision,u64 entity,u64 field,
                 bool upstream,u64 depth,const std::string& relation={}) {
        if (!entity || !field) return;
        if (edges_>=capacity_*24) {clipped_=true;return;}
        ++edges_;
        if (!upstream) {
            const auto created=births_.find({revision,entity});
            if (created!=births_.end()) {
                const auto& object=*created->second;
                const auto* original=core::Member(object,"initial_sources");
                const auto* slot=original?core::Member(*original,std::to_string(field)):nullptr;
                Object edge{{"port",Value(port)},{"entity_id",Value(std::to_string(entity))},
                    {"field_id",sub_detail::DecU64(field)},{"scope",Value("initial")}};
                if (!relation.empty()) edge.emplace_back("relation",Value(relation));
                if (slot) edge.emplace_back("source",*slot);
                else edge.emplace_back("boundary",Value("absent"));
                if (const auto* ordinal=core::Member(object,"ordinal")) edge.emplace_back("ordinal",*ordinal);
                inputs.emplace_back(std::move(edge));
                const auto origin=Number(object,"source");
                if (slot && origin && !births_.contains({revision,origin})) {
                    if (const auto from=Number(*slot,"from")) Connect(inputs,port,revision,origin,from,false,depth);
                    if (const auto stock=Number(*slot,"aggregate")) Connect(inputs,port,revision,origin,stock,false,depth);
                }
                return;
            }
        }
        Object edge{{"port",Value(port)},{"entity_id",Value(std::to_string(entity))},{"field_id",sub_detail::DecU64(field)},
            {"scope",Value(upstream?"current":"prior")}};
        if (!relation.empty()) edge.emplace_back("relation",Value(relation));
        auto at=upstream?revision:Before(revision);
        bool missing_writer=false;
        while (at && history_.contains(at)) {
            const auto key=Key{at,entity,field};
            if (changes_.contains(key) || (upstream && writers_.contains(key))) {
                const auto id=Plan(key,depth+1);
                if (id) edge.emplace_back("node",sub_detail::DecU64(id));
                else edge.emplace_back("boundary",Value("limit"));
                break;
            }
            if (upstream) {
                missing_writer=true;
                upstream=false;
            }
            at=Before(at);
        }
        if (missing_writer) edge.emplace_back("pass_through",Value(true));
        if (!at || !history_.contains(at)) {
            edge.emplace_back("boundary",Value(at?"unrecorded":"opening"));
            edge.emplace_back("at",Value(std::to_string(at)));
        }
        inputs.emplace_back(std::move(edge));
    }

    void Reads(Array& edges,const Value& trace,u64 revision,u64 depth,const Key& output) {
        for (const auto& input:Rows(trace,"reads")) {
            const auto port=Text(input,"port");
            const auto field=Number(input,"field");
            const auto entity=Number(input,"entity");
            const auto relation=Text(input,"relation");
            if (core::Member(input,"accumulator") && (entity!=output.entity || field!=output.field)) continue;
            if (core::Member(input,"candidate")) {
                if (edges_>=capacity_*24) {clipped_=true;return;}
                ++edges_;
                const Key candidate{revision,entity,field,Text(input,"result"),Number(trace,"population")};
                Object edge{{"port",Value(port)},{"entity_id",Value(std::to_string(entity))},
                    {"field_id",sub_detail::DecU64(field)},{"scope",Value("candidate")},{"binding",Value(candidate.binding)}};
                if (!writers_.contains(candidate)) edge.emplace_back("boundary",Value("unrecorded"));
                else if (const auto n=Plan(candidate,depth+1)) edge.emplace_back("node",sub_detail::DecU64(n));
                else edge.emplace_back("boundary",Value("limit"));
                edges.emplace_back(std::move(edge));
                continue;
            }
            Connect(edges,port,revision,entity,field,core::Member(input,"result")!=nullptr,depth);
            if (core::Member(input,"neighborhood")) {
                for (const auto& read:Rows(input,"reads")) {
                    if (edges_>=capacity_*24) {clipped_=true;return;}
                    Connect(edges,port,revision,Number(read,"entity"),Number(read,"field"),false,depth);
                }
                for (const auto& member:Rows(input,"members")) {
                    const auto* text=std::get_if<std::string>(&member.data);
                    u64 target{};
                    if (text && core::ParseJsonInteger(*text,target)) Connect(edges,port,revision,target,field,false,depth);
                }
            }
            if (core::Member(input,"layer")) {
                Connect(edges,port,revision,entity,Number(input,"ordinate"),false,depth);
                for (const auto& read:Rows(input,"reads"))
                    Connect(edges,port,revision,Number(read,"entity"),Number(read,"field"),false,depth);
            }
            if (!relation.empty()) {
                const bool incoming=Text(input,"direction")=="in";
                const auto anchor=Number(input,"anchor");
                for (const auto& member:Rows(input,"members")) {
                    const auto* text=std::get_if<std::string>(&member.data);
                    u64 target{};
                    if (!text || !core::ParseJsonInteger(*text,target)) continue;
                    if (edges_>=capacity_*24) {clipped_=true;return;}
                    Connect(edges,port,revision,target,field,false,depth,relation);
                }
                const auto& facts=Rows(input,"facts");
                const auto metric=Text(input,"metric");
                for (const auto& fact:facts) {
                    if (edges_>=capacity_*24) {clipped_=true;return;}
                    const auto target=Number(fact,"peer");
                    const auto created=Number(fact,"created");
                    const auto identity=Number(fact,"id");
                    Object edge{{"port",Value(port)},{"relation",Value(relation)},{"metric",Value(metric)},
                        {"from",Value(std::to_string(incoming?target:anchor))},{"to",Value(std::to_string(incoming?anchor:target))},
                        {"at",Value(std::to_string(created))},{"relation_id",Value(std::to_string(identity))}};
                    for (const auto* item:{"begin","until","stage","rule_id"})
                        if (const auto* attribute=core::Member(fact,item)) edge.emplace_back(item,*attribute);
                    const auto origin=history_.find(created);
                    if (origin!=history_.end() && origin->second.rule_id==Number(fact,"rule_id") &&
                        std::any_of(origin->second.relation_changes.begin(),origin->second.relation_changes.end(),[&](const auto& link) {
                            return link.relation_id==identity && (link.kind=="CREATE" || link.kind=="SCHEDULE");
                        })) edge.emplace_back("rule_title",Value(origin->second.rule_title));
                    else if (Number(fact,"rule_id")==AuthorMutationRule) edge.emplace_back("rule_title",Value("作品定义"));
                    else edge.emplace_back("boundary",Value("unrecorded"));
                    ++edges_;
                    edges.emplace_back(std::move(edge));
                }
                if (facts.empty() && edges_<capacity_*24) {
                    ++edges_;
                    edges.emplace_back(Object{{"port",Value(port)},{"relation",Value(relation)},{"metric",Value(metric)},
                        {"anchor",Value(std::to_string(anchor))},{"direction",Value(incoming?"in":"out")},
                        {"matches",sub_detail::DecU64(Rows(input,"members").size())}});
                }
            }
        }
        if (const auto* when=core::Member(trace,"condition"))
            Connect(edges,"condition",revision,Number(trace,"entity"),Number(*when,"field"),false,depth);
    }

    void Explain(const Key& key,u64 depth) {
        const auto& [revision,entity,field,binding,population]=key;
        const auto& event=history_.at(revision);
        const auto id=index_.at(key);
        Object row{{"id",sub_detail::DecU64(id)},{"revision",Value(std::to_string(revision))},
            {"entity_id",Value(std::to_string(entity))},{"field_id",sub_detail::DecU64(field)},
            {"rule_title",Value(event.rule_title)},{"rule_id",Value(std::to_string(event.rule_id))},
            {"action_id",Value(std::to_string(event.action_id))},{"world_time",sub_detail::DecI64(event.world_time)},
            {"actor_id",Value(std::to_string(event.actor_id))},{"target_id",Value(std::to_string(event.target_id))}};
        if (!binding.empty()) {
            row.emplace_back("candidate",Value(binding));
            if (population) row.emplace_back("population",sub_detail::DecU64(population));
        }
        if (const auto change=changes_.find(key);change!=changes_.end()) row.emplace_back("change",change->second->ToValue());
        Array inputs;
        if (const auto rules=contributions_.find(key);rules!=contributions_.end()) {
            Array operations;
            bool initial=false;
            for (const auto* rule:rules->second) {
                operations.push_back(*rule);
                for (const auto& input:Rows(*rule,"reads")) {
                    const auto port=Text(input,"port");
                    if (port=="initial" && std::exchange(initial,true)) continue;
                    Connect(inputs,port,revision,Number(input,"entity"),Number(input,"field"),false,depth);
                }
            }
            row.emplace_back("contributions",Value(std::move(operations)));
        }
        if (const auto writer=writers_.find(key);writer!=writers_.end()) {
            const auto& calculation=*writer->second;
            row.emplace_back("model",calculation);
            if (core::Member(calculation,"extension")) {
                Array patches;
                for (const auto& patch:Rows(calculation,"writes"))
                    if (Number(patch,"entity")==entity && Number(patch,"field")==field) patches.push_back(patch);
                row.emplace_back("patches",Value(std::move(patches)));
                if (core::Member(calculation,"spatial_truncated")) row.emplace_back("spatial_truncated",Value(true));
            }
            if (core::Member(calculation,"method") || core::Member(calculation,"skipped"))
                Connect(inputs,"initial",revision,entity,field,false,depth);
            Reads(inputs,calculation,revision,depth,key);
        }
        std::set<std::string> arguments;
        const auto collect=[&](const Value& computation) {
            if (Text(computation,"law")=="argument") arguments.insert(Text(computation,"input"));
            for (const auto& source:Rows(computation,"sources")) {
                const auto* wire=std::get_if<std::string>(&source.data);
                if (wire && wire->starts_with("argument:")) arguments.insert(wire->substr(9));
            }
        };
        if (const auto found=contributions_.find(key);found!=contributions_.end())
            for (const auto* item:found->second) collect(*item);
        if (const auto found=writers_.find(key);found!=writers_.end()) collect(*found->second);
        if (!arguments.empty() && event.action_id) {
            const Event* origin=&event;
            while (origin->evaluations.empty() || origin->action_id!=event.action_id || origin->rule_id!=event.rule_id) {
                const auto prior=history_.find(Before(origin->revision));
                if (prior==history_.end() || prior->first>=origin->revision) break;
                origin=&prior->second;
            }
            if (origin->action_id==event.action_id && origin->rule_id==event.rule_id) {
                Array lineage;
                for (const auto& delivery:origin->evaluations) {
                    const auto parameter=Text(delivery,"argument");
                    if (!arguments.contains(parameter)) continue;
                    lineage.push_back(delivery);
                    const auto* boundary=core::Member(delivery,"boundary");
                    const auto* readings=core::Member(delivery,"readings");
                    const auto* configuration=readings?core::Member(*readings,"ports"):nullptr;
                    const auto* ports=configuration?std::get_if<Object>(&configuration->data):nullptr;
                    if (!ports || !boundary || Text(*boundary,"revision")!=origin->prior_revision) continue;
                    for (const auto& [name,input]:*ports) {
                        if (edges_>=capacity_*24) {clipped_=true;break;}
                        Connect(inputs,parameter+" ← "+Text(delivery,"model")+"."+name,origin->revision,
                            Number(input,"entity_id"),Number(input,"field_id"),false,depth);
                    }
                }
                if (!lineage.empty()) row.emplace_back("evaluations",Value(std::move(lineage)));
            }
        }
        if (const auto born=births_.find({revision,entity});born!=births_.end()) {
            const auto& object=*born->second;
            row.emplace_back("birth",object);
            const auto origin=Number(object,"source");
            if (const auto* condition=core::Member(object,"condition"))
                Connect(inputs,"condition",revision,origin,Number(*condition,"field"),false,depth);
            Connect(inputs,"remaining",revision,origin,Number(object,"remaining_field"),false,depth);
            Connect(inputs,"demand",revision,origin,Number(object,"demand_field"),false,depth);
            if (!writers_.contains(key)) Connect(inputs,"initial",revision,entity,field,false,depth);
        }
        row.emplace_back("inputs",Value(std::move(inputs)));
        nodes_[id-1]=Value(std::move(row));
    }

public:
    explicit Explanation(const History& data) : history_(data) {}

    bool Build(const Value& query,u64 limit,Value& response,std::string& error) {
        const auto revision=Number(query,"revision"),entity=Number(query,"entity_id"),field=Number(query,"field_id");
        if (!revision || !entity || !field || !history_.contains(revision)) {
            error="请选择有演化记录的修订、对象和属性";
            return false;
        }
        depth_=core::Member(query,"depth")?Number(query,"depth"):8;
        if (!depth_ || depth_>32) {error="追溯深度应为 1 至 32";return false;}
        capacity_=static_cast<std::size_t>(limit);
        Index(revision);
        const Key key{revision,entity,field};
        if (!changes_.contains(key) && !writers_.contains(key) && !contributions_.contains(key)) {
            error="这次演化没有改写所选属性";
            return false;
        }
        Plan(key,0);
        while (!pending_.empty()) {
            const auto [next,level]=pending_.front();
            pending_.pop_front();
            Explain(next,level);
        }
        response=Value(Object{{"root",sub_detail::DecU64(1)},{"nodes",Value(std::move(nodes_))},{"truncated",Value(clipped_)}});
        return true;
    }
};

inline bool Transitions(const RuntimeWorld& world,const kernel::WorldSnapshot& state,const core::Value& query,
                        core::Value::Object& body,std::string& error) {
    using Value=core::Value;
    using u64=core::u64;
    using u32=core::u32;
    const auto invalid=[&](std::string text){error=std::move(text);return false;};
    u64 owner{},rule{},limit=32;
    if (!sub_detail::ReadU64Json(query,"entity_id",owner) || !owner ||
        (core::Member(query,"rule_id") && (!sub_detail::ReadU64Json(query,"rule_id",rule) || !rule)) ||
        (core::Member(query,"limit") && (!sub_detail::ReadU64Json(query,"limit",limit) || !limit || limit>32)))
        return invalid("请提供对象编号、可选的法则编号和 1 至 32 的数量上限");
    const kernel::PersistentIdentity entity{owner};
    if (!state.HasEntity(entity)) return invalid("这个对象不在当前世界边界内");
    std::map<u32,Value> current;
    const auto read=[&](const char* name,std::vector<u32>& fields) {
        const auto* value=core::Member(query,name);
        const auto* list=value?std::get_if<Value::Array>(&value->data):nullptr;
        if (!list || list->empty() || list->size()>16) return false;
        for (const auto& entry:*list) {
            const auto* decimal=std::get_if<core::Decimal>(&entry.data);
            const auto* text=std::get_if<std::string>(&entry.data);
            u32 id{};
            if ((!decimal && !text) || !core::ParseJsonInteger(decimal?decimal->text:*text,id) || !id ||
                !world.field_defs.contains(id) || std::find(fields.begin(),fields.end(),id)!=fields.end()) return false;
            fields.push_back(id);
            if (current.contains(id)) continue;
            const auto number=state.ReadField(entity,id);
            current.emplace(id,number?sub_detail::PropToJson(*number):Value{});
        }
        return true;
    };
    std::vector<u32> before,after;
    if (!read("before",before) || !read("after",after)) return invalid("before 与 after 各需 1 至 16 个可读取的属性编号");
    const auto capture=[&](const auto& columns) {
        Value::Object values;
        for (const auto field:columns) {
            const auto& cell=current.at(field);
            if (std::holds_alternative<std::monostate>(cell.data)) return Value{};
            values.emplace_back(world.field_defs.at(field).name,cell);
        }
        return Value(std::move(values));
    };
    bool changes_only=rule==0;
    if (core::Member(query,"changes_only") && !core::common_detail::ReadBool(query,"changes_only",changes_only))
        return invalid("changes_only 应为开关");
    Value::Array rows,origins;
    auto at=state.revision;
    u64 missing{},duplicates{},ambiguous{};
    std::string stop;
    while (at && rows.size()<limit) {
        const auto found=world.event_audits.find(at);
        if (found==world.event_audits.end()) {stop="unrecorded";break;}
        const auto& event=found->second;
        u64 next{};
        if (!core::ParseJsonInteger(event.prior_revision,next) || next>=at) {stop="unrecorded";break;}
        auto output=capture(after);
        bool changed=false,contiguous=true;
        for (const auto& effect:event.field_changes) if (effect.entity_id==owner && current.contains(effect.field_id)) {
            auto& cell=current.at(effect.field_id);
            if (cell!=effect.after) {contiguous=false;break;}
            cell=effect.before;
            if (std::find(after.begin(),after.end(),effect.field_id)!=after.end()) changed=true;
        }
        if (!contiguous) {stop="unrecorded";break;}
        at=next;
        if ((rule && event.rule_id!=rule) || (!changed && changes_only)) continue;
        auto input=capture(before);
        if (!std::holds_alternative<Value::Object>(input.data) || !std::holds_alternative<Value::Object>(output.data)) {
            ++missing;
            continue;
        }
        bool repeated=false,conflict=false;
        for (const auto& prior:rows) {
            if (*core::Member(prior,"before")!=input) continue;
            if (*core::Member(prior,"after")==output) {repeated=true;break;}
            conflict=true;
        }
        if (repeated) {++duplicates;continue;}
        if (conflict) ++ambiguous;
        rows.emplace_back(Value::Object{{"before",std::move(input)},{"after",std::move(output)}});
        origins.emplace_back(Value::Object{{"revision",Value(std::to_string(event.revision))},
            {"prior_revision",Value(event.prior_revision)},{"world_time",sub_detail::DecI64(event.world_time)},
            {"rule_id",Value(std::to_string(event.rule_id))},{"action_id",Value(std::to_string(event.action_id))},
            {"title",Value(event.rule_title)},{"ambiguous",Value(conflict)}});
    }
    if (stop.empty()) stop=at?"limit":"opening";
    std::reverse(rows.begin(),rows.end());
    std::reverse(origins.begin(),origins.end());
    body.emplace_back("entity_id",Value(std::to_string(owner)));
    body.emplace_back("rows",Value(std::move(rows)));
    body.emplace_back("origins",Value(std::move(origins)));
    body.emplace_back("coverage",Value(Value::Object{{"boundary",Value(stop)},{"until_revision",Value(std::to_string(at))},
        {"missing",sub_detail::DecU64(missing)},{"duplicates",sub_detail::DecU64(duplicates)},
        {"ambiguous",sub_detail::DecU64(ambiguous)}}));
    return true;
}

inline bool RecordedTurns(const RuntimeWorld& world,const core::Value& query,core::Value::Object& output,
                          std::string& problem,bool& expired) {
    using Value=core::Value;
    using Array=core::Value::Array;
    using Object=core::Value::Object;
    using core::Member;
    using sub_detail::ReadU64Json;
    const auto fail=[&](std::string text){problem=std::move(text);return false;};
    const auto* raw=Member(query,"decisions");
    const auto* selections=raw?std::get_if<Array>(&raw->data):nullptr;
    if (!selections || selections->empty() || selections->size()>128 || Member(query,"cursor"))
        return fail("请选择 1 至 128 个具体角色行动");
    std::map<core::u64,const Value*> steps;
    for (const auto& selection:*selections) {
        core::u64 revision{};
        if (!ReadU64Json(selection,"revision",revision) || !revision || !steps.emplace(revision,&selection).second)
            return fail("每项行动需要一个不重复的世界修订号");
        for (const auto& [name,_]:std::get<Object>(selection.data))
            if (name!="revision" && name!="action_id" && name!="supply")
                return fail("回放选择只接受 revision、action_id 和待填写的 supply");
    }
    std::string observer;
    using Seat=std::tuple<std::string,bool,std::size_t>;
    std::map<Seat,std::string> seats;
    Array turns,missing,origins;
    std::size_t remaining=1024*1024;
    for (const auto& [revision,selection]:steps) {
        const auto found=world.event_audits.find(revision);
        core::u64 action{};
        if (found==world.event_audits.end() || (Member(*selection,"action_id") &&
            (!ReadU64Json(*selection,"action_id",action) || action!=found->second.action_id))) {
            expired=true;
            return fail("原行动记录已经变化或不在可读取范围 r"+std::to_string(revision));
        }
        const auto& record=found->second;
        const auto& decision=record.participation;
        const auto* command=Member(decision,"action");
        const auto* voters=Member(decision,"signers");
        const auto* signers=voters?std::get_if<Array>(&voters->data):nullptr;
        const auto* fields=Member(decision,"missing");
        const auto* required=fields?std::get_if<Array>(&fields->data):nullptr;
        if (!command || !std::holds_alternative<Object>(command->data) || !signers || signers->empty() || !required)
            return fail("所选记录没有可独立提交的角色行动 r"+std::to_string(revision));
        if (observer.empty() && !core::common_detail::ReadString(decision,"role_id",observer))
            return fail("无法确定这组行动的初始视角");
        Value step=*command;
        const auto* extra=Member(*selection,"supply");
        const auto* supplied=extra?std::get_if<Object>(&extra->data):nullptr;
        if (extra && !supplied) return fail("supply 必须按缺少的项目名称填写");
        std::size_t accepted{};
        for (const auto& entry:*required) {
            const auto* name=std::get_if<std::string>(&entry.data);
            if (!name) return fail("无法读取原行动的输入要求");
            const auto* value=extra?Member(*extra,*name):nullptr;
            if (!value) {
                missing.emplace_back(Object{{"revision",Value(std::to_string(revision))},{"input",entry}});
                continue;
            }
            ++accepted;
            auto& args=std::get<Object>(step.data);
            if (*name=="target") {
                const auto* target=std::get_if<std::string>(&value->data);
                if (target && !target->empty()) args.emplace_back("target_name",*value);
                else {
                    core::u64 id{};
                    if (!ReadU64Json(*extra,*name,id) || !id) return fail("目标需要名称或数字编号");
                    args.emplace_back("target",Value(std::to_string(id)));
                }
            } else if (name->starts_with("parameters.") && name->size()>11) {
                const auto* text=std::get_if<std::string>(&value->data);
                if (!text || !core::ValidUtf8(*text,131072)) return fail("请为行动参数提供文本");
                const auto it=std::find_if(args.begin(),args.end(),[](const auto& field){return field.first=="parameters";});
                if (it==args.end() || !std::holds_alternative<Object>(it->second.data)) return fail("该行动没有具名参数");
                std::get<Object>(it->second.data).emplace_back(name->substr(11),*value);
            } else return fail("无法确定该行动的输入项");
        }
        if (supplied && accepted!=supplied->size()) return fail("只能提供本次行动缺少的项目");
        std::map<std::pair<std::string,bool>,std::size_t> ordinal;
        const auto first=turns.size()+1;
        for (const auto& signer:*signers) {
            std::string role;
            bool agent{};
            if (!core::common_detail::ReadString(signer,"role_id",role) || role.empty() ||
                !core::common_detail::ReadBool(signer,"as_agent",agent)) return fail("缺少参与角色");
            const Seat seat{role,agent,++ordinal[{role,agent}]};
            const auto it=seats.try_emplace(seat,"seat_"+std::to_string(seats.size()+1)).first;
            auto row=std::get<Object>(step.data);
            row.emplace_back("seat_id",Value(it->second));
            row.emplace_back("as_agent",Value(agent));
            row.emplace_back("role_id",Value(role));
            Value payload(std::move(row));
            std::string json;
            if (core::SerializeCanonicalJson(payload,json)!=core::JsonError::NONE || json.size()+1>remaining)
                return fail("行动输入总量超出一组创作任务允许的范围");
            remaining-=json.size()+1;
            turns.push_back(std::move(payload));
            if (turns.size()>1000) return fail("包括会签在内，一组行动最多 1000 项");
        }
        origins.emplace_back(Object{{"revision",Value(std::to_string(revision))},
            {"rule_id",Value(std::to_string(record.rule_id))},{"action_id",Value(std::to_string(record.action_id))},
            {"first",sub_detail::DecU64(first)},{"count",sub_detail::DecU64(signers->size())}});
    }
    output.emplace_back("ready",Value(missing.empty()));
    output.emplace_back("origins",Value(std::move(origins)));
    if (!missing.empty()) output.emplace_back("missing",Value(std::move(missing)));
    else {
        auto name="角色行动 · r"+std::to_string(steps.begin()->first);
        if (steps.size()>1) name+=" – r"+std::to_string(steps.rbegin()->first);
        output.emplace_back("sequence",Value(Object{{"title",Value(std::move(name))},{"role_id",Value(observer)},
            {"trial_inputs",Value(std::move(turns))}}));
    }
    return true;
}

inline bool Browse(const RuntimeWorld& world,const core::Value& query,const std::string& operation,
                   core::u64 after,core::u64 limit,core::Value::Object& body,
                   core::u64& next,std::string& reason,bool& expired) {
    using Value=core::Value;
    using u64=core::u64;
    const auto& records=world.event_audits;
    const auto fail=[&](const char* issue){reason=issue;return false;};
    if (!limit || limit>512) return fail("演化记录的读取数量应为 1 至 512");
    if (operation=="rehearsal") return RecordedTurns(world,query,body,reason,expired);
    if (operation=="causes") {
        Value answer;
        if (!Explanation(records).Build(query,limit,answer,reason)) return false;
        body.emplace_back("causes",std::move(answer));
        return true;
    }
    u64 fid{},eid{},rule{};
    const auto option=[&](const char* key,u64& number) {
        return !core::Member(query,key) || (sub_detail::ReadU64Json(query,key,number) && number);
    };
    if (!option("field_id",fid) || !option("entity_id",eid) || !option("rule_id",rule))
        return fail("对象、属性与法则需要有效编号");
    std::string model_id,artifact_id,role;
    for (const auto& [key,to]:{std::pair{"model_id",&model_id},std::pair{"artifact_id",&artifact_id},
                               std::pair{"model_role",&role}}) {
        if (core::Member(query,key) && (!core::common_detail::ReadString(query,key,*to) || to->empty()))
            return fail("模型筛选项需要文本");
    }
    if (!role.empty() && role!="primary" && role!="select" && role!="compare" && role!="require" && role!="disagree" && role!="task")
        return fail("无法识别要查询的模型职责");
    std::string seat,directive,source;
    for (const auto& [key,to]:{std::pair{"participant_role",&seat},std::pair{"directive_id",&directive},
                               std::pair{"decision_source",&source}})
        if (core::Member(query,key) && (!core::common_detail::ReadString(query,key,*to) || to->empty()))
            return fail("角色、职责和决定来源需要文本");
    if (!source.empty() && source!="player" && source!="companion" && source!="takeover" && source!="autonomous")
        return fail("决定来源应为玩家、队友、接管或自主角色");
    const auto participant=[&](const HostEventAuditRecord& event) {
        if (seat.empty() && directive.empty() && source.empty()) return true;
        const auto matches=[&](const Value& item) {
            const auto same=[&](const char* key,const std::string& expected) {
                if (expected.empty()) return true;
                std::string read;
                return core::common_detail::ReadString(item,key,read) && read==expected;
            };
            return same("role_id",seat) && same("directive",directive) && same("source",source);
        };
        if (matches(event.participation)) return true;
        const auto* voters=core::Member(event.participation,"signers");
        const auto* list=voters?std::get_if<Value::Array>(&voters->data):nullptr;
        return list && std::any_of(list->begin(),list->end(),matches);
    };
    const bool filtered=!model_id.empty() || !artifact_id.empty() || !role.empty();
    const auto number=[](const Value& data,const char* key) {
        u64 n{};
        return sub_detail::ReadU64Json(data,key,n)?n:u64{};
    };
    const auto from_task=[&](const Value& trace) {
        if (!role.empty() && role!="task") return false;
        const auto equal=[&](const char* key,const std::string& expected) {
            std::string name;
            return expected.empty() || (core::common_detail::ReadString(trace,key,name) && name==expected);
        };
        return equal("model",model_id) && equal("content_id",artifact_id);
    };
    const auto activity=[&](const Value& trace) {
        if (!filtered) return true;
        if (role=="task") return false;
        const auto write=[&](const Value& item) {
            return (!fid || number(item,"field")==fid) && (!eid || number(item,"entity")==eid);
        };
        if ((fid || eid) && !write(trace)) {
            const auto* rows=core::Member(trace,"writes");
            const auto* patches=rows?std::get_if<Value::Array>(&rows->data):nullptr;
            if (!patches || std::none_of(patches->begin(),patches->end(),write)) return false;
        }
        const auto applies=[&](const Value& item) {
            std::string name,digest;
            if (!core::common_detail::ReadString(item,"model",name)) return false;
            return (model_id.empty() || model_id==name) && (artifact_id.empty() ||
                (core::common_detail::ReadString(item,"content_id",digest) && artifact_id==digest));
        };
        bool ran=false;
        (void)core::common_detail::ReadBool(trace,"executed",ran);
        if (!ran && !core::Member(trace,"extension")) return false;
        const auto* stats=core::Member(trace,"collaboration");
        if ((role.empty() || role=="primary") && (!stats || number(*stats,"primary_evaluations")) && applies(trace)) return true;
        const auto* participants=stats?core::Member(*stats,"participants"):nullptr;
        const auto* rows=participants?std::get_if<Value::Array>(&participants->data):nullptr;
        if (!rows) return false;
        for (const auto& peer:*rows) {
            std::string usage;
            if (!number(peer,"evaluations") || !applies(peer) || !core::common_detail::ReadString(peer,"role",usage)) continue;
            if (role.empty() || role==usage || (role=="disagree" && number(peer,"mismatches"))) return true;
        }
        return false;
    };
    if (operation=="events") {
        Value::Array entries;
        for (auto it=records.rbegin();it!=records.rend();++it) {
            if (after && it->first>=after) continue;
            const auto& event=it->second;
            if ((rule && rule!=event.rule_id) || !participant(event)) continue;
            const bool delivered=filtered && std::any_of(event.evaluations.begin(),event.evaluations.end(),from_task);
            if (filtered && !delivered && std::none_of(event.computations.begin(),event.computations.end(),activity)) continue;
            if ((!filtered || delivered) && (eid || fid)) {
                const bool fields=std::any_of(event.field_changes.begin(),event.field_changes.end(),[&](const auto& item){
                    return (!eid || eid==item.entity_id) && (!fid || fid==item.field_id);
                });
                const bool links=eid && !fid && std::any_of(event.relation_changes.begin(),event.relation_changes.end(),
                    [&](const auto& item){return item.from_entity==eid || item.to_entity==eid;});
                if (!fields && !links && (fid || (event.actor_id!=eid && event.target_id!=eid))) continue;
            }
            entries.push_back(event.Describe(false));
            if (entries.size()>=limit) {
                if (std::next(it)!=records.rend()) next=it->first;
                break;
            }
        }
        body.emplace_back("events",Value(std::move(entries)));
        if (!records.empty()) body.emplace_back("oldest_revision",Value(std::to_string(records.begin()->first)));
        return true;
    }
    u64 revision{};
    if (!sub_detail::ReadU64Json(query,"revision",revision) || !revision) return fail("请选择要解释的世界修订");
    const auto record=records.find(revision);
    if (record==records.end()) {
        expired=true;
        return fail("此修订的详细事件已超出当前可读取的范围");
    }
    if (!participant(record->second) || (rule && rule!=record->second.rule_id))
        return fail("该修订与所选的参与者或法则不符");
    auto details=record->second.Describe(true);
    if (eid || fid || filtered) for (auto& [field,collection]:std::get<Value::Object>(details.data)) {
        auto* entries=std::get_if<Value::Array>(&collection.data);
        if (!entries) continue;
        const auto matches=[](const Value& row,const char* name,u64 expected) {
            u64 value{};
            return !expected || (sub_detail::ReadU64Json(row,name,value) && value==expected);
        };
        const auto write=[&](const Value& row){return matches(row,"entity",eid) && matches(row,"field",fid);};
        std::erase_if(*entries,[&](const Value& item){
            if (field=="evaluations") return !from_task(item);
            if (field=="field_changes") return !matches(item,"entity_id",eid) || !matches(item,"field_id",fid);
            if (field=="population_changes") return !matches(item,"entity_id",eid);
            if (field=="model_trace") {
                if (!activity(item)) return true;
                const auto* patches=core::Member(item,"writes");
                if (const auto* batch=patches?std::get_if<Value::Array>(&patches->data):nullptr)
                    return std::none_of(batch->begin(),batch->end(),write);
                return !write(item);
            }
            return fid!=0 || (!matches(item,"from_entity",eid) && !matches(item,"to_entity",eid));
        });
    }
    body.emplace_back("event",std::move(details));
    return true;
}

} // namespace worldloom::apps::causal
