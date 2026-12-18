#include <worldloom/kernel/world_observation.hpp>

#include <cassert>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace worldloom::core;
using namespace worldloom::kernel;

namespace {

WorldSnapshot MakeSnapshot() {
    WorldSnapshot snapshot;
    snapshot.address = WorldAddress{.world_id = 44, .branch_id = 7};
    snapshot.time_domain = 3;
    snapshot.revision = 9;
    snapshot.time = 120;

    EntityState visible;
    visible.identity = PersistentIdentity{101};
    visible.fields.emplace(1, PropertyValue("公开名称"));
    visible.fields.emplace(2, PropertyValue(i64{42}));
    snapshot.entities.emplace(visible.identity, visible);

    EntityState hidden;
    hidden.identity = PersistentIdentity{202};
    hidden.fields.emplace(1, PropertyValue("远端秘密"));
    snapshot.entities.emplace(hidden.identity, hidden);
    return snapshot;
}

void TestWorldObservationProjection() {
    std::cout << "[测试] 世界观察视角投影..." << std::endl;
    const WorldSnapshot snapshot = MakeSnapshot();
    WorldObservationRequest request;
    request.address = snapshot.address;
    request.observer = PersistentIdentity{501};
    request.fields = {
        WorldObservationFieldRequest{.entity = PersistentIdentity{101}, .field_id = 1},
        WorldObservationFieldRequest{.entity = PersistentIdentity{101}, .field_id = 2},
        WorldObservationFieldRequest{.entity = PersistentIdentity{202}, .field_id = 1},
        WorldObservationFieldRequest{.entity = PersistentIdentity{101}, .field_id = 99}
    };

    const WorldObservationPolicy policy =
        [](const WorldSnapshot&, const WorldObservationRequest& current,
           const WorldObservationFieldRequest& field) {
            if (current.observer == PersistentIdentity{501} &&
                field.entity == PersistentIdentity{101} && field.field_id == 1) {
                return WorldObservationKnowledge::KNOWN;
            }
            return WorldObservationKnowledge::UNKNOWN;
        };
    WorldObservationView view;
    std::string error;
    assert(WorldObservationProjector::Project(
               snapshot,
               request,
               policy,
               &view,
               &error
           ) == ErrorCode::SUCCESS);
    assert(view.address == snapshot.address);
    assert(view.observer == request.observer);
    assert(view.revision == 9 && view.time == 120);
    assert(view.fields.size() == 4);
    assert(view.fields[0].knowledge == WorldObservationKnowledge::KNOWN);
    assert(view.fields[0].value == PropertyValue("公开名称"));
    assert(view.fields[1].knowledge == WorldObservationKnowledge::UNKNOWN);
    assert(!view.fields[1].value.IsPresent());
    assert(view.fields[2].knowledge == WorldObservationKnowledge::UNKNOWN);
    assert(!view.fields[2].value.IsPresent());
    assert(view.fields[3].knowledge == WorldObservationKnowledge::UNKNOWN);
    assert(!view.fields[3].value.IsPresent());

    request.observer = PersistentIdentity{502};
    const WorldObservationPolicy alternate_policy =
        [](const WorldSnapshot&, const WorldObservationRequest& current,
           const WorldObservationFieldRequest& field) {
            if (current.observer == PersistentIdentity{502} &&
                field.entity == PersistentIdentity{101} && field.field_id == 2) {
                return WorldObservationKnowledge::KNOWN;
            }
            return WorldObservationKnowledge::UNKNOWN;
        };
    assert(WorldObservationProjector::Project(
               snapshot,
               request,
               alternate_policy,
               &view,
               &error
           ) == ErrorCode::SUCCESS);
    assert(view.fields[0].knowledge == WorldObservationKnowledge::UNKNOWN);
    assert(view.fields[1].knowledge == WorldObservationKnowledge::KNOWN);
    assert(view.fields[1].value == PropertyValue(i64{42}));
    assert(view.fields[2].knowledge == WorldObservationKnowledge::UNKNOWN);

    WorldObservationRequest unavailable_request;
    unavailable_request.address = snapshot.address;
    unavailable_request.observer = PersistentIdentity{503};
    unavailable_request.fields = {
        WorldObservationFieldRequest{.entity = PersistentIdentity{202}, .field_id = 1},
        WorldObservationFieldRequest{.entity = PersistentIdentity{202}, .field_id = 99}
    };
    const WorldObservationPolicy reveal_policy =
        [](const WorldSnapshot&, const WorldObservationRequest&,
           const WorldObservationFieldRequest&) {
            return WorldObservationKnowledge::KNOWN;
        };
    assert(WorldObservationProjector::Project(
               snapshot,
               unavailable_request,
               reveal_policy,
               &view,
               &error
           ) == ErrorCode::SUCCESS);
    assert(view.fields[0].knowledge == WorldObservationKnowledge::KNOWN);
    assert(view.fields[0].value == PropertyValue("远端秘密"));
    assert(view.fields[1].knowledge == WorldObservationKnowledge::UNAVAILABLE);
    assert(!view.fields[1].value.IsPresent());

    WorldObservationView untouched;
    untouched.observer = PersistentIdentity{777};
    WorldObservationRequest wrong_address = unavailable_request;
    wrong_address.address.branch_id = 8;
    assert(WorldObservationProjector::Project(
               snapshot,
               wrong_address,
               reveal_policy,
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_OBSERVATION_ADDRESS_MISMATCH);
    assert(untouched.observer == PersistentIdentity{777} && untouched.fields.empty());

    assert(WorldObservationProjector::Project(
               snapshot,
               unavailable_request,
               WorldObservationPolicy{},
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_OBSERVATION_POLICY_REJECTED);

    WorldObservationRequest duplicate_request = unavailable_request;
    duplicate_request.fields.push_back(duplicate_request.fields.front());
    assert(WorldObservationProjector::Project(
               snapshot,
               duplicate_request,
               reveal_policy,
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_OBSERVATION_INVALID);

    const WorldObservationPolicy throwing_policy =
        [](const WorldSnapshot&, const WorldObservationRequest&,
           const WorldObservationFieldRequest&) -> WorldObservationKnowledge {
            throw std::runtime_error("test policy failure");
        };
    assert(WorldObservationProjector::Project(
               snapshot,
               unavailable_request,
               throwing_policy,
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_OBSERVATION_POLICY_REJECTED);
    std::cout << "  -> 观察视图按主体过滤字段，未知信息不泄露；地址、重复和策略失败均有明确结果。" << std::endl;
}

void TestWorldRuntimeObservationProjection() {
    std::cout << "[测试] 从权威运行时读取观察快照..." << std::endl;
    const WorldAddress address{.world_id = 45, .branch_id = 2};
    WorldRuntime runtime(address);
    const auto created = runtime.CreateEntity(
        PersistentIdentity{303},
        std::map<u32, PropertyValue>{{1, PropertyValue("运行时字段")}}
    );
    assert(created.Succeeded());

    WorldObservationRequest request;
    request.address = address;
    request.observer = PersistentIdentity{601};
    request.fields = {
        WorldObservationFieldRequest{.entity = PersistentIdentity{303}, .field_id = 1}
    };
    const WorldObservationPolicy policy =
        [](const WorldSnapshot&, const WorldObservationRequest&, const WorldObservationFieldRequest&) {
            return WorldObservationKnowledge::KNOWN;
        };
    WorldObservationView view;
    std::string error;
    assert(WorldObservationProjector::Project(
               runtime,
               request,
               policy,
               &view,
               &error
           ) == ErrorCode::SUCCESS);
    assert(view.address == address);
    assert(view.revision == runtime.GetRevision());
    assert(view.fields.size() == 1);
    assert(view.fields[0].value == PropertyValue("运行时字段"));
    std::cout << "  -> 运行时快照在只读边界投影后保持修订和字段值一致。" << std::endl;
}

} // namespace

int main() {
    std::cout << "============================================" << std::endl;
    std::cout << "  WorldLoom DS3 世界观察投影测试" << std::endl;
    std::cout << "============================================" << std::endl;
    TestWorldObservationProjection();
    TestWorldRuntimeObservationProjection();
    std::cout << "============================================" << std::endl;
    std::cout << "  世界观察投影测试通过" << std::endl;
    std::cout << "============================================" << std::endl;
    return 0;
}
