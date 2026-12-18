#pragma once
#include <span>
#include <atomic>

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/kernel/branch_history_lifecycle_service.hpp>
#include <worldloom/kernel/class_revision.hpp>
#include <worldloom/kernel/query_reuse_retention_service.hpp>
#include <worldloom/kernel/world_observation.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_relations.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/package/authoring_classes.hpp>
#include <worldloom/package/task_program.hpp>
#include <worldloom/package/objective.hpp>
#include <worldloom/package/provider_contract.hpp>
#include <worldloom/sensory/subscription_delivery_service.hpp>
#include <worldloom/observability/cryptographic_audit.hpp>
#include <worldloom/observability/time_travel_fork_tree.hpp>
#include <worldloom/package/authoring_workbench_service.hpp>
#include <worldloom/package/evolution_and_solver_service.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/package/model_execution_service.hpp>
#include <worldloom/package/installed_calculation.hpp>
#include <worldloom/core/platform_paths.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace worldloom::package {

namespace ext_detail {

[[nodiscard]] inline std::string EncodeHexBytes(const std::vector<core::u8>& bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const core::u8 b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

[[nodiscard]] inline bool DecodeHexBytes(std::string_view hex, std::vector<core::u8>& out) {
    if ((hex.size() & 1u) != 0u) return false;
    out.clear();
    out.reserve(hex.size() / 2);
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int hi = nib(hex[i]);
        const int lo = nib(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<core::u8>((hi << 4) | lo));
    }
    return true;
}

} // namespace ext_detail

// --- M5.extensions: Agent Extension Development, Build, Test, Registration & Participant Action Flow ---

struct ExtensionTaskRecord {
    core::CommonResourceRef task_ref{};
    std::optional<core::CommonPrincipalRef> creator{};
    std::optional<core::CommonScope> scope{};
    std::string extension_level{};
    std::string capability_id{};
    std::string model_id{};
    std::string model_version{"1"};
    std::optional<core::CommonResourceRef> parent_task_ref{};
    std::optional<core::CommonResourceRef> work_order{};
    std::optional<core::CommonSnapshotRef> target_draft{};
    core::CommonResourceRef workspace_ref{};
    std::string target_platform{};
    std::string abi_version{"1"};
    std::string toolchain{};
    std::string entry{};
    std::vector<std::string> inputs{};
    std::vector<std::string> ports{};
    std::string source_code{};
    std::string source_content_id{};
    std::string description{};
    std::vector<core::CommonDependency> dependencies{};
    std::string stage{"declared"}; // declared, updated, built, build_failed, loaded, tested, test_failed, registered
    std::optional<core::CommonVersionRef> built_artifact_ref{};
    std::string built_artifact_content_id{};
    std::string tested_artifact_content_id{};
    std::vector<core::Value> test_inputs{};
    std::vector<std::string> diagnostics{};
    std::string artifact_format{"wasm"};
    std::string compiled_wasm_hex{};
    std::string compiled_binary_path{};
    std::string execution_key{};

    [[nodiscard]] bool operator==(const ExtensionTaskRecord&) const = default;
    [[nodiscard]] std::string ImplementationId() const;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, ExtensionTaskRecord& out);
};

// Nodes borrow immutable records for the duration of the caller's catalog read.
struct ExtensionFlow {
    struct Source { bool external{}; std::size_t index{}; };
    struct Node { const ExtensionTaskRecord* task{}; std::vector<Source> arguments; };
    std::vector<std::string> ports;
    std::vector<Node> nodes;
    using Resolve=std::function<const ExtensionTaskRecord*(const core::CommonVersionRef&)>;
    [[nodiscard]] bool Bind(const ExtensionTaskRecord& root,const Resolve& resolve,std::string& reason);
};

struct RegisteredModelArtifact {
    core::CommonVersionRef model_ref{};
    std::string capability_id{};
    std::string extension_level{"L3_MODEL"};
    core::CommonResourceRef source_task_ref{};
    std::string source_content_id{};
    std::string artifact_content_id{};
    std::string description{};
    std::vector<core::CommonDependency> dependencies{};
    std::vector<core::Value> test_inputs{};
    bool test_passed{false};
    std::vector<core::CommonVersionRef> adopted_world_releases{};
    std::string artifact_format{"wasm"};
    std::string compiled_wasm_hex{};
    std::string compiled_binary_path{};

    [[nodiscard]] bool operator==(const RegisteredModelArtifact&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, RegisteredModelArtifact& out);
};

struct ModelComputeTaskRecord {
    core::CommonResourceRef task_ref{};
    std::optional<core::CommonPrincipalRef> requester{};
    std::optional<core::CommonResourceRef> parent_task{};
    std::optional<core::CommonScope> scope{};
    std::optional<core::CommonPrincipalRef> provider{};
    std::string capability_id{};
    core::CommonVersionRef model_ref{};
    std::string task_category{"evaluation"};
    std::string read_view{"model_read_scope"};
    std::string execution{"leased"};
    std::optional<core::CommonResourceRef> budget,reused_from;
    std::string last_charge;
    std::uint64_t metered_units{};
    core::CommonSnapshotRef world_boundary{};
    std::optional<core::Value> readings{};
    core::Value input{};
    std::string status{"open"}; // open, claimed, completed
    std::string active_lease_token{};
    std::optional<core::CommonPrincipalRef> claimed_by{};
    std::uint64_t lease_expires_at_tick{0};
    bool adopted{false};
    std::optional<core::CommonTypedValue> adopted_result{};
    std::optional<core::CommonTypedValue> candidate{};
    std::string candidate_id{};
    std::string review_note{};

    [[nodiscard]] bool operator==(const ModelComputeTaskRecord&) const = default;

    [[nodiscard]] core::Value ToValue() const;
    [[nodiscard]] static bool FromValue(const core::Value&, ModelComputeTaskRecord&);
};

struct ActionExecutionResult {
    core::CommonResourceRef operation_ref{};
    core::CommonResourceRef world_ref{};
    std::string action{};
    std::string stage{"completed"};
    std::int64_t start_time{0};
    std::optional<std::int64_t> completion_time{};
    std::optional<std::int64_t> cost{};
    std::optional<core::CommonScope> scope{};
    std::optional<core::u64> first_revision{};
    std::vector<core::CommonVersionRef> model_artifacts{};
    std::optional<core::Value> from_task{};
    std::string reason{};
    std::optional<core::u64> action_id{};
    std::optional<core::u64> revision{};

    [[nodiscard]] core::Value ToValue() const;
    [[nodiscard]] static bool FromValue(const core::Value&, ActionExecutionResult&);
};

struct CompiledScalar {
    std::string content_id;
    std::function<bool(const core::Value::Array&,core::Value&,std::string&)> evaluate;
};

struct PlatformServiceBindings {
    std::function<bool(const ExtensionFlow&,CompiledScalar&,std::string&)> build_scalar;
    kernel::BranchAndAdoptionService* branches{nullptr};
    kernel::HistoryAndRecomputeService* history{nullptr};
    kernel::EntityLifecycleAndTopologyService* lifecycle{nullptr};
    kernel::DataRetentionAndDisposalService* retention{nullptr};
    observability::CryptographicAuditLedger* audit_ledger{nullptr};
    std::vector<observability::AuditLogEntryPOD>* audit_entries{nullptr};
    std::function<std::optional<kernel::WorldSnapshot>(const core::CommonResourceRef&, const core::CommonScope&)> hosted_snapshot{};
    std::function<bool(const core::CommonPrincipalRef&,const core::CommonSnapshotRef&,const core::CommonScope&)> authored_boundary{};
    std::function<std::optional<core::CommonToolResult>(std::string_view,const core::CommonRequestContext&,
        const core::CommonPrincipalRef&,const core::Value&,const core::CommonResourceRef*,
        const std::shared_ptr<std::atomic_bool>&)> hosted_execution{};
    std::function<std::optional<kernel::WorldSnapshot>(const core::CommonResourceRef&, const core::CommonScope&, const core::CommonPrincipalRef&)> hosted_observation{};
    std::function<kernel::ActionReceipt(const core::CommonSnapshotRef&, const core::CommonRequestContext&,
                                        const core::CommonPrincipalRef&, kernel::ActionRequest, bool,const core::Value::Array&,bool&)> hosted_action{};
    std::function<core::u64(const core::CommonResourceRef&,const core::CommonScope&,
        const core::CommonPrincipalRef&)> hosted_action_head{};
    std::function<std::optional<kernel::ActionRecord>(const core::CommonResourceRef&,const core::CommonScope&,
        const core::CommonPrincipalRef&,kernel::ActionId)> hosted_action_result{};
    std::function<std::optional<kernel::WorldSnapshot>(const core::CommonResourceRef&,const core::CommonScope&,
        const core::CommonPrincipalRef&,bool)> objective_snapshot{};
    std::function<std::optional<kernel::WorldSnapshot>(const core::CommonSnapshotRef&,const core::CommonScope&,
        const core::CommonPrincipalRef&)> model_opening{};
    std::function<bool(const core::CommonResourceRef&,const core::CommonScope&,const core::CommonPrincipalRef&,
        const core::Value&,const std::vector<ObjectiveCondition>&,bool,core::Value&,std::string&,
        const std::atomic_bool*)> objective_history{};
    using HostedOperation=std::function<core::CommonToolResult(std::string_view,const core::CommonRequestContext&,
        const core::CommonPrincipalRef&,const core::Value&)>;
    using TaskStep=std::function<bool(const core::CommonPrincipalRef&,const core::CommonRequestContext&,
        std::string_view,core::Value,std::shared_ptr<std::atomic_bool>,core::Value&,std::string&)>;
    TaskStep task_step{};
    std::function<bool(std::function<void()>)> dispatch_task{};
    std::function<void(const core::CommonOperationSnapshot&)> notify_operation{};
    HostedOperation hosted_history{};
    HostedOperation hosted_access{};
    HostedOperation hosted_retention{};
    HostedOperation hosted_exchange{};
    std::function<std::optional<core::CommonToolResult>(const core::CommonScope&, const core::CommonPrincipalRef&,
                                                        const core::Value&)> hosted_branch{};
};

struct ProgramProgress {
    mutable std::mutex mutex;
    std::string phase;
    core::u64 processed{},limit{};
    void Update(std::string_view stage,core::u64 count,core::u64 total) {
        std::lock_guard guard(mutex);
        phase=stage;
        processed=count;
        limit=total;
    }
    [[nodiscard]] core::Value ToValue() const {
        std::lock_guard guard(mutex);
        return core::Value(core::Value::Object{{"phase",core::Value(phase)},
            {"processed",core::Value(core::FormatRevisionU64(processed))},
            {"limit",core::Value(core::FormatRevisionU64(limit))}});
    }
};

enum class TaskCall { Ordinary, AuthoringOffer };

struct PlatformTaskRecord {
    core::CommonResourceRef task_ref{};
    core::CommonPrincipalRef creator{};
    std::optional<core::CommonPrincipalRef> assigned_to{};
    std::optional<core::CommonPrincipalRef> nominee{};
    core::Value::Array handoffs{};
    core::Value::Array action_requests;
    bool interrupt_pending{};
    std::optional<core::CommonRequestContext> interruption;
    [[nodiscard]] const core::CommonPrincipalRef& Executor() const noexcept {
        return assigned_to?*assigned_to:creator;
    }
    std::string operation_key{};
    std::string plan_id{};
    core::Value offer{};
    std::string request_identity{};
    std::string title{};
    std::string intent{};
    std::string state{"planned"};
    std::optional<core::CommonScope> scope{};
    core::Value::Array program{};
    core::Value::Array results{};
    std::optional<core::Value> repeat{};
    core::Value round_input{};
    core::Value::Array rounds{};
    std::optional<core::Value> completion;
    std::string completion_id;
    core::u64 dispatched{};
    core::Value::Array changes;
    void DecideCompletion();
    core::Value outcome{};
    [[nodiscard]] bool BeginRound(std::string& error);
    [[nodiscard]] bool EndRound();
    std::string problem{};
    std::string active_step{};
    std::string run_key{};
    std::optional<core::CommonResourceRef> run_parent{};
    std::optional<core::CommonResourceRef> execution_operation{};
    struct InstancePulse {
        std::atomic<core::u64> generation{};
        std::optional<std::pair<core::u64,core::i64>> boundary;
    };
    struct AwaitedResult {
        core::CommonResourceRef task;
        core::CommonRequestContext context;
        core::u64 remaining{};
        std::shared_ptr<InstancePulse> signal{};
        core::u64 observed{};
        bool next_round{};
        std::shared_ptr<InstancePulse> criterion{};
        core::u64 seen_criterion{};
    };
    std::optional<AwaitedResult> awaiting;
    std::shared_ptr<ProgramProgress> progress{};
    core::Value evaluation;
    core::Value pending_result;
    std::string candidate_id;
    core::Value::Array reviews;
    std::uint64_t plan_revision{1};
    std::vector<std::string> plan_steps{};
    std::optional<core::CommonResourceRef> budget_ref{};
    std::optional<core::CommonResourceRef> world_ref{};
    std::string updated_at{};

    [[nodiscard]] core::Value ToValue() const;
    [[nodiscard]] static bool FromValue(const core::Value& v, PlatformTaskRecord& out);
};

class AgentExtensionWorkbench {
public:
    static constexpr std::array<std::string_view, 23> kExtensionToolNames = {
        "worldloom_register_provider_contract",
        "worldloom_list_provider_contracts",
        "worldloom_set_provider_contract",
        "worldloom_review_model_result",
        "worldloom_list_extensions",
        "worldloom_get_extension",
        "worldloom_list_model_tasks",
        "worldloom_get_model_task",
        "worldloom_reassign_model_task",
        "worldloom_update_model_lease",
        "worldloom_cancel_model_task",
        "worldloom_create_extension",
        "worldloom_update_extension",
        "worldloom_build_extension",
        "worldloom_test_extension",
        "worldloom_register_model",
        "worldloom_request_model_task",
        "worldloom_claim_model_task",
        "worldloom_submit_model_result",
        "worldloom_submit_action",
        "worldloom_advance_action",
        "worldloom_get_action_result",
        "worldloom_check_compatibility",
    };

    static constexpr std::string_view kPlatformMcpToolNames[] = {
        // Intent, tasks, objectives and budgets
        "worldloom_create_task",
        "worldloom_get_task",
        "worldloom_list_tasks",
        "worldloom_revise_task_plan",
        "worldloom_control_task",
        "worldloom_register_objective",
        "worldloom_propose_objective",
        "worldloom_list_objectives",
        "worldloom_get_objective",
        "worldloom_evaluate_objective",
        "worldloom_list_resource_budgets",
        "worldloom_close_resource_budget",
        "worldloom_create_resource_budget",
        "worldloom_get_resource_budget",
        "worldloom_revise_resource_budget",
        "worldloom_create_draft_branch",
        "worldloom_merge_world_draft",
        "worldloom_create_class_revision",
        "worldloom_list_classes",
        "worldloom_get_class_revision",
        // Group D additions: entity query, runtime control & operation explain (5)
        "worldloom_query_entity",
        "worldloom_get_world_runtime",
        "worldloom_set_world_execution",
        "worldloom_request_world_advancement",
        "worldloom_list_operations",
        "worldloom_explain_operation",
        "worldloom_recover_operation",
        // Group E: world branching, adoption & history rewrite (6)
        "worldloom_create_world_branch",
        "worldloom_plan_branch_adoption",
        "worldloom_apply_branch_adoption",
        "worldloom_plan_history_change",
        "worldloom_apply_history_change",
        "worldloom_get_history_change",
        // Group F: application bindings & durable subscriptions (7)
        "worldloom_list_application_bindings",
        "worldloom_list_subscriptions",
        "worldloom_reveal_subscription",
        "worldloom_create_application_binding",
        "worldloom_get_application_binding",
        "worldloom_close_application_binding",
        "worldloom_create_subscription",
        "worldloom_read_subscription",
        "worldloom_ack_subscription",
        "worldloom_close_subscription",
        // Actor control bindings and decisions
        "worldloom_plan_control_change",
        "worldloom_apply_control_change",
        "worldloom_get_control_binding",
        "worldloom_list_control_bindings",
        "worldloom_list_control_intents",
        "worldloom_propose_control_intent",
        "worldloom_decide_control_intent",
        // Group H: cross-world & external system connections (10)
        "worldloom_get_connection_endpoints",
        "worldloom_list_world_connections",
        "worldloom_list_external_connections",
        "worldloom_list_connection_operations",
        "worldloom_set_world_connection",
        "worldloom_set_external_connection",
        "worldloom_plan_world_connection",
        "worldloom_apply_world_connection",
        "worldloom_get_world_connection",
        "worldloom_submit_connection_operation",
        "worldloom_plan_external_connection",
        "worldloom_apply_external_connection",
        "worldloom_get_external_connection",
        "worldloom_submit_external_input",
        "worldloom_submit_external_operation",
        "worldloom_get_external_operation",
        // Group I: world migration & data retention (5)
        "worldloom_plan_world_migration",
        "worldloom_apply_world_migration",
        "worldloom_plan_data_retention",
        "worldloom_apply_data_retention",
        "worldloom_get_data_retention",
        "worldloom_list_change_candidates",
        "worldloom_propose_adoption_policy",
        "worldloom_confirm_adoption_policy",
        "worldloom_adopt_change",
        "worldloom_get_change_candidate",
        "worldloom_resolve_adoption_policy",
        "worldloom_initialize_adoption_policy",
        "worldloom_review_change",
        "worldloom_revoke_change_review",
    };

    AgentExtensionWorkbench(AuthoringWorkbenchService& wb, ModelExecutionService& exec);

    ~AgentExtensionWorkbench();

    void BindPlatformServices(PlatformServiceBindings bindings);
    void PauseProgramExecution();
    void ResumeReadyPrograms();
    [[nodiscard]] bool SignalInstance(const std::string& instance,core::u64 revision,core::i64 time,bool force=false);
    void ProcessSignals();
    void ReleaseSignal() noexcept {signal_pending_.store(false);}

    [[nodiscard]] kernel::BranchAndAdoptionService& Branches();
    [[nodiscard]] kernel::HistoryAndRecomputeService& History();
    [[nodiscard]] kernel::EntityLifecycleAndTopologyService& Lifecycle();
    [[nodiscard]] kernel::DataRetentionAndDisposalService& Retention();
    void AppendAudit(observability::AuditOpcode opcode, core::u64 actor, core::u32 tick, std::span<const core::u8> payload);
    [[nodiscard]] std::vector<observability::AuditLogEntryPOD> SnapshotAudit();
    [[nodiscard]] bool RestoreAudit(std::vector<observability::AuditLogEntryPOD> entries);
    [[nodiscard]] observability::CryptographicAuditLedger& AuditLedger();
    [[nodiscard]] std::vector<observability::AuditLogEntryPOD>& AuditEntries();
    [[nodiscard]] std::vector<core::CommonScope> AssignedTaskScopes(
        const core::CommonPrincipalRef& viewer,std::string_view now) const;
    [[nodiscard]] core::Value ClassVersions() const;

    void SetArtifactOutputDirectory(std::string dir_path);

    [[nodiscard]] std::optional<std::vector<core::u8>> GetCompiledWasmBytes(std::string_view capability_id) const;

    [[nodiscard]] std::shared_ptr<DynamicLibraryHandle> GetLoadedNativeLibrary(std::string_view capability_id) const;

    [[nodiscard]] bool EvaluateRegisteredCapabilityI64(
        std::string_view capability_id,
        std::span<const std::int64_t> arguments,
        std::int64_t& out_val
    ) const;

    [[nodiscard]] bool EvaluateRegisteredCapabilityI64(std::string_view capability_id,
            std::int64_t argument,std::int64_t& out_val) const {
        return EvaluateRegisteredCapabilityI64(capability_id,std::span<const std::int64_t>(&argument,1),out_val);
    }

    [[nodiscard]] bool EvaluateRegisteredModelI64(const core::CommonVersionRef& model,
        std::span<const std::int64_t> arguments,std::int64_t& out_val) const;
    [[nodiscard]] std::optional<RegisteredModelArtifact> RegisteredVersion(
        const core::CommonVersionRef& model) const;
    [[nodiscard]] core::Value RegisteredInterfaces() const;
    void AdoptRelease(const CommonWorldReleaseRecord& release);
    [[nodiscard]] std::optional<PlatformTaskRecord> FindOfferTask(std::string_view ticket) const;
    [[nodiscard]] std::optional<PlatformTaskRecord> FindTaskForRequest(const core::CommonPrincipalRef& creator,
                                                                      std::string_view key) const;
    [[nodiscard]] AuthoringWorkbenchService& Workbench() noexcept { return wb_; }
    [[nodiscard]] ModelExecutionService& Execution() noexcept { return exec_; }
    [[nodiscard]] core::AuthorizationService& Authorization() noexcept { return wb_.Authorization(); }
    [[nodiscard]] const core::AuthorizationService& Authorization() const noexcept { return wb_.Authorization(); }

    [[nodiscard]] std::vector<CommonServiceProfile> ListServiceProfiles() const;

    // Only self-contained, registered modules can be embedded into independent worlds.
    [[nodiscard]] std::vector<ExtensionTaskRecord> RegisteredModelSources() const;
    [[nodiscard]] bool CalculateScalar(const core::CommonVersionRef& ref,const core::Value& values,
        core::Value& result,std::string& error) const;

    [[nodiscard]] std::optional<ExtensionTaskRecord> GetExtensionTask(
        const core::CommonResourceRef& task_ref
    ) const;

    [[nodiscard]] std::optional<RegisteredModelArtifact> GetRegisteredModelForCapability(
        std::string_view capability_id
    ) const;

    [[nodiscard]] std::optional<kernel::WorldSnapshot> GetExtensionWorldSnapshot(
        const core::CommonResourceRef& world_ref
    ) const;

    [[nodiscard]] core::CommonToolResult InvokeToolValue(
        std::string_view tool_name,
        const core::Value& arguments,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc(),
        std::shared_ptr<std::atomic_bool> cancellation = {}, TaskCall invocation=TaskCall::Ordinary
    );

    [[nodiscard]] bool SaveToDirectory(const std::string& dir) const;

    [[nodiscard]] bool LoadFromDirectory(const std::string& dir);

    [[nodiscard]] core::Value InspectExtensionState() const;

private:
    [[nodiscard]] static bool IsExtensionTool(std::string_view name) noexcept;
    [[nodiscard]] static bool IsPlatformMcpTool(std::string_view name) noexcept;

    [[nodiscard]] core::CommonToolResult DispatchPlatformMcpToolLocked(
        std::string_view tool_name,
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp, std::unique_lock<std::mutex>& lock,
        std::shared_ptr<std::atomic_bool> cancellation,TaskCall invocation
    );

    void AppendAuditEntryLocked(
        observability::AuditOpcode opcode,
        std::string_view actor_subject,
        std::string_view payload_summary
    );

    [[nodiscard]] static core::CommonToolResult MakePreAcceptanceError(
        core::ServiceErrorCode code,
        std::string phase,
        std::string reason,
        std::vector<core::CommonResourceRef> targets,
        std::vector<core::CommonRecoveryAction> recovery = {},
        std::optional<core::CommonTypedValue> details = std::nullopt
    );

    [[nodiscard]] core::CommonToolResult InterceptPublishWorld(
        const core::Value& arguments,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult InterceptCreateWorld(
        const core::Value& arguments,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult InterceptQueryWorld(
        const core::Value& arguments,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult ProviderToolLocked(std::string_view name,const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,const core::Value& input,std::string_view now,std::unique_lock<std::mutex>& lock);
    [[nodiscard]] bool ComputeRegisteredLocked(ModelComputeTaskRecord& task,const core::CommonResourceRef& operation,
                                                core::Value& result,core::ServiceErrorCode& code,std::string& error);
    [[nodiscard]] bool ProviderCanClaim(const ModelComputeTaskRecord& task,const core::CommonPrincipalRef& principal) const;
    [[nodiscard]] bool TaskInputsCurrent(const ModelComputeTaskRecord& task,std::unique_lock<std::mutex>& lock);
    [[nodiscard]] bool TaskBoundaryCurrent(const core::CommonSnapshotRef& boundary,const core::CommonScope& scope,
        core::CommonPrincipalRef requester,
        std::unique_lock<std::mutex>& lock);
    std::map<core::CommonVersionRef,ProviderContract> provider_contracts_{};

    // --- M5 Tool Handlers ---

    [[nodiscard]] core::CommonToolResult HandleCreateExtensionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult HandleUpdateExtensionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult HandleBuildExtensionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult HandleTestExtensionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult HandleRegisterModelLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult HandleRequestModelTaskLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp,std::unique_lock<std::mutex>& lock
    );

    [[nodiscard]] core::CommonToolResult HandleClaimModelTaskLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp,std::unique_lock<std::mutex>& lock
    );

    [[nodiscard]] core::CommonToolResult HandleTaskDirectoryLocked(std::string_view name,
        const core::CommonPrincipalRef& principal,const core::CommonRequestContext& ctx,
        const core::Value& input,std::string_view now_timestamp);
    [[nodiscard]] core::CommonToolResult HandleLeaseChangeLocked(std::string_view name,
        const core::CommonPrincipalRef& principal,const core::CommonRequestContext& ctx,
        const core::Value& input,std::string_view now_timestamp,std::unique_lock<std::mutex>& lock);
    [[nodiscard]] core::CommonToolResult HandleSubmitModelResultLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp,std::unique_lock<std::mutex>& lock
    );

    void InterruptTaskActionsLocked(PlatformTaskRecord& task,const core::CommonPrincipalRef& principal,
        std::unique_lock<std::mutex>& lock);

    [[nodiscard]] core::CommonToolResult HandleSubmitActionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp, std::unique_lock<std::mutex>& lock,bool advance
    );

    [[nodiscard]] core::CommonToolResult HandleGetActionResultLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp,std::unique_lock<std::mutex>& lock
    );

    [[nodiscard]] core::CommonToolResult HandleCheckCompatibilityLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult StoreResultLocked(
        const core::CommonResourceRef& operation,const core::CommonResourceRef& target,
        const core::CommonTypedValue& data,std::vector<core::CommonVersionRef> artifacts={},
        std::vector<core::CommonSnapshotRef> boundaries={},std::string receipt_kind="receipt");
    void QueueReadyProgramsLocked();
    [[nodiscard]] core::CommonToolResult ExecuteProgramLocked(PlatformTaskRecord& task,
        const core::CommonResourceRef& op_ref,const core::CommonPrincipalRef& principal,const core::CommonRequestContext& ctx,
        const std::shared_ptr<std::atomic_bool>& cancellation,core::u64 batch,bool continue_on_result,std::unique_lock<std::mutex>& lock);
    [[nodiscard]] bool SaveExtensionStateLocked(const std::string& dir) const;

    [[nodiscard]] bool LoadExtensionStateFromValueLocked(const core::Value& doc);

    [[nodiscard]] std::string ArtifactOutputDirLocked();

    [[nodiscard]] static bool ExecuteArtifactQueryLocked(
        std::string_view format,
        const WasmBytecodeModule* wasm_mod,
        const DynamicLibraryHandle* native_lib,
        ProcessWorkerSandboxHost* worker_host,
        const std::string& entry,std::span<const std::int64_t> arguments,
        std::int64_t& out_val,
        std::string* out_diag = nullptr
    );

    [[nodiscard]] bool InstallExecutableArtifactLocked(const RegisteredModelArtifact& mod,
            const ExecutionBindingDeclaration* pending=nullptr);
    void PublishArtifactCapability(const RegisteredModelArtifact& model);

    [[nodiscard]] bool BindFlowLocked(const ExtensionTaskRecord& task,ExtensionFlow& graph,
                                     std::string& diagnostic) const;
    [[nodiscard]] bool PrepareInvocationLocked(const ExtensionFlow& graph,std::span<const std::int64_t> arguments,
                                               std::vector<std::int64_t>& bound,std::string& diagnostic) const;
    [[nodiscard]] bool BuildScalarLocked(const ExtensionTaskRecord& task,CompiledScalar& result,
        std::string& diagnostic,bool loading=false) const;
    [[nodiscard]] bool CalculateScalarLocked(const core::CommonVersionRef& ref,const core::Value& values,
        core::Value& result,std::string& error) const;
    [[nodiscard]] bool InvokeModelLocked(const core::CommonVersionRef& ref,
        std::span<const std::int64_t> arguments,std::int64_t& answer) const;

    [[nodiscard]] bool EvaluateModelI64Locked(
        const core::CommonVersionRef& model,
        std::span<const std::int64_t> arguments,
        std::int64_t& out_val
    ) const;

    mutable std::mutex mutex_;
    AuthoringWorkbenchService& wb_;
    ModelExecutionService& exec_;

    std::string custom_artifact_dir_{};
    mutable std::string auto_artifact_dir_{};
    std::uint64_t next_ext_seq_{0};
    std::uint64_t next_mtask_seq_{0};
    // Preserve previously stored payloads without treating them as runtime state.
    core::Value::Array stored_world_payloads_;
    std::optional<core::u64> stored_world_sequence_;
    std::map<core::CommonResourceRef, ExtensionTaskRecord> extension_tasks_;
    std::map<std::string,core::CommonVersionRef> models_by_capability_;
    std::map<core::CommonVersionRef,RegisteredModelArtifact> model_versions_;
    std::map<core::CommonVersionRef,CompiledScalar> scalar_versions_;
    std::map<std::string, std::shared_ptr<const WasmBytecodeModule>> wasm_modules_by_content_;
    std::map<std::string, std::shared_ptr<DynamicLibraryHandle>> native_libs_by_content_;
    std::map<std::string,InstalledCalculation::Handle> integer_models_;
    std::map<core::CommonVersionRef, std::vector<core::CommonVersionRef>> release_to_models_;
    std::map<core::CommonResourceRef, ModelComputeTaskRecord> model_tasks_;
    std::map<core::CommonResourceRef, core::Value> action_results_;

    // Platform services (external host bindings or owned defaults) and task records
    PlatformServiceBindings external_bindings_{};
    std::unique_ptr<kernel::BranchAndAdoptionService> owned_branches_{};
    std::unique_ptr<kernel::HistoryAndRecomputeService> owned_history_{};
    std::unique_ptr<kernel::EntityLifecycleAndTopologyService> owned_lifecycle_{};
    std::unique_ptr<kernel::DataRetentionAndDisposalService> owned_retention_{};
    std::unique_ptr<observability::CryptographicAuditLedger> owned_audit_ledger_{};
    std::vector<observability::AuditLogEntryPOD> owned_audit_entries_{};
    std::mutex audit_mutex_;
    AuthoringClasses class_versions_;

    std::uint64_t next_platform_seq_{0};
    std::map<core::CommonResourceRef,core::u64> resource_revisions_{};
    std::map<core::CommonVersionRef,WorldObjective> objectives_;
    [[nodiscard]] bool MayUseExtensionLocked(const ExtensionTaskRecord& task,
        const core::CommonPrincipalRef& viewer,const core::CommonScope& area,std::string_view now,bool write) const;
    std::map<core::CommonResourceRef, PlatformTaskRecord> platform_tasks_{};
    std::set<core::CommonResourceRef> queued_resumes_;
    std::mutex signal_mutex_;
    std::map<std::string,std::weak_ptr<PlatformTaskRecord::InstancePulse>> instance_signals_;
    std::atomic_bool signal_pending_{};
    std::shared_ptr<PlatformTaskRecord::InstancePulse> WatchInstance(const std::string& key);
    bool programs_stopping_{};
    std::map<core::CommonResourceRef,std::shared_ptr<std::atomic_bool>> executing_programs_{};
    std::map<std::string, core::Value> planned_changes_{};
    std::map<std::string, core::Value> history_change_records_{};
    std::map<std::string, core::Value> retention_records_{};
    std::map<std::string, core::Value> external_op_records_{};
    std::map<std::string, core::Value> world_connections_meta_{};
    std::map<std::string, core::Value> external_connections_meta_{};
};

} // namespace worldloom::package
