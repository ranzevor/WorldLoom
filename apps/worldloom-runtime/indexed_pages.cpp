#include "indexed_pages.hpp"
#include <worldloom/package/native_workload.hpp>
#include "computation.hpp"
#include <worldloom/core/file_persistence.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/sdk/v1/value.hpp>

#include <algorithm>
#include <bit>
#include <fstream>
#include <list>
#include <map>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace worldloom::apps::pages {
namespace {
using namespace core;
namespace fs=std::filesystem;
using Delta=sdk::PageDelta;
using Branch=std::map<u32,std::string>;
using Leaf=std::map<u32,i64>;
using Edit=std::map<u64,Delta>;
constexpr unsigned leafDepth=6;
constexpr i64 exact=9007199254740991LL;
constexpr std::size_t cacheBytes=48u<<20;
using Error=std::runtime_error;
void Poll() {
    if (package::native::WorkScope::Interrupted()) throw Error("资源页读取已取消");
}

template<class U> void Put(std::string& out,U value) {
    for (unsigned i=0;i<sizeof(U);++i) out.push_back(static_cast<char>((value>>(8*i))&255u));
}
template<class U> U Take(std::string_view& input) {
    if (input.size()<sizeof(U)) throw Error("资源页记录被截断");
    u64 n{};
    for (unsigned i=0;i<sizeof(U);++i) n|=u64(static_cast<unsigned char>(input[i]))<<(8*i);
    input.remove_prefix(sizeof(U));
    return static_cast<U>(n);
}
u64 Address(u32 page,u32 slot) {return (u64(page)<<32)|slot;}
u32 Digit(u64 address,unsigned depth) {return (address>>(56-8*depth))&255u;}
std::string Digest(std::string_view bytes) {return Sha256::HashPrefixedHex(bytes).substr(7);}
void RequireId(std::string_view id) {
    if (id.size()!=64 || id.find_first_not_of("0123456789abcdef")!=id.npos) throw Error("无效的资源页标识");
}
std::string Root(std::string_view value) {
    if (!value.starts_with(sdk::emptyIndex)) throw Error("指定的属性没有绑定分页资源");
    value.remove_prefix(sdk::emptyIndex.size());
    if (!value.empty()) RequireId(value);
    return std::string(value);
}
std::string File(std::string_view id) {
    RequireId(id);
    return std::string(id.substr(0,2))+"/"+std::string(id)+".wlp";
}
struct Node {
    unsigned depth{};
    Branch links;
    Leaf items;

    std::string Encode() const {
        std::string data="WLP1";
        Put(data,static_cast<u8>(depth));
        if (depth<leafDepth) {
            for (const auto& [edge,child]:links) {
                Put(data,static_cast<u8>(edge));data+=child;
            }
        } else for (const auto& [key,value]:items) {
            Put(data,static_cast<u16>(key));Put(data,std::bit_cast<u64>(value));
        }
        return data;
    }
    void Decode(std::string_view data,unsigned level) {
        if (data.size()<5 || !data.starts_with("WLP1")) throw Error("资源页格式无效");
        data.remove_prefix(4);
        depth=Take<u8>(data);
        if (depth!=level) throw Error("索引层级不匹配");
        while (!data.empty()) {
            if ((links.size()+items.size())%128==0) Poll();
            if (depth<leafDepth) {
                const auto edge=Take<u8>(data);
                const auto child=data.substr(0,64);RequireId(child);
                if (!links.emplace(edge,child).second) throw Error("资源索引分支重复");
                data.remove_prefix(64);
            } else {
                const auto key=Take<u16>(data);
                const auto value=std::bit_cast<i64>(Take<u64>(data));
                if (value< -exact || value>exact || !items.emplace(key,value).second) throw Error("无效的分页资源条目");
            }
        }
    }
};

class Repository {
    using Order=std::list<std::string>;
    struct Entry {std::shared_ptr<const Node> node;Order::iterator at;std::size_t bytes;};
    std::unordered_map<std::string,Entry> cache_;
    Order order_;
    std::size_t used_{};
    std::unordered_map<std::string,std::string> memory_;
    fs::path writable_,packaged_;
    std::mutex mutex_;
public:
    void Open(fs::path root,fs::path assets) {
        std::lock_guard lock(mutex_);
        writable_=std::move(root);packaged_=std::move(assets);
        cache_.clear();order_.clear();memory_.clear();used_=0;
    }

    std::shared_ptr<const Node> Get(const std::string& id,unsigned depth) {
        std::lock_guard lock(mutex_);
        Poll();
        if (auto it=cache_.find(id);it!=cache_.end()) {
            if (it->second.node->depth!=depth) throw Error("资源索引版本不匹配");
            order_.splice(order_.begin(),order_,it->second.at);
            return it->second.node;
        }
        const auto file=File(id);
        std::string data;
        if (const auto it=memory_.find(id);it!=memory_.end()) data=it->second;
        else {
            std::ifstream stream;
            if (!writable_.empty()) stream.open(writable_/file,std::ios::binary|std::ios::ate);
            if (!stream.is_open() && !packaged_.empty()) stream.open(packaged_/file,std::ios::binary|std::ios::ate);
            if (!stream.is_open()) throw Error("作品缺少分页资源 "+id);
            const auto length=static_cast<std::streamoff>(stream.tellg());
            if (length<5 || length>1048576) throw Error("资源页长度无效");
            data.resize(static_cast<std::size_t>(length));
            stream.seekg(0);
            for (std::size_t at=0;at<data.size();) {
                Poll();
                const auto n=std::min<std::size_t>(65536,data.size()-at);
                if (!stream.read(data.data()+at,static_cast<std::streamsize>(n))) throw Error("读取资源页失败");
                at+=n;
            }
            Poll();
            if (Digest(data)!=id) throw Error("资源页与作品引用不符");
        }
        auto node=std::make_shared<Node>();
        node->Decode(data,depth);
        const auto bytes=sizeof(Node)+node->links.size()*160+node->items.size()*64+128;
        order_.push_front(id);cache_.emplace(id,Entry{node,order_.begin(),bytes});used_+=bytes;
        while (used_>cacheBytes && order_.size()>1) {
            const auto oldest=cache_.find(order_.back());
            used_-=oldest->second.bytes;
            cache_.erase(oldest);order_.pop_back();
        }
        return node;
    }

    fs::path Source(const std::string& id) {
        std::lock_guard lock(mutex_);
        if (memory_.contains(id)) return {};
        const auto file=File(id);
        if (!writable_.empty() && fs::is_regular_file(writable_/file)) return writable_/file;
        return packaged_.empty()?fs::path{}:packaged_/file;
    }
    void Publish(const std::map<std::string,std::string>& objects) {
        std::lock_guard lock(mutex_);
        for (const auto& [id,data]:objects) {
            if (writable_.empty()) {memory_.try_emplace(id,data);continue;}
            const auto path=writable_/File(id);
            if (fs::is_regular_file(path)) continue;
            fs::create_directories(path.parent_path());
            const auto utf8=path.u8string();
            const auto saved=WriteFileAtomically(std::string(utf8.begin(),utf8.end()),[&](std::ostream& stream){
                return stream.write(data.data(),static_cast<std::streamsize>(data.size())).good();
            },ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
            if (saved.error_code!=ErrorCode::SUCCESS) throw Error("提交分页资源失败");
        }
    }
};
Repository repository;

std::string Descend(std::string id,u64 address,unsigned start,unsigned end) {
    for (auto level=start;!id.empty() && level<end;++level) {
        Poll();
        const auto node=repository.Get(id,level);
        const auto at=node->links.find(Digit(address,level));
        if (at==node->links.end()) return {};
        id=at->second;
    }
    return id;
}

bool Find(std::string_view root,u32 page,u32 slot,std::optional<i64>& value,std::string& error) {
    value.reset();
    if (root==sdk::emptyIndex) return true;
    try {
        struct Lookup {
            std::string root;
            u64 prefix{};
            std::weak_ptr<const Node> leaf;
            bool absent{};
        };
        thread_local Lookup recent;
        const auto key=Address(page,slot);
        auto leaf=recent.leaf.lock();
        if (recent.root!=root || recent.prefix!=(key>>16) || (!leaf && !recent.absent)) {
            const auto id=Descend(Root(root),key,0,leafDepth);
            leaf=id.empty()?nullptr:repository.Get(id,leafDepth);
            recent={std::string(root),key>>16,leaf,id.empty()};
        }
        if (!leaf) return true;
        auto it=leaf->items.find(slot&65535u);
        if (it!=leaf->items.end()) value=it->second;
        return true;
    } catch (const Error& e) {error=e.what();return false;}
}

struct Commit {
    std::map<std::string,std::string> objects;
    // Unchanged subtrees retain their addresses. A divergent leaf needs
    // comparisons only at slots touched by the local edit.
    std::string Join(const std::string& base,const std::string& local,const std::string& shared,unsigned depth) {
        if (local==shared || local==base) return shared;
        if (shared==base) return local;
        auto open=[&](const auto& key) {
            return key.empty()?std::shared_ptr<const Node>(std::make_shared<Node>()):repository.Get(key,depth);
        };
        auto original=open(base),mine=open(local);
        Node output=*open(shared);
        output.depth=depth;
        std::set<u32> keys;
        if (depth==leafDepth) {
            for (const auto& entry:original->items) keys.insert(entry.first);
            for (const auto& entry:mine->items) keys.insert(entry.first);
            for (const auto key:keys) {
                const auto at=[key](const Leaf& map)->std::optional<i64> {
                    auto it=map.find(key);
                    if (it==map.end()) return {};
                    return it->second;
                };
                const auto a=at(original->items),b=at(mine->items),c=at(output.items);
                if (a==b || b==c) continue;
                if (a!=c) throw Error("另一位参与者已改动同一位置");
                if (b) output.items[key]=*b;
                else output.items.erase(key);
            }
        } else {
            for (const auto& entry:original->links) keys.insert(entry.first);
            for (const auto& entry:mine->links) keys.insert(entry.first);
            for (const auto key:keys) {
                const auto child=[key](const Branch& children) {
                    const auto found=children.find(key);
                    return found==children.end()?std::string{}:found->second;
                };
                auto result=Join(child(original->links),child(mine->links),child(output.links),depth+1);
                if (result.empty()) output.links.erase(key);
                else output.links[key]=std::move(result);
            }
        }
        if (output.items.empty() && output.links.empty()) return {};
        auto bytes=output.Encode();
        auto id=Digest(bytes);
        if (id!=shared && id!=local) objects.try_emplace(id,std::move(bytes));
        return id;
    }
    std::string Fold(const std::string& current,unsigned depth,Edit::const_iterator first,Edit::const_iterator end) {
        Node node;
        if (!current.empty()) node=*repository.Get(current,depth);
        else node.depth=depth;
        if (depth==leafDepth) {
            for (;first!=end;++first) {
                const auto& op=first->second;
                const u32 key=op.slot&65535u;
                const auto old=node.items.find(key);
                if (op.compare && (old==node.items.end()?std::optional<i64>{}:std::optional<i64>{old->second})!=op.expected)
                    throw Error("同一位置已被另一位参与者改动");
                if (op.value) node.items[key]=*op.value;
                else node.items.erase(key);
            }
        } else {
            while (first!=end) {
                const auto edge=Digit(first->first,depth);
                auto group=first++;
                while (first!=end && Digit(first->first,depth)==edge) ++first;
                auto id=Fold(node.links[edge],depth+1,group,first);
                if (id.empty()) node.links.erase(edge);
                else node.links[edge]=std::move(id);
            }
        }
        if (node.items.empty() && node.links.empty()) return {};
        auto data=node.Encode();
        auto hash=Digest(data);
        if (hash!=current) objects.try_emplace(hash,std::move(data));
        return hash;
    }
};

struct PageSpan {
    u32 first{},last{},stride{1},run{1},limit{};
    u64 cursor{};
    std::vector<std::pair<u32,u32>> slots;

    auto Window(u32 first_slot) const {
        return std::lower_bound(slots.begin(),slots.end(),first_slot,
            [](const auto& range,u32 key){return range.second<key;});
    }

    void Decode(const Value& input) {
        const auto number=[&](const char* name) {
            u64 value{};
            if (!sub_detail::ReadU64Json(input,name,value) || value>UINT32_MAX) throw Error("分页范围参数无效");
            return static_cast<u32>(value);
        };
        first=number("first");last=number("last");
        stride=number("stride");run=number("run");limit=number("limit");
        cursor=Address(number("page"),number("slot"));
        if (const auto* raw=Member(input,"slots")) {
            const auto* ranges=std::get_if<Value::Array>(&raw->data);
            if (!ranges || ranges->empty() || ranges->size()>512)
                throw Error("需要指定 1 至 512 个有序槽位范围");
            for (const auto& row:*ranges) {
                u64 low{},high{};
                if (!sub_detail::ReadU64Json(row,"first",low) || !sub_detail::ReadU64Json(row,"last",high) ||
                    low>high || high>UINT32_MAX || (!slots.empty() && low<=slots.back().second))
                    throw Error("槽位区间超出范围或重叠");
                slots.emplace_back(static_cast<u32>(low),static_cast<u32>(high));
            }
        }
        if (!stride || !run || run>stride || first>last || !limit || limit>16384 ||
            cursor<Address(first,0) || cursor>Address(last,UINT32_MAX)) throw Error("分页范围或游标超出边界");
    }
    bool Meets(u64 lo,u64 hi) const {
        if (hi<cursor) return false;
        const u64 start=std::max(lo,cursor)>>32;
        const u64 finish=std::min<u64>(hi>>32,last);
        if (start>finish) return false;
        if (!slots.empty() && (lo>>32)==(hi>>32)) {
            const auto it=Window(static_cast<u32>(std::max(lo,cursor)));
            if (it==slots.end() || it->first>static_cast<u32>(hi)) return false;
        }
        const auto offset=(start-first)%stride;
        return offset<run || start+stride-offset<=finish;
    }
};

// Prefix pruning visits only populated branches intersecting the requested
// strided ranges. The consumer owns the meaning of page and slot numbers.
bool ReadBranch(const std::string& id,u64 prefix,unsigned level,const PageSpan& span,
                Value::Array& rows,std::string* binary) {
    if (id.empty()) return true;
    Poll();
    const auto node=repository.Get(id,level);
    if (level<leafDepth) {
        const auto shift=56u-8u*level;
        for (const auto& [digit,child]:node->links) {
            const u64 begin=prefix|(u64(digit)<<shift);
            if (!span.Meets(begin,begin|((u64{1}<<shift)-1))) continue;
            if (!ReadBranch(child,begin,level+1,span,rows,binary)) return false;
        }
        return true;
    }
    const auto page=static_cast<u32>(prefix>>32);
    const auto start=span.cursor>prefix?static_cast<u32>(span.cursor-prefix):0u;
    unsigned count=0;
    auto range=span.Window(static_cast<u32>(prefix)|start);
    for (auto it=node->items.lower_bound(start);it!=node->items.end();) {
        if (!(count++%128u)) Poll();
        const auto slot=static_cast<u32>(prefix)|it->first;
        if (!span.slots.empty()) {
            while (range!=span.slots.end() && range->second<slot) ++range;
            if (range==span.slots.end() || (range->first>>16)>(slot>>16)) break;
            if (range->first>slot) {
                it=node->items.lower_bound(range->first&65535u);
                continue;
            }
        }
        if (binary) {
            if (binary->size()>=64u*1024*1024) throw Error("请缩小单次分页范围");
            Put(*binary,page);Put(*binary,slot);Put(*binary,std::bit_cast<u64>(it->second));
            if (span.limit && binary->size()/16>=span.limit) return false;
        } else {
            if (rows.size()>=32768) throw Error("请按页缩小读取范围");
            rows.emplace_back(Value::Array{sub_detail::DecU64(page),sub_detail::DecU64(slot),sub_detail::DecI64(it->second)});
        }
        ++it;
    }
    return true;
}
} // namespace

void Open(fs::path writable,fs::path packaged) {repository.Open(std::move(writable),std::move(packaged));}

bool Apply(std::string_view root,std::span<const Delta> changes,std::string& next,std::string& error) {
    try {
        Edit batch;
        for (const auto& row:changes) {
            if ((row.value && (*row.value< -exact || *row.value>exact)) ||
                !batch.emplace(Address(row.page,row.slot),row).second) throw Error("分页键重复或值超出范围");
        }
        Commit revision;
        next=std::string(sdk::emptyIndex)+revision.Fold(Root(root),0,batch.begin(),batch.end());
        repository.Publish(revision.objects);
        return true;
    } catch (const fs::filesystem_error&) {error="无法访问作品资源目录";return false;}
    catch (const Error& e) {error=e.what();return false;}
}

bool Merge(std::string_view common,std::string_view local,std::string_view shared,std::string& next,std::string& error) {
    try {
        Commit merge;
        next=std::string(sdk::emptyIndex)+merge.Join(Root(common),Root(local),Root(shared),0);
        repository.Publish(merge.objects);
        return true;
    } catch (const fs::filesystem_error&) {error="无法访问作品资源目录";return false;}
    catch (const Error& e) {error=e.what();return false;}
}

package::native::Service Service() noexcept {
    static constexpr sdk::PageServicesV1 table{Find,Apply};
    return package::native::Provide("host","pages.v1",table);
}

bool Read(const kernel::WorldSnapshot& snapshot,const Value& query,const computation::LayerAccess* visible,
          Value& result,std::string& error,std::string* binary) {
    try {
        u64 entity{},field{};
        const auto* raw=Member(query,"pages");
        const auto* list=raw?std::get_if<Value::Array>(&raw->data):nullptr;
        if (!sub_detail::ReadU64Json(query,"entity",entity) || !entity || !sub_detail::ReadU64Json(query,"field",field) ||
            !field || field>UINT32_MAX || !raw ||
            (list?(list->empty() || list->size()>512):(!binary || !std::holds_alternative<Value::Object>(raw->data))))
            throw Error("请指定资源属性和 1 至 512 个页号");
        if (visible && (!visible->fields.contains(u32(field)) || (visible->objects && !visible->objects->contains(entity))))
            throw Error("该资源不在参与者的可见范围");
        auto value=snapshot.ReadField(kernel::PersistentIdentity{entity},u32(field));
        const auto* ref=value?std::get_if<std::string>(&value->StorageValue()):nullptr;
        if (!ref) throw Error("对象没有指定的资源属性");
        const auto root=Root(*ref);
        Value::Array rows;
        std::set<u32> requested;
        Poll();
        if (!list) {
            PageSpan span;
            span.Decode(*raw);
            ReadBranch(root,0,0,span,rows,binary);
        } else for (const auto& item:*list) {
            Poll();
            const auto* number=std::get_if<Decimal>(&item.data);
            u32 page{};
            if (!number || !ParseJsonInteger(number->text,page)) throw Error("页号必须是非负整数");
            if (!requested.insert(page).second) continue;
            const auto address=Address(page,0);
            ReadBranch(Descend(root,address,0,4),address,4,PageSpan{page,page,1,1,0,address,{}},rows,binary);
        }
        Poll();
        result=Value(Value::Object{{"ok",Value(true)},{"root",Value(*ref)},{"entries",Value(std::move(rows))}});
        return true;
    } catch (const Error& e) {error=e.what();return false;}
}

core::Value Roots(const kernel::WorldSnapshot& snapshot) {
    std::set<std::string> unique;
    for (const auto& [_,object]:snapshot.entities) for (const auto& field:object.fields) {
        const auto* value=std::get_if<std::string>(&field.second.StorageValue());
        if (value && value->starts_with(sdk::emptyIndex) && value->size()==sdk::emptyIndex.size()+64) unique.insert(*value);
    }
    Value::Array roots;
    for (const auto& id:unique) roots.emplace_back(id);
    return Value(std::move(roots));
}

void Collect(const core::Value& manifest,const std::function<void(const std::string&,std::string_view,const std::filesystem::path&)>& add) {
    const auto* data=Member(manifest,"page_roots");
    if (!data) return;
    const auto& roots=std::get<Value::Array>(data->data);
    std::set<std::string> seen;
    const auto visit=[&](auto&& self,const std::string& id,unsigned depth)->void {
        if (id.empty() || !seen.insert(id).second) return;
        const auto node=repository.Get(id,depth);
        add("resources/"+File(id),node->Encode(),repository.Source(id));
        for (const auto& [_,child]:node->links) self(self,child,depth+1);
    };
    for (const auto& root:roots) visit(visit,Root(std::get<std::string>(root.data)),0);
}
} // namespace worldloom::apps::pages
