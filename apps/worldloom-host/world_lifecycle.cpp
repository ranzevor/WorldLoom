#include "studio_extension.hpp"
#include "studio_support.hpp"
#include <worldloom/core/sha256.hpp>
#include "authoring_source.hpp"

namespace worldloom::apps {
using namespace studio_detail;

bool HostSavedCheckpoint::Read(WorldCheckpoint& result,std::string& error) const {
    WorldCheckpoint selected;
    if (archive) {
        if (archive->raw_wlc1_sha256!=content_sha256 ||
            !DataRetentionAndDisposalService::ReadDiskArchive(*archive,selected,&error)) return false;
    } else if (WorldCheckpointCodec::Decode(wlc1_bytes,&selected,&error)!=ErrorCode::SUCCESS) return false;
    if (selected.revision!=revision || selected.time!=world_time) {
        error="存档内容不属于请求的时刻和修订";
        return false;
    }
    selected.Swap(result);
    return true;
}


// Both WLC1 images become recoverable through a single atomic directory entry.
AtomicFileWriteResult WritePairDecision(const std::filesystem::path& path,
        const WorldCheckpoint& source,const WorldCheckpoint* destination,const Value& receipt) {
    std::error_code pending_error;
    if (std::filesystem::exists(path,pending_error) || pending_error)
        return {ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED};
    return WriteFileAtomically(path.string(), [&](std::ostream& output) {
        if (Member(receipt,"operation_id")) {
            std::string json,digest;
            if (SerializeCanonicalJson(receipt,json)!=JsonError::NONE || json.empty() ||
                json.size()>kWorldCheckpointJournalMaxDocumentBytes ||
                CanonicalJsonSha256Hex(receipt,digest)!=JsonError::NONE) return false;
            output<<"WorldLoom.exchange/1\n"<<(destination?2:1)<<'\n'<<digest<<'\n'<<json.size()<<'\n';
            output.write(json.data(),static_cast<std::streamsize>(json.size()));
        } else {
            if (!destination) return false;
            output<<"WorldLoom.pair/1\n";
        }
        for (const auto* boundary : {&source,destination}) {
            if (!boundary) continue;
            std::vector<u8> bytes;
            if (WorldCheckpointCodec::Encode(*boundary, &bytes) != ErrorCode::SUCCESS) return false;
            output << bytes.size() << '\n';
            output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
        return output.good();
    }, ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
}

external::WorldHttpApiResponse WorldLoomHostApp::CreateBranchLocked(HostedWorldSession& parent, const std::string& branch_id,
        const std::string& from_ckpt_id, const CommonPrincipalRef& principal,HostedWorldSession* alternative) {
    const auto& world_key = parent.world_key;
    const std::string new_key = parent.world_id + "@" + branch_id;
    if (HasInstance(new_key)) {
        return ErrorResponse(409, "branch already exists: " + new_key, "conflict");
    }
    std::uint64_t max_bseq = parent.next_branch_seq;
    for (const auto& [_, s] : worlds_) {
        if (s.world_id == parent.world_id) max_bseq = std::max(max_bseq, s.numeric_branch_id);
    }
    for (const auto& [_,s]:unloaded_)
        if (s.world_id==parent.world_id) max_bseq=(std::max)(max_bseq,s.numeric_branch_id);
    for (const auto& item:unavailable_) {
        const auto& descriptor=item.second.first;
        std::uint64_t id{},branch{};
        if (ReadU64Any(descriptor,"numeric_world_id",id) && id==parent.numeric_world_id &&
            ReadU64Any(descriptor,"numeric_branch_id",branch)) max_bseq=std::max(max_bseq,branch);
    }
    if (max_bseq==UINT64_MAX) return ErrorResponse(409,"分支编号已用尽","conflict");
    const std::uint64_t new_num_bid = max_bseq + 1ULL;

    HostedWorldSession child;
    child.world_key = new_key;
    child.world_id = parent.world_id;
    child.branch_id = branch_id;
    child.parent_branch = parent.branch_id;
    child.template_id = parent.template_id;
    child.package_id = parent.package_id;
    child.package_content_id = parent.package_content_id;
    child.dependency_lock = parent.dependency_lock;
    child.package_params = parent.package_params;
    child.domain = parent.domain;
    child.domain_label = parent.domain_label;
    child.title = parent.title;
    child.summary = parent.summary;
    child.numeric_world_id = parent.numeric_world_id;
    child.numeric_branch_id = new_num_bid;
    child.next_branch_seq = new_num_bid;
    child.next_action_req_seq = parent.next_action_req_seq;
    child.execution_suspended=parent.execution_suspended;
    child.world_tick_phase=parent.world_tick_phase;
    child.categories = parent.categories;
    child.relation_types = parent.relation_types;
    child.field_defs = parent.field_defs;
    child.entity_labels = parent.entity_labels;
    child.rules = parent.rules;
    child.action_terms=alternative ? alternative->action_terms : parent.action_terms;
    if (alternative) child.next_action_req_seq=alternative->next_action_req_seq;
    child.gameplay = parent.gameplay;
    child.views = parent.views;
    child.native_extensions=parent.native_extensions;
    child.application = parent.application;
    std::string opening_error;
    Value fork_source_body;
    if (authoring_source::ResolveWorld(parent,wb_,package_loader_,fork_source_body,opening_error)) {
        child.fork_definition=authoring::DefinitionId(fork_source_body);
        child.authored_opening=std::move(fork_source_body);
    } else child.authored_opening=parent.authored_opening;
    child.workbench_release_ref=parent.workbench_release_ref;
    child.adopted_release=parent.adopted_release;
    child.rule_bridge = parent.rule_bridge ? parent.rule_bridge->Clone() : std::make_shared<HostRuleRuntimeBridge>();
    child.subsystems = std::make_unique<HostWorldDomainSubsystems>();
    if (from_ckpt_id.empty() && !alternative) {
        child.last_turn=parent.last_turn;
        child.role_activity=parent.role_activity;
        if (parent.subsystems) child.subsystems->CopyCognition(*parent.subsystems);
    }
    if (alternative) {
        child.authored_opening=alternative->authored_opening;
        child.workbench_release_ref=alternative->workbench_release_ref;
        child.adopted_release=alternative->adopted_release;
        child.last_turn=alternative->last_turn;
        child.role_activity=alternative->role_activity;
        child.title=alternative->title;
        child.summary=alternative->summary;
        child.categories=alternative->categories;
        child.relation_types=alternative->relation_types;
        child.field_defs=alternative->field_defs;
        child.entity_labels=alternative->entity_labels;
        child.rules=alternative->rules;
        child.gameplay=alternative->gameplay;
        child.views=alternative->views;
        child.native_extensions=alternative->native_extensions;
        child.application=alternative->application;
        if (alternative->rule_bridge) child.rule_bridge=alternative->rule_bridge->Clone();
        if (alternative->subsystems)
            child.subsystems->CopyCognition(*alternative->subsystems);
    }

    std::string ferr;
    auto source_revision = parent.ActiveRuntime()->GetRevision();
    if (alternative || !from_ckpt_id.empty() || parent.definition_session) {
        WorldCheckpoint cp;
        auto* fork_source = parent.ActiveRuntime();
        std::unique_ptr<WorldRuntime> historical;
        if (alternative) fork_source=alternative->ActiveRuntime();
        else if (!from_ckpt_id.empty()) {
            const auto saved = std::find_if(parent.checkpoints.begin(), parent.checkpoints.end(),
                [&](const HostSavedCheckpoint& ck) { return ck.checkpoint_id == from_ckpt_id; });
            if (saved == parent.checkpoints.end()) return ErrorResponse(404, "checkpoint not found: " + from_ckpt_id, "not_found");
            if (!saved->Read(cp,ferr))
                return ErrorResponse(500, "checkpoint decode failed: " + ferr);
            const auto branch_number=child.numeric_branch_id;
            child.numeric_branch_id=parent.numeric_branch_id;
            if (!authoring::BindHistory(child,*saved,cp,ferr))
                return ErrorResponse(409,"无法读取分支来源 "+ferr,"checkpoint_conflict");
            child.numeric_branch_id=branch_number;
            if (!parent.definition_session) {
                if (!authoring::InstallRuntime(package_loader_,child,cp,ferr))
                    return ErrorResponse(409,"无法恢复检查点的行动约定 "+ferr,"action_conflict");
                historical=std::move(child.runtime);
            } else if (fork_source->ReinstantiateFromCheckpoint(cp,&historical,&ferr)!=ErrorCode::SUCCESS)
                return ErrorResponse(400,"checkpoint installation failed: "+ferr);
            fork_source=historical.get();
        } else {
            auto* rt = parent.ActiveRuntime();
            if (parent.kinematics.FlushAllDirtyPosesToRuntime(*rt, NowMonotonicMs()) > 0)
                PersistSessionBoundaryLocked(parent);
        }
        source_revision = fork_source->GetRevision();
        if (fork_source->ExportCheckpointForBranch({parent.numeric_world_id, new_num_bid}, &cp, &ferr) != ErrorCode::SUCCESS)
            return ErrorResponse(400, "branch from checkpoint failed: " + ferr);
        if (!authoring::InstallRuntime(package_loader_, child, cp, ferr))
            return ErrorResponse(400, "branch from checkpoint failed: " + ferr);
    } else {
        WorldCheckpoint branch;
        if (parent.runtime->ExportCheckpointForBranch({parent.numeric_world_id,new_num_bid},&branch,&ferr)!=ErrorCode::SUCCESS ||
            !authoring::InstallRuntime(package_loader_,child,branch,ferr))
            return ErrorResponse(400,"无法从当前边界创建分支 "+ferr,"branch_rules_failed");
    }

    if (child.rule_bridge) child.rule_bridge->controlled.clear();
    auto* child_runtime = child.ActiveRuntime();
    const auto& events=alternative ? alternative->event_audits : parent.event_audits;
    child.event_audits.insert(events.begin(),events.upper_bound(child_runtime->GetRevision()));
    child.subsystems->delivery.BindWorldRuntime(child_runtime);
    pagination_svc_.BindWorldRuntime(new_key, child_runtime);
    ext_wb_.Branches().BindLiveWorldRuntime(new_key, child_runtime);
    (void)branch_tree_.ForkBranch(*parent.ActiveRuntime(), new_num_bid);
    parent.next_branch_seq = new_num_bid;
    OpenDurableStoreLocked(child);
    AppendAuditEntryLocked(
        observability::AuditOpcode::OP_CREATOR_SPAWN_CLASS,
        static_cast<u64>(std::max<WorldTime>(0, child_runtime->GetWorldTime())),
        SubjectToAuditGuid(principal.subject),
        "fork_branch:" + world_key + "->" + new_key);

    const auto csnap = child_runtime->Snapshot();
    wb_.Policies().SetScopeParent("instance:"+new_key,"world:"+parent.world_id);
    worlds_.emplace(new_key, std::move(child));

    Value::Object out;
    common_detail::PutField(out, "ok", Value{true});
    common_detail::PutField(out, "world_key", Value{new_key});
    common_detail::PutField(out, "branch_id", Value{branch_id});
    common_detail::PutField(out, "parent_key", Value{world_key});
    common_detail::PutField(out, "source_revision", MakeDecimalU64(source_revision));
    common_detail::PutField(out, "world_time", MakeDecimalI64(csnap.time));
    common_detail::PutField(out, "from_checkpoint_id", Value{from_ckpt_id});
    common_detail::PutField(out, "revision", MakeDecimalU64(csnap.revision));
    EmitStudioEvent("world_branched", common_detail::MakeObject(out));
    return JsonResponse(200, common_detail::MakeObject(std::move(out)));
}

external::WorldHttpApiResponse WorldLoomHostApp::CoordinateActionLocked(RuntimeWorld& source, u64 actor_id,
        const std::string& bound_player_name, const Value& payload_doc, const Value& doc, const CommonPrincipalRef& principal,
        ActionReceipt* source_debit) {
    auto* sess = FindWorldSessionByKey(worlds_, source.world_key);
    if (sess != &source) return ErrorResponse(409, "当前游戏已切换", "session_changed");
    const auto* editor=Editor(source);
    if (!editor || !editor->coordinate) return ErrorResponse(400,"作品没有声明跨世界操作");
    WorldOperation operation{*sess,actor_id,bound_player_name,payload_doc,doc,principal,source_debit,
        config_.data_dir,persistence_failed_,
        [&](const std::string& key){return FindWorldSessionByKey(worlds_,key);},
        [&](const HostedWorldSession& world){return CanAccessHostedWorld(principal,world,"world:interact");},
        [&](HostedWorldSession& world){PersistSessionBoundaryLocked(world);},
        [&](const WorldRuntime* runtime){return ext_wb_.Lifecycle().GetWorldRuntime()==runtime;},
        [&](HostedWorldSession& world,bool bound){RebindRestoredRuntimeLocked(world,bound);},
        [&](HostedWorldSession& world,const WorldSnapshot& before,const WorldSnapshot& after) {
            PersistSessionDeltaLocked(world,before,after);
        },
        [&](const std::string& entry){
            AppendAuditEntryLocked(observability::AuditOpcode::OP_SYSTEM_CONFIG_MUT,
                static_cast<u64>(std::max<WorldTime>(0,source.ActiveRuntime()->GetWorldTime())),
                SubjectToAuditGuid(principal.subject),entry);
        }};
    return editor->coordinate(operation);
}

external::WorldHttpApiResponse WorldLoomHostApp::CreateCheckpointLocked(HostedWorldSession& sess, const std::string& label) {
    const auto& world_key = sess.world_key;
    auto* rt = sess.ActiveRuntime();
    // Causal Sync Boundary #4: flush dirty kinematic poses before manual checkpoint
    if (sess.kinematics.FlushAllDirtyPosesToRuntime(*rt, NowMonotonicMs()) > 0) {
        PersistSessionBoundaryLocked(sess);
    }
    const auto cp = rt->ExportCheckpoint();
    std::vector<u8> bytes;
    std::string cerr;
    if (WorldCheckpointCodec::Encode(cp, &bytes, &cerr) != ErrorCode::SUCCESS) {
        return ErrorResponse(500, "checkpoint encode failed: " + cerr, "internal_error");
    }
    if (sess.durable_store && sess.durable_store->IsOpen() &&
        sess.durable_store->RotateCheckpoint(cp, &cerr) != ErrorCode::SUCCESS)
        return ErrorResponse(500, "failed to persist checkpoint: " + cerr, "internal_error");
    HostSavedCheckpoint rec;
    rec.checkpoint_id = "ckpt-" + std::to_string(++sess.next_ckpt_seq);
    rec.label = label;
    rec.revision = cp.revision;
    rec.world_time = cp.time;
    rec.content_sha256 = Sha256::HashPrefixedHex(std::span<const u8>(bytes.data(), bytes.size()));
    rec.wlc1_bytes = std::move(bytes);
    rec.action_terms=sess.SaveActionTerms(true);
    rec.release=sess.ActiveRelease();
    rec.tick_phase=sess.world_tick_phase;
    rec.seats=sess.play_seats;
    rec.turns=sess.last_turn;
    rec.role_activity=sess.role_activity;
    if (sess.subsystems) rec.cognition=sess.subsystems->SerializeCognitionPersistence(false);
    if (std::holds_alternative<Value::Object>(sess.authored_opening.data)) {
        rec.definition_id=authoring::DefinitionId(sess.authored_opening);
        if (rec.definition_id.empty()) return ErrorResponse(409,"无法引用当前世界定义","definition_unavailable");
        const auto version=std::find_if(sess.checkpoints.begin(),sess.checkpoints.end(),[&](const auto& item) {
            return item.definition_id==rec.definition_id && item.definition;
        });
        rec.definition=version==sess.checkpoints.end()?std::make_shared<const Value>(sess.authored_opening):version->definition;
    }

    Value::Object out;
    common_detail::PutField(out, "ok", Value{true});
    common_detail::PutField(out, "world_key", Value{world_key});
    common_detail::PutField(out, "checkpoint_id", Value{rec.checkpoint_id});
    if (rec.definition) out.emplace_back("definition_id",Value(rec.definition_id));
    common_detail::PutField(out, "label", Value{rec.label});
    common_detail::PutField(out, "revision", MakeDecimalU64(rec.revision));
    common_detail::PutField(out, "world_time", MakeDecimalI64(rec.world_time));
    common_detail::PutField(out, "byte_count", MakeDecimalU64(rec.wlc1_bytes.size()));
    common_detail::PutField(out, "content_sha256", Value{rec.content_sha256});
    sess.checkpoints.push_back(std::move(rec));
    EmitStudioEvent("world_checkpointed", common_detail::MakeObject(out));
    return JsonResponse(200, common_detail::MakeObject(std::move(out)));
}

external::WorldHttpApiResponse WorldLoomHostApp::RestoreCheckpointLocked(HostedWorldSession& sess, const HostSavedCheckpoint& checkpoint) {
    const auto& world_key = sess.world_key;
    WorldCheckpoint cp;
    std::string derr;
    if (!checkpoint.Read(cp,derr)) {
        return ErrorResponse(500, "checkpoint decode failed: " + derr, "internal_error");
    }
    std::string rerr;
    auto experiences=std::make_unique<HostWorldDomainSubsystems>();
    if (std::holds_alternative<Value::Object>(checkpoint.cognition.data) &&
        !experiences->RestoreCognitionPersistence(checkpoint.cognition))
        return ErrorResponse(409,"存档的角色记忆无法还原","checkpoint_conflict");
    const bool lifecycle_bound = ext_wb_.Lifecycle().GetWorldRuntime() == sess.ActiveRuntime();
    if (checkpoint.definition && authoring::DefinitionId(sess.authored_opening)!=checkpoint.definition_id)
        return ErrorResponse(409,"存档的世界定义与当前作品不同，请从该存档建立分支","checkpoint_definition_changed");
    if (sess.subsystems) {
        for (const auto& [id,_]:sess.subsystems->control_handoff.Bindings()) {
            u64 number{};
            if (!core::ParseJsonInteger(id,number) || !cp.entities.contains(PersistentIdentity{number}) ||
                population::Retired(cp.entities.at(PersistentIdentity{number})))
                return ErrorResponse(409,"存档不含已绑定的对象，请先释放对应控制","checkpoint_control_conflict");
        }
    }
    if (sess.definition_session) {
        if (!RestorePackageInstance(package_loader_, sess, cp, rerr, true))
            return ErrorResponse(400, "checkpoint restore failed: " + rerr);
    } else {
        auto candidate=authoring::Isolate(sess);
        if (!candidate->ReadActionTerms(checkpoint.action_terms) ||
            !authoring::InstallRuntime(package_loader_,*candidate,cp,rerr))
            return ErrorResponse(409,"恢复检查点失败 "+rerr,"checkpoint_conflict");
        if (sess.durable_store && sess.durable_store->IsOpen() &&
            sess.durable_store->RotateCheckpoint(cp, &rerr) != ErrorCode::SUCCESS)
            return ErrorResponse(500, "failed to persist restored checkpoint: " + rerr);
        sess.runtime=std::move(candidate->runtime);
        sess.rule_bridge=std::move(candidate->rule_bridge);
        sess.action_terms=std::move(candidate->action_terms);
        sess.next_action_req_seq=candidate->next_action_req_seq;
    }
    auto* rt = sess.ActiveRuntime();
    sess.event_audits.erase(sess.event_audits.upper_bound(rt->GetRevision()),sess.event_audits.end());
    if (sess.subsystems) sess.subsystems->control_handoff.DiscardIntents();
    sess.DropApprovals("expired");
    sess.last_turn=checkpoint.turns;
    sess.role_activity=checkpoint.role_activity;
    sess.world_tick_phase=checkpoint.tick_phase;
    if (sess.subsystems) sess.subsystems->TakeCognition(*experiences);
    RebindRestoredRuntimeLocked(sess, lifecycle_bound);
    sess.last_stream_synced_rev = 0;
    sess.stream_snapshot.reset();
    sess.last_audio_event_seq = 0;
    std::vector<u64> resubscribe;
    {
        std::lock_guard<std::mutex> lock_clients(ws_clients_mutex_);
        for (auto& [conn, client] : ws_clients_) {
            if (!client.subscribed || client.world_key != world_key) continue;
            sess.kinematics.DetachActor(client.actor_entity_id);
            sess.aoi_stream.RemoveClient(conn);
            client.subscribed = false;
            client.actor_entity_id = 0;
            client.pending_events.clear();
            resubscribe.push_back(conn);
        }
        std::erase_if(pending_ws_commands_, [&](const PendingWsCommand& cmd) {
            return std::find(resubscribe.begin(), resubscribe.end(), cmd.conn_id) != resubscribe.end();
        });
    }
    for (const auto conn : resubscribe)
        (void)server_.SendToClient(conn, R"({"type":"world_restored"})");
    const auto snap = rt->Snapshot();
    Value::Object out;
    common_detail::PutField(out, "ok", Value{true});
    common_detail::PutField(out, "world_key", Value{world_key});
    common_detail::PutField(out, "checkpoint_id", Value{checkpoint.checkpoint_id});
    common_detail::PutField(out, "revision", MakeDecimalU64(snap.revision));
    common_detail::PutField(out, "world_time", MakeDecimalI64(snap.time));
    WakeReaders(sess.world_key,sess.ActiveRuntime()->GetRevision(),sess.ActiveRuntime()->GetWorldTime());
    EmitStudioEvent("world_restored", common_detail::MakeObject(out));
    return JsonResponse(200, common_detail::MakeObject(std::move(out)));
}

void WorldLoomHostApp::RebindRestoredRuntimeLocked(HostedWorldSession& sess, bool lifecycle_bound) {
    auto* runtime = sess.ActiveRuntime();
    if (sess.runtime) {
        population::Synchronize(sess,runtime->Snapshot());
        SyncSessionBridgeLocked(sess);
    }
    if (sess.subsystems) sess.subsystems->control_handoff.DiscardIntents();
    if (sess.subsystems) sess.subsystems->delivery.BindWorldRuntime(runtime,{},0,true);
    const auto first_entity = sess.entity_labels.empty() ? PersistentIdentity{} : sess.entity_labels.begin()->first;
    const auto first_field = sess.field_defs.empty() ? 1u : sess.field_defs.begin()->first;
    pagination_svc_.BindWorldRuntime(sess.world_key, runtime, first_entity, first_field,
                                     sess.definition_session ? sess.package_id : sess.template_id, true);
    ext_wb_.Branches().BindLiveWorldRuntime(sess.world_key, runtime);
    if (lifecycle_bound) ext_wb_.Lifecycle().BindLiveWorldRuntime(runtime);
}


} // namespace worldloom::apps
