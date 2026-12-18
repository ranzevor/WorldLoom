// 逐个实际vector分配点核完整WAL候选与非空旧输出，关闭故障后沿同一cursor或输入立即重试。
#include <worldloom/kernel/wal_persistence.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0;
const char* stage = "initial";
const char* mode = "single";

std::size_t offset = 0, checks = 0;
void ObserveAllocation() {
    if (!armed) return;
    ++calls;
    if (remaining == 0) {
        injected = true;
        if (!persistent) armed = false;
        throw std::bad_alloc();
    }
    --remaining;
}
}

#if defined(_MSC_VER)
#define WORLDLOOM_ALLOC_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_ALLOC_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size) {
    ObserveAllocation();
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment) {
    ObserveAllocation();
    const auto align = static_cast<std::size_t>(alignment);
#if defined(_WIN32)
    if (auto* value = ::_aligned_malloc(size == 0 ? 1 : size, align)) return value;
#else
    const auto bytes = size == 0 ? align : size;
    if (bytes > std::numeric_limits<std::size_t>::max() - (align - 1)) throw std::bad_alloc();
    if (auto* value = std::aligned_alloc(align, (bytes + align - 1) / align * align)) return value;
#endif
    throw std::bad_alloc();
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment) {
    return ::operator new(size, alignment);
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(value);
#else
    std::free(value);
#endif
}
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
#undef WORLDLOOM_ALLOC_NOINLINE


#include <cinttypes>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <chrono>
#include <stdexcept>

namespace {
using namespace worldloom::kernel;
constexpr std::size_t kMeasure=std::numeric_limits<std::size_t>::max();
void Require(bool value,const char* reason){++checks;if(!value){armed=false;std::fprintf(stderr,"FAIL stage=%s mode=%s point=%zu injected=%d reason=%s\n",stage,mode,offset,injected,reason);std::exit(1);}}
void Arm(std::size_t point){remaining=point;calls=0;injected=false;armed=true;}
AtomicComponentPatch Patch(f32 value,u16 offset=0){AtomicComponentPatch p{};p.target_entity_idx=42;p.target_entity_gen=7;p.component_type_id=3;p.field_offset=offset;p.op_code=PatchOpCode::PATCH_OP_ADD_SCALAR;p.data_type=PatchDataType::TYPE_F32;p.payload_value.val_f32=value;return p;}
bool Same(std::span<const AtomicComponentPatch> a,std::span<const AtomicComponentPatch> b){return a.size()==b.size()&&(a.empty()||std::memcmp(a.data(),b.data(),a.size_bytes())==0);}
std::vector<u8> Read(const char* name){std::ifstream f(name,std::ios::binary);return {std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>()};}
void Save(const char* name,const std::vector<u8>& raw){std::ofstream f(name,std::ios::binary|std::ios::trunc);f.write(reinterpret_cast<const char*>(raw.data()),static_cast<std::streamsize>(raw.size()));f.flush();Require(f.good(),"真实WAL夹具完整落盘");}
struct Inputs {
    std::vector<AtomicComponentPatch> expected;
    std::vector<u8> complete,bad_crc,bad_header;
    Inputs(){
        WalWriter writer;const std::array<u8,8> metadata{1,2,3,4,5,6,7,8};Require(writer.Open("seed.wal",true)==ErrorCode::SUCCESS&&writer.WriteCheckpoint(100,metadata,false)==ErrorCode::SUCCESS&&writer.Finish()==ErrorCode::SUCCESS,"旧record来自真实非空CP元数据");
        Require(writer.Open("complete.wal",true)==ErrorCode::SUCCESS,"多事务真实目标打开");
        for(u64 tx=1;tx<=2;++tx){const std::array<AtomicComponentPatch,2> patches{Patch(static_cast<f32>(tx*7),0),Patch(static_cast<f32>(tx*3),4)};Require(writer.WriteTransaction(tx,100+tx,patches,tx)==ErrorCode::SUCCESS,"真实两字段非空事务接收");expected.insert(expected.end(),patches.begin(),patches.end());}
        Require(writer.Finish()==ErrorCode::SUCCESS,"实际完整目标成功同步结束");
        complete=Read("complete.wal");Require(complete.size()==8192&&expected.size()==4,"测量目标为两真实帧四patch");
        bad_crc=complete;bad_crc[4096+48+16]^=1;Save("bad-crc.wal",bad_crc);
        bad_header=complete;bad_header[4096+44]=1;Save("bad-header.wal",bad_header);
    }
    void Check()const{Require(Read("complete.wal")==complete&&Read("bad-crc.wal")==bad_crc&&Read("bad-header.wal")==bad_header,"全部输入真实文件字节保持");}
};
enum class Operation{ReaderFirst,ReaderSecond,ReaderCRC,ReaderHeader,ReaderEOF,ReaderClosed,Recovery,RecoveryCRC,RecoveryHeader,RecoveryCapacity,RecoveryZeroRecords,WriterAppend,WriterAppendCRC};
struct Case{const char* name;Operation operation;};
constexpr std::array<Case,13> cases{{{"reader-first",Operation::ReaderFirst},{"reader-second",Operation::ReaderSecond},{"reader-crc",Operation::ReaderCRC},{"reader-header",Operation::ReaderHeader},{"reader-eof",Operation::ReaderEOF},{"reader-closed",Operation::ReaderClosed},{"recovery-complete",Operation::Recovery},{"recovery-crc",Operation::RecoveryCRC},{"recovery-header",Operation::RecoveryHeader},{"recovery-capacity",Operation::RecoveryCapacity},{"recovery-zero-records",Operation::RecoveryZeroRecords},{"writer-append",Operation::WriterAppend},{"writer-append-crc",Operation::WriterAppendCRC}}};
struct SavedRecord{WalLogRecordHeader header;std::vector<u8> payload;bool valid;const u8* pointer;explicit SavedRecord(const ParsedWalRecord& v):header(v.header),payload(v.payload),valid(v.is_valid),pointer(v.payload.data()){}void Check(const ParsedWalRecord& v)const{Require(std::memcmp(&header,&v.header,sizeof(header))==0&&payload==v.payload&&valid==v.is_valid&&pointer==v.payload.data(),"失败/EOF完整旧header payload valid及借用地址保持");}};
bool ReaderOperation(Operation operation){return static_cast<unsigned>(operation)<=static_cast<unsigned>(Operation::ReaderClosed);}
WalReadStatus ExpectedRead(Operation op){if(op==Operation::ReaderCRC)return WalReadStatus::CORRUPTED_CRC;if(op==Operation::ReaderHeader)return WalReadStatus::CORRUPTED_HEADER;if(op==Operation::ReaderEOF)return WalReadStatus::END_OF_FILE;if(op==Operation::ReaderClosed)return WalReadStatus::CLOSED;return WalReadStatus::RECORD_OK;}
ErrorCode ExpectedRecovery(Operation op){if(op==Operation::RecoveryCRC)return ErrorCode::ERR_WAL_CRC_MISMATCH;if(op==Operation::RecoveryHeader)return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;if(op==Operation::RecoveryCapacity || op==Operation::RecoveryZeroRecords)return ErrorCode::ERR_WAL_CAPACITY_EXCEEDED;return ErrorCode::SUCCESS;}
struct RunResult{std::size_t points;};
RunResult RunReader(const Case& test,const Inputs& input,std::size_t point){
    WalReader reader;ParsedWalRecord record;
    Require(reader.Open("seed.wal")==ErrorCode::SUCCESS&&reader.ReadNextRecord(record)==WalReadStatus::RECORD_OK&&!record.payload.empty(),"旧读取输出是真实非空record");
    const char* filename=test.operation==Operation::ReaderCRC?"bad-crc.wal":test.operation==Operation::ReaderHeader?"bad-header.wal":"complete.wal";
    Require(reader.Open(filename)==ErrorCode::SUCCESS,"目标Reader实际打开");
    if(test.operation==Operation::ReaderSecond||test.operation==Operation::ReaderCRC||test.operation==Operation::ReaderHeader||test.operation==Operation::ReaderEOF)Require(reader.ReadNextRecord(record)==WalReadStatus::RECORD_OK,"目标Reader拥有真实首帧cursor");
    if(test.operation==Operation::ReaderEOF)Require(reader.ReadNextRecord(record)==WalReadStatus::RECORD_OK,"EOF控制拥有完整第二帧");
    if(test.operation==Operation::ReaderClosed)reader.Close();
    const SavedRecord saved(record);const auto old_cursor=reader.GetReadCursor();const auto old_size=reader.GetFileSize();
    WalReadStatus status=WalReadStatus::CLOSED;Arm(point);
    try{status=reader.ReadNextRecord(record);}catch(...){armed=false;Require(false,"Reader noexcept资源失败不得传播或终止");}
    armed=false;const auto measured=calls;
    if(injected){Require(status==WalReadStatus::ALLOCATION_FAILED,"每个实际分配故障返回准确Reader资源状态");saved.Check(record);Require(reader.GetReadCursor()==old_cursor&&reader.GetFileSize()==old_size,"分配失败Reader保cursor和源尺寸");}
    else if(status==WalReadStatus::RECORD_OK){Require(ExpectedRead(test.operation)==WalReadStatus::RECORD_OK&&record.is_valid&&record.payload.size()==48&&reader.GetReadCursor()==old_cursor+4096,"无故障交付完整真实两字段帧并准确推进");}
    else{Require(status==ExpectedRead(test.operation),"无故障拒绝/EOF/关闭返回具体状态");saved.Check(record);Require(reader.GetReadCursor()==old_cursor&&reader.GetFileSize()==old_size,"无故障拒绝不推进Reader");}
    if(injected){const auto retried=reader.ReadNextRecord(record);Require(retried==ExpectedRead(test.operation),"关闭注入后同record同cursor立即重试返回具体结果");if(retried==WalReadStatus::RECORD_OK)Require(record.is_valid&&record.payload.size()==48&&reader.GetReadCursor()==old_cursor+4096,"同对象重试交付原完整帧一次");else{saved.Check(record);Require(reader.GetReadCursor()==old_cursor,"拒绝重试保原cursor");}}
    input.Check();return{measured};
}
RunResult RunRecovery(const Case& test,const Inputs& input,std::size_t point){
    const std::vector<AtomicComponentPatch> saved{Patch(-500.0f),Patch(11.0f)};auto output=saved;const auto* pointer=output.data();
    const char* filename=test.operation==Operation::RecoveryCRC?"bad-crc.wal":test.operation==Operation::RecoveryHeader?"bad-header.wal":"complete.wal";
    WalRecoveryOptions options;options.base_revision=100;if(test.operation==Operation::RecoveryCapacity)options.max_patches=3;if(test.operation==Operation::RecoveryZeroRecords)options.max_records=0;
    WalRecoveryEngine::RecoveryResult result;Arm(point);
    try{result=WalRecoveryEngine::RecoverAndReplay(filename,output,options);}catch(...){armed=false;Require(false,"Recovery noexcept资源失败不得传播或终止");}
    armed=false;const auto measured=calls;
    if(test.operation==Operation::RecoveryZeroRecords)Require(measured==0&&!injected,"非空文件max_records0在任何vector构造/Read前拒绝且实测Calls0");
    if(injected){Require(result.error_code==ErrorCode::ERR_WAL_ALLOCATION_FAILED&&!result.output_published,"每个实际分配故障返回资源错误且不发布");Require(Same(output,saved)&&output.data()==pointer,"分配失败保护完整非空恢复输出与借用地址");}
    else if(result.error_code==ErrorCode::SUCCESS){Require(ExpectedRecovery(test.operation)==ErrorCode::SUCCESS&&result.output_published&&result.starting_revision==100&&result.recovered_revision==102&&result.total_transactions_replayed==2&&result.valid_bytes_processed==8192&&Same(output,input.expected),"无故障恢复逐字节交付真实完整四patch且版本计数准确");}
    else{Require(result.error_code==ExpectedRecovery(test.operation)&&!result.output_published&&Same(output,saved)&&output.data()==pointer,"非法输入或容量控制返回准确错误并保护完整旧输出");}
    if(injected){const auto retry=WalRecoveryEngine::RecoverAndReplay(filename,output,options);Require(retry.error_code==ExpectedRecovery(test.operation),"关闭注入后同恢复输入/输出立即重试");if(retry.error_code==ErrorCode::SUCCESS)Require(retry.output_published&&retry.recovered_revision==102&&Same(output,input.expected),"恢复重试完整采用一次实际patch序列");else Require(!retry.output_published&&Same(output,saved)&&output.data()==pointer,"拒绝恢复重试保持原完整输出");}
    input.Check();return{measured};
}
RunResult RunWriter(const Case& test,const Inputs& input,std::size_t point){
    WalFinalizationReceipt receipt;WalWriter writer(&receipt);const auto patch=Patch(5.0f);
    Require(writer.Open("old-owner.wal",true)==ErrorCode::SUCCESS&&writer.WriteTransaction(77,77,std::span(&patch,1),77)==ErrorCode::SUCCESS&&writer.Finish()==ErrorCode::SUCCESS,"追加Open前旧Owner已实际确认非空字节");
    const auto old_confirmed=writer.GetConfirmedOffset();const auto old_logical=writer.GetFileOffset();
    const char* filename=test.operation==Operation::WriterAppendCRC?"bad-crc.wal":"complete.wal";const auto expected=test.operation==Operation::WriterAppendCRC?ErrorCode::ERR_WAL_CRC_MISMATCH:ErrorCode::SUCCESS;
    ErrorCode code=ErrorCode::ERR_WAL_WRITE_FAILED;Arm(point);try{code=writer.Open(filename);}catch(...){armed=false;Require(false,"Writer追加校验实际分配失败不得传播或终止");}armed=false;const auto measured=calls;
    if(injected){Require(code==ErrorCode::ERR_WAL_ALLOCATION_FAILED&&!writer.IsOpen()&&writer.GetConfirmedOffset()==old_confirmed&&writer.GetFileOffset()==old_logical,"追加Open资源失败保已结束旧确认状态并核销新候选fd");}
    else if(code==ErrorCode::SUCCESS){Require(expected==ErrorCode::SUCCESS&&writer.IsOpen()&&writer.GetFileOffset()==8192&&writer.GetConfirmedOffset()==0,"合法追加Open采用实际完整末尾而不冒充本实例耐久确认");}
    else Require(code==expected&&!writer.IsOpen()&&writer.GetConfirmedOffset()==old_confirmed&&writer.GetFileOffset()==old_logical,"坏尾追加明确拒绝并保已经完成的旧确认状态");
    if(injected){const auto retry=writer.Open(filename);Require(retry==expected,"关闭故障后同Writer同追加来源立即重试");if(retry==ErrorCode::SUCCESS)Require(writer.IsOpen()&&writer.GetFileOffset()==8192&&writer.GetConfirmedOffset()==0,"追加重试只采用完整原文件边界");else Require(!writer.IsOpen()&&writer.GetConfirmedOffset()==old_confirmed&&writer.GetFileOffset()==old_logical,"拒绝追加重试保原确认所有权状态");}
    input.Check();return{measured};
}
RunResult Run(const Case& test,const Inputs& input,std::size_t point){if(test.operation==Operation::WriterAppend||test.operation==Operation::WriterAppendCRC)return RunWriter(test,input,point);return ReaderOperation(test.operation)?RunReader(test,input,point):RunRecovery(test,input,point);}
class ScopedDirectory{std::filesystem::path original_,directory_;public:ScopedDirectory():original_(std::filesystem::current_path()){const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();for(unsigned i=0;i<100;++i){directory_=original_/("wal-allocation-"+std::to_string(stamp)+"-"+std::to_string(i));if(std::filesystem::create_directory(directory_)){std::filesystem::current_path(directory_);return;}}throw std::runtime_error("无法创建独占WAL分配回归目录");}~ScopedDirectory(){std::error_code error;std::filesystem::current_path(original_,error);std::filesystem::remove(directory_,error);}};
}
int main(int argc,char** argv){
    if(argc>2)return 2;
    std::setvbuf(stdout,nullptr,_IONBF,0);std::set_terminate([]{armed=false;std::fprintf(stderr,"UNEXPECTED_TERMINATE stage=%s mode=%s point=%zu injected=%d\n",stage,mode,offset,injected);std::_Exit(86);});
    const ScopedDirectory directory;const Inputs input;std::size_t groups=0,fault_points=0;
    for(const auto& test:cases){if(argc==2&&std::strstr(test.name,argv[1])==nullptr)continue;stage=test.name;for(const auto* selected:{"single","persistent"}){mode=selected;persistent=mode[0]=='p';offset=kMeasure;const auto first=Run(test,input,kMeasure),second=Run(test,input,kMeasure);Require(first.points==second.points,"两次无故障控制的实际分配点相同");if(test.operation==Operation::ReaderFirst||test.operation==Operation::Recovery)Require(first.points>0,"合法非空核心路径确实分配并进入扫描");for(offset=0;offset<=first.points;++offset){Run(test,input,offset);Require(injected==(offset<first.points),"每个测得实际分配点单次/持续注入，末尾哨兵不注入");fault_points+=injected;}++groups;std::printf("allocation_group=%s mode=%s points=%zu status=passed\n",stage,mode,first.points);}}
    Require(groups>0,"至少选择一组实际分配回归");std::printf("wal_allocation groups=%zu fault_points=%zu checks=%zu status=passed\n",groups,fault_points,checks);return 0;
}
