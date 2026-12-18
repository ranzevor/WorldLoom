#pragma once

#include <worldloom/sensory/world_observation_bridge.hpp>
#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace worldloom::sensory {

// ============================================================================
// EX-DELIVERY-01..08 Subscription, Snapshot Continuity, Playback, Reveals & Bridges
// ============================================================================

enum class DeliveryMode {
    EVENT_STREAM = 0,
    STATE_SNAPSHOT_COALESCING,
    DUAL_MODE,
};

enum class AckStage : std::uint8_t {
    TRANSPORT = 0,
    APPLIED = 1,
    PLAYBACK = 2,
};

struct DeliveryEventRecord {
    std::string delivery_id{};
    std::uint64_t position{0};
    std::int64_t delta{0};
    std::int64_t state_after{0};
    std::string action_id{};
    std::uint64_t projection_revision{1};
    std::string epistemic_knowledge{"KNOWN"}; // "UNKNOWN" | "KNOWN"
    std::optional<std::uint64_t> prior_projection_revision{};
    std::string visible_summary{};
    std::string hidden_author_reason{};
    bool archived{false};
    std::optional<std::uint64_t> prior_position{};
};

struct DeliveryPollResult {
    bool ok{true};
    bool has_event_gap{false};
    bool archive_available{false};
    bool query_trigger_denied{false};
    DeliveryMode mode{DeliveryMode::EVENT_STREAM};
    std::vector<DeliveryEventRecord> events{};
    std::optional<std::int64_t> state_value{};
    std::uint64_t state_revision{0};
    std::uint64_t baseline_position{0};
    std::uint64_t aligned_position{0};
    std::uint64_t coverage_start{0};
    std::uint64_t coverage_end{0};
    std::optional<std::pair<std::uint64_t, std::uint64_t>> missing_interval{};
    std::vector<std::pair<std::uint64_t, std::uint64_t>> undelivered_event_intervals{};
    std::string archive_handle{};
    std::string missing_permission{};
    std::string recovery_contract{};
    std::optional<core::CommonServiceError> error{};
};

struct SubscriptionSpec {
    std::string subscription_id{};
    std::string branch_id{"main"};
    std::string app_binding_id{};
    std::string view_version{"v1"};
    DeliveryMode mode{DeliveryMode::EVENT_STREAM};
    bool coalescing_allowed{true};
    bool archive_spillover_enabled{false};
    bool allow_out_of_order_ack{false};
    std::size_t queue_budget{64};
    std::set<std::string> query_trigger_scope{};
    bool can_read_hidden_author_reason{false};
};

struct SnapshotContinuationResult {
    bool ok{false};
    bool history_retained{true};
    std::uint64_t snapshot_revision{0};
    std::int64_t snapshot_state{0};
    std::uint64_t next_position{0};
    std::optional<std::pair<std::uint64_t, std::uint64_t>> missing_interval{};
    std::string recovery_contract{};
    std::optional<core::CommonServiceError> error{};
};

struct PlaybackCheckpoint {
    std::uint64_t position{};
    std::uint64_t confirmed_segment{};
    bool complete{};
};

struct CursorState {
    std::string cursor_id{};
    std::string subscription_id{};
    std::string branch_id{};
    std::string app_binding_id{};
    std::string view_version{};
    std::uint64_t continuous_ack_pos{0};
    std::set<std::uint64_t> out_of_order_acked{};
    std::vector<std::uint64_t> holes{};
    std::uint64_t last_network_seq{0};
    std::uint64_t last_state_revision{0};
    std::uint64_t transport_acked_pos{0};
    std::uint64_t applied_acked_pos{0};
    std::uint64_t playback_acked_pos{0};
    std::map<std::uint8_t, std::uint64_t> playback_channel_pos{};
    std::uint64_t delivered_through{};
    std::uint64_t delivered_revision{};
    std::uint64_t snapshot_position{};
    std::string state_cursor{};
    std::uint64_t state_head{};
    std::map<std::uint8_t,PlaybackCheckpoint> playback{};
};

struct CrossDomainBridgeRequest {
    std::string domain_a{};
    std::uint64_t domain_a_time{0};
    std::string domain_b{};
    std::uint64_t domain_b_time{0};
    std::optional<std::string> bridge_version{};
    std::optional<std::uint64_t> mapped_observed_time{};
    std::optional<std::uint64_t> mapped_received_time{};
    ObservationEventPDU observation{};
};

struct CrossDomainBridgeResult {
    bool ok{false};
    worldloom::core::ErrorCode native_code{worldloom::core::ErrorCode::ERR_WORLD_OBSERVATION_INVALID};
    std::string missing_condition{};
    std::string provenance_summary{};
    worldloom::kernel::WorldObservationSource native_source{};
    std::optional<core::CommonServiceError> error{};
};

class SubscriptionDeliveryService {
public:
    SubscriptionDeliveryService()=default;

    void BindWorldRuntime(
        const kernel::WorldRuntime* runtime,
        kernel::PersistentIdentity tracked_entity = {},
        core::u32 tracked_field_id = 0,
        bool preserve_synced_revision = false
    );

    std::size_t SyncFromWorldRuntime(std::optional<kernel::Revision> through=std::nullopt);
    [[nodiscard]] std::uint64_t NextPosition() const noexcept {return next_position_;}

    [[nodiscard]] const kernel::WorldRuntime* GetWorldRuntime() const noexcept {
        return bound_runtime_;
    }

    [[nodiscard]] bool ExportCheckpointWlc1(std::vector<core::u8>* out) const;

    void SetInitialState(std::int64_t value, std::uint64_t revision = 0);
    void AppendAdoptedEvent(DeliveryEventRecord ev);
    void RegisterSubscription(SubscriptionSpec spec);
    [[nodiscard]] bool CloseSubscription(const std::string& subscription_id);
    [[nodiscard]] std::vector<SubscriptionSpec> ListSubscriptions() const;
    [[nodiscard]] std::optional<CursorState> InspectCursor(const std::string& cursor_id) const;
    void SetHiddenAuthorPermission(const std::string& subscription_id, bool allowed);
    void SetQueryTriggerScope(const std::string& subscription_id, std::set<std::string> scope);
    void PauseSubscriptionDelivery(const std::string& subscription_id);
    void ResumeSubscriptionDelivery(const std::string& subscription_id);
    [[nodiscard]] bool IsSubscriptionPaused(const std::string& subscription_id) const noexcept;

    // Move the active stream boundary, optionally retaining the displaced records.
    void CompactOnlineWindow(std::uint64_t min_online_pos, bool retain_in_archive);

    // EX-DELIVERY-01 / 04 / 05 / 06: Poll delivery with coalescing, auth filtering, gap & archive backfill
    [[nodiscard]] DeliveryPollResult PollDelivery(
        const std::string& subscription_id,
        std::uint64_t from_position,
        std::optional<std::string> request_query_trigger_target = std::nullopt,
        const std::string& business_key = "",
        std::size_t page_size=0
    );

    // EX-DELIVERY-02: Snapshot pinned at fixed revision with concurrent adopted events during prep
    [[nodiscard]] SnapshotContinuationResult PrepareSnapshotAndContinue(
        std::uint64_t snapshot_rev,
        std::int64_t snapshot_value,
        std::uint64_t snapshot_position,
        bool prep_history_retained,
        std::uint64_t latest_position_after_prep
    ) const;

    [[nodiscard]] CursorState RecordDelivery(const std::string& cursor_id,std::uint64_t position,
                                              std::uint64_t revision,bool snapshot,std::string state_cursor,
                                              std::uint64_t state_head);
    [[nodiscard]] std::optional<CursorState> RecordPlayback(const std::string& cursor_id,
        std::uint64_t position,std::uint8_t channel,std::uint64_t segment,bool complete,bool restart,
        std::uint64_t network_seq,std::uint64_t revision);
    [[nodiscard]] std::optional<DeliveryEventRecord> FindEvent(std::uint64_t position) const;
    [[nodiscard]] std::uint64_t FirstPosition() const noexcept {return online_min_position_;}
    [[nodiscard]] std::optional<DeliveryEventRecord> Reveal(std::uint64_t position,const std::string& text,
                                                           const std::string& author);

    // EX-DELIVERY-04: Generate subsequent KNOWN epistemic projection revision linked to UNKNOWN rev 1
    [[nodiscard]] DeliveryEventRecord EmitEpistemicRevealRevision(
        const DeliveryEventRecord& prior_unknown,
        const std::string& visible_known_summary,
        const std::string& hidden_reason
    );

    // EX-DELIVERY-06: Inspect spilled archive items + backlog
    [[nodiscard]] std::size_t PendingQueueSize(const std::string& subscription_id) const;
    [[nodiscard]] bool HasArchivedPosition(std::uint64_t pos) const;

    // EX-DELIVERY-07: Cursor context binding and out-of-order acknowledgement
    void RegisterCursor(CursorState cur);

    [[nodiscard]] bool ValidateOrMigrateCursor(
        const std::string& cursor_id,
        const std::string& branch_id,
        const std::string& app_binding_id,
        const std::string& view_version,
        bool explicit_migration_authorized,
        CursorState& out_cursor,
        core::CommonServiceError* err_out = nullptr
    );

    [[nodiscard]] CursorState AckSubscriptionPosition(
        const std::string& cursor_id,
        std::uint64_t ack_pos,
        std::uint64_t network_seq,
        std::uint64_t state_revision
    );

    // Cumulative batch ACK: confirms receipt of all events through ack_pos (advances continuous_ack_pos monotonically).
    [[nodiscard]] CursorState AckSubscriptionCumulative(
        const std::string& cursor_id,
        std::uint64_t ack_pos,
        std::uint64_t network_seq,
        std::uint64_t state_revision
    );

    // Independent 3-stage ACK: TRANSPORT(0) / APPLIED(1) / PLAYBACK(2) with per-channel media progress.
    [[nodiscard]] CursorState AckSubscriptionStage(
        const std::string& cursor_id,
        AckStage stage,
        std::uint64_t ack_pos,
        std::uint8_t media_channel = 0,
        std::uint64_t network_seq = 0,
        std::uint64_t state_revision = 0
    );

    // EX-DELIVERY-08: Cross-domain time mapping bridging into REAL worldloom::sensory::ToWorldObservationSource
    [[nodiscard]] CrossDomainBridgeResult BridgeObservationTimeToNative(
        const CrossDomainBridgeRequest& req
    ) const;

    // DS3-PRES-09 / DS3-SERV-12: Durable subscription, cursor, and consumer ACK persistence
    [[nodiscard]] core::Value SnapshotToValue() const;
    [[nodiscard]] bool RestoreFromValue(const core::Value& v);

private:
    [[nodiscard]] static DeliveryEventRecord FilterEventForSubscription(
        DeliveryEventRecord ev,
        const SubscriptionSpec& sub
    );

    [[nodiscard]] static std::optional<core::i64> ReadRuntimeScalar(
        const kernel::WorldSnapshot& snap,
        kernel::PersistentIdentity id,
        core::u32 field_id
    ) noexcept;

    const kernel::WorldRuntime* bound_runtime_{nullptr};
    kernel::PersistentIdentity tracked_entity_{};
    core::u32 tracked_field_id_{};
    kernel::Revision last_synced_runtime_rev_{0};
    std::uint64_t next_position_{1};
    std::uint64_t current_revision_{};
    std::int64_t current_state_{0};
    std::uint64_t online_min_position_{1};
    std::map<std::uint64_t, DeliveryEventRecord> adopted_events_{};
    std::map<std::uint64_t, DeliveryEventRecord> archived_events_{};
    std::map<std::string, SubscriptionSpec> subscriptions_{};
    std::set<std::string> paused_subscriptions_{};
    std::map<std::string, std::vector<DeliveryEventRecord>> pending_queues_{};
    std::map<std::string, DeliveryPollResult> trigger_results_{};
    std::map<std::string, CursorState> cursors_{};
};

} // namespace worldloom::sensory
