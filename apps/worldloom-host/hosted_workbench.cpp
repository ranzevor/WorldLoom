#include "studio_extension.hpp"
#include "authoring_package.hpp"
#include "../worldloom-runtime/relation_routes.hpp"
#include "world_reads.hpp"
#include "authoring_trial.hpp"
#include "event_causes.hpp"
#include "studio_support.hpp"
#include "authoring_schema.hpp"
#include "authoring_source.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"

#include <algorithm>
#include <limits>

namespace worldloom::apps {
using namespace studio_detail;
namespace {
using authoring_schema::Str;

CommonToolResult Rejected(ServiceErrorCode code,std::string message) {
    CommonToolResult result;
    result.error=CommonServiceError::Make(code,"execute",std::move(message));
    return result;
}

Value CheckpointInfo(const HostSavedCheckpoint& checkpoint,const HostedWorldSession& owner,
                     const std::string& authority,bool author) {
    Value::Object metadata{{"checkpoint_id",Value(checkpoint.checkpoint_id)},
        {"revision",Value(std::to_string(checkpoint.revision))},{"world_time",MakeDecimalI64(checkpoint.world_time)}};
    if (author) {
        const CommonVersionRef reference{{authority,"checkpoint",owner.world_key+"/"+checkpoint.checkpoint_id},
            "1",checkpoint.content_sha256};
        metadata.emplace_back("reference",reference.ToValue());
        metadata.emplace_back("label",Value(checkpoint.label));
        metadata.emplace_back("storage",Value(checkpoint.archive?"archive":"online"));
        metadata.emplace_back("storage_revision",Value(std::to_string(checkpoint.storage_revision)));
        metadata.emplace_back("bytes",MakeDecimalU64(checkpoint.Size()));
        if (checkpoint.release) metadata.emplace_back("release",checkpoint.release->ToValue());
        if (checkpoint.definition) metadata.emplace_back("definition_id",Value(checkpoint.definition_id));
    }
    return Value(std::move(metadata));
}

bool CanReadPast(const HostedWorldSession& owner,const HostSavedCheckpoint& checkpoint,const CommonPrincipalRef& actor) {
    const RuntimeWorld::Seat seat{actor.subject,false};
    const auto current=owner.play_seats.find(seat);
    const auto previous=checkpoint.seats.find(seat);
    return owner.gameplay && checkpoint.definition && current!=owner.play_seats.end() &&
        previous!=checkpoint.seats.end() && current->second==previous->second;
}

std::unique_ptr<HostedWorldSession> OpenCheckpoint(const HostedWorldSession& owner,const HostSavedCheckpoint& checkpoint,
        const package::WorldPackageLoader& loader,std::string& error) {
    WorldCheckpoint saved;
    if (!checkpoint.Read(saved,error)) return {};
    if (!checkpoint.definition && owner.package_id.empty() &&
        (!owner.ActiveRuntime() || owner.ActiveRuntime()->GetDefinitionVersion()!=saved.definition_version)) {
        error="该存档缺少对应版本的作品定义";
        return {};
    }
    auto session=authoring::Isolate(owner);
    if (!authoring::BindHistory(*session,checkpoint,saved,error) ||
        !authoring::InstallRuntime(loader,*session,saved,error)) return {};
    session->play_seats=checkpoint.seats;
    session->execution_suspended=true;
    return session;
}

Value DifferencePage(const WorldSnapshot& start,const WorldSnapshot& finish,const HostedWorldSession& source,
        const HostedWorldSession& current,u64 after,u64 limit,std::optional<std::string>& cursor) {
    Value::Array rows;
    auto a=start.entities.begin(),b=finish.entities.begin();
    const auto name=[](const HostedWorldSession& scene,PersistentIdentity id) {
        const auto item=scene.entity_labels.find(id);
        return item==scene.entity_labels.end()?std::string{}:item->second.name;
    };
    const auto format=[](const HostedWorldSession& scene,u32 field) {
        const auto it=scene.field_defs.find(field);
        return it==scene.field_defs.end()?std::string{}:it->second.label.empty()?it->second.name:it->second.label;
    };
    u64 scanned=0;
    const auto accept=[&](Value::Object row) {
        if (++scanned<=after) return true;
        if (rows.size()<limit) {rows.emplace_back(std::move(row));return true;}
        cursor=std::to_string(finish.revision)+"/"+std::to_string(scanned-1);
        return false;
    };
    while (a!=start.entities.end() || b!=finish.entities.end()) {
        const auto id=b==finish.entities.end() || (a!=start.entities.end() && a->first<b->first) ? a->first:b->first;
        const auto* old=a!=start.entities.end() && a->first==id?&a->second:nullptr;
        const auto* item=b!=finish.entities.end() && b->first==id?&b->second:nullptr;
        if (old) ++a;
        if (item) ++b;
        const auto prior=name(source,id),next=name(current,id);
        const bool gone=old && !source.definition_session && population::Retired(*old);
        const bool retired=item && !current.definition_session && population::Retired(*item);
        if (!old || !item || gone!=retired || prior!=next) {
            if (!accept({{"kind",Value("object")},{"entity_id",Value(std::to_string(id.value))},
                {"before",old?Value(prior):Value{}},{"after",item?Value(next):Value{}},
                {"before_retired",Value(gone)},{"after_retired",Value(retired)}})) return Value(std::move(rows));
        }
        if (old && item && old->fields==item->fields) continue;
        std::set<u32> fields;
        if (old) for (const auto& [field,_]:old->fields) fields.insert(field);
        if (item) for (const auto& [field,_]:item->fields) fields.insert(field);
        for (const auto field:fields) {
            if (!current.definition_session && population::Internal(field)) continue;
            const auto left=start.ReadField(id,field),right=finish.ReadField(id,field);
            if (left==right) continue;
            if (!accept({{"kind",Value("field")},{"entity_id",Value(std::to_string(id.value))},
                {"name",Value(item?next:prior)},{"field_id",MakeDecimalU64(field)},
                {"label",Value(format(item?current:source,field))},
                {"before",left?ClientValue(*left):Value{}},{"after",right?ClientValue(*right):Value{}}}))
                return Value(std::move(rows));
        }
    }
    const auto active=[](const WorldSnapshot& state) {
        std::map<u64,Value> values;
        if (const auto* graph=state.relations.Get()) for (const auto& [id,fact]:graph->facts) {
            if (RelationModel::Query(*graph,id,state.time).status!=RelationQueryStatus::ACTIVE) continue;
            Value::Array endpoints;
            for (const auto& end:fact.spec.endpoints)
                endpoints.emplace_back(Value::Object{{"role",MakeDecimalU64(end.role_id)},
                    {"entity_id",Value(std::to_string(end.entity.value))}});
            Value::Object attributes;
            for (const auto& [key,value]:fact.spec.attributes) attributes.emplace_back(std::to_string(key),ClientValue(value));
            values.emplace(id.value,Value(Value::Object{{"type_id",MakeDecimalU64(fact.spec.type.type_id)},
                {"endpoints",Value(std::move(endpoints))},{"attributes",Value(std::move(attributes))}}));
        }
        return values;
    };
    auto earlier=active(start),later=active(finish);
    std::set<u64> ids;
    for (const auto& [id,_]:earlier) ids.insert(id);
    for (const auto& [id,_]:later) ids.insert(id);
    for (const auto id:ids) {
        if (earlier[id]==later[id]) continue;
        if (!accept({{"kind",Value("relation")},{"relation_id",Value(std::to_string(id))},
            {"before",std::move(earlier[id])},{"after",std::move(later[id])}})) break;
    }
    return Value(std::move(rows));
}

const Value* AtPointer(const Value& document,std::string_view path) {
    if (path=="/") return &document;
    auto* entry=&document;
    while (!path.empty() && entry) {
        if (path.front()!='/') return nullptr;
        path.remove_prefix(1);
        const auto word=path.substr(0,path.find('/'));
        path.remove_prefix(word.size());
        if (const auto* list=std::get_if<Value::Array>(&entry->data)) {
            u64 index{};
            if (!ParseRevisionU64(word,index) || index>=list->size()) return nullptr;
            entry=&list->at(static_cast<std::size_t>(index));
        } else {
            std::string key;
            for (std::size_t i=0;i<word.size();++i) {
                if (word[i]=='~' && i+1<word.size()) key.push_back(word[++i]=='1' ? '/' : '~');
                else key.push_back(word[i]);
            }
            entry=Member(*entry,key);
        }
    }
    return entry;
}
} // namespace

CommonToolResult WorldLoomHostApp::MergeProjects(const CommonPrincipalRef& actor,
        const CommonRequestContext& request,const Value& input) {
    const auto invalid=[](std::string reason){return Rejected(ServiceErrorCode::WL_SCHEMA_INVALID,std::move(reason));};
    const auto conflict=[](std::string reason){return Rejected(ServiceErrorCode::WL_REVISION_CONFLICT,std::move(reason));};
    const auto answer=[&](Value::Object body) {
        CommonToolResult result;
        result.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),Value(std::move(body))};
        return result;
    };
    const auto op=Str(input,"op");
    CommonSnapshotRef target,source;
    if ((op!="plan" && op!="apply") || !common_detail::ReadStruct(input,"target_draft",target) ||
        !common_detail::ReadStruct(input,"branch_draft",source) || target.resource==source.resource ||
        request.scope.world || request.scope.instance || request.scope.branch)
        return invalid("按项目范围选择目标草稿、来源分支及准确修订，操作为 plan 或 apply");
    bool confirmed{};
    if (op=="apply" && (wb_.Authorization().ProposalsOnly(actor) || !request.business_key || request.business_key->empty() ||
        !common_detail::ReadBool(input,"confirm",confirmed) || !confirmed))
        return Rejected(ServiceErrorCode::WL_AUTH_DENIED,"合并需要作者确认和操作编号");
    const auto parent=wb_.DraftOrigin(source.resource);
    if (!parent || parent->resource!=target.resource) return invalid("所选分支不是从目标作品建立的");
    const auto original=wb_.GetStoredDraftRevision(*parent);
    const auto left=wb_.GetStoredDraftRevision(target);
    const auto right=wb_.GetStoredDraftRevision(source);
    if (!original || !left || !right) return conflict("无法读取合并所需的草稿修订");
    if (left->content.schema!=right->content.schema || left->semantics!=right->semantics ||
        !left->dependencies.empty() || !right->dependencies.empty())
        return invalid("两份草稿的执行定义无法直接合并");
    Value base,trunk,branch;
    std::string error;
    const auto open=[&](const CommonDraftRecord& record,Value& proposal) {
        if (!authoring_source::ToProposal(record.content.value,proposal,error)) return false;
        return true;
    };
    if (!open(*original,base) || !open(*left,trunk) || !open(*right,branch)) return invalid(error);
    using Merger=observability::WorldThreeWayMerger;
    auto merged=Merger::MergeJsonValues(base,trunk,branch);
    std::map<std::string,bool> resolutions;
    if (const auto* selected=Member(input,"resolutions")) {
        const auto* rows=std::get_if<Value::Object>(&selected->data);
        if (!rows) return invalid("请按冲突路径选择 target 或 source");
        for (const auto& [path,choice]:*rows) {
            if ((choice!=Value("target") && choice!=Value("source")) ||
                std::none_of(merged.conflicts.begin(),merged.conflicts.end(),
                    [&](const auto& issue){return issue.json_pointer==path;}))
                return invalid("无对应冲突或选项不可用 "+path);
            resolutions.emplace(path,choice==Value("source"));
        }
        if (!resolutions.empty()) merged=Merger::MergeJsonValues(base,trunk,branch,resolutions);
    }
    Value::Object result{{"base",parent->ToValue()},{"target",target.ToValue()},{"source",source.ToValue()},
        {"resolved",MakeDecimalU64(merged.auto_resolved_count+resolutions.size())}};
    if (!merged.merged) {
        if (op=="apply") return conflict("还有未解决的冲突");
        Value::Array differences;
        for (const auto& issue:merged.conflicts) {
            Value::Object conflict_row{{"path",Value(issue.json_pointer)},{"reason",Value(issue.detail)}};
            const auto add=[&](const Value& proposal,const char* key) {
                const auto* value=AtPointer(proposal,issue.json_pointer);
                if (value) conflict_row.emplace_back(key,*value);
            };
            add(base,"base");
            add(trunk,"target");
            add(branch,"source");
            differences.emplace_back(std::move(conflict_row));
        }
        result.emplace_back("conflicts",Value(std::move(differences)));
        return answer(std::move(result));
    }
    u64 steps=8;
    if (Member(input,"steps") && (!sub_detail::ReadU64Json(input,"steps",steps) || !steps || steps>1000))
        return invalid("合并预览步数须在 1 至 1000 之间");
    Value preview,content;
    if (!PreviewProposal(std::move(*merged.merged),steps,preview,content,error))
        return Rejected(ServiceErrorCode::WL_RULE_REJECTED,error);
    const auto signature=authoring::DefinitionId(Value(Value::Array{target.ToValue(),source.ToValue(),
        parent->ToValue(),Value(Str(preview,"preview_id"))}));
    if (signature.empty()) return invalid("无法固定合并版本");
    if (op=="plan") {
        result.emplace_back("plan_id",Value(signature));
        result.emplace_back("preview",std::move(preview));
        return answer(std::move(result));
    }
    if (Str(input,"plan_id")!=signature) return conflict("所选修订或冲突处理结果已经改变");
    if (const auto* intent=Member(left->content.value,"intent"))
        std::get<Value::Object>(content.data).emplace_back("intent",*intent);
    CommonToolResult receipt;
    const auto saved=SaveProject(actor,Value(Value::Object{{"draft_id",Value(target.resource.id)},
        {"expected_revision",Value(target.revision)},{"request_id",Value(*request.business_key)}}),content,&receipt);
    if (receipt.error || saved.status==200) return receipt;
    return saved.status==409 ? conflict(saved.error) : invalid(saved.error);
}

std::optional<CommonToolResult> WorldLoomHostApp::HostedWorkbenchTool(const CommonPrincipalRef& actor,
        std::string_view name,const Value& envelope,std::string_view now,const std::atomic_bool* cancelled,
        std::unique_lock<std::mutex>* locked_world) {
    const bool merge_draft=name=="worldloom_merge_world_draft";
    const bool create_draft=name=="worldloom_create_world_draft";
    const bool edit_draft=name=="worldloom_edit_world_draft";
    if (!merge_draft && !create_draft && !edit_draft && name!="worldloom_validate_world_draft" && name!="worldloom_preview_world" &&
        name!="worldloom_publish_world" && name!="worldloom_create_world" && name!="worldloom_query_world" && name!="worldloom_query_entity" && name!="worldloom_list_capabilities" &&
        name!="worldloom_check_compatibility") return {};
    const auto invalid=[](std::string reason){return Rejected(ServiceErrorCode::WL_SCHEMA_INVALID,std::move(reason));};
    const auto conflict=[](std::string reason){return Rejected(ServiceErrorCode::WL_REVISION_CONFLICT,std::move(reason));};
    const auto denied=[](){return Rejected(ServiceErrorCode::WL_AUTH_DENIED,"当前身份无权执行此操作");};
    const auto* input=Member(envelope,"input");
    CommonRequestContext request;
    if (Str(envelope,"contract_version")!="1" || !input || !std::holds_alternative<Value::Object>(input->data) ||
        !common_detail::ReadStruct(envelope,"context",request)) return invalid("请求需要版本、调用上下文和输入");
    const auto& scope=request.scope;
    if (scope.project!=CommonResourceRef{config_.authority,"project","studio"}) return denied();
    if (request.service_profile!=wb_.ScalarProfileRef() && request.service_profile!=wb_.RelationsProfileRef())
        return Rejected(ServiceErrorCode::WL_CAPABILITY_MISSING,"工作台未开放此服务配置");
    const auto allowed=[&](std::string_view action){
        return wb_.Authorization().HasActiveGrant(actor,action,scope,now);
    };
    if (name=="worldloom_list_capabilities") return Capabilities(actor,request,*input,now);
    if (name=="worldloom_check_compatibility") {
        if (Member(*input,"reference") || Member(*input,"category") || Member(*input,"requirements"))
            return Compatibility(actor,request,*input,now);
        return {};
    }
    if (merge_draft) {
        if (!allowed("draft:read") || !allowed("draft:edit") || !allowed("world:preview")) return denied();
        return MergeProjects(actor,request,*input);
    }
    if (create_draft || edit_draft) {
        if (!allowed(create_draft?"draft:create":"draft:edit") || !allowed("world:preview") ||
            !allowed("draft:edit") || (edit_draft && !allowed("draft:read"))) return denied();
        if (scope.world || scope.branch || scope.instance || scope.application_binding ||
            !request.business_key || request.business_key->empty()) return invalid("保存作品需要项目范围与明确的操作编号");
        const auto* proposal=Member(*input,"proposal");
        if (!proposal || Str(*input,"preview_id").empty()) return invalid("请提交已试运行的提案和预览标识");
        for (const auto& [key,_]:std::get<Value::Object>(input->data))
            if (key!="proposal" && key!="steps" && key!="intent" && key!="preview_id" && !(edit_draft && key=="draft"))
                return invalid("未知的作品保存参数 "+key);
        Value::Object options={{"op",Value("save")},{"proposal",*proposal},{"request_id",Value(*request.business_key)},
            {"preview_id",Value(Str(*input,"preview_id"))}};
        if (const auto* step=Member(*input,"steps")) options.emplace_back("steps",*step);
        if (const auto* intent=Member(*input,"intent")) options.emplace_back("intent",*intent);
        if (edit_draft) {
            CommonSnapshotRef prior;
            if (!common_detail::ReadStruct(*input,"draft",prior) || prior.resource.kind!="world_draft" ||
                prior.resource.authority!=config_.authority || prior.resource.id.empty() || prior.revision.empty())
                return invalid("修改作品需要准确的草稿和修订");
            options.emplace_back("draft_id",Value(prior.resource.id));
            options.emplace_back("expected_revision",Value(prior.revision));
        }
        Value content;
        CommonToolResult receipt;
        auto saved=Compose(actor,Value(std::move(options)),content,&receipt);
        if (receipt.error || saved.status==200) return receipt;
        if (saved.status==403) return denied();
        if (saved.status==409) return conflict(std::move(saved.error));
        return invalid(std::move(saved.error));
    }
    if (name=="worldloom_query_world" || name=="worldloom_query_entity") {
        CommonSnapshotRef world;
        CommonTypedValue view,primary;
        const bool direct=name=="worldloom_query_entity";
        if (direct) {
            if (!scope.world) return {};
            world.resource=*scope.world;
            if (Member(*input,"world") && !common_detail::ReadStruct(*input,"world",world.resource))
                return invalid("需要指定世界引用");
            u64 revision{};
            if (Member(*input,"revision") && !sub_detail::ReadU64Json(*input,"revision",revision))
                return invalid("世界修订需要整数");
            world.revision=FormatRevisionU64(revision);
            view={wb_.SchemaRefFor("Identifier"),Value(Member(*input,"view")?Str(*input,"view"):"actor")};
            Value::Object fields{{"op",Value("entity")}};
            for (const auto* field:{"entity_id","checkpoint_id","at_time","fields"})
                if (const auto* part=Member(*input,field)) fields.emplace_back(field,*part);
            primary={wb_.SchemaRefFor("TypedValue"),Value(std::move(fields))};
        } else if (!common_detail::ReadStruct(*input,"world",world) || !common_detail::ReadStruct(*input,"query",primary) ||
            !common_detail::ReadStruct(*input,"view",view)) return invalid("指定世界边界、观察视角和查询");
        if (!scope.world && !scope.instance && !scope.branch) return {};
        const auto key=ScopedWorldKey(config_.authority,world.resource,scope);
        if (!key || !allowed("world:query")) return denied();
        const auto* mode=std::get_if<std::string>(&view.value.data);
        if (!mode || (*mode!="author" && *mode!="actor")) return invalid("请选择 author 或 actor 视角");
        const bool author=*mode=="author";
        std::unique_lock own_guard(worlds_mutex_,std::defer_lock);
        if (!locked_world) own_guard.lock();
        auto& guard=locked_world?*locked_world:own_guard;
        const auto found=worlds_.find(*key);
        if (found==worlds_.end()) {
            if (scope.instance || scope.branch) return invalid("指定的实例不存在");
            return {};
        }
        auto& live=found->second;
        if (scope.application_binding && (scope.application_binding->authority!=config_.authority ||
            !live.ApplicationFor(scope.application_binding->id,actor) || !allowed("binding:read"))) return denied();
        if (!live.ActiveRuntime() || !CanAccessHostedWorld(actor,live,"world:query") ||
            (author && !CanAccessHostedWorld(actor,live,"draft:edit"))) return denied();
        const auto* source_kind=std::get_if<std::string>(&primary.value.data);
        const auto root_op=source_kind ? *source_kind : Str(primary.value,"op");
        const bool root_table=root_op=="entities" || root_op=="relations" || root_op=="neighbors" || root_op=="aggregate";
        const auto root_cursor_token=Str(primary.value,"cursor");
        const bool root_pinned=root_table && (root_cursor_token.starts_with("pin/") || root_cursor_token.starts_with("history/"));
        const auto checkpoint_id=Str(primary.value,"checkpoint_id");
        const bool timed=Member(primary.value,"at_time")!=nullptr;
        i64 at_time{};
        if ((Member(primary.value,"checkpoint_id") && checkpoint_id.empty()) ||
            (timed && !sub_detail::ReadI64Json(primary.value,"at_time",at_time)))
            return invalid("指定可读取的存档编号或准确世界时刻，对比查询还需要 from_checkpoint");
        const HostSavedCheckpoint* selected=nullptr;
        if (!checkpoint_id.empty() || (timed && !root_cursor_token.starts_with("pin/") && (root_cursor_token.starts_with("history/") || live.ActiveRuntime()->GetWorldTime()!=at_time ||
            (world.revision!="0" && world.revision!=FormatRevisionU64(live.ActiveRuntime()->GetRevision()))))) {
            if (root_op=="rehearsal" || root_op=="events" || root_op=="event" || root_op=="causes" || root_op=="transitions" || root_op=="checkpoints")
                return invalid("演化记录和存档目录由当前分支按修订查询");
            for (const auto& entry:live.checkpoints) {
                if ((!checkpoint_id.empty() && checkpoint_id!=entry.checkpoint_id) || (timed && entry.world_time!=at_time) ||
                    (world.revision!="0" && world.revision!=FormatRevisionU64(entry.revision)) ||
                    (!author && !CanReadPast(live,entry,actor))) continue;
                if (selected) return conflict("这一时刻有多份存档，请指定 checkpoint_id");
                selected=&entry;
            }
            if (!selected) return conflict("没有符合该编号、修订和时刻的可见存档");
        }
        std::unique_ptr<HostedWorldSession> past;
        if (selected) {
            std::string reason;
            past=OpenCheckpoint(live,*selected,package_loader_,reason);
            if (!past) return conflict(reason);
            if (!author) {
                const auto* now_role=blueprint_play::ObserverRole(live,actor);
                const auto* then_role=blueprint_play::ObserverRole(*past,actor);
                if (!now_role || !then_role || now_role->actor!=then_role->actor ||
                    now_role->memory_scope!=then_role->memory_scope) return denied();
            }
        }
        auto& world_session=past?*past:live;
        const auto* runtime=world_session.ActiveRuntime();
        WorldSnapshot state;
        if (author && root_pinned) {
            state.revision=runtime->GetRevision();
            state.time=runtime->GetWorldTime();
            state.profile=runtime->GetProfile();
        } else state=runtime->Snapshot();
        if (!root_pinned && world.revision!="0" && world.revision!=FormatRevisionU64(state.revision)) return conflict("请求的世界修订和所选边界不一致");
        const auto* participant=author ? nullptr : blueprint_play::ObserverRole(world_session,actor);
        const blueprint_play::Perception sight(world_session,state,participant);
        const bool grouped=root_op=="group";
        std::optional<WorldSnapshot> layer_state;
        if (!author && grouped) layer_state=state;
        if (!author) {
            const auto observer=!world_session.UsesRoleActions() && actor.subject.starts_with("player:") ?
                FindPlayerEntityByName(world_session,state,actor.subject.substr(7)) : blueprint_play::Observer(world_session,actor);
            if (root_op!="sample") RestrictParticipantSnapshot(state,world_session,observer,participant);
        }
        const auto read_one=[&](const CommonTypedValue& query,const std::string& op) -> CommonToolResult {
            const bool table=op=="entities" || op=="relations" || op=="neighbors" || op=="aggregate";
            const auto cursor_token=Str(query.value,"cursor");
            const auto other_id=Str(query.value,"from_checkpoint");
            if ((op=="compare" && other_id.empty()) || (op!="compare" && Member(query.value,"from_checkpoint")))
                return invalid("对比查询需要 from_checkpoint");
            if (selected && (op=="rehearsal" || op=="events" || op=="event" || op=="causes" || op=="transitions" || op=="checkpoints"))
                return invalid("演化记录和存档目录需要当前分支");
            CommonWorldQueryResult result;
            result.boundary={world.resource,FormatRevisionU64(state.revision)};
            result.semantics=state.profile==WorldRuntimeProfile::RELATIONS ? wb_.RelationsSemanticsRef() : wb_.ScalarSemanticsRef();
            result.world_time={wb_.SchemaRefFor("Identifier"),Value(std::to_string(state.time))};
            result.view=view;
            result.coverage={wb_.SchemaRefFor("Identifier"),Value(author ? "author" : "participant")};
            Value::Object selectors;
            if (const auto* fields=std::get_if<Value::Object>(&query.value.data)) {
                for (const auto& [key_name,value]:*fields)
                    if (key_name!="limit" && key_name!="cursor") selectors.emplace_back(key_name,value);
            } else selectors.emplace_back("op",Value(op));
            if (table) {
                if (timed && Str(query.value,"consistency")=="live") return invalid("按时间读取时请使用 pinned");
                const auto signature=authoring::DefinitionId(Value(Value::Array{Value(*key),actor.ToValue(),scope.ToValue(),view.ToValue(),
                    Value(std::move(selectors)),Value(selected?selected->content_sha256:""),
                    Value(std::to_string(live.ActiveRuntime()->GetDefinitionVersion()))}));
                if (!query_pages_) query_pages_=std::make_shared<reading::Reads>();
                reading::Page page;
                if (!page.Read(*query_pages_,live,world_session,state,query.value,op,signature,selected?"checkpoint":"live",
                               world.revision,author,participant,sight,cancelled))
                    return page.conflict?conflict(page.reason):invalid(page.reason);
                if (!CanAccessHostedWorld(actor,live,"world:query") ||
                    (author && !CanAccessHostedWorld(actor,live,"draft:edit"))) return denied();
                if (!page.cursor.empty()) result.next_cursor=page.cursor;
                result.boundary.revision=page.revision;
                result.world_time.value=Value(std::to_string(page.time));
                if (selected) page.rows.emplace_back("checkpoint",CheckpointInfo(*selected,live,config_.authority,author));
                result.answer={wb_.SchemaRefFor("TypedValue"),Value(std::move(page.rows))};
                CommonToolResult reply;
                reply.data=CommonTypedValue{wb_.SchemaRefFor("WorldQueryResult"),result.ToValue()};
                return reply;
            }
            const auto anchor=authoring::DefinitionId(Value(Value::Array{Value(*key),Value(result.boundary.revision),
                Value(std::to_string(world_session.ActiveRuntime()->GetDefinitionVersion())),Value(std::move(selectors)),
                Value(*mode),Value(actor.subject),Value(participant?participant->id:std::string{}),
                Value(selected?selected->content_sha256:""),
                Value(op=="checkpoints"?std::to_string(live.next_ckpt_seq):"")}));
            if (anchor.empty()) return invalid("无法引用查询边界");
            u64 limit=128,after{};
            if (Member(query.value,"limit") && (!sub_detail::ReadU64Json(query.value,"limit",limit) || !limit || limit>512))
                return invalid("分页大小应为 1 至 512");
            if (Member(query.value,"cursor")) {
                const auto cursor=Str(query.value,"cursor");
                const auto slash=cursor.find('/');
                if (slash==cursor.npos || cursor.substr(0,slash)!=anchor ||
                    !ParseRevisionU64(cursor.substr(slash+1),after) || !after) return conflict("查询游标与当前修订不符");
            }
            Value::Object body{{"world_key",Value(*key)},{"world_time",result.world_time.value},
                {"title",Value(world_session.title)},{"revision",Value(result.boundary.revision)}};
            body.emplace_back("source",Value(selected?"checkpoint":"live"));
            if (world_session.Timeline()) body.emplace_back("local_times",world_session.LocalTimes(state.time));
            if (selected) body.emplace_back("checkpoint",CheckpointInfo(*selected,live,config_.authority,author));
            if (op=="pending" || op=="status") {
                if (author) {
                    body.emplace_back("pending",runtime_detail::PendingActions(world_session));
                    if (op=="status") body.emplace_back("agents",blueprint_play::RoleActivity(world_session));
                    if (const auto chronology=world_session.Timeline()) body.emplace_back("time_domains",chronology->Definition());
                    if (!world_session.clock_error.empty()) body.emplace_back("clock_error",Value(world_session.clock_error));
                } else {
                    const auto seat=world_session.play_seats.find({actor.subject,false});
                    const auto* role=seat!=world_session.play_seats.end() && world_session.gameplay ?
                        world_session.gameplay->Find(seat->second) : nullptr;
                    body.emplace_back("pending",role ? runtime_detail::PendingActions(world_session,role->actor,&role->rules,&sight) :
                        Value(Value::Array{}));
                }
            }
            if (op=="entity") {
                u64 id{};
                if (!sub_detail::ReadU64Json(query.value,"entity_id",id) || !id) return invalid("请指定对象编号");
                const PersistentIdentity identity{id};
                const auto found_entity=state.entities.find(identity);
                if (found_entity==state.entities.end()) return invalid("所选视角没有这个对象");
                const auto& item=found_entity->second;
                const auto label=world_session.entity_labels.find(identity);
                const auto gone=!world_session.definition_session && (population::Retired(item) ||
                    (label!=world_session.entity_labels.end() && label->second.retired));
                if (!author && gone) return invalid("所选视角没有这个对象");
                std::set<u32> wanted;
                if (const auto* raw=Member(query.value,"fields")) {
                    const auto* wanted_fields=std::get_if<Value::Array>(&raw->data);
                    if (!wanted_fields || wanted_fields->empty() || wanted_fields->size()>512)
                        return invalid("请列出要读取的属性编号");
                    for (const auto& value:*wanted_fields) {
                        u64 field{};
                        if (!sub_detail::ReadU64Json(Value(Value::Object{{"id",value}}),"id",field) ||
                            !field || !std::in_range<u32>(field) || !wanted.insert(static_cast<u32>(field)).second)
                            return invalid("属性编号必须是正整数并且不重复");
                    }
                }
                Value::Object properties;
                for (const auto& [field,value]:item.fields)
                    if ((wanted.empty() || wanted.contains(field)) && (world_session.definition_session || !population::Internal(field)))
                        properties.emplace_back(std::to_string(field),ClientValue(value));
                body.emplace_back("world",world.resource.ToValue());
                body.emplace_back("entity_id",Value(std::to_string(id)));
                body.emplace_back("view",Value(*mode));
                body.emplace_back("retired",Value(gone));
                body.emplace_back("generated",Value(!world_session.definition_session && id>=population::first_identity));
                if (author && !world_session.definition_session && population::Generated(item))
                    body.emplace_back("birth_id",Value(population::BirthId(item)));
                body.emplace_back("fields",Value(std::move(properties)));
                if (world_session.definition_session && !author) {
                    for (const auto& [key_name,field]:{std::pair{"name",package::ObjectMetadata::Name},
                            std::pair{"category",package::ObjectMetadata::ClassTag}}) {
                        const auto at=item.fields.find(field);
                        if (at!=item.fields.end()) body.emplace_back(key_name,ClientValue(at->second));
                    }
                } else if (label!=world_session.entity_labels.end()) {
                    body.emplace_back("name",Value(label->second.name));
                    body.emplace_back("category",Value(label->second.category));
                }
                if (direct) {
                    CommonToolResult reply;
                    reply.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),Value(std::move(body))};
                    return reply;
                }
            } else if (op=="route") {
                std::string issue;
                relational::Request path;
                relational::Network network;
                relational::Route answer;
                if (!path.Read(query.value,issue) || !network.Build(world_session,state,author?nullptr:&sight,cancelled,issue))
                    return invalid(issue);
                const auto epoch=reading::ViewEpoch(world_session,state,participant,author);
                const auto live_program=live.LayerProgram();
                const auto* const lifetime=live.ActiveRuntime();
                if (!grouped && !locked_world) guard.unlock();
                if (!network.Find(path,answer,issue,cancelled))
                    return cancelled && cancelled->load()?conflict(issue):invalid(issue);
                if (!grouped && !locked_world) guard.lock();
                const auto current=worlds_.find(*key);
                if (current==worlds_.end() || current->second.ActiveRuntime()!=lifetime ||
                    !CanAccessHostedWorld(actor,current->second,"world:query") ||
                    (author && !CanAccessHostedWorld(actor,current->second,"draft:edit"))) return denied();
                if (!author) {
                    auto& scene=current->second;
                    const auto* role=blueprint_play::ObserverRole(scene,actor);
                    auto boundary=scene.ActiveRuntime()->Snapshot();
                    const auto bound=!scene.UsesRoleActions() && actor.subject.starts_with("player:") ?
                        FindPlayerEntityByName(scene,boundary,actor.subject.substr(7)) : blueprint_play::Observer(scene,actor);
                    RestrictParticipantSnapshot(boundary,scene,bound,role);
                    if (scene.LayerProgram()!=live_program || epoch.empty() ||
                        (!past && reading::ViewEpoch(scene,boundary,role,false)!=epoch) ||
                        (past && (!role || !participant || role->id!=participant->id || role->memory_scope!=participant->memory_scope)))
                        return denied();
                }
                body.emplace_back("route",answer.Describe(path));
            } else if (op=="model") {
                if (!author || !CanAccessHostedWorld(actor,live,"model_task:request")) return denied();
                std::string issue;
                if (!reading::ObserveModel(world_session,state,query.value,body,issue)) return invalid(issue);
            } else if (op=="types") {
                if (!author) return denied();
                std::string issue;
                if (!reading::Types(world_session,state,query.value,body,issue,cancelled)) return invalid(issue);
            } else if (op=="resolution") {
                if (!author) return denied();
                u64 entity{},rule{};
                if ((Member(query.value,"entity_id") && (!sub_detail::ReadU64Json(query.value,"entity_id",entity) || !entity)) ||
                    (Member(query.value,"population") && (!sub_detail::ReadU64Json(query.value,"population",rule) || !rule)))
                    return invalid("分层查询可指定对象编号与对象变化序号");
                Value::Array summaries;
                std::string issue;
                if (!population::DescribeResolution(world_session,state,entity,rule,summaries,issue,cancelled))
                    return invalid(issue);
                body.emplace_back("resolutions",Value(std::move(summaries)));
            } else if (op=="agents") {
                if (!author) return denied();
                if (const auto* editor=Editor(world_session);editor && editor->actors) {
                    u64 id{},last{};
                    if (Member(query.value,"actor_id") && (!sub_detail::ReadU64Json(query.value,"actor_id",id) || !id))
                        return invalid("对象编号无效");
                    body.emplace_back("agents",editor->actors(state,id,after,limit,last));
                    if (last) result.next_cursor=result.boundary.revision+"/"+std::to_string(last);
                    body.emplace_back("kind",Value(std::string(editor->actor_kind)));
                } else {
                    body.emplace_back("agents",blueprint_play::RoleActivity(world_session));
                    body.emplace_back("kind",Value("role"));
                }
            } else if (op=="checkpoints") {
                Value::Array items;
                u64 index{};
                for (auto it=live.checkpoints.rbegin();it!=live.checkpoints.rend();++it) {
                    if (!author && !CanReadPast(live,*it,actor)) continue;
                    if (++index<=after) continue;
                    if (items.size()>=limit) {
                        result.next_cursor=result.boundary.revision+"/"+std::to_string(index-1);
                        break;
                    }
                    items.push_back(CheckpointInfo(*it,live,config_.authority,author));
                }
                body.emplace_back("checkpoints",Value(std::move(items)));
            } else if (op=="compare") {
                if (!author) return denied();
                const auto other=std::find_if(live.checkpoints.begin(),live.checkpoints.end(),[&](const auto& item) {
                    return item.checkpoint_id==other_id;
                });
                if (other==live.checkpoints.end()) return invalid("找不到指定的起点存档");
                std::string reason;
                auto start=OpenCheckpoint(live,*other,package_loader_,reason);
                if (!start) return conflict(reason);
                body.emplace_back("from",CheckpointInfo(*other,live,config_.authority,true));
                body.emplace_back("differences",DifferencePage(start->ActiveRuntime()->Snapshot(),state,*start,world_session,
                    after,limit,result.next_cursor));
                body.emplace_back("before_pending",PendingActions(*start));
                body.emplace_back("after_pending",PendingActions(world_session));
            } else if (op=="cognition") {
                if (!author || !world_session.subsystems) return denied();
                u64 actor_id{};
                if (Member(query.value,"actor_id") &&
                    (!sub_detail::ReadU64Json(query.value,"actor_id",actor_id) || !actor_id || !state.HasEntity({actor_id})))
                    return invalid("请选择当前实例中的认知主体");
                body.emplace_back("cognition",world_session.DescribeCognition(state,actor_id));
            } else if (op=="transitions") {
                if (!author) return denied();
                std::string reason;
                if (!causal::Transitions(world_session,state,query.value,body,reason)) return invalid(reason);
            } else if (op=="causes" || op=="event" || op=="events" || op=="rehearsal") {
                if (!author) return denied();
                std::string reason;
                bool expired{};
                u64 next{};
                if (!causal::Browse(world_session,query.value,op,after,limit,body,next,reason,expired))
                    return expired?conflict(reason):invalid(reason);
                if (next) result.next_cursor=result.boundary.revision+"/"+std::to_string(next);
            } else if (op=="sample") {
                const auto program=world_session.LayerProgram();
                const auto* point=Member(query.value,"query");
                if (!program || !point) return invalid("需要指定连续场及坐标或瓦片");
                const auto visible=sight.Layers(world_session);
                Value sample;
                std::string error;
                const auto timeline=world_session.Timeline();
                const auto role=participant?participant->id:std::string{};
                const auto layer_id=Str(*point,"layer");
                const auto live_program=live.LayerProgram();
                if (!grouped && !locked_world) guard.unlock();
                if (!computation::SampleLayer(*program,layer_state?*layer_state:state,*point,author?nullptr:&visible,sample,error,cancelled,timeline.get()))
                    return cancelled && cancelled->load()?conflict("量测已取消"):invalid(error);
                if (!grouped && !locked_world) guard.lock();
                const auto current=worlds_.find(*key);
                if (current==worlds_.end() || !current->second.ActiveRuntime() ||
                    !CanAccessHostedWorld(actor,current->second,"world:query") ||
                    (author && !CanAccessHostedWorld(actor,current->second,"draft:edit"))) return denied();
                if (!author) {
                    const auto& scene=current->second;
                    const auto* observer=blueprint_play::ObserverRole(scene,actor);
                    if ((observer?observer->id:std::string{})!=role || scene.LayerProgram()!=live_program) return denied();
                    const auto boundary=scene.ActiveRuntime()->Snapshot();
                    const auto permission=blueprint_play::Perception(scene,boundary,observer).Layers(scene);
                    const auto layers=computation::Layers(*program,&permission);
                    const auto& list=std::get<Value::Array>(layers.data);
                    if (std::none_of(list.begin(),list.end(),[&](const auto& row){return Str(row,"id")==layer_id;})) return denied();
                }
                body.emplace_back("sample",std::move(sample));
            } else if (op=="rules" || op=="definition") {
                if (!author) return denied();
                if (op=="definition") {
                    Value content;
                    std::string error;
                    if (!authoring_source::ResolveWorld(world_session,wb_,package_loader_,content,error)) return invalid(error);
                    body.emplace_back("definition",std::move(content));
                } else {
                    Value::Array rules;
                    for (const auto& rule:world_session.rules) if (rule.rule_id!=AuthorMutationRule) rules.push_back(rule.ToValue());
                    if (world_session.native_extensions) world_session.native_extensions->Write(body);
                    body.emplace_back("rules",Value(std::move(rules)));
                    if (world_session.rule_bridge) world_session.rule_bridge->SaveSemantics(body);
                }
            } else if (op=="status" || op=="fields") {
                body.emplace_back("entity_count",MakeDecimalU64(state.entities.size()));
                body.emplace_back("stage",Value(selected?"historical":world_session.execution_suspended ? "suspended" : "active"));
                Value::Array fields;
                for (const auto& [id,field]:world_session.field_defs) {
                    if (!author && (field.visibility!="public" || !sight.Field(id)) && !std::any_of(state.entities.begin(),state.entities.end(),
                            [&](const auto& item){return item.second.fields.contains(id);})) continue;
                    fields.push_back(field.ToValue());
                }
                body.emplace_back("fields",Value(std::move(fields)));
                if (author && CanAccessHostedWorld(actor,live,"model_task:request"))
                    reading::DescribeModels(world_session,body);
                if (const auto program=world_session.LayerProgram()) {
                    const auto visible=sight.Layers(world_session);
                    body.emplace_back("layers",computation::Layers(*program,author ? nullptr : &visible));
                }
                if (author && world_session.ActiveRelease()) body.emplace_back("release",world_session.ActiveRelease()->ToValue());
                if (author && world_session.adopted_release && world_session.workbench_release_ref)
                    body.emplace_back("original_release",world_session.workbench_release_ref->ToValue());
            } else if (op!="pending") return invalid("查询支持 status、checkpoints、compare、pending、model、types、resolution、agents、entity、entities、neighbors、route、relations、aggregate、fields、rules、definition、events、event、causes、transitions、cognition 和 sample");
            if (result.next_cursor) {
                const auto slash=result.next_cursor->find('/');
                if (slash!=std::string::npos) *result.next_cursor=anchor+result.next_cursor->substr(slash);
            }
            result.answer={wb_.SchemaRefFor("TypedValue"),Value(std::move(body))};
            CommonToolResult reply;
            reply.data=CommonTypedValue{wb_.SchemaRefFor("WorldQueryResult"),result.ToValue()};
            return reply;
        };
        if (!grouped) return read_one(primary,root_op);
        const auto* raw=Member(primary.value,"items");
        const auto* items=raw?std::get_if<Value::Array>(&raw->data):nullptr;
        if (!items || items->empty() || items->size()>32 || Member(primary.value,"cursor") ||
            Member(primary.value,"limit") || Member(primary.value,"from_checkpoint"))
            return invalid("组合查询需要 1 至 32 项独立命名的查询，分页大小由各项指定");
        Value::Object answers;
        std::set<std::string> names;
        std::size_t used{};
        bool complete=true;
        for (const auto& entry:*items) {
            const auto id=Str(entry,"id");
            const auto* field=Member(entry,"query");
            const auto op=field?Str(*field,"op"):std::string{};
            if (!field || id.empty() || !ValidUtf8(id,96) || !names.emplace(id).second || op.empty() ||
                op=="group" || Member(*field,"advance") || Member(*field,"at_time") || Member(*field,"cursor") ||
                Member(*field,"checkpoint_id") || (Member(*field,"consistency") && Str(*field,"consistency")!="pinned"))
                return invalid("组合项需要不重复的 id 和 query，只能使用同一固定边界，不支持嵌套、续读或单项推进");
            CommonTypedValue term{primary.schema,*field};
            for (const auto* key_name:{"at_time","checkpoint_id"}) if (const auto* selector=Member(primary.value,key_name))
                std::get<Value::Object>(term.value.data).emplace_back(key_name,*selector);
            const auto reply=read_one(term,op);
            if (reply.error || !reply.data) return reply;
            const auto* answer=Member(reply.data->value,"answer");
            const auto* value=answer?Member(*answer,"value"):nullptr;
            if (!value) return conflict("无法读取组合项 "+id);
            Value::Object record{{"answer",*value},{"query",term.value}};
            if (const auto* cursor=Member(reply.data->value,"next_cursor");
                cursor && std::holds_alternative<std::string>(cursor->data) && !std::get<std::string>(cursor->data).empty()) {
                record.emplace_back("next_cursor",*cursor);
                complete=false;
            }
            std::string measured;
            if (SerializeCanonicalJson(Value(record),measured)!=JsonError::NONE || (used+=measured.size())>4u*1024u*1024u)
                return invalid("组合查询结果较大，请减少每项交付数量");
            answers.emplace_back(id,Value(std::move(record)));
            if (cancelled && cancelled->load()) return conflict("组合查询已取消");
            core::OperationProgress::Report("同一修订组合读取",answers.size(),items->size());
        }
        if (!CanAccessHostedWorld(actor,live,"world:query") ||
            (author && !CanAccessHostedWorld(actor,live,"draft:edit"))) return denied();
        CommonWorldQueryResult group;
        group.boundary={world.resource,FormatRevisionU64(state.revision)};
        group.semantics=state.profile==WorldRuntimeProfile::RELATIONS ? wb_.RelationsSemanticsRef() : wb_.ScalarSemanticsRef();
        group.world_time={wb_.SchemaRefFor("Identifier"),Value(std::to_string(state.time))};
        group.view=view;
        group.coverage={wb_.SchemaRefFor("Identifier"),Value(author?"author":"participant")};
        group.answer={wb_.SchemaRefFor("TypedValue"),Value(Value::Object{{"world_key",Value(*key)},
            {"world_time",group.world_time.value},{"revision",Value(group.boundary.revision)},
            {"complete",Value(complete)},{"consistency",Value("common")},{"items",Value(std::move(answers))}})};
        CommonToolResult combined;
        combined.data=CommonTypedValue{wb_.SchemaRefFor("WorldQueryResult"),group.ToValue()};
        return combined;
    }
    if (name=="worldloom_create_world") {
        if (!allowed("world:create") || wb_.Authorization().ProposalsOnly(actor)) return denied();
        if (!scope.world || !scope.instance || !scope.branch || scope.branch->id!="main" ||
            !ScopedWorldKey(config_.authority,*scope.world,scope) || scope.world->id.empty() ||
            SanitizeId(scope.world->id)!=scope.world->id) return invalid("新世界需要明确的世界、主分支和实例标识");
        CommonVersionRef release;
        CommonTypedValue initial;
        if (!common_detail::ReadStruct(*input,"release",release) || !common_detail::ReadStruct(*input,"initial",initial))
            return invalid("请选择发行版和初始时刻");
        const auto* settings=std::get_if<Value::Object>(&initial.value.data);
        if (!settings || settings->size()!=1 || Str(initial.value,"initial_time")!="0")
            return invalid("运行实例从已发布作品的开局时刻开始");
        return CreatePublishedWorld(actor,scope,release,envelope,cancelled);
    }
    CommonSnapshotRef snapshot;
    if (!common_detail::ReadStruct(*input,"draft",snapshot) || snapshot.resource.authority!=config_.authority ||
        snapshot.resource.kind!="world_draft") return invalid("请指定草稿和修订");
    if (!allowed(name=="worldloom_preview_world" ? "world:preview" : name=="worldloom_publish_world" ?
        "world:publish" : "draft:validate")) return denied();
    const auto draft=wb_.GetStoredDraftRevision(snapshot);
    if (!draft || Member(draft->content.value,"instance_edits")) return conflict("指定的作品修订不可用");
    const auto& body=draft->content.value;
    if (const auto* source=Member(body,"package_source")) {
        authoring_pipeline::PackageDraft package;
        std::string error;
        WorldPackageInstantiationResult scene;
        if (!package.Read(*draft,package_loader_,error) || !package.Prepare(package_loader_,WorldAddress{1,1},scene,error))
            return invalid(error);
        if (name=="worldloom_preview_world") {
            std::vector<CommonTypedValue> inputs;
            if (!common_detail::ReadArray(*input,"inputs",inputs) || inputs.size()>1000)
                return invalid("预览需要明确的行动输入列表");
            auto trial=std::make_unique<HostedWorldSession>();
            trial->world_id="preview-"+snapshot.resource.id;
            trial->world_key=trial->world_id+"@main";
            trial->package_params=package.params;
            if (!authoring::BindPreview(*trial,*package.definition,std::move(scene),error)) return invalid(error);
            Value::Array events;
            for (const auto& entry:inputs) events.push_back(entry.value);
            Value output;
            if (!authoring_pipeline::RunTrial(*trial,snapshot,events,SubmitSessionAction,output,error,cancelled))
                return Rejected(ServiceErrorCode::WL_RULE_REJECTED,error);
            return wb_.InvokeHostedPackagePreview(envelope,actor,now,*source,output);
        }
        return wb_.InvokeHostedPackageToolValue(name,envelope,actor,now,*source);
    }
    if (!draft->dependencies.empty() || !Member(body,"fields") || !Member(body,"rules")) return {};
    if (name=="worldloom_publish_world") return {};
    std::string error;
    const auto blueprint=authoring_pipeline::ReadBlueprint(snapshot.resource.id,body,draft->semantics==wb_.RelationsSemanticsRef(),error);
    if (!blueprint) return invalid(error);
    auto scene=std::make_unique<HostedWorldSession>();
    scene->world_id="preview-"+snapshot.resource.id;
    scene->world_key=scene->world_id+"@main";
    if (!PrepareBlueprintSessionLocked(*blueprint,*scene,&error)) return invalid(error);
    if (name=="worldloom_validate_world_draft")
        return wb_.InvokeHostedBlueprintValidation(envelope,actor,now,BlueprintArtifacts(body));
    std::vector<CommonTypedValue> typed;
    if (!common_detail::ReadArray(*input,"inputs",typed) || typed.size()>1000) return invalid("预览需要明确的行动输入列表");
    Value::Array events;
    for (const auto& entry:typed) events.push_back(entry.value);
    Value output;
    if (!authoring_pipeline::RunTrial(*scene,snapshot,events,SubmitSessionAction,output,error,cancelled))
        return Rejected(ServiceErrorCode::WL_RULE_REJECTED,error);
    return wb_.InvokeHostedBlueprintPreview(envelope,actor,now,output);
}

} // namespace worldloom::apps
