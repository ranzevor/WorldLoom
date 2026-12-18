#include <worldloom/protocol/codec.hpp>
#include "consumer_checks.hpp"
#include <array>
#include <algorithm>
#include <atomic>
#include <thread>
using namespace worldloom::core;using namespace worldloom::protocol;
int main(){
 try{
  const std::array<u8,3> payload{0,127,255};std::array<u8,23> frame{};
  auto encoded=EncodeSpec26Frame(7,static_cast<PduType>(1),payload,frame);CHECK(encoded.IsOk()&&encoded.Value()==23);
  auto parsed=ParseSpec26Frame(frame);CHECK(parsed.IsOk()&&parsed.Value().header.sequence_id==7&&parsed.Value().payload.data()==frame.data()+20);
  CHECK(std::equal(parsed.Value().payload.begin(),parsed.Value().payload.end(),payload.begin()));
  auto corrupt=frame;corrupt.back()^=1;CHECK(ParseSpec26Frame(corrupt).Error()==ErrorCode::ERR_PROTOCOL_CHECKSUM_FAILED);
  CHECK(ParseSpec26Frame(std::span(frame).first(22)).IsError());
  std::array<u8,1> small{77};CHECK(EncodeSpec26Frame(7,static_cast<PduType>(1),payload,small).Error()==ErrorCode::ERR_PROTOCOL_BUFFER_TOO_SMALL&&small[0]==77);
  std::atomic<unsigned> completed=0;
  auto worker=[&]{for(u32 i=0;i<32;++i){std::array<u8,23> bytes{};
   const auto out=EncodeSpec26Frame(i,static_cast<PduType>(1),payload,bytes);if(out.IsOk()&&ParseSpec26Frame(bytes).IsOk())++completed;}};
  std::thread a(worker),b(worker);a.join();b.join();CHECK(completed==64);return consumer::Finish();
 }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
