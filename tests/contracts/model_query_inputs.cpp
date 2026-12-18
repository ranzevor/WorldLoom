#define main ExistingRegistrySuiteMain
#include "model_registry.cpp"
#undef main
int main(){
 WorldModelRegistry registry;auto model=Model();CHECK(registry.Register(model)==ErrorCode::SUCCESS);
 auto lease=registry.Acquire(model.contract.key);WorldRuntime rt({200,1},1,0,1,1,Options());
 CHECK(rt.CreateEntity({10},{{1,PropertyValue(i64(1))}}).Succeeded());
 CHECK(WorldModelRegistry::Bind(rt,{lease},OwnerContext())==ErrorCode::SUCCESS);
 for(const std::string& id:{std::string(1,static_cast<char>(255)),std::string("a\0b",3)}){
  std::shared_ptr<const WorldModelQueryResult> out=std::make_shared<const WorldModelQueryResult>();const auto before=out;
  CHECK(lease.Query(rt,{10},id,&out)!=ErrorCode::SUCCESS&&out==before);
 }
 std::shared_ptr<const WorldModelQueryResult> out;
 CHECK(lease.Query(rt,{10},"valid.unknown",&out)==ErrorCode::SUCCESS&&out->knowledge==WorldModelKnowledge::UNSUPPORTED);
 CHECK(lease.Query(rt,{10},"../escape",&out)==ErrorCode::SUCCESS&&out->knowledge==WorldModelKnowledge::UNSUPPORTED);
 CHECK(lease.Query(rt,{10},"valid/path",&out)==ErrorCode::SUCCESS&&out->knowledge==WorldModelKnowledge::UNSUPPORTED);
 auto slash=Model(1,"path/model",25);CHECK(registry.Register(slash)==ErrorCode::SUCCESS);
 auto slashLease=registry.Acquire(slash.contract.key);CHECK(WorldModelRegistry::Bind(rt,{slashLease},OwnerContext())==ErrorCode::SUCCESS);
 CHECK(slashLease.Query(rt,{10},"path/model.count",&out)==ErrorCode::SUCCESS&&out->knowledge==WorldModelKnowledge::KNOWN);
 std::cout<<"checks="<<checks<<" failures="<<failures<<"\n";return failures?1:0;
}
