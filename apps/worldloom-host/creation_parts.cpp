#include "creation_roles.hpp"
#include "authoring_source.hpp"
#include "authoring_schema.hpp"
#include "authoring_blueprint.hpp"

namespace worldloom::apps {
namespace {
using namespace core;
using namespace creation;
using authoring_schema::Str;
using authoring_schema::Json;
using Obj=Value::Object;
using Arr=Value::Array;

ServiceResult Problem(int status,std::string message,std::string code="invalid_arguments") {
    return {status,{},std::move(message),std::move(code)};
}
ServiceResult Done(Obj fields) {
    fields.emplace_back("ok",Value(true));
    return {200,Value(std::move(fields)),{},{}};
}
bool Labeled(std::string_view text,std::size_t max) {
    return !authoring_schema::Empty(text) && ValidUtf8(text,max);
}
bool Suitable(const Value& doc,const Names& keys) {
    const auto* entries=std::get_if<Obj>(&doc.data);
    return entries && std::all_of(entries->begin(),entries->end(),[&](const auto& row){return keys.contains(row.first);});
}
const Value* ReadField(const Value& doc,std::string_view path) {
    const auto dot=path.find('.');
    const auto* child=Member(doc,path.substr(0,dot));
    return dot==path.npos || !child?child:Member(*child,path.substr(dot+1));
}
void SetField(Value& doc,std::string_view path,const Value* replacement) {
    const auto dot=path.find('.');
    const auto name=path.substr(0,dot);
    auto& fields=std::get<Obj>(doc.data);
    const auto at=std::find_if(fields.begin(),fields.end(),[&](const auto& item){return item.first==name;});
    if (dot==path.npos) {
        if (!replacement) {
            if (at!=fields.end()) fields.erase(at);
        } else if (at==fields.end()) fields.emplace_back(std::string(name),*replacement);
        else at->second=*replacement;
        return;
    }
    if (at==fields.end() && !replacement) return;
    auto& nested=at==fields.end()?fields.emplace_back(std::string(name),Value(Obj{})).second:at->second;
    SetField(nested,path.substr(dot+1),replacement);
    if (std::get<Obj>(nested.data).empty())
        std::erase_if(fields,[&](const auto& item){return item.first==name;});
}
Value Summary(const std::string& id,const Value& item) {
    Obj row{{"part_id",Value(id)}};
    for (const auto& [key,value]:std::get<Obj>(item.data)) {
        if (key!="sections") row.emplace_back(key,value);
        else {
            Arr fields;
            for (const auto& [name,_]:std::get<Obj>(value.data)) fields.emplace_back(name);
            row.emplace_back("fields",Value(std::move(fields)));
        }
    }
    return Value(std::move(row));
}
bool Usable(const Role& role,const Value& item,std::string& error) {
    const auto* changes=Member(item,"sections");
    const auto* retired=Member(item,"remove");
    const auto* keys=retired?std::get_if<Arr>(&retired->data):nullptr;
    if (!changes || !keys || !Suitable(*changes,role.fields)) {
        error="只允许提交本角色负责的字段";
        return false;
    }
    Names removed;
    for (const auto& key:*keys) {
        const auto* name=std::get_if<std::string>(&key.data);
        if (!name || !role.fields.contains(*name) || Member(*changes,*name) || !removed.insert(*name).second ||
            *name=="fields" || *name=="entities" || *name=="laws" || *name=="links") {
            error="只能移除未同时替换的可选字段";
            return false;
        }
    }
    if (removed.empty() && std::get<Obj>(changes->data).empty()) {
        error="请提供负责字段的内容";
        return false;
    }
    return authoring_schema::Validate(*changes,ContributionSchema(role),error);
}
} // namespace

bool creation::ReadPart(const Value& data,std::string_view authority,std::string& id) {
    CommonPrincipalRef owner;
    const auto* role=Find(Str(data,"role"));
    if (!role || role->Director() || !common_detail::ReadStruct(data,"owner",owner) ||
        owner.authority!=authority || owner.subject.empty() || !Labeled(Str(data,"project_id"),128) ||
        !Labeled(Str(data,"title"),192) || (Str(data,"draft_id").empty()!=Str(data,"expected_revision").empty())) return false;
    std::string reason;
    if (!Usable(*role,data,reason)) return false;
    const auto json=Json(data);
    if (json.empty()) return false;
    id=Sha256::HashPrefixedHex(json);
    return true;
}

ServiceResult WorldLoomHostApp::CreationParts(const CommonPrincipalRef& actor,const Role* role,
        std::string_view tool,const Value& request,const std::atomic_bool* cancelled) {
    const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
    const auto grant=[&](std::string_view name) {
        return wb_.Authorization().HasActiveGrant(actor,name,project,CurrentIso8601Utc());
    };
    const auto permitted=[&]{return grant("task:manage") && grant("draft:read");};
    const auto edit=[&]{return permitted() && grant("draft:edit") && grant("world:preview");};
    const auto denied=[](){return Problem(403,"当前职责没有相应的项目授权","forbidden");};
    const auto conflict=[](std::string why){return Problem(409,std::move(why),"part_conflict");};
    const auto stopped=[&]{return cancelled && cancelled->load();};
    const auto cancelled_result=[](){return Problem(409,"创作已取消","cancelled");};
    if (!permitted()) return denied();
    if (stopped()) return cancelled_result();
    const auto who=actor.ToValue();
    const auto plan=Str(request,"project_id");
    const auto draft_id=Str(request,"draft_id"),revision=Str(request,"expected_revision");
    const auto id=Str(request,"part_id"),op=Str(request,"op"),title=Str(request,"title");
    const auto filter=Str(request,"role");
    const bool shared=tool==collaborate;
    const bool combine=tool==assemble;
    const bool release=shared && op=="withdraw";
    const bool submit=role && !role->Director() && tool==role->Tool();
    const bool coordinator=(!role && !wb_.Authorization().ProposalsOnly(actor)) || (role && role->Director());
    if (shared && op=="list") {
        if (!Suitable(request,{"op","project_id","role","draft_id","limit","cursor"}) ||
            (!filter.empty() && !Find(filter))) return Problem(400,"请按作品和角色筛选提交");
        u64 limit=32;
        if (Member(request,"limit") && (!sub_detail::ReadU64Json(request,"limit",limit) || !limit || limit>128))
            return Problem(400,"每页可取 1 至 128 份提交");
        Arr entries;
        std::lock_guard lock(planning_mutex_);
        for (const auto& [key,item]:creation_parts_) {
            if ((!plan.empty() && Str(item,"project_id")!=plan) || (!filter.empty() && Str(item,"role")!=filter) ||
                (!draft_id.empty() && Str(item,"draft_id")!=draft_id)) continue;
            entries.emplace_back(Summary(key,item));
        }
        u64 offset{};
        const auto cursor=Str(request,"cursor");
        const auto stamp=Sha256::HashPrefixedHex(Json(Value(Arr{who,Value(plan),Value(filter),Value(draft_id),Value(entries)})))+"/";
        if (Member(request,"cursor") && (!cursor.starts_with(stamp) ||
            !ParseRevisionU64(std::string_view(cursor).substr(stamp.size()),offset) || !offset || offset>=entries.size()))
            return conflict("提交列表已改变，请从第一页重新读取");
        const auto count=entries.size();
        const auto end=(std::min)(count,static_cast<std::size_t>(offset+limit));
        entries.resize(end);
        entries.erase(entries.begin(),entries.begin()+static_cast<std::ptrdiff_t>(offset));
        Obj out{{"items",Value(std::move(entries))}};
        if (end<count) out.emplace_back("next_cursor",Value(stamp+std::to_string(end)));
        return Done(std::move(out));
    }
    if (shared && op=="read") {
        if (!Suitable(request,{"op","part_id"}) || id.empty()) return Problem(400,"指定需读取的 part_id");
        std::lock_guard lock(planning_mutex_);
        const auto found=creation_parts_.find(id);
        if (found==creation_parts_.end()) return Problem(404,"找不到此版本的提交","not_found");
        if (!coordinator && (!role || Str(found->second,"role")!=role->id)) return denied();
        return Done({{"part_id",Value(id)},{"part",found->second}});
    }
    if (shared && !release && op!="context") return Problem(400,"请选择 list、read、context 或 withdraw");
    if (!shared && !submit && !combine) return denied();
    if (release && (id.empty() || !Suitable(request,{"op","part_id"}))) return Problem(400,"撤回需要指定自己的 part_id");
    if (!release && (draft_id.empty()!=revision.empty() ||
        (Member(request,"draft_id") && draft_id.empty()) || (Member(request,"expected_revision") && revision.empty())))
        return Problem(400,"指定准确的 draft_id 与 expected_revision");
    Value proposal(Obj{{"kind",Value("blueprint")},{"fields",Value(Arr{})},{"entities",Value(Arr{})},
        {"links",Value(Arr{})},{"laws",Value(Arr{})}});
    if (!draft_id.empty()) {
        const CommonResourceRef ref{config_.authority,"world_draft",draft_id};
        const auto base=wb_.GetStoredDraft(ref);
        if (!base || base->draft.revision!=revision) return conflict("作品修订已改变，请在当前版本上创作");
        std::string error;
        if (!authoring_source::ToProposal(base->content.value,proposal,error) || Str(proposal,"kind")!="blueprint")
            return Problem(400,"该作品不能按蓝图分工编辑","unsupported_source");
    }
    if (shared && op=="context") {
        if (!Suitable(request,{"op","draft_id","expected_revision"}) || draft_id.empty())
            return Problem(400,"请指定已保存作品的修订");
        Obj sections;
        if (role && !role->Director()) {
            for (const auto& path:role->fields) if (const auto* value=ReadField(proposal,path)) sections.emplace_back(path,*value);
        } else if (coordinator) sections=std::get<Obj>(proposal.data);
        else return denied();
        Obj index;
        for (const auto* key:{"fields","entities","links","actions","computation.layers","computation.models",
            "computation.bindings","gameplay.roles","clock.domains","views","application.spaces"}) {
            const auto* source=ReadField(proposal,key);
            const auto* rows=source?std::get_if<Arr>(&source->data):nullptr;
            if (!rows) continue;
            Arr labels;
            for (const auto& row:*rows) {
                Obj label{{"position",sub_detail::DecU64(labels.size()+1)}};
                for (const auto* attr:{"id","title","name","label","kind","category","version","unit","semantic","from","to"})
                    if (const auto* value=Member(row,attr)) label.emplace_back(attr,*value);
                labels.emplace_back(std::move(label));
            }
            index.emplace_back(key,Value(std::move(labels)));
        }
        return Done({{"draft_id",Value(draft_id)},{"revision",Value(revision)},{"title",Value(Str(proposal,"title"))},
            {"index",Value(std::move(index))},{"sections",Value(std::move(sections))}});
    }
    if (!edit()) return denied();
    if (!release && (!Labeled(plan,128) || (!draft_id.empty() && !Labeled(revision,128))))
        return Problem(400,"请使用共同的 project_id 标明创作任务");
    if (combine) {
        if (!coordinator) return denied();
        const auto* raw=Member(request,"part_ids");
        const auto* ids=raw?std::get_if<Arr>(&raw->data):nullptr;
        if (!Suitable(request,{"project_id","part_ids","title","summary","native_extensions","draft_id","expected_revision"}) ||
            !ids || ids->empty() || ids->size()>64) return Problem(400,"请明确选择要组合的提交版本");
        for (const auto* name:{"title","summary"}) {
            const auto value=Str(request,name);
            if (draft_id.empty() || Member(request,name)) {
                if (!Labeled(value,name==std::string_view("title")?96:1024)) return Problem(400,"请填写作品名称与简介");
                SetField(proposal,name,Member(request,name));
            }
        }
        Names used;
        if (const auto* modules=Member(request,"native_extensions")) {
            std::vector<package::native::Key> declared;
            std::string problem;
            if (!package::native::ReadRequirements(modules,declared,problem))
                return Problem(400,std::move(problem),"invalid_dependencies");
            used.insert("native_extensions");
            SetField(proposal,"native_extensions",modules);
        }
        Arr sources;
        {
            std::lock_guard lock(planning_mutex_);
            for (const auto& ref:*ids) {
                if (stopped()) return cancelled_result();
                const auto* key=std::get_if<std::string>(&ref.data);
                if (!key || !creation_parts_.contains(*key)) return conflict("选中的提交已撤回或已更新");
                const auto& part=creation_parts_.at(*key);
                if (Str(part,"project_id")!=plan || Str(part,"draft_id")!=draft_id || Str(part,"expected_revision")!=revision)
                    return conflict("只能组合相同创作任务和作品修订的提交");
                const auto* owner=Find(Str(part,"role"));
                if (!owner || owner->Director()) return denied();
                for (const auto& [path,value]:std::get<Obj>(Member(part,"sections")->data)) {
                    if (!owner->fields.contains(path)) return denied();
                    if (!used.insert(path).second) return conflict("多份提交同时修改 "+path+"，请明确选用其中一份");
                    SetField(proposal,path,&value);
                }
                for (const auto& remove:std::get<Arr>(Member(part,"remove")->data)) {
                    const auto& path=std::get<std::string>(remove.data);
                    if (!owner->fields.contains(path)) return denied();
                    if (!used.insert(path).second) return conflict("多份提交同时修改 "+path);
                    SetField(proposal,path,nullptr);
                }
                sources.emplace_back(Summary(*key,part));
            }
        }
        if (auto* computation=ReadField(proposal,"computation");computation && !Member(*computation,"bindings")) {
            const Value empty(Arr{});
            SetField(proposal,"computation.bindings",&empty);
        }
        if (Member(proposal,"semantics")) {
            const Value empty(Arr{});
            for (const auto* path:{"semantics.models","semantics.constraints"})
                if (!ReadField(proposal,path)) SetField(proposal,path,&empty);
        }
        if (!edit()) return denied();
        Obj answer{{"project_id",Value(plan)},{"proposal",std::move(proposal)},{"parts",Value(std::move(sources))}};
        if (!draft_id.empty()) {
            answer.emplace_back("draft_id",Value(draft_id));
            answer.emplace_back("expected_revision",Value(revision));
        }
        return Done(std::move(answer));
    }
    const auto previous=Str(request,"previous");
    Value item;
    std::string part_id;
    if (submit) {
        if (!Suitable(request,{"project_id","title","draft_id","expected_revision","previous","sections","remove"}) ||
            !Labeled(title,192) || !Member(request,"sections") || (Member(request,"previous") && previous.empty()))
            return Problem(400,"请指定提交标题、作品和所负责的字段");
        const auto* remove=Member(request,"remove");
        Obj row{{"owner",who},{"role",Value(role->id)},{"title",Value(title)},{"project_id",Value(plan)},
            {"sections",*Member(request,"sections")},{"remove",remove?*remove:Value(Arr{})}};
        if (!draft_id.empty()) {
            row.emplace_back("draft_id",Value(draft_id));
            row.emplace_back("expected_revision",Value(revision));
        }
        item=Value(std::move(row));
        std::string error;
        if (!Usable(*role,item,error)) return Problem(400,error,"invalid_part");
        const auto payload=Json(item);
        if (payload.empty() || payload.size()>1024u*1024u) return Problem(413,"提交内容超过单个作品定义范围","part_too_large");
        part_id=Sha256::HashPrefixedHex(payload);
    }
    Obj receipt;
    {
        std::lock_guard storage(storage_mutex_);
        if (!edit()) return denied();
        if (stopped()) return cancelled_result();
        std::map<std::string,Value>::node_type before;
        {
            std::lock_guard lock(planning_mutex_);
            if (release) {
                const auto found=creation_parts_.find(id);
                if (found==creation_parts_.end()) return Problem(404,"该提交已不存在","not_found");
                if (!Member(found->second,"owner") || *Member(found->second,"owner")!=who ||
                    !role || Str(found->second,"role")!=role->id) return denied();
                before=creation_parts_.extract(found);
                receipt={{"withdrawn",Value(true)},{"part_id",Value(id)}};
            } else {
                if (creation_parts_.contains(part_id))
                    return Done({{"part_id",Value(part_id)},{"submission",Summary(part_id,item)},{"replayed",Value(true)}});
                const auto held=std::find_if(creation_parts_.begin(),creation_parts_.end(),[&](const auto& each) {
                    const auto& data=each.second;
                    return Str(data,"project_id")==plan && Str(data,"role")==role->id &&
                        Str(data,"draft_id")==draft_id && *Member(data,"owner")==who;
                });
                if ((held==creation_parts_.end() && !previous.empty()) || (held!=creation_parts_.end() && held->first!=previous))
                    return conflict("请通过 creation_parts 读取本人当前提交，并在 previous 中指定要替换的版本");
                if (held==creation_parts_.end() && creation_parts_.size()>=512)
                    return Problem(409,"请先处理现有协作提交","parts_full");
                receipt={{"part_id",Value(part_id)},{"submission",Summary(part_id,item)}};
                const bool inserted=creation_parts_.emplace(part_id,std::move(item)).second;
                if (!inserted) return conflict("当前版本已存在");
                if (held!=creation_parts_.end()) before=creation_parts_.extract(held);
            }
        }
        std::string reason;
        if (!config_.data_dir.empty() && !SaveWithStorageLock(config_.data_dir,&reason)) {
            std::lock_guard lock(planning_mutex_);
            if (!part_id.empty()) creation_parts_.erase(part_id);
            if (before) creation_parts_.insert(std::move(before));
            return Problem(503,std::move(reason),"persistence_failed");
        }
    }
    EmitStudioEvent("creation_parts_changed",Value(Obj{}));
    return Done(std::move(receipt));
}

} // namespace worldloom::apps
