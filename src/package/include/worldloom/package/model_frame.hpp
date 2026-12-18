#pragma once

#include <worldloom/package/object_state.hpp>
#include <worldloom/package/extension_toolchain.hpp>

namespace worldloom::package {

struct ModelFrame {
    using Spec=PackageExternalModelSpec;
    using u64=core::u64;
    using i64=core::i64;
    using u32=core::u32;
    using Identity=kernel::PersistentIdentity;
    using Scalar=kernel::PropertyValue;
    using Kind=kernel::PropertyValueKind;
    using Snapshot=kernel::WorldSnapshot;
    struct Port {
        std::string id;
        std::string scope;
        std::string key;
        u64 subject{};
        u32 field{};
    };
    std::vector<Port> ports;
    std::map<u32,std::string> outputs;
    bool interactive{};
    std::string name,model_id,profile;

    static bool ParsePort(const Value& item,Port& port) {
        port.id=DeclaredState::Text(item,"id");
        const auto source=DeclaredState::Text(item,"source");
        if (!kernel::definition_detail::Identifier(port.id)) return false;
        const auto colon=source.find(':');
        port.scope=source.substr(0,colon);
        if (colon==std::string::npos)
            return port.scope=="time" || port.scope=="revision" || port.scope=="actor_id" || port.scope=="target_id";
        port.key=source.substr(colon+1);
        if (port.scope=="argument") return kernel::definition_detail::Identifier(port.key);
        if (port.scope=="in.count" || port.scope=="out.count" || port.scope=="linked") return !port.key.empty();
        if (port.scope=="entity") {
            const auto split=port.key.find(':');
            if (split==std::string::npos || !core::ParseJsonInteger(port.key.substr(0,split),port.subject) || !port.subject) return false;
            port.key.erase(0,split+1);
        } else if (port.scope!="actor" && port.scope!="target") return false;
        return core::ParseJsonInteger(port.key,port.field) && port.field;
    }

    bool Read(const Value& item,const Spec& spec,std::string& error) {
        name=spec.capability_id;
        model_id=spec.model_id;
        profile=spec.kind;
        const auto fail=[&](std::string message){error=name+" "+message;return false;};
        const auto* inputs=DeclaredState::Rows(item,"inputs");
        const auto* writes=DeclaredState::Rows(item,"writes");
        if (!inputs || inputs->size()>64 || !writes || writes->size()>256)
            return fail("invalid model inputs or writes");
        const auto* action=core::Member(item,"action");
        interactive=action!=nullptr;
        if (interactive && (spec.every || !spec.rule_id || DeclaredState::Text(*action,"name").empty() || writes->empty()))
            return fail("an action requires a name and write scope on an unscheduled rule");
        if (spec.kind=="native_shared" && !writes->empty()) return fail("a native query cannot write world state");
        std::set<std::string> names;
        for (const auto& input:*inputs) {
            auto& port=ports.emplace_back();
            if (!ParsePort(input,port) || !names.insert(port.id).second)
                return fail("invalid or duplicate input "+port.id);
            if (!interactive && (port.scope=="argument" || port.scope=="target" || port.scope=="target_id" || port.scope=="linked"))
                return fail("an argument or target needs an action binding");
        }
        if (spec.kind=="native_shared" && !ports.empty() && ports.size()!=2)
            return fail("a native query requires exactly two integer inputs");
        for (const auto& entry:*writes) {
            u64 id{};
            const auto scope=DeclaredState::Text(entry,"to","actor");
            if (!DeclaredState::Id(entry,"field",id) || id>(std::numeric_limits<u32>::max)() ||
                (scope!="actor" && scope!="target" && scope!="any") ||
                !outputs.emplace(static_cast<u32>(id),scope).second || (!interactive && scope=="target"))
                return fail("invalid effect scope");
        }
        return true;
    }

    static bool Parameters(const kernel::ActionRequest& request,Value& result) {
        if (request.parameters.empty()) {
            result=Value(Value::Object{});
            return true;
        }
        const auto encoded=std::span(reinterpret_cast<const std::uint8_t*>(request.parameters.data()),request.parameters.size());
        Value args;
        if (core::DecodeValue(encoded,args)!=core::ValueError::NONE) return false;
        const auto* body=kernel::definition_detail::Text(core::Member(args,"payload"));
        return body && core::ParseJson(*body,result)==core::JsonError::NONE;
    }

    static bool NumberValue(const Value& value,Scalar& out) {
        return native_definition_detail::NativeValue(value,Kind::SIGNED_INTEGER,out) ||
            native_definition_detail::NativeValue(value,Kind::REAL,out) ||
            native_definition_detail::NativeValue(value,Kind::BOOLEAN,out) ||
            native_definition_detail::NativeValue(value,Kind::TEXT,out);
    }

    bool ReadInputs(const Snapshot& snapshot,Identity subject,Identity target,const Value& args,
                    std::vector<Scalar>& readings,std::string& error) const {
        std::optional<std::map<DeclaredState::Link,kernel::RelationIdentity>> links;
        for (const auto& port:ports) {
            std::optional<Scalar> value;
            if (port.scope=="time") value=Scalar(static_cast<i64>(snapshot.time));
            else if (port.scope=="actor_id" || port.scope=="target_id" || port.scope=="revision") {
                const auto n=port.scope=="actor_id"?subject.value:port.scope=="target_id"?target.value:snapshot.revision;
                if (n<=static_cast<u64>((std::numeric_limits<i64>::max)())) value=Scalar(static_cast<i64>(n));
            } else if (port.scope=="argument") {
                const auto* raw=core::Member(args,port.key);
                Scalar item;
                if (raw && NumberValue(*raw,item)) value=std::move(item);
            } else if (port.field) {
                const auto owner=port.scope=="actor"?subject:port.scope=="target"?target:Identity{port.subject};
                value=snapshot.ReadField(owner,port.field);
            } else {
                if (!links) links=DeclaredState::Links(snapshot);
                if (port.scope=="linked") value=Scalar(links->contains(DeclaredState::Link{subject.value,target.value,port.key}));
                else {
                    i64 count{};
                    for (const auto& [edge,_]:*links) {
                        const auto& [from,to,label]=edge;
                        if (port.key==label && (port.scope=="in.count"?to:from)==subject.value) ++count;
                    }
                    value=Scalar(count);
                }
            }
            if (!value) {error=name+" 缺少输入 "+port.id;return false;}
            readings.push_back(std::move(*value));
        }
        return true;
    }

    void Observe(const kernel::ActionSnapshot& snapshot,const std::vector<Scalar>& readings,
                 const kernel::ActionEvaluation& result,const Value& arguments,
                 std::span<const Identity> spatial={},bool more=false,std::array<core::u32,3> axes={}) const {
        if (!snapshot.observations) return;
        Value::Array names,sources,values,reads,writes;
        std::optional<std::map<DeclaredState::Link,kernel::RelationIdentity>> links;
        const auto add_field=[&](const std::string& id,Identity owner,u32 field) {
            reads.emplace_back(Value::Object{{"port",Value(id)},{"entity",Value(std::to_string(owner.value))},
                {"field",Value(std::to_string(field))}});
        };
        for (std::size_t i=0;i<readings.size();++i) {
            values.push_back(native_definition_detail::CommonValue(readings[i]));
            if (ports.empty()) {
                const std::string key=i==0?"time":"actor_id";
                names.emplace_back(key);
                sources.emplace_back(key);
                continue;
            }
            const auto& port=ports.at(i);
            names.emplace_back(port.id);
            auto input=port.scope;
            if (port.subject) input+=":"+std::to_string(port.subject);
            if (!port.key.empty()) input+=":"+port.key;
            sources.emplace_back(std::move(input));
            if (port.field) {
                add_field(port.id,port.scope=="actor"?snapshot.request.actor:
                    port.scope=="target"?snapshot.request.target:Identity{port.subject},port.field);
            } else if (port.scope=="linked" || port.scope=="in.count" || port.scope=="out.count") {
                const bool incoming=port.scope=="in.count";
                const auto anchor=snapshot.request.actor.value;
                Value::Array members,facts;
                if (!links) links=DeclaredState::Links(snapshot);
                for (const auto& [edge,id]:*links) {
                    const auto& [from,to,label]=edge;
                    if (label!=port.key || (incoming?to:from)!=anchor ||
                        (port.scope=="linked" && to!=snapshot.request.target.value)) continue;
                    const auto peer=std::to_string(incoming?from:to);
                    const auto& fact=snapshot.relations.Get()->facts.at(id);
                    members.emplace_back(peer);
                    facts.emplace_back(Value::Object{{"id",Value(std::to_string(id.value))},{"peer",Value(peer)},
                        {"created",Value(std::to_string(fact.created.revision))},
                        {"rule_id",Value(std::to_string(fact.created.rule_id))}});
                }
                reads.emplace_back(Value::Object{{"port",Value(port.id)},{"relation",Value(port.key)},
                    {"direction",Value(incoming?"in":"out")},{"anchor",Value(std::to_string(anchor))},
                    {"metric",Value(port.scope=="linked"?"linked":"count")},
                    {"members",Value(std::move(members))},{"facts",Value(std::move(facts))}});
            }
        }
        for (const auto entity:spatial)
            for (const auto field:axes)
                if (field && snapshot.ReadField(entity,field)) add_field("position",entity,field);
        for (const auto& item:result.mutations) {
            writes.emplace_back(Value::Object{{"entity",Value(std::to_string(item.entity.value))},
                {"field",Value(std::to_string(item.field_id))},{"op",Value(item.operation==kernel::MutationOp::ADD?"add":"set")},
                {"value",native_definition_detail::CommonValue(item.value)}});
            if (item.operation==kernel::MutationOp::ADD) {
                add_field("initial",item.entity,item.field_id);
                std::get<Value::Object>(reads.back().data).emplace_back("accumulator",Value(true));
            }
        }
        Value::Object capture{{"id",Value(name)},{"model",Value(model_id)},{"extension",Value(profile)},
            {"ports",Value(std::move(names))},{"sources",Value(std::move(sources))},{"args",Value(std::move(values))},
            {"reads",Value(std::move(reads))},{"writes",Value(std::move(writes))},{"executed",Value(true)}};
        if (profile=="worker" && interactive) capture.emplace_back("parameters",arguments);
        if (more) capture.emplace_back("spatial_truncated",Value(true));
        snapshot.observations->emplace_back(std::move(capture));
    }

    bool Allows(const kernel::ActionSnapshot& snapshot,Identity entity,u32 field) const {
        if (outputs.empty()) return true;
        const auto it=outputs.find(field);
        return it!=outputs.end() && (it->second=="any" ||
            (it->second=="actor"?snapshot.request.actor:snapshot.request.target)==entity);
    }

    Value Named(const std::vector<Scalar>& readings) const {
        Value::Object result;
        for (std::size_t i=0;i<readings.size();++i)
            result.emplace_back(ports.at(i).id,native_definition_detail::CommonValue(readings[i]));
        return Value(std::move(result));
    }

    static bool Integer(const Scalar& scalar,i64& number) {
        if (const auto* v=std::get_if<i64>(&scalar.StorageValue())) {number=*v;return true;}
        if (const auto* v=std::get_if<bool>(&scalar.StorageValue())) {number=*v?1:0;return true;}
        return false;
    }

    bool WasmInputs(const WasmFuncType& type,const Snapshot& snapshot,Identity actor,Identity target,
                    const Value& params,i64 first,std::vector<WasmValue>& values,std::string& error,
                    std::vector<Scalar>* observed=nullptr) const {
        std::vector<Scalar> readings;
        if (!ports.empty()) {
            if (!ReadInputs(snapshot,actor,target,params,readings,error)) return false;
        } else {
            if (!type.params.empty()) readings.emplace_back(first);
            if (type.params.size()>1) readings.emplace_back(static_cast<i64>(actor.value));
        }
        if (readings.size()!=type.params.size()) {error=name+" 的端口数与导出函数不一致";return false;}
        for (std::size_t i=0;i<readings.size();++i) {
            const auto& scalar=readings[i];
            const auto kind=type.params[i];
            i64 n{};
            if (kind==WasmValType::I32 || kind==WasmValType::I64) {
                if (!Integer(scalar,n) || (kind==WasmValType::I32 && !std::in_range<core::i32>(n))) {
                    error=name+" 需要范围内的整数端口";
                    return false;
                }
                values.push_back(kind==WasmValType::I64?WasmValue::MakeI64(n):WasmValue::MakeI32(static_cast<core::i32>(n)));
            } else {
                const auto* real=std::get_if<double>(&scalar.StorageValue());
                if (!real && !Integer(scalar,n)) {error=name+" 需要数值端口";return false;}
                const auto number=real?*real:static_cast<double>(n);
                if (!std::isfinite(number) || (kind==WasmValType::F32 &&
                    std::abs(number)>static_cast<double>((std::numeric_limits<float>::max)()))) {
                    error=name+" 的输入超出浮点范围";
                    return false;
                }
                values.push_back(kind==WasmValType::F64?WasmValue::MakeF64(number):WasmValue::MakeF32(static_cast<float>(number)));
            }
        }
        if (observed) *observed=std::move(readings);
        return true;
    }
};

} // namespace worldloom::package
