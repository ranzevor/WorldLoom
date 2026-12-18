#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/core/file_persistence.hpp>
#include <worldloom/core/platform_paths.hpp>

#include <algorithm>
#include <charconv>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace worldloom::core {

[[nodiscard]] inline auto operator<=>(const CommonResourceRef& a, const CommonResourceRef& b) noexcept {
    return std::tie(a.authority, a.kind, a.id) <=> std::tie(b.authority, b.kind, b.id);
}

[[nodiscard]] inline auto operator<=>(const CommonVersionRef& a, const CommonVersionRef& b) noexcept {
    return std::tie(a.resource, a.version, a.content_id) <=> std::tie(b.resource, b.version, b.content_id);
}

[[nodiscard]] inline auto operator<=>(const CommonSnapshotRef& a, const CommonSnapshotRef& b) noexcept {
    return std::tie(a.resource, a.revision) <=> std::tie(b.resource, b.revision);
}

[[nodiscard]] inline auto operator<=>(const CommonPrincipalRef& a, const CommonPrincipalRef& b) noexcept {
    return std::tie(a.authority, a.subject) <=> std::tie(b.authority, b.subject);
}

// --- Canonical Revisions, Paths, File Persistence & Content Identities ---

[[nodiscard]] inline bool IsValidPathString(std::string_view path) noexcept {
    return !path.empty() && path.find('\0') == std::string_view::npos;
}

[[nodiscard]] inline bool ParseRevisionU64(std::string_view text, std::uint64_t& out) noexcept {
    if (text.empty() || text.size() > 20u) return false;
    if (text == "0") {
        out = 0;
        return true;
    }
    if (text.front() == '0') return false;
    std::uint64_t parsed = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed, 10);
    if (ec != std::errc{} || ptr != text.data() + text.size()) return false;
    out = parsed;
    return true;
}

[[nodiscard]] inline std::string FormatRevisionU64(std::uint64_t rev) {
    return std::to_string(rev);
}

[[nodiscard]] inline bool ComputeDomainPrefixedContentId(
    std::string_view domain,
    const Value& value,
    std::string& out_content_id,
    ValueLimits limits = {}
) {
    std::vector<std::uint8_t> encoded;
    if (EncodeValue(value, encoded, limits) != ValueError::NONE) {
        return false;
    }
    Sha256 hasher;
    if (!domain.empty()) {
        hasher.Update(domain);
        const std::uint8_t zero = 0u;
        hasher.Update(std::span<const std::uint8_t>(&zero, 1));
    }
    hasher.Update(std::span<const std::uint8_t>(encoded));
    out_content_id = Sha256::ToPrefixedHex(hasher.Finalize());
    return true;
}

[[nodiscard]] inline bool ComputeOperationInputIdentity(
    std::string_view tool,
    std::string_view contract_version,
    const CommonPrincipalRef& principal,
    const CommonRequestContext& context,
    const Value& input,
    std::string& out_input_identity,
    ValueLimits limits = {}
) {
    CommonRequestContext canonical_ctx = context;
    canonical_ctx.business_key.reset();
    Value::Object entries;
    common_detail::PutField(entries, "tool", Value{std::string(tool)});
    common_detail::PutField(entries, "contract_version", Value{std::string(contract_version)});
    common_detail::PutField(entries, "principal", principal.ToValue());
    common_detail::PutField(entries, "context", canonical_ctx.ToValue());
    common_detail::PutField(entries, "input", input);
    return ComputeDomainPrefixedContentId(
        "WorldLoomOperation/1",
        common_detail::MakeObject(std::move(entries)),
        out_input_identity,
        limits);
}

[[nodiscard]] inline bool ComputeAuthorizationRequestIdentity(
    const CommonAuthorizationRequest& req,
    std::string& out_request_identity,
    ValueLimits limits = {}
) {
    return ComputeDomainPrefixedContentId(
        "WorldLoomAuthorization/1",
        req.ToValue(),
        out_request_identity,
        limits);
}

namespace op_detail {

[[nodiscard]] inline std::string CanonicalScopeKey(const CommonScope& scope) {
    std::string canonical;
    (void)SerializeCanonicalJson(scope.ToValue(), canonical);
    return canonical;
}

[[nodiscard]] inline Value ToStringArray(const std::vector<std::string>& items) {
    Value::Array arr;
    arr.reserve(items.size());
    for (const auto& s : items) {
        arr.emplace_back(s);
    }
    return Value{std::move(arr)};
}

[[nodiscard]] inline bool ReadStringArray(const Value& obj, std::string_view key, std::vector<std::string>& out) {
    const Value* m = Member(obj, key);
    const auto* arr = m ? std::get_if<Value::Array>(&m->data) : nullptr;
    if (arr == nullptr) return false;
    std::vector<std::string> parsed;
    parsed.reserve(arr->size());
    for (const auto& item : *arr) {
        const auto* s = std::get_if<std::string>(&item.data);
        if (s == nullptr) return false;
        parsed.push_back(*s);
    }
    out = std::move(parsed);
    return true;
}

[[nodiscard]] inline bool ReadU64String(const Value& obj, std::string_view key, std::uint64_t& out) {
    std::string s;
    return common_detail::ReadString(obj, key, s) && ParseRevisionU64(s, out);
}

[[nodiscard]] inline bool ReadOptValue(const Value& obj, std::string_view key, std::optional<Value>& out) {
    const Value* m = Member(obj, key);
    if (m == nullptr) {
        out.reset();
        return true;
    }
    out = *m;
    return true;
}

[[nodiscard]] inline JsonLimits StoredJsonLimits() noexcept {
    JsonLimits limits;
    limits.max_bytes = 64u * 1024u * 1024u;
    limits.max_nodes = 1'000'000u;
    limits.max_string_bytes = limits.max_bytes;
    limits.max_container_items = limits.max_nodes;
    return limits;
}

[[nodiscard]] inline bool WriteJsonFileAtomically(const std::string& path, const Value& doc) {
    if (!IsValidPathString(path)) return false;
    try {
        std::string serialized;
        if (SerializePrettyJson(doc, serialized, 2, nullptr, StoredJsonLimits()) != JsonError::NONE) {
            return false;
        }
        serialized.push_back('\n');
        const auto fs_path = ::worldloom::core::PlatformPath(path);
        if (fs_path.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(fs_path.parent_path(), ec);
            if (ec) return false;
        }
        const std::string lock_path = path + ".lock";
        ::worldloom::core::ScopedExclusiveLock lock(lock_path);
        if (!lock.Acquired()) return false;
        const auto write_res = ::worldloom::core::WriteFileAtomically(
            path,
            [&](std::ostream& out) {
                out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
                return out.good();
            },
            ::worldloom::core::ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
        return write_res.error_code == ::worldloom::core::ErrorCode::SUCCESS &&
               write_res.written && write_res.replaced;
    } catch (...) {
        return false;
    }
}

[[nodiscard]] inline bool ReadJsonFile(const std::string& path, Value& out_doc) {
    if (!IsValidPathString(path)) return false;
    try {
        const auto fs_path = ::worldloom::core::PlatformPath(path);
        if (!std::filesystem::is_regular_file(fs_path)) return false;
        std::ifstream in(fs_path, std::ios::binary);
        if (!in.is_open()) return false;
        const std::string contents(
            (std::istreambuf_iterator<char>(in)),
            std::istreambuf_iterator<char>());
        if (in.bad()) return false;
        return ParseJson(contents, out_doc, nullptr, StoredJsonLimits()) == JsonError::NONE;
    } catch (...) {
        return false;
    }
}

[[nodiscard]] inline std::vector<std::uint8_t> CanonicalSnapshotBytes(const CommonOperationSnapshot& s) {
    std::vector<std::uint8_t> bytes;
    (void)EncodeValue(s.ToValue(), bytes);
    return bytes;
}

[[nodiscard]] inline std::string MakeContentIdForValue(const Value& v, std::string_view fallback_tag) {
    std::string out;
    if (!ComputeValueContentId(v, out)) {
        out = Sha256::HashPrefixedHex(fallback_tag);
    }
    return out;
}

} // namespace op_detail

struct CommonToolResult {
    std::string contract_version{"1"};
    std::optional<CommonOperationSnapshot> operation{};
    std::optional<CommonTypedValue> data{};
    std::optional<CommonServiceError> error{};

    [[nodiscard]] bool operator==(const CommonToolResult&) const = default;
    [[nodiscard]] bool Succeeded() const noexcept { return !error.has_value(); }

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, CommonToolResult& out);
};

struct CommonOperationLookup {
    std::optional<CommonResourceRef> operation{};
    std::optional<std::string> business_key{};
    std::optional<std::string> tool{};

    [[nodiscard]] bool operator==(const CommonOperationLookup&) const = default;

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, CommonOperationLookup& out);
};

// --- Authorization Service (DS3-API-05) ---

struct AuthorizationGrant {
    CommonPrincipalRef principal{};
    std::string action{};
    CommonScope scope_filter{};
    std::optional<std::string> expires_at{};
    std::optional<CommonSnapshotRef> delegation{};
    bool active{true};
    std::uint64_t granted_at_revision{0};
    std::optional<std::uint64_t> revoked_at_revision{};

    [[nodiscard]] bool operator==(const AuthorizationGrant&) const = default;

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, AuthorizationGrant& out);
};

struct PrincipalCredentialBinding {
    std::string token{};
    CommonPrincipalRef principal{};
    CommonSnapshotRef evidence{};

    [[nodiscard]] bool operator==(const PrincipalCredentialBinding&) const = default;

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, PrincipalCredentialBinding& out);
};

class AuthorizationService {
public:
    explicit AuthorizationService(
        std::string authority = "worldloom.local",
        CommonVersionRef clock_ref = {}
    );

    void SetAvailable(bool available);

    void SetInitialRevisionKnown(bool known);

    [[nodiscard]] bool IsAvailable() const;

    [[nodiscard]] std::uint64_t AuthorityRevision() const;

    [[nodiscard]] const std::string& Authority() const noexcept { return authority_; }

    struct RolePolicy {
        std::string id;
        std::set<std::string,std::less<>> actions;
        bool proposals_only{};
    };
    struct AccessSnapshot {
        std::uint64_t revision{};
        std::vector<AuthorizationGrant> grants;
    };
    // Host role policies constrain existing grants too. They are supplied by
    // the host directory when a principal is bound or the service is opened.
    void BindRolePolicy(const CommonPrincipalRef& principal,RolePolicy limits);
    [[nodiscard]] std::string RoleId(const CommonPrincipalRef& principal) const;
    [[nodiscard]] bool ProposalsOnly(const CommonPrincipalRef& principal) const;
    [[nodiscard]] AccessSnapshot AccessFor(const CommonPrincipalRef& principal,std::string_view now) const;
    [[nodiscard]] bool ReplacePermissions(const CommonPrincipalRef& admin,const CommonPrincipalRef& target,
        const CommonScope& scope,const std::vector<std::string>& actions,std::optional<std::string> expires,
        std::uint64_t expected,std::string_view now,std::uint64_t& revision,
        const std::optional<std::pair<std::string,RolePolicy>>& registration={});

    enum class Enrollment { CREATED, EXISTING, RESERVED, INVALID };
    [[nodiscard]] static std::string PlayerBinding(std::string_view token);
    [[nodiscard]] Enrollment EnrollPlayer(const CommonPrincipalRef& principal,std::string_view token);

    [[nodiscard]] static std::string CredentialBinding(std::string_view token);
    [[nodiscard]] bool DescribeBinding(std::string_view binding, CommonPrincipalRef& principal,
                                        CommonSnapshotRef* evidence=nullptr) const;
    void RenewBootstrap(const CommonPrincipalRef& principal,std::string_view token);

    void RegisterPrincipalCredential(
        std::string token,
        CommonPrincipalRef principal,
        CommonSnapshotRef evidence_snapshot = {}
    );

    [[nodiscard]] bool ResolvePrincipal(
        std::string_view token,
        CommonPrincipalRef& out_principal,
        CommonSnapshotRef* out_evidence = nullptr
    ) const;

    std::uint64_t GrantPermission(
        CommonPrincipalRef principal,
        std::string action,
        CommonScope scope_filter,
        std::optional<std::string> expires_at = std::nullopt,
        std::optional<CommonSnapshotRef> delegation = std::nullopt
    );

    std::uint64_t RevokePermission(
        const CommonPrincipalRef& principal,
        std::string_view action,
        const CommonScope& scope_filter
    );

    [[nodiscard]] std::vector<CommonPrincipalRef> AuthorizedSubjects(std::string_view action,const CommonScope& scope,
        std::string_view now_timestamp) const;

    [[nodiscard]] bool HasActiveGrant(const CommonPrincipalRef& principal, std::string_view action,
                                      const CommonScope& scope, std::string_view now_timestamp) const;

    [[nodiscard]] CommonAuthorizationDecision EvaluateAuthorization(
        const CommonAuthorizationRequest& req,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] std::optional<CommonAuthorizationDecision> GetDecision(const CommonResourceRef& ref) const;

    // Checks whether an authorization boundary holds before vs after adoption decision commit.
    [[nodiscard]] CommonAuthorizationDecision ValidateAuthorizationBoundary(
        const CommonResourceRef& decision_ref,
        const CommonPrincipalRef& current_actor,
        std::string_view required_action,
        const CommonScope& scope,
        const std::vector<CommonResourceRef>& targets,
        AdoptionStage adoption_stage,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc()
    );

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, AuthorizationService& out);

    [[nodiscard]] bool SaveToFile(const std::string& path) const {
        return op_detail::WriteJsonFileAtomically(path, ToValue());
    }

    [[nodiscard]] bool LoadFromFile(const std::string& path);

    void TakeLoadedState(AuthorizationService&& source);

private:

    [[nodiscard]] static bool ScopeMatches(const CommonScope& granted, const CommonScope& req) noexcept;

    [[nodiscard]] const AuthorizationGrant* FindActiveGrantLocked(
        const CommonPrincipalRef& principal,
        std::string_view action,
        const CommonScope& scope,
        std::string_view now_timestamp
    ) const noexcept;

    [[nodiscard]] CommonSnapshotRef FindEvidenceLocked(const CommonPrincipalRef& principal) const;

    mutable std::mutex mutex_;
    std::string authority_;
    std::uint64_t authority_revision_{1};
    std::uint64_t decision_seq_{0};
    bool available_{true};
    bool initial_revision_known_{true};
    CommonVersionRef clock_;
    std::map<std::string, PrincipalCredentialBinding> credentials_;
    std::map<std::string,RolePolicy,std::less<>> role_policies_;
    [[nodiscard]] bool PermittedByRoleLocked(const CommonPrincipalRef& principal,std::string_view action) const noexcept;
    std::vector<AuthorizationGrant> grants_;
    std::map<CommonResourceRef, CommonAuthorizationDecision> decisions_;
};

// --- Persistent Operation Store & Lifecycle Service (DS3-API-06, DS3-API-07) ---

class OperationService {
public:
    void TakeLoadedState(OperationService&& source);
    using PersistHook = std::function<bool(const CommonOperationSnapshot&)>;

    explicit OperationService(std::string authority = "worldloom.local");

    void SetPersistFailureHook(PersistHook hook);

    [[nodiscard]] bool SetPersistenceDirectory(const std::string& dir);

    [[nodiscard]] bool SaveToDirectory(const std::string& dir) const;

    [[nodiscard]] bool LoadFromDirectory(const std::string& dir);

    [[nodiscard]] CommonToolResult SubmitOrReplayMutation(
        std::string_view tool,
        const CommonPrincipalRef& principal,
        const CommonRequestContext& context,
        const Value& input,
        AuthorizationService& auth,
        std::string_view required_action,
        std::vector<CommonResourceRef> targets,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc(),
        bool replay_only = false
    );

    [[nodiscard]] bool TransitionStatus(
        const CommonResourceRef& op_ref,
        OperationStatus next_status,
        std::optional<CommonWaitCondition> wait_cond = std::nullopt,
        std::optional<CommonServiceError> err = std::nullopt,
        std::optional<CommonTypedValue> result_data = std::nullopt,
        std::vector<CommonVersionRef> artifacts = {},
        CommonToolResult* out_result = nullptr
    );

    [[nodiscard]] bool RecordAdoptionDecision(
        const CommonResourceRef& op_ref,
        const CommonResourceRef& decision_ref
    );

    [[nodiscard]] CommonToolResult RecordAdoptionApplied(
        const CommonResourceRef& op_ref,
        const CommonResourceRef& decision_ref,
        std::vector<CommonSnapshotRef> boundaries,
        std::vector<CommonResourceRef> receipts,
        std::vector<CommonVersionRef> artifacts,
        std::optional<CommonTypedValue> result_data,
        std::vector<CommonPersistenceReceipt> persistence_receipts
    );

    [[nodiscard]] CommonToolResult RequestCancel(
        const CommonResourceRef& target_op_ref,
        const CommonResourceRef& cancel_op_ref,
        bool pre_decision_cleanup_confirmed
    );

    [[nodiscard]] bool MarkResultUnknown(
        const CommonResourceRef& op_ref,
        std::string reason
    );

    using RecoveryVerifier = std::function<OperationStatus(const CommonOperationSnapshot&, std::optional<CommonTypedValue>&, std::optional<CommonServiceError>&)>;

    [[nodiscard]] CommonToolResult RecoverOperation(
        const CommonOperationLookup& lookup,
        const CommonPrincipalRef& principal,
        AuthorizationService& auth,
        const RecoveryVerifier& verifier = {},
        std::optional<std::string> retry_business_key = std::nullopt,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc(),
        const CommonScope* scope = nullptr
    );

    [[nodiscard]] bool LinkRecoveryOperation(
        const CommonResourceRef& op_ref,
        const CommonResourceRef& recovery_op_ref
    );

    [[nodiscard]] CommonToolResult GetOperation(
        const CommonOperationLookup& lookup,
        const CommonPrincipalRef& principal,
        AuthorizationService& auth,
        std::string_view now_timestamp = ::worldloom::core::CurrentIso8601Utc(),
        const CommonScope* scope = nullptr
    );

    [[nodiscard]] Value ListOperations(const CommonPrincipalRef& principal,const CommonScope& scope,
        std::string_view tool,std::string_view status,std::uint64_t before,std::uint64_t limit,
        AuthorizationService& auth,std::string_view now_timestamp) const;

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(
        const Value& v,
        OperationService& out,
        std::string new_dir = {}
    );

private:
    struct StoredOperation {
        std::uint64_t revision_num{1};
        CommonScope scope{};
        CommonOperationSnapshot snapshot{};
        std::string required_action{};
        std::optional<CommonResourceRef> parent{};
        std::optional<CommonTypedValue> result_data{};

        [[nodiscard]] Value ToValue() const;

        [[nodiscard]] static bool FromValue(const Value& v, StoredOperation& out);
    };

    struct BusinessKeyTuple {
        std::string principal_authority;
        std::string principal_subject;
        std::string scope_key;
        std::string tool;
        std::string business_key;
        auto operator<=>(const BusinessKeyTuple&) const = default;
    };

    [[nodiscard]] static bool IsLegalTransition(OperationStatus from, OperationStatus to) noexcept;

    [[nodiscard]] StoredOperation* ResolveLookupLocked(const CommonOperationLookup& lookup,
        const CommonPrincipalRef& principal,const CommonScope* scope);

    [[nodiscard]] Value ToValueLocked() const;

    [[nodiscard]] bool SaveLocked(const std::string& dir) const;

    [[nodiscard]] bool PersistIfConfiguredLocked(const CommonResourceRef& op_ref) const;

    mutable std::mutex mutex_;
    std::string authority_;
    std::uint64_t next_op_seq_{0};
    std::string directory_{};
    PersistHook persist_hook_{};
    std::map<CommonResourceRef, StoredOperation> records_;
    std::map<BusinessKeyTuple, CommonResourceRef> business_key_index_;
};

// --- Resource Budget, Derivation, Reservations, Shared Work & Settlement (DS3-FLOW-07..09, EX-BUDGET-01..05) ---

enum class BudgetDerivationMode {
    INDEPENDENT = 0,
    PREALLOCATED_SHARE,
    SHARED_PARENT_QUOTA,
};

enum class AdmissionShortfallPolicy {
    REJECT_IMMEDIATELY = 0,
    WAIT_FOR_CAPACITY,
};

enum class ReservationState {
    ADMITTED_UNSENT = 0,
    WAITING_CAPACITY,
    IN_FLIGHT,
    METERING_PENDING_VERIFICATION,
    SETTLED,
    RELEASED_UNUSED,
};

struct BudgetRecord {
    CommonResourceRef budget_ref{};
    CommonResourceRef source_ref{};
    std::optional<CommonResourceRef> parent_budget{};
    BudgetDerivationMode mode{BudgetDerivationMode::INDEPENDENT};
    std::string unit{"units"};
    std::uint64_t limit{0};
    std::uint64_t consumed{0};
    std::uint64_t direct_reserved{0};
    std::uint64_t child_preallocated_reserved{0};
    std::uint64_t execution_cap{0};
    bool active{true};
    bool closed{false};
    std::vector<CommonScope> bound_world_branches{};

    [[nodiscard]] bool operator==(const BudgetRecord&) const = default;
    [[nodiscard]] bool Covers(const CommonScope& scope) const noexcept;
    [[nodiscard]] std::uint64_t Occupied() const noexcept;
    [[nodiscard]] std::uint64_t Available() const noexcept;
    [[nodiscard]] std::uint64_t OvercommittedDeficit() const noexcept;

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, BudgetRecord& out);
};

struct BudgetReservation {
    std::string reservation_id{};
    CommonResourceRef budget_ref{};
    CommonResourceRef source_ref{};
    CommonResourceRef operation_ref{};
    std::string execution_id{};
    std::uint64_t reserved_amount{0};
    std::uint64_t consumed_amount{0};
    ReservationState state{ReservationState::ADMITTED_UNSENT};
    bool cancel_requested{false};
    bool lease_expired{false};
    std::optional<CommonResourceRef> metering_receipt_ref{};

    [[nodiscard]] bool operator==(const BudgetReservation&) const = default;
    [[nodiscard]] bool HoldsCapacity() const noexcept;

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, BudgetReservation& out);
};

struct SharedWorkBeneficiary {
    CommonResourceRef request_ref{};
    bool active{true};
    bool cancelled_wait{false};
    bool delivered{false};
    std::optional<Value> delivered_result{};

    [[nodiscard]] bool operator==(const SharedWorkBeneficiary&) const = default;

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, SharedWorkBeneficiary& out);
};

struct SharedExecutionRecord {
    std::string execution_id{};
    std::string canonical_input_key{};
    CommonVersionRef semantics_ref{};
    CommonResourceRef shared_budget_ref{};
    std::string reservation_id{};
    bool continue_if_any_active{true};
    OperationStatus status{OperationStatus::RUNNING};
    std::uint64_t actual_consumed{0};
    std::optional<CommonResourceRef> metering_receipt_ref{};
    std::vector<SharedWorkBeneficiary> beneficiaries{};

    [[nodiscard]] bool operator==(const SharedExecutionRecord&) const = default;

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, SharedExecutionRecord& out);
};

struct QuotaAdjustmentPlan {
    CommonResourceRef budget_ref{};
    std::uint64_t previous_limit{0};
    std::uint64_t target_limit{0};
    std::uint64_t current_consumed{0};
    std::uint64_t current_reserved{0};
    std::uint64_t occupancy_deficit{0};
    std::vector<std::string> cancellable_unsent_reservations{};
    std::vector<std::string> preserved_in_flight_reservations{};
    bool applied{false};
    std::uint64_t post_limit{0};
    std::uint64_t post_available{0};

    [[nodiscard]] bool operator==(const QuotaAdjustmentPlan&) const = default;

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, QuotaAdjustmentPlan& out);
};

class BudgetService {
public:
    BudgetService() = default;

    [[nodiscard]] bool CreateRootBudget(
        CommonResourceRef budget_ref,
        CommonResourceRef source_ref,
        std::string unit,
        std::uint64_t limit,
        CommonServiceError* err_out = nullptr,
        std::optional<CommonScope> scope = std::nullopt
    );

    [[nodiscard]] bool DeriveChildBudget(
        CommonResourceRef child_ref,
        const CommonResourceRef& parent_ref,
        BudgetDerivationMode mode,
        std::uint64_t limit,
        CommonServiceError* err_out = nullptr,
        std::optional<CommonScope> scope = std::nullopt
    );

    [[nodiscard]] bool CloseChildBudget(
        const CommonResourceRef& child_ref,
        CommonServiceError* err_out = nullptr
    );

    [[nodiscard]] bool ReserveBudget(
        std::string reservation_id,
        const CommonResourceRef& budget_ref,
        const CommonResourceRef& operation_ref,
        std::uint64_t amount,
        AdmissionShortfallPolicy shortfall_policy = AdmissionShortfallPolicy::REJECT_IMMEDIATELY,
        std::optional<std::string> business_key = std::nullopt,
        BudgetReservation* out_reservation = nullptr,
        CommonServiceError* err_out = nullptr
    );

    [[nodiscard]] bool MarkReservationInFlight(
        std::string_view reservation_id,
        std::string execution_id
    );

    [[nodiscard]] bool MarkMeteringUnknown(std::string_view reservation_id);

    [[nodiscard]] bool CancelReservation(
        std::string_view reservation_id,
        std::optional<std::string> cancel_business_key = std::nullopt,
        BudgetReservation* out_reservation = nullptr
    );

    [[nodiscard]] bool SettleReservation(
        std::string_view reservation_id,
        std::uint64_t actual_consumed,
        CommonResourceRef metering_receipt_ref,
        std::optional<std::string> settle_business_key = std::nullopt,
        BudgetReservation* out_reservation = nullptr,
        CommonServiceError* err_out = nullptr
    );

    [[nodiscard]] bool ExpireReservationLease(
        std::string_view reservation_id,
        BudgetReservation* out_reservation = nullptr
    );

    // EX-BUDGET-04: Shared Work Execution
    [[nodiscard]] bool RegisterOrJoinSharedWork(
        std::string execution_id,
        std::string canonical_input_key,
        CommonVersionRef semantics_ref,
        const CommonResourceRef& shared_budget_ref,
        CommonResourceRef beneficiary_request_ref,
        std::uint64_t required_reserve,
        bool continue_if_any_active = true,
        SharedExecutionRecord* out_record = nullptr,
        CommonServiceError* err_out = nullptr
    );

    [[nodiscard]] bool CancelSharedBeneficiary(
        std::string_view execution_id,
        const CommonResourceRef& beneficiary_request_ref,
        SharedExecutionRecord* out_record = nullptr
    );

    [[nodiscard]] bool CompleteSharedWork(
        std::string_view execution_id,
        std::uint64_t actual_consumed,
        CommonResourceRef metering_receipt_ref,
        Value result_value,
        SharedExecutionRecord* out_record = nullptr
    );

    // EX-BUDGET-05: Quota adjustment, takeover replay, and branched world accounting.
    [[nodiscard]] QuotaAdjustmentPlan PlanAndApplyQuotaAdjustment(
        const CommonResourceRef& budget_ref,
        std::uint64_t new_limit,
        bool authorize_cancel_unsent,
        std::optional<std::string> adjustment_business_key = std::nullopt,
        std::optional<std::uint64_t> expected_limit=std::nullopt
    );

    [[nodiscard]] bool ForkWorldBudgetView(
        const CommonResourceRef& budget_ref,
        const CommonScope& child_world_branch
    );

    [[nodiscard]] Value ListBudgets(const CommonScope& scope,std::string_view cursor,std::size_t limit) const;
    [[nodiscard]] Value BudgetUsage(const CommonResourceRef& budget,std::string_view cursor,std::size_t limit) const;
    [[nodiscard]] std::optional<BudgetRecord> GetBudget(const CommonResourceRef& budget_ref) const;

    [[nodiscard]] std::optional<BudgetReservation> GetReservation(std::string_view reservation_id) const;

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, BudgetService& out);

    [[nodiscard]] bool SaveToFile(const std::string& path) const {
        return op_detail::WriteJsonFileAtomically(path, ToValue());
    }

    [[nodiscard]] bool LoadFromFile(const std::string& path);

private:
    [[nodiscard]] bool UpdateBudgetLocked(BudgetRecord next);
    [[nodiscard]] bool HoldLocked(const CommonResourceRef& budget_ref,std::uint64_t amount);
    [[nodiscard]] bool ReleaseHeldAmountLocked(const CommonResourceRef& budget_ref, std::uint64_t amount);

    [[nodiscard]] bool ApplySettlementLocked(
        const CommonResourceRef& budget_ref,
        std::uint64_t reserved_amount,
        std::uint64_t actual_consumed
    );

    mutable std::mutex mutex_;
    std::map<CommonResourceRef, BudgetRecord> budgets_;
    std::map<std::string, BudgetReservation> reservations_;
    std::map<std::string, std::string> reserve_bkey_index_;
    std::map<std::string, std::string> cancel_bkey_index_;
    std::map<std::string, std::string> settle_bkey_index_;
    std::map<std::string, SharedExecutionRecord> shared_executions_;
    std::map<std::pair<std::string, CommonVersionRef>, std::string> shared_dedup_index_;
    std::map<std::string, QuotaAdjustmentPlan> adjustment_plans_;
};

} // namespace worldloom::core
