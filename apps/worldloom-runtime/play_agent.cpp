#include <worldloom/package/objective.hpp>
#include "relation_routes.hpp"
#include "player_runtime.hpp"
#include "layer_work.hpp"
#include "runtime_support.hpp"
#include "blueprint_agent.hpp"
#include "blueprint_play.hpp"
#include <worldloom/sdk/v1/agent.hpp>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <deque>
#include <worldloom/core/sha256.hpp>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace worldloom::apps {
namespace {

using namespace core;
using namespace kernel;
using namespace agent_reply;

using sub_detail::DecF64;
using sub_detail::DecI64;
using sub_detail::DecU64;

bool IsBlueprint(const RuntimeWorld& session) {
    return session.UsesRoleActions() && session.ActiveRuntime();
}

std::unique_ptr<ParticipantActions> PartyFor(const RuntimeWorld& world,const std::string& owner) {
    if (!world.play || !world.play->agent) return {};
    auto participants=world.play->agent();
    if (participants) participants->Observe(world,owner,"[AI]"+owner);
    return participants;
}

struct Lease {
    std::string world;
    u64 actor{};
    u64 connection{};
    std::string id;
};

std::string NewBindingId() {
    std::random_device random;
    return std::to_string(random())+"-"+std::to_string(random());
}

using Task=AgentTask;

using TaskKey = std::pair<std::string,std::string>;
using Tasks = std::map<TaskKey,std::shared_ptr<Task>>;

struct RunningTask {
    Tasks& tasks;
    TaskKey key;
    std::shared_ptr<Task> task;
    std::unique_lock<std::mutex>& lock;

    RunningTask(Tasks& table,TaskKey identity,std::shared_ptr<Task> job,std::unique_lock<std::mutex>& guard)
        :tasks(table),key(std::move(identity)),task(std::move(job)),lock(guard){}
    ~RunningTask() {
        if (!lock.owns_lock()) lock.lock();
        auto it=tasks.find(key);
        if (it!=tasks.end() && it->second==task) tasks.erase(it);
    }
};

bool Cancel(Tasks& tasks, const TaskKey& key, const std::string& id = {}) {
    const auto found=tasks.find(key);
    if (found==tasks.end() || (!id.empty() && found->second->request!=id)) return false;
    found->second->cancelled=true;
    tasks.erase(found);
    return true;
}

} // namespace

struct PlayDelegation {
    std::shared_ptr<CompanionPass> ticket;
    std::string turn_key;
    u64 turn_revision{};
    void Account(const Value& data) {
        u64 taken{},work{},spent{};
        (void)sub_detail::ReadU64Json(data,"steps",taken);
        (void)sub_detail::ReadU64Json(data,"evaluated",work);
        (void)sub_detail::ReadU64Json(data,"cost",spent);
        steps+=taken;
        evaluated+=work;
        cost+=spent;
        if (!directive.empty()) {
            selected=Text(data,"active_directive");
            selected_title=Text(data,"directive_title");
            if (!selected.empty()) cost_by_directive[selected]+=spent;
        } else {
            goal_cost+=spent;
            if (Enabled(data,"complete") && index<goals.size()) {
                ++index;
                goal_cost=0;
            }
        }
    }
    using Clock=std::chrono::steady_clock;
    CommonPrincipalRef principal;
    std::string id,digest,role,lease,identity,last,last_reason,last_revision;
    std::string directive,selected,selected_title,intent;
    std::map<std::string,u64> cost_by_directive;
    Value::Array goals;
    std::shared_ptr<std::atomic_bool> signal=std::make_shared<std::atomic_bool>(false);
    Clock::time_point next{};
    std::chrono::milliseconds interval{1000};
    u64 limit{64},turns{},steps{},evaluated{},cost{},connection{},goal_cost{};
    std::size_t index{};
    bool takeover{},in_flight{},on_change{true},await_change{};
    u64 observation{};
    std::string phase{"scheduled"};
    Value::Array action_names;
    Value approval{};

    static bool Names(const RuntimeWorld& world,const Value& goal,Value& result) {
        std::set<u64> ids;
        const auto include=[&](const Value& key) {
            u64 rule{};
            if (!sub_detail::ReadU64Json(Value(Value::Object{{"id",key}}),"id",rule) || !rule) return false;
            ids.insert(rule);
            return true;
        };
        if (IsBlueprint(world)) {
            for (const auto name:{"rules","allow_cancel","pending","bindings"}) {
                const auto* source=Member(goal,name);
                if (!source) continue;
                const auto* items=std::get_if<Value::Array>(&source->data);
                if (!items) return false;
                for (const auto& item:*items) {
                    const auto* ref=Member(item,"rule_id");
                    if (ref) {
                        if (!include(*ref)) return false;
                    } else if (!std::holds_alternative<Value::Object>(item.data) && !include(item)) return false;
                }
            }
            for (const auto name:{"parameters","costs"}) {
                const auto* source=Member(goal,name);
                if (!source) continue;
                const auto* entries=std::get_if<Value::Object>(&source->data);
                if (!entries) return false;
                for (const auto& [entry,_]:*entries) if (!include(Value(entry))) return false;
            }
        } else if (const auto* arrival=Member(goal,"then")) {
            const auto* ref=Member(*arrival,"rule_id");
            if (!ref || !include(*ref)) return false;
        }
        Value::Object names;
        for (const auto rule_number:ids) {
            const auto rule=std::find_if(world.rules.begin(),world.rules.end(),[&](const auto& op){return op.rule_id==rule_number;});
            if (IsBlueprint(world)) {
                if (rule==world.rules.end()) return false;
                const auto& name=rule->engine_kind=="package"?rule->name:rule->title;
                names.emplace_back(std::to_string(rule_number),Value(name));
            } else {
                if (world.package_content_id.empty()) return false;
                names.emplace_back(std::to_string(rule_number),Value(world.package_content_id));
            }
        }
        result=Value(std::move(names));
        return true;
    }

    bool MatchesGoal(const RuntimeWorld& world,std::size_t n) const {
        if (n>=goals.size()) return false;
        Value names;
        return Names(world,goals[n],names) && (n<action_names.size()?action_names[n]==names:
            std::get<Value::Object>(names.data).empty());
    }

    bool Active() const {
        return !signal->load() && (phase=="scheduled" || phase=="waiting" || phase=="running");
    }
    void Withdraw(RuntimeWorld* world) {
        if (world) {
            const auto pending=world->votes.find({principal.subject,!takeover});
            if (pending!=world->votes.end() && pending->second.assignment==id) world->DropApproval(pending->first,"withdrawn");
        }
        intent.clear();
    }
    void Pause(std::string reason) {
        if (!Active()) return;
        signal->store(true);
        phase="paused";
        await_change=false;
        last=std::move(reason);
        lease.clear();
        connection=0;
    }
    bool Resumable() const {
        return !in_flight && (phase=="paused" || phase=="blocked") &&
            turns<limit && (!directive.empty() || index<goals.size());
    }
    void Stop(std::string reason) {
        signal->store(true);
        phase="cancelled";
        await_change=false;
        lease.clear();
        connection=0;
        last=std::move(reason);
    }
    Value::Object Details(const RuntimeWorld& world) const {
        Value::Array pending,changed,history;
        for (auto n=index;n<goals.size();++n) {
            pending.push_back(goals[n]);
            if (!MatchesGoal(world,n)) changed.push_back(DecU64(n+1));
        }
        const auto records=world.player_history.outcomes.find(principal.subject);
        if (records!=world.player_history.outcomes.end()) {
            for (auto it=records->second.rbegin();it!=records->second.rend();++it) {
                if (it->subject!=identity) continue;
                const auto& fields=it->data;
                const auto belongs=std::find_if(fields.begin(),fields.end(),[](const auto& row){return row.first=="assignment_id";});
                if (belongs==fields.end() || belongs->second!=Value(id)) continue;
                Value::Object row{{"request_id",Value(it->id)},{"revision",Value(it->revision)},{"summary",Value(it->summary)}};
                for (const auto& [key,field]:fields) if (key=="turn" || key=="goal_index" || key=="cost" || key=="evaluated" ||
                    key=="active_directive" || key=="directive_title" || key=="reason" || key=="complete" ||
                    key=="approval" || key=="steps" || key=="replans")
                    row.emplace_back(key,field);
                history.emplace_back(std::move(row));
            }
        }
        return {{"remaining_goals",Value(std::move(pending))},{"changed_goals",Value(std::move(changed))},
            {"turn_history",Value(std::move(history))},{"request_id",Value(id)}};
    }

    Value Describe() const {
        Value::Array costs;
        for (const auto& [name,total]:cost_by_directive)
            costs.emplace_back(Value::Object{{"directive",Value(name)},{"cost",DecU64(total)}});
        return Value(Value::Object{{"request_id",Value(id)},{"mode",Value(takeover ? "takeover" : "companion")},
            {"state",Value(phase)},{"active",Value(Active())},{"resumable",Value(Resumable())},{"in_flight",Value(in_flight)},{"summary",Value(last)},{"reason",Value(last_reason)},
            {"last_revision",Value(last_revision)},{"turns",DecU64(turns)},{"turn_limit",DecU64(limit)},
            {"steps",DecU64(steps)},{"cost",DecU64(cost)},{"evaluated",DecU64(evaluated)},
            {"interval_ms",DecI64(interval.count())},{"goal_count",DecU64(goals.size())},
            {"wake_on",Value(on_change?"change":"interval")},{"waiting_for_change",Value(await_change && Active())},
            {"following",Value(!takeover && index<goals.size() && Member(goals[index],"follow")!=nullptr)},
            {"goals_reached",DecU64(index)},{"directive",Value(directive)},{"selected",Value(selected)},
            {"selected_title",Value(selected_title)},{"directive_costs",Value(std::move(costs))},{"intent_id",Value(intent)},{"approval",approval},
            {"complete",Value(directive.empty() && index==goals.size())}});
    }
};

void RuntimeWorld::FinishApproval(const Seat& voter,const Approval& vote,std::string_view disposition,
                                  const kernel::ActionReceipt* result) {
    if (vote.request.empty() && vote.assignment.empty()) return;
    const auto* live=ActiveRuntime();
    const auto number=result?result->revision:live?live->GetRevision():vote.revision;
    const auto key=result?"countersigned":std::string(disposition);
    const auto notice=result?"会签行动已获同意并提交":disposition=="withdrawn"?"已撤回会签":
        disposition=="superseded"?"此席位已改选其他行动":disposition=="revoked"?"会签时的控制权限已经结束":
        disposition=="rejected"?"会签已满足，世界未接受该行动":"原会签对应的世界或席位已变化";
    Value::Object record{{"intent_id",Value(vote.id)},{"state",Value(key)},
        {"voted_at",Value(std::to_string(vote.revision))},{"revision",Value(std::to_string(number))}};
    if (result) {
        record.emplace_back("action_id",Value(std::to_string(result->action_id)));
        record.emplace_back("action_state",Value(runtime_detail::ActionStateName(result->state)));
        record.emplace_back("cost",DecU64(vote.cost));
    }
    const Value resolution(std::move(record));
    const auto history=player_history.outcomes.find(voter.first);
    if (!vote.request.empty() && history!=player_history.outcomes.end()) {
        for (auto& entry:history->second) {
            if (entry.id!=vote.request) continue;
            const Value before(entry.data);
            if (Text(before,"intent_id")!=vote.id || Text(before,"reason")!="awaiting_votes") continue;
            Set(entry.data,"approval",resolution);
            Set(entry.data,"reason",Value(key));
            entry.summary=notice;
            entry.revision=std::to_string(number);
            if (!result) break;
            u64 used{},left{};
            (void)sub_detail::ReadU64Json(before,"cost",used);
            if (vote.cost) Set(entry.data,"cost",DecU64(used+vote.cost));
            if (vote.direct_last) Set(entry.data,"complete",Value(true));
            if (sub_detail::ReadU64Json(before,"remaining",left) && left) Set(entry.data,"remaining",DecU64(left-1));
            const auto* raw=Member(before,"actions");
            auto steps=raw && std::holds_alternative<Value::Array>(raw->data)?std::get<Value::Array>(raw->data):Value::Array{};
            auto step=std::get<Value::Object>(vote.command.data);
            step.emplace_back("action_id",Value(std::to_string(result->action_id)));
            step.emplace_back("action_state",Value(runtime_detail::ActionStateName(result->state)));
            step.emplace_back("revision",Value(std::to_string(number)));
            if (live) step.emplace_back("world_time",DecI64(live->GetWorldTime()));
            steps.emplace_back(std::move(step));
            Set(entry.data,"steps",DecU64(steps.size()));
            Set(entry.data,"actions",Value(std::move(steps)));
            break;
        }
    }
    if (vote.assignment.empty()) return;
    const auto found=player_history.assignments.find(voter.first);
    if (found==player_history.assignments.end() || !found->second) return;
    auto& job=*found->second;
    if (job.id!=vote.assignment || job.intent!=vote.id || job.takeover==voter.second) return;
    job.intent.clear();
    job.await_change=false;
    job.approval=resolution;
    job.last=notice;
    job.last_reason=key;
    job.last_revision=std::to_string(number);
    if (result) {
        ++job.steps;
        job.cost+=vote.cost;
        if (vote.directive.empty()) job.goal_cost+=vote.cost;
        else job.cost_by_directive[vote.directive]+=vote.cost;
    }
    if (job.Active()) {
        job.phase=job.turns>=job.limit?"exhausted":"scheduled";
        job.next=PlayDelegation::Clock::now()+job.interval;
    }
}

void RuntimeWorld::DropApproval(const Seat& voter,std::string_view reason) {
    const auto found=votes.find(voter);
    if (found==votes.end()) return;
    FinishApproval(voter,found->second,reason);
    votes.erase(found);
}

void RuntimeWorld::DropApprovals(std::string_view reason) {
    for (const auto& [voter,approval]:votes) FinishApproval(voter,approval,reason);
    votes.clear();
}

const PlayerHistory::Outcome* PlayerHistory::Find(const std::string& key,std::string_view id) const {
    const auto entries=outcomes.find(key);
    if (entries==outcomes.end()) return nullptr;
    for (const auto& item:entries->second) if (item.id==id) return &item;
    return nullptr;
}
void PlayerHistory::Record(const std::string& key,Outcome outcome) {
    auto& entries=outcomes[key];
    for (auto& row:entries) if (row.id==outcome.id) {
        row=std::move(outcome);
        return;
    }
    if (entries.size()>=64) entries.pop_front();
    entries.push_back(std::move(outcome));
}


bool PlayerHistory::OutcomeField(std::string_view field) {
    return field=="assignment_id" || field=="turn" || field=="goal_index" || field=="complete" || field=="steps" || field=="actions" || field=="reason" || field=="stopped" ||
        field=="approval" || field=="active_directive" || field=="directive_title" || field=="intent_id" || field=="remaining" ||
        field=="evaluated" || field=="replans" || field=="cost" || field=="strategy" || field=="selected_cell" || field=="progress_metric";
}

void PlayerHistory::Save(Value::Object& destination) const {
    if (outcomes.empty() && assignments.empty() && web_profiles.empty()) return;
    Value::Array history,goals,players;
    for (const auto& [subject,binding]:web_profiles)
        players.emplace_back(Value::Object{{"subject",Value(subject)},{"binding",Value(binding)}});
    for (const auto& [subject,records]:outcomes) {
        Value::Array entries;
        for (const auto& row:records) {
            entries.emplace_back(Value::Object{
                {"request_id",Value(row.id)},{"digest",Value(row.digest)},{"actor",Value(row.subject)},
                {"revision",Value(row.revision)},{"message",Value(row.summary)},{"data",Value(row.data)}});
        }
        history.emplace_back(Value::Object{{"player",Value(subject)},{"actions",Value(std::move(entries))}});
    }
    for (const auto& [subject,job]:assignments) {
        if (!job) continue;
        auto body=job->Describe();
        auto& row=std::get<Value::Object>(body.data);
        row.emplace_back("player",Value(subject));
        row.emplace_back("digest",Value(job->digest));
        row.emplace_back("identity",Value(job->identity));
        row.emplace_back("role_id",Value(job->role));
        row.emplace_back("goals",Value(job->goals));
        if (!job->action_names.empty()) row.emplace_back("action_names",Value(job->action_names));
        row.emplace_back("goal_cost",DecU64(job->goal_cost));
        if (job->in_flight) {
            row.emplace_back("turn_request",Value(job->turn_key));
            row.emplace_back("turn_revision",Value(std::to_string(job->turn_revision)));
        }
        goals.push_back(std::move(body));
    }
    destination.emplace_back("player_progress",Value(Value::Object{
        {"history",Value(std::move(history))},{"assignments",Value(std::move(goals))},{"players",Value(std::move(players))}}));
}

bool PlayerHistory::Restore(const Value& state) {
    const auto* data=Member(state,"player_progress");
    if (!data) return true;
    using sub_detail::ReadU64Json;
    const auto items=[](const Value& row,const char* key) {
        const auto* raw=Member(row,key);
        return raw?std::get_if<Value::Array>(&raw->data):nullptr;
    };
    const auto owner=[](const std::string& name){
        return name.starts_with("player:") && name.size()>7 && ValidUtf8(name,256);
    };
    const auto* history=items(*data,"history");
    const auto* jobs=items(*data,"assignments");
    if (!history || !jobs) return false;
    PlayerHistory loaded;
    if (const auto* profiles=items(*data,"players")) {
        std::set<std::string> identities;
        for (const auto& row:*profiles) {
            const auto who=Text(row,"subject"),binding=Text(row,"binding");
            if (!owner(who) || !binding.starts_with("seat/sha256:") || binding.size()!=76 ||
                !identities.insert(binding).second || !loaded.web_profiles.emplace(who,binding).second)
                return false;
        }
    } else if (Member(*data,"players")) return false;
    for (const auto& row:*history) {
        const auto who=Text(row,"player");
        const auto* records=items(row,"actions");
        if (!owner(who) || !records || records->size()>64 || loaded.outcomes.contains(who)) return false;
        auto& entries=loaded.outcomes[who];
        std::set<std::string> ids;
        for (const auto& item:*records) {
            const auto* raw=Member(item,"data");
            const auto* fields=raw?std::get_if<Value::Object>(&raw->data):nullptr;
            const auto request=Text(item,"request_id");
            if (!fields || request.empty() || !ValidUtf8(request,120) || !ids.insert(request).second) return false;
            for (const auto& [name,_]:*fields) if (!OutcomeField(name)) return false;
            entries.push_back({request,Text(item,"digest"),Text(item,"actor"),Text(item,"revision"),
                Text(item,"message"),*fields});
        }
    }
    for (const auto& row:*jobs) {
        const auto who=Text(row,"player");
        const auto mode=Text(row,"mode");
        const auto* goals=items(row,"goals");
        const auto* costs=items(row,"directive_costs");
        auto job=std::make_shared<PlayDelegation>();
        job->id=Text(row,"request_id");
        job->identity=Text(row,"identity");
        job->takeover=mode=="takeover";
        job->role=Text(row,"role_id");
        job->digest=Text(row,"digest");
        job->directive=Text(row,"directive");
        job->selected=Text(row,"selected");
        job->selected_title=Text(row,"selected_title");
        job->last=Text(row,"summary");
        job->last_revision=Text(row,"last_revision");
        job->last_reason=Text(row,"reason");
        if (const auto* prior=Member(row,"approval")) job->approval=*prior;
        job->phase=Text(row,"state");
        const auto wake_mode=Text(row,"wake_on");
        if (!wake_mode.empty() && wake_mode!="change" && wake_mode!="interval") return false;
        job->on_change=wake_mode!="interval";
        u64 gap{},position{};
        if (!owner(who) || (mode!="companion" && !job->takeover) ||
            job->id.empty() || !ValidUtf8(job->id,120) || job->digest.empty() || job->identity.empty() ||
            !goals || goals->size()>16 || goals->empty()==job->directive.empty() || !costs ||
            !ReadU64Json(row,"turn_limit",job->limit) || job->limit>1024 || !job->limit ||
            !ReadU64Json(row,"turns",job->turns) || job->turns>job->limit ||
            !ReadU64Json(row,"steps",job->steps) || !ReadU64Json(row,"cost",job->cost) ||
            !ReadU64Json(row,"evaluated",job->evaluated) || !ReadU64Json(row,"goal_cost",job->goal_cost) ||
            !ReadU64Json(row,"goals_reached",position) || position>goals->size() ||
            !ReadU64Json(row,"interval_ms",gap) || gap<100 || gap>3600000) return false;
        job->principal.subject=who;
        job->goals=*goals;
        if (Member(row,"action_names")) {
            const auto* names=items(row,"action_names");
            if (!names || names->size()!=goals->size() ||
                !std::all_of(names->begin(),names->end(),[](const auto& item){return std::holds_alternative<Value::Object>(item.data);}))
                return false;
            job->action_names=*names;
        }
        job->index=static_cast<std::size_t>(position);
        job->interval=std::chrono::milliseconds(static_cast<i64>(gap));
        for (const auto& entry:*costs) {
            const auto directive=Text(entry,"directive");
            u64 cost{};
            if (directive.empty() || !ReadU64Json(entry,"cost",cost) ||
                !job->cost_by_directive.emplace(directive,cost).second) return false;
        }
        if (job->Active()) job->Pause("存档中的委托已暂停");
        if (Enabled(row,"in_flight")) {
            if (!ReadU64Json(row,"turn_revision",job->turn_revision)) return false;
            job->turn_key=Text(row,"turn_request");
            if (job->turn_key.empty()) return false;
            const auto* action=loaded.Find(who,job->turn_key);
            if (action && action->subject==job->identity) {
                job->Account(Value(action->data));
                job->last_revision=action->revision;
                job->last=action->summary;
                job->last_reason=Text(Value(action->data),"reason");
            } else if (job->phase!="cancelled") job->phase="interrupted";
        }
        if (job->phase!="cancelled" && job->phase!="interrupted") {
            if (job->directive.empty() && job->index==job->goals.size()) job->phase="completed";
            else if (job->turns>=job->limit) job->phase="exhausted";
        }
        if (!loaded.assignments.emplace(who,std::move(job)).second) return false;
    }
    *this=std::move(loaded);
    return true;
}

void PlayerHistory::Reconcile(u64 revision) {
    for (auto& [_,history]:outcomes) for (auto& entry:history) {
        const Value data(entry.data);
        if (Text(data,"reason")!="awaiting_votes") continue;
        Set(entry.data,"reason",Value("approval_interrupted"));
        Set(entry.data,"approval",Value(Value::Object{{"intent_id",Value(Text(data,"intent_id"))},
            {"state",Value("interrupted")},{"revision",Value(std::to_string(revision))}}));
        entry.summary="会签没有跨会话延续，请查看当前世界状态";
    }
    for (auto& [_,job]:assignments) {
        if (!job || job->phase!="interrupted") continue;
        if (revision==job->turn_revision) {
            job->phase=job->turns>=job->limit?"exhausted":"paused";
            job->last="本轮没有改变世界，委托已暂停";
        } else {
            job->last="世界已经推进，本轮未收到完整回执。请依据当前进度重新委托";
            job->last_reason="result_unknown";
        }
    }
}

struct PlayerRuntime::PlayControls {
    struct Subscription {
        u64 connection{};
        std::string id;
        blueprint_agent::Role player;
    };
    std::map<TaskKey,Subscription> subscriptions;
    std::map<std::string,Lease> owners;
    Tasks tasks;
    using Delegation=PlayDelegation;
    using Schedule=std::map<TaskKey,std::shared_ptr<Delegation>>;
    Schedule assignments;
    static u64 LiveConnection(const PlayerRuntime& host, const RuntimeWorld& world,
                              const CommonPrincipalRef& principal, u64 actor) {
        std::lock_guard clients(host.ws_clients_mutex_);
        const auto matches=[&](const WsWorldClientSession& ws) {
            return ws.principal==principal && ws.world_key==world.world_key &&
                   ws.authenticated && ws.subscribed && ws.can_interact;
        };
        if (IsBlueprint(world)) {
            for (auto it=host.ws_clients_.rbegin(); it!=host.ws_clients_.rend(); ++it)
                if (matches(it->second)) return it->first;
        } else if (const auto* pose=world.kinematics.FindActor(actor)) {
            const auto ws=host.ws_clients_.find(pose->conn_id);
            if (ws!=host.ws_clients_.end() && matches(ws->second) && ws->second.actor_entity_id==actor)
                return pose->conn_id;
        }
        return 0;
    }

    std::string ActiveLease(const TaskKey& key) const {
        const auto found=owners.find(key.first);
        return found!=owners.end() && found->second.world==key.second ? found->second.id : "";
    }

    void Revoke(PlayerRuntime& host,const std::string& subject,bool interrupted=false) {
        const auto found=owners.find(subject);
        if (found==owners.end()) return;
        const TaskKey old{subject,found->second.world};
        const auto delegated=assignments.find(old);
        if (delegated!=assignments.end() && delegated->second->takeover && delegated->second->Active()) {
            auto& job=*delegated->second;
            job.Withdraw(host.LookupWorldLocked(old.second));
            if (interrupted) job.Pause("游玩连接或角色已改变，重新授权后可继续");
            else job.Stop("接管已结束");
        }
        const auto active=tasks.find(old);
        if (active!=tasks.end() && active->second->takeover) Cancel(tasks,old);
        owners.erase(found);
    }

    void Observe(PlayerRuntime& host, const RuntimeWorld& world,
                 const CommonPrincipalRef& principal, u64 actor) {
        const TaskKey key{principal.subject,world.world_key};
        if (const auto saved=world.player_history.assignments.find(principal.subject);
            saved!=world.player_history.assignments.end()) {
            assignments.insert_or_assign(key,saved->second);
        } else assignments.erase(key);
        const auto player=IsBlueprint(world) ? blueprint_agent::AssignedRole(world,principal,false)
                                             : blueprint_agent::Role{};
        const u64 connection=LiveConnection(host,world,principal,actor);
        const auto previous=subscriptions.find(key);
        const bool changed=previous==subscriptions.end() || previous->second.connection!=connection ||
                           previous->second.player!=player;
        const auto lease=owners.find(key.first);
        if (lease!=owners.end() && lease->second.world==key.second &&
            (!connection || changed || connection!=lease->second.connection || actor!=lease->second.actor))
            Revoke(host,key.first,true);
        const auto delegated=assignments.find(key);
        if (delegated!=assignments.end() && delegated->second->Active() && delegated->second->connection &&
            delegated->second->connection!=connection) {
            delegated->second->Withdraw(host.LookupWorldLocked(key.second));
            delegated->second->Pause("游玩连接已改变");
        }
        const auto running=tasks.find(key);
        if (running!=tasks.end() && running->second->connection && running->second->connection!=connection)
            Cancel(tasks,key);
        if (!connection) subscriptions.erase(key);
        else if (changed) subscriptions[key]={connection,NewBindingId(),player};
    }

    void Append(Value::Object& body, const TaskKey& key) const {
        const auto sub=subscriptions.find(key);
        const auto lease=ActiveLease(key);
        Set(body,"connection_id",Value(sub==subscriptions.end() ? std::string{} : sub->second.id));
        Set(body,"takeover",Value(!lease.empty()));
        Set(body,"lease_id",Value(lease));
        if (const auto job=assignments.find(key);job!=assignments.end())
            Set(body,"delegation",job->second->Describe());
        if (const auto active=tasks.find(key);active!=tasks.end()) {
            const auto& pending=*active->second;
            Set(body,"running",Value(Value::Object{{"request_id",Value(pending.request)},
                {"mode",Value(pending.takeover ? "takeover" : "companion")},{"steps",DecU64(pending.dispatched)},
                {"evaluated",DecU64(pending.evaluations)},{"replans",DecU64(pending.replans)}}));
        }
    }
};

std::string PlayerRuntime::PlayRevisionLocked(RuntimeWorld& world,const CommonPrincipalRef& principal) {
    Value::Object interests{{"revision",Value(std::to_string(world.ActiveRuntime()->GetRevision()))},
        {"world",Value(world.world_key)},{"content",Value(world.package_content_id)},
        {"controlled",Value(PlayerControlledLocked(world,principal))}};
    if (play_controls_) play_controls_->Append(interests,{principal.subject,world.world_key});
    AppendSeatInterestsLocked(interests,world,principal);
    std::string stamp;
    if (CanonicalJsonSha256Hex(Value(std::move(interests)),stamp)!=JsonError::NONE) return {};
    return stamp;
}

std::optional<Value> PlayerRuntime::CompanionAssignmentLocked(const RuntimeWorld& world,
    const CommonPrincipalRef& principal,const CompanionPass* pass) {
    if (!world.ActiveRuntime() || !CanAccessHostedWorld(principal,world,"world:query") ||
        !CanAccessHostedWorld(principal,world,"world:interact")) return {};
    const auto assignment=world.player_history.assignments.find(principal.subject);
    if (assignment==world.player_history.assignments.end() || !assignment->second) return {};
    const auto& job=*assignment->second;
    if (job.takeover || (pass && (!pass->action || !job.id.starts_with(pass->Prefix())))) return {};
    std::string actor;
    if (IsBlueprint(world)) {
        const auto role=blueprint_agent::AssignedRole(world,principal,true);
        if (!role.Joined() || !role.agent_allowed || !role.Seated(world,principal,true)) return {};
        actor=role.id+"/"+std::to_string(role.actor);
    } else {
        const auto party=PartyFor(world,principal.subject.substr(7));
        if (!party || !party->Identity(false).IsValid()) return {};
        actor=std::to_string(party->Identity(false).value);
    }
    if (job.identity!="companion/"+actor) return {};
    auto body=job.Details(world);
    body.emplace_back("world_key",Value(world.world_key));
    body.emplace_back("role_id",Value(job.role));
    body.emplace_back("delegation",job.Describe());
    body.emplace_back("ok",Value(true));
    return Value(std::move(body));
}

void PlayerRuntime::AppendPlayControlLocked(Value& body, const RuntimeWorld& world,
                                               const CommonPrincipalRef& principal) {
    auto* fields=std::get_if<Value::Object>(&body.data);
    if (!fields || !IsBlueprint(world)) return;
    if (!play_controls_) play_controls_=std::make_shared<PlayControls>();
    play_controls_->Observe(*this,world,principal,0);
    play_controls_->Append(*fields,{principal.subject,world.world_key});
}

void PlayerRuntime::ResetWorldPlayControlsLocked(const std::string& world_key) {
    if (!play_controls_) return;
    auto& state=*play_controls_;
    std::erase_if(companion_passes_,[&](const auto& entry) {
        if (entry.second->world!=world_key) return false;
        RevokeCompanionLocked(*entry.second);
        return true;
    });
    if (auto* session=LookupWorldLocked(world_key)) session->DropApprovals("revoked");
    std::erase_if(state.assignments,[&](const auto& entry) {
        if (entry.first.second!=world_key) return false;
        entry.second->Withdraw(nullptr);
        entry.second->Pause("世界已重新装载");
        return true;
    });
    std::erase_if(state.subscriptions,[&](const auto& pair) {return pair.first.second==world_key;});
    std::erase_if(state.owners,[&](const auto& pair) {return pair.second.world==world_key;});
    std::erase_if(state.tasks,[&](const auto& pair) {
        if (pair.first.second!=world_key) return false;
        pair.second->cancelled=true;
        return true;
    });
}

void PlayerRuntime::ClosePlayAgentsLocked(u64 connection) {
    if (!connection) {
        for (auto& entry:companion_passes_) RevokeCompanionLocked(*entry.second);
        companion_passes_.clear();
    }
    if (!play_controls_) return;
    auto& state=*play_controls_;
    std::erase_if(state.assignments,[&](const auto& entry) {
        if (connection && entry.second->connection!=connection) return false;
        entry.second->Withdraw(LookupWorldLocked(entry.first.second));
        entry.second->Pause("游玩连接已关闭");
        return true;
    });
    std::erase_if(state.subscriptions,[&](const auto& pair) {
        if (connection && pair.second.connection!=connection) return false;
        if (auto* session=LookupWorldLocked(pair.first.second)) {
            session->DropApproval({pair.first.first,false},"revoked");
            session->DropApproval({pair.first.first,true},"revoked");
            WakeDelegationsLocked(pair.first.second);
        }
        return true;
    });
    std::erase_if(state.owners,[&](const auto& pair) {
        return !connection || pair.second.connection==connection;
    });
    std::erase_if(state.tasks,[&](const auto& pair) {
        if (connection && pair.second->connection!=connection) return false;
        pair.second->cancelled=true;
        return true;
    });
    if (!connection) play_controls_.reset();
}

bool PlayerRuntime::PlayerControlledLocked(const RuntimeWorld& world,const CommonPrincipalRef& caller) const {
    if (!play_controls_) return false;
    const auto& owners=play_controls_->owners;
    const auto found=owners.find(caller.subject);
    if (found==owners.end() || found->second.world!=world.world_key) return false;
    if (IsBlueprint(world)) {
        const auto sub=play_controls_->subscriptions.find({caller.subject,world.world_key});
        if (sub==play_controls_->subscriptions.end() || !sub->second.player.agent_allowed ||
            !sub->second.player.Seated(world,caller,false))
            return false;
    }
    return PlayControls::LiveConnection(*this,world,caller,found->second.actor)==found->second.connection;
}

bool PlayerRuntime::CompanionActiveLocked(const CompanionPass& pass) {
    if (pass.revoked || pass.until<=CompanionPass::Clock::now()) return false;
    auto* world=LookupWorldLocked(pass.world);
    if (!world || !world->ActiveRuntime() || !CanAccessHostedWorld(pass.player,*world,"world:query") ||
        !CanAccessHostedWorld(pass.player,*world,"world:interact")) return false;
    if (IsBlueprint(*world)) {
        const auto channel=blueprint_agent::AssignedRole(*world,pass.player,true);
        return channel.Joined() && channel.agent_allowed && channel.id==pass.role && channel.actor==pass.actor &&
            channel.Seated(*world,pass.player,true);
    }
    const auto party=PartyFor(*world,pass.player.subject.substr(7));
    return party && pass.role.empty() && party->Identity(true).IsValid() &&
           party->Identity(false).IsValid() && party->Identity(false).value==pass.actor;
}

void PlayerRuntime::RevokeCompanionLocked(CompanionPass& pass) {
    pass.revoked=true;
    if (!play_controls_) return;
    auto* world=LookupWorldLocked(pass.world);
    const TaskKey key{pass.player.subject,pass.world};
    auto& controls=*play_controls_;
    if (world) {
        const auto vote=world->votes.find({pass.player.subject,true});
        if (vote!=world->votes.end() && vote->second.ticket.get()==&pass) {
            world->DropApproval(vote->first,"revoked");
            WakeDelegationsLocked(world->world_key);
        }
    }
    if (const auto found=controls.assignments.find(key);found!=controls.assignments.end() &&
        found->second->ticket.get()==&pass) {
        auto& job=*found->second;
        job.Withdraw(world);
        job.Pause("外部队友授权已结束");
        job.ticket.reset();
    }
    if (const auto found=controls.tasks.find(key);found!=controls.tasks.end() && found->second->ticket.get()==&pass)
        found->second->cancelled=true;
    delegation_wake_.notify_all();
}

ServiceResult PlayerRuntime::CompanionControl(const CommonPrincipalRef& principal,const Value& request) {
    if (principal.authority!=runtime_config_.authority || !principal.subject.starts_with("player:") ||
        principal.subject.size()<=7) return Fail(403,"请选择玩家身份","forbidden");
    const auto op=Text(request,"op"),key=Text(request,"world_key");
    const auto now=CompanionPass::Clock::now();
    std::lock_guard lock(worlds_mutex_);
    std::erase_if(companion_passes_,[&](const auto& entry) {
        auto& pass=*entry.second;
        if (pass.until>now && !pass.revoked && (pass.world!=key || pass.player!=principal || CompanionActiveLocked(pass))) return false;
        RevokeCompanionLocked(pass);
        return true;
    });
    const auto current=std::find_if(companion_passes_.begin(),companion_passes_.end(),[&](const auto& entry) {
        return entry.second->player==principal && entry.second->world==key;
    });
    if (op=="revoke_pass") {
        if (current==companion_passes_.end() || current->second->id!=Text(request,"pass_id"))
            return Fail(409,"授权已经变化，请刷新","pass_changed");
        RevokeCompanionLocked(*current->second);
        companion_passes_.erase(current);
        return Reply({{"revoked",Value(true)}});
    }
    const auto describe=[&](const CompanionPass& pass) {
        const auto left=std::chrono::ceil<std::chrono::seconds>(pass.until-now).count();
        return Value(Value::Object{{"id",Value(pass.id)},{"label",Value(pass.label)},
            {"world_key",Value(pass.world)},{"role_id",Value(pass.role)},{"actor_id",Value(std::to_string(pass.actor))},
            {"access",Value(pass.action?"act":"observe")},{"seconds",DecI64(left)}});
    };
    if (op=="current_pass")
        return Reply({{"pass",current==companion_passes_.end()?Value{}:describe(*current->second)}});
    if (op!="grant_pass" || key.empty()) return Fail(400,"请选择授权操作");
    if (current!=companion_passes_.end()) return Fail(409,"已有生效的外部队友授权，请先撤销","pass_exists");
    const auto credential=Text(request,"pass_key"),label=Text(request,"label"),access=Text(request,"access");
    u64 seconds{};
    if (credential.size()!=70 || !credential.starts_with("wlca1-") ||
        credential.find_first_not_of("0123456789abcdef",6)!=std::string::npos ||
        !sub_detail::ReadU64Json(request,"seconds",seconds) || !seconds || seconds>86400 ||
        label.find_first_not_of(" \t\r\n")==std::string::npos || !ValidUtf8(label,80) ||
        (access!="act" && access!="observe"))
        return Fail(400,"请提供队友名称、权限、有效期与本次授权密钥");
    auto* world=LookupWorldLocked(key);
    if (!world || !world->ActiveRuntime() || !CanAccessHostedWorld(principal,*world,"world:query") ||
        !CanAccessHostedWorld(principal,*world,"world:interact"))
        return Fail(403,"当前身份无法在这个世界游玩","forbidden");
    const auto digest=Sha256::HashPrefixedHex(credential);
    if (companion_passes_.contains(digest)) return Fail(409,"这份密钥已经生效","pass_exists");
    auto pass=std::make_shared<CompanionPass>();
    pass->id=Sha256::HashPrefixedHex(NewBindingId()+"/"+NewBindingId()).substr(7,24);
    pass->world=key;
    pass->player=principal;
    pass->label=label;
    pass->action=access=="act";
    pass->until=now+std::chrono::seconds(static_cast<std::int64_t>(seconds));
    if (IsBlueprint(*world)) {
        const auto channel=blueprint_agent::AssignedRole(*world,principal,true);
        pass->actor=channel.actor;
        pass->role=channel.id;
    } else if (const auto party=PartyFor(*world,principal.subject.substr(7))) {
        pass->actor=party->Identity(false).value;
    }
    if (!pass->actor || !CompanionActiveLocked(*pass)) return Fail(409,"请先选择或邀请可行动的队友","companion_required");
    if (Text(request,"actor_id")!=std::to_string(pass->actor) || Text(request,"role_id")!=pass->role)
        return Fail(409,"队友角色已变化，请重新选择","role_changed");
    companion_passes_.emplace(digest,pass);
    delegation_wake_.notify_all();
    return Reply({{"pass",describe(*pass)}});
}

void PlayerRuntime::WakeDelegationsLocked(std::string_view world) {
    if (!play_controls_) return;
    bool ready=false;
    for (auto& [key,job]:play_controls_->assignments) {
        if (key.second!=world || !job->Active() || (!job->on_change && job->intent.empty())) continue;
        ++job->observation;
        if (!job->await_change) continue;
        job->await_change=false;
        ready=true;
    }
    if (ready) delegation_wake_.notify_one();
}

void PlayerRuntime::RunDelegations() {
    using Job=PlayControls::Delegation;
    using Clock=Job::Clock;
    std::unique_lock lock(worlds_mutex_);
    while (tick_running_.load()) {
        auto next=Clock::time_point::max();
        std::shared_ptr<Job> current;
        TaskKey key;
        if (play_controls_) for (const auto& [id,assignment]:play_controls_->assignments) {
            if (!assignment->Active() || assignment->await_change || assignment->next>=next) continue;
            if (!assignment->intent.empty()) {
                auto* live=LookupWorldLocked(id.second);
                if (live && live->ActiveRuntime()) {
                    const auto vote=live->votes.find({id.first,!assignment->takeover});
                    if (vote!=live->votes.end() && vote->second.assignment==assignment->id) {
                        if (vote->second.revision==live->ActiveRuntime()->GetRevision()) {
                            assignment->await_change=true;
                            continue;
                        }
                        live->DropApproval(vote->first,"expired");
                        if (!assignment->Active()) continue;
                    }
                }
                assignment->intent.clear();
            }
            next=assignment->next;
            key=id;
            current=assignment;
        }
        auto expires=Clock::time_point::max();
        std::erase_if(companion_passes_,[&](const auto& entry) {
            auto& pass=*entry.second;
            if (pass.revoked || pass.until<=Clock::now()) {
                RevokeCompanionLocked(pass);
                return true;
            }
            expires=(std::min)(expires,pass.until);
            return false;
        });
        if (current && !current->Active()) continue;
        next=(std::min)(next,expires);
        if (!current) {
            if (next==Clock::time_point::max()) delegation_wake_.wait(lock);
            else delegation_wake_.wait_until(lock,next);
            continue;
        }
        if (Clock::now()<next) {
            delegation_wake_.wait_until(lock,next);
            continue;
        }
        const bool duties=!current->directive.empty();
        if ((!duties && current->index>=current->goals.size()) || current->turns>=current->limit) {
            current->phase=!duties && current->index>=current->goals.size() ? "completed" : "exhausted";
            continue;
        }
        const auto observing=current->observation;
        const auto previous_goal=current->index;
        current->phase="running";
        ++current->turns;
        const auto* source_world=LookupWorldLocked(key.second);
        if (!source_world || !source_world->ActiveRuntime()) {
            current->phase="blocked";
            current->last="世界当前未装载";
            continue;
        }
        current->turn_revision=source_world->ActiveRuntime()->GetRevision();
        current->turn_key=(current->ticket?current->ticket->Prefix():std::string{})+"turn-"+Sha256::HashPrefixedHex(current->digest+"/"+std::to_string(current->turns));
        Value goal;
        if (!duties) goal=current->goals[current->index];
        if (const auto* world=LookupWorldLocked(key.second);!duties && world && IsBlueprint(*world)) {
            u64 max_cost=32000000;
            if (Member(goal,"max_cost") && !sub_detail::ReadU64Json(goal,"max_cost",max_cost)) {
                current->phase="blocked";
                current->last="行动成本上限无效";
                continue;
            }
            if (auto* fields=std::get_if<Value::Object>(&goal.data))
                Set(*fields,"max_cost",DecU64(max_cost-(std::min)(max_cost,current->goal_cost)));
        }
        Value::Object command{{"op",Value("act")},{"world_key",Value(key.second)},
            {"mode",Value(current->takeover ? "takeover" : "companion")},{"max_actions",DecU64(1)}};
        command.emplace_back("request_id",Value(current->turn_key));
        if (duties) command.emplace_back("directive",Value(current->directive));
        else {
            command.emplace_back("goal",std::move(goal));
            command.emplace_back("strategy",Value("goal"));
        }
        if (!current->role.empty()) command.emplace_back("role_id",Value(current->role));
        if (current->takeover) command.emplace_back("lease_id",Value(current->lease));
        const auto principal=current->principal;
        const auto cancellation=current->signal;
        const auto ticket=current->ticket;
        current->in_flight=true;
        lock.unlock();
        ServiceResult outcome;
        try {outcome=PlayAgent(principal,Value(std::move(command)),cancellation,ticket,current);}
        catch (const std::exception& problem) {outcome=Fail(500,problem.what(),"execution_failed");}
        catch (...) {outcome=Fail(500,"本轮委托执行中断","execution_failed");}
        lock.lock();
        current->in_flight=false;
        u64 steps{};
        (void)sub_detail::ReadU64Json(outcome.body,"steps",steps);
        if (outcome.status==200) current->Account(outcome.body);
        const bool approval_finished=outcome.status==200 && Text(outcome.body,"reason")=="awaiting_votes" &&
            current->intent.empty() && Text(current->approval,"intent_id")==Text(outcome.body,"intent_id");
        if (!approval_finished) current->last_revision=Text(outcome.body,"revision");
        if (current->signal->load()) {
            current->Withdraw(LookupWorldLocked(key.second));
            if (current->phase!="cancelled" && current->phase!="paused") current->Stop("委托终止");
            continue;
        }
        if (approval_finished) continue;
        current->last=outcome.status==200 ? Text(outcome.body,"summary") : outcome.error;
        current->last_reason=outcome.status==200 ? Text(outcome.body,"reason") : outcome.code;
        if (current->last_reason=="awaiting_votes") current->intent=Text(outcome.body,"intent_id");
        else if (steps) current->intent.clear();
        if (!duties && current->index==current->goals.size()) current->phase="completed";
        else if (outcome.status!=200 && outcome.code!="revision_conflict" && outcome.code!="task_pending" && outcome.code!="waiting_turn")
            current->phase="blocked";
        else if (current->last_reason=="awaiting_votes" && !current->intent.empty()) {
            current->phase="waiting";
            current->await_change=true;
            current->next=Clock::now()+current->interval;
        }
        else if (current->turns>=current->limit) current->phase="exhausted";
        else {
            const bool progressed=steps || previous_goal!=current->index;
            current->phase=progressed ? "scheduled" : "waiting";
            current->await_change=!progressed && current->on_change && current->observation==observing &&
                (outcome.status==200 || outcome.code=="waiting_turn");
            current->next=Clock::now()+current->interval;
        }
        if (!current->Active() || current->last_reason=="waiting_for_condition" || current->last_reason=="already_met")
            current->Withdraw(LookupWorldLocked(key.second));
    }
}

ServiceResult PlayerRuntime::PlayAgent(const CommonPrincipalRef& principal,const Value& request,
                                       std::shared_ptr<std::atomic_bool> cancellation,std::shared_ptr<CompanionPass> pass,
                                       std::shared_ptr<PlayDelegation> scheduled,std::string* binary) {
    if (cancellation && cancellation->load()) return Fail(409,"任务已取消","cancelled");
    if (principal.authority!=runtime_config_.authority || !principal.subject.starts_with("player:") || principal.subject.size()==7)
        return Fail(403,"请使用玩家身份","forbidden");
    const auto op=Text(request,"op"), key=Text(request,"world_key"), mode=Text(request,"mode");
    const auto lease=Text(request,"lease_id"), request_id=Text(request,"request_id");
    const auto directive=Text(request,"directive");
    if (Member(request,"directive") && (directive.empty() || (op!="act" && op!="plan" && op!="delegate") ||
        Member(request,"goals") || Member(request,"goal") || Member(request,"strategy") ||
        Member(request,"actions") || Member(request,"action_name") || Member(request,"target_name") || Member(request,"sign_intent") || Member(request,"rule_id") ||
        Member(request,"parameters") || Member(request,"target") || Member(request,"cancel_action") ||
        Member(request,"withdraw_intent") || Member(request,"max_replans")))
        return Fail(400,"角色职责请单独指定，按当前角色的优先顺序处理");
    if (key.empty() || (!mode.empty() && mode!="companion" && mode!="takeover"))
        return Fail(400,"请选择游玩中的世界和有效的协作方式");
    if ((Member(request,"request_id") || op=="receipt") && (request_id.empty() || !ValidUtf8(request_id,120)))
        return Fail(400,"请填写 1 至 120 个字符的请求编号");
    const auto owner=principal.subject.substr(7);
    // Player registration reserves this prefix. This keeps companion identity
    // stable across cold loads without creating a separate login credential.
    if ((op=="prepare")!=(Member(request,"interaction")!=nullptr))
        return Fail(400,"视图交互需要通过 prepare 指定 interaction");
    const auto partner="[AI]"+owner;
    const bool takeover=mode=="takeover";
    std::unique_lock lock(worlds_mutex_);
    const auto authorized_pass=[&] {
        return !pass || (pass->world==key && pass->player==principal && !takeover && lease.empty() &&
            mode=="companion" && CompanionActiveLocked(*pass));
    };
    if (!authorized_pass()) return Fail(403,"队友授权已失效","pass_ended");
    if (op=="sample" || op=="recall" || op=="route") {
        const auto* world=LookupWorldLocked(key);
        const auto* query=Member(request,"query");
        if (!world || !world->ActiveRuntime() || !CanAccessHostedWorld(principal,*world,"world:query"))
            return Fail(403,"当前身份无权读取此世界","forbidden");
        const auto* seat=blueprint_play::ObserverRole(*world,principal,mode=="companion");
        const auto assigned=seat?seat->id:std::string{};
        const auto permitted=[&]() {
            if (!authorized_pass()) return false;
            return mode!="takeover" || (!lease.empty() && play_controls_ &&
                lease==play_controls_->ActiveLease(TaskKey{principal.subject,key}));
        };
        if (!permitted()) return Fail(403,"当前角色未授予接管权","forbidden");
        if (op=="sample" && !binary && query && computation::IsWorkControl(*query)) {
            lock.unlock();
            Value reply;
            std::string issue;
            if (!computation::ControlWork(*query,principal.subject,"play/"+std::string(key),reply,issue))
                return Fail(400,issue,"invalid_workload");
            return {200,std::move(reply),{},{}};
        }
        if (Member(request,"role_id") && (!seat || assigned!=Text(request,"role_id")))
            return Fail(409,"当前参与角色已变化","role_changed");
        if (Member(request,"expected_revision") &&
            Text(request,"expected_revision")!=std::to_string(world->ActiveRuntime()->GetRevision()))
            return Fail(409,"世界修订已更改","revision_conflict");
        if (op=="route") {
            if (!seat || (seat->vision && seat->vision->links=="none"))
                return Fail(403,"当前席位没有关系视野","forbidden");
            relational::Request path;
            relational::Route answer;
            relational::Network network;
            std::string error;
            if (!query || !path.Read(*query,error))
                return Fail(400,error.empty()?"请指定关系路径":error,"invalid_path");
            const auto state=world->ActiveRuntime()->Snapshot();
            const blueprint_play::Perception sight(*world,state,seat);
            if (!network.Build(*world,state,&sight,cancellation.get(),error)) return Fail(409,error,"cancelled");
            const auto design=world->gameplay;
            lock.unlock();
            if (!network.Find(path,answer,error,cancellation.get()))
                return cancellation && cancellation->load()?Fail(409,error,"cancelled"):Fail(400,error,"invalid_path");
            lock.lock();
            world=LookupWorldLocked(key);
            if (!world || !world->ActiveRuntime() || world->gameplay!=design || !permitted() ||
                !CanAccessHostedWorld(principal,*world,"world:query") ||
                blueprint_play::ObserverRole(*world,principal,mode=="companion")!=seat)
                return Fail(403,"当前读取权限已变化","forbidden");
            if (world->ActiveRuntime()->GetRevision()!=state.revision)
                return Fail(409,"世界已变化，请重新查询路径","revision_conflict");
            return {200,Value(Value::Object{{"ok",Value(true)},{"revision",Value(std::to_string(state.revision))},
                {"role_id",Value(assigned)},{"route",answer.Describe(path)}}),{},{}};
        }
        if (op=="recall") {
            if (!seat) return Fail(403,"请选择已参与的角色","forbidden");
            return blueprint_play::Retrieve(*world,*seat,query?*query:Value(Value::Object{}));
        }
        const auto program=world->LayerProgram();
        const auto timeline=world->Timeline();
        if (!query || !program) return Fail(400,"请指定可读取的连续场和采样范围","invalid_layer");
        const auto state=world->ActiveRuntime()->Snapshot();
        const auto visible=blueprint_play::Perception(*world,state,seat).Layers(*world);
        lock.unlock();
        Value result;
        std::string error;
        if (!computation::ScheduledLayer(*program,state,*query,&visible,result,error,cancellation.get(),
                timeline.get(),binary,principal.subject,"play/"+std::string(key))) {
            if (error=="workload_expired") return Fail(409,"读取会话已结束","workload_expired");
            return cancellation && cancellation->load() ? Fail(409,"采样已取消","cancelled") : Fail(400,error,"invalid_layer");
        }
        lock.lock();
        world=LookupWorldLocked(key);
        if (!world || !world->ActiveRuntime() || !permitted() || !CanAccessHostedWorld(principal,*world,"world:query") ||
            world->LayerProgram()!=program) return Fail(403,"当前读取权限已变化","forbidden");
        seat=blueprint_play::ObserverRole(*world,principal,mode=="companion");
        if ((seat?seat->id:std::string{})!=assigned) return Fail(409,"当前参与角色已变化","role_changed");
        if (world->ActiveRuntime()->GetRevision()!=state.revision) {
            if (binary || Member(*query,"pages") || Member(*query,"workload")) return Fail(409,"世界已更新，请按新修订读取","revision_conflict");
            const auto current=world->ActiveRuntime()->Snapshot();
            const auto access=blueprint_play::Perception(*world,current,seat).Layers(*world);
            const auto layers=computation::Layers(*program,&access);
            const auto& list=std::get<Value::Array>(layers.data);
            if (std::none_of(list.begin(),list.end(),[&](const auto& row){return Text(row,"id")==Text(*query,"layer");}))
                return Fail(403,"图层已离开角色视野","forbidden");
        }
        return {200,std::move(result),{},{}};
    }
    if (!play_controls_) play_controls_=std::make_shared<PlayControls>();
    // A multi-step action yields the lock between moves. Keep the original
    // table alive until the sequence returns, even across a world reload.
    const auto binding=play_controls_;
    auto& controls=*binding;
    const TaskKey task_key{principal.subject,key};
    const auto active_lease=[&]() { return controls.ActiveLease(task_key); };
    if (const auto* instance=LookupWorldLocked(key)) {
        const auto& jobs=instance->player_history.assignments;
        if (const auto saved=jobs.find(principal.subject);saved!=jobs.end())
            controls.assignments.insert_or_assign(task_key,saved->second);
    }
    if (op=="cancel") {
        if (request_id.empty()) return Fail(400,"请指定要取消的任务");
        const auto found=controls.assignments.find(task_key);
        bool stopped=Cancel(controls.tasks,task_key,request_id);
        if (found!=controls.assignments.end() && found->second->id==request_id && (found->second->Active() || found->second->Resumable())) {
            found->second->Withdraw(LookupWorldLocked(key));
            found->second->Stop("玩家已停止委托");
            stopped=true;
            delegation_wake_.notify_all();
        }
        return Reply({{"world_key",Value(key)},{"cancelled",Value(stopped)}});
    }
    if (op=="release") {
        const auto existing=controls.owners.find(principal.subject);
        if (lease.empty() || existing==controls.owners.end() || existing->second.id!=lease || existing->second.world!=key)
            return Fail(409,"本次接管已结束或不属于这个角色","stale_lease");
        controls.Revoke(*this,principal.subject);
        return Reply({{"world_key",Value(key)},{"takeover",Value(false)},{"lease_id",Value("")},
                      {"summary",Value("控制已收回")}});
    }
    if (!tick_running_.load() || persistence_failed_.load())
        return Fail(503,"当前世界暂时不能执行游玩任务","world_unavailable");

    RuntimeWorld* session{};
    const auto* initial=LookupWorldLocked(key);
    if (!initial) return Fail(404,"找不到这个游玩世界","not_found");
    const bool blueprint=IsBlueprint(*initial);
    if (Member(request,"query") && op!="status" && (!blueprint || (op!="act" && op!="plan")))
        return Fail(400,"空间观察请使用 status，角色观察可用于状态、规划或行动");
    if (!blueprint && (!directive.empty() || Member(request,"action_name") || Member(request,"target_name") || Member(request,"sign_intent") || Member(request,"withdraw_intent") || Member(request,"cancel_action") ||
                       Member(request,"rule_id") || Member(request,"target") || Member(request,"parameters") ||
                       Member(request,"role_id") || op=="leave"))
        return Fail(400,"这项操作只适用于作品角色");
    if (op!="act" && (Member(request,"actions") || Member(request,"action_name") || Member(request,"target_name") || Member(request,"sign_intent") || Member(request,"withdraw_intent") || Member(request,"cancel_action") || Member(request,"strategy") ||
                      Member(request,"rule_id") ||
                      Member(request,"target") || Member(request,"parameters")))
        return Fail(400,"请通过行动指令提交任务");
    if (op!="delegate" && (Member(request,"goals") || Member(request,"interval_ms") || Member(request,"turn_limit") || Member(request,"wake_on")))
        return Fail(400,"持续目标需要使用 delegate");
    if (Member(request,"goal") && op!="act" && op!="plan") return Fail(400,"请通过 plan 或 act 提交目标");
    if ((op=="act" || op=="plan" || op=="delegate") && !takeover && !lease.empty())
        return Fail(400,"接管本人需要明确选择接管模式");
    Value view;
    const auto* adapter=initial->play;
    auto party=!blueprint && adapter && adapter->agent?adapter->agent():nullptr;
    u64 connection{};
    const auto observe=[&]() -> ServiceResult {
        if (!authorized_pass()) return Fail(403,"队友授权已失效","pass_ended");
        session=LookupWorldLocked(key);
        if (!session) return Fail(404,"找不到这个游玩世界","not_found");
        if (!CanAccessHostedWorld(principal,*session,"world:query") ||
            !CanAccessHostedWorld(principal,*session,"world:interact"))
            return Fail(403,"没有该实例的玩家权限","forbidden");
        if (blueprint!=IsBlueprint(*session)) return Fail(409,"世界类型已变化，请重新进入","session_changed");
        if (scheduled) {
            const auto saved=session->player_history.assignments.find(principal.subject);
            if (saved==session->player_history.assignments.end() || saved->second!=scheduled || !scheduled->Active() ||
                scheduled->turn_key!=request_id || scheduled->signal!=cancellation || scheduled->principal!=principal)
                return Fail(409,"本轮原委托已结束或被替换","assignment_changed");
            if (scheduled->directive.empty() && !scheduled->MatchesGoal(*session,scheduled->index))
                return Fail(409,"委托指定的行动已经改变，请使用当前角色重新选择","action_changed");
        }
        if (blueprint) {
            const bool player_view=op=="takeover" || (takeover && !lease.empty() && lease==active_lease());
            Value::Object selector{{"op",Value("status")},{"world_key",Value(key)}};
            if (op=="status" || op=="plan" || op=="act") {
                if (const auto* query=Member(request,"query")) selector.emplace_back("query",*query);
            }
            auto observed=BlueprintPlayLocked(*session,principal,Value(std::move(selector)),!player_view,false);
            if (observed.status!=200) return observed;
            view=std::move(observed.body);
        } else {
            if (!party || adapter!=session->play || !session->ActiveRuntime())
                return Fail(400,"作品未提供该玩家操作","unsupported_world");
            party->Observe(*session,owner,partner);
            if (!party->Identity(true).IsValid()) return Fail(403,"请先以玩家身份进入这个世界","not_joined");
            controls.Observe(*this,*session,principal,party->Identity(true).value);
        }
        const auto sub=controls.subscriptions.find(task_key);
        connection=sub==controls.subscriptions.end() ? 0 : sub->second.connection;
        return {200,{},{},{}};
    };
    if (auto checked=observe(); checked.status!=200) return checked;
    const auto role=blueprint ? blueprint_agent::AssignedRole(*session,principal,!takeover)
                              : blueprint_agent::Role{};
    const auto revision=blueprint ? Text(view,"revision") : std::to_string(session->ActiveRuntime()->GetRevision());
    // A client-supplied role on an action is an optimistic check only. The
    // actor and all permissions always come from the seat owned by the caller.
    if (blueprint && op!="join" && Member(request,"role_id") && Text(request,"role_id")!=role.id)
        return Fail(409,"你的席位已变化，请重新选择行动","role_changed");
    const bool tracked=op=="act" && !request_id.empty();
    const auto acting=blueprint ? role.id+"/"+std::to_string(role.actor) :
        std::to_string(party->Identity(takeover).value);
    const auto assignment=(takeover ? "takeover/" : "companion/")+acting;
    std::string digest;
    if (tracked && CanonicalJsonSha256Hex(request,digest)!=JsonError::NONE) return Fail(400,"无法识别请求内容");
    bool replaying=false;
    const auto remember=[&](const std::string& summary,const Value::Object& fields) {
        if (!tracked || replaying || play_controls_!=binding) return;
        Value::Object selected;
        for (const auto& [field,value]:fields)
            if (PlayerHistory::OutcomeField(field))
                selected.emplace_back(field,value);
        if (scheduled) {
            selected.emplace_back("assignment_id",Value(scheduled->id));
            selected.emplace_back("turn",DecU64(scheduled->turns));
            if (scheduled->directive.empty()) selected.emplace_back("goal_index",DecU64(scheduled->index+1));
        }
        const auto stamp=blueprint ? Text(view,"revision") : session ? std::to_string(session->ActiveRuntime()->GetRevision()) : "";
        if (session && session==LookupWorldLocked(key)) session->player_history.Record(task_key.first,{request_id,digest,assignment,stamp,summary,std::move(selected)});
    };
    const auto progress=[&](const Value::Array& performed) {
        if (!tracked) return;
        remember("已有 "+std::to_string(performed.size())+" 步行动生效",{{"complete",Value(false)},
            {"steps",DecU64(performed.size())},{"actions",Value(performed)},{"reason",Value("interrupted")}});
    };
    const auto result=[&](std::string summary, Value::Object extra={}) {
        remember(summary,extra);
        if (tracked || op=="receipt") Set(extra,"request_id",Value(request_id));
        if (blueprint) {
            auto& fields=std::get<Value::Object>(view.data);
            for (auto& [name,value] : extra) Set(fields,name,std::move(value));
            if (!summary.empty()) Set(fields,"summary",Value(std::move(summary)));
            controls.Append(fields,task_key);
            if (op=="act" || op=="plan") std::erase_if(fields,[](const auto& entry){return entry.first=="running";});
            return ServiceResult{200,std::move(view),{},{}};
        }
        extra.emplace_back("world_key",Value(key));
        controls.Append(extra,task_key);
        if (op=="act" || op=="plan") std::erase_if(extra,[](const auto& entry){return entry.first=="running";});
        const bool own=takeover && !lease.empty() && active_lease()==lease;
        party->Describe(session,own,extra);
        if (session) extra.emplace_back("revision",Value(std::to_string(session->ActiveRuntime()->GetRevision())));
        extra.emplace_back("summary",Value(std::move(summary)));
        return Reply(std::move(extra));
    };
    if (op=="receipts") {
        if (takeover && (lease.empty() || active_lease()!=lease)) return Fail(409,"请先确认接管","stale_lease");
        if (blueprint && (!role.agent_allowed || !role.Seated(*session,principal,!takeover) || !role.Matches(view,!takeover)))
            return Fail(403,"当前角色不允许读取行动记录","role_denied");
        Value::Array receipts;
        const auto history=session->player_history.outcomes.find(task_key.first);
        if (history!=session->player_history.outcomes.end()) {
            for (auto row=history->second.rbegin();row!=history->second.rend();++row) {
                if (row->subject!=assignment || (pass && !row->id.starts_with(pass->Prefix()))) continue;
                Value::Object record{{"request_id",Value(row->id)},{"revision",Value(row->revision)},{"summary",Value(row->summary)}};
                for (const auto& [field,value]:row->data)
                    if (field=="assignment_id" || field=="turn" || field=="goal_index") record.emplace_back(field,value);
                receipts.emplace_back(std::move(record));
            }
        }
        return result("",{{"receipts",Value(std::move(receipts))}});
    }
    if (tracked || op=="receipt") {
        if (takeover && (lease.empty() || active_lease()!=lease))
            return Fail(409,"请先确认接管当前角色","stale_lease");
        if (const auto it=controls.tasks.find(task_key);it!=controls.tasks.end() && it->second->request==request_id)
            return Fail(409,"同一任务仍在执行，请读取当前状态","task_pending");
        if (const auto existing=controls.assignments.find(task_key);existing!=controls.assignments.end() &&
            existing->second->id==request_id) return Fail(409,"该编号属于持续委托，请通过 assignment 读取","request_conflict");
        const auto* saved=session->player_history.Find(task_key.first,request_id);
        if (saved) {
            if (saved->subject!=assignment || (blueprint && (!role.agent_allowed ||
                !role.Seated(*session,principal,!takeover) || !role.Matches(view,!takeover))))
                return Fail(409,"原行动的角色已变化","role_changed");
            if (tracked && saved->digest!=digest) return Fail(409,"该请求编号已用于其他行动","request_conflict");
            auto fields=saved->data;
            fields.emplace_back("replayed",Value(true));
            fields.emplace_back("action_revision",Value(saved->revision));
            replaying=true;
            return result(saved->summary,std::move(fields));
        }
        if (op=="receipt") return Fail(404,"最近的行动记录中没有这份回执","receipt_not_found");
    }
    const auto assigned=controls.assignments.find(task_key);
    if (op=="assignment" || op=="pause" || op=="resume") {
        if (request_id.empty() || assigned==controls.assignments.end() || assigned->second->id!=request_id)
            return Fail(404,"当前角色没有这项委托","assignment_not_found");
        auto& job=*assigned->second;
        if (job.identity!=assignment || job.takeover!=takeover)
            return Fail(409,"原委托的控制方式或角色已经变化","role_changed");
        if (takeover && (lease.empty() || active_lease()!=lease))
            return Fail(409,"请先单独确认接管当前角色","stale_lease");
        if (blueprint && (!role.Joined() || !role.agent_allowed || !role.Seated(*session,principal,!takeover) ||
            !role.Matches(view,!takeover))) return Fail(403,"当前角色不允许执行这项委托","role_denied");
        if (!blueprint && !party->Identity(takeover).IsValid())
            return Fail(409,"请先邀请队友","companion_required");
        if (op=="assignment") return result(job.last,job.Details(*session));
        if (op=="pause") {
            if (job.phase=="paused") return result(job.last,{{"replayed",Value(true)}});
            if (!job.Active()) return Fail(409,"当前委托没有运行","not_running");
            job.Withdraw(session);
            job.Pause("委托已暂停");
            delegation_wake_.notify_all();
            return result(job.last);
        }
        if (job.Active()) return result("委托正在执行",{{"replayed",Value(true)}});
        if (!job.Resumable() || controls.tasks.contains(task_key))
            return Fail(409,"委托正在结束、已耗尽轮数或不可继续","not_resumable");
        u64 expected{};
        if (!sub_detail::ReadU64Json(request,"expected_turn",expected) || expected!=job.turns ||
            (Member(request,"expected_revision") && Text(request,"expected_revision")!=revision))
            return Fail(409,"委托轮数或世界修订已经改变","revision_conflict");
        for (auto n=job.index;n<job.goals.size();++n)
            if (!job.MatchesGoal(*session,n))
                return Fail(409,"第 "+std::to_string(n+1)+" 项目标所指的行动已经改变，请重新委托","action_changed");
        if (!job.directive.empty()) {
            const auto* definition=session->gameplay?session->gameplay->Find(role.id):nullptr;
            if (!definition || definition->directives.empty() ||
                (job.directive!="*" && std::none_of(definition->directives.begin(),definition->directives.end(),
                    [&](const auto& item){return item.id==job.directive;})))
                return Fail(409,"原角色的职责已经改变","directive_unavailable");
        } else if (blueprint) {
            for (auto n=job.index;n<job.goals.size();++n) {
                const auto read=blueprint_play::PrepareSearch(*session,role.id,job.goals[n],Value(Value::Array{}),true);
                if (!read) return Fail(403,"未完成的目标已超出当前角色的视野","role_denied");
                std::atomic_bool stopped{};
                const auto checked=read(cancellation?*cancellation:stopped);
                if (checked.status!=200) return checked;
            }
        } else {
            for (auto n=job.index;n<job.goals.size();++n) {
                std::string issue;
                if (!party->Accepts(*session,takeover,job.goals[n],issue))
                    return Fail(409,issue.empty()?"当前作品无法执行原委托":issue,"invalid_target");
            }
        }
        if (cancellation && cancellation->load()) return Fail(409,"已取消接续","cancelled");
        job.ticket=pass;
        job.principal=principal;
        job.signal=std::make_shared<std::atomic_bool>(false);
        job.connection=connection;
        job.lease=lease;
        job.intent.clear();
        job.last="委托已继续";
        job.last_reason.clear();
        job.phase="scheduled";
        job.await_change=false;
        job.next=PlayControls::Delegation::Clock::now();
        delegation_wake_.notify_one();
        return result(job.last);
    }
    if (assigned!=controls.assignments.end() && assigned->second->Active()) {
        const auto& job=assigned->second;
        if (op=="act" && cancellation!=job->signal)
            return Fail(409,"已有持续委托，停止后再提交其他行动","task_pending");
        if (op=="act" && (job->identity!=assignment || (job->connection && job->connection!=connection) ||
            (job->takeover && active_lease()!=job->lease)))
            return Fail(409,"委托角色或控制权发生变化","role_changed");
        if ((op=="join" || op=="leave" || op=="takeover") && !job->takeover)
            return Fail(409,"请先停止队友的持续委托","task_pending");
    }
    if (op=="delegate") {
        if (request_id.empty()) return Fail(400,"请为委托指定 request_id");
        std::string signature;
        if (CanonicalJsonSha256Hex(request,signature)!=JsonError::NONE) return Fail(400,"无法读取委托内容");
        if (takeover && (lease.empty() || active_lease()!=lease)) return Fail(409,"请先单独授权接管","stale_lease");
        if (assigned!=controls.assignments.end() && assigned->second->id==request_id) {
            if (signature!=assigned->second->digest || assignment!=assigned->second->identity)
                return Fail(409,"委托编号对应的目标或角色不同","request_conflict");
            return result("已读取原委托",{{"replayed",Value(true)}});
        }
        if (controls.tasks.contains(task_key) || (assigned!=controls.assignments.end() && (assigned->second->Active() || assigned->second->in_flight)))
            return Fail(409,"已有委托在执行","task_pending");
        if (assigned!=controls.assignments.end() && assigned->second->Resumable())
            return Fail(409,"请先结束或继续已暂停的委托","assignment_paused");
        if (session->player_history.Find(task_key.first,request_id)) return Fail(409,"这个编号已用于行动","request_conflict");
        if (Member(request,"expected_revision") && Text(request,"expected_revision")!=revision)
            return Fail(409,"世界已经变化，请刷新状态","revision_conflict");
        if (blueprint && (!role.Joined() || !role.agent_allowed || !role.Seated(*session,principal,!takeover) ||
            !role.Matches(view,!takeover))) return Fail(403,"请选择允许 Agent 操作的角色","role_denied");
        if (!blueprint && !party->Identity(takeover).IsValid())
            return Fail(409,"请先邀请队友","companion_required");
        const auto* list=Member(request,"goals");
        const auto* goals=list ? std::get_if<Value::Array>(&list->data) : nullptr;
        u64 interval=1000,limit=64;
        if ((!directive.empty() && !Enabled(view,"has_directives")) ||
            (directive.empty() && (!goals || goals->empty() || goals->size()>16)) ||
            Member(request,"max_actions") || Member(request,"max_replans") ||
            (Member(request,"turn_limit") && (!sub_detail::ReadU64Json(request,"turn_limit",limit) || !limit || limit>1024)) ||
            (Member(request,"interval_ms") && (!sub_detail::ReadU64Json(request,"interval_ms",interval) ||
                interval<100 || interval>3600000))) return Fail(400,"请选择 1 至 16 项目标、尝试间隔和总轮数");
        const auto pending=std::make_shared<PlayControls::Delegation>();
        const auto wake=Member(request,"wake_on")?Text(request,"wake_on"):std::string("change");
        if (wake!="change" && wake!="interval") return Fail(400,"等待方式请选择世界变化或固定间隔");
        pending->on_change=wake=="change";
        if (!directive.empty() && directive!="*") {
            const auto* raw=Member(view,"directives");
            const auto* available=raw?std::get_if<Value::Array>(&raw->data):nullptr;
            if (!available || std::none_of(available->begin(),available->end(),[&](const auto& item) {
                return Text(item,"id")==directive;
            })) return Fail(409,"当前视野中没有这项职责","directive_unavailable");
        }
        if (goals) for (const auto& goal:*goals) {
            if (blueprint) {
                auto inspect=blueprint_play::PrepareSearch(*session,role.id,goal,Value(Value::Array{}),true);
                if (!inspect) return Fail(403,"这个角色无法读取目标","role_denied");
                auto observation=inspect(*pending->signal);
                if (observation.status!=200) return observation;
            } else {
                std::string issue;
                if (!party->Accepts(*session,takeover,goal,issue))
                    return Fail(400,issue.empty()?"作品不支持这项委托条件":issue);
            }
        }
        pending->ticket=pass;
        pending->principal=principal;
        pending->id=request_id;
        pending->digest=std::move(signature);
        pending->role=role.id;
        pending->identity=assignment;
        pending->lease=lease;
        pending->directive=directive;
        if (goals) {
            pending->goals=*goals;
            for (const auto& target:*goals) if (!PlayDelegation::Names(*session,target,pending->action_names.emplace_back()))
                return Fail(409,"无法固定委托中指定的行动","action_changed");
        }
        pending->connection=connection;
        pending->interval=std::chrono::milliseconds(static_cast<std::int64_t>(interval));
        pending->limit=limit;
        pending->takeover=takeover;
        pending->next=PlayControls::Delegation::Clock::now();
        if (cancellation && cancellation->load()) return Fail(409,"委托已取消","cancelled");
        session->player_history.assignments.insert_or_assign(task_key.first,pending);
        controls.assignments.insert_or_assign(task_key,pending);
        delegation_wake_.notify_one();
        return result("已接受持续委托");
    }
    if (Member(request,"expected_revision") && Text(request,"expected_revision")!=revision)
        return Fail(409,"游戏已变化，请刷新后再行动","revision_conflict");
    if (op=="prepare") {
        if (!blueprint) return Fail(400,"请选择使用作品角色的世界");
        if (takeover && (lease.empty() || lease!=active_lease())) return Fail(409,"请先确认接管","stale_lease");
        if (!role.agent_allowed || !role.Seated(*session,principal,!takeover) || !role.Matches(view,!takeover))
            return Fail(403,"请从当前角色可见的视图选择交互","role_denied");
        Value::Object selection{{"op",Value("prepare")},{"world_key",Value(key)},{"role_id",Value(role.id)},
            {"expected_revision",Value(revision)},{"interaction",*Member(request,"interaction")}};
        return BlueprintPlayLocked(*session,principal,Value(std::move(selection)),!takeover,takeover);
    }
    if (op=="status") {
        if (!blueprint && Member(request,"query")) {
            const bool own=takeover && !lease.empty() && active_lease()==lease;
            if (takeover && !own) return Fail(409,"请先确认接管当前角色","stale_lease");
            return party->Query(*session,*Member(request,"query"),own,cancellation,result);
        }
        return result("");
    }

    if (op=="takeover") {
        if (!takeover || !Enabled(request,"confirm"))
            return Fail(400,"请在游玩界面确认交接角色","confirmation_required");
        if (!connection || Text(request,"connection_id")!=controls.subscriptions.at(task_key).id)
            return Fail(409,"游玩连接已变化，请重新确认","stale_connection");
        if (blueprint) {
            if (!role.Joined()) return Fail(409,"请先以玩家身份选择角色","not_joined");
            if (!role.Seated(*session,principal,false) || !role.Matches(view,false))
                return Fail(409,"玩家角色已变化，请重新确认","role_changed");
            if (!role.agent_allowed) return Fail(403,"此角色不允许交给 Agent 操控","forbidden");
        }
        controls.Revoke(*this,principal.subject);
        const auto id=NewBindingId();
        controls.owners[principal.subject]={key,blueprint ? 0 : party->Identity(true).value,connection,id};
        // Discard only already queued manual inputs for this exact connection.
        if (!blueprint)
            if (auto* motion=session->kinematics.Get()) motion->ClearInput(party->Identity(true).value);
        {
            std::lock_guard clients(ws_clients_mutex_);
            std::erase_if(pending_ws_commands_,[&](const auto& cmd) {
                return cmd.conn_id==connection && cmd.type!=external::WorldStreamFrameType::CLIENT_DELIVERY_ACK;
            });
        }
        return result("已接管你的角色，随时可以收回控制");
    }
    const auto send=[&](const Value& command,const std::string& name) {
        const auto answer=SubmitPlayerActionLocked(*session,principal,command,name);
        if (answer.status_code!=200) {
            Value detail;
            (void)ParseJson(answer.body,detail);
            auto reason=Text(detail,"error");
            return Fail(answer.status_code,reason.empty() ? "当前世界没有接受这项动作" : reason,"action_rejected");
        }
        return observe();
    };
    if (op=="join" || op=="leave") {
        if (takeover) return Fail(400,"请先切换到队友模式");
        if (blueprint) {
            Value::Object command{{"op",Value(op)},{"world_key",Value(key)}};
            for (const auto* arg : {"role_id","expected_revision"})
                if (const auto* value=Member(request,arg)) command.emplace_back(arg,*value);
            auto joined=BlueprintPlayLocked(*session,principal,Value(std::move(command)),true,false);
            if (joined.status==200) std::erase_if(companion_passes_,[&](const auto& entry) {
                if (entry.second->world!=key || entry.second->player!=principal || CompanionActiveLocked(*entry.second)) return false;
                RevokeCompanionLocked(*entry.second);
                return true;
            });
            return joined;
        }
        if (party->Identity(false).IsValid()) return result("队友已在这个世界");
        if (!session->generic_shared || !session->generic_shared->join_rule)
            return Fail(409,"作品没有开放加入操作","join_unavailable");
        const auto& join=session->generic_shared->join_operation;
        Value command(Value::Object{{"action_type",Value(join)},{"payload",Value(Value::Object{{"op",Value(join)}})}});
        if (auto joined=send(command,partner);joined.status!=200) return joined;
        if (!party->Identity(false).IsValid()) return Fail(409,"无法创建队友","join_failed");
        return result("队友已加入");
    }
    if (op!="act" && op!="plan") return Fail(400,"不支持的游玩操作");
    u64 replans{};
    if (Member(request,"max_replans") && (op!="act" || !Member(request,"goal") ||
        !sub_detail::ReadU64Json(request,"max_replans",replans) || replans>16))
        return Fail(400,"目标委托可指定 0 至 16 次重新规划");
    if (takeover && (lease.empty() || lease!=active_lease()))
        return Fail(409,"请先确认接管当前角色","stale_lease");
    if (blueprint) {
        if (!role.Joined()) return takeover ? Fail(409,"请先选择角色","not_joined")
                                            : Fail(409,"请先邀请队友","companion_required");
        if (!role.agent_allowed) return Fail(403,"此角色不允许 Agent 操控","forbidden");
        if (revision.empty() || !role.Seated(*session,principal,!takeover) || !role.Matches(view,!takeover))
            return Fail(409,"角色视图已变化，请刷新后再行动","role_changed");
        const auto* goal=Member(request,"goal");
        auto strategy=Text(request,"strategy");
        Value role_goal;
        std::string duty_id,duty_name;
        if (!directive.empty()) {
            if (!Enabled(view,"has_directives")) return Fail(403,"作者没有为这个角色开放职责","directive_unavailable");
            role_goal=Value(Value::Object{});
            goal=&role_goal;
            strategy="goal";
        }
        if ((goal && ((op=="act" && strategy!="goal") || Member(request,"actions") ||
            Member(request,"action_name") || Member(request,"target_name") || Member(request,"sign_intent") || Member(request,"withdraw_intent") || Member(request,"cancel_action") || Member(request,"rule_id") || Member(request,"parameters") || Member(request,"target"))) ||
            (!goal && (op=="plan" || Member(request,"strategy") || Member(request,"max_actions"))))
            return Fail(400,"请单独指定行动，或用 goal 和目标策略提交任务");
        u64 limit=1;
        if (Member(request,"max_actions") && (op!="act" || !sub_detail::ReadU64Json(request,"max_actions",limit) ||
            !limit || limit>32)) return Fail(400,"每次可委托 1 至 32 步行动");
        if (!directive.empty() && limit!=1) return Fail(400,"角色职责每轮只执行一步，随后重新观察");
        if (goal && Member(*goal,"reply")) {
            if (limit!=1) return Fail(400,"每次只能回应一条消息","invalid_goal");
            if (goal!=&role_goal) role_goal=*goal;
            if (!blueprint_play::PinReply(*session,role.id,role_goal))
                return Fail(400,"请使用角色已配置的消息通道","invalid_goal");
            goal=&role_goal;
        }
        if (controls.tasks.contains(task_key)) return Fail(409,"已有任务在执行，可先取消","task_pending");
        auto job=std::make_shared<Task>(cancellation);
        job->ticket=pass;
        job->connection=connection;
        job->takeover=takeover;
        job->request=request_id;
        controls.tasks.emplace(task_key,job);
        const RunningTask scope{controls.tasks,task_key,job,lock};
        auto expected=revision;
        const auto refresh=[&]() -> ServiceResult {
            session=nullptr;
            if (job->cancelled.load() || play_controls_!=binding) return Fail(409,"任务已取消","cancelled");
            if (takeover && active_lease()!=lease) return Fail(409,"本次接管已结束","stale_lease");
            if (!tick_running_.load() || persistence_failed_.load()) return Fail(503,"世界暂不可用","world_unavailable");
            if (auto current=observe();current.status!=200) return current;
            if (!role.Seated(*session,principal,!takeover) || !role.Matches(view,!takeover))
                return Fail(409,"角色已变化，任务已停止","role_changed");
            if (job->cancelled.load() || (job->connection && job->connection!=connection) ||
                (takeover && active_lease()!=lease)) return Fail(409,"角色授权已经变化","role_changed");
            if (Text(view,"revision")!=expected)
                return Fail(409,"世界已有其他行动，请从新状态重新规划","revision_conflict");
            return {200,{},{},{}};
        };
        Value::Array completed;
        const auto interrupted=[&](ServiceResult failure) {
            if (completed.empty()) return failure;
            return Reply({{"world_key",Value(key)},{"complete",Value(false)},{"steps",DecU64(completed.size())},
                {"evaluated",DecU64(job->evaluations)},{"replans",DecU64(job->replans)},{"actions",Value(std::move(completed))},
                {"summary",Value("任务中断 · "+failure.error)},{"stopped",Value(failure.code)}});
        };
        const auto perform=[&](const Value& step,u64 planned_cost,bool direct_last)->ServiceResult {
            if (job->cancelled.load() || !authorized_pass() || (takeover && active_lease()!=lease)) return Fail(409,"任务已取消","cancelled");
            auto command=std::get<Value::Object>(step.data);
            command.emplace_back("op",Value("act"));
            command.emplace_back("world_key",Value(key));
            command.emplace_back("role_id",Value(role.id));
            command.emplace_back("expected_revision",Value(expected));
            if (const auto* query=Member(request,"query")) command.emplace_back("query",*query);
            Value::Object selection;
            if (planned_cost) selection.emplace_back("cost",DecU64(planned_cost));
            if (!duty_id.empty()) selection.emplace_back("directive",Value(duty_id));
            if (scheduled) {
                selection.emplace_back("turn",DecU64(scheduled->turns));
                if (scheduled->directive.empty()) selection.emplace_back("goal_index",DecU64(scheduled->index+1));
            }
            if (job->evaluations) selection.emplace_back("evaluated",DecU64(job->evaluations));
            const Value decision_context(std::move(selection));
            auto performed=BlueprintPlayLocked(*session,principal,Value(std::move(command)),!takeover,takeover,&decision_context);
            if (performed.status!=200) return performed;
            view=std::move(performed.body);
            expected=Text(view,"revision");
            if (Text(view,"action_state")=="AWAITING_VOTES") {
                const auto ballot=session->votes.find({principal.subject,!takeover});
                if (ballot!=session->votes.end()) {
                    ballot->second.request=request_id;
                    ballot->second.cost=planned_cost;
                    ballot->second.directive=duty_id;
                    ballot->second.direct_last=direct_last;
                }
                const auto owner_job=controls.assignments.find(task_key);
                if (owner_job!=controls.assignments.end() && owner_job->second->signal==cancellation) {
                    const auto pending=session->votes.find({principal.subject,!takeover});
                    if (pending!=session->votes.end()) {
                        pending->second.assignment=owner_job->second->id;
                        owner_job->second->intent=pending->second.id;
                    }
                }
                if (pass) {
                    auto vote=session->votes.find({principal.subject,true});
                    if (vote!=session->votes.end()) vote->second.ticket=pass;
                }
                return {202,{},Text(view,"summary"),"awaiting_votes"};
            }
            if (Text(view,"action_state")=="WITHDRAWN") return {202,{},Text(view,"summary"),"withdrawn"};
            auto entry=std::get<Value::Object>(step.data);
            for (const auto* field:{"action_id","action_state","revision","world_time"})
                if (const auto* value=Member(view,field)) entry.emplace_back(field,*value);
            completed.emplace_back(std::move(entry));
            job->dispatched=completed.size();
            progress(completed);
            return {200,{},{},{}};
        };
        const auto next_turn=[&]() {
            session=nullptr;
            lock.unlock();
            std::this_thread::yield();
            lock.lock();
            return refresh();
        };
        if (goal) {
            if (Member(*goal,"position") || !std::holds_alternative<Value::Object>(goal->data))
                return Fail(400,"蓝图目标需要可见属性、关系、时间或结局");
            u64 budget=directive.empty()?2048:32768,depth=directive.empty()?8:32,max_cost=32000000;
            const auto cap=[&](const char* name,u64& n,u64 maximum) {
                return !Member(*goal,name) || (sub_detail::ReadU64Json(*goal,name,n) && n<=maximum);
            };
            if (!cap("max_evaluations",budget,32768) || !budget || !cap("max_depth",depth,32) || !depth ||
                !cap("max_cost",max_cost,32000000)) return Fail(400,"请填写有效的候选上限、深度和行动成本");
            Value planned;
            u64 spent{},remaining{};
            const auto report=[&](std::string summary,bool achieved,std::string reason) {
                Value::Object fields{{"strategy",Value("goal")},{"complete",Value(achieved)},{"reason",Value(std::move(reason))},
                    {"steps",DecU64(completed.size())},{"actions",Value(std::move(completed))},
                    {"remaining",DecU64(remaining)},{"evaluated",DecU64(job->evaluations)},
                    {"replans",DecU64(job->replans)},{"cost",DecU64(spent)}};
                if (!duty_id.empty()) {
                    fields.emplace_back("active_directive",Value(duty_id));
                    fields.emplace_back("directive_title",Value(duty_name));
                    summary=duty_name+" · "+summary;
                }
                if (const auto* intent=Member(view,"intent_id")) fields.emplace_back("intent_id",*intent);
                if (Member(planned,"actions")) fields.emplace_back("plan",std::move(planned));
                return result(std::move(summary),std::move(fields));
            };
            const auto refresh_goal=[&]() {
                const Value no_choices(Value::Array{});
                auto inspect=blueprint_play::PrepareSearch(*session,role.id,*goal,no_choices,true);
                if (!inspect) return Fail(409,"当前角色无法读取目标","role_changed");
                return inspect(job->cancelled);
            };
            const auto retry=[&](const ServiceResult& issue) {
                if (issue.code!="revision_conflict" || job->replans>=replans || job->evaluations>=budget ||
                    job->dispatched>=limit || job->dispatched>=depth) return false;
                ++job->replans;
                expected=Text(view,"revision");
                planned={};
                remaining=0;
                return true;
            };
            for (;;) {
                const auto* choices=Member(view,takeover ? "choices" : "companion_choices");
                if (!choices) return interrupted(Fail(409,"当前角色没有行动视图","role_changed"));
                ServiceResult solution;
                if (!directive.empty()) {
                    const auto* available=Member(view,"directives");
                    if (!available) return interrupted(Fail(403,"当前角色没有可读取的职责","directive_unavailable"));
                    const Value duties=*available,options=*choices;
                    const std::map<std::string,u64> costs=scheduled?scheduled->cost_by_directive:std::map<std::string,u64>{};
                    blueprint_play::DirectiveTurn best;
                    const auto search_duty=[&](const Value& wanted) {
                        auto search=blueprint_play::PrepareSearch(*session,role.id,wanted,options);
                        if (!search) return Fail(403,"当前角色无法规划该职责","role_denied");
                        session=nullptr;
                        lock.unlock();
                        auto predicted=search(job->cancelled);
                        lock.lock();
                        if (auto updated=refresh();updated.status!=200) {
                            u64 used{};
                            if (sub_detail::ReadU64Json(predicted.body,"evaluated",used))
                                job->evaluations+=(std::min)(used,budget-job->evaluations);
                            return updated;
                        }
                        return predicted;
                    };
                    solution=blueprint_play::SelectDirective(duties,directive,job->evaluations,costs,best,search_duty);
                    if (solution.status!=200) {
                        if (retry(solution)) continue;
                        return interrupted(std::move(solution));
                    }
                    duty_id=std::move(best.id);
                    duty_name=std::move(best.title);
                    role_goal=std::move(best.goal);
                    max_cost=best.allowance;
                } else {
                    Value options=*goal;
                    auto& fields=std::get<Value::Object>(options.data);
                    Set(fields,"max_evaluations",DecU64(budget-job->evaluations));
                    Set(fields,"max_depth",DecU64(depth-job->dispatched));
                    Set(fields,"max_cost",DecU64(max_cost-spent));
                    auto search=blueprint_play::PrepareSearch(*session,role.id,options,*choices);
                    if (!search) return interrupted(Fail(403,"当前角色无法规划行动","role_denied"));
                    session=nullptr;
                    lock.unlock();
                    solution=search(job->cancelled);
                    lock.lock();
                    if (solution.status!=200) return interrupted(std::move(solution));
                    u64 attempts{};
                    if (!sub_detail::ReadU64Json(solution.body,"evaluated",attempts) || attempts>budget-job->evaluations)
                        return interrupted(Fail(500,"规划未返回有效的候选数量","invalid_plan"));
                    job->evaluations+=attempts;
                    if (auto current=refresh();current.status!=200) {
                        if (retry(current)) continue;
                        return interrupted(std::move(current));
                    }
                }
                planned=std::move(solution.body);
                const auto& path=std::get<Value::Array>(Member(planned,"actions")->data);
                const auto reason=Text(planned,"reason");
                remaining=path.size();
                if (op=="plan" || path.empty()) {
                    const auto message=!directive.empty() && duty_id.empty() ?
                        std::string(reason=="already_met"?"当前职责目标都已达到":"等待职责触发条件") :
                        reason=="already_met" ? std::string("当前已达到目标") :
                        !path.empty() ? "找到 "+std::to_string(path.size())+" 步行动" :
                        reason=="budget_limit" ? "已用完本次规划预算" : reason=="depth_limit" ? "在指定步数内没有找到路径" :
                        reason=="outside_limits" ? "当前读数已经超出每步约束" :
                        reason=="waiting_for_condition" ? "所选通道当前没有对应的待答消息" :
                        reason=="waiting_turn" ? "当前需要等待其他席位行动" :
                        reason=="cost_limit" ? "在指定成本内没有找到路径" :
                        reason=="parameter_limit" ? "请指定更合适的候选参数" : "当前角色的可见行动中没有找到路径";
                    return report(message,reason=="already_met",reason);
                }
                bool changed=false;
                for (std::size_t i=0;i<path.size();++i) {
                    if (i) {
                        if (auto current=next_turn();current.status!=200) {
                            if (!retry(current)) return interrupted(std::move(current));
                            changed=true;
                            break;
                        }
                    }
                    u64 cost{};
                    if (!sub_detail::ReadU64Json(path[i],"cost",cost) || !cost || cost>max_cost-spent)
                        return interrupted(Fail(409,"超过任务的行动成本","cost_limit"));
                    if (Enabled(path[i],"projected_target")) {
                        if (!retry(Fail(409,"需要观察新对象的实际身份","revision_conflict")))
                            return report("已执行到新对象出现，等待按实际身份重新规划",false,"new_target");
                        changed=true;
                        break;
                    }
                    auto done=perform(*Member(path[i],"action"),cost,false);
                    if (done.status==202 || done.code=="waiting_turn") return report(done.error,false,done.code);
                    if (done.status!=200) return interrupted(std::move(done));
                    spent+=cost;
                    --remaining;
                    auto observed_goal=refresh_goal();
                    if (observed_goal.status!=200) return interrupted(std::move(observed_goal));
                    if (Enabled(observed_goal.body,"reachable")) {
                        remaining=0;
                        return report("已执行 "+std::to_string(job->dispatched)+" 步，目标已达到",true,"reached");
                    }
                    if (job->dispatched>=limit || job->dispatched>=depth)
                        return report("已执行 "+std::to_string(job->dispatched)+" 步，目标尚未达到",false,"action_limit");
                }
                if (!changed && !retry(Fail(409,"行动后的可见状态已变化","revision_conflict")))
                    return report("已执行计划，当前状态尚未达到目标",false,"state_changed");
            }
        }
        Value::Array commands;
        if (const auto* actions=Member(request,"actions")) {
            const auto* array=std::get_if<Value::Array>(&actions->data);
            if (!array || array->empty() || array->size()>32 || Member(request,"rule_id") || Member(request,"target") ||
                Member(request,"parameters") || Member(request,"action_name") || Member(request,"target_name") || Member(request,"sign_intent") || Member(request,"withdraw_intent") || Member(request,"cancel_action")) return Fail(400,"请选择 1 至 32 项行动");
            for (const auto& entry:*array) {
                auto parsed=blueprint_agent::Decide(entry);
                if (parsed.status!=200) return parsed;
                commands.push_back(std::move(parsed.body));
            }
        } else {
            auto parsed=blueprint_agent::Decide(request);
            if (parsed.status!=200) return parsed;
            commands.push_back(std::move(parsed.body));
        }
        for (const auto& step:commands) {
            if (!completed.empty()) {
                if (auto current=next_turn();current.status!=200) return interrupted(std::move(current));
            }
            auto done=perform(step,0,&step==&commands.back());
            if (done.status==202) return result(done.error,{{"complete",Value(done.code=="withdrawn")},
                {"reason",Value(done.code)},{"steps",DecU64(completed.size())},
                {"intent_id",Value(Text(view,"intent_id"))},{"actions",Value(std::move(completed))}});
            if (done.status!=200) return interrupted(std::move(done));
        }
        return result("",{{"complete",Value(true)},{"steps",DecU64(completed.size())},{"actions",Value(std::move(completed))}});
    }

    std::optional<RunningTask> active;
    const auto start=[&]() -> std::shared_ptr<Task> {
        if (controls.tasks.contains(task_key)) return {};
        auto job=std::make_shared<Task>(cancellation);
        job->ticket=pass;
        job->connection=connection;
        job->takeover=takeover;
        job->request=request_id;
        controls.tasks.emplace(task_key,job);
        active.emplace(controls.tasks,task_key,job,lock);
        return job;
    };
    const auto available=[&] {
        return tick_running_.load() && !persistence_failed_.load() && binding==play_controls_;
    };
    return party->Execute(AgentTurn{session,lock,request,owner,partner,op,key,lease,takeover,replans,connection,
        active_lease,available,[&]{Cancel(controls.tasks,task_key);},start,observe,send,progress,result});
}

} // namespace worldloom::apps
