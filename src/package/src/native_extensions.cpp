#include <worldloom/package/native_extensions.hpp>
#include "native_resources.hpp"
#include <worldloom/package/native_workload.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/sha256.hpp>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <functional>
#include <set>
#include <utility>
#if !defined(_WIN32)
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace worldloom::package::native {
namespace fs=std::filesystem;
using core::Value;
using Array=Value::Array;
using Object=Value::Object;
struct ManifestLease {
#if defined(_WIN32)
    HANDLE file=INVALID_HANDLE_VALUE;
    ~ManifestLease() {if (file!=INVALID_HANDLE_VALUE) CloseHandle(file);}
    bool Open(const fs::path& path) {
        file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL,nullptr);
        return file!=INVALID_HANDLE_VALUE;
    }
#else
    int fd=-1;
    ~ManifestLease() {if (fd>=0) close(fd);}
    bool Open(const fs::path& path) {
        fd=open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
        return fd>=0 && flock(fd,LOCK_SH|LOCK_NB)==0;
    }
#endif
};
struct Module {
    ManifestLease manifest;
    using Work=apps::sdk::WorkloadV1;
    std::atomic<Work::Listener> listener{};
    mutable std::mutex event_mutex;
    mutable std::uint64_t event_serial{};
    Work work{nullptr,[](void* ptr,Work::Listener sink) noexcept {
        static_cast<Module*>(ptr)->listener.store(sink,std::memory_order_release);
    },WorkScope::Interrupted,WorkScope::Priority};
    Release release;
    std::vector<Dependencies> imports;
    std::vector<Service> services;
    std::shared_ptr<ResourcePack> resources;
    Imports host_api{};
    std::shared_ptr<DynamicLibraryHandle> runtime,studio;
};
void NotifyWork(const WorkTarget& target,std::uint64_t serial,WorkActivity state) {
    const auto fn=target->listener.load(std::memory_order_acquire);
    if (!fn) return;
    std::lock_guard guard(target->event_mutex);
    if (target->event_serial>=serial) return;
    target->event_serial=serial;
    fn(state);
}
namespace {
std::atomic<std::shared_ptr<Catalog>> configured;
thread_local const Dependencies* active=nullptr;

bool Fail(std::string& error,std::string message) {
    error=std::move(message);
    return false;
}

std::string Text(const Value& row,std::string_view key) {
    const auto* value=core::Member(row,key);
    const auto* text=value?std::get_if<std::string>(&value->data):nullptr;
    return text?*text:std::string{};
}
std::string Utf8(const fs::path& path) {
    const auto text=path.generic_u8string();
    return {reinterpret_cast<const char*>(text.data()),text.size()};
}
bool Name(std::string_view name) {
    return name.size()<=96 && !name.empty() && name.front()>='a' && name.front()<='z' &&
        name.back()!='.' && name.find("..")==name.npos &&
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-")==name.npos;
}
bool ReleaseId(const Key& id) {
    SemVerVersionPOD version;
    if (!Name(id.first) || id.second.size()>32 || !WorldPackageLoader::ParseSemVer(id.second,version)) return false;
    const std::string_view text=id.second;
    for (std::size_t i=0;i+1<text.size();++i)
        if ((!i || text[i-1]=='.') && text[i]=='0' && text[i+1]!='.') return false;
    return true;
}
std::string Label(const Key& id) {return id.first+"@"+id.second;}
bool Under(const fs::path& root,const fs::path& path,fs::path& actual) {
    std::error_code ec;
    auto base=fs::canonical(root,ec);
    if (ec) return false;
    actual=fs::canonical(path,ec);
    if (ec) return false;
    const auto relative=actual.lexically_relative(base);
    return !relative.empty() && !relative.is_absolute() && *relative.begin()!=".." && relative!=".";
}
bool Read(const fs::path& file,std::size_t limit,std::string& bytes) {
    std::error_code ec;
    if (!fs::is_regular_file(file,ec)) return false;
    const auto size=fs::file_size(file,ec);
    if (ec || !size || size>limit) return false;
    std::ifstream in(file,std::ios::binary);
    if (!in) return false;
    bytes.resize(static_cast<std::size_t>(size));
    return bool(in.read(bytes.data(),static_cast<std::streamsize>(size))) && in.peek()==std::char_traits<char>::eof();
}
std::string Json(const Value& value) {
    std::string result;
    if (core::SerializeCanonicalJson(value,result)!=core::JsonError::NONE) result.clear();
    return result;
}
std::string FileName(const Release& release,std::string_view part) {
    const auto suffix=release.target.starts_with("windows-")?".dll":release.target.starts_with("darwin-")?".dylib":".so";
    return release.identity.first+"-"+release.identity.second+"-"+std::string(part)+suffix;
}
bool Services(const Value& section,std::set<ServiceKey>& output) {
    const auto* data=core::Member(section,"provides");
    const auto* groups=data?std::get_if<Object>(&data->data):nullptr;
    if (!groups || groups->empty()) return false;
    for (const auto& [kind,value]:*groups) {
        const auto* ids=std::get_if<Array>(&value.data);
        if (!Name(kind) || kind=="host" || !ids || ids->empty()) return false;
        for (const auto& item:*ids) {
            const auto* key=std::get_if<std::string>(&item.data);
            if (!key || key->empty() || key->size()>160 || key->find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")!=key->npos ||
                !output.emplace(kind,*key).second || output.size()>4096) return false;
        }
    }
    return true;
}
struct Snapshot final:Binding {std::vector<Dependencies> providers;};
bool Merge(Binding& target,const Dependencies& extra,std::string& error) {
    if (!extra) return true;
    for (const auto& module:extra->modules) {
        if (std::find(target.modules.begin(),target.modules.end(),module)!=target.modules.end()) continue;
        const auto& release=module->release;
        for (const auto& old:target.releases)
            if (old.identity.first==release.identity.first)
                return Fail(error,"扩展版本冲突 "+Label(old.identity)+" / "+Label(release.identity));
        target.modules.push_back(module);
        target.releases.push_back(release);
        for (const auto& [key,value]:extra->capabilities) {
            if (!release.Provides(key.first,key.second)) continue;
            if (!target.capabilities.emplace(key,value).second)
                return Fail(error,"同一作品重复绑定了扩展能力 "+key.first+"/"+key.second);
        }
    }
    return true;
}
} // namespace

std::string Platform() {return PackageExecutionPlatform();}
fs::path DefaultRoot() {
    fs::path program;
#if defined(_WIN32)
    std::wstring path(32768,L'\0');
    const auto length=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    if (length && length<path.size()) {path.resize(length);program=path;}
#elif defined(__APPLE__)
    std::uint32_t size{};
    (void)_NSGetExecutablePath(nullptr,&size);
    std::string path(size,'\0');
    if (size && _NSGetExecutablePath(path.data(),&size)==0) program=fs::path(path.c_str());
#elif defined(__linux__)
    std::error_code ec;
    program=fs::read_symlink("/proc/self/exe",ec);
#endif
    if (program.empty()) return {};
    return (program.parent_path()/"extensions").lexically_normal();
}

std::shared_ptr<Catalog> Local() {
    auto value=configured.load();
    if (!value) {
        auto created=std::make_shared<Catalog>(DefaultRoot());
        if (configured.compare_exchange_strong(value,created)) return created;
    }
    return value;
}
void Configure(std::shared_ptr<Catalog> catalog) {
    if (catalog) configured.store(std::move(catalog));
}
Scope::Scope(Dependencies value) noexcept : prior_(active),value_(std::move(value)) {active=&value_;}
Scope::~Scope() {active=prior_;}
const Dependencies* Scope::Current() noexcept {return active;}

bool Combine(const std::vector<Dependencies>& inputs,Dependencies& result,std::string& error) {
    result.reset();
    if (inputs.empty()) return true;
    auto all=std::make_shared<Snapshot>();
    all->providers=inputs;
    std::vector<Key> keys;
    for (const auto& input:inputs) if (input) {
        if (!Merge(*all,input,error)) return false;
        std::vector<Key> declared;
        if (!ReadRequirements(&input->declared,declared,error)) return false;
        for (const auto& id:declared)
            if (std::find(keys.begin(),keys.end(),id)==keys.end()) keys.push_back(id);
    }
    if (keys.size()>64) return Fail(error,"作品直接依赖的原生扩展超过 64 项");
    if (!keys.empty()) {
        all->declared=Requirements(keys);
        result=std::move(all);
    }
    return true;
}

Value RequirementSchema() {
    const auto name=Value(Object{{"type",Value("string")}});
    return Value(Object{{"type",Value("array")},{"maxItems",Value(core::Decimal{"64"})},
        {"items",Value(Object{{"type",Value("object")},{"additionalProperties",Value(false)},
            {"properties",Value(Object{{"id",name},{"version",name}})},
            {"required",Value(Array{Value("id"),Value("version")})}})}});
}

bool ReadRequirements(const Value* rows,std::vector<Key>& result,std::string& error) {
    result.clear();
    if (!rows) return true;
    const auto* list=std::get_if<Array>(&rows->data);
    if (!list || list->size()>64) return Fail(error,"原生扩展依赖需要 0 至 64 项声明");
    std::set<std::string> names;
    for (const auto& row:*list) {
        Key id{Text(row,"id"),Text(row,"version")};
        const auto* object=std::get_if<Object>(&row.data);
        if (!object || object->size()!=2 || !ReleaseId(id))
            return Fail(error,"原生扩展依赖需要有效的 id 和确定的三段版本号");
        if (!names.insert(id.first).second) return Fail(error,"原生扩展依赖重复 "+id.first);
        result.push_back(std::move(id));
    }
    return true;
}
Value Requirements(const std::vector<Key>& keys) {
    Array items;
    for (const auto& [id,version]:keys) items.emplace_back(Object{{"id",Value(id)},{"version",Value(version)}});
    return Value(std::move(items));
}

std::string Release::Route() const {return Label(identity);}
bool Release::Provides(std::string_view kind,std::string_view key) const {
    for (const auto* part:{"runtime","studio"}) {
        const auto* section=core::Member(manifest,part);
        const auto* groups=section?core::Member(*section,"provides"):nullptr;
        const auto* entries=groups?core::Member(*groups,kind):nullptr;
        const auto* ids=entries?std::get_if<Array>(&entries->data):nullptr;
        if (ids && std::any_of(ids->begin(),ids->end(),[&](const auto& item) {
            const auto* id=std::get_if<std::string>(&item.data);
            return id && *id==key;
        })) return true;
    }
    return false;
}
bool Release::ReadAsset(std::string_view group,std::string_view name,std::string& bytes) const {
    if ((group!="client" && group!="editor") || name.empty() || name.size()>512 || name.front()=='/' ||
        name.find("..")!=name.npos || name.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-./")!=name.npos) return false;
    const auto* list=core::Member(manifest,group);
    if (!list) return false;
    const auto digest=Text(*list,name);
    if (digest.empty()) return false;
    fs::path folder,file;
    if (!Under(directory,directory/std::string(group),folder) ||
        !Under(folder,folder/std::string(name),file) || !Read(file,256u*1024u*1024u,bytes)) return false;
    return core::Sha256::HashPrefixedHex(bytes)==digest;
}
bool Release::StreamFile(std::string_view part,const StreamSink& sink,std::string& error) const {
    const bool resource=part=="resources";
    if (!resource && part!="runtime" && part!="studio") return Fail(error,"未知的原生扩展组件");
    const auto* section=core::Member(manifest,part);
    const auto expected=resource?std::string("resources.wlr"):FileName(*this,part);
    fs::path file;
    if (!section || Text(*section,"file")!=expected || !Under(directory,directory/expected,file) ||
        file.parent_path()!=directory) return Fail(error,"扩展路径无效 "+Label(identity)+" / "+expected);
    std::error_code ec;
    const auto length=fs::file_size(file,ec);
    if (ec || !length || (!resource && length>(512u<<20)) || !fs::is_regular_file(file,ec))
        return Fail(error,"无法读取扩展 "+Label(identity)+" / "+expected);
    std::ifstream in(file,std::ios::binary);
    if (!in) return Fail(error,"无法打开扩展 "+Label(identity)+" / "+expected);
    core::Sha256 digest;
    std::vector<char> buffer(256u<<10);
    for (std::uintmax_t offset=0;offset<length;) {
        const auto count=static_cast<std::size_t>(std::min<std::uintmax_t>(length-offset,buffer.size()));
        if (!in.read(buffer.data(),static_cast<std::streamsize>(count))) return Fail(error,"读取扩展数据时文件发生变化");
        const std::string_view block(buffer.data(),count);
        digest.Update(block);
        if (sink) sink(length,block);
        offset+=count;
    }
    if (in.peek()!=std::char_traits<char>::eof() ||
        core::Sha256::ToPrefixedHex(digest.Finalize())!=Text(*section,"sha256"))
        return Fail(error,"扩展组件与安装清单不符 "+Label(identity)+" / "+expected);
    return true;
}
Value Release::RuntimeManifest() const {
    auto copy=manifest;
    std::erase_if(std::get<Object>(copy.data),[](const auto& item){
        return item.first=="studio" || item.first=="editor" || item.first=="api";
    });
    return copy;
}
const Release* Binding::Owner(std::string_view kind,std::string_view key) const {
    for (const auto& release:releases) if (release.Provides(kind,key)) return &release;
    return nullptr;
}
Value Binding::Lock() const {
    Array entries;
    for (const auto& release:releases) {
        auto contract=release.RuntimeManifest();
        auto& fields=std::get<Object>(contract.data);
        std::erase_if(fields,[](const auto& item){return item.first=="platform";});
        for (auto& [name,value]:fields) if (name=="runtime") {
            std::erase_if(std::get<Object>(value.data),[](const auto& item){
                return item.first=="file" || item.first=="sha256";
            });
        }
        entries.emplace_back(Object{{"id",Value(release.identity.first)},{"version",Value(release.identity.second)},
            {"contract",Value(core::Sha256::HashPrefixedHex(Json(contract)))}});
    }
    return Value(std::move(entries));
}
void Binding::Write(Object& data) const {
    if (releases.empty()) return;
    data.emplace_back("native_extensions",declared);
    data.emplace_back("native_lock",Lock());
}

Catalog::Catalog(fs::path root,bool studio,std::vector<Service> host):
    root_(root.empty()?DefaultRoot():fs::absolute(root).lexically_normal()),studio_(studio),services_(std::move(host)) {}

bool Catalog::Describe(const Key& identity,std::string_view target,Release& result,std::string& error) const {
    if (!ReleaseId(identity) || !Name(target) || root_.empty()) return Fail(error,"扩展标识或安装目录无效");
    const auto installed=root_/identity.first/identity.second/std::string(target);
    fs::path dir,file;
    std::string raw;
    const auto label=Label(identity)+" ("+std::string(target)+")";
    if (!Under(root_,installed,dir) || !Under(dir,dir/"extension.json",file) ||
        file.parent_path()!=dir || !Read(file,8u*1024u*1024u,raw))
        return Fail(error,"尚未安装所需的扩展 "+label);
    Release release{identity,std::string(target),dir,{},{}};
    auto& data=release.manifest;
    if (core::ParseJson(raw,data)!=core::JsonError::NONE || Text(data,"schema")!="worldloom.extension/1" ||
        Text(data,"id")!=identity.first || Text(data,"version")!=identity.second || Text(data,"platform")!=target)
        return Fail(error,"扩展清单、安装位置或目标平台不一致 "+label);
    if (!ReadRequirements(core::Member(data,"requires"),release.dependencies,error)) {
        error=label+" · "+error;
        return false;
    }
    std::set<ServiceKey> declared;
    if (const auto* pack=core::Member(data,"resources")) {
        core::Sha256Digest digest;
        if (Text(*pack,"file")!="resources.wlr" || Text(*pack,"index_bytes").empty() ||
            !core::Sha256::ParsePrefixedHex(Text(*pack,"index_sha256"),digest) ||
            !core::Sha256::ParsePrefixedHex(Text(*pack,"sha256"),digest))
            return Fail(error,"扩展资源声明无效 "+label);
    }
    for (const auto* part:{"runtime","studio"}) {
        const auto* section=core::Member(data,part);
        if (!section && std::string_view(part)=="studio") continue;
        if (!section || !Services(*section,declared) || Text(*section,"file")!=FileName(release,part) ||
            Text(*section,"sha256").size()!=71)
            return Fail(error,"扩展组件声明无效 "+label+" / "+part);
    }
    result=std::move(release);
    return true;
}

std::vector<Release> Catalog::Installed() const {
    std::vector<Release> result;
    if (root_.empty()) return result;
    const auto subdirs=[](const fs::path& root) {
        std::vector<std::string> list;
        std::error_code ec;
        for (fs::directory_iterator it(root,ec),end;!ec && it!=end;it.increment(ec)) {
            std::error_code issue;
            if (it->is_directory(issue)) list.push_back(Utf8(it->path().filename()));
        }
        std::sort(list.begin(),list.end());
        return list;
    };
    for (const auto& id:subdirs(root_)) {
        fs::path dir;
        if (!Name(id) || !Under(root_,root_/id,dir)) continue;
        for (const auto& version:subdirs(dir)) {
            Release release;
            std::string error;
            if (Describe({id,version},Platform(),release,error)) result.push_back(std::move(release));
        }
    }
    return result;
}
Value Catalog::Inventory() const {
    Array entries;
    for (const auto& release:Installed()) {
        const auto& row=release.manifest;
        Object fields{{"id",Value(release.identity.first)},{"version",Value(release.identity.second)},
            {"platform",Value(release.target)},{"title",Value(Text(row,"title"))},
            {"requires",Requirements(release.dependencies)}};
        for (const auto* name:{"runtime","studio"}) if (const auto* part=core::Member(row,name))
            if (const auto* list=core::Member(*part,"provides")) fields.emplace_back(name,*list);
        entries.emplace_back(std::move(fields));
    }
    return Value(std::move(entries));
}
std::vector<Release> Catalog::AssetOwners() const {
    std::lock_guard guard(mutex_);
    std::vector<Release> releases;
    for (const auto& item:asset_owners_) releases.push_back(item.second);
    return releases;
}

bool Catalog::Activate(const Release& release,const std::vector<Dependencies>& prerequisites,
                       Dependencies& loaded,std::string& error) {
    auto binding=std::make_shared<Binding>();
    for (const auto& required:prerequisites) if (!Merge(*binding,required,error)) return false;
    auto module=std::make_shared<Module>();
    if (!module->manifest.Open(release.directory/"extension.json"))
        return Fail(error,"无法取得扩展版本 "+release.Route());
    module->release=release;
    module->imports=prerequisites;
    auto& imports=module->services;
    imports=services_;
    module->work.context=module.get();
    imports.push_back(Provide("host","workload.v1",module->work));
    if (!AttachResources(release,module->resources,imports,error)) return false;
    for (const auto& [_,service]:binding->capabilities) imports.push_back(service);
    const auto& [id,version]=release.identity;
    const auto load=[&](const char* part,std::shared_ptr<DynamicLibraryHandle>& handle)->bool {
        const auto* metadata=core::Member(release.manifest,part);
        if (!metadata) return true;
        std::set<ServiceKey> expected;
        if (!Services(*metadata,expected)) return Fail(error,"无效的能力目录");
        if (!release.StreamFile(part,{},error)) return false;
        auto lib=std::make_shared<DynamicLibraryHandle>();
        const auto binary=release.directory/FileName(release,part);
        std::string detail;
        if (!lib->Open(Utf8(binary),&detail)) return Fail(error,"无法打开动态库 "+std::string(part)+" · "+detail);
        const auto entry=lib->GetSymbol<Entry>(EntryName);
        if (!entry) return Fail(error,"没有找到入口 "+std::string(EntryName));
        auto& host=module->host_api;
        host={ApiVersion,sizeof(Imports),SdkAbi,imports.data(),imports.size()};
        const auto* plugin=entry(&host);
        if (!plugin || plugin->version!=ApiVersion || plugin->bytes!=sizeof(Exports) ||
            !plugin->abi || std::string_view(plugin->abi)!=SdkAbi)
            return Fail(error,"扩展与当前 SDK 的 ABI 不匹配，或所需服务不可用");
        if (!plugin->id || !plugin->release || id!=plugin->id || version!=plugin->release ||
            !plugin->services || plugin->count!=expected.size())
            return Fail(error,"扩展返回的标识、版本或能力数量与安装清单不符");
        for (std::size_t i=0;i<plugin->count;++i) {
            const auto& service=plugin->services[i];
            if (!service.table || !service.kind || !service.key || !service.bytes ||
                !expected.erase({service.kind,service.key}))
                return Fail(error,"扩展返回了无效或未声明的能力");
            if (!binding->capabilities.emplace(ServiceKey{service.kind,service.key},service).second)
                return Fail(error,"扩展能力与依赖冲突 "+std::string(service.kind)+"/"+service.key);
        }
        handle=std::move(lib);
        return true;
    };
    if (!load("runtime",module->runtime) || (studio_ && !load("studio",module->studio))) {
        error=Label(release.identity)+" · "+error;
        return false;
    }
    binding->declared=Requirements({release.identity});
    binding->modules.push_back(std::move(module));
    binding->releases.push_back(release);
    loaded=std::move(binding);
    return true;
}

bool Catalog::Resolve(const Value& definition,Dependencies& result,std::string& error,bool activate) {
    result.reset();
    const auto* items=core::Member(definition,"native_extensions");
    const auto* lock=core::Member(definition,"native_lock");
    std::vector<Key> names;
    if (!ReadRequirements(items,names,error)) return false;
    if (names.empty()) return !lock || Fail(error,"作品缺少原生扩展声明");
    std::lock_guard guard(mutex_);
    std::map<std::string,std::string> selected;
    std::erase_if(cache_,[](const auto& entry){return entry.second.expired();});
    std::map<Key,Dependencies> pinned;
    std::map<Key,Release> releases;
    std::set<Key> visiting;
    std::vector<Key> order;
    std::set<ServiceKey> capabilities;
    const auto resolve=[&](auto&& self,const Key& id)->bool {
        const auto [version,inserted]=selected.emplace(id);
        if (!inserted && version->second!=id.second)
            return Fail(error,"原生扩展版本冲突 "+Label(id)+" / "+version->second);
        if (releases.contains(id)) return true;
        if (selected.size()>128 || visiting.size()>=32) return Fail(error,"扩展依赖图过大");
        if (!visiting.insert(id).second) return Fail(error,"扩展循环依赖 "+Label(id));
        Release release;
        const auto cached=cache_.find(id);
        if (cached!=cache_.end()) if (auto live=cached->second.lock()) {
            release=live->releases.back();
            pinned.emplace(id,std::move(live));
        }
        if (!pinned.contains(id) && !Describe(id,Platform(),release,error)) return false;
        for (const auto& dependency:release.dependencies) if (!self(self,dependency)) {
            error=Label(id)+" → "+error;
            return false;
        }
        for (const auto* name:{"runtime","studio"}) {
            if (!studio_ && std::string_view(name)=="studio") continue;
            if (const auto* part=core::Member(release.manifest,name);part && !Services(*part,capabilities))
                return Fail(error,"作品依赖了重名或无效的能力 "+Label(id));
        }
        visiting.erase(id);
        releases.emplace(id,std::move(release));
        order.push_back(id);
        return true;
    };
    for (const auto& id:names) if (!resolve(resolve,id)) return false;
    if (lock) {
        Binding contract;
        for (const auto& id:order) contract.releases.push_back(releases.at(id));
        if (Json(contract.Lock())!=Json(*lock)) return Fail(error,"作品锁定的扩展接口与安装清单不一致");
    }
    auto snapshot=std::make_shared<Snapshot>();
    for (const auto& id:order) {
        if (!activate) {
            snapshot->releases.push_back(releases.at(id));
            continue;
        }
        if (pinned.contains(id)) continue;
        const auto& release=releases.at(id);
        std::vector<Dependencies> direct;
        for (const auto& dep:release.dependencies) direct.push_back(pinned.at(dep));
        Dependencies ready;
        if (!Activate(release,direct,ready,error)) return false;
        cache_[id]=ready;
        pinned.emplace(id,std::move(ready));
    }
    if (activate) {
        for (const auto& id:names) {
            snapshot->providers.push_back(pinned.at(id));
            if (!Merge(*snapshot,pinned.at(id),error)) return false;
        }
        for (const auto& release:snapshot->releases) {
            if (core::Member(release.manifest,"client") || core::Member(release.manifest,"editor"))
                asset_owners_.insert_or_assign(release.identity,release);
        }
    }
    snapshot->declared=*items;
    result=std::move(snapshot);
    return true;
}
} // namespace worldloom::package::native
