// 关系历史保护：真实行动建立事实，恢复与显式迁移不得改写已发布历史。
#include <worldloom/kernel/world_runtime.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kAddress{758, 1};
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
    options.limits.source = {"history-capacity", 1, 5801};
    RelationTypeDefinition type;
    type.key = {100, 1};
    type.meaning = "物件归属";
    type.source = {"history-ownership", 1, 5802};
    type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false},
                  {3, "见证人", 1, 1, false}};
    type.attributes = {{31, {31, PropertyValueKind::TEXT, true, "移交说明", ""}}};
    options.types.emplace(type.key, type);
    return options;
}

RelationFactSpec Spec(PersistentIdentity object, WorldTime begin, const std::string& explanation) {
    RelationFactSpec spec;
    spec.type = {100, 1};
    spec.endpoints = {{1, object}, {2, {2}}, {3, {3}}};
    spec.attributes = {{31, PropertyValue(explanation)}};
    spec.begin = begin;
    return spec;
}

void Bind(WorldRuntime& runtime) {
    Require(runtime.RegisterRule(11, [](const ActionSnapshot& view) {
        ActionEvaluation value;
        value.state = ActionState::COMPLETED;
        value.reason = "移交完成";
        value.relation_effects = {{RelationEffectKind::CREATE, {},
                                  Spec(view.request.target, view.time, view.request.parameters)}};
        return value;
    }, {"history-transfer-rule", 1, 5811}) == ErrorCode::SUCCESS,
            "实际规则安装成功");
}

ActionReceipt MakeFact(WorldRuntime& runtime, PersistentIdentity object, u64 key,
                       const std::string& explanation = "初始移交") {
    ActionRequest request;
    request.address = runtime.GetAddress();
    request.actor = {2};
    request.target = object;
    request.rule_id = 11;
    request.request_id = key;
    request.parameters = explanation;
    const auto receipt = runtime.SubmitAction(request);
    Require(receipt.Succeeded() && receipt.relation_effect_count == 1,
            "正式行动建立关系事实");
    return receipt;
}

std::unique_ptr<WorldRuntime> Initial() {
    auto runtime = std::make_unique<WorldRuntime>(kAddress, 4, 0, 2, 3, Options());
    for (u64 id = 1; id <= 3; ++id)
        Require(runtime->CreateEntity({id}, {{1, PropertyValue(i64{10})}}).Succeeded(),
                "初始实体正式发布");
    Bind(*runtime);
    MakeFact(*runtime, {1}, 201);
    Require(WorldRuntime::CheckCheckpoint(runtime->ExportCheckpoint()) == ErrorCode::SUCCESS,
            "真实非空关系检查点有效");
    return runtime;
}

void TestMigrationHistory() {
    for (unsigned change = 0; change != 2; ++change) {
        stage = change == 0 ? "migration-fact-history" : "migration-phase-history";
        auto source_runtime = Initial();
        const auto source = source_runtime->ExportCheckpoint();
        const auto original_source = source;
        WorldRuntime target(kAddress, 4, 0, 3, 4, Options());
        const auto before_target = target.ExportCheckpoint();
        bool called = false;
        bool valid_candidate = false;
        const auto result = target.RestoreCheckpointWithMigration(source,
            [&](const WorldCheckpoint& input, WorldCheckpoint* output, std::string*) {
                called = true;
                *output = input;
                output->definition_version = 3;
                output->time_domain_version = 4;
                if (change == 0) {
                    output->relations.Get()->facts.begin()->second.spec.attributes.at(31) =
                        PropertyValue(std::string("改写过去移交"));
                } else {
                    auto& action = output->actions.begin()->second;
                    action.reason = "改写过去行动";
                    action.phases.back().reason = action.reason;
                    for (auto& [key, cached] : output->receipts) {
                        (void)key;
                        if (cached.receipt.action_id == action.action_id &&
                            cached.receipt.revision == action.revision)
                            cached.receipt.reason = action.reason;
                    }
                }
                valid_candidate = WorldRuntime::CheckCheckpoint(*output) == ErrorCode::SUCCESS;
                return ErrorCode::SUCCESS;
            });
        Require(called && valid_candidate, "历史改写候选保留完整结构和真实来源对应");
        Check(result != ErrorCode::SUCCESS, "显式迁移拒绝改写过去");
        Check(source == original_source && source_runtime->ExportCheckpoint() == original_source,
              "迁移拒绝保护来源检查点和世界");
        Check(target.ExportCheckpoint() == before_target, "迁移拒绝保护独立目标");
    }
}

void TestOlderRestoreAndIssuance() {
    stage = "restore-future-and-issuance";
    auto runtime = Initial();
    const auto older = runtime->ExportCheckpoint();
    const auto future_entity = runtime->CreateEntity({}, {{1, PropertyValue(i64{20})}});
    Require(future_entity.Succeeded(), "未来实体正式发布");
    const auto future_action = MakeFact(*runtime, future_entity.identity, 202, "第二次正式移交");
    const auto future = runtime->ExportCheckpoint();
    Require(future.next_identity > older.next_identity &&
            future.next_action_id > older.next_action_id &&
            future.next_event_id > older.next_event_id &&
            future.relations.Get()->next_relation_id > older.relations.Get()->next_relation_id,
            "真实未来推进全部四类发行序列");
    Check(runtime->RestoreCheckpoint(older) != ErrorCode::SUCCESS,
          "已发布同址实例拒绝删除未来历史");
    Check(runtime->ExportCheckpoint() == future, "旧边界恢复失败保护完整正式世界");
    const auto restored = runtime->ExportCheckpoint();
    Check(restored.next_identity == future.next_identity, "恢复失败保护实体游标");
    Check(restored.next_action_id == future.next_action_id, "恢复失败保护行动游标");
    Check(restored.next_event_id == future.next_event_id, "恢复失败保护事件游标");
    Check(restored.relations.Get()->next_relation_id == future.relations.Get()->next_relation_id,
          "恢复失败保护关系游标");

    const auto next_entity = runtime->CreateEntity({}, {{1, PropertyValue(i64{30})}});
    Require(next_entity.Succeeded(), "拒绝恢复后继续正式创建实体");
    const auto after_entity = runtime->ExportCheckpoint();
    Check(next_entity.identity.value >= future.next_identity && next_entity.identity != future_entity.identity,
          "实体身份不重复发行");
    Check(after_entity.events.back().event_id >= future.next_event_id,
          "实体发布事件身份不重复发行");
    const auto next_action = MakeFact(*runtime, next_entity.identity, 203, "恢复拒绝后的正式移交");
    const auto after = runtime->ExportCheckpoint();
    Check(next_action.action_id >= future.next_action_id && next_action.action_id != future_action.action_id,
          "行动身份不重复发行");
    Check(after.events.back().event_id >= future.next_event_id,
          "行动发布事件身份不重复发行");
    Check(next_action.relation_changes.front().identity.value >= future.relations.Get()->next_relation_id,
          "关系身份不重复发行");
    Check(after.entities.at(future_entity.identity) == future.entities.at(future_entity.identity),
          "继续创建保留既有未来实体");
    Check(after.actions.at(future_action.action_id) == future.actions.at(future_action.action_id),
          "继续行动保留既有未来阶段");
    Check(after.relations.Get()->facts.at(future_action.relation_changes.front().identity) ==
          future.relations.Get()->facts.at(future_action.relation_changes.front().identity),
          "继续行动保留既有未来关系事实");
    Check(after.events.size() >= future.events.size() &&
          std::equal(future.events.begin(), future.events.end(), after.events.begin()),
          "继续发布保留既有未来事件前缀");
    Require(WorldRuntime::CheckCheckpoint(after) == ErrorCode::SUCCESS,
            "后续正式边界结构有效");
}

void TestSameBoundaryFieldChanges() {
    for (const bool use_cas : {false, true}) {
        stage = use_cas ? "same-boundary-fields-cas" : "same-boundary-fields-restore";
        auto runtime = Initial();
        const auto before = runtime->ExportCheckpoint();
        auto changed = before;
        changed.entities.at({2}).fields.at(1) = PropertyValue(i64{777});
        Require(WorldRuntime::CheckCheckpoint(changed) == ErrorCode::SUCCESS,
                "同版本同发布边界字段候选结构有效");
        if (use_cas) {
            const auto boundary = runtime->CaptureAdoptionBoundary();
            std::unique_ptr<WorldRuntime> candidate;
            Require(runtime->CloneForCheckpoint(before, &candidate) == ErrorCode::SUCCESS,
                    "建立非空旧克隆输出");
            const auto* old_output = candidate.get();
            const auto old_checkpoint = candidate->ExportCheckpoint();
            Check(runtime->CloneForCheckpoint(changed, &candidate) != ErrorCode::SUCCESS,
                  "真实所有者拒绝克隆无发布字段变更");
            Check(candidate.get() == old_output && candidate->ExportCheckpoint() == old_checkpoint,
                  "克隆拒绝保护非空旧输出");
            candidate = std::make_unique<WorldRuntime>(kAddress, 4, 0, 2, 3, Options());
            Bind(*candidate);
            Require(candidate->RestoreCheckpoint(changed) == ErrorCode::SUCCESS,
                    "新实例自包含恢复结构有效字段");
            const auto candidate_before = candidate->ExportCheckpoint();
            Check(runtime->CommitCandidateIfUnchanged(boundary, *candidate) != ErrorCode::SUCCESS,
                  "普通比较采用拒绝无发布字段变更");
            Check(candidate->ExportCheckpoint() == candidate_before, "采用拒绝保护独立候选");
        } else {
            Check(runtime->RestoreCheckpoint(changed) != ErrorCode::SUCCESS,
                  "普通恢复拒绝无发布字段变更");
        }
        Check(runtime->ExportCheckpoint() == before, "无发布字段变更拒绝保护正式状态");
        Check(changed.entities.at({2}).fields.at(1) == PropertyValue(i64{777}),
              "普通采用拒绝保护输入候选");
    }
}

void TestLegalMigrationAndRepeatRestore() {
    stage = "legal-migration-and-repeat";
    auto source_runtime = Initial();
    const auto source = source_runtime->ExportCheckpoint();
    auto expected = source;
    expected.definition_version = 3;
    expected.time_domain_version = 4;
    expected.entities.at({2}).fields.at(1) = PropertyValue(i64{88});
    WorldRuntime target(kAddress, 4, 0, 3, 4, Options());
    Check(target.RestoreCheckpointWithMigration(source,
        [](const WorldCheckpoint& input, WorldCheckpoint* output, std::string*) {
            *output = input;
            output->definition_version = 3;
            output->time_domain_version = 4;
            output->entities.at({2}).fields.at(1) = PropertyValue(i64{88});
            return ErrorCode::SUCCESS;
        }) == ErrorCode::SUCCESS, "合法当前字段及版本转换采用成功");
    const auto migrated = target.ExportCheckpoint();
    Check(migrated == expected, "合法迁移只转换当前字段与安装版本");
    Check(migrated.actions == source.actions && migrated.events == source.events &&
          migrated.relations == source.relations && migrated.receipts == source.receipts &&
          migrated.active_actions == source.active_actions,
          "合法迁移保留阶段事件事实活动与缓存");
    Check(migrated.next_identity == source.next_identity &&
          migrated.next_action_id == source.next_action_id &&
          migrated.next_event_id == source.next_event_id &&
          migrated.relations.Get()->next_relation_id == source.relations.Get()->next_relation_id,
          "合法迁移保留全部四个发行游标");
    Check(source_runtime->ExportCheckpoint() == source, "合法迁移保护来源世界");
    Check(target.RestoreCheckpoint(migrated) == ErrorCode::SUCCESS &&
          target.ExportCheckpoint() == migrated, "重复恢复同一检查点保持完全相同状态");
}

void TestNewerCandidatePreservesActionRequests() {
    stage = "history-request-after-new-time";
    auto runtime = Initial();
    const auto before = runtime->ExportCheckpoint();
    std::unique_ptr<WorldRuntime> candidate;
    Require(runtime->CloneForCheckpoint(before, &candidate) == ErrorCode::SUCCESS,
            "复制真实行动历史");
    Require(candidate->AdvanceTime(1) == ErrorCode::SUCCESS,
            "独立候选真实发布时间推进");
    const auto candidate_before = candidate->ExportCheckpoint();
    const auto owner_boundary = runtime->CaptureAdoptionBoundary();
    const auto candidate_boundary = candidate->CaptureAdoptionBoundary();
    auto changed = candidate_before;
    auto& action = changed.actions.begin()->second;
    auto& cached = changed.receipts.at(action.request.request_id);
    Require(cached.kind == RequestKind::SUBMIT_ACTION &&
            cached.receipt.action_id == action.action_id && cached.request == action.request &&
            action.request.parameters == "初始移交",
            "真实提交缓存与已发布行动请求一致");
    action.request.parameters = "改写过去请求";
    cached.request.parameters = action.request.parameters;
    Require(action.request.parameters != candidate_before.actions.at(action.action_id).request.parameters &&
            cached.request == action.request,
            "历史请求与对应提交缓存确实协同改写");
    auto restored_requests = changed;
    restored_requests.actions.at(action.action_id).request = candidate_before.actions.at(action.action_id).request;
    restored_requests.receipts.at(action.request.request_id).request =
        candidate_before.receipts.at(action.request.request_id).request;
    Require(restored_requests == candidate_before, "协同改写仅改变行动及缓存请求");
    Require(WorldRuntime::CheckCheckpoint(changed) == ErrorCode::SUCCESS,
            "请求历史改写候选结构有效");
    const auto input_before = changed;
    Check(runtime->RestoreCheckpoint(changed) != ErrorCode::SUCCESS,
          "新时间事件不能授权改写过去请求");
    Check(runtime->ExportCheckpoint() == before && runtime->MatchesAdoptionBoundary(owner_boundary),
          "拒绝历史请求改写保护正式世界与绑定代数");
    Check(changed == input_before && candidate->MatchesAdoptionBoundary(candidate_boundary),
          "拒绝历史请求改写保护输入和独立候选");
    Check(runtime->RestoreCheckpoint(candidate_before) == ErrorCode::SUCCESS &&
          runtime->ExportCheckpoint() == candidate_before,
          "拒绝改写后同实例采用真实新时间边界成功");
}

void TestNewerCandidatePreservesReservations() {
    stage = "history-reservation-after-new-time";
    auto runtime = Initial();
    Require(runtime->RegisterRule(12, [](const ActionSnapshot& view) {
        ActionEvaluation value;
        value.state = view.request.requested_state;
        if (view.request.action_id == 0)
            value.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-3})}};
        return value;
    }, {"history-reservation-rule", 1, 5812}) == ErrorCode::SUCCESS,
            "预约规则实际安装");
    ActionRequest request;
    request.address = kAddress;
    request.actor = {2};
    request.rule_id = 12;
    request.request_id = 301;
    const auto started = runtime->StartLongAction(request);
    Require(started.Succeeded(), "正式预约启动");
    const auto prepared = runtime->ExportCheckpoint();
    Require(prepared.entities.at({2}).fields.at(1) == PropertyValue(i64{7}),
            "正式扣除三份预约资源");
    std::unique_ptr<WorldRuntime> candidate;
    Require(runtime->CloneForCheckpoint(prepared, &candidate) == ErrorCode::SUCCESS,
            "复制真实活动预约");
    Require(candidate->AdvanceTime(1) == ErrorCode::SUCCESS,
            "预约候选真实发布时间推进");
    auto altered = candidate->ExportCheckpoint();
    altered.active_actions.at(started.action_id).reservations.front().value = PropertyValue(i64{-6});
    Require(WorldRuntime::CheckCheckpoint(altered) == ErrorCode::SUCCESS,
            "预约历史改写候选结构有效");
    Check(runtime->RestoreCheckpoint(altered) != ErrorCode::SUCCESS,
          "新时间事件不能授权更换已扣除预约");
    Check(runtime->ExportCheckpoint() == prepared, "拒绝预约改写保护正式世界");
    Require(runtime->AdvanceLongAction(started.action_id, ActionState::CANCELLED, 2, 302).Succeeded(),
            "后续取消走正式释放入口");
    Check(runtime->ReadField({2}, 1) == PropertyValue(i64{10}),
          "取消实际预约只能退回三份资源");
}

void TestNewIssuanceRespectsEarlierCursor() {
    for (unsigned scenario = 0; scenario < 5; ++scenario) {
        const char* stages[] = {"exhausted-event-append", "exhausted-action-append",
            "event-below-issued-cursor", "action-below-issued-cursor", "relation-below-issued-cursor"};
        stage = stages[scenario];
        auto owner = Initial();
        const auto original = owner->ExportCheckpoint();
        std::unique_ptr<WorldRuntime> candidate;
        Require(owner->CloneForCheckpoint(original, &candidate) == ErrorCode::SUCCESS,
                "复制真实历史边界");
        ActionReceipt future_action;
        if (scenario == 0 || scenario == 2) {
            Require(candidate->AdvanceTime(1) == ErrorCode::SUCCESS,
                    "候选通过正式时间入口追加事件");
        } else {
            const auto entity = candidate->CreateEntity({}, {{1, PropertyValue(i64{20})}});
            Require(entity.Succeeded(), "候选正式创建新物件");
            future_action = MakeFact(*candidate, entity.identity, 202, "未来正式移交");
        }
        auto before = original;
        auto after = candidate->ExportCheckpoint();
        if (scenario == 0) before.next_event_id = after.next_event_id = 0;
        if (scenario == 1) before.next_action_id = after.next_action_id = 0;
        if (scenario == 2) before.next_event_id = after.next_event_id = 100;
        if (scenario == 3) before.next_action_id = after.next_action_id = 100;
        if (scenario == 4)
            before.relations.Get()->next_relation_id = after.relations.Get()->next_relation_id = 100;
        Require(WorldRuntime::CheckCheckpoint(before) == ErrorCode::SUCCESS,
                "发行游标边界结构有效");
        Require(WorldRuntime::CheckCheckpoint(after) == ErrorCode::SUCCESS,
                "未来候选保留真实事件阶段事实与有效结构");
        WorldRuntime target(kAddress, 4, 0, 2, 3, Options());
        Bind(target);
        Require(target.RestoreCheckpoint(before) == ErrorCode::SUCCESS &&
                target.ExportCheckpoint() == before,
                "新实例完整恢复声明的发行游标边界");
        if (scenario == 0) {
            Require(target.AdvanceTime(1) == ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED &&
                    target.ExportCheckpoint() == before,
                    "正式时间入口识别事件发行耗尽并保护状态");
        }
        if (scenario == 2)
            Require(after.events.back().event_id < before.next_event_id,
                    "未来实际事件落在既有发行游标之前");
        if (scenario == 3)
            Require(future_action.action_id < before.next_action_id,
                    "未来实际行动落在既有发行游标之前");
        if (scenario == 4)
            Require(future_action.relation_changes.front().identity.value <
                    before.relations.Get()->next_relation_id,
                    "未来实际关系落在既有发行游标之前");
        Check(target.RestoreCheckpoint(after) != ErrorCode::SUCCESS,
              "普通恢复拒绝耗尽后发行或游标之前新发行");
        Check(target.ExportCheckpoint() == before, "发行边界拒绝保护完整正式世界");
    }
}
}

int main() {
    TestMigrationHistory();
    TestOlderRestoreAndIssuance();
    TestSameBoundaryFieldChanges();
    TestLegalMigrationAndRepeatRestore();
    TestNewerCandidatePreservesActionRequests();
    TestNewerCandidatePreservesReservations();
    TestNewIssuanceRespectsEarlierCursor();
    std::printf("world history preservation checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
