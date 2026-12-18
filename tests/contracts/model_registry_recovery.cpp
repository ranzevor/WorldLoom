#define main ExistingRegistrySuiteMain
#include "model_registry.cpp"
#undef main
#include <worldloom/kernel/world_persistence.hpp>
#include <stdexcept>
WorldRuntimeCatalogInstallation Installation(const WorldCheckpoint& cp,const WorldModelDefinition& definition){
    WorldRuntimeCatalogInstallation result;auto& i=result.installation;
    i.address=cp.address;i.time_domain=cp.time_domain;i.definition_version=cp.definition_version;
    i.time_domain_version=cp.time_domain_version;i.profile=cp.profile;i.relations=cp.relations.Get()->options;
    RuleDefinition count;count.source=definition.contract.rule_sources.at(10);
    count.evaluator=[](const ActionSnapshot&){ActionEvaluation e;e.state=ActionState::COMPLETED;
        e.mutations.push_back({{10},1,MutationOp::ADD,PropertyValue(i64(1))});return e;};
    i.rules.emplace(10,count);
    const auto id=model_detail::MarkerId(definition.contract);const auto* marker=model_detail::LastMarker(cp,id);
    RuleDefinition config;config.source=marker->rule_source;
    config.evaluator=[bytes=marker->request.parameters](const ActionSnapshot& s){ActionEvaluation e;
        e.state=s.request.parameters==bytes&&s.request.actor==s.request.target?ActionState::COMPLETED:ActionState::REJECTED;return e;};
    i.rules.emplace(id,config);return result;
}
int main(){
    WorldModelRegistry registry;auto model=Model();CHECK(registry.Register(model)==ErrorCode::SUCCESS);
    auto lease=registry.Acquire(model.contract.key);
    WorldRuntime live({90,1},1,0,1,1,Options());CHECK(live.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
    CHECK(WorldModelRegistry::Bind(live,{lease},OwnerContext())==ErrorCode::SUCCESS);
    CHECK(lease.Advance(live,2,2)==ErrorCode::SUCCESS);
    const auto saved=live.ExportCheckpoint();std::vector<u8> bytes;
    CHECK(WorldCheckpointCodec::Encode(saved,&bytes)==ErrorCode::SUCCESS);
    WorldCheckpoint decoded;CHECK(WorldCheckpointCodec::Decode(bytes,&decoded)==ErrorCode::SUCCESS&&decoded==saved);
    CHECK(lease.Advance(live,3,1)==ErrorCode::SUCCESS);
    const auto current=live.ExportCheckpoint();
    CHECK(live.RestoreCheckpoint(decoded)!=ErrorCode::SUCCESS&&live.ExportCheckpoint()==current);
    auto installed=Installation(decoded,model);std::unique_ptr<WorldRuntime> restored;
    CHECK(WorldModelRegistry::Restore(decoded,installed,{lease},&restored)==ErrorCode::SUCCESS);
    CHECK(restored&&restored->ExportCheckpoint()==saved&&Count(*restored)==2);
    CHECK(lease.Advance(*restored,3,1)==ErrorCode::SUCCESS&&Count(*restored)==3);
    const auto prior=restored.get();const auto priorState=restored->ExportCheckpoint();
    auto wrong=installed;wrong.installation.rules.at(10).source.content_fingerprint++;
    CHECK(WorldModelRegistry::Restore(decoded,wrong,{lease},&restored)!=ErrorCode::SUCCESS);
    CHECK(restored.get()==prior&&restored->ExportCheckpoint()==priorState);
    auto corrupt=bytes;corrupt.back()^=1;WorldCheckpoint unchanged=decoded;
    CHECK(WorldCheckpointCodec::Decode(corrupt,&decoded)!=ErrorCode::SUCCESS&&decoded==unchanged);
    CHECK(WorldModelRegistry::Restore(decoded,installed,{},&restored)!=ErrorCode::SUCCESS&&restored.get()==prior);
    auto badState=decoded;badState.entities.at({10}).fields.at(1)=PropertyValue(i64(-1));
    CHECK(WorldRuntime::CheckCheckpoint(badState)==ErrorCode::SUCCESS);
    CHECK(WorldModelRegistry::Restore(badState,installed,{lease},&restored)!=ErrorCode::SUCCESS&&restored.get()==prior);
    auto throws=Model(1,"throws",31);throws.bind=[](WorldRuntime&,std::string*)->ErrorCode{throw 23;};
    CHECK(registry.Register(throws)==ErrorCode::SUCCESS);
    const auto before=live.ExportCheckpoint();
    CHECK(WorldModelRegistry::Bind(live,{registry.Acquire(throws.contract.key)},OwnerContext())!=ErrorCode::SUCCESS&&live.ExportCheckpoint()==before);
    auto race=Model(1,"query.race",32);
    race.query=[&live](const WorldSnapshot& s,PersistentIdentity subject,std::string_view,WorldModelQueryResult* out,std::string*){
        out->knowledge=WorldModelKnowledge::KNOWN;out->value=s.ReadField(subject,1);
        ActionRequest request;request.address=live.GetAddress();request.actor={10};request.target={10};request.rule_id=10;
        const auto receipt=live.SubmitAction(request);(void)receipt;return ErrorCode::SUCCESS;
    };
    CHECK(registry.Register(race)==ErrorCode::SUCCESS);auto racing=registry.Acquire(race.contract.key);
    CHECK(WorldModelRegistry::Bind(live,{racing},OwnerContext())==ErrorCode::SUCCESS);
    std::shared_ptr<const WorldModelQueryResult> reply=std::make_shared<const WorldModelQueryResult>();auto old=reply;
    CHECK(racing.Query(live,{10},"query.race.count",&reply)==ErrorCode::ERR_WORLD_STALE_REVISION&&reply==old);
    std::cout<<"checks="<<checks<<" failures="<<failures<<"\n";return failures?1:0;
}
