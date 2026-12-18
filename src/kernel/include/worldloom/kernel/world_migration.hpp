#pragma once

#include <worldloom/kernel/world_migration_source.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <compare>
#include <cstddef>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace worldloom::kernel {

inline constexpr u32 kWorldMigrationPlanSchemaVersion = 1;
inline constexpr u32 kWorldMigrationLinkSchemaVersion = 1;
inline constexpr u32 kWorldMigrationDeclarationPlanSchemaVersion = 2;
inline constexpr u32 kWorldMigrationDeclarationLinkSchemaVersion = 2;
inline constexpr u32 kWorldMigrationExtendedPlanSchemaVersion = 3;
inline constexpr u32 kWorldMigrationExtendedLinkSchemaVersion = 3;
inline constexpr u32 kWorldMigrationLinkMagic = 0x314D4C57;
inline constexpr u64 kWorldMigrationLinkHeaderBytes = 24;

struct WorldMigrationCodecOptions {
    u64 max_payload_bytes = 16ull * 1024 * 1024;
    u64 max_description_bytes = 64ull * 1024;
    u64 max_total_entries = 100000;
};

struct WorldMigrationNamedKey {
    ~WorldMigrationNamedKey() = default;
    u32 naming_version = 1;
    std::string scope = std::string(0, '\0');
    std::string name = std::string(0, '\0');
    [[nodiscard]] bool operator==(const WorldMigrationNamedKey&) const = default;
};

struct WorldMigrationReference {
    ~WorldMigrationReference() = default;
    WorldMigrationNamedKey key;
    u64 version = 0;
    SHA256::Digest spec_sha256;
    [[nodiscard]] bool operator==(const WorldMigrationReference&) const = default;
};

struct WorldMigrationBoundaryContext {
    u32 schema_version = 0;
    WorldRuntimeProfile profile = WorldRuntimeProfile::SCALAR;
    WorldAddress address{};
    TimeDomainId time_domain = 0;
    DefinitionVersion definition_version = 0;
    TimeDomainVersion time_domain_version = 0;
    Revision revision = 0;
    WorldTime time = 0;
    [[nodiscard]] bool operator==(const WorldMigrationBoundaryContext&) const = default;
};

struct WorldMigrationByteBindings {
    u64 checkpoint_bytes = 0, complete_prefix_bytes = 0, actual_bytes = 0;
    SHA256::Digest checkpoint_sha256, complete_prefix_sha256, actual_sha256;
    [[nodiscard]] bool operator==(const WorldMigrationByteBindings&) const = default;
};

struct WorldMigrationFrameBinding {
    WorldCapturedJournalFrameBoundary boundary;
    u64 frame_bytes = 0;
    SHA256::Digest frame_sha256;
    u64 checkpoint_bytes = 0;
    SHA256::Digest checkpoint_sha256;
    [[nodiscard]] bool operator==(const WorldMigrationFrameBinding&) const = default;
};

struct WorldMigrationJournalBindings {
    WorldMigrationFrameBinding first, last;
    [[nodiscard]] bool operator==(const WorldMigrationJournalBindings&) const = default;
};

struct WorldMigrationSourceBinding {
    ~WorldMigrationSourceBinding() = default;
    WorldMigrationNamedKey key;
    WorldMigrationSourceDescriptor descriptor;
    std::optional<WorldMigrationJournalBindings> frames;
    [[nodiscard]] bool operator==(const WorldMigrationSourceBinding&) const = default;
};

struct WorldMigrationTargetBinding {
    ~WorldMigrationTargetBinding() = default;
    WorldMigrationNamedKey key;
    WorldMigrationBoundaryContext context;
    WorldMigrationFrameBinding first;
    [[nodiscard]] bool operator==(const WorldMigrationTargetBinding&) const = default;
};

struct WorldMigrationFieldSelector {
    IssuedEntityIdentity entity;
    u32 field_id = 0;
    constexpr auto operator<=>(const WorldMigrationFieldSelector&) const noexcept = default;
};

enum class WorldMigrationStrategy : u8 {
    REL_VERSION_CHANGE = 1,
    REL_DECLARATION_EVOLUTION = 2,
    SCALAR_VERSION_CHANGE = 3,
    CROSS_PROFILE_SCALAR_TO_RELATIONS = 4,
    CROSS_PROFILE_RELATIONS_TO_SCALAR = 5
};
enum class WorldMigrationFieldOperation : u8 { KEEP = 1, CONVERT = 2, ADD = 3, REMOVE = 4 };
enum class WorldMigrationConversionPolicy : u8 { NONE = 0, REVERSIBLE = 1, SOURCE_ARCHIVE_ONLY = 2 };
enum class WorldMigrationLossKind : u8 { CURRENT_FIELD_REMOVED = 1, CURRENT_FIELD_MEANING_CHANGED = 2 };
enum class WorldMigrationManualReason : u8 {
    MEANING_UNRESOLVED = 1, RULE_SOURCE_UNAVAILABLE = 2,
    ACTIVE_POLICY_UNRESOLVED = 3, EXTERNAL_INPUT_MISSING = 4
};
enum class WorldMigrationQueryBoundary : u8 { SOURCE_CAPTURE = 1, TARGET_FIRST = 2 };

struct WorldMigrationEntityMapping {
    IssuedEntityIdentity source, target;
    [[nodiscard]] bool operator==(const WorldMigrationEntityMapping&) const = default;
};

struct WorldMigrationFieldMapping {
    ~WorldMigrationFieldMapping() = default;
    WorldMigrationFieldOperation operation = WorldMigrationFieldOperation::KEEP;
    std::optional<WorldMigrationFieldSelector> source, target;
    std::optional<PropertyValue> source_value, target_value;
    std::string meaning_before = std::string(0, '\0'), meaning_after = std::string(0, '\0');
    std::string unit_before = std::string(0, '\0'), unit_after = std::string(0, '\0');
    std::optional<WorldMigrationReference> converter;
    WorldMigrationConversionPolicy conversion_policy = WorldMigrationConversionPolicy::NONE;
    std::optional<WorldMigrationReference> inverse_converter;
    [[nodiscard]] bool operator==(const WorldMigrationFieldMapping&) const = default;
};

struct WorldMigrationLoss {
    ~WorldMigrationLoss() = default;
    WorldMigrationLossKind kind = WorldMigrationLossKind::CURRENT_FIELD_REMOVED;
    WorldMigrationFieldSelector source;
    PropertyValue source_value;
    std::string meaning = std::string(0, '\0'), reason = std::string(0, '\0');
    [[nodiscard]] bool operator==(const WorldMigrationLoss&) const = default;
};

struct WorldMigrationRuleSelector {
    ~WorldMigrationRuleSelector() = default;
    RuleId rule_id = 0;
    RuleImplementationSource source;
    [[nodiscard]] bool operator==(const WorldMigrationRuleSelector&) const = default;
};

struct WorldMigrationPendingAction {
    ~WorldMigrationPendingAction() = default;
    IssuedActionIdentity action;
    ActionState state = ActionState::PREPARED;
    Revision started_revision = 0;
    WorldTime started_time = 0;
    RuleImplementationSource rule_source;
    [[nodiscard]] bool operator==(const WorldMigrationPendingAction&) const = default;
};

using WorldMigrationManualSubject = std::variant<IssuedEntityIdentity, WorldMigrationFieldSelector,
    IssuedActionIdentity, WorldMigrationRuleSelector>;

struct WorldMigrationManualItem {
    ~WorldMigrationManualItem() = default;
    WorldMigrationNamedKey key;
    WorldMigrationManualSubject subject;
    WorldMigrationManualReason reason_kind = WorldMigrationManualReason::MEANING_UNRESOLVED;
    std::string reason = std::string(0, '\0');
    WorldMigrationNamedKey responsible_role;
    std::optional<WorldMigrationReference> decision;
    [[nodiscard]] bool operator==(const WorldMigrationManualItem&) const = default;
};

struct WorldMigrationFieldExpectation {
    ~WorldMigrationFieldExpectation() = default;
    WorldMigrationQueryBoundary boundary = WorldMigrationQueryBoundary::TARGET_FIRST;
    WorldMigrationFieldSelector field;
    // absent 匹配已存在实体上的缺失字段；目标实体须存在。
    std::optional<PropertyValue> expected;
    [[nodiscard]] bool operator==(const WorldMigrationFieldExpectation&) const = default;
};
struct WorldMigrationPreservedState {
    [[nodiscard]] bool operator==(const WorldMigrationPreservedState&) const = default;
};
struct WorldMigrationDeclarationExpectation {
    ~WorldMigrationDeclarationExpectation() = default;
    WorldMigrationQueryBoundary boundary = WorldMigrationQueryBoundary::TARGET_FIRST;
    RelationTypeKey type{};
    std::optional<RelationTypeDefinition> expected;
    [[nodiscard]] bool operator==(const WorldMigrationDeclarationExpectation&) const = default;
};

struct WorldMigrationLimitsExpectation {
    ~WorldMigrationLimitsExpectation() = default;
    WorldMigrationQueryBoundary boundary = WorldMigrationQueryBoundary::TARGET_FIRST;
    RelationLimits expected;
    [[nodiscard]] bool operator==(const WorldMigrationLimitsExpectation&) const = default;
};

struct WorldMigrationDeclarationPreservedState {
    [[nodiscard]] bool operator==(const WorldMigrationDeclarationPreservedState&) const = default;
};

enum class WorldMigrationProbeScenario : u8 { CONTINUE = 1, COMPLETE = 2, CANCEL = 3 };

struct WorldMigrationActiveProbeStep {
    ~WorldMigrationActiveProbeStep() = default;
    ActionState requested_state = ActionState::RUNNING;
    std::optional<WorldTime> requested_time;
    ActionReceipt receipt;
    WorldMigrationBoundaryContext after_context;
    u64 after_checkpoint_bytes = 0;
    SHA256::Digest after_checkpoint_sha256;
    [[nodiscard]] bool operator==(const WorldMigrationActiveProbeStep&) const = default;
};

struct WorldMigrationActiveProbeResult {
    ~WorldMigrationActiveProbeResult() = default;
    u32 probe_schema = 1;
    WorldMigrationProbeScenario scenario = WorldMigrationProbeScenario::CONTINUE;
    IssuedActionIdentity action{};
    RuleId rule_id = 0;
    RuleImplementationSource rule_source;
    u64 base_checkpoint_bytes = 0;
    SHA256::Digest base_checkpoint_sha256;
    std::vector<WorldMigrationActiveProbeStep> steps = std::vector<WorldMigrationActiveProbeStep>(0);
    [[nodiscard]] bool operator==(const WorldMigrationActiveProbeResult&) const = default;
};

struct WorldMigrationActiveExpectation {
    ~WorldMigrationActiveExpectation() = default;
    WorldMigrationActiveProbeResult expected;
    [[nodiscard]] bool operator==(const WorldMigrationActiveExpectation&) const = default;
};

enum class WorldMigrationActivePolicy : u8 { KEEP = 1 };

struct WorldMigrationExactActivePolicy {
    ~WorldMigrationExactActivePolicy() = default;
    IssuedActionIdentity action{};
    RuleId rule_id = 0;
    RuleImplementationSource source;
    WorldMigrationActivePolicy policy = WorldMigrationActivePolicy::KEEP;
    [[nodiscard]] bool operator==(const WorldMigrationExactActivePolicy&) const = default;
};

struct WorldMigrationDeclarationEvolution {
    ~WorldMigrationDeclarationEvolution() = default;
    RelationOptions source_options, target_options;
    WorldRuntimeDispatchPolicy source_dispatch, target_dispatch;
    std::vector<WorldMigrationRuleSelector> target_defaults = std::vector<WorldMigrationRuleSelector>(0);
    std::vector<WorldMigrationExactActivePolicy> exact_active_policies = std::vector<WorldMigrationExactActivePolicy>(0);
    [[nodiscard]] bool operator==(const WorldMigrationDeclarationEvolution&) const = default;
};

enum class WorldMigrationDeclarationLossKind : u8 {
    TYPE_DROPPED_ON_SCALAR_DOWNGRADE = 1,
    LIMITS_DROPPED_ON_SCALAR_DOWNGRADE = 2
};

struct WorldMigrationDeclarationLoss {
    ~WorldMigrationDeclarationLoss() = default;
    WorldMigrationDeclarationLossKind kind = WorldMigrationDeclarationLossKind::TYPE_DROPPED_ON_SCALAR_DOWNGRADE;
    RelationTypeKey type{};
    std::string meaning = std::string(0, '\0');
    std::string reason = std::string(0, '\0');
    [[nodiscard]] bool operator==(const WorldMigrationDeclarationLoss&) const = default;
};

struct WorldMigrationRelationLoss {
    ~WorldMigrationRelationLoss() = default;
    RelationIdentity identity{};
    RelationTypeKey type{};
    std::string reason = std::string(0, '\0');
    [[nodiscard]] bool operator==(const WorldMigrationRelationLoss&) const = default;
};

struct WorldMigrationProfileEvolution {
    ~WorldMigrationProfileEvolution() = default;
    WorldRuntimeDispatchPolicy source_dispatch, target_dispatch;
    std::optional<RelationOptions> source_options, target_options;
    std::vector<WorldMigrationRuleSelector> target_defaults = std::vector<WorldMigrationRuleSelector>(0);
    std::vector<WorldMigrationExactActivePolicy> exact_active_policies = std::vector<WorldMigrationExactActivePolicy>(0);
    std::vector<WorldMigrationDeclarationLoss> declaration_losses = std::vector<WorldMigrationDeclarationLoss>(0);
    std::vector<WorldMigrationRelationLoss> relation_losses = std::vector<WorldMigrationRelationLoss>(0);
    [[nodiscard]] bool operator==(const WorldMigrationProfileEvolution&) const = default;
};

using WorldMigrationQuerySubject = std::variant<WorldMigrationFieldExpectation, WorldMigrationPreservedState,
    WorldMigrationDeclarationExpectation, WorldMigrationLimitsExpectation,
    WorldMigrationDeclarationPreservedState, WorldMigrationActiveExpectation>;

struct WorldMigrationQuery {
    ~WorldMigrationQuery() = default;
    WorldMigrationReference reference;
    WorldMigrationQuerySubject subject;
    [[nodiscard]] bool operator==(const WorldMigrationQuery&) const = default;
};

struct WorldMigrationPlanDocument {
    ~WorldMigrationPlanDocument() = default;
    u32 schema_version = kWorldMigrationPlanSchemaVersion;
    WorldMigrationNamedKey key;
    u64 version = 0;
    WorldMigrationStrategy strategy = WorldMigrationStrategy::REL_VERSION_CHANGE;
    WorldMigrationNamedKey source_key;
    WorldMigrationBoundaryContext source_context;
    WorldMigrationByteBindings source_bytes;
    WorldMigrationNamedKey target_key;
    WorldMigrationBoundaryContext target_context;
    WorldMigrationReference converter;
    std::vector<WorldMigrationEntityMapping> entities = std::vector<WorldMigrationEntityMapping>(0);
    std::vector<WorldMigrationFieldMapping> fields = std::vector<WorldMigrationFieldMapping>(0);
    std::vector<WorldMigrationLoss> losses = std::vector<WorldMigrationLoss>(0);
    std::vector<WorldMigrationRuleSelector> old_rules = std::vector<WorldMigrationRuleSelector>(0);
    std::vector<WorldMigrationPendingAction> pending = std::vector<WorldMigrationPendingAction>(0);
    std::vector<WorldMigrationManualItem> manual_items = std::vector<WorldMigrationManualItem>(0);
    WorldMigrationReference recovery;
    std::vector<WorldMigrationQuery> queries = std::vector<WorldMigrationQuery>(0);
    std::optional<WorldMigrationDeclarationEvolution> declaration_evolution = std::nullopt;
    std::optional<WorldMigrationProfileEvolution> profile_evolution = std::nullopt;
    [[nodiscard]] bool operator==(const WorldMigrationPlanDocument&) const = default;
};

class WorldMigrationPlanCodec;
class WorldMigrationLinkCodec;
class WorldMigrationLinkBuilder;

// 可解析计划与实际运行时采用权分别保存；输出仅由完整候选无分配替换。
class WorldMigrationPlan {
public:
    WorldMigrationPlan() noexcept = default;
    ~WorldMigrationPlan() = default;
    WorldMigrationPlan(const WorldMigrationPlan&) = delete;
    WorldMigrationPlan& operator=(const WorldMigrationPlan&) = delete;
    [[nodiscard]] bool HasValue() const noexcept { return document_ != nullptr; }
    [[nodiscard]] const WorldMigrationPlanDocument* Describe() const noexcept { return document_.get(); }
    void Swap(WorldMigrationPlan& other) noexcept { document_.swap(other.document_); }
private:
    std::unique_ptr<WorldMigrationPlanDocument> document_;
    friend class WorldMigrationPlanCodec;
};

struct WorldMigrationLinkDocument {
    ~WorldMigrationLinkDocument() = default;
    WorldMigrationSourceBinding source;
    WorldMigrationTargetBinding target;
    u64 plan_bytes = 0;
    SHA256::Digest plan_sha256;
    WorldMigrationPlanDocument plan;
    [[nodiscard]] bool operator==(const WorldMigrationLinkDocument&) const = default;
};

class WorldMigrationLink {
    struct Payload {
        WorldMigrationLinkDocument document;
        std::vector<u8> plan_bytes = std::vector<u8>(0);
    };
public:
    WorldMigrationLink() noexcept = default;
    ~WorldMigrationLink() = default;
    WorldMigrationLink(const WorldMigrationLink&) = delete;
    WorldMigrationLink& operator=(const WorldMigrationLink&) = delete;
    [[nodiscard]] bool HasValue() const noexcept { return payload_ != nullptr; }
    [[nodiscard]] const WorldMigrationLinkDocument* Describe() const noexcept {
        return payload_ ? &payload_->document : nullptr;
    }
    [[nodiscard]] std::span<const u8> PlanBytes() const noexcept {
        return payload_ ? std::span<const u8>(payload_->plan_bytes) : std::span<const u8>{};
    }
    void Swap(WorldMigrationLink& other) noexcept { payload_.swap(other.payload_); }
private:
    std::unique_ptr<Payload> payload_;
    friend class WorldMigrationLinkCodec;
    friend class WorldMigrationLinkBuilder;
};

namespace migration_detail {

using Code = ErrorCode;
inline constexpr Code kInvalid = Code::ERR_WORLD_MIGRATION_INVALID;
inline constexpr Code kVersion = Code::ERR_WORLD_MIGRATION_VERSION;
inline constexpr Code kCapacity = Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
inline constexpr Code kBinding = Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH;

inline Code Fail(Code code, const char* reason, std::string* error) {
    if (error != nullptr) *error = reason;
    return code;
}
inline bool OptionsValid(const WorldMigrationCodecOptions& o) noexcept {
    return o.max_payload_bytes != 0 && o.max_description_bytes != 0 && o.max_total_entries != 0 &&
        o.max_payload_bytes <= kWorldMigrationSourceMaxBytes - kWorldMigrationLinkHeaderBytes &&
        o.max_payload_bytes <= std::numeric_limits<std::size_t>::max() - kWorldMigrationLinkHeaderBytes;
}
inline WorldMigrationBoundaryContext Context(const WorldCheckpoint& c) noexcept {
    return {c.schema_version, c.profile, c.address, c.time_domain, c.definition_version,
        c.time_domain_version, c.revision, c.time};
}
inline WorldMigrationBoundaryContext Context(const WorldMigrationSourceDescriptor& c) noexcept {
    return {c.schema_version, c.profile, c.address, c.time_domain, c.definition_version,
        c.time_domain_version, c.revision, c.time};
}
inline WorldMigrationByteBindings Bytes(const WorldMigrationSourceDescriptor& d) noexcept {
    return {d.checkpoint_bytes, d.complete_prefix_bytes, d.actual_bytes,
        d.checkpoint_sha256, d.complete_prefix_sha256, d.actual_sha256};
}
inline bool ValidContext(const WorldMigrationBoundaryContext& c) noexcept {
    return c.address.IsValid() && c.time_domain != 0 && c.definition_version != 0 &&
        c.time_domain_version != 0 &&
        ((c.schema_version == kWorldCheckpointSchemaVersion && c.profile == WorldRuntimeProfile::SCALAR) ||
         (c.schema_version == kRelationsWorldCheckpointSchemaVersion && c.profile == WorldRuntimeProfile::RELATIONS));
}
inline bool ByteLess(std::string_view a, std::string_view b) noexcept {
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
        [](char x, char y) { return static_cast<unsigned char>(x) < static_cast<unsigned char>(y); });
}
inline bool KeyLess(const WorldMigrationNamedKey& a, const WorldMigrationNamedKey& b) noexcept {
    if (a.naming_version != b.naming_version) return a.naming_version < b.naming_version;
    if (a.scope != b.scope) return ByteLess(a.scope, b.scope);
    return ByteLess(a.name, b.name);
}
inline bool RuleLess(const WorldMigrationRuleSelector& a, const WorldMigrationRuleSelector& b) noexcept {
    if (a.rule_id != b.rule_id) return a.rule_id < b.rule_id;
    if (a.source.id != b.source.id) return ByteLess(a.source.id, b.source.id);
    return std::tie(a.source.version, a.source.content_fingerprint) <
        std::tie(b.source.version, b.source.content_fingerprint);
}
inline bool FieldLess(const WorldMigrationFieldMapping& a, const WorldMigrationFieldMapping& b) noexcept {
    if (a.source.has_value() != b.source.has_value()) return a.source.has_value();
    return a.source ? *a.source < *b.source : *a.target < *b.target;
}
inline bool NamePart(std::string_view s) noexcept {
    const auto alnum = [](unsigned char c) { return (c >= 'a' && c <= 'z') ||
        (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
    if (s.empty() || s.size() > 128 || !alnum(static_cast<unsigned char>(s.front()))) return false;
    for (const unsigned char c : s)
        if (!alnum(c) && c != '_' && c != '-' && c != '.') return false;
    return true;
}
inline bool ValidKey(const WorldMigrationNamedKey& k) noexcept {
    return k.naming_version == 1 && NamePart(k.scope) && NamePart(k.name);
}
// 新说明只接受完整UTF-8标量；既有TEXT和RuleSource不经过此检查。
inline bool Description(std::string_view s) noexcept {
    for (std::size_t i = 0; i < s.size();) {
        const auto b = static_cast<unsigned char>(s[i++]);
        if (b == 0) return false;
        if (b < 0x80) continue;
        unsigned n = 0;
        u32 value = 0, minimum = 0;
        if (b >= 0xc2 && b <= 0xdf) { n = 1; value = b & 31u; minimum = 0x80; }
        else if (b >= 0xe0 && b <= 0xef) { n = 2; value = b & 15u; minimum = 0x800; }
        else if (b >= 0xf0 && b <= 0xf4) { n = 3; value = b & 7u; minimum = 0x10000; }
        else return false;
        if (n > s.size() - i) return false;
        for (unsigned j = 0; j < n; ++j) {
            const auto next = static_cast<unsigned char>(s[i++]);
            if ((next & 0xc0u) != 0x80u) return false;
            value = (value << 6) | (next & 63u);
        }
        if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return false;
    }
    return true;
}
inline bool ValidValue(const PropertyValue& v) noexcept {
    return v.IsPresent() && (v.Kind() != PropertyValueKind::REAL || std::isfinite(std::get<f64>(v.StorageValue())));
}
template<class T, class Less>
bool Ordered(const std::vector<T>& v, Less less) {
    for (std::size_t i = 1; i < v.size(); ++i) if (!less(v[i - 1], v[i])) return false;
    return true;
}
inline u64 FNV(std::span<const u8> bytes) noexcept {
    u64 result = 14695981039346656037ull;
    for (u8 b : bytes) { result ^= b; result *= 1099511628211ull; }
    return result;
}

class Writer {
public:
    static constexpr bool kRead = false;
    explicit Writer(const WorldMigrationCodecOptions& o, std::vector<u8>* output = nullptr)
        : options_(o), output_(output) {}
    template<class T> bool Atom(const T& value) {
        static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>);
        using U = std::make_unsigned_t<T>;
        const U bits = static_cast<U>(value);
        if (!Room(sizeof(T))) return false;
        if (output_) for (unsigned i = 0; i < sizeof(T); ++i)
            output_->push_back(static_cast<u8>(bits >> (i * 8)));
        return true;
    }
    bool Raw(std::span<const u8> bytes) {
        if (!Room(bytes.size())) return false;
        if (output_) output_->insert(output_->end(), bytes.begin(), bytes.end());
        return true;
    }
    bool String(const std::string& s, u64 limit, Code overflow = kCapacity) {
        if (s.size() > limit) return Reject(overflow);
        return Atom(static_cast<u64>(s.size())) && Raw({reinterpret_cast<const u8*>(s.data()), s.size()});
    }
    bool Constant(u8 value, Code = kInvalid) { return Atom(value); }
    bool UseEntries(u64 count) noexcept {
        if (count > options_.max_total_entries - entries_) return Reject(kCapacity);
        entries_ += count;
        return true;
    }
    bool Count(u64 count, u64) { return UseEntries(count) && Atom(count); }
    bool Reject(Code code) noexcept { if (code_ == Code::SUCCESS) code_ = code; return false; }
    [[nodiscard]] Code Error() const noexcept { return code_; }
    [[nodiscard]] u64 Size() const noexcept { return size_; }
    [[nodiscard]] u64 EntriesUsed() const noexcept { return entries_; }
    [[nodiscard]] const WorldMigrationCodecOptions& Options() const noexcept { return options_; }
private:
    bool Room(u64 n) noexcept {
        if (n > options_.max_payload_bytes - size_) return Reject(kCapacity);
        size_ += n;
        return true;
    }
    const WorldMigrationCodecOptions& options_;
    std::vector<u8>* output_;
    u64 size_ = 0, entries_ = 0;
    Code code_ = Code::SUCCESS;
};

class Reader {
public:
    static constexpr bool kRead = true;
    Reader(std::span<const u8> bytes, const WorldMigrationCodecOptions& options)
        : bytes_(bytes), options_(options) {}
    template<class T> bool Atom(T& output) {
        static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>);
        if (sizeof(T) > Remaining()) return Reject(kInvalid);
        using U = std::make_unsigned_t<T>;
        U bits = 0;
        for (unsigned i = 0; i < sizeof(T); ++i)
            bits |= static_cast<U>(static_cast<U>(bytes_[offset_++]) << (i * 8));
        if constexpr (std::is_signed_v<T>) output = std::bit_cast<T>(bits);
        else output = bits;
        return true;
    }
    bool Raw(std::span<u8> out) {
        if (out.size() > Remaining()) return Reject(kInvalid);
        std::copy_n(bytes_.data() + offset_, out.size(), out.data());
        offset_ += out.size();
        return true;
    }
    bool Slice(u64 count, std::span<const u8>* out) {
        if (count > Remaining()) return Reject(kInvalid);
        *out = bytes_.subspan(offset_, static_cast<std::size_t>(count));
        offset_ += static_cast<std::size_t>(count);
        return true;
    }
    bool String(std::string& s, u64 limit, Code overflow = kCapacity) {
        u64 count = 0;
        if (!Atom(count)) return false;
        if (count > limit) return Reject(overflow);
        if (count > Remaining()) return Reject(kInvalid);
        if (count > s.max_size()) return Reject(kCapacity);
        s.assign(reinterpret_cast<const char*>(bytes_.data() + offset_), static_cast<std::size_t>(count));
        offset_ += static_cast<std::size_t>(count);
        return true;
    }
    bool Constant(u8 expected, Code code = kInvalid) {
        u8 value = 0;
        return Atom(value) && (value == expected || Reject(code));
    }
    bool UseEntries(u64 count) noexcept {
        if (count > options_.max_total_entries - entries_) return Reject(kCapacity);
        entries_ += count;
        return true;
    }
    bool Count(u64& count, u64 minimum) {
        if (!Atom(count)) return false;
        if (count > options_.max_total_entries - entries_) return Reject(kCapacity);
        if (count > Remaining() / minimum) return Reject(kInvalid);
        return UseEntries(count);
    }
    bool Reject(Code code) noexcept { if (code_ == Code::SUCCESS) code_ = code; return false; }
    [[nodiscard]] Code Error() const noexcept { return code_; }
    [[nodiscard]] std::size_t Remaining() const noexcept { return bytes_.size() - offset_; }
    [[nodiscard]] const WorldMigrationCodecOptions& Options() const noexcept { return options_; }
private:
    std::span<const u8> bytes_;
    const WorldMigrationCodecOptions& options_;
    std::size_t offset_ = 0;
    u64 entries_ = 0;
    Code code_ = Code::SUCCESS;
};

template<class A, class T> bool Enum(A& a, T& value) {
    u8 raw = static_cast<u8>(value);
    if (!a.Atom(raw)) return false;
    if constexpr (A::kRead) value = static_cast<T>(raw);
    return true;
}
template<class A, class T> bool Digest(A& a, T& v) { return a.Raw(std::span(v.bytes)); }
template<class A, class T> bool Address(A& a, T& v) { return a.Atom(v.world_id) && a.Atom(v.branch_id); }
template<class A, class T> bool Identity(A& a, T& v) { return Address(a, v.address) && a.Atom(v.value); }
template<class A, class T> bool Key(A& a, T& v) {
    if (!a.Atom(v.naming_version)) return false;
    if (v.naming_version != 1) return a.Reject(kVersion);
    return a.String(v.scope, 128, kInvalid) && a.String(v.name, 128, kInvalid);
}
template<class A, class T> bool Reference(A& a, T& v) {
    return Key(a, v.key) && a.Atom(v.version) && Digest(a, v.spec_sha256);
}
template<class A, class T> bool Boundary(A& a, T& v) {
    return a.Atom(v.schema_version) && Enum(a, v.profile) && Address(a, v.address) &&
        a.Atom(v.time_domain) && a.Atom(v.definition_version) && a.Atom(v.time_domain_version) &&
        a.Atom(v.revision) && a.Atom(v.time);
}
template<class A, class T> bool ByteBindings(A& a, T& v) {
    return a.Atom(v.checkpoint_bytes) && Digest(a, v.checkpoint_sha256) &&
        a.Atom(v.complete_prefix_bytes) && Digest(a, v.complete_prefix_sha256) &&
        a.Atom(v.actual_bytes) && Digest(a, v.actual_sha256);
}
template<class A, class T> bool Frame(A& a, T& v) {
    return a.Atom(v.boundary.begin) && a.Atom(v.boundary.end) && a.Atom(v.boundary.schema_version) &&
        a.Atom(v.boundary.revision) && a.Atom(v.frame_bytes) && Digest(a, v.frame_sha256) &&
        a.Atom(v.checkpoint_bytes) && Digest(a, v.checkpoint_sha256);
}
template<class A, class T> bool Selector(A& a, T& v) { return Identity(a, v.entity) && a.Atom(v.field_id); }
template<class A, class T> bool RuleSource(A& a, T& v) {
    return a.String(v.id, kRelationMaxTextBytes) && a.Atom(v.version) && a.Atom(v.content_fingerprint);
}
template<class A, class T> bool Rule(A& a, T& v) { return a.Atom(v.rule_id) && RuleSource(a, v.source); }
template<class A, class T> bool Value(A& a, T& v) {
    auto kind = v.Kind();
    if (!Enum(a, kind)) return false;
    if constexpr (A::kRead) {
        switch (kind) {
            case PropertyValueKind::BOOLEAN: {
                u8 b = 0;
                if (!a.Atom(b) || b > 1) return a.Reject(kInvalid);
                v = PropertyValue(b != 0); return true;
            }
            case PropertyValueKind::SIGNED_INTEGER: {
                i64 n = 0; if (!a.Atom(n)) return false; v = PropertyValue(n); return true;
            }
            case PropertyValueKind::UNSIGNED_INTEGER: {
                u64 n = 0; if (!a.Atom(n)) return false; v = PropertyValue(n); return true;
            }
            case PropertyValueKind::REAL: {
                u64 n = 0; if (!a.Atom(n)) return false;
                v = PropertyValue(std::bit_cast<f64>(n)); return ValidValue(v) || a.Reject(kInvalid);
            }
            case PropertyValueKind::TEXT: {
                std::string s(0, '\0'); if (!a.String(s, a.Options().max_payload_bytes)) return false;
                v = PropertyValue(s); return true;
            }
            default: return a.Reject(kInvalid);
        }
    } else {
        switch (kind) {
            case PropertyValueKind::BOOLEAN: return a.Atom(static_cast<u8>(std::get<bool>(v.StorageValue())));
            case PropertyValueKind::SIGNED_INTEGER: return a.Atom(std::get<i64>(v.StorageValue()));
            case PropertyValueKind::UNSIGNED_INTEGER: return a.Atom(std::get<u64>(v.StorageValue()));
            case PropertyValueKind::REAL: return ValidValue(v) ?
                a.Atom(std::bit_cast<u64>(std::get<f64>(v.StorageValue()))) : a.Reject(kInvalid);
            case PropertyValueKind::TEXT: return a.String(std::get<std::string>(v.StorageValue()), a.Options().max_payload_bytes);
            default: return a.Reject(kInvalid);
        }
    }
}
template<class A, class T, class F> bool Optional(A& a, T& v, F io) {
    u8 present = v.has_value() ? 1 : 0;
    if (!a.Atom(present) || present > 1) return a.Reject(kInvalid);
    if constexpr (A::kRead) { if (present) v.emplace(); else v.reset(); }
    return !present || io(a, *v);
}
template<class A, class T, class F> bool Array(A& a, T& v, u64 minimum, F io,
    u64 maximum = std::numeric_limits<u64>::max()) {
    u64 count = v.size();
    if (!a.Count(count, minimum)) return false;
    if (count > maximum) return a.Reject(kCapacity);
    if constexpr (A::kRead) {
        if (count > v.max_size()) return a.Reject(kCapacity);
        v.reserve(static_cast<std::size_t>(count));
        for (u64 i = 0; i < count; ++i) { v.emplace_back(); if (!io(a, v.back())) return false; }
    } else for (const auto& item : v) if (!io(a, item)) return false;
    return true;
}
template<class A, class T> bool Field(A& a, T& v) {
    return Enum(a, v.operation) &&
        Optional(a, v.source, [](auto& ar, auto& x) { return Selector(ar, x); }) &&
        Optional(a, v.target, [](auto& ar, auto& x) { return Selector(ar, x); }) &&
        Optional(a, v.source_value, [](auto& ar, auto& x) { return Value(ar, x); }) &&
        Optional(a, v.target_value, [](auto& ar, auto& x) { return Value(ar, x); }) &&
        a.String(v.meaning_before, a.Options().max_description_bytes) &&
        a.String(v.meaning_after, a.Options().max_description_bytes) &&
        a.String(v.unit_before, a.Options().max_description_bytes) &&
        a.String(v.unit_after, a.Options().max_description_bytes) &&
        Optional(a, v.converter, [](auto& ar, auto& x) { return Reference(ar, x); }) &&
        Enum(a, v.conversion_policy) &&
        Optional(a, v.inverse_converter, [](auto& ar, auto& x) { return Reference(ar, x); });
}
template<class A, class T> bool Manual(A& a, T& v) {
    if (!Key(a, v.key) || v.subject.valueless_by_exception()) return a.Reject(kInvalid);
    u8 kind = static_cast<u8>(v.subject.index() + 1);
    if (!a.Atom(kind) || kind < 1 || kind > 4) return a.Reject(kInvalid);
    if constexpr (A::kRead) {
        switch (kind) {
            case 1: v.subject.template emplace<0>(); break;
            case 2: v.subject.template emplace<1>(); break;
            case 3: v.subject.template emplace<2>(); break;
            case 4: v.subject.template emplace<3>(); break;
        }
    }
    bool ok = false;
    switch (kind) {
        case 1: ok = Identity(a, std::get<0>(v.subject)); break;
        case 2: ok = Selector(a, std::get<1>(v.subject)); break;
        case 3: ok = Identity(a, std::get<2>(v.subject)); break;
        case 4: ok = Rule(a, std::get<3>(v.subject)); break;
    }
    return ok && Enum(a, v.reason_kind) && a.String(v.reason, a.Options().max_description_bytes) &&
        Key(a, v.responsible_role) && Optional(a, v.decision, [](auto& ar, auto& x) { return Reference(ar, x); });
}
template<class A, class T> bool Boolean(A& a, T& value) {
    u8 raw = value ? 1 : 0;
    if (!a.Atom(raw)) return false;
    if (raw > 1) return a.Reject(kInvalid);
    if constexpr (A::kRead) value = raw != 0;
    return true;
}

template<class A, class T, class KeyOf, class F>
bool OrderedMap(A& a, T& values, u64 minimum, u64 maximum, KeyOf key_of, F io) {
    using Map = std::remove_cvref_t<T>;
    u64 count = values.size();
    if (!a.Count(count, minimum)) return false;
    if (count > maximum || count > values.max_size()) return a.Reject(kCapacity);
    if constexpr (A::kRead) {
        values.clear();
        std::optional<typename Map::key_type> previous;
        for (u64 i = 0; i < count; ++i) {
            typename Map::mapped_type value;
            if (!io(a, value)) return false;
            const auto key = key_of(value);
            // 先校验原文顺序，避免map自动排序掩盖乱序或重复。
            if (previous && !(*previous < key)) return a.Reject(kInvalid);
            previous = key;
            values.emplace(key, value);
        }
    } else {
        for (const auto& [key, value] : values)
            if (key != key_of(value) || !io(a, value)) return a.Reject(kInvalid);
    }
    return true;
}

inline bool RelationLimitsValid(const RelationLimits& limits) noexcept {
    if (limits.schema_version != 1 || limits.source.id.empty() ||
        limits.source.id.size() > kRelationMaxTextBytes || limits.source.version == 0 ||
        limits.source.content_fingerprint == 0) return false;
    for (const u32 n : {limits.max_type_declarations, limits.max_roles_per_type, limits.max_facts,
        limits.max_endpoints_per_fact, limits.max_attributes_per_fact, limits.max_effects_per_settlement})
        if (n == 0 || n > kRelationMaxCollectionItems) return false;
    return true;
}

template<class A, class T> bool RelationLimitsPayload(A& a, T& value) {
    if (!a.Atom(value.schema_version)) return false;
    if (value.schema_version != 1) return a.Reject(kVersion);
    return RuleSource(a, value.source) && a.Atom(value.max_type_declarations) &&
        a.Atom(value.max_roles_per_type) && a.Atom(value.max_facts) &&
        a.Atom(value.max_endpoints_per_fact) && a.Atom(value.max_attributes_per_fact) &&
        a.Atom(value.max_effects_per_settlement) && (RelationLimitsValid(value) || a.Reject(kInvalid));
}

template<class A, class T> bool RelationDefinitionPayload(A& a, T& value, const RelationLimits& limits) {
    if (!a.Atom(value.key.type_id) || !a.Atom(value.key.version) ||
        !a.String(value.meaning, kRelationMaxTextBytes) || !RuleSource(a, value.source) ||
        !Boolean(a, value.allow_entity_across_roles)) return false;
    u64 roles = value.roles.size();
    if (!a.Count(roles, 26)) return false;
    if (roles == 0) return a.Reject(kInvalid);
    if (roles > limits.max_roles_per_type || roles > value.roles.max_size()) return a.Reject(kCapacity);
    if constexpr (A::kRead) value.roles.resize(static_cast<std::size_t>(roles));
    for (auto& role : value.roles)
        if (!a.Atom(role.role_id) || !a.String(role.meaning, kRelationMaxTextBytes) ||
            !a.Atom(role.min_count) || !a.Atom(role.max_count) || !Boolean(a, role.unique)) return false;
    return OrderedMap(a, value.attributes, 23, limits.max_attributes_per_fact,
        [](const auto& x) { return x.attribute_id; }, [](auto& ar, auto& x) {
            return ar.Atom(x.attribute_id) && Enum(ar, x.kind) && Boolean(ar, x.required) &&
                ar.String(x.meaning, kRelationMaxTextBytes) &&
                ar.String(x.unit, kRelationMaxTextBytes);
        });
}

template<class A, class T> bool RelationOptionsPayload(A& a, T& value) {
    if (!RelationLimitsPayload(a, value.limits)) return false;
    return OrderedMap(a, value.types, 93, value.limits.max_type_declarations,
        [](const auto& x) { return x.key; }, [&value](auto& ar, auto& x) {
            return RelationDefinitionPayload(ar, x, value.limits);
        });
}

template<class A, class T> bool PublicationOriginPayload(A& a, T& value) {
    return Address(a, value.address) && a.Atom(value.event_id) && a.Atom(value.revision) &&
        a.Atom(value.time) && Enum(a, value.kind) && a.Atom(value.entity.value) &&
        a.Atom(value.action_id) && a.Atom(value.rule_id) && a.Atom(value.time_domain) &&
        a.Atom(value.definition_version) && a.Atom(value.time_domain_version);
}

template<class A, class T> bool FullReceiptPayload(A& a, T& value, u32 max_effects) {
    // 内联回执计一条，不向线性格式插入数组count。
    if (!a.UseEntries(1)) return false;
    u32 code = static_cast<u32>(value.error_code);
    if (!a.Atom(code)) return false;
    if constexpr (A::kRead) value.error_code = static_cast<Code>(code);
    return a.Atom(value.action_id) && a.Atom(value.revision) && a.Atom(value.time) &&
        Enum(a, value.state) && Boolean(a, value.effects_applied) &&
        a.String(value.reason, a.Options().max_payload_bytes) &&
        a.Atom(value.reaction_rounds) && a.Atom(value.derived_event_count) &&
        RuleSource(a, value.rule_source) && a.Atom(value.relation_effect_count) &&
        Array(a, value.relation_changes, 9, [](auto& ar, auto& x) {
            return Enum(ar, x.kind) && ar.Atom(x.identity.value);
        }, max_effects) &&
        Array(a, value.relation_contributions, 17, [](auto& ar, auto& x) {
            return Enum(ar, x.role) && ar.Atom(x.evaluator_index) && ar.Atom(x.round) &&
                ar.Atom(x.effect_begin) && ar.Atom(x.effect_count);
        }, max_effects) && PublicationOriginPayload(a, value.origin);
}

template<class A, class T> bool ActiveProbePayload(A& a, T& value, u32 max_effects) {
    if (!a.Atom(value.probe_schema)) return false;
    if (value.probe_schema != 1) return a.Reject(kVersion);
    if (!Enum(a, value.scenario) || !Identity(a, value.action) || !a.Atom(value.rule_id) ||
        !RuleSource(a, value.rule_source) || !a.Atom(value.base_checkpoint_bytes) ||
        !Digest(a, value.base_checkpoint_sha256)) return false;
    u64 count = value.steps.size();
    if (!a.Count(count, 275)) return false;
    if (count < 1 || count > 2) return a.Reject(kInvalid);
    if constexpr (A::kRead) value.steps.resize(static_cast<std::size_t>(count));
    for (auto& step : value.steps)
        if (!Enum(a, step.requested_state) ||
            !Optional(a, step.requested_time, [](auto& ar, auto& x) { return ar.Atom(x); }) ||
            !FullReceiptPayload(a, step.receipt, max_effects) || !Boundary(a, step.after_context) ||
            !a.Atom(step.after_checkpoint_bytes) || !Digest(a, step.after_checkpoint_sha256)) return false;
    return true;
}

inline u8 QueryKind(const WorldMigrationQuerySubject& subject) noexcept {
    if (subject.valueless_by_exception()) return 0;
    if (std::holds_alternative<WorldMigrationFieldExpectation>(subject)) return 1;
    if (std::holds_alternative<WorldMigrationPreservedState>(subject)) return 2;
    if (std::holds_alternative<WorldMigrationDeclarationExpectation>(subject)) return 3;
    if (std::holds_alternative<WorldMigrationLimitsExpectation>(subject)) return 4;
    if (std::holds_alternative<WorldMigrationDeclarationPreservedState>(subject)) return 5;
    if (std::holds_alternative<WorldMigrationActiveExpectation>(subject)) return 6;
    return 0;
}
template<class A, class T> bool Query(A& a, T& v,
    const RelationOptions* source_options, const RelationOptions* target_options, bool allow_active_probe) {
    if (v.subject.valueless_by_exception()) return a.Reject(kInvalid);
    u8 kind = QueryKind(v.subject);
    const bool has_relations = source_options != nullptr || target_options != nullptr;
    const bool allow_extended = has_relations || allow_active_probe;
    if (!a.Atom(kind) || kind < 1 || kind > (allow_extended ? 6 : 2)) return a.Reject(kInvalid);
    if (!allow_active_probe && kind == 6) return a.Reject(kInvalid);
    if (!has_relations && (kind == 3 || kind == 4 || kind == 5)) return a.Reject(kInvalid);
    if (!Reference(a, v.reference)) return false;
    if constexpr (A::kRead) {
        switch (kind) {
            case 1: v.subject.template emplace<WorldMigrationFieldExpectation>(); break;
            case 2: v.subject.template emplace<WorldMigrationPreservedState>(); break;
            case 3: v.subject.template emplace<WorldMigrationDeclarationExpectation>(); break;
            case 4: v.subject.template emplace<WorldMigrationLimitsExpectation>(); break;
            case 5: v.subject.template emplace<WorldMigrationDeclarationPreservedState>(); break;
            case 6: v.subject.template emplace<WorldMigrationActiveExpectation>(); break;
        }
    }
    if (kind == 2 || kind == 5)
        return a.Constant(3) && a.Constant(kind) && a.Constant(1) && a.Constant(1);
    if (kind == 6)
        return a.Constant(2) && a.Constant(6) && a.Constant(1) &&
            ActiveProbePayload(a, std::get<WorldMigrationActiveExpectation>(v.subject).expected,
                target_options ? target_options->limits.max_effects_per_settlement : 0u);
    if (kind == 4) {
        auto& e = std::get<WorldMigrationLimitsExpectation>(v.subject);
        if (!Enum(a, e.boundary) || !a.Constant(4) || !a.Constant(1)) return false;
        if ((e.boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE && !source_options) ||
            (e.boundary == WorldMigrationQueryBoundary::TARGET_FIRST && !target_options))
            return a.Reject(kInvalid);
        return RelationLimitsPayload(a, e.expected);
    }
    if (kind == 3) {
        auto& e = std::get<WorldMigrationDeclarationExpectation>(v.subject);
        if (!Enum(a, e.boundary) || !a.Constant(3) || !a.Atom(e.type.type_id) || !a.Atom(e.type.version))
            return false;
        u8 state = e.expected ? 1 : 2;
        if (!a.Atom(state) || (state != 1 && state != 2)) return a.Reject(kInvalid);
        if constexpr (A::kRead) { if (state == 1) e.expected.emplace(); else e.expected.reset(); }
        if (state == 2) return true;
        if (e.boundary != WorldMigrationQueryBoundary::SOURCE_CAPTURE &&
            e.boundary != WorldMigrationQueryBoundary::TARGET_FIRST) return a.Reject(kInvalid);
        const auto* options = e.boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ?
            source_options : target_options;
        if (!options) return a.Reject(kInvalid);
        return a.UseEntries(1) && RelationDefinitionPayload(a, *e.expected, options->limits);
    }
    auto& field = std::get<WorldMigrationFieldExpectation>(v.subject);
    if (!Enum(a, field.boundary) || !a.Constant(1) || !Selector(a, field.field)) return false;
    u8 state = field.expected ? 1 : 2;
    if (!a.Atom(state) || (state != 1 && state != 2)) return a.Reject(kInvalid);
    if constexpr (A::kRead) { if (state == 1) field.expected.emplace(); else field.expected.reset(); }
    return state == 2 || Value(a, *field.expected);
}
template<class A, class T> bool Query(A& a, T& v,
    const WorldMigrationDeclarationEvolution* evolution = nullptr) {
    return Query(a, v, evolution ? &evolution->source_options : nullptr,
        evolution ? &evolution->target_options : nullptr, evolution != nullptr);
}
inline bool IsExtendedStrategy(WorldMigrationStrategy strategy) noexcept {
    return strategy == WorldMigrationStrategy::SCALAR_VERSION_CHANGE ||
        strategy == WorldMigrationStrategy::CROSS_PROFILE_SCALAR_TO_RELATIONS ||
        strategy == WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR;
}

template<class A, class T> bool Plan(A& a, T& v) {
    if (!a.Atom(v.schema_version)) return false;
    const bool declaration = v.schema_version == kWorldMigrationDeclarationPlanSchemaVersion;
    const bool extended = v.schema_version == kWorldMigrationExtendedPlanSchemaVersion;
    if (v.schema_version != kWorldMigrationPlanSchemaVersion && !declaration && !extended) return a.Reject(kVersion);
    if (!Key(a, v.key) || !a.Atom(v.version) || !Enum(a, v.strategy)) return false;
    if (extended ? !IsExtendedStrategy(v.strategy) :
        v.strategy != (declaration ? WorldMigrationStrategy::REL_DECLARATION_EVOLUTION :
            WorldMigrationStrategy::REL_VERSION_CHANGE)) return a.Reject(kVersion);
    if constexpr (A::kRead) {
        if (declaration) v.declaration_evolution.emplace(); else v.declaration_evolution.reset();
        if (extended) v.profile_evolution.emplace(); else v.profile_evolution.reset();
    }
    if (v.declaration_evolution.has_value() != declaration || v.profile_evolution.has_value() != extended)
        return a.Reject(kInvalid);
    if (!Key(a, v.source_key) || !Boundary(a, v.source_context) || !ByteBindings(a, v.source_bytes) ||
        !Key(a, v.target_key) || !Boundary(a, v.target_context) ||
        !a.Constant(extended ? 3 : (declaration ? 2 : 1), kVersion) || !a.Constant(1, kVersion)) return false;
    if (declaration) {
        auto& e = *v.declaration_evolution;
        u32 dispatch_schema = e.source_dispatch.schema_version;
        if (!a.Atom(dispatch_schema)) return false;
        if (dispatch_schema != 1) return a.Reject(kVersion);
        if constexpr (A::kRead) {
            e.source_dispatch.schema_version = dispatch_schema;
            e.target_dispatch.schema_version = dispatch_schema;
        } else if (e.target_dispatch.schema_version != dispatch_schema) return a.Reject(kVersion);
        if (!Enum(a, e.source_dispatch.value) || !Enum(a, e.target_dispatch.value) ||
            !RelationOptionsPayload(a, e.source_options) || !RelationOptionsPayload(a, e.target_options)) return false;
    } else if (extended) {
        auto& e = *v.profile_evolution;
        u32 dispatch_schema = e.source_dispatch.schema_version;
        if (!a.Atom(dispatch_schema)) return false;
        if (dispatch_schema != 1) return a.Reject(kVersion);
        if constexpr (A::kRead) {
            e.source_dispatch.schema_version = dispatch_schema;
            e.target_dispatch.schema_version = dispatch_schema;
        } else if (e.target_dispatch.schema_version != dispatch_schema) return a.Reject(kVersion);
        if (!Enum(a, e.source_dispatch.value) || !Enum(a, e.target_dispatch.value) ||
            !Optional(a, e.source_options, [](auto& ar, auto& x) { return RelationOptionsPayload(ar, x); }) ||
            !Optional(a, e.target_options, [](auto& ar, auto& x) { return RelationOptionsPayload(ar, x); }))
            return false;
    }
    if (!Reference(a, v.converter) ||
        !Array(a, v.entities, 49, [](auto& ar, auto& x) { return Identity(ar, x.source) && Identity(ar, x.target) && ar.Constant(1, kVersion); }) ||
        !Array(a, v.fields, 70, [](auto& ar, auto& x) { return Field(ar, x); }) ||
        !Array(a, v.losses, 48, [](auto& ar, auto& x) { return Enum(ar, x.kind) && Selector(ar, x.source) && Value(ar, x.source_value) &&
            ar.String(x.meaning, ar.Options().max_description_bytes) && ar.String(x.reason, ar.Options().max_description_bytes) && ar.Constant(1, kVersion); }) ||
        !Array(a, v.old_rules, 34, [](auto& ar, auto& x) { return Rule(ar, x) && ar.Constant(1, kVersion); }) ||
        !Array(a, v.pending, 68, [](auto& ar, auto& x) { return Identity(ar, x.action) && Enum(ar, x.state) &&
            ar.Atom(x.started_revision) && ar.Atom(x.started_time) && RuleSource(ar, x.rule_source) &&
            ar.Constant(1, kVersion) && ar.Constant(1, kVersion); })) return false;
    if (declaration) {
        auto& e = *v.declaration_evolution;
        if (!Array(a, e.target_defaults, 33, [](auto& ar, auto& x) { return Rule(ar, x); }) ||
            !Array(a, e.exact_active_policies, 58, [](auto& ar, auto& x) {
                return Identity(ar, x.action) && ar.Atom(x.rule_id) && RuleSource(ar, x.source) && Enum(ar, x.policy);
            })) return false;
    } else if (extended) {
        auto& e = *v.profile_evolution;
        if (!Array(a, e.target_defaults, 33, [](auto& ar, auto& x) { return Rule(ar, x); }) ||
            !Array(a, e.exact_active_policies, 58, [](auto& ar, auto& x) {
                return Identity(ar, x.action) && ar.Atom(x.rule_id) && RuleSource(ar, x.source) && Enum(ar, x.policy);
            }) ||
            !Array(a, e.declaration_losses, 33, [](auto& ar, auto& x) {
                return Enum(ar, x.kind) && ar.Atom(x.type.type_id) && ar.Atom(x.type.version) &&
                    ar.String(x.meaning, ar.Options().max_description_bytes) &&
                    ar.String(x.reason, ar.Options().max_description_bytes);
            }) ||
            !Array(a, e.relation_losses, 32, [](auto& ar, auto& x) {
                return ar.Atom(x.identity.value) && ar.Atom(x.type.type_id) && ar.Atom(x.type.version) &&
                    ar.String(x.reason, ar.Options().max_description_bytes);
            })) return false;
    }
    const RelationOptions* source_options = declaration ? &v.declaration_evolution->source_options :
        (extended && v.profile_evolution->source_options ? &*v.profile_evolution->source_options : nullptr);
    const RelationOptions* target_options = declaration ? &v.declaration_evolution->target_options :
        (extended && v.profile_evolution->target_options ? &*v.profile_evolution->target_options : nullptr);
    return Array(a, v.manual_items, 79, [](auto& ar, auto& x) { return Manual(ar, x); }) &&
        a.Constant(0, kVersion) && a.Constant(1, kVersion) && Reference(a, v.recovery) &&
        a.Constant(1, kVersion) &&
        Array(a, v.queries, 67, [source_options, target_options, allow = declaration || extended](auto& ar, auto& x) {
            return Query(ar, x, source_options, target_options, allow);
        });
}

inline bool ValidBytes(const WorldMigrationByteBindings& b) noexcept {
    return b.checkpoint_bytes >= kWorldCheckpointHeaderBytes &&
        b.checkpoint_bytes <= kWorldCheckpointMaxPayloadBytes + kWorldCheckpointHeaderBytes &&
        b.complete_prefix_bytes >= b.checkpoint_bytes && b.actual_bytes >= b.complete_prefix_bytes &&
        b.actual_bytes <= kWorldMigrationSourceMaxBytes;
}
inline bool ValidFrame(const WorldMigrationFrameBinding& f) noexcept {
    return f.checkpoint_bytes >= kWorldCheckpointHeaderBytes &&
        f.checkpoint_bytes <= kWorldCheckpointMaxPayloadBytes + kWorldCheckpointHeaderBytes &&
        f.frame_bytes == kWorldCheckpointJournalHeaderBytes + f.checkpoint_bytes &&
        f.boundary.end >= f.boundary.begin && f.boundary.end - f.boundary.begin == f.frame_bytes &&
        (f.boundary.schema_version == kWorldCheckpointSchemaVersion ||
         f.boundary.schema_version == kRelationsWorldCheckpointSchemaVersion);
}
inline bool SourceShape(const WorldMigrationSourceBinding& source) noexcept {
    const auto& d = source.descriptor;
    if (!ValidKey(source.key) || !ValidContext(Context(d)) || !ValidBytes(Bytes(d))) return false;
    if (d.kind == WorldMigrationSourceKind::WLC1_DOCUMENT)
        return !d.journal && !source.frames && d.checkpoint_bytes == d.complete_prefix_bytes &&
            d.checkpoint_bytes == d.actual_bytes && d.checkpoint_sha256 == d.complete_prefix_sha256 &&
            d.checkpoint_sha256 == d.actual_sha256;
    if (d.kind != WorldMigrationSourceKind::WLJ1_SEGMENT || !d.journal || !source.frames) return false;
    const auto& j = *d.journal;
    const auto& first = source.frames->first;
    const auto& last = source.frames->last;
    if (!ValidFrame(first) || !ValidFrame(last) || j.complete_frames == 0 ||
        (j.truncated_tail && j.complete_frames == std::numeric_limits<u64>::max()) ||
        j.frame_attempts != j.complete_frames + (j.truncated_tail ? 1 : 0) ||
        first.boundary != j.first || last.boundary != j.last || first.boundary.begin != 0 ||
        last.boundary.end != d.complete_prefix_bytes || first.boundary.schema_version != d.schema_version ||
        last.boundary.schema_version != d.schema_version || first.boundary.revision > last.boundary.revision ||
        last.boundary.revision != d.revision || last.checkpoint_bytes != d.checkpoint_bytes ||
        last.checkpoint_sha256 != d.checkpoint_sha256) return false;
    if (j.truncated_tail ? d.actual_bytes <= d.complete_prefix_bytes :
        d.actual_bytes != d.complete_prefix_bytes || d.actual_sha256 != d.complete_prefix_sha256) return false;
    if (j.truncated_tail && d.actual_bytes - d.complete_prefix_bytes >=
        kWorldCheckpointMaxPayloadBytes + kWorldCheckpointHeaderBytes + kWorldCheckpointJournalHeaderBytes) return false;
    if (first.boundary.revision == last.boundary.revision &&
        (first.checkpoint_bytes != last.checkpoint_bytes || first.checkpoint_sha256 != last.checkpoint_sha256 ||
         first.frame_sha256 != last.frame_sha256)) return false;
    if (first.boundary.revision == last.boundary.revision &&
        (j.complete_frames > kWorldMigrationSourceMaxBytes / first.frame_bytes ||
         d.complete_prefix_bytes != j.complete_frames * first.frame_bytes)) return false;
    if (j.complete_frames == 1) return first == last && d.complete_prefix_bytes == first.frame_bytes &&
        d.complete_prefix_sha256 == first.frame_sha256;
    if (first.boundary.end > last.boundary.begin || last.frame_bytes > d.complete_prefix_bytes - first.frame_bytes) return false;
    const u64 between = d.complete_prefix_bytes - first.frame_bytes - last.frame_bytes;
    const u64 middle = j.complete_frames - 2;
    if (middle == 0) return between == 0;
    constexpr u64 maximum = kWorldCheckpointMaxPayloadBytes + kWorldCheckpointHeaderBytes + kWorldCheckpointJournalHeaderBytes;
    return middle <= between / (kWorldCheckpointJournalHeaderBytes + kWorldCheckpointHeaderBytes) &&
        (middle > std::numeric_limits<u64>::max() / maximum || between <= middle * maximum);
}
inline bool TargetShape(const WorldMigrationTargetBinding& t) noexcept {
    return ValidKey(t.key) && ValidContext(t.context) && ValidFrame(t.first) && t.first.boundary.begin == 0 &&
        t.first.boundary.schema_version == t.context.schema_version && t.first.boundary.revision == t.context.revision;
}
inline bool VersionsCompatible(const WorldMigrationBoundaryContext& s, const WorldMigrationBoundaryContext& t,
    WorldMigrationStrategy strategy = WorldMigrationStrategy::REL_VERSION_CHANGE) noexcept {
    if (!ValidContext(s) || !ValidContext(t) || s.address != t.address || s.time_domain != t.time_domain ||
        s.revision != t.revision || s.time != t.time || t.definition_version < s.definition_version ||
        t.time_domain_version < s.time_domain_version) return false;
    switch (strategy) {
        case WorldMigrationStrategy::REL_VERSION_CHANGE:
        case WorldMigrationStrategy::REL_DECLARATION_EVOLUTION:
            return s.profile == WorldRuntimeProfile::RELATIONS && t.profile == WorldRuntimeProfile::RELATIONS;
        case WorldMigrationStrategy::SCALAR_VERSION_CHANGE:
            return s.profile == WorldRuntimeProfile::SCALAR && t.profile == WorldRuntimeProfile::SCALAR;
        case WorldMigrationStrategy::CROSS_PROFILE_SCALAR_TO_RELATIONS:
            return s.profile == WorldRuntimeProfile::SCALAR && t.profile == WorldRuntimeProfile::RELATIONS;
        case WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR:
            return s.profile == WorldRuntimeProfile::RELATIONS && t.profile == WorldRuntimeProfile::SCALAR;
        default: return false;
    }
}

inline bool DeclarationOptionsPreserved(const RelationOptions& source, const RelationOptions& target) {
    if (RelationModel::ValidateOptions(source) != Code::SUCCESS ||
        RelationModel::ValidateOptions(target) != Code::SUCCESS) return false;
    const auto& old_limits = source.limits;
    const auto& new_limits = target.limits;
    if (old_limits.source.id == new_limits.source.id) {
        if (new_limits.source.version < old_limits.source.version ||
            (new_limits.source.version == old_limits.source.version && new_limits != old_limits)) return false;
    }
    for (const auto& [key, definition] : source.types) {
        const auto found = target.types.find(key);
        if (found == target.types.end() || found->second != definition) return false;
    }
    return true;
}
inline bool DeclarationShape(const WorldMigrationPlanDocument& p) {
    if (!p.declaration_evolution || p.source_context.schema_version != kRelationsWorldCheckpointSchemaVersion ||
        p.target_context.schema_version != kRelationsWorldCheckpointSchemaVersion ||
        p.target_context.definition_version <= p.source_context.definition_version) return false;
    const auto& e = *p.declaration_evolution;
    if (!e.source_dispatch.IsValid() || !e.target_dispatch.IsValid() ||
        e.target_dispatch.value != WorldActionDispatchPolicy::EXACT_ACTION ||
        !DeclarationOptionsPreserved(e.source_options, e.target_options) ||
        !Ordered(e.target_defaults, [](const auto& a, const auto& b) { return a.rule_id < b.rule_id; }) ||
        !Ordered(e.exact_active_policies, [](const auto& a, const auto& b) { return a.action < b.action; }) ||
        e.exact_active_policies.size() != p.pending.size()) return false;
    using PublishedRule = std::tuple<RuleId, std::string_view, u64>;
    std::map<PublishedRule, u64> fingerprints;
    const auto register_source = [&fingerprints](RuleId id, const RuleImplementationSource& source) {
        if (id == 0 || !source.IsValid()) return false;
        const auto [found, inserted] = fingerprints.emplace(PublishedRule{id, source.id, source.version}, source.content_fingerprint);
        return inserted || found->second == source.content_fingerprint;
    };
    for (const auto& rule : p.old_rules) if (!register_source(rule.rule_id, rule.source)) return false;
    for (const auto& rule : e.target_defaults) if (!register_source(rule.rule_id, rule.source)) return false;
    for (std::size_t i = 0; i < p.pending.size(); ++i) {
        const auto& exact = e.exact_active_policies[i];
        const auto& pending = p.pending[i];
        const WorldMigrationRuleSelector selector{exact.rule_id, exact.source};
        if (exact.action != pending.action || exact.source != pending.rule_source ||
            exact.policy != WorldMigrationActivePolicy::KEEP ||
            !register_source(exact.rule_id, exact.source) ||
            !std::binary_search(p.old_rules.begin(), p.old_rules.end(), selector, RuleLess)) return false;
    }
    return true;
}
inline bool ProbeReceiptShape(const ActionReceipt& r, const RelationLimits& limits) noexcept {
    if (!r.origin.IsValid() || r.origin.kind != WorldEventKind::ACTION_COMMITTED ||
        r.origin.action_id != r.action_id || r.origin.revision != r.revision || r.origin.time != r.time ||
        r.relation_effect_count != r.relation_changes.size() ||
        r.relation_effect_count > limits.max_effects_per_settlement ||
        (r.relation_effect_count != 0 && !r.effects_applied)) return false;
    u32 covered = 0, previous_round = 0;
    bool saw_primary = false;
    const RelationContribution* previous = nullptr;
    for (const auto& c : r.relation_contributions) {
        const auto role = c.role;
        if ((role != RelationEvaluatorRole::PRIMARY && role != RelationEvaluatorRole::COMPANION &&
             role != RelationEvaluatorRole::REACTION) || c.effect_count == 0 || c.effect_begin != covered ||
            covered > r.relation_effect_count || c.effect_count > r.relation_effect_count - covered ||
            c.round < previous_round || c.round > r.reaction_rounds ||
            ((role == RelationEvaluatorRole::REACTION) != (c.round != 0)) ||
            (role == RelationEvaluatorRole::PRIMARY && (saw_primary || c.evaluator_index != 0 || covered != 0)) ||
            (previous && previous->round == c.round && previous->role == role &&
             previous->evaluator_index >= c.evaluator_index)) return false;
        if (role == RelationEvaluatorRole::PRIMARY) saw_primary = true;
        covered += c.effect_count; previous_round = c.round; previous = &c;
    }
    if (covered != r.relation_effect_count) return false;
    for (std::size_t i = 0; i < r.relation_changes.size(); ++i) {
        const auto& c = r.relation_changes[i];
        if (!c.identity.IsValid() || (c.kind != RelationEffectKind::CREATE && c.kind != RelationEffectKind::CLOSE))
            return false;
        if (c.kind == RelationEffectKind::CREATE)
            for (std::size_t j = 0; j < i; ++j) if (r.relation_changes[j] == c) return false;
    }
    return true;
}
inline bool ScalarProbeReceiptShape(const ActionReceipt& r) noexcept {
    return r.origin.IsAbsent() && r.rule_source.IsAbsent() && r.relation_effect_count == 0 &&
        r.relation_changes.empty() && r.relation_contributions.empty();
}
inline bool ProfileShape(const WorldMigrationPlanDocument& p) {
    if (!p.profile_evolution || p.declaration_evolution ||
        p.schema_version != kWorldMigrationExtendedPlanSchemaVersion || !IsExtendedStrategy(p.strategy) ||
        !VersionsCompatible(p.source_context, p.target_context, p.strategy)) return false;
    const auto& e = *p.profile_evolution;
    if (!e.source_dispatch.IsValid() || !e.target_dispatch.IsValid() ||
        !Ordered(e.target_defaults, [](const auto& a, const auto& b) { return a.rule_id < b.rule_id; }) ||
        !Ordered(e.exact_active_policies, [](const auto& a, const auto& b) { return a.action < b.action; }) ||
        e.exact_active_policies.size() != p.pending.size()) return false;
    using PublishedRule = std::tuple<RuleId, std::string_view, u64>;
    std::map<PublishedRule, u64> fingerprints;
    const auto register_source = [&fingerprints](RuleId id, const RuleImplementationSource& source, bool allow_empty) {
        if (id == 0) return false;
        if (source.IsAbsent()) return allow_empty;
        if (!source.IsValid()) return false;
        const auto [found, inserted] = fingerprints.emplace(PublishedRule{id, source.id, source.version}, source.content_fingerprint);
        return inserted || found->second == source.content_fingerprint;
    };
    const bool allow_old_empty = p.strategy == WorldMigrationStrategy::SCALAR_VERSION_CHANGE;
    const bool allow_target_empty = p.strategy != WorldMigrationStrategy::CROSS_PROFILE_SCALAR_TO_RELATIONS;
    for (const auto& rule : p.old_rules) if (!register_source(rule.rule_id, rule.source, allow_old_empty)) return false;
    for (const auto& rule : e.target_defaults) if (!register_source(rule.rule_id, rule.source, allow_target_empty)) return false;
    if (p.source_context.profile == WorldRuntimeProfile::SCALAR) {
        std::set<RuleId> old_ids;
        for (const auto& rule : p.old_rules) if (!old_ids.insert(rule.rule_id).second) return false;
    }
    for (std::size_t i = 0; i < p.pending.size(); ++i) {
        const auto& exact = e.exact_active_policies[i];
        const auto& pending = p.pending[i];
        const WorldMigrationRuleSelector selector{exact.rule_id, exact.source};
        if (exact.action != pending.action || exact.source != pending.rule_source ||
            exact.policy != WorldMigrationActivePolicy::KEEP ||
            !register_source(exact.rule_id, exact.source, allow_old_empty) ||
            !std::binary_search(p.old_rules.begin(), p.old_rules.end(), selector, RuleLess)) return false;
        if (p.target_context.profile == WorldRuntimeProfile::SCALAR &&
            !std::binary_search(e.target_defaults.begin(), e.target_defaults.end(), exact.rule_id,
                [](const auto& item, const auto& key) {
                    if constexpr (std::is_same_v<std::decay_t<decltype(item)>, WorldMigrationRuleSelector>)
                        return item.rule_id < key;
                    else return item < key.rule_id;
                })) return false;
    }
    switch (p.strategy) {
        case WorldMigrationStrategy::SCALAR_VERSION_CHANGE:
            return e.source_dispatch.value == WorldActionDispatchPolicy::DEFAULT_MATCH &&
                e.target_dispatch.value == WorldActionDispatchPolicy::DEFAULT_MATCH &&
                !e.source_options && !e.target_options &&
                e.declaration_losses.empty() && e.relation_losses.empty();
        case WorldMigrationStrategy::CROSS_PROFILE_SCALAR_TO_RELATIONS:
            return e.source_dispatch.value == WorldActionDispatchPolicy::DEFAULT_MATCH &&
                !e.source_options &&
                e.target_dispatch.value == WorldActionDispatchPolicy::EXACT_ACTION &&
                e.target_options && RelationModel::ValidateOptions(*e.target_options) == Code::SUCCESS &&
                e.declaration_losses.empty() && e.relation_losses.empty();
        case WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR: {
            if (!e.source_options || RelationModel::ValidateOptions(*e.source_options) != Code::SUCCESS ||
                e.target_dispatch.value != WorldActionDispatchPolicy::DEFAULT_MATCH || e.target_options)
                return false;
            if (!Ordered(e.declaration_losses, [](const auto& a, const auto& b) {
                return std::tie(a.kind, a.type.type_id, a.type.version) <
                    std::tie(b.kind, b.type.type_id, b.type.version);
            })) return false;
            if (e.declaration_losses.size() != 1 + e.source_options->types.size()) return false;
            std::set<RelationTypeKey> lost_types;
            bool lost_limits = false;
            for (const auto& loss : e.declaration_losses) {
                if (loss.reason.empty() || !Description(loss.reason) || !Description(loss.meaning)) return false;
                if (loss.kind == WorldMigrationDeclarationLossKind::LIMITS_DROPPED_ON_SCALAR_DOWNGRADE) {
                    if (lost_limits || loss.type != RelationTypeKey{} || !loss.meaning.empty()) return false;
                    lost_limits = true;
                } else if (loss.kind == WorldMigrationDeclarationLossKind::TYPE_DROPPED_ON_SCALAR_DOWNGRADE) {
                    const auto found = e.source_options->types.find(loss.type);
                    if (found == e.source_options->types.end() || !lost_types.insert(loss.type).second ||
                        found->second.meaning != loss.meaning) return false;
                } else return false;
            }
            if (!lost_limits || lost_types.size() != e.source_options->types.size()) return false;
            if (!Ordered(e.relation_losses, [](const auto& a, const auto& b) {
                return a.identity < b.identity;
            })) return false;
            for (const auto& loss : e.relation_losses) {
                if (!loss.identity.IsValid() || !e.source_options->types.contains(loss.type) ||
                    loss.reason.empty() || !Description(loss.reason)) return false;
            }
            return true;
        }
        default: return false;
    }
}
inline bool ProbeShape(const WorldMigrationPlanDocument& p, const WorldMigrationActiveProbeResult& probe,
    const WorldMigrationPendingAction& pending, const WorldMigrationExactActivePolicy& exact) noexcept {
    const IssuedActionIdentity expected_action =
        p.strategy == WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR
        ? IssuedActionIdentity{p.target_context.address, pending.action.value}
        : pending.action;
    if (probe.probe_schema != 1 || probe.action != expected_action || pending.action != exact.action ||
        probe.rule_id != exact.rule_id || probe.rule_source != exact.source || probe.steps.empty() ||
        probe.steps.size() > 2 || probe.base_checkpoint_bytes <= kWorldCheckpointHeaderBytes ||
        probe.base_checkpoint_bytes > kWorldCheckpointMaxPayloadBytes + kWorldCheckpointHeaderBytes) return false;
    const auto state = pending.state;
    const auto n = probe.steps.size();
    const auto at = [&probe](std::size_t i) { return probe.steps[i].requested_state; };
    bool shape = false;
    switch (probe.scenario) {
        case WorldMigrationProbeScenario::CONTINUE:
            if (state == ActionState::PREPARED) shape = (n == 1 && at(0) == ActionState::RUNNING) ||
                (n == 2 && at(0) == ActionState::WAITING && at(1) == ActionState::RUNNING);
            if (state == ActionState::RUNNING) shape = (n == 1 && at(0) == ActionState::WAITING) ||
                (n == 2 && at(0) == ActionState::WAITING && at(1) == ActionState::RUNNING);
            if (state == ActionState::WAITING) shape = (n == 1 && at(0) == ActionState::RUNNING) ||
                (n == 2 && at(0) == ActionState::RUNNING && at(1) == ActionState::WAITING);
            break;
        case WorldMigrationProbeScenario::COMPLETE:
            shape = state == ActionState::RUNNING ? n == 1 && at(0) == ActionState::COMPLETED :
                n == 2 && at(0) == ActionState::RUNNING && at(1) == ActionState::COMPLETED;
            break;
        case WorldMigrationProbeScenario::CANCEL: shape = n == 1 && at(0) == ActionState::CANCELLED; break;
        default: return false;
    }
    if (!shape) return false;
    const RelationOptions* target_options = p.declaration_evolution ? &p.declaration_evolution->target_options :
        (p.profile_evolution && p.profile_evolution->target_options ? &*p.profile_evolution->target_options : nullptr);
    auto before = p.target_context;
    EventId previous_event = 0;
    for (const auto& step : probe.steps) {
        const auto& after = step.after_context;
        const auto& receipt = step.receipt;
        if ((step.requested_time && *step.requested_time < before.time) ||
            before.revision == std::numeric_limits<Revision>::max() || after.revision != before.revision + 1 ||
            after.time < step.requested_time.value_or(before.time) ||
            after.schema_version != p.target_context.schema_version || after.profile != p.target_context.profile ||
            after.address != p.target_context.address || after.time_domain != p.target_context.time_domain ||
            after.definition_version != p.target_context.definition_version ||
            after.time_domain_version != p.target_context.time_domain_version ||
            step.after_checkpoint_bytes <= kWorldCheckpointHeaderBytes ||
            step.after_checkpoint_bytes > kWorldCheckpointMaxPayloadBytes + kWorldCheckpointHeaderBytes ||
            receipt.error_code != Code::SUCCESS || receipt.action_id != probe.action.value ||
            receipt.state != step.requested_state ||
            receipt.revision != after.revision || receipt.time != after.time) return false;
        if (target_options) {
            if (receipt.rule_source != probe.rule_source ||
                !ProbeReceiptShape(receipt, target_options->limits)) return false;
            const auto& origin = receipt.origin;
            if (origin.address != after.address || origin.rule_id != probe.rule_id || origin.time_domain != after.time_domain ||
                origin.definition_version != after.definition_version || origin.time_domain_version != after.time_domain_version ||
                origin.event_id <= previous_event) return false;
            previous_event = origin.event_id;
        } else {
            if (!ScalarProbeReceiptShape(receipt)) return false;
        }
        before = after;
    }
    return true;
}

inline bool CheckPlan(const WorldMigrationPlanDocument& p) {
    if (p.schema_version == kWorldMigrationExtendedPlanSchemaVersion) {
        if (!ProfileShape(p)) return false;
    } else if (p.schema_version == kWorldMigrationDeclarationPlanSchemaVersion) {
        if (p.strategy != WorldMigrationStrategy::REL_DECLARATION_EVOLUTION || p.profile_evolution || !DeclarationShape(p))
            return false;
    } else if (p.schema_version != kWorldMigrationPlanSchemaVersion ||
        p.strategy != WorldMigrationStrategy::REL_VERSION_CHANGE || p.declaration_evolution || p.profile_evolution)
        return false;
    if (!ValidKey(p.key) || !ValidKey(p.source_key) || !ValidKey(p.target_key) || p.version == 0 ||
        p.source_key == p.target_key || !ValidBytes(p.source_bytes) ||
        !VersionsCompatible(p.source_context, p.target_context, p.strategy)) return false;
    using ReferenceKey = std::tuple<u32, std::string_view, std::string_view, u64>;
    std::map<ReferenceKey, SHA256::Digest> references;
    const auto reference = [&references](const WorldMigrationReference& r) {
        if (!ValidKey(r.key) || r.version == 0) return false;
        ReferenceKey key{r.key.naming_version, r.key.scope, r.key.name, r.version};
        const auto [found, inserted] = references.emplace(key, r.spec_sha256);
        return inserted || found->second == r.spec_sha256;
    };
    if (!reference(p.converter) || !reference(p.recovery)) return false;
    const auto entity_target = [&p](IssuedEntityIdentity entity) -> std::optional<IssuedEntityIdentity> {
        const auto found = std::lower_bound(p.entities.begin(), p.entities.end(), entity,
            [](const auto& x, const auto& key) { return x.source < key; });
        if (found == p.entities.end() || found->source != entity) return std::nullopt;
        return found->target;
    };
    const auto entity_present = [&entity_target](IssuedEntityIdentity entity) {
        return entity_target(entity).has_value();
    };
    if (!Ordered(p.entities, [](const auto& a, const auto& b) { return a.source < b.source; })) return false;
    std::set<IssuedEntityIdentity> target_entities;
    for (const auto& e : p.entities) {
        if (!e.source.IsValid() || !e.target.IsValid()) return false;
        const bool ok = e.source == e.target ||
            (p.strategy == WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR &&
             e.source.value == e.target.value && e.target.address == p.target_context.address);
        if (!ok || !target_entities.insert(e.target).second) return false;
    }
    const auto target_entity_present = [&target_entities](IssuedEntityIdentity entity) {
        return target_entities.contains(entity);
    };
    std::map<WorldMigrationFieldSelector, const WorldMigrationFieldMapping*> sources, targets;
    for (const auto& f : p.fields) {
        if (f.source.has_value() != f.source_value.has_value() || f.target.has_value() != f.target_value.has_value() ||
            (!f.source && !f.target) || (f.source_value && !ValidValue(*f.source_value)) ||
            (f.target_value && !ValidValue(*f.target_value)) ||
            !Description(f.meaning_before) || !Description(f.meaning_after) || !Description(f.unit_before) || !Description(f.unit_after) ||
            (f.converter && !reference(*f.converter)) || (f.inverse_converter && !reference(*f.inverse_converter))) return false;
        if (f.source && (!entity_present(f.source->entity) || !sources.emplace(*f.source, &f).second)) return false;
        if (f.target && (!target_entity_present(f.target->entity) || !targets.emplace(*f.target, &f).second)) return false;
        if (!f.source && (!f.meaning_before.empty() || !f.unit_before.empty())) return false;
        if (!f.target && (!f.meaning_after.empty() || !f.unit_after.empty())) return false;
        switch (f.operation) {
            case WorldMigrationFieldOperation::KEEP:
                if (!f.source || !f.target ||
                    f.target->entity != *entity_target(f.source->entity) || f.target->field_id != f.source->field_id ||
                    f.source_value != f.target_value ||
                    f.meaning_before != f.meaning_after || f.unit_before != f.unit_after) return false;
                break;
            case WorldMigrationFieldOperation::CONVERT:
                if (!f.source || !f.target || f.meaning_before.empty() || f.meaning_after.empty()) return false;
                if (f.conversion_policy == WorldMigrationConversionPolicy::REVERSIBLE) {
                    if (!f.inverse_converter) return false;
                } else if (f.conversion_policy != WorldMigrationConversionPolicy::SOURCE_ARCHIVE_ONLY || f.inverse_converter) return false;
                break;
            case WorldMigrationFieldOperation::ADD:
                if (f.source || !f.target || f.meaning_after.empty()) return false;
                break;
            case WorldMigrationFieldOperation::REMOVE:
                if (!f.source || f.target || f.meaning_before.empty()) return false;
                break;
            default: return false;
        }
        if (f.operation != WorldMigrationFieldOperation::CONVERT &&
            (f.conversion_policy != WorldMigrationConversionPolicy::NONE || f.inverse_converter)) return false;
        if (p.source_context.definition_version == p.target_context.definition_version &&
            p.source_context.time_domain_version == p.target_context.time_domain_version &&
            f.operation != WorldMigrationFieldOperation::KEEP) return false;
    }
    if (!Ordered(p.fields, FieldLess) || !Ordered(p.losses, [](const auto& a, const auto& b) {
        return std::tie(a.source, a.kind) < std::tie(b.source, b.kind); })) return false;
    std::set<WorldMigrationFieldSelector> lost;
    for (const auto& loss : p.losses) {
        const auto found = sources.find(loss.source);
        if (found == sources.end() || !lost.insert(loss.source).second || !ValidValue(loss.source_value) ||
            loss.source_value != *found->second->source_value || loss.meaning.empty() || loss.reason.empty() ||
            !Description(loss.meaning) || !Description(loss.reason)) return false;
        const auto& f = *found->second;
        if (f.operation == WorldMigrationFieldOperation::REMOVE) {
            if (loss.kind != WorldMigrationLossKind::CURRENT_FIELD_REMOVED) return false;
        } else if (f.operation != WorldMigrationFieldOperation::CONVERT ||
            f.conversion_policy != WorldMigrationConversionPolicy::SOURCE_ARCHIVE_ONLY ||
            loss.kind != WorldMigrationLossKind::CURRENT_FIELD_MEANING_CHANGED) return false;
    }
    for (const auto& f : p.fields) {
        const bool needs_loss = f.operation == WorldMigrationFieldOperation::REMOVE ||
            f.conversion_policy == WorldMigrationConversionPolicy::SOURCE_ARCHIVE_ONLY;
        if (needs_loss && !lost.contains(*f.source)) return false;
        if (f.operation == WorldMigrationFieldOperation::REMOVE &&
            targets.contains(WorldMigrationFieldSelector{*entity_target(f.source->entity), f.source->field_id}))
            return false;
    }
    const bool allow_empty_old_source = p.strategy == WorldMigrationStrategy::SCALAR_VERSION_CHANGE;
    if (!Ordered(p.old_rules, RuleLess) || !Ordered(p.pending, [](const auto& a, const auto& b) { return a.action < b.action; })) return false;
    for (const auto& r : p.old_rules)
        if (r.rule_id == 0 || (!r.source.IsValid() && !(allow_empty_old_source && r.source.IsAbsent()))) return false;
    for (const auto& pending : p.pending)
        if (!pending.action.IsValid() || pending.started_revision == 0 || pending.started_revision > p.source_context.revision ||
            pending.started_time > p.source_context.time ||
            (!pending.rule_source.IsValid() && !(allow_empty_old_source && pending.rule_source.IsAbsent())) ||
            (pending.state != ActionState::PREPARED && pending.state != ActionState::RUNNING && pending.state != ActionState::WAITING)) return false;
    if (!Ordered(p.manual_items, [](const auto& a, const auto& b) { return KeyLess(a.key, b.key); })) return false;
    for (const auto& item : p.manual_items) {
        if (!ValidKey(item.key) || !ValidKey(item.responsible_role) || item.reason.empty() || !Description(item.reason) ||
            (item.decision && !reference(*item.decision)) || item.subject.valueless_by_exception() ||
            static_cast<u8>(item.reason_kind) < 1 || static_cast<u8>(item.reason_kind) > 4) return false;
        bool valid = false;
        switch (item.subject.index()) {
            case 0: valid = entity_present(std::get<0>(item.subject)); break;
            case 1: valid = sources.contains(std::get<1>(item.subject)); break;
            case 2: valid = std::binary_search(p.pending.begin(), p.pending.end(), std::get<2>(item.subject),
                [](const auto& a, const auto& b) {
                    if constexpr (std::is_same_v<std::decay_t<decltype(a)>, WorldMigrationPendingAction>) return a.action < b;
                    else return a < b.action;
                }); break;
            case 3: valid = std::binary_search(p.old_rules.begin(), p.old_rules.end(), std::get<3>(item.subject), RuleLess); break;
        }
        if (!valid) return false;
    }
    if (p.queries.empty() || !Ordered(p.queries, [](const auto& a, const auto& b) {
        return KeyLess(a.reference.key, b.reference.key);
    })) return false;
    const auto* declaration = p.declaration_evolution ? &*p.declaration_evolution : nullptr;
    const auto* profile = p.profile_evolution ? &*p.profile_evolution : nullptr;
    const RelationOptions* source_options = declaration ? &declaration->source_options :
        (profile && profile->source_options ? &*profile->source_options : nullptr);
    const RelationOptions* target_options = declaration ? &declaration->target_options :
        (profile && profile->target_options ? &*profile->target_options : nullptr);
    const auto* exact_policies = declaration ? &declaration->exact_active_policies :
        (profile ? &profile->exact_active_policies : nullptr);
    bool preserved = false, declaration_preserved = false, target_limits_checked = false, source_limits_checked = false;
    std::set<WorldMigrationFieldSelector> checked_target;
    std::set<RelationTypeKey> new_source_absent, new_target_present, source_types_present, target_types_absent;
    std::set<std::pair<IssuedActionIdentity, WorldMigrationProbeScenario>> probes;
    std::optional<std::pair<u64, SHA256::Digest>> probe_base;
    for (const auto& q : p.queries) {
        if (!reference(q.reference) || q.subject.valueless_by_exception()) return false;
        if (const auto* field = std::get_if<WorldMigrationFieldExpectation>(&q.subject)) {
            const auto& e = *field;
            const bool valid_entity = e.boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ?
                entity_present(e.field.entity) :
                (e.boundary == WorldMigrationQueryBoundary::TARGET_FIRST && target_entity_present(e.field.entity));
            if (!valid_entity || (e.expected && !ValidValue(*e.expected))) return false;
            const auto& table = e.boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ? sources : targets;
            const auto found = table.find(e.field);
            if (e.expected) {
                if (found == table.end()) return false;
                const auto& value = e.boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ?
                    found->second->source_value : found->second->target_value;
                if (*e.expected != *value) return false;
            } else if (found != table.end()) return false;
            if (e.boundary == WorldMigrationQueryBoundary::TARGET_FIRST) checked_target.insert(e.field);
            continue;
        }
        if (std::holds_alternative<WorldMigrationPreservedState>(q.subject)) {
            if (declaration && declaration->source_options != declaration->target_options) return false;
            preserved = true; continue;
        }
        if (!declaration && !profile) return false;
        if (const auto* e = std::get_if<WorldMigrationDeclarationExpectation>(&q.subject)) {
            if (!e->type.IsValid() || (e->boundary != WorldMigrationQueryBoundary::SOURCE_CAPTURE &&
                e->boundary != WorldMigrationQueryBoundary::TARGET_FIRST)) return false;
            const RelationOptions* options = e->boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ?
                source_options : target_options;
            if (!options) {
                if (e->expected || (!source_options && !target_options)) return false;
                if (e->boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE) new_source_absent.insert(e->type);
                else target_types_absent.insert(e->type);
                continue;
            }
            const auto found = options->types.find(e->type);
            if (e->expected) {
                if (found == options->types.end() || *e->expected != found->second) return false;
                if (e->boundary == WorldMigrationQueryBoundary::TARGET_FIRST) new_target_present.insert(e->type);
                else source_types_present.insert(e->type);
            } else {
                if (found != options->types.end()) return false;
                if (e->boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE) new_source_absent.insert(e->type);
                else target_types_absent.insert(e->type);
            }
        } else if (const auto* limits_exp = std::get_if<WorldMigrationLimitsExpectation>(&q.subject)) {
            if (limits_exp->boundary != WorldMigrationQueryBoundary::SOURCE_CAPTURE &&
                limits_exp->boundary != WorldMigrationQueryBoundary::TARGET_FIRST) return false;
            const RelationOptions* options = limits_exp->boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ?
                source_options : target_options;
            if (!options || limits_exp->expected != options->limits) return false;
            if (limits_exp->boundary == WorldMigrationQueryBoundary::TARGET_FIRST) target_limits_checked = true;
            else source_limits_checked = true;
        } else if (std::holds_alternative<WorldMigrationDeclarationPreservedState>(q.subject)) {
            if (!declaration) return false;
            declaration_preserved = true;
        } else if (const auto* active_exp = std::get_if<WorldMigrationActiveExpectation>(&q.subject)) {
            const auto& probe = active_exp->expected;
            const auto found = std::lower_bound(p.pending.begin(), p.pending.end(), probe.action,
                [&p](const auto& x, const auto& key) {
                    const auto expected = p.strategy == WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR
                        ? IssuedActionIdentity{p.target_context.address, x.action.value}
                        : x.action;
                    return expected < key;
                });
            if (found == p.pending.end()) return false;
            const auto expected_action = p.strategy == WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR
                ? IssuedActionIdentity{p.target_context.address, found->action.value}
                : found->action;
            if (expected_action != probe.action) return false;
            const auto index = static_cast<std::size_t>(found - p.pending.begin());
            if (!ProbeShape(p, probe, *found, (*exact_policies)[index]) ||
                !probes.emplace(found->action, probe.scenario).second) return false;
            const std::pair<u64, SHA256::Digest> base{probe.base_checkpoint_bytes, probe.base_checkpoint_sha256};
            if (probe_base && *probe_base != base) return false;
            probe_base = base;
        } else return false;
    }
    if (declaration) {
        if (!declaration_preserved || (declaration->source_options.limits != declaration->target_options.limits &&
            !target_limits_checked)) return false;
        for (const auto& [key, value] : declaration->target_options.types) {
            (void)value;
            if (!declaration->source_options.types.contains(key) &&
                (!new_source_absent.contains(key) || !new_target_present.contains(key))) return false;
        }
        for (const auto& exact : declaration->exact_active_policies)
            for (const auto scenario : {WorldMigrationProbeScenario::CONTINUE,
                WorldMigrationProbeScenario::COMPLETE, WorldMigrationProbeScenario::CANCEL})
                if (!probes.contains({exact.action, scenario})) return false;
    } else if (profile) {
        if (!preserved) return false;
        if (p.strategy == WorldMigrationStrategy::CROSS_PROFILE_SCALAR_TO_RELATIONS) {
            if (!target_limits_checked) return false;
            for (const auto& [key, value] : profile->target_options->types) {
                (void)value;
                if (!new_target_present.contains(key)) return false;
            }
        } else if (p.strategy == WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR) {
            if (!source_limits_checked) return false;
            for (const auto& [key, value] : profile->source_options->types) {
                (void)value;
                if (!source_types_present.contains(key) || !target_types_absent.contains(key)) return false;
            }
        }
        for (const auto& exact : profile->exact_active_policies)
            for (const auto scenario : {WorldMigrationProbeScenario::CONTINUE,
                WorldMigrationProbeScenario::COMPLETE, WorldMigrationProbeScenario::CANCEL})
                if (!probes.contains({exact.action, scenario})) return false;
    } else if (!preserved) return false;
    for (const auto& f : p.fields) if (f.operation != WorldMigrationFieldOperation::KEEP &&
        !checked_target.contains(f.target ? *f.target :
            WorldMigrationFieldSelector{*entity_target(f.source->entity), f.source->field_id})) return false;
    return true;
}

template<class A, class T> bool Source(A& a, T& s) {
    auto context = Context(s.descriptor);
    auto bytes = Bytes(s.descriptor);
    if (!Key(a, s.key) || !Enum(a, s.descriptor.kind) || !a.Constant(1, kVersion) ||
        !Boundary(a, context) || !ByteBindings(a, bytes)) return false;
    u8 present = s.descriptor.journal ? 1 : 0;
    if (!a.Atom(present) || present > 1) return a.Reject(kInvalid);
    if constexpr (A::kRead) {
        auto& d = s.descriptor;
        d.schema_version = context.schema_version; d.profile = context.profile; d.address = context.address;
        d.time_domain = context.time_domain; d.definition_version = context.definition_version;
        d.time_domain_version = context.time_domain_version; d.revision = context.revision; d.time = context.time;
        d.checkpoint_bytes = bytes.checkpoint_bytes; d.checkpoint_sha256 = bytes.checkpoint_sha256;
        d.complete_prefix_bytes = bytes.complete_prefix_bytes; d.complete_prefix_sha256 = bytes.complete_prefix_sha256;
        d.actual_bytes = bytes.actual_bytes; d.actual_sha256 = bytes.actual_sha256;
        if (present) { d.journal.emplace(); s.frames.emplace(); }
    }
    if (!present) return true;
    if (!s.frames) return a.Reject(kInvalid);
    auto& j = *s.descriptor.journal;
    if (!Frame(a, s.frames->first) || !Frame(a, s.frames->last) ||
        !a.Atom(j.complete_frames) || !a.Atom(j.frame_attempts)) return false;
    u8 tail = j.truncated_tail ? 1 : 0;
    if (!a.Atom(tail) || tail > 1) return a.Reject(kInvalid);
    if constexpr (A::kRead) { j.first = s.frames->first.boundary; j.last = s.frames->last.boundary; j.truncated_tail = tail != 0; }
    return true;
}
template<class A, class T> bool Target(A& a, T& t) { return Key(a, t.key) && Boundary(a, t.context) && Frame(a, t.first); }
inline bool LinkShape(const WorldMigrationLinkDocument& d) noexcept {
    for (const auto& query : d.plan.queries) {
        if (const auto* probe = std::get_if<WorldMigrationActiveExpectation>(&query.subject); probe &&
            (probe->expected.base_checkpoint_bytes != d.target.first.checkpoint_bytes ||
             probe->expected.base_checkpoint_sha256 != d.target.first.checkpoint_sha256)) return false;
    }
    return SourceShape(d.source) && TargetShape(d.target) && d.source.key != d.target.key &&
        d.source.key == d.plan.source_key && d.target.key == d.plan.target_key &&
        Context(d.source.descriptor) == d.plan.source_context && Bytes(d.source.descriptor) == d.plan.source_bytes &&
        d.target.context == d.plan.target_context;
}

} // namespace migration_detail

class WorldMigrationPlanCodec {
public:
    // 完整计量在输出分配前完成；输入和已有字节输出可共享借用来源。
    [[nodiscard]] static ErrorCode CheckDocument(const WorldMigrationPlanDocument& input,
        std::string* error_message = nullptr, const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        if (!OptionsValid(options)) return Fail(kCapacity, "迁移编解码额度无效", error_message);
        try {
            Writer measure(options);
            if (!Plan(measure, input)) return Fail(measure.Error(), "迁移计划计量或版本无效", error_message);
            if (!CheckPlan(input)) return Fail(kInvalid, "迁移计划字段、排序或引用不一致", error_message);
            return Code::SUCCESS;
        } catch (...) { return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "迁移计划校验准备失败", error_message); }
    }
    [[nodiscard]] static ErrorCode Encode(const WorldMigrationPlanDocument& input, std::vector<u8>* output,
        std::string* error_message = nullptr, const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        if (output == nullptr) return Fail(kInvalid, "迁移计划字节输出为空", error_message);
        const auto checked = CheckDocument(input, error_message, options);
        if (checked != Code::SUCCESS) return checked;
        try {
            Writer measure(options);
            if (!Plan(measure, input)) return Fail(measure.Error(), "迁移计划计量失败", error_message);
            std::vector<u8> candidate(0);
            candidate.reserve(static_cast<std::size_t>(measure.Size()));
            Writer encoded(options, &candidate);
            if (!Plan(encoded, input) || encoded.Size() != measure.Size())
                return Fail(encoded.Error() == Code::SUCCESS ? kInvalid : encoded.Error(), "迁移计划编码失败", error_message);
            output->swap(candidate);
            return Code::SUCCESS;
        } catch (...) { return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "迁移计划编码准备失败", error_message); }
    }
    [[nodiscard]] static ErrorCode Decode(std::span<const u8> input, WorldMigrationPlan* output,
        std::string* error_message = nullptr, const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        if (output == nullptr) return Fail(kInvalid, "迁移计划输出为空", error_message);
        if (!OptionsValid(options) || input.size() > options.max_payload_bytes)
            return Fail(kCapacity, "迁移计划超过编解码额度", error_message);
        try {
            WorldMigrationPlan candidate;
            candidate.document_ = std::make_unique<WorldMigrationPlanDocument>();
            Reader reader(input, options);
            if (!Plan(reader, *candidate.document_)) return Fail(reader.Error(), "迁移计划布局、长度或版本无效", error_message);
            if (reader.Remaining() != 0 || !CheckPlan(*candidate.document_))
                return Fail(kInvalid, "迁移计划尾部、字段或引用不一致", error_message);
            output->Swap(candidate);
            return Code::SUCCESS;
        } catch (...) { return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "迁移计划解码准备失败", error_message); }
    }
};

namespace migration_detail {

inline WorldMigrationFrameBinding CaptureFrame(const WorldCapturedJournalFrameView& f) noexcept {
    return {{f.begin, f.end, f.schema_version, f.revision}, static_cast<u64>(f.bytes.size()), SHA256::Hash(f.bytes),
        static_cast<u64>(f.checkpoint_bytes.size()), SHA256::Hash(f.checkpoint_bytes)};
}
inline bool PreservedHistoryPair(const WorldCheckpoint& s, const WorldCheckpoint& t, bool declaration) {
    if (!VersionsCompatible(Context(s), Context(t)) || !s.relations.IsPresent() || !t.relations.IsPresent() ||
        s.branch != t.branch || s.entities.size() != t.entities.size() ||
        s.events != t.events || s.actions != t.actions || s.active_actions != t.active_actions || s.receipts != t.receipts ||
        s.next_identity != t.next_identity || s.next_action_id != t.next_action_id || s.next_event_id != t.next_event_id) return false;
    const auto& old_relations = *s.relations.Get();
    const auto& new_relations = *t.relations.Get();
    if (declaration ? old_relations.facts != new_relations.facts ||
        old_relations.next_relation_id != new_relations.next_relation_id : s.relations != t.relations) return false;
    auto old_entity = s.entities.begin();
    auto new_entity = t.entities.begin();
    for (; old_entity != s.entities.end(); ++old_entity, ++new_entity)
        if (old_entity->first != new_entity->first || old_entity->second.identity != new_entity->second.identity ||
            old_entity->second.born != new_entity->second.born) return false;
    return s.definition_version != t.definition_version || s.time_domain_version != t.time_domain_version || s == t;
}
inline bool PreservedPair(const WorldCheckpoint& s, const WorldCheckpoint& t) {
    return PreservedHistoryPair(s, t, false);
}
inline WorldAddress EntityAddress(const WorldCheckpoint& c, const EntityState& e) noexcept {
    return c.profile == WorldRuntimeProfile::RELATIONS ? e.born.address : c.address;
}
inline WorldAddress ActiveAddress(const WorldCheckpoint& c, const ActiveLongAction& a) noexcept {
    return c.profile == WorldRuntimeProfile::RELATIONS ? a.start_origin.address : c.address;
}
inline bool ScalarActionCoreEqual(const ActionRecord& sa, const ActionRecord& ta) noexcept {
    if (sa.action_id != ta.action_id || sa.request != ta.request || sa.state != ta.state ||
        sa.revision != ta.revision || sa.time != ta.time || sa.effects_applied != ta.effects_applied ||
        sa.reason != ta.reason || sa.reaction_rounds != ta.reaction_rounds ||
        sa.derived_event_count != ta.derived_event_count || sa.phases.size() != ta.phases.size()) return false;
    for (std::size_t i = 0; i < sa.phases.size(); ++i) {
        const auto& sp = sa.phases[i];
        const auto& tp = ta.phases[i];
        if (sp.state != tp.state || sp.revision != tp.revision || sp.time != tp.time ||
            sp.effects_applied != tp.effects_applied || sp.reason != tp.reason ||
            sp.reaction_rounds != tp.reaction_rounds || sp.derived_event_count != tp.derived_event_count) return false;
    }
    return true;
}
inline bool ScalarReceiptCoreEqual(const ActionReceipt& sr, const ActionReceipt& tr) noexcept {
    return sr.error_code == tr.error_code && sr.action_id == tr.action_id && sr.revision == tr.revision &&
        sr.time == tr.time && sr.state == tr.state && sr.effects_applied == tr.effects_applied &&
        sr.reason == tr.reason && sr.reaction_rounds == tr.reaction_rounds &&
        sr.derived_event_count == tr.derived_event_count;
}
inline bool PreservedProfileHistory(const WorldMigrationPlanDocument& p, const WorldCheckpoint& s, const WorldCheckpoint& t) {
    if (!p.profile_evolution || !VersionsCompatible(Context(s), Context(t), p.strategy) ||
        s.entities.size() != t.entities.size() || s.next_identity != t.next_identity ||
        s.next_action_id != t.next_action_id || s.next_event_id != t.next_event_id ||
        s.events.size() != t.events.size() || s.actions.size() != t.actions.size() ||
        s.active_actions.size() != t.active_actions.size() || s.receipts.size() != t.receipts.size()) return false;
    if (p.strategy == WorldMigrationStrategy::SCALAR_VERSION_CHANGE) {
        if (!WorldRuntime::IsScalarCheckpointRepresentation(s) || !WorldRuntime::IsScalarCheckpointRepresentation(t) ||
            s.events != t.events || s.actions != t.actions || s.active_actions != t.active_actions || s.receipts != t.receipts)
            return false;
        auto se = s.entities.begin();
        auto te = t.entities.begin();
        for (; se != s.entities.end(); ++se, ++te)
            if (se->first != te->first || se->second.identity != te->second.identity ||
                !se->second.born.IsAbsent() || !te->second.born.IsAbsent()) return false;
        return s.definition_version != t.definition_version || s.time_domain_version != t.time_domain_version || s == t;
    }
    if (p.strategy == WorldMigrationStrategy::CROSS_PROFILE_SCALAR_TO_RELATIONS) {
        if (!WorldRuntime::IsScalarCheckpointRepresentation(s) || !p.profile_evolution->target_options ||
            WorldRuntime::CheckCheckpoint(t) != Code::SUCCESS ||
            t.profile != WorldRuntimeProfile::RELATIONS || t.schema_version != kRelationsWorldCheckpointSchemaVersion ||
            !t.relations.IsPresent() || !t.branch.IsPresent() ||
            t.branch.Get()->proof_version != kBranchOriginProofVersion || t.branch.Get()->root_address != t.address ||
            !t.branch.Get()->forks.empty() || t.relations.Get()->options != *p.profile_evolution->target_options ||
            !t.relations.Get()->facts.empty() || t.relations.Get()->next_relation_id != 1) return false;
        std::map<RuleId, RuleImplementationSource> old_sources;
        for (const auto& r : p.old_rules) old_sources.emplace(r.rule_id, r.source);
        {
            auto se = s.entities.begin();
            auto te = t.entities.begin();
            for (; se != s.entities.end(); ++se, ++te)
                if (se->first != te->first || se->second.identity != te->second.identity ||
                    !te->second.born.IsValid() || te->second.born.address != t.address ||
                    te->second.born.entity != te->second.identity) return false;
        }
        for (std::size_t i = 0; i < s.events.size(); ++i) {
            const auto& se = s.events[i];
            const auto& te = t.events[i];
            if (se.event_id != te.event_id || se.kind != te.kind || se.address != te.address ||
                se.revision != te.revision || se.time != te.time || se.action_id != te.action_id ||
                se.rule_id != te.rule_id || se.mutation_count != te.mutation_count ||
                se.reaction_rounds != te.reaction_rounds || se.derived_event_count != te.derived_event_count ||
                te.relation_effect_count != 0 || !te.origin.IsValid() || te.origin.address != t.address ||
                te.origin.definition_version < s.definition_version ||
                te.origin.definition_version > t.definition_version ||
                te.origin.time_domain_version < s.time_domain_version ||
                te.origin.time_domain_version > t.time_domain_version) return false;
        }
        {
            auto sa = s.actions.begin();
            auto ta = t.actions.begin();
            for (; sa != s.actions.end(); ++sa, ++ta) {
                if (sa->first != ta->first || !ScalarActionCoreEqual(sa->second, ta->second) ||
                    ta->second.relation_effect_count != 0 || !ta->second.relation_changes.empty() ||
                    !ta->second.relation_contributions.empty()) return false;
                const auto rule = old_sources.find(sa->second.request.rule_id);
                if (rule == old_sources.end() || ta->second.rule_source != rule->second) return false;
                for (const auto& tp : ta->second.phases)
                    if (tp.rule_source != rule->second || tp.relation_effect_count != 0 ||
                        !tp.relation_changes.empty() || !tp.relation_contributions.empty() || !tp.origin.IsValid()) return false;
            }
        }
        {
            auto sa = s.active_actions.begin();
            auto ta = t.active_actions.begin();
            for (; sa != s.active_actions.end(); ++sa, ++ta) {
                const auto rule = old_sources.find(sa->second.request.rule_id);
                if (rule == old_sources.end() || sa->first != ta->first ||
                    sa->second.action_id != ta->second.action_id || sa->second.request != ta->second.request ||
                    sa->second.state != ta->second.state || sa->second.started_revision != ta->second.started_revision ||
                    sa->second.started_time != ta->second.started_time ||
                    sa->second.reservations != ta->second.reservations ||
                    ta->second.rule_source != rule->second || !ta->second.start_origin.IsValid()) return false;
            }
        }
        {
            auto sc = s.receipts.begin();
            auto tc = t.receipts.begin();
            for (; sc != s.receipts.end(); ++sc, ++tc) {
                if (sc->first != tc->first || sc->second.kind != tc->second.kind ||
                    sc->second.request != tc->second.request ||
                    !ScalarReceiptCoreEqual(sc->second.receipt, tc->second.receipt) ||
                    tc->second.receipt.relation_effect_count != 0 || !tc->second.receipt.relation_changes.empty() ||
                    !tc->second.receipt.relation_contributions.empty() || !tc->second.receipt.origin.IsValid()) return false;
                const auto act = s.actions.find(sc->second.receipt.action_id);
                if (act == s.actions.end()) return false;
                const auto rule = old_sources.find(act->second.request.rule_id);
                if (rule == old_sources.end() || tc->second.receipt.rule_source != rule->second) return false;
            }
        }
        return true;
    }
    if (p.strategy == WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR) {
        if (s.profile != WorldRuntimeProfile::RELATIONS || s.schema_version != kRelationsWorldCheckpointSchemaVersion ||
            !s.relations.IsPresent() || !s.branch.IsPresent() ||
            !WorldRuntime::IsScalarCheckpointRepresentation(t)) return false;
        {
            auto se = s.entities.begin();
            auto te = t.entities.begin();
            for (; se != s.entities.end(); ++se, ++te)
                if (se->first != te->first || se->second.identity != te->second.identity ||
                    !se->second.born.IsValid() || !te->second.born.IsAbsent()) return false;
        }
        for (std::size_t i = 0; i < s.events.size(); ++i) {
            const auto& se = s.events[i];
            const auto& te = t.events[i];
            if (se.event_id != te.event_id || se.kind != te.kind || se.address != te.address ||
                se.revision != te.revision || se.time != te.time || se.action_id != te.action_id ||
                se.rule_id != te.rule_id || se.mutation_count != te.mutation_count ||
                se.reaction_rounds != te.reaction_rounds || se.derived_event_count != te.derived_event_count)
                return false;
        }
        {
            auto sa = s.actions.begin();
            auto ta = t.actions.begin();
            for (; sa != s.actions.end(); ++sa, ++ta)
                if (sa->first != ta->first || !ScalarActionCoreEqual(sa->second, ta->second)) return false;
        }
        {
            auto sa = s.active_actions.begin();
            auto ta = t.active_actions.begin();
            for (; sa != s.active_actions.end(); ++sa, ++ta)
                if (sa->first != ta->first || sa->second.action_id != ta->second.action_id ||
                    sa->second.request != ta->second.request || sa->second.state != ta->second.state ||
                    sa->second.started_revision != ta->second.started_revision ||
                    sa->second.started_time != ta->second.started_time ||
                    sa->second.reservations != ta->second.reservations) return false;
        }
        {
            auto sc = s.receipts.begin();
            auto tc = t.receipts.begin();
            for (; sc != s.receipts.end(); ++sc, ++tc)
                if (sc->first != tc->first || sc->second.kind != tc->second.kind ||
                    sc->second.request != tc->second.request ||
                    !ScalarReceiptCoreEqual(sc->second.receipt, tc->second.receipt)) return false;
        }
        return true;
    }
    return false;
}
inline const PropertyValue* ReadField(const WorldCheckpoint& c, const WorldMigrationFieldSelector& selector) noexcept {
    const auto entity = c.entities.find(PersistentIdentity{selector.entity.value});
    if (entity == c.entities.end() || EntityAddress(c, entity->second) != selector.entity.address) return nullptr;
    const auto field = entity->second.fields.find(selector.field_id);
    return field == entity->second.fields.end() ? nullptr : &field->second;
}
inline bool FieldQuery(const WorldCheckpoint& c, const WorldMigrationFieldExpectation& e) noexcept {
    const auto entity = c.entities.find(PersistentIdentity{e.field.entity.value});
    if (entity == c.entities.end() || EntityAddress(c, entity->second) != e.field.entity.address) return false;
    const auto field = entity->second.fields.find(e.field.field_id);
    return e.expected ? field != entity->second.fields.end() && field->second == *e.expected : field == entity->second.fields.end();
}
inline bool BoundPlan(const WorldMigrationPlanDocument& p, const WorldCheckpoint& s, const WorldCheckpoint& t) {
    const auto* declaration = p.declaration_evolution ? &*p.declaration_evolution : nullptr;
    const auto* profile = p.profile_evolution ? &*p.profile_evolution : nullptr;
    const bool ok_history = profile ? PreservedProfileHistory(p, s, t) : PreservedHistoryPair(s, t, declaration != nullptr);
    if (!ok_history || p.source_context != Context(s) || p.target_context != Context(t) ||
        p.entities.size() != s.entities.size()) return false;
    if (declaration && (s.relations.Get()->options != declaration->source_options ||
        t.relations.Get()->options != declaration->target_options)) return false;
    if (profile) {
        if (profile->source_options) {
            if (!s.relations.IsPresent() || s.relations.Get()->options != *profile->source_options) return false;
        } else if (s.relations.IsPresent()) return false;
        if (profile->target_options) {
            if (!t.relations.IsPresent() || t.relations.Get()->options != *profile->target_options) return false;
        } else if (t.relations.IsPresent()) return false;
        if (p.strategy == WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR) {
            const auto& facts = s.relations.Get()->facts;
            if (profile->relation_losses.size() != facts.size()) return false;
            std::size_t idx = 0;
            for (const auto& [identity, fact] : facts) {
                const auto& loss = profile->relation_losses[idx++];
                if (loss.identity != identity || loss.type != fact.spec.type) return false;
            }
        }
    }
    std::set<IssuedEntityIdentity> entities;
    for (const auto& mapping : p.entities) {
        const auto found = s.entities.find(PersistentIdentity{mapping.source.value});
        if (found == s.entities.end() || EntityAddress(s, found->second) != mapping.source.address ||
            !entities.insert(mapping.source).second) return false;
    }
    u64 source_count = 0, target_count = 0;
    for (const auto& [id, e] : s.entities) { (void)id; source_count += e.fields.size(); }
    for (const auto& [id, e] : t.entities) { (void)id; target_count += e.fields.size(); }
    u64 source_rows = 0, target_rows = 0;
    for (const auto& f : p.fields) {
        if (f.source) {
            const auto* value = ReadField(s, *f.source);
            if (!value || *value != *f.source_value) return false;
            ++source_rows;
        }
        if (f.target) {
            const auto* value = ReadField(t, *f.target);
            if (!value || *value != *f.target_value) return false;
            ++target_rows;
        }
    }
    if (source_count != source_rows || target_count != target_rows || p.pending.size() != s.active_actions.size()) return false;
    const auto* exact_policies = declaration ? &declaration->exact_active_policies :
        (profile ? &profile->exact_active_policies : nullptr);
    for (std::size_t i = 0; i < p.pending.size(); ++i) {
        const auto& pending = p.pending[i];
        const auto found = s.active_actions.find(pending.action.value);
        if (found == s.active_actions.end()) return false;
        const auto& active = found->second;
        if (active.action_id != pending.action.value || ActiveAddress(s, active) != pending.action.address ||
            active.state != pending.state || active.started_revision != pending.started_revision ||
            active.started_time != pending.started_time) return false;
        if (s.profile == WorldRuntimeProfile::RELATIONS) {
            if (active.rule_source != pending.rule_source) return false;
        } else if (!active.rule_source.IsAbsent()) return false;
        if (exact_policies && ((*exact_policies)[i].rule_id != active.request.rule_id ||
            (*exact_policies)[i].action != pending.action ||
            (*exact_policies)[i].source != pending.rule_source)) return false;
    }
    if (s.profile == WorldRuntimeProfile::RELATIONS) {
        std::set<WorldMigrationRuleSelector, decltype(&RuleLess)> rules(&RuleLess);
        const auto add_rule = [&rules](RuleId id, const RuleImplementationSource& source) {
            WorldMigrationRuleSelector selector;
            selector.rule_id = id; selector.source = source;
            rules.insert(selector);
        };
        for (const auto& [id, action] : s.actions) {
            (void)id;
            add_rule(action.request.rule_id, action.rule_source);
            for (const auto& phase : action.phases) add_rule(action.request.rule_id, phase.rule_source);
        }
        for (const auto& [id, active] : s.active_actions) { (void)id; add_rule(active.request.rule_id, active.rule_source); }
        for (const auto& [key, cached] : s.receipts) {
            (void)key;
            const auto action = s.actions.find(cached.receipt.action_id);
            if (action == s.actions.end()) return false;
            const auto phase = std::find_if(action->second.phases.begin(), action->second.phases.end(),
                [&cached](const auto& x) { return x.revision == cached.receipt.revision && x.time == cached.receipt.time; });
            if (phase == action->second.phases.end() || phase->rule_source != cached.receipt.rule_source) return false;
            add_rule(action->second.request.rule_id, phase->rule_source);
        }
        if (rules.size() != p.old_rules.size() || !std::equal(rules.begin(), rules.end(), p.old_rules.begin())) return false;
    } else {
        std::set<RuleId> used_ids;
        for (const auto& [id, action] : s.actions) { (void)id; used_ids.insert(action.request.rule_id); }
        for (const auto& [id, active] : s.active_actions) { (void)id; used_ids.insert(active.request.rule_id); }
        for (const auto& [key, cached] : s.receipts) {
            (void)key;
            const auto action = s.actions.find(cached.receipt.action_id);
            if (action == s.actions.end()) return false;
            used_ids.insert(action->second.request.rule_id);
        }
        std::set<RuleId> declared_ids;
        for (const auto& r : p.old_rules) declared_ids.insert(r.rule_id);
        if (declared_ids != used_ids) return false;
    }
    for (const auto& q : p.queries) {
        if (const auto* e = std::get_if<WorldMigrationFieldExpectation>(&q.subject)) {
            if (!FieldQuery(e->boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ? s : t, *e)) return false;
        } else if (std::holds_alternative<WorldMigrationPreservedState>(q.subject)) {
            if (!(profile ? PreservedProfileHistory(p, s, t) : PreservedPair(s, t))) return false;
        } else if (const auto* decl_exp = std::get_if<WorldMigrationDeclarationExpectation>(&q.subject)) {
            const auto& state = decl_exp->boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ? s : t;
            if (!state.relations.IsPresent()) {
                if (decl_exp->expected) return false;
                continue;
            }
            const auto& types = state.relations.Get()->options.types;
            const auto found = types.find(decl_exp->type);
            if (decl_exp->expected ? found == types.end() || *decl_exp->expected != found->second : found != types.end()) return false;
        } else if (const auto* limits_exp = std::get_if<WorldMigrationLimitsExpectation>(&q.subject)) {
            const auto& state = limits_exp->boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ? s : t;
            if (!state.relations.IsPresent() || state.relations.Get()->options.limits != limits_exp->expected) return false;
        }
    }
    return true;
}

} // namespace migration_detail

class WorldMigrationLinkBuilder {
public:
    // 核实际来源及目标首边界；成功只交付关联记录，不执行规则或采用权威状态。
    [[nodiscard]] static ErrorCode Build(const WorldMigrationSource& source, const WorldMigrationSource& target_segment,
        const WorldMigrationPlanDocument& plan, WorldMigrationLink* output,
        std::string* error_message = nullptr, const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        if (output == nullptr) return Fail(kInvalid, "迁移关联输出为空", error_message);
        const auto checked = WorldMigrationPlanCodec::CheckDocument(plan, error_message, options);
        if (checked != Code::SUCCESS) return checked;
        try {
            WorldMigrationLink candidate;
            candidate.payload_ = std::make_unique<WorldMigrationLink::Payload>();
            auto& payload = *candidate.payload_;
            auto& d = payload.document;
            if (!source.HasValue() || !target_segment.HasValue() || !target_segment.FirstFrame())
                return Fail(kBinding, "迁移关联缺实际来源或目标日志段", error_message);
            d.source.key = plan.source_key;
            d.source.descriptor = *source.Describe();
            if (source.FirstFrame()) d.source.frames = WorldMigrationJournalBindings{
                CaptureFrame(*source.FirstFrame()), CaptureFrame(*source.LastFrame())};
            d.target.key = plan.target_key;
            WorldCheckpoint first;
            const auto decoded = WorldCheckpointCodec::Decode(target_segment.FirstFrame()->checkpoint_bytes, &first, error_message);
            // 封闭来源已验收全部原帧；同所有者调用中的再次解码仅为独立首边界副本。
            if (decoded != Code::SUCCESS)
                return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "已验收目标首边界复制准备失败", error_message);
            d.target.context = Context(first);
            d.target.first = CaptureFrame(*target_segment.FirstFrame());
            d.plan = plan;
            if (!LinkShape(d) || !BoundPlan(d.plan, *source.Checkpoint(), first))
                return Fail(kBinding, "迁移计划与实际来源、目标首边界或保留状态不符", error_message);
            const auto encoded = WorldMigrationPlanCodec::Encode(plan, &payload.plan_bytes, error_message, options);
            if (encoded != Code::SUCCESS) return encoded;
            d.plan_bytes = payload.plan_bytes.size(); d.plan_sha256 = SHA256::Hash(payload.plan_bytes);
            Writer measure(options);
            if (!Source(measure, d.source) || !Target(measure, d.target) || !measure.Atom(d.plan_bytes) ||
                !Digest(measure, d.plan_sha256) || !measure.Raw(payload.plan_bytes))
                return Fail(measure.Error(), "迁移关联超过完整载荷额度", error_message);
            output->Swap(candidate);
            return Code::SUCCESS;
        } catch (...) { return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "迁移关联绑定准备失败", error_message); }
    }
    [[nodiscard]] static ErrorCode CheckBinding(const WorldMigrationLink& link,
        const WorldMigrationSource& source, const WorldMigrationSource& target_segment,
        std::string* error_message = nullptr, const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        if (!link.HasValue()) return Fail(kInvalid, "迁移关联为空", error_message);
        WorldMigrationLink actual;
        const auto built = Build(source, target_segment, link.Describe()->plan, &actual, error_message, options);
        if (built != Code::SUCCESS) return built;
        return *actual.Describe() == *link.Describe() && std::equal(actual.PlanBytes().begin(), actual.PlanBytes().end(),
            link.PlanBytes().begin(), link.PlanBytes().end()) ? Code::SUCCESS :
            Fail(kBinding, "迁移关联原字节或首帧与实际输入不符", error_message);
    }
};

class WorldMigrationLinkCodec {
public:
    [[nodiscard]] static ErrorCode Encode(const WorldMigrationLink& input, std::vector<u8>* output,
        std::string* error_message = nullptr, const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        if (output == nullptr || !input.HasValue()) return Fail(kInvalid, "迁移关联或字节输出为空", error_message);
        if (!OptionsValid(options)) return Fail(kCapacity, "迁移关联编解码额度无效", error_message);
        try {
            const auto& d = *input.Describe();
            const auto checked = WorldMigrationPlanCodec::CheckDocument(d.plan, error_message, options);
            if (checked != Code::SUCCESS) return checked;
            if (!LinkShape(d) || d.plan_bytes != input.PlanBytes().size() || d.plan_sha256 != SHA256::Hash(input.PlanBytes()))
                return Fail(kInvalid, "迁移关联结构或原计划字节不符", error_message);
            Writer measure(options);
            if (!Source(measure, d.source) || !Target(measure, d.target) || !measure.Atom(d.plan_bytes) ||
                !Digest(measure, d.plan_sha256) || !measure.Raw(input.PlanBytes()))
                return Fail(measure.Error(), "迁移关联超过完整载荷额度", error_message);
            std::vector<u8> payload(0);
            payload.reserve(static_cast<std::size_t>(measure.Size()));
            Writer writer(options, &payload);
            if (!Source(writer, d.source) || !Target(writer, d.target) || !writer.Atom(d.plan_bytes) ||
                !Digest(writer, d.plan_sha256) || !writer.Raw(input.PlanBytes()) || writer.Size() != measure.Size())
                return Fail(writer.Error() == Code::SUCCESS ? kInvalid : writer.Error(), "迁移关联编码失败", error_message);
            std::vector<u8> candidate(0);
            candidate.reserve(payload.size() + static_cast<std::size_t>(kWorldMigrationLinkHeaderBytes));
            // 外头不属于payload额度；总尺寸已由OptionsValid和完整计量约束。
            const auto put = [&candidate](u64 n, unsigned width) {
                for (unsigned i = 0; i < width; ++i) candidate.push_back(static_cast<u8>(n >> (i * 8)));
            };
            put(kWorldMigrationLinkMagic, 4); put(d.plan.schema_version, 4);
            put(payload.size(), 8); put(FNV(payload), 8);
            candidate.insert(candidate.end(), payload.begin(), payload.end());
            output->swap(candidate);
            return Code::SUCCESS;
        } catch (...) { return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "迁移关联编码准备失败", error_message); }
    }
    // 解码只保留记录声明和实际嵌入计划字节；实际使用必须再次CheckBinding。
    [[nodiscard]] static ErrorCode Decode(std::span<const u8> input, WorldMigrationLink* output,
        std::string* error_message = nullptr, const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        if (output == nullptr) return Fail(kInvalid, "迁移关联输出为空", error_message);
        if (!OptionsValid(options)) return Fail(kCapacity, "迁移关联编解码额度无效", error_message);
        if (input.size() < kWorldMigrationLinkHeaderBytes) return Fail(kInvalid, "迁移关联外头不完整", error_message);
        Reader header(input.first(kWorldMigrationLinkHeaderBytes), options);
        u32 magic = 0, schema = 0; u64 length = 0, checksum = 0;
        if (!header.Atom(magic) || !header.Atom(schema) || !header.Atom(length) || !header.Atom(checksum) || magic != kWorldMigrationLinkMagic)
            return Fail(kInvalid, "迁移关联魔数或外头无效", error_message);
        if (schema != kWorldMigrationLinkSchemaVersion &&
            schema != kWorldMigrationDeclarationLinkSchemaVersion &&
            schema != kWorldMigrationExtendedLinkSchemaVersion)
            return Fail(kVersion, "迁移关联版本未支持", error_message);
        if (length > options.max_payload_bytes) return Fail(kCapacity, "迁移关联超过载荷额度", error_message);
        if (length != input.size() - kWorldMigrationLinkHeaderBytes || checksum != FNV(input.subspan(kWorldMigrationLinkHeaderBytes)))
            return Fail(kInvalid, "迁移关联实际长度或校验值不符", error_message);
        try {
            WorldMigrationLink candidate;
            candidate.payload_ = std::make_unique<WorldMigrationLink::Payload>();
            auto& payload = *candidate.payload_;
            auto& d = payload.document;
            Reader reader(input.subspan(kWorldMigrationLinkHeaderBytes), options);
            if (!Source(reader, d.source) || !Target(reader, d.target) || !reader.Atom(d.plan_bytes) || !Digest(reader, d.plan_sha256))
                return Fail(reader.Error(), "迁移关联来源、目标或计划头不完整", error_message);
            std::span<const u8> raw;
            if (!reader.Slice(d.plan_bytes, &raw) || reader.Remaining() != 0 || d.plan_sha256 != SHA256::Hash(raw))
                return Fail(kInvalid, "迁移关联原计划长度、摘要或尾部不符", error_message);
            Reader plan_header(raw, options);
            u32 plan_schema = 0;
            if (!plan_header.Atom(plan_schema)) return Fail(kInvalid, "迁移关联内计划版本缺失", error_message);
            if (plan_schema != schema) return Fail(kVersion, "迁移关联与计划版本错配", error_message);
            Reader plan_reader(raw, options);
            if (!Plan(plan_reader, d.plan)) return Fail(plan_reader.Error(), "迁移关联内计划布局或版本无效", error_message);
            if (plan_reader.Remaining() != 0 || !CheckPlan(d.plan) || !LinkShape(d))
                return Fail(kInvalid, "迁移关联内计划、冗余绑定或引用不一致", error_message);
            payload.plan_bytes.assign(raw.begin(), raw.end());
            output->Swap(candidate);
            return Code::SUCCESS;
        } catch (...) { return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "迁移关联解码准备失败", error_message); }
    }
};

} // namespace worldloom::kernel
