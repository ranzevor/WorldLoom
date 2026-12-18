#include "../worldloom-runtime/indexed_pages.hpp"
#include "../worldloom-runtime/presentation_assets.hpp"
#include <worldloom/package/installed_calculation.hpp>
#include "game_archive.hpp"

#include <worldloom/core/json.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/protocol/crc32.hpp>

#include <algorithm>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <string_view>
#include <utility>

namespace worldloom::apps::game_archive {
struct Archive::Layout {
    static constexpr std::size_t block=256u*1024u;
    struct Segment {
        std::size_t begin,length;
        std::string data;
        std::filesystem::path path;
        std::vector<core::Sha256Digest> hashes;
    };
    std::vector<Segment> parts;
    std::size_t size{},resident{};
    std::string content;

    void Append(std::string bytes) {
        if (bytes.empty()) return;
        const auto n=bytes.size();
        if (!parts.empty() && parts.back().path.empty() && parts.back().length+n<=block) {
            auto& end=parts.back();
            end.data+=bytes;end.length+=n;
        } else parts.push_back({size,n,std::move(bytes),{},{}});
        size+=n;
    }
    void File(std::filesystem::path file,std::size_t n,std::vector<core::Sha256Digest> hashes) {
        if (!n) return;
        parts.push_back({size,n,{},std::move(file),std::move(hashes)});
        size+=n;
    }
    bool Copy(std::size_t offset,std::size_t length,std::string& bytes) const {
        if (offset>=size) return false;
        const auto end=offset+std::min(length,size-offset);
        bytes.clear();bytes.reserve(end-offset);
        auto it=std::upper_bound(parts.begin(),parts.end(),offset,
            [](std::size_t at,const Segment& part){return at<part.begin;});
        if (it==parts.begin()) return false;
        std::string scratch;
        for (--it;it!=parts.end() && offset<end;++it) {
            const auto& part=*it;
            const auto first=offset-part.begin,stop=std::min(part.length,end-part.begin);
            if (part.path.empty()) bytes.append(part.data,first,stop-first);
            else {
                std::ifstream file(part.path,std::ios::binary);
                if (!file) return false;
                const auto pos=first/block;
                file.seekg(static_cast<std::streamoff>(pos*block));
                for (auto page=pos;page*block<stop;++page) {
                    const auto start=page*block;
                    scratch.resize(std::min(block,part.length-start));
                    if (!file.read(scratch.data(),static_cast<std::streamsize>(scratch.size())) ||
                        page>=part.hashes.size() || core::Sha256::Hash(std::string_view(scratch)).bytes!=part.hashes[page].bytes)
                        return false;
                    const auto a=std::max(first,start);
                    bytes.append(scratch,a-start,std::min(stop,start+scratch.size())-a);
                }
            }
            offset=part.begin+stop;
        }
        return offset==end;
    }
};
std::size_t Archive::size() const {return blocks_?blocks_->size:0;}
std::size_t Archive::Resident() const {return blocks_?blocks_->resident:0;}
std::string Archive::ContentId() const {return blocks_?blocks_->content:std::string{};}
bool Archive::Read(std::size_t offset,std::size_t length,std::string& bytes) const {
    return blocks_ && blocks_->Copy(offset,length,bytes);
}

namespace {

namespace fs = std::filesystem;
using core::Value;
using U16 = std::uint16_t;
using U32 = std::uint32_t;

struct Failure { std::string message; };

std::string Lower(std::string_view text) {
    std::string result(text);
    for (char& ch : result) if (ch>='A' && ch<='Z') ch=static_cast<char>(ch-'A'+'a');
    return result;
}

std::string Utf8(const fs::path& path) {
    const auto bytes=path.generic_u8string();
    return {reinterpret_cast<const char*>(bytes.data()),bytes.size()};
}

fs::path Path(std::string_view text) {
    return fs::path(std::u8string(text.begin(),text.end()));
}

// A Linux-built archive may be opened on Windows and vice versa.
void CheckName(std::string_view name) {
    if (name.empty() || !core::ValidUtf8(name) || name.find_first_of("\\:*?\"<>|")!=name.npos ||
        std::any_of(name.begin(),name.end(),[](unsigned char c){return c<32 || c==127;}))
        throw Failure{"游戏资源路径无效"};
    for (;;) {
        const auto end=name.find('/');
        const auto part=name.substr(0,end);
        if (part.empty() || part.front()=='.' || part.back()=='.' || part.back()==' ')
            throw Failure{"游戏资源必须使用包内相对路径"};
        const auto base=Lower(part.substr(0,part.find('.')));
        if (base=="con" || base=="prn" || base=="aux" || base=="nul" ||
            (base.size()==4 && (base.starts_with("com") || base.starts_with("lpt")) &&
             base.back()>='1' && base.back()<='9'))
            throw Failure{"游戏资源使用了系统保留文件名"};
        if (end==name.npos) break;
        name.remove_prefix(end+1);
    }
}

fs::path Resource(const fs::path& root, std::string_view relative) {
    CheckName(relative);
    if (root.empty() || !fs::is_directory(root)) throw Failure{"找不到游戏资源目录"};
    const auto base=fs::canonical(root);
    auto file=base;
    for (const auto& part : Path(relative)) {
        file/=part;
        if (fs::is_symlink(fs::symlink_status(file))) throw Failure{"游戏资源不能引用链接文件"};
    }
    if (!fs::is_regular_file(file)) throw Failure{"缺少游戏资源 "+std::string(relative)};
    const auto inside=fs::canonical(file).lexically_relative(base);
    if (inside.empty() || inside.is_absolute() || *inside.begin()=="..")
        throw Failure{"游戏资源超出指定目录"};
    return file;
}

constexpr auto kZipLimit=(std::numeric_limits<U32>::max)();

std::string Read(const fs::path& file) {
    if (!fs::is_regular_file(fs::symlink_status(file))) throw Failure{"找不到游戏运行文件"};
    const auto size=fs::file_size(file);
    if (size>=kZipLimit) throw Failure{"单个游戏文件超出 ZIP32 容量"};
    std::ifstream stream(file,std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size),'\0');
    if (!stream.read(bytes.data(),static_cast<std::streamsize>(size)) || stream.peek()!=std::char_traits<char>::eof())
        throw Failure{"读取游戏文件失败，或文件在导出时发生变化"};
    return bytes;
}

void Write16(std::string& out, U16 value) {
    out.push_back(static_cast<char>(value & 0xffu));
    out.push_back(static_cast<char>(value >> 8u));
}

void Write32(std::string& out, U32 value) {
    Write16(out,static_cast<U16>(value));
    Write16(out,static_cast<U16>(value >> 16u));
}

// ZIP STORE with a seekable directory. Only generated content and the small
// headers are kept in memory. File segments retain their original block identities.
class Zip {
    using Layout=Archive::Layout;
    std::shared_ptr<Layout> plan_=std::make_shared<Layout>();
    std::set<std::string> names_;
    std::string directory_;
    const std::atomic_bool* cancel_;
    struct Record {U32 start,size,crc=0xffffffffu;};
    void Poll() const {if (cancel_ && cancel_->load()) throw Failure{"已取消导出"};}
    Record Begin(std::string_view name,std::uintmax_t size) {
        Poll();CheckName(name);
        if (!names_.emplace(Lower(name)).second) throw Failure{"游戏包内存在同名文件"};
        constexpr auto max16=(std::numeric_limits<U16>::max)();
        if (names_.size()>=max16 || name.size()>max16 || size>=kZipLimit ||
            30ULL+46ULL+22ULL+2ULL*name.size()+plan_->size+directory_.size()+size>=kZipLimit)
            throw Failure{"游戏包超出 ZIP32 容量"};
        return {static_cast<U32>(plan_->size),static_cast<U32>(size)};
    }
    static void Append(Record& record,std::string_view bytes) {
        record.crc=protocol::Spec26CRC32::ComputeStream(
            std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()),bytes.size()),record.crc);
    }
    void Header(const Record& record,std::string_view name,bool executable) {
        std::string header;
        Write32(header,0x04034b50);
        Write16(header,20);Write16(header,0x0800);Write16(header,0);
        Write16(header,0);Write16(header,0x0021);
        Write32(header,record.crc^0xffffffffu);
        Write32(header,record.size);Write32(header,record.size);
        Write16(header,static_cast<U16>(name.size()));Write16(header,0);
        header.append(name);
        Write32(directory_,0x02014b50);Write16(directory_,0x0314);
        directory_.append(header,4,26);
        Write16(directory_,0);Write16(directory_,0);Write16(directory_,0);
        Write32(directory_,(executable?0100755u:0100644u)<<16u);Write32(directory_,record.start);
        directory_.append(name);
        plan_->Append(std::move(header));
    }
    template<class Reader>
    void Stored(std::string_view name,const fs::path& path,bool executable,Reader reader) {
        auto record=Begin(name,fs::file_size(path));
        std::size_t accepted=0;
        std::vector<core::Sha256Digest> hashes;
        std::string tail;
        reader([&](std::string_view part) {
            Poll();Append(record,part);
            accepted+=part.size();
            if (accepted>record.size) throw Failure{"导出文件长度已变化"};
            while (!part.empty()) {
                Poll();
                const auto n=std::min(Layout::block-tail.size(),part.size());
                if (n==Layout::block) hashes.push_back(core::Sha256::Hash(part.substr(0,n)));
                else {
                    tail.append(part.data(),n);
                    if (tail.size()==Layout::block) {
                        hashes.push_back(core::Sha256::Hash(std::string_view(tail)));
                        tail.clear();
                    }
                }
                part.remove_prefix(n);
            }
        });
        if (!tail.empty()) hashes.push_back(core::Sha256::Hash(std::string_view(tail)));
        if (accepted!=record.size) throw Failure{"游戏包文件内容已变化"};
        Header(record,name,executable);
        plan_->File(path,accepted,std::move(hashes));
    }
public:
    explicit Zip(const std::atomic_bool* stop):cancel_(stop) {}
    void Add(std::string_view name,std::string_view bytes,bool executable=false) {
        auto record=Begin(name,bytes.size());
        Append(record,bytes);
        Header(record,name,executable);
        plan_->Append(std::string(bytes));
    }
    void Pinned(std::string_view name,const fs::path& path,std::string_view bytes,bool executable=false) {
        if (path.empty()) {Add(name,bytes,executable);return;}
        Stored(name,path,executable,[&](auto sink){sink(bytes);});
    }
    void Runtime(std::string_view name,const fs::path& path) {
        if (!fs::is_regular_file(fs::symlink_status(path)) || !fs::file_size(path))
            throw Failure{"缺少游戏运行程序"};
        Stored(name,path,true,[&](auto sink) {
            std::ifstream in(path,std::ios::binary);
            std::vector<char> buffer(Layout::block);
            while (in) {
                in.read(buffer.data(),static_cast<std::streamsize>(buffer.size()));
                if (in.gcount()) sink(std::string_view(buffer.data(),static_cast<std::size_t>(in.gcount())));
            }
            if (!in.eof()) throw Failure{"读取游戏运行文件失败"};
        });
    }
    void NativeFile(const std::string& name,const package::native::Release& release,const std::string& section) {
        const auto path=release.directory/Path(name).filename();
        Stored(name,path,section=="runtime",[&](auto sink) {
            std::string issue;
            if (!release.StreamFile(section,[&](std::uintmax_t,std::string_view block){sink(block);},issue))
                throw Failure{issue};
        });
    }
    Archive Finish() {
        const auto size=static_cast<U32>(directory_.size()),offset=static_cast<U32>(plan_->size);
        const auto count=static_cast<U16>(names_.size());
        Write32(directory_,0x06054b50);
        Write16(directory_,0);Write16(directory_,0);
        Write16(directory_,count);Write16(directory_,count);
        Write32(directory_,size);Write32(directory_,offset);Write16(directory_,0);
        plan_->Append(std::move(directory_));
        plan_->resident=sizeof(Layout)+plan_->parts.capacity()*sizeof(Layout::Segment);
        for (const auto& item:plan_->parts)
            plan_->resident+=item.data.capacity()+item.hashes.capacity()*sizeof(core::Sha256Digest)+
                item.path.native().size()*sizeof(fs::path::value_type);
        core::Sha256 digest;
        std::string bytes;
        for (std::size_t at=0;at<plan_->size;at+=bytes.size()) {
            Poll();
            if (!plan_->Copy(at,Layout::block,bytes) || bytes.empty()) throw Failure{"导出来源已改变"};
            digest.Update(bytes);
        }
        plan_->content=core::Sha256::ToPrefixedHex(digest.Finalize());
        return Archive{std::move(plan_)};
    }
};

std::string Text(const Value& object, std::string_view name) {
    const auto* field=core::Member(object,name);
    const auto* text=field ? std::get_if<std::string>(&field->data) : nullptr;
    return text ? *text : std::string{};
}

Value JsonObject(const std::string& bytes, const char* filename) {
    Value result;
    constexpr core::JsonLimits limits{64,1'000'000,16*1024*1024,8*1024*1024,200'000};
    if (core::ParseJson(bytes,result,nullptr,limits)!=core::JsonError::NONE ||
        !std::holds_alternative<Value::Object>(result.data))
        throw Failure{std::string(filename)+" 不是有效的游戏数据"};
    return result;
}

namespace native=package::native;

std::string ClientBytes(const fs::path& root,const std::string& name,const native::Dependencies& bound) {
    if (!name.starts_with(presentation::base)) return Read(Resource(root,name));
    const auto slash=name.find('/',presentation::base.size());
    if (bound && slash!=name.npos) {
        const auto route=name.substr(presentation::base.size(),slash-presentation::base.size());
        for (const auto& release:bound->releases) if (release.Route()==route) {
            std::string bytes;
            if (release.ReadAsset("client",name.substr(slash+1),bytes)) return bytes;
        }
    }
    throw Failure{"作品未声明该表现资源，或扩展资源已发生变化 "+name};
}

native::Dependencies AddNative(Zip& zip,const Value& manifest,bool windows,bool both) {
    const auto catalog=native::Local();
    native::Dependencies bound;
    std::string error;
    if (!catalog->Resolve(manifest,bound,error)) throw Failure{error};
    if (!bound) return {};
    const auto current=native::Platform();
    const auto cpu=current.substr(current.rfind('-'));
    std::vector<std::string> targets{(windows?"windows":"linux")+cpu};
    if (both) targets.push_back((windows?"linux":"windows")+cpu);
    for (const auto& target:targets) {
        native::Binding distribution;
        for (const auto& installed:bound->releases) {
            native::Release release;
            if (!catalog->Describe(installed.identity,target,release,error)) throw Failure{error};
            distribution.releases.push_back(std::move(release));
        }
        if (distribution.Lock()!=bound->Lock()) throw Failure{"跨平台的扩展接口或资源与作品不一致 "+target};
        for (const auto& release:distribution.releases) {
            const auto prefix="extensions/"+release.identity.first+"/"+release.identity.second+"/"+target+"/";
            auto runtime=release.RuntimeManifest();
            std::string data;
            if (core::SerializeCanonicalJson(runtime,data)!=core::JsonError::NONE) throw Failure{"扩展清单无法写入"};
            zip.Add(prefix+"extension.json",data);
            zip.NativeFile(prefix+Text(*core::Member(runtime,"runtime"),"file"),release,"runtime");
            if (core::Member(runtime,"resources"))
                zip.NativeFile(prefix+"resources.wlr",release,"resources");
            if (const auto* list=core::Member(runtime,"client")) {
                const auto* assets=std::get_if<Value::Object>(&list->data);
                if (!assets) throw Failure{"扩展的客户端资源清单无效 "+release.Route()};
                for (const auto& [name,_]:*assets) {
                    CheckName(name);
                    if (!release.ReadAsset("client",name,data)) throw Failure{"扩展缺少已声明的玩家资源 "+name};
                    zip.Pinned(prefix+"client/"+name,Resource(release.directory/"client",name),data);
                }
            }
        }
    }
    return bound;
}

// Follow the player's own entry point and relative imports. Files beside it
// (including source maps, development fixtures and the editor) are not roots.
void AddClient(Zip& zip,const fs::path& root,const std::string& renderer,const native::Dependencies& bound) {
    static const std::regex html(
        R"re(<(?:link|script|img|source|audio|video)\b[^>]*?\s(?:src|href|poster)\s*=\s*["']([^"'?#]+))re",
        std::regex::icase);
    static const std::regex module(
        R"re(\b(?:from|import\s*\(?|new\s+URL\s*\()\s*["'](\.{1,2}/[^"'?#]+))re");
    static const std::regex css(
        R"re((?:@import\s+|url\s*\(\s*)["']?([^"')?#\s]+))re",std::regex::icase);
    static const std::set<std::string> assets{
        ".js",".mjs",".css",".svg",".ico",".gif",".jpg",".jpeg",".png",".webp",".avif",
        ".woff",".woff2",".ttf",".wav",".ogg",".mp3",".webm",".mp4"
    };
    CheckName(renderer);
    std::set<std::string> pending{"index.html",renderer,"sdk/v1/surface.js","sdk/v1/geography.js",
        "sdk/v1/participant.js","sdk/v1/ports.js","sdk/v1/stream.js"},added;
    while (!pending.empty()) {
        const auto name=pending.extract(pending.begin()).value();
        if (!added.insert(name).second) continue;
        const auto path=Path(name);
        const auto ext=Lower(Utf8(path.extension()));
        if (name!="index.html" && !assets.contains(ext))
            throw Failure{"玩家页面引用了不支持的资源 "+name};
        auto bytes=ClientBytes(root,name,bound);
        if (!name.starts_with(presentation::base)) zip.Pinned("client/"+name,Resource(root,name),bytes);
        const auto* pattern=name=="index.html" ? &html : ext==".css" ? &css :
            (ext==".js" || ext==".mjs") ? &module : nullptr;
        if (!pattern) continue;
        for (std::sregex_iterator it(bytes.begin(),bytes.end(),*pattern),end; it!=end; ++it) {
            const auto target=(*it)[1].str();
            if (target.starts_with('/') || target.find(':')!=std::string::npos) continue;
            const auto file=Utf8((path.parent_path()/Path(target)).lexically_normal());
            CheckName(file);
            pending.insert(file);
        }
    }
}

// Resolve only the pinned dependency closure. The loader supplies the exact
// bytes it hashed, including locked VFS assets. No package tree is copied.
void AddPackages(Zip& zip, const Inputs& inputs) {
    if (inputs.package_root.empty()) {
        if (!inputs.dependencies.empty() || !inputs.package_content_id.empty()) throw Failure{"缺少游戏的主世界包"};
        return;
    }
    auto loader=std::make_unique<package::WorldPackageLoader>();
    std::map<std::string,Dependency> available;
    for (const auto& dep : inputs.dependencies) {
        if (dep.id.empty() || dep.content_id.empty() || dep.root.empty() || !available.emplace(dep.id,dep).second)
            throw Failure{"世界包依赖缺少版本锁或出现重复"};
    }
    std::map<std::string,std::string> locks;
    std::map<std::string,fs::path> roots;
    std::vector<Dependency> queue{{{},inputs.package_content_id,inputs.package_root}};
    for (std::size_t index=0;index<queue.size();++index) {
        const auto source=queue[index];
        const auto lock_path=Resource(source.root,"package.lock.json");
        auto bytes=Read(lock_path);
        const auto lock=JsonObject(bytes,"package.lock.json");
        const auto* field=core::Member(lock,"files");
        const auto* files=field ? std::get_if<Value::Array>(&field->data) : nullptr;
        if (!files || Text(lock,"schema")!="worldloom.package-lock/1") throw Failure{"世界包锁格式无效"};
        (void)Resource(source.root,"package.manifest.json");
        for (const auto& row : *files) (void)Resource(source.root,Text(row,"path"));

        package::LoadedWorldPackage pkg;
        if (loader->LoadPackageDirectory(source.root,&pkg)!=core::ErrorCode::SUCCESS || !pkg.lock_verified ||
            Read(lock_path)!=bytes)
            throw Failure{"世界包清单、内容或文件锁未通过校验"};
        CheckName(pkg.package_id);
        if (pkg.package_id.find('/')!=std::string::npos ||
            (!source.id.empty() && pkg.package_id!=source.id) ||
            (!source.content_id.empty() && pkg.content_digest!=source.content_id) ||
            (core::Member(lock,"package_id") && Text(lock,"package_id")!=pkg.package_id) ||
            (core::Member(lock,"version") && Text(lock,"version")!=pkg.version_text))
            throw Failure{"世界包的标识或内容与游戏使用的版本不一致"};
        if (!pkg.AvailableOn(package::PackageExecutionPlatform()) || (pkg.HostBound() && !inputs.platform_locked))
            throw Failure{"扩展的运行平台与交付目标不符 "+pkg.package_id};
        roots.emplace(pkg.package_id,source.root);
        if (!locks.emplace(pkg.package_id,std::move(bytes)).second) throw Failure{"游戏重复引用了同一世界包"};
        for (const auto& dependency : pkg.dependencies) {
            if (locks.contains(dependency.package_id)) continue;
            const auto next=available.find(dependency.package_id);
            if (next!=available.end()) {
                queue.push_back(next->second);
                available.erase(next);
            }
        }
    }
    if (!available.empty() || loader->ResolveDependenciesAndMountVfs()!=core::ErrorCode::SUCCESS)
        throw Failure{"世界包依赖清单不完整，或依赖版本与锁不符"};
    for (const auto& [id,lock] : locks) {
        const auto* pkg=loader->FindPackage(id);
        if (!pkg) throw Failure{"找不到已验证的世界包"};
        const auto prefix="worlds/"+id+"/";
        zip.Add(prefix+"package.lock.json",lock);
        std::set<std::string> workers;
        for (const auto& extension:pkg->external_models)
            if (extension.kind=="worker") workers.insert(extension.relative_path);
        for (const auto& entry : pkg->lock_entries)
            zip.Pinned(prefix+entry.relative_path,Resource(roots.at(id),entry.relative_path),entry.verified_bytes,workers.contains(entry.relative_path));
    }
}

void AddNotices(Zip& zip, const Inputs& inputs) {
    auto root=inputs.license_root;
    if (root.empty()) {
        root=fs::canonical(inputs.client_root).parent_path();
        // Installed clients live beside LICENSE. In a checkout they live in apps/.
        if (root.filename()=="apps") root=root.parent_path();
    }
    for (const auto* name : {"LICENSE","NOTICE"}) {
        const auto bytes=Read(Resource(root,name));
        if (bytes.empty()) throw Failure{"缺少 WorldLoom 的许可与署名内容"};
        zip.Add(name,bytes);
    }
}

std::string WebGuide(bool windows,bool linux_server) {
    std::string text="网页游戏服务器\n\n将游戏包解压到可写目录。在该目录打开终端，选择适合服务器系统的一条命令启动。\n\n";
    if (windows) text+="Windows\n.\\worldloom_server.exe --host 127.0.0.1 --port 8080\n\n";
    if (linux_server) text+="Linux\n./worldloom_server --host 127.0.0.1 --port 8080\n"
                          "如解压时丢失执行权限，可先运行 chmod +x worldloom_server。\n\n";
    text+=
          "在本机浏览器打开 http://127.0.0.1:8080/play/ 即可游玩。按 Ctrl+C 保存并退出服务器。\n\n"
          "默认仅接受本机连接。对外提供游戏时，可使用已有的反向代理转发网页、接口和 WebSocket。"
          "在受控网络中也可将监听地址改为 --host 0.0.0.0，由玩家用服务器地址访问。\n\n"
          "可在启动命令后加 --data-dir \"存档目录\" 指定存档位置。\n";
    return text;
}

} // namespace

bool Build(const Inputs& inputs, Archive& archive, std::string& error,
           const std::filesystem::path& additional_server,const std::atomic_bool* cancel) {
    archive={};
    error.clear();
    try {
        if (inputs.opening.empty()) throw Failure{"缺少游戏的初始世界"};
        const auto manifest=JsonObject(inputs.manifest,"game.json");
        const bool windows=Lower(Utf8(inputs.runtime.extension()))==".exe";
        if (inputs.platform_locked) {
            const auto target=package::PackageExecutionPlatform();
            if (!additional_server.empty() || Text(manifest,"execution_platform")!=target ||
                windows!=target.starts_with("windows-"))
                throw Failure{"运行程序与世界包需要同一执行平台 "+target};
        }
        std::string entry=inputs.web ? "worldloom_server" : "开始游戏";
        if (windows) entry+=".exe";
        Zip zip(cancel);
        zip.Runtime(entry,inputs.runtime);
        const bool both=!additional_server.empty();
        if (both) {
            if ((Lower(Utf8(additional_server.extension()))==".exe")==windows)
                throw Failure{"另一系统的游戏运行程序无效"};
            const std::string alternate=inputs.web?"worldloom_server":"开始游戏";
            zip.Runtime(windows?alternate:alternate+".exe",additional_server);
        }
        zip.Add("game.json",inputs.manifest);
        zip.Add("opening.wlc1",std::string_view(reinterpret_cast<const char*>(inputs.opening.data()),inputs.opening.size()));
        const auto bound=AddNative(zip,manifest,windows,both);
        pages::Collect(manifest,[&](const std::string& name,std::string_view contents,const fs::path& path){zip.Pinned(name,path,contents);});
        AddClient(zip,inputs.client_root,Text(manifest,"renderer"),bound);
        if (const auto* section=core::Member(manifest,"executables")) {
            const auto* files=std::get_if<Value::Object>(&section->data);
            if (!inputs.platform_locked || !files) throw Failure{"模型制品缺少执行平台"};
            for (const auto& [key,descriptor]:*files) {
                const auto handle=package::InstalledCalculation::Find(key);
                if (!handle || handle->Artifact()!=Text(descriptor,"artifact_id")) throw Failure{"找不到作品指定的运行制品"};
                std::string binary,issue;
                if (!handle->Bytes(binary,issue)) throw Failure{std::move(issue)};
                zip.Add(handle->RelativeFile(),binary,handle->Worker());
            }
        }
        AddPackages(zip,inputs);
        AddNotices(zip,inputs);
        if (inputs.web) zip.Add("使用说明.txt",WebGuide(windows || both,!windows || both));
        archive=zip.Finish();
        return true;
    } catch (const Failure& failure) {
        error=failure.message;
    } catch (const std::bad_alloc&) {
        error="打包游戏所需内存不足";
    } catch (const std::exception&) {
        error="无法读取游戏文件或构建 ZIP";
    }
    return false;
}

} // namespace worldloom::apps::game_archive
