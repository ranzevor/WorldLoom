#include <worldloom/kernel/world_observation.hpp>
#include <worldloom/sensory/world_observation_bridge.hpp>

#include <cassert>
#include <iostream>
#include <limits>
#include <string>

using namespace worldloom::core;
using namespace worldloom::kernel;
using namespace worldloom::sensory;

namespace {

WorldSnapshot MakeSnapshot() {
    WorldSnapshot snapshot;
    snapshot.address = WorldAddress{.world_id = 73, .branch_id = 2};
    snapshot.revision = 8;
    snapshot.time = 500;
    snapshot.entities.emplace(
        PersistentIdentity{900},
        EntityState{
            .identity = PersistentIdentity{900},
            .fields = {{4, PropertyValue("来源桥接字段")}}
        }
    );
    return snapshot;
}

ObservationEventPDU MakePDU() {
    ObservationEventPDU pdu;
    pdu.observer_handle = EntityHandle{11, 2};
    pdu.observed_target_handle = EntityHandle{12, 4};
    pdu.active_modalities = ModalityMask::MOD_VISION | ModalityMask::MOD_ACOUSTIC;
    pdu.has_direct_los = 1;
    pdu.fused_confidence = 0.82f;
    pdu.salience_score = 0.75f;
    pdu.relative_distance = 12.5f;
    pdu.relative_bearing_rad = 0.25f;
    pdu.evidence_fact_id = 1001;
    pdu.observed_pos_3d[0] = 10.0f;
    pdu.observed_pos_3d[1] = 20.0f;
    pdu.observed_pos_3d[2] = 1.0f;
    pdu.observed_vel_2d[0] = 1.5f;
    pdu.observed_vel_2d[1] = -0.5f;
    pdu.timestamp_tick = 500;
    return pdu;
}

void TestPduSourceMapping() {
    std::cout << "[测试] 多模态 PDU 到观察来源的映射..." << std::endl;
    const ObservationEventPDU pdu = MakePDU();
    WorldObservationSource source;
    std::string error;
    const ErrorCode code = ToWorldObservationSource(
        pdu,
        WorldObservationBridgeOptions{.received_time = WorldTime{503}},
        &source,
        &error
    );
    assert(code == ErrorCode::SUCCESS);
    assert(source.kind == WorldObservationSourceKind::DERIVED);
    assert(source.channel_mask ==
           (kWorldObservationChannelVisual | kWorldObservationChannelAcoustic));
    assert(source.evidence_id == 1001);
    assert(source.observed_time == WorldTime{500});
    assert(source.received_time == WorldTime{503});
    assert(source.confidence == 0.82f);
    assert(source.IsValid());
    const WorldObservationSource preserved_source = source;

    ObservationEventPDU bad_mask = pdu;
    bad_mask.active_modalities = static_cast<ModalityMask>(0x8000u);
    assert(ToWorldObservationSource(
               bad_mask,
               WorldObservationBridgeOptions{},
               &source,
               &error
           ) == ErrorCode::ERR_SENSORY_MODALITY_MASK_INVALID);
    assert(source == preserved_source);

    ObservationEventPDU bad_float = pdu;
    bad_float.fused_confidence = std::numeric_limits<float>::quiet_NaN();
    assert(ToWorldObservationSource(
               bad_float,
               WorldObservationBridgeOptions{},
               &source,
               &error
           ) == ErrorCode::ERR_WORLD_OBSERVATION_INVALID);
    assert(source == preserved_source);

    assert(ToWorldObservationSource(
               pdu,
               WorldObservationBridgeOptions{.received_time = WorldTime{499}},
               &source,
               &error
           ) == ErrorCode::ERR_WORLD_OBSERVATION_INVALID);
    assert(source == preserved_source);
    std::cout << "  -> 通道、证据编号、观测/接收时间和置信度均被保留，非法 PDU 有明确拒绝结果。" << std::endl;
}

void TestSourceAwareProjection() {
    std::cout << "[测试] 来源感知观察投影..." << std::endl;
    const WorldSnapshot snapshot = MakeSnapshot();
    WorldObservationRequest request;
    request.address = snapshot.address;
    request.observer = PersistentIdentity{901};
    request.fields = {
        WorldObservationFieldRequest{.entity = PersistentIdentity{900}, .field_id = 4}
    };

    const ObservationEventPDU pdu = MakePDU();
    WorldObservationSource source;
    std::string error;
    assert(ToWorldObservationSource(
               pdu,
               WorldObservationBridgeOptions{.received_time = WorldTime{503}},
               &source,
               &error
           ) == ErrorCode::SUCCESS);

    WorldObservationView view;
    const WorldObservationSourcePolicy known_policy =
        [source](const WorldSnapshot&, const WorldObservationRequest&,
                 const WorldObservationFieldRequest&) {
            return WorldObservationResolution{
                .knowledge = WorldObservationKnowledge::KNOWN,
                .source = source
            };
        };
    assert(WorldObservationProjector::ProjectWithSource(
               snapshot,
               request,
               known_policy,
               &view,
               &error
           ) == ErrorCode::SUCCESS);
    assert(view.fields.size() == 1);
    assert(view.fields[0].knowledge == WorldObservationKnowledge::KNOWN);
    assert(view.fields[0].value == PropertyValue("来源桥接字段"));
    assert(view.fields[0].source == source);

    const WorldObservationSourcePolicy unknown_policy =
        [source](const WorldSnapshot&, const WorldObservationRequest&,
                 const WorldObservationFieldRequest&) {
            return WorldObservationResolution{
                .knowledge = WorldObservationKnowledge::UNKNOWN,
                .source = source
            };
        };
    assert(WorldObservationProjector::ProjectWithSource(
               snapshot,
               request,
               unknown_policy,
               &view,
               &error
           ) == ErrorCode::SUCCESS);
    assert(view.fields[0].knowledge == WorldObservationKnowledge::UNKNOWN);
    assert(!view.fields[0].value.IsPresent());
    assert(view.fields[0].source == source);

    WorldObservationView untouched;
    untouched.observer = PersistentIdentity{999};
    const WorldObservationSourcePolicy missing_source_policy =
        [](const WorldSnapshot&, const WorldObservationRequest&,
           const WorldObservationFieldRequest&) {
            return WorldObservationResolution{
                .knowledge = WorldObservationKnowledge::KNOWN,
                .source = {}
            };
        };
    assert(WorldObservationProjector::ProjectWithSource(
               snapshot,
               request,
               missing_source_policy,
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_OBSERVATION_POLICY_REJECTED);
    assert(untouched.observer == PersistentIdentity{999});
    assert(untouched.fields.empty());

    WorldObservationRequest missing_field_request = request;
    missing_field_request.fields[0].field_id = 99;
    assert(WorldObservationProjector::ProjectWithSource(
               snapshot,
               missing_field_request,
               missing_source_policy,
               &view,
               &error
           ) == ErrorCode::SUCCESS);
    assert(view.fields[0].knowledge == WorldObservationKnowledge::UNAVAILABLE);
    assert(!view.fields[0].value.IsPresent());

    const WorldObservationPolicy legacy_policy =
        [](const WorldSnapshot&, const WorldObservationRequest&,
           const WorldObservationFieldRequest&) {
            return WorldObservationKnowledge::KNOWN;
        };
    assert(WorldObservationProjector::Project(
               snapshot,
               request,
               legacy_policy,
               &view,
               &error
           ) == ErrorCode::SUCCESS);
    assert(!view.fields[0].source.IsPresent());
    std::cout << "  -> KNOWN 必须带来源；UNKNOWN 可保留来源但不泄露字段值，旧策略入口继续兼容。" << std::endl;
}

} // namespace

int main() {
    std::cout << "============================================" << std::endl;
    std::cout << "  WorldLoom DS3 观察来源与感知通道桥接测试" << std::endl;
    std::cout << "============================================" << std::endl;
    TestPduSourceMapping();
    TestSourceAwareProjection();
    std::cout << "============================================" << std::endl;
    std::cout << "  观察来源与感知通道桥接测试通过" << std::endl;
    std::cout << "============================================" << std::endl;
    return 0;
}
