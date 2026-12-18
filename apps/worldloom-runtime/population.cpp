#include "population.hpp"

#include "player_runtime.hpp"
#include "computation.hpp"
#include "evolution_resolution.hpp"
#include "pairing.hpp"
#include <worldloom/package/objective.hpp>

#include <algorithm>
#include <limits>
#include <tuple>
#include <utility>

namespace worldloom::apps::population {
namespace {

using namespace core;
using namespace kernel;

bool Fail(std::string& error,std::string message) {
    error=std::move(message);
    return false;
}

std::string String(const Value& row,const char* key) {
    std::string text;
    (void)common_detail::ReadString(row,key,text);
    return text;
}

bool Meaningful(const std::string& text,std::size_t limit) {
    return ValidUtf8(text,limit) && text.find_first_not_of(" \t\r\n")!=std::string::npos;
}

bool Field(const Value& row,const char* key,u32& id) {
    u64 n{};
    if (!sub_detail::ReadU64Json(row,key,n) || !n || !std::in_range<u32>(n) || Internal(static_cast<u32>(n)))
        return false;
    id=static_cast<u32>(n);
    return true;
}

bool ParsePool(const Value& spec,Pool& pool,std::string& error) {
    pool.id=String(spec,"id");
    if (!Meaningful(pool.id,96) || !Field(spec,"remaining",pool.remaining) ||
        !Field(spec,"demand",pool.demand) || pool.remaining==pool.demand ||
        (Member(spec,"preserve") && !Field(spec,"preserve",pool.preserve)) ||
        (Member(spec,"limit") && (!sub_detail::ReadU64Json(spec,"limit",pool.limit) ||
            !pool.limit || pool.limit>1024))) return Fail(error,"按需展开需要群体标识、剩余数量、需求数量和有效的单次上限");
    const auto* transfers=Member(spec,"resources");
    if (!transfers) return true;
    const auto* rows=std::get_if<Value::Array>(&transfers->data);
    if (!rows || rows->size()>64) return Fail(error,"一个群体最多可分配 64 项资源");
    std::set<u32> stocks{pool.remaining,pool.demand},members;
    for (const auto& row:*rows) {
        auto& resource=pool.resources.emplace_back();
        if (!Field(row,"aggregate",resource.aggregate) || !Field(row,"individual",resource.individual) ||
            !stocks.insert(resource.aggregate).second || !members.insert(resource.individual).second)
            return Fail(error,"展开资源需要一一对应的群体属性与个体属性");
        if (Member(row,"amount")) {
            u64 quantity{};
            if (!sub_detail::ReadU64Json(row,"amount",quantity) || quantity>9007199254740991ull)
                return Fail(error,"每人固定份额应为非负整数");
            resource.amount=static_cast<i64>(quantity);
        }
    }
    return true;
}

bool ParseChange(const Value& row,bool automatic,Change& edit,std::string& error) {
    edit.source=row;
    if (Member(row,"opening")) {
        edit.opening=String(row,"opening");
        if (!automatic || !Meaningful(edit.opening,96)) return Fail(error,"开局变化需要唯一名称且不能绑定行动");
        for (const auto* key:{"every","offset","event","domain","phase","resolution"})
            if (Member(row,key)) return Fail(error,"开局变化只执行一次，请移除时间间隔与演化精度");
    }
    edit.op=String(row,"op");
    if (Member(row,"roster") && (edit.opening.empty() || edit.op!="spawn" || Member(row,"capacity") ||
        Member(row,"category") || Member(row,"when")))
        return Fail(error,"指定身份的开局批次需要确定来源与数量，不能按类别、条件或容量裁剪");
    edit.role=String(row,"role");
    edit.category=String(row,"category");
    if (edit.op!="materialize" && Member(row,"pool")) return Fail(error,"群体设置只供按需展开法则使用");
    if (edit.op=="match") {
        auto allocation=std::make_shared<Pairing>();
        if (!edit.schedule.Read(row,error,true) || !allocation->Read(row,error)) return false;
        edit.relation=allocation->Label();
        edit.term=allocation->Term();
        edit.pairing=std::move(allocation);
        return true;
    }
    if (edit.op!="spawn" && edit.op!="materialize" && edit.op!="evolve" && edit.op!="retire") return Fail(error,"对象操作应为 spawn、materialize、evolve、match 或 retire");
    const auto required=[&](const char* key,u64& n) {
        return !Member(row,key) || (sub_detail::ReadU64Json(row,key,n) && n>0);
    };
    if (!edit.schedule.Read(row,error,true)) return false;
    if (!required("entity",edit.object.value) ||
        (Member(row,"generated_only") && !common_detail::ReadBool(row,"generated_only",edit.generated_only)))
        return Fail(error,"对象编号、作用范围或执行周期不正确");
    if ((Member(row,"category") && !Meaningful(edit.category,96)) ||
        (Member(row,"role") && (automatic ? edit.role!="world" : edit.role!="actor" && edit.role!="target")) ||
        int(edit.object.IsValid())+int(!edit.category.empty())+int(!edit.role.empty())!=1)
        return Fail(error,"请为对象变化选择唯一来源，包括世界自身、对象、类别或行动角色");
    if (edit.role=="world") {
        if (edit.op!="spawn" || edit.generated_only || Member(row,"when") || Member(row,"link"))
            return Fail(error,"世界可以直接产生对象，无法筛选、继承或连接来源对象");
        edit.inherit=false;
    }
    if (const auto* gate=Member(row,"when")) {
        edit.condition=*gate;
        edit.comparison=String(*gate,"op");
        if (!Field(*gate,"field",edit.condition_field) || !Member(*gate,"value") ||
            (edit.comparison!="eq" && edit.comparison!="ne" && edit.comparison!="lt" && edit.comparison!="lte" &&
             edit.comparison!="gt" && edit.comparison!="gte")) return Fail(error,"条件需要属性、比较方法和目标值");
    }
    if (edit.op=="materialize") {
        if (!edit.object.IsValid() || edit.generated_only || !Member(row,"pool"))
            return Fail(error,"请指定承载剩余数量的开局对象与群体设置");
        for (const auto* key:{"capacity","copies","inherit","link"})
            if (Member(row,key)) return Fail(error,"按需展开只使用群体数量、个体初值与资源规则");
        edit.inherit=false;
        if (!ParsePool(*Member(row,"pool"),edit.pool.emplace(),error)) return false;
    } else if (edit.op!="spawn") {
        for (const auto* key:{"name","kind","capacity","copies","inherit","assign","link"})
            if (Member(row,key)) return Fail(error,"创建参数不能用于其他对象操作");
    }
    if (edit.op!="retire" && Member(row,"on_links")) return Fail(error,"仅退出操作可处置现有关系");
    if (const auto* pacing=Member(row,"resolution")) {
        if (!automatic || edit.op!="evolve") return Fail(error,"分层演化只适用于自动逐对象计算");
        auto resolution=std::make_shared<Resolution>();
        if (!resolution->Read(*pacing,error)) return false;
        edit.resolution=std::move(resolution);
    }
    if (edit.op=="retire" && Member(row,"computation")) return Fail(error,"退出对象不能同时执行初始计算");
    if (edit.op=="retire") {
        edit.generated_only=true;
        edit.on_links=String(row,"on_links");
        if ((Member(row,"on_links") && edit.on_links!="close" && edit.on_links!="block") || edit.object.IsValid())
            return Fail(error,"退出操作按类别或行动目标选择演化产生的对象，现有关联可选择 close 或 block");
        return true;
    }
    if (edit.op=="evolve" || Member(row,"computation")) {
        const auto* graph=Member(row,"computation");
        if (!graph) return Fail(error,"演化需要逐对象计算图");
        edit.calculation=computation::Build(*graph,error,true);
        if (!edit.calculation) return false;
        const auto* entries=Member(*graph,"bindings");
        const auto* array=entries ? std::get_if<Value::Array>(&entries->data) : nullptr;
        if (!array || array->empty() || std::any_of(array->begin(),array->end(),[](const Value& binding) {
            return String(binding,"entity")!="actor";
        })) return Fail(error,"逐对象计算只允许写入当前匹配对象 actor");
        if (edit.resolution && edit.resolution->stamp) for (const auto& binding:*array) {
            u64 id{};
            if (sub_detail::ReadU64Json(binding,"field",id) && id==edit.resolution->stamp &&
                (!Member(binding,"candidate") || *Member(binding,"candidate")!=Value(true)))
                return Fail(error,"更新时刻不能同时用作计算输出");
        }
        if (automatic && (computation::UsesTarget(*edit.calculation) || computation::UsesArgument(*edit.calculation)))
            return Fail(error,"自动演化无法读取行动目标和行动参数");
        if (edit.op=="evolve") return true;
        for (const auto& entry:*array) {
            if (Member(entry,"adaptation")) return Fail(error,"新对象初值不能使用在线校准");
            u64 output{};
            if (edit.pool && sub_detail::ReadU64Json(entry,"field",output) &&
                std::any_of(edit.pool->resources.begin(),edit.pool->resources.end(),[&](const auto& member){
                    return member.individual==output;
                })) return Fail(error,"群体已分配的库存不能再次指定计算初值");
        }
    }
    edit.name=String(row,"name");
    edit.kind=String(row,"kind");
    if (!Meaningful(edit.name,96) || !Meaningful(edit.kind,96) || !required("copies",edit.copies) ||
        !required("capacity",edit.capacity) || edit.copies>1024 ||
        (Member(row,"inherit") && !common_detail::ReadBool(row,"inherit",edit.inherit)))
        return Fail(error,"产生对象需要名称、类别、每次产生的数量与有效容量");
    if (edit.role=="world" && edit.inherit) return Fail(error,"世界直接产生的对象没有可继承的来源");
    if (const auto* roster=Member(row,"roster")) {
        const auto* entries=std::get_if<Value::Array>(&roster->data);
        if (!entries || entries->empty() || entries->size()>edit.copies) return Fail(error,"点名的成员数量超过开局批次数量");
        for (const auto& item:*entries) {
            u64 position{},id{};
            const auto name=String(item,"name");
            if (!sub_detail::ReadU64Json(item,"index",position) || !position || position>edit.copies ||
                !sub_detail::ReadU64Json(item,"id",id) || id<first_identity || id>=serial_identity ||
                !Meaningful(name,96) || !edit.roster.emplace(position,MemberSlot{id,name}).second)
                return Fail(error,"点名的开局成员需要不重复的序号、有效的固定身份和名称");
        }
    }
    if (const auto* link=Member(row,"link")) {
        edit.relation=String(*link,"label");
        edit.direction=String(*link,"direction");
        if (!edit.term.Read(*link,error)) return false;
        if (!Meaningful(edit.relation,96) || (edit.direction!="in" && edit.direction!="out"))
            return Fail(error,"来源关系需要名称与 in 或 out 方向");
    }
    if (const auto* specs=Member(row,"assign")) {
        const auto* items=std::get_if<Value::Array>(&specs->data);
        if (!items || items->size()>128) return Fail(error,"请按属性列出创建初值");
        std::set<core::u32> outputs;
        for (const auto& item:*items) {
            auto& assignment=edit.assignments.emplace_back();
            if (!Field(item,"field",assignment.field) || !outputs.insert(assignment.field).second ||
                (Member(item,"from") && !Field(item,"from",assignment.from)))
                return Fail(error,"创建初值需要不重复的属性编号");
            if (const auto* literal=Member(item,"value")) assignment.literal=*literal;
            auto& context=assignment.context;
            context=String(item,"context");
            if (edit.role=="world" && (assignment.from || context=="source"))
                return Fail(error,"世界直接产生的对象不能读取来源属性或编号");
            if (int(assignment.literal.has_value())+int(assignment.from!=0)+int(!context.empty())!=1 ||
                (!context.empty() && context!="identity" && context!="time" && context!="source" &&
                 context!="index" && (automatic || context!="argument")))
                return Fail(error,"初值请选择常量、来源属性或上下文");
        }
    }
    return true;
}

} // namespace

bool Bind(const Value& source,bool automatic,std::vector<Change>& changes,bool& targeted,std::string& error) {
    const auto* rows=std::get_if<Value::Array>(&source.data);
    if (!rows || rows->empty() || rows->size()>128) return Fail(error,"每条法则允许 1 至 128 项对象变化");
    std::vector<Change> bound;
    std::set<std::string> openings,member_names;
    std::set<u64> roster_ids;
    for (const auto& row:*rows) {
        auto& change=bound.emplace_back();
        if (!ParseChange(row,automatic,change,error)) {
            error="第 "+std::to_string(bound.size())+" 项对象变化 · "+error;
            return false;
        }
        for (const auto& [_,slot]:change.roster) {
            if (!roster_ids.insert(slot.id).second || !member_names.insert(slot.name).second)
                return Fail(error,"开局名单中的身份或名称重复 "+slot.name);
        }
        if (!change.opening.empty() && !openings.insert(change.opening).second)
            return Fail(error,"开局批次重名 "+change.opening);
        if (change.role=="target" || (change.calculation && computation::UsesTarget(*change.calculation))) targeted=true;
    }
    changes=std::move(bound);
    return true;
}

bool References(const std::vector<Change>& changes,const std::map<u32,std::string>& fields,
                const std::set<u64>& entities,std::string& error) {
    for (const auto& change:changes) {
        if (change.object.IsValid() && !entities.contains(change.object.value)) return Fail(error,"对象变化缺少来源对象");
        if (change.condition_field) {
            const auto it=fields.find(change.condition_field);
            PropertyValue target;
            if (it==fields.end() || !sub_detail::JsonToProp(it->second,*Member(change.condition,"value"),target) ||
                !package::Objective::Compare(target,change.condition,change.comparison))
                return Fail(error,"筛选条件与属性类型不符");
        }
        if (change.pool) {
            const auto& pool=*change.pool;
            const auto integer=[&](u32 n){return fields.contains(n) && fields.at(n)=="int";};
            if (!integer(pool.remaining) || !integer(pool.demand) ||
                (pool.preserve && (!fields.contains(pool.preserve) || fields.at(pool.preserve)!="bool")))
                return Fail(error,"群体剩余与需求属性应为整数，保留标记应为开关");
            for (const auto& slot:pool.resources) {
                if (!integer(slot.aggregate) || !integer(slot.individual)) return Fail(error,"展开资源只能使用整数属性");
                for (const auto& entry:change.assignments) if (slot.individual==entry.field)
                    return Fail(error,"已分配资源的个体属性不能另设初值");
            }
        }
        if (change.resolution && !change.resolution->References(fields,error)) return false;
        if (change.pairing && !change.pairing->References(fields,entities,error)) return false;
        if (change.calculation && !computation::CheckReferences(*change.calculation,fields,entities,error)) return false;
        for (const auto& entry:change.assignments) {
            const auto field=fields.find(entry.field);
            if (field==fields.end()) return Fail(error,"对象初值引用未声明的属性");
            PropertyValue literal;
            if ((entry.literal && !sub_detail::JsonToProp(field->second,*entry.literal,literal)) ||
                (entry.from && (!fields.contains(entry.from) || fields.at(entry.from)!=field->second)) ||
                (!entry.context.empty() && field->second!="int"))
                return Fail(error,"创建属性与其初值类型不匹配");
        }
    }
    return true;
}

bool Parameterized(const std::vector<Change>& changes) {
    return std::any_of(changes.begin(),changes.end(),[](const auto& change) {
        return (change.calculation && computation::UsesArgument(*change.calculation)) ||
            std::any_of(change.assignments.begin(),change.assignments.end(),
                [](const auto& item){return item.context=="argument";});
    });
}

Value Source(const std::vector<Change>& changes) {
    Value::Array array;
    for (const auto& change:changes) array.push_back(change.source);
    return Value(std::move(array));
}

Value Lock(const std::vector<Change>& changes) {
    Value::Array array;
    for (const auto& change:changes) {
        if (change.calculation)
            for (const auto& id:computation::ModelIds(*change.calculation)) array.emplace_back(id);
        if (change.pairing && !change.pairing->Digest().empty()) array.emplace_back(change.pairing->Digest());
    }
    return Value(std::move(array));
}


namespace {

using Layout=std::map<u32,HostFieldSchemaSpec>;
using Subjects=std::map<u64,std::string>;

bool ReadInitial(const Assignment& slot,const HostFieldSchemaSpec& field,
                 const ActionSnapshot& snapshot,const EntityState* parent,
                 u64 identity,u64 index,PropertyValue& result) {
    if (slot.literal) return sub_detail::JsonToProp(field.kind,*slot.literal,result);
    if (!parent && (slot.from || slot.context=="source")) return false;
    if (slot.from) {
        const auto it=parent->fields.find(slot.from);
        if (it==parent->fields.end()) return false;
        result=it->second;
    } else if (slot.context=="argument") {
        i64 value{};
        if (!sub_detail::ParseI64Text(snapshot.request.parameters,value)) return false;
        result=PropertyValue(value);
    } else if (slot.context=="time") result=PropertyValue(static_cast<i64>(snapshot.time));
    else {
        const auto value=slot.context=="identity" ? identity : slot.context=="source"?parent->identity.value:index;
        if (!std::in_range<i64>(value)) return false;
        result=PropertyValue(static_cast<i64>(value));
    }
    return true;
}

bool Birth(const Change& change,const ActionSnapshot& snapshot,const EntityState* parent,
           const Layout& fields,u64 index,u64 id,ActionEvaluation& effects,std::string& error) {
    auto& created=effects.created_entities.emplace_back();
    created.identity=PersistentIdentity{id};
    if (change.inherit && parent) for (const auto& [key,value]:parent->fields) {
        if (!Internal(key) && fields.contains(key)) created.fields.emplace(key,value);
    }
    for (const auto& slot:change.assignments) {
        const auto field=fields.find(slot.field);
        PropertyValue result;
        if (field==fields.end() || !ReadInitial(slot,field->second,snapshot,parent,id,index,result))
            return Fail(error,change.name+" 的初值无法从当前来源读取");
        created.fields.insert_or_assign(slot.field,result);
    }
    for (const auto& [key,value]:created.fields) {
        const auto it=fields.find(key);
        if (it==fields.end() || !it->second.Accepts(value)) return Fail(error,change.name+" 的初值不满足属性范围");
    }
    const auto named=change.roster.find(index);
    const auto title=named!=change.roster.end()?named->second.name:change.name+" · "+
        std::to_string(id-serial_identity+1);
    created.fields.emplace(label_field,PropertyValue(title));
    created.fields.emplace(category_field,PropertyValue(change.kind));
    if (parent) created.fields.emplace(origin_field,PropertyValue(parent->identity.value));
    created.fields.emplace(present_field,PropertyValue(true));
    if (!change.relation.empty()) {
        if (!parent || !snapshot.relations.Get()) return Fail(error,"来源关联需要支持关系的世界");
        auto& link=effects.relation_effects.emplace_back();
        link.kind=RelationEffectKind::CREATE;
        link.spec.type=RelationTypeKey{1,1};
        const bool out=change.direction=="out";
        link.spec.endpoints={{1,out?parent->identity:created.identity},{2,out?created.identity:parent->identity}};
        if (!change.term.Bind(effects.resulting_time.value_or(snapshot.time),link.spec,error) ||
            !change.term.Assign(snapshot.relations.Get(),link.spec,error)) return false;
        link.spec.attributes.emplace(1,PropertyValue(change.relation));
    }
    return true;
}

struct PoolBook {
    using Cell=std::pair<PersistentIdentity,u32>;
    struct Index {
        std::vector<PersistentIdentity> active,dormant;
    };
    const WorldSnapshot& snapshot;
    std::map<std::string,Index> groups;
    std::map<Cell,std::vector<StateMutation>> pending;
    std::set<PersistentIdentity> pinned;
    static constexpr i64 maximum=9007199254740991ll;

    explicit PoolBook(const WorldSnapshot& base):snapshot(base) {
        for (auto it=base.entities.lower_bound(PersistentIdentity{first_identity});it!=base.entities.end();++it) {
            const auto& item=it->second;
            if (!Generated(item) || !item.fields.contains(cohort_field)) continue;
            if (Dormant(item)) groups[Text(item,cohort_field)].dormant.push_back(it->first);
            else if (!Retired(item)) groups[Text(item,cohort_field)].active.push_back(it->first);
        }
    }

    void PinRelations(WorldTime tick,const ActionEvaluation* changes) {
        std::set<RelationIdentity> closed;
        if (changes) for (const auto& effect:changes->relation_effects) {
            if (effect.kind==RelationEffectKind::CLOSE) closed.insert(effect.identity);
            if (effect.kind==RelationEffectKind::CREATE)
                for (const auto& point:effect.spec.endpoints) pinned.insert(point.entity);
        }
        if (const auto* relations=snapshot.relations.Get())
            for (const auto& [id,fact]:relations->facts) if (!closed.contains(id) && RelationTerm::Open(fact,tick))
                for (const auto& point:fact.spec.endpoints) pinned.insert(point.entity);
    }

    void PinControl(const HostRuleRuntimeBridge& bridge) {
        std::lock_guard lock(bridge.mtx);
        for (const auto id:bridge.controlled) pinned.insert(PersistentIdentity{id});
    }

    bool Number(PersistentIdentity id,u32 key,i64& value) const {
        const auto raw=snapshot.ReadField(id,key);
        const auto* initial=raw?std::get_if<i64>(&raw->StorageValue()):nullptr;
        if (!initial || *initial>maximum || *initial< -maximum) return false;
        value=*initial;
        if (const auto pos=pending.find({id,key});pos!=pending.end()) for (const auto& event:pos->second) {
            const auto* update=std::get_if<i64>(&event.value.StorageValue());
            if (!update || *update>maximum || *update< -maximum) return false;
            if (event.operation==MutationOp::SET) value=*update;
            else if (event.operation==MutationOp::ADD) value+=*update;
            else return false;
            if (value>maximum || value< -maximum) return false;
        }
        return value>=0;
    }

    bool Held(PersistentIdentity id,u32 field) const {
        if (pinned.contains(id)) return true;
        if (!field) return false;
        if (const auto pos=pending.find({id,field});pos!=pending.end()) {
            const auto& event=pos->second.back();
            const auto* keep=std::get_if<bool>(&event.value.StorageValue());
            return event.operation!=MutationOp::SET || !keep || *keep;
        }
        const auto raw=snapshot.ReadField(id,field);
        if (!raw) return false;
        const auto* keep=std::get_if<bool>(&raw->StorageValue());
        return !keep || *keep;
    }
};

Value BirthInputs(const Change& change,const EntityCreation& born,u64 position,u64 origin,u64 index,
                  const std::map<u32,Value>& defaults) {
    Value::Object sources;
    for (const auto& [key,property]:born.fields) {
        if (Internal(key)) continue;
        Value::Object source{{"value",sub_detail::PropToJson(property)}};
        if (const auto from=defaults.find(key);from!=defaults.end()) {
            source.emplace_back("class_default",from->second);
            sources.emplace_back(std::to_string(key),Value(std::move(source)));
            continue;
        }
        if (change.pool) {
            const auto& slots=change.pool->resources;
            const auto resource=std::find_if(slots.begin(),slots.end(),[&](const auto& item){return item.individual==key;});
            if (resource!=slots.end()) {
                source.emplace_back("aggregate",sub_detail::DecU64(resource->aggregate));
                source.emplace_back("allocation",Value(resource->amount?"fixed":"balanced"));
                sources.emplace_back(std::to_string(key),Value(std::move(source)));
                continue;
            }
        }
        const auto slot=std::find_if(change.assignments.begin(),change.assignments.end(),
            [&](const auto& assignment){return assignment.field==key;});
        if (slot==change.assignments.end() || slot->from)
            source.emplace_back("from",sub_detail::DecU64(slot==change.assignments.end()?key:slot->from));
        else if (slot->literal) source.emplace_back("literal",sub_detail::PropToJson(property));
        else source.emplace_back("context",Value(slot->context));
        sources.emplace_back(std::to_string(key),Value(std::move(source)));
    }
    Value::Object birth{{"birth",Value(std::to_string(born.identity.value))},{"population",sub_detail::DecU64(position)},
        {"ordinal",sub_detail::DecU64(index)},{"initial_sources",Value(std::move(sources))}};
    if (origin) birth.emplace_back("source",Value(std::to_string(origin)));
    else birth.emplace_back("origin",Value("world"));
    if (change.condition_field) birth.emplace_back("condition",change.condition);
    if (change.pool) {
        birth.emplace_back("remaining_field",sub_detail::DecU64(change.pool->remaining));
        birth.emplace_back("demand_field",sub_detail::DecU64(change.pool->demand));
    }
    return Value(std::move(birth));
}

struct PoolBalance {
    const Change& change;
    const Pool& pool;
    const PoolBook& book;
    const PoolBook::Index& members;
    i64 remaining{},demand{};
    u64 active{},held{},dormant{};
    std::vector<i64> stocks;
    std::vector<PersistentIdentity> available;
    Value::Array created,resumed,suspended;
    bool limited_by_resources{};

    PoolBalance(const Change& spec,PoolBook& account)
        :change(spec),pool(*spec.pool),book(account),members(account.groups[pool.id]) {}

    bool Collect(const std::map<PersistentIdentity,bool>& retiring,std::string& error) {
        if (!book.Number(change.object,pool.remaining,remaining) || !book.Number(change.object,pool.demand,demand))
            return Fail(error,"群体 "+pool.id+" 的剩余或需求属性缺失，或超出非负精确整数范围");
        dormant=members.dormant.size();
        if (static_cast<u64>(remaining)<dormant) return Fail(error,"群体剩余人数小于已收回的个体数");
        for (const auto& slot:pool.resources) {
            i64 stock{};
            if (!book.Number(change.object,slot.aggregate,stock))
                return Fail(error,"群体 "+pool.id+" 的库存缺失或超出非负精确整数范围");
            stocks.push_back(stock);
        }
        for (const auto id:members.active) {
            if (retiring.contains(id)) continue;
            ++active;
            if (book.Held(id,pool.preserve)) ++held;
            else available.push_back(id);
        }
        return true;
    }

    Value Describe(u64 position) const {
        Value::Array resources;
        for (std::size_t n=0;n<stocks.size();++n) {
            const auto& field=pool.resources[n];
            Value::Object item{{"aggregate",sub_detail::DecU64(field.aggregate)},
                {"individual",sub_detail::DecU64(field.individual)},{"stock",sub_detail::DecI64(stocks[n])}};
            if (field.amount) item.emplace_back("amount",sub_detail::DecI64(*field.amount));
            resources.emplace_back(std::move(item));
        }
        return Value(Value::Object{{"materialization",Value(pool.id)},{"source",Value(std::to_string(change.object.value))},
            {"population",sub_detail::DecU64(position)},{"category",Value(change.kind)},{"limit",sub_detail::DecU64(pool.limit)},
            {"remaining",sub_detail::DecI64(remaining)},{"demand",sub_detail::DecI64(demand)},{"active",sub_detail::DecU64(active)},
            {"held",sub_detail::DecU64(held)},{"dormant",sub_detail::DecU64(dormant)},{"created",Value(created)},
            {"resumed",Value(resumed)},{"suspended",Value(suspended)},{"resources",Value(std::move(resources))},
            {"limited_by_resources",Value(limited_by_resources)}});
    }

    bool Settle(const ActionSnapshot& snapshot,const Layout& fields,ActionEvaluation& effects,
                u64& next,std::string& error) {
        const auto desired=static_cast<u64>(demand);
        const auto original=remaining;
        const auto reserves=stocks;
        const auto set=[&](PersistentIdentity id,u32 field,PropertyValue value) {
            effects.mutations.push_back({id,field,MutationOp::SET,std::move(value)});
        };
        for (auto it=available.rbegin();it!=available.rend() && active>desired && suspended.size()<pool.limit;++it) {
            if (remaining>=PoolBook::maximum) return Fail(error,"群体人数超出精确整数范围");
            for (std::size_t n=0;n<stocks.size();++n) {
                const auto field=pool.resources[n].individual;
                i64 quantity{};
                if (!book.Number(*it,field,quantity) || quantity>PoolBook::maximum-stocks[n])
                    return Fail(error,"收回个体时无法将资源完整归入群体 "+pool.id);
                stocks[n]+=quantity;
                if (quantity) set(*it,field,PropertyValue(i64{0}));
            }
            set(*it,present_field,PropertyValue(false));
            set(*it,dormant_field,PropertyValue(true));
            suspended.emplace_back(std::to_string(it->value));
            ++remaining;
            ++dormant;
            --active;
        }
        auto prior=members.dormant.begin();
        for (u64 step=1;active<desired && remaining && step<=pool.limit;++step) {
            std::vector<i64> shares;
            for (std::size_t n=0;n<stocks.size();++n) {
                const auto share=pool.resources[n].amount.value_or(stocks[n]/remaining+(stocks[n]%remaining!=0?1:0));
                if (share>stocks[n]) {limited_by_resources=true; break;}
                shares.push_back(share);
            }
            if (limited_by_resources) break;
            EntityCreation* born=nullptr;
            PersistentIdentity id;
            if (prior!=members.dormant.end()) {
                id=*prior++;
                set(id,present_field,PropertyValue(true));
                set(id,dormant_field,PropertyValue(false));
                resumed.emplace_back(std::to_string(id.value));
                --dormant;
            } else {
                if (!snapshot.next_identity || next>=static_cast<u64>((std::numeric_limits<i64>::max)()) ||
                    effects.created_entities.size()>=4096) return Fail(error,"本次展开超过事务的对象容量或身份空间");
                if (!Birth(change,snapshot,&snapshot.entities.at(change.object),fields,step,next,effects,error)) return false;
                born=&effects.created_entities.back();
                id=born->identity;
                born->fields.emplace(cohort_field,PropertyValue(pool.id));
                born->fields.emplace(dormant_field,PropertyValue(false));
                created.emplace_back(std::to_string(id.value));
                ++next;
            }
            for (std::size_t n=0;n<shares.size();++n) {
                const auto field=pool.resources[n].individual;
                const PropertyValue value(shares[n]);
                if (!fields.contains(field) || !fields.at(field).Accepts(value))
                    return Fail(error,"分配的个体份额不满足属性范围");
                if (born) born->fields.emplace(field,value);
                else set(id,field,value);
                stocks[n]-=shares[n];
            }
            --remaining;
            ++active;
        }
        if (remaining!=original) set(change.object,pool.remaining,PropertyValue(remaining));
        for (std::size_t n=0;n<stocks.size();++n) if (stocks[n]!=reserves[n])
            set(change.object,pool.resources[n].aggregate,PropertyValue(stocks[n]));
        return true;
    }
};

bool CloseLinks(const ActionSnapshot& snapshot,const std::map<PersistentIdentity,bool>& retiring,
                ActionEvaluation& effects,std::string& error) {
    const auto* relations=snapshot.relations.Get();
    if (!relations || retiring.empty()) return true;
    std::set<RelationIdentity> closing;
    for (const auto& change:effects.relation_effects) {
        if (change.kind==RelationEffectKind::CLOSE) closing.insert(change.identity);
        if (change.kind==RelationEffectKind::CREATE) for (const auto& endpoint:change.spec.endpoints)
            if (retiring.contains(endpoint.entity)) return Fail(error,"同一步不能为退出的对象建立新关系");
    }
    for (const auto& [id,fact]:relations->facts) {
        if (closing.contains(id) || !RelationTerm::Open(fact,effects.resulting_time.value_or(snapshot.time)))
            continue;
        bool close=false;
        for (const auto& ep:fact.spec.endpoints) if (const auto policy=retiring.find(ep.entity);policy!=retiring.end()) {
            if (!policy->second) return Fail(error,"对象仍存在生效关系，请明确处置现有关联");
            close=true;
        }
        if (!close) continue;
        auto& end=effects.relation_effects.emplace_back();
        end.kind=RelationEffectKind::CLOSE;
        end.identity=id;
    }
    return true;
}

} // namespace

bool DescribeResolution(const RuntimeWorld& world,const WorldSnapshot& snapshot,u64 only_entity,u64 only_rule,
                        Value::Array& data,std::string& error,const std::atomic_bool* cancelled) {
    if (!world.rule_bridge || world.definition_session || !world.ActiveRuntime()) return Fail(error,"该实例没有逐对象演化图");
    auto subjects=world.rule_bridge->Categories();
    Categories(snapshot,subjects);
    const auto timeline=world.Timeline();
    chronology::Moment clocks(timeline.get(),snapshot.time);
    std::set<PersistentIdentity> committed;
    for (const auto& item:world.ActiveRuntime()->ActiveActions()) {
        committed.insert(item.request.actor);
        if (item.request.target.IsValid()) committed.insert(item.request.target);
        for (const auto& reserved:item.reservations) committed.insert(reserved.entity);
    }
    std::optional<PoolBook> book;
    for (const auto& step:world.rules) {
        for (std::size_t n=0;n<step.population_changes.size();++n) {
            const auto& item=step.population_changes[n];
            if (!item.pool || (only_rule && only_rule!=n+1)) continue;
            if (cancelled && cancelled->load()) return Fail(error,"已取消群体读取");
            if (only_entity && only_entity!=item.object.value) {
                const auto found=snapshot.entities.find(PersistentIdentity{only_entity});
                if (found==snapshot.entities.end() || Text(found->second,cohort_field)!=item.pool->id) continue;
            }
            if (!book) {
                book.emplace(snapshot);
                book->pinned=committed;
                book->PinRelations(snapshot.time,nullptr);
                book->PinControl(*world.rule_bridge);
            }
            PoolBalance balance(item,*book);
            if (!balance.Collect({},error)) return false;
            auto summary=balance.Describe(n+1);
            auto& values=std::get<Value::Object>(summary.data);
            values.emplace_back("rule_id",sub_detail::DecU64(step.rule_id));
            values.emplace_back("schedule",item.schedule.ToValue());
            data.emplace_back(std::move(summary));
        }
        if (!step.IsAdvance()) continue;
        for (std::size_t n=0;n<step.population_changes.size();++n) {
            const auto& change=step.population_changes[n];
            if (!change.resolution || (only_rule && only_rule!=n+1)) continue;
            if (!change.opening.empty()) continue;
            const auto due=change.schedule.Matches(clocks,snapshot.time);
            if (!due) return Fail(error,"对象演化的时间域不可用");
            i64 slot{};
            if (!Resolution::Slot(change.schedule,clocks,snapshot.time,slot,error)) return false;
            Resolution::Frame frame(*change.resolution,snapshot);
            if (!frame.Build(subjects,error)) return false;
            struct Totals {u64 matched{},scheduled{},reserved{};};
            std::vector<Totals> counts(change.resolution->bands.size()+1);
            Value::Object entry{{"population",sub_detail::DecU64(n+1)},{"base_due",Value(*due)},
                {"schedule",change.schedule.ToValue()},{"slot",sub_detail::DecI64(slot)},
                {"resolution",*Member(change.source,"resolution")}};
            if (change.object.IsValid()) entry.emplace_back("object",Value(std::to_string(change.object.value)));
            else entry.emplace_back("category",Value(change.category));
            u64 matched{},scheduled{};
            for (const auto& [id,kind]:subjects) {
                if (cancelled && cancelled->load()) return Fail(error,"已取消分层读取");
                if (only_entity && only_entity!=id) continue;
                if (change.object.IsValid()?id!=change.object.value:change.category!=kind) continue;
                const auto target=PersistentIdentity{id};
                const auto item=snapshot.entities.find(target);
                if (item==snapshot.entities.end() || Retired(item->second) ||
                    (change.generated_only && !Generated(item->second))) continue;
                if (change.condition_field) {
                    const auto field=item->second.fields.find(change.condition_field);
                    if (field==item->second.fields.end()) continue;
                    const auto eligible=package::Objective::Compare(field->second,change.condition,change.comparison);
                    if (!eligible) return Fail(error,"对象筛选条件不适用于当前值");
                    if (!eligible->satisfied) continue;
                }
                Resolution::Choice choice;
                if (!frame.Pick(target,slot,committed.contains(target),choice,error)) return false;
                choice.due=choice.due && *due;
                auto& tally=counts.at(choice.band-1);
                ++matched;
                ++tally.matched;
                if (choice.due) {++scheduled;++tally.scheduled;}
                if (choice.reserved) ++tally.reserved;
                if (only_entity) {
                    entry.emplace_back("entity_id",Value(std::to_string(id)));
                    entry.emplace_back("choice",frame.Describe(target,choice));
                    if (change.resolution->stamp) {
                        const auto last=snapshot.ReadField(target,change.resolution->stamp);
                        if (last) entry.emplace_back("last_update",sub_detail::PropToJson(*last));
                    }
                }
            }
            Value::Array levels;
            for (std::size_t i=0;i<counts.size();++i) {
                const auto& level=counts[i];
                levels.emplace_back(Value::Object{{"level",sub_detail::DecU64(i+1)},{"matched",sub_detail::DecU64(level.matched)},
                    {"scheduled",sub_detail::DecU64(level.scheduled)},{"reserved",sub_detail::DecU64(level.reserved)}});
            }
            entry.emplace_back("matched",sub_detail::DecU64(matched));
            entry.emplace_back("scheduled",sub_detail::DecU64(scheduled));
            entry.emplace_back("levels",Value(std::move(levels)));
            data.emplace_back(std::move(entry));
        }
    }
    return !only_rule || !data.empty() || Fail(error,"未找到指定的分层演化项");
}

bool Project(const std::vector<Change>& changes,bool clock_activation,const HostRuleRuntimeBridge& bridge,
             const ActionSnapshot& snapshot,computation::ActionFrame& frame,chronology::Moment& clocks,
             ActionEvaluation& effects,Value::Array* trace,std::string& error) {
    Layout fields;
    {
        std::lock_guard lock(bridge.mtx);
        fields=bridge.fields;
    }
    std::map<u32,Value> defaults;
    const auto initialize=[&](const Change& spec,EntityCreation& creation) {
        defaults.clear();
        if (!bridge.semantics) return true;
        if (!computation::InitialFields(*bridge.semantics,spec.kind,creation,error,trace?&defaults:nullptr)) return false;
        for (const auto& [field,value]:creation.fields) {
            if (Internal(field)) continue;
            const auto layout=fields.find(field);
            if (layout==fields.end() || !layout->second.Accepts(value))
                return Fail(error,spec.name+" 的属性默认值超出世界属性范围");
        }
        return true;
    };
    Subjects subjects=bridge.Categories();
    Categories(snapshot,subjects);
    std::map<std::string,u64> counts;
    for (const auto& [id,kind]:subjects) if (snapshot.HasEntity(PersistentIdentity{id})) ++counts[kind];
    std::set<std::pair<PersistentIdentity,u32>> writes;
    for (const auto& item:effects.mutations) writes.emplace(item.entity,item.field_id);
    std::map<PersistentIdentity,bool> retiring;
    u64 next=(std::max)(serial_identity,snapshot.next_identity);
    using Origin=std::pair<std::size_t,const Change*>;
    std::vector<Origin> pools;
    std::vector<std::pair<std::size_t,Origin>> initial;
    std::size_t position=0;
    for (const auto& change:changes) {
        ++position;
        if (!change.opening.empty()) continue;
        const auto due=change.schedule.Matches(clocks,snapshot.time);
        if (!due) return Fail(error,"对象演化的时间域不可用 "+change.schedule.domain);
        if (!*due) continue;
        if (change.pairing) {
            if (!change.pairing->Project(snapshot,subjects,effects,position,trace,error)) return false;
            continue;
        }
        const auto produce=[&](const EntityState* current) {
            auto& count=counts[change.kind];
            if (change.capacity && count>=change.capacity) {
                if (change.category.empty() && !clock_activation)
                    return Fail(error,"当前类别已达到作者指定的数量上限");
                return true;
            }
            const auto quantity=change.capacity ? (std::min)(change.copies,change.capacity-count) : change.copies;
            for (u64 i=1;i<=quantity;++i) {
                if (!snapshot.next_identity || next>=static_cast<u64>((std::numeric_limits<i64>::max)()) ||
                    effects.created_entities.size()>=4096) return Fail(error,"本次创建超过单个事务的对象容量或身份空间");
                const auto fixed=change.roster.find(i);
                const auto allocated=fixed==change.roster.end()?next:fixed->second.id;
                if (snapshot.HasEntity(PersistentIdentity{allocated}))
                    return Fail(error,"该开局身份已经使用 "+std::to_string(allocated));
                if (!Birth(change,snapshot,current,fields,i,allocated,effects,error) ||
                    !initialize(change,effects.created_entities.back())) return false;
                if (change.calculation) initial.emplace_back(effects.created_entities.size()-1,Origin{position,&change});
                if (trace) trace->push_back(BirthInputs(change,effects.created_entities.back(),position,
                    current?current->identity.value:0,i,defaults));
                if (fixed==change.roster.end()) ++next;
                ++count;
            }
            return true;
        };
        if (change.role=="world") {
            if (!produce(nullptr)) return false;
            continue;
        }
        std::vector<PersistentIdentity> selected;
        if (!change.category.empty()) {
            for (const auto& [id,category]:subjects) if (category==change.category && snapshot.HasEntity(PersistentIdentity{id}))
                selected.push_back(PersistentIdentity{id});
        } else {
            const auto id=change.role=="actor"?snapshot.request.actor:change.role=="target"?snapshot.request.target:change.object;
            if (!id.IsValid() || !subjects.contains(id.value) || !snapshot.HasEntity(id))
                return Fail(error,"选择的对象不存在或已经退出");
            selected.push_back(id);
        }
        std::optional<Resolution::Frame> levels;
        i64 slot{};
        if (change.resolution && !selected.empty()) {
            if (!Resolution::Slot(change.schedule,clocks,snapshot.time,slot,error)) return false;
            levels.emplace(*change.resolution,snapshot);
            if (!levels->Build(subjects,error)) return false;
        }
        for (const auto id:selected) {
            const auto& current=snapshot.entities.at(id);
            if (Retired(current)) continue;
            if (change.generated_only && !Generated(current)) {
                if (change.category.empty()) return Fail(error,"此项操作只作用于演化产生的对象");
                continue;
            }
            if (change.condition_field) {
                const auto field=current.fields.find(change.condition_field);
                if (field==current.fields.end()) continue;
                const auto matched=package::Objective::Compare(field->second,change.condition,change.comparison);
                if (!matched) return Fail(error,"对象筛选条件不适用于当前值");
                if (!matched->satisfied) continue;
            }
            if (change.pool) {
                pools.emplace_back(position,&change);
            } else if (change.op=="spawn") {
                if (!produce(&current)) return false;
                if (change.capacity && counts[change.kind]>=change.capacity) break;
            } else if (change.op=="retire") {
                if (snapshot.committed_entities.contains(id)) return Fail(error,"对象仍有未完成的行动或资源预约");
                {
                    std::lock_guard lock(bridge.mtx);
                    if (bridge.controlled.contains(id.value)) return Fail(error,"该对象仍由控制绑定管理，请先交接或释放");
                }
                if (!retiring.emplace(id,change.on_links=="close").second) return Fail(error,"同一对象不能重复退出");
                effects.mutations.push_back({id,present_field,MutationOp::SET,PropertyValue(false)});
            } else {
                Resolution::Choice pace;
                if (levels) {
                    if (!levels->Pick(id,slot,snapshot.committed_entities.contains(id),pace,error)) return false;
                    if (!pace.due) continue;
                }
                ActionEvaluation batch;
                Value::Array explanation;
                if (!frame.Run(*change.calculation,id.value,batch,error,trace?&explanation:nullptr)) {
                    error="对象 "+std::to_string(id.value)+" · "+error;
                    return false;
                }
                if (levels && change.resolution->stamp && !batch.mutations.empty()) {
                    const auto field=change.resolution->stamp;
                    const PropertyValue now(static_cast<i64>(snapshot.time));
                    if (!fields.contains(field) || !current.fields.contains(field) || !fields.at(field).Accepts(now))
                        return Fail(error,"分层演化的时刻属性缺失或未覆盖当前时间");
                    batch.mutations.push_back({id,field,MutationOp::SET,now});
                }
                for (auto& write:batch.mutations) {
                    if (write.entity!=id || !writes.emplace(write.entity,write.field_id).second)
                        return Fail(error,"逐对象计算与另一项变化同时改写相同属性");
                    effects.mutations.push_back(std::move(write));
                }
                if (trace) for (auto& value:explanation) {
                    if (auto* body=std::get_if<Value::Object>(&value.data)) {
                        body->emplace_back("subject",Value(std::to_string(id.value)));
                        body->emplace_back("population",sub_detail::DecU64(position));
                        if (levels) body->emplace_back("resolution",levels->Describe(id,pace));
                        if (change.condition_field) body->emplace_back("condition",change.condition);
                    }
                    trace->push_back(std::move(value));
                }
            }
        }
    }
    if (!CloseLinks(snapshot,retiring,effects,error)) return false;
    if (!pools.empty()) {
        PoolBook book(snapshot);
        book.pinned.insert(snapshot.committed_entities.begin(),snapshot.committed_entities.end());
        if (!clock_activation) {
            book.pinned.insert(snapshot.request.actor);
            book.pinned.insert(snapshot.request.target);
        }
        book.PinControl(bridge);
        book.PinRelations(effects.resulting_time.value_or(snapshot.time),&effects);
        for (const auto& update:effects.mutations) book.pending[{update.entity,update.field_id}].push_back(update);
        std::set<std::string> handled;
        std::set<PoolBook::Cell> ledgers;
        for (const auto& [ordinal,change]:pools) {
            const auto& spec=*change->pool;
            if (!handled.insert(spec.id).second || !ledgers.emplace(change->object,spec.remaining).second)
                return Fail(error,"同一步不能重复展开相同群体或复用同一份余额");
            for (const auto& slot:spec.resources) if (!ledgers.emplace(change->object,slot.aggregate).second)
                return Fail(error,"同一步不能向不同群体重复分配相同库存");
            PoolBalance balance(*change,book);
            const auto start=effects.created_entities.size();
            if (!balance.Collect(retiring,error) || !balance.Settle(snapshot,fields,effects,next,error)) return false;
            for (auto i=start;i<effects.created_entities.size();++i) {
                if (!initialize(*change,effects.created_entities[i])) return false;
                if (change->calculation) initial.emplace_back(i,Origin{ordinal,change});
                if (trace) trace->push_back(BirthInputs(*change,effects.created_entities[i],ordinal,
                    change->object.value,balance.resumed.size()+i-start+1,defaults));
            }
            if (trace) trace->emplace_back(balance.Describe(ordinal));
        }
    }
    if (!initial.empty()) {
        // All births see the same unmodified boundary and the same set of
        // freshly allocated identities. Results remain private until every
        // constructor has finished, including the resource and range checks.
        auto boundary=snapshot;
        for (const auto& [index,origin]:initial) {
            (void)origin;
            const auto& born=effects.created_entities[index];
            if (!boundary.entities.emplace(born.identity,EntityState{born.identity,born.fields,{}}).second)
                return Fail(error,"初始计算的对象编号已占用");
        }
        computation::ActionFrame::FieldKinds schema;
        for (const auto& [id,field]:fields) {
            using Kind=PropertyValueKind;
            schema.emplace(id,field.kind=="int"?Kind::SIGNED_INTEGER:field.kind=="real"?Kind::REAL:
                field.kind=="bool"?Kind::BOOLEAN:Kind::TEXT);
        }
        computation::ActionFrame constructors(frame,boundary,schema);
        for (const auto& [index,source]:initial) {
            const auto& [order,change]=source;
            auto& born=effects.created_entities[index];
            ActionEvaluation batch;
            Value::Array calculations;
            if (!constructors.Run(*change->calculation,born.identity.value,batch,error,trace?&calculations:nullptr)) {
                error=change->name+" · 初始计算 "+error;
                return false;
            }
            for (auto& item:batch.mutations) {
                const auto field=fields.find(item.field_id);
                if (item.entity!=born.identity || item.operation!=MutationOp::SET || field==fields.end() ||
                    !field->second.Accepts(item.value)) return Fail(error,change->name+" 的计算初值与属性约定不符");
                if (change->pool && std::any_of(change->pool->resources.begin(),change->pool->resources.end(),
                    [&](const auto& asset){return asset.individual==item.field_id;}))
                    return Fail(error,"按需展开的库存只能由分配规则设定");
                born.fields.insert_or_assign(item.field_id,std::move(item.value));
            }
            if (trace) for (auto& row:calculations) {
                auto& data=std::get<Value::Object>(row.data);
                data.emplace_back("initializing",Value(true));
                data.emplace_back("subject",Value(std::to_string(born.identity.value)));
                data.emplace_back("population",sub_detail::DecU64(order));
                trace->push_back(std::move(row));
            }
        }
    }
    return true;
}

void Synchronize(RuntimeWorld& world,const WorldSnapshot& snapshot) {
    if (world.definition_session) return;
    const auto first=PersistentIdentity{first_identity};
    std::map<PersistentIdentity,HostEntityLabelSpec> labels;
    for (auto it=snapshot.entities.lower_bound(first);it!=snapshot.entities.end();++it) {
        if (!Generated(it->second)) continue;
        auto& label=labels[it->first];
        label.name=Text(it->second,label_field);
        label.category=Text(it->second,category_field);
        label.retired=Retired(it->second);
    }
    const auto update=[&](auto& target) {
        for (auto it=target.lower_bound(first);it!=target.end();)
            if (!snapshot.entities.contains(it->first)) it=target.erase(it);
            else ++it;
        for (const auto& [id,label]:labels) target.insert_or_assign(id,label);
    };
    update(world.entity_labels);
    if (world.rule_bridge) {
        std::lock_guard lock(world.rule_bridge->mtx);
        update(world.rule_bridge->entity_labels);
    }
}

} // namespace worldloom::apps::population
