#pragma once

#include <worldloom/kernel/world_values.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace worldloom::kernel {

inline constexpr u64 kRelationMaxCollectionItems = 1'000'000;
inline constexpr u64 kRelationMaxTextBytes = 16ull * 1024ull * 1024ull;
inline constexpr u64 kRelationMaxLogicalPayloadBytes = 256ull * 1024ull * 1024ull;

struct RelationIdentity {
    u64 value = 0;
    [[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0; }
    constexpr auto operator<=>(const RelationIdentity&) const noexcept = default;
};

struct RelationTypeKey {
    u64 type_id = 0;
    u64 version = 0;
    [[nodiscard]] constexpr bool IsValid() const noexcept { return type_id != 0 && version != 0; }
    constexpr auto operator<=>(const RelationTypeKey&) const noexcept = default;
};

// 来源标记由调用者提供，包内容字节由加载器校验。
struct RelationDefinitionSource {
    ~RelationDefinitionSource() = default;
    std::string id = std::string(0, '\0');
    u64 version = 0;
    u64 content_fingerprint = 0;
    [[nodiscard]] bool operator==(const RelationDefinitionSource&) const = default;
    void Swap(RelationDefinitionSource& other) noexcept {
        id.swap(other.id);
        std::swap(version, other.version);
        std::swap(content_fingerprint, other.content_fingerprint);
    }
};

struct RelationRoleDefinition {
    ~RelationRoleDefinition() = default;
    u64 role_id = 0;
    std::string meaning = std::string(0, '\0');
    u32 min_count = 0;
    u32 max_count = 1;
    bool unique = false;
    [[nodiscard]] bool operator==(const RelationRoleDefinition&) const = default;
};

struct RelationAttributeDefinition {
    ~RelationAttributeDefinition() = default;
    u32 attribute_id = 0;
    PropertyValueKind kind = PropertyValueKind::NONE;
    bool required = false;
    std::string meaning = std::string(0, '\0');
    std::string unit = std::string(0, '\0');
    [[nodiscard]] bool operator==(const RelationAttributeDefinition&) const = default;
};

struct RelationTypeDefinition {
    ~RelationTypeDefinition() = default;
    RelationTypeKey key{};
    std::string meaning = std::string(0, '\0');
    RelationDefinitionSource source{};
    std::vector<RelationRoleDefinition> roles = std::vector<RelationRoleDefinition>(0);
    std::map<u32, RelationAttributeDefinition> attributes;
    bool allow_entity_across_roles = false;
    [[nodiscard]] bool operator==(const RelationTypeDefinition&) const = default;
};

struct RelationLimits {
    ~RelationLimits() = default;
    u32 schema_version = 1;
    RelationDefinitionSource source{};
    u32 max_type_declarations = 64;
    u32 max_roles_per_type = 16;
    u32 max_facts = 256;
    u32 max_endpoints_per_fact = 16;
    u32 max_attributes_per_fact = 64;
    u32 max_effects_per_settlement = 64;
    [[nodiscard]] bool operator==(const RelationLimits&) const = default;
    void Swap(RelationLimits& other) noexcept {
        std::swap(schema_version, other.schema_version);
        source.Swap(other.source);
        std::swap(max_type_declarations, other.max_type_declarations);
        std::swap(max_roles_per_type, other.max_roles_per_type);
        std::swap(max_facts, other.max_facts);
        std::swap(max_endpoints_per_fact, other.max_endpoints_per_fact);
        std::swap(max_attributes_per_fact, other.max_attributes_per_fact);
        std::swap(max_effects_per_settlement, other.max_effects_per_settlement);
    }
};

struct RelationOptions {
    ~RelationOptions() = default;
    RelationLimits limits{};
    std::map<RelationTypeKey, RelationTypeDefinition> types;
    [[nodiscard]] bool operator==(const RelationOptions&) const = default;
    void Swap(RelationOptions& other) noexcept {
        limits.Swap(other.limits);
        types.swap(other.types);
    }
};

struct RelationEndpoint {
    u64 role_id = 0;
    PersistentIdentity entity{};
    constexpr auto operator<=>(const RelationEndpoint&) const noexcept = default;
};

struct RelationFactSpec {
    ~RelationFactSpec() = default;
    RelationTypeKey type{};
    std::vector<RelationEndpoint> endpoints = std::vector<RelationEndpoint>(0);
    std::map<u32, PropertyValue> attributes;
    WorldTime begin = 0;
    std::optional<WorldTime> planned_end;
    [[nodiscard]] bool operator==(const RelationFactSpec&) const = default;
};

struct RelationSettlement {
    WorldAddress address{};
    Revision revision = 0;
    WorldTime time = 0;
    ActionId action_id = 0;
    RuleId rule_id = 0;
    constexpr auto operator<=>(const RelationSettlement&) const noexcept = default;
};

struct RelationFact {
    ~RelationFact() = default;
    RelationFactSpec spec{};
    RelationSettlement created{};
    std::optional<RelationSettlement> closed;
    [[nodiscard]] bool operator==(const RelationFact&) const = default;
    [[nodiscard]] bool IsCancelled() const noexcept {
        return closed.has_value() && closed->time <= spec.begin;
    }
};

struct RelationState {
    // 拥有型聚合抑制隐式 noexcept 移动，rvalue 交付复制且不消费来源。
    ~RelationState() = default;
    RelationOptions options{};
    std::map<RelationIdentity, RelationFact> facts;
    u64 next_relation_id = 1;
    [[nodiscard]] bool operator==(const RelationState&) const = default;
    void Swap(RelationState& other) noexcept {
        options.Swap(other.options);
        facts.swap(other.facts);
        std::swap(next_relation_id, other.next_relation_id);
    }
};

enum class RelationEffectKind : u8 { CREATE = 1, CLOSE = 2 };

struct RelationEffect {
    ~RelationEffect() = default;
    RelationEffectKind kind = RelationEffectKind::CREATE;
    RelationIdentity identity{};
    RelationFactSpec spec{};
    [[nodiscard]] bool operator==(const RelationEffect&) const = default;
};

enum class RelationQueryStatus : u8 { UNSUPPORTED = 0, NOT_FOUND = 1, INACTIVE = 2, ACTIVE = 3 };

struct RelationQueryResult {
    ~RelationQueryResult() = default;
    RelationQueryStatus status = RelationQueryStatus::UNSUPPORTED;
    RelationIdentity identity{};
    std::optional<RelationFact> fact;
    [[nodiscard]] bool operator==(const RelationQueryResult&) const = default;
};

class RelationModel {
public:
    // 校验/准备不改权威状态；error 是独立的尽力诊断，不能别名输入/输出内的文本。
    [[nodiscard]] static ErrorCode ValidateOptions(
        const RelationOptions& options, std::string* error = nullptr
    ) {
        LogicalBudget budget;
        return ValidateOptionsImpl(options, budget, error);
    }

    [[nodiscard]] static ErrorCode ValidateState(
        const RelationState& state, const std::map<PersistentIdentity, EntityState>& entities,
        WorldAddress address, Revision revision, WorldTime time, std::string* error = nullptr
    ) {
        LogicalBudget budget;
        const auto options_code = ValidateOptionsImpl(state.options, budget, error);
        if (options_code != ErrorCode::SUCCESS) return options_code;
        if (!address.IsValid()) return Fail(ErrorCode::ERR_WORLD_INVALID_ID, "关系边界地址无效", error);
        if (state.facts.size() > state.options.limits.max_facts) {
            return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "保留关系事实超过配置额度", error);
        }
        u64 largest = 0;
        std::vector<UniqueInterval> intervals(0);
        std::map<std::pair<WorldAddress, Revision>, RelationSettlement> publications;
        const auto record_publication = [&publications](const RelationSettlement& settlement) {
            const auto [position, inserted] = publications.emplace(
                std::make_pair(settlement.address, settlement.revision), settlement);
            return inserted || position->second == settlement;
        };
        for (const auto& [identity, fact] : state.facts) {
            if (!identity.IsValid()) return Fail(ErrorCode::ERR_WORLD_INVALID_ID, "关系身份为零", error);
            largest = identity.value;
            if (!SettlementValid(fact.created, address, revision, time) || fact.created.time > fact.spec.begin) {
                return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "关系创建来源或时刻无效", error);
            }
            if (fact.closed.has_value() && (!SettlementValid(*fact.closed, address, revision, time) ||
                fact.closed->revision <= fact.created.revision || fact.closed->time < fact.created.time)) {
                return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "关系关闭必须使用创建后的新修订且时刻不倒退", error);
            }
            // 本模型没有同结算临时身份，也没有一份发布修订的多个时间/行动解释。
            // 来源只做结构一致性检查，实际行动/规则记录的对应由 runtime 接入批完成。
            if (!record_publication(fact.created) ||
                (fact.closed.has_value() && !record_publication(*fact.closed))) {
                return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "同地址同修订关系结算的时间、行动或规则不一致", error);
            }
            if (!budget.Add(128)) return BudgetFailure(error);
            const auto fact_code = ValidateSpec(fact.spec, state.options, entities, budget, error);
            if (fact_code != ErrorCode::SUCCESS) return fact_code;
            if (fact.IsCancelled()) continue;
            const auto& definition = state.options.types.at(fact.spec.type);
            const auto end = EffectiveEnd(fact);
            for (const auto& endpoint : fact.spec.endpoints) {
                const auto* role = FindRole(definition, endpoint.role_id);
                if (role->unique) intervals.push_back(
                    {fact.spec.type.type_id, endpoint.role_id, endpoint.entity, fact.spec.begin, end});
            }
        }
        const u64 maximum = std::numeric_limits<u64>::max();
        if ((state.next_relation_id == 0 && largest != maximum) ||
            (state.next_relation_id != 0 && state.next_relation_id <= largest)) {
            return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "关系下一序列与保留身份不一致", error);
        }
        // 当前单域普通发布保持时间非递减；分支复制保留独立来源地址，不跨分支
        // 比较时间。检查完整发布集合，不能只检查每个事实自己的创建/关闭时序。
        WorldAddress previous_address{};
        WorldTime previous_time = 0;
        for (const auto& [key, settlement] : publications) {
            if (key.first == previous_address && settlement.time < previous_time) {
                return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "同来源地址的关系发布时间随修订倒退", error);
            }
            previous_address = key.first;
            previous_time = settlement.time;
        }
        // 按稳定类型/角色/实体排序，不以当前活跃集合代替历史唯一性；复杂度 O(E log E)。
        std::sort(intervals.begin(), intervals.end(), [](const auto& left, const auto& right) {
            return std::tie(left.type_id, left.role_id, left.entity, left.begin) <
                std::tie(right.type_id, right.role_id, right.entity, right.begin);
        });
        std::optional<WorldTime> furthest_end;
        for (std::size_t i = 0; i < intervals.size(); ++i) {
            if (i != 0 && SameUniqueTarget(intervals[i - 1], intervals[i])) {
                if (!furthest_end.has_value() || intervals[i].begin < *furthest_end) {
                    return Fail(ErrorCode::ERR_WORLD_MUTATION_CONFLICT, "历史关系有效区间违反角色唯一性", error);
                }
                if (!intervals[i].end.has_value() || *intervals[i].end > *furthest_end) {
                    furthest_end = intervals[i].end;
                }
            } else {
                furthest_end = intervals[i].end;
            }
        }
        return ErrorCode::SUCCESS;
    }

    // 所有效果共用结算来源；先关闭后新建，使移交与列表顺序无关。output 可别名 before。
    // 失败保持完整旧 output/来源；成功只交换准备好的候选。没有 runtime/磁盘采用副作用。
    [[nodiscard]] static ErrorCode PrepareEffects(
        const RelationState& before, const std::map<PersistentIdentity, EntityState>& entities,
        const RelationSettlement& settlement, const std::vector<RelationEffect>& effects,
        RelationState* output, std::string* error = nullptr
    ) {
        if (output == nullptr) return Fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "关系候选输出为空", error);
        try {
            if (!SettlementValid(settlement, settlement.address, settlement.revision, settlement.time)) {
                return Fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "关系结算来源必须完整且非零", error);
            }
            const auto source_code = ValidateState(before, entities, settlement.address,
                settlement.revision, settlement.time, error);
            if (source_code != ErrorCode::SUCCESS) return source_code;
            if (effects.size() > before.options.limits.max_effects_per_settlement) {
                return Fail(ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED, "本结算关系效果超过额度", error);
            }
            RelationState candidate = before;
            for (const auto& effect : effects) {
                if (effect.kind == RelationEffectKind::CLOSE) {
                    if (!effect.identity.IsValid() || effect.spec != RelationFactSpec{}) {
                        return Fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "关闭效果只能给出既有关系身份", error);
                    }
                    const auto original = before.facts.find(effect.identity);
                    if (original == before.facts.end() || original->second.closed.has_value()) {
                        return Fail(ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT, "关闭目标不存在或已经终态", error);
                    }
                    candidate.facts.at(effect.identity).closed = settlement;
                } else if (effect.kind != RelationEffectKind::CREATE || effect.identity.IsValid()) {
                    return Fail(ErrorCode::ERR_WORLD_ACTION_INVALID, "关系效果种类或创建身份无效", error);
                }
            }
            for (const auto& effect : effects) {
                if (effect.kind != RelationEffectKind::CREATE) continue;
                if (effect.spec.begin < settlement.time) {
                    return Fail(ErrorCode::ERR_WORLD_TIME_REGRESSION, "普通关系创建不能补入过去区间", error);
                }
                if (candidate.next_relation_id == 0) {
                    return Fail(ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED, "关系身份序列已经耗尽", error);
                }
                if (candidate.facts.size() >= candidate.options.limits.max_facts) {
                    return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "历史关系事实额度已满", error);
                }
                const RelationIdentity identity{candidate.next_relation_id};
                const RelationFact fact{effect.spec, settlement, std::nullopt};
                if (!candidate.facts.emplace(identity, fact).second) {
                    return Fail(ErrorCode::ERR_WORLD_MUTATION_CONFLICT, "候选关系身份重复", error);
                }
                candidate.next_relation_id = identity.value == std::numeric_limits<u64>::max()
                    ? 0 : identity.value + 1;
            }
            const auto candidate_code = ValidateState(candidate, entities, settlement.address,
                settlement.revision, settlement.time, error);
            if (candidate_code != ErrorCode::SUCCESS) return candidate_code;
            output->Swap(candidate);
            return ErrorCode::SUCCESS;
        } catch (const std::bad_alloc&) {
            return Fail(ErrorCode::ERR_WORLD_ALLOCATION_FAILED, "关系候选分配失败，未交付", error);
        }
    }

    // nullptr 表示宿主没有关系模型。输入须已校验；结果是该 state 下的有效时刻查询，
    // 时间区间查询使用所提供快照的修订与时间域。
    [[nodiscard]] static RelationQueryResult Query(
        const RelationState* state, RelationIdentity identity, WorldTime at_time
    ) {
        RelationQueryResult result;
        result.identity = identity;
        if (state == nullptr) return result;
        const auto found = state->facts.find(identity);
        if (found == state->facts.end()) {
            result.status = RelationQueryStatus::NOT_FOUND;
            return result;
        }
        result.fact = found->second;
        const auto end = EffectiveEnd(found->second);
        result.status = !found->second.IsCancelled() && at_time >= found->second.spec.begin &&
            (!end.has_value() || at_time < *end) ? RelationQueryStatus::ACTIVE : RelationQueryStatus::INACTIVE;
        return result;
    }

    [[nodiscard]] static RelationQueryResult Query(
        const RelationState& state, RelationIdentity identity, WorldTime at_time
    ) { return Query(&state, identity, at_time); }

private:
    // 逻辑载荷用固定计数单位加实际文本字节估算，不是 sizeof 或 WLC1 的精确格式大小。
    struct LogicalBudget {
        u64 used = 0;
        [[nodiscard]] bool Add(u64 count) noexcept {
            if (count > kRelationMaxLogicalPayloadBytes - used) return false;
            used += count;
            return true;
        }
        [[nodiscard]] bool Text(const std::string& text) noexcept {
            return text.size() <= kRelationMaxTextBytes && Add(8) && Add(static_cast<u64>(text.size()));
        }
    };

    struct UniqueInterval {
        u64 type_id;
        u64 role_id;
        PersistentIdentity entity;
        WorldTime begin;
        std::optional<WorldTime> end;
    };

    [[nodiscard]] static ErrorCode Fail(ErrorCode code, const char* message, std::string* error) {
        if (error != nullptr) {
            try { *error = message; } catch (const std::bad_alloc&) {}
        }
        return code;
    }

    [[nodiscard]] static ErrorCode BudgetFailure(std::string* error) {
        return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "关系逻辑载荷或文本超过公开预算", error);
    }

    [[nodiscard]] static bool SourceValid(const RelationDefinitionSource& source) noexcept {
        return !source.id.empty() && source.id.size() <= kRelationMaxTextBytes &&
            source.version != 0 && source.content_fingerprint != 0;
    }

    [[nodiscard]] static bool AddSource(const RelationDefinitionSource& source, LogicalBudget& budget) noexcept {
        return budget.Add(16) && budget.Text(source.id);
    }

    [[nodiscard]] static bool KindValid(PropertyValueKind kind) noexcept {
        return kind >= PropertyValueKind::BOOLEAN && kind <= PropertyValueKind::TEXT;
    }

    [[nodiscard]] static const RelationRoleDefinition* FindRole(
        const RelationTypeDefinition& type, u64 role_id
    ) noexcept {
        for (const auto& role : type.roles) if (role.role_id == role_id) return &role;
        return nullptr;
    }

    [[nodiscard]] static ErrorCode ValidateOptionsImpl(
        const RelationOptions& options, LogicalBudget& budget, std::string* error
    ) {
        const auto& limits = options.limits;
        const u32 counts[]{limits.max_type_declarations, limits.max_roles_per_type, limits.max_facts,
            limits.max_endpoints_per_fact, limits.max_attributes_per_fact, limits.max_effects_per_settlement};
        if (limits.schema_version != 1 || !SourceValid(limits.source)) {
            return Fail(ErrorCode::ERR_WORLD_DEFINITION_INVALID, "关系配置版本或来源标记无效", error);
        }
        if (!budget.Add(32) || !AddSource(limits.source, budget)) return BudgetFailure(error);
        for (const u32 count : counts) if (count == 0 || count > kRelationMaxCollectionItems) {
            return Fail(ErrorCode::ERR_WORLD_DEFINITION_INVALID, "关系额度必须为有限正整数且不超过一百万", error);
        }
        if (options.types.size() > limits.max_type_declarations) {
            return Fail(ErrorCode::ERR_WORLD_DEFINITION_INVALID, "关系类型版本声明超过总额度", error);
        }
        const RelationTypeDefinition* previous = nullptr;
        for (const auto& [key, type] : options.types) {
            if (!key.IsValid() || key != type.key || type.meaning.empty() || !SourceValid(type.source)) {
                return Fail(ErrorCode::ERR_WORLD_DEFINITION_INVALID, "关系类型键、含义或来源无效", error);
            }
            if (!budget.Add(32) || !budget.Text(type.meaning) || !AddSource(type.source, budget)) {
                return BudgetFailure(error);
            }
            if (type.roles.empty() || type.roles.size() > limits.max_roles_per_type ||
                type.attributes.size() > limits.max_attributes_per_fact) {
                return Fail(ErrorCode::ERR_WORLD_DEFINITION_INVALID, "关系角色或属性声明数量无效", error);
            }
            std::set<u64> roles;
            u64 minimum = 0;
            for (const auto& role : type.roles) {
                if (role.role_id == 0 || role.meaning.empty() || !roles.insert(role.role_id).second ||
                    role.max_count == 0 || role.min_count > role.max_count ||
                    role.max_count > limits.max_endpoints_per_fact ||
                    role.min_count > limits.max_endpoints_per_fact - minimum) {
                    return Fail(ErrorCode::ERR_WORLD_DEFINITION_INVALID, "关系角色身份、基数或含义无效", error);
                }
                if (!budget.Add(24) || !budget.Text(role.meaning)) return BudgetFailure(error);
                minimum += role.min_count;
            }
            for (const auto& [id, attribute] : type.attributes) {
                if (id == 0 || id != attribute.attribute_id || !KindValid(attribute.kind) ||
                    attribute.meaning.empty()) {
                    return Fail(ErrorCode::ERR_WORLD_DEFINITION_INVALID, "关系属性声明无效", error);
                }
                if (!budget.Add(16) || !budget.Text(attribute.meaning) || !budget.Text(attribute.unit)) {
                    return BudgetFailure(error);
                }
            }
            if (previous != nullptr && previous->key.type_id == key.type_id) {
                if (previous->meaning != type.meaning ||
                    previous->allow_entity_across_roles != type.allow_entity_across_roles) {
                    return Fail(ErrorCode::ERR_WORLD_DEFINITION_INVALID, "同稳定类型跨版本改变含义或重复实体政策", error);
                }
                for (const auto& old_role : previous->roles) {
                    const auto* new_role = FindRole(type, old_role.role_id);
                    if (new_role == nullptr || new_role->meaning != old_role.meaning ||
                        new_role->unique != old_role.unique) {
                        return Fail(ErrorCode::ERR_WORLD_DEFINITION_INVALID, "同稳定角色跨版本删除或改变含义与唯一政策", error);
                    }
                }
            }
            previous = &type;
        }
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] static ErrorCode ValidateSpec(
        const RelationFactSpec& spec, const RelationOptions& options,
        const std::map<PersistentIdentity, EntityState>& entities,
        LogicalBudget& budget, std::string* error
    ) {
        const auto declared = options.types.find(spec.type);
        if (declared == options.types.end()) {
            return Fail(ErrorCode::ERR_WORLD_DEFINITION_INVALID, "关系引用未声明的确切类型版本", error);
        }
        if (spec.endpoints.size() > options.limits.max_endpoints_per_fact ||
            spec.attributes.size() > options.limits.max_attributes_per_fact ||
            (spec.planned_end.has_value() && *spec.planned_end <= spec.begin)) {
            return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "关系端点、属性容量或计划区间无效", error);
        }
        const auto& type = declared->second;
        std::map<u64, u64> cardinalities;
        std::set<RelationEndpoint> endpoints;
        std::set<PersistentIdentity> used_entities;
        for (const auto& endpoint : spec.endpoints) {
            const auto* role = FindRole(type, endpoint.role_id);
            if (role == nullptr || !endpoints.insert(endpoint).second ||
                (!type.allow_entity_across_roles && !used_entities.insert(endpoint.entity).second)) {
                return Fail(ErrorCode::ERR_WORLD_MUTATION_CONFLICT, "未知角色或重复关系端点", error);
            }
            const auto entity = entities.find(endpoint.entity);
            if (!endpoint.entity.IsValid() || entity == entities.end() || entity->second.identity != endpoint.entity) {
                return Fail(ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND, "关系端点持久实体不存在或身份不符", error);
            }
            ++cardinalities[endpoint.role_id];
            if (!budget.Add(16)) return BudgetFailure(error);
        }
        for (const auto& role : type.roles) {
            const auto found = cardinalities.find(role.role_id);
            const u64 count = found == cardinalities.end() ? 0 : found->second;
            if (count < role.min_count || count > role.max_count) {
                return Fail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "关系角色实际基数不符合声明", error);
            }
        }
        for (const auto& [id, value] : spec.attributes) {
            const auto attribute = type.attributes.find(id);
            if (attribute == type.attributes.end() || !value.IsPresent() ||
                attribute->second.kind != value.Kind()) {
                return Fail(ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE, "闭合关系属性未声明、缺值或种类错误", error);
            }
            if (value.Kind() == PropertyValueKind::REAL &&
                !std::isfinite(std::get<f64>(value.StorageValue()))) {
                return Fail(ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE, "关系实数属性必须有限", error);
            }
            if (!budget.Add(16) || (value.Kind() == PropertyValueKind::TEXT &&
                !budget.Text(std::get<std::string>(value.StorageValue())))) return BudgetFailure(error);
        }
        for (const auto& [id, attribute] : type.attributes) if (attribute.required && !spec.attributes.contains(id)) {
            return Fail(ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE, "关系缺少必选属性", error);
        }
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] static bool SettlementValid(
        const RelationSettlement& settlement, WorldAddress address, Revision revision, WorldTime time
    ) noexcept {
        // 分支复制保留祖先来源；世界必须相同，branch 仍必须有效。
        return settlement.address.IsValid() && settlement.address.world_id == address.world_id &&
            settlement.revision != 0 && settlement.revision <= revision && settlement.time <= time &&
            settlement.action_id != 0 && settlement.rule_id != 0;
    }

    [[nodiscard]] static std::optional<WorldTime> EffectiveEnd(const RelationFact& fact) noexcept {
        auto end = fact.spec.planned_end;
        if (fact.closed.has_value() && (!end.has_value() || fact.closed->time < *end)) end = fact.closed->time;
        return end;
    }

    [[nodiscard]] static bool SameUniqueTarget(const UniqueInterval& left, const UniqueInterval& right) noexcept {
        return left.type_id == right.type_id && left.role_id == right.role_id && left.entity == right.entity;
    }
};

} // namespace worldloom::kernel
