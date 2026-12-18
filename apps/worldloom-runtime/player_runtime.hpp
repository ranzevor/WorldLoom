#pragma once

#include "world_session.hpp"
#include <worldloom/sdk/v1/play.hpp>

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/external/master_tick_scheduler.hpp>
#include <worldloom/external/mcp_bridge_service.hpp>
#include <worldloom/external/quadtree_aoi.hpp>
#include <worldloom/external/world_http_ws_server.hpp>
#include <worldloom/external/world_stream_protocol.hpp>
#include <worldloom/kernel/csr_graph.hpp>
#include <worldloom/kernel/wal_persistence.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/package/definition_runtime.hpp>
#include <worldloom/package/evolution_and_solver_service.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/sensory/acoustic_decay.hpp>
#include <worldloom/sensory/world_observation_bridge.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace worldloom::apps {
struct RuntimeConfig {
    std::string authority{"worldloom.local"};
    std::filesystem::path data_dir;
    bool manual_world_clock{};
};

using core::CurrentIso8601Utc;
[[nodiscard]] core::Value ClientValue(const kernel::PropertyValue& value);

struct PlayDelegation;
struct CompanionPass {
    using Clock=std::chrono::steady_clock;
    core::CommonPrincipalRef player;
    std::string id,world,label,role;
    core::u64 actor{};
    Clock::time_point until{};
    bool action{},revoked{};
    [[nodiscard]] std::string Prefix() const {return "pass-"+id+"/";}
};

struct PlayerHistory {
    struct Outcome {
        std::string id,digest,subject,revision,summary;
        core::Value::Object data;
    };
    std::map<std::string,std::string> web_profiles;
    std::map<std::string,std::deque<Outcome>> outcomes;
    std::map<std::string,std::shared_ptr<PlayDelegation>> assignments;
    [[nodiscard]] const Outcome* Find(const std::string& owner,std::string_view id) const;
    void Record(const std::string& owner,Outcome outcome);
    static bool OutcomeField(std::string_view name);
    void Reconcile(core::u64 revision);
    void Save(core::Value::Object& destination) const;
    [[nodiscard]] bool Restore(const core::Value& state);
};

struct RuntimeWorld {
    package::native::Dependencies native_extensions;
    std::string world_key{};
    std::string world_id{};
    std::string branch_id{"main"};
    std::string package_id{};
    std::string package_content_id{};
    std::optional<std::map<std::string, std::string>> dependency_lock{};
    core::Value package_params{core::Value::Object{}};
    std::string domain{"custom"};
    std::string domain_label{"自定义通用世界"};
    std::string title{};
    std::string summary{};
    std::uint64_t next_action_req_seq{1};

    std::map<core::u64, HostRelationTypeSpec> relation_types{};
    std::map<core::u32, HostFieldSchemaSpec> field_defs{};
    std::map<kernel::PersistentIdentity, HostEntityLabelSpec> entity_labels{};
    std::vector<HostRuleSpec> rules{};
    using ActionTerms=std::map<kernel::ActionId,std::shared_ptr<const HostRuleSpec>>;
    ActionTerms action_terms{};
    [[nodiscard]] core::Value SaveActionTerms(bool all_active=false) const;
    [[nodiscard]] bool ReadActionTerms(const core::Value& data);
    void BindActionTerms(const kernel::WorldCheckpoint& cp,kernel::WorldRuntimeInstallation& installation) const;
    void ReleaseFinishedTerms();
    [[nodiscard]] const HostRuleSpec* PendingRule(const kernel::ActiveLongAction& action) const;
    std::shared_ptr<const blueprint_play::Definition> gameplay{};
    core::Value::Array views{};
    core::Value application{};
    std::map<std::string,core::Value::Array> presentation_events{};
    // The principal owns one player seat and, optionally, one independent teammate.
    using Seat=std::pair<std::string,bool>;
    std::map<Seat,std::string> play_seats{};
    PlayerHistory player_history{};
    std::map<std::string,core::Value> role_activity{};
    struct RoleSignal {
        kernel::RuleId rule{};
        kernel::ActionId action{};
        core::u64 actor{},target{};
        std::string phase;
    };
    std::vector<RoleSignal> role_signals;
    bool resolving_roles{};
    struct Approval {
        std::string id,role;
        core::u64 actor{},revision{};
        core::Value command;
        bool delegated{};
        std::string assignment{};
        std::shared_ptr<CompanionPass> ticket{};
        std::string request{},directive{};
        core::u64 cost{};
        bool direct_last{};
    };
    void FinishApproval(const Seat& voter,const Approval& vote,std::string_view disposition,
                        const kernel::ActionReceipt* result=nullptr);
    void DropApproval(const Seat& voter,std::string_view reason);
    void DropApprovals(std::string_view reason);
    std::map<Seat,Approval> votes{};
    std::map<core::u64,std::string> last_turn{};

    std::map<core::u64, HostEventAuditRecord> event_audits{};

    void CaptureComputation(kernel::RuleId rule_id,kernel::ActionId action_id=0) {
        if (!rule_bridge) return;
        rule_bridge->model_trace.reset();
        const auto reads=[](const HostRuleSpec& rule) {
            return rule.calculation || !rule.population_changes.empty() || !rule.ops.empty() ||
                rule.arguments.Writes() || rule.cost_field_id || !rule.links.empty();
        };
        if (const auto pinned=action_terms.find(action_id);pinned!=action_terms.end()) {
            if (reads(*pinned->second)) rule_bridge->model_trace.emplace();
            return;
        }
        for (const auto& rule:rules) if (rule.rule_id==rule_id && reads(rule)) {
            rule_bridge->model_trace.emplace();
            break;
        }
    }


    std::shared_ptr<HostRuleRuntimeBridge> rule_bridge{};
    std::unique_ptr<HostWorldDomainSubsystems> subsystems{};
    std::unique_ptr<kernel::WorldRuntime> runtime{};
    std::unique_ptr<package::DefinitionRuntimeSession> definition_session{};
    std::shared_ptr<package::PackageContext> generic_shared{};
    std::shared_ptr<package::IWorldSpatialProjectionAdapter> projection{};
    std::vector<std::shared_ptr<package::DynamicLibraryHandle>> loaded_native_libs{};
    std::vector<std::shared_ptr<package::WasmBytecodeModule>> loaded_wasm_modules{};
    std::vector<std::shared_ptr<package::ProcessWorkerSandboxHost>> loaded_workers{};
    std::unique_ptr<kernel::WorldDurableStore> durable_store{};

    // Real-time 60 Hz kinematic + Spec 26 WLST streaming state (decoupled from OCC/WAL)
    MotionSession kinematics{};
    const PlayExtension* play{};
    std::string presenter;
    external::WorldAoiStreamEngine aoi_stream{};
    external::ChunkedSpatialAoiIndex aoi_index{};
    kernel::RelationCsrGraph csr_graph{};
    [[nodiscard]] const kernel::SnapshotEntityFilter& SnapshotFilter() const {
        static const kernel::SnapshotEntityFilter empty{};
        return generic_shared?generic_shared->snapshot_filter:empty;
    }
    [[nodiscard]] bool Interactive(kernel::RuleId id) const {
        return id && !extension_schedule.contains(id) && (!generic_shared ||
            (!generic_shared->author_operations.contains(id) && !generic_shared->coordinated_operations.contains(id)));
    }
    std::vector<kernel::RuleId> enabled_tick_rules{};
    std::map<kernel::RuleId,std::pair<core::u64,core::u64>> extension_schedule{};
    std::string package_version;
    core::Value::Array observed_inputs;
    kernel::Revision observed_revision{};
    kernel::Revision last_stream_synced_rev{0};
    std::optional<kernel::WorldSnapshot> stream_snapshot{};
    core::u64 stream_field_generation{};
    std::unordered_map<core::u64, core::u64> stream_field_versions{};
    core::u64 last_audio_event_seq{0};
    core::u64 world_tick_phase{0};
    bool execution_suspended{false};
    std::weak_ptr<void> advancing;
    std::string clock_error;
    std::uint64_t sensory_observations_bridged{0};

    [[nodiscard]] const HostRuleSpec* AdvanceRule() const noexcept {
        for (const auto& entry:rules) if (entry.IsAdvance()) return &entry;
        return nullptr;
    }
    [[nodiscard]] bool Advances(kernel::RuleId id) const noexcept {
        const auto* rule=AdvanceRule();
        return rule && rule->rule_id==id;
    }
    [[nodiscard]] std::shared_ptr<const chronology::Timeline> Timeline() const {
        for (const auto& rule:rules) if (rule.IsAdvance()) return rule.timeline;
        return {};
    }
    [[nodiscard]] core::Value LocalTimes(core::i64 time) const {
        return chronology::Moment(Timeline().get(),time).Describe();
    }
    [[nodiscard]] std::shared_ptr<const computation::Program> LayerProgram() const {
        for (const auto& rule:rules)
            if (rule.IsAdvance() && rule.calculation && core::Member(rule.calculation->graph,"layers"))
                return rule.calculation->program;
        return {};
    }
    [[nodiscard]] std::set<core::u32> PublicFields() const {
        std::set<core::u32> ids;
        for (const auto& [id,field]:field_defs) if (field.visibility=="public") ids.insert(id);
        return ids;
    }
    [[nodiscard]] bool ObjectPackage() const noexcept {
        return definition_session && generic_shared && generic_shared->object_state;
    }
    [[nodiscard]] bool UsesRoleActions() const noexcept {
        return !definition_session || ObjectPackage();
    }
    [[nodiscard]] kernel::WorldRuntime* ActiveRuntime() noexcept {
        return definition_session ? definition_session->MutableRuntime() : runtime.get();
    }
    [[nodiscard]] const kernel::WorldRuntime* ActiveRuntime() const noexcept {
        return definition_session ? &definition_session->Runtime() : runtime.get();
    }
};

class PlayerRuntime {
public:
    static void RecordSnapshotTransitionLocked(
        RuntimeWorld& sess,
        const kernel::WorldSnapshot& before,
        const kernel::WorldSnapshot& after,
        kernel::ActionId action_id,
        kernel::RuleId rule_id,
        kernel::PersistentIdentity actor_id,
        kernel::PersistentIdentity target_id,
        const std::string& principal_subject,
        bool is_long_start);


    PlayerRuntime(const PlayerRuntime&) = delete;
    PlayerRuntime& operator=(const PlayerRuntime&) = delete;
    virtual ~PlayerRuntime();
    [[nodiscard]] std::uint16_t BoundPort() const noexcept { return server_.BoundPort(); }
    [[nodiscard]] package::WorldPackageLoader& PackageLoader() noexcept { return package_loader_; }
    [[nodiscard]] const package::WorldPackageLoader& PackageLoader() const noexcept { return package_loader_; }
    [[nodiscard]] external::WorldHttpWsServer& HttpWsServer() noexcept { return server_; }
    // MasterTickLoopController + KahnDAGScheduler deterministic tick entry (called at 60 Hz by tick_thread_ and tests)
    void StepHostTick(core::f32 dt = 1.0f / 60.0f, bool force_world_rules = false);
    [[nodiscard]] external::MasterSchedulerContextPOD SchedulerSnapshot(std::array<core::u64, 6>* stage_ns = nullptr,
        std::array<core::u64, 6>* total_ns = nullptr) const {
        std::lock_guard lock(scheduler_snapshot_mutex_);
        if (stage_ns) *stage_ns = last_stage_ns_;
        if (total_ns) *total_ns = total_stage_ns_;
        return scheduler_snapshot_;
    }
    [[nodiscard]] std::size_t ActiveWorldClientCount() const;

protected:
    explicit PlayerRuntime(RuntimeConfig config) : runtime_config_(std::move(config)) {}
    // The host owns a world catalog. A standalone game owns a single world.
    // The scheduler borrows each world only while worlds_mutex_ is held.
    using VisitWorld = std::function<void(RuntimeWorld&)>;
    virtual void VisitWorldsLocked(const VisitWorld& visit) = 0;
    [[nodiscard]] virtual RuntimeWorld* LookupWorldLocked(const std::string& key) = 0;
    [[nodiscard]] RuntimeWorld* FindRuntimeLocked(const std::string& key);
    [[nodiscard]] virtual bool HasFullView(const core::CommonPrincipalRef&, const RuntimeWorld&) { return false; }
    bool BindSimulation(std::string* err_out);
    void StartSimulation();
    void StopSimulation();
    [[nodiscard]] virtual bool ResolveSessionToken(const std::string& token, core::CommonPrincipalRef& actor) const = 0;
    [[nodiscard]] virtual bool CanAccessHostedWorld(const core::CommonPrincipalRef& caller,
        const RuntimeWorld& session, std::string_view action) = 0;
    virtual void OnInstanceBoundary(const RuntimeWorld&) {}
    virtual void OnWorldProjected(RuntimeWorld&, const kernel::WorldSnapshot&) {}
    virtual void OnPlayerAction(const core::Value&) {}
    virtual external::WorldHttpApiResponse CoordinateActionLocked(RuntimeWorld&, core::u64,
        const std::string&, const core::Value&, const core::Value&, const core::CommonPrincipalRef&,
        kernel::ActionReceipt* = nullptr);
    [[nodiscard]] external::WorldHttpApiResponse GameManifest(const core::CommonPrincipalRef& player,
                                                             const std::string& world);
    [[nodiscard]] external::WorldHttpApiResponse PlayerCommand(const core::CommonPrincipalRef& player,
                                                               std::string_view path, const core::Value& command);
    [[nodiscard]] static ServiceResult ReplayGame(RuntimeWorld& scene,const core::Value& request,const std::atomic_bool* cancelled=nullptr);
    struct WsWorldClientSession {
        std::uint64_t conn_id{0};
        bool is_binary_world_client{false};
        bool authenticated{false};
        bool can_interact{false};
        bool subscribed{false};
        bool needs_initial_sync{false};
        std::string world_key{};
        std::string participant_name{};
        core::CommonPrincipalRef principal{};
        core::u64 actor_entity_id{0};
        std::string subscription_id{};
        std::string cursor_id{};
        std::int32_t view_rxz{2};
        std::int32_t view_ry{2};
        std::vector<external::WorldStreamEvent> pending_events{};
    };

    using PendingWsCommand=InputFrame;
    void OpenDurableStoreLocked(RuntimeWorld& sess);
    [[nodiscard]] bool SettleDueLocked(RuntimeWorld& world,bool persist=true,bool clock_step=false);
    [[nodiscard]] bool FinishClockStepLocked(RuntimeWorld& world);
    void PersistSessionDeltaLocked(RuntimeWorld& sess, const kernel::WorldSnapshot& before, const kernel::WorldSnapshot& after);
    void PersistSessionBoundaryLocked(RuntimeWorld& sess, bool wait_for_write = true);

    [[nodiscard]] ServiceResult BlueprintPlayLocked(
        RuntimeWorld& world, const core::CommonPrincipalRef& principal,
        const core::Value& request, bool companion, bool delegated,const core::Value* decision_context=nullptr);
    void AppendPlayControlLocked(core::Value& body, const RuntimeWorld& world,
                                 const core::CommonPrincipalRef& principal);
    void AppendSeatInterestsLocked(core::Value::Object& data,RuntimeWorld& world,
                                  const core::CommonPrincipalRef& principal);
    [[nodiscard]] std::string PlayRevisionLocked(RuntimeWorld& world,const core::CommonPrincipalRef& principal);
    [[nodiscard]] std::optional<core::Value> CompanionAssignmentLocked(const RuntimeWorld& world,
        const core::CommonPrincipalRef& principal,const CompanionPass* pass=nullptr);
    [[nodiscard]] std::vector<const PlayExtension*> PlayerServices(const core::CommonPrincipalRef& actor,
        std::string_view world={});
    [[nodiscard]] external::McpRequestTools PlayMcpTools();
    [[nodiscard]] ServiceResult CompanionControl(const core::CommonPrincipalRef& principal,const core::Value& request);
    [[nodiscard]] bool CompanionActiveLocked(const CompanionPass& pass);
    void RevokeCompanionLocked(CompanionPass& pass);
    [[nodiscard]] external::McpRequestTools CompanionTools(std::shared_ptr<CompanionPass> pass);
    std::map<std::string,std::shared_ptr<CompanionPass>> companion_passes_;
    [[nodiscard]] ServiceResult PlayAgent(const core::CommonPrincipalRef& principal,
        const core::Value& request,std::shared_ptr<std::atomic_bool> cancellation={},std::shared_ptr<CompanionPass> pass={},
        std::shared_ptr<PlayDelegation> scheduled={},std::string* binary=nullptr);
    void ClosePlayAgentsLocked(core::u64 connection = 0);
    void ResetWorldPlayControlsLocked(const std::string& world_key);
    [[nodiscard]] bool PlayerControlledLocked(const RuntimeWorld& world,
                                              const core::CommonPrincipalRef& caller) const;
    [[nodiscard]] external::WorldHttpApiResponse SubmitPlayerActionLocked(
        RuntimeWorld& session, const core::CommonPrincipalRef& principal,
        const core::Value& doc, std::string_view controlled_player = {});
    void OnWsOpen(std::uint64_t conn_id, std::string_view query);
    void OnWsMessage(std::uint64_t conn_id, std::string_view msg);
    void OnWsBinaryMessage(std::uint64_t conn_id, std::span<const core::u8> payload);
    void OnWsClose(std::uint64_t conn_id);
    void RunTickLoop();
    void RunDelegations();
    void WakeDelegationsLocked(std::string_view world);
    void StepHostFrame(core::f32 dt, bool force_world_rules, core::u64 elapsed_ns);
    void FlushAllDirtyPosesLocked(core::u64 now_ms);
    void HandleClientHelloSubscribe(std::uint64_t conn_id, const external::WorldStreamClientHello& hello);
    void ExecuteStage0Ingestion(core::u64 now_ms);
    void ExecuteStage1Sensory(core::u64 tick_num, bool run_10hz);
    void ExecuteStage2Kinematics(core::f32 dt);
    void ExecuteStage3OccCommit(core::u64 now_ms, bool run_10hz, core::u64 elapsed_ns);
    void ExecuteStage4SyncProjections();
    void ExecuteStage5Broadcast(core::u64 tick_num);

    [[nodiscard]] static std::string ExtractRequestToken(
        const std::map<std::string, std::string>& headers,
        const core::Value* body_doc,
        std::string_view query);

    RuntimeConfig runtime_config_;
    package::WorldPackageLoader package_loader_{};
    external::WorldHttpWsServer server_{};
    mutable std::mutex worlds_mutex_{};
    struct PlayControls;
    std::shared_ptr<PlayControls> play_controls_;
    // Unified 60 Hz MasterTickLoopController + 6-stage KahnDAGScheduler + binary WS state
    external::MasterTickLoopController tick_controller_{};
    mutable std::mutex storage_mutex_;
    mutable std::mutex scheduler_snapshot_mutex_;
    std::mutex frame_mutex_;
    std::array<core::u64, 6> last_stage_ns_{};
    std::array<core::u64, 6> total_stage_ns_{};
    std::map<kernel::RuleId,core::u64> scheduled_rule_ns_,scheduled_rule_calls_;
    core::u64 scheduled_rule_failures_{};
    core::u64 durability_ns_{};
    std::array<core::u64, 6> frame_stage_ns_{};
    external::MasterSchedulerContextPOD scheduler_snapshot_ = tick_controller_.GetContext();
    std::atomic<bool> persistence_failed_{false};
    external::KahnDAGScheduler<32> dag_scheduler_{};
    std::array<std::uint32_t, 32> dag_exec_order_{};
    std::size_t dag_exec_count_{0};
    std::atomic<bool> tick_running_{false};
    std::thread tick_thread_{};
    std::condition_variable delegation_wake_;
    std::thread delegation_thread_{};

    mutable std::mutex ws_clients_mutex_{};
    std::map<std::uint64_t, WsWorldClientSession> ws_clients_{};
    std::deque<PendingWsCommand> pending_ws_commands_{};
};

} // namespace worldloom::apps
