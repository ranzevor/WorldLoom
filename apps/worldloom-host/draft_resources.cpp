#include "studio_support.hpp"
#include "authoring_source.hpp"
#include "authoring_schema.hpp"
#include "../worldloom-runtime/indexed_pages.hpp"
#include "../worldloom-runtime/layer_work.hpp"
#include "../worldloom-runtime/typed_expression.hpp"

namespace worldloom::apps {
namespace {
using namespace core;
using namespace studio_detail;
using authoring_schema::Str;
using sub_detail::ReadU64Json;
ServiceResult Problem(int code,std::string message,std::string reason="invalid_resource") {
    return {code,{},std::move(message),std::move(reason)};
}
const Value::Array* Array(const Value& v,std::string_view name) {
    const auto* entry=Member(v,name);
    return entry?std::get_if<Value::Array>(&entry->data):nullptr;
}

bool Scalar(const Value& entry,std::string_view key,std::optional<i64>& result) {
    const auto* v=Member(entry,key);
    if (!v) return false;
    if (std::holds_alternative<std::monostate>(v->data)) {result.reset();return true;}
    const auto* number=std::get_if<Decimal>(&v->data);
    i64 value{};
    if (!number || !ParseJsonInteger(number->text,value) ||
        value< -computation::typed::exact || value>computation::typed::exact) return false;
    result=value;
    return true;
}

Value* Property(Value& proposal,const Value& query) {
    u64 entity{},field{};
    if (!ReadU64Json(query,"entity",entity) || !ReadU64Json(query,"field",field) || !entity || !field) return nullptr;
    auto* objects=const_cast<Value::Array*>(Array(proposal,"entities"));
    if (!objects || entity>objects->size()) return nullptr;
    auto* row=const_cast<Value::Array*>(Array((*objects)[entity-1],"values"));
    return row && field<=row->size()?&row->at(field-1):nullptr;
}
} // namespace

void WorldLoomHostApp::ReclaimDraftResources(std::stop_token stop) {
    std::mutex gate;
    std::condition_variable_any wake;
    std::unique_lock lock(gate);
    while (!stop.stop_requested()) {
        wake.wait_for(lock,stop,std::chrono::seconds(5),[]{return false;});
        if (stop.stop_requested()) break;
        const auto now=std::chrono::steady_clock::now();
        {
            std::unique_lock guard(sample_mutex_,std::try_to_lock);
            if (guard.owns_lock()) std::erase_if(sample_cache_,[&](const auto& entry){
                auto& clients=entry.second->consumers;
                std::erase_if(clients,[&](const auto& pair){return pair.second<=now;});
                return clients.empty();
            });
        }
        {
            std::unique_lock guard(patch_mutex_,std::try_to_lock);
            if (guard.owns_lock()) std::erase_if(staged_resources_,[&](const auto& entry){
                return entry.second.expires<=now;
            });
        }
    }
}

ServiceResult WorldLoomHostApp::SampleDraft(const CommonPrincipalRef& actor,const Value& request,std::string* binary,
                                            const std::atomic_bool* cancelled) {
    const auto id=Str(request,"draft_id"),rev=Str(request,"expected_revision");
    const auto* query=Member(request,"query");
    if (id.empty() || rev.empty() || !query || Member(request,"proposal") || Member(request,"at_step"))
        return Problem(400,"请指定已保存的作品、修订与读取范围");
    const auto input=Value(Value::Object{{"draft_id",Value(id)},{"expected_revision",Value(rev)}});
    const CommonScope scope{CommonResourceRef{config_.authority,"project","studio"}};
    const auto allowed=[&] {
        const auto now=CurrentIso8601Utc();
        for (const auto action:{"draft:read","draft:edit","world:preview"})
            if (!wb_.Authorization().HasActiveGrant(actor,action,scope,now)) return false;
        return true;
    };
    if (!allowed()) return Problem(403,"无法读取这份作品","forbidden");
    const auto* group=Member(*query,"workload");
    const auto consumer=actor.subject+"/"+(group?Str(*group,"group"):std::string{});
    if (!binary && computation::IsWorkControl(*query)) {
        Value reply;
        std::string issue;
        if (!computation::ControlWork(*query,actor.subject,"draft/"+id,reply,issue))
            return Problem(400,issue,"invalid_workload");
        const auto event=Str(*group,"op");
        if (event=="release" || event=="compact" || event=="renew") {
            std::lock_guard guard(sample_mutex_);
            for (auto it=sample_cache_.begin();it!=sample_cache_.end();) {
                if (it->first.first!=id) {++it;continue;}
                auto& leases=it->second->consumers;
                if (event=="renew") {
                    if (auto found=leases.find(consumer);found!=leases.end())
                        found->second=std::chrono::steady_clock::now()+std::chrono::seconds(60);
                } else leases.erase(consumer);
                if (leases.empty()) it=sample_cache_.erase(it);
                else ++it;
            }
        }
        return {200,std::move(reply),{},{}};
    }
    const auto head=wb_.CurrentDraft({config_.authority,"world_draft",id});
    if (!head || head->revision!=rev) return Problem(409,"作品修订已更改","revision_conflict");
    const auto key=std::pair{id,rev};
    std::shared_ptr<SampleSource> view;
    {
        std::lock_guard lock(sample_mutex_);
        const auto found=sample_cache_.find(key);
        if (found!=sample_cache_.end()) view=found->second;
        else {
            auto source=ResolveGameSource(actor,input);
            if (source.status!=200) return source;
            view=std::make_shared<SampleSource>();
            const auto opening=PreparePlaySession(source.body,view->world);
            if (opening.status!=200) return opening;
            if (!view->world.ActiveRuntime()) return Problem(409,"无法打开作品开局");
            view->state=view->world.ActiveRuntime()->Snapshot();
            while (sample_cache_.size()>=8) {
                const auto expired=std::min_element(sample_cache_.begin(),sample_cache_.end(),
                    [](const auto& a,const auto& b){return a.second->recent<b.second->recent;});
                sample_cache_.erase(expired);
            }
            sample_cache_.emplace(key,view);
        }
        view->recent=++sample_clock_;
        if (view->consumers.size()<256 || view->consumers.contains(consumer))
            view->consumers[consumer]=std::chrono::steady_clock::now()+std::chrono::seconds(group?60:10);
    }
    const auto program=view->world.LayerProgram();
    const auto timeline=view->world.Timeline();
    Value result;
    std::string reason;
    if (!program || !computation::ScheduledLayer(*program,view->state,*query,nullptr,result,reason,cancelled,
            timeline.get(),binary,actor.subject,"draft/"+id)) {
        if (reason=="workload_expired") return Problem(409,"读取会话已结束","workload_expired");
        return Problem(400,reason.empty()?"作品未提供连续场":reason,"invalid_layer");
    }
    if (!allowed()) return Problem(403,"作品读取权限已更改","forbidden");
    return {200,std::move(result),{},{}};
}

ServiceResult WorldLoomHostApp::PatchDraft(const CommonPrincipalRef& actor,const Value& request,
        Value& content,CommonToolResult* receipt,const std::atomic_bool* cancelled) {
    const auto id=Str(request,"draft_id"),rev=Str(request,"expected_revision"),token=Str(request,"request_id");
    const auto* query=Member(request,"query");
    if (!query || id.empty() || rev.empty() || token.empty()) return Problem(400,"请指定作品修订、请求号与改动");
    const bool staging=Str(request,"op")=="stage_pages";
    if (token.size()>120 || Member(*query,"base") || (staging && Member(*query,"properties")))
        return Problem(400,"分批编辑须使用同一请求号和上批返回的 stage，属性只能在最后一批提交");
    u64 object{},property{};
    if (!ReadU64Json(*query,"entity",object) || !ReadU64Json(*query,"field",property) || !object || !property)
        return Problem(400,"请指定编辑的对象和属性");
    const auto timestamp=CurrentIso8601Utc();
    const CommonScope scope{CommonResourceRef{config_.authority,"project","studio"}};
    for (const auto action:{"draft:edit","draft:read","world:preview"})
        if (!wb_.Authorization().HasActiveGrant(actor,action,scope,timestamp))
            return Problem(403,"当前身份不能编辑作品","forbidden");
    std::string wire;
    if (SerializeCanonicalJson(request,wire,nullptr,HostJsonLimits())!=JsonError::NONE)
        return Problem(400,"无法固定编辑请求");
    const Value identity(Value::Object{{"page_edit",Value(Sha256::HashPrefixedHex(wire))}});
    std::unique_lock serial(patch_mutex_);
    if (!staging) {
        CommonRequestContext ctx;
        ctx.scope=scope;
        ctx.service_profile=wb_.ScalarProfileRef();
        ctx.purpose="worldloom_host_studio";
        ctx.business_key="compose-"+Sha256::HashPrefixedHex(token).substr(7);
        const CommonResourceRef target{config_.authority,"world_draft",id};
        const auto replay=wb_.Operations().SubmitOrReplayMutation(
            "worldloom_edit_world_draft",actor,ctx,identity,wb_.Authorization(),"draft:edit",
            {target},CurrentIso8601Utc(),true);
        if (replay.error) {
            if (replay.error->code==ServiceErrorCode::WL_AUTH_DENIED) return Problem(403,"无权读取保存结果","forbidden");
            if (replay.error->code==ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT)
                return Problem(409,"保存编号对应不同的原始编辑","save_conflict");
            return Problem(409,replay.error->reason,"revision_conflict");
        }
        if (replay.operation) {
            CommonDraftEditResult prior;
            if (!replay.data || !CommonDraftEditResult::FromValue(replay.data->value,prior) ||
                prior.draft.draft.resource!=target)
                return Problem(409,"编辑操作尚未返回最终修订","save_pending");
            if (receipt) *receipt=replay;
            content=prior.draft.content.value;
            return {200,Value(Value::Object{{"ok",Value(true)},{"draft",prior.draft.ToValue()},
                {"replayed",Value(true)},{"merged",Value(true)}}),{},{}};
        }
    }
    const auto stamp=std::chrono::steady_clock::now();
    std::erase_if(staged_resources_,[&](const auto& row){return row.second.expires<=stamp;});
    Value binding_data(Value::Array{actor.ToValue(),Value(id),Value(rev),Value(token),
                                 Value(std::to_string(object)),Value(std::to_string(property))});
    std::string binding;
    if (SerializeCanonicalJson(binding_data,binding)!=JsonError::NONE)
        return Problem(400,"无效的分批编辑范围");
    binding=Sha256::HashPrefixedHex(binding);
    const auto stage=Str(*query,"stage");
    std::string staged;
    if (Member(*query,"stage")) {
        const auto it=staged_resources_.find(stage);
        if (it==staged_resources_.end() || it->second.binding!=binding)
            return Problem(409,"暂存编辑已过期或不属于本次操作，请从第一批重新提交","stage_expired");
        staged=it->second.root;
    }
    const auto head=wb_.CurrentDraft({config_.authority,"world_draft",id});
    if (!head) return Problem(404,"找不到这份作品","missing_draft");
    auto source=ResolveGameSource(actor,Value(Value::Object{{"draft_id",Value(id)},{"expected_revision",Value(head->revision)}}));
    if (source.status!=200) return source;
    std::string issue;
    Value proposal;
    if (!authoring_source::ToProposal(source.body,proposal,issue) || Str(proposal,"kind")!="blueprint")
        return Problem(409,issue.empty()?"当前作品没有可写入的属性表":issue);
    auto* field=Property(proposal,*query);
    const auto* root=field?std::get_if<std::string>(&field->data):nullptr;
    const auto* rows=Array(*query,"entries");
    if (!root || !root->starts_with(sdk::emptyIndex) || !rows) return Problem(400,"需要指定分页资源属性及增量条目");
    const bool divergent=head->revision!=rev;
    auto common=*root;
    if (divergent) {
        const auto previous=wb_.GetStoredDraftRevision({head->resource,rev});
        Value original;
        if (!previous || !authoring_source::ToProposal(previous->content.value,original,issue))
            return Problem(409,"无法读取共同编辑的基准修订","revision_conflict");
        auto* base=Property(original,*query);
        const auto* value=base?std::get_if<std::string>(&base->data):nullptr;
        if (!value || !value->starts_with(sdk::emptyIndex)) return Problem(409,"资源属性已变更","revision_conflict");
        common=*value;
        *base=*field;
        if (original!=proposal) return Problem(409,"作品定义已有其他改动，请重新打开","revision_conflict");
    }
    std::vector<sdk::PageDelta> edits;
    edits.reserve(rows->size());
    for (const auto& row:*rows) {
        u64 page{},slot{};
        sdk::PageDelta op;
        if (!ReadU64Json(row,"page",page) || page>UINT32_MAX || !ReadU64Json(row,"slot",slot) || slot>UINT32_MAX ||
            !Scalar(row,"before",op.expected) || !Scalar(row,"value",op.value)) return Problem(400,"条目需要页号、槽位、原值和新值");
        op.page=static_cast<u32>(page);
        op.slot=static_cast<u32>(slot);
        op.compare=true;
        edits.push_back(op);
    }
    if (const auto* changes=Array(*query,"properties")) {
        for (const auto& change:*changes) {
            auto* cell=Property(proposal,change);
            const auto* old=Member(change,"before");
            const auto* value=Member(change,"value");
            if (!cell || cell==field || !old || !value || *old!=*cell)
                return Problem(409,"属性已有其他改动，请合并后保存","revision_conflict");
            *cell=*value;
        }
    }
    if (cancelled && cancelled->load()) return Problem(409,"提交已取消","cancelled");
    std::string next;
    if (!pages::Apply(staged.empty()?common:staged,edits,next,issue)) return Problem(409,issue,"resource_conflict");
    if (staging) {
        if (edits.empty()) return Problem(400,"暂存批次不能为空");
        const auto ticket=Sha256::HashPrefixedHex(binding+wire);
        if (ticket!=stage) staged_resources_.erase(stage);
        if (staged_resources_.size()>=4096 && !staged_resources_.contains(ticket))
            return Problem(429,"同时编辑的事务过多","stage_capacity");
        staged_resources_.insert_or_assign(ticket,StagedResource{binding,std::move(next),
            std::chrono::steady_clock::now()+std::chrono::minutes(15)});
        return {200,Value(Value::Object{{"ok",Value(true)},{"stage",Value(ticket)}}),{},{}};
    }

    if (divergent) {
        std::string joined;
        if (!pages::Merge(common,next,*root,joined,issue)) return Problem(409,issue,"resource_conflict");
        next=std::move(joined);
    }
    *field=Value(std::move(next));
    // The common ancestor identifies the edits. The head used by the
    // three-way merge is the only valid compare-and-swap target.
    Value::Object define{{"op",Value("define")},{"draft_id",Value(id)},{"expected_revision",Value(head->revision)},
        {"request_id",Value(token)},{"proposal",std::move(proposal)}};
    if (const auto* intent=Member(source.body,"intent")) define.emplace_back("intent",*intent);
    auto saved=Compose(actor,Value(std::move(define)),content,receipt,cancelled,&identity);
    if (saved.status==200) staged_resources_.erase(stage);
    if (saved.status==200 && divergent)
        std::get<Value::Object>(saved.body.data).emplace_back("merged",Value(true));
    return saved;
}
} // namespace worldloom::apps
