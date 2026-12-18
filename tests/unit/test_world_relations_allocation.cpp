// 关系公开值及纯候选准备的真实逐分配回归；期望按角色、属性、历史和序列独立解析。
#include <worldloom/kernel/world_relations.hpp>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <map>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace {
thread_local bool armed = false;
thread_local bool injected = false;
thread_local std::size_t remaining = 0;
thread_local std::size_t calls = 0;
const char* stage = "prepare";
const char* mode = "none";
std::size_t offset = 0;
std::size_t checks = 0;
bool wrapper_source_ready = false;
}

void* operator new(std::size_t size) {
    if (armed) {
        ++calls;
        if (remaining == 0) {
            // 每轮只失败一次，诊断文本和异常展开不再受第二次注入干扰。
            armed = false;
            injected = true;
            throw std::bad_alloc();
        }
        --remaining;
    }
    if (void* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* value) noexcept { std::free(value); }
void operator delete[](void* value) noexcept { std::free(value); }
void operator delete(void* value, std::size_t) noexcept { std::free(value); }
void operator delete[](void* value, std::size_t) noexcept { std::free(value); }

namespace {
using namespace worldloom::kernel;
using worldloom::core::ErrorCode;
constexpr WorldAddress kAddress{7401, 9};
constexpr RelationTypeKey kPrimaryType{9001, 3};
constexpr RelationTypeKey kSecondaryType{9002, 5};
constexpr std::size_t kTextBytes = 240;
constexpr RelationSettlement kTransfer{kAddress, 40, 30, 5503, 6605};

void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        armed = false;
        std::fprintf(stderr,
            "FAIL stage=%s mode=%s offset=%zu injected=%d wrapper_source_ready=%d reason=%s\n",
            stage, mode, offset, injected, wrapper_source_ready, reason);
        std::exit(1);
    }
}

void Arm(std::size_t selected) noexcept {
    remaining = selected;
    calls = 0;
    injected = false;
    wrapper_source_ready = false;
    armed = true;
}

void Disarm() noexcept { armed = false; }
std::string Text(char character) { return std::string(kTextBytes, character); }

RelationDefinitionSource DefinitionSource(char text, u64 version, u64 fingerprint) {
    RelationDefinitionSource result;
    result.id = Text(text);
    result.version = version;
    result.content_fingerprint = fingerprint;
    return result;
}

RelationTypeDefinition MakeType(bool secondary, bool sentinel) {
    RelationTypeDefinition result;
    result.key = secondary ? kSecondaryType : kPrimaryType;
    result.meaning = Text(sentinel ? 'M' : 'm');
    result.source = DefinitionSource(sentinel ? 'S' : 's', secondary ? 19 : 13,
                                    secondary ? 19019 : 13013);
    result.roles = {
        {10, Text('i'), 1, 1, true},
        {20, Text('h'), 1, 1, false},
        {30, Text('w'), 2, 2, false},
    };
    result.attributes = {
        {91, {91, PropertyValueKind::TEXT, true, Text('t'), Text('b')}},
        {92, {92, PropertyValueKind::SIGNED_INTEGER, true, Text('v'), Text('u')}},
        {93, {93, PropertyValueKind::BOOLEAN, false, Text('q'), Text('r')}},
        {94, {94, PropertyValueKind::REAL, false, Text('f'), Text('p')}},
    };
    result.allow_entity_across_roles = false;
    return result;
}

RelationOptions MakeOptions(bool sentinel) {
    RelationOptions result;
    result.limits.schema_version = 1;
    result.limits.source = DefinitionSource(sentinel ? 'L' : 'l', 7, 7007);
    result.limits.max_type_declarations = 3;
    result.limits.max_roles_per_type = 5;
    result.limits.max_facts = 12;
    result.limits.max_endpoints_per_fact = 8;
    result.limits.max_attributes_per_fact = 6;
    result.limits.max_effects_per_settlement = 6;
    result.types.emplace(kPrimaryType, MakeType(false, sentinel));
    result.types.emplace(kSecondaryType, MakeType(true, sentinel));
    return result;
}

RelationFactSpec MakeSpec(bool secondary, bool sentinel, bool transferred = false) {
    RelationFactSpec result;
    result.type = secondary ? kSecondaryType : kPrimaryType;
    const u64 first = secondary ? 106 : 101;
    const u64 holder = secondary ? 107 : (transferred ? 103 : 102);
    result.endpoints = {{10, {first}}, {20, {holder}},
                        {30, {secondary ? 108u : 104u}}, {30, {secondary ? 109u : 105u}}};
    result.attributes.emplace(91, PropertyValue(Text(transferred ? 'n' : (sentinel ? 'O' : 'a'))));
    result.attributes.emplace(92, PropertyValue(i64{transferred ? -31 : -17}));
    result.attributes.emplace(93, PropertyValue(!transferred));
    result.attributes.emplace(94, PropertyValue(f64{transferred ? 2.5 : 1.25}));
    result.begin = transferred ? 30 : (secondary ? 40 : (sentinel ? 11 : 10));
    result.planned_end = transferred ? 90 : (secondary ? 70 : (sentinel ? 101 : 100));
    return result;
}

RelationFact MakeFact(bool secondary, bool sentinel) {
    RelationFact result;
    result.spec = MakeSpec(secondary, sentinel);
    result.created = {kAddress, secondary ? 2u : 1u,
                      secondary ? 12 : (sentinel ? 11 : 10),
                      secondary ? 5002u : 5001u, secondary ? 6002u : 6001u};
    if (secondary) result.closed = RelationSettlement{kAddress, 5, 20, 5102, 6102};
    return result;
}

RelationState MakeState(bool sentinel = false) {
    RelationState result;
    result.options = MakeOptions(sentinel);
    result.facts.emplace(RelationIdentity{sentinel ? 9u : 7u}, MakeFact(false, sentinel));
    result.facts.emplace(RelationIdentity{sentinel ? 13u : 11u}, MakeFact(true, sentinel));
    result.next_relation_id = sentinel ? 29 : 23;
    return result;
}

std::map<PersistentIdentity, EntityState> MakeEntities() {
    std::map<PersistentIdentity, EntityState> result;
    for (u64 id = 101; id <= 109; ++id) {
        EntityState entity;
        entity.identity = {id};
        entity.fields.emplace(17, PropertyValue(static_cast<i64>(id)));
        entity.fields.emplace(19, PropertyValue(Text('E')));
        result.emplace(entity.identity, entity);
    }
    return result;
}

std::vector<RelationEffect> MakeEffects(bool invalid = false) {
    RelationEffect create;
    create.kind = RelationEffectKind::CREATE;
    create.spec = MakeSpec(false, false, true);
    if (invalid) create.spec.endpoints[1].entity = {999};
    RelationEffect close;
    close.kind = RelationEffectKind::CLOSE;
    close.identity = {7};
    // 故意 CREATE 在前；有效性由整组关闭后新建决定，不靠夹具排序避开冲突。
    return {create, close};
}

void CheckDefinitionSource(const RelationDefinitionSource& source, char text, u64 version, u64 fingerprint) {
    Require(source.id == Text(text) && source.id.size() > 160, "definition source retains long owning ID");
    Require(source.version == version && source.content_fingerprint == fingerprint, "definition source version/fingerprint retained");
}

void CheckType(const RelationTypeDefinition& type, bool secondary, bool sentinel) {
    Require(type.key == (secondary ? kSecondaryType : kPrimaryType), "type stable ID and exact version retained");
    Require(type.meaning == Text(sentinel ? 'M' : 'm'), "type long meaning retained");
    CheckDefinitionSource(type.source, sentinel ? 'S' : 's', secondary ? 19 : 13, secondary ? 19019 : 13013);
    Require(!type.allow_entity_across_roles && type.roles.size() == 3, "type duplicate policy and all roles retained");
    constexpr u64 ids[]{10, 20, 30};
    constexpr char texts[]{'i', 'h', 'w'};
    for (std::size_t i = 0; i < 3; ++i) {
        const auto& role = type.roles[i];
        Require(role.role_id == ids[i] && role.meaning == Text(texts[i]), "role ID/long meaning retained");
        Require(role.min_count == (i == 2 ? 2u : 1u) && role.max_count == (i == 2 ? 2u : 1u) &&
                role.unique == (i == 0), "role cardinality and uniqueness retained");
    }
    Require(type.attributes.size() == 4, "all attribute declarations retained");
    constexpr PropertyValueKind kinds[]{PropertyValueKind::TEXT, PropertyValueKind::SIGNED_INTEGER,
                                         PropertyValueKind::BOOLEAN, PropertyValueKind::REAL};
    constexpr char meanings[]{'t', 'v', 'q', 'f'};
    constexpr char units[]{'b', 'u', 'r', 'p'};
    for (u32 i = 0; i < 4; ++i) {
        const u32 id = 91 + i;
        Require(type.attributes.contains(id), "declared attribute key retained");
        const auto& attribute = type.attributes.at(id);
        Require(attribute.attribute_id == id && attribute.kind == kinds[i] && attribute.required == (i < 2),
                "attribute ID/kind/required policy retained");
        Require(attribute.meaning == Text(meanings[i]) && attribute.unit == Text(units[i]),
                "attribute long meaning/unit retained");
    }
}

void CheckOptions(const RelationOptions& options, bool sentinel) {
    const auto& limits = options.limits;
    Require(limits.schema_version == 1, "explicit limits schema retained");
    CheckDefinitionSource(limits.source, sentinel ? 'L' : 'l', 7, 7007);
    Require(limits.max_type_declarations == 3 && limits.max_roles_per_type == 5 && limits.max_facts == 12 &&
            limits.max_endpoints_per_fact == 8 && limits.max_attributes_per_fact == 6 &&
            limits.max_effects_per_settlement == 6, "every nondefault capacity retained");
    Require(options.types.size() == 2 && options.types.contains(kPrimaryType) && options.types.contains(kSecondaryType),
            "both independently declared type keys retained");
    CheckType(options.types.at(kPrimaryType), false, sentinel);
    CheckType(options.types.at(kSecondaryType), true, sentinel);
}

void CheckSpec(const RelationFactSpec& spec, bool secondary, bool sentinel, bool transferred = false) {
    Require(spec.type == (secondary ? kSecondaryType : kPrimaryType), "fact exact type version retained");
    Require(spec.endpoints.size() == 4, "multiparty fact retains four endpoints");
    constexpr u64 roles[]{10, 20, 30, 30};
    const u64 entities[]{secondary ? 106u : 101u, secondary ? 107u : (transferred ? 103u : 102u),
                         secondary ? 108u : 104u, secondary ? 109u : 105u};
    for (std::size_t i = 0; i < 4; ++i)
        Require(spec.endpoints[i].role_id == roles[i] && spec.endpoints[i].entity == PersistentIdentity{entities[i]},
                "each endpoint retains its role and actual persistent entity");
    Require(spec.attributes.size() == 4 && spec.attributes.contains(91) && spec.attributes.contains(92) &&
            spec.attributes.contains(93) && spec.attributes.contains(94), "complete nonempty property map retained");
    Require(spec.attributes.at(91).Kind() == PropertyValueKind::TEXT &&
            spec.attributes.at(92).Kind() == PropertyValueKind::SIGNED_INTEGER &&
            spec.attributes.at(93).Kind() == PropertyValueKind::BOOLEAN &&
            spec.attributes.at(94).Kind() == PropertyValueKind::REAL, "actual property kinds retained");
    Require(std::get<std::string>(spec.attributes.at(91).StorageValue()) == Text(transferred ? 'n' : (sentinel ? 'O' : 'a')),
            "fact long text is retained or explicitly replaced in the new segment");
    Require(std::get<i64>(spec.attributes.at(92).StorageValue()) == (transferred ? -31 : -17) &&
            std::get<bool>(spec.attributes.at(93).StorageValue()) == !transferred &&
            std::get<f64>(spec.attributes.at(94).StorageValue()) == (transferred ? 2.5 : 1.25),
            "fact signed/bool/real values are independently parsed");
    Require(spec.begin == (transferred ? 30 : (secondary ? 40 : (sentinel ? 11 : 10))) &&
            spec.planned_end == std::optional<WorldTime>{transferred ? 90 : (secondary ? 70 : (sentinel ? 101 : 100))},
            "original or new planned interval retained exactly");
}

void CheckSettlement(const RelationSettlement& settlement, Revision revision, WorldTime time,
                     ActionId action, RuleId rule) {
    Require(settlement.address.world_id == 7401 && settlement.address.branch_id == 9 &&
            settlement.revision == revision && settlement.time == time &&
            settlement.action_id == action && settlement.rule_id == rule,
            "settlement address/revision/time/action/rule independently retained");
}

void CheckFact(const RelationFact& fact, bool secondary, bool sentinel, bool old_closed = false) {
    CheckSpec(fact.spec, secondary, sentinel);
    CheckSettlement(fact.created, secondary ? 2 : 1, secondary ? 12 : (sentinel ? 11 : 10),
                    secondary ? 5002 : 5001, secondary ? 6002 : 6001);
    Require(fact.closed.has_value() == (secondary || old_closed), "fact close record presence retained");
    if (secondary) {
        CheckSettlement(*fact.closed, 5, 20, 5102, 6102);
        Require(fact.IsCancelled(), "future original plan remains a cancelled empty segment");
    } else if (old_closed) {
        CheckSettlement(*fact.closed, 40, 30, 5503, 6605);
        Require(!fact.IsCancelled(), "active old ownership terminates without cancellation");
    } else {
        Require(!fact.IsCancelled(), "initial ownership is not a cancelled segment");
    }
}

void CheckState(const RelationState& state, bool sentinel = false, bool transferred = false) {
    CheckOptions(state.options, sentinel);
    const RelationIdentity old{sentinel ? 9u : 7u};
    const RelationIdentity cancelled{sentinel ? 13u : 11u};
    Require(state.next_relation_id == (transferred ? 24u : (sentinel ? 29u : 23u)),
            "exact next identity includes deliberate unused holes and one successful allocation");
    Require(state.facts.size() == (transferred ? 3u : 2u) && state.facts.contains(old) && state.facts.contains(cancelled),
            "retained historical identity set is complete");
    CheckFact(state.facts.at(old), false, sentinel, transferred);
    CheckFact(state.facts.at(cancelled), true, sentinel);
    if (transferred) {
        Require(!sentinel && state.facts.contains({23}) && !state.facts.contains({8}) && !state.facts.contains({22}),
                "new identity comes from the cursor rather than a reconstructed sequence");
        const auto& fact = state.facts.at({23});
        CheckSpec(fact.spec, false, false, true);
        CheckSettlement(fact.created, 40, 30, 5503, 6605);
        Require(!fact.closed.has_value() && !fact.IsCancelled(), "new owner has an unclosed fresh fact ID");
    }
}

void CheckEntities(const std::map<PersistentIdentity, EntityState>& entities) {
    Require(entities.size() == 9, "entity source retains every real endpoint object");
    for (u64 id = 101; id <= 109; ++id) {
        Require(entities.contains({id}), "entity source key retained");
        const auto& entity = entities.at({id});
        Require(entity.identity == PersistentIdentity{id} && entity.fields.size() == 2 &&
                entity.fields.contains(17) && entity.fields.contains(19), "entity identity and unrelated fields retained");
        Require(entity.fields.at(17).Kind() == PropertyValueKind::SIGNED_INTEGER &&
                std::get<i64>(entity.fields.at(17).StorageValue()) == static_cast<i64>(id), "entity integer retained");
        Require(entity.fields.at(19).Kind() == PropertyValueKind::TEXT &&
                std::get<std::string>(entity.fields.at(19).StorageValue()) == Text('E'), "entity long text retained");
    }
}

void CheckEffects(const std::vector<RelationEffect>& effects, bool invalid) {
    Require(effects.size() == 2 && effects[0].kind == RelationEffectKind::CREATE &&
            !effects[0].identity.IsValid() && effects[1].kind == RelationEffectKind::CLOSE &&
            effects[1].identity == RelationIdentity{7} && effects[1].spec == RelationFactSpec{},
            "complete create-first/close-second effect source retained");
    if (!invalid) {
        CheckSpec(effects[0].spec, false, false, true);
    } else {
        auto original = effects[0].spec;
        Require(original.endpoints[1].entity == PersistentIdentity{999}, "invalid endpoint is retained without normalization");
        original.endpoints[1].entity = {103};
        CheckSpec(original, false, false, true);
    }
}

void CheckQuery(const RelationQueryResult& query) {
    Require(query.status == RelationQueryStatus::ACTIVE && query.identity == RelationIdentity{7} && query.fact.has_value(),
            "query owns the requested active historical fact");
    CheckFact(*query.fact, false, false);
}

ErrorCode Prepare(RelationState& source, const std::map<PersistentIdentity, EntityState>& entities,
                     const std::vector<RelationEffect>& effects, RelationState& old_output,
                     bool alias, std::string& error) {
    if (alias) return RelationModel::PrepareEffects(source, entities, kTransfer, effects, &source, &error);
    return RelationModel::PrepareEffects(source, entities, kTransfer, effects, &old_output, &error);
}

void ScanPrepare(bool alias, bool invalid, bool single, std::size_t selected) {
    auto measured_source = MakeState();
    auto measured_output = MakeState(true);
    const auto entities = MakeEntities();
    const auto effects = MakeEffects(invalid);
    std::string error = Text('e');
    Require(RelationModel::ValidateState(measured_source, entities, kAddress, 40, 30) == ErrorCode::SUCCESS,
            "nonempty independent source is structurally valid");
    Arm(std::numeric_limits<std::size_t>::max());
    const auto measured_code = Prepare(measured_source, entities, effects, measured_output, alias, error);
    Disarm();
    const auto count = calls;
    const auto expected_code = invalid ? ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND : ErrorCode::SUCCESS;
    Require(measured_code == expected_code && !injected && count > 0, "measured actual preparation reaches the expected path");
    CheckState(measured_source, false, alias && !invalid);
    if (alias || invalid) CheckState(measured_output, true);
    else CheckState(measured_output, false, true);
    CheckEntities(entities);
    CheckEffects(effects, invalid);
    Require(!single || selected <= count, "selected preparation offset is a real point or final no-fault control");
    std::printf("measured stage=%s allocations=%zu\n", stage, count);
    const std::size_t first = single ? selected : 0;
    const std::size_t last = single ? selected : count;
    for (offset = first; offset <= last; ++offset) {
        auto source = MakeState();
        auto old_output = MakeState(true);
        error = Text('e');
        Arm(offset);
        ErrorCode code = ErrorCode::SUCCESS;
        try {
            code = Prepare(source, entities, effects, old_output, alias, error);
        } catch (...) {
            Disarm();
            Require(false, "PrepareEffects must report allocation failure rather than escape");
        }
        Disarm();
        Require(injected == (offset < count), "each measured preparation allocation actually receives the fault");
        if (injected) {
            Require(code == ErrorCode::ERR_WORLD_ALLOCATION_FAILED && !error.empty(),
                    "actual allocation failure produces its diagnostic/error code");
            CheckState(source);
            CheckState(old_output, true);
        } else {
            Require(code == expected_code, "no-fault control retains the actual success/rejection policy");
            CheckState(source, false, alias && !invalid);
            if (alias || invalid) CheckState(old_output, true);
            else CheckState(old_output, false, true);
        }
        CheckEntities(entities);
        CheckEffects(effects, invalid);
        if (injected || invalid) {
            const auto retry = Prepare(source, entities, effects, old_output, alias, error);
            Require(retry == expected_code, "same unchanged input retries without consuming the source");
            CheckState(source, false, alias && !invalid);
            if (alias || invalid) CheckState(old_output, true);
            else CheckState(old_output, false, true);
        }
        // 后半非法创建即使已经关闭候选旧段，也必须允许随后真正合法的移交。
        if (invalid) {
            const auto valid_effects = MakeEffects();
            Require(Prepare(source, entities, valid_effects, old_output, alias, error) == ErrorCode::SUCCESS,
                    "semantic/fault rejection does not poison a subsequent legal transfer");
            CheckState(source, false, alias);
            if (alias) CheckState(old_output, true);
            else CheckState(old_output, false, true);
        }
    }
    std::printf("PASS stage=%s offsets=%zu controls=%zu source_and_old_output_retained=1\n",
                stage, single && selected < count ? 1u : (single ? 0u : count),
                single ? (selected == count ? std::size_t{1} : std::size_t{0}) : std::size_t{1});
}

RelationQueryResult QueryWrapper(const RelationState& source) {
    auto result = RelationModel::Query(source, {7}, 15);
    wrapper_source_ready = true;
    return result;
}

RelationQueryResult InvokeQuery(const RelationState& source, std::string_view selected_mode) {
    if (selected_mode == "pointer") return RelationModel::Query(&source, {7}, 15);
    if (selected_mode == "reference") return RelationModel::Query(source, {7}, 15);
    return QueryWrapper(source);
}

void ScanQuery(std::string_view selected_mode, bool single, std::size_t selected) {
    const auto source = MakeState();
    Arm(std::numeric_limits<std::size_t>::max());
    const auto measured = InvokeQuery(source, selected_mode);
    Disarm();
    const auto count = calls;
    CheckQuery(measured);
    CheckState(source);
    Require(count > 0 && (!single || selected <= count), "nonempty owning query scans real allocations");
    std::printf("measured stage=%s allocations=%zu\n", stage, count);
    std::size_t wrapper_failures = 0;
    const std::size_t first = single ? selected : 0;
    const std::size_t last = single ? selected : count;
    for (offset = first; offset <= last; ++offset) {
        bool threw = false;
        Arm(offset);
        try {
            const auto result = InvokeQuery(source, selected_mode);
            Disarm();
            CheckQuery(result);
        } catch (const std::bad_alloc&) {
            Disarm();
            threw = true;
        } catch (...) {
            Disarm();
            Require(false, "owning Query permits only actual bad_alloc propagation in this fixture");
        }
        Disarm();
        Require(injected == (offset < count) && threw == injected,
                "every query allocation rejects via the caller catch and the no-fault control succeeds");
        if (injected && wrapper_source_ready) ++wrapper_failures;
        CheckState(source);
        const auto retry = InvokeQuery(source, selected_mode);
        CheckQuery(retry);
        CheckState(source);
    }
    if (!single && selected_mode == "wrapper")
        Require(wrapper_failures > 0, "disabled NRVO exposes an actual outer query wrapper copy failure");
    auto mutable_source = MakeState();
    const auto owned = InvokeQuery(mutable_source, selected_mode);
    mutable_source.facts.at({7}).spec.attributes.at(91) = PropertyValue(Text('z'));
    CheckQuery(owned);
    Require(std::get<std::string>(mutable_source.facts.at({7}).spec.attributes.at(91).StorageValue()) == Text('z'),
            "editing a separate input proves query result ownership rather than a borrowed fact");
    const auto unsupported = RelationModel::Query(static_cast<const RelationState*>(nullptr), {7}, 15);
    const auto missing = RelationModel::Query(source, {999}, 15);
    Require(unsupported.status == RelationQueryStatus::UNSUPPORTED && unsupported.identity == RelationIdentity{7} &&
            !unsupported.fact.has_value() && missing.status == RelationQueryStatus::NOT_FOUND &&
            missing.identity == RelationIdentity{999} && !missing.fact.has_value(), "empty query alternatives stay explicit");
    std::printf("PASS stage=%s offsets=%zu wrapper_failures=%zu source_retained=1 owning_result=1\n",
                stage, single && selected < count ? 1u : (single ? 0u : count), wrapper_failures);
}

template<class Value>
Value Prvalue(const Value& source) { return Value(source); }

template<class Value>
Value LocalReturn(const Value& source) {
    Value result(source);
    return result;
}

template<class Value>
Value WrapperCopy(const Value& source) {
    auto result = LocalReturn(source);
    wrapper_source_ready = true;
    return result;
}

template<class Value>
Value Transfer(Value& source, std::string_view selected_mode) {
    // 不使用同型拥有值条件表达式，以免 MSVC Debug 夹具额外移动掩盖实际路径。
    if (selected_mode == "lvalue") return Value(static_cast<const Value&>(source));
    if (selected_mode == "rvalue") return Value(std::move(source));
    if (selected_mode == "prvalue") return Prvalue(source);
    if (selected_mode == "local_return") return LocalReturn(source);
    return WrapperCopy(source);
}

template<class Value, class Checker>
void ScanValue(const Value& initial, const Checker& checker, bool single, std::size_t selected,
               std::string_view requested_mode) {
    static_assert(std::is_aggregate_v<Value>);
    static_assert(!std::is_nothrow_move_constructible_v<Value>);
    for (const auto selected_mode : {"lvalue", "rvalue", "prvalue", "local_return", "wrapper"}) {
        if (requested_mode != "all" && requested_mode != selected_mode) continue;
        mode = selected_mode;
        Value measured_source(initial);
        Arm(std::numeric_limits<std::size_t>::max());
        const auto measured = Transfer(measured_source, selected_mode);
        Disarm();
        const auto count = calls;
        checker(measured);
        checker(measured_source);
        Require(measured_source == initial, "successful lvalue/rvalue/prvalue/wrapper transfer does not consume source");
        Require(count > 0 && (!single || selected <= count), "long owning public value scans actual allocations");
        std::printf("measured stage=%s mode=%s allocations=%zu\n", stage, mode, count);
        std::size_t wrapper_failures = 0;
        const std::size_t first = single ? selected : 0;
        const std::size_t last = single ? selected : count;
        for (offset = first; offset <= last; ++offset) {
            Value source(initial);
            bool threw = false;
            Arm(offset);
            try {
                const auto delivered = Transfer(source, selected_mode);
                Disarm();
                checker(delivered);
            } catch (const std::bad_alloc&) {
                Disarm();
                threw = true;
            } catch (...) {
                Disarm();
                Require(false, "public owning value construction must only propagate actual bad_alloc");
            }
            Disarm();
            Require(injected == (offset < count) && threw == injected,
                    "each measured public value allocation fails; final control succeeds");
            if (injected && wrapper_source_ready) ++wrapper_failures;
            checker(source);
            Require(source == initial, "failed rvalue or wrapper delivery retains every original public field");
            const auto retry = Transfer(source, selected_mode);
            checker(retry);
            checker(source);
            Require(source == initial, "normal copy retry retains the exact same source");
        }
        if (!single && std::string_view(selected_mode) == "wrapper")
            Require(wrapper_failures > 0, "disabled NRVO tests actual extra wrapper copy rather than only core construction");
        std::printf("PASS stage=%s mode=%s offsets=%zu wrapper_failures=%zu source_retained=1\n",
                    stage, mode, single && selected < count ? 1u : (single ? 0u : count), wrapper_failures);
    }
    mode = "none";
}

constexpr std::array kStages{
    "prepare", "prepare_alias", "prepare_invalid", "prepare_invalid_alias",
    "query_pointer", "query_reference", "query_wrapper", "transfer_spec", "transfer_type",
    "transfer_options", "transfer_state", "transfer_effect", "transfer_query"};

void Run(std::string_view name, bool single, std::size_t selected, std::string_view requested_mode) {
    if (name == "prepare" || name == "prepare_alias" || name == "prepare_invalid" || name == "prepare_invalid_alias") {
        ScanPrepare(name.ends_with("alias"), name.find("invalid") != std::string_view::npos, single, selected);
    } else if (name.starts_with("query_")) {
        ScanQuery(name.substr(6), single, selected);
    } else {
        const auto input = MakeState();
        if (name == "transfer_spec") ScanValue(input.facts.at({7}).spec,
            [](const RelationFactSpec& value) { CheckSpec(value, false, false); }, single, selected, requested_mode);
        else if (name == "transfer_type") ScanValue(input.options.types.at(kPrimaryType),
            [](const RelationTypeDefinition& value) { CheckType(value, false, false); }, single, selected, requested_mode);
        else if (name == "transfer_options") ScanValue(input.options,
            [](const RelationOptions& value) { CheckOptions(value, false); }, single, selected, requested_mode);
        else if (name == "transfer_state") ScanValue(input,
            [](const RelationState& value) { CheckState(value); }, single, selected, requested_mode);
        else if (name == "transfer_effect") {
            const auto effects = MakeEffects();
            ScanValue(effects[0], [](const RelationEffect& value) {
                Require(value.kind == RelationEffectKind::CREATE && !value.identity.IsValid(), "effect kind/create identity retained");
                CheckSpec(value.spec, false, false, true);
            }, single, selected, requested_mode);
        } else {
            const auto query = RelationModel::Query(input, {7}, 15);
            CheckQuery(query);
            ScanValue(query, [](const RelationQueryResult& value) { CheckQuery(value); }, single, selected, requested_mode);
        }
        CheckState(input);
    }
}
}

int main(int argc, char** argv) {
    std::set_terminate([] {
        Disarm();
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s mode=%s offset=%zu injected=%d wrapper_source_ready=%d\n",
                     stage, mode, offset, injected, wrapper_source_ready);
        std::_Exit(86);
    });
    const std::string_view requested_stage = argc > 1 ? argv[1] : "all";
    const bool single = argc > 2;
    std::size_t selected = 0;
    if (single) {
        char* end = nullptr;
        errno = 0;
        const auto parsed = std::strtoull(argv[2], &end, 10);
        Require(errno != ERANGE && argv[2][0] != '-' && end != argv[2] && *end == '\0' &&
                parsed <= std::numeric_limits<std::size_t>::max(), "valid single allocation offset required");
        selected = static_cast<std::size_t>(parsed);
    }
    const std::string_view requested_mode = argc > 3 ? argv[3] : "all";
    Require(requested_mode == "all" || requested_mode == "lvalue" || requested_mode == "rvalue" ||
            requested_mode == "prvalue" || requested_mode == "local_return" || requested_mode == "wrapper",
            "unknown public transfer mode");
    std::size_t stages_run = 0;
    for (const auto name : kStages) {
        if (requested_stage != "all" && requested_stage != name) continue;
        stage = name;
        Run(name, single, selected, requested_mode);
        ++stages_run;
    }
    Require(stages_run > 0, "unknown relation allocation stage");
    std::printf("checks=%zu stages=%zu failures=0\n", checks, stages_run);
    return 0;
}
