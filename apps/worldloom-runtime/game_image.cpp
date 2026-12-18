#include "indexed_pages.hpp"
#include "presentation_assets.hpp"
#include "execution_bindings.hpp"
#include <worldloom/package/installed_calculation.hpp>
#include "game_server.hpp"
#include "blueprint_play.hpp"
#include "runtime_support.hpp"

#include <worldloom/core/sha256.hpp>
#include <fstream>
#include <limits>

namespace worldloom::apps {
namespace {
using namespace runtime_detail;
namespace fs = std::filesystem;

bool Fail(std::string& error,std::string message) {
    error=std::move(message);
    return false;
}

std::string Text(const Value& value,const char* key) {
    std::string text;
    (void)common_detail::ReadString(value,key,text);
    return text;
}

bool AttachExecutables(const GameImage& image,std::vector<package::InstalledCalculation::Handle>& models,std::string& error) {
    computation::ExecutionBindings bound;
    if (!bound.World(image.manifest)) return Fail(error,std::move(bound.issue));
    const auto& required=bound.artifacts;
    const auto* section=Member(image.manifest,"executables");
    const auto* files=section?std::get_if<Value::Object>(&section->data):nullptr;
    if (!section && required.empty()) return true;
    if (!files || files->size()!=required.size() || Text(image.manifest,"execution_platform")!=package::PackageExecutionPlatform())
        return Fail(error,"独立游戏的制品清单与世界定义或执行平台不一致");
    for (const auto& [key,artifact]:required) {
        const auto* descriptor=Member(*section,key);
        if (!descriptor || Text(*descriptor,"artifact_id")!=artifact) return Fail(error,"缺少作品绑定的制品 "+artifact);
        auto model=image.root_directory.empty()?package::InstalledCalculation::Find(key):
            package::InstalledCalculation::FromGame(image.root_directory,key,*descriptor,error);
        if (!model || model->Artifact()!=artifact) {
            if (error.empty()) error="无法载入已绑定制品 "+artifact;
            return false;
        }
        models.push_back(std::move(model));
    }
    for (const auto& entry:models) package::InstalledCalculation::Publish(entry);
    return true;
}

bool ReadJson(const fs::path& path,Value& document,std::string& error) {
    std::ifstream input(path,std::ios::binary);
    if (!input) return Fail(error,"无法打开游戏数据 "+path.filename().string());
    const std::string bytes{std::istreambuf_iterator<char>(input),{}};
    return !input.bad() && ParseJson(bytes,document,nullptr,HostJsonLimits())==JsonError::NONE &&
           std::holds_alternative<Value::Object>(document.data) ? true : Fail(error,"游戏数据格式无效");
}

bool Describe(const Value& source, RuntimeWorld& session,std::string& error) {
    const auto rows=[&](const char* key,auto parse) {
        const auto* data=Member(source,key);
        const auto* list=data ? std::get_if<Value::Array>(&data->data) : nullptr;
        if (!list) return false;
        for (const auto& item : *list) if (!parse(item)) return false;
        return true;
    };
    session.title=Text(source,"title");
    session.summary=Text(source,"description");
    session.domain=Text(source,"domain");
    session.domain_label=Text(source,"domain_label");
    session.package_id=Text(source,"package_id");
    session.package_content_id=Text(source,"package_content_id");
    session.subsystems=std::make_unique<HostWorldDomainSubsystems>();
    session.rule_bridge=std::make_shared<HostRuleRuntimeBridge>();
    if (!session.rule_bridge->LoadSemantics(source,error)) return false;
    if (session.title.empty()) return Fail(error,"游戏缺少标题");
    if (!session.package_id.empty()) {
        const auto* params=Member(source,"package_params");
        const auto* pins=Member(source,"dependencies");
        const auto* entries=pins ? std::get_if<Value::Object>(&pins->data) : nullptr;
        if (!params || !entries || session.package_content_id.empty())
            return Fail(error,"游戏未指定开局参数或所需的世界包版本");
        session.package_params=*params;
        session.dependency_lock.emplace();
        for (const auto& [name,val] : *entries) {
            const auto* digest=std::get_if<std::string>(&val.data);
            if (!digest || digest->empty()) return Fail(error,"缺少依赖的版本");
            session.dependency_lock->emplace(name,*digest);
        }
        return true;
    }
    if (!rows("fields",[&](const Value& item){
        HostFieldSchemaSpec field;
        return HostFieldSchemaSpec::FromValue(item,field) &&
               session.field_defs.emplace(field.field_id,std::move(field)).second;
    }) || !rows("objects",[&](const Value& item){
        HostEntityLabelSpec label;
        u64 id{};
        return HostEntityLabelSpec::FromValue(item,id,label) &&
               session.entity_labels.emplace(PersistentIdentity{id},std::move(label)).second;
    }) || !rows("relations",[&](const Value& item){
        HostRelationTypeSpec type;
        return HostRelationTypeSpec::FromValue(item,type) &&
               session.relation_types.emplace(type.type_id,std::move(type)).second;
    })) return Fail(error,"未能读取游戏的对象、属性或关系");
    std::set<RuleId> seen;
    if (!rows("rules",[&](const Value& item){
        HostRuleSpec rule;
        if (!HostRuleSpec::FromValue(item,rule) || !rule.rule_id || rule.rule_id==AuthorMutationRule ||
            rule.engine_kind!="declarative" || !seen.insert(rule.rule_id).second) return false;
        session.rules.push_back(std::move(rule));
        return true;
    })) return Fail(error,"游戏含有无法独立运行的规则");
    session.rule_bridge->fields=session.field_defs;
    session.rule_bridge->entity_labels=session.entity_labels;
    session.rule_bridge->relation_types=session.relation_types;
    return true;
}

bool RestoreGame(const WorldPackageLoader& loader,RuntimeWorld& session,
                 const WorldCheckpoint& cp,std::string& error) {
    if (!session.package_id.empty()) {
        const auto* pkg=loader.FindPackage(session.package_id,session.package_content_id);
        if (!pkg || !pkg->lock_verified || !pkg->AvailableOn(package::PackageExecutionPlatform()))
            return Fail(error,"未找到匹配当前执行平台的世界包");
        return RestorePackageInstance(loader,session,cp,error);
    }
    WorldRuntimeInstallation options;
    options.address=cp.address;
    options.time_domain=cp.time_domain;
    options.definition_version=cp.definition_version;
    options.time_domain_version=cp.time_domain_version;
    options.profile=cp.profile;
    options.relations=cp.relations.Get() ? cp.relations.Get()->options : BuildSessionRelationOptions(session.relation_types);
    for (const auto& rule : session.rules)
        options.rules.emplace(rule.rule_id,BuildDeclarativeRuleDefinition(rule,session.rule_bridge));
    return WorldRuntime::CreateFromCheckpoint(cp,options,&session.runtime,&error)==ErrorCode::SUCCESS && session.runtime;
}
} // namespace

std::string GameImage::Id() const {
    return "game-"+Sha256::HashPrefixedHex(SerializeCompactJson(manifest)).substr(7,24);
}

std::string GameImage::Mode() const {return Text(manifest,"mode");}

bool GameImage::Read(const fs::path& root, GameImage& image, std::string& error) {
    image.root_directory=root;
    if (!ReadJson(root/"game.json",image.manifest,error)) return false;
    if (Text(image.manifest,"format")!="worldloom.game/1" ||
        (image.Mode()!="desktop" && image.Mode()!="web")) return Fail(error,"不支持的游戏包版本或运行方式");
    std::ifstream input(root/"opening.wlc1",std::ios::binary|std::ios::ate);
    if (!input) return Fail(error,"没有找到游戏开局 opening.wlc1");
    const std::streamoff size=input.tellg();
    if (size<=0 || size>(std::numeric_limits<std::streamsize>::max)()) return Fail(error,"开局数据长度无效");
    image.opening.resize(static_cast<std::size_t>(size));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(image.opening.data()),static_cast<std::streamsize>(size)))
        return Fail(error,"游戏开局读取不完整");
    return true;
}

bool GameImage::Build(const RuntimeWorld& fresh, std::string_view mode, GameImage& image,
                      std::string& error) {
    if (!fresh.ActiveRuntime()) return Fail(error,"未能生成独立开局");
    const auto cp=fresh.ActiveRuntime()->ExportCheckpoint();
    if (WorldCheckpointCodec::Encode(cp,&image.opening,&error)!=ErrorCode::SUCCESS) return false;
    const auto presenter=fresh.presenter.empty()?std::string(presentation::objects):fresh.presenter;
    Value::Object metadata{{"format",Value("worldloom.game/1")},{"mode",Value(std::string(mode))},
        {"renderer",Value(presenter)},
        {"title",Value(fresh.title)},{"description",Value(fresh.summary)},{"domain",Value(fresh.domain)},
        {"domain_label",Value(fresh.domain_label)},{"opening_id",Value(Sha256::HashPrefixedHex(image.opening))}};
    if (fresh.native_extensions) fresh.native_extensions->Write(metadata);
    auto roots=pages::Roots(fresh.ActiveRuntime()->Snapshot());
    if (!std::get<Value::Array>(roots.data).empty()) metadata.emplace_back("page_roots",std::move(roots));
    if (!fresh.package_id.empty()) {
        Value::Object pins;
        if (fresh.dependency_lock)
            for (const auto& [name,digest] : *fresh.dependency_lock) pins.emplace_back(name,Value(digest));
        metadata.emplace_back("package_id",Value(fresh.package_id));
        metadata.emplace_back("package_content_id",Value(fresh.package_content_id));
        metadata.emplace_back("package_params",fresh.package_params);
        metadata.emplace_back("dependencies",Value(std::move(pins)));
    } else {
        Value::Array fields,entities,types,rules;
        for (const auto& [_,field] : fresh.field_defs) fields.push_back(field.ToValue());
        for (const auto& [id,label] : fresh.entity_labels) entities.push_back(label.ToValue(id.value));
        for (const auto& [_,type] : fresh.relation_types) types.push_back(type.ToValue());
        for (const auto& rule : fresh.rules) {
            if (rule.rule_id==AuthorMutationRule) continue;
            if (rule.engine_kind!="declarative")
                return Fail(error,"「"+rule.title+"」使用了尚未随游戏分发的模型 "+rule.engine_kind);
            rules.push_back(rule.ToValue());
        }
        metadata.emplace_back("fields",Value(std::move(fields)));
        metadata.emplace_back("objects",Value(std::move(entities)));
        metadata.emplace_back("relations",Value(std::move(types)));
        metadata.emplace_back("rules",Value(std::move(rules)));
        if (fresh.gameplay) metadata.emplace_back("gameplay",fresh.gameplay->source);
        if (!fresh.views.empty()) metadata.emplace_back("views",Value(fresh.views));
        if (std::holds_alternative<Value::Object>(fresh.application.data)) metadata.emplace_back("application",fresh.application);
        if (fresh.rule_bridge) fresh.rule_bridge->SaveSemantics(metadata);
    }
    image.root_directory.clear();
    image.manifest=Value(std::move(metadata));
    computation::ExecutionBindings bound;
    if (!bound.World(image.manifest)) return Fail(error,std::move(bound.issue));
    const auto& required=bound.artifacts;
    if (!required.empty()) {
        Value::Object files;
        for (const auto& [key,artifact]:required) {
            const auto handle=package::InstalledCalculation::Find(key);
            if (!handle || handle->Artifact()!=artifact) return Fail(error,"世界引用了不可交付的登记制品 "+artifact);
            files.emplace_back(key,handle->Descriptor());
        }
        auto& fields=std::get<Value::Object>(image.manifest.data);
        fields.emplace_back("executables",Value(std::move(files)));
        fields.emplace_back("execution_platform",Value(package::PackageExecutionPlatform()));
    }
    return true;
}

bool GameImage::Load(const WorldPackageLoader& loader, RuntimeWorld& session,
                     const fs::path& save, std::string& error) const {
    if (Member(manifest,"execution_platform") && Text(manifest,"execution_platform")!=package::PackageExecutionPlatform())
        return Fail(error,"此游戏的扩展需要 "+Text(manifest,"execution_platform"));
    if (opening.empty() || Text(manifest,"opening_id")!=Sha256::HashPrefixedHex(opening))
        return Fail(error,"游戏开局与该版本不一致");
    if (!loader.Extensions()->Resolve(manifest,session.native_extensions,error)) return false;
    const package::native::Scope native_scope(session.native_extensions);
    std::vector<package::InstalledCalculation::Handle> executables;
    if (!AttachExecutables(*this,executables,error) || !Describe(manifest,session,error)) return false;
    session.world_id=Id();
    session.world_key=session.world_id+"@main";

    WorldCheckpoint cp;
    std::vector<WorldWalDeltaRecord> deltas;
    const bool resume=!save.empty() && fs::is_regular_file(save/"checkpoint.wlc1");
    if (!save.empty()) {
        session.durable_store=std::make_unique<WorldDurableStore>();
        if (session.durable_store->Open(save,&error)!=ErrorCode::SUCCESS) return false;
    }
    if (resume) {
        WorldDurableRecoveryReport report;
        if (session.durable_store->Recover(cp,deltas,&report,&error)!=ErrorCode::SUCCESS ||
            !report.has_checkpoint) return Fail(error,"无法恢复该游戏的存档 "+error);
    } else if (WorldCheckpointCodec::Decode(opening,&cp,&error)!=ErrorCode::SUCCESS) return false;
    const auto expected=session.native_extensions;
    if (!RestoreGame(loader,session,cp,error)) return false;
    if (!session.package_id.empty() &&
        (bool(expected)!=bool(session.native_extensions) ||
            (expected && expected->Lock()!=session.native_extensions->Lock())))
        return Fail(error,"游戏运行依赖与作品包锁定的扩展不一致");
    const auto renderer=session.presenter.empty()?std::string(presentation::objects):session.presenter;
    if (Text(manifest,"renderer")!=renderer) return Fail(error,"游戏的表现入口与所声明的扩展不匹配");
    if (Text(manifest,"renderer")!=(session.presenter.empty()?std::string(presentation::objects):session.presenter))
        return Fail(error,"游戏声明的表现入口与当前作品不一致");
    auto& runtime=*session.ActiveRuntime();
    if (!deltas.empty()) {
        if (WorldDurableStore::ReplayDeltasOntoRuntime(runtime,deltas,&error)!=ErrorCode::SUCCESS) return false;
        if (session.projection) session.projection->SyncFromSnapshot(runtime.Snapshot());
    }
    if (session.durable_store && !resume &&
        session.durable_store->RotateCheckpoint(cp,&error)!=ErrorCode::SUCCESS) return false;
    session.subsystems->delivery.BindWorldRuntime(&runtime);
    Value seats(Value::Object{});
    if (resume && fs::is_regular_file(save/"participants.json") &&
        (!op_detail::ReadJsonFile((save/"participants.json").string(),seats) ||
         !std::holds_alternative<Value::Object>(seats.data))) return Fail(error,"无法读取玩家存档");
    if (!session.player_history.Restore(seats)) return Fail(error,"无法读取行动回执或委托目标");
    session.player_history.Reconcile(runtime.GetRevision());
    if (session.UsesRoleActions()) {
        auto& bindings=std::get<Value::Object>(seats.data);
        std::erase_if(bindings,[](const auto& row){return row.first=="gameplay" || row.first=="views" || row.first=="application";});
        if (session.ObjectPackage()) {
            if (session.gameplay) bindings.emplace_back("gameplay",session.gameplay->source);
            if (!session.views.empty()) bindings.emplace_back("views",Value(session.views));
            if (std::holds_alternative<Value::Object>(session.application.data)) bindings.emplace_back("application",session.application);
        } else {
            if (const auto* application=Member(manifest,"application")) bindings.emplace_back("application",*application);
            if (const auto* views=Member(manifest,"views")) bindings.emplace_back("views",*views);
            if (const auto* gameplay=Member(manifest,"gameplay")) bindings.emplace_back("gameplay",*gameplay);
        }
        if (!blueprint_play::Restore(session,seats,error)) return false;
        if (const auto* cognition=Member(seats,"cognition")) {
            if (Member(*cognition,"control")) return Fail(error,"玩家存档不能改变角色控制授权");
            if (!session.subsystems->RestoreCognitionPersistence(*cognition))
                return Fail(error,"角色记忆无法还原");
        } else blueprint_play::NoticeOpening(session);
    }
    // A request ID belongs to a saved receipt. Start beyond every one replayed
    // from the opening or the durable tail.
    const auto state=runtime.ExportCheckpoint();
    if (!state.receipts.empty()) session.next_action_req_seq=state.receipts.rbegin()->first+1;
    return true;
}
} // namespace worldloom::apps
