#define main ExistingRegistrySuiteMain
#include "model_registry.cpp"
#undef main
#include <limits>
int main(){
    WorldModelRegistry registry;auto base=Model();CHECK(registry.Register(base)==ErrorCode::SUCCESS);
    auto lease=registry.Acquire(base.contract.key);
    {
        WorldRuntime rt({60,1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(-1))}}).Succeeded());
        WorldMigrationCapture before;CHECK(rt.CaptureMigrationBoundary(&before)==ErrorCode::SUCCESS);
        CHECK(WorldModelRegistry::Bind(rt,{lease},OwnerContext())!=ErrorCode::SUCCESS);
        CHECK(rt.MatchesMigrationBoundary(before));
    }
    {
        auto model=Model(1,"missing.dep",11);model.contract.dependencies={{"not.installed",1}};CHECK(registry.Register(model)==ErrorCode::SUCCESS);
        WorldRuntime rt({61,1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
        WorldMigrationCapture before;CHECK(rt.CaptureMigrationBoundary(&before)==ErrorCode::SUCCESS);
        CHECK(WorldModelRegistry::Bind(rt,{registry.Acquire(model.contract.key)},OwnerContext())!=ErrorCode::SUCCESS);
        CHECK(rt.MatchesMigrationBoundary(before));
    }
    {
        auto model=Model(1,"unit.dep",12);model.contract.dependencies={base.contract.key};
        model.contract.queries=base.contract.queries;model.contract.queries[0].unit="joule";CHECK(registry.Register(model)==ErrorCode::SUCCESS);
        WorldRuntime rt({62,1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
        WorldMigrationCapture before;CHECK(rt.CaptureMigrationBoundary(&before)==ErrorCode::SUCCESS);
        CHECK(WorldModelRegistry::Bind(rt,{lease,registry.Acquire(model.contract.key)},OwnerContext())!=ErrorCode::SUCCESS);
        CHECK(rt.MatchesMigrationBoundary(before));
    }
    {
        auto a=Model(1,"a",13),b=Model(1,"b",14);a.contract.dependencies={b.contract.key};b.contract.dependencies={a.contract.key};
        CHECK(registry.Register(a)==ErrorCode::SUCCESS&&registry.Register(b)==ErrorCode::SUCCESS);
        WorldRuntime rt({63,1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
        WorldMigrationCapture before;CHECK(rt.CaptureMigrationBoundary(&before)==ErrorCode::SUCCESS);
        CHECK(WorldModelRegistry::Bind(rt,{registry.Acquire(a.contract.key),registry.Acquire(b.contract.key)},OwnerContext())!=ErrorCode::SUCCESS);
        CHECK(rt.MatchesMigrationBoundary(before));
    }
    {
        WorldRuntime rt({64,1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
        WorldMigrationCapture before;CHECK(rt.CaptureMigrationBoundary(&before)==ErrorCode::SUCCESS);
        CHECK(WorldModelRegistry::Bind(rt,{lease,lease},OwnerContext())!=ErrorCode::SUCCESS);
        CHECK(rt.MatchesMigrationBoundary(before));
    }
    {
        auto dep=Model(1,"valid.dep",15);dep.contract.dependencies={base.contract.key};CHECK(registry.Register(dep)==ErrorCode::SUCCESS);
        WorldRuntime rt({65,1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
        CHECK(WorldModelRegistry::Bind(rt,{lease,registry.Acquire(dep.contract.key)},OwnerContext())==ErrorCode::SUCCESS);
        CHECK(rt.HasRule(10)&&rt.HasRule(15)&&Count(rt)==0);
    }

    {
        auto alternative=base;alternative.contract.key.version=2;alternative.contract.implementation_fingerprint=2;
        alternative.contract.time_unit="second";
        alternative.evolution.next_boundary=[](const WorldRuntime& rt,WorldTime target,std::optional<WorldTime>* out,std::string*){
            *out=rt.GetWorldTime()+2<=target?std::optional<WorldTime>(rt.GetWorldTime()+2):std::nullopt;return ErrorCode::SUCCESS;
        };
        CHECK(!WorldModelRegistry::Compatible(base.contract,alternative.contract));
        CHECK(registry.Register(alternative)==ErrorCode::SUCCESS);
        WorldRuntime rt({66,1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
        CHECK(WorldModelRegistry::Bind(rt,{lease},OwnerContext())==ErrorCode::SUCCESS);const auto before=rt.ExportCheckpoint();
        auto other=registry.Acquire(alternative.contract.key);
        CHECK(other.Advance(rt,2,1)!=ErrorCode::SUCCESS);
        CHECK(rt.ExportCheckpoint()==before);
        CHECK(other.Validate(before)!=ErrorCode::SUCCESS);
    }
    for(int index=0;index<5;++index){
        const double values[]={std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity(),0.0,-0.0};
        auto numeric=Model(1,"numeric."+std::to_string(index),30+index);
        numeric.contract.queries[0].kind=PropertyValueKind::REAL;
        numeric.query=[value=values[index]](const WorldSnapshot&,PersistentIdentity,std::string_view,WorldModelQueryResult* out,std::string*){
            out->knowledge=WorldModelKnowledge::KNOWN;out->value=PropertyValue(value);return ErrorCode::SUCCESS;
        };
        CHECK(registry.Register(numeric)==ErrorCode::SUCCESS);
        auto numericLease=registry.Acquire(numeric.contract.key);
        WorldRuntime rt({70+static_cast<u64>(index),1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
        CHECK(WorldModelRegistry::Bind(rt,{numericLease},OwnerContext())==ErrorCode::SUCCESS);
        std::shared_ptr<const WorldModelQueryResult> reply=std::make_shared<const WorldModelQueryResult>();const auto before=reply;
        const auto code=numericLease.Query(rt,{10},numeric.contract.queries[0].id,&reply);
        if(index<3){CHECK(code!=ErrorCode::SUCCESS);CHECK(reply==before);}
        else{CHECK(code==ErrorCode::SUCCESS);CHECK(reply->value&&std::get<f64>(reply->value->StorageValue())==0.0);}
    }

    {
        WorldRuntime rt({80,1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
        WorldMigrationCapture before;CHECK(rt.CaptureMigrationBoundary(&before)==ErrorCode::SUCCESS);
        auto denied=OwnerContext();denied.authorize=[](const WorldSnapshot&,PersistentIdentity,std::span<const WorldModelKey>,std::string*){return ErrorCode::ERR_WORLD_DEFINITION_INVALID;};
        CHECK(WorldModelRegistry::Bind(rt,{lease},denied)!=ErrorCode::SUCCESS&&rt.MatchesMigrationBoundary(before));
        CHECK(WorldModelRegistry::Bind(rt,{lease},OwnerContext())==ErrorCode::SUCCESS);
        WorldMigrationCapture bound;CHECK(rt.CaptureMigrationBoundary(&bound)==ErrorCode::SUCCESS);
        CHECK(WorldModelRegistry::Bind(rt,{lease},OwnerContext())==ErrorCode::SUCCESS&&rt.MatchesMigrationBoundary(bound));
        std::shared_ptr<const WorldModelQueryResult> reply;
        CHECK(lease.Query(rt,{10},"test.counter.count",&reply)==ErrorCode::SUCCESS);
        CHECK(reply->subject==PersistentIdentity{10}&&reply->query=="test.counter.count"&&reply->model==base.contract.key);
        CHECK(reply->time_domain==1&&reply->definition_version==1&&reply->time_domain_version==1);
    }
    {
        WorldModelRegistry other;
        auto altered=base;altered.contract.implementation_fingerprint=999;altered.contract.time_unit="other";
        CHECK(other.Register(altered)==ErrorCode::SUCCESS);
        auto root=Model(1,"closure.root",60);root.contract.dependencies={base.contract.key};CHECK(registry.Register(root)==ErrorCode::SUCCESS);
        auto rootLease=registry.Acquire(root.contract.key);CHECK(rootLease.Valid());
        WorldRuntime rt({81,1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
        WorldMigrationCapture before;CHECK(rt.CaptureMigrationBoundary(&before)==ErrorCode::SUCCESS);
        CHECK(WorldModelRegistry::Bind(rt,{other.Acquire(altered.contract.key),rootLease},OwnerContext())!=ErrorCode::SUCCESS&&rt.MatchesMigrationBoundary(before));
        std::vector<WorldModelLease> plan;CHECK(registry.Resolve(root.contract.key,&plan)==ErrorCode::SUCCESS);
        CHECK(WorldModelRegistry::Bind(rt,plan,OwnerContext())==ErrorCode::SUCCESS);
        auto newer=Model(3);CHECK(registry.Register(newer)==ErrorCode::SUCCESS);const auto state=rt.ExportCheckpoint();
        CHECK(WorldModelRegistry::ReplaceCompatible(rt,lease,registry.Acquire(newer.contract.key),OwnerContext())!=ErrorCode::SUCCESS);
        CHECK(rt.ExportCheckpoint()==state);
    }
    std::cout<<"checks="<<checks<<" failures="<<failures<<"\n";return failures?1:0;
}
