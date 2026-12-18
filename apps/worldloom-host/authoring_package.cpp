#include "authoring_package.hpp"
#include "authoring_pipeline.hpp"
#include "authoring_schema.hpp"
#include "studio_extension.hpp"
#include "authoring_trial.hpp"
#include "canvas_window.hpp"
#include <worldloom/package/object_state.hpp>

#include <worldloom/narrative/class_operation.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <set>

namespace worldloom::apps::authoring_package {
namespace {

using namespace core;
using namespace kernel;
using namespace package;
using namespace authoring_schema;
using common_detail::ReadString;
using sub_detail::DecU64;
using sub_detail::ReadU64Json;

Value Parameters(const LoadedWorldPackage& pkg) {
    const auto* ui=Member(pkg.definition_catalog_json,"authoring");
    const auto* labels=ui?Member(*ui,"parameters"):nullptr;
    Value::Object result;
    for (const auto& [key,spec]:std::get<Value::Object>(pkg.instantiation_params_schema.data)) {
        const auto* description=labels?Member(*labels,key):nullptr;
        const auto title=Str(spec,"title");
        result.emplace_back(key,description?*description:Value(Value::Object{{"title",Value(title.empty()?key:title)}}));
    }
    return Value(std::move(result));
}

Value ObjectEdits() {
    const auto id=Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(1)}});
    const auto scalar=Value(Value::Object{{"type",Value(Value::Array{Value("boolean"),Value("number"),Value("string")})}});
    return Sequence(ObjectSchema({
        {"kind",Enum({Value("objects")})},
        {"values",Sequence(ObjectSchema({{"entity",id},{"field",TextSchema()},{"value",scalar}}),4096)},
        {"links",Sequence(ObjectSchema({{"op",Enum({Value("connect"),Value("disconnect")})},
            {"from",id},{"to",id},{"label",TextSchema()}}),4096)}
    }),4096);
}

Value ObjectSchemaMetadata(const LoadedWorldPackage& pkg) {
    const auto* state=Member(pkg.definition_catalog_json,"state");
    Value::Object result;
    for (const auto* name:{"fields","relations"}) {
        const auto* value=state?Member(*state,name):nullptr;
        result.emplace_back(name,value?*value:Value(Value::Array{}));
    }
    return Value(std::move(result));
}

bool ObjectPreconditions(const HostedWorldSession& scene,const Value& edit,Value& before,std::string& error) {
    if (!scene.generic_shared || !scene.generic_shared->object_state || !scene.definition_session) {
        error="世界包没有声明对象状态";
        return false;
    }
    ActionEvaluation effects;
    Value actual;
    if (!scene.generic_shared->object_state->Effects(scene.definition_session->Runtime().Snapshot(),
        edit,effects,&actual,error)) return false;
    return authoring::MatchOrCapture(before,actual,error);
}

Value PackageSchema(const LoadedWorldPackage& pkg) {
    if (const auto* editor=Editor(&pkg)) return editor->schema(pkg);
    if (!pkg.extension.empty()) return {};
    return ObjectSchema({
        {"kind",Enum({Value("package")})},{"title",TextSchema()},{"summary",TextSchema()},
        {"package_id",Enum({Value(pkg.package_id)})},{"params",ObjectSchema(std::get<Value::Object>(pkg.instantiation_params_schema.data),false)},
        {"objects",ObjectEdits()}});
}
} // namespace

bool Supported(const LoadedWorldPackage& pkg) {
    return pkg.lock_verified && (pkg.extension.empty() || Editor(&pkg)) &&
        pkg.AvailableOn(package::PackageExecutionPlatform()) && std::holds_alternative<Value::Object>(pkg.instantiation_params_schema.data);
}

Value Metadata(const LoadedWorldPackage& pkg) {
    const auto* editor=Editor(&pkg);
    auto metadata=editor?editor->metadata(pkg):Value(Value::Object{{"objects",ObjectSchemaMetadata(pkg)}});
    auto& properties=std::get<Value::Object>(metadata.data);
    properties.emplace_back("parameters",Parameters(pkg));
    properties.emplace_back("initial",editor?editor->defaults():Value(Value::Object{{"objects",Value(Value::Array{})}}));
    if (const auto* authoring=Member(pkg.definition_catalog_json,"authoring")) {
        const auto selected=Str(*authoring,"editor");
        if (!selected.empty() && pkg.native_extensions) {
            for (const auto& release:pkg.native_extensions->releases)
                if (release.identity.first==selected && Member(release.manifest,"editor"))
                    properties.emplace_back("editor",Value(release.Route()));
        }
    }
    return metadata;
}

Value CatalogEntry(const LoadedWorldPackage& pkg) {
    Value::Array extensions;
    for (const auto& model:pkg.external_models) {
        Value::Object entry{{"capability_id",Value(model.capability_id)},{"model_id",Value(model.model_id)},
            {"kind",Value(model.kind)},{"platform",Value(model.platform.empty()?package::PackageExecutionPlatform():model.platform)},
            {"entry",Value(model.export_symbol)}};
        const auto lock=std::find_if(pkg.lock_entries.begin(),pkg.lock_entries.end(),[&](const auto& item){
            return item.relative_path==model.relative_path;
        });
        if (lock!=pkg.lock_entries.end()) entry.emplace_back("content_id",Value(lock->sha256_hex));
        if (model.rule_id) entry.emplace_back("rule_id",Value(std::to_string(model.rule_id)));
        if (model.every) entry.emplace_back("schedule",Value(Value::Object{
            {"every",Value(std::to_string(model.every))},{"offset",Value(std::to_string(model.offset))}}));
        extensions.emplace_back(std::move(entry));
    }
    Value::Object result{
        {"extensions",Value(std::move(extensions))},{"platform",Value(pkg.HostBound()?package::PackageExecutionPlatform():"portable")},
        {"package_id",Value(pkg.package_id)},{"display_name",Value(pkg.display_name)},
        {"dimensions",DecI64(pkg.dimensions)},{"version",Value(pkg.version_text)},
        {"content_id",Value(pkg.content_digest)},{"instantiation_params_schema",pkg.instantiation_params_schema},
        {"extension",Value(pkg.extension)},{"proposal_schema",PackageSchema(pkg)},
        {"authoring",Metadata(pkg)}};
    if (pkg.native_extensions) pkg.native_extensions->Write(result);
    if (const auto* editor=Editor(&pkg)) editor->catalog(pkg,result);
    return Value(std::move(result));
}

bool Prepare(const WorldPackageLoader& loader, const LoadedWorldPackage& pkg, Value& proposal,
                    HostedWorldSession& scene, Value& content, std::string& error, bool nearby) {
    if (!Validate(proposal, PackageSchema(pkg), error)) return false;
    if (Empty(Str(proposal, "title")) || Empty(Str(proposal, "summary"))) {
        error = "请填写世界名称和简介";
        return false;
    }
    auto params = *Member(proposal, "params");
    // Pin resolved parameter defaults for future releases.
    for (const auto& [key, declaration] : std::get<Value::Object>(pkg.instantiation_params_schema.data)) {
        if (Member(params, key)) continue;
        if (const auto* value = Member(declaration, "default"))
            std::get<Value::Object>(params.data).emplace_back(key, *value);
    }
    auto instance = loader.InstantiatePackage(pkg.package_id, {1,1}, params, {}, pkg.content_digest);
    if (!instance.ok || !instance.session || !instance.projection) {
        error = instance.error_message.empty() ? "无法按提案初始化世界包" : instance.error_message;
        return false;
    }
    if (instance.shared_state && std::holds_alternative<Value::Object>(instance.shared_state->instance_parameters.data))
        params=instance.shared_state->instance_parameters;
    const auto opening_data=[&]() {
        auto fields=std::get<Value::Object>(proposal.data);
        std::erase_if(fields,[](const auto& field) {
            return field.first=="kind" || field.first=="package_id" || field.first=="title" || field.first=="params";
        });
        return Value(std::move(fields));
    };
    auto opening=opening_data();
    Value adjusted;
    if (!ApplyOpening(instance,pkg,opening,error,nearby?&adjusted:nullptr)) return false;
    if (const auto* editor=Editor(&pkg);editor && nearby && editor->adjust(proposal,adjusted)) opening=opening_data();
    const authoring_pipeline::PackageDraft draft{&pkg, params, instance.dependency_lock, std::move(opening)};
    content = Value(Value::Object{{"title", *Member(proposal, "title")}, {"package_source", draft.Source()}});
    u64 limit{};
    const auto encoded=Json(content);
    if (!ParseRevisionU64(authoring_pipeline::StudioLimits().max_definition_bytes,limit) || encoded.empty() || encoded.size()>limit) {
        error="开局设置超出工作台定义容量";
        return false;
    }
    scene.package_id = pkg.package_id;
    scene.package_params = std::move(params);
    return authoring::BindPreview(scene,pkg,std::move(instance),error);
}

bool ApplyEdit(HostedWorldSession& scene,const LoadedWorldPackage* pkg,const WorldCheckpoint* base,
               const Value& edit,Value& before,std::string& error) {
    if (pkg && scene.definition_session) {
        if (const auto* editor=Editor(pkg)) return editor->edit(scene,pkg,base,edit,before,error);
        const auto kind=Str(edit,"kind");
        if (kind=="objects" && pkg->extension.empty()) {
            auto operation=edit;
            if (auto* fields=std::get_if<Value::Object>(&operation.data))
                std::erase_if(*fields,[](const auto& pair){return pair.first=="expected";});
            if (!Validate(Value(Value::Array{operation}),ObjectEdits(),error) ||
                !ObjectPreconditions(scene,operation,before,error)) return false;
            return DeclaredState::Submit(*scene.definition_session,operation,error);
        }
    }
    error="当前作品不支持这项编辑";
    return false;
}

bool ExpandProposal(const HostedWorldSession& scene,const LoadedWorldPackage& pkg,
                    const Value& original,const Value& requested,Value::Array& changes,std::string& error) {
    if (!Supported(pkg) || !Validate(requested,PackageSchema(pkg),error)) return false;
    for (const auto* key:{"kind","package_id","params","title","summary"}) {
        const auto* before=Member(original,key);
        const auto* after=Member(requested,key);
        if (!before || !after || Json(*before)!=Json(*after)) {
            error=std::string("运行中的作品保留已锁定的实例参数和作品信息，请在新作品中修改 ")+key;
            return false;
        }
    }
    if (const auto* editor=Editor(&pkg)) return editor->expand(scene,pkg,original,requested,changes,error);
    {
        const auto* prior=DeclaredState::Rows(original,"objects");
        const auto* proposed=DeclaredState::Rows(requested,"objects");
        if (!prior || !proposed || prior->size()>proposed->size() ||
            !std::equal(prior->begin(),prior->end(),proposed->begin(),[](const Value& a,const Value& b){return Json(a)==Json(b);})) {
            error="请在已采用的对象记录后追加变更";
            return false;
        }
        for (auto index=prior->size();index<proposed->size();++index) changes.push_back((*proposed)[index]);
        return true;
    }
}

bool MatchesProposal(const HostedWorldSession& scene,const LoadedWorldPackage* pkg,const Value& edit) {
    const auto* expected=Member(edit,"expected");
    if (!pkg || !scene.definition_session || !expected) return false;
    if (const auto* editor=Editor(pkg)) return editor->matches(scene,pkg,edit);
    const auto kind=Str(edit,"kind");
    if (kind=="objects" && pkg->extension.empty()) {
        Value actual;
        std::string error;
        return ObjectPreconditions(scene,edit,actual,error) && Json(actual)==Json(*expected);
    }
    return false;
}

void Describe(const HostedWorldSession& session,const LoadedWorldPackage* pkg,const Value& request,Value::Object& result) {
    if (const auto* editor=Editor(session)) {editor->describe(session,pkg,request,result);return;}
    const auto* runtime = session.ActiveRuntime();
    if (session.generic_shared && session.generic_shared->object_state) {
        const auto snapshot=runtime->Snapshot();
        authoring::CanvasWindow window;
        (void)window.Read(request);
        window.Select(session,snapshot);
        result.emplace_back("entities",authoring_pipeline::Entities(session,snapshot,window.Enabled()?&window.selected:nullptr));
        Value::Array links;
        for (const auto& [link,id]:DeclaredState::Links(snapshot)) {
            const auto& [from,to,label]=link;
            if (!window.IncludeLink(session,snapshot,from,to,label)) continue;
            links.emplace_back(Value::Object{{"from",DecU64(from)},{"to",DecU64(to)},{"label",Value(label)},
                {"relation_id",Value(std::to_string(id.value))}});
        }
        result.emplace_back("links",Value(std::move(links)));
        if (window.Enabled()) result.emplace_back("canvas_window",window.Describe());
        if (pkg) result.emplace_back("objects",ObjectSchemaMetadata(*pkg));
        result.emplace_back("spatial",Value{});
        result.emplace_back("tick_hz",DecI64(session.generic_shared->configured_tick_hz));
        return;
    }
}

bool ApplyOpening(package::WorldPackageInstantiationResult& instance, const LoadedWorldPackage& pkg,
                  const Value& opening,
                  std::string& error, Value* adjusted) {
    if (const auto* editor=Editor(&pkg)) return editor->open(instance,pkg,opening,error,adjusted);
    {
        const auto* operations=Member(opening,"objects");
        if (!instance.session || !instance.shared_state || !instance.shared_state->object_state || !operations ||
            !Validate(*operations,ObjectEdits(),error)) {
            if (error.empty()) error="世界包缺少对象开局";
            return false;
        }
        for (const auto& edit:std::get<Value::Array>(operations->data))
            if (!DeclaredState::Submit(*instance.session,edit,error)) return false;
        return true;
    }
}

} // namespace worldloom::apps::authoring_package
