#include <worldloom/core/operation_progress.hpp>
#include <worldloom/package/agent_extension_service.hpp>
#include <worldloom/package/objective.hpp>
#include <worldloom/package/objective_adoption.hpp>
#include <worldloom/package/adoption_proposal.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <iomanip>
#include <utility>
#include <sstream>

namespace worldloom::package {

namespace {

[[nodiscard]] core::u64 Fnv1a64(std::string_view text) noexcept {
    core::u64 h = 14695981039346656037ULL;
    for (const char c : text) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ULL;
    }
    return h == 0 ? 1ULL : h;
}

[[nodiscard]] bool ReadU64Flex(const core::Value& obj, std::string_view key, std::uint64_t& out) {
    std::string s;
    if (core::common_detail::ReadString(obj, key, s)) {
        return core::ParseRevisionU64(s, out);
    }
    if (const auto* v = core::Member(obj, key)) {
        if (const auto* d = std::get_if<core::Decimal>(&v->data)) {
            return core::ParseJsonInteger(d->text, out);
        }
    }
    return false;
}

[[nodiscard]] bool ReadI64Flex(const core::Value& obj, std::string_view key, std::int64_t& out) {
    std::string s;
    if (core::common_detail::ReadString(obj, key, s)) {
        return AuthoringWorkbenchService::ParseSignedI64(s, out);
    }
    if (const auto* v = core::Member(obj, key)) {
        if (const auto* d = std::get_if<core::Decimal>(&v->data)) {
            return core::ParseJsonInteger(d->text, out);
        }
    }
    return false;
}

[[nodiscard]] core::Value PropertyToJsonValue(const kernel::PropertyValue& pv) {
    switch (pv.Kind()) {
        case kernel::PropertyValueKind::BOOLEAN:
            return core::Value{std::get<bool>(pv.StorageValue())};
        case kernel::PropertyValueKind::SIGNED_INTEGER:
            return core::Value{std::to_string(std::get<core::i64>(pv.StorageValue()))};
        case kernel::PropertyValueKind::UNSIGNED_INTEGER:
            return core::Value{std::to_string(std::get<core::u64>(pv.StorageValue()))};
        case kernel::PropertyValueKind::REAL: {
            std::ostringstream oss;
            oss << std::setprecision(std::numeric_limits<double>::max_digits10) << std::get<double>(pv.StorageValue());
            return core::Value{oss.str()};
        }
        case kernel::PropertyValueKind::TEXT:
            return core::Value{std::get<std::string>(pv.StorageValue())};
        default:
            return core::Value{};
    }
}

} // namespace

void PlatformTaskRecord::DecideCompletion() {
    using namespace core;
    if (!completion || state!="completed" || program.empty() || results.size()!=program.size()) return;
    if (!std::holds_alternative<Value::Object>(outcome.data)) outcome=Value(Value::Object{});
    auto& status=std::get<Value::Object>(outcome.data);
    const bool achieved=TaskProgram::Fulfilled(*completion,results,status);
    status.emplace_back("completion_id",Value(completion_id));
    status.emplace_back("satisfied",Value(achieved));
    if (!achieved) {
        state="unmet";
        problem="计划已经执行，交付物或任务完成条件仍有缺项";
    }
}

bool PlatformTaskRecord::BeginRound(std::string& error) {
    using namespace core;
    if (!repeat) return true;
    Value next;
    if (!TaskProgram::Memory(*repeat,nullptr,{},next,error)) return false;
    round_input=Value(Value::Object{{"number",Value(Decimal{"1"})},{"values",std::move(next)}});
    return true;
}

bool PlatformTaskRecord::EndRound() {
    using namespace core;
    if (!repeat || program.empty() || program.size()!=results.size()) return false;
    const auto start=TaskProgram::StartAt(*repeat,program);
    const auto limit=TaskProgram::Limit(*repeat);
    const auto index=rounds.size()+1;
    const auto* until=Member(*repeat,"until");
    Value comparisons;
    const bool criteria=!until || TaskProgram::Evaluate(*until,nullptr,results,comparisons);
    const bool exhausted=index>=limit;
    Value::Object status{{"number",Value(Decimal{FormatRevisionU64(index)})},
        {"plan_revision",Value(FormatRevisionU64(plan_revision))},
        {"executor",Executor().ToValue()},{"at",Value(CurrentIso8601Utc())}};
    const auto* convergence=Member(*repeat,"convergence");
    const auto* prior=Member(round_input,"values");
    Value next;
    bool converged=true;
    if (convergence) {
        if (!prior || !TaskProgram::Memory(*repeat,&results,*prior,next,problem) ||
            !TaskProgram::Converged(*convergence,*Member(*repeat,"carry"),*prior,next,results,rounds,status,converged,problem)) {
            state="blocked";
            if (problem.empty()) problem="联合求值无法取得本轮误差";
            return false;
        }
    }
    const bool has_goal=until || convergence;
    const bool achieved=has_goal && converged && criteria;
    if (has_goal) status.emplace_back("met",Value(achieved));
    if (achieved || exhausted) {
        if (until) status.emplace_back("until",std::move(comparisons));
        status.emplace_back("stopped_by",Value(achieved?(convergence?"convergence":"objective"):"max_rounds"));
        outcome=Value(std::move(status));
        state=!has_goal || achieved?"completed":"unmet";
        if (state=="unmet") problem="达到轮次上限，结束条件仍未满足";
        return false;
    }
    if (start>=program.size() || !prior || (!convergence && !TaskProgram::Memory(*repeat,&results,*prior,next,problem))) {
        state="blocked";
        if (problem.empty()) problem="无法确定下一轮的起始输入";
        return false;
    }
    Value::Array references;
    for (auto i=start;i<results.size();++i) {
        Value::Object item;
        for (const auto* key:{"id","state","operation","run_key"})
            if (const auto* value=Member(results[i],key)) item.emplace_back(key,*value);
        references.emplace_back(std::move(item));
    }
    status.emplace_back("steps",Value(std::move(references)));
    const auto digest=[](const Value& data) {
        std::string identity;
        if (CanonicalJsonSha256Hex(data,identity)!=JsonError::NONE) return Value{};
        return Value(std::move(identity));
    };
    status.emplace_back("input_id",digest(*prior));
    status.emplace_back("output_id",digest(next));
    rounds.emplace_back(std::move(status));
    round_input=Value(Value::Object{{"number",Value(Decimal{FormatRevisionU64(index+1)})},{"values",std::move(next)}});
    outcome={};
    results.resize(start);
    evaluation={};
    active_step.clear();
    run_key.clear();
    run_parent.reset();
    return true;
}

core::Value PlatformTaskRecord::ToValue() const {
    core::Value::Object o;
    core::common_detail::PutField(o, "task_ref", task_ref.ToValue());
    core::common_detail::PutField(o,"creator",creator.ToValue());
    if (assigned_to) o.emplace_back("assigned_to",assigned_to->ToValue());
    if (nominee) o.emplace_back("nominee",nominee->ToValue());
    if (!handoffs.empty()) o.emplace_back("handoffs",core::Value(handoffs));
    if (!operation_key.empty()) core::common_detail::PutField(o,"operation_key",core::Value(operation_key));
    if (!plan_id.empty()) core::common_detail::PutField(o,"plan_id",core::Value(plan_id));
    if (core::Member(offer,"offer_id")) o.emplace_back("offer",offer);
    if (!request_identity.empty()) core::common_detail::PutField(o,"request_identity",core::Value(request_identity));
    core::common_detail::PutField(o, "title", core::Value{title});
    core::common_detail::PutField(o, "intent", core::Value{intent});
    core::common_detail::PutField(o, "state", core::Value{state});
    core::common_detail::PutField(o, "plan_revision", core::Value{core::FormatRevisionU64(plan_revision)});
    core::common_detail::PutField(o, "plan_steps", core::op_detail::ToStringArray(plan_steps));
    if (scope) o.emplace_back("scope",scope->ToValue());
    if (!program.empty()) {
        o.emplace_back("program",core::Value(program));
        o.emplace_back("results",core::Value(results));
        if (repeat) {
            o.emplace_back("repeat",*repeat);
            o.emplace_back("round_input",round_input);
            o.emplace_back("rounds",core::Value(rounds));
        }
        if (completion) {
            o.emplace_back("completion",*completion);
            o.emplace_back("completion_id",core::Value(completion_id));
        }
        o.emplace_back("dispatched",core::Value(core::FormatRevisionU64(dispatched)));
        if (!changes.empty()) o.emplace_back("changes",core::Value(changes));
        if (!action_requests.empty()) o.emplace_back("action_requests",core::Value(action_requests));
        if (interrupt_pending) o.emplace_back("interrupt_pending",core::Value(true));
        if (std::holds_alternative<core::Value::Object>(outcome.data)) o.emplace_back("outcome",outcome);
        if (!active_step.empty()) o.emplace_back("active_step",core::Value(active_step));
        if (!problem.empty()) o.emplace_back("problem",core::Value(problem));
        if (!run_key.empty()) o.emplace_back("run_key",core::Value(run_key));
        if (run_parent) o.emplace_back("run_parent",run_parent->ToValue());
        if (execution_operation) o.emplace_back("execution_operation",execution_operation->ToValue());
        if (progress) o.emplace_back("progress",progress->ToValue());
        if (awaiting) o.emplace_back("awaiting",core::Value(core::Value::Object{
            {"instance"==awaiting->task.kind?"instance":awaiting->task.kind=="model_task"?"model_task":"collaboration",awaiting->task.ToValue()},{"context",awaiting->context.ToValue()},
            {"remaining",core::Value(core::FormatRevisionU64(awaiting->remaining))},{"next_round",core::Value(awaiting->next_round)}}));
        if (std::holds_alternative<core::Value::Object>(evaluation.data)) o.emplace_back("evaluation",evaluation);
        if (!candidate_id.empty()) {
            o.emplace_back("candidate_id",core::Value(candidate_id));
            o.emplace_back("pending_result",pending_result);
        }
        if (!reviews.empty()) o.emplace_back("reviews",core::Value(reviews));
    }
    if (budget_ref) core::common_detail::PutField(o, "budget_ref", budget_ref->ToValue());
    if (world_ref) core::common_detail::PutField(o, "world_ref", world_ref->ToValue());
    core::common_detail::PutField(o, "updated_at", core::Value{updated_at});
    return core::common_detail::MakeObject(std::move(o));
}

bool PlatformTaskRecord::FromValue(const core::Value& v, PlatformTaskRecord& out) {
    PlatformTaskRecord r;
    if (!core::common_detail::ReadStruct(v, "task_ref", r.task_ref) ||
        !core::common_detail::ReadString(v, "title", r.title) ||
        !core::common_detail::ReadString(v, "intent", r.intent) ||
        !core::common_detail::ReadString(v, "state", r.state) ||
        !ReadU64Flex(v, "plan_revision", r.plan_revision) ||
        !core::op_detail::ReadStringArray(v, "plan_steps", r.plan_steps)) {
        return false;
    }
    if (!core::common_detail::ReadStruct(v,"creator",r.creator) || !core::common_detail::ReadOptStruct(v,"scope",r.scope)) return false;
    if (!core::common_detail::ReadOptStruct(v,"assigned_to",r.assigned_to) ||
        !core::common_detail::ReadOptStruct(v,"nominee",r.nominee)) return false;
    if (const auto* history=core::Member(v,"handoffs")) {
        const auto* events=std::get_if<core::Value::Array>(&history->data);
        if (!events) return false;
        r.handoffs=*events;
    }
    if ((r.assigned_to || r.nominee) && (r.handoffs.empty() || !core::Member(v,"program") ||
        (r.nominee && (*r.nominee==r.Executor() || r.nominee->authority!=r.creator.authority)) ||
        (r.assigned_to && r.assigned_to->authority!=r.creator.authority))) return false;
    if (const auto* program=core::Member(v,"program")) {
        std::string error;
        const auto* repeat=core::Member(v,"repeat");
        if (!r.scope || !TaskProgram::Read(*program,r.program,error,repeat,bool(r.scope->instance))) return false;
        if (core::Member(v,"dispatched") && !ReadU64Flex(v,"dispatched",r.dispatched)) return false;
        if (const auto* actions=core::Member(v,"action_requests")) {
            const auto* rows=std::get_if<core::Value::Array>(&actions->data);
            if (!rows) return false;
            for (const auto& row:*rows) {
                core::CommonResourceRef source;
                if (!core::common_detail::ReadStruct(row,"operation",source) || source.kind!="operation" ||
                    source.authority!=r.task_ref.authority || TaskProgram::Text(row,"action_id").empty() ||
                    TaskProgram::Text(row,"stage").empty()) return false;
            }
            r.action_requests=*rows;
        }
        if (core::Member(v,"interrupt_pending") && !core::common_detail::ReadBool(v,"interrupt_pending",r.interrupt_pending)) return false;
        if (const auto* edited=core::Member(v,"changes")) {
            const auto* items=std::get_if<core::Value::Array>(&edited->data);
            if (!items) return false;
            r.changes=*items;
        }
        if (const auto* contract=core::Member(v,"completion")) {
            if (!TaskProgram::Completion(*contract,r.program,r.dispatched,error) ||
                !core::ComputeValueContentId(*contract,r.completion_id) ||
                r.completion_id!=TaskProgram::Text(v,"completion_id")) return false;
            r.completion=*contract;
        }
        if (const auto* final=core::Member(v,"outcome")) r.outcome=*final;
        if (repeat) {
            const auto* history=core::Member(v,"rounds");
            const auto* entries=history?std::get_if<core::Value::Array>(&history->data):nullptr;
            const auto* input=core::Member(v,"round_input");
            core::u64 number{};
            if (!entries || entries->size()>=TaskProgram::Limit(*repeat) || !input ||
                !ReadU64Flex(*input,"number",number) || number!=entries->size()+1 ||
                !core::Member(*input,"values") || !std::holds_alternative<core::Value::Object>(core::Member(*input,"values")->data))
                return false;
            r.repeat=*repeat;
            r.round_input=*input;
            r.rounds=*entries;
        }
        const auto* data=core::Member(v,"results");
        const auto* rows=data ? std::get_if<core::Value::Array>(&data->data) : nullptr;
        if (!rows || rows->size()>r.program.size()) return false;
        for (std::size_t i=0;i<rows->size();++i)
            if (TaskProgram::Text((*rows)[i],"id")!=TaskProgram::Text(r.program[i],"id") || !core::Member((*rows)[i],"value"))
                return false;
        r.results=*rows;
        (void)core::common_detail::ReadString(v,"active_step",r.active_step);
        (void)core::common_detail::ReadString(v,"run_key",r.run_key);
        (void)core::common_detail::ReadString(v,"problem",r.problem);
        if (!core::common_detail::ReadOptStruct(v,"run_parent",r.run_parent) ||
            !core::common_detail::ReadOptStruct(v,"execution_operation",r.execution_operation)) return false;
        if (const auto* wait=core::Member(v,"awaiting")) {
            auto& item=r.awaiting.emplace();
            const bool instance=core::Member(*wait,"instance")!=nullptr;
            const bool collaboration=core::Member(*wait,"collaboration")!=nullptr;
            if (r.state!="waiting" || !r.execution_operation || r.results.size()>=r.program.size() || !r.scope ||
                !core::common_detail::ReadStruct(*wait,instance?"instance":collaboration?"collaboration":"model_task",item.task) ||
                !core::common_detail::ReadStruct(*wait,"context",item.context) || item.context.scope!=*r.scope ||
                !ReadU64Flex(*wait,"remaining",item.remaining) || !item.remaining || item.remaining>(r.repeat?4096u:32u)) return false;
            const auto& next=r.program[r.results.size()];
            const auto tool=TaskProgram::Text(next,"tool");
            if (instance) {
                if (core::Member(*wait,"next_round") && !core::common_detail::ReadBool(*wait,"next_round",item.next_round)) return false;
                if (!r.scope->instance || item.task!=*r.scope->instance) return false;
                if (item.next_round) {
                    if (!r.repeat || TaskProgram::Text(*r.repeat,"trigger")!="world_change" ||
                        TaskProgram::StartAt(*r.repeat,r.program)!=r.results.size()) return false;
                } else if (!core::Member(next,"accept") || !TaskProgram::WatchesInstance(tool)) return false;
            } else if (collaboration) {
                core::Value arguments;
                std::string reason;
                if (!core::Member(next,"accept") || item.task.id.empty() ||
                    !TaskProgram::Input(next,r.results,arguments,reason,r.repeat?&r.round_input:nullptr) ||
                    item.task.kind!=TaskProgram::Collaboration(tool,arguments) ||
                    item.task.id!=TaskProgram::Text(arguments,item.task.kind+"_id") ||
                    item.task.authority!=r.scope->project.authority) return false;
            } else if (tool!="worldloom_get_model_task" || item.task.kind!="model_task") return false;
        }
        if (const auto* value=core::Member(v,"evaluation")) r.evaluation=*value;
        if (const auto* value=core::Member(v,"reviews")) {
            const auto* items=std::get_if<core::Value::Array>(&value->data);
            if (!items) return false;
            r.reviews=*items;
        }
        if (const auto* value=core::Member(v,"pending_result")) {
            if (r.results.size()>=r.program.size() || !core::common_detail::ReadString(v,"candidate_id",r.candidate_id) ||
                r.candidate_id.empty() || !core::Member(*value,"value") ||
                TaskProgram::Text(*value,"id")!=TaskProgram::Text(r.program[r.results.size()],"id")) return false;
            r.pending_result=*value;
        } else if (r.state=="review") return false;
    }
    (void)core::common_detail::ReadString(v,"operation_key",r.operation_key);
    (void)core::common_detail::ReadString(v,"plan_id",r.plan_id);
    if (const auto* offer_state=core::Member(v,"offer")) {
        const auto decision=TaskProgram::Text(*offer_state,"decision");
        if (r.plan_id.empty() || TaskProgram::Text(*offer_state,"plan_id")!=r.plan_id ||
            TaskProgram::Text(*offer_state,"offer_id").empty() || !core::Member(*offer_state,"source") ||
            (decision=="accepted"?r.state!="completed":decision=="pending"?r.state!="planned":
                (decision!="declined" && decision!="withdrawn") || r.state!="cancelled")) return false;
        r.offer=*offer_state;
    }
    (void)core::common_detail::ReadString(v,"request_identity",r.request_identity);
    (void)core::common_detail::ReadOptStruct(v, "budget_ref", r.budget_ref);
    (void)core::common_detail::ReadOptStruct(v, "world_ref", r.world_ref);
    (void)core::common_detail::ReadString(v, "updated_at", r.updated_at);
    out = std::move(r);
    return true;
}

std::optional<PlatformTaskRecord> AgentExtensionWorkbench::FindOfferTask(std::string_view ticket) const {
    if (ticket.empty()) return std::nullopt;
    std::lock_guard guard(mutex_);
    for (const auto& [_,record]:platform_tasks_)
        if (!record.plan_id.empty() && TaskProgram::Text(record.offer,"offer_id")==ticket) return record;
    return std::nullopt;
}

std::optional<PlatformTaskRecord> AgentExtensionWorkbench::FindTaskForRequest(
        const core::CommonPrincipalRef& creator,std::string_view key) const {
    if (key.empty()) return std::nullopt;
    std::lock_guard guard(mutex_);
    for (const auto& [_,record]:platform_tasks_)
        if (record.creator==creator && record.operation_key==key) return record;
    return std::nullopt;
}


std::shared_ptr<PlatformTaskRecord::InstancePulse> AgentExtensionWorkbench::WatchInstance(const std::string& key) {
    std::lock_guard guard(signal_mutex_);
    auto& slot=instance_signals_[key];
    auto pulse=slot.lock();
    if (!pulse) {
        pulse=std::make_shared<PlatformTaskRecord::InstancePulse>();
        slot=pulse;
    }
    return pulse;
}

// Called with the world locked. Never acquire the workbench lock here.
// Register before the read so a concurrent commit cannot be missed.
bool AgentExtensionWorkbench::SignalInstance(const std::string& instance,core::u64 revision,core::i64 time,bool force) {
    std::lock_guard guard(signal_mutex_);
    const auto found=instance_signals_.find(instance);
    if (found==instance_signals_.end()) return false;
    const auto pulse=found->second.lock();
    if (!pulse) {instance_signals_.erase(found);return false;}
    const auto boundary=std::make_pair(revision,time);
    if (!force && pulse->boundary==boundary) return false;
    pulse->boundary=boundary;
    pulse->generation.fetch_add(1);
    return !signal_pending_.exchange(true);
}

void AgentExtensionWorkbench::ProcessSignals() {
    std::lock_guard guard(mutex_);
    signal_pending_.store(false);
    QueueReadyProgramsLocked();
}

void AgentExtensionWorkbench::ResumeReadyPrograms() {
    std::lock_guard guard(mutex_);
    programs_stopping_=false;
    QueueReadyProgramsLocked();
}

void AgentExtensionWorkbench::QueueReadyProgramsLocked() {
    using namespace core;
    const auto dispatch=external_bindings_.dispatch_task;
    if (programs_stopping_ || !dispatch) return;
    for (auto& [ref,record]:platform_tasks_) {
        if (!record.awaiting || record.state!="waiting" || !record.execution_operation ||
            !record.scope || queued_resumes_.contains(ref)) continue;
        auto& wait=*record.awaiting;
        if (wait.task.kind!="model_task") {
            if (wait.next_round && !wait.signal) {
                wait.signal=WatchInstance(wait.task.id);
                wait.observed=wait.signal->generation.load();
                continue;
            }
            if (wait.signal && wait.signal->generation.load()==wait.observed &&
                (!wait.criterion || wait.criterion->generation.load()==wait.seen_criterion)) continue;
        } else {
            const auto child=model_tasks_.find(wait.task);
            if (child==model_tasks_.end() || child->second.scope!=record.scope || child->second.requester!=record.Executor()) continue;
            if (child->second.status!="completed" || !child->second.adopted || !child->second.adopted_result) {
                if (child->second.status=="cancelled" || child->second.status=="rejected") {
                    record.state="blocked";
                    record.awaiting.reset();
                    record.problem="所等的计算已终止，请调整计划";
                    record.updated_at=CurrentIso8601Utc();
                    const auto directory=wb_.PersistenceDirectory();
                    if (!directory.empty()) (void)SaveExtensionStateLocked(directory);
                }
                continue;
            }
        }
        const auto origin=*record.execution_operation;
        const auto identity=record.Executor();
        const auto revision=record.plan_revision;
        const auto index=record.results.size();
        const auto id=ref;
        queued_resumes_.insert(id);
        bool accepted=false;
        try {
            accepted=dispatch([this,id,identity,origin,revision,index] {
                std::unique_lock guard(mutex_);
                const auto pending=[&]() -> PlatformTaskRecord* {
                    const auto it=platform_tasks_.find(id);
                    if (it==platform_tasks_.end()) return nullptr;
                    auto& job=it->second;
                    if (job.Executor()!=identity || job.plan_revision!=revision || job.execution_operation!=origin ||
                        job.results.size()!=index || job.state!="waiting" || !job.awaiting) return nullptr;
                    return &job;
                };
                const auto* task=pending();
                if (!task || programs_stopping_) {
                    queued_resumes_.erase(id);
                    if (!programs_stopping_) QueueReadyProgramsLocked();
                    return;
                }
                if (task->awaiting->task.kind!="model_task" && !task->awaiting->next_round) {
                    auto pulse=task->awaiting->signal;
                    if (!pulse) pulse=WatchInstance(TaskProgram::SignalKey(task->awaiting->task));
                    const auto generation=pulse->generation.load();
                    std::shared_ptr<PlatformTaskRecord::InstancePulse> criterion;
                    core::u64 seen_criterion{};
                    const auto step=task->program[index];
                    const auto tool=TaskProgram::Text(step,"tool");
                    const auto* condition=Member(step,"accept");
                    const auto invoke=external_bindings_.task_step;
                    Value arguments,response_value,assessment;
                    std::string issue;
                    bool received=false;
                    if (condition && invoke && TaskProgram::Input(step,task->results,arguments,issue,task->repeat?&task->round_input:nullptr)) {
                        auto request=task->awaiting->context;
                        if (tool=="worldloom_evaluate_objective" && Member(arguments,"active_id")) {
                            criterion=WatchInstance(adoption::ObjectiveRevision::Key(request.scope,TaskProgram::Text(arguments,"active_id")));
                            seen_criterion=criterion->generation.load();
                        }
                        request.parent_operation=origin;
                        request.business_key.reset();
                        auto cancel=std::make_shared<std::atomic_bool>(false);
                        guard.unlock();
                        try {received=invoke(identity,request,tool,std::move(arguments),cancel,response_value,issue);}
                        catch (const std::exception& exception) {issue=exception.what();}
                        catch (...) {issue="未能读取目标实例";}
                        guard.lock();
                    }
                    auto* watched=pending();
                    if (watched && !programs_stopping_ && criterion && criterion->generation.load()!=seen_criterion) {
                        watched->awaiting->criterion=std::move(criterion);
                        watched->awaiting->seen_criterion=seen_criterion;
                        queued_resumes_.erase(id);
                        QueueReadyProgramsLocked();
                        return;
                    }
                    if (!watched || programs_stopping_ || !received) {
                        if (watched && !programs_stopping_) {
                            watched->state="blocked";
                            watched->problem=issue.empty()?"读取条件所需的实例或权限已变化":std::move(issue);
                            watched->awaiting.reset();
                            watched->updated_at=CurrentIso8601Utc();
                            const auto directory=wb_.PersistenceDirectory();
                            if (!directory.empty()) (void)SaveExtensionStateLocked(directory);
                        }
                        queued_resumes_.erase(id);
                        QueueReadyProgramsLocked();
                        return;
                    }
                    bool met{},final_sample{},changed{};
                    const bool valid=TaskProgram::Assess(step,watched->results,response_value,watched->evaluation,
                                                         assessment,met,final_sample,changed,issue);
                    if (!valid || (!met && !final_sample)) {
                        const bool window=Member(step,"window")!=nullptr;
                        if (!valid) {
                            watched->state="blocked";
                            watched->problem=std::move(issue);
                            watched->awaiting.reset();
                        } else {
                            if (!window || changed) {
                                auto& fields=std::get<Value::Object>(assessment.data);
                                fields.emplace_back("id",Value(TaskProgram::Text(step,"id")));
                                fields.emplace_back("plan_revision",Value(FormatRevisionU64(watched->plan_revision)));
                                watched->evaluation=std::move(assessment);
                            }
                            watched->awaiting->signal=std::move(pulse);
                            watched->awaiting->observed=generation;
                            watched->awaiting->criterion=std::move(criterion);
                            watched->awaiting->seen_criterion=seen_criterion;
                        }
                        if (!valid || !window || changed) watched->updated_at=CurrentIso8601Utc();
                        if (!valid || changed) {
                            const auto directory=wb_.PersistenceDirectory();
                            if (!directory.empty() && !SaveExtensionStateLocked(directory)) {
                                watched->state="blocked";
                                watched->problem="无法保存持续观察的取样进度";
                                watched->awaiting.reset();
                            }
                        }
                        queued_resumes_.erase(id);
                        QueueReadyProgramsLocked();
                        return;
                    }
                    // Re-read in the resumed operation with current permissions.
                    task=watched;
                }
                auto context=task->awaiting->context;
                context.business_key="resume-"+origin.id+"-"+FormatRevisionU64(index);
                context.parent_operation=origin;
                const Value input(Value::Object{{"task",id.ToValue()},{"command",Value("resume")},
                    {"expected_plan_revision",Value(FormatRevisionU64(revision))},{"continue_on_result",Value(true)},
                    {"after_operation",origin.ToValue()},{"max_steps",Value(FormatRevisionU64(task->awaiting->remaining))}});
                const Value envelope(Value::Object{{"contract_version",Value("1")},{"context",context.ToValue()},{"input",input}});
                const auto notify=external_bindings_.notify_operation;
                CommonToolResult response;
                guard.unlock();
                try {
                    response=InvokeToolValue("worldloom_control_task",envelope,identity,CurrentIso8601Utc());
                } catch (const std::exception& e) {
                    response.error=CommonServiceError::Make(ServiceErrorCode::WL_EXECUTION_FAILED,"dispatch",e.what(),{id});
                } catch (...) {
                    response.error=CommonServiceError::Make(ServiceErrorCode::WL_EXECUTION_FAILED,"dispatch","无法继续当前计划",{id});
                }
                guard.lock();
                queued_resumes_.erase(id);
                if (auto* stalled=pending();stalled && !programs_stopping_) {
                    stalled->state="blocked";
                    stalled->awaiting.reset();
                    stalled->problem=response.error?response.error->reason:"续办回执未推进当前步骤，请查看操作";
                    stalled->updated_at=CurrentIso8601Utc();
                    const auto directory=wb_.PersistenceDirectory();
                    if (!directory.empty()) (void)SaveExtensionStateLocked(directory);
                }
                QueueReadyProgramsLocked();
                guard.unlock();
                if (notify && response.operation) notify(*response.operation);
            });
        } catch (...) {accepted=false;}
        if (!accepted) {
            queued_resumes_.erase(id);
            // An active worker will drain the queue and revisit ready work.
            if (!programs_stopping_) record.problem="依赖项发生变化，正在等待可用执行位置";
            break;
        }
    }
}

void AgentExtensionWorkbench::PauseProgramExecution() {
    std::lock_guard guard(mutex_);
    programs_stopping_=true;
    for (auto& [id,signal]:executing_programs_) {
        signal->store(true);
        auto it=platform_tasks_.find(id);
        if (it!=platform_tasks_.end() && it->second.state=="running") it->second.state="pausing";
    }
}

core::CommonToolResult AgentExtensionWorkbench::ExecuteProgramLocked(PlatformTaskRecord& task,
    const core::CommonResourceRef& op_ref,const core::CommonPrincipalRef& principal,const core::CommonRequestContext& ctx,
    const std::shared_ptr<std::atomic_bool>& cancellation,core::u64 batch,bool continue_on_result,std::unique_lock<std::mutex>& lock) {
    using namespace core;
    const auto invoke=external_bindings_.task_step;
    const auto task_ref=task.task_ref;
    std::optional<OperationProgress> progress;
    if (task.progress) progress.emplace([target=task.progress](std::string_view phase,u64 count,u64 limit) {
        target->Update(phase,count,limit);
    });
    struct Running {
        std::map<CommonResourceRef,std::shared_ptr<std::atomic_bool>>& entries;
        const CommonResourceRef& key;
        ~Running(){entries.erase(key);}
    } running{executing_programs_,task_ref};
    const auto directory=wb_.PersistenceDirectory();
    for (u64 i=0;;++i) {
        if (task.results.size()==task.program.size()) {
            if (!task.repeat || !task.EndRound()) break;
            const auto trigger=TaskProgram::Text(*task.repeat,"trigger");
            if (cancellation->load() || task.state!="running") break;
            if (trigger=="world_change" && continue_on_result && ctx.scope.instance) {
                auto pulse=WatchInstance(ctx.scope.instance->id);
                const auto generation=pulse->generation.load();
                task.awaiting=PlatformTaskRecord::AwaitedResult{*ctx.scope.instance,ctx,batch,std::move(pulse),generation,true};
                task.state="waiting";
                task.problem="等待新的世界边界后开始第 "+FormatRevisionU64(task.rounds.size()+1)+" 轮";
                break;
            }
            if (trigger!="immediate" || i>=batch) break;
            if (!directory.empty() && !SaveExtensionStateLocked(directory)) {
                task.problem="当前轮次结束，无法写入下一轮的执行输入";
                break;
            }
        }
        if (i>=batch || cancellation->load()) break;
        const auto index=task.results.size();
        const auto step=task.program[index];
        const auto step_id=TaskProgram::Text(step,"id");
        const auto tool=TaskProgram::Text(step,"tool");
        Value args,guard_details;
        if (const auto* gate=Member(step,"when");gate && !TaskProgram::Evaluate(*gate,nullptr,task.results,guard_details)) {
            task.results.emplace_back(Value::Object{{"id",Value(step_id)},{"value",Value{}},{"state",Value("skipped")},
                {"when",std::move(guard_details)},{"plan_revision",Value(FormatRevisionU64(task.plan_revision))}});
            task.active_step.clear();
            task.run_key.clear();
            task.run_parent.reset();
            continue;
        }
        if (!TaskProgram::Input(step,task.results,args,task.problem,task.repeat?&task.round_input:nullptr)) break;
        std::optional<CommonResourceRef> imported;
        if (tool=="worldloom_get_task") {
            CommonResourceRef origin;
            if (!common_detail::ReadStruct(args,"task",origin))
                origin={wb_.Authority(),"task",TaskProgram::Text(args,"task_id")};
            const auto original=platform_tasks_.find(origin);
            if (original==platform_tasks_.end() || original->second.scope!=task.scope ||
                (task.creator!=original->second.creator && task.creator!=original->second.Executor()) ||
                original->second.state!="completed") {
                task.problem="任务发起人无法使用指定范围的交付物";
                break;
            }
            imported=origin;
        }
        if (task.run_key.empty()) task.run_key=task_ref.id+"-"+FormatRevisionU64(task.plan_revision)+"-"+
            (task.repeat?"r"+FormatRevisionU64(task.rounds.size()+1)+"-":"")+step_id;
        if (!task.run_parent) task.run_parent=op_ref;
        task.active_step=step_id;
        if (task.progress) task.progress->Update(step_id,0,0);
        task.updated_at=core::CurrentIso8601Utc();
        if (!directory.empty() && !SaveExtensionStateLocked(directory)) {
            task.problem="无法保存当前任务步骤";
            break;
        }
        auto child=ctx;
        child.business_key=task.run_key;
        child.parent_operation=task.run_parent;
        const auto collaboration=TaskProgram::Collaboration(tool,args);
        if (task.budget_ref && ((tool=="worldloom_authoring_agent" && collaboration.empty() && TaskProgram::Text(args,"op")!="synthesize") ||
            tool=="worldloom_request_model_task" || tool=="worldloom_request_world_advancement")) {
            if (const auto* value=Member(args,"budget_ref")) {
                if (*value!=task.budget_ref->ToValue()) {task.problem="步骤预算与任务预算不符";break;}
            } else std::get<Value::Object>(args.data).emplace_back("budget_ref",task.budget_ref->ToValue());
        }
        if (tool.starts_with("worldloom_authoring_") && tool!="worldloom_authoring_catalog" && collaboration.empty() &&
            !(tool=="worldloom_authoring_trial" && TaskProgram::Text(args,"op")=="receipt")) {
            auto& params=std::get<Value::Object>(args.data);
            std::erase_if(params,[](const auto& field){return field.first=="request_id";});
            params.emplace_back("request_id",Value(task.run_key));
        }
        if (TaskProgram::InputReview(step)) {
            auto intended=child;
            intended.parent_operation.reset();
            Value pending(Value::Object{{"id",Value(step_id)},{"phase",Value("input")},{"state",Value("proposed")},
                {"plan_revision",Value(FormatRevisionU64(task.plan_revision))},
                {"value",Value(Value::Object{{"executor",principal.ToValue()},{"tool",Value(tool)},
                    {"context",intended.ToValue()},{"arguments",args}})}});
            if (task.repeat) std::get<Value::Object>(pending.data).emplace_back("round",Value(FormatRevisionU64(task.rounds.size()+1)));
            std::string candidate;
            if (!ComputeValueContentId(Value(Value::Array{task_ref.ToValue(),step,pending}),candidate)) {
                task.problem="无法引用待执行的工具参数";
                break;
            }
            const auto decision=std::find_if(task.reviews.rbegin(),task.reviews.rend(),[&](const auto& entry) {
                return TaskProgram::Text(entry,"phase")=="input" && TaskProgram::Text(entry,"candidate_id")==candidate;
            });
            CommonPrincipalRef reviewer;
            const bool accepted=decision!=task.reviews.rend() && TaskProgram::Text(*decision,"decision")=="approve" &&
                common_detail::ReadStruct(*decision,"reviewer",reviewer) && !wb_.Authorization().ProposalsOnly(reviewer) &&
                wb_.Authorization().HasActiveGrant(reviewer,"world:publish",ctx.scope,CurrentIso8601Utc());
            if (!accepted) {
                task.candidate_id=std::move(candidate);
                task.pending_result=std::move(pending);
                task.state="review";
                task.problem.clear();
                task.run_parent.reset();
                break;
            }
        }
        bool watching=false;
        std::shared_ptr<PlatformTaskRecord::InstancePulse> signal;
        core::u64 observed{},seen_criterion{};
        std::shared_ptr<PlatformTaskRecord::InstancePulse> criterion;
        const bool window=Member(step,"window")!=nullptr;
        if (window && !ctx.scope.instance) {
            task.problem="持续观察需要明确的实例和分支";
            break;
        }
        if ((continue_on_result || window) && ctx.scope.instance && TaskProgram::WatchesInstance(tool) &&
            common_detail::ReadBool(step,"wait",watching) && watching) {
            const auto* query=Member(args,"query");
            const auto* body=query?Member(*query,"value"):nullptr;
            const auto* world=Member(args,"world");
            u64 requested{};
            if ((body && (Member(*body,"cursor") || Member(*body,"at_time") || Member(*body,"checkpoint_id"))) ||
                (tool=="worldloom_query_entity" && (Member(args,"at_time") || Member(args,"checkpoint_id"))) ||
                (ReadU64Flex(args,"revision",requested) && requested) ||
                (world && ReadU64Flex(*world,"revision",requested) && requested)) {
                task.problem="自动等待需要读取实例的当前边界";
                break;
            }
            if (continue_on_result) {
                signal=WatchInstance(ctx.scope.instance->id);
                observed=signal->generation.load();
                if (tool=="worldloom_evaluate_objective" && Member(args,"active_id")) {
                    criterion=WatchInstance(adoption::ObjectiveRevision::Key(ctx.scope,TaskProgram::Text(args,"active_id")));
                    seen_criterion=criterion->generation.load();
                }
            }
        }
        std::optional<CommonResourceRef> source_of_reply;
        if (continue_on_result && !collaboration.empty() && common_detail::ReadBool(step,"wait",watching) && watching) {
            const auto key=TaskProgram::Text(args,collaboration+"_id");
            if (key.empty()) {task.problem="缺少等待的提议或需求编号";break;}
            source_of_reply=CommonResourceRef{ctx.scope.project.authority,collaboration,key};
            signal=WatchInstance(TaskProgram::SignalKey(*source_of_reply));
            observed=signal->generation.load();
        }
        CommonResourceRef model_task;
        const bool follow=continue_on_result && tool=="worldloom_get_model_task" &&
            common_detail::ReadStruct(args,"model_task",model_task) && model_tasks_.contains(model_task) &&
            model_tasks_.at(model_task).requester==principal && model_tasks_.at(model_task).scope==ctx.scope;
        Value output;
        std::string error;
        bool done=false;
        if (cancellation->load() || task.state!="running") break;
        const auto cap=task.completion?TaskProgram::DispatchLimit(*task.completion):0;
        if (cap && task.dispatched>=cap) {
            task.problem="任务已达到工具调用上限";
            break;
        }
        ++task.dispatched;
        if (!directory.empty() && !SaveExtensionStateLocked(directory)) {
            --task.dispatched;
            task.problem="无法保存工具分派状态";
            break;
        }
        lock.unlock();
        try {done=invoke(principal,child,tool,std::move(args),cancellation,output,error);}
        catch (const std::exception& exception) {error=exception.what();}
        catch (...) {error="创作工具中断";}
        lock.lock();
        if (task.state=="running" && !cancellation->load() && signal && criterion && ctx.scope.instance &&
            criterion->generation.load()!=seen_criterion) {
            task.state="waiting";
            task.awaiting=PlatformTaskRecord::AwaitedResult{*ctx.scope.instance,ctx,batch-i,std::move(signal),observed,
                false,std::move(criterion),seen_criterion};
            task.run_key.clear();
            task.run_parent.reset();
            task.problem="目标版本已切换，将按生效的判据重新读取";
            break;
        }
        if (!done) {
            if (tool=="worldloom_get_model_task" && task.state=="running" && !cancellation->load() &&
                Member(output,"status") && TaskProgram::Text(output,"status")!="cancelled" &&
                TaskProgram::Text(output,"status")!="rejected") {
                task.state="waiting";
                if (follow) task.awaiting=PlatformTaskRecord::AwaitedResult{model_task,ctx,batch-i};
                task.run_parent.reset();
                task.run_key.clear();
                task.evaluation=Value(Value::Object{{"id",Value(step_id)},
                    {"status",Value(TaskProgram::Text(output,"status"))},{"received",Value(false)}});
            }
            if (task.awaiting) task.problem="等待已指定的计算结果，接收后自动继续";
            else if (!cancellation->load()) task.problem=error.empty() ? "步骤执行失败 "+step_id : error;
            break;
        }
        const auto* requirement=Member(step,"accept");
        Value evaluation;
        bool met{},final_sample{},changed{};
        if (!TaskProgram::Assess(step,task.results,output,task.evaluation,evaluation,met,final_sample,changed,task.problem))
            break;
        if (requirement && (!window || changed)) {
            auto& fields=std::get<Value::Object>(evaluation.data);
            fields.emplace_back("id",Value(step_id));
            fields.emplace_back("plan_revision",Value(FormatRevisionU64(task.plan_revision)));
            task.evaluation=evaluation;
        }
        bool wait=false;
        (void)common_detail::ReadBool(step,"wait",wait);
        if (!met && wait && !final_sample) {
            if (task.state!="running" || cancellation->load()) break;
            task.state="waiting";
            task.problem=window?"正在持续观察 "+step_id:"仍在等待 "+step_id+" 的目标条件";
            if (signal && source_of_reply) {
                task.awaiting=PlatformTaskRecord::AwaitedResult{*source_of_reply,ctx,batch-i,std::move(signal),observed};
                task.problem+=collaboration=="brief"?"，需求变化后自动读取":"，提议决定或编辑状态变化后自动读取";
            } else if (signal && ctx.scope.instance) {
                task.awaiting=PlatformTaskRecord::AwaitedResult{*ctx.scope.instance,ctx,batch-i,std::move(signal),observed,
                    false,std::move(criterion),seen_criterion};
                task.problem+="，实例变化后自动读取";
            }
            task.run_key.clear();
            task.run_parent.reset();
            break;
        }
        const bool selected=TaskProgram::Selectable(step,output,task.problem);
        if (!selected) met=false;
        Value::Object record{{"id",Value(step_id)},{"value",selected?TaskProgram::Result(step,output):std::move(output)},
            {"state",Value(met?"executed":"unmet")},{"executor",principal.ToValue()},{"run_key",Value(task.run_key)},
            {"plan_revision",Value(FormatRevisionU64(task.plan_revision))},{"operation",task.run_parent->ToValue()}};
        if (task.repeat) record.emplace_back("round",Value(FormatRevisionU64(task.rounds.size()+1)));
        if (imported) record.emplace_back("imported_task",imported->ToValue());
        if (requirement) record.emplace_back("accept",std::move(evaluation));
        if (Member(step,"when")) record.emplace_back("when",std::move(guard_details));
        if (met && TaskProgram::Text(step,"review")=="author" && task.state!="cancelling") {
            record.emplace_back("phase",Value("output"));
            task.pending_result=Value(std::move(record));
            if (!ComputeValueContentId(Value(Value::Array{task_ref.ToValue(),step,task.pending_result}),task.candidate_id)) {
                task.problem="无法引用待审阅的步骤结果";
                task.pending_result={};
                break;
            }
            task.state="review";
            break;
        }
        task.results.emplace_back(std::move(record));
        core::OperationProgress::Report("创作任务步骤",task.results.size(),task.program.size());
        task.active_step.clear();
        task.run_key.clear();
        task.run_parent.reset();
        if (!met && task.state!="cancelling") {
            task.state="unmet";
            if (task.problem.empty()) task.problem="步骤 "+step_id+" 已执行，结果未满足完成判据";
            break;
        }
        if (!directory.empty() && !SaveExtensionStateLocked(directory)) {
            task.problem="步骤已执行，结果暂时不能写入存储";
            break;
        }
        if (task.state!="running" || cancellation->load()) break;
    }
    if (task.state=="cancelling") {
        if (task.interruption) InterruptTaskActionsLocked(task,principal,lock);
        task.state="cancelled";
    }
    else if (task.repeat && (task.state=="running" || task.state=="pausing") && task.results.size()==task.program.size() && task.problem.empty()) {
        if (task.EndRound()) task.state="paused";
    }
    else if (task.state=="running" || task.state=="pausing") {
        if (!task.problem.empty()) task.state="blocked";
        else if (task.results.size()==task.program.size()) {
            const auto previous=std::find_if(task.results.rbegin(),task.results.rend(),[](const auto& row) {
                const auto status=TaskProgram::Text(row,"state");
                return status=="unmet" || status=="declined" || Member(row,"accept")!=nullptr;
            });
            const bool failed=previous!=task.results.rend() && (TaskProgram::Text(*previous,"state")=="unmet" ||
                TaskProgram::Text(*previous,"state")=="declined");
            task.state=failed?"unmet":"completed";
            if (failed) task.problem="需要继续评价尚未达到的目标";
        } else task.state="paused";
    }
    task.DecideCompletion();
    task.progress.reset();
    task.updated_at=core::CurrentIso8601Utc();
    const CommonTypedValue data{wb_.SchemaRefFor("TypedValue"),task.ToValue()};
    auto reply=StoreResultLocked(op_ref,task_ref,data);
    if (reply.Succeeded()) QueueReadyProgramsLocked();
    return reply;
}

void AgentExtensionWorkbench::BindPlatformServices(PlatformServiceBindings bindings) {
    std::lock_guard<std::mutex> lock(mutex_);
    external_bindings_ = bindings;
}

kernel::BranchAndAdoptionService& AgentExtensionWorkbench::Branches() {
    if (external_bindings_.branches != nullptr) return *external_bindings_.branches;
    if (!owned_branches_) owned_branches_ = std::make_unique<kernel::BranchAndAdoptionService>(wb_.Authority());
    return *owned_branches_;
}

kernel::HistoryAndRecomputeService& AgentExtensionWorkbench::History() {
    if (external_bindings_.history != nullptr) return *external_bindings_.history;
    if (!owned_history_) owned_history_ = std::make_unique<kernel::HistoryAndRecomputeService>(wb_.Authority());
    return *owned_history_;
}

kernel::EntityLifecycleAndTopologyService& AgentExtensionWorkbench::Lifecycle() {
    if (external_bindings_.lifecycle != nullptr) return *external_bindings_.lifecycle;
    if (!owned_lifecycle_) owned_lifecycle_ = std::make_unique<kernel::EntityLifecycleAndTopologyService>(wb_.Authority());
    return *owned_lifecycle_;
}

kernel::DataRetentionAndDisposalService& AgentExtensionWorkbench::Retention() {
    if (external_bindings_.retention != nullptr) return *external_bindings_.retention;
    if (!owned_retention_) owned_retention_ = std::make_unique<kernel::DataRetentionAndDisposalService>();
    return *owned_retention_;
}

observability::CryptographicAuditLedger& AgentExtensionWorkbench::AuditLedger() {
    if (external_bindings_.audit_ledger != nullptr) return *external_bindings_.audit_ledger;
    if (!owned_audit_ledger_) owned_audit_ledger_ = std::make_unique<observability::CryptographicAuditLedger>();
    return *owned_audit_ledger_;
}

std::vector<observability::AuditLogEntryPOD>& AgentExtensionWorkbench::AuditEntries() {
    if (external_bindings_.audit_entries != nullptr) return *external_bindings_.audit_entries;
    return owned_audit_entries_;
}

void AgentExtensionWorkbench::AppendAudit(observability::AuditOpcode opcode, core::u64 actor, core::u32 tick,
                                        std::span<const core::u8> payload) {
    std::lock_guard guard(audit_mutex_);
    auto& entries = AuditEntries();
    auto& ledger = AuditLedger();
    entries.emplace_back();
    entries.back() = ledger.AppendAuditLog(opcode, actor, tick, payload);
}

std::vector<observability::AuditLogEntryPOD> AgentExtensionWorkbench::SnapshotAudit() {
    std::lock_guard guard(audit_mutex_);
    return AuditEntries();
}

bool AgentExtensionWorkbench::RestoreAudit(std::vector<observability::AuditLogEntryPOD> entries) {
    std::lock_guard guard(audit_mutex_);
    if (!AuditLedger().Restore(entries)) return false;
    AuditEntries().swap(entries);
    return true;
}

core::Value AgentExtensionWorkbench::ClassVersions() const {
    std::lock_guard guard(mutex_);
    return class_versions_.List();
}

void AgentExtensionWorkbench::AppendAuditEntryLocked(
        observability::AuditOpcode opcode,
        std::string_view actor_subject,
        std::string_view payload_summary) {
    const std::span<const core::u8> payload(
        reinterpret_cast<const core::u8*>(payload_summary.data()), payload_summary.size());
    AppendAudit(opcode, Fnv1a64(actor_subject), static_cast<core::u32>(next_platform_seq_), payload);
}

core::CommonToolResult AgentExtensionWorkbench::DispatchPlatformMcpToolLocked(
        std::string_view tool_name,
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp,std::unique_lock<std::mutex>& lock,std::shared_ptr<std::atomic_bool> cancellation,
        TaskCall invocation) {
    auto auth_read = [&](std::string_view action, const core::CommonResourceRef& target,
                         core::CommonToolResult& denied_out) -> bool {
        const auto dec = wb_.Authorization().EvaluateAuthorization(
            core::CommonAuthorizationRequest{
                target, principal, std::string(action), {target},
                ctx.scope, ctx.purpose, std::string(tool_name), core::AuthorizationPhase::DELIVER},
            now_timestamp);
        if (dec.outcome != core::AuthorizationOutcome::ALLOWED) {
            denied_out.error = dec.error;
            return false;
        }
        return true;
    };

    auto complete_mutation = [&](const core::CommonResourceRef& op_ref,
                                 const core::CommonResourceRef& target_ref,
                                 core::Value payload) -> core::CommonToolResult {
        std::vector<core::CommonSnapshotRef> boundaries;
        core::CommonSnapshotRef boundary;
        if (target_ref.kind=="world" || target_ref.kind=="instance" || target_ref.kind=="branch") {
            core::u64 revision{};
            if (ReadU64Flex(payload,"source_revision",revision) || ReadU64Flex(payload,"revision",revision))
                boundaries.push_back({target_ref,core::FormatRevisionU64(revision)});
            else if (core::common_detail::ReadStruct(payload,"boundary",boundary) && boundary.resource==target_ref)
                boundaries.push_back(boundary);
        } else if (target_ref.kind=="world_draft") {
            if (core::common_detail::ReadStruct(payload,"draft",boundary) && boundary.resource==target_ref)
                boundaries.push_back(boundary);
            else if (const auto* draft=core::Member(payload,"draft");draft &&
                     core::common_detail::ReadStruct(*draft,"draft",boundary) && boundary.resource==target_ref)
                boundaries.push_back(boundary);
        }
        const core::CommonTypedValue data{wb_.SchemaRefFor("TypedValue"),std::move(payload)};
        return StoreResultLocked(op_ref,target_ref,data,{},std::move(boundaries));
    };

    auto fail_mutation = [&](const core::CommonResourceRef& op_ref,
                             core::ServiceErrorCode code,
                             std::string phase,
                             std::string msg,
                             std::vector<core::CommonResourceRef> targets = {}) -> core::CommonToolResult {
        core::CommonToolResult res;
        (void)wb_.Operations().TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(code, std::move(phase), std::move(msg), std::move(targets)),
            std::nullopt, {}, &res);
        return res;
    };

    const core::CommonResourceRef default_target =
        ctx.scope.world.value_or(ctx.scope.project);

    const auto read_world_snapshot = [&](const core::CommonResourceRef& world) {
        if (external_bindings_.hosted_snapshot) {
            const auto read = external_bindings_.hosted_snapshot;
            lock.unlock();
            auto snapshot = read(world, ctx.scope);
            lock.lock();
            if (snapshot || ctx.scope.instance || ctx.scope.branch) return snapshot;
        }
        return wb_.GetWorldKernelSnapshot(world);
    };
    std::optional<core::Value> resolved_call;
    const auto hosted_execution=[&](const core::CommonResourceRef* operation=nullptr) -> std::optional<core::CommonToolResult> {
        const auto dispatch=external_bindings_.hosted_execution;
        if (!dispatch) return std::nullopt;
        lock.unlock();
        try {
            auto answer=dispatch(tool_name,ctx,principal,resolved_call?*resolved_call:input,operation,cancellation);
            lock.lock();
            return answer;
        } catch (const std::exception& problem) {
            if (!lock.owns_lock()) lock.lock();
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_EXECUTION_FAILED,"execute",problem.what(),{default_target});
        }
    };
    const auto commit_execution=[&](const core::CommonResourceRef& op_ref,const core::CommonResourceRef& target)
            -> std::optional<core::CommonToolResult> {
        auto hosted=hosted_execution(&op_ref);
        if (!hosted) return std::nullopt;
        if (hosted->error) return fail_mutation(op_ref,hosted->error->code,hosted->error->phase,hosted->error->reason,{target});
        if (!hosted->data) return fail_mutation(op_ref,core::ServiceErrorCode::WL_EXECUTION_FAILED,"execute",
            "Execution did not produce an authoritative boundary",{target});
        return complete_mutation(op_ref,target,std::move(hosted->data->value));
    };

    // =========================================================================
    // Group B: Intent, tasks, objectives & resource budgets (8 tools)
    // =========================================================================
    const auto can_take=[&](const PlatformTaskRecord& task,const core::CommonPrincipalRef& subject) {
        const auto has=[&](const char* permission) {
            return wb_.Authorization().HasActiveGrant(subject,permission,ctx.scope,now_timestamp);
        };
        if (!task.scope || *task.scope!=ctx.scope || task.program.empty() || !task.plan_id.empty() ||
            subject.authority!=wb_.Authority() || subject.subject.empty() || subject.subject.starts_with("player:") ||
            !has("operation:read") || !has("task:manage") || (ctx.scope.instance && !has("world:query"))) return false;
        if (task.budget_ref && !has("budget:manage")) return false;
        for (std::size_t i=0;i<task.results.size();++i) {
            const auto tool=TaskProgram::Text(task.program[i],"tool");
            if (tool.starts_with("worldloom_authoring_") || tool.find("draft")!=tool.npos) {
                if (!has("draft:read")) return false;
            }
            if ((tool.find("extension")!=tool.npos || tool=="worldloom_register_model") && !has("extension:develop")) return false;
            if (tool.find("model_task")!=tool.npos && !has("model_task:request")) return false;
            if ((tool=="worldloom_query_world" || tool=="worldloom_query_entity" ||
                 tool=="worldloom_evaluate_objective" || tool=="worldloom_get_objective" || tool=="worldloom_list_objectives") && !has("world:query")) return false;
            if (tool=="worldloom_get_task" && TaskProgram::Text(task.results[i],"state")!="skipped") {
                core::CommonResourceRef reference;
                if (!core::common_detail::ReadStruct(task.results[i],"imported_task",reference)) return false;
                const auto source=platform_tasks_.find(reference);
                if (source==platform_tasks_.end() || source->second.scope!=task.scope ||
                    (source->second.creator!=subject && source->second.Executor()!=subject)) return false;
            }
            if ((tool=="worldloom_query_world" || tool=="worldloom_query_entity" || tool=="worldloom_evaluate_objective" ||
                 tool=="worldloom_get_objective" || tool=="worldloom_list_objectives") && has("world:query") &&
                !has("draft:edit") && wb_.Authorization().HasActiveGrant(task.Executor(),"draft:edit",ctx.scope,now_timestamp))
                return false;
        }
        return true;
    };
    const auto ready_to_transfer=[&](const PlatformTaskRecord& task) {
        if (!task.scope || task.program.empty() || !task.plan_id.empty() || task.awaiting || task.run_parent ||
            !task.run_key.empty() || !task.candidate_id.empty() || executing_programs_.contains(task.task_ref) ||
            (task.state!="planned" && task.state!="paused" && task.state!="unmet" && task.state!="blocked" && task.state!="waiting")) return false;
        for (const auto& [_,child]:model_tasks_) {
            if (child.parent_task==task.task_ref && !child.adopted && child.status!="cancelled" &&
                child.status!="rejected" && child.status!="completed") return false;
        }
        return true;
    };
    const auto can_review_task=[&](const PlatformTaskRecord& task) {
        return !wb_.Authorization().ProposalsOnly(principal) && wb_.Authorization().HasActiveGrant(principal,"world:publish",ctx.scope,now_timestamp) &&
            std::any_of(task.program.begin(),task.program.end(),[](const auto& step){return TaskProgram::InputReview(step) || TaskProgram::Text(step,"review")=="author";});
    };
    const auto access_task=[&](const PlatformTaskRecord& task){
        return (!task.scope || *task.scope==ctx.scope) && (task.creator==principal || task.Executor()==principal ||
            (task.nominee==principal && can_take(task,principal)) || can_review_task(task) ||
            (!task.plan_id.empty() && !wb_.Authorization().ProposalsOnly(principal) &&
            (!core::Member(task.offer,"brief_owner") || TaskProgram::Text(task.offer,"brief_owner")==principal.subject) &&
            wb_.Authorization().HasActiveGrant(principal,"world:publish",ctx.scope,now_timestamp))) &&
            (!task.world_ref || (ctx.scope.world && *ctx.scope.world==*task.world_ref &&
             wb_.Authorization().HasActiveGrant(principal,"world:query",ctx.scope,now_timestamp)));
    };
    if (tool_name == "worldloom_create_task") {
        std::string title, intent;
        if (!core::common_detail::ReadString(input, "title", title) || title.empty()) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_create_task requires non-empty 'title'", {});
        }
        (void)core::common_detail::ReadString(input, "intent", intent);
        auto accepted = wb_.Operations().SubmitOrReplayMutation(
            std::string(tool_name), principal, ctx, input, wb_.Authorization(),
            "task:manage", {default_target}, now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation ||
            accepted.operation->status != core::OperationStatus::QUEUED) {
            return accepted;
        }
        const auto op_ref = accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

        PlatformTaskRecord rec;
        rec.task_ref = core::CommonResourceRef{wb_.Authority(), "task", "task-" + std::to_string(++next_platform_seq_)};
        rec.creator=principal;
        rec.scope=ctx.scope;
        rec.operation_key=ctx.business_key.value_or("");
        rec.title = title;
        rec.intent = intent;
        rec.state = "planned";
        rec.plan_revision = 1;
        if ((core::Member(input,"plan_steps") && !core::op_detail::ReadStringArray(input,"plan_steps",rec.plan_steps)) ||
            (core::Member(input,"plan_id") && !core::common_detail::ReadString(input,"plan_id",rec.plan_id)) ||
            (core::Member(input,"request_identity") && !core::common_detail::ReadString(input,"request_identity",rec.request_identity)) ||
            !core::common_detail::ReadOptStruct(input,"budget_ref",rec.budget_ref) ||
            !core::common_detail::ReadOptStruct(input,"world_ref",rec.world_ref) ||
            std::any_of(rec.plan_steps.begin(),rec.plan_steps.end(),[](const std::string& step){return step.empty();}))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"decide","Invalid task plan or resource reference");
        if (invocation==TaskCall::AuthoringOffer) {
            const auto* details=core::Member(input,"offer");
            const auto* source=details?core::Member(*details,"source"):nullptr;
            if (rec.plan_id.empty() || rec.request_identity.empty() || !details || !source ||
                !std::holds_alternative<core::Value::Object>(source->data) || TaskProgram::Text(*details,"offer_id").empty() ||
                TaskProgram::Text(*details,"decision")!="pending" || TaskProgram::Text(*details,"plan_id")!=rec.plan_id)
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","缺少提议来源或规划版本");
            rec.offer=*details;
        } else if (!rec.plan_id.empty() || core::Member(input,"offer")) {
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_RULE_REJECTED,"accept","提议由创作工具提交");
        }
        const auto* repetition=core::Member(input,"repeat");
        if (repetition && !core::Member(input,"program")) return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "accept","重复任务需要可执行的计划");
        if (const auto* raw=core::Member(input,"program")) {
            std::string error;
            if (!rec.plan_id.empty() || !rec.plan_steps.empty() || !TaskProgram::Read(*raw,rec.program,error,repetition,bool(ctx.scope.instance)))
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
                    error.empty() ? "可执行任务需独立提供 program" : error);
            if (repetition) {
                rec.repeat=*repetition;
                if (!rec.BeginRound(error)) return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",error);
            }
            if (!external_bindings_.task_step) return fail_mutation(op_ref,core::ServiceErrorCode::WL_CAPABILITY_MISSING,
                "accept","当前服务没有创作工具执行入口");
            for (const auto& step:rec.program) {
                if (core::Member(step,"window") && !ctx.scope.instance)
                    return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","持续观察需要选择实例");
                const auto label=TaskProgram::Text(step,"title");
                rec.plan_steps.push_back(label.empty() ? TaskProgram::Text(step,"id") : label);
            }
        }
        if (const auto* requested=core::Member(input,"completion")) {
            std::string issue;
            if (!TaskProgram::Completion(*requested,rec.program,0,issue) ||
                !core::ComputeValueContentId(*requested,rec.completion_id))
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
                    issue.empty()?"任务约定超过可存储范围":issue);
            rec.completion=*requested;
        }
        if (!rec.world_ref) rec.world_ref=ctx.scope.world;
        if (!access_task(rec) || (rec.budget_ref && (!wb_.Budgets().GetBudget(*rec.budget_ref) ||
            !wb_.Authorization().HasActiveGrant(principal,"budget:manage",ctx.scope,now_timestamp))))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_AUTH_DENIED,"decide","Task world or budget unavailable");
        rec.updated_at = std::string(now_timestamp);
        platform_tasks_[rec.task_ref] = rec;
        return complete_mutation(op_ref, rec.task_ref, rec.ToValue());
    }

    if (tool_name=="worldloom_list_tasks") {
        using core::Value;
        core::CommonToolResult result;
        if (!auth_read("operation:read",default_target,result)) return result;
        core::u64 limit=64;
        const auto state=TaskProgram::Text(input,"status");
        const auto after=TaskProgram::Text(input,"cursor");
        if ((core::Member(input,"limit") && (!ReadU64Flex(input,"limit",limit) || !limit || limit>256)) ||
            (core::Member(input,"cursor") && after.empty()))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"read","Invalid cursor or limit",{});
        Value::Array rows;
        std::string cursor,last;
        for (const auto& [key,task]:platform_tasks_) {
            if (key.id<=after || (!state.empty() && state!=task.state) || !access_task(task)) continue;
            if (rows.size()>=limit) {cursor=last;break;}
            last=key.id;
            rows.emplace_back(Value::Object{{"task_ref",key.ToValue()},{"title",Value(task.title)},
                {"state",Value(task.state)},{"plan_revision",Value(core::FormatRevisionU64(task.plan_revision))},
                {"total",Value(core::FormatRevisionU64(task.plan_steps.size()))},
                {"finished",Value(core::FormatRevisionU64(task.results.size()))},{"executable",Value(!task.program.empty())},
                {"active_step",Value(task.active_step)},{"updated_at",Value(task.updated_at)}});
            auto& entry=std::get<Value::Object>(rows.back().data);
            if (core::Member(task.offer,"offer_id")) entry.emplace_back("offer",task.offer);
            if (task.completion) {
                entry.emplace_back("completion_id",Value(task.completion_id));
                if (task.state=="completed") if (const auto* raw=core::Member(*task.completion,"outputs")) {
                    Value::Array names;
                    for (const auto& [name,_]:std::get<Value::Object>(raw->data)) names.emplace_back(name);
                    entry.emplace_back("outputs",Value(std::move(names)));
                    if (task.repeat && core::Member(*task.repeat,"convergence") &&
                        (task.creator==principal || task.Executor()==principal) && ctx.scope.world &&
                        wb_.Authorization().HasActiveGrant(principal,"model_task:request",ctx.scope,now_timestamp)) {
                        std::optional<core::CommonSnapshotRef> source;
                        Value::Object readings;
                        for (const auto& [name,binding]:std::get<Value::Object>(raw->data)) {
                            const Value* origin=nullptr;
                            const auto* result_value=TaskProgram::Deliverable(binding,task.results,origin);
                            const auto* stored=origin?core::Member(*origin,"value"):nullptr;
                            core::CommonResourceRef chosen;
                            if (!result_value || !stored || !core::common_detail::ReadStruct(*stored,"source",chosen) ||
                                !model_tasks_.contains(chosen)) break;
                            const auto& model=model_tasks_.at(chosen);
                            if (!model.adopted || model.scope!=task.scope || model.parent_task!=task.task_ref ||
                                model.world_boundary.resource!=*ctx.scope.world || (source && model.world_boundary!=*source) ||
                                (!std::holds_alternative<core::Decimal>(result_value->data) &&
                                 !std::holds_alternative<std::string>(result_value->data))) break;
                            source=model.world_boundary;
                            readings.emplace_back(name,*result_value);
                        }
                        if (source && readings.size()==std::get<Value::Object>(raw->data).size()) {
                            entry.emplace_back("evaluation_boundary",source->ToValue());
                            entry.emplace_back("readings",Value(std::move(readings)));
                        }
                    }
                }
            }
            if (task.repeat) {
                entry.emplace_back("round",Value(core::FormatRevisionU64(task.rounds.size()+1)));
                entry.emplace_back("max_rounds",Value(core::FormatRevisionU64(TaskProgram::Limit(*task.repeat))));
            }
            entry.emplace_back("creator",task.creator.ToValue());
            entry.emplace_back("executor",task.Executor().ToValue());
            if (task.nominee) entry.emplace_back("nominee",task.nominee->ToValue());
            entry.emplace_back("invited",Value(task.nominee==principal));
            if (task.progress) entry.emplace_back("progress",task.progress->ToValue());
            if (task.execution_operation) entry.emplace_back("execution_operation",task.execution_operation->ToValue());
        }
        Value::Object page{{"tasks",Value(std::move(rows))}};
        if (!cursor.empty()) page.emplace_back("next_cursor",Value(cursor));
        result.data=core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"),Value(std::move(page))};
        return result;
    }

    if (tool_name == "worldloom_get_task") {
        core::CommonResourceRef task_ref;
        if (!core::common_detail::ReadStruct(input, "task", task_ref)) {
            std::string tid;
            if (!core::common_detail::ReadString(input, "task_id", tid)) {
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                    "worldloom_get_task requires 'task' or 'task_id'", {});
            }
            task_ref = core::CommonResourceRef{wb_.Authority(), "task", tid};
        }
        core::CommonToolResult denied;
        if (!auth_read("operation:read", task_ref, denied)) return denied;
        const auto it = platform_tasks_.find(task_ref);
        if (it == platform_tasks_.end() || !access_task(it->second)) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "read",
                "Task not found", {task_ref});
        }
        core::CommonToolResult res;
        if (core::Member(input,"output")) {
            using core::Value;
            const auto name=TaskProgram::Text(input,"output");
            const auto& task=it->second;
            core::u64 plan{};
            if ((core::Member(input,"completion_id") && task.completion_id!=TaskProgram::Text(input,"completion_id")) ||
                (core::Member(input,"expected_plan_revision") &&
                 (!ReadU64Flex(input,"expected_plan_revision",plan) || plan!=task.plan_revision)))
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_REVISION_CONFLICT,"read","任务的目标或计划已更新",{task_ref});
            const auto* outputs=task.completion?core::Member(*task.completion,"outputs"):nullptr;
            const auto* source=outputs?core::Member(*outputs,name):nullptr;
            if (name.empty() || !source || task.state!="completed")
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_RULE_REJECTED,"read","这份交付物尚不可用",{task_ref});
            const Value* record=nullptr;
            const auto* data=TaskProgram::Deliverable(*source,task.results,record);
            if (!data || !record || std::holds_alternative<std::monostate>(data->data))
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_RULE_REJECTED,"read","缺少对应结果",{task_ref});
            Value::Object delivery{{"task_ref",task_ref.ToValue()},{"state",Value(task.state)},
                {"plan_revision",Value(core::FormatRevisionU64(task.plan_revision))},{"output",Value(name)},
                {"completion_id",Value(task.completion_id)},{"source",*source},{"value",*data}};
            for (const auto* key:{"operation","run_key","round","executor"})
                if (const auto* value=core::Member(*record,key)) delivery.emplace_back(key,*value);
            res.data=core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"),Value(std::move(delivery))};
            return res;
        }
        auto view=it->second.ToValue();
        auto& fields=std::get<core::Value::Object>(view.data);
        if (it->second.awaiting && it->second.Executor()==principal) {
            if (it->second.awaiting->task.kind=="instance")
                fields.emplace_back("dependency_status",core::Value(it->second.awaiting->next_round?"world_change":"observing"));
            else if (it->second.awaiting->task.kind!="model_task")
                fields.emplace_back("dependency_status",core::Value(it->second.awaiting->task.kind));
            const auto child=model_tasks_.find(it->second.awaiting->task);
            if (child!=model_tasks_.end() && child->second.scope==ctx.scope &&
                wb_.Authorization().HasActiveGrant(principal,"model_task:request",ctx.scope,now_timestamp)) {
                fields.emplace_back("dependency_status",core::Value(child->second.status));
                if (!child->second.candidate_id.empty()) fields.emplace_back("dependency_candidate",core::Value(child->second.candidate_id));
            }
        }
        const auto& ticket=it->second;
        fields.emplace_back("owned",core::Value(ticket.Executor()==principal));
        fields.emplace_back("initiator",core::Value(ticket.creator==principal));
        fields.emplace_back("invited",core::Value(ticket.nominee==principal));
        fields.emplace_back("executor",ticket.Executor().ToValue());
        const bool transferable=ready_to_transfer(ticket);
        fields.emplace_back("transferable",core::Value(transferable));
        if (transferable && !ticket.nominee && (ticket.creator==principal || ticket.Executor()==principal)) {
            core::Value::Array options;
            for (const auto& candidate:wb_.Authorization().AuthorizedSubjects("task:manage",ctx.scope,now_timestamp)) {
                if (candidate!=ticket.Executor() && can_take(ticket,candidate)) options.push_back(candidate.ToValue());
            }
            fields.emplace_back("assignees",core::Value(std::move(options)));
        }
        fields.emplace_back("can_review",core::Value(can_review_task(it->second) && it->second.state=="review"));
        res.data=core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"),std::move(view)};
        return res;
    }

    if (tool_name == "worldloom_revise_task_plan") {
        core::CommonResourceRef task_ref;
        if (!core::common_detail::ReadStruct(input, "task", task_ref)) {
            std::string tid;
            if (!core::common_detail::ReadString(input, "task_id", tid)) {
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                    "worldloom_revise_task_plan requires 'task' or 'task_id'", {});
            }
            task_ref = core::CommonResourceRef{wb_.Authority(), "task", tid};
        }
        auto accepted = wb_.Operations().SubmitOrReplayMutation(
            std::string(tool_name), principal, ctx, input, wb_.Authorization(),
            "task:manage", {task_ref}, now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation ||
            accepted.operation->status != core::OperationStatus::QUEUED) {
            return accepted;
        }
        const auto op_ref = accepted.operation->operation;
        core::CommonToolResult running;
        if (!wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::RUNNING,std::nullopt,std::nullopt,
                std::nullopt,{},&running)) return accepted;

        auto it = platform_tasks_.find(task_ref);
        if (it == platform_tasks_.end() || !access_task(it->second)) {
            return fail_mutation(op_ref, core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide", "Task not found", {task_ref});
        }
        if (it->second.Executor()!=principal || it->second.nominee || it->second.state=="review")
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_AUTH_DENIED,"decide",
                "任务只能由当前执行人修改，需先处理待审阅的步骤或交接邀请",{task_ref});
        if (!it->second.plan_id.empty()) return fail_mutation(op_ref,core::ServiceErrorCode::WL_RULE_REJECTED,
            "decide","A submitted plan is immutable. Withdraw it before submitting another plan.",{task_ref});
        std::uint64_t expected_rev = 0;
        if (it->second.state=="cancelled" || it->second.state=="completed")
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_RULE_REJECTED,"decide","Task is closed",{task_ref});
        if (core::Member(input,"expected_plan_revision") && (!ReadU64Flex(input, "expected_plan_revision", expected_rev) ||
            expected_rev != it->second.plan_revision)) {
            return fail_mutation(op_ref, core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide",
                "Task plan revision mismatch", {task_ref});
        }
        std::vector<std::string> steps;
        std::string new_intent;
        const auto* edit_steps=core::Member(input,"plan_steps");
        const auto* edit_intent=core::Member(input,"intent");
        const auto* edit_program=core::Member(input,"program");
        const auto* new_repeat=core::Member(input,"repeat");
        const auto* new_completion=core::Member(input,"completion");
        if (new_completion && !edit_program)
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","请同时提交对应的执行计划",{task_ref});
        if (new_repeat && !edit_program)
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","调整轮次时需要完整的执行计划",{task_ref});
        if (executing_programs_.contains(task_ref) || ((!it->second.program.empty() || edit_program) &&
            (!core::Member(input,"expected_plan_revision") || edit_steps)))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                "请暂停任务并提交当前修订和完整执行计划",{task_ref});
        if ((!edit_steps && !edit_intent && !edit_program) ||
            (edit_steps && (!core::op_detail::ReadStringArray(input,"plan_steps",steps) ||
             std::any_of(steps.begin(),steps.end(),[](const auto& step){return step.empty();}))) ||
            (edit_intent && !core::common_detail::ReadString(input,"intent",new_intent)))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"decide","Specify plan_steps or intent",{task_ref});
        if (edit_intent && it->second.creator!=principal && it->second.intent!=new_intent)
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_AUTH_DENIED,"decide","只有发起人能修改原始要求",{task_ref});
        const auto previous_completion=it->second.completion_id;
        if (edit_program) {
            core::Value::Array program;
            std::string issue;
            const auto* repetition=new_repeat?new_repeat:it->second.repeat?&*it->second.repeat:nullptr;
            if (!TaskProgram::Read(*edit_program,program,issue,repetition,bool(ctx.scope.instance)))
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",issue,{task_ref});
            auto& task=it->second;
            if (!ctx.scope.instance && std::any_of(program.begin(),program.end(),[](const auto& step){
                    return core::Member(step,"window")!=nullptr;
                })) return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"decide","持续观察需要选择实例");
            const auto* required=new_completion?new_completion:task.completion?&*task.completion:nullptr;
            std::string completion_id;
            if (required && (!TaskProgram::Completion(*required,program,task.dispatched,issue) ||
                !core::ComputeValueContentId(*required,completion_id)))
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"decide",
                    issue.empty()?"任务约定超过可存储范围":issue,{task_ref});
            if (new_completion && completion_id!=task.completion_id && task.creator!=principal)
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_AUTH_DENIED,"decide",
                    "只有发起人可以改变交付目标或执行约束",{task_ref});
            const auto n=task.results.size();
            if (n>task.program.size() || program.size()<=n || !std::equal(task.program.begin(),task.program.begin()+
                static_cast<core::Value::Array::difference_type>(n),program.begin()))
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                    "保留已经执行的步骤，只调整尚未完成的内容",{task_ref});
            if (task.state=="unmet" && !required && !core::Member(program.back(),"accept"))
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_RULE_REJECTED,"decide",
                    "条件未满足的任务需要在新计划末尾重新评价目标",{task_ref});
            if (!task.active_step.empty() && n<task.program.size() && task.program[n]!=program[n] &&
                task.state!="blocked" && task.state!="waiting")
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                    "先恢复中断步骤的结果，再修改后续计划",{task_ref});
            if (new_repeat) {
                if (!task.rounds.empty()) {
                    if (!task.repeat) return fail_mutation(op_ref,core::ServiceErrorCode::WL_REVISION_CONFLICT,
                        "decide","已有轮次缺少对应的计划",{task_ref});
                    const auto* old=core::Member(*task.repeat,"carry");
                    const auto* proposed=core::Member(*new_repeat,"carry");
                    if (TaskProgram::Limit(*new_repeat)<=task.rounds.size() ||
                        TaskProgram::StartAt(*new_repeat,program)!=TaskProgram::StartAt(*task.repeat,task.program) ||
                        bool(old)!=bool(proposed) || (old && *old!=*proposed))
                        return fail_mutation(op_ref,core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                            "已有执行轮次需要保留起点和传值规则，上限不能早于当前轮次",{task_ref});
                } else {
                    PlatformTaskRecord initial;
                    initial.repeat=*new_repeat;
                    if (!initial.BeginRound(issue))
                        return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"decide",issue,{task_ref});
                    if (task.repeat && (n || !task.active_step.empty()) && task.round_input!=initial.round_input)
                        return fail_mutation(op_ref,core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                            "当前轮次已有执行记录，不能改写已消费的轮次输入",{task_ref});
                    task.round_input=std::move(initial.round_input);
                }
                task.repeat=*new_repeat;
            }
            if (n<task.program.size() && task.program[n]!=program[n]) {
                task.active_step.clear();
                task.run_key.clear();
                task.run_parent.reset();
                task.evaluation={};
            }
            if (new_completion) {
                task.completion=*new_completion;
                task.completion_id=std::move(completion_id);
            }
            task.outcome={};
            task.scope=ctx.scope;
            task.program=std::move(program);
            task.plan_steps.clear();
            for (const auto& step:task.program) {
                const auto label=TaskProgram::Text(step,"title");
                task.plan_steps.push_back(label.empty() ? TaskProgram::Text(step,"id") : label);
            }
            task.problem.clear();
            if (task.state!="planned") task.state="paused";
        }
        if (!it->second.program.empty()) {
            using core::Value;
            auto& task=it->second;
            Value::Object change{{"from",Value(core::FormatRevisionU64(task.plan_revision))},
                {"to",Value(core::FormatRevisionU64(task.plan_revision+1))},{"at",Value(std::string(now_timestamp))},
                {"by",principal.ToValue()},{"operation",op_ref.ToValue()},
                {"retained_steps",Value(core::FormatRevisionU64(task.results.size()))}};
            if (edit_intent && task.intent!=new_intent) change.emplace_back("prior_intent",Value(task.intent));
            if (previous_completion!=task.completion_id) {
                change.emplace_back("prior_completion_id",Value(previous_completion));
                change.emplace_back("completion_id",Value(task.completion_id));
            }
            task.changes.emplace_back(std::move(change));
        }
        if (edit_steps) it->second.plan_steps=std::move(steps);
        if (edit_intent) it->second.intent=std::move(new_intent);
        it->second.awaiting.reset();
        ++it->second.plan_revision;
        it->second.updated_at = std::string(now_timestamp);
        return complete_mutation(op_ref, task_ref, it->second.ToValue());
    }

    if (tool_name == "worldloom_control_task") {
        core::CommonResourceRef task_ref;
        if (!core::common_detail::ReadStruct(input, "task", task_ref)) {
            std::string tid;
            if (!core::common_detail::ReadString(input, "task_id", tid)) {
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                    "worldloom_control_task requires 'task' or 'task_id'", {});
            }
            task_ref = core::CommonResourceRef{wb_.Authority(), "task", tid};
        }
        std::string command;
        if (!core::common_detail::ReadString(input, "command", command)) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_control_task requires 'command' (start|pause|resume|cancel|complete)", {});
        }
        auto accepted = wb_.Operations().SubmitOrReplayMutation(
            std::string(tool_name), principal, ctx, input, wb_.Authorization(),
            "task:manage", {task_ref}, now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation ||
            accepted.operation->status != core::OperationStatus::QUEUED) {
            return accepted;
        }
        const auto op_ref = accepted.operation->operation;
        core::CommonToolResult dispatch_result;
        if (!wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::RUNNING,std::nullopt,std::nullopt,
            std::nullopt,{},&dispatch_result)) return accepted;
        bool background{},continue_on_result{};
        if (core::Member(input,"continue_on_result") && (
            !core::common_detail::ReadBool(input,"continue_on_result",continue_on_result) ||
            (continue_on_result && (!external_bindings_.dispatch_task || (command!="start" && command!="resume")))))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"dispatch","本次操作不能设置结果续办",{task_ref});
        if (core::Member(input,"background") && (!core::common_detail::ReadBool(input,"background",background) ||
            (background && ((!external_bindings_.dispatch_task) || (command!="start" && command!="resume")))))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"dispatch","当前调用不能在后台启动任务",{task_ref});

        auto it = platform_tasks_.find(task_ref);
        if (it == platform_tasks_.end() || !access_task(it->second)) {
            return fail_mutation(op_ref, core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide", "Task not found", {task_ref});
        }
        std::uint64_t expected{};
        if (core::Member(input,"expected_plan_revision") &&
            (!ReadU64Flex(input,"expected_plan_revision",expected) || it->second.plan_revision!=expected))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                "The task plan has changed",{task_ref});
        if (!it->second.program.empty()) {
            using namespace core;
            const bool transfer=command=="nominate" || command=="accept_handoff" ||
                command=="decline_handoff" || command=="withdraw_handoff" || command=="recall_task";
            if (transfer) {
                auto& task=it->second;
                if (!Member(input,"expected_plan_revision") || !ready_to_transfer(task) ||
                    task.plan_revision==(std::numeric_limits<u64>::max)())
                    return fail_mutation(op_ref,ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                        "请在已结算步骤之间交接。先处理当前运行、审核、等待或未结算的计算",{task_ref});
                const bool owner=principal==task.creator;
                const bool current=principal==task.Executor();
                const auto note=TaskProgram::Text(input,"note");
                if (!ValidUtf8(note,1024))
                    return fail_mutation(op_ref,ServiceErrorCode::WL_SCHEMA_INVALID,"decide","交接说明最多 1024 字",{task_ref});
                std::optional<CommonPrincipalRef> next=task.assigned_to,nominee=task.nominee;
                std::optional<CommonPrincipalRef> subject=task.nominee;
                if (command=="nominate") {
                    CommonPrincipalRef candidate;
                    if ((!current && !owner) || nominee || !common_detail::ReadStruct(input,"assignee",candidate) ||
                        candidate==task.Executor() || !can_take(task,candidate))
                        return fail_mutation(op_ref,ServiceErrorCode::WL_AUTH_DENIED,"decide","请选择当前范围内可接手的执行人",{task_ref});
                    nominee=subject=candidate;
                } else if (command=="recall_task") {
                    if (!owner || current) return fail_mutation(op_ref,ServiceErrorCode::WL_AUTH_DENIED,
                        "decide","仅发起人可以收回已交出的执行权",{task_ref});
                    next.reset();
                    nominee.reset();
                    subject=principal;
                } else {
                    if (!nominee || (command=="withdraw_handoff" ? (!current && !owner) : *nominee!=principal))
                        return fail_mutation(op_ref,ServiceErrorCode::WL_AUTH_DENIED,"decide","当前身份或交接邀请已经改变",{task_ref});
                    if (command=="accept_handoff") {
                        if (!can_take(task,principal)) return fail_mutation(op_ref,ServiceErrorCode::WL_AUTH_DENIED,
                            "decide","接手权限已经改变",{task_ref});
                        if (owner) next.reset();
                        else next=principal;
                    }
                    nominee.reset();
                }
                Value::Object item{{"command",Value(command)},{"actor",principal.ToValue()},
                    {"from",task.Executor().ToValue()},{"to",subject->ToValue()},{"note",Value(note)},
                    {"at",Value(std::string(now_timestamp))},{"finished",Value(FormatRevisionU64(task.results.size()))},
                    {"plan_revision",Value(FormatRevisionU64(task.plan_revision+1))},{"operation",op_ref.ToValue()}};
                task.handoffs.emplace_back(std::move(item));
                task.assigned_to=std::move(next);
                task.nominee=std::move(nominee);
                ++task.plan_revision;
                task.updated_at=std::string(now_timestamp);
                return complete_mutation(op_ref,task_ref,task.ToValue());
            }
            if (it->second.nominee)
                return fail_mutation(op_ref,ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                    "请接受、拒绝或撤回当前交接，再执行任务",{task_ref});
            if (command=="approve" || command=="reject") {
                auto& task=it->second;
                const auto candidate=TaskProgram::Text(input,"candidate_id");
                const auto note=TaskProgram::Text(input,"note");
                if (!core::Member(input,"expected_plan_revision") || task.state!="review" ||
                    !can_review_task(task) || task.candidate_id.empty() || candidate!=task.candidate_id)
                    return fail_mutation(op_ref,ServiceErrorCode::WL_REVISION_CONFLICT,"decide","作者身份、计划版本或待审阅结果已变化",{task_ref});
                if (command=="reject" && note.empty())
                    return fail_mutation(op_ref,ServiceErrorCode::WL_SCHEMA_INVALID,"decide","请说明需要调整的内容",{task_ref});
                const bool before=TaskProgram::Text(task.pending_result,"phase")=="input";
                task.reviews.emplace_back(Value::Object{{"id",Value(task.active_step)},{"candidate_id",Value(candidate)},
                    {"phase",Value(before?"input":"output")},
                    {"decision",Value(command)},{"reviewer",principal.ToValue()},{"note",Value(note)},
                    {"plan_revision",Value(FormatRevisionU64(task.plan_revision))},{"at",Value(std::string(now_timestamp))}});
                if (task.repeat) std::get<Value::Object>(task.reviews.back().data).emplace_back(
                    "round",Value(FormatRevisionU64(task.rounds.size()+1)));
                auto& fields=std::get<Value::Object>(task.pending_result.data);
                fields.emplace_back("review",task.reviews.back());
                if (before) {
                    task.state=command=="approve"?"paused":"blocked";
                    task.problem=command=="approve"?std::string{}:note;
                } else if (command=="approve") {
                    task.results.push_back(std::move(task.pending_result));
                    task.state=task.results.size()==task.program.size()?"completed":"paused";
                    task.problem.clear();
                    if (task.state=="completed" && task.repeat && task.EndRound()) task.state="paused";
                    task.DecideCompletion();
                } else {
                    for (auto& [field,value]:fields) if (field=="state") value=Value("declined");
                    task.results.push_back(std::move(task.pending_result));
                    task.problem=note;
                    task.state="unmet";
                }
                task.pending_result={};
                task.candidate_id.clear();
                task.active_step.clear();
                task.run_key.clear();
                task.run_parent.reset();
                task.updated_at=std::string(now_timestamp);
                return complete_mutation(op_ref,task_ref,task.ToValue());
            }
            if (!core::Member(input,"expected_plan_revision") ||
                (it->second.Executor()!=principal && !(command=="pause" && it->second.creator==principal)))
                return fail_mutation(op_ref,ServiceErrorCode::WL_AUTH_DENIED,"decide",
                    "执行任务需要当前执行人身份和有效计划修订",{task_ref});
            auto& task=it->second;
            bool interrupt=false;
            if (Member(input,"interrupt_actions") &&
                (!common_detail::ReadBool(input,"interrupt_actions",interrupt) || command!="cancel"))
                return fail_mutation(op_ref,ServiceErrorCode::WL_SCHEMA_INVALID,"decide","仅停止任务时可请求中止在途行动",{task_ref});
            if (task.state=="completed" || task.state=="cancelling" ||
                (task.state=="cancelled" && (!interrupt || task.action_requests.empty())))
                return fail_mutation(op_ref,ServiceErrorCode::WL_REVISION_CONFLICT,"decide","任务已在停止或已经结束",{task_ref});
            if (interrupt && (wb_.Authorization().ProposalsOnly(principal) || !ctx.scope.world ||
                !wb_.Authorization().HasActiveGrant(principal,"world:action",ctx.scope,now_timestamp) ||
                !wb_.Authorization().HasActiveGrant(principal,"world:query",ctx.scope,now_timestamp)))
                return fail_mutation(op_ref,ServiceErrorCode::WL_AUTH_DENIED,"decide","同时中止在途行动需要当前实例的行动和查询权限",{task_ref});
            if (command=="pause" || command=="cancel") {
                const auto running=executing_programs_.find(task_ref);
                if (command=="cancel") {
                    for (auto& [_,child]:model_tasks_) {
                        if (child.parent_task!=task_ref || child.scope!=ctx.scope || child.requester!=principal ||
                            child.adopted || child.status=="rejected" || child.status=="cancelled") continue;
                        if (!child.candidate_id.empty() && !adoption::Retire(wb_.Policies(),ctx.scope,"model_result",child.candidate_id))
                            return fail_mutation(op_ref,ServiceErrorCode::WL_REVISION_CONFLICT,"decide","模型候选正在决定，请稍后取消",{child.task_ref});
                        child.active_lease_token.clear();
                        child.lease_expires_at_tick=0;
                        child.claimed_by.reset();
                        child.status="cancelled";
                        child.candidate.reset();
                        child.candidate_id.clear();
                    }
                }
                if (interrupt) {
                    task.interruption=ctx;
                    task.interruption->parent_operation=op_ref;
                    task.interrupt_pending=true;
                }
                if (running!=executing_programs_.end()) {
                    if (task.state=="cancelling" || (task.state=="pausing" && command=="pause"))
                        return fail_mutation(op_ref,ServiceErrorCode::WL_REVISION_CONFLICT,"decide","任务已在停止",{task_ref});
                    task.state=command=="pause" ? "pausing" : "cancelling";
                    running->second->store(true);
                } else if (command=="cancel") {
                    if (interrupt) {
                        task.state="cancelling";
                        task.awaiting.reset();
                        InterruptTaskActionsLocked(task,principal,lock);
                    }
                    task.state="cancelled";
                    task.candidate_id.clear();
                    task.pending_result={};
                    task.active_step.clear();
                    task.run_key.clear();
                    task.run_parent.reset();
                }
                else if (task.awaiting && task.state=="waiting") task.state="paused";
                else return fail_mutation(op_ref,ServiceErrorCode::WL_REVISION_CONFLICT,"decide","任务当前没有运行",{task_ref});
                task.awaiting.reset();
                task.updated_at=std::string(now_timestamp);
                return complete_mutation(op_ref,task_ref,task.ToValue());
            }
            const auto invoke=external_bindings_.task_step;
            u64 batch=32;
            if (!invoke || (command!="start" && command!="resume") || executing_programs_.contains(task_ref) ||
                (command=="start" && task.state!="planned") ||
                (command=="resume" && task.state!="paused" && task.state!="blocked" && task.state!="waiting") ||
                (Member(input,"max_steps") && (!ReadU64Flex(input,"max_steps",batch) || !batch || batch>(task.repeat?4096u:32u))))
                return fail_mutation(op_ref,ServiceErrorCode::WL_RULE_REJECTED,"decide",
                    "请选择与当前任务状态匹配的操作，单次可执行 1 至 32 步，重复计划最多 4096 步",{task_ref});
            if (programs_stopping_) return fail_mutation(op_ref,ServiceErrorCode::WL_RULE_REJECTED,
                "dispatch","宿主已停止接收新的任务",{task_ref});
            if (Member(input,"after_operation")) {
                CommonResourceRef origin;
                if (command!="resume" || !common_detail::ReadStruct(input,"after_operation",origin) ||
                    !task.awaiting || task.state!="waiting" || task.execution_operation!=origin ||
                    ctx.parent_operation!=origin || batch!=task.awaiting->remaining)
                    return fail_mutation(op_ref,ServiceErrorCode::WL_REVISION_CONFLICT,"dispatch","等待中的步骤已变化",{task_ref});
            }
            if (!cancellation) cancellation=std::make_shared<std::atomic_bool>(false);
            if (cancellation->load()) return fail_mutation(op_ref,ServiceErrorCode::WL_RULE_REJECTED,
                "decide","本次请求已取消",{task_ref});
            task.awaiting.reset();
            task.state="running";
            task.problem.clear();
            task.updated_at=std::string(now_timestamp);
            executing_programs_.emplace(task_ref,cancellation);
            task.execution_operation=op_ref;
            if (!background) return ExecuteProgramLocked(task,op_ref,principal,ctx,cancellation,batch,continue_on_result,lock);
            task.progress=std::make_shared<ProgramProgress>();
            task.progress->Update("已交给宿主",0,batch);
            const auto directory=wb_.PersistenceDirectory();
            const auto start=[&]() {
                if (!directory.empty() && !SaveExtensionStateLocked(directory)) return false;
                return external_bindings_.dispatch_task([this,task_ref,op_ref,principal,ctx,cancellation,batch,continue_on_result] {
                    std::unique_lock guard(mutex_);
                    auto& job=platform_tasks_.at(task_ref);
                    const auto notify=external_bindings_.notify_operation;
                    CommonToolResult finished;
                    try {
                        finished=ExecuteProgramLocked(job,op_ref,principal,ctx,cancellation,batch,continue_on_result,guard);
                    } catch (...) {
                        if (!guard.owns_lock()) guard.lock();
                        executing_programs_.erase(task_ref);
                        job.progress.reset();
                        job.state="blocked";
                        job.problem="任务执行中断，读取已完成步骤后可继续";
                        (void)wb_.Operations().TransitionStatus(op_ref,OperationStatus::FAILED,std::nullopt,
                            CommonServiceError::Make(ServiceErrorCode::WL_EXECUTION_FAILED,"execute",job.problem,{task_ref}),
                            std::nullopt,{},&finished);
                        const auto dir=wb_.PersistenceDirectory();
                        if (!dir.empty()) (void)SaveExtensionStateLocked(dir);
                    }
                    guard.unlock();
                    if (notify && finished.operation) notify(*finished.operation);
                });
            };
            bool scheduled=false;
            try {scheduled=start();} catch (...) {scheduled=false;}
            if (!scheduled) {
                executing_programs_.erase(task_ref);
                task.progress.reset();
                task.state="paused";
                task.problem="本次未能交给宿主，请在任务中继续";
                if (!directory.empty()) (void)SaveExtensionStateLocked(directory);
                return fail_mutation(op_ref,ServiceErrorCode::WL_EXECUTION_FAILED,"dispatch",task.problem,{task_ref});
            }
            dispatch_result.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),task.ToValue()};
            return dispatch_result;
        }
        if (background) return fail_mutation(op_ref,core::ServiceErrorCode::WL_RULE_REJECTED,"dispatch","只有可执行任务能在后台运行",{task_ref});
        if (!it->second.plan_id.empty()) {
            using namespace core;
            auto& task=it->second;
            if (invocation!=TaskCall::AuthoringOffer || !Member(task.offer,"offer_id") ||
                !Member(input,"expected_plan_revision") || (command!="cancel" && command!="complete") ||
                TaskProgram::Text(task.offer,"decision")!="pending" || task.state!="planned")
                return fail_mutation(op_ref,ServiceErrorCode::WL_RULE_REJECTED,"decide","请通过原提议处理接手、退回或撤回",{task_ref});
            const auto disposition=TaskProgram::Text(input,"decision");
            const auto note=TaskProgram::Text(input,"note");
            if ((disposition!="withdrawn" && disposition!="declined" && disposition!="accepted") ||
                (command=="complete")!=(disposition=="accepted") || !ValidUtf8(note,8192) ||
                TaskProgram::Text(input,"offer_id")!=TaskProgram::Text(task.offer,"offer_id") ||
                TaskProgram::Text(input,"plan_id")!=task.plan_id)
                return fail_mutation(op_ref,ServiceErrorCode::WL_REVISION_CONFLICT,"decide","提议内容或处理决定已改变",{task_ref});
            const auto owner=TaskProgram::Text(task.offer,"brief_owner");
            if (disposition=="withdrawn"?task.creator!=principal:((!owner.empty() && owner!=principal.subject) ||
                wb_.Authorization().ProposalsOnly(principal) ||
                !wb_.Authorization().HasActiveGrant(principal,"world:publish",ctx.scope,now_timestamp)))
                return fail_mutation(op_ref,ServiceErrorCode::WL_AUTH_DENIED,"decide","无权处理该提议",{task_ref});
            auto& receipt=std::get<Value::Object>(task.offer.data);
            for (auto& [key,value]:receipt) if (key=="decision") value=Value(disposition);
            receipt.emplace_back("decided_by",principal.ToValue());
            receipt.emplace_back("decided_at",Value(std::string(now_timestamp)));
            if (!note.empty()) receipt.emplace_back("note",Value(note));
        }
        const auto& state=it->second.state;
        if (state=="cancelled" || state=="completed" || (command=="start" && state!="planned") ||
            (command=="resume" && state!="paused") || (command=="pause" && state!="running"))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_RULE_REJECTED,"decide",
                "Task transition unavailable in current state",{task_ref});
        if (command == "start" || command == "resume") it->second.state = "running";
        else if (command == "pause") it->second.state = "paused";
        else if (command == "cancel") it->second.state = "cancelled";
        else if (command == "complete") it->second.state = "completed";
        else {
            return fail_mutation(op_ref, core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide",
                "Unsupported task control command: " + command, {task_ref});
        }
        it->second.updated_at = std::string(now_timestamp);
        return complete_mutation(op_ref, task_ref, it->second.ToValue());
    }

    const auto notify_objective=[&](const core::CommonVersionRef& item) {
        const auto key=adoption::ObjectiveRevision::Key(ctx.scope,item.resource.id);
        if (!key.empty()) {
            const auto pulse=WatchInstance(key);
            pulse->generation.fetch_add(1);
            QueueReadyProgramsLocked();
        }
    };
    const auto authorized_objective=[&](const WorldObjective& objective) {
        return objective.scope==ctx.scope && objective.scope.world &&
            wb_.Authorization().HasActiveGrant(principal,"world:query",ctx.scope,now_timestamp) &&
            (objective.view!="author" || wb_.Authorization().HasActiveGrant(principal,"draft:edit",ctx.scope,now_timestamp));
    };
    const auto resolve_objective=[&](const core::Value& subject)->const WorldObjective* {
        core::CommonVersionRef ref;
        if (core::Member(subject,"active_id")) {
            if (core::Member(subject,"objective")) return nullptr;
            const auto id=TaskProgram::Text(subject,"active_id");
            const auto current=adoption::ObjectiveRevision::Current(wb_.Policies(),ctx.scope,id);
            const auto active=adoption::ObjectiveRevision::Reference(current);
            if (!active || active->resource.id!=id) return nullptr;
            ref=*active;
        } else if (!core::common_detail::ReadStruct(subject,"objective",ref)) return nullptr;
        const auto found=objectives_.find(ref);
        if (found==objectives_.end() || !authorized_objective(found->second)) return nullptr;
        return &found->second;
    };
    const auto describe_objective=[&](const WorldObjective& item,core::Value& info) {
        const auto active=adoption::ObjectiveRevision::Current(wb_.Policies(),ctx.scope,item.reference.resource.id);
        const auto current=adoption::ObjectiveRevision::Reference(active);
        auto& fields=std::get<core::Value::Object>(info.data);
        fields.emplace_back("active",core::Value(current && *current==item.reference));
        if (!current) return;
        const auto position=objectives_.find(*current);
        if (position==objectives_.end() || !authorized_objective(position->second)) return;
        fields.emplace_back("active_objective",current->ToValue());
        if (const auto* source=core::Member(*active,"adoption_candidate"))
            fields.emplace_back("activation",*source);
    };
    if (tool_name=="worldloom_list_objectives" || tool_name=="worldloom_get_objective" ||
        tool_name=="worldloom_register_objective" || tool_name=="worldloom_evaluate_objective" ||
        tool_name=="worldloom_propose_objective") {
        using namespace core;
        auto world=default_target;
        const auto invalid=[&](std::string message) {
            return MakePreAcceptanceError(ServiceErrorCode::WL_SCHEMA_INVALID,"read",std::move(message),{world});
        };
        if ((Member(input,"world") && !common_detail::ReadStruct(input,"world",world)) ||
            world.kind!="world" || world.authority!=wb_.Authority() || !ctx.scope.world || *ctx.scope.world!=world)
            return invalid("请选择当前权限范围内的世界");
        CommonToolResult reply;
        if (!auth_read("world:query",world,reply)) return reply;
        const auto finish=[&](Value value) {
            CommonToolResult result;
            result.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),std::move(value)};
            return result;
        };
        if (tool_name=="worldloom_list_objectives") {
            Value::Array list;
            const auto cursor=TaskProgram::Text(input,"cursor");
            const auto name=TaskProgram::Text(input,"objective_id");
            u64 limit=64;
            if ((Member(input,"limit") && (!ReadU64Flex(input,"limit",limit) || !limit || limit>128)) ||
                (Member(input,"cursor") && cursor.empty())) return invalid("请提供有效游标和 1 到 128 之间的页长");
            bool active=cursor.empty();
            std::string previous;
            bool more=false;
            for (const auto& [ref,entry]:objectives_) {
                if (!authorized_objective(entry) || (!name.empty() && name!=ref.resource.id)) continue;
                if (!active) {
                    if (ref.content_id==cursor) active=true;
                    continue;
                }
                if (list.size()>=limit) {more=true;break;}
                list.emplace_back(Value::Object{{"objective",ref.ToValue()},{"title",Value(entry.title)},
                    {"mode",Value(entry.mode)},{"view",Value(entry.view)},{"created_at",Value(entry.created_at)},
                    {"author",entry.author.ToValue()},{"condition_count",Value(FormatRevisionU64(entry.conditions.size()))}});
                describe_objective(entry,list.back());
                previous=ref.content_id;
            }
            if (!active) return invalid("目标游标已失效，请从头读取");
            Value::Object data{{"items",Value(std::move(list))},{"complete",Value(!more)}};
            if (more) data.emplace_back("next_cursor",Value(previous));
            return finish(Value(std::move(data)));
        }
        const auto* selected=resolve_objective(input);
        if (tool_name=="worldloom_propose_objective") {
            if (!selected || Member(input,"active_id") || Member(input,"conditions") || Member(input,"mode") || Member(input,"view"))
                return invalid("请用完整的登记目标引用提出新版本");
            const auto& next=*selected;
            const auto& ref=next.reference;
            auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(tool_name),principal,ctx,input,
                wb_.Authorization(),"task:manage",{ref.resource},now_timestamp);
            if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=OperationStatus::QUEUED)
                return accepted;
            const auto operation=accepted.operation->operation;
            if (!wb_.Operations().TransitionStatus(operation,OperationStatus::RUNNING)) return accepted;
            const auto reject=[&](ServiceErrorCode code,std::string reason) {
                return fail_mutation(operation,code,"prepare",std::move(reason),{ref.resource});
            };
            auto& service=wb_.Policies();
            const auto active=adoption::ObjectiveRevision::Current(service,ctx.scope,ref.resource.id);
            const auto previous=adoption::ObjectiveRevision::Reference(active);
            CommonVersionRef expected;
            bool first=false,apply=false;
            if ((Member(input,"initialize") && !common_detail::ReadBool(input,"initialize",first)) ||
                (Member(input,"apply_if_automatic") && !common_detail::ReadBool(input,"apply_if_automatic",apply)) ||
                (first && Member(input,"expected_active")) ||
                (!first && !common_detail::ReadStruct(input,"expected_active",expected)))
                return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"首次启用请传 initialize，替换时指定 expected_active");
            if (first==active.has_value() || (!first && (!previous || *previous!=expected)))
                return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"目标的有效版本已改变");
            if (previous) {
                const auto old=objectives_.find(*previous);
                if (old==objectives_.end() || !authorized_objective(old->second))
                    return reject(ServiceErrorCode::WL_AUTH_DENIED,"当前身份无法读取原目标");
            }
            const bool proposer=wb_.Authorization().ProposalsOnly(principal);
            AdoptionCandidateRecord revision;
            std::string message;
            if (!adoption::ObjectiveRevision::Build(next,active,principal,proposer,operation,revision,message))
                return reject(ServiceErrorCode::WL_RULE_REJECTED,message);
            const auto policy_boundary=service.WorldRevision();
            bool automatic=true;
            for (const auto& part:revision.parts) {
                const auto policy=service.ResolveEffectivePolicy(part.category,part.target_scope_id);
                if (policy.status!=PolicyResolutionStatus::RESOLVED)
                    return reject(ServiceErrorCode::WL_RULE_REJECTED,"请先为 "+part.category+" 配置有效的采用策略");
                if (proposer && !policy.effective_rule.allow_model_proposal)
                    return reject(ServiceErrorCode::WL_AUTH_DENIED,part.category+" 当前不接受 Agent 提案");
                if (policy.effective_mode!=AdoptionMode::AUTO_ADOPT) automatic=false;
            }
            CommonServiceError issue;
            if (!service.SubmitOrEditCandidate(revision,&issue)) return reject(issue.code,issue.reason);
            bool applied=false;
            const bool permitted=!proposer && wb_.Authorization().HasActiveGrant(principal,"policy:adopt",ctx.scope,now_timestamp);
            if (apply && automatic && permitted) {
                const auto decision=service.DecideAndAdoptCandidate(revision.candidate_ref,policy_boundary,principal,
                    ctx.scope,wb_.Authorization(),"activate-"+operation.id,false,now_timestamp,revision.revision);
                applied=decision.Adopted();
                if (!applied) message=decision.error?decision.error->reason:"采用策略或生效条件已变化";
            } else if (apply && automatic) message="候选已提交，等待具备采用权限的执行方";
            auto data=service.CandidateDetails(revision.candidate_ref);
            auto& result=std::get<Value::Object>(data.data);
            result.emplace_back("objective",ref.ToValue());
            result.emplace_back("automatic",Value(automatic));
            result.emplace_back("activated",Value(applied));
            if (!message.empty()) result.emplace_back("reason",Value(std::move(message)));
            if (applied) notify_objective(ref);
            return complete_mutation(operation,revision.candidate_ref,std::move(data));
        }
        if (tool_name=="worldloom_get_objective") {
            if (!selected) return invalid("找不到指定目标版本");
            auto record=selected->ToValue();
            describe_objective(*selected,record);
            return finish(std::move(record));
        }
        if ((Member(input,"objective") || Member(input,"active_id")) && (!selected || Member(input,"mode") || Member(input,"view") ||
            Member(input,"conditions") || tool_name=="worldloom_register_objective"))
            return invalid("请单独指定当前范围内有效的目标版本");
        WorldObjective objective;
        std::vector<ObjectiveCondition> compiled;
        std::string issue;
        if (!objective.Read(selected?selected->Definition():input,compiled,issue)) return invalid(issue);
        if (objective.view=="author" && !auth_read("draft:edit",world,reply)) return reply;
        if (tool_name=="worldloom_register_objective") {
            objective.author=principal;
            objective.scope=ctx.scope;
            objective.created_at=std::string(now_timestamp);
            objective.reference.resource={wb_.Authority(),"objective",TaskProgram::Text(input,"objective_id")};
            objective.reference.version=TaskProgram::Text(input,"version");
            objective.title=TaskProgram::Text(input,"title");
            CommonVersionRef parsed;
            if (!objective.Identify() || !CommonVersionRef::FromValue(objective.reference.ToValue(),parsed))
                return invalid("请指定有效的目标标识、版本、标题和条件");
            const auto ref=objective.reference;
            const auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(tool_name),principal,ctx,input,
                wb_.Authorization(),"task:manage",{ref.resource},now_timestamp);
            if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=OperationStatus::QUEUED)
                return accepted;
            const auto operation=accepted.operation->operation;
            if (!wb_.Operations().TransitionStatus(operation,OperationStatus::RUNNING)) return accepted;
            for (const auto& [key,record]:objectives_) {
                if (key.resource!=ref.resource || record.scope!=ctx.scope) continue;
                if (record.author!=principal || (key.version==ref.version && key.content_id!=ref.content_id))
                    return fail_mutation(operation,ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                        "目标名称已被使用或相同版本已登记不同内容",{ref.resource});
            }
            const auto [entry,added]=objectives_.emplace(ref,std::move(objective));
            (void)added;
            return complete_mutation(operation,ref.resource,entry->second.ToValue());
        }
        if (selected) objective.reference=selected->reference;
        const bool active_request=Member(input,"active_id")!=nullptr;
        const bool author=objective.view=="author";
        if (const auto* interval=Member(input,"interval")) {
            const auto evaluate=external_bindings_.objective_history;
            if (!author || !evaluate) return invalid("按历史提交评价区间需要作者视角和承载实例");
            Value report;
            lock.unlock();
            bool ready=false;
            try {ready=evaluate(world,ctx.scope,principal,*interval,compiled,objective.mode=="any",
                                report,issue,cancellation.get());}
            catch (const std::exception& ex) {issue=ex.what();}
            catch (...) {issue="无法读取评价所需的历史边界";}
            lock.lock();
            if (!auth_read("world:query",world,reply) || !auth_read("draft:edit",world,reply)) return reply;
            if (cancellation && cancellation->load())
                return MakePreAcceptanceError(ServiceErrorCode::WL_RULE_REJECTED,"read","区间评价已取消",{world});
            if (!ready) return invalid(issue);
            if (active_request && resolve_objective(input)!=selected)
                return MakePreAcceptanceError(ServiceErrorCode::WL_REVISION_CONFLICT,"read","读取区间时采用的目标已切换",{world});
            u64 expected{},actual{};
            if (Member(input,"expected_revision") && (!ReadU64Flex(input,"expected_revision",expected) ||
                !ReadU64Flex(report,"revision",actual) || actual!=expected))
                return MakePreAcceptanceError(ServiceErrorCode::WL_REVISION_CONFLICT,"read","读取边界已变化",{world});
            std::string criterion;
            if (!ComputeValueContentId(objective.Definition(),criterion)) return invalid("无法固定完成判据");
            auto& fields=std::get<Value::Object>(report.data);
            fields.emplace_back("world",world.ToValue());
            fields.emplace_back("mode",Value(objective.mode));
            fields.emplace_back("view",Value(objective.view));
            fields.emplace_back("conditions",Value(objective.conditions));
            fields.emplace_back("criteria_id",Value(criterion));
            if (selected) fields.emplace_back("objective",objective.reference.ToValue());
            if (active_request) {
                fields.emplace_back("active_id",Value(objective.reference.resource.id));
                const auto current=adoption::ObjectiveRevision::Current(wb_.Policies(),ctx.scope,objective.reference.resource.id);
                if (current) if (const auto* candidate=Member(*current,"adoption_candidate")) fields.emplace_back("activation",*candidate);
            }
            return finish(std::move(report));
        }
        std::optional<kernel::WorldSnapshot> snapshot;
        if (external_bindings_.objective_snapshot) {
            const auto read=external_bindings_.objective_snapshot;
            lock.unlock();
            snapshot=read(world,ctx.scope,principal,author);
            lock.lock();
        } else if (!author && external_bindings_.hosted_observation) {
            const auto observe=external_bindings_.hosted_observation;
            lock.unlock();
            snapshot=observe(world,ctx.scope,principal);
            lock.lock();
        } else if (author) snapshot=read_world_snapshot(world);
        if (!snapshot) return invalid("当前世界或视角不可读取");
        if (active_request && resolve_objective(input)!=selected)
            return MakePreAcceptanceError(ServiceErrorCode::WL_REVISION_CONFLICT,"read","读取世界期间采用的目标已更新",{world});
        if (!auth_read("world:query",world,reply) || (author && !auth_read("draft:edit",world,reply))) return reply;
        u64 expected{};
        if (Member(input,"expected_revision") && (!ReadU64Flex(input,"expected_revision",expected) || expected!=snapshot->revision))
            return MakePreAcceptanceError(ServiceErrorCode::WL_REVISION_CONFLICT,"read","已超出请求的评价边界",{world});
        Value::Array results;
        bool satisfied=objective.mode=="all";
        u64 met{};
        std::string criterion;
        if (!ComputeValueContentId(objective.Definition(),criterion)) return invalid("无法固定完成判据");
        for (const auto& condition:compiled) {
            if (cancellation && cancellation->load())
                return MakePreAcceptanceError(ServiceErrorCode::WL_RULE_REJECTED,"read","目标评价已取消",{world});
            const auto item=condition.ReadAt(*snapshot);
            if (!item) return invalid("条件 "+std::to_string(results.size()+1)+" 在当前视角无法取得合适的数值");
            if (item->decision.satisfied) ++met;
            satisfied=objective.mode=="all"?satisfied && item->decision.satisfied:satisfied || item->decision.satisfied;
            Value::Object row{{"metric",Value(condition.Metric())},{"op",Value(TaskProgram::Text(condition.Spec(),"op"))},
                {"expected",*Member(condition.Spec(),"value")},{"actual",PropertyToJsonValue(item->actual)},
                {"included",Value(FormatRevisionU64(item->included))},{"satisfied",Value(item->decision.satisfied)},
                {"distance",PropertyToJsonValue(kernel::PropertyValue(item->decision.distance))}};
            for (const auto* key:{"field_id","entity_id","from","to","label","type_id","tolerance","entities","where"})
                if (const auto* value=Member(condition.Spec(),key)) row.emplace_back(key,*value);
            results.emplace_back(std::move(row));
        }
        Value::Object body{{"world",world.ToValue()},{"mode",Value(objective.mode)},{"view",Value(objective.view)},
            {"criteria_id",Value(criterion)},{"satisfied",Value(satisfied)},{"complete",Value(true)},
            {"matched",Value(FormatRevisionU64(met))},{"revision",Value(FormatRevisionU64(snapshot->revision))},
            {"evaluated_time",Value(std::to_string(snapshot->time))},{"conditions",Value(std::move(results))}};
        if (!objective.reference.content_id.empty()) body.emplace_back("objective",objective.reference.ToValue());
        if (active_request) {
            body.emplace_back("active_id",Value(objective.reference.resource.id));
            const auto current=adoption::ObjectiveRevision::Current(wb_.Policies(),ctx.scope,objective.reference.resource.id);
            if (current) if (const auto* candidate=Member(*current,"adoption_candidate"))
                body.emplace_back("activation",*candidate);
        }
        return finish(Value(std::move(body)));
    }

    if (tool_name=="worldloom_list_resource_budgets") {
        core::CommonToolResult reply;
        if (!auth_read("budget:read",default_target,reply)) return reply;
        std::string cursor;
        core::u64 limit=64;
        if ((core::Member(input,"cursor") && !core::common_detail::ReadString(input,"cursor",cursor)) ||
            (core::Member(input,"limit") && (!ReadU64Flex(input,"limit",limit) || !limit || limit>128)))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"read","请提供有效的预算游标与分页大小",{});
        reply.data=core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"),
            wb_.Budgets().ListBudgets(ctx.scope,cursor,static_cast<std::size_t>(limit))};
        return reply;
    }
    if (tool_name == "worldloom_create_resource_budget") {
        std::string budget_id;
        std::uint64_t limit = 0;
        std::string unit = "units";
        if (!core::common_detail::ReadString(input, "budget_id", budget_id) || budget_id.empty() ||
            !ReadU64Flex(input, "limit", limit)) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_create_resource_budget requires 'budget_id' and 'limit'", {});
        }
        if (!core::ValidUtf8(budget_id,128) || (core::Member(input,"unit") &&
            (!core::common_detail::ReadString(input,"unit",unit) || !core::ValidUtf8(unit,64) || unit.empty())) ||
            (core::Member(input,"derivation_mode") && !core::Member(input,"parent_budget_id")))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","请指定预算标识和计量单位",{});
        const core::CommonResourceRef bref{wb_.Authority(), "budget", budget_id};
        auto accepted = wb_.Operations().SubmitOrReplayMutation(
            std::string(tool_name), principal, ctx, input, wb_.Authorization(),
            "budget:manage", {bref}, now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation ||
            accepted.operation->status != core::OperationStatus::QUEUED) {
            return accepted;
        }
        const auto op_ref = accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

        core::CommonServiceError berr;
        bool ok = false;
        std::string parent_id;
        if (core::common_detail::ReadString(input, "parent_budget_id", parent_id) && !parent_id.empty()) {
            std::string mode_s = "preallocated";
            if (core::Member(input,"derivation_mode") && (!core::common_detail::ReadString(input,"derivation_mode",mode_s) ||
                (mode_s!="preallocated" && mode_s!="shared")))
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"prepare","派生方式无效",{bref});
            const auto parent=wb_.Budgets().GetBudget({wb_.Authority(),"budget",parent_id});
            if (!parent || !parent->Covers(ctx.scope) || (core::Member(input,"unit") && unit!=parent->unit))
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_RULE_REJECTED,"prepare","父预算不可用或单位不一致",{bref});
            const auto mode = (mode_s == "shared")
                ? core::BudgetDerivationMode::SHARED_PARENT_QUOTA
                : core::BudgetDerivationMode::PREALLOCATED_SHARE;
            ok = wb_.Budgets().DeriveChildBudget(
                bref, core::CommonResourceRef{wb_.Authority(), "budget", parent_id}, mode, limit, &berr,ctx.scope);
        } else {
            if (core::Member(input,"parent_budget_id"))
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"prepare","父预算标识不能留空",{bref});
            ok=wb_.Budgets().CreateRootBudget(bref,ctx.scope.instance.value_or(default_target),unit,limit,&berr,ctx.scope);
        }
        if (!ok) {
            return fail_mutation(op_ref, berr.code, berr.phase, berr.reason, {bref});
        }
        const auto rec = wb_.Budgets().GetBudget(bref);
        return complete_mutation(op_ref, bref, rec ? rec->ToValue() : core::Value{core::Value::Object{}});
    }

    if (tool_name == "worldloom_get_resource_budget") {
        std::string budget_id;
        core::CommonResourceRef bref;
        if (core::common_detail::ReadStruct(input, "budget", bref)) {
            // ok
        } else if (core::common_detail::ReadString(input, "budget_id", budget_id) && !budget_id.empty()) {
            bref = core::CommonResourceRef{wb_.Authority(), "budget", budget_id};
        } else {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_get_resource_budget requires 'budget' or 'budget_id'", {});
        }
        core::CommonToolResult denied;
        if (!auth_read("budget:read", bref, denied)) return denied;
        const auto rec = wb_.Budgets().GetBudget(bref);
        if (!rec || !rec->Covers(ctx.scope))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"read","当前范围中没有该预算",{bref});
        core::u64 limit=64;
        std::string cursor;
        if ((core::Member(input,"cursor") && !core::common_detail::ReadString(input,"cursor",cursor)) ||
            (core::Member(input,"limit") && (!ReadU64Flex(input,"limit",limit) || !limit || limit>128)))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"read","分页条数限制在 1 至 128",{bref});
        core::CommonToolResult res;
        res.data=core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"),
            wb_.Budgets().BudgetUsage(bref,cursor,static_cast<std::size_t>(limit))};
        return res;
    }

    if (tool_name=="worldloom_revise_resource_budget" || tool_name=="worldloom_close_resource_budget") {
        std::string budget_id;
        core::CommonResourceRef bref;
        if (!core::common_detail::ReadStruct(input, "budget", bref)) {
            if (!core::common_detail::ReadString(input, "budget_id", budget_id) || budget_id.empty()) {
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                    "worldloom_revise_resource_budget requires 'budget' or 'budget_id'", {});
            }
            bref = core::CommonResourceRef{wb_.Authority(), "budget", budget_id};
        }
        std::uint64_t new_limit{},expected_limit{};
        const bool close=tool_name=="worldloom_close_resource_budget";
        bool cancel_unsent{},confirm{};
        if (close ? (!core::common_detail::ReadBool(input,"confirm",confirm) || !confirm) :
            (!ReadU64Flex(input,"new_limit",new_limit) || !ReadU64Flex(input,"expected_limit",expected_limit) ||
            (core::Member(input,"authorize_cancel_unsent") &&
             !core::common_detail::ReadBool(input,"authorize_cancel_unsent",cancel_unsent))))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
                "调整需要原额度与新额度，关闭需要明确确认",{bref});
        auto accepted = wb_.Operations().SubmitOrReplayMutation(
            std::string(tool_name), principal, ctx, input, wb_.Authorization(),
            "budget:manage", {bref}, now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation ||
            accepted.operation->status != core::OperationStatus::QUEUED) {
            return accepted;
        }
        const auto op_ref = accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

        const auto current=wb_.Budgets().GetBudget(bref);
        if (!current || !current->Covers(ctx.scope) || (!current->bound_world_branches.empty() &&
            std::find(current->bound_world_branches.begin(),current->bound_world_branches.end(),ctx.scope)==
                current->bound_world_branches.end()))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_AUTH_DENIED,"decide","需要在预算管理范围执行",{bref});
        if (close) {
            core::CommonServiceError problem;
            if (!wb_.Budgets().CloseChildBudget(bref,&problem))
                return fail_mutation(op_ref,problem.code,problem.phase,problem.reason,{bref});
            return complete_mutation(op_ref,bref,wb_.Budgets().GetBudget(bref)->ToValue());
        }
        if (current->limit!=expected_limit)
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide","预算额度已改变",{bref});
        const auto plan=wb_.Budgets().PlanAndApplyQuotaAdjustment(bref,new_limit,cancel_unsent,op_ref.id,expected_limit);
        if (!plan.applied) {
            return fail_mutation(op_ref, core::ServiceErrorCode::WL_RULE_REJECTED, "decide",
                "Quota adjustment could not be applied cleanly", {bref});
        }
        return complete_mutation(op_ref, bref, plan.ToValue());
    }

    // =========================================================================
    // Group C additions: draft branch/merge & class revisions (3 tools)
    // =========================================================================
    if (tool_name == "worldloom_create_draft_branch") {
        core::CommonResourceRef base_ref;
        std::string new_branch_id;
        if (!core::common_detail::ReadStruct(input, "base_draft", base_ref) ||
            !core::common_detail::ReadString(input, "new_branch_id", new_branch_id) || new_branch_id.empty()) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_create_draft_branch requires 'base_draft' and 'new_branch_id'", {});
        }
        auto accepted = wb_.Operations().SubmitOrReplayMutation(
            std::string(tool_name), principal, ctx, input, wb_.Authorization(),
            "draft:create", {base_ref}, now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation ||
            accepted.operation->status != core::OperationStatus::QUEUED) {
            return accepted;
        }
        const auto op_ref = accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

        std::string expected;
        if (!core::common_detail::ReadString(input,"expected_revision",expected) || expected.empty() ||
            !wb_.Authorization().HasActiveGrant(principal,"draft:read",ctx.scope,now_timestamp))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_AUTH_DENIED,"decide","A readable draft revision is required",{base_ref});
        const auto branched=wb_.CreateDraftBranch(base_ref,new_branch_id,expected);
        if (!branched) {
            return fail_mutation(op_ref, core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide",
                "Draft revision or branch identifier is unavailable", {base_ref});
        }
        return complete_mutation(op_ref, branched->draft.resource, branched->ToValue());
    }

    if (tool_name == "worldloom_merge_world_draft") {
        core::CommonResourceRef target_ref, branch_ref;
        if (!core::common_detail::ReadStruct(input, "target_draft", target_ref) ||
            !core::common_detail::ReadStruct(input, "branch_draft", branch_ref)) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_merge_world_draft requires 'target_draft' and 'branch_draft'", {});
        }
        auto accepted = wb_.Operations().SubmitOrReplayMutation(
            std::string(tool_name), principal, ctx, input, wb_.Authorization(),
            "draft:edit", {target_ref, branch_ref}, now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation ||
            accepted.operation->status != core::OperationStatus::QUEUED) {
            return accepted;
        }
        const auto op_ref = accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

        observability::JsonValueMergeResult report;
        core::CommonServiceError merr;
        const auto merged = wb_.MergeWorldDraftWithReport(target_ref, branch_ref, &report, &merr);
        if (!merged) {
            core::CommonToolResult res;
            (void)wb_.Operations().TransitionStatus(
                op_ref, core::OperationStatus::REJECTED, std::nullopt, merr, std::nullopt, {}, &res);
            return res;
        }
        core::Value::Object out;
        core::common_detail::PutField(out, "draft", merged->ToValue());
        core::common_detail::PutField(out, "auto_resolved_count",
            core::Value{core::FormatRevisionU64(report.auto_resolved_count)});
        return complete_mutation(op_ref, target_ref, core::common_detail::MakeObject(std::move(out)));
    }

    if (tool_name=="worldloom_list_classes" || tool_name=="worldloom_get_class_revision") {
        core::CommonToolResult result;
        if (!auth_read("definition:read",wb_.CatalogResource(),result)) return result;
        std::string error;
        const auto row=class_versions_.Read(input,tool_name=="worldloom_get_class_revision",error);
        if (!row) return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"read",error,{wb_.CatalogResource()});
        result.data=core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"),*row};
        return result;
    }
    if (tool_name=="worldloom_create_class_revision") {
        auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(tool_name),principal,ctx,input,
            wb_.Authorization(),"definition:register",{wb_.CatalogResource()},now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=core::OperationStatus::QUEUED)
            return accepted;
        const auto op=accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op,core::OperationStatus::RUNNING);
        std::string error;
        auto record=class_versions_.Publish(wb_.Authority(),input,op,error);
        if (!record) return fail_mutation(op,core::ServiceErrorCode::WL_RULE_REJECTED,"decide",error,{wb_.CatalogResource()});
        return complete_mutation(op,wb_.CatalogResource(),std::move(*record));
    }

    if (tool_name == "worldloom_query_entity") {
        core::CommonResourceRef world_ref = default_target;
        (void)core::common_detail::ReadStruct(input, "world", world_ref);
        std::uint64_t entity_id{};
        if (!ReadU64Flex(input, "entity_id", entity_id) || entity_id == 0) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_query_entity requires positive 'entity_id'", {});
        }
        std::string view = "actor";
        (void)core::common_detail::ReadString(input, "view", view);
        core::CommonToolResult denied;
        if (!auth_read("world:query", world_ref, denied)) return denied;
        if (view == "author") {
            if (!auth_read("draft:edit", world_ref, denied)) return denied;
        }

        if (view != "actor" && view != "author")
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "read", "Unknown observation view", {world_ref});
        std::optional<kernel::WorldSnapshot> snap;
        if (view == "actor" && external_bindings_.hosted_observation) {
            const auto observe = external_bindings_.hosted_observation;
            lock.unlock();
            snap = observe(world_ref, ctx.scope, principal);
            lock.lock();
        } else if (view=="author") snap=read_world_snapshot(world_ref);
        if (!snap) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "read",
                "World runtime not found", {world_ref});
        }
        const kernel::PersistentIdentity pid{entity_id};
        const auto eit = snap->entities.find(pid);
        if (eit == snap->entities.end()) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "read",
                "Entity not found in world snapshot", {world_ref});
        }
        core::Value::Object fields_obj;
        for (const auto& [fid, pv] : eit->second.fields) {
            fields_obj.emplace_back(std::to_string(fid), PropertyToJsonValue(pv));
        }
        core::Value::Object out;
        core::common_detail::PutField(out, "world", world_ref.ToValue());
        core::common_detail::PutField(out, "entity_id", core::Value{std::to_string(entity_id)});
        core::common_detail::PutField(out, "revision", core::Value{core::FormatRevisionU64(snap->revision)});
        core::common_detail::PutField(out, "world_time", core::Value{std::to_string(snap->time)});
        core::common_detail::PutField(out, "view", core::Value{view});
        core::common_detail::PutField(out, "fields", core::common_detail::MakeObject(std::move(fields_obj)));
        core::CommonToolResult res;
        res.data = core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"), core::common_detail::MakeObject(std::move(out))};
        return res;
    }

    if (tool_name == "worldloom_get_world_runtime") {
        core::CommonResourceRef world_ref = default_target;
        (void)core::common_detail::ReadStruct(input, "world", world_ref);
        std::string instance_id=ctx.scope.instance ? ctx.scope.instance->id : world_ref.id;
        (void)core::common_detail::ReadString(input, "instance_id", instance_id);
        core::CommonToolResult denied;
        if (!auth_read("runtime:read", world_ref, denied)) return denied;
        if (auto result=hosted_execution()) return *result;

        core::Value::Object out;
        core::common_detail::PutField(out, "instance_id", core::Value{instance_id});
        const auto snap = read_world_snapshot(world_ref);
        if (snap) {
            core::common_detail::PutField(out, "revision", core::Value{core::FormatRevisionU64(snap->revision)});
            core::common_detail::PutField(out, "world_time", core::Value{std::to_string(snap->time)});
            core::common_detail::PutField(out, "entity_count", core::Value{std::to_string(snap->entities.size())});
        }
        if (snap) {
            core::common_detail::PutField(out, "stage", core::Value{"active"});
        } else {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "read", "World runtime not found", {world_ref});
        }
        core::CommonToolResult res;
        res.data = core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"), core::common_detail::MakeObject(std::move(out))};
        return res;
    }

    if (tool_name == "worldloom_set_world_execution") {
        std::string instance_id = ctx.scope.instance ? ctx.scope.instance->id : default_target.id;
        (void)core::common_detail::ReadString(input, "instance_id", instance_id);
        std::string stage;
        if (!core::common_detail::ReadString(input, "stage", stage)) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_set_world_execution requires stage", {});
        }
        const core::CommonResourceRef target{wb_.Authority(), "instance", instance_id};
        auto accepted = wb_.Operations().SubmitOrReplayMutation(
            std::string(tool_name), principal, ctx, input, wb_.Authorization(),
            "runtime:manage", {target}, now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation ||
            accepted.operation->status != core::OperationStatus::QUEUED) {
            return accepted;
        }
        const auto op_ref = accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

        if (auto result=commit_execution(op_ref,target)) return *result;
        return fail_mutation(op_ref,core::ServiceErrorCode::WL_CAPABILITY_MISSING,"decide",
            "Execution changes require a bound instance host",{target});
    }

    if (tool_name == "worldloom_request_world_advancement") {
        core::CommonResourceRef world_ref = default_target;
        (void)core::common_detail::ReadStruct(input, "world", world_ref);
        std::int64_t target_time = 0;
        if (!ReadI64Flex(input, "target_time", target_time)) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_request_world_advancement requires 'target_time'", {});
        }
        if (core::Member(input,"objective") || core::Member(input,"active_id")) {
            const auto* pinned=resolve_objective(input);
            if (!pinned || core::Member(input,"until") || !ctx.scope.world || world_ref!=*ctx.scope.world)
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
                    "推进时请单独指定当前世界的目标版本或临时停止条件",{world_ref});
            resolved_call=input;
            auto& criteria=std::get<core::Value::Object>(resolved_call->data);
            if (core::Member(input,"active_id")) {
                std::erase_if(criteria,[](const auto& row){return row.first=="active_id";});
                criteria.emplace_back("objective",pinned->reference.ToValue());
            }
            criteria.emplace_back("until",pinned->Definition());
        }
        auto accepted = wb_.Operations().SubmitOrReplayMutation(
            std::string(tool_name), principal, ctx, input, wb_.Authorization(),
            "runtime:advance", {world_ref}, now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation ||
            accepted.operation->status != core::OperationStatus::QUEUED) {
            return accepted;
        }
        const auto op_ref = accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

        std::uint64_t after_rev = 0;
        std::int64_t after_time = target_time;
        if (auto result=commit_execution(op_ref,world_ref)) return *result;
        if (resolved_call || core::Member(input,"until") || core::Member(input,"max_steps") || core::Member(input,"budget_ref") ||
            !ctx.budget_refs.empty() || core::Member(input,"app_binding_id") || core::Member(input,"observation"))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_CAPABILITY_MISSING,"execute",
                "带停止条件、应用或计量的推进需要指定承载实例",{world_ref});
        if (wb_.GetWorldKernelSnapshot(world_ref).has_value()) {
            core::ErrorCode adv_rc = core::ErrorCode::SUCCESS;
            wb_.WithWorldKernelRuntime(world_ref, [&](kernel::WorldRuntime& rt) {
                if (target_time < rt.GetWorldTime()) {
                    adv_rc = core::ErrorCode::ERR_WORLD_TIME_REGRESSION;
                    return;
                }
                if (target_time > rt.GetWorldTime()) {
                    adv_rc = rt.AdvanceTime(static_cast<kernel::WorldTime>(target_time));
                }
                after_rev = rt.GetRevision();
                after_time = rt.GetWorldTime();
            });
            if (adv_rc != core::ErrorCode::SUCCESS) {
                return fail_mutation(op_ref, core::ServiceErrorCode::WL_REVISION_CONFLICT, "execute",
                    "Cannot regress or advance world time: " + std::string(core::GetErrorMessage(adv_rc)),
                    {world_ref});
            }
        } else {
            return fail_mutation(op_ref, core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide",
                "World instance not found for advancement", {world_ref});
        }
        return complete_mutation(op_ref, world_ref, core::common_detail::MakeObject(core::Value::Object{
            {"world", world_ref.ToValue()},
            {"world_time", core::Value{std::to_string(after_time)}},
            {"revision", core::Value{core::FormatRevisionU64(after_rev)}},
        }));
    }

    if (tool_name=="worldloom_list_operations") {
        using namespace core;
        CommonToolResult result;
        if (!auth_read("operation:read",default_target,result)) return result;
        u64 before{},limit=64;
        const auto tool=TaskProgram::Text(input,"tool"),filter=TaskProgram::Text(input,"status");
        if ((Member(input,"cursor") && (!ReadU64Flex(input,"cursor",before) || !before)) ||
            (Member(input,"limit") && (!ReadU64Flex(input,"limit",limit) || !limit || limit>256)))
            return MakePreAcceptanceError(ServiceErrorCode::WL_SCHEMA_INVALID,"read","每页 1 至 256 项，请沿用上页的游标",{});
        result.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),wb_.Operations().ListOperations(
            principal,ctx.scope,tool,filter,before,limit,wb_.Authorization(),now_timestamp)};
        return result;
    }

    if (tool_name=="worldloom_explain_operation" || tool_name=="worldloom_recover_operation") {
        using namespace core;
        CommonOperationLookup lookup;
        if (!common_detail::ReadStruct(input,"lookup",lookup)) {
            CommonResourceRef op;
            if (!common_detail::ReadStruct(input,"operation",op))
                return MakePreAcceptanceError(ServiceErrorCode::WL_SCHEMA_INVALID,"read",
                    "请提供操作引用或由工具和业务键组成的 lookup",{});
            lookup.operation=std::move(op);
        }
        auto& ops=wb_.Operations();
        auto& auth=wb_.Authorization();
        const bool recover=tool_name=="worldloom_recover_operation";
        auto original=ops.GetOperation(lookup,principal,auth,now_timestamp,&ctx.scope);
        if (!original.operation) return original;
        const auto& root=*original.operation;
        const auto resumable=[&](const CommonOperationSnapshot& snap) {
            return snap.tool=="worldloom_create_world" && snap.adoption.stage==AdoptionStage::APPLIED &&
                snap.adoption.decision && !snap.recovery_operation &&
                std::any_of(snap.persistence.begin(),snap.persistence.end(),[](const auto& pr){
                    return pr.status==PersistenceStatus::FAILED;
                });
        };
        if (recover) {
            if (ctx.business_key && root.recovery_operation) {
                const auto previous=ops.GetOperation(CommonOperationLookup{std::nullopt,*ctx.business_key,std::string(tool_name)},
                    principal,auth,now_timestamp,&ctx.scope);
                if (previous.operation && previous.operation->operation==*root.recovery_operation) return previous;
            }
            if (TaskProgram::Text(input,"expected_revision")!=root.revision || !resumable(root))
                return MakePreAcceptanceError(ServiceErrorCode::WL_REVISION_CONFLICT,"recover",
                    "只能继续当前修订已采用但尚未存储成功的创建操作",{root.operation});
            if (!auth.HasActiveGrant(principal,"operation:recover",ctx.scope,now_timestamp))
                return MakePreAcceptanceError(ServiceErrorCode::WL_AUTH_DENIED,"recover","当前身份无权完成存储",{root.operation});
            lock.unlock();
            auto restored=wb_.RecoverInstancePersistence(root.operation,principal,ctx,now_timestamp);
            lock.lock();
            return restored;
        }
        u64 depth=3,limit=64;
        const auto view=TaskProgram::Text(input,"view");
        if ((!view.empty() && view!="actor" && view!="author") ||
            (Member(input,"limit") && (!ReadU64Flex(input,"limit",limit) || !limit || limit>256)) ||
            (Member(input,"depth") && (!ReadU64Flex(input,"depth",depth) || depth>32)))
            return MakePreAcceptanceError(ServiceErrorCode::WL_SCHEMA_INVALID,"read","请选择视图、深度 0 至 32 和 1 至 256 个操作",{});
        const bool author=view=="author";
        if (author && !auth.HasActiveGrant(principal,"draft:edit",ctx.scope,now_timestamp))
            return MakePreAcceptanceError(ServiceErrorCode::WL_AUTH_DENIED,"read","当前身份没有作者视图",{root.operation});
        const auto describe=[&](const CommonOperationSnapshot& item,u64 level,const CommonResourceRef* parent) {
            bool lost=false,unconfirmed=false;
            for (const auto& write:item.persistence) {
                lost|=write.status==PersistenceStatus::FAILED;
                unconfirmed|=write.status==PersistenceStatus::UNCONFIRMED;
            }
            const auto next=[&]() -> std::string {
                if (item.recovery_operation) return "read_recovery";
                if (resumable(item)) return "recover_persistence";
                if (item.status==OperationStatus::RESULT_UNKNOWN || item.adoption.stage==AdoptionStage::RESULT_UNKNOWN)
                    return "reconcile_result";
                if (lost || unconfirmed) return "inspect_persistence";
                if (item.status==OperationStatus::WAITING) return "resolve_wait";
                if (item.status==OperationStatus::CANDIDATE_READY) return "review_candidate";
                if (item.status==OperationStatus::RUNNING || item.status==OperationStatus::QUEUED)
                    return item.cancel_requested?"wait_for_stop":"observe";
                if (item.status==OperationStatus::COMPLETED) return "read_result";
                if (item.status==OperationStatus::CANCELLED) return "stopped";
                return item.adoption.stage==AdoptionStage::APPLIED?"inspect_adoption":"inspect_error";
            };
            Value::Object data{{"operation",item.operation.ToValue()},{"revision",Value(item.revision)},{"tool",Value(item.tool)},
                {"status",Value(std::string(ToString(item.status)))},{"adoption_stage",Value(std::string(ToString(item.adoption.stage)))},
                {"cancel_requested",Value(item.cancel_requested)},{"next",Value(next())},{"depth",Value(FormatRevisionU64(level))},
                {"persistence",common_detail::ToValueArray(item.persistence)},{"children",common_detail::ToValueArray(item.children)},
                {"artifacts",common_detail::ToValueArray(item.artifacts)}};
            if (parent) data.emplace_back("parent_operation",parent->ToValue());
            if (item.wait) data.emplace_back("wait",item.wait->ToValue());
            if (item.cancel_operation) data.emplace_back("cancel_operation",item.cancel_operation->ToValue());
            if (item.recovery_operation) data.emplace_back("recovery_operation",item.recovery_operation->ToValue());
            if (item.error) data.emplace_back("error",item.error->ToValue());
            if (author) {
                data.emplace_back("input_identity",Value(item.input_identity));
                data.emplace_back("boundaries",common_detail::ToValueArray(item.adoption.boundaries));
                data.emplace_back("receipts",common_detail::ToValueArray(item.adoption.receipts));
                if (item.adoption.decision) data.emplace_back("decision",item.adoption.decision->ToValue());
            }
            return data;
        };
        auto body=describe(root,0,nullptr);
        body.emplace_back("view",Value(author?"author":"actor"));
        body.emplace_back("can_read_result",Value(original.data.has_value()));
        body.emplace_back("can_recover",Value(resumable(root) &&
            auth.HasActiveGrant(principal,"operation:recover",ctx.scope,now_timestamp)));
        struct Child {CommonResourceRef ref,parent;u64 level;};
        std::vector<Child> queue;
        std::set<CommonResourceRef> visited{root.operation};
        bool more=false;
        const auto expand=[&](const CommonOperationSnapshot& item,u64 level) {
            const auto add=[&](const CommonResourceRef& ref) {
                if (visited.contains(ref)) return;
                if (level>=depth || visited.size()>=limit) {more=true;return;}
                visited.insert(ref);
                queue.push_back({ref,item.operation,level+1});
            };
            for (const auto& ref:item.children) add(ref);
            if (item.recovery_operation) add(*item.recovery_operation);
            if (item.cancel_operation) add(*item.cancel_operation);
        };
        expand(root,0);
        Value::Array path;
        for (std::size_t i=0;i<queue.size();++i) {
            const auto row=queue[i];
            const auto child=ops.GetOperation(CommonOperationLookup{row.ref,std::nullopt,std::nullopt},
                                              principal,auth,now_timestamp,&ctx.scope);
            if (!child.operation) {more=true;continue;}
            path.emplace_back(describe(*child.operation,row.level,&row.parent));
            expand(*child.operation,row.level);
        }
        body.emplace_back("related",Value(std::move(path)));
        body.emplace_back("truncated",Value(more));
        CommonToolResult result;
        result.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),Value(std::move(body))};
        return result;
    }

    // =========================================================================
    // Group E: World branching, adoption & history rewrite (6 tools)
    // =========================================================================
    if (tool_name == "worldloom_create_world_branch") {
        std::string src_branch = "main";
        std::string new_branch;
        (void)core::common_detail::ReadString(input, "source_branch", src_branch);
        if (!core::common_detail::ReadString(input, "new_branch_id", new_branch) || new_branch.empty()) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_create_world_branch requires 'new_branch_id'", {});
        }
        auto accepted = wb_.Operations().SubmitOrReplayMutation(
            std::string(tool_name), principal, ctx, input, wb_.Authorization(),
            "world:create", {default_target}, now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation ||
            accepted.operation->status != core::OperationStatus::QUEUED) {
            return accepted;
        }
        const auto op_ref = accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

        if (external_bindings_.hosted_branch) {
            const auto fork = external_bindings_.hosted_branch;
            lock.unlock();
            std::optional<core::CommonToolResult> hosted;
            try {
                hosted = fork(ctx.scope, principal, input);
            } catch (const std::exception& ex) {
                hosted = MakePreAcceptanceError(core::ServiceErrorCode::WL_EXECUTION_FAILED, "execute", ex.what(), {default_target});
            }
            lock.lock();
            if (hosted) {
                if (hosted->error) return fail_mutation(op_ref, hosted->error->code, hosted->error->phase, hosted->error->reason, {default_target});
                return complete_mutation(op_ref, {wb_.Authority(), "branch", new_branch}, std::move(hosted->data->value));
            }
        }
        if (Branches().GetBranchRuntime(src_branch) == nullptr) {
            core::CommonResourceRef wref = default_target;
            (void)core::common_detail::ReadStruct(input, "world", wref);
            if (!wb_.GetWorldKernelSnapshot(wref))
                return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"decide",
                    "Source runtime is not available",{wref});
            wb_.WithWorldKernelRuntime(wref,[&](kernel::WorldRuntime& live_rt) {
                Branches().BindLiveWorldRuntime(src_branch,&live_rt,live_rt.GetAddress().branch_id);
            });
        }
        const auto* src_rt = Branches().GetBranchRuntime(src_branch);
        if (!src_rt) return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"decide",
            "Source runtime is not bound",{default_target});
        next_platform_seq_=std::max(next_platform_seq_,static_cast<std::uint64_t>(src_rt->GetAddress().branch_id));
        const kernel::WorldAddress child_addr{src_rt->GetAddress().world_id,++next_platform_seq_};
        core::CommonServiceError berr;
        const auto forked = Branches().CreateBranchFromRuntime(src_branch, new_branch, child_addr, nullptr, &berr);
        if (!forked) {
            return fail_mutation(op_ref, berr.code, berr.phase, berr.reason, {default_target});
        }
        const core::CommonResourceRef bref{wb_.Authority(), "branch", new_branch};
        return complete_mutation(op_ref, bref, core::common_detail::MakeObject(core::Value::Object{
            {"branch_id", core::Value{forked->stable_branch_id}},
            {"source_branch_id", core::Value{forked->source_branch_id}},
            {"source_revision", core::Value{core::FormatRevisionU64(forked->source_revision)}},
            {"world_time", core::Value{std::to_string(forked->t)}},
        }));
    }

    const bool release_change=tool_name=="worldloom_plan_world_migration" || tool_name=="worldloom_apply_world_migration";
    if ((tool_name=="worldloom_plan_branch_adoption" || tool_name=="worldloom_apply_branch_adoption" ||
         tool_name=="worldloom_plan_history_change" || tool_name=="worldloom_apply_history_change" ||
         (release_change && ctx.scope.instance && ctx.scope.branch && !wb_.GetWorldKernelSnapshot(default_target))) &&
        external_bindings_.hosted_history) {
        const bool apply=tool_name.starts_with("worldloom_apply_");
        core::CommonToolResult denied;
        if (!auth_read("world:query",default_target,denied) || !auth_read("draft:edit",default_target,denied) ||
            (release_change && !auth_read("world:migrate",default_target,denied))) return denied;
        core::CommonResourceRef operation;
        if (apply) {
            auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(tool_name),principal,ctx,input,
                wb_.Authorization(),"world:action",{default_target},now_timestamp);
            if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=core::OperationStatus::QUEUED)
                return accepted;
            operation=accepted.operation->operation;
            (void)wb_.Operations().TransitionStatus(operation,core::OperationStatus::RUNNING);
        }
        const auto dispatch=external_bindings_.hosted_history;
        lock.unlock();
        core::CommonToolResult result;
        try { result=dispatch(tool_name,ctx,principal,input); }
        catch (const std::exception& problem) {
            result=MakePreAcceptanceError(core::ServiceErrorCode::WL_EXECUTION_FAILED,"execute",problem.what(),{default_target});
        }
        lock.lock();
        if (result.error) return apply ?
            fail_mutation(operation,result.error->code,result.error->phase,result.error->reason,{default_target}) : result;
        if (!result.data) return apply ?
            fail_mutation(operation,core::ServiceErrorCode::WL_EXECUTION_FAILED,"execute","Missing history response",{default_target}) :
            MakePreAcceptanceError(core::ServiceErrorCode::WL_EXECUTION_FAILED,"execute","Missing history response",{default_target});
        if (tool_name.ends_with("_history_change")) {
            std::string id;
            if (core::common_detail::ReadString(result.data->value,"change_id",id) && !id.empty()) {
                if (apply || !history_change_records_.contains(id)) history_change_records_[id]=result.data->value;
            }
        }
        if (!apply) return result;
        return complete_mutation(operation,default_target,std::move(result.data->value));
    }
    if (tool_name=="worldloom_plan_history_change" || tool_name=="worldloom_apply_history_change")
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_CAPABILITY_MISSING,"accept",
            "Historical replay requires the world host and its checkpoint store",{default_target});

    if (tool_name=="worldloom_plan_branch_adoption" || tool_name=="worldloom_apply_branch_adoption") {
        std::string source,target;
        if (!core::common_detail::ReadString(input,"target_branch",target) || target.empty() ||
            !core::common_detail::ReadString(input,"source_branch",source) || source.empty() || source==target)
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Select distinct source and target branches",{});
        core::CommonToolResult reply;
        if (!auth_read("world:query",default_target,reply)) return reply;
        const auto* a=Branches().GetBranchRuntime(source);
        const auto* b=Branches().GetBranchRuntime(target);
        if (!a || !b || a->GetAddress().world_id!=b->GetAddress().world_id)
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Both branches must be bound to the same world",{});
        const auto plan=Branches().PlanRuntimeBranchAdoption(target,source);
        core::Value::Object description{{"target_branch",core::Value(target)},{"source_branch",core::Value(source)},
            {"compatible",core::Value(plan.compatible)},{"conflicts",core::op_detail::ToStringArray(plan.conflicts)},
            {"source_revision",core::Value(core::FormatRevisionU64(a->GetRevision()))},
            {"target_revision",core::Value(core::FormatRevisionU64(b->GetRevision()))},
            {"mutation_count",core::Value(std::to_string(plan.candidate_mutations.size()))}};
        std::string digest;
        if (core::CanonicalJsonSha256Hex(core::Value(description),digest)!=core::JsonError::NONE)
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_EXECUTION_FAILED,"decide","Could not pin the proposed boundary",{});
        description.emplace_back("plan_id",core::Value(digest));
        if (tool_name=="worldloom_plan_branch_adoption") {
            reply.data=core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"),core::Value(std::move(description))};
            return reply;
        }
        auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(tool_name),principal,ctx,input,
            wb_.Authorization(),"world:action",{default_target},now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=core::OperationStatus::QUEUED)
            return accepted;
        const auto operation=accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(operation,core::OperationStatus::RUNNING);
        bool confirm{};
        std::string expected;
        if (!core::common_detail::ReadString(input,"plan_id",expected) || expected!=digest ||
            !core::common_detail::ReadBool(input,"confirm",confirm) || !confirm || !plan.compatible)
            return fail_mutation(operation,core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide","Confirm the current compatible plan",{default_target});
        core::CommonServiceError issue;
        if (!Branches().ApplyRuntimeBranchAdoption(target,source,&issue))
            return fail_mutation(operation,issue.code,issue.phase,issue.reason,{default_target});
        description.emplace_back("adopted",core::Value(true));
        return complete_mutation(operation,default_target,core::Value(std::move(description)));
    }

    if (tool_name == "worldloom_get_history_change") {
        std::string change_id;
        if (!core::common_detail::ReadString(input, "change_id", change_id) || change_id.empty()) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_get_history_change requires 'change_id'", {});
        }
        core::CommonToolResult denied;
        if (!auth_read("world:query", default_target, denied)) return denied;
        const auto it = history_change_records_.find(change_id);
        core::CommonResourceRef owner;
        std::string instance;
        if (it == history_change_records_.end() ||
            !core::common_detail::ReadStruct(it->second,"world",owner) || owner!=default_target ||
            !ctx.scope.instance || !core::common_detail::ReadString(it->second,"source",instance) ||
            instance!=ctx.scope.instance->id) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "read",
                "History change record not found", {});
        }
        core::CommonToolResult res;
        res.data = core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"), it->second};
        return res;
    }

    // =========================================================================
    if (external_bindings_.hosted_access &&
        (tool_name.ends_with("_application_binding") || tool_name.ends_with("_subscription") ||
         tool_name=="worldloom_list_application_bindings" || tool_name=="worldloom_list_subscriptions" ||
         tool_name.ends_with("_control_change") || tool_name=="worldloom_get_control_binding" ||
         tool_name.ends_with("_control_intent") || (tool_name=="worldloom_list_control_intents" || tool_name=="worldloom_list_control_bindings"))) {
        const auto manage=external_bindings_.hosted_access;
        const bool binding=tool_name.ends_with("_application_binding") || tool_name=="worldloom_list_application_bindings";
        const bool subscription=tool_name.ends_with("_subscription") || tool_name=="worldloom_list_subscriptions";
        const bool read=tool_name.starts_with("worldloom_get_") || tool_name.starts_with("worldloom_plan_") ||
                        tool_name=="worldloom_read_subscription" || tool_name.starts_with("worldloom_list_");
        const auto permission=tool_name=="worldloom_reveal_subscription" ? "policy:admin" : binding ? (read ? "binding:read" : "binding:manage") :
            subscription ? (read ? "world:query" : "subscription:manage") :
            (tool_name=="worldloom_get_control_binding" || (tool_name=="worldloom_list_control_intents" || tool_name=="worldloom_list_control_bindings")) ? "world:query" :
            tool_name.ends_with("_control_intent") ? "world:action" : "control:manage";
        const auto target=ctx.scope.instance.value_or(default_target);
        core::CommonResourceRef operation;
        if (read) {
            core::CommonToolResult denied;
            if (!auth_read(permission,target,denied)) return denied;
        } else {
            auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(tool_name),principal,ctx,input,
                wb_.Authorization(),permission,{target},now_timestamp);
            if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=core::OperationStatus::QUEUED)
                return accepted;
            operation=accepted.operation->operation;
            (void)wb_.Operations().TransitionStatus(operation,core::OperationStatus::RUNNING);
        }
        lock.unlock();
        core::CommonToolResult answer;
        try {answer=manage(tool_name,ctx,principal,input);}
        catch (const std::exception& error) {
            answer=MakePreAcceptanceError(core::ServiceErrorCode::WL_EXECUTION_FAILED,"execute",error.what(),{target});
        }
        lock.lock();
        if (read) return answer;
        if (answer.error) return fail_mutation(operation,answer.error->code,answer.error->phase,answer.error->reason,{target});
        if (!answer.data) return fail_mutation(operation,core::ServiceErrorCode::WL_EXECUTION_FAILED,"execute",
            "The instance did not return the updated binding",{target});
        return complete_mutation(operation,target,std::move(answer.data->value));
    }

    if (tool_name.ends_with("_application_binding") || tool_name.ends_with("_subscription") ||
        tool_name=="worldloom_list_application_bindings" || tool_name=="worldloom_list_subscriptions" ||
        tool_name.ends_with("_control_change") || tool_name=="worldloom_get_control_binding" ||
        tool_name.ends_with("_control_intent") || tool_name=="worldloom_list_control_intents" ||
        tool_name=="worldloom_list_control_bindings")
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_CAPABILITY_MISSING,"accept",
            "Application, subscription and control operations require the selected instance",{default_target});

    if (tool_name=="worldloom_get_connection_endpoints" || tool_name=="worldloom_list_connection_operations" ||
        tool_name=="worldloom_list_world_connections" || tool_name=="worldloom_list_external_connections" ||
        tool_name=="worldloom_set_world_connection" || tool_name=="worldloom_set_external_connection" ||
        tool_name=="worldloom_plan_world_connection" || tool_name=="worldloom_apply_world_connection" ||
        tool_name=="worldloom_get_world_connection" || tool_name=="worldloom_submit_connection_operation" ||
        tool_name=="worldloom_plan_external_connection" || tool_name=="worldloom_apply_external_connection" ||
        tool_name=="worldloom_get_external_connection" || tool_name=="worldloom_submit_external_input" ||
        tool_name=="worldloom_submit_external_operation" || tool_name=="worldloom_get_external_operation") {
        const auto execute=external_bindings_.hosted_exchange;
        if (!execute) return MakePreAcceptanceError(core::ServiceErrorCode::WL_CAPABILITY_MISSING,"accept",
            "Connections require a world host with an exchange service",{default_target});
        const bool read=tool_name.starts_with("worldloom_get_") || tool_name.starts_with("worldloom_plan_") ||
            tool_name.starts_with("worldloom_list_");
        const auto permission=(tool_name=="worldloom_get_external_operation" || tool_name=="worldloom_list_connection_operations") ?
            "operation:read" : (tool_name.starts_with("worldloom_get_") || tool_name.starts_with("worldloom_list_")) ? "world:query" :
            tool_name=="worldloom_submit_connection_operation" ? "world:action" :
            tool_name=="worldloom_submit_external_input" ? "external:input" :
            tool_name=="worldloom_submit_external_operation" ? "external:execute" :
            tool_name.ends_with("_external_connection") ? "external:manage" : "connection:manage";
        core::CommonResourceRef operation;
        if (read) {
            core::CommonToolResult denied;
            if (!auth_read(permission,default_target,denied)) return denied;
        } else {
            auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(tool_name),principal,ctx,input,
                wb_.Authorization(),permission,{default_target},now_timestamp);
            if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=core::OperationStatus::QUEUED)
                return accepted;
            operation=accepted.operation->operation;
            (void)wb_.Operations().TransitionStatus(operation,core::OperationStatus::RUNNING);
        }
        lock.unlock();
        core::CommonToolResult answer;
        try {answer=execute(tool_name,ctx,principal,input);}
        catch (const std::exception& error) {
            answer=MakePreAcceptanceError(core::ServiceErrorCode::WL_EXECUTION_FAILED,"execute",error.what(),{default_target});
        }
        lock.lock();
        if (read) return answer;
        if (answer.error) return fail_mutation(operation,answer.error->code,answer.error->phase,answer.error->reason,{default_target});
        if (!answer.data) return fail_mutation(operation,core::ServiceErrorCode::WL_EXECUTION_FAILED,"execute",
            "The exchange service did not return its decision",{default_target});
        return complete_mutation(operation,default_target,std::move(answer.data->value));
    }

    // Version adoption and data retention
    // =========================================================================
    if (tool_name == "worldloom_plan_world_migration") {
        core::CommonResourceRef world_ref;
        core::CommonVersionRef target_rel;
        if (!core::common_detail::ReadStruct(input, "world", world_ref) ||
            !core::common_detail::ReadStruct(input, "target_release", target_rel)) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_plan_world_migration requires 'world' and 'target_release'", {});
        }
        core::CommonToolResult denied;
        if (!auth_read("world:migrate", world_ref, denied)) return denied;
        if (world_ref.authority!=wb_.Authority() || world_ref.kind!="world" || (ctx.scope.world && *ctx.scope.world!=world_ref))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"read","Invalid target world",{world_ref});
        const auto plan=wb_.PlanWorldMigration(world_ref,target_rel);
        if (plan.error) {core::CommonToolResult failure;failure.error=plan.error;return failure;}
        const auto identity=plan.Identity();
        if (identity.empty()) return MakePreAcceptanceError(core::ServiceErrorCode::WL_EXECUTION_FAILED,"read",
            "Cannot identify the release adoption plan",{world_ref});
        core::Value::Object o{{"plan_id",core::Value(identity)}};
        core::common_detail::PutField(o, "world", plan.world.ToValue());
        core::common_detail::PutField(o, "source_release", plan.source_release.ToValue());
        core::common_detail::PutField(o, "target_release", plan.target_release.ToValue());
        core::common_detail::PutField(o, "source_revision", core::Value{core::FormatRevisionU64(plan.source_revision)});
        core::common_detail::PutField(o, "compatible", core::Value{plan.compatible});
        core::common_detail::PutField(o, "strategy", core::Value{plan.strategy});
        core::common_detail::PutField(o, "warnings", core::op_detail::ToStringArray(plan.warnings));
        core::common_detail::PutField(o, "manual_items", core::op_detail::ToStringArray(plan.manual_items));
        core::CommonToolResult res;
        res.data = core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"), core::common_detail::MakeObject(std::move(o))};
        return res;
    }

    if (tool_name == "worldloom_apply_world_migration") {
        bool confirm_release{};
        std::string plan_id;
        if (!core::common_detail::ReadString(input,"plan_id",plan_id) || plan_id.empty() ||
            !core::common_detail::ReadBool(input,"confirm",confirm_release) || !confirm_release)
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_AUTH_DENIED,"decide","Confirm the selected release",{default_target});
        core::CommonResourceRef world_ref;
        core::CommonVersionRef target_rel;
        if (!core::common_detail::ReadStruct(input, "world", world_ref) ||
            !core::common_detail::ReadStruct(input, "target_release", target_rel)) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_apply_world_migration requires 'world' and 'target_release'", {});
        }
        auto accepted = wb_.Operations().SubmitOrReplayMutation(
            std::string(tool_name), principal, ctx, input, wb_.Authorization(),
            "world:migrate", {world_ref}, now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation ||
            accepted.operation->status != core::OperationStatus::QUEUED) {
            return accepted;
        }
        const auto op_ref = accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);
        core::CommonServiceError merr;
        if (world_ref.authority!=wb_.Authority() || world_ref.kind!="world" || (ctx.scope.world && *ctx.scope.world!=world_ref))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_SCHEMA_INVALID,"decide","Invalid target world",{world_ref});
        const auto migrated=wb_.ApplyWorldMigration(world_ref,target_rel,principal,ctx.scope,&merr,now_timestamp,plan_id);
        if (!migrated) {
            return fail_mutation(op_ref, merr.code, merr.phase, merr.reason, {world_ref});
        }
        AppendAuditEntryLocked(observability::AuditOpcode::OP_SYSTEM_CONFIG_MUT, principal.subject,
            "migrate:" + world_ref.id + "->" + target_rel.version);
        return complete_mutation(op_ref, world_ref, migrated->ToValue());
    }

    if (tool_name.ends_with("_data_retention")) {
        using namespace core;
        const auto run=external_bindings_.hosted_retention;
        if (!run || !ctx.scope.instance || !ctx.scope.world || !ctx.scope.branch)
            return MakePreAcceptanceError(ServiceErrorCode::WL_CAPABILITY_MISSING,"accept",
                "请选择承载存档的实例和分支",{default_target});
        const auto& target=*ctx.scope.instance;
        const bool read=tool_name=="worldloom_get_data_retention";
        const bool apply=tool_name=="worldloom_apply_data_retention";
        CommonToolResult denied;
        if (!auth_read(read?"operation:read":"retention:manage",target,denied)) return denied;
        if (read) {
            std::string identity;
            if (!common_detail::ReadString(input,"retention_id",identity))
                return MakePreAcceptanceError(ServiceErrorCode::WL_SCHEMA_INVALID,"read","请指定保留操作编号",{target});
            const auto result=retention_records_.find(identity);
            if (result==retention_records_.end() || !Member(result->second,"scope") ||
                *Member(result->second,"scope")!=ctx.scope.ToValue() ||
                !wb_.Authorization().HasActiveGrant(principal,"retention:manage",ctx.scope,now_timestamp))
                return MakePreAcceptanceError(ServiceErrorCode::WL_AUTH_DENIED,"read","无权读取所选记录",{target});
            CommonToolResult reply;
            reply.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),result->second};
            return reply;
        }
        CommonResourceRef operation;
        if (apply) {
            auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(tool_name),principal,ctx,input,
                wb_.Authorization(),"retention:manage",{target},now_timestamp);
            if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=OperationStatus::QUEUED)
                return accepted;
            operation=accepted.operation->operation;
            (void)wb_.Operations().TransitionStatus(operation,OperationStatus::RUNNING);
        }
        lock.unlock();
        CommonToolResult result;
        try {result=run(tool_name,ctx,principal,input);}
        catch (const std::exception& issue) {
            result=MakePreAcceptanceError(ServiceErrorCode::WL_EXECUTION_FAILED,"execute",issue.what(),{target});
        }
        lock.lock();
        if (result.error || !result.data) {
            if (!apply) return result;
            return fail_mutation(operation,result.error?result.error->code:ServiceErrorCode::WL_EXECUTION_FAILED,
                "execute",result.error?result.error->reason:"没有取得存储结果",{target});
        }
        auto& value=result.data->value;
        auto& fields=std::get<Value::Object>(value.data);
        fields.emplace_back("scope",ctx.scope.ToValue());
        if (apply) {
            const auto identity="ret-"+operation.id;
            fields.emplace_back("retention_id",Value(identity));
            retention_records_[identity]=value;
            return complete_mutation(operation,target,std::move(value));
        }
        return result;
    }

    // =========================================================================
    const auto policy_scope=adoption::Scope(ctx.scope);
    auto& policies=wb_.Policies();
    const auto policy_invalid=[&](std::string reason) {
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",std::move(reason),{});
    };
    const auto policy_read=[&](core::Value result) {
        core::CommonToolResult reply;
        reply.data=core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"),std::move(result)};
        return reply;
    };
    const auto candidate_ref=[&](core::CommonResourceRef& ref) {
        if (!core::common_detail::ReadStruct(input,"candidate",ref)) {
            ref.authority=wb_.Authority();
            ref.kind="adoption_candidate";
            if (!core::common_detail::ReadString(input,"candidate_id",ref.id) || ref.id.empty()) return false;
        } else if (core::Member(input,"candidate_id")) return false;
        return ref.authority==wb_.Authority() && ref.kind=="adoption_candidate";
    };
    if (tool_name=="worldloom_list_change_candidates") {
        core::CommonToolResult denied;
        if (!auth_read("policy:read",default_target,denied)) return denied;
        core::u64 limit=32;
        std::string after,status;
        if ((core::Member(input,"limit") && (!ReadU64Flex(input,"limit",limit) || !limit || limit>128)) ||
            (core::Member(input,"cursor") && !core::common_detail::ReadString(input,"cursor",after)) ||
            (core::Member(input,"status") && (!core::common_detail::ReadString(input,"status",status) ||
             (status!="pending" && status!="adopted" && status!="withdrawn"))))
            return policy_invalid("请选择有效的候选状态、游标与 1 至 128 条记录");
        return policy_read(policies.Candidates(policy_scope,after,static_cast<std::size_t>(limit),status));
    }
    if (tool_name=="worldloom_propose_adoption_policy") {
        auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(tool_name),principal,ctx,input,
            wb_.Authorization(),"policy:admin",{default_target},now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=core::OperationStatus::QUEUED)
            return accepted;
        const auto op_ref=accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::RUNNING);
        AdoptionCandidateRecord record;
        record.candidate_ref={wb_.Authority(),"adoption_candidate","policy-"+op_ref.id};
        std::string message;
        if (!adoption::Proposal(input,ctx.scope,wb_.Authority(),policies,record,message,ReadU64Flex))
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_RULE_REJECTED,"prepare",message,{default_target});
        core::CommonServiceError issue;
        if (!policies.SubmitOrEditCandidate(record,&issue))
            return fail_mutation(op_ref,issue.code,issue.phase,issue.reason,{default_target});
        return complete_mutation(op_ref,record.candidate_ref,policies.CandidateDetails(record.candidate_ref));
    }
    if (tool_name=="worldloom_get_change_candidate") {
        core::CommonResourceRef ref;
        if (!candidate_ref(ref)) return policy_invalid("请指定候选引用或编号");
        core::CommonToolResult denied;
        if (!auth_read("policy:read",ref,denied)) return denied;
        const auto candidate=policies.GetCandidate(ref);
        if (!candidate || !adoption::Belongs(*candidate,policy_scope)) return policy_invalid("当前范围中没有该候选");
        core::u64 expected{};
        if (core::Member(input,"expected_candidate_revision") &&
            (!ReadU64Flex(input,"expected_candidate_revision",expected) || expected!=candidate->revision))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_REVISION_CONFLICT,"read","候选已改变",{ref});
        return policy_read(policies.CandidateDetails(ref));
    }

    if (tool_name == "worldloom_resolve_adoption_policy") {
        std::string category;
        const auto& target_scope=policy_scope;
        if (!core::common_detail::ReadString(input, "category", category) || category.empty()) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "worldloom_resolve_adoption_policy requires 'category'", {});
        }
        if (core::Member(input,"target_scope")) return policy_invalid("策略范围由请求上下文指定");
        core::CommonToolResult denied;
        if (!auth_read("policy:read", default_target, denied)) return denied;
        const auto resolved = wb_.Policies().ResolveEffectivePolicy(category, target_scope);
        auto status_name = [](PolicyResolutionStatus st) -> std::string {
            switch (st) {
                case PolicyResolutionStatus::RESOLVED: return "resolved";
                case PolicyResolutionStatus::MISSING_CATEGORY_POLICY: return "missing_category_policy";
                case PolicyResolutionStatus::PENDING_POLICY_CONFLICT: return "pending_policy_conflict";
                case PolicyResolutionStatus::POLICY_CYCLE_DETECTED: return "policy_cycle_detected";
                case PolicyResolutionStatus::UNINITIALIZED_POLICY_CATEGORY: return "uninitialized_policy_category";
            }
            return "unknown";
        };
        auto mode_name = [](AdoptionMode m) -> std::string {
            switch (m) {
                case AdoptionMode::AUTO_ADOPT: return "auto_adopt";
                case AdoptionMode::MANUAL_CONFIRM: return "manual_confirm";
            }
            return "manual_confirm";
        };
        core::Value::Object o;
        o.emplace_back("policy_revision",core::Value(core::FormatRevisionU64(policies.WorldRevision())));
        o.emplace_back("initialized",core::Value(policies.BootstrapState().policy_change_initialized));
        o.emplace_back("sources",core::common_detail::ToValueArray(resolved.matched_sources));
        o.emplace_back("conflicts",core::op_detail::ToStringArray(resolved.cycle_or_conflict_path));
        if (resolved.status==PolicyResolutionStatus::RESOLVED) o.emplace_back("rule",resolved.effective_rule.ToValue());
        if (const auto local=policies.ActivePolicy(target_scope,category)) o.emplace_back("local",local->ToValue());
        core::common_detail::PutField(o, "status", core::Value{status_name(resolved.status)});
        core::common_detail::PutField(o, "effective_mode", core::Value{mode_name(resolved.effective_mode)});
        core::common_detail::PutField(o, "effective_budget", core::Value{std::to_string(resolved.effective_budget)});
        core::common_detail::PutField(o, "effective_constraints", core::op_detail::ToStringArray(resolved.effective_constraints));
        core::common_detail::PutField(o, "inherited_fields_trace", core::op_detail::ToStringArray(resolved.inherited_fields_trace));
        core::common_detail::PutField(o, "overridden_fields_trace", core::op_detail::ToStringArray(resolved.overridden_fields_trace));
        core::common_detail::PutField(o, "affected_scope", core::Value{resolved.affected_scope});
        core::common_detail::PutField(o, "missing_configuration", core::Value{resolved.missing_configuration});
        core::common_detail::PutField(o, "is_preview", core::Value{resolved.is_preview});
        core::CommonToolResult res;
        res.data = core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"), core::common_detail::MakeObject(std::move(o))};
        return res;
    }

    const bool policy_confirm=tool_name=="worldloom_confirm_adoption_policy";
    const bool policy_start=tool_name=="worldloom_initialize_adoption_policy";
    const bool policy_adopt=tool_name=="worldloom_adopt_change";
    const bool policy_review=tool_name=="worldloom_review_change";
    const bool policy_revoke=tool_name=="worldloom_revoke_change_review";
    if (policy_confirm || policy_start || policy_adopt || policy_review || policy_revoke) {
        core::CommonResourceRef candidate,decision,confirmation;
        core::u64 revision{},policy_revision{};
        bool confirm=false,approved=false;
        std::optional<std::string> deadline;
        std::string content_id;
        std::vector<std::string> parts;
        if (policy_revoke) {
            if (!core::common_detail::ReadStruct(input,"decision",decision)) {
                decision.kind="review_decision";
                decision.authority=wb_.Authority();
                if (!core::common_detail::ReadString(input,"decision_id",decision.id) || decision.id.empty())
                    return policy_invalid("请指定审阅记录");
            } else if (core::Member(input,"decision_id")) return policy_invalid("请指定唯一的审阅记录");
            const auto record=policies.GetReviewDecision(decision);
            if (!record || record->reviewer!=principal) return policy_invalid("没有可撤回的审阅记录");
            candidate=record->candidate_ref;
        } else if (!candidate_ref(candidate) || !ReadU64Flex(input,"expected_candidate_revision",revision) || !revision)
            return policy_invalid("请选择候选和确切修订");
        if ((policy_confirm || policy_adopt) && (!core::common_detail::ReadBool(input,"confirm",confirm) || !confirm))
            return policy_invalid("需要明确确认本次操作");
        if (policy_start && !core::common_detail::ReadStruct(input,"confirmation",confirmation))
            return policy_invalid("初始化需要原始作者确认引用");
        if (policy_confirm && (!core::common_detail::ReadString(input,"content_id",content_id) || content_id.empty()))
            return policy_invalid("请指定待确认的策略内容标识");
        if (policy_adopt && !ReadU64Flex(input,"expected_policy_revision",policy_revision))
            return policy_invalid("请指定当前策略修订");
        if (policy_review) {
            if (!core::op_detail::ReadStringArray(input,"part_ids",parts) || parts.empty() ||
                !core::common_detail::ReadBool(input,"approved",approved))
                return policy_invalid("请选择变更项，明确批准或退回");
            if (core::Member(input,"expires_at") && (!core::common_detail::ReadString(input,"expires_at",deadline.emplace()) ||
                !adoption::Deadline(*deadline,now_timestamp))) return policy_invalid("审阅有效期需要将来的 UTC 时刻，精确到秒");
        }
        const auto& target=policy_revoke?decision:candidate;
        const auto grant=policy_review?"policy:review":policy_revoke?"policy:revoke_review":
            policy_adopt?"policy:adopt":"policy:admin";
        auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(tool_name),principal,ctx,input,
            wb_.Authorization(),grant,{target},now_timestamp);
        if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=core::OperationStatus::QUEUED)
            return accepted;
        const auto op_ref=accepted.operation->operation;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::RUNNING);
        const auto fail_policy=[&](const core::CommonServiceError& issue) {
            return fail_mutation(op_ref,issue.code,issue.phase,issue.reason,{target});
        };
        const auto rejected=[&](std::string message) {
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_RULE_REJECTED,"decide",std::move(message),{target});
        };
        const auto submitted=policies.GetCandidate(candidate);
        if (!submitted || !adoption::Belongs(*submitted,policy_scope)) return rejected("当前范围中没有该候选");
        if (!policy_revoke && revision!=submitted->revision)
            return fail_mutation(op_ref,core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide","候选内容已改变",{candidate});
        const auto key=ctx.business_key.value_or(op_ref.id);
        core::CommonServiceError issue;
        if (policy_review) {
            ReviewDecisionRecord rec;
            if (!policies.SubmitReviewDecision(candidate,std::move(parts),principal,ctx.scope,wb_.Authorization(),key,
                    revision,approved,deadline,&rec,&issue,nullptr,now_timestamp)) return fail_policy(issue);
            return complete_mutation(op_ref,rec.decision_ref,rec.ToValue());
        }
        if (policy_revoke) {
            auto rev=policies.RevokeReviewDecision(decision,principal,ctx.scope,wb_.Authorization(),key,now_timestamp);
            if (!rev.revoked) return rev.error?fail_policy(*rev.error):rejected("撤回审阅未生效");
            core::Value::Object result{{"decision",decision.ToValue()},{"revoked",core::Value(true)},
                {"effective_scope",core::Value(rev.effective_scope)}};
            if (rev.existing_adoption) result.emplace_back("adoption",rev.existing_adoption->ToValue());
            return complete_mutation(op_ref,decision,core::Value(std::move(result)));
        }
        if (submitted->parts.empty()) return rejected("采用候选中缺少变更");
        const auto& part=submitted->parts.front();
        const bool standard=adoption::ObjectiveRevision::Category(part.category);
        if (standard && policy_adopt) {
            if (submitted->adopted) return complete_mutation(op_ref,candidate,policies.CandidateDetails(candidate));
            const auto* objective=resolve_objective(part.proposed_value);
            std::string mismatch;
            if (!objective || !adoption::ObjectiveRevision::Ready(*submitted,*objective,policies,mismatch))
                return rejected(mismatch.empty()?"无法读取该目标的登记版本":mismatch);
        } else if (submitted->parts.size()!=1) return rejected("请选择单项采用候选");
        if (policy_confirm || policy_start) {
            if (part.category!="policy_change" || !part.proposed_policy_definition)
                return rejected("初始化需要策略变更候选");
            const auto& policy=*part.proposed_policy_definition;
            if (ctx.scope.world || ctx.scope.instance || !policy.categories.contains("policy_change") ||
                policies.BootstrapState().policy_change_initialized || !submitted->pending)
                return rejected("只可确认工作台的第一条策略变更规则");
            if (policy_confirm) {
                if (policy.policy_ref.content_id!=content_id) return rejected("内容标识与所选策略不一致");
                BootstrapConfirmationRecord receipt;
                if (!policies.RecordAuthorBootstrapConfirmation(candidate,principal,ctx.scope,wb_.Authorization(),
                        &receipt,&issue,now_timestamp)) return fail_policy(issue);
                return complete_mutation(op_ref,receipt.confirmation_ref,receipt.ToValue());
            }
        }
        if (policy_adopt && !standard && !part.proposed_policy_definition && part.category!="creator_proposal" &&
            part.category!="model_result") return rejected("此内容不支持独立采用");
        const auto result=policy_start ? policies.InitializeFirstPolicyChangeRule(candidate,confirmation,true,
            principal,ctx.scope,wb_.Authorization(),key,now_timestamp) :
            policies.DecideAndAdoptCandidate(candidate,policy_revision,principal,ctx.scope,wb_.Authorization(),key,
                false,now_timestamp,revision);
        if (!result.Adopted()) return result.error?fail_policy(*result.error):rejected("策略尚未生效");
        AppendAuditEntryLocked(observability::AuditOpcode::OP_SYSTEM_CONFIG_MUT,principal.subject,"policy:"+candidate.id);
        auto outcome=result.ToValue();
        if (standard) {
            auto& fields=std::get<core::Value::Object>(outcome.data);
            fields.emplace_back("objective",*core::Member(part.proposed_value,"objective"));
            fields.emplace_back("activated",core::Value(true));
            if (const auto* activated=resolve_objective(part.proposed_value)) notify_objective(activated->reference);
        } else if (part.category!="policy_change")
            std::get<core::Value::Object>(outcome.data).emplace_back("awaiting",core::Value(
                part.category=="creator_proposal" ? "author_acceptance" : "requester_acceptance"));
        return complete_mutation(op_ref,candidate,std::move(outcome));
    }

    return MakePreAcceptanceError(core::ServiceErrorCode::WL_CAPABILITY_MISSING, "accept",
        "Unhandled platform MCP tool: " + std::string(tool_name), {});
}

} // namespace worldloom::package
