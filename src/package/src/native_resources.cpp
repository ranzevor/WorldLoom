#include "native_resources.hpp"

#include <worldloom/core/sha256.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstring>
#include <limits>
#include <map>
#include <tuple>
#include <stdexcept>
#include <utility>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace worldloom::package::native {
namespace {
namespace fs=std::filesystem;
using Byte=std::uint8_t;
using U64=std::uint64_t;
using Bytes=std::span<const Byte>;
using namespace worldloom::apps::sdk;

class ReadMapping {
    const Byte* data_{};
    std::size_t size_{};
#if defined(_WIN32)
    HANDLE file_=INVALID_HANDLE_VALUE,section_{};
#else
    int file_=-1;
#endif
public:
    ReadMapping()=default;
    ReadMapping(const ReadMapping&)=delete;
    ReadMapping& operator=(const ReadMapping&)=delete;
    ~ReadMapping() {
#if defined(_WIN32)
        if (data_) UnmapViewOfFile(data_);
        if (section_) CloseHandle(section_);
        if (file_!=INVALID_HANDLE_VALUE) CloseHandle(file_);
#else
        if (data_) munmap(const_cast<Byte*>(data_),size_);
        if (file_>=0) close(file_);
#endif
    }
    bool Open(const fs::path& input) {
#if defined(_WIN32)
        file_=CreateFileW(input.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
            FILE_FLAG_RANDOM_ACCESS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if (file_==INVALID_HANDLE_VALUE) return false;
        BY_HANDLE_FILE_INFORMATION meta{};
        LARGE_INTEGER length{};
        if (!GetFileInformationByHandle(file_,&meta) ||
            (meta.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)) ||
            !GetFileSizeEx(file_,&length) || length.QuadPart<=0 ||
            U64(length.QuadPart)>(std::numeric_limits<std::size_t>::max)()) return false;
        size_=static_cast<std::size_t>(length.QuadPart);
        section_=CreateFileMappingW(file_,nullptr,PAGE_READONLY,0,0,nullptr);
        if (!section_) return false;
        data_=static_cast<const Byte*>(MapViewOfFile(section_,FILE_MAP_READ,0,0,0));
#else
        file_=open(input.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
        struct stat meta{};
        if (file_<0 || fstat(file_,&meta) || !S_ISREG(meta.st_mode) || meta.st_size<=0 ||
            U64(meta.st_size)>(std::numeric_limits<std::size_t>::max)()) return false;
        size_=static_cast<std::size_t>(meta.st_size);
        auto* view=mmap(nullptr,size_,PROT_READ,MAP_PRIVATE,file_,0);
        if (view==MAP_FAILED) return false;
        data_=static_cast<const Byte*>(view);
#endif
        return data_!=nullptr;
    }
    Bytes Contents() const {return {data_,size_};}
};
struct Cursor {
    Bytes bytes;
    Bytes Take(std::size_t n) {
        if (bytes.size()<n) throw std::runtime_error("扩展资源目录不完整");
        auto here=bytes.first(n);
        bytes=bytes.subspan(n);
        return here;
    }
    U64 Number(std::size_t n) {
        const auto value=Take(n);
        U64 result=0;
        while (n) result=result*256+value[--n];
        return result;
    }
    std::string Text(std::size_t n) {
        const auto s=Take(n);
        return {reinterpret_cast<const char*>(s.data()),s.size()};
    }
};
std::string_view Property(const core::Value& meta,std::string_view key) {
    const auto* item=core::Member(meta,key);
    const auto* value=item?std::get_if<std::string>(&item->data):nullptr;
    return value?std::string_view(*value):std::string_view{};
}
DeviceMemoryV1::Reading DeviceMemory() noexcept {
#if defined(_WIN32)
    MEMORYSTATUSEX mem{};
    mem.dwLength=sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) return {mem.ullTotalPhys,mem.ullAvailPhys};
#elif defined(_SC_PHYS_PAGES) && defined(_SC_AVPHYS_PAGES)
    const auto size=sysconf(_SC_PAGESIZE),all=sysconf(_SC_PHYS_PAGES),free=sysconf(_SC_AVPHYS_PAGES);
    if (size>0 && all>0 && free>=0) return {U64(all)*U64(size),U64(free)*U64(size)};
#endif
    return {};
}
constexpr DeviceMemoryV1 memory{DeviceMemory};
} // namespace

struct ResourcePack {
    struct Entry {ResourcePack* owner;U64 offset,length;};
    ReadMapping mapping;
    ResourceStoreV1 service{};
    std::map<std::string,Entry,std::less<>> entries;
    std::array<std::mutex,32> stripes;
    std::unique_ptr<std::atomic<unsigned char>[]> state;
    Bytes payload,sums;
    std::size_t width{};

    bool Page(std::size_t i) {
        auto& status=state[i];
        if (const auto value=status.load(std::memory_order_acquire)) return value==1;
        std::lock_guard guard(stripes[i%stripes.size()]);
        if (const auto value=status.load(std::memory_order_relaxed)) return value==1;
        const auto offset=i*width;
        const auto digest=core::Sha256::Hash(payload.subspan(offset,std::min(width,payload.size()-offset)));
        const bool ok=std::memcmp(digest.bytes.data(),sums.data()+i*32,32)==0;
        status.store(ok?1:2,std::memory_order_release);
        return ok;
    }
    static const Byte* Range(const void* handle,U64 offset,std::size_t count) noexcept {
        if (!handle || !count) return nullptr;
        const auto& entry=*static_cast<const Entry*>(handle);
        if (offset>entry.length || count>entry.length-offset) return nullptr;
        auto& pack=*entry.owner;
        const auto start=static_cast<std::size_t>(entry.offset+offset);
        try {
            const auto last=(start+count-1)/pack.width;
            for (auto k=start/pack.width;k<=last;k++) if (!pack.Page(k)) return nullptr;
        } catch (...) {return nullptr;}
        return pack.payload.data()+start;
    }
    static bool Find(const void* directory,const char* name,std::size_t length,ResourceViewV1* out) noexcept {
        if (!directory || !name || !length || !out) return false;
        const auto& pack=*static_cast<const ResourcePack*>(directory);
        const auto found=pack.entries.find(std::string_view(name,length));
        if (found==pack.entries.end()) return false;
        *out={&found->second,found->second.length,Range};
        return true;
    }
    void Open(const fs::path& path,const core::Value& meta) {
        std::size_t bytes{};
        const auto n=Property(meta,"index_bytes");
        if (n.empty() || n.size()>10) throw std::runtime_error("扩展资源目录长度无效");
        const auto parsed=std::from_chars(n.data(),n.data()+n.size(),bytes);
        if (parsed.ec!=std::errc{} || parsed.ptr!=n.data()+n.size() || bytes<28 || bytes>(16u<<20) ||
            Property(meta,"file")!="resources.wlr" || !mapping.Open(path))
            throw std::runtime_error("无法映射扩展资源包");
        const auto file=mapping.Contents();
        if (file.size()<bytes) throw std::runtime_error("扩展资源包不完整");
        const auto index=file.last(bytes);
        if (core::Sha256::HashPrefixedHex(index)!=Property(meta,"index_sha256"))
            throw std::runtime_error("扩展资源目录与发行清单不一致");
        payload=file.first(file.size()-bytes);
        Cursor input{index};
        if (input.Text(8)!="WLRES1\r\n" || input.Number(8)!=payload.size())
            throw std::runtime_error("无法识别扩展资源目录");
        width=static_cast<std::size_t>(input.Number(4));
        const auto pages=static_cast<std::size_t>(input.Number(4));
        const auto count=input.Number(4);
        if (width!=(256u<<10) || pages!=payload.size()/width+(payload.size()%width!=0) ||
            pages>input.bytes.size()/32 || !count || count>index.size()/18)
            throw std::runtime_error("资源分页索引超出范围");
        sums=input.Take(pages*32);
        state=std::make_unique<std::atomic<unsigned char>[]>(pages);
        U64 position=0;
        for (U64 i=0;i<count;i++) {
            const auto begin=input.Number(8),length=input.Number(8);
            const auto name=input.Text(static_cast<std::size_t>(input.Number(2)));
            if (begin!=position || length>payload.size()-position || name.empty() || name.size()>512 ||
                name.front()=='/' || name.find("..")!=name.npos || name.find('\\')!=name.npos ||
                !entries.emplace(name,Entry{this,begin,length}).second)
                throw std::runtime_error("资源条目地址无效");
            position+=length;
        }
        if (position!=payload.size() || !input.bytes.empty()) throw std::runtime_error("扩展资源目录长度不一致");
        service={this,Find};
    }
};
bool AttachResources(const Release& release,std::shared_ptr<ResourcePack>& pack,
                     std::vector<Service>& imports,std::string& error) {
    imports.push_back(Provide("host","device-memory.v1",memory));
    const auto* metadata=core::Member(release.manifest,"resources");
    if (!metadata) return true;
    try {
        // Equal directories describe the same ordered payload and page digests.
        // Every release opens its own descriptor before interning the view.
        using Identity=std::tuple<std::string,std::string,std::size_t>;
        static std::mutex registry_mutex;
        static std::map<Identity,std::weak_ptr<ResourcePack>> registry;
        auto candidate=std::make_shared<ResourcePack>();
        candidate->Open(release.directory/"resources.wlr",*metadata);
        const Identity identity{std::string(Property(*metadata,"sha256")),
            std::string(Property(*metadata,"index_sha256")),candidate->payload.size()};
        {
            std::lock_guard guard(registry_mutex);
            std::erase_if(registry,[](const auto& item){return item.second.expired();});
            auto& slot=registry[identity];
            pack=slot.lock();
            if (!pack) {
                pack=std::move(candidate);
                slot=pack;
            }
        }
        imports.push_back(Provide("host","resources.v1",pack->service));
        return true;
    } catch (const std::exception& e) {
        error=release.Route()+" · "+e.what();
        return false;
    }
}
} // namespace worldloom::package::native
