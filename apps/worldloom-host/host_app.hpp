#pragma once
#include <set>
#include <thread>
#include <condition_variable>
#include <chrono>

#include "../worldloom-runtime/player_runtime.hpp"
#include "studio_rules.hpp"

#include <worldloom/kernel/branch_history_lifecycle_service.hpp>
#include <worldloom/kernel/query_reuse_retention_service.hpp>
#include <worldloom/observability/cryptographic_audit.hpp>
#include <worldloom/observability/metrics_telemetry.hpp>
#include <worldloom/observability/time_travel_fork_tree.hpp>
#include <worldloom/package/model_execution_service.hpp>
#include <worldloom/external/mcp_bridge_service.hpp>
#include <deque>
#include <iosfwd>
#include <future>
#include <worldloom/package/authoring_workbench_service.hpp>
#include <worldloom/package/agent_extension_service.hpp>

namespace worldloom::apps {

namespace authoring { class Measurements; struct Trial; struct EvaluationBoundary; struct TrialJudgement; using TrialResult = ServiceResult; }
class PlaytestPool;
class GameTransfers;
namespace game_archive {class Archive;}
namespace reading {class Reads;}
namespace creation {struct Role;}

[[nodiscard]] std::optional<std::string> ScopedWorldKey(const std::string& authority,
    const core::CommonResourceRef& world,const core::CommonScope& scope);
[[nodiscard]] std::string HostResponseError(const external::WorldHttpApiResponse& response);
[[nodiscard]] core::AtomicFileWriteResult WritePairDecision(const std::filesystem::path& path,
    const kernel::WorldCheckpoint& first,const kernel::WorldCheckpoint* second,const core::Value& receipt);

struct HostSavedCheckpoint {
    std::string checkpoint_id{};
    std::string label{};
    kernel::Revision revision{0};
    kernel::WorldTime world_time{0};
    std::vector<core::u8> wlc1_bytes{};
    core::Value action_terms{core::Value::Array{}};
    std::string content_sha256{};
    std::optional<kernel::DataRetentionAndDisposalService::DiskArchiveEntry> archive;
    core::u64 storage_revision{1};
    [[nodiscard]] bool Read(kernel::WorldCheckpoint& result,std::string& error) const;
    [[nodiscard]] std::size_t Size() const {return archive?archive->raw_bytes:wlc1_bytes.size();}
    std::string definition_id;
    std::shared_ptr<const core::Value> definition;
    std::optional<core::CommonVersionRef> release;
    core::Value cognition;
    std::map<std::string,core::Value> role_activity;
    std::map<core::u64,std::string> turns;
    std::map<RuntimeWorld::Seat,std::string> seats;
    core::u64 tick_phase{};
};

struct HostedApplication {
    std::string binding_id,app_id,instance_id,app_config_version;
    bool open{true};
    bool can_trigger_advance{},can_trigger_completion{};
    std::string owner,purpose;
    core::Value::Array requirements;
    core::Value observation_policy;
    [[nodiscard]] bool Compatible(const RuntimeWorld& session,std::string& reason) const;
};

struct StoredInstance {
    std::string stage;
    kernel::Revision revision{};
    kernel::WorldTime time{};
    core::u64 entities{};
    std::filesystem::path directory;
    std::vector<core::u8> image;
    [[nodiscard]] bool Read(kernel::WorldCheckpoint& cp,std::string& error) const;
};

struct HostedWorldSession final : RuntimeWorld {
    std::optional<StoredInstance> stored;
    [[nodiscard]] std::string Stage() const {
        return stored?stored->stage:execution_suspended?"suspended":"active";
    }
    void ReleaseEngine();
    std::string parent_branch{};
    std::string template_id{};
    std::uint64_t numeric_world_id{1};
    std::uint64_t numeric_branch_id{1};
    std::uint64_t next_branch_seq{1};
    std::uint64_t next_ckpt_seq{0};
    core::Value authored_opening{};
    std::string fork_definition{};
    std::map<std::string,HostedApplication> applications;
    [[nodiscard]] bool AcceptsDefinition(const RuntimeWorld& session,std::string& reason) const;
    [[nodiscard]] const HostedApplication* ApplicationFor(std::string_view id,const core::CommonPrincipalRef& principal) const;
    std::map<std::string,std::string> subscription_owners;
    std::map<std::string,core::Value> connections;
    std::map<std::string,core::Value> exchange_operations;

    [[nodiscard]] core::Value DescribeCognition(const kernel::WorldSnapshot& snap,core::u64 actor_id) const;
    [[nodiscard]] core::Value AccessState() const;
    [[nodiscard]] bool ReadAccessState(const core::Value& data);
    std::optional<core::CommonResourceRef> workbench_world_ref{};
    std::optional<core::CommonVersionRef> workbench_release_ref{};
    std::optional<core::CommonVersionRef> adopted_release{};
    [[nodiscard]] const std::optional<core::CommonVersionRef>& ActiveRelease() const {
        return adopted_release ? adopted_release : workbench_release_ref;
    }
    std::map<std::string, HostCategorySpec> categories{};
    std::vector<HostSavedCheckpoint> checkpoints{};
    package::AnomalyCacheRecoveryService resource_balances{};
};

struct WorldLoomHostConfig {
    std::string bind_host{"127.0.0.1"};
    std::uint16_t port{18090};
    std::string authority{"worldloom.local"};
    std::filesystem::path studio_root{};
    std::filesystem::path client_root{};
    std::filesystem::path packages_dir{};
    std::filesystem::path extensions_dir{};
    std::filesystem::path data_dir{};
    std::filesystem::path game_runtime{};
    std::filesystem::path alternate_game_runtime{};
    std::filesystem::path web_runtime{};
    std::string stdio_creation_role{};
    bool auto_instantiate_packages{false};
    bool manual_world_clock{false};
    std::size_t task_workers{};
};
class WorldLoomHostApp final : public PlayerRuntime {
public:
    explicit WorldLoomHostApp(WorldLoomHostConfig cfg = {});
    ~WorldLoomHostApp() override;

    WorldLoomHostApp(const WorldLoomHostApp&) = delete;
    WorldLoomHostApp& operator=(const WorldLoomHostApp&) = delete;

    [[nodiscard]] std::uint64_t TotalKinematicSteps() const;
    [[nodiscard]] std::uint64_t TotalCausalFlushes() const;
    [[nodiscard]] bool Initialize(std::string* err_out = nullptr);
    [[nodiscard]] bool Start();
    void Stop();

    void ServeAgentStream(std::istream& input, std::ostream& output, std::string_view credential);
    [[nodiscard]] bool RunOnceHealthCheck(std::string* err_out = nullptr);

    [[nodiscard]] const WorldLoomHostConfig& Config() const noexcept { return config_; }
    [[nodiscard]] const std::string& BootstrapAuthorToken() const noexcept { return bootstrap_author_token_; }
    [[nodiscard]] const std::string& BootstrapReviewerToken() const noexcept { return bootstrap_reviewer_token_; }
    [[nodiscard]] const std::string& BootstrapAgentToken() const noexcept { return bootstrap_agent_token_; }
    [[nodiscard]] const std::string& BootstrapObserverToken() const noexcept { return bootstrap_observer_token_; }

    [[nodiscard]] package::AuthoringWorkbenchService& Workbench() noexcept { return wb_; }
    [[nodiscard]] package::AgentExtensionWorkbench& ExtensionWorkbench() noexcept { return ext_wb_; }
    [[nodiscard]] external::McpBridgeService& McpBridge() noexcept { return mcp_bridge_; }

    [[nodiscard]] bool InstantiateWorldPackage(
        std::string_view package_id,
        std::string_view requested_world_id,
        std::string_view requested_title,
        const core::Value& params,
        std::string* out_world_key,
        std::string* err_out);

    [[nodiscard]] bool SaveAllToDirectory(const std::filesystem::path& dir, std::string* err_out = nullptr) const;
    [[nodiscard]] bool LoadAllFromDirectory(const std::filesystem::path& dir, std::string* err_out = nullptr);

private:
    std::map<std::string, HostedWorldSession> worlds_;
    std::map<std::string, HostedWorldSession> unloaded_;
    // An unavailable world retains its manifest and storage identity, but has no running services.
    std::map<std::string,std::pair<core::Value,std::string>> unavailable_;
    std::filesystem::path unavailable_root_;
    [[nodiscard]] bool HasInstance(const std::string& id) const {return worlds_.contains(id)||unloaded_.contains(id)||unavailable_.contains(id);}
    [[nodiscard]] std::optional<core::CommonToolResult> ManageInstance(
        std::string_view tool,const core::CommonRequestContext& context,const core::CommonPrincipalRef& principal,
        const core::Value& input,const core::CommonResourceRef* operation,
        const std::shared_ptr<std::atomic_bool>& cancellation);
    void UnbindRuntimeLocked(HostedWorldSession& session);
    bool UnloadWorldLocked(HostedWorldSession& session,const std::string& stage,bool disconnect,
                           std::size_t& detached,std::string& error);
    bool LoadWorldLocked(HostedWorldSession& session,bool suspend,std::string& error);
    RuntimeWorld* LookupWorldLocked(const std::string& key) override;
    void VisitWorldsLocked(const VisitWorld& visit) override;
    bool HasFullView(const core::CommonPrincipalRef& caller, const RuntimeWorld& world) override;
    bool ResolveSessionToken(const std::string& token, core::CommonPrincipalRef& actor) const override;
    void OnInstanceBoundary(const RuntimeWorld& session) override;
    void WakeReaders(const std::string& instance,core::u64 revision,core::i64 time,bool force=true);
    void OnWorldProjected(RuntimeWorld&, const kernel::WorldSnapshot&) override;
    void OnPlayerAction(const core::Value& data) override { EmitStudioEvent("world_action",data); }
    std::unique_ptr<PlaytestPool> playtests_;
    std::mutex release_guard_;
    std::set<core::CommonResourceRef> active_releases_;
    [[nodiscard]] ServiceResult ReleaseProject(const core::CommonPrincipalRef& actor,const core::Value& request,
                                               const std::atomic_bool* cancelled);
    std::mutex transfer_guard_;
    std::shared_ptr<GameTransfers> transfers_;
    ServiceResult TransferGame(const core::CommonPrincipalRef& actor,const core::Value& request,
                               const std::atomic_bool* cancellation,std::string* binary=nullptr);
    void EnsureDefaultPrincipalsLocked();
    void AppendAuditEntryLocked(
        observability::AuditOpcode opcode,
        std::uint64_t tick,
        std::uint64_t actor_guid,
        std::string_view payload);
    void RebindRestoredRuntimeLocked(HostedWorldSession& sess, bool lifecycle_bound);
    external::WorldHttpApiResponse CreateCheckpointLocked(HostedWorldSession& sess, const std::string& label);
    external::WorldHttpApiResponse RestoreCheckpointLocked(HostedWorldSession& sess, const HostSavedCheckpoint& checkpoint);
    external::WorldHttpApiResponse CreateBranchLocked(HostedWorldSession& parent, const std::string& branch_id,
        const std::string& from_ckpt_id, const core::CommonPrincipalRef& principal,
        HostedWorldSession* alternative = nullptr);
    [[nodiscard]] core::CommonToolResult ExchangeOperation(std::string_view name,const core::CommonRequestContext& context,
        const core::CommonPrincipalRef& actor,const core::Value& input);
    [[nodiscard]] core::CommonToolResult AccessOperation(std::string_view name,const core::CommonRequestContext& context,
        const core::CommonPrincipalRef& actor,const core::Value& input);
    [[nodiscard]] core::CommonToolResult HistoryOperation(std::string_view name,const core::CommonRequestContext& context,
        const core::CommonPrincipalRef& actor,const core::Value& input);
    external::WorldHttpApiResponse CoordinateActionLocked(RuntimeWorld& source, core::u64 actor_id,
        const std::string& bound_player_name, const core::Value& payload_doc, const core::Value& doc,
        const core::CommonPrincipalRef& principal, kernel::ActionReceipt* source_debit = nullptr) override;
    [[nodiscard]] bool PrepareBlueprintSessionLocked(
        const BlueprintDescriptor& bp, HostedWorldSession& sess, std::string* err_out);

    [[nodiscard]] authoring::TrialResult HandleTrial(
        const core::CommonPrincipalRef& principal, const core::Value& request,bool preview_only=false,
        const std::atomic_bool* cancelled=nullptr,const package::CommonWorldReleaseRecord* release=nullptr,
        core::u64 evaluation_steps=0,core::u64* advanced=nullptr,authoring::Measurements* measurements=nullptr,
        authoring::EvaluationBoundary* evaluation_origin=nullptr,authoring::TrialJudgement* judgement=nullptr);
    [[nodiscard]] external::McpHttpResponse HandleAgentMcp(const external::McpHttpRequest& request);
    [[nodiscard]] external::McpRequestTools AgentMcpTools(const creation::Role* role=nullptr);
    void RestrictCreationTools(external::McpRequestTools& hooks,const creation::Role* role);
    [[nodiscard]] ServiceResult CreationParts(const core::CommonPrincipalRef& actor,const creation::Role* role,
        std::string_view tool,const core::Value& request,const std::atomic_bool* cancelled);
    [[nodiscard]] ServiceResult CreationCatalog(const core::CommonPrincipalRef& actor,const creation::Role* role,
        const core::Value& args);
    void InitializeCreationServers();
    [[nodiscard]] const creation::Role* PrincipalRole(const core::CommonPrincipalRef& principal) const;
    [[nodiscard]] ServiceResult OpenCalculationSource(const core::CommonPrincipalRef& actor,const core::Value& input,
        core::CommonSnapshotRef& pin,HostedWorldSession* scene);
    [[nodiscard]] ServiceResult PreparePlaySession(const core::Value& content,HostedWorldSession& session);
    [[nodiscard]] authoring::TrialResult RehearseWorld(
        const core::CommonPrincipalRef& principal,const core::Value& request,const std::atomic_bool* cancelled);
    [[nodiscard]] core::CommonToolResult CreatePublishedWorld(const core::CommonPrincipalRef& actor,
        const core::CommonScope& scope,const core::CommonVersionRef& release,const core::Value& envelope,
        const std::atomic_bool* cancelled);
    [[nodiscard]] core::CommonToolResult MergeProjects(const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& request,const core::Value& input);
    [[nodiscard]] std::optional<core::CommonToolResult> HostedWorkbenchTool(const core::CommonPrincipalRef& actor,
        std::string_view name,const core::Value& envelope,std::string_view now,const std::atomic_bool* cancelled=nullptr,
        std::unique_lock<std::mutex>* locked_world=nullptr);
    [[nodiscard]] std::optional<core::Value> OfferDelivery(const core::CommonPrincipalRef& actor,
        const core::Value& origin,std::string_view ticket,std::string_view plan);
    [[nodiscard]] ServiceResult AuthoringAgent(const core::CommonPrincipalRef& actor,const core::Value& request,
                                              std::shared_ptr<std::atomic_bool> cancellation={});
    [[nodiscard]] core::CommonToolResult RetainCheckpoint(std::string_view name,const core::CommonRequestContext& context,
        const core::CommonPrincipalRef& actor,const core::Value& input);
    [[nodiscard]] core::CommonToolResult Compatibility(const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& request,const core::Value& input,std::string_view now);
    [[nodiscard]] core::CommonToolResult Capabilities(const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& request,const core::Value& input,std::string_view now);
    static bool BuildScalar(const package::ExtensionFlow& graph,package::CompiledScalar& output,std::string& diagnostic);
    [[nodiscard]] core::Value ComposerInfo(const core::CommonPrincipalRef& actor,std::string_view section={});
    [[nodiscard]] core::Value::Array GraphAssets(const core::CommonPrincipalRef& actor);
    [[nodiscard]] core::Value::Array GraphicAssets(const core::CommonPrincipalRef& actor);
    [[nodiscard]] core::Value::Array ComputationLibrary(const core::CommonPrincipalRef& actor,
        const core::Value* instance=nullptr,bool instance_only=false);
    [[nodiscard]] core::Value ProjectList() const;
    [[nodiscard]] ServiceResult EditableSource(const core::CommonPrincipalRef& actor,const core::Value& source,
                                         core::Value& trial,const core::Value* selection=nullptr);
    [[nodiscard]] std::vector<core::CommonVersionRef> BlueprintArtifacts(const core::Value& content) const;
    [[nodiscard]] authoring::TrialResult SaveProject(const core::CommonPrincipalRef& actor,const core::Value& request,
                                                     const core::Value& content,core::CommonToolResult* receipt,const core::Value* original_input=nullptr);
    [[nodiscard]] authoring::TrialResult Compose(const core::CommonPrincipalRef& principal,
                                                const core::Value& request, core::Value& new_draft,
                                                core::CommonToolResult* receipt=nullptr,const std::atomic_bool* cancelled=nullptr,
                                                const core::Value* original_input=nullptr);
    [[nodiscard]] bool PreviewProposal(core::Value proposal, core::u64 steps, core::Value& result,
                                       core::Value& content, std::string& error, bool nearby = false,
                                       const std::atomic_bool* cancelled = nullptr,core::u64* advanced = nullptr,
                                       authoring::Measurements* measurements=nullptr);
    [[nodiscard]] bool SaveWithStorageLock(const std::filesystem::path& dir, std::string* err_out) const;

    void InstallBlueprintLocked(const BlueprintDescriptor& bp,HostedWorldSession&& prepared,
                                std::string_view title,const core::CommonVersionRef& release);

    [[nodiscard]] bool InstantiateWorldPackageLocked(
        std::string_view package_id,
        std::string_view requested_world_id,
        std::string_view requested_title,
        const core::Value& params,
        std::string* out_world_key,
        std::string* err_out, std::string_view content_digest = {},
        package::WorldPackageInstantiationResult* prepared = nullptr);

    void SyncSessionBridgeLocked(HostedWorldSession& sess);
    [[nodiscard]] bool InstallSessionRulesLocked(HostedWorldSession& sess, std::string* err_out = nullptr);

    [[nodiscard]] external::WorldHttpApiResponse HandleApi(
        std::string_view method,
        std::string_view path,
        std::string_view query,
        std::string_view body,
        const std::map<std::string, std::string>& headers);

    [[nodiscard]] external::WorldHttpApiResponse HandleApiGet(
        std::string_view path,
        std::string_view query,
        const std::map<std::string, std::string>& headers);

    [[nodiscard]] external::WorldHttpApiResponse HandleApiPost(
        std::string_view path,
        std::string_view query,
        std::string_view body,
        const std::map<std::string, std::string>& headers);

    void EmitStudioEvent(std::string_view topic, const core::Value& data);
    void RecordApiSample(std::uint32_t metric_id, std::uint64_t duration_ns) noexcept;

    // Strict Bearer RBAC: missing/invalid token -> 401; missing permission -> 403. Zero unauthenticated fallback.
    [[nodiscard]] bool CanAccessHostedWorld(const core::CommonPrincipalRef& caller, const RuntimeWorld& session, std::string_view action) override;
    [[nodiscard]] bool RequireAuthorizedPrincipal(
        const std::map<std::string, std::string>& headers,
        const core::Value* body_doc,
        std::string_view query,
        std::string_view required_action,
        core::CommonPrincipalRef* out_principal,
        int* out_http_status,
        std::string* out_error);


    using HttpResponse = external::WorldHttpApiResponse;
    using HttpHeaders = std::map<std::string, std::string>;
    HttpResponse WorldInspection(std::string_view path, std::string_view query, const core::CommonPrincipalRef& caller);
    external::WorldHttpWsServer::Download ClaimDownload(std::string_view body);
    HttpResponse DeliverGame(const core::CommonPrincipalRef& principal, std::string_view path, const core::Value& request,
                             std::string* source_id=nullptr,const std::atomic_bool* cancellation=nullptr,game_archive::Archive* archive=nullptr);
    ServiceResult ResolveGameSource(const core::CommonPrincipalRef& principal, const core::Value& request);
    struct SampleSource {
        HostedWorldSession world;
        kernel::WorldSnapshot state;
        core::u64 recent{};
        std::map<std::string,std::chrono::steady_clock::time_point> consumers;
    };
    struct StagedResource {
        std::string binding,root;
        std::chrono::steady_clock::time_point expires;
    };
    std::mutex patch_mutex_;
    std::map<std::string,StagedResource> staged_resources_;
    std::mutex sample_mutex_;
    std::map<std::pair<std::string,std::string>,std::shared_ptr<SampleSource>> sample_cache_;
    core::u64 sample_clock_{};
    std::jthread resource_reaper_;
    void ReclaimDraftResources(std::stop_token stop);
    ServiceResult SampleDraft(const core::CommonPrincipalRef&,const core::Value&,std::string*,const std::atomic_bool*);
    ServiceResult PatchDraft(const core::CommonPrincipalRef&,const core::Value&,core::Value&,core::CommonToolResult*,const std::atomic_bool*);
    ServiceResult ResumeProposal(const core::CommonPrincipalRef& principal,const core::Value& request,core::u64 steps,
                                 const std::atomic_bool* cancelled=nullptr);
    HttpResponse AuthoringCommand(std::string_view path, std::string_view query, const core::Value& doc, const HttpHeaders& headers);
    HttpResponse AdvanceWorldLocked(HostedWorldSession& session, core::i64 ticks,
        const core::CommonPrincipalRef& actor,const std::function<bool()>& interrupted={});
    core::CommonToolResult AdvanceRequested(const core::CommonRequestContext& context,
        const core::CommonPrincipalRef& principal,const core::Value& input,const core::CommonResourceRef& operation,
        const std::shared_ptr<std::atomic_bool>& cancellation,const std::string& key,
        std::unique_lock<std::mutex>& lock);
    HttpResponse WorldCommand(std::string_view path, std::string_view query, const core::Value& doc, const HttpHeaders& headers);
    HttpResponse ManagementCommand(std::string_view path, std::string_view query, const core::Value& doc, const HttpHeaders& headers);
    bool DispatchProgram(std::function<void()> work,bool signal=false);
    void DrainPrograms();
    std::shared_ptr<reading::Reads> query_pages_;
    std::mutex programs_mutex_{};
    std::vector<std::future<void>> running_programs_{};
    std::deque<std::function<void()>> pending_programs_;
    std::size_t active_workers_{};
    bool accepting_programs_{true};
    WorldLoomHostConfig config_{};
    mutable package::AuthoringWorkbenchService wb_;
    package::ModelExecutionService model_exec_{};
    package::AgentExtensionWorkbench ext_wb_;
    external::McpBridgeService mcp_bridge_{};
    external::McpStreamableHttpTransport mcp_transport_;
    struct CreationServer {
        external::McpBridgeService bridge;
        external::McpStreamableHttpTransport transport;
        explicit CreationServer(std::string route):transport(bridge,std::move(route)) {}
    };
    std::map<std::string,std::unique_ptr<CreationServer>,std::less<>> creation_servers_;
    std::atomic<bool> initialized_{false};
    std::atomic<std::uint64_t> total_api_requests_{0};
    std::atomic<std::uint64_t> total_mcp_calls_{0};
    std::atomic<std::uint64_t> last_eval_us_{0};

    mutable std::mutex telemetry_mutex_{};
    observability::SynchronizedTelemetryRing<1024> telemetry_ring_{};
    observability::TelemetryAggregator telemetry_agg_{};
    core::u64 telemetry_read_cursor_{0};

    std::uint64_t next_world_num_{1};
    std::string bootstrap_author_token_{};
    std::string bootstrap_reviewer_token_{};
    std::string bootstrap_agent_token_{};
    std::string bootstrap_observer_token_{};
    std::map<std::string, std::pair<std::string, std::string>> principal_directory_{}; // token -> {role, label}
    std::set<core::CommonResourceRef> tracked_budgets_{};
    struct AuthoringOffer {
        core::CommonPrincipalRef provider;
        core::Value summary;
        core::Value definition;
        core::Value source;
        core::Value rehearsals{core::Value::Array{}};
        core::Value assessment{};
        core::Value preconditions{};
    };
    mutable std::mutex planning_mutex_;
    std::map<std::pair<std::string,std::string>,std::shared_ptr<std::atomic_bool>> planning_requests_;
    std::map<std::string,AuthoringOffer> authoring_offers_;
    std::set<std::string> handling_offers_;
    std::map<std::string,core::Value> authoring_briefs_;
    std::map<std::string,core::Value> creation_parts_;
    std::set<std::string> planning_briefs_;
    std::map<std::string, std::unique_ptr<authoring::Trial>> trials_;
    kernel::ComposedQueryPaginationService pagination_svc_{};
    observability::WorldBranchForkTree branch_tree_{};
};

} // namespace worldloom::apps
