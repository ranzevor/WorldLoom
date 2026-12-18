#include "authoring_pipeline.hpp"
#include "studio_support.hpp"
#include "authoring_schema.hpp"
#include "authoring_source.hpp"

#include <algorithm>
#include <utility>

namespace worldloom::apps {
using namespace studio_detail;
namespace {
using authoring_schema::Str;

bool Same(const Value& a,const Value& b) {
    const auto hash=authoring::DefinitionId(a);
    return !hash.empty() && hash==authoring::DefinitionId(b);
}

bool PackageDelta(const Value& target,const Value& source,Value::Array& edits) {
    for (const auto* key:{"package_id","params","structures"}) {
        const auto* original=Member(target,key);
        const auto* changed=Member(source,key);
        if (!original || !changed || !Same(*original,*changed)) return false;
    }
    const auto* previous=Member(target,"policy");
    const auto* next=Member(source,"policy");
    if (!previous || !next || !std::holds_alternative<Value::Object>(previous->data) ||
        !std::holds_alternative<Value::Object>(next->data)) return false;
    Value::Object changed;
    for (const auto& [name,value]:std::get<Value::Object>(next->data)) {
        const auto* old=Member(*previous,name);
        if (!old || !Same(*old,value)) changed.emplace_back(name,value);
    }
    for (const auto& [name,_]:std::get<Value::Object>(previous->data)) if (!Member(*next,name)) return false;
    if (!changed.empty()) edits.emplace_back(Value::Object{{"kind",Value("policy")},{"values",Value(std::move(changed))}});
    const auto cells=[](const Value& p)->const Value::Array& {
        static const Value::Array empty;
        const auto* raw=Member(p,"cells");
        return raw ? std::get<Value::Array>(raw->data) : empty;
    };
    const auto& old=cells(target);
    const auto& current=cells(source);
    if (current.size()<old.size() || !std::equal(old.begin(),old.end(),current.begin(),Same)) return false;
    edits.insert(edits.end(),current.begin()+static_cast<Value::Array::difference_type>(old.size()),current.end());
    return true;
}

bool Replay(HostedWorldSession& world,const Value::Array& events,std::string& reason) {
    return authoring_pipeline::ReplayInputs(world,events,SubmitSessionAction,reason);
}

} // namespace

CommonToolResult WorldLoomHostApp::HistoryOperation(std::string_view name,const CommonRequestContext& context,
        const CommonPrincipalRef& actor,const Value& input) {
    using authoring_schema::Str;
    const auto& scope=context.scope;
    const auto reject=[&](ServiceErrorCode code,std::string reason){
        CommonToolResult result;
        result.error=CommonServiceError::Make(code,"decide",std::move(reason),{scope.world.value_or(scope.project)});
        return result;
    };
    const auto publish=[&](Value::Object fields) {
        CommonToolResult result;
        result.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),Value(std::move(fields))};
        return result;
    };
    if (!scope.world || !scope.branch || !scope.instance)
        return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"请选择世界、实例和分支");
    const auto key=ScopedWorldKey(config_.authority,*scope.world,scope);
    if (!key) return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"目标不在指定范围内");
    const bool apply=name.starts_with("worldloom_apply_");
    bool confirmed{};
    if (apply && (wb_.Authorization().ProposalsOnly(actor) || !common_detail::ReadBool(input,"confirm",confirmed) || !confirmed))
        return reject(ServiceErrorCode::WL_AUTH_DENIED,"需要作者明确确认");
    std::unique_lock lock(worlds_mutex_);
    const auto current=worlds_.find(*key);
    if (current==worlds_.end() || !current->second.ActiveRuntime())
        return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"找不到目标实例");
    auto& target=current->second;
    const auto access=[&](const HostedWorldSession& scene) {
        return CanAccessHostedWorld(actor,scene,"world:query") && CanAccessHostedWorld(actor,scene,"draft:edit") &&
               CanAccessHostedWorld(actor,scene,"world:preview");
    };
    if (!access(target) || (apply && !CanAccessHostedWorld(actor,target,"world:action")))
        return reject(ServiceErrorCode::WL_AUTH_DENIED,"无权读取或采用这份世界定义");
    std::string error;
    Value baseline;
    if (!authoring_source::ResolveWorld(target,wb_,package_loader_,baseline,error))
        return reject(ServiceErrorCode::WL_RULE_REJECTED,error);
    const auto identifier=authoring::DefinitionId(baseline);
    if (identifier.empty()) return reject(ServiceErrorCode::WL_RULE_REJECTED,"无法固定目标定义");
    if (name.ends_with("_history_change")) {
        if (apply && !CanAccessHostedWorld(actor,target,"world:create"))
            return reject(ServiceErrorCode::WL_AUTH_DENIED,"无权创建历史分支");
        const auto checkpoint=Str(input,"checkpoint_id"),branch=Str(input,"new_branch_id");
        const auto* requested=Member(input,"actions");
        const auto* actions=requested ? std::get_if<Value::Array>(&requested->data) : nullptr;
        if (checkpoint.empty() || branch.empty() || SanitizeId(branch)!=branch || !actions ||
            actions->empty() || actions->size()>1000)
            return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"需要存档、新分支标识和 1 至 1000 个历史行动");
        const auto boundary=std::find_if(target.checkpoints.begin(),target.checkpoints.end(),[&](const auto& entry){
            return entry.checkpoint_id==checkpoint;
        });
        if (boundary==target.checkpoints.end()) return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"所选存档不属于当前分支");
        const auto child=target.world_id+"@"+branch;
        if (HasInstance(child)) return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"分支已存在");
        const auto change=authoring::DefinitionId(Value(Value::Array{Value(*key),Value(child),Value(identifier),
            Value(boundary->content_sha256),*requested}));
        if (change.empty() || (apply && Str(input,"change_id")!=change))
            return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"存档、行动或世界定义已更改");
        auto replay=authoring::Isolate(target);
        WorldCheckpoint initial;
        if (!boundary->Read(initial,error))
            return reject(ServiceErrorCode::WL_RULE_REJECTED,error);
        if (!authoring::BindHistory(*replay,*boundary,initial,error))
            return reject(ServiceErrorCode::WL_RULE_REJECTED,error);
        const auto original=boundary->content_sha256;
        lock.unlock();
        if (!authoring::InstallRuntime(package_loader_,*replay,initial,error) || !Replay(*replay,*actions,error))
            return reject(ServiceErrorCode::WL_RULE_REJECTED,error);
        auto& runtime=*replay->ActiveRuntime();
        Value::Object result{{"change_id",Value(change)},{"world",scope.world->ToValue()},{"source",Value(*key)},
            {"checkpoint_id",Value(checkpoint)},{"branch",Value(child)},{"action_count",MakeDecimalU64(actions->size())},
            {"initial_time",MakeDecimalI64(initial.time)},{"world_time",MakeDecimalI64(runtime.GetWorldTime())},
            {"revision",MakeDecimalU64(runtime.GetRevision())},{"status",Value(apply ? "applied" : "planned")}};
        if (!apply) return publish(std::move(result));
        lock.lock();
        const auto fresh=worlds_.find(*key);
        Value live;
        if (fresh==worlds_.end() || !access(fresh->second) || !CanAccessHostedWorld(actor,fresh->second,"world:create") ||
            !CanAccessHostedWorld(actor,fresh->second,"world:action") ||
            !authoring_source::ResolveWorld(fresh->second,wb_,package_loader_,live,error) ||
            authoring::DefinitionId(live)!=identifier ||
            std::none_of(fresh->second.checkpoints.begin(),fresh->second.checkpoints.end(),[&](const auto& saved){
                return saved.checkpoint_id==checkpoint && saved.content_sha256==original;
            })) return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"历史来源发生变化");
        const auto created=CreateBranchLocked(fresh->second,branch,checkpoint,actor,replay.get());
        if (created.status_code!=200) return reject(ServiceErrorCode::WL_RULE_REJECTED,HostResponseError(created));
        return publish(std::move(result));
    }

    if (apply && !CanAccessHostedWorld(actor,target,"policy:admin"))
        return reject(ServiceErrorCode::WL_AUTH_DENIED,"无权采用目标世界定义");
    const bool release_change=name.ends_with("_world_migration");
    std::optional<CommonWorldReleaseRecord> release;
    const auto prior_release=target.ActiveRelease();
    std::string source_key;
    Value child,proposal,prior;
    if (release_change) {
        CommonResourceRef world;
        CommonVersionRef requested;
        if (!common_detail::ReadStruct(input,"world",world) || world!=*scope.world ||
            !common_detail::ReadStruct(input,"target_release",requested) || requested.resource.kind!="world_release" ||
            requested.resource.authority!=config_.authority) return reject(ServiceErrorCode::WL_SCHEMA_INVALID,
                "请提供当前世界及对应的发行版引用");
        if (!CanAccessHostedWorld(actor,target,"world:migrate") || !CanAccessHostedWorld(actor,target,"draft:read"))
            return reject(ServiceErrorCode::WL_AUTH_DENIED,"无权变更发行版");
        release=wb_.Release(requested);
        if (!release) return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"找不到指定的发行版");
        auto definition=wb_.GetStoredDraftRevision(release->draft);
        if (!definition || !definition->dependencies.empty() || Member(definition->content.value,"instance_edits"))
            return reject(ServiceErrorCode::WL_RULE_REJECTED,"目标发行版没有可采用的独立定义");
        if (target.definition_session) {
            authoring_pipeline::PackageDraft package;
            if (!package.Read(*definition,package_loader_,error) ||
                package.definition->content_digest!=target.package_content_id || !target.dependency_lock ||
                *target.dependency_lock!=package.dependency_lock)
                return reject(ServiceErrorCode::WL_RULE_REJECTED,"当前运行实例和目标发行版的世界包或依赖不同");
        } else if (Member(definition->content.value,"package_source"))
            return reject(ServiceErrorCode::WL_RULE_REJECTED,"不能直接在通用世界中安装另一种运行时");
        child=std::move(definition->content.value);
        source_key=authoring::DefinitionId(release->reference.ToValue());
    } else {
        const auto requested=Str(input,"target_branch");
        const auto from=Str(input,"source_branch");
        if (from.empty() || (Member(input,"target_branch") && requested!=target.branch_id && requested!=*key))
            return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"请从实际目标分支选择来源");
        source_key=from.find('@')==from.npos ? target.world_id+"@"+from : from;
        const auto source=worlds_.find(source_key);
        if (source==worlds_.end() || !access(source->second) || source->second.world_id!=target.world_id ||
            source->second.parent_branch!=target.branch_id)
            return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"请选择从目标分叉的来源世界");
        if (source->second.fork_definition!=identifier)
            return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"分叉后目标定义发生变化，无法自动覆盖");
        if (target.package_content_id!=source->second.package_content_id ||
            !authoring_source::ResolveWorld(source->second,wb_,package_loader_,child,error))
            return reject(ServiceErrorCode::WL_RULE_REJECTED,error.empty() ? "世界包版本已改变" : error);
    }
    if (!authoring_source::ToProposal(child,proposal,error) || !authoring_source::ToProposal(baseline,prior,error))
        return reject(ServiceErrorCode::WL_RULE_REJECTED,error);
    Value::Array edits;
    if (target.definition_session) {
        if (!PackageDelta(prior,proposal,edits))
            return reject(ServiceErrorCode::WL_RULE_REJECTED,"包的依赖、结构或开局已改变，无法自动合并");
    } else if (!Same(proposal,prior)) {
        edits.emplace_back(Value::Object{{"kind",Value("definition")},{"expected",Value(authoring::DefinitionId(prior))},
            {"value",proposal}});
    }
    if (edits.empty()) return reject(ServiceErrorCode::WL_RULE_REJECTED,"来源没有可采用的明确编辑");
    lock.unlock();
    const auto open=HandleTrial(actor,Value(Value::Object{{"op",Value("open")},{"world_key",Value(*key)},{"detail",Value("edits")}}));
    if (open.status!=200) return reject(ServiceErrorCode::WL_RULE_REJECTED,open.error);
    if (const auto* changed=Member(open.body,"can_undo");changed && *changed==Value(true))
        return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"请先处理目标世界尚未确认的编辑");
    const auto request=Value(Value::Object{{"op",Value("edit")},{"world_key",Value(*key)},{"edits",Value(edits)},
        {"draft_id",Value(Str(open.body,"draft_id"))},{"expected_revision",Value(Str(open.body,"revision"))}});
    const auto preview=HandleTrial(actor,request,true);
    if (preview.status!=200) return reject(ServiceErrorCode::WL_REVISION_CONFLICT,preview.error);
    const auto confirmation=Str(preview.body,"confirmation_id");
    const auto plan=authoring::DefinitionId(Value(Value::Array{Value(source_key),Value(identifier),request,Value(confirmation)}));
    if (plan.empty() || confirmation.empty()) return reject(ServiceErrorCode::WL_EXECUTION_FAILED,"无法固定采用计划");
    Value::Object result{{"target_branch",Value(*key)},{"plan_id",Value(plan)},{"compatible",Value(true)},
        {"world",scope.world->ToValue()},{"adopted",Value(apply)},{"edits",Value(std::move(edits))}};
    if (release) {
        result.emplace_back("target_release",release->reference.ToValue());
        if (prior_release) result.emplace_back("source_release",prior_release->ToValue());
    } else result.emplace_back("source_branch",Value(source_key));
    if (const auto* summary=Member(preview.body,"definition_changes")) result.emplace_back("definition_changes",*summary);
    if (!apply) return publish(std::move(result));
    if (Str(input,"plan_id")!=plan) return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"来源编辑或采用基准已改变");
    const auto staged=HandleTrial(actor,request);
    if (staged.status!=200) return reject(ServiceErrorCode::WL_REVISION_CONFLICT,staged.error);
    if (confirmation.empty() || Str(staged.body,"confirmation_id")!=confirmation)
        return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"试运行基准已变化，明确编辑仍在草稿中");
    auto adopted=HandleTrial(actor,Value(Value::Object{{"op",Value("apply")},{"world_key",Value(*key)},
        {"confirm",Value(true)},{"confirmation_id",Value(confirmation)},{"draft_id",Value(Str(staged.body,"draft_id"))},
        {"expected_revision",Value(Str(staged.body,"revision"))}}),false,nullptr,release ? &*release : nullptr);
    if (adopted.status!=200) return reject(ServiceErrorCode::WL_RULE_REJECTED,adopted.error);
    result.emplace_back("draft_revision",Value(Str(adopted.body,"revision")));
    if (const auto* boundary=Member(adopted.body,"runtime_revision")) result.emplace_back("revision",*boundary);
    return publish(std::move(result));
}

} // namespace worldloom::apps
