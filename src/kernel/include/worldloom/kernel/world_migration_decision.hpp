#pragma once

#include <worldloom/kernel/world_migration.hpp>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <variant>
#include <vector>

namespace worldloom::kernel {

inline constexpr u32 kWorldMigrationDecisionSchemaVersion = 1;
inline constexpr u32 kWorldMigrationDeclarationDecisionSchemaVersion = 2;
inline constexpr u32 kWorldMigrationExtendedDecisionSchemaVersion = 3;
inline constexpr u32 kWorldMigrationDecisionMagic = 0x31444D57;
inline constexpr u64 kWorldMigrationDecisionHeaderBytes = 24;

enum class WorldMigrationDecisionOutcome : u8 {
    APPROVE_FIXED_PLAN = 1,
    REJECT_FIXED_PLAN = 2
};

struct WorldMigrationDecisionSourceField {
    ~WorldMigrationDecisionSourceField() = default;
    WorldMigrationFieldSelector field;
    std::optional<PropertyValue> expected;
    [[nodiscard]] bool operator==(const WorldMigrationDecisionSourceField&) const = default;
};

struct WorldMigrationDecisionPreservedBoundary {
    [[nodiscard]] bool operator==(const WorldMigrationDecisionPreservedBoundary&) const = default;
};

struct WorldMigrationDecisionDeclarationPreservedBoundary {
    [[nodiscard]] bool operator==(const WorldMigrationDecisionDeclarationPreservedBoundary&) const = default;
};

using WorldMigrationDecisionCondition = std::variant<
    WorldMigrationDecisionSourceField, WorldMigrationDecisionPreservedBoundary,
    WorldMigrationDecisionDeclarationPreservedBoundary>;

struct WorldMigrationDecisionDocument {
    ~WorldMigrationDecisionDocument() = default;
    u32 schema_version = kWorldMigrationDecisionSchemaVersion;
    WorldMigrationNamedKey key;
    u64 version = 0;
    WorldMigrationNamedKey plan_key;
    u64 plan_version = 0;
    SHA256::Digest plan_scope_sha256;
    WorldMigrationBoundaryContext source_context, target_context;
    WorldMigrationManualItem item;
    WorldMigrationDecisionOutcome outcome = WorldMigrationDecisionOutcome::REJECT_FIXED_PLAN;
    // 空集合仅表示无额外谓词；仍核完整决定字节、固定计划/项目、实际边界及明确批准。
    std::vector<WorldMigrationDecisionCondition> conditions = std::vector<WorldMigrationDecisionCondition>(0);
    u32 plan_schema_version = kWorldMigrationPlanSchemaVersion;
    u32 scope_policy_version = 1;
    [[nodiscard]] bool operator==(const WorldMigrationDecisionDocument&) const = default;
};

class WorldMigrationDecisionCodec;

class WorldMigrationDecision {
public:
    WorldMigrationDecision() noexcept = default;
    ~WorldMigrationDecision() = default;
    WorldMigrationDecision(const WorldMigrationDecision&) = delete;
    WorldMigrationDecision& operator=(const WorldMigrationDecision&) = delete;
    [[nodiscard]] bool HasValue() const noexcept { return document_ != nullptr; }
    [[nodiscard]] const WorldMigrationDecisionDocument* Describe() const noexcept { return document_.get(); }
    void Swap(WorldMigrationDecision& other) noexcept { document_.swap(other.document_); }
private:
    std::unique_ptr<WorldMigrationDecisionDocument> document_;
    friend class WorldMigrationDecisionCodec;
};

namespace migration_decision_detail {

inline bool VersionPair(const WorldMigrationDecisionDocument& document) noexcept {
    return (document.schema_version == kWorldMigrationDecisionSchemaVersion &&
        document.plan_schema_version == kWorldMigrationPlanSchemaVersion && document.scope_policy_version == 1) ||
        (document.schema_version == kWorldMigrationDeclarationDecisionSchemaVersion &&
        document.plan_schema_version == kWorldMigrationDeclarationPlanSchemaVersion && document.scope_policy_version == 2) ||
        (document.schema_version == kWorldMigrationExtendedDecisionSchemaVersion &&
        document.plan_schema_version == kWorldMigrationExtendedPlanSchemaVersion && document.scope_policy_version == 3);
}

inline bool SupportedPlan(const WorldMigrationPlanDocument& plan) noexcept {
    return (plan.schema_version == kWorldMigrationPlanSchemaVersion &&
        plan.strategy == WorldMigrationStrategy::REL_VERSION_CHANGE) ||
        (plan.schema_version == kWorldMigrationDeclarationPlanSchemaVersion &&
        plan.strategy == WorldMigrationStrategy::REL_DECLARATION_EVOLUTION) ||
        (plan.schema_version == kWorldMigrationExtendedPlanSchemaVersion &&
        migration_detail::IsExtendedStrategy(plan.strategy));
}

inline bool ConditionLess(const WorldMigrationDecisionCondition& a,
    const WorldMigrationDecisionCondition& b) noexcept {
    if (a.index() != b.index()) return a.index() < b.index();
    return a.index() == 0 && std::get<0>(a).field < std::get<0>(b).field;
}

inline bool ValidItem(const WorldMigrationManualItem& item) noexcept {
    using namespace migration_detail;
    if (!ValidKey(item.key) || !ValidKey(item.responsible_role) || item.decision || item.reason.empty() ||
        !Description(item.reason) || item.subject.valueless_by_exception() ||
        static_cast<u8>(item.reason_kind) < 1 || static_cast<u8>(item.reason_kind) > 4) return false;
    switch (item.subject.index()) {
        case 0: return std::get<0>(item.subject).IsValid();
        case 1: return std::get<1>(item.subject).entity.IsValid();
        case 2: return std::get<2>(item.subject).IsValid();
        case 3: return std::get<3>(item.subject).rule_id != 0 &&
            (std::get<3>(item.subject).source.IsValid() || std::get<3>(item.subject).source.IsAbsent());
        default: return false;
    }
}

inline bool Shape(const WorldMigrationDecisionDocument& document) noexcept {
    using namespace migration_detail;
    if (!ValidKey(document.key) || !ValidKey(document.plan_key) || document.version == 0 || document.plan_version == 0 ||
        !ValidItem(document.item) ||
        (document.outcome != WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN &&
         document.outcome != WorldMigrationDecisionOutcome::REJECT_FIXED_PLAN) ||
        !Ordered(document.conditions, ConditionLess)) return false;
    if (document.schema_version == kWorldMigrationExtendedDecisionSchemaVersion) {
        const auto s_prof = document.source_context.profile;
        const auto t_prof = document.target_context.profile;
        WorldMigrationStrategy inferred = WorldMigrationStrategy::SCALAR_VERSION_CHANGE;
        if (s_prof == WorldRuntimeProfile::SCALAR && t_prof == WorldRuntimeProfile::SCALAR)
            inferred = WorldMigrationStrategy::SCALAR_VERSION_CHANGE;
        else if (s_prof == WorldRuntimeProfile::SCALAR && t_prof == WorldRuntimeProfile::RELATIONS)
            inferred = WorldMigrationStrategy::CROSS_PROFILE_SCALAR_TO_RELATIONS;
        else if (s_prof == WorldRuntimeProfile::RELATIONS && t_prof == WorldRuntimeProfile::SCALAR)
            inferred = WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR;
        else return false;
        if (!VersionsCompatible(document.source_context, document.target_context, inferred)) return false;
        if (inferred != WorldMigrationStrategy::SCALAR_VERSION_CHANGE && document.item.subject.index() == 3 &&
            !std::get<3>(document.item.subject).source.IsValid()) return false;
    } else {
        if (!VersionsCompatible(document.source_context, document.target_context)) return false;
        if (document.item.subject.index() == 3 && !std::get<3>(document.item.subject).source.IsValid()) return false;
    }
    if (document.schema_version == kWorldMigrationDeclarationDecisionSchemaVersion &&
        (document.source_context.schema_version != kRelationsWorldCheckpointSchemaVersion ||
         document.target_context.schema_version != kRelationsWorldCheckpointSchemaVersion ||
         document.target_context.definition_version <= document.source_context.definition_version)) return false;
    for (const auto& condition : document.conditions) {
        if (condition.valueless_by_exception()) return false;
        if (const auto* field = std::get_if<WorldMigrationDecisionSourceField>(&condition)) {
            if (!field->field.entity.IsValid() || (field->expected && !ValidValue(*field->expected))) return false;
        }
    }
    return true;
}

template<class Archive, class Document>
bool Payload(Archive& archive, Document& document, u32 outer_schema = 0) {
    using namespace migration_detail;
    if (!archive.Atom(document.schema_version)) return false;
    if ((document.schema_version != kWorldMigrationDecisionSchemaVersion &&
         document.schema_version != kWorldMigrationDeclarationDecisionSchemaVersion &&
         document.schema_version != kWorldMigrationExtendedDecisionSchemaVersion) ||
        (outer_schema != 0 && document.schema_version != outer_schema)) return archive.Reject(kVersion);
    const bool declaration = document.schema_version == kWorldMigrationDeclarationDecisionSchemaVersion;
    const bool extended = document.schema_version == kWorldMigrationExtendedDecisionSchemaVersion;
    if ((declaration || extended) && (!archive.Atom(document.plan_schema_version) ||
        !archive.Atom(document.scope_policy_version))) return false;
    if (!VersionPair(document)) return archive.Reject(kVersion);
    if (!Key(archive, document.key) || !archive.Atom(document.version) ||
        !Key(archive, document.plan_key) || !archive.Atom(document.plan_version) ||
        !Digest(archive, document.plan_scope_sha256) || !Boundary(archive, document.source_context) ||
        !Boundary(archive, document.target_context) || !Manual(archive, document.item) ||
        !Enum(archive, document.outcome)) return false;
    // 保留边界条件只占种类字节；字段条件继续核完整选择器、presence和值。
    return Array(archive, document.conditions, 1, [declaration](auto& ar, auto& condition) {
        if (condition.valueless_by_exception()) return ar.Reject(kInvalid);
        u8 kind = static_cast<u8>(condition.index() + 1);
        if (!ar.Atom(kind) || kind < 1 || kind > (declaration ? 3 : 2)) return ar.Reject(kInvalid);
        if constexpr (std::decay_t<decltype(ar)>::kRead) {
            if (kind == 1) condition.template emplace<0>();
            else if (kind == 2) condition.template emplace<1>();
            else condition.template emplace<2>();
        }
        if (kind != 1) return true;
        auto& field = std::get<0>(condition);
        return Selector(ar, field.field) &&
            Optional(ar, field.expected, [](auto& inner, auto& value) { return Value(inner, value); });
    });
}

} // namespace migration_decision_detail

// 诊断可空；非空存储须独立于所有输入和旧输出，诊断分配失败允许传播。
class WorldMigrationDecisionCodec {
public:
    // 全部决定引用排除后规范编码；同逻辑决定引用的执行规范摘要归零，键和版本仍保留。
    [[nodiscard]] static ErrorCode ComputePlanScope(const WorldMigrationPlanDocument& plan,
        SHA256::Digest* output, std::string* error_message = nullptr,
        const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        if (output == nullptr) return Fail(kInvalid, "迁移决定范围输出为空", error_message);
        const auto checked = WorldMigrationPlanCodec::CheckDocument(plan, error_message, options);
        if (checked != Code::SUCCESS) return checked;
        if (!migration_decision_detail::SupportedPlan(plan))
            return Fail(kVersion, "迁移决定范围版本未支持", error_message);
        try {
            using LogicalReference = std::tuple<u32, std::string_view, std::string_view, u64>;
            const auto logical = [](const WorldMigrationReference& reference) -> LogicalReference {
                return {reference.key.naming_version, reference.key.scope, reference.key.name, reference.version};
            };
            std::set<LogicalReference> decisions;
            for (const auto& item : plan.manual_items) if (item.decision) decisions.insert(logical(*item.decision));
            WorldMigrationPlanDocument projection(plan);
            for (auto& item : projection.manual_items) item.decision.reset();
            const auto clear_alias = [&decisions, &logical](WorldMigrationReference& reference) {
                if (decisions.contains(logical(reference))) reference.spec_sha256 = SHA256::Digest{};
            };
            clear_alias(projection.converter); clear_alias(projection.recovery);
            for (auto& field : projection.fields) {
                if (field.converter) clear_alias(*field.converter);
                if (field.inverse_converter) clear_alias(*field.inverse_converter);
            }
            for (auto& query : projection.queries) clear_alias(query.reference);
            std::vector<u8> bytes(0);
            const auto encoded = WorldMigrationPlanCodec::Encode(projection, &bytes, error_message, options);
            if (encoded != Code::SUCCESS) return encoded;
            const auto digest = SHA256::Hash(bytes);
            *output = digest;
            return Code::SUCCESS;
        } catch (...) { return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "迁移决定范围准备失败", error_message); }
    }

    [[nodiscard]] static ErrorCode CheckDocument(const WorldMigrationDecisionDocument& input,
        std::string* error_message = nullptr, const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        if (!OptionsValid(options) || input.conditions.size() > options.max_total_entries - 1)
            return Fail(kCapacity, "迁移决定额度无效或条目超限", error_message);
        try {
            Writer measure(options);
            if (!migration_decision_detail::Payload(measure, input))
                return Fail(measure.Error(), "迁移决定布局或计量无效", error_message);
            if (!migration_decision_detail::Shape(input))
                return Fail(kInvalid, "迁移决定对象、条件或版本引用无效", error_message);
            return Code::SUCCESS;
        } catch (...) { return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "迁移决定校验准备失败", error_message); }
    }

    [[nodiscard]] static ErrorCode Encode(const WorldMigrationDecisionDocument& input,
        std::vector<u8>* output, std::string* error_message = nullptr,
        const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        if (output == nullptr) return Fail(kInvalid, "迁移决定字节输出为空", error_message);
        const auto checked = CheckDocument(input, error_message, options);
        if (checked != Code::SUCCESS) return checked;
        try {
            Writer measure(options);
            if (!migration_decision_detail::Payload(measure, input)) return Fail(measure.Error(), "迁移决定计量失败", error_message);
            std::vector<u8> payload(0);
            payload.reserve(static_cast<std::size_t>(measure.Size()));
            Writer writer(options, &payload);
            if (!migration_decision_detail::Payload(writer, input) || writer.Size() != measure.Size())
                return Fail(writer.Error() == Code::SUCCESS ? kInvalid : writer.Error(), "迁移决定编码长度不符", error_message);
            std::vector<u8> candidate(0);
            candidate.reserve(payload.size() + static_cast<std::size_t>(kWorldMigrationDecisionHeaderBytes));
            const auto put = [&candidate](u64 value, unsigned width) {
                for (unsigned i = 0; i < width; ++i) candidate.push_back(static_cast<u8>(value >> (i * 8)));
            };
            put(kWorldMigrationDecisionMagic, 4); put(input.schema_version, 4);
            put(payload.size(), 8); put(FNV(payload), 8);
            candidate.insert(candidate.end(), payload.begin(), payload.end());
            output->swap(candidate);
            return Code::SUCCESS;
        } catch (...) { return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "迁移决定编码准备失败", error_message); }
    }

    [[nodiscard]] static ErrorCode Decode(std::span<const u8> input,
        WorldMigrationDecision* output, std::string* error_message = nullptr,
        const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        if (output == nullptr) return Fail(kInvalid, "迁移决定输出为空", error_message);
        if (!OptionsValid(options)) return Fail(kCapacity, "迁移决定编解码额度无效", error_message);
        if (input.size() < kWorldMigrationDecisionHeaderBytes) return Fail(kInvalid, "迁移决定外头不完整", error_message);
        Reader header(input.first(kWorldMigrationDecisionHeaderBytes), options);
        u32 magic = 0, schema = 0; u64 length = 0, checksum = 0;
        if (!header.Atom(magic) || !header.Atom(schema) || !header.Atom(length) || !header.Atom(checksum) ||
            magic != kWorldMigrationDecisionMagic) return Fail(kInvalid, "迁移决定魔数或外头无效", error_message);
        if (schema != kWorldMigrationDecisionSchemaVersion &&
            schema != kWorldMigrationDeclarationDecisionSchemaVersion &&
            schema != kWorldMigrationExtendedDecisionSchemaVersion)
            return Fail(kVersion, "迁移决定版本未支持", error_message);
        if (length > options.max_payload_bytes) return Fail(kCapacity, "迁移决定超过载荷额度", error_message);
        const auto raw = input.subspan(kWorldMigrationDecisionHeaderBytes);
        if (length != raw.size() || checksum != FNV(raw)) return Fail(kInvalid, "迁移决定长度或校验值不符", error_message);
        try {
            WorldMigrationDecision candidate;
            candidate.document_ = std::make_unique<WorldMigrationDecisionDocument>();
            // 完整item固定占一条，剩余额度在条件reserve之前扣除。
            auto condition_options = options;
            --condition_options.max_total_entries;
            Reader reader(raw, condition_options);
            if (!migration_decision_detail::Payload(reader, *candidate.document_, schema))
                return Fail(reader.Error(), "迁移决定载荷、条件或版本无效", error_message);
            if (reader.Remaining() != 0 || !migration_decision_detail::Shape(*candidate.document_))
                return Fail(kInvalid, "迁移决定尾部或内容无效", error_message);
            output->Swap(candidate);
            return Code::SUCCESS;
        } catch (...) { return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "迁移决定解码准备失败", error_message); }
    }

    [[nodiscard]] static ErrorCode CheckApplicability(const WorldMigrationDecisionDocument& decision,
        const WorldMigrationPlanDocument& plan, const WorldMigrationManualItem& item,
        const WorldCheckpoint& source, const WorldCheckpoint& target,
        std::string* error_message = nullptr, const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        const auto checked = CheckDocument(decision, error_message, options);
        if (checked != Code::SUCCESS) return checked;
        const auto plan_checked = WorldMigrationPlanCodec::CheckDocument(plan, error_message, options);
        if (plan_checked != Code::SUCCESS) return plan_checked;
        if (!migration_decision_detail::SupportedPlan(plan) || decision.plan_schema_version != plan.schema_version)
            return Fail(kVersion, "迁移决定适用版本未支持", error_message);
        try {
            const auto found = std::lower_bound(plan.manual_items.begin(), plan.manual_items.end(), item.key,
                [](const auto& value, const auto& key) { return KeyLess(value.key, key); });
            if (found == plan.manual_items.end() || *found != item || !item.decision ||
                item.decision->key != decision.key || item.decision->version != decision.version ||
                decision.plan_key != plan.key || decision.plan_version != plan.version ||
                decision.source_context != plan.source_context || decision.target_context != plan.target_context)
                return Fail(kBinding, "迁移决定与指定计划或项目不符", error_message);
            WorldMigrationManualItem subject(item);
            subject.decision.reset();
            if (decision.item != subject) return Fail(kBinding, "迁移决定对象、角色或原因不符", error_message);
            SHA256::Digest scope;
            const auto scoped = ComputePlanScope(plan, &scope, error_message, options);
            if (scoped != Code::SUCCESS) return scoped;
            if (scope != decision.plan_scope_sha256) return Fail(kBinding, "迁移决定范围摘要不符", error_message);
            std::vector<u8> canonical(0);
            const auto encoded = Encode(decision, &canonical, error_message, options);
            if (encoded != Code::SUCCESS) return encoded;
            if (SHA256::Hash(canonical) != item.decision->spec_sha256)
                return Fail(kBinding, "迁移决定规范字节摘要不符", error_message);
            const auto source_checked = WorldRuntime::CheckCheckpoint(source, error_message);
            if (source_checked != Code::SUCCESS) return source_checked;
            const auto target_checked = WorldRuntime::CheckCheckpoint(target, error_message);
            if (target_checked != Code::SUCCESS) return target_checked;
            if (!BoundPlan(plan, source, target)) return Fail(kBinding, "迁移决定实际边界与计划不符", error_message);
            if (decision.outcome != WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN)
                return Fail(kInvalid, "迁移决定拒绝指定计划", error_message);
            for (const auto& condition : decision.conditions) {
                if (const auto* field = std::get_if<WorldMigrationDecisionSourceField>(&condition)) {
                    WorldMigrationFieldExpectation expected;
                    expected.boundary = WorldMigrationQueryBoundary::SOURCE_CAPTURE;
                    expected.field = field->field;
                    expected.expected = field->expected;
                    if (!FieldQuery(source, expected)) return Fail(kBinding, "迁移决定来源字段条件未满足", error_message);
                } else if (std::holds_alternative<WorldMigrationDecisionDeclarationPreservedBoundary>(condition)) {
                    if (!plan.declaration_evolution || !PreservedHistoryPair(source, target, true) ||
                        !DeclarationOptionsPreserved(source.relations.Get()->options, target.relations.Get()->options))
                        return Fail(kBinding, "迁移决定声明保留边界条件未满足", error_message);
                } else if (!(plan.profile_evolution ? PreservedProfileHistory(plan, source, target) : PreservedPair(source, target)))
                    return Fail(kBinding, "迁移决定保留边界条件未满足", error_message);
            }
            return Code::SUCCESS;
        } catch (...) { return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "迁移决定适用检查准备失败", error_message); }
    }

    // 原决定完整字节的SHA进入计划引用；格式解码和适用条件均须实际通过。
    [[nodiscard]] static ErrorCode CheckBinding(std::span<const u8> actual_bytes,
        const WorldMigrationPlanDocument& plan, const WorldMigrationManualItem& item,
        const WorldCheckpoint& source, const WorldCheckpoint& target,
        std::string* error_message = nullptr, const WorldMigrationCodecOptions& options = {}) {
        using namespace migration_detail;
        WorldMigrationDecision decoded;
        const auto read = Decode(actual_bytes, &decoded, error_message, options);
        if (read != Code::SUCCESS) return read;
        if (!item.decision || SHA256::Hash(actual_bytes) != item.decision->spec_sha256)
            return Fail(kBinding, "迁移决定实际字节与引用摘要不符", error_message);
        return CheckApplicability(*decoded.Describe(), plan, item, source, target, error_message, options);
    }
};

} // namespace worldloom::kernel
