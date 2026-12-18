// 显式迁移采用证明：仅真实转换生成的独立候选可以升级正式世界版本。
#include <worldloom/kernel/world_runtime.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kAddress{759, 1};
unsigned checks = 0;
unsigned failures = 0;
const char* stage = "initial";

void Check(bool ok, const char* reason) {
    ++checks;
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "FAIL stage=%s check=%u %s\n", stage, checks, reason);
    }
}

void Require(bool ok, const char* reason) {
    Check(ok, reason);
    if (!ok) std::exit(2);
}

RelationOptions Options() {
    RelationOptions options;
    options.limits.source = {"migration-capacity", 1, 5901};
    RelationTypeDefinition type;
    type.key = {100, 1};
    type.meaning = "物件归属";
    type.source = {"migration-ownership", 1, 5902};
    type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false},
                  {3, "见证人", 1, 1, false}};
    type.attributes = {{31, {31, PropertyValueKind::TEXT, true, "移交说明", ""}}};
    options.types.emplace(type.key, type);
    return options;
}

RuleImplementationSource Source(RuleId id) {
    return {"migration-rule-" + std::to_string(id), 1, 5900 + id};
}

ActionRequest Request(const WorldRuntime& runtime, RuleId rule, u64 key) {
    ActionRequest request;
    request.address = runtime.GetAddress();
    request.actor = {2};
    request.target = {1};
    request.rule_id = rule;
    request.request_id = key;
    request.parameters = "正式请求";
    return request;
}

void Bind(WorldRuntime& runtime) {
    Require(runtime.RegisterRule(11, [](const ActionSnapshot& view) {
        RelationFactSpec spec;
        spec.type = {100, 1};
        spec.endpoints = {{1, {1}}, {2, {2}}, {3, {3}}};
        spec.attributes = {{31, PropertyValue(std::string("正式移交"))}};
        spec.begin = view.time;
        ActionEvaluation value;
        value.state = ActionState::COMPLETED;
        value.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
        return value;
    }, Source(11)) == ErrorCode::SUCCESS, "移交规则实际安装");
    Require(runtime.RegisterRule(12, [](const ActionSnapshot& view) {
        ActionEvaluation value;
        value.state = view.request.requested_state;
        if (view.request.action_id == 0)
            value.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-3})}};
        return value;
    }, Source(12)) == ErrorCode::SUCCESS, "预约规则实际安装");
    Require(runtime.RegisterRule(13, [](const ActionSnapshot& view) {
        ActionEvaluation value;
        value.state = ActionState::COMPLETED;
        value.mutations = {{view.request.target, 1, MutationOp::ADD, PropertyValue(i64{1})}};
        return value;
    }, Source(13)) == ErrorCode::SUCCESS, "字段规则实际安装");
}

std::unique_ptr<WorldRuntime> Target(DefinitionVersion definition = 3,
                                     TimeDomainVersion time_version = 4) {
    auto runtime = std::make_unique<WorldRuntime>(kAddress, 4, 0, definition, time_version, Options());
    Bind(*runtime);
    return runtime;
}

std::unique_ptr<WorldRuntime> Initial(bool active = false) {
    auto runtime = Target(2, 3);
    for (u64 id = 1; id <= 3; ++id)
        Require(runtime->CreateEntity({id}, {{1, PropertyValue(i64{10})}}).Succeeded(),
                "来源实体正式创建");
    const auto receipt = runtime->SubmitAction(Request(*runtime, 11, 201));
    Require(receipt.Succeeded() && receipt.relation_effect_count == 1,
            "来源行动正式建立非空关系");
    if (active) {
        const auto started = runtime->StartLongAction(Request(*runtime, 12, 301));
        Require(started.Succeeded() && started.state == ActionState::PREPARED,
                "来源长行动正式预约");
    }
    Require(WorldRuntime::CheckCheckpoint(runtime->ExportCheckpoint()) == ErrorCode::SUCCESS,
            "来源完整边界有效");
    return runtime;
}

WorldCheckpoint Converted(const WorldCheckpoint& source, DefinitionVersion definition = 3,
                          TimeDomainVersion time_version = 4) {
    auto output = source;
    output.definition_version = definition;
    output.time_domain_version = time_version;
    output.entities.at({1}).fields.at(1) = PropertyValue(i64{88});
    return output;
}

ErrorCode Migrate(const WorldCheckpoint& source, WorldRuntime& target,
                     DefinitionVersion definition = 3, TimeDomainVersion time_version = 4) {
    return target.RestoreCheckpointWithMigration(source,
        [definition, time_version](const WorldCheckpoint& input, WorldCheckpoint* output, std::string*) {
            *output = Converted(input, definition, time_version);
            return ErrorCode::SUCCESS;
        });
}

void TestOrdinaryCandidate() {
    stage = "ordinary-candidate";
    auto owner = Initial();
    const auto boundary = owner->CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> candidate;
    Require(owner->CloneForCheckpoint(boundary.checkpoint, &candidate) == ErrorCode::SUCCESS,
            "普通候选复制完整边界与实际规则");
    Require(candidate->SubmitAction(Request(*candidate, 13, 401)).Succeeded(),
            "普通候选真实执行字段行动");
    const auto expected = candidate->ExportCheckpoint();
    Check(owner->CommitCandidateIfUnchanged(boundary, *candidate, nullptr, &expected) == ErrorCode::SUCCESS,
          "同版本普通候选无需迁移证明");
    Check(owner->ExportCheckpoint() == expected && candidate->ExportCheckpoint() == expected,
          "普通采用完整交付且保护候选");
    Check(owner->SubmitAction(Request(*owner, 13, 402)).Succeeded() &&
          owner->ReadField({1}, 1) == PropertyValue(i64{12}),
          "普通采用后的实际规则继续生效");
}

void TestExplicitVersionChanges() {
    for (unsigned variant = 0; variant != 3; ++variant) {
        const char* stages[] = {"explicit-definition-upgrade", "explicit-time-version-upgrade", "explicit-both-upgrade"};
        stage = stages[variant];
        const DefinitionVersion definition = variant == 1 ? 2 : 3;
        const TimeDomainVersion time_version = variant == 0 ? 3 : 4;
        auto owner = Initial();
        const auto boundary = owner->CaptureAdoptionBoundary();
        const auto source = boundary.checkpoint;
        auto candidate = Target(definition, time_version);
        Require(Migrate(source, *candidate, definition, time_version) == ErrorCode::SUCCESS,
                "真实显式转换完成");
        const auto expected = Converted(source, definition, time_version);
        Check(candidate->ExportCheckpoint() == expected, "显式转换仅改变已有字段及明确版本");
        Check(expected.actions == source.actions && expected.events == source.events &&
              expected.relations == source.relations && expected.receipts == source.receipts &&
              expected.active_actions == source.active_actions && expected.branch == source.branch,
              "显式转换保留全部来源历史及出生链");
        Check(expected.events.back().origin.definition_version == 2 &&
              expected.events.back().origin.time_domain_version == 3,
              "当前新版本不改写末项历史版本");
        Check(owner->ExportCheckpoint() == source, "独立显式转换保护正式来源世界");
        Check(owner->CommitCandidateIfUnchanged(boundary, *candidate) == ErrorCode::SUCCESS,
              "带真实转换证明的版本候选采用成功");
        Check(owner->ExportCheckpoint() == expected && candidate->ExportCheckpoint() == expected,
              "版本采用共同交付且保护独立候选");
        Check(owner->CommitCandidateIfUnchanged(boundary, *candidate) != ErrorCode::SUCCESS &&
              owner->ExportCheckpoint() == expected && candidate->ExportCheckpoint() == expected,
              "重复使用旧采用边界拒绝且保护双方");
    }
}

void TestMigrationThenFormalEvolution() {
    stage = "proof-and-formal-evolution";
    auto owner = Initial(true);
    const auto boundary = owner->CaptureAdoptionBoundary();
    const auto source = boundary.checkpoint;
    auto candidate = Target();
    Require(Migrate(source, *candidate) == ErrorCode::SUCCESS, "活动历史显式转换完成");
    Check(candidate->ExportCheckpoint().active_actions == source.active_actions,
          "迁移保留实际已扣预约及原实现绑定");
    Require(candidate->CreateEntity({}, {{1, PropertyValue(i64{20})}}).Succeeded(),
            "迁移后通过正式入口创建新实体");
    Require(candidate->SubmitAction(Request(*candidate, 13, 401)).Succeeded(),
            "迁移后通过正式行动修改当前字段");
    const auto action_id = source.active_actions.begin()->first;
    Require(candidate->AdvanceLongAction(action_id, ActionState::CANCELLED, 1, 302).Succeeded(),
            "迁移后旧行动按原绑定正式取消");
    const auto expected = candidate->ExportCheckpoint();
    Check(expected.entities.at({1}).fields.at(1) == PropertyValue(i64{89}) &&
          expected.entities.at({2}).fields.at(1) == PropertyValue(i64{10}),
          "新字段效果与原预约退款实际正确");
    Check(expected.events.size() > source.events.size() &&
          std::equal(source.events.begin(), source.events.end(), expected.events.begin()) &&
          expected.events.back().origin.definition_version == 3 &&
          expected.events.back().origin.time_domain_version == 4,
          "新发布使用当前版本且保留完整旧事件前缀");
    Check(owner->CommitCandidateIfUnchanged(boundary, *candidate) == ErrorCode::SUCCESS,
          "迁移证明允许随后真实正式演化");
    Check(owner->ExportCheckpoint() == expected && candidate->ExportCheckpoint() == expected,
          "迁移及后续演化共同完整采用");
    Check(owner->SubmitAction(Request(*owner, 13, 402)).Succeeded() &&
          owner->ReadField({1}, 1) == PropertyValue(i64{90}),
          "迁移采用后的实际规则继续生效");
}

void TestNumericVersionWithoutProof() {
    for (unsigned variant = 0; variant != 3; ++variant) {
        const char* stages[] = {"numeric-version-only", "numeric-version-and-fields", "numeric-version-and-publication"};
        stage = stages[variant];
        auto owner = Initial();
        const auto boundary = owner->CaptureAdoptionBoundary();
        auto raw = boundary.checkpoint;
        raw.definition_version = 3;
        raw.time_domain_version = 4;
        if (variant != 0) raw.entities.at({1}).fields.at(1) = PropertyValue(i64{88});
        Require(WorldRuntime::CheckCheckpoint(raw) == ErrorCode::SUCCESS,
                "数字版本候选历史结构有效");
        auto candidate = Target();
        Require(candidate->RestoreCheckpoint(raw) == ErrorCode::SUCCESS,
                "实际目标安装允许新实例自包含恢复");
        if (variant == 2)
            Require(candidate->AdvanceTime(1) == ErrorCode::SUCCESS,
                    "无迁移证明候选仍可真实发布新时刻");
        const auto before_candidate = candidate->ExportCheckpoint();
        Check(owner->CommitCandidateIfUnchanged(boundary, *candidate) != ErrorCode::SUCCESS,
              "只有数字版本的候选不能升级正式世界");
        Check(owner->ExportCheckpoint() == boundary.checkpoint &&
              candidate->ExportCheckpoint() == before_candidate,
              "缺迁移证明拒绝保护正式世界与候选");
    }
}

void TestProofMustUseExactSource() {
    stage = "proof-source-mismatch";
    auto owner = Initial();
    const auto boundary = owner->CaptureAdoptionBoundary();
    auto alien = boundary.checkpoint;
    alien.entities.at({1}).fields.at(1) = PropertyValue(i64{77});
    Require(WorldRuntime::CheckCheckpoint(alien) == ErrorCode::SUCCESS,
            "不同当前字段的来源仍结构有效");
    const auto original_alien = alien;
    auto candidate = Target();
    Require(Migrate(alien, *candidate) == ErrorCode::SUCCESS,
            "独立目标真实转换不同来源");
    const auto before_candidate = candidate->ExportCheckpoint();
    Check(owner->CommitCandidateIfUnchanged(boundary, *candidate) != ErrorCode::SUCCESS,
          "迁移证明来源必须等于确切正式采用边界");
    Check(owner->ExportCheckpoint() == boundary.checkpoint &&
          candidate->ExportCheckpoint() == before_candidate && alien == original_alien,
          "来源不匹配拒绝保护全部完整状态");
}

void TestFailedOperationsPreserveProof() {
    stage = "failed-operations-preserve-proof";
    auto owner = Initial();
    const auto boundary = owner->CaptureAdoptionBoundary();
    auto candidate = Target();
    Require(Migrate(boundary.checkpoint, *candidate) == ErrorCode::SUCCESS,
            "先建立真实显式迁移证明");
    const auto expected = candidate->ExportCheckpoint();
    auto changed = expected;
    changed.entities.at({1}).fields.at(1) = PropertyValue(i64{999});
    Check(candidate->RestoreCheckpoint(changed) != ErrorCode::SUCCESS &&
          candidate->ExportCheckpoint() == expected,
          "同边界字段替换失败保护候选与已有迁移证明");
    Check(owner->CommitCandidateIfUnchanged(boundary, *candidate, nullptr, &changed) != ErrorCode::SUCCESS &&
          owner->ExportCheckpoint() == boundary.checkpoint && candidate->ExportCheckpoint() == expected,
          "错误候选期望拒绝保护双方及原证明");
    for (unsigned failure = 0; failure != 3; ++failure) {
        bool called = false;
        const auto code = candidate->RestoreCheckpointWithMigration(boundary.checkpoint,
            [&](const WorldCheckpoint& input, WorldCheckpoint* output, std::string*) {
                called = true;
                if (failure == 0) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
                if (failure == 1) throw std::runtime_error("迁移转换失败");
                *output = Converted(input);
                output->relations.Get()->facts.begin()->second.spec.attributes.at(31) =
                    PropertyValue(std::string("改写过去移交"));
                Require(WorldRuntime::CheckCheckpoint(*output) == ErrorCode::SUCCESS,
                        "历史改写输出保留有效结构来源");
                return ErrorCode::SUCCESS;
            });
        Check(called && code != ErrorCode::SUCCESS, "转换拒绝异常与历史改写实际失败");
        Check(candidate->ExportCheckpoint() == expected && owner->ExportCheckpoint() == boundary.checkpoint,
              "迁移失败保护已有目标证明和正式来源");
    }
    Check(owner->CommitCandidateIfUnchanged(boundary, *candidate) == ErrorCode::SUCCESS &&
          owner->ExportCheckpoint() == expected && candidate->ExportCheckpoint() == expected,
          "失败后原真实证明仍能完成采用");
}

void TestRawCloneHasNoProof() {
    stage = "raw-clone-has-no-proof";
    auto owner = Initial();
    const auto boundary = owner->CaptureAdoptionBoundary();
    auto candidate = Target();
    Require(Migrate(boundary.checkpoint, *candidate) == ErrorCode::SUCCESS,
            "先建立真实迁移候选");
    const auto expected = candidate->ExportCheckpoint();
    std::unique_ptr<WorldRuntime> clone;
    Require(candidate->CloneForCheckpoint(expected, &clone) == ErrorCode::SUCCESS &&
            clone->ExportCheckpoint() == expected, "同址原样克隆完整迁移结果");
    Check(owner->CommitCandidateIfUnchanged(boundary, *clone) != ErrorCode::SUCCESS &&
          owner->ExportCheckpoint() == boundary.checkpoint && clone->ExportCheckpoint() == expected,
          "克隆检查点应被迁移凭证校验拒绝");
    Check(candidate->ExportCheckpoint() == expected &&
          owner->CommitCandidateIfUnchanged(boundary, *candidate) == ErrorCode::SUCCESS &&
          owner->ExportCheckpoint() == expected,
          "克隆拒绝不损害原真实迁移候选");
}

void TestStaleProofAndRetry() {
    stage = "stale-proof-and-retry";
    auto owner = Initial();
    const auto boundary = owner->CaptureAdoptionBoundary();
    auto candidate = Target();
    Require(Migrate(boundary.checkpoint, *candidate) == ErrorCode::SUCCESS,
            "先捕获原边界的真实转换证明");
    const auto original_candidate = candidate->ExportCheckpoint();
    Require(owner->AdvanceTime(1) == ErrorCode::SUCCESS, "正式来源发生合法新发布");
    const auto latest = owner->ExportCheckpoint();
    Check(owner->CommitCandidateIfUnchanged(boundary, *candidate) != ErrorCode::SUCCESS &&
          owner->ExportCheckpoint() == latest && candidate->ExportCheckpoint() == original_candidate,
          "陈旧采用边界拒绝保护新发布和迁移候选");
    const auto latest_boundary = owner->CaptureAdoptionBoundary();
    Check(owner->CommitCandidateIfUnchanged(latest_boundary, *candidate) != ErrorCode::SUCCESS &&
          owner->ExportCheckpoint() == latest && candidate->ExportCheckpoint() == original_candidate,
          "旧来源证明不能匹配新的完整采用边界");
    Require(Migrate(latest, *candidate) == ErrorCode::SUCCESS,
            "同候选按最新真实来源重新执行显式转换");
    const auto expected = Converted(latest);
    Check(owner->CommitCandidateIfUnchanged(latest_boundary, *candidate) == ErrorCode::SUCCESS &&
          owner->ExportCheckpoint() == expected && candidate->ExportCheckpoint() == expected,
          "更新来源证明后同对象采用重试成功");
}
}

int main() {
    TestOrdinaryCandidate();
    TestExplicitVersionChanges();
    TestMigrationThenFormalEvolution();
    TestNumericVersionWithoutProof();
    TestProofMustUseExactSource();
    TestFailedOperationsPreserveProof();
    TestRawCloneHasNoProof();
    TestStaleProofAndRetry();
    std::printf("world migration proof checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
