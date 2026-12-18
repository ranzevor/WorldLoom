#include <worldloom/external/command_validator.hpp>
#include <worldloom/external/world_http_ws_server.hpp>
#include <worldloom/external/world_stream_protocol.hpp>
#include "consumer_checks.hpp"
#include <array>
#include <cstring>
#include <limits>
using namespace worldloom::core;using namespace worldloom::external;
std::array<u8,40> Packet(u32 seq,ParsedMoveIntent move){
 std::array<u8,40> bytes{};std::memcpy(bytes.data()+24,&move,16);
 CommandPduHeaderPOD header{};header.magic=CommandDeserializerValidator::kMagicWord;header.version=1;
 header.cmd_type=static_cast<u16>(CommandType::CMD_MOVE_INTENT);header.seq_id=seq;header.sender_guid=55;header.payload_len=16;
 header.checksum_crc16=CommandDeserializerValidator::ComputeCRC16(std::span(bytes).subspan(24));std::memcpy(bytes.data(),&header,24);return bytes;
}
int main(){
 try{
  CommandDeserializerValidator validator;ParsedCommandContextPOD context{};
  auto bytes=Packet(1,{3,4,0,7});CHECK(validator.DeserializeAndValidate(bytes,2,context)&&context.IsValid()&&context.session_idx==2);
  ParsedMoveIntent decoded{};std::memcpy(&decoded,context.inline_payload,16);CHECK(decoded.dx==3&&decoded.dy==4&&decoded.action_flags==7);
  CHECK(!validator.DeserializeAndValidate(bytes,2,context)&&context.GetStatus()==CommandValidationStatus::ERR_REPLAY_DUPLICATE);
  CHECK(validator.DeserializeAndValidate(bytes,3,context));
  auto bad=Packet(2,{std::numeric_limits<float>::quiet_NaN(),0,0,0});
  CHECK(!validator.DeserializeAndValidate(bad,2,context)&&context.GetStatus()==CommandValidationStatus::ERR_FLOATING_NAN_INF);
  auto legal=Packet(2,{12,0,0,0});CHECK(validator.DeserializeAndValidate(legal,2,context));
  auto fast=Packet(3,{12.01f,0,0,0});CHECK(!validator.DeserializeAndValidate(fast,2,context)&&context.GetStatus()==CommandValidationStatus::ERR_SPEED_CHEAT);
  auto corrupt=Packet(3,{0,0,0,0});corrupt.back()^=1;CHECK(!validator.DeserializeAndValidate(corrupt,2,context)&&context.GetStatus()==CommandValidationStatus::ERR_CHECKSUM_MISMATCH);
  validator.ResetDeduplicationWindow();CHECK(validator.DeserializeAndValidate(bytes,2,context));
  WorldStreamServerHello sh{true,16,16,16,20,77,5,10,0,"world-a","main"};std::vector<u8> wbuf;WorldStreamServerHello sh_out{};
  CHECK(WorldStreamCodec::EncodeServerHello(sh,wbuf)==ErrorCode::SUCCESS&&WorldStreamCodec::DecodeServerHello(wbuf,sh_out)==ErrorCode::SUCCESS&&sh_out.participant_entity_id==77&&sh_out.world_id=="world-a"&&sh_out.branch_id=="main");
  return consumer::Finish();
 }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
