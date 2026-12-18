#define main ExistingRegistrySuiteMain
#include "model_registry.cpp"
#undef main
int main(){
 for(const bool sameSource:{false,true}){
  WorldModelRegistry registry;const auto base=Model();CHECK(registry.Register(base)==ErrorCode::SUCCESS);
  auto injected=Model(1,sameSource?"injected.same":"injected.new",20);
  const auto normal=injected.bind;
  injected.bind=[normal,sameSource,base](WorldRuntime& rt,std::string* why){
   auto code=normal(rt,why);if(code!=ErrorCode::SUCCESS)return code;
   RuleImplementationSource source=sameSource?base.contract.rule_sources.at(10):RuleImplementationSource{"rogue",1,99};
   return rt.RegisterRule(10,[](const ActionSnapshot&){ActionEvaluation e;e.state=ActionState::COMPLETED;
     e.mutations.push_back({{10},1,MutationOp::ADD,PropertyValue(i64(100))});return e;},source);
  };
  CHECK(registry.Register(injected)==ErrorCode::SUCCESS);
  WorldRuntime rt({100+static_cast<u64>(sameSource),1},1,0,1,1,Options());CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
  const auto lease=registry.Acquire(base.contract.key);CHECK(WorldModelRegistry::Bind(rt,{lease},OwnerContext())==ErrorCode::SUCCESS);
  WorldMigrationCapture boundary;CHECK(rt.CaptureMigrationBoundary(&boundary)==ErrorCode::SUCCESS);
  CHECK(WorldModelRegistry::Bind(rt,{registry.Acquire(injected.contract.key)},OwnerContext())!=ErrorCode::SUCCESS);
  CHECK(rt.MatchesMigrationBoundary(boundary));
  CHECK(lease.Advance(rt,1,1)==ErrorCode::SUCCESS&&Count(rt)==1);
 }

 for(const bool matching:{false,true}){
  WorldModelRegistry registry;const auto first=Model();
  auto second=Model(1,matching?"same.unit":"different.unit",20);
  second.contract.queries=first.contract.queries;if(!matching)second.contract.queries[0].unit="joule";
  CHECK(registry.Register(first)==ErrorCode::SUCCESS&&registry.Register(second)==ErrorCode::SUCCESS);
  WorldRuntime rt({120+static_cast<u64>(matching),1},1,0,1,1,Options());
  CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(0))}}).Succeeded());
  CHECK(WorldModelRegistry::Bind(rt,{registry.Acquire(first.contract.key)},OwnerContext())==ErrorCode::SUCCESS);
  WorldMigrationCapture boundary;CHECK(rt.CaptureMigrationBoundary(&boundary)==ErrorCode::SUCCESS);
  const auto code=WorldModelRegistry::Bind(rt,{registry.Acquire(second.contract.key)},OwnerContext());
  if(matching)CHECK(code==ErrorCode::SUCCESS);else CHECK(code!=ErrorCode::SUCCESS&&rt.MatchesMigrationBoundary(boundary));
 }
 std::cout<<"checks="<<checks<<" failures="<<failures<<"\n";return failures?1:0;
}
