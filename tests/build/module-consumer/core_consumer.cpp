#include <worldloom/core/file_persistence.hpp>
#include "consumer_checks.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
using namespace worldloom::core;
std::string Read(const std::filesystem::path& p){std::ifstream in(p,std::ios::binary);return std::string(std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>());}
int main(){
 try{
  const auto folder=std::filesystem::temp_directory_path()/("WorldLoomCoreConsumer-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  CHECK(std::filesystem::create_directory(folder));const auto target=folder/"target.bin";const auto name=PlatformPathString(target);
  {
   ScopedExclusiveLock first(PlatformPathString(folder/"root.lease"));CHECK(first.Acquired());std::atomic<bool> other=false;
   std::thread contender([&]{ScopedExclusiveLock lease(PlatformPathString(folder/"root.lease"));other=lease.Acquired();});contender.join();CHECK(!other);
  }
  ScopedExclusiveLock recovered(PlatformPathString(folder/"root.lease"));CHECK(recovered.Acquired());
  auto put=[&](std::string text){return [text](std::ofstream& stream){stream.write(text.data(),static_cast<std::streamsize>(text.size()));return stream.good();};};
  auto old=WriteFileAtomically(name,put("old"),ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
  CHECK(old.error_code==ErrorCode::SUCCESS&&old.replaced&&old.synced_file&&old.synced_dir&&Read(target)=="old");
  auto partial=WriteFileAtomically(name,[](std::ofstream& stream){stream<<"partial";return false;},ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
  CHECK(!partial.replaced&&Read(target)=="old");
  auto thrown=WriteFileAtomically(name,[](std::ofstream&)->bool{throw std::runtime_error("synthetic short writer");},ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
  CHECK(!thrown.replaced&&Read(target)=="old");
  auto failedFlush=WriteFileAtomically(name,put("new"),ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,{},[](std::string*){return false;});
  CHECK(!failedFlush.replaced&&Read(target)=="old");
  auto visible=WriteFileAtomically(name,put("new"),ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,{}, {},[](const std::string&,std::string*){return false;});
  CHECK(visible.replaced&&!visible.synced_dir&&visible.error_code!=ErrorCode::SUCCESS&&Read(target)=="new");
  std::cout<<"synthetic_target="<<PlatformPathString(target)<<" visible="<<Read(target)<<"\n";return consumer::Finish();
 }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
