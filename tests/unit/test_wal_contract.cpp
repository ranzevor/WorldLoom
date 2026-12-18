#include <worldloom/kernel/wal_persistence.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <stdexcept>
#include <utility>
#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif
#include <cstdio>
#include <cinttypes>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>


#if defined(_MSC_VER) && defined(_DEBUG)
namespace {
int CaptureCrtReport(int type,char* message,int*) {
    if(type==_CRT_ASSERT || type==_CRT_ERROR) {
        std::fprintf(stderr,"CRT_FAILURE type=%d %s\n",type,message?message:"");
        std::fflush(stderr);
        std::_Exit(87);
    }
    return 0;
}
}
#endif

using namespace worldloom::core;
using namespace worldloom::kernel;
namespace {
u32 checks = 0, failures = 0;
void Check(bool ok, const char* label) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL %s\n", label); }
}
AtomicComponentPatch Patch(f32 value, PatchOpCode operation = PatchOpCode::PATCH_OP_ADD_SCALAR) {
    AtomicComponentPatch patch{};
    patch.target_entity_idx = 42; patch.target_entity_gen = 7; patch.component_type_id = 3;
    patch.field_offset = 0; patch.op_code = operation; patch.data_type = PatchDataType::TYPE_F32;
    patch.payload_value.val_f32 = value; return patch;
}
bool Same(std::span<const AtomicComponentPatch> left, std::span<const AtomicComponentPatch> right) {
    return left.size() == right.size() && (left.empty() || std::memcmp(left.data(), right.data(), left.size_bytes()) == 0);
}
std::vector<u8> Read(const char* name) {
    std::ifstream stream(name, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
void Save(const char* name, std::span<const u8> bytes) {
    std::ofstream stream(name, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    stream.flush(); Check(stream.good(), "fixture real file complete write");
}
bool Log(const char* name, std::span<const u64> revisions) {
    WalWriter writer; if (writer.Open(name, true) != ErrorCode::SUCCESS) return false;
    for (size_t index = 0; index < revisions.size(); ++index) {
        const auto patch = Patch(index == 0 ? 7.0f : 3.0f);
        if (writer.WriteTransaction(index + 1, revisions[index], std::span(&patch, 1), index + 1) != ErrorCode::SUCCESS) return false;
    }
    if (writer.Flush() != ErrorCode::SUCCESS) return false;
    (void)writer.Close(); return std::filesystem::file_size(name) == revisions.size() * kWalSectorSize;
}
f32 Apply(std::span<const AtomicComponentPatch> patches) {
    f32 value = 100.0f;
    for (const auto& patch : patches) {
        if (patch.op_code == PatchOpCode::PATCH_OP_ADD_SCALAR) value += patch.payload_value.val_f32;
        else if (patch.op_code == PatchOpCode::PATCH_OP_SET_RAW) value = patch.payload_value.val_f32;
    }
    return value;
}
void Baseline() {
    const std::array<u64,1> old{1}; Check(Log("old.wal", old), "real old revision WAL persisted");
    std::vector<AtomicComponentPatch> output{Patch(-500.0f, PatchOpCode::PATCH_OP_SET_RAW)};
    auto result = WalRecoveryEngine::RecoverAndReplay("old.wal", output, 100);
    std::printf("old base=%" PRIu64 " recovered=%" PRIu64 " tx=%" PRIu64 " patches=%zu value=%g error=%u\n", result.starting_revision, result.recovered_revision, result.total_transactions_replayed, output.size(), Apply(output), static_cast<u32>(result.error_code));
    Check(result.error_code == ErrorCode::SUCCESS && result.recovered_revision == 100, "snapshot100 not regressed by old revision1");
    Check(result.total_transactions_replayed == 0 && output.empty() && Apply(output) == 100.0f, "old delta excluded from real snapshot state");
    const std::array<u64,2> mixed{1,101}; Check(Log("mixed.wal", mixed), "real old and new deltas persisted");
    output = {Patch(-500.0f, PatchOpCode::PATCH_OP_SET_RAW)};
    result = WalRecoveryEngine::RecoverAndReplay("mixed.wal", output, 100);
    std::printf("mixed base=%" PRIu64 " recovered=%" PRIu64 " tx=%" PRIu64 " patches=%zu value=%g error=%u\n", result.starting_revision, result.recovered_revision, result.total_transactions_replayed, output.size(), Apply(output), static_cast<u32>(result.error_code));
    Check(result.error_code == ErrorCode::SUCCESS && result.recovered_revision == 101, "future delta recovers current revision");
    Check(result.total_transactions_replayed == 1 && output.size() == 1 && Apply(output) == 103.0f, "snapshot skips old ADD7 then applies new ADD3 exactly once");
    WalWriter checkpoint; Check(checkpoint.Open("old-checkpoint.wal",true) == ErrorCode::SUCCESS && checkpoint.WriteCheckpoint(1, {}, false) == ErrorCode::SUCCESS, "real old checkpoint end persisted"); (void)checkpoint.Close();
    output = {Patch(-500.0f, PatchOpCode::PATCH_OP_SET_RAW)};
    result = WalRecoveryEngine::RecoverAndReplay("old-checkpoint.wal", output, 100);
    std::printf("checkpoint base=%" PRIu64 " recovered=%" PRIu64 " tx=%" PRIu64 " patches=%zu error=%u\n", result.starting_revision, result.recovered_revision, result.total_transactions_replayed, output.size(), static_cast<u32>(result.error_code));
    Check(result.error_code == ErrorCode::SUCCESS && result.recovered_revision == 100 && output.empty(), "old checkpoint metadata cannot roll snapshot revision back");
}
void FailedCandidates() {
    const std::array<u64,2> revisions{101,102}; Check(Log("complete.wal", revisions), "two nonempty transactions persisted");
    const auto original = Read("complete.wal");
    auto truncated = original; truncated.resize(kWalSectorSize + sizeof(WalLogRecordHeader)-1); Save("truncated.wal", truncated);
    const std::vector<AtomicComponentPatch> previous{Patch(-500.0f,PatchOpCode::PATCH_OP_SET_RAW),Patch(11.0f)};
    auto output = previous; auto result = WalRecoveryEngine::RecoverAndReplay("truncated.wal", output,100);
    std::printf("truncated recovered=%" PRIu64 " tx=%" PRIu64 " valid=%" PRIu64 " patches=%zu retained=%d error=%u\n",result.recovered_revision,result.total_transactions_replayed,result.valid_bytes_processed,output.size(),Same(output,previous),static_cast<u32>(result.error_code));
    Check(result.error_code == ErrorCode::ERR_WAL_REPLAY_CORRUPTED && result.valid_bytes_processed==kWalSectorSize, "truncated real tail detected with actual valid prefix evidence");
    Check(Same(output,previous), "failed truncated recovery preserves nonempty old output");
    auto unknown=original; WalLogRecordHeader header{}; std::memcpy(&header,unknown.data()+kWalSectorSize,sizeof(header));
    header.record_type=static_cast<WalRecordType>(0xffff); header.checksum_crc32=ComputeWalRecordCRC32(header,std::span(unknown).subspan(kWalSectorSize+sizeof(header),header.payload_bytes_len));
    std::memcpy(unknown.data()+kWalSectorSize,&header,sizeof(header)); Save("unknown-type.wal",unknown);
    output=previous; result=WalRecoveryEngine::RecoverAndReplay("unknown-type.wal",output,100);
    std::printf("unknown recovered=%" PRIu64 " tx=%" PRIu64 " valid=%" PRIu64 " patches=%zu retained=%d error=%u\n",result.recovered_revision,result.total_transactions_replayed,result.valid_bytes_processed,output.size(),Same(output,previous),static_cast<u32>(result.error_code));
    Check(result.error_code==ErrorCode::ERR_WAL_REPLAY_CORRUPTED,"checksum-correct unknown record type rejected");
    Check(Same(output,previous),"unknown record recovery preserves nonempty old output");
    auto corrupt=original; corrupt[kWalSectorSize+sizeof(WalLogRecordHeader)+4]^=1; Save("bad-crc.wal",corrupt);
    output=previous; result=WalRecoveryEngine::RecoverAndReplay("bad-crc.wal",output,100);
    std::printf("CRC recovered=%" PRIu64 " tx=%" PRIu64 " valid=%" PRIu64 " patches=%zu retained=%d error=%u\n",result.recovered_revision,result.total_transactions_replayed,result.valid_bytes_processed,output.size(),Same(output,previous),static_cast<u32>(result.error_code));
    Check(result.error_code==ErrorCode::ERR_WAL_CRC_MISMATCH,"nonempty valid prefix plus real bad CRC rejected");
    Check(Same(output,previous),"CRC failure preserves nonempty old output");
    output=previous; result=WalRecoveryEngine::RecoverAndReplay("missing.wal",output,100);
    Check(result.error_code==ErrorCode::ERR_WAL_REPLAY_CORRUPTED,"missing file failure explicit");
    Check(Same(output,previous),"missing file failure preserves nonempty old output");
}
void RealFailedWriter() {
#if defined(_WIN32)
    const char* device="NUL";
#else
    const char* device="/dev/full";
#endif
    WalWriter writer; const auto opened=writer.Open(device); const auto patch=Patch(7.0f);
    const auto appended=writer.WriteTransaction(1,101,std::span(&patch,1),1);
    const auto before=writer.GetFileOffset(); const auto flushed=writer.Flush(); const auto pending=writer.GetFileOffset();
    std::printf("device=%s open=%u write=%u before=%" PRIu64 " flush=%u pending=%" PRIu64 "\n",device,static_cast<u32>(opened),static_cast<u32>(appended),before,static_cast<u32>(flushed),pending);
    if(opened==ErrorCode::SUCCESS && appended==ErrorCode::SUCCESS && flushed==ErrorCode::ERR_WAL_WRITE_FAILED) {
        Check(before==kWalSectorSize && pending==before,"real I/O failure retains pending before close");
        const auto close_result=writer.Close(); const auto after=writer.GetFileOffset();
        std::printf("failed Close pending before=%" PRIu64 " after=%" PRIu64 " close_code=%u\n",pending,after,static_cast<unsigned>(close_result));
        Check(after==pending,"Close after actual write or sync failure preserves pending retry state");
        const std::vector<u8> marker{0x6b,0x65,0x65,0x70}; Save("reopen-target.wal",marker);
        WalWriter reopen; const auto secondOpen=reopen.Open(device); const auto secondWrite=reopen.WriteTransaction(1,101,std::span(&patch,1),1);
        const auto secondFlush=reopen.Flush(); const auto secondPending=reopen.GetFileOffset();
        const auto replacement=reopen.Open("reopen-target.wal",true);
        std::printf("reopen device open=%u write=%u flush=%u pending=%" PRIu64 " replacement=%u bytes=%zu after=%" PRIu64 "\n",static_cast<u32>(secondOpen),static_cast<u32>(secondWrite),static_cast<u32>(secondFlush),secondPending,static_cast<u32>(replacement),Read("reopen-target.wal").size(),reopen.GetFileOffset());
        Check(replacement==ErrorCode::ERR_WAL_WRITE_FAILED && Read("reopen-target.wal")==marker && reopen.GetFileOffset()==secondPending,"failed pending flush prevents replacement open and target truncation");
    } else {
        (void)writer.Close(); std::printf("device path did not produce a reachable flush failure; failed Close and reopen not validated on this platform\n");
    }
}
}

namespace {
u64 U64At(std::span<const u8> bytes, size_t offset, unsigned width) {
    u64 value=0; for(unsigned index=0;index<width;++index)value|=static_cast<u64>(bytes[offset+index])<<(8*index); return value;
}
void Put(std::vector<u8>& bytes,size_t offset,u64 value,unsigned width) {
    for(unsigned index=0;index<width;++index)bytes.at(offset+index)=static_cast<u8>(value>>(8*index));
}
u32 ReferenceCRC(std::span<const u8> header,std::span<const u8> payload) {
    u32 value=0xffffffffu;
    for(const auto part:{header,payload})for(const u8 byte:part){value^=byte;for(unsigned bit=0;bit<8;++bit)value=(value>>1)^((value&1)?0xedb88320u:0u);}
    return value^0xffffffffu;
}
void Recheck(std::vector<u8>& bytes,size_t frame) {
    const auto length=static_cast<size_t>(U64At(bytes,frame+32,4));
    Put(bytes,frame+40,ReferenceCRC(std::span(bytes).subspan(frame,36),std::span(bytes).subspan(frame+48,length)),4);
}
std::vector<u8> Change(const std::vector<u8>& source,size_t frame,size_t offset,u64 value,unsigned width) {
    auto result=source;Put(result,frame+offset,value,width);Recheck(result,frame);return result;
}
struct SavedRecord {
    WalLogRecordHeader header;std::vector<u8> payload;bool valid;const u8* pointer;
    explicit SavedRecord(const ParsedWalRecord& record):header(record.header),payload(record.payload),valid(record.is_valid),pointer(record.payload.data()){}
    bool IsSame(const ParsedWalRecord& record)const {
        return std::memcmp(&header,&record.header,sizeof(header))==0 && payload==record.payload && valid==record.is_valid && pointer==record.payload.data();
    }
};
void RejectRead(const char* name,const std::vector<u8>& bytes,bool first,WalReadStatus expected) {
    Save(name,bytes);const auto original=Read(name);
    WalReader reader;ParsedWalRecord record;
    Check(reader.Open("enhanced-complete.wal")==ErrorCode::SUCCESS && reader.ReadNextRecord(record)==WalReadStatus::RECORD_OK,"seed Reader output from actual full nonempty TX");
    Check(reader.Open(name)==ErrorCode::SUCCESS,"open immutable malformed real file");
    if(!first)Check(reader.ReadNextRecord(record)==WalReadStatus::RECORD_OK,"legal nonempty prefix read before rejected frame");
    const SavedRecord old(record);const auto cursor=reader.GetReadCursor();
    const auto status=reader.ReadNextRecord(record);
    std::printf("reader_case=%s status=%u cursor=%" PRIu64 "\n",name,static_cast<unsigned>(status),reader.GetReadCursor());
    Check(status==expected,"Reader returns exact malformed or capacity status");
    Check(old.IsSame(record) && reader.GetReadCursor()==cursor,"failed Reader preserves full old header payload valid pointer and cursor");
    Check(reader.ReadNextRecord(record)==expected && old.IsSame(record) && reader.GetReadCursor()==cursor,"repeated rejected read preserves same nonempty output and cursor");
    reader.Close();Check(Read(name)==original,"Reader refusal leaves actual source file unchanged");
}
void RejectRecovery(const char* name,const std::vector<u8>& bytes,ErrorCode expected,u64 base=100) {
    Save(name,bytes);const auto original=Read(name);
    const std::vector<AtomicComponentPatch> previous{Patch(-500.0f,PatchOpCode::PATCH_OP_SET_RAW),Patch(11.0f)};
    auto output=previous;const auto* pointer=output.data();const auto result=WalRecoveryEngine::RecoverAndReplay(name,output,base);
    std::printf("recovery_case=%s error=%u recovered=%" PRIu64 " tx=%" PRIu64 " valid=%" PRIu64 "\n",name,static_cast<unsigned>(result.error_code),result.recovered_revision,result.total_transactions_replayed,result.valid_bytes_processed);
    Check(result.error_code==expected && !result.output_published,"failed recovery reports exact error and no published candidate");
    Check(Same(output,previous) && output.data()==pointer,"failed recovery protects complete nonempty old output and borrow address");
    Check(Read(name)==original,"failed recovery neither truncates nor rewrites immutable WAL");
}
void ReaderContract() {
    const std::array<u64,2> revisions{101,102};Check(Log("enhanced-complete.wal",revisions),"enhanced full nonempty control file persisted");
    const auto raw=Read("enhanced-complete.wal");
    Check(U64At(raw,40,4)==ReferenceCRC(std::span(raw).first(36),std::span(raw).subspan(48,24)),"independent CRC reference matches actual old compatible frame");
    struct HeaderCase {const char* name;size_t offset;u64 value;unsigned width;};
    constexpr std::array<HeaderCase,10> cases{{{"unknown-type.wal",4,65535,2},{"fork-type.wal",4,4,2},{"heartbeat-type.wal",4,5,2},{"compressed.wal",6,1,2},{"unknown-flag.wal",6,32768,2},{"reserved.wal",44,1,4},{"zero-tx.wal",8,0,8},{"zero-revision.wal",16,0,8},{"patch-length.wal",32,1,4},{"checkpoint-tx.wal",4,3,2}}};
    for(const auto& test:cases)RejectRead(test.name,Change(raw,4096,test.offset,test.value,test.width),false,WalReadStatus::CORRUPTED_HEADER);
    struct PatchCase {const char* name;size_t offset;u64 value;unsigned width;};
    constexpr std::array<PatchCase,5> patch_cases{{{"patch-opcode.wal",48+12,255,1},{"patch-type.wal",48+13,255,1},{"patch-generation.wal",48+4,0,4},{"patch-nonfinite.wal",48+16,0x7fc00000,4},{"patch-reserved.wal",48+14,1,2}}};
    for(const auto& test:patch_cases)RejectRead(test.name,Change(raw,4096,test.offset,test.value,test.width),false,WalReadStatus::CORRUPTED_HEADER);
    auto third=std::vector<u8>(raw.begin()+4096,raw.end());third=Change(third,0,8,3,8);third=Change(third,0,16,103,8);third=Change(third,0,24,3,8);
    auto jumped=raw;jumped.insert(jumped.end(),third.begin(),third.end());jumped=Change(jumped,0,36,8192,4);
    RejectRead("alignment-jump.wal",jumped,true,WalReadStatus::CORRUPTED_HEADER);
    const size_t count=(2*1024*1024-48)/24+1;const size_t payload=count*24;const size_t total=(48+payload+4095)/4096*4096;
    std::vector<u8> oversized(total,0);std::copy_n(raw.begin(),48,oversized.begin());
    for(size_t index=0;index<count;++index)std::copy_n(raw.begin()+48,24,oversized.begin()+48+index*24);
    Put(oversized,32,payload,4);Put(oversized,36,total,4);Recheck(oversized,0);
    RejectRead("canonical-capacity.wal",oversized,true,WalReadStatus::CAPACITY_EXCEEDED);
    WalReader reader;ParsedWalRecord record;
    Check(reader.Open("enhanced-complete.wal")==ErrorCode::SUCCESS && reader.ReadNextRecord(record)==WalReadStatus::RECORD_OK && reader.ReadNextRecord(record)==WalReadStatus::RECORD_OK,"Reader consumes both exact control records");
    const SavedRecord old(record);const auto cursor=reader.GetReadCursor();const auto size=reader.GetFileSize();
    Check(reader.ReadNextRecord(record)==WalReadStatus::END_OF_FILE && old.IsSame(record) && reader.GetReadCursor()==cursor,"EOF preserves full old Reader output and cursor");
    Check(reader.Open("absent-reader.wal")!=ErrorCode::SUCCESS && reader.GetReadCursor()==cursor && reader.GetFileSize()==size,"failed Reader Open protects current descriptor size and cursor");
    Check(reader.ReadNextRecord(record)==WalReadStatus::END_OF_FILE && old.IsSame(record),"old Reader remains usable after failed replacement Open");
    reader.Close();Check(reader.ReadNextRecord(record)==WalReadStatus::CLOSED && old.IsSame(record),"closed Reader is distinct and preserves old record");
}
void SequenceAndLSN() {
    const auto raw=Read("enhanced-complete.wal");
    RejectRecovery("conflict-id.wal",Change(raw,4096,8,1,8),ErrorCode::ERR_WAL_SEQUENCE_INVALID);
    RejectRecovery("same-revision.wal",Change(raw,4096,16,101,8),ErrorCode::ERR_WAL_SEQUENCE_INVALID);
    RejectRecovery("revision-gap.wal",Change(raw,4096,16,103,8),ErrorCode::ERR_WAL_SEQUENCE_INVALID);
    RejectRecovery("revision-reverse.wal",Change(raw,4096,16,100,8),ErrorCode::ERR_WAL_SEQUENCE_INVALID);
    auto decreasing=Change(raw,0,8,2,8);decreasing=Change(decreasing,4096,8,1,8);RejectRecovery("id-reverse.wal",decreasing,ErrorCode::ERR_WAL_SEQUENCE_INVALID);
    auto repeat=std::vector<u8>(raw.begin(),raw.begin()+4096);repeat.insert(repeat.end(),raw.begin(),raw.end());Save("exact-repeat.wal",repeat);
    std::vector<AtomicComponentPatch> output{Patch(-500.0f,PatchOpCode::PATCH_OP_SET_RAW)};
    auto result=WalRecoveryEngine::RecoverAndReplay("exact-repeat.wal",output,100);
    Check(result.error_code==ErrorCode::SUCCESS && result.output_published && result.recovered_revision==102 && result.total_transactions_replayed==2 && result.duplicates_skipped==1 && result.valid_bytes_processed==12288,"adjacent exact physical TX duplicate counted once and full byte boundary validated");
    Check(output.size()==2 && Apply(output)==110.0f,"adjacent exact duplicate does not reapply either ADD");
    auto changed=repeat;Put(changed,4096+24,2,8);Recheck(changed,4096);RejectRecovery("timestamp-conflict.wal",changed,ErrorCode::ERR_WAL_SEQUENCE_INVALID);
    changed=repeat;Put(changed,4096+48+16,0x40800000,4);Recheck(changed,4096);RejectRecovery("payload-conflict.wal",changed,ErrorCode::ERR_WAL_SEQUENCE_INVALID);
    WalWriter marker;const std::array<u8,3> metadata{0,0xff,0x80};Check(marker.Open("marker.wal",true)==ErrorCode::SUCCESS && marker.WriteCheckpoint(99,metadata,false)==ErrorCode::SUCCESS && marker.Finish()==ErrorCode::SUCCESS,"real checkpoint metadata marker persisted");
    const auto marker_raw=Read("marker.wal");changed.assign(raw.begin(),raw.begin()+4096);changed.insert(changed.end(),marker_raw.begin(),marker_raw.end());changed.insert(changed.end(),raw.begin(),raw.begin()+4096);RejectRecovery("marker-separated-duplicate.wal",changed,ErrorCode::ERR_WAL_SEQUENCE_INVALID);
    changed.assign(raw.begin(),raw.begin()+4096);changed.insert(changed.end(),marker_raw.begin(),marker_raw.end());changed.insert(changed.end(),raw.begin()+4096,raw.end());Save("marker-neutral.wal",changed);
    output={Patch(-500.0f)};result=WalRecoveryEngine::RecoverAndReplay("marker-neutral.wal",output,100);
    Check(result.error_code==ErrorCode::SUCCESS && result.output_published && result.recovered_revision==102 && result.total_transactions_replayed==2 && output.size()==2 && Apply(output)==110.0f,"checkpoint metadata neither skips TX nor changes recovered revision");
    const std::array<u64,2> suffix{100,101};Check(Log("lsn-control.wal",suffix),"real snapshot prefix and suffix persisted");
    WalRecoveryOptions options;options.base_revision=100;options.checkpoint_byte_lsn=4096;
    output={Patch(-500.0f)};result=WalRecoveryEngine::RecoverAndReplay("lsn-control.wal",output,options);
    Check(result.error_code==ErrorCode::SUCCESS && result.output_published && result.recovered_revision==101 && result.total_transactions_replayed==1 && result.transactions_skipped==1 && output.size()==1 && Apply(output)==103.0f,"actual checkpoint byte boundary skips matching prefix and applies suffix exactly once");
    for(const auto boundary:{u64{4097},u64{8193},u64{8192}}) {
        options.checkpoint_byte_lsn=boundary;const std::vector<AtomicComponentPatch> old{Patch(-500.0f),Patch(11.0f)};output=old;const auto* pointer=output.data();result=WalRecoveryEngine::RecoverAndReplay("lsn-control.wal",output,options);
        Check(result.error_code==ErrorCode::ERR_WAL_SEQUENCE_INVALID && !result.output_published && Same(output,old) && output.data()==pointer,"nonboundary out-of-file or mismatched checkpoint byte LSN rejects with complete output protection");
    }
    options.checkpoint_byte_lsn=4096;
    for(const auto base:{u64{99},u64{101}}) {
        options.base_revision=base;const std::vector<AtomicComponentPatch> old{Patch(-500.0f),Patch(11.0f)};output=old;const auto* pointer=output.data();result=WalRecoveryEngine::RecoverAndReplay("lsn-control.wal",output,options);
        Check(result.error_code==ErrorCode::ERR_WAL_SEQUENCE_INVALID && !result.output_published && Same(output,old) && output.data()==pointer,"checkpoint prefix version and suffix version must match base boundary");
    }
    options.base_revision=101;options.checkpoint_byte_lsn=8192;output={Patch(-500.0f)};result=WalRecoveryEngine::RecoverAndReplay("lsn-control.wal",output,options);
    Check(result.error_code==ErrorCode::SUCCESS && result.output_published && result.recovered_revision==101 && output.empty() && result.transactions_skipped==2,"checkpoint LSN at clean EOF publishes empty suffix without version change");
    for(unsigned limit=0;limit<3;++limit) {
        WalRecoveryOptions bounded;bounded.base_revision=100;if(limit==0)bounded.max_file_bytes=8191;else if(limit==1)bounded.max_records=1;else bounded.max_patches=1;
        const std::vector<AtomicComponentPatch> old{Patch(-500.0f),Patch(11.0f)};output=old;const auto* pointer=output.data();result=WalRecoveryEngine::RecoverAndReplay("enhanced-complete.wal",output,bounded);
        Check(result.error_code==ErrorCode::ERR_WAL_CAPACITY_EXCEEDED && !result.output_published && Same(output,old) && output.data()==pointer,"file record and aggregate patch budgets reject before output adoption");
    }
    options={};options.base_revision=100;options.max_file_bytes=8192;options.max_records=2;options.max_patches=2;output={Patch(-500.0f)};result=WalRecoveryEngine::RecoverAndReplay("enhanced-complete.wal",output,options);
    Check(result.error_code==ErrorCode::SUCCESS && result.output_published && output.size()==2,"exact file record and patch budgets succeed");
}
void WriterLifecycle() {
    WalFinalizationReceipt receipt;
    {WalWriter writer(&receipt);Check(writer.Open("lifecycle.wal",true)==ErrorCode::SUCCESS,"receipt Writer real file opened");const auto patch=Patch(7.0f);Check(writer.WriteTransaction(1,101,std::span(&patch,1),1)==ErrorCode::SUCCESS && writer.GetConfirmedOffset()==0 && writer.GetFileOffset()==4096,"buffer acceptance distinct from confirmed byte boundary");WalWriter moved(std::move(writer));Check(!writer.IsOpen() && moved.IsOpen() && moved.GetFileOffset()==4096 && moved.GetConfirmedOffset()==0,"move transfers one fd buffer pending and confirmation owner");Check(moved.Finish()==ErrorCode::SUCCESS && moved.Finish()==ErrorCode::SUCCESS && !moved.IsOpen() && moved.GetConfirmedOffset()==4096,"successful Finish confirms and closes once with idempotent result");Check(receipt.last_error==ErrorCode::SUCCESS && receipt.closed && receipt.confirmed_offset==4096 && receipt.unconfirmed_bytes==0 && !receipt.discarded_unconfirmed,"retained receipt reports actual confirmed lifecycle");}
    std::vector<AtomicComponentPatch> output;auto result=WalRecoveryEngine::RecoverAndReplay("lifecycle.wal",output,100);Check(result.error_code==ErrorCode::SUCCESS && result.output_published && output.size()==1 && Apply(output)==107.0f,"moved successful Writer actual file recovers once");
#if defined(_WIN32)
    const char* device="NUL";
#else
    const char* device="/dev/full";
#endif
    WalFinalizationReceipt failed;
    {WalWriter writer(&failed);const auto patch=Patch(7.0f);Check(writer.Open(device)==ErrorCode::SUCCESS && writer.WriteTransaction(1,101,std::span(&patch,1),1)==ErrorCode::SUCCESS,"actual failure device accepts nonempty pending TX");Check(writer.Flush()==ErrorCode::ERR_WAL_WRITE_FAILED && writer.Finish()==ErrorCode::ERR_WAL_WRITE_FAILED && writer.Close()==ErrorCode::ERR_WAL_WRITE_FAILED && writer.IsOpen() && writer.GetConfirmedOffset()==0 && writer.GetFileOffset()==4096,"actual failed Flush Finish Close retain open fd and all pending bytes");Check(failed.last_error==ErrorCode::ERR_WAL_WRITE_FAILED && failed.confirmed_offset==0 && failed.unconfirmed_bytes==4096 && !failed.closed && !failed.discarded_unconfirmed,"failed live receipt accurately exposes unconfirmed range");Check(writer.Open("must-not-create.wal",true)==ErrorCode::ERR_WAL_WRITE_FAILED && !std::filesystem::exists("must-not-create.wal") && writer.GetFileOffset()==4096,"failed old Finish prevents creating fresh replacement path");}
    Check(failed.last_error==ErrorCode::ERR_WAL_WRITE_FAILED && failed.closed && failed.confirmed_offset==0 && failed.unconfirmed_bytes==4096 && failed.discarded_unconfirmed,"destructor retained receipt reports real failed sync and disposal bytes");
    WalFinalizationReceipt abandoned;
    {WalWriter writer(&abandoned);const auto patch=Patch(7.0f);Check(writer.Open(device)==ErrorCode::SUCCESS && writer.WriteTransaction(1,101,std::span(&patch,1),1)==ErrorCode::SUCCESS && writer.Flush()==ErrorCode::ERR_WAL_WRITE_FAILED,"explicit Abandon starts from actual failed pending device");const auto disposed=writer.Abandon();Check(!writer.IsOpen() && disposed.closed && disposed.discarded_unconfirmed && disposed.last_error==ErrorCode::ERR_WAL_WRITE_FAILED && disposed.unconfirmed_bytes==4096 && disposed.confirmed_offset==0,"Abandon reports resource disposal without durable success");}
    Check(abandoned.closed && abandoned.discarded_unconfirmed && abandoned.last_error==ErrorCode::ERR_WAL_WRITE_FAILED && abandoned.unconfirmed_bytes==4096,"external Abandon receipt survives Writer destruction");
}
class ScopedDirectory {
    std::filesystem::path original_,directory_;
public:
    ScopedDirectory():original_(std::filesystem::current_path()) {
        const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
        for(unsigned index=0;index<100;++index){directory_=original_/("wal-contract-"+std::to_string(stamp)+"-"+std::to_string(index));if(std::filesystem::create_directory(directory_)){std::filesystem::current_path(directory_);return;}}
        throw std::runtime_error("无法创建独占WAL回归目录");
    }
    ~ScopedDirectory(){std::error_code error;std::filesystem::current_path(original_,error);std::filesystem::remove(directory_,error);}
};
}
int main(){
    std::setvbuf(stdout,nullptr,_IONBF,0);
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtSetReportHook(CaptureCrtReport);
    _CrtSetReportMode(_CRT_ASSERT,_CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT,_CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR,_CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR,_CRTDBG_FILE_STDERR);
#endif
    const ScopedDirectory directory;
    Baseline();FailedCandidates();RealFailedWriter();
    Check(checks==24 && failures==0,"all original24 checks remain and pass without weakened assertions");
    ReaderContract();SequenceAndLSN();WriterLifecycle();
    std::printf("WAL contract checks=%u failures=%u\n",checks,failures);return failures?1:0;
}
