#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/json_schema.hpp>
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/kernel/definition_catalog.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_relations.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/observability/three_way_merge.hpp>
#include <worldloom/package/adoption_policy_service.hpp>
#include <worldloom/package/capability_contract.hpp>
#include <worldloom/package/compatibility_report_service.hpp>
#include <worldloom/core/platform_paths.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace worldloom::package {

struct CommonToolBinding {
    std::string name{};
    core::CommonVersionRef input_schema{};
    core::CommonVersionRef output_schema{};
    std::string completion_scope{"operation"};
    std::vector<core::CommonVersionRef> required_checks{};
    std::string persistence{"durable"};

    [[nodiscard]] bool operator==(const CommonToolBinding&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonToolBinding& out);
};

struct CommonServiceProfile {
    core::CommonVersionRef reference{};
    std::string contract_version{"1"};
    std::vector<core::CommonVersionRef> capabilities{};
    std::vector<core::CommonVersionRef> semantics{};
    std::vector<core::CommonVersionRef> execution_profiles{};
    std::vector<core::CommonVersionRef> storage_profiles{};
    core::CommonVersionRef authorization_binding{};
    core::CommonLimits limits{};
    std::vector<core::CommonVersionRef> evidence{};
    std::vector<CommonToolBinding> tools{};

    [[nodiscard]] bool operator==(const CommonServiceProfile&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonServiceProfile& out);
};

struct CommonCapabilityDescriptor {
    core::CommonVersionRef reference{};
    core::CommonVersionRef input_schema{};
    core::CommonVersionRef output_schema{};
    core::CommonVersionRef error_schema{};
    std::optional<core::CommonVersionRef> state_schema{};
    std::vector<core::CommonDependency> dependencies{};
    core::CommonTypedValue execution{};
    core::CommonTypedValue combination{};
    core::CommonTypedValue retention{};
    core::CommonTypedValue validation{};
    std::string availability{"registered"};
    std::vector<core::CommonVersionRef> compatible_profiles{};

    [[nodiscard]] bool operator==(const CommonCapabilityDescriptor&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonCapabilityDescriptor& out);
};

struct CommonCapabilityPage {
    core::CommonSnapshotRef catalog{};
    std::vector<CommonCapabilityDescriptor> entries{};
    bool complete{true};
    std::optional<std::string> next_cursor{};

    [[nodiscard]] bool operator==(const CommonCapabilityPage&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonCapabilityPage& out);
};

struct CommonDefinitionBody {
    core::CommonTypedValue content{};
    core::CommonVersionRef semantics{};
    std::vector<core::CommonDependency> dependencies{};

    [[nodiscard]] bool operator==(const CommonDefinitionBody&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonDefinitionBody& out);
};

struct CommonCompiledDefinition {
    core::CommonSnapshotRef candidate{};
    CommonDefinitionBody body{};
    std::string canonicalization{"worldloom.value/1"};
    std::string content_id{};
    std::vector<core::CommonVersionRef> evidence{};

    [[nodiscard]] bool operator==(const CommonCompiledDefinition&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonCompiledDefinition& out);
};

struct CommonDefinitionRecord {
    core::CommonVersionRef reference{};
    CommonDefinitionBody body{};
    std::string canonicalization{"worldloom.value/1"};
    core::CommonResourceRef source_operation{};

    [[nodiscard]] bool operator==(const CommonDefinitionRecord&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonDefinitionRecord& out);
};

struct CommonDraftRecord {
    core::CommonSnapshotRef draft{};
    core::CommonTypedValue content{};
    core::CommonVersionRef semantics{};
    core::CommonSnapshotRef catalog{};
    std::vector<core::CommonDependency> dependencies{};

    [[nodiscard]] bool operator==(const CommonDraftRecord&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonDraftRecord& out);
};

struct CommonDraftEditResult {
    CommonDraftRecord draft{};
    std::vector<core::CommonTypedValue> changes{};
    std::vector<core::CommonServiceError> diagnostics{};

    [[nodiscard]] bool operator==(const CommonDraftEditResult&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonDraftEditResult& out);
};

struct CommonValidationReport {
    core::CommonVersionRef reference{};
    core::CommonSnapshotRef draft{};
    core::CommonSnapshotRef catalog{};
    core::CommonVersionRef semantics{};
    core::CommonVersionRef execution_profile{};
    std::string outcome{"satisfied"};
    std::vector<core::CommonTypedValue> checks{};
    std::vector<core::CommonServiceError> diagnostics{};
    std::vector<core::CommonTypedValue> bindings{};

    [[nodiscard]] bool operator==(const CommonValidationReport&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonValidationReport& out);
};

struct CommonPreviewResult {
    core::CommonVersionRef reference{};
    core::CommonSnapshotRef draft{};
    core::CommonVersionRef validation{};
    core::CommonVersionRef execution_profile{};
    core::CommonSnapshotRef boundary{};
    core::CommonTypedValue recipe{};
    std::vector<core::CommonTypedValue> inputs{};
    std::vector<core::CommonTypedValue> queries{};
    std::vector<core::CommonTypedValue> results{};
    std::vector<core::CommonVersionRef> sources{};

    [[nodiscard]] bool operator==(const CommonPreviewResult&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonPreviewResult& out);
};

struct CommonWorldReleaseRecord {
    core::CommonVersionRef reference{};
    core::CommonSnapshotRef draft{};
    std::vector<core::CommonVersionRef> definitions{};
    core::CommonVersionRef semantics{};
    std::vector<core::CommonDependency> dependencies{};
    core::CommonVersionRef validation{};
    core::CommonVersionRef preview{};
    std::vector<core::CommonVersionRef> policies{};

    [[nodiscard]] bool operator==(const CommonWorldReleaseRecord&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonWorldReleaseRecord& out);
};

struct CommonInstanceResult {
    core::CommonResourceRef world{};
    core::CommonResourceRef instance{};
    core::CommonResourceRef branch{};
    core::CommonVersionRef release{};
    core::CommonSnapshotRef boundary{};
    core::CommonVersionRef execution_profile{};

    [[nodiscard]] bool operator==(const CommonInstanceResult&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonInstanceResult& out);
};

struct CommonWorldQueryResult {
    core::CommonSnapshotRef boundary{};
    core::CommonVersionRef semantics{};
    core::CommonTypedValue world_time{};
    core::CommonTypedValue view{};
    core::CommonTypedValue answer{};
    core::CommonTypedValue coverage{};
    std::optional<std::string> next_cursor{};

    [[nodiscard]] bool operator==(const CommonWorldQueryResult&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonWorldQueryResult& out);
};

struct CommonCheckpointResult {
    core::CommonVersionRef checkpoint{};
    core::CommonSnapshotRef boundary{};
    core::CommonVersionRef storage_profile{};
    std::vector<core::CommonPersistenceReceipt> persistence{};

    [[nodiscard]] bool operator==(const CommonCheckpointResult&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonCheckpointResult& out);
};

struct CommonRestoreResult {
    core::CommonSnapshotRef target{};
    core::CommonVersionRef checkpoint{};
    core::CommonVersionRef execution_profile{};
    core::CommonVersionRef storage_profile{};
    std::vector<core::CommonPersistenceReceipt> persistence{};

    [[nodiscard]] bool operator==(const CommonRestoreResult&) const = default;

    [[nodiscard]] core::Value ToValue() const;

    [[nodiscard]] static bool FromValue(const core::Value& v, CommonRestoreResult& out);
};

// --- Helper functions ---

[[nodiscard]] inline bool ComputeCommonDefinitionContentId(
    const CommonDefinitionBody& body,
    std::string& out_content_id,
    core::ValueLimits limits = {}
) {
    return core::ComputeDomainPrefixedContentId(
        "WorldLoomDefinition/1",
        body.ToValue(),
        out_content_id,
        limits);
}

struct WorldMigrationPlan {
    core::CommonResourceRef world{};
    core::CommonVersionRef source_release{};
    core::CommonVersionRef target_release{};
    std::uint64_t source_revision{0};
    bool compatible{false};
    std::string strategy{"compatible_update"};
    std::vector<std::string> warnings{};
    std::vector<std::string> manual_items{};
    std::optional<core::CommonServiceError> error{};
    [[nodiscard]] std::string Identity() const;
};

// --- Unified Common Authoring Service & Workbench (M4.authoring) ---

struct AuthoringRuntimeSnapshot {
    std::uint64_t revision = 0;
    std::int64_t time = 0;
    core::Value data;
};

class AuthoringWorldRuntime {
public:
    virtual ~AuthoringWorldRuntime() = default;
    [[nodiscard]] virtual std::optional<AuthoringRuntimeSnapshot> Query(const core::Value& query) const = 0;
    [[nodiscard]] virtual std::optional<AuthoringRuntimeSnapshot> Save() const = 0;
    [[nodiscard]] virtual kernel::WorldRuntime* KernelRuntime() noexcept { return nullptr; }
    [[nodiscard]] virtual const kernel::WorldRuntime* KernelRuntime() const noexcept { return nullptr; }
    [[nodiscard]] virtual bool PlanMigrationTo(
        const CommonWorldReleaseRecord& /*target_release*/,
        WorldMigrationPlan& out_plan
    ) const {
        out_plan.compatible = false;
        out_plan.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CAPABILITY_MISSING, "decide",
            "Runtime release migration requires a model migration", {out_plan.world});
        return false;
    }
    [[nodiscard]] virtual bool ApplyMigrationTo(
        const CommonWorldReleaseRecord& /*target_release*/,
        std::string* error_out
    ) {
        if (error_out) *error_out = "Runtime release migration requires a model migration";
        return false;
    }
};

class AuthoringWorkbenchService {
public:
    using WorldRuntimeFactory = std::function<std::unique_ptr<AuthoringWorldRuntime>(
        const CommonInstanceResult&, const CommonDefinitionRecord&, const core::Value*, std::string&)>;

    static inline const std::vector<std::string> kFirstBatchToolNames{
        "worldloom_list_capabilities",
        "worldloom_compile_definition",
        "worldloom_register_definition",
        "worldloom_get_definition",
        "worldloom_create_world_draft",
        "worldloom_get_world_draft",
        "worldloom_edit_world_draft",
        "worldloom_validate_world_draft",
        "worldloom_preview_world",
        "worldloom_publish_world",
        "worldloom_create_world",
        "worldloom_query_world",
        "worldloom_create_checkpoint",
        "worldloom_restore_checkpoint",
        "worldloom_get_operation",
    };

    explicit AuthoringWorkbenchService(std::string authority = "worldloom.local");

    [[nodiscard]] const std::string& Authority() const noexcept { return authority_; }
    [[nodiscard]] core::AuthorizationService& Authorization() noexcept { return auth_; }
    [[nodiscard]] const core::AuthorizationService& Authorization() const noexcept { return auth_; }
    [[nodiscard]] core::OperationService& Operations() noexcept { return ops_; }
    [[nodiscard]] const core::OperationService& Operations() const noexcept { return ops_; }
    [[nodiscard]] core::BudgetService& Budgets() noexcept { return budgets_; }
    [[nodiscard]] CompatibilityReportService& Compatibility() noexcept { return compat_; }
    [[nodiscard]] AdoptionPolicyService& Policies() noexcept { return policies_; }

    template <typename Fn>
    auto WithWorldKernelRuntime(const core::CommonResourceRef& world_ref, Fn&& fn)
        -> decltype(fn(std::declval<kernel::WorldRuntime&>())) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = worlds_.find(world_ref);
        if (it == worlds_.end()) {
            throw std::out_of_range("World not found for WithWorldKernelRuntime");
        }
        auto& sw = it->second;
        kernel::WorldRuntime* target_rt = sw.runtime ? sw.runtime->KernelRuntime() : nullptr;
        if (!target_rt) throw std::out_of_range("World has no workbench-owned kernel");
        using RetT = decltype(fn(*target_rt));
        if constexpr (std::is_void_v<RetT>) {
            fn(*target_rt);
            sw.world_time=target_rt->GetWorldTime();
            sw.revision=target_rt->GetRevision();
            sw.last_instance.boundary.revision=core::FormatRevisionU64(sw.revision);
        } else {
            auto res = fn(*target_rt);
            sw.world_time=target_rt->GetWorldTime();
            sw.revision=target_rt->GetRevision();
            sw.last_instance.boundary.revision=core::FormatRevisionU64(sw.revision);
            return res;
        }
    }

    [[nodiscard]] std::optional<kernel::WorldSnapshot> GetWorldKernelSnapshot(
        const core::CommonResourceRef& world_ref
    ) const;

    [[nodiscard]] bool RegisterWorldRuntimeFactory(core::CommonVersionRef schema, WorldRuntimeFactory factory);

    using HostedCheckpointAccess = std::function<std::optional<core::CommonServiceError>(
        const core::CommonPrincipalRef&,const core::CommonScope&,const core::CommonSnapshotRef&,
        const core::CommonVersionRef*,const core::CommonVersionRef*,const core::CommonTypedValue*,
        core::CommonVersionRef&,core::CommonSnapshotRef&,core::PersistenceLevel&)>;
    void BindHostedCheckpoints(HostedCheckpointAccess access);

    // In-process application adapters share the workbench's live instance and restore boundary.
    template<bool Write, class Access>
    [[nodiscard]] bool UseWorldRuntime(
        const core::CommonScope& scope, const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp, Access&& access
    ) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!scope.world || !scope.instance || !scope.branch) return false;
        const auto it = worlds_.find(*scope.world);
        if (it == worlds_.end() || !it->second.runtime || !MatchesRuntimeScope(it->second, scope)) return false;
        const auto decision = auth_.EvaluateAuthorization(core::CommonAuthorizationRequest{
            *scope.world, principal, Write ? "world:interact" : "world:query", {*scope.instance}, scope,
            "world_application", it->second.last_instance.release.content_id,
            Write ? core::AuthorizationPhase::DECIDE : core::AuthorizationPhase::DELIVER},
            now_timestamp);
        if (decision.outcome != core::AuthorizationOutcome::ALLOWED) return false;
        if constexpr (Write) return access(*it->second.runtime);
        else return access(std::as_const(*it->second.runtime));
    }

    [[nodiscard]] core::CommonVersionRef SchemaRefFor(std::string_view def_name) const;

    [[nodiscard]] core::CommonVersionRef ScalarProfileRef() const { return scalar_profile_ref_; }
    [[nodiscard]] core::CommonVersionRef RelationsProfileRef() const { return relations_profile_ref_; }
    [[nodiscard]] core::CommonVersionRef ScalarSemanticsRef() const { return scalar_semantics_ref_; }
    [[nodiscard]] core::CommonVersionRef RelationsSemanticsRef() const { return relations_semantics_ref_; }
    [[nodiscard]] core::CommonVersionRef ReferenceV2SemanticsRef() const { return ref_v2_semantics_ref_; }
    [[nodiscard]] core::CommonVersionRef DefaultExecutionProfileRef() const { return wlc1_v2_exec_ref_; }
    [[nodiscard]] core::CommonVersionRef RelationsExecutionProfileRef() const { return wlc1_v3_exec_ref_; }
    [[nodiscard]] core::CommonVersionRef DefaultStorageProfileRef() const { return wlj1_storage_ref_; }
    [[nodiscard]] core::CommonVersionRef WalStorageProfileRef() const { return wal1_storage_ref_; }
    [[nodiscard]] core::CommonSnapshotRef CatalogSnapshotRef() const;
    [[nodiscard]] const core::CommonResourceRef& CatalogResource() const noexcept { return catalog_ref_; }

    void SetCatalogRevision(std::uint64_t rev);

    std::uint64_t AdvanceCatalogRevision();

    void SetProfilePreviewAdapterAvailable(const core::CommonVersionRef& profile_ref, bool available);

    void SetProfileOrderGuardAvailable(const core::CommonVersionRef& profile_ref, bool available);

    void SetProfileLimits(const core::CommonVersionRef& profile_ref, const core::CommonLimits& limits);

    void SetSimulateNextPersistFailure(bool fail);

    [[nodiscard]] bool SetPersistenceDirectory(const std::string& dir);
    [[nodiscard]] std::string PersistenceDirectory() const;

    [[nodiscard]] bool RegisterDomainSchema(
        const core::CommonVersionRef& schema_ref,
        const core::Value& schema_doc
    );

    void RegisterCapability(CommonCapabilityDescriptor desc);

    [[nodiscard]] std::vector<CommonServiceProfile> ListServiceProfiles() const;

    [[nodiscard]] std::optional<CommonServiceProfile> GetServiceProfile(
        const core::CommonVersionRef& ref
    ) const;


    [[nodiscard]] std::vector<CommonWorldReleaseRecord> Releases() const;
    [[nodiscard]] std::optional<CommonWorldReleaseRecord> Release(const core::CommonVersionRef& reference) const;
    [[nodiscard]] std::optional<core::CommonSnapshotRef> CurrentDraft(const core::CommonResourceRef& ref) const;
    [[nodiscard]] std::optional<CommonDraftRecord> GetStoredDraft(const core::CommonResourceRef& draft_ref) const;

    // The instance editor owns one working head per instance. Undo batches live
    // in that head. Trial time and the speculative runtime are never serialized.
    [[nodiscard]] std::optional<core::Value> InstanceDelivery(const core::CommonResourceRef& draft,
                                                                std::string_view offer_id) const;
    [[nodiscard]] bool StoreInstanceEdits(const core::CommonSnapshotRef& expected, core::Value edits,
        core::CommonSnapshotRef& updated, const std::function<bool()>& commit = {});

    [[nodiscard]] std::optional<CommonDraftRecord> GetStoredDraftRevision(
        const core::CommonSnapshotRef& draft
    ) const;

    [[nodiscard]] std::optional<CommonDefinitionRecord> GetStoredDefinition(
        const core::CommonVersionRef& def_ref
    ) const;

    // Registers a definition candidate with a custom canonical byte override or pre-seeded raw payload
    // to exercise EX-API-04 content_id collision checks.
    [[nodiscard]] bool SeedRawDefinitionForCollisionCheck(
        const CommonDefinitionRecord& rec,
        std::vector<std::uint8_t> canonical_bytes
    );

    [[nodiscard]] static bool ParseSignedI64(std::string_view text, std::int64_t& out) noexcept;

    [[nodiscard]] static bool ValidateToolResult(
        std::string_view tool_name,
        const core::CommonToolResult& res,
        core::SchemaViolation* viol = nullptr
    );

    [[nodiscard]] core::CommonToolResult InvokeToolJson(
        std::string_view tool_name,
        std::string_view arguments_json,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] core::CommonToolResult InvokeToolValue(
        std::string_view tool_name,
        const core::Value& arguments,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    // The host binds the exact package it resolved separately from the tool arguments.
    [[nodiscard]] core::CommonToolResult CreatePreviewedDraft(const core::Value& arguments,
        const core::CommonPrincipalRef& principal,std::string_view now_timestamp,const core::Value& opening);
    [[nodiscard]] core::CommonToolResult InvokeHostedPackageToolValue(
        std::string_view tool_name, const core::Value& arguments,
        const core::CommonPrincipalRef& principal, std::string_view now_timestamp,
        const core::Value& package_source, const core::Value* original_input=nullptr
    );

    [[nodiscard]] core::CommonToolResult InvokeHostedInstance(
        const core::Value& arguments,const core::CommonPrincipalRef& actor,std::string_view now,
        const core::Value* source,const kernel::WorldRuntime& prepared);
    [[nodiscard]] core::CommonToolResult InvokeHostedBlueprintValidation(
        const core::Value& arguments,const core::CommonPrincipalRef& actor,std::string_view now,
        const std::vector<core::CommonVersionRef>& artifacts);
    [[nodiscard]] core::CommonToolResult InvokeHostedPackagePreview(
        const core::Value& arguments,const core::CommonPrincipalRef& actor,std::string_view now,
        const core::Value& source,const core::Value& result);
    [[nodiscard]] core::CommonToolResult InvokeHostedBlueprintPreview(
        const core::Value& arguments, const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp, const core::Value& trial_result
    );

    // EX-API-09: Post-adoption persistence failure recovery via an independent recovery operation R.
    [[nodiscard]] core::CommonToolResult RecoverInstancePersistence(
        const core::CommonResourceRef& failed_op_ref,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    // EX-API-06: Execution after pre-execution authorization boundary check.
    [[nodiscard]] core::CommonToolResult RunQueuedOperationWithBoundaryCheck(
        const core::CommonResourceRef& op_ref,
        const core::CommonResourceRef& prior_auth_decision_ref,
        const core::CommonPrincipalRef& actor,
        std::string_view required_action,
        const core::CommonScope& scope,
        const core::CommonTypedValue& completion_data,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] std::optional<core::CommonSnapshotRef> DraftOrigin(const core::CommonResourceRef& resource) const;
    [[nodiscard]] std::optional<CommonDraftRecord> CreateDraftBranch(
        const core::CommonResourceRef& base_draft_ref,
        std::string_view new_branch_id,std::string_view expected_revision={}
    );

    [[nodiscard]] std::optional<CommonDraftRecord> MergeWorldDraft(
        const core::CommonResourceRef& target_draft_ref,
        const core::CommonResourceRef& branch_draft_ref,
        core::CommonServiceError* err_out = nullptr
    );

    [[nodiscard]] std::optional<CommonDraftRecord> MergeWorldDraftWithReport(
        const core::CommonResourceRef& target_draft_ref,
        const core::CommonResourceRef& branch_draft_ref,
        observability::JsonValueMergeResult* report_out,
        core::CommonServiceError* err_out = nullptr
    );

    // Workbench world migration between immutable releases while preserving instance state.
    [[nodiscard]] WorldMigrationPlan PlanWorldMigration(
        const core::CommonResourceRef& world_ref,
        const core::CommonVersionRef& target_release_ref
    ) const;

    [[nodiscard]] std::optional<CommonInstanceResult> ApplyWorldMigration(
        const core::CommonResourceRef& world_ref,
        const core::CommonVersionRef& target_release_ref,
        const core::CommonPrincipalRef& actor,
        const core::CommonScope& scope,
        core::CommonServiceError* err_out = nullptr,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc(),
        std::optional<std::string_view> expected_plan = std::nullopt
    );

    [[nodiscard]] bool SaveToDirectory(const std::string& dir) const;

    [[nodiscard]] bool LoadFromDirectory(const std::string& dir);

    [[nodiscard]] core::Value InspectWorkbenchState() const;

private:
    struct ProfileEntry {
        CommonServiceProfile profile{};
        bool preview_adapter_available{true};
        bool order_guard_available{true};
    };

    struct StoredCompiledCandidate {
        CommonCompiledDefinition compiled{};
        std::vector<std::uint8_t> canonical_bytes{};
    };

    struct StoredDefinition {
        CommonDefinitionRecord record{};
        std::vector<std::uint8_t> canonical_bytes{};
    };

    struct StoredDraft {
        std::uint64_t latest_revision{0};
        std::map<std::uint64_t, CommonDraftRecord> revisions{};
        std::optional<core::CommonSnapshotRef> origin{};
    };

    struct StoredWorld {
        CommonInstanceResult last_instance{};
        std::uint64_t revision{};
        std::int64_t world_time{};
        std::vector<core::CommonVersionRef> checkpoints{};
        std::unique_ptr<AuthoringWorldRuntime> runtime{};
        core::CommonScope runtime_scope{};
    };

    struct StoredCheckpoint {
        core::CommonVersionRef checkpoint_ref{};
        core::CommonResourceRef world_ref{};
        std::uint64_t revision{};
        std::int64_t world_time{};
        core::CommonVersionRef release{};
        core::CommonVersionRef storage_profile{};
        std::optional<core::Value> runtime{};
    };

    [[nodiscard]] static bool MatchesRuntimeScope(const StoredWorld& world, const core::CommonScope& scope);

    [[nodiscard]] static bool RequiresRuntime(const std::vector<core::CommonDependency>& deps) {
        return std::any_of(deps.begin(), deps.end(), [](const auto& dep) { return dep.role == "world_runtime"; });
    }

    [[nodiscard]] const CommonDefinitionRecord* RuntimeDefinition(const std::vector<core::CommonDependency>& deps) const;

    [[nodiscard]] std::unique_ptr<AuthoringWorldRuntime> MakeRuntime(
        const CommonInstanceResult& instance, const CommonDefinitionRecord& definition,
        const core::Value* saved, std::string& error
    ) const;

    [[nodiscard]] static bool RuntimeCheckpointContentId(const core::Value& data, std::string& content_id);

    static std::optional<std::string_view> RequestDefNameForTool(std::string_view tool) noexcept;

    [[nodiscard]] core::CommonToolResult InvokeToolValueImpl(
        std::string_view tool_name, const core::Value& arguments,
        const core::CommonPrincipalRef& principal, std::string_view now_timestamp,
        const core::Value* package_source, const core::Value* trial_result = nullptr,
        const std::vector<core::CommonVersionRef>* artifacts=nullptr,
        const kernel::WorldRuntime* prepared=nullptr, const core::Value* original_input=nullptr
    );

    [[nodiscard]] core::CommonToolResult RejectHostedDraftMutation(
        const core::CommonResourceRef& operation, const core::CommonResourceRef& target);

    static std::string ResultDefNameForTool(std::string_view tool);

    [[nodiscard]] static core::CommonToolResult MakePreAcceptanceError(
        core::ServiceErrorCode code,
        std::string phase,
        std::string reason,
        std::vector<core::CommonResourceRef> targets,
        std::vector<core::CommonRecoveryAction> recovery = {}
    );

    static bool ValidateAllRevisionRangesLocked(
        const core::Value& v,
        std::string_view key_hint,
        std::string& bad_path
    );

    static void InspectValueMetrics(
        const core::Value& v,
        std::size_t depth,
        std::size_t& max_depth,
        std::size_t& max_coll,
        std::size_t& max_str
    );

    static bool EnforceProfileLimits(
        const core::CommonLimits& limits,
        std::size_t serialized_bytes,
        const core::Value& arguments,
        core::SchemaViolation& viol
    );

    bool ValidateDomainTypedValuesLocked(
        const core::Value& v,
        std::string_view path,
        std::string& err_msg
    ) const;

    [[nodiscard]] core::CommonVersionRef MakeRef(std::string kind, std::string id, std::string version) const;

    void InitBuiltinsLocked();

    void UpsertCapabilityLocked(CommonCapabilityDescriptor desc);

    [[nodiscard]] core::CommonToolResult HandleListCapabilitiesLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult HandleCompileDefinitionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const ProfileEntry&,
        std::string_view now_timestamp, const core::Value* package_source
    );

    [[nodiscard]] core::CommonToolResult HandleRegisterDefinitionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const ProfileEntry& prof_entry,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult HandleGetDefinitionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult HandleCreateWorldDraftLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const ProfileEntry& prof_entry,
        std::string_view now_timestamp,const core::Value* opening
    );

    [[nodiscard]] core::CommonToolResult HandleGetWorldDraftLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult HandleEditWorldDraftLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const ProfileEntry& prof_entry,
        std::string_view now_timestamp, const core::Value* package_source, const core::Value* original_input
    );

    [[nodiscard]] core::CommonToolResult HandleValidateWorldDraftLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const ProfileEntry&,
        std::string_view now_timestamp, const core::Value* package_source,
        const std::vector<core::CommonVersionRef>* artifacts
    );

    [[nodiscard]] core::CommonToolResult HandlePreviewWorldLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const ProfileEntry&,
        std::string_view now_timestamp, const core::Value* package_source, const core::Value* trial_result
    );

    [[nodiscard]] core::CommonToolResult HandlePublishWorldLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const ProfileEntry& prof_entry,
        std::string_view now_timestamp, const core::Value* package_source
    );

    [[nodiscard]] core::CommonToolResult HandleCreateWorldLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const ProfileEntry& prof_entry,
        std::string_view now_timestamp,const core::Value* package_source,const kernel::WorldRuntime* prepared
    );

    [[nodiscard]] core::CommonToolResult HandleQueryWorldLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    );

    [[nodiscard]] core::CommonToolResult HandleCreateCheckpointLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const ProfileEntry&,
        std::string_view now_timestamp, std::unique_lock<std::mutex>& lock
    );

    [[nodiscard]] core::CommonToolResult HandleRestoreCheckpointLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const ProfileEntry&,
        std::string_view now_timestamp, std::unique_lock<std::mutex>& lock
    );

    core::CommonToolResult ApplyHostedCheckpoint(
        std::unique_lock<std::mutex>& lock, const core::CommonResourceRef& operation,
        const core::CommonScope& scope, const core::CommonSnapshotRef& target,
        const core::CommonVersionRef& storage, const core::CommonVersionRef* restore,
        const core::CommonVersionRef* execution,const core::CommonPrincipalRef& principal,
        const core::CommonTypedValue* destination);

    [[nodiscard]] core::CommonToolResult HandleGetOperationLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext&,
        const core::Value& input,
        std::string_view now_timestamp
    );

    [[nodiscard]] std::optional<core::Value> SaveStateToValueLocked() const;

    [[nodiscard]] bool LoadStateFromValueLocked(const core::Value& v);

    [[nodiscard]] core::PersistenceStatus SaveBoundaryStatusLocked();
    [[nodiscard]] bool SaveLocked(const std::string& dir) const;

    mutable std::mutex mutex_;
    std::string authority_;
    std::string directory_{};
    core::AuthorizationService auth_;
    core::OperationService ops_;
    core::BudgetService budgets_{};
    CompatibilityReportService compat_;
    AdoptionPolicyService policies_;

    std::string common_schema_cid_{};
    core::CommonResourceRef catalog_ref_{};
    std::uint64_t catalog_revision_{1};
    core::CommonVersionRef scalar_profile_ref_{};
    core::CommonVersionRef relations_profile_ref_{};
    core::CommonVersionRef scalar_semantics_ref_{};
    core::CommonVersionRef relations_semantics_ref_{};
    core::CommonVersionRef ref_v2_semantics_ref_{};
    core::CommonVersionRef wlc1_v2_exec_ref_{};
    core::CommonVersionRef wlc1_v3_exec_ref_{};
    core::CommonVersionRef wlj1_storage_ref_{};
    core::CommonVersionRef wal1_storage_ref_{};

    std::map<core::CommonVersionRef, ProfileEntry> profiles_;
    std::vector<CommonCapabilityDescriptor> capabilities_;
    std::map<core::CommonVersionRef, core::JsonSchema> domain_schemas_;
    std::map<core::CommonVersionRef, core::Value> domain_schema_docs_;

    std::uint64_t next_candidate_seq_{0};
    std::uint64_t next_def_seq_{0};
    std::uint64_t next_draft_seq_{0};
    std::uint64_t next_val_seq_{0};
    std::uint64_t next_preview_seq_{0};
    std::uint64_t next_release_seq_{0};
    std::uint64_t next_world_seq_{0};
    std::uint64_t next_ckpt_seq_{0};
    bool simulate_next_persist_failure_{false};

    std::map<core::CommonSnapshotRef, StoredCompiledCandidate> candidates_;
    std::map<core::CommonVersionRef, StoredDefinition> definitions_;
    std::map<std::string, core::CommonVersionRef> definitions_by_content_id_;
    std::map<core::CommonResourceRef, StoredDraft> drafts_;
    std::map<core::CommonVersionRef, CommonValidationReport> validations_;
    std::map<core::CommonVersionRef, CommonPreviewResult> previews_;
    std::map<core::CommonVersionRef, CommonWorldReleaseRecord> releases_;
    std::map<core::CommonResourceRef, StoredWorld> worlds_;
    std::map<core::CommonResourceRef, core::CommonResourceRef> operation_instances_;
    std::map<core::CommonVersionRef, StoredCheckpoint> checkpoints_;
    std::map<core::CommonVersionRef, WorldRuntimeFactory> runtime_factories_;
    HostedCheckpointAccess hosted_checkpoint_;
};

} // namespace worldloom::package
