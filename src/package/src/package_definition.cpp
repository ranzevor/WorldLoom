#include <worldloom/package/object_state.hpp>
#include <worldloom/package/package_model.hpp>

namespace worldloom::package {
using namespace package_model;

core::Value NonSpatialDefaultProjectionAdapter::BuildManifestJson(
    std::string_view world_key,
    const kernel::WorldSnapshot& snap
) const {
    using core::Value;
    const auto MakeInt=[](std::int64_t n){return Value(core::Decimal{std::to_string(n)});};
    return Value(Value::Object{
        {"schema", Value("worldloom.presentation-manifest/1")},
        {"world_key", Value(std::string(world_key))},
        {"display_name", Value(display_name_)},
        {"renderer_kind", Value("generic_actor_view")},
        {"dimensions", MakeInt(0)},
        {"chunk_size", Value(Value::Array{MakeInt(0), MakeInt(0), MakeInt(0)})},
        {"world_bounds", Value(Value::Array{MakeInt(0), MakeInt(0)})},
        {"revision", MakeInt(static_cast<std::int64_t>(snap.revision))},
        {"world_time", MakeInt(static_cast<std::int64_t>(snap.time))},
        {"entity_count", MakeInt(static_cast<std::int64_t>(snap.entities.size()))},
        {"hud_schema", hud_schema_},
        {"controls_schema", controls_schema_},
    });
}


bool PrepareObjectDefinition(const Value& definition,const Value& content,const Value& parameters,
    const std::string& title,PackageAssembly& assembly,std::string& error) {
    auto state=std::make_shared<DeclaredState>();
    if (!state->Read(definition,parameters,title,error)) return false;
    auto shared=std::make_shared<PackageContext>();
    shared->object_state=state;
    shared->instance_parameters=parameters;
    const auto section=[&](std::string_view key) {
        const auto* value=core::Member(content,key);
        return value?*value:Value(Value::Object{});
    };
    shared->projection=std::make_shared<NonSpatialDefaultProjectionAdapter>(title,section("hud_schema"),section("controls_schema"));
    assembly.context=shared;
    assembly.relations=DeclaredState::RelationOptions();
    assembly.bindings=state->bindings;
    assembly.fields=state->fields;
    assembly.entities=state->entities;
    assembly.payload_rules.insert(DeclaredState::edit_rule);
    const auto name=std::string(DeclaredState::capability);
    auto model=MakeModelSkeleton(name,
        {{DeclaredState::edit_rule,{"worldloom.object.change",1,0x574C4F424A31ULL}}},
        [state](kernel::WorldRuntime& rt,std::string*) {
            kernel::RuleDefinition change;
            change.source={"worldloom.object.change",1,0x574C4F424A31ULL};
            change.evaluator=[state](const kernel::ActionSnapshot& snap) {
                kernel::ActionEvaluation result;
                Value patch;
                if (snap.request.actor.value!=10 || !DecodePayload(snap.request.parameters,patch) ||
                    !state->Effects(snap,patch,result,nullptr,result.reason)) {
                    kernel::ActionEvaluation denial;
                    denial.state=kernel::ActionState::REJECTED;
                    denial.reason=result.reason.empty()?"Invalid object edit":std::move(result.reason);
                    return denial;
                }
                return result;
            };
            return rt.RegisterRuleSet(DeclaredState::edit_rule,change);
        },
        [state,name](const kernel::WorldSnapshot& snap,kernel::PersistentIdentity id,std::string_view,
                     WorldModelQueryResult* out,std::string*) {
            out->source=name;
            const auto found=snap.entities.find(id);
            if (found==snap.entities.end()) {
                out->knowledge=WorldModelKnowledge::UNKNOWN;
                out->reason="Entity is not present";
                return core::ErrorCode::SUCCESS;
            }
            Value::Object properties;
            for (const auto& binding:state->bindings) {
                const auto it=found->second.fields.find(binding.field_id);
                if (it!=found->second.fields.end())
                    properties.emplace_back(binding.key.second,native_definition_detail::CommonValue(it->second));
            }
            Value::Array links;
            for (const auto& [edge,relation]:DeclaredState::Links(snap)) {
                const auto& [from,to,label]=edge;
                if (from==id.value || to==id.value)
                    links.emplace_back(Value::Object{{"id",Value(std::to_string(relation.value))},
                        {"from",Value(std::to_string(from))},{"to",Value(std::to_string(to))},{"label",Value(label)}});
            }
            std::string encoded;
            if (core::SerializeCanonicalJson(Value(Value::Object{{"fields",Value(std::move(properties))},
                {"links",Value(std::move(links))}}),encoded)!=core::JsonError::NONE)
                return core::ErrorCode::ERR_WORLD_DEFINITION_INVALID;
            out->knowledge=WorldModelKnowledge::KNOWN;
            out->value=kernel::PropertyValue(std::move(encoded));
            return core::ErrorCode::SUCCESS;
        });
    model.contract.time_unit=state->time_unit;
    model.contract.queries={{"object_state","Current object fields and incident links","json",kernel::PropertyValueKind::TEXT}};
    model.contract.retained_semantics={"object_state","relations"};
    model.contract.implementation_fingerprint=0x574C4F424A31ULL;
    assembly.providers.push_back(WrapProvider(name,std::move(model)));
    return true;
}

RuntimeError BuildPackageDefinition(
    const PackageAssembly& assembly,
    std::string_view world_def_id,
    std::span<const std::string> capability_ids,
    const core::Value& instantiation_params,
    DefinitionCatalog& out_catalog,
    kernel::DefinitionLease& out_world_lease,
    std::vector<std::shared_ptr<const NativeModelProvider>>& out_providers,
    std::string* out_error,
    std::span<const std::shared_ptr<const NativeModelProvider>> extra_providers
) {
    if (!assembly.context || assembly.entities.empty()) {
        if (out_error) *out_error = "Missing package state or entities";
        return RuntimeError::ERR_WORLD_DEFINITION_INVALID;
    }
    const std::string auth = "worldloom.builtin";
    auto fail = [&](const std::string& msg) {
        if (out_error) *out_error = msg;
        return RuntimeError::ERR_WORLD_DEFINITION_INVALID;
    };

    auto pub_raw = [&](const ResourceRef& ref, std::string_view payload) -> VersionRef {
        const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
        VersionRef vref{ref, "1", kernel::definition_detail::Digest(bytes)};
        if (out_catalog.RegisterArtifact(vref, bytes, out_catalog.Snapshot().Revision()) != DefinitionError::NONE) return {};
        return vref;
    };

    const VersionRef semantics = pub_raw({auth, "semantics", "worldloom.generic.v1"}, "worldloom.generic.semantics/1");
    if (semantics.content_id.empty()) return fail("Failed to publish semantics");

    VersionRef fc_base, class_def_s, class_op_s, dyn_class_s, cap_s, map_s, dyn_world_s;
    if (narrative::InstallFieldClassSchema(out_catalog, {auth, "schema", "field-class"}, out_catalog.Snapshot().Revision(), fc_base) != DefinitionError::NONE ||
        narrative::InstallClassDefinitionSchema(out_catalog, {auth, "schema", "class-def"}, out_catalog.Snapshot().Revision(), class_def_s) != DefinitionError::NONE ||
        narrative::InstallClassOperationSchema(out_catalog, {auth, "schema", "class-op"}, out_catalog.Snapshot().Revision(), class_op_s) != DefinitionError::NONE ||
        narrative::InstallClassDynamicOperationSchema(out_catalog, {auth, "schema", "class-dyn-op"}, out_catalog.Snapshot().Revision(), dyn_class_s) != DefinitionError::NONE ||
        InstallCapabilityContractSchema(out_catalog, {auth, "schema", "cap-contract"}, out_catalog.Snapshot().Revision(), cap_s) != DefinitionError::NONE ||
        InstallCapabilityMappingSchema(out_catalog, {auth, "schema", "cap-mapping"}, out_catalog.Snapshot().Revision(), map_s) != DefinitionError::NONE ||
        InstallNativeDynamicWorldSchema(out_catalog, {auth, "schema", "native-dyn-world"}, out_catalog.Snapshot().Revision(), dyn_world_s) != DefinitionError::NONE) {
        return fail("Failed to install core DefinitionCatalog schemas");
    }

    // Parameter schema
    const std::string_view pschema = R"json({"$schema":"https://json-schema.org/draft/2020-12/schema","$id":"urn:worldloom:generic-model-params:1","type":"object"})json";
    const auto pspan = std::span(reinterpret_cast<const std::uint8_t*>(pschema.data()), pschema.size());
    VersionRef param_schema{{auth, "schema", "generic-params"}, "1", kernel::definition_detail::Digest(pspan)};
    if (out_catalog.RegisterArtifact(param_schema, pspan, out_catalog.Snapshot().Revision(),
        [](const DefinitionBody& in, const DefinitionSnapshot&, core::Value& norm, DefinitionDiagnostic*, const ResourceRef*) {
            norm = in.content;
            return DefinitionError::NONE;
        }) != DefinitionError::NONE) {
        return fail("Failed to register generic param schema");
    }

    VersionRef rel_opts_ref;
    if (RegisterNativeRelationOptions(out_catalog, {auth, "configuration", "generic-relations"},
            assembly.relations,
            out_catalog.Snapshot().Revision(), rel_opts_ref) != DefinitionError::NONE) {
        return fail("Failed to register generic relation options");
    }

    const auto eff_ref = pub_raw({auth, "effect", "state_and_relations"}, "effect.state_and_relations/1");
    const ResourceRef op_ref{auth, "operation", "build_generic_world"};
    auto pub_def = [&](const ResourceRef& ref, const DefinitionBody& body) -> VersionRef {
        kernel::CompiledDefinition compiled;
        DefinitionDiagnostic diag;
        if (out_catalog.Compile(body, compiled, &diag) != DefinitionError::NONE) {
            if (out_error) *out_error = "Compile failed (" + ref.id + "): " + diag.message;
            return {};
        }
        kernel::DefinitionLease lease;
        if (out_catalog.Register(compiled, ref, "1", op_ref, out_catalog.Snapshot().Revision(), lease, &diag) != DefinitionError::NONE ||
            !lease.Record()) {
            if (out_error) *out_error = "Register failed (" + ref.id + "): " + diag.message;
            return {};
        }
        return lease.Record()->reference;
    };

    auto raw_providers=assembly.providers;
    for (const auto& ep : extra_providers) {
        if (ep) raw_providers.push_back(ep);
    }
    if (raw_providers.empty()) return fail("No computation or state capabilities declared");
    for (const auto& required:capability_ids) {
        const bool provided=std::any_of(raw_providers.begin(),raw_providers.end(),[&](const auto& provider) {
            if (provider->resource.id==required) return true;
            return std::any_of(provider->descriptor.capabilities.begin(),provider->descriptor.capabilities.end(),
                [&](const auto& entry){return entry.reference.resource.id==required;});
        });
        if (!provided) return fail("Unavailable capability for the selected world definition: "+required);
    }
    out_providers.clear();
    out_providers.reserve(raw_providers.size());

    std::vector<VersionRef> model_refs;
    std::vector<NativeCapabilityRequirement> reqs;
    std::vector<NativeQueryBinding> queries;
    std::vector<narrative::ClassBehaviorBinding> behaviors;
    std::vector<narrative::ClassOperationContract> ops;

    const auto& all_bindings=assembly.bindings;
    std::vector<narrative::ClassOperationField> all_writes;
    all_writes.reserve(all_bindings.size());
    for (const auto& b : all_bindings) all_writes.push_back({"any", b.key.first, b.key.second});

    for (const auto& base_prov : raw_providers) {
        auto prov = std::make_shared<NativeModelProvider>(*base_prov);
        const auto impl_art = pub_raw({auth, "artifact", prov->resource.id + ".impl"}, model_detail::Canonical(prov->descriptor.contract));
        if (impl_art.content_id.empty()) return fail("Failed to publish model implementation artifact for " + prov->resource.id);
        prov->descriptor.implementation = impl_art;
        prov->descriptor.parameter_schema = param_schema;
        prov->descriptor.capabilities.clear();

        std::vector<std::pair<std::uint64_t, VersionRef>> rule_caps;
        for (const auto& [rid, rsrc] : prov->descriptor.contract.rule_sources) {
            const std::string cid = "cap." + rsrc.id;
            const auto m_art = pub_raw({auth, "meaning", "meaning." + rsrc.id}, "meaning." + rsrc.id + "/1");
            CapabilityContract cc;
            cc.identity = {auth, "capability", cid};
            cc.meaning = m_art;
            cc.phases = {"instant"};
            cc.output = {"value", m_art, "integer", "status", core::Decimal{"0"}, core::Decimal{"1"}, std::nullopt};
            cc.effects = {eff_ref};
            cc.results = {"completed", "rejected"};
            const auto cref = pub_def(cc.identity, CapabilityContractBody(cap_s, semantics, cc));
            if (cref.content_id.empty()) return RuntimeError::ERR_WORLD_DEFINITION_INVALID;
            prov->descriptor.capabilities.push_back({cref, rid, ""});
            rule_caps.emplace_back(rid, cref);
        }

        if (prov->descriptor.contract.rule_sources.empty() || !base_prov->descriptor.capabilities.empty() ||
            prov->resource.id==DeclaredState::capability) {
            for (const auto& query : prov->descriptor.contract.queries) {
                const auto declared = std::find_if(base_prov->descriptor.capabilities.begin(), base_prov->descriptor.capabilities.end(),
                    [&](const auto& binding) { return binding.query == query.id; });
                const auto id = declared != base_prov->descriptor.capabilities.end() ? declared->reference.resource.id
                                                                                    : prov->resource.id + "." + query.id;
                const auto meaning = pub_raw({auth, "meaning", "meaning." + id}, query.meaning);
                CapabilityContract cc;
                cc.identity = {auth, "capability", id};
                cc.meaning = meaning;
                cc.phases = {"query"};
                cc.results = {"known", "unknown", "unsupported"};
                std::string type = "integer";
                if (query.kind == kernel::PropertyValueKind::BOOLEAN) type = "boolean";
                else if (query.kind == kernel::PropertyValueKind::TEXT) type = "string";
                else if (query.kind == kernel::PropertyValueKind::REAL) type = "number";
                cc.output = {"value", meaning, type, query.unit, std::nullopt, std::nullopt, std::nullopt};
                auto ref = pub_def(cc.identity, CapabilityContractBody(cap_s, semantics, cc));
                if (ref.content_id.empty()) return RuntimeError::ERR_WORLD_DEFINITION_INVALID;
                prov->descriptor.capabilities.push_back({std::move(ref), 0, query.id});
            }
        }
        // Register each provider's model artifact after its implementation/schema/capabilities exist
        VersionRef mref;
        DefinitionDiagnostic mdiag;
        const auto mrc = RegisterNativeModelArtifact(out_catalog, *prov,
            out_catalog.Snapshot().Revision(), mref, &mdiag);
        if (mrc != DefinitionError::NONE) {
            return fail("RegisterNativeModelArtifact failed for " + prov->resource.id + ": " + mdiag.message);
        }
        model_refs.push_back(mref);
        out_providers.push_back(prov);
        for (const auto& capability : prov->descriptor.capabilities) {
            if (capability.query.empty()) continue;
            reqs.push_back({mref, capability.reference});
            queries.push_back({capability.reference.resource.id, mref, capability.reference, capability.reference, {}, {}});
        }

        for (const auto& [rid, cref] : rule_caps) {
            reqs.push_back({mref, cref});
            const std::string beh = "beh_" + std::to_string(rid);
            behaviors.push_back({beh, mref, cref, rid, {}});
            narrative::ClassOperationContract opc;
            opc.behavior = beh;
            if (assembly.payload_rules.contains(rid)) {
                narrative::ClassOperationConstraint payload_param;
                payload_param.field = {"parameter", "", "payload"};
                payload_param.type = "string";
                payload_param.unit = "";
                opc.eligibility.push_back(std::move(payload_param));
            }
            opc.writes = all_writes;
            opc.relations = true;
            opc.spawns = !assembly.spawnable.empty();
            ops.push_back(std::move(opc));
        }
    }

    auto make_field = [](std::string comp, std::string field, std::string type, core::Value def_val) {
        narrative::ClassField f;
        f.component = std::move(comp);
        f.id = std::move(field);
        f.type = std::move(type);
        f.default_value = std::move(def_val);
        return f;
    };
    auto dec = [](std::string s) {
        std::string n;
        (void)core::NormalizeNumber(s, n);
        return core::Value(core::Decimal{std::move(n)});
    };

    std::vector<narrative::ClassField> all_fields;
    if (!assembly.fields.empty()) all_fields=assembly.fields;
    else for (const auto& b : all_bindings) {
        if (b.kind == kernel::PropertyValueKind::BOOLEAN) all_fields.push_back(make_field(b.key.first, b.key.second, "boolean", core::Value(false)));
        else if (b.kind == kernel::PropertyValueKind::TEXT) all_fields.push_back(make_field(b.key.first, b.key.second, "string", core::Value("")));
        else if (b.kind == kernel::PropertyValueKind::REAL) all_fields.push_back(make_field(b.key.first, b.key.second, "number", dec("0")));
        else all_fields.push_back(make_field(b.key.first, b.key.second, "integer", dec("0")));
    }

    const ResourceRef auth_cls_res{auth, "definition", "class.worldloom.world_authority"};
    const auto auth_cls = pub_def(auth_cls_res,
        narrative::ClassDynamicOperationBody(dyn_class_s, semantics, auth_cls_res, all_fields, behaviors, ops, {}));
    if (auth_cls.content_id.empty()) return RuntimeError::ERR_WORLD_DEFINITION_INVALID;

    const ResourceRef dyn_cls_res{auth, "definition", "class.worldloom.generic_entity"};
    const auto dyn_cls = pub_def(dyn_cls_res,
        narrative::ClassDynamicOperationBody(dyn_class_s, semantics, dyn_cls_res, all_fields, behaviors, ops, {}));
    if (dyn_cls.content_id.empty()) return RuntimeError::ERR_WORLD_DEFINITION_INVALID;

    NativeWorldDefinition wdef;
    wdef.identity = {auth, "definition", std::string(world_def_id)};
    wdef.runtime_options = rel_opts_ref;
    wdef.time_domain = 1;
    wdef.definition_version = 1;
    wdef.time_domain_version = 1;
    wdef.initial_time = 0;
    wdef.authority = assembly.authority;
    wdef.fields = all_bindings;
    wdef.class_tag_field = assembly.class_tag;

    wdef.entities=assembly.entities;
    for (auto& entity:wdef.entities) entity.class_definition=entity.id==wdef.authority?auth_cls:dyn_cls;
    for (const auto& tag:assembly.spawnable) {
        auto binding=dyn_cls;
        if (const auto selected=assembly.components.find(tag);selected!=assembly.components.end()) {
            std::vector<narrative::ClassField> fields;
            for (const auto& field:all_fields)
                if (selected->second.contains(field.component)) fields.push_back(field);
            const ResourceRef resource{auth,"definition","class.worldloom."+tag};
            binding=pub_def(resource,narrative::ClassDynamicOperationBody(dyn_class_s,semantics,resource,fields,{},{},{}));
            if (binding.content_id.empty()) return fail("Invalid component selection for "+resource.id);
        }
        wdef.spawnable_classes.push_back({tag,binding});
    }

    for (const auto& mref : model_refs) {
        wdef.models.push_back({mref, std::holds_alternative<core::Value::Object>(instantiation_params.data)
            ? instantiation_params : core::Value(core::Value::Object{})});
    }
    wdef.requirements = std::move(reqs);
    wdef.query_bindings = std::move(queries);

    DefinitionBody wbody;
    DefinitionDiagnostic wdiag;
    if (NativeWorldBody(wdef, dyn_world_s, semantics, out_catalog.Snapshot(), wbody, &wdiag) != DefinitionError::NONE) {
        return fail("NativeWorldBody failed: " + wdiag.message);
    }
    const auto wver = pub_def(wdef.identity, wbody);
    if (wver.content_id.empty()) return RuntimeError::ERR_WORLD_DEFINITION_INVALID;
    out_world_lease = out_catalog.Acquire(wver);
    return out_world_lease.Record() != nullptr ? RuntimeError::SUCCESS : fail("Failed to acquire world definition lease");
}

} // namespace worldloom::package
