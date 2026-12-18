#include <worldloom/kernel/world_presentation.hpp>

#include <cassert>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace worldloom::core;
using namespace worldloom::kernel;

namespace {

ActionRecord MakeCommittedRecord() {
    ActionRecord record;
    record.action_id = 77;
    record.request.address = WorldAddress{.world_id = 44, .branch_id = 7};
    record.request.actor = PersistentIdentity{101};
    record.request.target = PersistentIdentity{202};
    record.request.rule_id = 9;
    record.state = ActionState::COMPLETED;
    record.revision = 12;
    record.time = 144;
    record.effects_applied = true;
    record.reason = "维修结果已采用";
    return record;
}

void TestWorldPresentationProjection() {
    std::cout << "[测试] 已采用行动反馈视角投影..." << std::endl;
    const ActionRecord record = MakeCommittedRecord();
    WorldPresentationRequest request;
    request.address = record.request.address;
    request.observer = PersistentIdentity{501};
    request.action_id = record.action_id;

    const WorldPresentationPolicy reveal_policy =
        [](const ActionRecord& current, const WorldPresentationRequest& current_request) {
            if (current.action_id == current_request.action_id &&
                current_request.observer == PersistentIdentity{501}) {
                return WorldObservationKnowledge::KNOWN;
            }
            return WorldObservationKnowledge::UNKNOWN;
        };

    WorldPresentationFeedback feedback;
    std::string error;
    assert(WorldPresentationProjector::Project(
               record,
               request,
               reveal_policy,
               &feedback,
               &error
           ) == ErrorCode::SUCCESS);
    assert(feedback.address == record.request.address);
    assert(feedback.observer == request.observer);
    assert(feedback.action_id == record.action_id);
    assert(feedback.knowledge == WorldObservationKnowledge::KNOWN);
    assert(feedback.truth == WorldPresentationTruth::COMMITTED);
    assert(feedback.revision == record.revision && feedback.time == record.time);
    assert(feedback.detail.has_value());
    assert(feedback.detail->rule_id == record.request.rule_id);
    assert(feedback.detail->actor == record.request.actor);
    assert(feedback.detail->target == record.request.target);
    assert(feedback.detail->state == ActionState::COMPLETED);
    assert(feedback.detail->effects_applied);
    assert(feedback.detail->reason == record.reason);

    request.observer = PersistentIdentity{502};
    const WorldPresentationPolicy hidden_policy =
        [](const ActionRecord&, const WorldPresentationRequest&) {
            return WorldObservationKnowledge::UNKNOWN;
        };
    assert(WorldPresentationProjector::Project(
               record,
               request,
               hidden_policy,
               &feedback,
               &error
           ) == ErrorCode::SUCCESS);
    assert(feedback.knowledge == WorldObservationKnowledge::UNKNOWN);
    assert(feedback.truth == WorldPresentationTruth::COMMITTED);
    assert(feedback.revision == 0 && feedback.time == 0);
    assert(!feedback.detail.has_value());

    const WorldPresentationPolicy unavailable_policy =
        [](const ActionRecord&, const WorldPresentationRequest&) {
            return WorldObservationKnowledge::UNAVAILABLE;
        };
    assert(WorldPresentationProjector::Project(
               record,
               request,
               unavailable_policy,
               &feedback,
               &error
           ) == ErrorCode::SUCCESS);
    assert(feedback.knowledge == WorldObservationKnowledge::UNAVAILABLE);
    assert(!feedback.detail.has_value());

    WorldPresentationFeedback untouched;
    untouched.observer = PersistentIdentity{777};
    WorldPresentationRequest wrong_address = request;
    wrong_address.address.branch_id = 8;
    assert(WorldPresentationProjector::Project(
               record,
               wrong_address,
               reveal_policy,
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_PRESENTATION_ADDRESS_MISMATCH);
    assert(untouched.observer == PersistentIdentity{777});
    assert(untouched.action_id == 0 && !untouched.detail.has_value());

    ActionRecord malformed;
    assert(WorldPresentationProjector::Project(
               malformed,
               request,
               reveal_policy,
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_PRESENTATION_INVALID);
    assert(untouched.observer == PersistentIdentity{777});

    assert(WorldPresentationProjector::Project(
               record,
               request,
               WorldPresentationPolicy{},
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_PRESENTATION_POLICY_REJECTED);

    const WorldPresentationPolicy throwing_policy =
        [](const ActionRecord&, const WorldPresentationRequest&) -> WorldObservationKnowledge {
            throw std::runtime_error("test presentation policy failure");
        };
    assert(WorldPresentationProjector::Project(
               record,
               request,
               throwing_policy,
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_PRESENTATION_POLICY_REJECTED);

    const WorldPresentationPolicy invalid_policy =
        [](const ActionRecord&, const WorldPresentationRequest&) {
            return static_cast<WorldObservationKnowledge>(99);
        };
    assert(WorldPresentationProjector::Project(
               record,
               request,
               invalid_policy,
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_PRESENTATION_POLICY_REJECTED);
    std::cout << "  -> 已采用事实保留提交标记，主体策略可隐藏详情，失败不污染反馈输出。" << std::endl;
}

void TestWorldRuntimePresentationProjection() {
    std::cout << "[测试] 从权威运行时读取已采用行动..." << std::endl;
    const WorldAddress address{.world_id = 45, .branch_id = 3};
    WorldRuntime runtime(address);
    assert(runtime.CreateEntity(PersistentIdentity{401}).Succeeded());
    assert(runtime.RegisterRule(
               17,
               [](const ActionSnapshot&) {
                   ActionEvaluation evaluation;
                   evaluation.state = ActionState::COMPLETED;
                   evaluation.reason = "运行时行动已采用";
                   return evaluation;
               }
           ) == ErrorCode::SUCCESS);

    ActionRequest action_request;
    action_request.address = address;
    action_request.actor = PersistentIdentity{401};
    action_request.rule_id = 17;
    const ActionReceipt receipt = runtime.SubmitAction(action_request);
    assert(receipt.Succeeded());

    WorldPresentationRequest request;
    request.address = address;
    request.observer = PersistentIdentity{701};
    request.action_id = receipt.action_id;
    const WorldPresentationPolicy policy =
        [](const ActionRecord&, const WorldPresentationRequest&) {
            return WorldObservationKnowledge::KNOWN;
        };
    WorldPresentationFeedback feedback;
    std::string error;
    assert(WorldPresentationProjector::Project(
               runtime,
               request,
               policy,
               &feedback,
               &error
           ) == ErrorCode::SUCCESS);
    assert(feedback.truth == WorldPresentationTruth::COMMITTED);
    assert(feedback.revision == receipt.revision);
    assert(feedback.detail.has_value());
    assert(feedback.detail->state == ActionState::COMPLETED);
    assert(feedback.detail->reason == "运行时行动已采用");

    WorldPresentationFeedback untouched;
    untouched.observer = PersistentIdentity{702};
    WorldPresentationRequest missing = request;
    missing.action_id = receipt.action_id + 1;
    assert(WorldPresentationProjector::Project(
               runtime,
               missing,
               policy,
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_ACTION_NOT_FOUND);
    assert(untouched.observer == PersistentIdentity{702});
    std::cout << "  -> 运行时行动查询只读，已采用修订可反馈，缺失行动不污染输出。" << std::endl;
}

void TestWorldPresentationDeduplication() {
    std::cout << "[测试] 已采用行动反馈有限窗口去重..." << std::endl;
    WorldPresentationFeedback known;
    known.address = WorldAddress{.world_id = 46, .branch_id = 2};
    known.observer = PersistentIdentity{601};
    known.action_id = 81;
    known.knowledge = WorldObservationKnowledge::KNOWN;
    known.truth = WorldPresentationTruth::COMMITTED;
    known.revision = 15;
    known.time = 9;
    known.detail = WorldPresentationActionDetail{
        .rule_id = 18,
        .actor = PersistentIdentity{701},
        .target = PersistentIdentity{702},
        .state = ActionState::COMPLETED,
        .effects_applied = true,
        .reason = "反馈只交付一次"
    };

    WorldPresentationFeedbackDeduplicator deduplicator;
    bool should_deliver = false;
    std::string error;
    assert(deduplicator.Accept(known, &should_deliver, &error) ==
           ErrorCode::SUCCESS);
    assert(should_deliver);
    assert(deduplicator.Size() == 1);
    should_deliver = true;
    assert(deduplicator.Accept(known, &should_deliver, &error) ==
           ErrorCode::SUCCESS);
    assert(!should_deliver);
    assert(deduplicator.Size() == 1);

    WorldPresentationFeedback hidden = known;
    hidden.knowledge = WorldObservationKnowledge::UNKNOWN;
    hidden.revision = 0;
    hidden.time = 0;
    hidden.detail.reset();
    assert(deduplicator.Accept(hidden, &should_deliver, &error) ==
           ErrorCode::SUCCESS);
    assert(should_deliver);
    assert(deduplicator.Size() == 2);
    assert(deduplicator.Accept(hidden, &should_deliver, &error) ==
           ErrorCode::SUCCESS);
    assert(!should_deliver);

    WorldPresentationFeedback invalid = known;
    invalid.truth = static_cast<WorldPresentationTruth>(99);
    assert(deduplicator.Accept(invalid, &should_deliver, &error) ==
           ErrorCode::ERR_WORLD_PRESENTATION_INVALID);
    assert(!should_deliver);

    for (std::size_t index = 0;
         index < WorldPresentationFeedbackDeduplicator::kMaxRememberedFeedback;
         ++index) {
        WorldPresentationFeedback distinct = known;
        distinct.action_id = 1000 + static_cast<ActionId>(index);
        distinct.revision = 100 + static_cast<Revision>(index);
        distinct.time = static_cast<WorldTime>(index);
        distinct.detail->reason = "窗口-" + std::to_string(index);
        assert(deduplicator.Accept(distinct, &should_deliver, &error) ==
               ErrorCode::SUCCESS);
        assert(should_deliver);
    }
    assert(deduplicator.Size() ==
           WorldPresentationFeedbackDeduplicator::kMaxRememberedFeedback);
    assert(deduplicator.Accept(known, &should_deliver, &error) ==
           ErrorCode::SUCCESS);
    assert(should_deliver);
    deduplicator.Clear();
    assert(deduplicator.Size() == 0);
    assert(deduplicator.Accept(known, &should_deliver, &error) ==
           ErrorCode::SUCCESS);
    assert(should_deliver);
    std::cout << "  -> 相同反馈在有限窗口内只交付一次，知识级别变化可再次交付，窗口满后按先进先出淘汰。" << std::endl;
}

} // namespace

int main() {
    std::cout << "============================================" << std::endl;
    std::cout << "  WorldLoom DS3 已采用行动反馈投影测试" << std::endl;
    std::cout << "============================================" << std::endl;
    TestWorldPresentationProjection();
    TestWorldRuntimePresentationProjection();
    TestWorldPresentationDeduplication();
    std::cout << "============================================" << std::endl;
    std::cout << "  已采用行动反馈投影测试通过" << std::endl;
    std::cout << "============================================" << std::endl;
    return 0;
}
