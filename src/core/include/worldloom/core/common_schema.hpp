#pragma once

#include "worldloom/core/common_schema_v1_data.hpp"
#include "worldloom/core/json.hpp"
#include "worldloom/core/json_schema.hpp"
#include "worldloom/core/sha256.hpp"
#include "worldloom/core/value.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace worldloom::core {

[[nodiscard]] inline std::string CurrentIso8601Utc() {
    const auto now=std::chrono::system_clock::now();
    const auto today=std::chrono::floor<std::chrono::days>(now);
    const std::chrono::year_month_day date{today};
    const std::chrono::hh_mm_ss clock{std::chrono::floor<std::chrono::seconds>(now-today)};
    char text[40]{};
    std::snprintf(text,sizeof(text),"%04d-%02u-%02uT%02d:%02d:%02dZ",static_cast<int>(date.year()),
        static_cast<unsigned>(date.month()),static_cast<unsigned>(date.day()),static_cast<int>(clock.hours().count()),
        static_cast<int>(clock.minutes().count()),static_cast<int>(clock.seconds().count()));
    return text;
}

enum class ServiceErrorCategory {
    PROTOCOL = 0,
    SCHEMA,
    AUTHORIZATION,
    CONFLICT,
    MISSING_CAPABILITY,
    BUSINESS_REJECTION,
    BUDGET,
    EXECUTION,
    PERSISTENCE,
    RESULT_UNKNOWN,
};

enum class ServiceErrorCode {
    WL_PROTOCOL_UNSUPPORTED = 0,
    WL_SCHEMA_INVALID,
    WL_AUTH_DENIED,
    WL_AUTH_UNAVAILABLE,
    WL_REVISION_CONFLICT,
    WL_IDEMPOTENCY_CONFLICT,
    WL_CONTENT_CONFLICT,
    WL_CAPABILITY_MISSING,
    WL_RULE_REJECTED,
    WL_BUDGET_EXHAUSTED,
    WL_EXECUTION_FAILED,
    WL_PERSISTENCE_FAILED,
    WL_RESULT_UNKNOWN,
};

enum class OperationStatus {
    QUEUED = 0,
    RUNNING,
    WAITING,
    CANDIDATE_READY,
    COMPLETED,
    REJECTED,
    FAILED,
    CANCELLED,
    RESULT_UNKNOWN,
};

enum class AdoptionStage {
    NOT_APPLICABLE = 0,
    NOT_DECIDED,
    DECIDED,
    APPLIED,
    RESULT_UNKNOWN,
};

enum class PersistenceLevel {
    MEMORY = 0,
    RECOVERABLE,
    DURABLE,
};

enum class PersistenceStatus {
    CONFIRMED = 0,
    UNCONFIRMED,
    FAILED,
};

enum class AuthorizationPhase {
    ACCEPT = 0,
    EXECUTE,
    DECIDE,
    DELIVER,
    RECOVER,
};

enum class AuthorizationOutcome {
    ALLOWED = 0,
    DENIED,
    UNAVAILABLE,
};

namespace common_detail {

template <typename Enum, std::size_t N>
struct EnumTable {
    struct Pair {
        Enum value;
        std::string_view name;
    };
    Pair entries[N];

    [[nodiscard]] constexpr std::string_view ToString(Enum e) const noexcept {
        for (const auto& p : entries) {
            if (p.value == e) return p.name;
        }
        return "";
    }

    [[nodiscard]] constexpr bool Parse(std::string_view s, Enum& out) const noexcept {
        for (const auto& p : entries) {
            if (p.name == s) {
                out = p.value;
                return true;
            }
        }
        return false;
    }
};

inline constexpr EnumTable<ServiceErrorCategory, 10> kErrorCategoryTable{{
    {ServiceErrorCategory::PROTOCOL, "protocol"},
    {ServiceErrorCategory::SCHEMA, "schema"},
    {ServiceErrorCategory::AUTHORIZATION, "authorization"},
    {ServiceErrorCategory::CONFLICT, "conflict"},
    {ServiceErrorCategory::MISSING_CAPABILITY, "missing_capability"},
    {ServiceErrorCategory::BUSINESS_REJECTION, "business_rejection"},
    {ServiceErrorCategory::BUDGET, "budget"},
    {ServiceErrorCategory::EXECUTION, "execution"},
    {ServiceErrorCategory::PERSISTENCE, "persistence"},
    {ServiceErrorCategory::RESULT_UNKNOWN, "result_unknown"},
}};

inline constexpr EnumTable<ServiceErrorCode, 13> kErrorCodeTable{{
    {ServiceErrorCode::WL_PROTOCOL_UNSUPPORTED, "WL_PROTOCOL_UNSUPPORTED"},
    {ServiceErrorCode::WL_SCHEMA_INVALID, "WL_SCHEMA_INVALID"},
    {ServiceErrorCode::WL_AUTH_DENIED, "WL_AUTH_DENIED"},
    {ServiceErrorCode::WL_AUTH_UNAVAILABLE, "WL_AUTH_UNAVAILABLE"},
    {ServiceErrorCode::WL_REVISION_CONFLICT, "WL_REVISION_CONFLICT"},
    {ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT, "WL_IDEMPOTENCY_CONFLICT"},
    {ServiceErrorCode::WL_CONTENT_CONFLICT, "WL_CONTENT_CONFLICT"},
    {ServiceErrorCode::WL_CAPABILITY_MISSING, "WL_CAPABILITY_MISSING"},
    {ServiceErrorCode::WL_RULE_REJECTED, "WL_RULE_REJECTED"},
    {ServiceErrorCode::WL_BUDGET_EXHAUSTED, "WL_BUDGET_EXHAUSTED"},
    {ServiceErrorCode::WL_EXECUTION_FAILED, "WL_EXECUTION_FAILED"},
    {ServiceErrorCode::WL_PERSISTENCE_FAILED, "WL_PERSISTENCE_FAILED"},
    {ServiceErrorCode::WL_RESULT_UNKNOWN, "WL_RESULT_UNKNOWN"},
}};

inline constexpr EnumTable<OperationStatus, 9> kOperationStatusTable{{
    {OperationStatus::QUEUED, "queued"},
    {OperationStatus::RUNNING, "running"},
    {OperationStatus::WAITING, "waiting"},
    {OperationStatus::CANDIDATE_READY, "candidate_ready"},
    {OperationStatus::COMPLETED, "completed"},
    {OperationStatus::REJECTED, "rejected"},
    {OperationStatus::FAILED, "failed"},
    {OperationStatus::CANCELLED, "cancelled"},
    {OperationStatus::RESULT_UNKNOWN, "result_unknown"},
}};

inline constexpr EnumTable<AdoptionStage, 5> kAdoptionStageTable{{
    {AdoptionStage::NOT_APPLICABLE, "not_applicable"},
    {AdoptionStage::NOT_DECIDED, "not_decided"},
    {AdoptionStage::DECIDED, "decided"},
    {AdoptionStage::APPLIED, "applied"},
    {AdoptionStage::RESULT_UNKNOWN, "result_unknown"},
}};

inline constexpr EnumTable<PersistenceLevel, 3> kPersistenceLevelTable{{
    {PersistenceLevel::MEMORY, "memory"},
    {PersistenceLevel::RECOVERABLE, "recoverable"},
    {PersistenceLevel::DURABLE, "durable"},
}};

inline constexpr EnumTable<PersistenceStatus, 3> kPersistenceStatusTable{{
    {PersistenceStatus::CONFIRMED, "confirmed"},
    {PersistenceStatus::UNCONFIRMED, "unconfirmed"},
    {PersistenceStatus::FAILED, "failed"},
}};

inline constexpr EnumTable<AuthorizationPhase, 5> kAuthPhaseTable{{
    {AuthorizationPhase::ACCEPT, "accept"},
    {AuthorizationPhase::EXECUTE, "execute"},
    {AuthorizationPhase::DECIDE, "decide"},
    {AuthorizationPhase::DELIVER, "deliver"},
    {AuthorizationPhase::RECOVER, "recover"},
}};

inline constexpr EnumTable<AuthorizationOutcome, 3> kAuthOutcomeTable{{
    {AuthorizationOutcome::ALLOWED, "allowed"},
    {AuthorizationOutcome::DENIED, "denied"},
    {AuthorizationOutcome::UNAVAILABLE, "unavailable"},
}};

inline Value MakeObject(Value::Object entries) {
    std::sort(entries.begin(), entries.end(), [](const Value::Object::value_type& a, const Value::Object::value_type& b) {
        return Utf8ByteLess(a.first, b.first);
    });
    return Value{std::move(entries)};
}

inline void PutField(Value::Object& entries, std::string_view key, Value val) {
    entries.emplace_back(std::string(key), std::move(val));
}

template <typename T>
inline Value ToValueArray(const std::vector<T>& items) {
    Value::Array arr;
    arr.reserve(items.size());
    for (const auto& item : items) {
        arr.push_back(item.ToValue());
    }
    return Value{std::move(arr)};
}

[[nodiscard]] inline bool ReadString(const Value& obj, std::string_view key, std::string& out) {
    const Value* m = Member(obj, key);
    const auto* s = m ? std::get_if<std::string>(&m->data) : nullptr;
    if (s == nullptr) return false;
    out = *s;
    return true;
}

[[nodiscard]] inline bool ReadOptString(
    const Value& obj,
    std::string_view key,
    std::optional<std::string>& out
) {
    const Value* m = Member(obj, key);
    if (m == nullptr) {
        out.reset();
        return true;
    }
    const auto* s = std::get_if<std::string>(&m->data);
    if (s == nullptr) return false;
    out = *s;
    return true;
}

[[nodiscard]] inline bool ReadBool(const Value& obj, std::string_view key, bool& out) {
    const Value* m = Member(obj, key);
    const auto* b = m ? std::get_if<bool>(&m->data) : nullptr;
    if (b == nullptr) return false;
    out = *b;
    return true;
}

template <typename T>
[[nodiscard]] inline bool ReadStruct(const Value& obj, std::string_view key, T& out) {
    const Value* m = Member(obj, key);
    return m != nullptr && T::FromValue(*m, out);
}

template <typename T>
[[nodiscard]] inline bool ReadOptStruct(
    const Value& obj,
    std::string_view key,
    std::optional<T>& out
) {
    const Value* m = Member(obj, key);
    if (m == nullptr) {
        out.reset();
        return true;
    }
    T val;
    if (!T::FromValue(*m, val)) return false;
    out = std::move(val);
    return true;
}

template <typename T>
[[nodiscard]] inline bool ReadArray(const Value& obj, std::string_view key, std::vector<T>& out) {
    const Value* m = Member(obj, key);
    const auto* arr = m ? std::get_if<Value::Array>(&m->data) : nullptr;
    if (arr == nullptr) return false;
    std::vector<T> parsed;
    parsed.reserve(arr->size());
    for (const auto& elem : *arr) {
        T item;
        if (!T::FromValue(elem, item)) return false;
        parsed.push_back(std::move(item));
    }
    out = std::move(parsed);
    return true;
}

} // namespace common_detail

[[nodiscard]] constexpr std::string_view ToString(ServiceErrorCategory c) noexcept {
    return common_detail::kErrorCategoryTable.ToString(c);
}
[[nodiscard]] constexpr bool ParseServiceErrorCategory(std::string_view s, ServiceErrorCategory& out) noexcept {
    return common_detail::kErrorCategoryTable.Parse(s, out);
}
[[nodiscard]] constexpr std::string_view ToString(ServiceErrorCode c) noexcept {
    return common_detail::kErrorCodeTable.ToString(c);
}
[[nodiscard]] constexpr bool ParseServiceErrorCode(std::string_view s, ServiceErrorCode& out) noexcept {
    return common_detail::kErrorCodeTable.Parse(s, out);
}
[[nodiscard]] constexpr std::string_view ToString(OperationStatus s) noexcept {
    return common_detail::kOperationStatusTable.ToString(s);
}
[[nodiscard]] constexpr bool ParseOperationStatus(std::string_view s, OperationStatus& out) noexcept {
    return common_detail::kOperationStatusTable.Parse(s, out);
}
[[nodiscard]] constexpr std::string_view ToString(AdoptionStage s) noexcept {
    return common_detail::kAdoptionStageTable.ToString(s);
}
[[nodiscard]] constexpr bool ParseAdoptionStage(std::string_view s, AdoptionStage& out) noexcept {
    return common_detail::kAdoptionStageTable.Parse(s, out);
}
[[nodiscard]] constexpr std::string_view ToString(PersistenceLevel l) noexcept {
    return common_detail::kPersistenceLevelTable.ToString(l);
}
[[nodiscard]] constexpr bool ParsePersistenceLevel(std::string_view s, PersistenceLevel& out) noexcept {
    return common_detail::kPersistenceLevelTable.Parse(s, out);
}
[[nodiscard]] constexpr std::string_view ToString(PersistenceStatus s) noexcept {
    return common_detail::kPersistenceStatusTable.ToString(s);
}
[[nodiscard]] constexpr bool ParsePersistenceStatus(std::string_view s, PersistenceStatus& out) noexcept {
    return common_detail::kPersistenceStatusTable.Parse(s, out);
}
[[nodiscard]] constexpr std::string_view ToString(AuthorizationPhase p) noexcept {
    return common_detail::kAuthPhaseTable.ToString(p);
}
[[nodiscard]] constexpr bool ParseAuthorizationPhase(std::string_view s, AuthorizationPhase& out) noexcept {
    return common_detail::kAuthPhaseTable.Parse(s, out);
}
[[nodiscard]] constexpr std::string_view ToString(AuthorizationOutcome o) noexcept {
    return common_detail::kAuthOutcomeTable.ToString(o);
}
[[nodiscard]] constexpr bool ParseAuthorizationOutcome(std::string_view s, AuthorizationOutcome& out) noexcept {
    return common_detail::kAuthOutcomeTable.Parse(s, out);
}

[[nodiscard]] constexpr ServiceErrorCategory CategoryForErrorCode(ServiceErrorCode code) noexcept {
    switch (code) {
        case ServiceErrorCode::WL_PROTOCOL_UNSUPPORTED: return ServiceErrorCategory::PROTOCOL;
        case ServiceErrorCode::WL_SCHEMA_INVALID: return ServiceErrorCategory::SCHEMA;
        case ServiceErrorCode::WL_AUTH_DENIED:
        case ServiceErrorCode::WL_AUTH_UNAVAILABLE: return ServiceErrorCategory::AUTHORIZATION;
        case ServiceErrorCode::WL_REVISION_CONFLICT:
        case ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT:
        case ServiceErrorCode::WL_CONTENT_CONFLICT: return ServiceErrorCategory::CONFLICT;
        case ServiceErrorCode::WL_CAPABILITY_MISSING: return ServiceErrorCategory::MISSING_CAPABILITY;
        case ServiceErrorCode::WL_RULE_REJECTED: return ServiceErrorCategory::BUSINESS_REJECTION;
        case ServiceErrorCode::WL_BUDGET_EXHAUSTED: return ServiceErrorCategory::BUDGET;
        case ServiceErrorCode::WL_EXECUTION_FAILED: return ServiceErrorCategory::EXECUTION;
        case ServiceErrorCode::WL_PERSISTENCE_FAILED: return ServiceErrorCategory::PERSISTENCE;
        case ServiceErrorCode::WL_RESULT_UNKNOWN: return ServiceErrorCategory::RESULT_UNKNOWN;
    }
    return ServiceErrorCategory::EXECUTION;
}

[[nodiscard]] inline bool ComputeValueContentId(
    const Value& value,
    std::string& out_content_id,
    ValueLimits limits = {}
) {
    std::vector<std::uint8_t> encoded;
    if (EncodeValue(value, encoded, limits) != ValueError::NONE) {
        return false;
    }
    out_content_id = Sha256::HashPrefixedHex(std::span<const std::uint8_t>(encoded));
    return true;
}

struct CommonResourceRef {
    std::string authority{};
    std::string kind{};
    std::string id{};

    [[nodiscard]] bool operator==(const CommonResourceRef&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonResourceRef& out);
};

struct CommonVersionRef {
    CommonResourceRef resource{};
    std::string version{};
    std::string content_id{};

    [[nodiscard]] bool operator==(const CommonVersionRef&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonVersionRef& out);
};

struct CommonSnapshotRef {
    CommonResourceRef resource{};
    std::string revision{};

    [[nodiscard]] bool operator==(const CommonSnapshotRef&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonSnapshotRef& out);
};

struct CommonPrincipalRef {
    std::string authority{};
    std::string subject{};

    [[nodiscard]] bool operator==(const CommonPrincipalRef&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonPrincipalRef& out);
};

struct CommonTypedValue {
    CommonVersionRef schema{};
    Value value{};

    [[nodiscard]] bool operator==(const CommonTypedValue&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonTypedValue& out);
};

struct CommonDependency {
    std::string role{};
    CommonVersionRef reference{};

    [[nodiscard]] bool operator==(const CommonDependency&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonDependency& out);
};

struct CommonScope {
    CommonResourceRef project{};
    std::optional<CommonResourceRef> world{};
    std::optional<CommonResourceRef> instance{};
    std::optional<CommonResourceRef> branch{};
    std::optional<CommonResourceRef> application_binding{};

    [[nodiscard]] bool operator==(const CommonScope&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonScope& out);
};

struct CommonRecoveryAction {
    std::string action{};
    std::optional<CommonResourceRef> target{};
    std::optional<std::string> required_permission{};

    [[nodiscard]] bool operator==(const CommonRecoveryAction&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonRecoveryAction& out);
};

struct CommonServiceError {
    ServiceErrorCategory category{ServiceErrorCategory::EXECUTION};
    ServiceErrorCode code{ServiceErrorCode::WL_EXECUTION_FAILED};
    std::string phase{};
    std::vector<CommonResourceRef> targets{};
    std::string reason{};
    std::optional<CommonTypedValue> details{};
    std::vector<CommonRecoveryAction> recovery{};

    [[nodiscard]] bool operator==(const CommonServiceError&) const = default;

    [[nodiscard]] static CommonServiceError Make(
        ServiceErrorCode err_code,
        std::string phase_name,
        std::string reason_text,
        std::vector<CommonResourceRef> err_targets = {},
        std::vector<CommonRecoveryAction> err_recovery = {},
        std::optional<CommonTypedValue> err_details = std::nullopt
    );

    [[nodiscard]] Value ToValue() const;

    [[nodiscard]] static bool FromValue(const Value& v, CommonServiceError& out);
};

struct CommonRequestContext {
    CommonScope scope{};
    CommonVersionRef service_profile{};
    std::vector<CommonSnapshotRef> expected{};
    std::string purpose{};
    std::vector<CommonResourceRef> budget_refs{};
    std::optional<std::string> business_key{};
    std::optional<CommonResourceRef> parent_operation{};
    std::vector<CommonTypedValue> extensions{};
    bool include_empty_extensions{false};

    [[nodiscard]] bool operator==(const CommonRequestContext&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonRequestContext& out);
};

struct CommonPersistenceReceipt {
    CommonSnapshotRef subject{};
    CommonVersionRef profile{};
    PersistenceLevel level{PersistenceLevel::DURABLE};
    PersistenceStatus status{PersistenceStatus::CONFIRMED};
    CommonResourceRef receipt{};

    [[nodiscard]] bool operator==(const CommonPersistenceReceipt&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonPersistenceReceipt& out);
};

struct CommonAdoptionProgress {
    AdoptionStage stage{AdoptionStage::NOT_APPLICABLE};
    std::optional<CommonResourceRef> decision{};
    std::vector<CommonSnapshotRef> boundaries{};
    std::vector<CommonResourceRef> receipts{};

    [[nodiscard]] bool operator==(const CommonAdoptionProgress&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonAdoptionProgress& out);
};

struct CommonWaitCondition {
    CommonServiceError reason{};
    std::optional<CommonResourceRef> resume_ref{};

    [[nodiscard]] bool operator==(const CommonWaitCondition&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonWaitCondition& out);
};

struct CommonOperationSnapshot {
    CommonResourceRef operation{};
    std::string revision{};
    CommonPrincipalRef principal{};
    std::string tool{};
    std::string input_identity{};
    OperationStatus status{OperationStatus::QUEUED};
    bool cancel_requested{false};
    std::optional<CommonResourceRef> cancel_operation{};
    std::optional<CommonWaitCondition> wait{};
    std::vector<CommonVersionRef> artifacts{};
    CommonAdoptionProgress adoption{};
    std::vector<CommonPersistenceReceipt> persistence{};
    std::optional<CommonServiceError> error{};
    std::vector<CommonResourceRef> children{};
    std::optional<CommonResourceRef> recovery_operation{};

    [[nodiscard]] bool operator==(const CommonOperationSnapshot&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonOperationSnapshot& out);
};

struct CommonAuthorizationRequest {
    CommonResourceRef operation{};
    CommonPrincipalRef principal{};
    std::string action{};
    std::vector<CommonResourceRef> targets{};
    CommonScope scope{};
    std::string purpose{};
    std::string input_identity{};
    AuthorizationPhase phase{AuthorizationPhase::ACCEPT};

    [[nodiscard]] bool operator==(const CommonAuthorizationRequest&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonAuthorizationRequest& out);
};

struct CommonAuthorizationDecision {
    CommonResourceRef decision{};
    CommonPrincipalRef principal{};
    std::string request_identity{};
    AuthorizationOutcome outcome{AuthorizationOutcome::ALLOWED};
    CommonScope scope{};
    std::optional<std::string> authority_revision{};
    CommonVersionRef clock{};
    std::string checked_at{};
    std::optional<std::string> expires_at{};
    CommonSnapshotRef evidence{};
    std::optional<CommonSnapshotRef> delegation{};
    std::optional<CommonResourceRef> boundary_guard{};
    std::optional<CommonServiceError> error{};
    std::optional<std::string> last_known_authority_revision{};

    [[nodiscard]] bool operator==(const CommonAuthorizationDecision&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonAuthorizationDecision& out);
};

struct CommonLimits {
    std::string max_request_bytes{"1048576"};
    std::string max_result_bytes{"1048576"};
    std::string max_depth{"64"};
    std::string max_collection_items{"4096"};
    std::string max_string_bytes{"65536"};
    std::string max_definition_bytes{"262144"};
    std::string max_pending_operations{"256"};

    [[nodiscard]] bool operator==(const CommonLimits&) const = default;
    [[nodiscard]] Value ToValue() const;
    [[nodiscard]] static bool FromValue(const Value& v, CommonLimits& out);
};

[[nodiscard]] inline const JsonSchema& CommonSchemaValidator() {
    static const JsonSchema instance = [] {
        JsonSchema s;
        (void)JsonSchema::CreateFromJson(CommonSchemaV1Json(), s);
        return s;
    }();
    return instance;
}

[[nodiscard]] inline bool ValidateCommonDefinition(
    std::string_view def_name,
    const Value& instance,
    SchemaViolation* first_violation = nullptr,
    std::vector<SchemaViolation>* all_violations = nullptr,
    std::size_t max_depth = 64u
) {
    const std::string ref = def_name.empty() ? std::string("#") : ("#/$defs/" + std::string(def_name));
    return CommonSchemaValidator().ValidateRef(ref, instance, first_violation, all_violations, max_depth);
}

[[nodiscard]] inline bool ValidateCommonDefinitionJson(
    std::string_view def_name,
    std::string_view json_text,
    Value* parsed_out = nullptr,
    JsonDiagnostic* json_diag = nullptr,
    SchemaViolation* schema_violation = nullptr,
    JsonLimits limits = {}
) {
    Value parsed;
    if (ParseJson(json_text, parsed, json_diag, limits) != JsonError::NONE) {
        return false;
    }
    if (!ValidateCommonDefinition(def_name, parsed, schema_violation)) {
        return false;
    }
    if (parsed_out != nullptr) {
        *parsed_out = std::move(parsed);
    }
    return true;
}

} // namespace worldloom::core
