#include <worldloom/observability/cryptographic_audit.hpp>
#include <worldloom/observability/metrics_telemetry.hpp>
#include "consumer_checks.hpp"
#include <array>
#include <thread>
using namespace worldloom::core;using namespace worldloom::observability;
int main(){
 try{
  CryptographicAuditLedger ledger;const std::array<u8,3> bytes{1,2,3};std::array<AuditLogEntryPOD,3> chain{};
  for(u32 i=0;i<3;++i)chain[i]=ledger.AppendAuditLog(AuditOpcode::OP_SYSTEM_CONFIG_MUT,8,i,bytes);
  CHECK(ledger.GetCurrentSequence()==3&&ledger.VerifyChainIntegrity(chain).valid);
  auto tampered=chain;tampered[1].actor_guid^=1;const auto rejected=ledger.VerifyChainIntegrity(tampered);
  CHECK(!rejected.valid&&rejected.corrupted_index==1&&rejected.corrupted_seq_id==2);
  SynchronizedTelemetryRing<128> ring;
  auto writer=[&](u64 base){for(u64 i=0;i<32;++i){TelemetryMetricSamplePOD sample{};sample.metric_id=1;
   sample.metric_type=MetricType::METRIC_COUNTER;sample.counter_value=base+i;ring.RecordSample(sample);}};
  std::thread a(writer,0),b(writer,100);a.join();b.join();CHECK(ring.GetWriteCursor()==64);
  std::array<TelemetryMetricSamplePOD,128> samples{};u64 first=0,second=0;
  CHECK(ring.ReadBatch(first,samples)==64&&ring.ReadBatch(second,samples)==64&&first==64&&second==64);
  CHECK(ring.ReadBatch(first,samples)==0);ring.Reset();first=0;second=0;
  CHECK(ring.ReadBatch(first,samples)==0&&ring.GetWriteCursor()==0);
  for(u64 i=0;i<160;++i){TelemetryMetricSamplePOD sample{};sample.counter_value=i;ring.RecordSample(sample);}
  CHECK(ring.ReadBatch(first,samples)==128&&samples.front().counter_value==32&&samples.back().counter_value==159);
  return consumer::Finish();
 }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
