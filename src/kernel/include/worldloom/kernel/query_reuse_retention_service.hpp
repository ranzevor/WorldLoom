#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/deflate_codec.hpp>
#include <worldloom/core/file_persistence.hpp>
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace worldloom::kernel {

// ============================================================================
// 1. ComposedQueryPaginationService (EX-QUERY-01..05)
// ============================================================================

enum class PaginationMode {
    FIXED_SNAPSHOT = 0,
    CONTINUOUS_EVOLVING,
};

enum class QueryEvalStatus {
    COMPLETED = 0,
    EVALUATION_INCOMPLETE,
    EXECUTION_FAILED,
    MISSING_REQUIRED_SOURCE,
    EXPIRED_CURSOR,
};

struct QueryCursorContext {
    std::string app_id{};
    std::string branch_id{};
    std::string view_version{};
    std::string filter_expr{};
};

struct QueryCursorRecord {
    std::string cursor_id{};
    QueryCursorContext ctx{};
    PaginationMode mode{PaginationMode::FIXED_SNAPSHOT};
    std::uint64_t pinned_revision{0};
    std::size_t offset{0};
    std::optional<std::string> last_key{};
    std::size_t page_size{2};
    std::uint64_t expires_at_tick{100};
    bool expired{false};
    std::string trigger_operation_id{};
    std::string triggered_object_id{};
    std::string triggered_receipt_id{};
};

struct PagedQueryResult {
    bool ok{true};
    bool complete_coverage{true};
    bool replayed_idempotent{false};
    QueryEvalStatus eval_status{QueryEvalStatus::COMPLETED};
    std::vector<std::string> items{};
    std::vector<std::uint64_t> observed_revisions{};
    std::string next_cursor_id{};
    bool has_more{false};
    std::string required_source{};
    std::string recovery_entrypoint{};
    std::string trigger_receipt_id{};
    std::string trigger_object_id{};
    std::optional<core::CommonServiceError> error{};
};

struct WorldBoundaryView {
    std::string world_id{};
    std::string definition_id{};
    std::uint64_t world_time{0};
    std::uint64_t revision{0};
    std::int64_t value{0};
};

struct ComposedWorldQueryResult {
    bool ok{false};
    bool common_boundary_supported{false};
    std::vector<WorldBoundaryView> per_world_results{};
    std::string missing_condition{};
    std::optional<core::CommonServiceError> error{};
};

class ComposedQueryPaginationService {
public:
    void SetSnapshotItems(std::uint64_t revision, std::vector<std::string> ordered_items);

    void UnbindWorldRuntime(const std::string& world_id) {
        bound_worlds_.erase(world_id);
        composed_worlds_.erase(world_id);
        composed_bridge_ready_.erase(world_id);
    }

    void BindWorldRuntime(
        std::string world_id,
        const WorldRuntime* runtime,
        PersistentIdentity value_entity = PersistentIdentity{1},
        u32 value_field_id = 1,
        std::string definition_id = "runtime-def",
        bool common_boundary_ready = true
    );

    [[nodiscard]] std::uint64_t CaptureRuntimeSnapshot(
        const WorldRuntime& runtime,
        u32 label_field_id = 1,
        std::optional<std::uint64_t> revision_override = std::nullopt
    );

    [[nodiscard]] const WorldCheckpoint* GetCapturedCheckpoint(std::uint64_t revision) const noexcept;

    void SetWorldEvaluationState(
        const std::string& branch_id,
        QueryEvalStatus status,
        std::string required_source = ""
    );

    void AdvanceCurrentTick(std::uint64_t tick) {
        current_tick_ = std::max(current_tick_, tick);
    }

    void SetViewPermissions(
        const std::string& app_id,
        const std::string& view_version,
        std::set<std::string> hidden_items
    );

    void ConfigureComposedWorld(
        WorldBoundaryView view,
        bool has_common_boundary_bridge,
        bool verified_coordination
    );

    // EX-QUERY-01 / 02 / 03: Start or resume paginated query with snapshot pinning, context & expiry
    [[nodiscard]] PagedQueryResult StartQuery(
        const QueryCursorContext& ctx,
        PaginationMode mode,
        std::uint64_t target_revision,
        std::size_t page_size,
        std::uint64_t ttl_ticks = 100
    );

    [[nodiscard]] PagedQueryResult NextPage(
        const std::string& cursor_id,
        const QueryCursorContext& caller_ctx
    );

    // EX-QUERY-04: Multi-world composed read with optional common consistency boundary check
    [[nodiscard]] ComposedWorldQueryResult QueryComposedWorlds(
        const std::vector<std::string>& world_ids,
        bool require_common_boundary
    ) const;

    // EX-QUERY-05: Query-triggered completion pinned to adopted revision r11 + lost response recovery
    [[nodiscard]] PagedQueryResult TriggerCompletionAndPaginate(
        const QueryCursorContext& ctx,
        const std::string& idempotency_key,
        const std::string& adopted_object_id,
        std::uint64_t adopted_revision,
        std::size_t page_size
    );

private:
    struct EvalState {
        QueryEvalStatus status{QueryEvalStatus::COMPLETED};
        std::string required_source{};
    };

    [[nodiscard]] std::vector<std::string> FilteredItems(
        const QueryCursorContext& ctx,
        std::uint64_t revision
    ) const;

    [[nodiscard]] std::string NextId(std::string_view prefix);

    struct BoundWorldRef {
        const WorldRuntime* runtime{nullptr};
        PersistentIdentity entity{1};
        u32 field_id{1};
        std::string definition_id{};
    };

    [[nodiscard]] static WorldBoundaryView ReadBoundWorldView(
        const std::string& world_id,
        const BoundWorldRef& ref
    );

    std::uint64_t next_seq_{0};
    std::uint64_t latest_revision_{0};
    std::uint64_t current_tick_{0};
    std::map<std::uint64_t, std::vector<std::string>> snapshots_{};
    std::map<std::uint64_t, WorldCheckpoint> runtime_checkpoints_{};
    std::map<std::string, BoundWorldRef> bound_worlds_{};
    std::map<std::string, EvalState> eval_states_{};
    std::map<std::string, std::set<std::string>> hidden_by_view_{};
    std::map<std::string, QueryCursorRecord> cursors_{};
    std::map<std::string, WorldBoundaryView> composed_worlds_{};
    std::map<std::string, bool> composed_bridge_ready_{};
    std::map<std::string, PagedQueryResult> trigger_ops_{};
    std::map<std::string, std::string> trigger_ops_by_bkey_{};
};

// ============================================================================
// 2. ContentAndComputationReuseService (EX-REUSE-01..05)
// ============================================================================

struct IndexedMaterialRequest {
    std::uint64_t compact_memory_index{7};
    std::optional<std::string> resolved_material{};
    std::string model_id{"model-v1"};
    std::string output_mode{"narrative"};
    std::string world_context{"world-A"};
};

struct IndexedComputationResult {
    bool ok{false};
    bool reused_from_cache{false};
    std::string computation_id{};
    std::string material_digest{};
    std::string output{};
    std::string missing_item{};
    std::optional<core::CommonServiceError> error{};
};

struct InternalComputationEntry {
    std::string entry_id{};
    std::string hidden_cause{};
    std::string visible_state{};
    std::set<std::string> authorized_actors{};
};

struct StatelessEvalRequest {
    std::string model_version{"v1"}; // v1: 2x, v2: 3x
    std::int64_t x{0};
    bool declare_stateless_reusable{true};
    bool purpose_authorized{true};
    std::string persistent_state_tag{};
    std::uint64_t world_time{0};
    std::string external_input_tag{};
};

struct StatelessEvalResult {
    bool ok{false};
    bool reused_from_cache{false};
    std::string computation_id{};
    std::string source_computation_id{};
    std::string model_version{};
    std::int64_t y{0};
    std::optional<core::CommonServiceError> error{};
};

struct ReusableCharacterBundle {
    std::string source_world{"A"};
    std::string source_character_id{};
    std::string display_name{};
    bool shareable{true};
    std::string external_receipt_id{};
};

struct TargetAdoptionCandidate {
    std::string target_world{"B"};
    std::string candidate_id{};
    std::string target_character_id{};
    std::string source_world{};
    std::string source_character_id{};
    std::string historical_receipt_id{};
    bool approved{false};
    bool adopted{false};
    std::string target_adoption_receipt{};
    PersistentIdentity adopted_entity{};
};

struct ArtifactLicenseSpec {
    std::string artifact_id{};
    std::string version{};
    std::string origin_project{};
    std::set<std::string> licensed_scopes{}; // e.g. "P:authoring", "P:runtime", "Q:runtime"
};

struct ArtifactReuseCheckResult {
    bool semantic_compatible{true};
    bool authorized{false};
    std::vector<std::string> missing_scopes{};
    std::vector<std::string> license_chain{};
    std::optional<core::CommonServiceError> error{};
};

class ContentAndComputationReuseService {
public:
    void BindTargetWorldRuntime(std::string world_id, WorldRuntime* runtime);

    void IndexWorldRuntimeSnapshot(
        const std::string& world_context,
        const WorldSnapshot& snapshot,
        u32 material_field_id = 1
    );

    // EX-REUSE-01: Full resolved material digest guards compact index cache lookup
    [[nodiscard]] IndexedComputationResult EvaluateIndexedMaterial(const IndexedMaterialRequest& req);

    // EX-REUSE-02: Cached internal computation with author vs actor view filtering & revocation
    void StoreInternalDoorComputation(InternalComputationEntry entry) {
        internal_entries_[entry.entry_id] = std::move(entry);
    }

    void RevokeActorObservation(const std::string& entry_id, const std::string& actor_id) {
        internal_entries_.at(entry_id).authorized_actors.erase(actor_id);
    }

    [[nodiscard]] bool QueryCachedDoorView(
        const std::string& entry_id,
        const std::string& caller_id,
        bool is_author_view,
        std::string& out_visible_state,
        std::string& out_full_cause,
        core::CommonServiceError* err_out = nullptr
    ) const;

    // EX-REUSE-03: Stateless version/dependency-aware computation cache
    [[nodiscard]] StatelessEvalResult EvaluateWithDependencyCheck(const StatelessEvalRequest& req);

    // EX-REUSE-04: Cross-world counterpart creation with manual review & live receipt separation
    [[nodiscard]] TargetAdoptionCandidate CreateCounterpartCandidate(
        const std::string& target_world,
        const ReusableCharacterBundle& bundle,
        const std::string& counterpart_prefix
    );

    [[nodiscard]] bool ApproveAndAdoptCounterpart(
        const std::string& candidate_id,
        bool review_approved,
        bool live_checks_passed,
        TargetAdoptionCandidate& out_adopted
    );

    // EX-REUSE-05: License & usage scope enforcement separate from semantic compatibility
    void RegisterArtifactLicense(ArtifactLicenseSpec spec) {
        licenses_[spec.artifact_id + "@" + spec.version] = std::move(spec);
    }

    void GrantSupplementaryLicenseScope(
        const std::string& artifact_id,
        const std::string& version,
        const std::string& scope_token
    );

    [[nodiscard]] ArtifactReuseCheckResult CheckArtifactReuseScope(
        const std::string& artifact_id,
        const std::string& version,
        const std::string& target_project,
        const std::string& usage_kind // "runtime" | "training" | "redistribution"
    ) const;

private:
    [[nodiscard]] std::string NextId(std::string_view prefix);

    std::uint64_t next_seq_{0};
    std::map<std::string, WorldRuntime*> target_runtimes_{};
    std::map<std::string, std::map<std::uint64_t, std::string>> indexed_snapshot_materials_{};
    std::map<std::string, IndexedComputationResult> material_cache_{};
    std::map<std::string, InternalComputationEntry> internal_entries_{};
    std::map<std::string, StatelessEvalResult> stateless_cache_{};
    std::map<std::string, TargetAdoptionCandidate> counterparts_{};
    std::map<std::string, ArtifactLicenseSpec> licenses_{};
};

// ============================================================================
// 3. DataRetentionAndDisposalService (EX-RETENTION-01..08)
// ============================================================================

enum class DisposalOutcome {
    COMPLETED = 0,
    BLOCKED_ACTIVE_DEPENDENCIES,
    BLOCKED_NEW_REFERENCES,
    ARCHIVE_VERIFICATION_FAILED,
    PARTIAL_BACKUP_RETRY_PENDING,
    BUDGET_INSUFFICIENT,
    DENIED_AUTH_OR_POLICY,
};

struct RetentionPolicyConfig {
    std::uint64_t diagnostic_retention_days{7};
    bool archive_historical_events{true};
    bool delete_finished_drafts{true};
};

struct EventDisposalBlockers {
    bool open_commitment_depends{false};
    bool active_dedup_receipt{false};
    bool active_subscription_cursor{false};
};

struct RetentionPlanResult {
    bool ok{false};
    DisposalOutcome outcome{DisposalOutcome::COMPLETED};
    std::vector<std::string> blockers{};
    std::uint64_t storage_revision{1};
    std::uint64_t space_shortage{0};
    std::vector<std::string> completed_replicas{};
    std::vector<std::string> retained_replicas{};
    std::vector<std::string> pending_steps{};
    std::string stage{"NONE"};
    std::optional<core::CommonServiceError> error{};
};

struct AuditChainRecord {
    std::uint64_t seq{0};
    std::string payload_id{};
    std::string payload_digest{};
    std::string prev_chain_hash{};
    std::string chain_hash{};
    bool payload_deleted{false};
};

class DataRetentionAndDisposalService {
public:
    void SetPolicy(RetentionPolicyConfig pol) { policy_ = pol; }
    void SetStorageBudget(std::uint64_t capacity, std::uint64_t active_data_used);

    void AppendNumericEvent(std::uint64_t pos, std::int64_t delta);

    [[nodiscard]] bool RegisterOnlineCheckpoint(const std::string& checkpoint_id, const WorldCheckpoint& cp);

    [[nodiscard]] bool IngestFromWorldRuntime(
        const WorldRuntime& runtime,
        const std::string& checkpoint_id = ""
    );

    [[nodiscard]] std::optional<std::vector<u8>> GetOnlineCheckpointWlc1(const std::string& checkpoint_id) const;

    [[nodiscard]] bool AppendCheckpointAuditRecord(const std::string& payload_id, const WorldCheckpoint& cp);

    // EX-RETENTION-01 / 02: Dependency-checked deletion planning + archive fallback
    [[nodiscard]] RetentionPlanResult PlanAndExecuteEventDisposal(
        std::uint64_t event_pos,
        const EventDisposalBlockers& blockers,
        const std::string& dedup_op_id,
        bool archive_verified,
        bool authorized_purge
    );

    [[nodiscard]] std::optional<std::string> LookupArchivedDedupReceipt(const std::string& op_id) const;

    // EX-RETENTION-03: Checkpoint purge planning detecting post-plan branch/read references
    [[nodiscard]] RetentionPlanResult PlanCheckpointPurge(const std::string& checkpoint_id);

    void AttachActiveBranchOrLease(const std::string& checkpoint_id, const std::string& ref_id);

    [[nodiscard]] RetentionPlanResult AdoptCheckpointPurge(
        const std::string& checkpoint_id,
        std::uint64_t expected_storage_rev,
        bool branches_remapped_to_archive
    );

    [[nodiscard]] bool IsCheckpointOnlineReadable(const std::string& checkpoint_id) const {
        return checkpoint_online_.contains(checkpoint_id);
    }

    // EX-RETENTION-04: Archive copy + retrieval verification before deleting online source
    [[nodiscard]] RetentionPlanResult ArchiveAndVerifyArtifacts(
        const std::string& boundary_id,
        const std::string& artifact_id,
        bool index_includes_artifact,
        bool archive_reachable
    );

    // EX-RETENTION-05: Summary capability vs raw event replay gap
    [[nodiscard]] bool PurgeRawEventsAfterSummaryApproval(bool app_event_dependency_resolved);

    [[nodiscard]] std::int64_t QuerySummaryState() const noexcept { return summary_state_; }

    [[nodiscard]] bool ReplayRawEvents(
        std::vector<std::int64_t>& out_deltas,
        std::string& out_missing_range
    ) const;

    [[nodiscard]] bool StoreControlledReplica(const std::string& object_id, const std::string& replica,
                                              std::span<const core::u8> payload);
    [[nodiscard]] std::optional<std::vector<core::u8>> ReadControlledReplica(const std::string& object_id,
                                                                            const std::string& replica) const;
    // EX-RETENTION-06: Replica staged cleanup (online, cache, backup) + backup restore re-disposal
    [[nodiscard]] RetentionPlanResult ExecuteReplicaDisposal(
        const std::string& object_id,
        bool backup_temporarily_fails
    );

    [[nodiscard]] bool RestorePrePurgeBackupReapplyingDisposal(
        const std::string& object_id,
        bool& out_object_accessible
    );

    // EX-RETENTION-07: Audit chain integrity preserved after payload deletion
    void AppendAuditRecord(const std::string& payload_id, const std::string& raw_payload);

    void DisposeAuditPayload(const std::string& payload_id);

    [[nodiscard]] bool VerifyAuditChainIntegrity() const;

    [[nodiscard]] bool CheckPayloadDigestAvailability(
        const std::string& payload_id,
        bool& out_payload_deleted,
        std::string& out_semantic_gap
    ) const;

    // EX-RETENTION-08: Storage budget check, staging & mid-execution recovery with live policy check
    [[nodiscard]] RetentionPlanResult StageArchiveWithBudget(
        const std::string& job_id,
        std::uint64_t staging_needed,
        bool simulate_lost_cleanup_response,
        bool policy_still_authorized = true
    );

    [[nodiscard]] RetentionPlanResult TakeoverPendingStorageJob(
        const std::string& job_id,
        bool live_policy_and_auth_ok
    );

    // Real disk-backed archive/verify/purge operations (EX-RETENTION-01..08)
    struct DiskArchiveEntry {
        std::string checkpoint_id{};
        std::string archive_path{};
        std::string archive_sha256{};
        std::string raw_wlc1_sha256{};
        std::uint64_t world_revision{0};
        std::int64_t world_time{0};
        std::size_t raw_bytes{0};
        std::size_t compressed_bytes{0};
        bool online_purged{false};
    };

    void ConfigureDiskBacking(
        std::filesystem::path archive_dir,
        std::filesystem::path index_path
    );

    [[nodiscard]] bool ArchiveCheckpointToDisk(
        const std::string& checkpoint_id,
        const WorldCheckpoint& cp,
        DiskArchiveEntry* out_entry = nullptr,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static bool ReadDiskArchive(const DiskArchiveEntry& entry,WorldCheckpoint& checkpoint,
                                              std::string* error_message = nullptr);
    [[nodiscard]] bool VerifyDiskArchive(
        const std::string& checkpoint_id,
        std::string* error_message = nullptr
    ) const;

    [[nodiscard]] RetentionPlanResult PurgeOnlineCheckpointFiles(
        const std::string& checkpoint_id,
        const std::vector<std::filesystem::path>& online_files,
        std::string* error_message = nullptr
    );

    [[nodiscard]] const std::map<std::string, DiskArchiveEntry>& DiskArchives() const noexcept {
        return disk_archives_;
    }

    [[nodiscard]] bool SaveDiskIndex(std::string* error_message = nullptr) const;
    [[nodiscard]] bool LoadDiskIndex(std::string* error_message = nullptr);

private:
    [[nodiscard]] std::filesystem::path ReplicaPath(const std::string& object_id, const std::string& replica) const;

    RetentionPolicyConfig policy_{};
    std::uint64_t storage_capacity_{10};
    std::uint64_t active_data_used_{8};
    std::int64_t summary_state_{0};
    std::uint64_t summary_covered_end_{0};
    bool raw_events_purged_{false};
    std::map<std::uint64_t, std::int64_t> online_events_{};
    std::map<std::uint64_t, std::int64_t> archived_events_{};
    std::map<std::string, std::string> archived_receipts_{};
    std::set<std::string> checkpoint_online_{};
    std::map<std::string, std::vector<u8>> checkpoint_wlc1_{};
    std::map<std::string, std::uint64_t> checkpoint_storage_revs_{};
    std::map<std::string, std::set<std::string>> checkpoint_refs_{};
    std::map<std::string, RetentionPlanResult> checkpoint_plans_{};
    std::set<std::string> online_boundaries_{};
    std::map<std::string, std::string> archived_boundaries_{};
    std::map<std::string, std::set<std::string>> replicas_{};
    std::set<std::string> disposed_objects_{};
    std::vector<AuditChainRecord> audit_chain_{};
    std::map<std::string, std::string> audit_payloads_{};
    std::map<std::string, RetentionPlanResult> budget_jobs_{};
    std::filesystem::path archive_dir_{};
    std::filesystem::path index_path_{};
    std::map<std::string, DiskArchiveEntry> disk_archives_{};
};

} // namespace worldloom::kernel
