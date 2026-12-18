#include "studio_support.hpp"
#include "authoring_trial.hpp"

#include <algorithm>
#include <set>
#include <utility>

namespace worldloom::apps {
using namespace studio_detail;

bool StoredInstance::Read(WorldCheckpoint& cp,std::string& error) const {
    if (!image.empty()) return WorldCheckpointCodec::Decode(image,&cp,&error)==ErrorCode::SUCCESS;
    if (directory.empty()) {error="找不到该实例的存储位置";return false;}
    WorldDurableStore store;
    WorldDurableRecoveryReport report;
    std::vector<WorldWalDeltaRecord> tail;
    if (store.Open(directory,&error)!=ErrorCode::SUCCESS ||
        store.Recover(cp,tail,&report,&error)!=ErrorCode::SUCCESS || !report.has_checkpoint) return false;
    if (!tail.empty()) {error="已卸载实例的存储边界在卸载后发生变化";return false;}
    return true;
}

void HostedWorldSession::ReleaseEngine() {
    if (subsystems) subsystems->delivery.BindWorldRuntime(nullptr,{},0,true);
    aoi_stream=external::WorldAoiStreamEngine{};
    aoi_index=external::ChunkedSpatialAoiIndex{};
    kinematics=MotionSession{};play=nullptr;
    csr_graph=RelationCsrGraph{};
    stream_snapshot.reset();
    stream_field_versions.clear();
    last_stream_synced_rev=0;
    stream_field_generation=0;
    last_audio_event_seq=0;
    enabled_tick_rules.clear();
    extension_schedule.clear();
    projection.reset();
    generic_shared.reset();
    definition_session.reset();
    runtime.reset();
    loaded_workers.clear();
    loaded_wasm_modules.clear();
    loaded_native_libs.clear();
    durable_store.reset();
    execution_suspended=true;
}

void WorldLoomHostApp::UnbindRuntimeLocked(HostedWorldSession& session) {
    const auto* runtime=session.ActiveRuntime();
    if (!runtime) return;
    pagination_svc_.UnbindWorldRuntime(session.world_key);
    ext_wb_.Branches().UnbindLiveWorldRuntime(session.world_key);
    if (ext_wb_.Lifecycle().GetWorldRuntime()==runtime) ext_wb_.Lifecycle().BindLiveWorldRuntime(nullptr);
    mcp_bridge_.UnregisterKernelEventSource(session.world_key);
    ResetWorldPlayControlsLocked(session.world_key);
}

bool WorldLoomHostApp::UnloadWorldLocked(HostedWorldSession& session,const std::string& stage,
        bool disconnect,std::size_t& detached,std::string& error) {
    auto* runtime=session.ActiveRuntime();
    if (!runtime || session.stored || !session.advancing.expired()) {
        error="该实例正在推进或已经卸载";
        return false;
    }
    std::set<u64> connected;
    {
        std::lock_guard guard(ws_clients_mutex_);
        for (const auto& [connection,client]:ws_clients_)
            if (client.world_key==session.world_key && client.subscribed) connected.insert(connection);
    }
    if (!connected.empty() && !disconnect) {
        error="仍有 "+std::to_string(connected.size())+" 个客户端，等待离开或明确断开后卸载";
        return false;
    }
    if (session.kinematics.FlushAllDirtyPosesToRuntime(*runtime,NowMonotonicMs()))
        PersistSessionBoundaryLocked(session,true);
    if (session.subsystems) (void)session.subsystems->delivery.SyncFromWorldRuntime();
    StoredInstance state;
    state.stage=stage;
    state.revision=runtime->GetRevision();
    state.time=runtime->GetWorldTime();
    const auto checkpoint=runtime->ExportCheckpoint();
    state.entities=checkpoint.entities.size();
    if (session.durable_store) {
        if (session.durable_store->WaitForBoundaries(&error)!=ErrorCode::SUCCESS ||
            session.durable_store->RotateCheckpoint(checkpoint,&error)!=ErrorCode::SUCCESS) return false;
        state.directory=session.durable_store->WorldDir();
    } else if (WorldCheckpointCodec::Encode(checkpoint,&state.image,&error)!=ErrorCode::SUCCESS) return false;
    {
        std::lock_guard guard(ws_clients_mutex_);
        for (const auto connection:connected) {
            const auto it=ws_clients_.find(connection);
            if (it==ws_clients_.end() || it->second.world_key!=session.world_key) continue;
            auto& client=it->second;
            client.subscribed=false;
            client.actor_entity_id=0;
            client.pending_events.clear();
        }
        std::erase_if(pending_ws_commands_,[&](const auto& cmd){return connected.contains(cmd.conn_id);});
    }
    detached=connected.size();
    for (const auto connection:connected)
        (void)server_.SendToClient(connection,R"({"type":"world_unloaded"})");
    const auto key=session.world_key;
    UnbindRuntimeLocked(session);
    trials_.erase(key);
    session.stored=std::move(state);
    session.ReleaseEngine();
    unloaded_.insert(worlds_.extract(key));
    return true;
}

bool WorldLoomHostApp::LoadWorldLocked(HostedWorldSession& session,bool suspend,std::string& error) {
    if (!session.stored || worlds_.contains(session.world_key)) {error="该实例已装载";return false;}
    WorldCheckpoint checkpoint;
    const auto& state=*session.stored;
    if (!state.Read(checkpoint,error)) return false;
    const auto key=session.world_key;
    if (checkpoint.address!=WorldAddress{session.numeric_world_id,session.numeric_branch_id}) {
        error="存储边界与所选实例不匹配";
        return false;
    }
    if (session.package_id.empty()) SyncSessionBridgeLocked(session);
    if (!authoring::InstallRuntime(package_loader_,session,checkpoint,error)) {
        session.ReleaseEngine();
        return false;
    }
    auto* runtime=session.ActiveRuntime();
    if (!runtime || runtime->GetRevision()!=state.revision || runtime->GetWorldTime()!=state.time ||
        (session.runtime && session.rule_bridge && !session.rule_bridge->AcceptState(*session.runtime,error)) ||
        !session.AcceptsDefinition(session,error)) {
        session.ReleaseEngine();
        if (error.empty()) error="保存的时刻或修订已改变";
        return false;
    }
    if (!state.directory.empty()) {
        auto store=std::make_unique<WorldDurableStore>();
        if (store->Open(state.directory,&error)!=ErrorCode::SUCCESS) {session.ReleaseEngine();return false;}
        session.durable_store=std::move(store);
    } else if (!config_.data_dir.empty()) OpenDurableStoreLocked(session);
    session.execution_suspended=suspend;
    if (!suspend) session.clock_error.clear();
    session.stored.reset();
    worlds_.insert(unloaded_.extract(key));
    RebindRestoredRuntimeLocked(session,false);
    return true;
}

std::optional<CommonToolResult> WorldLoomHostApp::ManageInstance(std::string_view tool,
        const CommonRequestContext& context,const CommonPrincipalRef& principal,const Value& input,
        const CommonResourceRef* operation,const std::shared_ptr<std::atomic_bool>& cancellation) {
    const auto& scope=context.scope;
    if (!scope.world) return std::nullopt;
    const auto& target=*scope.world;
    const auto reject=[&](ServiceErrorCode code,std::string reason) {
        CommonToolResult result;
        result.error=CommonServiceError::Make(code,"execute",std::move(reason),{target});
        return result;
    };
    const auto key=ScopedWorldKey(config_.authority,target,scope);
    if (!key) return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"世界、分支和实例不匹配");
    const bool read=tool=="worldloom_get_world_runtime";
    const bool manage=tool=="worldloom_set_world_execution";
    std::unique_lock storage(storage_mutex_,std::defer_lock);
    if (manage) storage.lock();
    std::unique_lock guard(worlds_mutex_);
    const bool cold=unloaded_.contains(*key);
    if (!cold && !worlds_.contains(*key)) {
        if (!scope.instance && !scope.branch) return std::nullopt;
        return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"找不到所选实例");
    }
    auto& session=cold?unloaded_.at(*key):worlds_.at(*key);
    const auto* runtime=session.ActiveRuntime();
    if (!runtime && !session.stored) return reject(ServiceErrorCode::WL_EXECUTION_FAILED,"实例尚未就绪");
    CommonResourceRef world;
    std::string instance;
    if ((Member(input,"world") && (!common_detail::ReadStruct(input,"world",world) || world!=target)) ||
        (Member(input,"instance_id") && (!common_detail::ReadString(input,"instance_id",instance) || instance!=*key)))
        return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"输入与作用范围不一致");
    if (!CanAccessHostedWorld(principal,session,read ? "runtime:read" : manage ? "runtime:manage" : "runtime:advance") ||
        (!read && wb_.Authorization().ProposalsOnly(principal))) return reject(ServiceErrorCode::WL_AUTH_DENIED,"当前身份无权管理实例");
    const auto revision=cold?session.stored->revision:runtime->GetRevision();
    for (const auto& expected:context.expected) {
        if (expected.resource!=target && (!scope.instance || expected.resource!=*scope.instance)) continue;
        if (expected.revision!=FormatRevisionU64(revision))
            return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"实例已变化，请重新读取修订");
    }
    if (!read && !manage) {
        if (cold) return reject(ServiceErrorCode::WL_RULE_REJECTED,"请先装载所选世界实例");
        if (!operation) return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"请求缺少推进操作标识");
        return AdvanceRequested(context,principal,input,*operation,cancellation,*key,guard);
    }
    const auto previous=session.Stage();
    std::size_t detached{};
    if (manage) {
        std::string stage,prior;
        bool confirmed=false,disconnect=false;
        if (!common_detail::ReadString(input,"stage",stage) ||
            (stage!="active" && stage!="suspended" && stage!="unloaded" && stage!="archived") ||
            (Member(input,"disconnect") && !common_detail::ReadBool(input,"disconnect",disconnect)))
            return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"请选择运行、暂停、卸载或归档");
        if (Member(input,"expected_stage") &&
            (!common_detail::ReadString(input,"expected_stage",prior) || prior!=previous))
            return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"执行状态已经改变");
        const bool parking=stage=="unloaded" || stage=="archived";
        if ((parking || previous=="archived") && (!common_detail::ReadBool(input,"confirm",confirmed) || !confirmed))
            return reject(ServiceErrorCode::WL_RULE_REJECTED,"需要明确确认卸载、归档或重新打开归档");
        std::string error;
        if (parking) {
            if (cold) session.stored->stage=stage;
            else if (!UnloadWorldLocked(session,stage,disconnect,detached,error))
                return reject(ServiceErrorCode::WL_RULE_REJECTED,error);
        } else if (cold) {
            if (!LoadWorldLocked(session,stage=="suspended",error))
                return reject(ServiceErrorCode::WL_EXECUTION_FAILED,error);
        } else {
            session.execution_suspended=stage=="suspended";
            if (!session.execution_suspended) session.clock_error.clear();
        }
    }
    runtime=session.ActiveRuntime();
    const auto* stored=session.stored?&*session.stored:nullptr;
    std::size_t connections{};
    {
        std::lock_guard lock(ws_clients_mutex_);
        for (const auto& [_,client]:ws_clients_) if (client.subscribed && client.world_key==*key) ++connections;
    }
    Value::Object body{{"world",target.ToValue()},{"instance_id",Value(*key)},{"stage",Value(session.Stage())},
        {"resident",Value(!stored)},{"advancing",Value(!session.advancing.expired())},
        {"revision",Value(FormatRevisionU64(stored?stored->revision:runtime->GetRevision()))},
        {"world_time",Value(std::to_string(stored?stored->time:runtime->GetWorldTime()))},
        {"entity_count",Value(std::to_string(stored?stored->entities:runtime->Snapshot().entities.size()))},
        {"clients",MakeDecimalU64(connections)},{"storage",Value(config_.data_dir.empty()?"memory":"durable")}};
    if (!session.package_id.empty()) body.emplace_back("tick_interval",Value("1"));
    else for (const auto& rule:session.rules) if (rule.IsAdvance() && rule.advance_time_delta>0)
        body.emplace_back("tick_interval",Value(std::to_string(rule.advance_time_delta)));
    if (!session.clock_error.empty()) body.emplace_back("clock_error",Value(session.clock_error));
    if (manage) {
        if (session.Stage()!=previous) WakeReaders(*key,stored?stored->revision:runtime->GetRevision(),
                                         stored?stored->time:runtime->GetWorldTime());
        body.emplace_back("previous_stage",Value(previous));
        body.emplace_back("disconnected",MakeDecimalU64(detached));
        guard.unlock();
        std::string error;
        if (!config_.data_dir.empty() && !SaveWithStorageLock(config_.data_dir,&error)) {
            persistence_failed_.store(true);
            return reject(ServiceErrorCode::WL_RESULT_UNKNOWN,"运行状态已切换，存储未完成。"+error);
        }
        EmitStudioEvent("world_execution",Value(body));
    }
    CommonToolResult result;
    result.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),Value(std::move(body))};
    return result;
}

} // namespace worldloom::apps
