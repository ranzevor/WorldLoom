#include <worldloom/kernel/world_persistence.hpp>
#include "consumer_checks.hpp"
#include <atomic>
#include <thread>
using namespace worldloom::core;using namespace worldloom::kernel;
void Bind(WorldRuntime& rt){
 CHECK(rt.RegisterRule(1,[](const ActionSnapshot& s){ActionEvaluation e;e.state=ActionState::COMPLETED;
  e.mutations.push_back({s.request.actor,1,MutationOp::ADD,PropertyValue(i64(1))});return e;})==ErrorCode::SUCCESS);
}
int main(){
 try{
  WorldRuntime runtime({222,1});CHECK(runtime.CreateEntity({1},{{1,PropertyValue(i64(0))}}).Succeeded());Bind(runtime);
  ActionRequest q;q.address=runtime.GetAddress();q.actor={1};q.target={1};q.rule_id=1;q.request_id=7;
  CHECK(runtime.SubmitAction(q).Succeeded());const auto once=runtime.ExportCheckpoint();
  CHECK(runtime.SubmitAction(q).Succeeded()&&runtime.ExportCheckpoint()==once);
  auto stale=q;stale.request_id=8;stale.expected_revision=1;CHECK(runtime.SubmitAction(stale).error_code==ErrorCode::ERR_WORLD_STALE_REVISION&&runtime.ExportCheckpoint()==once);
  std::vector<u8> bytes;CHECK(WorldCheckpointCodec::Encode(once,&bytes)==ErrorCode::SUCCESS);
  WorldCheckpoint decoded;CHECK(WorldCheckpointCodec::Decode(bytes,&decoded)==ErrorCode::SUCCESS&&decoded==once);
  WorldRuntime restored({222,1});Bind(restored);CHECK(restored.RestoreCheckpoint(decoded)==ErrorCode::SUCCESS);
  CHECK(restored.SubmitAction(q).Succeeded()&&restored.ExportCheckpoint()==once);
  bytes.back()^=1;CHECK(WorldCheckpointCodec::Decode(bytes,&decoded)!=ErrorCode::SUCCESS&&decoded==once);
  const auto revision=runtime.GetRevision();std::atomic<unsigned> wins=0;
  auto race=[&](u64 key){auto input=q;input.request_id=key;input.expected_revision=revision;if(runtime.SubmitAction(input).Succeeded())++wins;};
  std::thread a(race,20),b(race,21);a.join();b.join();
  CHECK(wins==1&&std::get<i64>(runtime.ReadField({1},1)->StorageValue())==2);
  return consumer::Finish();
 }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
