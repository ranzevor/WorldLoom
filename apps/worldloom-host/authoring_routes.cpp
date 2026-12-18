#include "studio_support.hpp"
#include <type_traits>
#include <worldloom/core/operation_progress.hpp>
#include "authoring_source.hpp"

namespace worldloom::apps {
using namespace studio_detail;

external::WorldHttpApiResponse WorldLoomHostApp::AuthoringCommand(
    std::string_view path, std::string_view query, const Value& doc, const HttpHeaders& headers) {
    if (path=="/api/v1/authoring/field") {
        CommonPrincipalRef principal;
        int status=401;
        std::string error,format,bytes;
        if (!RequireAuthorizedPrincipal(headers,&doc,query,"draft:read",&principal,&status,&error))
            return ErrorResponse(status,error,status==401?"unauthorized":"forbidden");
        const auto packed=common_detail::ReadString(doc,"format",format) && format=="binary";
        auto result=SampleDraft(principal,doc,packed?&bytes:nullptr,nullptr);
        if (result.status!=200) return ErrorResponse(result.status,result.error,result.code);
        if (packed) return {200,"application/octet-stream",std::move(bytes)};
        return JsonResponse(200,result.body);
    }
    if (path=="/api/v1/authoring/export-game" || path=="/api/v1/authoring/playtest" ||
        path=="/api/v1/authoring/playtest/close") {
        CommonPrincipalRef principal;
        int status=401;
        std::string error;
        if (!RequireAuthorizedPrincipal(headers,&doc,query,"draft:edit",&principal,&status,&error))
            return ErrorResponse(status,error,status==401 ? "unauthorized" : "forbidden");
        if (path=="/api/v1/authoring/export-game") {
            std::string bytes;
            std::string op;
            const bool stream=common_detail::ReadString(doc,"op",op) && op=="stream";
            const auto part=TransferGame(principal,doc,nullptr,stream?nullptr:&bytes);
            if (part.status!=200) return ErrorResponse(part.status,part.error,part.code);
            if (stream) return JsonResponse(200,part.body);
            return {200,"application/octet-stream",std::move(bytes)};
        }
        return DeliverGame(principal,path,doc);
    }

    return ErrorResponse(404,"没有这个创作入口","not_found");
}

ServiceResult WorldLoomHostApp::ReleaseProject(const CommonPrincipalRef& actor,const Value& doc,
                                                   const std::atomic_bool* cancelled) {
    using Object=Value::Object;
    using Array=Value::Array;
    const auto text=[&](const char* name) {
        std::string value;
        (void)common_detail::ReadString(doc,name,value);
        return value;
    };
    const auto step=text("op");
    const bool publish=step=="publish";
    const auto command=text("request_id");
    const auto key=text("world_id");
    const auto draft_id=text("draft_id"),revision=text("expected_revision");
    const auto failure=[](int code,std::string reason,std::string kind,Value details={}) -> ServiceResult {
        return {code,std::move(details),std::move(reason),std::move(kind)};
    };
    bool confirm{};
    if ((step!="create" && !publish) || !common_detail::ReadBool(doc,"confirm",confirm) || !confirm ||
        command.find_first_not_of(" \t\r\n")==command.npos || !ValidUtf8(command,120))
        return failure(400,"需要明确操作、操作编号和确认","invalid_release_request");
    if (wb_.Authorization().ProposalsOnly(actor))
        return failure(403,"该身份只能提交提议","forbidden");
    if (publish && (draft_id.empty() || revision.empty() || Member(doc,"release_ref") || Member(doc,"world_id")))
        return failure(400,"发布需要已保存作品的编号和修订","invalid_release_request");
    CommonVersionRef published;
    if (!publish && (Member(doc,"draft_id") || Member(doc,"expected_revision") || Member(doc,"trial_inputs") ||
        !common_detail::ReadStruct(doc,"release_ref",published) || (!key.empty() && SanitizeId(key)!=key)))
        return failure(400,"创建实例需要确切的发行版和有效的世界编号","invalid_release_request");
    const auto* raw=Member(doc,"trial_inputs");
    const auto* inputs=raw?std::get_if<Array>(&raw->data):nullptr;
    if (raw && (!inputs || inputs->size()>1000)) return failure(400,"预览输入最多 1000 项","invalid_trial_inputs");
    const CommonResourceRef draft_ref{config_.authority,"world_draft",draft_id};
    CommonRequestContext context;
    context.scope=CommonScope{CommonResourceRef{config_.authority,"project","studio"}};
    context.service_profile=wb_.ScalarProfileRef();
    context.business_key=command;
    context.purpose="worldloom_host_studio";
    const auto& scope=context.scope;
    auto& auth=wb_.Authorization();
    auto& operations=wb_.Operations();
    const auto required=publish?"world:publish":"world:create";
    const auto granted=[&](std::string_view action) {
        return auth.HasActiveGrant(actor,action,scope,CurrentIso8601Utc());
    };
    if (!granted(required) || (publish && !granted("draft:read")))
        return failure(403,"当前身份不能处理这项发行请求","forbidden");
    if (cancelled && cancelled->load()) return failure(409,"操作已取消","cancelled");
    auto accepted=operations.SubmitOrReplayMutation("worldloom_authoring_release",actor,context,doc,auth,required,
        {publish?draft_ref:published.resource},CurrentIso8601Utc());
    if (accepted.error) return failure(accepted.error->code==ServiceErrorCode::WL_AUTH_DENIED?403:409,
        accepted.error->reason,"release_rejected",accepted.ToValue());
    if (!accepted.operation) return failure(503,"发行服务未返回操作身份","operation_unavailable");
    const auto operation=accepted.operation->operation;
    const auto prior=accepted.operation->status;
    const auto save=[&](Value answer)->ServiceResult {
        std::string problem;
        if (!config_.data_dir.empty() && !SaveAllToDirectory(config_.data_dir,&problem))
            return failure(503,problem,"persistence_failed",operation.ToValue());
        return {200,std::move(answer),{},{}};
    };
    if (prior==OperationStatus::COMPLETED && accepted.data) return save(accepted.data->value);
    if (prior!=OperationStatus::QUEUED && prior!=OperationStatus::RUNNING)
        return failure(409,"请按操作身份读取这项请求的进度","operation_changed",accepted.ToValue());
    {
        std::lock_guard guard(release_guard_);
        if (!active_releases_.insert(operation).second)
            return failure(409,"发行请求仍在处理中","operation_active",operation.ToValue());
    }
    struct Hold {
        std::mutex& mutex;
        std::set<CommonResourceRef>& active;
        const CommonResourceRef& key;
        ~Hold(){std::lock_guard guard(mutex);active.erase(key);}
    } hold{release_guard_,active_releases_,operation};
    if (prior==OperationStatus::QUEUED && !operations.TransitionStatus(operation,OperationStatus::RUNNING))
        return failure(409,"请求的执行状态已改变","operation_changed",operation.ToValue());
    const auto reject=[&](std::string reason,int status=409,const CommonToolResult* child=nullptr) {
        const auto issue=child && child->error?*child->error:CommonServiceError::Make(
            status==403?ServiceErrorCode::WL_AUTH_DENIED:ServiceErrorCode::WL_RULE_REJECTED,"execute",reason);
        CommonToolResult recorded;
        (void)operations.TransitionStatus(operation,OperationStatus::FAILED,std::nullopt,issue,std::nullopt,{},&recorded);
        return failure(status,std::move(reason),"release_rejected",recorded.ToValue());
    };
    const auto complete=[&](Object fields,const CommonVersionRef& artifact) {
        fields.emplace_back("operation",operation.ToValue());
        fields.emplace_back("ok",Value(true));
        fields.emplace_back("request_id",Value(command));
        Value body(std::move(fields));
        if (!operations.TransitionStatus(operation,OperationStatus::COMPLETED,std::nullopt,std::nullopt,
                CommonTypedValue{wb_.SchemaRefFor("TypedValue"),body},{artifact}))
            return failure(503,"无法保存发行操作结果","persistence_failed",operation.ToValue());
        return save(std::move(body));
    };
    const auto envelope=[&](const CommonScope& area,std::string name,Value data) {
        auto child=context;
        child.scope=area;
        child.parent_operation=operation;
        child.business_key=operation.id+"-"+name;
        return Value(Object{{"contract_version",Value("1")},{"context",child.ToValue()},{"input",std::move(data)}});
    };
    if (!publish) {
        const auto release=wb_.Release(published);
        if (!release) return reject("找不到指定发行版",404);
        const auto id=key.empty()?"world-"+operation.id:key;
        const CommonScope target{scope.project,CommonResourceRef{config_.authority,"world",id},
            CommonResourceRef{config_.authority,"instance",id+"@main"},
            CommonResourceRef{config_.authority,"branch","main"},std::nullopt};
        const auto profile=release->semantics==wb_.RelationsSemanticsRef()?wb_.RelationsExecutionProfileRef():wb_.DefaultExecutionProfileRef();
        const Value initial(Object{{"initial_time",Value("0")}});
        const auto args=envelope(target,"create",Value(Object{{"release",published.ToValue()},
            {"initial",CommonTypedValue{wb_.SchemaRefFor("TypedValue"),initial}.ToValue()},{"execution_profile",profile.ToValue()}}));
        if (!auth.HasActiveGrant(actor,"world:create",target,CurrentIso8601Utc())) return reject("无权在该范围内创建实例",403);
        if (cancelled && cancelled->load()) return reject("实例创建已取消");
        const auto created=CreatePublishedWorld(actor,target,published,args,cancelled);
        if (!created.Succeeded() || !created.data) {
            const auto code=created.error?created.error->code:ServiceErrorCode::WL_EXECUTION_FAILED;
            const int status=code==ServiceErrorCode::WL_AUTH_DENIED?403:code==ServiceErrorCode::WL_SCHEMA_INVALID?400:
                code==ServiceErrorCode::WL_PERSISTENCE_FAILED?503:409;
            return reject(created.error?created.error->reason:"没有取得运行实例",status,&created);
        }
        return complete({{"world_key",Value(target.instance->id)},{"release_ref",published.ToValue()},
            {"instance",created.data->value}},published);
    }
    const auto record=wb_.GetStoredDraftRevision(CommonSnapshotRef{draft_ref,revision});
    if (!record || Member(record->content.value,"instance_edits"))
        return reject("请选择实际存在的作品修订");
    const auto head=wb_.GetStoredDraft(draft_ref);
    if (!head || (prior==OperationStatus::QUEUED && head->draft!=record->draft))
        return reject("草稿修订已变化，请刷新作品");
    const auto& draft=*record;
    const auto* source=Member(draft.content.value,"package_source");
    const auto execution=draft.semantics==wb_.RelationsSemanticsRef()
        ?wb_.RelationsExecutionProfileRef():wb_.DefaultExecutionProfileRef();
    if (source) {
        authoring_pipeline::PackageDraft package_draft;
        std::string error;
        if (!package_draft.Read(draft,package_loader_,error)) return reject(error);
    }
    Array actions;
    const auto call=[&](std::string tool,std::string stage,Object arguments,auto& output)
            ->std::optional<ServiceResult> {
        if (cancelled && cancelled->load()) return reject("已取消发行请求");
        if (!granted(required) || wb_.Authorization().ProposalsOnly(actor))
            return reject("发布权限已改变",403);
        core::OperationProgress::Report(stage,actions.size(),5);
        CommonToolResult result;
        const auto now=CurrentIso8601Utc();
        if (prior==OperationStatus::RUNNING) {
            CommonOperationLookup lookup;
            lookup.business_key=operation.id+"-"+stage;
            lookup.tool=tool;
            auto previous=operations.GetOperation(lookup,actor,auth,now,&scope);
            if (previous.operation) result=std::move(previous);
        }
        if (!result.operation) {
            const auto args=envelope(scope,stage,Value(std::move(arguments)));
            if (auto managed=HostedWorkbenchTool(actor,tool,args,now,cancelled)) result=std::move(*managed);
            else if (source && tool=="worldloom_compile_definition")
                result=wb_.InvokeHostedPackageToolValue(tool,args,actor,now,*source);
            else result=ext_wb_.InvokeToolValue(tool,args,actor,now);
        }
        if (!result.Succeeded() || !result.data)
            return reject(result.error?result.error->reason:"未收到 "+stage+" 的结果",
                result.error && result.error->code==ServiceErrorCode::WL_AUTH_DENIED?403:409,&result);
        if (!std::decay_t<decltype(output)>::FromValue(result.data->value,output))
            return reject("无法读取 "+stage+" 的回执",500);
        if (result.operation) actions.emplace_back(Object{{"stage",Value(std::move(stage))},
            {"operation",result.operation->operation.ToValue()}});
        return {};
    };
    CommonCompiledDefinition compiled;
    CommonDefinitionRecord definition;
    CommonValidationReport report;
    CommonPreviewResult preview;
    CommonWorldReleaseRecord release;
    const auto blueprint=CommonDefinitionBody{CommonTypedValue{wb_.SchemaRefFor("TypedValue"),draft.content.value},
        draft.semantics,draft.dependencies};
    if (auto problem=call("worldloom_compile_definition","compile",{{"draft",draft.draft.ToValue()},
        {"catalog",wb_.CatalogSnapshotRef().ToValue()},{"body",blueprint.ToValue()}},compiled)) return *problem;
    if (auto problem=call("worldloom_register_definition","register",{{"candidate",compiled.candidate.ToValue()},
        {"catalog",wb_.CatalogSnapshotRef().ToValue()}},definition)) return *problem;
    if (!source) for (const auto& version:BlueprintArtifacts(draft.content.value)) {
        const auto model=ext_wb_.RegisteredVersion(version);
        if (!model) return reject("作品引用的模型版本已不可用");
        const auto compatibility=ext_wb_.InvokeToolValue("worldloom_check_compatibility",
            MakeToolArgs(scope,context.service_profile,std::nullopt,Value(Object{{"capability_id",Value(model->capability_id)},
                {"model",version.ToValue()}})),actor,CurrentIso8601Utc());
        bool usable{};
        if (!compatibility.Succeeded() || !compatibility.data ||
            !common_detail::ReadBool(compatibility.data->value,"compatible",usable) || !usable)
            return reject(compatibility.error?compatibility.error->reason:"作品的模型不满足执行环境 "+model->capability_id);
    }
    if (auto problem=call("worldloom_validate_world_draft","validate",{{"draft",draft.draft.ToValue()},
        {"catalog",wb_.CatalogSnapshotRef().ToValue()},{"semantics",draft.semantics.ToValue()},
        {"execution_profile",execution.ToValue()}},report)) return *problem;
    if (report.outcome!="satisfied")
        return reject(report.diagnostics.empty()?"草稿尚未满足发行条件":report.diagnostics.front().reason);
    Array typed;
    if (inputs) for (const auto& input:*inputs)
        typed.emplace_back(CommonTypedValue{wb_.SchemaRefFor("TypedValue"),input}.ToValue());
    const auto label=[&](const std::string& value) {
        return CommonTypedValue{wb_.SchemaRefFor("Identifier"),Value(value)}.ToValue();
    };
    if (auto problem=call("worldloom_preview_world","preview",{{"draft",draft.draft.ToValue()},
        {"validation",report.reference.ToValue()},{"recipe",label(draft_id)},{"inputs",Value(std::move(typed))},
        {"queries",Value(Array{label("trial"),label("rules")})},{"execution_profile",execution.ToValue()}},preview))
        return *problem;
    if (auto problem=call("worldloom_publish_world","publish",{{"draft",draft.draft.ToValue()},
        {"validation",report.reference.ToValue()},{"preview",preview.reference.ToValue()},
        {"dependencies",Value(Array{CommonDependency{"definition",definition.reference}.ToValue()})}},release))
        return *problem;
    core::OperationProgress::Report("已发布",5,5);
    EmitStudioEvent("release_published",release.reference.ToValue());
    return complete({{"draft",draft.draft.ToValue()},{"release",release.ToValue()},{"definition",definition.reference.ToValue()},
        {"validation",report.reference.ToValue()},{"preview",preview.reference.ToValue()},
        {"operations",Value(std::move(actions))}},release.reference);
}

CommonToolResult WorldLoomHostApp::CreatePublishedWorld(
        const CommonPrincipalRef& actor,const CommonScope& scope,const CommonVersionRef& requested,
        const Value& envelope,const std::atomic_bool* cancelled) {
    using Code=ServiceErrorCode;
    const auto fail=[](Code code,std::string reason) {
        CommonToolResult result;
        result.error=CommonServiceError::Make(code,"execute",std::move(reason));
        return result;
    };
    const auto authorize=[&] {
        return !wb_.Authorization().ProposalsOnly(actor) &&
            wb_.Authorization().HasActiveGrant(actor,"world:create",scope,CurrentIso8601Utc());
    };
    if (!scope.world || !scope.instance || !scope.branch || scope.application_binding || scope.world->id.empty() ||
        scope.world->id!=SanitizeId(scope.world->id) || scope.instance->id!=scope.world->id+"@main" || scope.branch->id!="main")
        return fail(Code::WL_SCHEMA_INVALID,"新世界需要主分支、实例和明确的世界编号");
    if (!authorize()) return fail(Code::WL_AUTH_DENIED,"无权在该范围内创建实例");
    const auto& world_id=scope.world->id;
    const auto& world_key=scope.instance->id;
    std::lock_guard storage(storage_mutex_);
    const auto release=wb_.Release(requested);
    if (!release) return fail(Code::WL_REVISION_CONFLICT,"指定发行版不可用");
    const auto draft=wb_.GetStoredDraftRevision(release->draft);
    if (!draft || Member(draft->content.value,"instance_edits"))
        return fail(Code::WL_REVISION_CONFLICT,"无法取得该发行版锁定的作品修订");
    const bool relations=release->semantics==wb_.RelationsSemanticsRef();
    const auto profile=relations?wb_.RelationsExecutionProfileRef():wb_.DefaultExecutionProfileRef();
    const auto* input=Member(envelope,"input");
    CommonVersionRef selected;
    if (!input || !common_detail::ReadStruct(*input,"execution_profile",selected) || selected!=profile)
        return fail(Code::WL_SCHEMA_INVALID,"请选择发行版对应的执行配置");
    const auto stop=[&]{return cancelled && cancelled->load();};
    if (stop()) return fail(Code::WL_RULE_REJECTED,"已取消创建世界");
    const auto& content=draft->content.value;
    const auto* package=Member(content,"package_source");
    authoring_pipeline::PackageDraft package_draft;
    std::optional<BlueprintDescriptor> blueprint;
    std::string error,title;
    core::OperationProgress::Report("读取发行版",0,3);
    if (package) {
        if (!package_draft.Read(*draft,package_loader_,error)) return fail(Code::WL_REVISION_CONFLICT,error);
        (void)common_detail::ReadString(content,"title",title);
    } else {
        blueprint=authoring_pipeline::ReadBlueprint(release->reference.resource.id,content,relations,error);
        if (!blueprint) return fail(Code::WL_SCHEMA_INVALID,error);
    }
    CommonToolResult result;
    {
        std::lock_guard guard(worlds_mutex_);
        const auto active=worlds_.find(world_key);
        const auto cold=unloaded_.find(world_key);
        if (unavailable_.contains(world_key))
            return fail(Code::WL_REVISION_CONFLICT,"该实例仍在等待作品依赖，不能占用它的编号");
        const auto conflicts=[&](const auto& session) {
            return session.workbench_release_ref!=requested || session.workbench_world_ref!=*scope.world;
        };
        if ((active!=worlds_.end() && conflicts(active->second)) ||
            (cold!=unloaded_.end() && conflicts(cold->second)))
            return fail(Code::WL_REVISION_CONFLICT,"这个世界编号已由其他作品占用");
        if (stop()) return fail(Code::WL_RULE_REJECTED,"已取消创建世界");
        core::OperationProgress::Report("准备世界开局",1,3);
        auto candidate=std::make_unique<HostedWorldSession>();
        candidate->world_id=world_id;
        candidate->branch_id="main";
        candidate->world_key=world_key;
        candidate->numeric_world_id=next_world_num_;
        candidate->numeric_branch_id=1;
        WorldPackageInstantiationResult ready;
        if (blueprint && !PrepareBlueprintSessionLocked(*blueprint,*candidate,&error))
            return fail(Code::WL_EXECUTION_FAILED,error);
        if (package && !package_draft.Prepare(package_loader_,WorldAddress{next_world_num_,1},ready,error))
            return fail(Code::WL_EXECUTION_FAILED,error);
        if (stop()) return fail(Code::WL_RULE_REJECTED,"已取消创建世界");
        if (!authorize()) return fail(Code::WL_AUTH_DENIED,"实例创建权限已经改变");
        const auto& opening=package?ready.session->Runtime():*candidate->runtime;
        core::OperationProgress::Report("绑定世界实例",2,3);
        result=wb_.InvokeHostedInstance(envelope,actor,CurrentIso8601Utc(),package,opening);
        if (result.error) return result;
        CommonInstanceResult instance;
        if (!result.data || !CommonInstanceResult::FromValue(result.data->value,instance) ||
            instance.release!=requested || instance.world!=*scope.world || instance.instance!=*scope.instance ||
            instance.branch!=*scope.branch)
            return fail(Code::WL_EXECUTION_FAILED,"工作台返回的实例与发行请求不一致");
        if (active!=worlds_.end() || cold!=unloaded_.end()) return result;
        if (package) {
            std::string key;
            if (!InstantiateWorldPackageLocked(package_draft.definition->package_id,world_id,title,
                    package_draft.params,&key,&error,package_draft.definition->content_digest,&ready))
                return fail(Code::WL_EXECUTION_FAILED,error);
        } else {
            InstallBlueprintLocked(*blueprint,std::move(*candidate),title,release->reference);
        }
        ext_wb_.AdoptRelease(*release);
        auto& installed=worlds_.at(world_key);
        installed.workbench_world_ref=instance.world;
        installed.workbench_release_ref=release->reference;
        installed.authored_opening=content;
    }
    Value::Object event{{"ok",Value(true)},{"world_key",Value(world_key)},{"release_ref",requested.ToValue()},
        {"play_url",Value("/play/?world="+world_key)}};
    if (package) event.emplace_back("package_id",Value(package_draft.definition->package_id));
    EmitStudioEvent("world_created",Value(std::move(event)));
    core::OperationProgress::Report("已创建实例",3,3);
    return result;
}

} // namespace worldloom::apps
