// DS3 关系纯模型：直接验证非空多方事实和旧输出，不通过 runtime 旁路制造世界状态。
#include <worldloom/kernel/world_relations.hpp>

#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kAddress{742, 3};
const char* stage = "initial";
std::size_t checks = 0;

void Require(bool condition, const char* reason) {
    ++checks;
    if (!condition) {
        std::fprintf(stderr, "FAIL stage=%s check=%zu reason=%s\n", stage, checks, reason);
        std::exit(1);
    }
}

RelationDefinitionSource Source(char text, u64 fingerprint = 91) {
    return {std::string(240, text), 1, fingerprint};
}

RelationSettlement Settlement(Revision revision = 1, WorldTime time = 0) {
    return {kAddress, revision, time, 400 + revision, 800 + revision};
}

std::map<PersistentIdentity, EntityState> Entities() {
    std::map<PersistentIdentity, EntityState> entities;
    for (u64 i = 1; i <= 6; ++i) {
        entities.emplace(PersistentIdentity{i}, EntityState{PersistentIdentity{i},
            {{31, PropertyValue(std::string(240, static_cast<char>('a' + i)))}}});
    }
    return entities;
}

RelationTypeDefinition Definition(u64 version = 1) {
    RelationTypeDefinition type;
    type.key = {100, version};
    type.meaning = "具有实际物件、持有者和见证人的唯一归属";
    type.source = Source('t', 1000 + version);
    type.roles = {
        {1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false}, {3, "见证人", 0, 2, false}};
    type.attributes = {
        {11, {11, PropertyValueKind::TEXT, true, "移交解释", ""}},
        {12, {12, PropertyValueKind::REAL, false, "可信程度", "无量纲"}}};
    return type;
}

RelationOptions Options() {
    RelationOptions options;
    options.limits.source = Source('c');
    const auto type = Definition();
    options.types.emplace(type.key, type);
    return options;
}

RelationFactSpec Spec(u64 owner = 2, WorldTime begin = 0, u64 version = 1) {
    RelationFactSpec spec;
    spec.type = {100, version};
    spec.endpoints = {{1, {1}}, {2, {owner}}, {3, {3}}, {3, {4}}};
    spec.attributes = {{11, PropertyValue(std::string(240, 'p'))}, {12, PropertyValue(f64{0.5})}};
    spec.begin = begin;
    return spec;
}

RelationEffect Create(const RelationFactSpec& spec) { return {RelationEffectKind::CREATE, {}, spec}; }
RelationEffect Close(u64 identity = 1) { return {RelationEffectKind::CLOSE, {identity}, {}}; }

RelationState Initial() {
    RelationState empty;
    empty.options = Options();
    RelationState result;
    const auto code = RelationModel::PrepareEffects(empty, Entities(), Settlement(), {Create(Spec())}, &result);
    Require(code == ErrorCode::SUCCESS, "非空初始多方关系准备成功");
    return result;
}

void Rejected(const RelationState& source, const std::vector<RelationEffect>& effects,
    ErrorCode expected = ErrorCode::SUCCESS) {
    const auto original = source;
    auto output = Initial();
    output.options.limits.source.id = std::string(250, 'o');
    const auto prior_output = output;
    auto boundary = Settlement(5, 10);
    for (const auto& [identity, fact] : source.facts) {
        (void)identity;
        boundary.revision = std::max(boundary.revision, fact.created.revision);
        boundary.time = std::max(boundary.time, fact.created.time);
        if (fact.closed.has_value()) {
            boundary.revision = std::max(boundary.revision, fact.closed->revision);
            boundary.time = std::max(boundary.time, fact.closed->time);
        }
    }
    std::string error(240, 'e');
    const auto code = RelationModel::PrepareEffects(source, Entities(), boundary, effects, &output, &error);
    Require(code != ErrorCode::SUCCESS, "非法效果真实拒绝");
    if (expected != ErrorCode::SUCCESS) Require(code == expected, "拒绝错误类别符合契约");
    Require(source == original, "失败保护完整非空来源");
    Require(output == prior_output, "失败保护完整非空旧输出");
    Require(!error.empty(), "拒绝有尽力诊断");
    auto alias = source;
    const auto alias_before = alias;
    Require(RelationModel::PrepareEffects(alias, Entities(), boundary, effects, &alias) !=
        ErrorCode::SUCCESS, "输入输出别名的非法效果拒绝");
    Require(alias == alias_before, "别名失败保护完整来源和输出");
}

void TestDeclarations() {
    stage = "declarations";
    const auto options = Options();
    Require(RelationModel::ValidateOptions(options) == ErrorCode::SUCCESS, "有效类型和配置");
    Require(RelationModel::ValidateOptions(RelationOptions{}) == ErrorCode::ERR_WORLD_DEFINITION_INVALID,
        "默认空来源不能冒称有效配置");
    auto empty = options;
    empty.types.clear();
    Require(RelationModel::ValidateOptions(empty) == ErrorCode::SUCCESS, "有效配置允许暂时没有类型");
    for (int bad = 0; bad < 16; ++bad) {
        auto invalid = options;
        auto& type = invalid.types.begin()->second;
        switch (bad) {
            case 0: invalid.limits.schema_version = 2; break;
            case 1: invalid.limits.source.id.clear(); break;
            case 2: invalid.limits.source.version = 0; break;
            case 3: invalid.limits.source.content_fingerprint = 0; break;
            case 4: invalid.limits.max_facts = 0; break;
            case 5: invalid.limits.max_facts = 1'000'001; break;
            case 6: type.key.version = 2; break;
            case 7: type.source.content_fingerprint = 0; break;
            case 8: type.meaning.clear(); break;
            case 9: type.roles.push_back(type.roles.front()); break;
            case 10: type.roles.front().min_count = 2; break;
            case 11: type.roles.front().max_count = 17; break;
            case 12: type.attributes.at(11).kind = static_cast<PropertyValueKind>(255); break;
            case 13: type.attributes.at(11).attribute_id = 19; break;
            case 14: type.roles.clear(); break;
            case 15: invalid.limits.max_attributes_per_fact = 1; break;
        }
        Require(RelationModel::ValidateOptions(invalid) != ErrorCode::SUCCESS, "错误声明或配置拒绝");
        Require(RelationModel::ValidateOptions(options) == ErrorCode::SUCCESS, "声明校验不改来源");
    }
    auto larger = options;
    larger.limits.max_facts = 500;
    larger.limits.source.version = 2;
    Require(RelationModel::ValidateOptions(larger) == ErrorCode::SUCCESS, "显式合法更大额度");
    auto text = options;
    text.limits.source.id.assign(static_cast<std::size_t>(kRelationMaxTextBytes) + 1, 'x');
    Require(RelationModel::ValidateOptions(text) != ErrorCode::SUCCESS, "单文本公开上限实际拒绝");
}

void TestNonemptyQueryAndCopies() {
    stage = "query-copy";
    const auto state = Initial();
    Require(RelationModel::ValidateState(state, Entities(), kAddress, 1, 0) == ErrorCode::SUCCESS,
        "非空状态与创建来源有效");
    const auto unsupported = RelationModel::Query(nullptr, {1}, 0);
    Require(unsupported.status == RelationQueryStatus::UNSUPPORTED && !unsupported.fact.has_value(), "无模型查询");
    const auto absent = RelationModel::Query(state, {9}, 0);
    Require(absent.status == RelationQueryStatus::NOT_FOUND && !absent.fact.has_value(), "无身份查询");
    Require(RelationModel::Query(state, {1}, -1).status == RelationQueryStatus::INACTIVE, "开始前不生效");
    auto owned = RelationModel::Query(state, {1}, 0);
    Require(owned.status == RelationQueryStatus::ACTIVE && owned.fact->spec.endpoints.size() == 4,
        "多方关系完整持有查询");
    Require(RelationModel::Query(state, {1}, 100).status == RelationQueryStatus::ACTIVE,
        "提供状态下可查询未来有效段");
    owned.fact->spec.attributes.at(11) = PropertyValue(std::string(240, 'z'));
    Require(std::get<std::string>(state.facts.at({1}).spec.attributes.at(11).StorageValue()) == std::string(240, 'p'),
        "查询副本编辑不改来源");
    auto movable = state;
    const auto copy_before = movable;
    const RelationState copy(std::move(movable));
    Require(copy == copy_before && movable == copy_before, "状态rvalue复制不消费非空来源");
    auto query = RelationModel::Query(state, {1}, 0);
    const auto query_before = query;
    const RelationQueryResult query_copy(std::move(query));
    Require(query == query_before && query_copy == query_before, "查询rvalue交付保留来源");
    static_assert(std::is_aggregate_v<RelationState> && std::is_aggregate_v<RelationFactSpec>);
    static_assert(!std::is_nothrow_move_constructible_v<RelationState>);
    static_assert(noexcept(std::declval<RelationState&>().Swap(std::declval<RelationState&>())));
}

void TestLogicalPayloadBudget() {
    stage = "logical-payload-budget";
    RelationOptions options;
    options.limits.source = Source('b');
    // 每条来源文本恰为合法单文本上限；只持有一份构造用文本和一份实际声明集，
    // 不复制巨大 options。第十六条加固定记账后超过总预算，删除一条应恢复合法。
    const std::string source_text(static_cast<std::size_t>(kRelationMaxTextBytes), 's');
    Require(options.limits.max_type_declarations >= 16, "类型数量额度足够，不以数量拒绝代替总预算");
    for (u64 i = 0; i < 16; ++i) {
        auto definition = Definition();
        definition.key.type_id = 100 + i;
        definition.source.id = source_text;
        Require(definition.source.id.size() == kRelationMaxTextBytes, "实际单文本恰为上限");
        options.types.emplace(definition.key, definition);
        if (i == 0) {
            Require(RelationModel::ValidateOptions(options) == ErrorCode::SUCCESS,
                "单份完整大文本类型声明确实合法");
        }
    }
    std::string error;
    Require(RelationModel::ValidateOptions(options, &error) != ErrorCode::SUCCESS,
        "十六份合法单文本加固定记账超过实际总逻辑预算");
    Require(error.find("预算") != std::string::npos, "总预算诊断区分类型数量和来源结构错误");
    options.types.erase(options.types.begin());
    Require(options.types.size() == 15 && RelationModel::ValidateOptions(options) == ErrorCode::SUCCESS,
        "删除一份后其余十五份同样大文本在总预算内合法");
}

void TestAtomicTransferAndHistory() {
    stage = "transfer-history";
    const auto before = Initial();
    const auto old_copy = before;
    const auto new_spec = Spec(5, 10);
    RelationState output;
    Require(RelationModel::PrepareEffects(before, Entities(), Settlement(2, 10),
        {Create(new_spec), Close(), Close()}, &output) == ErrorCode::SUCCESS,
        "创建在列表前的移交与重复关闭共同准备");
    Require(before == old_copy, "成功准备仍保护来源");
    Require(output.facts.size() == 2 && output.next_relation_id == 3, "移交新身份与历史事实保留");
    Require(output.facts.at({1}).spec == before.facts.at({1}).spec, "关闭不覆盖旧端点属性或计划");
    Require(output.facts.at({1}).closed == Settlement(2, 10), "关闭记录确切来源");
    Require(RelationModel::Query(output, {1}, 9).status == RelationQueryStatus::ACTIVE, "旧归属历史可查");
    Require(RelationModel::Query(output, {1}, 10).status == RelationQueryStatus::INACTIVE, "旧段右开");
    Require(RelationModel::Query(output, {2}, 10).status == RelationQueryStatus::ACTIVE, "新段左闭");
    auto alias = before;
    Require(RelationModel::PrepareEffects(alias, Entities(), Settlement(2, 10),
        {Close(), Create(new_spec)}, &alias) == ErrorCode::SUCCESS && alias == output,
        "别名成功且效果顺序不改变事实");
    auto conflict = output;
    conflict.facts.at({2}).spec.begin = 9;
    // 使用一致的较早创建来源表达当时登记的未来段，只让有效区间发生重叠。
    conflict.facts.at({2}).created = before.facts.at({1}).created;
    Require(RelationModel::ValidateState(conflict, Entities(), kAddress, 2, 10) ==
        ErrorCode::ERR_WORLD_MUTATION_CONFLICT, "已经终止的过去有效段仍参与唯一性");
    Rejected(before, {Close(), Create(new_spec), Create(new_spec)}, ErrorCode::ERR_WORLD_MUTATION_CONFLICT);
    auto invalid_tail = new_spec;
    invalid_tail.endpoints[1].entity = {99};
    Rejected(before, {Close(), Create(new_spec), Create(invalid_tail)}, ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND);
}

void TestCancelledAndFiniteSegments() {
    stage = "cancel-finite";
    RelationState empty;
    empty.options = Options();
    auto planned = Spec(2, 20);
    planned.planned_end = 30;
    RelationState future;
    Require(RelationModel::PrepareEffects(empty, Entities(), Settlement(), {Create(planned)}, &future) ==
        ErrorCode::SUCCESS, "真实未来计划关系");
    for (const WorldTime close_time : {WorldTime{5}, WorldTime{20}}) {
        RelationState cancelled;
        Require(RelationModel::PrepareEffects(future, Entities(), Settlement(2, close_time), {Close()}, &cancelled) ==
            ErrorCode::SUCCESS, "开始前或开始边界关闭形成取消");
        Require(cancelled.facts.at({1}).IsCancelled() && cancelled.facts.at({1}).spec == planned,
            "取消空段保留原计划");
        for (const WorldTime query_time : {WorldTime{0}, WorldTime{20}, WorldTime{29}, WorldTime{40}}) {
            Require(RelationModel::Query(cancelled, {1}, query_time).status == RelationQueryStatus::INACTIVE,
                "取消在任何查询时刻均不生效");
        }
        RelationState replacement;
        Require(RelationModel::PrepareEffects(cancelled, Entities(), Settlement(3, close_time),
            {Create(Spec(5, 20))}, &replacement) == ErrorCode::SUCCESS,
            "取消空段不制造唯一冲突且创建新身份");
        Require(replacement.facts.size() == 2, "取消事实仍占历史容量");
        Rejected(cancelled, {Close()});
    }
    auto finite = Spec();
    finite.planned_end = 5;
    RelationState ended;
    Require(RelationModel::PrepareEffects(empty, Entities(), Settlement(), {Create(finite)}, &ended) ==
        ErrorCode::SUCCESS, "有限计划区间");
    RelationState closed;
    Require(RelationModel::PrepareEffects(ended, Entities(), Settlement(2, 10), {Close()}, &closed) ==
        ErrorCode::SUCCESS, "过计划结束仍可记录一次终止");
    Require(RelationModel::Query(closed, {1}, 4).status == RelationQueryStatus::ACTIVE &&
        RelationModel::Query(closed, {1}, 5).status == RelationQueryStatus::INACTIVE, "终止不能延长计划区间");
}

void TestInvalidFactsAndEffects() {
    stage = "invalid";
    const auto before = Initial();
    for (int bad = 0; bad < 13; ++bad) {
        auto spec = Spec(5, 10);
        switch (bad) {
            case 0: spec.type.version = 7; break;
            case 1: spec.endpoints[0].role_id = 77; break;
            case 2: spec.endpoints.push_back(spec.endpoints[0]); break;
            case 3: spec.endpoints[1].entity = {1}; break;
            case 4: spec.endpoints.erase(spec.endpoints.begin()); break;
            case 5: spec.attributes.erase(11); break;
            case 6: spec.attributes.emplace(17, PropertyValue(true)); break;
            case 7: spec.attributes.at(11) = PropertyValue(i64{3}); break;
            case 8: spec.attributes.at(12) = PropertyValue(std::numeric_limits<f64>::infinity()); break;
            case 9: spec.planned_end = 10; break;
            case 10: spec.planned_end = 9; break;
            case 11: spec.begin = 9; break;
            case 12: spec.attributes.at(11) = PropertyValue(); break;
        }
        Rejected(before, {Close(), Create(spec)});
    }
    auto bad_create = Create(Spec(5, 10));
    bad_create.identity = {3};
    Rejected(before, {bad_create});
    auto bad_close = Close();
    bad_close.spec = Spec();
    Rejected(before, {bad_close});
    Rejected(before, {{static_cast<RelationEffectKind>(255), {}, {}}});
    Rejected(before, {Close(99)});
    Require(RelationModel::PrepareEffects(before, Entities(), Settlement(), {}, nullptr) != ErrorCode::SUCCESS,
        "空候选输出拒绝");
    auto optional = Spec(5, 10);
    optional.attributes.erase(12);
    RelationState optional_output;
    Require(RelationModel::PrepareEffects(before, Entities(), Settlement(2, 10), {Close(), Create(optional)},
        &optional_output) == ErrorCode::SUCCESS, "可选属性可缺省");
    auto allowed = before;
    allowed.options.types.at({100, 1}).allow_entity_across_roles = true;
    auto same_entity = Spec(1, 10);
    RelationState allowed_output;
    Require(RelationModel::PrepareEffects(allowed, Entities(), Settlement(2, 10), {Close(), Create(same_entity)},
        &allowed_output) == ErrorCode::SUCCESS, "显式允许同实体跨角色");
}

void TestVersionsAndSources() {
    stage = "versions-source";
    auto state = Initial();
    auto next = Definition(2);
    next.attributes.at(12).kind = PropertyValueKind::BOOLEAN;
    state.options.types.emplace(next.key, next);
    Require(RelationModel::ValidateState(state, Entities(), kAddress, 1, 0) == ErrorCode::SUCCESS,
        "旧属性由保留原版本解释");
    auto spec = Spec(5, 10, 2);
    spec.attributes.at(12) = PropertyValue(true);
    RelationState transfer;
    Require(RelationModel::PrepareEffects(state, Entities(), Settlement(2, 10), {Create(spec), Close()}, &transfer) ==
        ErrorCode::SUCCESS, "跨版本移交相邻区间");
    auto overlapping = transfer;
    overlapping.facts.at({2}).spec.begin = 9;
    overlapping.facts.at({2}).created = state.facts.at({1}).created;
    Require(RelationModel::ValidateState(overlapping, Entities(), kAddress, 2, 10) ==
        ErrorCode::ERR_WORLD_MUTATION_CONFLICT, "不同保留版本不能绕过稳定角色唯一性");
    for (int bad = 0; bad < 6; ++bad) {
        auto options = state.options;
        auto& newer = options.types.at({100, 2});
        switch (bad) {
            case 0: newer.meaning = "不同含义"; break;
            case 1: newer.roles[0].meaning = "别的物件"; break;
            case 2: newer.roles[0].unique = false; break;
            case 3: newer.roles[0].max_count = 17; break;
            case 4: newer.roles.erase(newer.roles.begin()); break;
            case 5: newer.allow_entity_across_roles = true; break;
        }
        Require(RelationModel::ValidateOptions(options) == ErrorCode::ERR_WORLD_DEFINITION_INVALID,
            "稳定类型角色约束跨版本不可默改");
    }
    state.facts.at({1}).created.address.branch_id = 1;
    Require(RelationModel::ValidateState(state, Entities(), kAddress, 1, 0) == ErrorCode::SUCCESS,
        "保留同世界祖先分支来源");
    for (int bad = 0; bad < 7; ++bad) {
        auto invalid = state;
        auto& created = invalid.facts.at({1}).created;
        switch (bad) {
            case 0: created.address.world_id += 1; break;
            case 1: created.address.branch_id = 0; break;
            case 2: created.revision = 0; break;
            case 3: created.action_id = 0; break;
            case 4: created.rule_id = 0; break;
            case 5: created.time = 1; break;
            case 6: invalid.facts.at({1}).closed = Settlement(1, -1); break;
        }
        Require(RelationModel::ValidateState(invalid, Entities(), kAddress, 1, 0) != ErrorCode::SUCCESS,
            "事实来源完整且不能超出边界或倒退");
    }
}

void TestVersionCardinalityEvolution() {
    stage = "version-cardinality-policy";
    auto before = Initial();
    const auto old_spec = before.facts.at({1}).spec;
    auto next = Definition(2);
    next.roles[0].max_count = 2;
    before.options.types.emplace(next.key, next);
    Require(RelationModel::ValidateOptions(before.options) == ErrorCode::SUCCESS,
        "显式新版本可以增加角色基数且保留稳定含义与唯一性");
    Require(before.options.types.at({100, 1}).roles[0].max_count == 1 &&
        before.options.types.at({100, 2}).roles[0].max_count == 2, "新旧基数声明分别保留");
    auto spec = Spec(5, 10, 2);
    spec.endpoints.push_back({1, {6}});
    RelationState result;
    Require(RelationModel::PrepareEffects(before, Entities(), Settlement(2, 10), {Create(spec), Close()}, &result) ==
        ErrorCode::SUCCESS, "新版本真实两个物件事实与旧事实原子移交");
    Require(result.facts.at({1}).spec == old_spec && result.facts.at({2}).spec.type == RelationTypeKey{100, 2},
        "新事实用新版本，旧事实仍保存原版本与端点");
    Require(result.facts.at({1}).spec.endpoints.size() == 4 && result.facts.at({2}).spec.endpoints.size() == 5,
        "查询所用完整历史不补写新基数端点");
    Require(RelationModel::ValidateState(result, Entities(), kAddress, 2, 10) == ErrorCode::SUCCESS,
        "新旧版本基数独立解释且历史相邻有效");
    auto invalid_old = result;
    invalid_old.facts.at({1}).spec.endpoints.push_back({1, {6}});
    Require(RelationModel::ValidateState(invalid_old, Entities(), kAddress, 2, 10) ==
        ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "旧v1不能借新v2的max2绕过原max1");
}

void TestCapacityAndSequence() {
    stage = "capacity-sequence";
    auto state = Initial();
    auto capped = state;
    capped.options.limits.max_facts = 1;
    Rejected(capped, {Close(), Create(Spec(5, 10))});
    auto budget = state;
    budget.options.limits.max_effects_per_settlement = 1;
    Rejected(budget, {Close(), Close()}, ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED);
    auto options = state.options;
    options.limits.max_type_declarations = 1;
    const auto second = Definition(2);
    options.types.emplace(second.key, second);
    Require(RelationModel::ValidateOptions(options) != ErrorCode::SUCCESS, "旧类型版本占总声明容量");
    auto invalid = state;
    invalid.next_relation_id = 1;
    Require(RelationModel::ValidateState(invalid, Entities(), kAddress, 1, 0) != ErrorCode::SUCCESS,
        "非零下一序列必须大于最大历史身份");
    invalid.next_relation_id = 0;
    Require(RelationModel::ValidateState(invalid, Entities(), kAddress, 1, 0) != ErrorCode::SUCCESS,
        "未分配最大身份时零游标非法");
    const auto maximum = std::numeric_limits<u64>::max();
    auto exhausted = state;
    const auto fact = exhausted.facts.at({1});
    exhausted.facts.clear();
    exhausted.facts.emplace(RelationIdentity{maximum}, fact);
    exhausted.next_relation_id = 0;
    Require(RelationModel::ValidateState(exhausted, Entities(), kAddress, 1, 0) == ErrorCode::SUCCESS,
        "分配过最大身份后的零耗尽游标合法");
    Rejected(exhausted, {Create(Spec(5, 10))}, ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED);
    RelationState closed;
    Require(RelationModel::PrepareEffects(exhausted, Entities(), Settlement(2, 10), {Close(maximum)}, &closed) ==
        ErrorCode::SUCCESS && closed.next_relation_id == 0, "耗尽仍可关闭已有关系");
    auto last_available = state;
    last_available.next_relation_id = maximum;
    RelationState final;
    Require(RelationModel::PrepareEffects(last_available, Entities(), Settlement(2, 10),
        {Close(), Create(Spec(5, 10))}, &final) == ErrorCode::SUCCESS &&
        final.facts.contains({maximum}) && final.next_relation_id == 0, "最大身份只分配一次且形成合法耗尽");
}

void TestPublishedSettlementBoundaries() {
    stage = "published-boundary";
    std::size_t failures = 0;
    const auto observe = [&failures](bool condition, const char* reason) {
        ++checks;
        if (!condition) {
            ++failures;
            std::fprintf(stderr, "FAIL stage=%s check=%zu reason=%s\n", stage, checks, reason);
        }
    };
    // 同结算创建再关闭未提供临时身份语义；即使关闭来源逐字段相同，旧ID也必须
    // 在下一发布修订关闭。分别检查直接验证、普通准备和别名输出，累计保存真实失败。
    const auto initial = Initial();
    for (const WorldTime time : {WorldTime{0}, WorldTime{1}}) {
        auto output = initial;
        output.options.limits.source.id = std::string(250, 'o');
        const auto old_output = output;
        const auto boundary = Settlement(1, time);
        observe(RelationModel::PrepareEffects(initial, Entities(), boundary, {Close()}, &output) !=
            ErrorCode::SUCCESS, "关闭不得复用创建修订");
        observe(output == old_output, "同修订非法关闭保护非空旧输出");
        auto alias = initial;
        observe(RelationModel::PrepareEffects(alias, Entities(), boundary, {Close()}, &alias) !=
            ErrorCode::SUCCESS, "同修订关闭别名入口拒绝");
        observe(alias == initial, "同修订关闭别名失败保护来源");
        auto restored = initial;
        restored.facts.at({1}).closed = boundary;
        observe(RelationModel::ValidateState(restored, Entities(), kAddress, 2, 10) !=
            ErrorCode::SUCCESS, "历史直接验证同样拒绝复用创建修订");
    }
    auto same_boundary = initial;
    auto second_fact = initial.facts.at({1});
    second_fact.spec.endpoints[0].entity = {6};
    second_fact.spec.begin = 2;
    same_boundary.facts.emplace(RelationIdentity{2}, second_fact);
    same_boundary.next_relation_id = 3;
    Require(RelationModel::ValidateState(same_boundary, Entities(), kAddress, 2, 10) == ErrorCode::SUCCESS,
        "同发布来源一致的两个独立物件事实合法");
    for (int field = 0; field < 3; ++field) {
        auto invalid = same_boundary;
        auto& created = invalid.facts.at({2}).created;
        if (field == 0) created.time = 1;
        if (field == 1) ++created.action_id;
        if (field == 2) ++created.rule_id;
        observe(RelationModel::ValidateState(invalid, Entities(), kAddress, 2, 10) != ErrorCode::SUCCESS,
            "同地址同修订创建来源的时间行动规则必须一致");
    }
    same_boundary.facts.at({1}).closed = Settlement(2, 5);
    same_boundary.facts.at({2}).closed = Settlement(2, 5);
    Require(RelationModel::ValidateState(same_boundary, Entities(), kAddress, 2, 10) == ErrorCode::SUCCESS,
        "同发布来源一致的两次关闭合法");
    for (int field = 0; field < 3; ++field) {
        auto invalid = same_boundary;
        auto& closed = *invalid.facts.at({2}).closed;
        if (field == 0) closed.time = 6;
        if (field == 1) ++closed.action_id;
        if (field == 2) ++closed.rule_id;
        observe(RelationModel::ValidateState(invalid, Entities(), kAddress, 2, 10) != ErrorCode::SUCCESS,
            "同地址同修订关闭来源的时间行动规则必须一致");
    }
    auto mixed = same_boundary;
    mixed.facts.at({2}).closed.reset();
    mixed.facts.at({2}).created = Settlement(2, 5);
    mixed.facts.at({2}).spec.begin = 7;
    Require(RelationModel::ValidateState(mixed, Entities(), kAddress, 2, 10) == ErrorCode::SUCCESS,
        "同发布的一次关闭与另一个物件创建来源一致");
    for (int field = 0; field < 3; ++field) {
        auto invalid = mixed;
        auto& created = invalid.facts.at({2}).created;
        if (field == 0) created.time = 6;
        if (field == 1) ++created.action_id;
        if (field == 2) ++created.rule_id;
        observe(RelationModel::ValidateState(invalid, Entities(), kAddress, 2, 10) != ErrorCode::SUCCESS,
            "同地址同修订关闭与创建共用一致的发布来源");
    }
    std::printf("published boundary failures=%zu\n", failures);
    Require(failures == 0, "发布边界一致性及旧输出全部满足");
}

RelationState SourceOrderState(int family) {
    auto state = Initial();
    RelationFact first{Spec(2, 10), Settlement(2, 10), std::nullopt};
    RelationFact second{Spec(5, 5), Settlement(3, 5), std::nullopt};
    second.spec.endpoints[0].entity = {6};
    if (family == 1) {
        first.spec.begin = 0;
        first.created = Settlement(1, 0);
        first.closed = Settlement(2, 10);
    } else if (family == 2) {
        second.spec.begin = 0;
        second.created = Settlement(1, 0);
        second.closed = Settlement(3, 5);
    } else if (family == 3) {
        first.spec.begin = 0;
        first.created = Settlement(1, 0);
        first.closed = Settlement(3, 10);
        second.spec.begin = 0;
        second.created = Settlement(2, 0);
        second.closed = Settlement(4, 5);
    }
    state.facts.clear();
    state.facts.emplace(RelationIdentity{1}, first);
    state.facts.emplace(RelationIdentity{2}, second);
    state.next_relation_id = 3;
    return state;
}

void TestPublicationTimeOrder() {
    stage = "publication-time-order";
    std::size_t failures = 0;
    const auto observe = [&failures](bool condition, const char* reason) {
        ++checks;
        if (!condition) {
            ++failures;
            std::fprintf(stderr, "FAIL stage=%s check=%zu reason=%s\n", stage, checks, reason);
        }
    };
    for (int family = 0; family < 4; ++family) {
        // 四类均保证各事实的创建/关闭局部时间及修订合法，仅不同发布间的时间倒退。
        const auto source = SourceOrderState(family);
        const auto original = source;
        observe(RelationModel::ValidateState(source, Entities(), kAddress, 10, 30) ==
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "同地址按修订排列的历史发布时间不能倒退");
        auto output = Initial();
        output.options.limits.source.id = std::string(250, 'o');
        const auto old_output = output;
        auto spec = Spec(5, 30);
        spec.endpoints[0].entity = {2};
        observe(RelationModel::PrepareEffects(source, Entities(), Settlement(10, 30), {Create(spec)}, &output) ==
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "准备前拒绝倒退源历史");
        observe(output == old_output, "非法源历史保护非空旧输出");
        observe(source == original, "非法历史检查保护完整来源");
        auto alias = source;
        observe(RelationModel::PrepareEffects(alias, Entities(), Settlement(10, 30), {Create(spec)}, &alias) ==
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "别名准备拒绝倒退源历史");
        observe(alias == original, "别名拒绝不附加后续合法效果");
    }
    auto monotonic = SourceOrderState(0);
    monotonic.facts.at({1}).created.time = 5;
    monotonic.facts.at({1}).spec.begin = 5;
    monotonic.facts.at({2}).created.time = 10;
    monotonic.facts.at({2}).spec.begin = 10;
    Require(RelationModel::ValidateState(monotonic, Entities(), kAddress, 10, 30) == ErrorCode::SUCCESS,
        "同地址时间递增的修订合法");
    monotonic.facts.at({2}).created.time = 5;
    monotonic.facts.at({2}).spec.begin = 5;
    Require(RelationModel::ValidateState(monotonic, Entities(), kAddress, 10, 30) == ErrorCode::SUCCESS,
        "同地址不同修订可以具有相同时间");
    auto separate_branches = SourceOrderState(0);
    separate_branches.facts.at({2}).created.address.branch_id += 1;
    Require(RelationModel::ValidateState(separate_branches, Entities(), kAddress, 10, 30) == ErrorCode::SUCCESS,
        "不同来源分支的时间不跨地址比较");
    std::printf("publication time order failures=%zu\n", failures);
    Require(failures == 0, "所有发布类型组合的时间顺序及旧输出保护满足");
}
} // namespace

int main() {
    TestDeclarations();
    TestLogicalPayloadBudget();
    TestNonemptyQueryAndCopies();
    TestAtomicTransferAndHistory();
    TestCancelledAndFiniteSegments();
    TestInvalidFactsAndEffects();
    TestVersionsAndSources();
    TestCapacityAndSequence();
    TestPublishedSettlementBoundaries();
    TestVersionCardinalityEvolution();
    TestPublicationTimeOrder();
    std::printf("world relations checks=%zu status=passed\n", checks);
    return 0;
}
