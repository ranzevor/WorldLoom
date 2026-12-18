#include <worldloom/package/world_model_registry.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <atomic>
#include <filesystem>
#include <iostream>
#include <thread>
using namespace worldloom::package;
namespace {
unsigned checks=0,failures=0;
#define CHECK(x) do{++checks;if(!(x)){++failures;std::cerr<<"line "<<__LINE__<<": "<<#x<<"\n";}}while(false)
WorldModelAdoptionContext OwnerContext(){
    return {{10},[](const WorldSnapshot& snapshot,PersistentIdentity actor,std::span<const WorldModelKey> models,std::string*){
        return actor==PersistentIdentity{10}&&snapshot.HasEntity(actor)&&!models.empty()?
            ErrorCode::SUCCESS:ErrorCode::ERR_WORLD_DEFINITION_INVALID;
    }};
}
RelationOptions Options(){RelationOptions o;o.limits.source={"test.models",1,1};return o;}
WorldModelDefinition Model(u64 version=1,std::string id="test.counter",RuleId rule=10){
    WorldModelDefinition d;auto& c=d.contract;c.key={id,version};c.implementation_fingerprint=version;
    c.time_unit="tick";c.checkpoint_schema="WLC1.RELATIONS3";c.random_policy="none";c.presentation_policy="authorized numeric projection";
    c.queries={{id+".count","stored counter","count",PropertyValueKind::SIGNED_INTEGER}};
    c.retained_semantics={"entity identity","adopted count","history"};c.max_boundaries_per_request=8;
    const RuleImplementationSource source{id,version,version};c.rule_sources.emplace(rule,source);
    d.bind=[source,version,rule](WorldRuntime& rt,std::string*){
        return rt.RegisterRule(rule,[version](const ActionSnapshot&){
            ActionEvaluation e;e.state=ActionState::COMPLETED;
            e.mutations.push_back({{10},1,MutationOp::ADD,PropertyValue(static_cast<i64>(version))});
            e.reason="counted";return e;
        },source);
    };
    d.validate_checkpoint=[](const WorldCheckpoint& cp,std::string*){
        const auto entity=cp.entities.find({10});
        if(entity==cp.entities.end()||entity->second.fields.size()!=1)return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        const auto v=entity->second.fields.find(1);
        return v!=entity->second.fields.end()&&v->second.Kind()==PropertyValueKind::SIGNED_INTEGER&&std::get<i64>(v->second.StorageValue())>=0?
            ErrorCode::SUCCESS:ErrorCode::ERR_WORLD_DEFINITION_INVALID;
    };
    d.query=[](const WorldSnapshot& snap,PersistentIdentity subject,std::string_view,WorldModelQueryResult* out,std::string*){
        out->value=snap.ReadField(subject,1);out->knowledge=out->value?WorldModelKnowledge::KNOWN:WorldModelKnowledge::UNKNOWN;
        out->source="adopted entity state";return ErrorCode::SUCCESS;
    };
    d.evolution.next_boundary=[](const WorldRuntime& rt,WorldTime target,std::optional<WorldTime>* out,std::string*){
        *out=rt.GetWorldTime()<target?std::optional<WorldTime>(rt.GetWorldTime()+1):std::nullopt;return ErrorCode::SUCCESS;
    };
    d.evolution.process_due=[rule](WorldRuntime& rt,WorldTime at,std::string*){
        ActionRequest request;request.address=rt.GetAddress();request.actor={10};request.target={10};request.rule_id=rule;request.at_time=at;
        const auto result=rt.SubmitAction(request);
        return result.Succeeded()&&result.state==ActionState::COMPLETED?ErrorCode::SUCCESS:ErrorCode::ERR_WORLD_ACTION_INVALID;
    };
    d.evolution.complete_actions=[](WorldRuntime&,WorldTime,std::string*){return ErrorCode::SUCCESS;};return d;
}
i64 Count(const WorldRuntime& rt){return std::get<i64>(rt.ReadField({10},1)->StorageValue());}
}
int main(){
    WorldModelRegistry registry;auto v1=Model(),v2=Model(2);std::string why;
    CHECK(registry.Register(v1,&why)==ErrorCode::SUCCESS);
    CHECK(registry.Register(v1,&why)!=ErrorCode::SUCCESS);
    auto bad=v1;bad.contract.key.id="bad";bad.query={};CHECK(registry.Register(bad)!=ErrorCode::SUCCESS);
    bad=v1;bad.contract.key.id="bad";bad.contract.queries[0].kind=static_cast<PropertyValueKind>(255);CHECK(registry.Register(bad)!=ErrorCode::SUCCESS);
    bad=v1;bad.contract.key.id="bad";bad.contract.queries[0].unit=std::string(65,'x');CHECK(registry.Register(bad)!=ErrorCode::SUCCESS);
    bad=v1;bad.contract.key.id="bad";bad.contract.profile=WorldRuntimeProfile::SCALAR;CHECK(registry.Register(bad)!=ErrorCode::SUCCESS);
    CHECK(registry.Register(v2)==ErrorCode::SUCCESS);CHECK(registry.SelectDefault(v1.contract.key)==ErrorCode::SUCCESS);
    auto lease=registry.AcquireDefault("test.counter");CHECK(lease.Valid());CHECK(!registry.AcquireDefault("../not-declared").Valid());
    CHECK(registry.SelectDefault({"missing",3})!=ErrorCode::SUCCESS);CHECK(registry.AcquireDefault("test.counter").Definition()->contract.key.version==1);
    std::vector<WorldModelLease> chain;CHECK(registry.Resolve(v1.contract.key,&chain)==ErrorCode::SUCCESS);CHECK(chain.size()==1);
    const auto prior=chain.front().Definition();CHECK(registry.Resolve({"missing",1},&chain)!=ErrorCode::SUCCESS);CHECK(chain.size()==1&&chain.front().Definition()==prior);
    WorldRuntime rt({55,1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(3))}}).Succeeded());
    CHECK(WorldModelRegistry::Bind(rt,chain,OwnerContext(),&why)==ErrorCode::SUCCESS);
    CHECK(lease.Advance(rt,3,3,&why)==ErrorCode::SUCCESS);CHECK(rt.GetWorldTime()==3&&Count(rt)==6);
    const auto full=rt.ExportCheckpoint();CHECK(lease.Advance(rt,12,9,&why)!=ErrorCode::SUCCESS);CHECK(rt.ExportCheckpoint()==full);
    CHECK(lease.Advance(rt,8,2,&why)!=ErrorCode::SUCCESS);CHECK(rt.ExportCheckpoint()==full);
    std::shared_ptr<const WorldModelQueryResult> reply;
    CHECK(lease.Query(rt,{10},"test.counter.count",&reply)==ErrorCode::SUCCESS);CHECK(reply&&reply->knowledge==WorldModelKnowledge::KNOWN&&std::get<i64>(reply->value->StorageValue())==6);
    CHECK(lease.Query(rt,{999},"test.counter.count",&reply)==ErrorCode::SUCCESS);CHECK(reply->knowledge==WorldModelKnowledge::UNKNOWN&&!reply->value);
    CHECK(lease.Query(rt,{10},"undeclared",&reply)==ErrorCode::SUCCESS);CHECK(reply->knowledge==WorldModelKnowledge::UNSUPPORTED&&!reply->value);
    CHECK(registry.SelectDefault(v2.contract.key)==ErrorCode::SUCCESS);CHECK(Count(rt)==6);
    CHECK(lease.Advance(rt,4,1)==ErrorCode::SUCCESS);CHECK(Count(rt)==7);
    auto second=registry.AcquireDefault("test.counter");CHECK(WorldModelRegistry::ReplaceCompatible(rt,lease,second,OwnerContext())==ErrorCode::SUCCESS);
    const auto changed=rt.ExportCheckpoint();auto old_reply=reply;
    CHECK(lease.Advance(rt,5,1)==ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);CHECK(rt.ExportCheckpoint()==changed);
    CHECK(lease.Query(rt,{10},"test.counter.count",&reply)==ErrorCode::ERR_WORLD_CHECKPOINT_VERSION&&reply==old_reply);
    CHECK(second.Advance(rt,5,1)==ErrorCode::SUCCESS&&Count(rt)==9);
    auto rejecting=Model(1,"test.reject",11);rejecting.bind=[](WorldRuntime& target,std::string*){
        const auto code=target.RegisterRule(999,[](const ActionSnapshot&){ActionEvaluation e;e.state=ActionState::COMPLETED;return e;},{"rejected",1,1});
        (void)code;return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
    };
    CHECK(registry.Register(rejecting)==ErrorCode::SUCCESS);auto rejected=registry.Acquire(rejecting.contract.key);const auto checkpoint=rt.ExportCheckpoint();
    CHECK(WorldModelRegistry::Bind(rt,{rejected},OwnerContext())!=ErrorCode::SUCCESS);CHECK(!rt.HasRule(999)&&rt.ExportCheckpoint()==checkpoint);
    auto dep=Model(1,"dep",12);dep.contract.dependencies={{"missing",1}};CHECK(registry.Register(dep)==ErrorCode::SUCCESS);
    CHECK(registry.Resolve(dep.contract.key,&chain)!=ErrorCode::SUCCESS&&chain.front().Definition()==prior);
    auto cycleA=Model(1,"cycle.a",20),cycleB=Model(1,"cycle.b",21);cycleA.contract.dependencies={{"cycle.b",1}};cycleB.contract.dependencies={{"cycle.a",1}};
    CHECK(registry.Register(cycleA)==ErrorCode::SUCCESS&&registry.Register(cycleB)==ErrorCode::SUCCESS);CHECK(registry.Resolve(cycleA.contract.key,&chain)!=ErrorCode::SUCCESS);
    auto conflict=Model(1,"unit",22);conflict.contract.dependencies={v1.contract.key};conflict.contract.queries=v1.contract.queries;conflict.contract.queries[0].unit="joule";
    CHECK(registry.Register(conflict)==ErrorCode::SUCCESS);CHECK(registry.Resolve(conflict.contract.key,&chain)!=ErrorCode::SUCCESS);
    CHECK(WorldModelRegistry::Compatible(v1.contract,v2.contract));auto incompatible=v2.contract;incompatible.time_unit="second";CHECK(!WorldModelRegistry::Compatible(v1.contract,incompatible));
    auto wrong=Model(1,"wrong",23);wrong.query=[](const WorldSnapshot&,PersistentIdentity,std::string_view,WorldModelQueryResult* o,std::string*){o->revision++;return ErrorCode::SUCCESS;};
    CHECK(registry.Register(wrong)==ErrorCode::SUCCESS);auto wrongLease=registry.Acquire(wrong.contract.key);CHECK(WorldModelRegistry::Bind(rt,{wrongLease},OwnerContext())==ErrorCode::SUCCESS);
    old_reply=reply;CHECK(wrongLease.Query(rt,{10},"wrong.count",&reply)!=ErrorCode::SUCCESS&&reply==old_reply);
    WorldModelLease retained;{WorldModelRegistry temporary;auto model=Model(1,"retained",24);CHECK(temporary.Register(model)==ErrorCode::SUCCESS);retained=temporary.Acquire(model.contract.key);}
    CHECK(retained.Valid()&&WorldModelRegistry::Bind(rt,{retained},OwnerContext())==ErrorCode::SUCCESS);CHECK(retained.Advance(rt,6,1)==ErrorCode::SUCCESS&&Count(rt)==10);
    WorldModelRegistry concurrent;std::atomic<int> wins=0;std::vector<std::thread> threads;
    for(int i=0;i<8;++i)threads.emplace_back([&]{if(concurrent.Register(v1)==ErrorCode::SUCCESS)++wins;});
    for(auto& thread:threads)thread.join();
    CHECK(wins==1&&concurrent.Acquire(v1.contract.key).Valid());
    std::cout<<"checks="<<checks<<" failures="<<failures<<"\n";return failures?1:0;
}
