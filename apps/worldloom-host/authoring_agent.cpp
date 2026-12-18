#include "authoring_advice.hpp"
#include "joint_evaluation.hpp"
#include "trial_measurements.hpp"
#include "graphic_library.hpp"
#include "definition_delta.hpp"
#include "authoring_plan.hpp"
#include "design_search.hpp"
#include "simulation_budget.hpp"
#include "authoring_schema.hpp"
#include "authoring_source.hpp"
#include "authoring_trial.hpp"
#include "studio_support.hpp"

#include <algorithm>
#include <tuple>
#include <vector>
#include <worldloom/package/adoption_proposal.hpp>
#include <mutex>
#include <set>
#include <utility>

namespace worldloom::apps {
namespace {

using namespace core;
using namespace authoring_schema;
using Object=Value::Object;
using Array=Value::Array;

ServiceResult Failure(int status,std::string message,std::string code) {
    return {status,{},std::move(message),std::move(code)};
}

ServiceResult Accepted(Object data) {
    data.emplace_back("ok",Value(true));
    return {200,Value(std::move(data)),{},{}};
}

using RequestKey=std::pair<std::string,std::string>;
using Requests=std::map<RequestKey,std::shared_ptr<std::atomic_bool>>;

struct RunningRequest {
    std::mutex& mutex;
    Requests& requests;
    RequestKey key;
    std::shared_ptr<std::atomic_bool> cancelled;
    bool active{false};

    bool Reserve() {
        if (key.second.empty()) return true;
        std::lock_guard lock(mutex);
        active=requests.emplace(key,cancelled).second;
        return active;
    }

    bool Finish() {
        if (active) {
            std::lock_guard lock(mutex);
            requests.erase(key);
            active=false;
        }
        return !cancelled->load();
    }

    ~RunningRequest() { (void)Finish(); }
};

bool Sequences(const Value& data) {
    const auto* raw=Member(data,"rehearsals");
    if (!raw) return true;
    const auto* items=std::get_if<Array>(&raw->data);
    if (!items || items->empty() || items->size()>16) return false;
    std::set<std::string> titles;
    std::size_t total{};
    for (const auto& item:*items) {
        const auto name=Str(item,"title");
        const auto* inputs=Member(item,"trial_inputs");
        const auto* commands=inputs?std::get_if<Array>(&inputs->data):nullptr;
        if (Empty(name) || !ValidUtf8(name,256) || !titles.insert(name).second ||
            !commands || commands->empty() || commands->size()>1000-total) return false;
        total+=commands->size();
        for (const auto& command:*commands)
            if (!std::holds_alternative<Object>(command.data)) return false;
        for (const auto& [key,value]:std::get<Object>(item.data)) {
            if (key=="title" || key=="trial_inputs") continue;
            if (key=="role_id" && !Str(item,key).empty()) continue;
            if ((key=="view" || key=="query") && std::holds_alternative<Object>(value.data)) continue;
            return false;
        }
    }
    const auto bytes=Json(*raw);
    return !bytes.empty() && bytes.size()<=1024*1024;
}

Value ChosenSource(const Value& request) {
    Object source;
    for (const auto* key:{"world_key","draft_id","expected_revision"})
        if (const auto* value=Member(request,key)) source.emplace_back(key,*value);
    return Value(std::move(source));
}

bool UsesWorld(const Value& source) {
    return !Str(source,"world_key").empty();
}

ServiceResult Aborted() {
    return Failure(409,"已停止创作请求","cancelled");
}

ServiceResult TaskFailure(const CommonToolResult& outcome) {
    if (!outcome.error) return Failure(500,"无法读取任务状态","task_failed");
    return Failure(outcome.error->code==ServiceErrorCode::WL_AUTH_DENIED ? 403 : 409,outcome.error->reason,"task_failed");
}

} // namespace

std::optional<core::Value> WorldLoomHostApp::OfferDelivery(const CommonPrincipalRef& actor,
        const Value& origin,std::string_view ticket,std::string_view plan) {
    if (!UsesWorld(origin)) return {};
    std::lock_guard lock(worlds_mutex_);
    const auto found=worlds_.find(Str(origin,"world_key"));
    if (found==worlds_.end() || !CanAccessHostedWorld(actor,found->second,"world:query") ||
        !CanAccessHostedWorld(actor,found->second,"world:preview")) return {};
    const auto& scene=found->second;
    const CommonResourceRef draft{config_.authority,"world_draft","instance-edits-"+
        std::to_string(scene.numeric_world_id)+"-"+std::to_string(scene.numeric_branch_id)};
    auto location=wb_.InstanceDelivery(draft,ticket);
    if (!location || Str(*location,"plan_id")!=plan) return {};
    return location;
}

ServiceResult WorldLoomHostApp::AuthoringAgent(const CommonPrincipalRef& actor,const Value& submitted,
                                                std::shared_ptr<std::atomic_bool> cancellation) {
    auto request=submitted;
    const auto op=Str(request,"op");
    const auto id=Str(request,"request_id");
    const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
    const auto allowed=[&](std::string_view action){
        return wb_.Authorization().HasActiveGrant(actor,action,project,CurrentIso8601Utc());
    };
    if (Member(request,"monitor") && op!="watch" && op!="plan" && op!="offer" && op!="stage" &&
        op!="brief" && op!="revise_brief")
        return Failure(400,"观察条件只能用于规划、提议、试运行或需求","invalid_monitor");
    if (op=="cancel") {
        std::lock_guard lock(planning_mutex_);
        const auto it=planning_requests_.find({actor.subject,id});
        if (it==planning_requests_.end()) return Failure(404,"请求已结束或不存在","request_not_found");
        it->second->store(true);
        return Accepted({{"request_id",Value(id)},{"cancelled",Value(true)}});
    }
    const auto offer_scope=[&](const Value& source) {
        auto scope=project;
        const auto key=Str(source,"world_key");
        const auto split=key.rfind('@');
        if (!key.empty() && split!=key.npos) {
            scope.world=CommonResourceRef{config_.authority,"world",key.substr(0,split)};
            scope.instance=CommonResourceRef{config_.authority,"instance",key};
            scope.branch=CommonResourceRef{config_.authority,"branch",key.substr(split+1)};
        }
        return scope;
    };
    const auto in_source=[&](const Value& origin,std::string_view action) {
        const auto area=offer_scope(origin);
        if (UsesWorld(origin) && !area.instance) return false;
        return wb_.Authorization().HasActiveGrant(actor,action,area,CurrentIso8601Utc());
    };
    const auto reviewable=[&](const Value& origin) {
        return !wb_.Authorization().ProposalsOnly(actor) && in_source(origin,"draft:read") && in_source(origin,"world:publish");
    };
    const auto can_plan=[&](const Value& origin) {
        return in_source(origin,"draft:edit") && in_source(origin,"world:preview") &&
            (!UsesWorld(origin) || in_source(origin,"world:query"));
    };
    const auto task_tool=[&](const CommonScope& scope,std::string_view name,Object input,const std::optional<std::string>& key){
        return ext_wb_.InvokeToolValue(name,
            studio_detail::MakeToolArgs(scope,wb_.ScalarProfileRef(),key,Value(std::move(input))),actor,CurrentIso8601Utc(),
            {},package::TaskCall::AuthoringOffer);
    };
    const auto notify_source=[&](std::string_view topic,const Value& source) {
        Object fields;
        if (const auto* key=Member(source,"world_key")) fields.emplace_back("world_key",*key);
        EmitStudioEvent(topic,Value(std::move(fields)));
    };
    const auto readable=[&](const AuthoringOffer& item){
        if (!can_plan(item.source) || !in_source(item.source,"task:manage") || !in_source(item.source,"operation:read")) return false;
        if (!(item.provider==actor) && (!reviewable(item.source) || (Member(item.summary,"brief_owner") &&
            Str(item.summary,"brief_owner")!=actor.subject))) return false;
        if (!UsesWorld(item.source)) return !Member(item.source,"draft_id") || allowed("draft:read");
        std::lock_guard lock(worlds_mutex_);
        const auto found=worlds_.find(Str(item.source,"world_key"));
        return found!=worlds_.end() && CanAccessHostedWorld(actor,found->second,"world:query") &&
               CanAccessHostedWorld(actor,found->second,"draft:edit") &&
               CanAccessHostedWorld(actor,found->second,"world:preview");
    };
    const auto offer_business=[&]{
        return "offer-"+Sha256::HashPrefixedHex(Json(Value(Array{actor.ToValue(),Value(id)}))).substr(7);
    };
    const auto may_read=[&](const package::PlatformTaskRecord& entry) {
        const auto* origin=Member(entry.offer,"source");
        if (!origin || !entry.scope || !wb_.Authorization().HasActiveGrant(actor,"task:manage",*entry.scope,CurrentIso8601Utc()))
            return false;
        return readable(AuthoringOffer{entry.creator,entry.offer,Value{},*origin});
    };
    const auto describe_receipt=[&](const package::PlatformTaskRecord& task,bool replayed) -> ServiceResult {
        if (!may_read(task)) return Failure(404,"找不到对应的创作提议","offer_not_found");
        const auto state=Str(task.offer,"decision");
        auto receipt=task.offer;
        if (const auto* origin=Member(task.offer,"source"))
            if (auto where=OfferDelivery(actor,*origin,Str(task.offer,"offer_id"),task.plan_id))
                std::get<Object>(receipt.data).emplace_back("delivery",std::move(*where));
        return Accepted({{"receipt",std::move(receipt)},{"task_id",Value(task.task_ref.id)},{"plan_id",Value(task.plan_id)},
            {"offer_id",Value(Str(task.offer,"offer_id"))},{"decision",Value(state)},{"closed",Value(state!="pending")},
            {"replayed",Value(replayed)}});
    };
    if (op=="offer_receipt") {
        const auto ticket=Str(request,"offer_id");
        if (ticket.empty()==id.empty() || (!id.empty() && (Empty(id) || !ValidUtf8(id,120))))
            return Failure(400,"请单独提供原提议的 offer_id，或本人提交时的 request_id","invalid_request");
        const auto task=ticket.empty()?ext_wb_.FindTaskForRequest(actor,offer_business()):ext_wb_.FindOfferTask(ticket);
        if (!task || !Member(task->offer,"offer_id")) return Failure(404,"找不到提议回执","offer_not_found");
        return describe_receipt(*task,false);
    }
    if (op=="offer" && !Empty(id) && ValidUtf8(id,120)) {
        if (const auto previous=ext_wb_.FindTaskForRequest(actor,offer_business())) {
            const auto original=Json(submitted);
            if (original.empty() || previous->request_identity!=Sha256::HashPrefixedHex(original))
                return Failure(409,"相同请求编号已被其他创作内容使用","request_conflict");
            if (!may_read(*previous)) return Failure(404,"找不到提议回执","offer_not_found");
            if (Str(previous->offer,"decision")!="pending") {
                return Accepted({{"offer",previous->offer},{"receipt",previous->offer},{"closed",Value(true)},
                    {"offer_id",Value(Str(previous->offer,"offer_id"))},{"task_id",Value(previous->task_ref.id)},
                    {"plan_id",Value(previous->plan_id)},{"replayed",Value(true)},{"charged_steps",sub_detail::DecU64(0)}});
            }
            AuthoringOffer stored;
            {
                std::lock_guard lock(planning_mutex_);
                const auto found=authoring_offers_.find(Str(previous->offer,"offer_id"));
                if (found==authoring_offers_.end()) return Failure(409,"提议正在保存，请稍后读取回执","offer_busy");
                stored=found->second;
            }
            return Accepted({{"offer",stored.summary},{"receipt",previous->offer},{"proposal",stored.definition},
                {"source",stored.source},{"rehearsals",stored.rehearsals},{"plan_id",Value(previous->plan_id)},
                {"base_id",Value(Str(stored.summary,"base_id"))},{"replayed",Value(true)},{"charged_steps",sub_detail::DecU64(0)}});
        }
    }
    const auto eligible=[&](const CommonPrincipalRef& subject,const Value& source) {
        const auto now=CurrentIso8601Utc();
        if (subject.authority!=config_.authority || subject.subject.empty() || subject.subject.starts_with("player:")) return false;
        const auto area=offer_scope(source);
        for (const auto* action:{"task:manage","draft:edit","world:preview","draft:read","operation:read"})
            if (!wb_.Authorization().HasActiveGrant(subject,action,area,now)) return false;
        if (!UsesWorld(source)) return true;
        std::lock_guard guard(worlds_mutex_);
        const auto it=worlds_.find(Str(source,"world_key"));
        return it!=worlds_.end() && it->second.ActiveRuntime() && CanAccessHostedWorld(subject,it->second,"world:query") &&
            CanAccessHostedWorld(subject,it->second,"draft:edit") && CanAccessHostedWorld(subject,it->second,"world:preview");
    };
    const auto visible_brief=[&](const Value& entry) {
        const auto* source=Member(entry,"source");
        return source && (Str(entry,"owner")==actor.subject || Str(entry,"assignee")==actor.subject) && eligible(actor,*source);
    };
    const auto delegates=[&](const Value& origin) {
        Array rows;
        if (!reviewable(origin) || !in_source(origin,"task:manage") || !eligible(actor,origin)) return rows;
        const auto principals=wb_.Authorization().AuthorizedSubjects("task:manage",offer_scope(origin),CurrentIso8601Utc());
        for (const auto& person:principals) if (person!=actor && eligible(person,origin)) rows.emplace_back(person.subject);
        return rows;
    };
    if (op=="briefs") {
        const auto origin=ChosenSource(request);
        const auto target=Str(origin,"world_key"),draft=Str(origin,"draft_id");
        const auto after=Str(request,"cursor");
        u64 limit=64;
        if (Member(request,"limit") && (!sub_detail::ReadU64Json(request,"limit",limit) || !limit || limit>128))
            return Failure(400,"每页可以读取 1 至 128 项委托","invalid_request");
        std::vector<Value> records;
        {
            std::lock_guard guard(planning_mutex_);
            for (auto it=authoring_briefs_.upper_bound(after);it!=authoring_briefs_.end();++it) {
                const auto& item=it->second;
                if (Str(item,"owner")!=actor.subject && Str(item,"assignee")!=actor.subject) continue;
                const auto& source=*Member(item,"source");
                if ((!target.empty() && target!=Str(source,"world_key")) || (!draft.empty() && draft!=Str(source,"draft_id"))) continue;
                Object row;
                for (const auto* field:{"brief_id","title","status","revision","source","base_id","owner","assignee","personal","updated_at","offer_id"})
                    if (const auto* value=Member(item,field)) row.emplace_back(field,*value);
                row.emplace_back("owned",Value(actor.subject==Str(item,"owner")));
                records.emplace_back(std::move(row));
            }
        }
        Array rows;
        std::string next;
        for (auto& row:records) if (visible_brief(row)) {
            if (rows.size()>=limit) {next=Str(rows.back(),"brief_id");break;}
            rows.push_back(std::move(row));
        }
        Object page{{"briefs",Value(std::move(rows))},{"assignees",Value(delegates(origin))},
            {"can_create",Value(reviewable(origin) && eligible(actor,origin))}};
        if (!next.empty()) page.emplace_back("next_cursor",Value(next));
        return Accepted(std::move(page));
    }
    const auto brief_id=Str(request,"brief_id");
    Value brief;
    if (!brief_id.empty()) {
        {
            std::lock_guard guard(planning_mutex_);
            const auto selected=authoring_briefs_.find(brief_id);
            if (selected!=authoring_briefs_.end()) brief=selected->second;
        }
        if (!visible_brief(brief)) return Failure(404,"当前没有可读取的这项创作需求","brief_not_found");
        if (op=="read_brief") return Accepted({{"brief",brief},{"owned",Value(actor.subject==Str(brief,"owner"))}});
    }
    if (!Sequences(request))
        return Failure(400,"行动序列需要不重复的标题和非空的 trial_inputs。每份需求可附 16 组、合计 1000 项，内容不超过 1 MiB","invalid_sequence");
    const auto requirement=[](std::string_view field) {
        for (const auto* key:{"seed","proposal","edits","type_bindings","goals","transitions","pairings","model_specs","constraints",
                              "semantic_specs","tune","monitor","variants","variant","compare_models","graphics","graphs","steps","measure","rehearsals"})
            if (field==key) return true;
        return false;
    };
    if ((Member(request,"personal") || Member(request,"clear_requirements")) && op!="brief" && op!="revise_brief")
        return Failure(400,"个人需求和结构化目标应在建立或修改需求时指定","invalid_request");
    if (Member(request,"use_requirements") && (brief_id.empty() ||
        (op!="plan" && op!="watch" && op!="commission" && op!="stage" && op!="offer")))
        return Failure(400,"请指定要用于规划的需求与修订","invalid_request");
    if (op=="brief" || op=="comment" || op=="revise_brief" || op=="close_brief") {
        const bool create=op=="brief",revise=op=="revise_brief",close=op=="close_brief";
        if (Empty(id) || !ValidUtf8(id,120) || (create!=brief_id.empty()))
            return Failure(400,"请提供本次请求的唯一标识。修改已有需求还要提供 brief_id","invalid_request");
        if ((create || revise || close) && ((!close && !reviewable(ChosenSource(request))) ||
            (!create && (Str(brief,"owner")!=actor.subject || !reviewable(*Member(brief,"source"))))))
            return Failure(403,"只有发起作者可以建立、调整或关闭需求","forbidden");
        const auto intent=Str(request,"intent");
        const auto title=Str(request,"title");
        if (!close && (Empty(intent) || !ValidUtf8(intent,16384))) return Failure(400,"请填写需求或回复内容","invalid_message");
        if (create && (Empty(title) || !ValidUtf8(title,128))) return Failure(400,"请填写创作需求标题","invalid_message");
        std::string key,identity;
        if (CanonicalJsonSha256Hex(Value(Array{actor.ToValue(),Value(id)}),key)!=JsonError::NONE ||
            CanonicalJsonSha256Hex(request,identity)!=JsonError::NONE)
            return Failure(400,"无法固定这次委托的内容","invalid_request");
        const auto ticket=create?key.substr(key.find(':')+1):brief_id;
        auto origin=ChosenSource(request);
        std::string base,caption;
        Array selected;
        bool personal=false,clear_requirements=false;
        (void)common_detail::ReadBool(brief,"personal",personal);
        if (Member(request,"assignee")) personal=false;
        if ((Member(request,"personal") && !common_detail::ReadBool(request,"personal",personal)) ||
            (Member(request,"clear_requirements") && !common_detail::ReadBool(request,"clear_requirements",clear_requirements)) ||
            (personal && Member(request,"assignee"))) return Failure(400,"请选择个人创作或一名受托人","invalid_request");
        const auto person=personal?actor.subject:Member(request,"assignee")?Str(request,"assignee"):Str(brief,"assignee");
        Object requirements;
        if (create || revise) for (const auto& [field,value]:std::get<Object>(request.data))
            if (requirement(field)) requirements.emplace_back(field,value);
        if (clear_requirements && !requirements.empty()) return Failure(400,"请单独清空或替换目标","invalid_request");
        if (create || revise) {
            const bool world=UsesWorld(origin);
            const auto draft=Str(origin,"draft_id");
            if ((world && !draft.empty()) || (draft.empty()!=Str(origin,"expected_revision").empty()) ||
                (Member(request,"proposal") && Member(request,"seed")) ||
                ((world || !draft.empty()) && (Member(request,"proposal") || Member(request,"seed"))))
                return Failure(400,"请选择现有世界、带修订号的作品或独立新作品","invalid_source");
            if (!eligible(actor,origin) || (!personal && (actor.subject==person || !eligible({actor.authority,person},origin))))
                return Failure(403,"请使用有权阅读、编辑和预览该作品的身份","forbidden");
            if (requirements.empty() && !clear_requirements && Member(brief,"requirements")) {
                const auto& retained=*Member(brief,"requirements");
                if ((world || !draft.empty()) && (Member(retained,"proposal") || Member(retained,"seed")))
                    return Failure(400,"请先替换或移除新作品的结构化目标","invalid_source");
            }
            if (world || !draft.empty()) {
                Value trial,definition;
                auto loaded=EditableSource(actor,origin,trial,Member(request,"selection"));
                if (loaded.status!=200) return loaded;
                std::string problem;
                if (!authoring_source::ToProposal(loaded.body,definition,problem))
                    return Failure(409,problem,"non_editable_source");
                base=authoring::DefinitionId(definition);
                caption=Str(definition,"title");
                if (base.empty() || (Member(request,"base_id") && Str(request,"base_id")!=base))
                    return Failure(409,"作品开局已改变，请重新选择","source_changed");
                if (world) {
                    auto& fields=std::get<Object>(origin.data);
                    fields.emplace_back("trial_revision",Value(Str(trial,"revision")));
                    fields.emplace_back("trial_draft_id",Value(Str(trial,"draft_id")));
                }
                if (const auto* selection=Member(request,"selection")) {
                    const auto* ids=std::get_if<Array>(&selection->data);
                    const bool package_member=world && Str(definition,"kind")=="package";
                    const auto* entities=Member(definition,"entities");
                    const auto* list=entities?std::get_if<Array>(&entities->data):nullptr;
                    const auto* raw_observed=Member(trial,"observed");
                    const auto* observed=raw_observed?std::get_if<Array>(&raw_observed->data):nullptr;
                    if (!ids || (!list && !observed) || ids->size()>128) return Failure(400,"请在开局中选取至多 128 个对象","invalid_selection");
                    std::set<u64> seen;
                    for (const auto& item:*ids) {
                        const Value object(Object{{"id",item}});
                        u64 n{};
                        if (!sub_detail::ReadU64Json(object,"id",n) || !n || !seen.insert(n).second)
                            return Failure(400,"选区含有重复对象或不属于开局的对象","invalid_selection");
                        const auto subject=authoring_schema::OpeningSubject::Find(definition,item);
                        const Value* target=nullptr;
                        if (!world && subject.entry) target=subject.entry;
                        else if (package_member || !list || n>list->size()) {
                            if (observed) for (const auto& entry:*observed) {
                                u64 candidate{};
                                if (sub_detail::ReadU64Json(entry,"id",candidate) && n==candidate) {target=&entry;break;}
                            }
                            if (!target) return Failure(400,"当前世界的可见对象中没有这项选择","invalid_selection");
                        } else target=&(*list)[static_cast<std::size_t>(n-1)];
                        Object focus{{"entity_id",Value(std::to_string(n))},{"name",Value(Str(*target,"name"))}};
                        for (const auto* attr:{"role","category","observed","generated","origin","pool","birth_id","boundary","runtime_revision","world_time"}) if (const auto* value=Member(*target,attr)) focus.emplace_back(attr,*value);
                        if (subject.batch) {
                            if (!Member(*target,"category")) focus.emplace_back("category",Value(subject.Category()));
                            focus.emplace_back("opening",Value(Str(*subject.batch,"opening")));
                            if (const auto* index=Member(*subject.entry,"index")) focus.emplace_back("index",*index);
                        }
                        selected.emplace_back(std::move(focus));
                    }
                }
            } else if (Member(request,"selection")) return Failure(400,"新作品尚无可选对象","invalid_selection");
        }
        const auto now=CurrentIso8601Utc();
        {
            std::lock_guard guard(planning_mutex_);
            const auto found=authoring_briefs_.find(ticket);
            if (found!=authoring_briefs_.end() && ((create && Str(found->second,"initial_identity")==identity) ||
                (Str(found->second,"last_key")==key && Str(found->second,"last_identity")==identity)))
                return Accepted({{"brief",found->second},{"replayed",Value(true)}});
            if (planning_briefs_.contains(ticket)) return Failure(409,"这项需求正在组装提议","brief_active");
            u64 revision{};
            if (create) {
                if (found!=authoring_briefs_.end()) return Failure(409,"相同编号已用于另一项需求","request_conflict");
                brief=Value(Object{{"brief_id",Value(ticket)},{"owner",Value(actor.subject)},
                    {"initial_identity",Value(identity)},{"messages",Value(Array{})},{"created_at",Value(now)}});
            } else {
                if (found==authoring_briefs_.end() || found->second!=brief ||
                    !sub_detail::ReadU64Json(brief,"revision",revision) ||
                    Str(brief,"revision")!=Str(request,"expected_brief_revision"))
                    return Failure(409,"对话已经更新，请先读取新的回复","revision_conflict");
                if (!Str(brief,"offer_id").empty())
                    return Failure(409,"请先接手、退回或撤回正在审阅的提议","offer_pending");
                if (Str(brief,"last_key")==key) return Failure(409,"相同编号已用于另一条消息","request_conflict");
            }
            if (close) authoring_briefs_.erase(found);
            else {
                auto& fields=std::get<Object>(brief.data);
                if (create || revise) {
                    if (!title.empty()) {
                        if (!ValidUtf8(title,128)) return Failure(400,"标题过长","invalid_message");
                        studio_detail::UpsertField(fields,"title",Value(title));
                    }
                    studio_detail::UpsertField(fields,"assignee",Value(person));
                    studio_detail::UpsertField(fields,"personal",Value(personal));
                    if (!requirements.empty()) studio_detail::UpsertField(fields,"requirements",Value(std::move(requirements)));
                    else if (clear_requirements) std::erase_if(fields,[](const auto& field){return field.first=="requirements";});
                    studio_detail::UpsertField(fields,"source",std::move(origin));
                    studio_detail::UpsertField(fields,"source_title",Value(caption));
                    studio_detail::UpsertField(fields,"selection",Value(std::move(selected)));
                    studio_detail::UpsertField(fields,"base_id",Value(base));
                    studio_detail::UpsertField(fields,"intent",Value(intent));
                }
                auto messages=std::get<Array>(Member(brief,"messages")->data);
                if (messages.size()>=256) return Failure(409,"这项需求已达到 256 条对话记录，请另建需求","dialogue_full");
                messages.emplace_back(Object{{"sender",Value(actor.subject)},{"text",Value(intent)},{"at",Value(now)},
                    {"kind",Value(op)},{"revision",Value(FormatRevisionU64(revision+1))}});
                studio_detail::UpsertField(fields,"messages",Value(std::move(messages)));
                studio_detail::UpsertField(fields,"status",Value(personal?"personal":actor.subject==Str(brief,"owner")?"assigned":"awaiting_author"));
                studio_detail::UpsertField(fields,"revision",Value(FormatRevisionU64(revision+1)));
                studio_detail::UpsertField(fields,"updated_at",Value(now));
                studio_detail::UpsertField(fields,"last_key",Value(key));
                studio_detail::UpsertField(fields,"last_identity",Value(identity));
                authoring_briefs_.insert_or_assign(ticket,brief);
            }
        }
        std::string problem;
        if (!config_.data_dir.empty() && !SaveAllToDirectory(config_.data_dir,&problem))
            return Failure(503,problem,"persistence_failed");
        WakeReaders("brief/"+ticket,0,0,true);
        if (const auto* context=Member(brief,"source")) notify_source("brief_changed",*context);
        if (close) return Accepted({{"brief_id",Value(ticket)},{"closed",Value(true)}});
        return Accepted({{"brief",std::move(brief)}});
    }
    struct BriefLock {
        std::mutex& mutex;
        std::set<std::string>& reserved;
        std::string name;
        ~BriefLock() {
            if (name.empty()) return;
            std::lock_guard guard(mutex);
            reserved.erase(name);
        }
    } reservation{planning_mutex_,planning_briefs_,{}};
    if (!brief_id.empty()) {
        const bool personal=Str(brief,"owner")==actor.subject && Str(brief,"assignee")==actor.subject &&
            Member(brief,"personal") && *Member(brief,"personal")==Value(true);
        if (op!="plan" && op!="offer" && op!="watch" && op!="commission" && !(personal && op=="stage"))
            return Failure(400,"此操作不能绑定创作对话","invalid_request");
        if (actor.subject!=Str(brief,"assignee") || (!personal && Str(brief,"owner")==actor.subject))
            return Failure(403,"仅指定的创作身份能向这项需求提交提议","forbidden");
        if (Str(request,"expected_brief_revision")!=Str(brief,"revision") ||
            !Str(brief,"offer_id").empty() || Str(brief,"status")=="accepted")
            return Failure(409,"创作需求已更新或提议仍在处理","revision_conflict");
        if (op=="offer" || op=="stage") {
            std::lock_guard guard(planning_mutex_);
            const auto selected=authoring_briefs_.find(brief_id);
            if (selected==authoring_briefs_.end() || selected->second!=brief || !planning_briefs_.insert(brief_id).second)
                return Failure(409,"这项需求已经变化或正在处理","brief_active");
            reservation.name=brief_id;
        }
        const auto& origin=*Member(brief,"source");
        auto& fields=std::get<Object>(request.data);
        if (Member(request,"use_requirements") && *Member(request,"use_requirements")==Value(true)) {
            const auto* document=Member(brief,"requirements");
            const auto* entries=document?std::get_if<Object>(&document->data):nullptr;
            if (!entries || entries->empty()) return Failure(400,"这项需求尚未附上结构化目标","missing_requirements");
            for (const auto& [field,value]:*entries) {
                if (!requirement(field)) return Failure(409,"此目标选项已不可用 "+field,"invalid_requirements");
                const auto* prior=Member(request,field);
                if (prior && *prior!=value) return Failure(409,"请求与需求中保存的目标不同 "+field,"revision_conflict");
                if (!prior) fields.emplace_back(field,value);
            }
        }
        std::erase_if(fields,[](const auto& item){return item.first=="use_requirements";});
        for (const auto* name:{"draft_id","expected_revision","world_key"}) {
            const auto* required=Member(origin,name);
            const auto* supplied=Member(request,name);
            if (supplied && (!required || *required!=*supplied))
                return Failure(409,"提案来源与作者的需求不同","source_changed");
            if (required && !supplied) fields.emplace_back(name,*required);
        }
        if (!Str(brief,"base_id").empty()) {
            if (Member(request,"base_id") && Str(request,"base_id")!=Str(brief,"base_id"))
                return Failure(409,"请根据本次需求指定的开局规划","source_changed");
            studio_detail::UpsertField(fields,"base_id",Value(Str(brief,"base_id")));
        }
        if (!Member(request,"intent")) fields.emplace_back("intent",Value(Str(brief,"intent")));
    }
    if (op=="list") {
        Array offers;
        std::vector<AuthoringOffer> choices;
        {
            std::lock_guard lock(planning_mutex_);
            for (const auto& [_,item]:authoring_offers_) choices.push_back({item.provider,item.summary,{},item.source});
        }
        for (const auto& item:choices) if (readable(item)) {
            auto summary=item.summary;
            if (auto where=OfferDelivery(actor,item.source,Str(item.summary,"offer_id"),Str(item.summary,"plan_id")))
                std::get<Object>(summary.data).emplace_back("delivery",std::move(*where));
            offers.push_back(std::move(summary));
        }
        return Accepted({{"offers",Value(std::move(offers))}});
    }
    const auto replay_trial=[&](const Value& origin)->std::optional<ServiceResult> {
        if (id.empty() || !UsesWorld(origin)) return {};
        auto result=HandleTrial(actor,Value(Object{{"op",Value("receipt")},{"world_key",Value(Str(origin,"world_key"))},
            {"request_id",Value(id)}}));
        if (result.status==404 && result.code=="receipt_not_found") return {};
        if (result.status!=200) return result;
        const auto* receipt=Member(result.body,"receipt");
        const auto identity=authoring::DefinitionId(submitted);
        if (!receipt || identity.empty() || Str(*receipt,"agent_input")!=identity)
            return Failure(409,"该请求编号已用于另一项编辑","request_conflict");
        studio_detail::UpsertField(std::get<Object>(result.body.data),"replayed",Value(true));
        return result;
    };
    const auto identify_trial=[&](Object& args) {
        if (id.empty()) return;
        args.emplace_back("request_id",Value(id));
        args.emplace_back("agent_input",Value(authoring::DefinitionId(submitted)));
    };
    const auto prepare_opening=[&](const Value& proposed,std::string& issue)->std::unique_ptr<HostedWorldSession> {
        Value compiled;
        if (!authoring_blueprint::Compile(proposed,compiled,issue)) return {};
        const auto bp=authoring_pipeline::ReadBlueprint("design",compiled,true,issue);
        auto scene=std::make_unique<HostedWorldSession>();
        scene->world_id="design";
        scene->world_key="design@main";
        if (!bp || !PrepareBlueprintSessionLocked(*bp,*scene,&issue)) return {};
        return scene;
    };
    const bool projected_offer=op=="preview_offer" || op=="stage_offer";
    if (op=="inspect" || op=="withdraw" || op=="resolve" || op=="authorize" || projected_offer) {
        const auto ticket=Str(request,"offer_id");
        if (const auto previous=ext_wb_.FindOfferTask(ticket);previous && may_read(*previous)) {
            const auto state=Str(previous->offer,"decision");
            if (op=="stage_offer" && reviewable(*Member(previous->offer,"source")) && Str(request,"plan_id")==previous->plan_id) {
                if (auto replay=replay_trial(*Member(previous->offer,"source"))) return *replay;
            }
            if (state!="pending") {
                if (op=="resolve" || op=="withdraw") {
                    CommonPrincipalRef decision_author;
                    if (Str(request,"plan_id")!=previous->plan_id ||
                        !common_detail::ReadStruct(previous->offer,"decided_by",decision_author) || decision_author!=actor ||
                        (op=="withdraw"?std::string("withdrawn"):Str(request,"decision"))!=state ||
                        Str(request,"note")!=Str(previous->offer,"note"))
                        return Failure(409,"提议已有不同的处理决定，请按 offer_id 读取回执","offer_closed");
                    return describe_receipt(*previous,true);
                }
                return Failure(409,"提议已经结案，请按 offer_id 读取回执","offer_closed");
            }
        }
        BriefLock processing{planning_mutex_,handling_offers_,{}};
        AuthoringOffer item;
        {
            std::lock_guard lock(planning_mutex_);
            const auto found=authoring_offers_.find(ticket);
            if (found==authoring_offers_.end())
                return Failure(404,"找不到这份创作提议","offer_not_found");
            if (op=="stage_offer" || op=="resolve" || op=="withdraw") {
                if (!handling_offers_.insert(ticket).second) return Failure(409,"同一提议正在处理","offer_busy");
                processing.name=ticket;
            }
            item=found->second;
        }
        if (!readable(item)) return Failure(404,"找不到这份创作提议","offer_not_found");
        const auto task_id=Str(item.summary,"task_id");
        const auto scope=offer_scope(item.source);
        const auto permit=[&]() -> ServiceResult {
            if (!reviewable(item.source)) return Failure(403,"创作提议需要作者接手","forbidden");
            if (Str(request,"plan_id")!=Str(item.summary,"plan_id"))
                return Failure(409,"请确认所接手的提议内容标识","offer_changed");
            std::string reason;
            if (!package::adoption::Permit(wb_.Policies(),wb_.Authorization(),actor,scope,
                    "creator_proposal",ticket,CurrentIso8601Utc(),reason))
                return Failure(409,reason,"review_required");
            return Accepted({{"offer_id",Value(ticket)},{"authorized",Value(true)}});
        };
        if (op=="inspect" || op=="authorize" || projected_offer) {
            Value task;
            if (!task_id.empty()) {
                auto state=task_tool(scope,"worldloom_get_task",{{"task_id",Value(task_id)}},std::nullopt);
                if (!state.Succeeded() || !state.data) return TaskFailure(state);
                task=state.data->value;
                const auto status=Str(task,"state");
                if (status=="cancelled" || status=="completed" || status=="paused" ||
                    Str(state.data->value,"plan_revision")!=Str(item.summary,"plan_revision"))
                    return Failure(409,"任务已暂停、结束或更改计划","task_changed");
            }
            if (op=="authorize") return permit();
            if (projected_offer) {
                const bool world_offer=UsesWorld(item.source);
                const bool stage=op=="stage_offer";
                bool reconcile{};
                const auto* choices=Member(request,"resolutions");
                if ((Member(request,"reconcile") && !common_detail::ReadBool(request,"reconcile",reconcile)) ||
                    (!reconcile && (choices || Member(request,"merge_id") || Member(request,"preview_id") ||
                      Member(request,"base_id") || Member(request,"proposal") || Member(request,"draft_id") ||
                      Member(request,"expected_revision"))))
                    return Failure(400,"在当前作品上合并提议需要指定 reconcile","invalid_offer");
                if (Member(request,"request_id") && (Empty(id) || !ValidUtf8(id,120)))
                    return Failure(400,"请求标识需要 1 到 120 个字符","invalid_request");
                if (stage && !world_offer) return Failure(400,"只有原世界的提议能直接进入试运行","invalid_offer");
                u64 steps{};
                if ((world_offer && !Member(item.summary,"preview_id")) ||
                    Str(request,"plan_id")!=Str(item.summary,"plan_id") ||
                    !sub_detail::ReadU64Json(item.summary,"steps",steps) || !steps || steps>1000)
                    return Failure(409,"请指定提议及对应的规划版本","invalid_offer");
                if (!cancellation) cancellation=std::make_shared<std::atomic_bool>(false);
                RunningRequest job{planning_mutex_,planning_requests_,{actor.subject,id},std::move(cancellation)};
                if (!job.Reserve()) return Failure(409,"同一请求仍在执行","request_active");
                if (job.cancelled->load()) return Aborted();
                auto origin=item.source;
                auto base=Str(item.summary,"base_id");
                Value current;
                bool changed{},requires_offer{};
                u64 retained{};
                if (reconcile) {
                    const auto* canvas=Member(request,"proposal");
                    if (!reviewable(item.source) && item.provider!=actor)
                        return Failure(403,"当前身份无法合并提议","forbidden");
                    if ((world_offer && (canvas || Member(request,"draft_id") || Member(request,"expected_revision") ||
                           (Member(request,"world_key") && Str(request,"world_key")!=Str(item.source,"world_key")))) ||
                        (!world_offer && (Member(request,"world_key") || Str(request,"draft_id")!=Str(item.source,"draft_id") ||
                           (!Str(item.source,"draft_id").empty() && Empty(Str(request,"expected_revision"))) ||
                           (Str(item.source,"draft_id").empty() && (!canvas || Member(request,"expected_revision"))))))
                        return Failure(409,"合并需要提议所属的世界、当前草稿修订或同一画布的定义","source_changed");
                    if (world_offer || Member(item.source,"draft_id")) {
                        origin=world_offer?Value(Object{{"world_key",Value(Str(item.source,"world_key"))}}):ChosenSource(request);
                        Value trial;
                        auto loaded=EditableSource(actor,origin,trial);
                        if (loaded.status!=200) return loaded;
                        std::string issue;
                        if (!authoring_source::ToProposal(loaded.body,current,issue))
                            return Failure(409,issue,"non_editable_source");
                        if (world_offer) {
                            auto& fields=std::get<Object>(origin.data);
                            fields.emplace_back("trial_revision",Value(Str(trial,"revision")));
                            fields.emplace_back("trial_draft_id",Value(Str(trial,"draft_id")));
                        }
                    }
                    if (canvas) {
                        if (!std::holds_alternative<Object>(canvas->data) || Str(*canvas,"kind")!=Str(item.definition,"kind"))
                            return Failure(400,"请提供当前作品的完整开局定义","invalid_source");
                        current=*canvas;
                    }
                    const auto current_id=authoring::DefinitionId(current);
                    if (current_id.empty() || ((choices || stage || Member(request,"base_id")) &&
                            current_id!=Str(request,"base_id")))
                        return Failure(409,"作品在处理提议时已经改变，请刷新当前开局","source_changed");
                    changed=current_id!=base || origin!=item.source;
                    if (current_id!=base || choices) {
                        Array conflicts;
                        Value combined;
                        std::string issue;
                        if (!authoring::DefinitionDelta::Reconcile(item.preconditions,current,item.definition,
                            choices,combined,conflicts,retained,issue)) return Failure(409,issue,"merge_conflict");
                        if (!conflicts.empty()) {
                            if (stage) return Failure(409,"仍有未选择的改动，请重新预览","merge_conflict");
                            return Accepted({{"offer",item.summary},{"source",origin},{"base_id",Value(current_id)},
                                {"plan_id",Value(Str(item.summary,"plan_id"))},{"conflicts",Value(std::move(conflicts))},
                                {"preview_ready",Value(false)},{"charged_steps",sub_detail::DecU64(0)}});
                        }
                        item.definition=std::move(combined);
                    }
                    base=current_id;
                    requires_offer=changed && (Member(item.summary,"candidate_id") ||
                        wb_.Policies().ResolveEffectivePolicy("creator_proposal",package::adoption::Scope(scope)).status!=
                            package::PolicyResolutionStatus::MISSING_CATEGORY_POLICY);
                    if (requires_offer && stage)
                        return Failure(409,"采用策略要求按当前开局重新提交候选","review_required");
                }
                const auto merge_key=[&](const std::string& preview) {
                    return authoring::DefinitionId(Value(Array{Value(ticket),Value(Str(item.summary,"plan_id")),
                        origin,Value(base),Value(preview),choices?*choices:Value(Array{}),
                        Value(authoring::DefinitionId(item.definition))}));
                };
                const auto preview_key=reconcile?Str(request,"preview_id"):Str(item.summary,"preview_id");
                if (reconcile && stage && (preview_key.empty() || Str(request,"merge_id").empty() ||
                    Str(request,"merge_id")!=merge_key(preview_key)))
                    return Failure(409,"送入试运行前请固定合并结果的 merge_id 与 preview_id","merge_changed");
                Object edit{{"kind",Value("definition")},{"value",item.definition},{"expected",Value(base)}};
                Object args{{"op",Value("edit")},{"world_key",Value(Str(origin,"world_key"))},
                    {"draft_id",Value(Str(origin,"trial_draft_id"))},{"expected_revision",Value(Str(origin,"trial_revision"))},
                    {"edits",Value(Array{Value(std::move(edit))})}};
                if (stage) {
                    auto permission=permit();
                    if (permission.status!=200) return permission;
                    if (auto replay=replay_trial(item.source)) return *replay;
                    identify_trial(args);
                    args.emplace_back("expected_preview_id",Value(preview_key));
                    args.emplace_back("preview_steps",sub_detail::DecU64(steps));
                }
                const auto* monitor=Member(item.summary,"monitor");
                Value objective_record,reading;
                const auto* spec=Member(item.assessment,"criteria");
                const auto* version=monitor?Member(*monitor,"objective"):nullptr;
                const bool projects=version && Str(*monitor,"outcome")!="ignore";
                if (projects) {
                    auto record=ext_wb_.InvokeToolValue("worldloom_get_objective",
                        studio_detail::MakeToolArgs(scope,wb_.ScalarProfileRef(),std::nullopt,Value(Object{{"objective",*version}})),
                        actor,CurrentIso8601Utc());
                    if (!record.Succeeded() || !record.data) return TaskFailure(record);
                    objective_record=std::move(record.data->value);
                }
                std::string outstanding;
                if (version) {
                    Object input;
                    if (const auto* name=Member(*monitor,"active_id")) input.emplace_back("active_id",*name);
                    else input.emplace_back("objective",*version);
                    auto current=ext_wb_.InvokeToolValue("worldloom_evaluate_objective",
                        studio_detail::MakeToolArgs(scope,wb_.ScalarProfileRef(),std::nullopt,Value(std::move(input))),
                        actor,CurrentIso8601Utc());
                    if (!current.Succeeded() || !current.data) return TaskFailure(current);
                    reading=std::move(current.data->value);
                    const auto* active=Member(reading,"objective");
                    bool met{};
                    const auto when=Str(*monitor,"when");
                    if (!active || *active!=*version) outstanding="目标已切换版本，请按当前目标重新提出建议";
                    else if (!common_detail::ReadBool(reading,"satisfied",met) ||
                        (when=="met" && !met) || (when=="unmet" && met))
                        outstanding="世界已不符合原提议的触发条件";
                    if (stage && !outstanding.empty()) return Failure(409,outstanding,"condition_changed");
                }
                authoring::DesignSearch evaluation;
                std::string invalid;
                if (spec && !evaluation.Read(item.definition,*spec,steps,invalid,
                    projects?&objective_record:nullptr,!monitor || Str(*monitor,"outcome")=="require"))
                    return Failure(409,invalid,"invalid_assessment");
                SimulationBudget charge(wb_.Budgets(),scope);
                const auto work=(stage?0:steps)+(spec?evaluation.Reservation():0);
                if (work && Member(request,"budget_ref")) {
                    CommonResourceRef budget;
                    std::string reason;
                    if (!in_source(item.source,"budget:manage")) return Failure(403,"当前身份无法使用这个预算","forbidden");
                    if (!common_detail::ReadStruct(request,"budget_ref",budget)) return Failure(400,"预算引用无效","invalid_budget");
                    if (!charge.Begin(budget,work,reason)) return Failure(409,reason,"budget_unavailable");
                }
                Value decision;
                authoring::TrialJudgement judgement;
                if (stage) {
                    Object location{{"offer_id",Value(ticket)},{"plan_id",Value(Str(item.summary,"plan_id"))},
                        {"preview_id",Value(preview_key)},{"base_id",Value(base)},{"retained",sub_detail::DecU64(retained)}};
                    if (reconcile) location.emplace_back("merge_id",Value(Str(request,"merge_id")));
                    judgement.delivery=Value(std::move(location));
                }
                if (spec) judgement.measure=[&](const HostedWorldSession& scene,std::string& reason) {
                    const auto checkpoint=scene.ActiveRuntime()->ExportCheckpoint();
                    const auto prepare=[&](const Value&,std::string& issue)->std::unique_ptr<HostedWorldSession> {
                        auto replica=authoring::Isolate(scene);
                        if (!replica || !authoring::InstallRuntime(package_loader_,*replica,checkpoint,issue)) return {};
                        return replica;
                    };
                    std::string issue;
                    if (evaluation.Select(item.definition,prepare,*job.cancelled,charge.advanced,decision,issue)) return true;
                    if (job.cancelled->load()) return false;
                    if (outstanding.empty()) outstanding=issue.empty()?"当前推演无法满足提议的结果条件":issue;
                    if (!stage) return true;
                    reason=outstanding;
                    return false;
                };
                auto projected=[&]()->ServiceResult {
                    if (world_offer) return HandleTrial(actor,Value(std::move(args)),!stage,job.cancelled.get(),nullptr,stage?0:steps,
                        &charge.advanced,nullptr,nullptr,(spec || stage)?&judgement:nullptr);
                    std::string issue;
                    if (spec && !evaluation.Select(item.definition,prepare_opening,*job.cancelled,charge.advanced,decision,issue)) {
                        if (job.cancelled->load()) return Aborted();
                        outstanding=issue.empty()?"当前开局无法满足提议的结果条件":issue;
                    }
                    Value projection,compiled;
                    if (!PreviewProposal(item.definition,steps,projection,compiled,issue,false,job.cancelled.get(),&charge.advanced))
                        return job.cancelled->load()?Aborted():Failure(422,issue,"proposal_failed");
                    return {200,std::move(projection),{},{}};
                }();
                if (!charge.Finish()) return Failure(503,"实际推进的步数未能结算","budget_settlement_failed");
                if (projected.status!=200 || stage) return projected;
                if (!reconcile && world_offer && Str(projected.body,"preview_id")!=Str(item.summary,"preview_id"))
                    return Failure(409,"提议依赖的原值已变化，请重新生成","offer_changed");
                if (!readable(item)) return Failure(403,"当前身份没有这份提议的读取权","forbidden");
                auto& result=std::get<Object>(projected.body.data);
                if (reconcile) {
                    const auto merge=merge_key(Str(projected.body,"preview_id"));
                    if (merge.empty()) return Failure(409,"无法固定合并结果","merge_conflict");
                    studio_detail::UpsertField(result,"source",origin);
                    studio_detail::UpsertField(result,"base_id",Value(base));
                    result.emplace_back("merge_id",Value(merge));
                    result.emplace_back("preview_ready",Value(true));
                    result.emplace_back("rebased",Value(changed));
                    result.emplace_back("retained",sub_detail::DecU64(retained));
                    result.emplace_back("requires_offer",Value(requires_offer));
                    result.emplace_back("change_set",authoring::DefinitionDelta::Describe(current,item.definition));
                }
                if (spec || version) {
                    Object review{{"eligible",Value(outstanding.empty())}};
                    if (const auto* previous=Member(item.assessment,"original")) review.emplace_back("original",*previous);
                    if (spec) {
                        review.emplace_back("criteria",*spec);
                        if (std::holds_alternative<Object>(decision.data)) review.emplace_back("current",std::move(decision));
                    }
                    if (version) review.emplace_back("observation",std::move(reading));
                    if (!outstanding.empty()) review.emplace_back("reason",Value(outstanding));
                    result.emplace_back("assessment",Value(std::move(review)));
                }
                result.emplace_back("rehearsals",item.rehearsals);
                result.emplace_back("offer",item.summary);
                result.emplace_back("plan_id",Value(Str(item.summary,"plan_id")));
                result.emplace_back("task",std::move(task));
                result.emplace_back("charged_steps",sub_detail::DecU64(charge.advanced));
                if (!charge.reservation.empty()) result.emplace_back("reservation_id",Value(charge.reservation));
                return projected;
            }
            Object response{{"offer",item.summary},{"proposal",item.definition},{"rehearsals",item.rehearsals},
                {"source",item.source},{"task",std::move(task)}};
            if (Member(item.assessment,"criteria")) response.emplace_back("assessment",item.assessment);
            if (auto where=OfferDelivery(actor,item.source,ticket,Str(item.summary,"plan_id")))
                response.emplace_back("delivery",std::move(*where));
            return Accepted(std::move(response));
        }
        if ((op=="withdraw" && !(item.provider==actor)) || (op=="resolve" && !reviewable(item.source)))
            return Failure(403,"当前身份不能处理这份提议","forbidden");
        if (Str(request,"plan_id")!=Str(item.summary,"plan_id"))
            return Failure(409,"请确认本次处理的提议内容标识","offer_changed");
        const auto feedback=Str(request,"note");
        if (!ValidUtf8(feedback,8192)) return Failure(400,"反馈内容过长","invalid_message");
        const auto decision=Str(request,"decision");
        if (op=="resolve" && decision!="accepted" && decision!="declined")
            return Failure(400,"请选择接手或退回","invalid_decision");
        if (!task_id.empty()) {
            auto state=task_tool(scope,"worldloom_get_task",{{"task_id",Value(task_id)}},std::nullopt);
            if (!state.Succeeded() || !state.data) return TaskFailure(state);
            const auto status=Str(state.data->value,"state");
            const bool accepted=decision=="accepted" && op=="resolve";
            if ((status=="completed" && !accepted) || (accepted && (status=="cancelled" || status=="paused")) ||
                Str(state.data->value,"plan_id")!=Str(item.summary,"plan_id"))
                return Failure(409,"提议任务的处理状态已经改变","task_changed");
            if (accepted) {
                auto permission=permit();
                if (permission.status!=200) return permission;
            } else if (!package::adoption::Retire(wb_.Policies(),scope,"creator_proposal",ticket))
                return Failure(409,"候选刚刚进入审批决定，无法撤回","review_changed");
            if (status!="completed" && status!="cancelled") {
            auto control=task_tool(scope,"worldloom_control_task",{{"task_id",Value(task_id)},
                {"expected_plan_revision",Value(Str(item.summary,"plan_revision"))},
                {"offer_id",Value(ticket)},{"plan_id",Value(Str(item.summary,"plan_id"))},{"note",Value(feedback)},
                {"decision",Value(op=="withdraw"?"withdrawn":decision)},
                {"command",Value(decision=="accepted" && op=="resolve" ? "complete" : "cancel")}},
                "offer-close-"+ticket);
            if (!control.Succeeded()) return TaskFailure(control);
            }
        }
        {
            std::lock_guard lock(planning_mutex_);
            if (!authoring_offers_.erase(ticket)) return Failure(409,"提议已被处理","offer_closed");
            const auto thread=authoring_briefs_.find(Str(item.summary,"brief_id"));
            if (thread!=authoring_briefs_.end() && Str(thread->second,"offer_id")==ticket) {
                auto& record=thread->second;
                u64 revision{};
                (void)sub_detail::ReadU64Json(record,"revision",revision);
                auto& fields=std::get<Object>(record.data);
                const auto timestamp=CurrentIso8601Utc();
                const auto status=op=="withdraw"?"withdrawn":decision=="accepted"?"accepted":"returned";
                auto messages=std::get<Array>(Member(record,"messages")->data);
                messages.emplace_back(Object{{"sender",Value(actor.subject)},{"text",Value(feedback)},{"at",Value(timestamp)},
                    {"kind",Value(status)},{"revision",Value(FormatRevisionU64(revision+1))},
                    {"plan_id",Value(Str(item.summary,"plan_id"))}});
                studio_detail::UpsertField(fields,"messages",Value(std::move(messages)));
                studio_detail::UpsertField(fields,"offer_id",Value(""));
                studio_detail::UpsertField(fields,"status",Value(status));
                studio_detail::UpsertField(fields,"revision",Value(FormatRevisionU64(revision+1)));
                studio_detail::UpsertField(fields,"updated_at",Value(timestamp));
            }
        }
        std::string storage_error;
        if (!config_.data_dir.empty() && !SaveAllToDirectory(config_.data_dir,&storage_error))
            return Failure(503,storage_error,"persistence_failed");
        WakeReaders("offer/"+ticket,0,0,true);
        if (const auto related=Str(item.summary,"brief_id");!related.empty()) WakeReaders("brief/"+related,0,0,true);
        notify_source("offer_closed",item.source);
        if (const auto closed=ext_wb_.FindOfferTask(ticket)) return describe_receipt(*closed,false);
        return Failure(409,"未找到本次决定的任务","task_changed");
    }
    if (op=="couple") {
        const auto* spec=Member(request,"solve");
        if (!spec) return Failure(400,"请给出 solve 中的模型、固定来源与误差范围","invalid_request");
        Object solution;
        std::string issue;
        if (!authoring::JointEvaluation::Plan(*spec,solution,issue))
            return Failure(422,std::move(issue),"invalid_evaluation");
        return Accepted(std::move(solution));
    }
    if (op=="map_graphic") {
        if (!allowed("draft:read") || !allowed("capability:list")) return Failure(403,"无权读取自绘场景","forbidden");
        const auto* target=Member(request,"proposal");
        const auto* input=Member(request,"graphics");
        const auto* choices=input?std::get_if<Array>(&input->data):nullptr;
        if (!target || !choices || choices->size()!=1) return Failure(400,"请提供目标定义和一个自绘场景","invalid_request");
        Value drawing,fields;
        std::string issue;
        if (!authoring::GraphicLibrary::Resolve(choices->front(),*target,GraphicAssets(actor),drawing,fields,issue))
            return Failure(422,issue,"mapping_failed");
        return Accepted({{"graphics",std::move(drawing)},{"mapping",std::move(fields)},
            {"content_id",Value(Str(choices->front(),"content_id"))}});
    }
    if (op!="plan" && op!="offer" && op!="stage" && op!="synthesize" && op!="commission" && op!="watch") return Failure(400,"创作操作无效","invalid_operation");
    if ((op=="offer" || op=="commission" || op=="watch") && Empty(id)) return Failure(400,"请为提议或委托指定 request_id","invalid_request");
    if (Member(request,"request_id") && (Empty(id) || !ValidUtf8(id,120)))
        return Failure(400,"请求标识需要 1 到 120 个字符","invalid_request");
    if (!cancellation) cancellation=std::make_shared<std::atomic_bool>(false);
    if (cancellation->load()) return Aborted();
    RunningRequest job{planning_mutex_,planning_requests_,{actor.subject,id},std::move(cancellation)};
    if (!job.Reserve()) return Failure(409,"同一请求仍在执行","request_active");
    if (op=="synthesize") {
        if (!allowed("draft:edit") || !allowed("world:preview")) return Failure(403,"独立计算推导需要项目创作权限","forbidden");
        const auto* input=Member(request,"model_spec");
        if (!input || !Member(*input,"synthesize"))
            return Failure(400,"请提供 model_spec 及其 synthesize 设置","invalid_model");
        Value spec=*input,details;
        std::string digest,reason;
        bool discover=false;
        (void)common_detail::ReadBool(*Member(spec,"synthesize"),"discover",discover);
        if (!authoring::SynthesizeModel(spec,*job.cancelled,details,digest,reason,discover?ComputationLibrary(actor):Array{}))
            return job.cancelled->load() ? Aborted() : Failure(422,reason,"synthesis_failed");
        if (!allowed("draft:edit") || !allowed("world:preview")) return Failure(403,"创作授权已改变","forbidden");
        if (job.cancelled->load()) return Aborted();
        return Accepted({{"model",std::move(spec)},{"content_id",Value(digest)},{"derivation",std::move(details)}});
    }
    if (Member(request,"model_spec")) return Failure(400,"独立推导请使用 synthesize，批量规划请用 model_specs","invalid_request");
    std::string offer_key,request_identity;
    if (op=="offer") {
        const auto canonical=Json(submitted);
        if (canonical.empty()) return Failure(400,"创作请求超出定义限制","invalid_request");
        request_identity=Sha256::HashPrefixedHex(canonical);
        offer_key=offer_business();
    }
    auto source=ChosenSource(request);
    if (!can_plan(source) || (op=="offer" && (!in_source(source,"task:manage") || !in_source(source,"operation:read"))))
        return Failure(403,"当前作品范围没有所需的创作权限","forbidden");
    if (op=="stage") {
        if (auto replay=replay_trial(source)) return *replay;
    }
    const auto draft_id=Str(source,"draft_id");
    const bool world=UsesWorld(source);
    const auto* proposal=Member(request,"proposal");
    const auto* seed=Member(request,"seed");
    if (int(seed!=nullptr)+int(proposal!=nullptr)+int(world)+int(!draft_id.empty())!=1 ||
        (Member(request,"expected_revision")!=nullptr)!=!draft_id.empty() ||
        (op=="stage" && (!world || Empty(Str(request,"plan_id")))))
        return Failure(400,"请选择新作品的对象表、完整提案、带修订号的作品或一个原世界。送入试运行还需要原世界和 plan_id","invalid_source");
    authoring::ComputationPlan plan;
    std::string error;
    std::string base;
    Value trial,local_models;
    if (seed) {
        const auto classes=allowed("definition:read") ? ext_wb_.ClassVersions() : Value{};
        if (!authoring::DefineObjects(*seed,plan,error,classes)) return Failure(400,error,"invalid_seed");
    } else if (proposal) plan.proposal=*proposal;
    else {
        auto loaded=EditableSource(actor,source,trial);
        if (loaded.status!=200) return loaded;
        if (!authoring_source::ToProposal(loaded.body,plan.proposal,error)) return Failure(409,error,"non_editable_source");
        if (world) {
            local_models=std::move(loaded.body);
            auto& fields=std::get<Object>(source.data);
            fields.emplace_back("trial_revision",Value(Str(trial,"revision")));
            fields.emplace_back("trial_draft_id",Value(Str(trial,"draft_id")));
        }
    }
    if (!brief_id.empty() && world) {
        const auto& origin=*Member(brief,"source");
        if (Str(source,"trial_revision")!=Str(origin,"trial_revision") || Str(source,"trial_draft_id")!=Str(origin,"trial_draft_id"))
            return Failure(409,"试运行修订已变化，请作者更新需求来源","source_changed");
    }
    base=authoring::DefinitionId(plan.proposal);
    if (base.empty()) return Failure(400,"世界定义不能转换为确定版本","invalid_source");
    if (const auto* expected=Member(request,"base_id");expected && *expected!=Value(base))
        return Failure(409,"作品开局已改变，请从当前版本重新规划","source_changed");
    std::optional<authoring::AdviceTrigger> advice;
    const auto scope_for_advice=offer_scope(source);
    const auto read_advice=[&](std::string_view operation) {
        return ext_wb_.InvokeToolValue(operation,
            studio_detail::MakeToolArgs(scope_for_advice,wb_.ScalarProfileRef(),std::nullopt,advice->query),
            actor,CurrentIso8601Utc());
    };
    const auto observe=[&]()->std::optional<ServiceResult> {
        if (!advice || advice->when=="always") return {};
        auto active=read_advice("worldloom_evaluate_objective");
        if (!active.Succeeded() || !active.data) return TaskFailure(active);
        if (!advice->Observe(std::move(active.data->value),error))
            return Failure(409,error,"condition_changed");
        return {};
    };
    const auto* monitor=Member(request,"monitor");
    if (op=="watch" || monitor) {
        if (!world || !scope_for_advice.instance || !monitor || (op=="watch" && Member(request,"plan_id")) ||
            (op!="watch" && op!="offer" && op!="plan" && op!="stage"))
            return Failure(400,"请为运行中的世界指定 monitor，创建观察任务时无需提供 plan_id","invalid_monitor");
        auto& condition=advice.emplace();
        if (!condition.Read(*monitor,op=="watch",error)) return Failure(400,error,"invalid_monitor");
        if (condition.Projects() && Str(plan.proposal,"kind")!="blueprint")
            return Failure(400,"预测世界目标需要通用世界定义","invalid_monitor");
        std::string business,fingerprint;
        if (op=="watch") {
            const auto now=CurrentIso8601Utc();
            for (const auto permission:{"task:manage","operation:read","world:query","draft:read","draft:edit","world:preview"})
                if (!wb_.Authorization().HasActiveGrant(actor,permission,scope_for_advice,now))
                    return Failure(403,"没有在这项作品中建立观察任务的权限","forbidden");
            if (CanonicalJsonSha256Hex(request,fingerprint)!=JsonError::NONE ||
                CanonicalJsonSha256Hex(Value(Array{actor.ToValue(),Value(id)}),business)!=JsonError::NONE)
                return Failure(400,"请缩小观察请求或调整请求标识","invalid_request");
            business="observe-"+business;
            if (const auto prior=ext_wb_.FindTaskForRequest(actor,business)) {
                if (prior->scope!=scope_for_advice || prior->request_identity!=fingerprint)
                    return Failure(409,"该请求编号已用于其他观察任务","request_conflict");
                return Accepted({{"task",prior->ToValue()},{"replayed",Value(true)}});
            }
        }
        auto record=read_advice("worldloom_get_objective");
        if (!record.Succeeded() || !record.data) return TaskFailure(record);
        if (!condition.Bind(std::move(record.data->value),error))
            return Failure(409,error,"objective_changed");
        if (op=="watch") {
            if (job.cancelled->load()) return Aborted();
            const auto data=condition.Program(request,base,fingerprint);
            auto created=ext_wb_.InvokeToolValue("worldloom_create_task",
                studio_detail::MakeToolArgs(scope_for_advice,wb_.ScalarProfileRef(),business,data),actor,CurrentIso8601Utc());
            if (!created.Succeeded() || !created.data) return TaskFailure(created);
            std::string issue;
            if (!config_.data_dir.empty() && !SaveAllToDirectory(config_.data_dir,&issue))
                return Failure(503,issue,"persistence_failed");
            return Accepted({{"task",std::move(created.data->value)},{"base_id",Value(base)},{"monitor",condition.Describe()}});
        }
        if (auto problem=observe()) return *problem;
    }
    if (op=="commission") {
        if ((!world && draft_id.empty()) || Member(request,"plan_id"))
            return Failure(400,"开发委托需要一份已保存的作品或一个运行中的世界","invalid_source");
        const auto scope=offer_scope(source);
        const auto now=CurrentIso8601Utc();
        for (const auto* permission:{"task:manage","operation:read","draft:read"})
            if (!wb_.Authorization().HasActiveGrant(actor,permission,scope,now))
                return Failure(403,"没有在当前作品中委托开发的权限","forbidden");
        std::string fingerprint,commission_key;
        if (CanonicalJsonSha256Hex(request,fingerprint)!=JsonError::NONE ||
            CanonicalJsonSha256Hex(Value(Array{actor.ToValue(),Value(id)}),commission_key)!=JsonError::NONE)
            return Failure(400,"委托内容过大或请求编号无效","invalid_request");
        commission_key="commission-"+commission_key;
        if (const auto prior=ext_wb_.FindTaskForRequest(actor,commission_key)) {
            if (prior->scope!=scope || prior->request_identity!=fingerprint)
                return Failure(409,"同一编号已用于其他开发需求","request_conflict");
            return Accepted({{"task",prior->ToValue()},{"replayed",Value(true)}});
        }
        const CommonSnapshotRef pin=world ?
            CommonSnapshotRef{{config_.authority,"world_definition",base},Str(trial,"revision")} :
            CommonSnapshotRef{{config_.authority,"world_draft",draft_id},Str(source,"expected_revision")};
        Array program,decisions;
        if (!authoring::CreateCommission(request,plan.proposal,ComputationLibrary(actor,world?&local_models:nullptr),pin.ToValue(),
            base,*job.cancelled,program,decisions,error)) {
            if (job.cancelled->load()) return Aborted();
            return Failure(422,error,"commission_failed");
        }
        if (job.cancelled->load()) return Aborted();
        for (const auto& item:program) {
            const auto tool=Str(item,"tool");
            static const std::map<std::string,std::string> permissions{
                {"worldloom_request_model_task","model_task:request"},{"worldloom_get_model_task","model_task:request"},
                {"worldloom_create_extension","extension:develop"},{"worldloom_update_extension","extension:develop"},
                {"worldloom_build_extension","extension:build"},{"worldloom_test_extension","extension:test"},
                {"worldloom_register_model","model:register"},{"worldloom_authoring_compose","capability:list"}
            };
            if (const auto it=permissions.find(tool);it!=permissions.end() &&
                !wb_.Authorization().HasActiveGrant(actor,it->second,scope,now))
                return Failure(403,"当前身份缺少这一步所需的权限 "+it->second,"forbidden");
        }
        Object outputs{{"offer",Value(Object{{"step",Value("offer")},{"path",Value(Array{Value("offer")})}})}};
        for (const auto& item:decisions) if (Str(item,"action")=="implement") {
            const auto step=Str(item,"delivery");
            outputs.emplace_back(step,Value(Object{{"step",Value(step)},{"path",Value(Array{Value("artifact")})}}));
        }
        Object data{{"completion",Value(Object{{"outputs",Value(std::move(outputs))}})},
            {"title",Value(Str(plan.proposal,"title")+" · 模型协作")},{"intent",Value(Str(request,"intent"))},
            {"program",Value(std::move(program))},{"request_identity",Value(fingerprint)}};
        if (const auto* budget=Member(request,"budget_ref")) data.emplace_back("budget_ref",*budget);
        auto created=ext_wb_.InvokeToolValue("worldloom_create_task",
            studio_detail::MakeToolArgs(scope,wb_.ScalarProfileRef(),commission_key,Value(std::move(data))),
            actor,CurrentIso8601Utc());
        if (!created.Succeeded() || !created.data) return TaskFailure(created);
        std::string issue;
        if (!config_.data_dir.empty() && !SaveAllToDirectory(config_.data_dir,&issue))
            return Failure(503,issue,"persistence_failed");
        return Accepted({{"task",std::move(created.data->value)},{"decisions",Value(std::move(decisions))},
            {"base_id",Value(base)},{"boundary",pin.ToValue()}});
    }
    const auto design_rows=[](const Value& parent,std::string_view key)->const Array& {
        static const Array absent;
        const auto* raw=Member(parent,key);
        const auto* entries=raw?std::get_if<Array>(&raw->data):nullptr;
        return entries?*entries:absent;
    };
    const auto baseline_definition=plan.proposal;
    u64 steps=8;
    if (Member(request,"steps") && (!sub_detail::ReadU64Json(request,"steps",steps) || !steps || steps>1000))
        return Failure(400,"推进步数应在 1 到 1000 之间","invalid_steps");
    const auto edit_request=[&](const Value& proposed) {
        Value edit(Object{{"kind",Value("definition")},{"expected",Value(base)},{"value",proposed}});
        return Object{{"op",Value("edit")},{"world_key",Value(Str(source,"world_key"))},
            {"draft_id",Value(Str(trial,"draft_id"))},{"expected_revision",Value(Str(trial,"revision"))},
            {"edits",Value(Array{std::move(edit)})}};
    };
    const auto* objective=advice && advice->Projects()?&advice->record:nullptr;
    const Value automatic_tuning(Object{{"mode",Value(objective && !advice->Required()?"nearest":"match")}});
    const auto* tuning=Member(request,"tune");
    if (objective && !tuning) tuning=&automatic_tuning;
    const auto library=ComputationLibrary(actor,world?&local_models:nullptr);
    const auto* discovery=Member(request,"compare_models");
    auto variants=design_rows(request,"variants");
    std::size_t discovery_slot{};
    if (discovery) {
        u64 position{};
        const auto& goals=design_rows(request,"goals");
        if (!tuning || Member(request,"variants") || !sub_detail::ReadU64Json(*discovery,"goal",position) ||
            !position || position>goals.size())
            return Failure(400,"比较计算模型需要共同结果目标和从 1 开始的 goals 序号，不与独立方案混用","invalid_variants");
        discovery_slot=static_cast<std::size_t>(position-1);
        const auto& wanted=goals[discovery_slot];
        if (Member(wanted,"develop") || Member(wanted,"commission"))
            return Failure(400,"请为要比较的计算选择模型目录来源","invalid_variants");
        const auto named=Str(*discovery,"model");
        auto semantic=Str(*discovery,"semantic");
        std::set<std::string> requested;
        const auto& references=design_rows(*discovery,"content_ids");
        for (const auto& raw:references) {
            const auto* identity=std::get_if<std::string>(&raw.data);
            if (!identity || identity->empty() || !requested.insert(*identity).second)
                return Failure(400,"所选模型的内容标识不能为空或重复","invalid_variants");
        }
        if (Member(*discovery,"content_ids") && requested.empty())
            return Failure(400,"请至少选择一种模型","invalid_variants");
        if (semantic.empty() && named.empty() && requested.empty()) {
            const auto& properties=design_rows(baseline_definition,"fields");
            u64 field{};
            if (sub_detail::ReadU64Json(wanted,"field",field) && field && field<=properties.size())
                semantic=Str(properties[static_cast<std::size_t>(field-1)],"semantic");
            else for (const auto& spec:properties) if (Str(spec,"name")==Str(wanted,"field") ||
                Str(spec,"semantic")==Str(wanted,"field")) semantic=Str(spec,"semantic");
            if (semantic.empty()) return Failure(400,"请指定模型名称、输出语义或一组内容版本","invalid_variants");
        }
        for (const auto& choice:library) {
            if (Str(choice,"level")=="L4_CORE_SEMANTICS") continue;
            const auto* model=Member(choice,"model");
            if (!model) continue;
            const auto id=Str(choice,"content_id");
            if (!references.empty() && !requested.contains(id)) continue;
            if (!named.empty() && Str(*model,"id")!=named) continue;
            if (!semantic.empty()) {
                const auto* contract=Member(*model,"contract");
                const auto* output=contract?Member(*contract,"output"):nullptr;
                if (output?Str(*output,"semantic")!=semantic:Str(*model,"id")!=semantic) continue;
                if (named.empty() && references.empty() && Str(*model,"profile")=="conversion") continue;
            }
            const auto* release=Member(*model,"version");
            if (!release) continue;
            const auto title=Str(*model,"id")+" @"+Json(*release);
            variants.emplace_back(Object{{"id",Value(id)},{"title",Value(title)}});
            requested.erase(id);
        }
        if (!requested.empty()) return Failure(409,"所选模型不再可见或不符合限定的能力范围","model_changed");
        if (variants.empty()) return Failure(422,"目录没有找到符合范围的模型","planning_failed");
        if (variants.size()>16) return Failure(400,"可选模型超过 16 种，请按模型标识或内容版本缩小比较范围","invalid_variants");
    }
    const auto preferred=Str(request,"variant");
    const bool compare=discovery || Member(request,"variants")!=nullptr;
    if ((compare && (!tuning || variants.empty() || variants.size()>16)) ||
        (Member(request,"variant") && (preferred.empty() || !compare)) ||
        (compare && preferred.empty() && Member(*tuning,"selection")))
        return Failure(400,"请为 1–16 个方案配置共同的 tune 目标。指定参数候选时应同时选择方案","invalid_variants");
    struct Alternative {
        std::string id,title,issue;
        authoring::ComputationPlan planned;
        authoring::DesignSearch search;
        Value assessment;
    };
    std::vector<std::unique_ptr<Alternative>> choices;
    std::set<std::string> names;
    u64 reserved_steps=steps;
    const auto present=[&](const char* key) {
        return Member(request,key) || std::any_of(variants.begin(),variants.end(),[&](const auto& row){return Member(row,key);});
    };
    const auto classes=present("type_bindings") && allowed("definition:read")?ext_wb_.ClassVersions():Value{};
    const auto graphs=present("graphs")?GraphAssets(actor):Array{};
    const auto graphics=present("graphics")?GraphicAssets(actor):Array{};
    const auto assemble=[&](const Value& candidate,Alternative& option) {
        auto& next=option.planned;
        next=plan;
        auto& reason=option.issue;
        if (!authoring::PlanDefinition(candidate,library,*job.cancelled,next,reason,graphs,classes)) return false;
        if (const auto* visuals=Member(candidate,"graphics")) {
            const auto* items=std::get_if<Array>(&visuals->data);
            if (!items || items->size()>24) {reason="请按列表指定至多 24 个自绘组件";return false;}
            for (const auto& item:*items) {
                if (job.cancelled->load() || !authoring::GraphicLibrary::Assemble(item,next,graphics,reason)) return false;
            }
        }
        if (tuning) {
            auto parameters=*tuning;
            if (compare && option.id!=preferred && std::holds_alternative<Object>(parameters.data))
                std::erase_if(std::get<Object>(parameters.data),[](const auto& field){return field.first=="selection";});
            if (compare && !authoring::DesignSearch::BindComparison(baseline_definition,next.proposal,parameters,reason))
                return false;
            if (!option.search.Read(next.proposal,parameters,steps,reason,objective,!advice || advice->Required())) return false;
            if (op=="offer") {
                std::erase_if(std::get<Object>(parameters.data),[](const auto& field){
                    return field.first=="variables" || field.first=="selection" || field.first=="max_trials";
                });
                option.assessment=Value(Object{{"criteria",std::move(parameters)}});
            }
            reserved_steps+=option.search.Reservation();
        }
        return true;
    };
    const auto count=compare?variants.size():std::size_t{1};
    for (std::size_t index=0;index<count;++index) {
        if (job.cancelled->load()) return Aborted();
        auto& option=*choices.emplace_back(std::make_unique<Alternative>());
        Value candidate=request;
        if (compare) {
            const auto& proposal_choice=variants[index];
            option.id=Str(proposal_choice,"id");
            option.title=Str(proposal_choice,"title");
            if (option.title.empty()) option.title=option.id;
            if (Empty(option.id) || !ValidUtf8(option.id,96) || !ValidUtf8(option.title,256) || !names.insert(option.id).second)
                return Failure(400,"各方案需要唯一标识和有效名称","invalid_variants");
            auto& fields=std::get<Object>(candidate.data);
            std::erase_if(fields,[](const auto& field){return field.first=="variants" || field.first=="variant";});
            for (const auto& [name,item]:std::get<Object>(proposal_choice.data)) {
                if (name=="id" || name=="title") continue;
                const auto* edits=std::get_if<Array>(&item.data);
                if (!edits || (name!="edits" && name!="type_bindings" && name!="goals" && name!="pairings" && name!="transitions" &&
                    name!="model_specs" && name!="semantic_specs" && name!="constraints" && name!="graphics" && name!="graphs"))
                    return Failure(400,"方案中无法使用 "+name,"invalid_variants");
                auto complete=design_rows(request,name);
                complete.insert(complete.end(),edits->begin(),edits->end());
                studio_detail::UpsertField(fields,name,Value(std::move(complete)));
            }
            if (discovery) {
                auto goals=design_rows(request,"goals");
                auto& setting=std::get<Object>(goals[discovery_slot].data);
                std::erase_if(setting,[](const auto& item) {
                    return item.first=="model" || item.first=="version" || item.first=="select" || item.first=="content_id";
                });
                setting.emplace_back("content_id",Value(option.id));
                studio_detail::UpsertField(fields,"goals",Value(std::move(goals)));
            }
            OperationProgress::Report("组合法则 · "+option.title,index+1,count);
        }
        if (!assemble(candidate,option)) {
            if (job.cancelled->load()) return Aborted();
            if (option.issue.empty()) option.issue="无法为方案绑定所需计算";
            if (!compare) return Failure(422,option.issue,"planning_failed");
        }
    }
    if (!preferred.empty() && !names.contains(preferred)) return Failure(400,"没有找到指定方案","invalid_variants");
    SimulationBudget charge(wb_.Budgets(),offer_scope(source));
    if (Member(request,"budget_ref")) {
        if (!in_source(source,"budget:manage")) return Failure(403,"当前身份无法使用这个预算","forbidden");
        CommonResourceRef budget;
        if (!common_detail::ReadStruct(request,"budget_ref",budget)) return Failure(400,"预算引用无效","invalid_budget");
        if (!charge.Begin(budget,reserved_steps,error)) return Failure(409,error,"budget_unavailable");
    }
    std::optional<authoring::EvaluationBoundary> boundary;
    if (world && tuning) {
        if (Str(baseline_definition,"kind")!="blueprint")
            return Failure(400,"本次目标评估需要通用世界定义","invalid_search");
        auto locked=HandleTrial(actor,Value(edit_request(baseline_definition)),true,job.cancelled.get(),nullptr,steps,
            nullptr,nullptr,&boundary.emplace());
        if (locked.status!=200) return locked;
    }
    const auto prepare=[&](const Value& proposed,std::string& issue)->std::unique_ptr<HostedWorldSession> {
        if (boundary) return boundary->Prepare(package_loader_,proposed,base,nullptr,issue);
        return prepare_opening(proposed,issue);
    };
    Array ranking;
    Alternative* winner=nullptr;
    using Rank=std::tuple<bool,double,u64,u64>;
    std::optional<Rank> best;
    for (const auto& current:choices) {
        if (job.cancelled->load()) return Aborted();
        if (!tuning) {winner=current.get();break;}
        if (compare) OperationProgress::Report("评估方案 · "+current->title,ranking.size()+1,choices.size());
        auto& option=*current;
        Value details;
        const auto prior=charge.advanced;
        auto& outcome=option.planned;
        const bool selected=option.issue.empty() &&
            option.search.Select(outcome.proposal,prepare,*job.cancelled,charge.advanced,details,option.issue);
        if (job.cancelled->load()) return Aborted();
        if (!selected && !compare) {
            if (!charge.Finish()) return Failure(503,"实际推进的步数未能结算","budget_settlement_failed");
            return {422,std::move(details),option.issue,"search_unsatisfied"};
        }
        if (compare) {
            Object score{{"id",Value(option.id)},{"title",Value(option.title)},{"eligible",Value(selected)},
                {"charged_steps",sub_detail::DecU64(charge.advanced-prior)}};
            if (selected) {
                score.emplace_back("definition_id",Value(authoring::DefinitionId(outcome.proposal)));
                score.emplace_back("model_versions",Value(outcome.revisions));
            } else score.emplace_back("reason",Value(option.issue));
            if (std::holds_alternative<Object>(details.data)) score.emplace_back("score",details);
            ranking.emplace_back(std::move(score));
        }
        if (!selected) continue;
        bool met{};
        u64 unmet{},changed{};
        double distance{};
        if (!common_detail::ReadBool(details,"satisfied",met) || !sub_detail::ReadU64Json(details,"unmet",unmet) ||
            !sub_detail::ReadF64Json(details,"weighted_distance",distance))
            return Failure(422,"方案评分中缺少有效的目标读数","score_unavailable");
        (void)sub_detail::ReadU64Json(details,"changed",changed);
        const Rank rank{!met,distance,unmet,changed};
        if (preferred.empty()?(!best || rank<*best):option.id==preferred) {
            winner=current.get();
            best=rank;
        }
        if (std::holds_alternative<Object>(option.assessment.data)) {
            Object original;
            for (const auto* field:{"satisfied","eligible","measurements","routes","balance","weighted_distance","unmet"})
                if (const auto* value=Member(details,field)) original.emplace_back(field,*value);
            std::get<Object>(option.assessment.data).emplace_back("original",Value(std::move(original)));
        }
        outcome.operations.emplace_back(Object{{"kind",Value("tune")},{"trigger",Value("design")},
            {"summary",Value(met?"本方案满足全部结果目标":"已满足必需条件，仍有其他目标未达成")},
            {"details",std::move(details)}});
    }
    if (!winner) {
        if (!charge.Finish()) return Failure(503,"实际推进的步数未能结算","budget_settlement_failed");
        return {422,Value(Object{{"variants",Value(std::move(ranking))},{"charged_steps",sub_detail::DecU64(charge.advanced)}}),
            preferred.empty()?"没有方案满足全部必需条件":"指定方案不可用，请查看本次计算的结果","variants_unsatisfied"};
    }
    auto assessment=std::move(winner->assessment);
    plan=std::move(winner->planned);
    if (compare) {
        Object decision{{"selection",Value(winner->id)},{"basis",Value(world?"instance":"opening")},
            {"automatic",Value(preferred.empty())},{"variants",Value(std::move(ranking))}};
        if (boundary) decision.emplace_back("revision",Value(FormatRevisionU64(boundary->current->revision)));
        plan.operations.emplace_back(Object{{"kind",Value("variants")},{"trigger",Value("design")},
            {"summary",Value("选用方案 · "+winner->title)},{"details",Value(std::move(decision))}});
    }
    choices.clear();
    std::optional<authoring::Measurements> collect;
    if (const auto* spec=Member(request,"measure")) collect.emplace(*spec);
    auto* measurements=collect?&*collect:nullptr;
    Value preview,content;
    if (boundary) {
        Value batch;
        auto selected=boundary->Prepare(package_loader_,plan.proposal,base,&batch,error);
        if (!selected) return Failure(409,error,"edit_conflict");
        const auto pin=authoring::DefinitionId(Value(Array{boundary->definition,plan.proposal,batch,sub_detail::DecU64(steps)}));
        if (pin.empty()) return Failure(422,"无法锁定方案的原值","invalid_plan");
        Value initial,projection;
        const bool executed=authoring::RunPreview(*selected,steps,initial,projection,error,nullptr,job.cancelled.get(),
            &charge.advanced,measurements);
        if (!charge.Finish()) return Failure(503,"实际推进的步数未能结算","budget_settlement_failed");
        if (!executed) return job.cancelled->load()?Aborted():Failure(422,error,"proposal_failed");
        const auto changed=std::get<Array>(batch.data).size();
        Object fields{{"ok",Value(true)},{"proposal",std::move(plan.proposal)},{"initial",std::move(initial)},
            {"preview",std::move(projection)},{"preview_id",Value(pin)},{"steps",sub_detail::DecU64(steps)},
            {"basis",Value("instance")},{"base_revision",sub_detail::DecU64(boundary->state.base->revision)},
            {"projection_only",Value(!changed)},{"explicit_edits",sub_detail::DecU64(changed)}};
        if (std::none_of(selected->rules.begin(),selected->rules.end(),[](const auto& rule){
            return rule.IsAdvance() && blueprint_play::IsImmediateAction(rule);
        })) fields.emplace_back("event_driven",Value(true));
        preview=Value(std::move(fields));
        std::lock_guard live(worlds_mutex_);
        const auto found=worlds_.find(Str(source,"world_key"));
        if (found==worlds_.end() || !CanAccessHostedWorld(actor,found->second,"world:query") ||
            !CanAccessHostedWorld(actor,found->second,"world:preview"))
            return Failure(403,"当前身份无法读取原世界的预览结果","forbidden");
    } else if (world) {
        auto outcome=HandleTrial(actor,Value(edit_request(plan.proposal)),true,job.cancelled.get(),nullptr,steps,&charge.advanced,measurements);
        if (!charge.Finish()) return Failure(503,"实际推进的步数未能结算","budget_settlement_failed");
        if (outcome.status!=200) return outcome;
        preview=std::move(outcome.body);
    } else {
        const bool executed=PreviewProposal(std::move(plan.proposal),steps,preview,content,error,false,job.cancelled.get(),&charge.advanced,measurements);
        if (!charge.Finish()) return Failure(503,"实际推进的步数未能结算","budget_settlement_failed");
        if (!executed) return job.cancelled->load() ? Aborted() : Failure(422,error,"proposal_failed");
    }
    bool prediction=false;
    (void)common_detail::ReadBool(preview,"projection_only",prediction);
    if (prediction && (op=="stage" || op=="offer"))
        return Failure(409,"本次推演没有改变作品，不能作为编辑提交","no_edits");
    const auto definition=*Member(preview,"proposal");
    const auto groups=Value(design_rows(request,"rehearsals"));
    Array signature_data{source,Value(base),Value(Str(preview,"preview_id")),Value(plan.operations)};
    if (advice) {
        if (auto problem=observe()) return *problem;
        signature_data.push_back(*monitor);
        signature_data.push_back(*Member(advice->record,"objective"));
    }
    if (Member(request,"rehearsals")) signature_data.push_back(groups);
    if (tuning) signature_data.push_back(*tuning);
    const auto signature=Json(Value(std::move(signature_data)));
    if (signature.empty()) return Failure(400,"无法锁定本次规划","invalid_plan");
    const auto plan_id=Sha256::HashPrefixedHex(signature);
    if (Member(request,"plan_id") && Str(request,"plan_id")!=plan_id)
        return Failure(409,"作品、试运行或模型版本已改变，请重新规划","plan_conflict");
    if (!can_plan(source) || (!draft_id.empty() && !in_source(source,"draft:read"))) return Failure(403,"创作授权已改变","forbidden");
    if (job.cancelled->load()) return Aborted();
    if (op=="stage") {
        auto update=edit_request(definition);
        identify_trial(update);
        update.emplace_back("preview_steps",sub_detail::DecU64(steps));
        update.emplace_back("expected_preview_id",Value(Str(preview,"preview_id")));
        return HandleTrial(actor,Value(std::move(update)),false,job.cancelled.get());
    }

    auto& out=std::get<Object>(preview.data);
    if (advice) out.emplace_back("monitor",advice->Describe());
    const auto delta=authoring::DefinitionDelta::Describe(baseline_definition,definition);
    if (op=="offer") {
        const auto ticket=Sha256::HashPrefixedHex(Json(Value(Array{Value(actor.subject),Value(id),Value(plan_id)}))).substr(7);
        const auto title=Str(definition,"title");
        const auto intent=Str(request,"intent");
        Object summary{{"offer_id",Value(ticket)},{"title",Value(title)},{"intent",Value(intent)},
            {"plan_id",Value(plan_id)},{"base_id",Value(base)},{"source",source},{"steps",sub_detail::DecU64(steps)}};
        if (Member(request,"rehearsals"))
            summary.emplace_back("rehearsal_count",sub_detail::DecU64(design_rows(request,"rehearsals").size()));
        if (world) summary.emplace_back("preview_id",Value(Str(preview,"preview_id")));
        if (compare) summary.emplace_back("comparison",plan.operations.back());
        if (advice) summary.emplace_back("monitor",advice->Describe());
        if (!brief_id.empty()) {
            summary.emplace_back("brief_id",Value(brief_id));
            summary.emplace_back("brief_owner",Value(Str(brief,"owner")));
            summary.emplace_back("brief_revision",Value(Str(brief,"revision")));
        }
        {
            std::lock_guard lock(planning_mutex_);
            if (authoring_offers_.size()>=64 && !authoring_offers_.contains(ticket))
                return Failure(409,"已有 64 份待处理提议，请先处理或撤回","inbox_full");
        }
        Array lines;
        for (const auto& action:plan.operations) lines.emplace_back(Str(action,"summary"));
        Object task{{"title",Value(title)},{"intent",Value(intent)},{"plan_steps",Value(std::move(lines))}};
        if (const auto* budget=Member(request,"budget_ref")) task.emplace_back("budget_ref",*budget);
        task.emplace_back("plan_id",Value(plan_id));
        task.emplace_back("request_identity",Value(request_identity));
        Object receipt{{"offer_id",Value(ticket)},{"plan_id",Value(plan_id)},{"source",source},
            {"decision",Value("pending")},{"submitted_at",Value(CurrentIso8601Utc())}};
        if (!brief_id.empty()) {
            receipt.emplace_back("brief_id",Value(brief_id));
            receipt.emplace_back("brief_owner",Value(Str(brief,"owner")));
        }
        task.emplace_back("offer",Value(std::move(receipt)));
        const auto scope=offer_scope(source);
        const auto baseline=Value(Object{{"source",source},{"base_id",Value(base)}});
        const auto offer_body=Value(Object{{"proposal",definition},{"plan_id",Value(plan_id)},
            {"preview_id",Value(Str(preview,"preview_id"))},{"operations",Value(plan.operations)},
            {"provider",actor.ToValue()},{"models",Value(plan.revisions)}});
        if (!package::adoption::Track(wb_.Policies(),scope,"creator_proposal",ticket,baseline,offer_body,
                charge.advanced,error)) return Failure(409,error,"policy_rejected");
        const auto candidate=package::adoption::Candidate(scope,"creator_proposal",ticket);
        if (wb_.Policies().GetCandidate(candidate)) summary.emplace_back("candidate_id",Value(candidate.id));
        auto tracked=task_tool(scope,"worldloom_create_task",std::move(task),offer_key);
        if (!tracked.Succeeded() || !tracked.data) {
            (void)package::adoption::Retire(wb_.Policies(),scope,"creator_proposal",ticket);
            return TaskFailure(tracked);
        }
        package::PlatformTaskRecord record;
        if (!package::PlatformTaskRecord::FromValue(tracked.data->value,record))
            return Failure(500,"任务服务没有返回有效的提议任务","task_failed");
        summary.emplace_back("task_id",Value(record.task_ref.id));
        summary.emplace_back("plan_revision",Value(std::to_string(record.plan_revision)));
        auto terms=authoring::DefinitionDelta::Preconditions(baseline_definition,definition);
        Value info(std::move(summary));
        {
            std::lock_guard lock(planning_mutex_);
            if (!brief_id.empty()) {
                const auto thread=authoring_briefs_.find(brief_id);
                if (thread==authoring_briefs_.end() || thread->second!=brief)
                    return Failure(409,"需求已改变","brief_changed");
                auto& fields=std::get<Object>(thread->second.data);
                u64 revision{};
                (void)sub_detail::ReadU64Json(brief,"revision",revision);
                studio_detail::UpsertField(fields,"status",Value("review"));
                studio_detail::UpsertField(fields,"offer_id",Value(ticket));
                studio_detail::UpsertField(fields,"revision",Value(FormatRevisionU64(revision+1)));
                studio_detail::UpsertField(fields,"updated_at",Value(CurrentIso8601Utc()));
            }
            authoring_offers_.try_emplace(ticket,AuthoringOffer{actor,info,definition,source,groups,std::move(assessment),std::move(terms)});
        }
        std::string storage_error;
        if (!config_.data_dir.empty() && !SaveAllToDirectory(config_.data_dir,&storage_error))
            return Failure(503,storage_error,"persistence_failed");
        if (!brief_id.empty()) WakeReaders("brief/"+brief_id,0,0,true);
        notify_source("offer_created",source);
        out.emplace_back("offer",std::move(info));
        out.emplace_back("receipt",record.offer);
    }
    if (!charge.reservation.empty()) {
        out.emplace_back("reservation_id",Value(charge.reservation));
        out.emplace_back("charged_steps",sub_detail::DecU64(charge.advanced));
    }
    out.emplace_back("plan_id",Value(plan_id));
    out.emplace_back("base_id",Value(base));
    out.emplace_back("operations",Value(std::move(plan.operations)));
    if (measurements) out.emplace_back("measurements",measurements->Result());
    out.emplace_back("change_set",delta);
    if (Member(request,"rehearsals")) out.emplace_back("rehearsals",groups);
    out.emplace_back("execution_order",Value(std::move(plan.dependencies)));
    out.emplace_back("model_versions",Value(std::move(plan.revisions)));
    out.emplace_back("source",std::move(source));
    return {200,std::move(preview),{},{}};
}

} // namespace worldloom::apps
