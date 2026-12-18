#pragma once

#include <worldloom/package/definition_runtime.hpp>
#include <set>
#include <tuple>

namespace worldloom::package {

// The catalog belongs to the locked package. Model code and the editor both
// address its properties by the same numeric field bindings.
struct DeclaredState {
    static constexpr kernel::RuleId edit_rule=3999;
    static constexpr std::string_view capability="worldloom.model.object_state.v1";
    static constexpr kernel::RelationTypeKey named_link{1,1};
    using Kind=kernel::PropertyValueKind;
    using Link=std::tuple<core::u64,core::u64,std::string>;
    struct Property {
        NativeFieldBinding binding;
        narrative::ClassField definition;
        std::string label;
        bool editable{};
        bool published{};
    };
    std::map<std::string,Property> properties;
    std::vector<NativeEntityDefinition> entities;
    std::vector<NativeFieldBinding> bindings;
    std::vector<narrative::ClassField> fields;
    Value::Array initial_links;
    std::string time_unit;
    std::set<std::string> relations;

    static std::string Text(const Value& value,std::string_view field,std::string default_value={}) {
        const auto* ptr=kernel::definition_detail::Text(core::Member(value,field));
        return ptr?*ptr:std::move(default_value);
    }
    static bool Id(const Value& value,std::string_view key,core::u64& id) {
        const auto* input=core::Member(value,key);
        if (!input) return false;
        const auto* n=std::get_if<core::Decimal>(&input->data);
        const auto* s=std::get_if<std::string>(&input->data);
        return (n?core::ParseJsonInteger(n->text,id):s && core::ParseJsonInteger(*s,id)) && id && id<=9007199254740991ULL;
    }
    static const Value::Array* Rows(const Value& value,std::string_view key) {
        static const Value::Array empty;
        const auto* list=core::Member(value,key);
        return list?std::get_if<Value::Array>(&list->data):&empty;
    }
    static kernel::RelationOptions RelationOptions() {
        kernel::RelationOptions options;
        options.limits.source={"worldloom.object.links",1,1};
        options.limits.max_facts=65536;
        options.limits.max_effects_per_settlement=4096;
        kernel::RelationTypeDefinition link;
        link.source=options.limits.source;
        link.key=named_link;
        link.meaning="directed_link";
        link.roles={{1,"from",1,1,false},{2,"to",1,1,false}};
        link.attributes.emplace(1,kernel::RelationAttributeDefinition{1,Kind::TEXT,true,"label",""});
        link.allow_entity_across_roles=true;
        options.types.emplace(named_link,std::move(link));
        return options;
    }
    static bool ReadLink(const Value& row,Link& link) {
        auto& [from,to,label]=link;
        label=Text(row,"label");
        return Id(row,"from",from) && Id(row,"to",to) && !label.empty() && core::ValidUtf8(label,256);
    }
    static std::optional<Link> AsLink(const kernel::RelationFactSpec& spec) {
        if (spec.type!=named_link) return {};
        const auto it=spec.attributes.find(1);
        if (it==spec.attributes.end() || it->second.Kind()!=Kind::TEXT) return {};
        Link result;
        auto& [from,to,label]=result;
        label=std::get<std::string>(it->second.StorageValue());
        for (const auto& endpoint:spec.endpoints) {
            if (endpoint.role_id==1) from=endpoint.entity.value;
            if (endpoint.role_id==2) to=endpoint.entity.value;
        }
        if (!from || !to) return {};
        return result;
    }

    bool Read(const Value& catalog,const Value& parameters,const std::string& title,std::string& error) {
        const auto fail=[&](std::string message){error=std::move(message);return false;};
        time_unit=Text(catalog,"time_unit","tick");
        if (time_unit.empty()) return fail("Missing package time unit");
        const Value empty(Value::Object{});
        const auto* state=core::Member(catalog,"state");
        if (!state) state=&empty;
        if (!narrative::field_class_detail::AllowedMembers(*state,{"fields","entities","relations","links"}))
            return fail("Invalid package object state");
        const auto* defs=Rows(*state,"fields");
        const auto* objects=Rows(*state,"entities");
        const auto* labels=Rows(*state,"relations");
        const auto* links=Rows(*state,"links");
        if (!defs || !objects || !labels || !links || defs->size()>4094 || links->size()>4096)
            return fail("Invalid package fields, entities, relations or links");
        const auto meta=[&](const char* key,core::u32 id) {
            bindings.push_back({{"meta",key},id,Kind::TEXT});
            narrative::ClassField field;
            field.id=key;
            field.component="meta";
            field.type="string";
            field.default_value=Value("");
            fields.push_back(std::move(field));
        };
        meta("class_tag",ObjectMetadata::ClassTag);
        meta("name",ObjectMetadata::Name);
        std::set<core::u64> used;
        for (const auto& row:*defs) {
            Property item;
            core::u64 fid{};
            auto& field=item.definition;
            field.id=Text(row,"name");
            field.component=Text(row,"component","state");
            if (!Id(row,"id",fid) || fid<256 || fid>(std::numeric_limits<core::u32>::max)() || !used.insert(fid).second ||
                field.id=="name" || field.id=="class_tag" || !kernel::definition_detail::Identifier(field.id) ||
                !kernel::definition_detail::Identifier(field.component) || properties.contains(field.id))
                return fail("Invalid package property name or id (expected a unique id from 256): "+field.id);
            const auto kind=Text(row,"kind");
            const auto type=kind=="bool"?"boolean":kind=="text"?"string":kind=="real"?"number":kind=="int"?"integer":"";
            Value::Object domain{{"unit",Value(Text(row,"unit"))},{"type",Value(type)}};
            for (const auto* name:{"min","max","allowed"})
                if (const auto* value=core::Member(row,name)) domain.emplace_back(name,*value);
            if (!narrative::field_class_detail::ParseDomain(Value(std::move(domain)),field))
                return fail("Invalid domain for package property: "+field.id);
            item.binding={{field.component,field.id},static_cast<core::u32>(fid),kind=="text"?Kind::TEXT:
                kind=="int"?Kind::SIGNED_INTEGER:kind=="bool"?Kind::BOOLEAN:Kind::REAL};
            const auto parameter=Text(row,"parameter");
            const auto* initial=parameter.empty()?nullptr:core::Member(parameters,parameter);
            if (!initial) initial=core::Member(row,"initial");
            kernel::PropertyValue native;
            if (!initial || !native_definition_detail::NativeValue(*initial,item.binding.kind,native) ||
                !narrative::field_class_detail::Within(field,field.default_value=native_definition_detail::CommonValue(native)))
                return fail("Invalid initial value for package property: "+field.id);
            const auto visibility=Text(row,"visibility","public");
            const auto* editable=core::Member(row,"editable");
            if ((visibility!="public" && visibility!="author_only") || (editable && !std::holds_alternative<bool>(editable->data)))
                return fail("Invalid package property access: "+field.id);
            item.editable=!editable || *editable==Value(true);
            item.published=visibility=="public";
            item.label=Text(row,"label",field.id);
            bindings.push_back(item.binding);
            fields.push_back(field);
            properties.emplace(fields.back().id,std::move(item));
        }
        std::set<core::u64> ids;
        for (const auto& row:*objects) {
            NativeEntityDefinition entity;
            const auto name=Text(row,"name");
            if (name.empty() || !Id(row,"id",entity.id) || !ids.insert(entity.id).second)
                return fail("Invalid package object name or duplicate id: "+name);
            auto category=Text(row,"category",entity.id==10?"world_authority":"entity");
            if (category.empty() || (category=="world_authority")!=(entity.id==10))
                return fail("Only package authority 10 may use world_authority");
            entity.overrides={{{"meta","class_tag"},Value(category)},{{"meta","name"},Value(name)}};
            if (const auto* raw=core::Member(row,"values")) {
                const auto* entries=std::get_if<Value::Object>(&raw->data);
                if (!entries) return fail("Invalid object values: "+name);
                for (const auto& [key,source]:*entries) {
                    const auto it=properties.find(key);
                    if (it==properties.end()) return fail("Unknown object property: "+key);
                    const auto* value=std::holds_alternative<Value::Object>(source.data)?
                        core::Member(parameters,Text(source,"parameter")):&source;
                    kernel::PropertyValue native;
                    if (!value || !native_definition_detail::NativeValue(*value,it->second.binding.kind,native))
                        return fail("Invalid object property: "+name+" / "+key);
                    const auto initial=native_definition_detail::CommonValue(native);
                    if (!narrative::field_class_detail::Within(it->second.definition,initial))
                        return fail("Value outside property domain: "+name+" / "+key);
                    entity.overrides.push_back({it->second.binding.key,initial});
                }
            }
            entities.push_back(std::move(entity));
        }
        if (ids.insert(10).second) {
            NativeEntityDefinition owner;
            owner.id=10;
            owner.overrides={{{"meta","class_tag"},Value("world_authority")},{{"meta","name"},Value(title)}};
            entities.insert(entities.begin(),std::move(owner));
        }
        for (const auto& label:*labels) {
            const auto* key=std::get_if<std::string>(&label.data);
            if (!key || key->empty() || !core::ValidUtf8(*key,256) || !relations.insert(*key).second)
                return fail("Invalid or duplicate relation label");
        }
        std::set<Link> joined;
        for (const auto& row:*links) {
            Link edge;
            const auto& [from,to,label]=edge;
            if (!ReadLink(row,edge) || !ids.contains(from) || !ids.contains(to) || Text(row,"op","connect")!="connect" ||
                (!relations.empty() && !relations.contains(label)) || !joined.insert(edge).second)
                return fail("Invalid opening link: "+label);
            initial_links.push_back(row);
        }
        return true;
    }

    static std::map<Link,kernel::RelationIdentity> Links(const kernel::WorldSnapshot& snapshot) {
        std::map<Link,kernel::RelationIdentity> found;
        if (const auto* state=snapshot.relations.Get())
            for (const auto& [id,fact]:state->facts) {
                if (fact.closed || fact.spec.begin>snapshot.time ||
                    (fact.spec.planned_end && *fact.spec.planned_end<=snapshot.time)) continue;
                if (auto link=AsLink(fact.spec)) found.emplace(std::move(*link),id);
            }
        return found;
    }

    bool Effects(const kernel::WorldSnapshot& snapshot,const Value& patch,kernel::ActionEvaluation& result,
                 Value* previous,std::string& error) const {
        const auto fail=[&](std::string message){error=std::move(message);return false;};
        const auto* changes=Rows(patch,"values");
        const auto* edges=Rows(patch,"links");
        if (!changes || !edges || changes->size()>4096 || edges->size()>4096 ||
            (changes->empty() && edges->empty())) return fail("请选择要修改的属性或关系");
        std::set<std::pair<core::u64,std::string>> written;
        Value::Array old_values,old_links;
        for (const auto& row:*changes) {
            const auto field=Text(row,"field");
            const auto* value=core::Member(row,"value");
            const auto prop=properties.find(field);
            core::u64 id{};
            if (!Id(row,"entity",id) || !value || prop==properties.end() || !prop->second.editable ||
                !written.emplace(id,field).second) return fail("对象属性不可编辑或出现重复赋值 "+field);
            const auto& target=prop->second;
            const auto before=snapshot.ReadField({id},target.binding.field_id);
            kernel::PropertyValue after;
            if (!before || !native_definition_detail::NativeValue(*value,target.binding.kind,after) ||
                !narrative::field_class_detail::Within(target.definition,native_definition_detail::CommonValue(after)))
                return fail("数值、对象或属性范围无效 "+field);
            if (previous) old_values.emplace_back(Value::Object{{"entity",Value(std::to_string(id))},
                {"field",Value(field)},{"value",native_definition_detail::CommonValue(*before)}});
            result.mutations.push_back({{id},target.binding.field_id,kernel::MutationOp::SET,std::move(after)});
        }
        if (!edges->empty()) {
            const auto active=Links(snapshot);
            std::set<Link> touched;
            for (const auto& row:*edges) {
                Link edge;
                const auto& [from,to,label]=edge;
                const auto op=Text(row,"op","connect");
                if (!ReadLink(row,edge) || !snapshot.entities.contains(kernel::PersistentIdentity{from}) ||
                    !snapshot.entities.contains(kernel::PersistentIdentity{to}) || !touched.insert(edge).second ||
                    (!relations.empty() && !relations.contains(label)) || (op!="connect" && op!="disconnect"))
                    return fail("关系类型、端点或操作无效 "+label);
                const auto match=active.find(edge);
                const bool present=match!=active.end();
                if (present==(op=="connect")) return fail(present?"关系已存在 "+label:"关系已结束 "+label);
                if (previous) old_links.emplace_back(Value::Object{{"from",Value(std::to_string(from))},
                    {"to",Value(std::to_string(to))},{"label",Value(label)},
                    {"relation",Value(present?std::to_string(match->second.value):"")}});
                if (present) result.relation_effects.push_back({kernel::RelationEffectKind::CLOSE,match->second,{}});
                else {
                    kernel::RelationFactSpec spec;
                    spec.type=named_link;
                    spec.endpoints={{1,{from}},{2,{to}}};
                    spec.attributes.emplace(1,kernel::PropertyValue(label));
                    spec.begin=snapshot.time;
                    result.relation_effects.push_back({kernel::RelationEffectKind::CREATE,{},std::move(spec)});
                }
            }
        }
        if (previous) *previous=Value(Value::Object{{"values",Value(std::move(old_values))},{"links",Value(std::move(old_links))}});
        result.state=kernel::ActionState::COMPLETED;
        return true;
    }

    static bool Submit(DefinitionRuntimeSession& session,const Value& patch,std::string& error) {
        kernel::ActionRequest request;
        request.address=session.Runtime().GetAddress();
        request.actor=kernel::PersistentIdentity{session.WorldDefinition().authority};
        request.rule_id=edit_rule;
        std::string body;
        if (core::SerializeCanonicalJson(patch,body)!=core::JsonError::NONE ||
            narrative::EncodeOperationParameters(Value(Value::Object{{"payload",Value(std::move(body))}}),request.parameters)
                !=core::ValueError::NONE) {
            error="对象修改超过操作容量";
            return false;
        }
        std::shared_ptr<const kernel::ActionReceipt> receipt;
        const auto code=session.SubmitAction(request,&receipt,&error);
        if (code==core::ErrorCode::SUCCESS && receipt && receipt->Succeeded() &&
            receipt->state==kernel::ActionState::COMPLETED) return true;
        if (error.empty()) error=receipt && !receipt->reason.empty()?receipt->reason:"世界包没有接受对象修改";
        return false;
    }
};

} // namespace worldloom::package
