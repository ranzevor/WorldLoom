#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/platform_paths.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/package/process_worker_sandbox.hpp>
#include <worldloom/package/wasm_bytecode_vm.hpp>
#include <worldloom/package/wasm_sandbox.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace worldloom::package {

// --- M5.execution: Model SDK & Execution Profiles (DS3-MODEL-15, DS3-MODEL-16, EX-EXEC-01..05) ---

enum class ExecutionProfileKind : std::uint8_t {
    IN_PROCESS_NATIVE = 1,
    WORKER_PROCESS = 2,
    WASM_SANDBOX = 3,
    REMOTE_PROVIDER = 4,
    PORTABLE_SCALAR = 5,
};

[[nodiscard]] constexpr std::string_view ToString(ExecutionProfileKind k) noexcept {
    switch (k) {
        case ExecutionProfileKind::IN_PROCESS_NATIVE: return "in_process_native";
        case ExecutionProfileKind::WORKER_PROCESS: return "worker_process";
        case ExecutionProfileKind::WASM_SANDBOX: return "wasm_sandbox";
        case ExecutionProfileKind::REMOTE_PROVIDER: return "remote_provider";
        case ExecutionProfileKind::PORTABLE_SCALAR: return "portable_scalar";
    }
    return "in_process_native";
}

[[nodiscard]] constexpr bool ParseExecutionProfileKind(std::string_view s, ExecutionProfileKind& out) noexcept {
    if (s == "in_process_native") { out = ExecutionProfileKind::IN_PROCESS_NATIVE; return true; }
    if (s == "worker_process") { out = ExecutionProfileKind::WORKER_PROCESS; return true; }
    if (s == "wasm_sandbox") { out = ExecutionProfileKind::WASM_SANDBOX; return true; }
    if (s == "portable_scalar") { out = ExecutionProfileKind::PORTABLE_SCALAR; return true; }
    if (s == "remote_provider") { out = ExecutionProfileKind::REMOTE_PROVIDER; return true; }
    return false;
}

enum class CatalogModelLifecycleStage : std::uint8_t {
    DECLARED = 1,
    BUILT = 2,
    TESTED = 3,
    REGISTERED = 4,
    ADOPTED = 5,
};

[[nodiscard]] constexpr std::string_view ToString(CatalogModelLifecycleStage s) noexcept {
    switch (s) {
        case CatalogModelLifecycleStage::DECLARED: return "declared";
        case CatalogModelLifecycleStage::BUILT: return "built";
        case CatalogModelLifecycleStage::TESTED: return "tested";
        case CatalogModelLifecycleStage::REGISTERED: return "registered";
        case CatalogModelLifecycleStage::ADOPTED: return "adopted";
    }
    return "declared";
}

[[nodiscard]] constexpr bool ParseCatalogModelLifecycleStage(std::string_view s, CatalogModelLifecycleStage& out) noexcept {
    if (s == "declared") { out = CatalogModelLifecycleStage::DECLARED; return true; }
    if (s == "built") { out = CatalogModelLifecycleStage::BUILT; return true; }
    if (s == "tested") { out = CatalogModelLifecycleStage::TESTED; return true; }
    if (s == "registered") { out = CatalogModelLifecycleStage::REGISTERED; return true; }
    if (s == "adopted") { out = CatalogModelLifecycleStage::ADOPTED; return true; }
    return false;
}

struct ExecutionIsolationRequirements {
    bool require_readonly_input{true};
    bool require_candidate_output{true};
    bool require_controlled_memory{false};
    bool require_process_fault_isolation{false};
    bool require_external_operation_restriction{true};

    [[nodiscard]] bool operator==(const ExecutionIsolationRequirements&) const = default;
};

struct ExecutionBindingDeclaration {
    core::CommonVersionRef binding_ref{};
    core::CommonVersionRef model_ref{};
    std::string artifact_content_id{};
    ExecutionProfileKind profile_kind{ExecutionProfileKind::IN_PROCESS_NATIVE};
    std::string adapter_id{"native.inproc"};
    std::string adapter_version{"1"};
    core::CommonPrincipalRef execution_principal{};
    bool provides_readonly_input{true};
    bool provides_candidate_output{true};
    bool provides_controlled_memory{false};
    bool provides_process_fault_isolation{false};
    bool provides_exit_detection_and_recovery{false};
    std::set<std::string> allowed_init_files{};
    std::set<std::string> allowed_runtime_files{};
    std::set<std::string> allowed_world_views{};
    std::set<std::string> allowed_network_endpoints{};
    std::set<std::string> allowed_host_tools{};
    std::uint64_t max_memory_bytes{16ULL * 1024ULL * 1024ULL};
    std::uint64_t max_fuel_per_call{1'000'000ULL};
    std::uint64_t timeout_ms{1000ULL};
    bool allow_provider_retention{false};
    CatalogModelLifecycleStage lifecycle_stage{CatalogModelLifecycleStage::REGISTERED};

    [[nodiscard]] bool operator==(const ExecutionBindingDeclaration&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, ExecutionBindingDeclaration& out);
};

struct IsolationCheckReport {
    bool compatible{false};
    std::vector<std::string> missing_guarantees{};
    std::string interface_readonly_scope{};
    std::string controlled_memory_scope{};
    std::string process_fault_isolation_scope{};
    std::string external_operation_scope{};
    std::optional<core::CommonServiceError> error{};

    [[nodiscard]] bool operator==(const IsolationCheckReport&) const = default;
};

enum class ExecutionCallPhase : std::uint8_t {
    INITIALIZE = 1,
    VALIDATE = 2,
    RUNTIME = 3,
    MIGRATE = 4,
};

struct HostCallAttempt {
    ExecutionCallPhase phase{ExecutionCallPhase::RUNTIME};
    std::string kind{}; // "file_read", "world_view_read", "network_call", "host_tool_call", "external_operation"
    std::string target{};
    std::optional<core::CommonPrincipalRef> external_principal{};
    std::optional<core::CommonResourceRef> external_permit_ref{};
};

struct HostCallResult {
    bool allowed{false};
    std::string violated_scope{}; // "file_scope", "world_view_scope", "network_scope", "tool_scope", "external_permit_scope"
    core::Value payload{};
    std::optional<core::CommonServiceError> error{};
};

enum class WorkerTaskState : std::uint8_t {
    QUEUED = 1,
    RUNNING = 2,
    EXITED_PREMATURELY = 3,
    COMPLETED = 4,
    REASSIGNED = 5,
    FAILED = 6,
};

struct WorkerProcessTaskRecord {
    core::CommonResourceRef task_ref{};
    core::CommonVersionRef binding_ref{};
    core::CommonVersionRef model_ref{};
    std::string business_key{};
    std::string worker_instance_id{};
    std::string reason{};
    WorkerTaskState state{WorkerTaskState::QUEUED};
    bool worker_exited_unexpectedly{false};
    bool result_saved_before_exit{false};
    bool eligible_for_commit{false};
    std::uint32_t reassignment_count{0};
    std::uint32_t commit_count{0};
    std::optional<core::CommonTypedValue> output{};
    core::CommonResourceRef operation_ref{};
    std::string interface_readonly_scope{};
    std::string process_fault_isolation_scope{};
};

[[nodiscard]] bool ExecuteWorkerMessage(std::string_view executable,const std::vector<std::string>& arguments,
    const core::Value& request,std::uint64_t timeout_ms,std::uint32_t retries,core::Value& result,
    WorkerProcessTaskRecord& record,const std::string& receipt_path={},const core::Value* identity=nullptr);

struct InFlightDriverLease {
    std::shared_ptr<::worldloom::driver::IWorldDriver> driver_lease{};
    core::CommonResourceRef task_op_ref{};
    core::CommonVersionRef model_ref{};
    std::uint64_t input_world_revision{0};
    std::string state_range_id{};

    [[nodiscard]] ::worldloom::core::ErrorCode ExecuteStep(
        const ::worldloom::driver::WorldDriverContext& ctx,
        ::worldloom::driver::WorldPatchBatch& out_patches
    ) const noexcept {
        if (!driver_lease) return ::worldloom::core::ErrorCode::ERR_ROUTER_CAPABILITY_NOT_FOUND;
        return driver_lease->Step(ctx, out_patches);
    }

    void Release() noexcept {
        driver_lease.reset();
    }
};

struct WasmExecutionReport {
    std::string engine_id{"worldloom.wasm-mvp-interpreter/2"};
    core::CommonVersionRef binding_ref{};
    bool module_loaded{false};
    bool completed{false};
    bool trapped{false};
    ::worldloom::core::ErrorCode trap_code{::worldloom::core::ErrorCode::SUCCESS};
    std::uint64_t instructions_executed{0};
    std::uint64_t fuel_budget{0};
    std::uint64_t fuel_consumed{0};
    std::uint64_t elapsed_ns{0};
    std::uint16_t allocated_pages{0};
    bool partial_output_discarded{false};
    std::optional<core::Value> candidate{};
    std::optional<core::CommonServiceError> host_error{};
};

class ModelExecutionService {
public:
    explicit ModelExecutionService(std::string authority = "worldloom.local");

    ModelExecutionService(
        core::AuthorizationService& auth,
        core::OperationService& ops,
        core::BudgetService& budgets,
        std::string authority = "worldloom.local"
    );

    ModelExecutionService(const ModelExecutionService&) = delete;
    ModelExecutionService& operator=(const ModelExecutionService&) = delete;
    ModelExecutionService(ModelExecutionService&&) = delete;
    ModelExecutionService& operator=(ModelExecutionService&&) = delete;

    [[nodiscard]] const std::string& Authority() const noexcept { return authority_; }
    [[nodiscard]] core::AuthorizationService& Authorization() noexcept { return auth_; }
    [[nodiscard]] core::OperationService& Operations() noexcept { return ops_; }
    [[nodiscard]] core::BudgetService& Budgets() noexcept { return budgets_; }

    [[nodiscard]] core::CommonVersionRef SchemaRefFor(std::string_view name) const;

    // --- Catalog Registration & Isolation Checks (EX-EXEC-01, EX-EXEC-02) ---

    void RegisterExecutionBinding(ExecutionBindingDeclaration decl);

    [[nodiscard]] std::optional<ExecutionBindingDeclaration> GetExecutionBindingDeclaration(
        const core::CommonVersionRef& binding_ref
    ) const;

    [[nodiscard]] std::optional<ExecutionBindingDeclaration> GetModelExecutionBinding(
        const core::CommonVersionRef& model_ref
    ) const;

    [[nodiscard]] bool SetModelLifecycleStage(
        const core::CommonVersionRef& model_ref,
        CatalogModelLifecycleStage stage
    );

    [[nodiscard]] IsolationCheckReport CheckExecutionIsolation(
        const ExecutionIsolationRequirements& reqs,
        const ExecutionBindingDeclaration& decl
    ) const;

    // Attempts to verify and attach an execution binding to a world instance.
    // Rejects with WL_CAPABILITY_MISSING on isolation gap without altering prior attachment stage (EX-EXEC-01).
    [[nodiscard]] IsolationCheckReport TryAttachBindingToInstance(
        const core::CommonResourceRef& instance_ref,
        const ExecutionIsolationRequirements& reqs,
        const core::CommonVersionRef& binding_ref,
        const core::CommonPrincipalRef& actor,
        const core::CommonScope& scope,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] std::optional<core::CommonVersionRef> GetAttachedInstanceBinding(
        const core::CommonResourceRef& instance_ref
    ) const;

    // --- Initialization & Controlled Host Call Boundary (EX-EXEC-02) ---

    void RegisterExternalExecutionPermit(
        const core::CommonPrincipalRef& external_principal,
        const core::CommonResourceRef& permit_ref
    );

    [[nodiscard]] core::CommonToolResult InitializeExecutionBinding(
        const core::CommonVersionRef& binding_ref,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx,
        std::uint64_t budget_cost = 10,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] HostCallResult EvaluateHostCall(
        const core::CommonVersionRef& binding_ref,
        const HostCallAttempt& attempt
    ) const;

    // --- Driver replacement with owned in-flight leases (EX-EXEC-04) ---

    [[nodiscard]] bool RegisterOrHotSwapDriver(
        std::unique_ptr<::worldloom::driver::IWorldDriver> new_driver,
        const ::worldloom::driver::WorldDriverInitParams& init_params,
        const core::CommonVersionRef& new_model_ref
    ) noexcept;

    [[nodiscard]] InFlightDriverLease AcquireInFlightLease(
        const core::CommonResourceRef& task_op_ref,
        std::uint64_t input_world_revision,
        std::string state_range_id
    ) const;

    [[nodiscard]] ::worldloom::driver::IWorldDriver* GetActiveDriverBorrowed() const noexcept {
        return driver_host_.GetActiveDriver();
    }

    // --- Wasm Memory, Fuel Metering, Bytecode Runner & Trap Handling (EX-EXEC-05) ---

    [[nodiscard]] WasmExecutionReport ExecuteWasmBytecode(
        const core::CommonVersionRef& binding_ref,
        ::worldloom::package::WasmSandboxInstance& sandbox,
        std::span<const std::uint8_t> wasm_bytes,
        std::string_view entry_export,
        std::span<const WasmValue> args = {},
        std::vector<WasmValue>* out_results = nullptr,
        ::worldloom::driver::WorldPatchBatch* out_patches = nullptr,
        const IEntityStateSnapshotProvider* state_provider = nullptr,
        std::uint64_t world_tick = 0,
        ExecutionCallPhase phase = ExecutionCallPhase::RUNTIME,
        std::string* out_diag = nullptr
    ) const;

    // Real out-of-process worker execution over WLW1 OS pipes with receipt recovery, respawn, and timeout kill.
    [[nodiscard]] WorkerProcessTaskRecord ExecuteWorkerTaskLive(
        const core::CommonVersionRef& binding_ref,
        std::string_view worker_executable,
        const std::vector<std::string>& worker_args,
        const std::string& receipt_file_path,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx,
        const core::Value& request_payload,
        std::uint32_t max_retries = 1u,
        std::optional<std::uint64_t> override_timeout_ms = std::nullopt,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] bool LoadFromValue(const core::Value& v);
    void TakeLoadedBindings(ModelExecutionService&& source);

private:
    [[nodiscard]] HostCallResult EvaluateHostCallLocked(
        const core::CommonVersionRef& binding_ref,
        const HostCallAttempt& attempt
    ) const;

    mutable std::mutex mutex_;
    std::string authority_;
    std::unique_ptr<core::AuthorizationService> owned_auth_{};
    std::unique_ptr<core::OperationService> owned_ops_{};
    std::unique_ptr<core::BudgetService> owned_budgets_{};
    core::AuthorizationService& auth_;
    core::OperationService& ops_;
    core::BudgetService& budgets_;

    std::map<core::CommonVersionRef, ExecutionBindingDeclaration> bindings_;
    std::map<core::CommonVersionRef, core::CommonVersionRef> model_to_binding_;
    std::map<core::CommonResourceRef, core::CommonVersionRef> instance_attached_bindings_;
    std::map<core::CommonPrincipalRef, std::set<core::CommonResourceRef>> external_permits_;
    std::map<core::CommonResourceRef, WorkerProcessTaskRecord> worker_tasks_;

    ::worldloom::driver::WorldDriverHost driver_host_{};
    core::CommonVersionRef active_driver_model_ref_{};
};

} // namespace worldloom::package
