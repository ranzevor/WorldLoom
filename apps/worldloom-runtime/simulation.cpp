#include "runtime_support.hpp"
#include "blueprint_play.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cmath>
#include <unordered_set>

namespace worldloom::apps {
using namespace runtime_detail;

namespace runtime_detail {
// Both the scheduler and Studio cross the same absolute world-time boundary.
// Only the scheduler consumes elapsed wall time from world_tick_phase.
[[nodiscard]] PackageTickResult AdvancePackageTickLocked(
        RuntimeWorld& sess, std::map<RuleId,u64>& rule_ns, std::map<RuleId,u64>& rule_calls, u64& failures,
        const std::string& initiator) {
    PackageTickResult result;
    auto& session = *sess.definition_session;
    const auto time = session.Runtime().GetWorldTime();
    if (time == (std::numeric_limits<WorldTime>::max)()) {
        result.error = "World time exhausted";
        return result;
    }
    const bool individual=sess.ObjectPackage() || !sess.extension_schedule.empty();
    std::optional<WorldSnapshot> clock;
    if (individual) clock=session.Runtime().Snapshot();
    if (session.AdvanceTime(time + 1, nullptr, &result.error) != ErrorCode::SUCCESS) return result;
    if (clock && clock->revision!=session.Runtime().GetRevision()) {
        PlayerRuntime::RecordSnapshotTransitionLocked(sess,*clock,session.Runtime().Snapshot(),0,0,
            PersistentIdentity{session.WorldDefinition().authority},{},initiator,false);
        clock.reset();
    }
    result.advanced = true;
    for (const RuleId rule : sess.enabled_tick_rules) {
        const auto scheduled=sess.extension_schedule.find(rule);
        if (scheduled!=sess.extension_schedule.end()) {
            const auto [every,offset]=scheduled->second;
            const auto now=time+1;
            const auto residue=now>=0 ? static_cast<u64>(now)%every :
                every-1u-static_cast<u64>(-(now+1))%every;
            if (residue!=offset) continue;
        } else continue;
        ActionRequest req;
        req.address = session.Runtime().GetAddress();
        req.actor = PersistentIdentity{session.WorldDefinition().authority};
        req.rule_id = rule;
        std::optional<WorldSnapshot> before;
        if (individual) before=session.Runtime().Snapshot();
        const auto started = std::chrono::steady_clock::now();
        const auto receipt = SubmitSessionAction(sess, req);
        if (before && session.Runtime().GetRevision()!=before->revision) {
            PlayerRuntime::RecordSnapshotTransitionLocked(sess,*before,session.Runtime().Snapshot(),
                receipt.action_id,rule,req.actor,req.target,initiator,false);
        }
        ++rule_calls[rule];
        rule_ns[rule]+=static_cast<u64>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-started).count());
        if (receipt.action_id) {
            result.last_action = receipt.action_id;
            result.last_rule = rule;
        }
        if (!receipt.Succeeded() || receipt.state != ActionState::COMPLETED) {
            ++failures;
            if (result.error.empty()) {
                result.error = "Scheduled rule " + std::to_string(rule) + " did not complete";
                if (!receipt.reason.empty()) result.error += ": " + receipt.reason;
            }
        }
    }
    if (sess.ObjectPackage() && sess.gameplay && result.error.empty() &&
        !blueprint_play::RunRoleTurns(sess,result.error,nullptr,true)) ++failures;
    return result;
}

void CompactPackageHistoryLocked(RuntimeWorld& sess, Revision revision) {
    const auto window = sess.generic_shared->scheduled_history_revisions;
    auto* rt = sess.ActiveRuntime();
    if (!window || (revision - rt->HistoryFloorRevision()) / 2 < window) return;
    if (rt->CompactScheduledHistoryBefore(revision - window, sess.enabled_tick_rules) != ErrorCode::SUCCESS)
        throw HostPersistenceError("Cannot compact scheduled history of " + sess.world_key);
}

// Package field definitions are fixed for the lifetime of a binding. A rebind
// clears stream_snapshot, even when restoring the same numeric world revision.
void UpdateStreamFieldVersions(RuntimeWorld& session, const WorldSnapshot& next) {
    auto& versions = session.stream_field_versions;
    auto& generation = session.stream_field_generation;
    if (!session.definition_session || !session.aoi_stream.HasClients() ||
        generation > (std::numeric_limits<u64>::max)() - 4) {
        versions.clear();
        return;
    }
    // The low bits distinguish ordinary, affiliated and self-only fields.
    generation += 4;
    const auto& previous = session.stream_snapshot;
    if (!previous) versions.clear();
    for (const auto& [id, entity] : next.entities) {
        auto [it, fresh] = versions.try_emplace(id.value, generation);
        if (fresh || !previous) continue;
        const auto old = previous->entities.find(id);
        if (old == previous->entities.end() || old->second.fields != entity.fields) it->second = generation;
    }
    if (versions.size() > next.entities.size())
        std::erase_if(versions, [&](const auto& entry) { return !next.entities.contains(PersistentIdentity{entry.first}); });
}

// All participants in a broadcast see the same schema and entity classes.
// Ownership and proximity still belong to the individual observer.
[[nodiscard]] core::u32 HashCueCode(std::string_view cue) noexcept {
    core::u32 h = 2166136261u;
    for (unsigned char c : cue) {
        h ^= static_cast<core::u32>(c);
        h *= 16777619u;
    }
    return h;
}

} // namespace runtime_detail

PlayerRuntime::~PlayerRuntime() = default;

RuntimeWorld* PlayerRuntime::FindRuntimeLocked(const std::string& key) {
    auto* session=LookupWorldLocked(key);
    if (!session && key.find('@')==std::string::npos)
        session=LookupWorldLocked(key+"@main");
    return session;
}

bool PlayerRuntime::BindSimulation(std::string* err_out) {
    // Register all 6 ExecutionStages in KahnDAGScheduler and verify acyclic topological order
    dag_scheduler_ = external::KahnDAGScheduler<32>{};
    if (dag_scheduler_.RegisterNode(0, "network_ingestion", external::ExecutionStage::STAGE_NETWORK_INGESTION) != ErrorCode::SUCCESS ||
        dag_scheduler_.RegisterNode(1, "sensory_pipeline", external::ExecutionStage::STAGE_SENSORY_PIPELINE) != ErrorCode::SUCCESS ||
        dag_scheduler_.RegisterNode(2, "driver_simulation", external::ExecutionStage::STAGE_DRIVER_SIMULATION) != ErrorCode::SUCCESS ||
        dag_scheduler_.RegisterNode(3, "kernel_occ_commit", external::ExecutionStage::STAGE_KERNEL_OCC_COMMIT) != ErrorCode::SUCCESS ||
        dag_scheduler_.RegisterNode(4, "narrative_agent", external::ExecutionStage::STAGE_NARRATIVE_AGENT) != ErrorCode::SUCCESS ||
        dag_scheduler_.RegisterNode(5, "network_broadcast", external::ExecutionStage::STAGE_NETWORK_BROADCAST) != ErrorCode::SUCCESS ||
        dag_scheduler_.AddDependency(0, 1) != ErrorCode::SUCCESS ||
        dag_scheduler_.AddDependency(1, 2) != ErrorCode::SUCCESS ||
        dag_scheduler_.AddDependency(2, 3) != ErrorCode::SUCCESS ||
        dag_scheduler_.AddDependency(3, 4) != ErrorCode::SUCCESS ||
        dag_scheduler_.AddDependency(4, 5) != ErrorCode::SUCCESS ||
        dag_scheduler_.ComputeTopologicalOrder(dag_exec_order_, dag_exec_count_) != ErrorCode::SUCCESS ||
        dag_exec_count_ != 6u) {
        if (err_out) *err_out = "failed initializing 6-stage KahnDAGScheduler";
        return false;
    }

    server_.SetWsHandlers(
        [this](std::uint64_t cid, std::string_view q) { OnWsOpen(cid, q); },
        [this](std::uint64_t cid, std::string_view msg) {
            try { if (!persistence_failed_.load()) OnWsMessage(cid, msg); }
            catch (const HostPersistenceError&) { persistence_failed_.store(true); }
        },
        [this](std::uint64_t cid) {
            try { OnWsClose(cid); } catch (const HostPersistenceError&) { persistence_failed_.store(true); }
        });
    server_.SetWsBinaryHandler(
        [this](std::uint64_t cid, std::span<const core::u8> payload) {
            try { if (!persistence_failed_.load()) OnWsBinaryMessage(cid, payload); }
            catch (const HostPersistenceError&) { persistence_failed_.store(true); }
        });

    return true;
}

void PlayerRuntime::StartSimulation() {
    if (!tick_running_.exchange(true)) {
        tick_controller_.GetRateLimiter().ResetEpoch();
        try {
            tick_thread_=std::thread([this]() {RunTickLoop();});
            delegation_thread_=std::thread([this]() {RunDelegations();});
        } catch (...) {
            tick_running_.store(false);
            delegation_wake_.notify_all();
            if (tick_thread_.joinable()) tick_thread_.join();
            throw;
        }
    }
}

void PlayerRuntime::StopSimulation() {
    tick_running_.store(false);
    {
        std::lock_guard guard(worlds_mutex_);
        ClosePlayAgentsLocked();
    }
    delegation_wake_.notify_all();
    if (delegation_thread_.joinable()) delegation_thread_.join();
    if (tick_thread_.joinable()) tick_thread_.join();
    // Causal Sync Boundary #4: flush all dirty kinematic poses before shutting down
    {
        std::lock_guard<std::mutex> lock(worlds_mutex_);
        try { if (!persistence_failed_.load()) FlushAllDirtyPosesLocked(NowMonotonicMs()); }
        catch (const HostPersistenceError&) { persistence_failed_.store(true); }
    }
    server_.Stop();
    std::lock_guard lock(worlds_mutex_);
    VisitWorldsLocked([&](RuntimeWorld& session) {
        if (session.durable_store && session.durable_store->WaitForBoundaries() != ErrorCode::SUCCESS)
            persistence_failed_.store(true);
    });
}

void PlayerRuntime::OpenDurableStoreLocked(RuntimeWorld& sess) {
    if (runtime_config_.data_dir.empty()) return;
    auto* rt = sess.ActiveRuntime();
    if (!rt) return;
    const auto wdir = runtime_config_.data_dir / "worlds" / SanitizeId(sess.world_key);
    auto store = std::make_unique<WorldDurableStore>();
    std::string serr;
    if (store->Open(wdir, &serr) != ErrorCode::SUCCESS ||
        (!std::filesystem::exists(store->CheckpointPath()) &&
         store->RotateCheckpoint(rt->ExportCheckpoint(), &serr) != ErrorCode::SUCCESS)) {
        persistence_failed_.store(true);
        throw HostPersistenceError("Cannot initialize durable storage for " + sess.world_key + ": " + serr);
    }
    sess.durable_store = std::move(store);
}

void PlayerRuntime::PersistSessionDeltaLocked(
    RuntimeWorld& sess,
    const WorldSnapshot& before,
    const WorldSnapshot& after
) {
    if (after.revision == before.revision && after.time == before.time) return;
    PersistSessionBoundaryLocked(sess);
}

void PlayerRuntime::PersistSessionBoundaryLocked(RuntimeWorld& sess, bool wait_for_write) {
    if (!sess.votes.empty()) {
        const auto revision=sess.ActiveRuntime()->GetRevision();
        std::erase_if(sess.votes,[&](const auto& item) {
            if (item.second.revision==revision) return false;
            sess.FinishApproval(item.first,item.second,"expired");
            return true;
        });
    }
    WakeDelegationsLocked(sess.world_key);
    OnInstanceBoundary(sess);
    if (runtime_config_.data_dir.empty()) return;
    const auto started = std::chrono::steady_clock::now();
    std::string error;
    auto result = ErrorCode::ERR_WAL_WRITE_FAILED;
    if (sess.durable_store) {
        result = wait_for_write ? sess.durable_store->AppendBoundary(*sess.ActiveRuntime(), &error) :
                                  sess.durable_store->QueueBoundary(*sess.ActiveRuntime(), &error);
    }
    if (result != ErrorCode::SUCCESS) {
        persistence_failed_.store(true);
        throw HostPersistenceError("Cannot persist " + sess.world_key + ": " + error);
    }
    durability_ns_ += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count();
}

bool PlayerRuntime::SettleDueLocked(RuntimeWorld& world,bool persist,bool clock_step) {
    std::string reason;
    const bool settled=SettleDue(world,reason,[&](const WorldSnapshot& before,const WorldSnapshot& after,
                                                const ActiveLongAction& item,const ActionReceipt& receipt) {
        const auto& req=item.request;
        RecordSnapshotTransitionLocked(world,before,after,receipt.action_id,req.rule_id,req.actor,req.target,
                                       "world-clock",false);
        if (persist) PersistSessionDeltaLocked(world,before,after);
    });
    if (!settled) {world.clock_error=std::move(reason);return false;}
    if (world.clock_error.starts_with("持续行动")) world.clock_error.clear();
    if (!world.gameplay || !world.ActiveRuntime() || (!clock_step && world.role_signals.empty())) return true;
    const auto revision=world.ActiveRuntime()->GetRevision();
    const bool completed=blueprint_play::RunRoleTurns(world,reason,nullptr,clock_step);
    if (persist && world.ActiveRuntime()->GetRevision()!=revision) PersistSessionBoundaryLocked(world);
    if (!completed) world.clock_error=std::move(reason);
    return completed;
}

bool PlayerRuntime::FinishClockStepLocked(RuntimeWorld& world) {
    return SettleDueLocked(world,true,true);
}

void PlayerRuntime::RecordSnapshotTransitionLocked(
    RuntimeWorld& sess,
    const WorldSnapshot& before,
    const WorldSnapshot& after,
    ActionId action_id,
    RuleId rule_id,
    PersistentIdentity actor_id,
    PersistentIdentity target_id,
    const std::string& principal_subject,
    bool is_long_start
) {
    if (after.revision <= before.revision) return;
    if (sess.ActiveRuntime() && sess.gameplay && sess.gameplay->reactive && !sess.resolving_roles && rule_id && !sess.Advances(rule_id) && rule_id!=AuthorMutationRule) {
        const auto record=sess.ActiveRuntime()->GetAction(action_id);
        std::string phase;
        if (is_long_start && (!record || record->state==ActionState::RUNNING)) phase="started";
        else if (record && record->state==ActionState::CANCELLED) phase="cancelled";
        else if (record && record->state==ActionState::COMPLETED) phase="completed";
        if (!phase.empty()) sess.role_signals.push_back({rule_id,action_id,actor_id.value,target_id.value,std::move(phase)});
    }
    if (sess.runtime && !after.entities.empty() && after.entities.rbegin()->first.value>=population::first_identity)
        population::Synchronize(sess,after);

    HostEventAuditRecord rec;
    rec.revision = after.revision;
    rec.prior_revision=std::to_string(before.revision);
    rec.prior_time=before.time;
    std::map<core::u64,Value> origins;
    if (sess.rule_bridge && sess.rule_bridge->model_trace) {
        for (auto& computation:*sess.rule_bridge->model_trace) {
            core::u64 id{};
            if (sub_detail::ReadU64Json(computation,"birth",id)) origins.emplace(id,std::move(computation));
            else rec.computations.push_back(std::move(computation));
        }
        sess.rule_bridge->model_trace.reset();
    }
    if (sess.definition_session && after.revision==sess.observed_revision) {
        for (auto& capture:sess.observed_inputs) {
            auto& body=std::get<Value::Object>(capture.data);
            body.emplace_back("content_id",Value(sess.package_content_id));
            body.emplace_back("package",Value(sess.package_id));
            body.emplace_back("version",Value(sess.package_version));
            rec.computations.push_back(std::move(capture));
        }
        sess.observed_inputs.clear();
        sess.observed_revision=0;
    }
    rec.world_time = after.time;
    rec.action_id = action_id;
    rec.rule_id = rule_id;
    rec.actor_id = actor_id.value;
    rec.target_id = target_id.value;
    rec.principal_subject = principal_subject;
    rec.rule_title = !rule_id && after.time!=before.time?"时钟推进":"Rule #" + std::to_string(rule_id);
    if (sess.definition_session && !rec.computations.empty()) {
        const auto* name=core::Member(rec.computations.front(),"model");
        if (name && std::holds_alternative<std::string>(name->data)) rec.rule_title=std::get<std::string>(name->data);
    }
    for (const auto& rs : sess.rules) {
        if (rs.rule_id == rule_id) {
            rec.rule_title = rs.title.empty() ? rs.name : rs.title;
            break;
        }
    }

    bool touches_secret = false;
    rec.reversible=true;
    const auto original=[&](HostFieldChangeDetail& field,const kernel::PropertyValue& value) {
        const auto& raw=value.StorageValue();
        if (std::holds_alternative<core::u64>(raw)) field.prior_kind="uint";
        else if (std::holds_alternative<core::i64>(raw)) field.prior_kind="int";
        else if (std::holds_alternative<core::f64>(raw)) field.prior_kind="real";
        else if (std::holds_alternative<bool>(raw)) field.prior_kind="bool";
        else if (std::holds_alternative<std::string>(raw)) field.prior_kind="text";
        else rec.reversible=false;
        field.before=sub_detail::PropToJson(value);
    };
    const auto membership=[&](PersistentIdentity id,const char* change) {
        rec.membership.emplace_back(Value::Object{{"entity_id",Value(std::to_string(id.value))},{"change",Value(change)}});
    };
    for (const auto& [pid,old]:before.entities) {
        if (after.entities.contains(pid)) continue;
        const bool generated=sess.runtime && population::Generated(old);
        membership(pid,generated && population::Retired(old)?"removed_inactive":"removed");
        touches_secret=true;
        for (const auto& [fid,value]:old.fields) {
            if (generated && population::Internal(fid)) continue;
            auto& change=rec.field_changes.emplace_back();
            change.entity_id=pid.value;
            change.entity_name="#"+std::to_string(pid.value);
            change.field_id=fid;
            const auto definition=sess.field_defs.find(fid);
            change.field_name=definition==sess.field_defs.end()?"field_"+std::to_string(fid):definition->second.name;
            change.field_label=definition==sess.field_defs.end()?change.field_name:definition->second.label;
            original(change,value);
        }
    }

    for (const auto& [pid, aest] : after.entities) {
        const auto bit = before.entities.find(pid);
        if (bit != before.entities.end() && bit->second.fields == aest.fields) continue;
        const auto lit = sess.entity_labels.find(pid);
        const std::string ename = (lit != sess.entity_labels.end()) ? lit->second.name : ("#" + std::to_string(pid.value));

        const bool generated=sess.runtime && population::Generated(aest);
        if (bit==before.entities.end()) membership(pid,"added");
        else if (generated && population::Retired(bit->second)!=population::Retired(aest))
            membership(pid,population::Retired(aest)?"hidden":"visible");
        if (generated && (bit==before.entities.end() || population::Retired(bit->second)!=population::Retired(aest))) {
            Value::Object row{{"entity_id",Value(std::to_string(pid.value))},{"name",Value(ename)},
                {"category",Value(population::Text(aest,population::category_field))},
                {"change",Value(population::Dormant(aest)?"suspended":population::Retired(aest)?"retired":
                    bit!=before.entities.end() && population::Dormant(bit->second)?"resumed":"created")}};
            if (aest.fields.contains(population::cohort_field))
                row.emplace_back("pool",Value(population::Text(aest,population::cohort_field)));
            if (const auto origin=origins.find(pid.value);origin!=origins.end()) {
                for (auto& [key,value]:std::get<Value::Object>(origin->second.data))
                    if (key!="birth") row.emplace_back(key,std::move(value));
            } else if (const auto it=aest.fields.find(population::origin_field);it!=aest.fields.end()) {
                const auto* source=std::get_if<core::u64>(&it->second.StorageValue());
                if (source) row.emplace_back("source",Value(std::to_string(*source)));
            }
            rec.population_changes.emplace_back(std::move(row));
        }
        std::set<u32> fids;
        if (bit != before.entities.end()) {
            for (const auto& [fid, _] : bit->second.fields) fids.insert(fid);
        }
        for (const auto& [fid, _] : aest.fields) fids.insert(fid);

        for (const u32 fid : fids) {
            if (generated && population::Internal(fid)) continue;
            const auto bv = (bit != before.entities.end()) ? bit->second.fields.find(fid) : aest.fields.end();
            const bool has_b = (bit != before.entities.end() && bv != bit->second.fields.end());
            const auto av = aest.fields.find(fid);
            const bool has_a = (av != aest.fields.end());
            if (has_b && has_a && bv->second == av->second) continue;
            if (!has_b && !has_a) continue;

            HostFieldChangeDetail fc;
            fc.entity_id = pid.value;
            fc.entity_name = ename;
            fc.field_id = fid;
            const auto fdef = sess.field_defs.find(fid);
            fc.field_name = (fdef != sess.field_defs.end()) ? fdef->second.name : ("field_" + std::to_string(fid));
            fc.field_label = (fdef != sess.field_defs.end() && !fdef->second.label.empty()) ? fdef->second.label : fc.field_name;
            if (fdef==sess.field_defs.end() || fdef->second.visibility!="public") {
                touches_secret = true;
            }
            if (has_b) original(fc,bv->second);
            fc.after = has_a ? sub_detail::PropToJson(av->second) : Value{};
            if (is_long_start && sess.ActiveRuntime()) {
                const auto running=sess.ActiveRuntime()->GetActiveLongAction(action_id);
                if (running) fc.is_reservation=std::any_of(running->reservations.begin(),running->reservations.end(),
                    [&](const auto& item){return item.entity==pid && item.field_id==fid;});
            }

            rec.field_changes.push_back(std::move(fc));
        }
    }

    if (after.relations.IsPresent() && after.relations.Get() != nullptr) {
        const auto* b_rels = before.relations.IsPresent() ? before.relations.Get() : nullptr;
        for (const auto& [rid, afact] : after.relations.Get()->facts) {
            const RelationFact* bfact = nullptr;
            if (b_rels != nullptr) {
                const auto rf = b_rels->facts.find(rid);
                if (rf != b_rels->facts.end()) bfact = &rf->second;
            }
            const auto rtit = sess.relation_types.find(afact.spec.type.type_id);
            const std::string tname = (rtit != sess.relation_types.end())
                ? rtit->second.name : ("rel_" + std::to_string(afact.spec.type.type_id));
            const std::string tlabel = (rtit != sess.relation_types.end() && !rtit->second.label.empty())
                ? rtit->second.label : tname;
            u64 fe = 0, te = 0;
            for (const auto& ep : afact.spec.endpoints) {
                if (ep.role_id == 1) fe = ep.entity.value;
                if (ep.role_id == 2) te = ep.entity.value;
            }
            std::string note;
            if (const auto ait = afact.spec.attributes.find(1); ait != afact.spec.attributes.end()) {
                if (const auto* s = std::get_if<std::string>(&ait->second.StorageValue())) note = *s;
            }
            const auto record=[&](const char* kind,WorldTime time) {
                rec.relation_changes.push_back({kind,rid.value,tname,tlabel,fe,te,note,time,afact.spec.planned_end});
            };
            if (!bfact) {
                record(afact.spec.begin>after.time?"SCHEDULE":"CREATE",afact.spec.begin);
                continue;
            }
            if (bfact->closed) continue;
            if (!afact.IsCancelled() && afact.spec.begin>before.time && afact.spec.begin<=after.time)
                record("ACTIVATE",afact.spec.begin);
            const auto expiry=afact.spec.planned_end;
            if (!afact.IsCancelled() && expiry && *expiry>before.time && *expiry<=after.time &&
                (!afact.closed || *expiry<=afact.closed->time)) record("EXPIRE",*expiry);
            if (afact.closed && (!expiry || afact.closed->time<*expiry))
                record(afact.IsCancelled()?"CANCEL":"CLOSE",afact.closed->time);
        }
        std::stable_sort(rec.relation_changes.begin(),rec.relation_changes.end(),[](const auto& a,const auto& b){
            return a.effective_time<b.effective_time;
        });
    }

    if (const auto* previous=before.relations.Get()) {
        const auto* current=after.relations.Get();
        for (const auto& [id,prior]:previous->facts) {
            if (!current) {rec.reversible=false;break;}
            const auto next=current->facts.find(id);
            if (next==current->facts.end() || next->second.spec!=prior.spec ||
                (prior.closed && prior.closed!=next->second.closed)) {
                rec.reversible=false;
                break;
            }
        }
    }
    if (sess.subsystems && sess.gameplay) blueprint_play::Remember(sess,after,rec);
    if (!is_long_start && action_id && sess.action_terms.contains(action_id) && sess.ActiveRuntime() &&
        !sess.ActiveRuntime()->GetActiveLongAction(action_id)) sess.action_terms.erase(action_id);
    if (sess.ActiveRuntime() && !sess.views.empty()) blueprint_play::CaptureFeedback(sess,before,after,rec);
    rec.summary = rec.rule_title + " (rev " + std::to_string(rec.revision) + ", t=" + std::to_string(rec.world_time) + ")";
    if (sess.subsystems) {
        sess.subsystems->control_handoff.AdvanceBoundary(after.revision);
        sess.subsystems->RecordWorldEventToDelivery(
            rec.revision,
            action_id != 0 ? ("act-" + std::to_string(action_id)) : ("rev-" + std::to_string(rec.revision)),
            rec.summary,
            "principal=" + principal_subject + " rule=" + std::to_string(rule_id),
            !touches_secret && rec.relation_changes.empty() && (!sess.gameplay ||
                std::none_of(sess.gameplay->roles.begin(),sess.gameplay->roles.end(),
                    [](const auto& role){return role.vision.has_value();})));
    }
    sess.event_audits[rec.revision] = std::move(rec);
    while (sess.event_audits.size() > 128u) {
        sess.event_audits.erase(sess.event_audits.begin());
    }
}

void PlayerRuntime::FlushAllDirtyPosesLocked(core::u64 now_ms) {
    VisitWorldsLocked([&](RuntimeWorld& sess) {
        auto* rt = sess.ActiveRuntime();
        if (!rt) return;
        if (sess.kinematics.FlushAllDirtyPosesToRuntime(*rt, now_ms) > 0) {
            PersistSessionBoundaryLocked(sess);
        }
    });
}

void PlayerRuntime::ExecuteStage0Ingestion(core::u64 now_ms) {
    std::lock_guard<std::mutex> wlock(worlds_mutex_);
    std::deque<PendingWsCommand> batch;
    std::map<std::uint64_t, WsWorldClientSession> clients_snap;
    {
        std::lock_guard<std::mutex> lk(ws_clients_mutex_);
        if (pending_ws_commands_.empty()) return;
        batch.swap(pending_ws_commands_);
        clients_snap = ws_clients_;
    }

    std::map<std::uint64_t, bool> interaction_grants;
    for (const auto& cmd : batch) {
        const auto cit = clients_snap.find(cmd.conn_id);
        if (cit == clients_snap.end() || !cit->second.subscribed) continue;
        const auto& cli = cit->second;
        auto* sess = FindRuntimeLocked(cli.world_key);
        if (!sess || !sess->ActiveRuntime()) continue;
        if (cmd.type != external::WorldStreamFrameType::CLIENT_DELIVERY_ACK) {
            auto [grant, fresh] = interaction_grants.try_emplace(cmd.conn_id, false);
            if (fresh) grant->second = !PlayerControlledLocked(*sess, cli.principal) &&
                                      CanAccessHostedWorld(cli.principal, *sess, "world:interact");
            if (!grant->second) continue;
        }
        auto* rt = sess->ActiveRuntime();

        if (cmd.type == external::WorldStreamFrameType::CLIENT_INPUT_CMD) {
            if (!cli.can_interact || cli.actor_entity_id == 0) continue;
            // Pure kinematic enqueue -> validated by CommandDeserializerValidator -> ZERO OCC/WAL commit!
            if (auto* motion=sess->kinematics.Get()) (void)motion->EnqueueValidatedInput(cmd.conn_id, cli.actor_entity_id, cmd.input);
            continue;
        }

        if (cmd.type == external::WorldStreamFrameType::CLIENT_DELIVERY_ACK) {
            if (sess->subsystems && !cli.cursor_id.empty()) {
                const auto stage = (cmd.ack.ack_stage == 2u)
                    ? sensory::AckStage::PLAYBACK
                    : (cmd.ack.ack_stage == 1u ? sensory::AckStage::APPLIED : sensory::AckStage::TRANSPORT);
                (void)sess->subsystems->delivery.AckSubscriptionStage(
                    cli.cursor_id, stage, cmd.ack.ack_position,
                    cmd.ack.media_channel, cmd.ack.network_seq, cmd.ack.state_revision);
            }
            continue;
        }

        if (!cli.can_interact || sess->UsesRoleActions() || cli.actor_entity_id == 0) continue;

        // Causal Sync Boundary #1: flush actor's kinematic pose before any causal spatial/container rule
        if (sess->kinematics.FlushActorPoseToRuntime(cli.actor_entity_id, *rt, now_ms)) {
            PersistSessionBoundaryLocked(*sess);
        }

        ActionRequest req;
        req.address = rt->GetAddress();
        req.actor = PersistentIdentity{cli.actor_entity_id};
        req.request_id = sess->next_action_req_seq++;
        if (!sess->play || !sess->play->decode || !sess->play->decode(*sess,cmd,cli.participant_name,req) ||
            !sess->Interactive(req.rule_id)) continue;
        SessionActionBoundary boundary(*sess);
        const auto rc = SubmitSessionAction(*sess, req);
        if (rc.Succeeded()) {
            const auto after = boundary.After();
            if (sess->projection) sess->projection->SyncFromSnapshot(after);
            RecordSnapshotTransitionLocked(
                *sess, boundary.before, after, rc.action_id, req.rule_id, req.actor, req.target, cli.principal.subject, false);
            PersistSessionDeltaLocked(*sess, boundary.before, after);
        }
    }
}

void PlayerRuntime::ExecuteStage1Sensory(core::u64 tick_num, bool run_10hz) {
    if (!run_10hz) return;
    std::map<std::string, std::vector<WsWorldClientSession>> clients_by_world;
    {
        std::lock_guard<std::mutex> lk(ws_clients_mutex_);
        for (const auto& [_, c] : ws_clients_) {
            if (c.is_binary_world_client && c.subscribed && !c.world_key.empty()) {
                clients_by_world[c.world_key].push_back(c);
            }
        }
    }
    if (clients_by_world.empty()) return;

    std::map<std::uint64_t, std::vector<external::WorldStreamEvent>> events_by_conn;
    {
        std::lock_guard<std::mutex> wlock(worlds_mutex_);
        sensory::AcousticDecaySolver<256, 256> acoustic;
        for (auto& [wkey, wclients] : clients_by_world) {
            auto* sess = FindRuntimeLocked(wkey);
            if (!sess || !sess->projection || !sess->ActiveRuntime()) continue;

            // 1. Spatial acoustic attenuation via real AcousticDecaySolver
            const auto audio_evs = sess->projection->DrainAudioEventsAfter(sess->last_audio_event_seq);
            if (!audio_evs.empty()) {
                acoustic.Clear();
                std::map<core::u32, std::uint64_t> listener_idx_to_conn;
                for (const auto& cli : wclients) {
                    const auto* st = sess->kinematics.FindActor(cli.actor_entity_id);
                    const core::float3 pos = st ? st->pos : core::float3{0.0f, 0.0f, 0.0f};
                    const core::f32 yaw = st ? st->yaw : 0.0f;
                    const core::float3 fwd{std::cos(yaw), 0.0f, std::sin(yaw)};
                    const core::u32 lidx = static_cast<core::u32>(cli.actor_entity_id & 0xFFFFFFFFu);
                    listener_idx_to_conn[lidx] = cli.conn_id;
                    (void)acoustic.RegisterListener(lidx, pos, fwd, sensory::AmbientNoisePreset::kQuietForest);
                }

                for (const auto& aev : audio_evs) {
                    sess->last_audio_event_seq = (std::max)(sess->last_audio_event_seq, aev.event_id);
                    if (!sess->play || !sess->play->sound) continue;
                    const auto [cat, spl_kind] = sess->play->sound(aev.cue_kind);
                    const auto [spl_db, ev_kind] = spl_kind;
                    const core::u32 src_idx = static_cast<core::u32>(aev.source_entity & 0xFFFFFFFFu);
                    const core::u32 cue_hash = HashCueCode(aev.cue_kind);
                    (void)acoustic.EmitSound(
                        core::EntityHandle{src_idx, 1u},
                        core::float3{static_cast<core::f32>(aev.x), static_cast<core::f32>(aev.y), static_cast<core::f32>(aev.z)},
                        spl_db * std::clamp(aev.base_intensity, 0.25f, 2.0f), cat, 1000u, static_cast<core::u32>(tick_num & 0xFFFFFFFFu));

                    // Direct local cue for source actor's own client (AcousticDecaySolver skips self)
                    if (const auto sit = listener_idx_to_conn.find(src_idx); sit != listener_idx_to_conn.end()) {
                        external::WorldStreamEvent wev;
                        wev.event_kind = ev_kind;
                        wev.x = static_cast<core::f32>(aev.x);
                        wev.y = static_cast<core::f32>(aev.y);
                        wev.z = static_cast<core::f32>(aev.z);
                        wev.source_entity = aev.source_entity;
                        wev.param_a = cue_hash;
                        wev.param_b = static_cast<core::i32>(spl_db);
                        events_by_conn[sit->second].push_back(wev);
                    }
                }

                (void)acoustic.EvaluateAllPerceptions([&](const sensory::AcousticPerceptionPOD& pod) {
                    const auto lit = listener_idx_to_conn.find(pod.listener_entity_idx);
                    if (lit == listener_idx_to_conn.end()) return;
                    external::WorldStreamEvent wev;
                    wev.event_kind = static_cast<core::u16>(pod.sound_category);
                    wev.x = pod.apparent_dir_2d[0];
                    wev.y = 0.0f;
                    wev.z = pod.apparent_dir_2d[1];
                    wev.source_entity = 0;
                    wev.param_a = static_cast<core::u32>(std::clamp(pod.received_spl_db, 0.0f, 200.0f));
                    wev.param_b = static_cast<core::i32>(std::round(pod.snr_db));
                    events_by_conn[lit->second].push_back(wev);
                });
            }

            // 2. Live Layer-S -> Layer-K WorldObservationBridge evaluation over nearby entities in AOI index
            if (sess->projection->IsSpatial() && sess->aoi_index.EntityCount() > 1u) {
                for (const auto& cli : wclients) {
                    const auto* st = sess->kinematics.FindActor(cli.actor_entity_id);
                    if (!st) continue;
                    const auto nearby = sess->aoi_index.QueryEntitiesInRadius(st->pos, 24.0f);
                    for (const auto& target_pid : nearby) {
                        if (target_pid.value == cli.actor_entity_id || target_pid.value == 0) continue;
                        sensory::ObservationEventPDU pdu{};
                        pdu.observer_handle = core::EntityHandle{static_cast<core::u32>(cli.actor_entity_id & 0xFFFFFFFFu), 1u};
                        pdu.observed_target_handle = core::EntityHandle{static_cast<core::u32>(target_pid.value & 0xFFFFFFFFu), 1u};
                        pdu.active_modalities = sensory::ModalityMask::MOD_VISION;
                        pdu.has_direct_los = 1u;
                        pdu.fused_confidence = 0.9f;
                        pdu.salience_score = 0.7f;
                        pdu.relative_distance = 4.0f;
                        pdu.relative_bearing_rad = 0.0f;
                        pdu.timestamp_tick = static_cast<core::u32>(tick_num & 0xFFFFFFFFu);
                        pdu.evidence_fact_id = static_cast<core::u32>(target_pid.value & 0xFFFFFFFFu);
                        kernel::WorldObservationSource obs_src{};
                        sensory::WorldObservationBridgeOptions bopts{};
                        if (sensory::ToWorldObservationSource(pdu, bopts, &obs_src) == ErrorCode::SUCCESS) {
                            ++sess->sensory_observations_bridged;
                        }
                        break; // bound per-observer bridge work per 10 Hz tick
                    }
                }
            }
        }
    }

    if (!events_by_conn.empty()) {
        std::lock_guard<std::mutex> lk(ws_clients_mutex_);
        for (auto& [cid, evs] : events_by_conn) {
            if (auto it = ws_clients_.find(cid); it != ws_clients_.end()) {
                it->second.pending_events.insert(it->second.pending_events.end(), evs.begin(), evs.end());
            }
        }
    }
}

void PlayerRuntime::ExecuteStage2Kinematics(core::f32 dt) {
    std::lock_guard<std::mutex> wlock(worlds_mutex_);
    VisitWorldsLocked([&](RuntimeWorld& sess) {
        if (sess.kinematics.ActiveActorCount() == 0) return;
        sess.kinematics.Get()->Step(dt,sess.projection.get());
    });
    // Update AOI stream observer positions from kinematics for all subscribed clients
    std::vector<std::tuple<std::string, std::uint64_t, core::u64>> client_actors;
    {
        std::lock_guard<std::mutex> lk(ws_clients_mutex_);
        client_actors.reserve(ws_clients_.size());
        for (const auto& [cid, c] : ws_clients_) {
            if (c.is_binary_world_client && c.subscribed && c.actor_entity_id != 0) {
                client_actors.emplace_back(c.world_key, cid, c.actor_entity_id);
            }
        }
    }
    for (const auto& [wkey, cid, aid] : client_actors) {
        if (auto* sess = FindRuntimeLocked(wkey)) {
            if (const auto* st = sess->kinematics.FindActor(aid)) {
                sess->aoi_stream.UpdateClientObserver(cid, st->pos.x, st->pos.y, st->pos.z);
                sess->aoi_stream.SetClientAckedInputSeq(cid, st->last_acked_input_seq);
            }
        }
    }
}

void PlayerRuntime::ExecuteStage3OccCommit(core::u64 now_ms, bool run_10hz, core::u64 elapsed_ns) {
    std::set<std::string> active_worlds;
    {
        std::lock_guard<std::mutex> lk(ws_clients_mutex_);
        for (const auto& [_, c] : ws_clients_) {
            if (c.is_binary_world_client && c.subscribed && !c.world_key.empty()) {
                active_worlds.insert(c.world_key);
            }
        }
    }

    std::lock_guard<std::mutex> wlock(worlds_mutex_);
    VisitWorldsLocked([&](RuntimeWorld& sess) {
        auto* rt = sess.ActiveRuntime();
        if (!rt) return;

        // Causal Sync Boundary #2 (Periodic Sync & Immediate Impact Fall Flush)
        if (run_10hz && sess.kinematics.ActiveActorCount() > 0) {
            const std::size_t flushed =
                sess.kinematics.Get()->FlushScheduled(*rt,now_ms);
            if (flushed > 0) {
                PersistSessionBoundaryLocked(sess, false);
            }
        }

        if (elapsed_ns==0 || sess.execution_suspended || !sess.advancing.expired()) return;
        if (!sess.definition_session) {
            const auto rule=std::find_if(sess.rules.begin(),sess.rules.end(),[](const auto& r){return r.interval_ms!=0;});
            if (rule==sess.rules.end() || !sess.clock_error.empty()) return;
            const u64 interval=rule->interval_ms*1'000'000;
            sess.world_tick_phase+=(std::min)(elapsed_ns,(std::numeric_limits<u64>::max)()-sess.world_tick_phase);
            // Retain elapsed time when a busy frame cannot consume every boundary.
            const auto due=(std::min)(sess.world_tick_phase/interval,u64{4});
            for (u64 i=0;i<due;++i) {
                ActionRequest request;
                request.address=rt->GetAddress();
                request.rule_id=rule->rule_id;
                request.request_id=sess.next_action_req_seq++;
                const auto before=rt->Snapshot();
                sess.CaptureComputation(request.rule_id);
                const auto receipt=rt->SubmitAction(request);
                if (!receipt.Succeeded() || receipt.state!=ActionState::COMPLETED) {
                    sess.clock_error=receipt.reason.empty() ? "世界未接受自动推进" : receipt.reason;
                    ++scheduled_rule_failures_;
                    break;
                }
                const auto after=rt->Snapshot();
                RecordSnapshotTransitionLocked(sess,before,after,receipt.action_id,request.rule_id,
                                               request.actor,{},"world-clock",false);
                PersistSessionDeltaLocked(sess,before,after);
                sess.world_tick_phase-=interval;
                if (!FinishClockStepLocked(sess)) {
                    ++scheduled_rule_failures_;
                    break;
                }
            }
            if (due) PersistSessionBoundaryLocked(sess,false);
            return;
        }
        if (!sess.generic_shared || !sess.clock_error.empty()) return;
        const auto policy = sess.generic_shared->clock_policy;
        if (policy == PackageContext::ClockPolicy::MANUAL ||
            (policy == PackageContext::ClockPolicy::WHILE_SUBSCRIBED && !active_worlds.contains(sess.world_key))) return;
        const u64 rate = static_cast<u64>(sess.generic_shared->configured_tick_hz);
        constexpr u64 second_ns = 1'000'000'000;
        const auto room = (std::numeric_limits<u64>::max)() - sess.world_tick_phase;
        sess.world_tick_phase += (std::min)(elapsed_ns, room / rate) * rate;
        // Drain at most one 5 Hz rule interval per frame; retain any remaining simulation debt.
        const auto due = (std::min)(sess.world_tick_phase / second_ns, (rate + 4) / 5);
        u64 advanced = 0;
        for (; advanced < due; ++advanced) {
            auto step=AdvancePackageTickLocked(sess,scheduled_rule_ns_,scheduled_rule_calls_,scheduled_rule_failures_);
            if (step.advanced) sess.world_tick_phase-=second_ns;
            if (!step.error.empty() || !step.advanced) {
                sess.clock_error=step.error.empty()?"世界包没有推进时钟":std::move(step.error);
                if (step.advanced) ++advanced;
                break;
            }
        }
        if (advanced) {
            CompactPackageHistoryLocked(sess, rt->GetRevision());
            PersistSessionBoundaryLocked(sess, false);
        }
    });
}

void PlayerRuntime::ExecuteStage4SyncProjections() {
    std::lock_guard<std::mutex> wlock(worlds_mutex_);
    VisitWorldsLocked([&](RuntimeWorld& sess) {
        auto* rt = sess.ActiveRuntime();
        if (!rt) return;
        const auto cur_rev = rt->GetRevision();
        if (cur_rev == sess.last_stream_synced_rev && cur_rev != 0) return;

        const bool generic_projection = sess.generic_shared && sess.projection &&
            sess.generic_shared->projection.get() == sess.projection.get();
        auto snap = generic_projection ? rt->FilteredSnapshot(sess.SnapshotFilter()) : rt->Snapshot();
        if (sess.projection) {
            sess.projection->SyncFromSnapshot(snap);
        }
        // This graph has no time filter or computed weights. Only relation
        // contents affect it, even when poses or the world clock have advanced.
        const bool same_relations = sess.stream_snapshot && sess.stream_snapshot->relations == snap.relations;
        const bool graph_ready = same_relations || sess.csr_graph.BuildFromSnapshot(snap);
        if (!graph_ready) sess.csr_graph.Clear();
        if (generic_projection && sess.projection->IsSpatial()) {
            const auto& axes=sess.generic_shared->position_fields;
            if (axes[0] && axes[1]) sess.aoi_index.SyncFromSnapshot(snap,axes[0],axes[1],
                sess.projection->Dimensions()==3?axes[2]:0u);
            if (auto* motion=sess.kinematics.Get()) motion->Sync(snap,*sess.generic_shared);
        }
        OnWorldProjected(sess,snap);
        if (!graph_ready) {
            sess.stream_snapshot.reset();
            sess.last_stream_synced_rev = 0;
            return;
        }
        UpdateStreamFieldVersions(sess, snap);
        sess.last_stream_synced_rev = snap.revision;
        sess.stream_snapshot.emplace(std::move(snap));
    });
}

void PlayerRuntime::StepHostTick(core::f32 dt, bool force_world_rules) {
    std::lock_guard frame(frame_mutex_);
    StepHostFrame(dt, force_world_rules, 16'666'667);
    std::lock_guard lock(scheduler_snapshot_mutex_);
    scheduler_snapshot_ = tick_controller_.GetContext();
    last_stage_ns_ = frame_stage_ns_;
    for (std::size_t i = 0; i < total_stage_ns_.size(); ++i) total_stage_ns_[i] += frame_stage_ns_[i];
}

void PlayerRuntime::StepHostFrame(core::f32 dt, bool force_world_rules, core::u64 elapsed_ns) {
    tick_controller_.BeginFrame();
    const core::u64 tick_num = tick_controller_.GetContext().current_tick_count;
    const core::u64 now_ms = NowMonotonicMs();
    const bool run_10hz = force_world_rules || tick_controller_.ShouldRun10Hz();

    for (std::size_t i = 0; i < dag_exec_count_; ++i) {
        const auto stage_id = dag_exec_order_[i];
        const auto st0 = std::chrono::steady_clock::now();
        switch (stage_id) {
            case 0: ExecuteStage0Ingestion(now_ms); break;
            case 1: ExecuteStage1Sensory(tick_num, run_10hz); break;
            case 2: ExecuteStage2Kinematics(dt); break;
            case 3: ExecuteStage3OccCommit(now_ms, run_10hz, runtime_config_.manual_world_clock && !force_world_rules ? 0 : elapsed_ns); break;
            case 4: ExecuteStage4SyncProjections(); break;
            case 5: ExecuteStage5Broadcast(tick_num); break;
            default: break;
        }
        const auto duration_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - st0).count();
        frame_stage_ns_[stage_id] = static_cast<core::u64>(duration_ns);
        const auto stage_us = static_cast<std::uint16_t>((std::min<std::int64_t>)(65535, duration_ns / 1000));
        tick_controller_.RecordStageDuration(static_cast<external::ExecutionStage>(stage_id), stage_us);
    }
}

void PlayerRuntime::RunTickLoop() {
    auto previous = std::chrono::steady_clock::now();
    while (tick_running_.load()) {
        const auto now = std::chrono::steady_clock::now();
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - previous).count();
        previous = now;
        std::lock_guard frame(frame_mutex_);
        if (!persistence_failed_.load()) {
            try { StepHostFrame(1.0f / 60.0f, false, static_cast<core::u64>(elapsed)); }
            catch (const HostPersistenceError&) { persistence_failed_.store(true); }
        }
        if (!tick_running_.load()) break;
        (void)tick_controller_.EndFrame();
        std::lock_guard lock(scheduler_snapshot_mutex_);
        scheduler_snapshot_ = tick_controller_.GetContext();
        last_stage_ns_ = frame_stage_ns_;
        for (std::size_t i = 0; i < total_stage_ns_.size(); ++i) total_stage_ns_[i] += frame_stage_ns_[i];
    }
}

std::size_t PlayerRuntime::ActiveWorldClientCount() const {
    std::lock_guard<std::mutex> lk(ws_clients_mutex_);
    std::size_t cnt = 0;
    for (const auto& [_, c] : ws_clients_) {
        if (c.is_binary_world_client && c.subscribed) ++cnt;
    }
    return cnt;
}


} // namespace worldloom::apps
