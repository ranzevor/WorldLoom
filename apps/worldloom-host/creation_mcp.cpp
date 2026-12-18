#include "creation_roles.hpp"
#include "studio_support.hpp"
#include "authoring_blueprint.hpp"
#include "authoring_schema.hpp"
#include "../worldloom-runtime/agent_protocol.hpp"

#include <charconv>

namespace worldloom::apps {
namespace {
using namespace core;
using namespace creation;
using authoring_schema::Str;
using authoring_schema::Json;
using Hooks=external::McpRequestTools;
using Obj=Value::Object;
using Arr=Value::Array;
using Reply=Hooks::Reply;
using Caller=Hooks::Caller;

Value* Entry(Value& obj,std::string_view key) {
    if (auto* rows=std::get_if<Obj>(&obj.data))
        for (auto& [name,value]:*rows) if (name==key) return &value;
    return nullptr;
}

Reply Respond(ServiceResult res) {
    if (res.status==200) return {std::move(res.body),false};
    Obj msg{{"ok",Value(false)},{"status",sub_detail::DecI64(res.status)},{"error",Value(res.error)},{"code",Value(res.code)}};
    if (!std::holds_alternative<std::monostate>(res.body.data)) msg.emplace_back("details",std::move(res.body));
    return {Value(std::move(msg)),true};
}

Reply Denied() { return Respond({403,{},"当前创作角色没有这项权限","forbidden"}); }

const Value* FieldSchema(const Value& blueprint,std::string_view path) {
    const Value* current=&blueprint;
    while (current && !path.empty()) {
        const auto dot=path.find('.');
        const auto* properties=Member(*current,"properties");
        current=properties?Member(*properties,path.substr(0,dot)):nullptr;
        if (dot==path.npos) break;
        path.remove_prefix(dot+1);
    }
    return current;
}

Names CatalogSections(const Role* role) {
    if (role) return role->sections;
    auto sections=Roles().front().sections;
    for (const auto& item:Roles()) sections.insert(item.sections.begin(),item.sections.end());
    return sections;
}

Value SectionsSchema(const Role& role) {
    static const auto blueprint=authoring_blueprint::Schema();
    Obj fields;
    for (const auto& key:role.fields)
        if (const auto* schema=FieldSchema(blueprint,key)) fields.emplace_back(key,*schema);
    return authoring_schema::ObjectSchema(std::move(fields),false);
}

Value MakeDescriptor(std::string name,std::string description,Value input,bool read_only) {
    using agent_protocol::Type;
    return Value(Obj{{"name",Value(std::move(name))},{"description",Value(std::move(description))},
        {"inputSchema",std::move(input)},{"outputSchema",Type("object")},
        {"annotations",Value(Obj{{"readOnlyHint",Value(read_only)},{"destructiveHint",Value(false)},
            {"openWorldHint",Value(false)}})}});
}

void NarrowDescriptor(Value& item,const Role& role) {
    const auto name=Str(item,"name");
    auto* schema=Entry(item,"inputSchema");
    auto* props=schema?Entry(*schema,"properties"):nullptr;
    if (!props) return;
    if (name=="worldloom_authoring_catalog") {
        if (auto* field=Entry(*props,"section")) std::get<Obj>(field->data).emplace_back("enum",Strings(role.sections));
        return;
    }
    const auto* actions=role.Commands(name);
    if (!actions) return;
    if (auto* op=Entry(*props,"op")) *op=authoring_schema::Enum(std::get<Arr>(Strings(*actions).data));
    if (role.Director()) return;
    Names keys{"op","request_id","world_key","draft_id","expected_revision","trial_revision"};
    std::string hint;
    if (name=="worldloom_authoring_agent") {
        keys.insert({"brief_id","expected_brief_revision","note","cursor","limit"});
        hint="读取分派给本人的需求、按修订留言或取消本人的任务。";
        if (actions->contains("map_graphic")) {
            keys.insert({"proposal","graphics"});
            hint+="map_graphic 将图形映射到提案中的属性。";
        }
        if (actions->contains("synthesize")) {
            keys.insert({"solve","model_spec","budget_ref","intent","title"});
            hint+="synthesize 使用 model_spec 推导计算，couple 使用 solve 联立计算。";
        }
    } else if (name=="worldloom_authoring_trial") {
        keys.insert({"view","query","detail","selection"});
        hint="open 读取独立试运行，observe 和 sample 按 world_key、修订与 query 获取结果。";
    } else {
        keys.insert({"proposal","query","at_step","original","release_ref"});
        hint="按 op 读取创作开局或选区。";
        if (actions->contains("calculate")) {
            keys.insert({"model_spec","native_extensions","arguments","content_id","artifact"});
            hint+="calculate 按命名端口读取模型输出。";
        }
        if (actions->contains("rehearse")) {
            keys.insert({"sequence","trial_inputs","role_id","view","steps"});
            hint+="rehearse 按角色与行动序列推演。";
        }
    }
    if (auto* fields=std::get_if<Obj>(&props->data)) std::erase_if(*fields,[&](const auto& field){
        return !keys.contains(field.first);
    });
    if (auto* label=Entry(item,"description")) *label=Value(std::move(hint));
}

void AddCreationTools(Arr& list,const Role* role,bool can_read,bool can_submit,bool can_assemble) {
    using namespace agent_protocol;
    const auto text=Type("string");
    list.emplace_back(MakeDescriptor(std::string(directory),"读取各创作角色的职责、MCP 地址、目录分区和负责的提案字段。",Object({},{}),true));
    if (can_read) {
        const auto cmd=can_submit?Choice({"list","read","context","withdraw"}):Choice({"list","read","context"});
        list.emplace_back(MakeDescriptor(std::string(collaborate),
            "list 按 project_id、role 或 draft_id 列出当前提交。read 用 part_id 读取一份提交。context 按 draft_id 和 expected_revision 读取本角色负责的内容与跨角色索引。withdraw 仅撤回本人指定的版本。",
            Object({{"op",cmd},{"project_id",text},{"role",text},{"draft_id",text},{"expected_revision",text},{"part_id",text},
                {"limit",Type("integer")},{"cursor",text}},{"op"}),!can_submit));
    }
    if (role && !role->Director() && can_submit) {
        auto payload=Object({{"project_id",text},{"draft_id",text},{"expected_revision",text},{"title",text},
            {"previous",text},{"sections",Type("object")},{"remove",ResultList(Value(Obj{{"enum",Strings(role->fields)}}))}},
            {"project_id","title","sections"});
        list.emplace_back(MakeDescriptor(role->Tool(),std::string(role->responsibility)+
            " 以共享 project_id 提交 sections，每项替换一个职责字段，字段结构从 catalog 的 schema 分区读取。"
            "修改已有作品须指定 draft_id 与 expected_revision。更新本人上一份提交须带 previous。",std::move(payload),false));
    }
    if ((!role || role->Director()) && can_assemble) {
        list.emplace_back(MakeDescriptor(std::string(assemble),
            "按 project_id 和明确选用的 part_ids 组合提案。新作品需 title、summary，修改须提供 draft_id 与 expected_revision。"
            "冲突不自动覆盖。将返回的 proposal 交给创作预览或提议。",
            Object({{"project_id",text},{"part_ids",ResultList(text)},{"title",text},{"summary",text},{"native_extensions",package::native::RequirementSchema()},{"draft_id",text},
                {"expected_revision",text}},{"project_id","part_ids"}),true));
    }
}
} // namespace

core::Value creation::ContributionSchema(const Role& role) { return SectionsSchema(role); }

const creation::Role* WorldLoomHostApp::PrincipalRole(const core::CommonPrincipalRef& principal) const {
    return creation::Assigned(wb_.Authorization().RoleId(principal));
}

void WorldLoomHostApp::InitializeCreationServers() {
    for (const auto& role:creation::Roles()) {
        const auto route=role.Endpoint();
        auto& server=creation_servers_[route];
        server=std::make_unique<CreationServer>(route);
        server->bridge.BindWorkbench(ext_wb_,"WorldLoom-"+role.id);
        server->bridge.BindTools([this,selected=&role]{return AgentMcpTools(selected);});

    }
}

ServiceResult WorldLoomHostApp::CreationCatalog(const CommonPrincipalRef& actor,const Role* role,const Value& args) {
    const CommonScope scope{CommonResourceRef{config_.authority,"project","studio"}};
    const auto allowed=[&](std::string_view action) {
        return wb_.Authorization().HasActiveGrant(actor,action,scope,CurrentIso8601Utc());
    };
    const auto invalid=[](std::string error) -> ServiceResult {return {400,{},std::move(error),"invalid_catalog_request"};};
    auto section=Str(args,"section");
    const auto key=Str(args,"world_key");
    const auto field=Str(args,"field");
    if (section.empty()) section=key.empty()?"overview":"world_models";
    const auto sections=CatalogSections(role);
    if (!sections.contains(section)) return {403,{},"这个角色没有此目录分区","forbidden"};
    if (section!="world_models" && Member(args,"world_key")) return invalid("world_key 仅适用于 world_models");
    if (section!="schema" && Member(args,"field")) return invalid("field 仅适用于 schema");
    const bool read=allowed("draft:read");
    if ((section=="projects" || section=="packages" || section=="graphs" || section=="graphics") && !read)
        return {403,{},"当前身份没有作品读取权限","forbidden"};
    if (section=="classes" && !allowed("definition:read")) return {403,{},"当前身份没有类型读取权限","forbidden"};
    if ((section=="models" || section=="native_extensions" || section=="registered" || section=="graphs" || section=="graphics") &&
        !allowed("capability:list")) return {403,{},"当前身份没有能力目录权限","forbidden"};
    Obj result{{"ok",Value(true)},{"section",Value(section)}};
    if (section=="overview") {
        result.emplace_back("sections",Strings(sections));
        result.emplace_back("attributes",Value("每个对象按属性声明顺序填写 values。null 表示不具备该属性。"));
        result.emplace_back("roles",Directory());
        if (role) result.emplace_back("role",Describe(*role));
    } else if (section=="projects") {
        result.emplace_back(section,ProjectList());
    } else if (section=="worlds" || section=="world_models") {
        const auto can_edit=[this,&actor](const auto& world) {
            return world.ActiveRuntime() && CanAccessHostedWorld(actor,world,"world:query") &&
                CanAccessHostedWorld(actor,world,"draft:edit") && CanAccessHostedWorld(actor,world,"world:preview");
        };
        const auto visible=[&] {
            std::lock_guard lock(worlds_mutex_);
            const auto it=worlds_.find(key);
            return it!=worlds_.end() && can_edit(it->second);
        };
        if (section=="worlds") {
            Arr worlds;
            std::lock_guard lock(worlds_mutex_);
            for (const auto& [id,world]:worlds_) if (can_edit(world)) worlds.emplace_back(id);
            result.emplace_back(section,Value(std::move(worlds)));
        } else {
            if (key.empty()) return invalid("请选择 world_key");
            if (!visible()) return {403,{},"当前身份不能读取这个世界","forbidden"};
            Value trial;
            auto source=EditableSource(actor,args,trial);
            if (source.status!=200) return source;
            auto local=ComputationLibrary(actor,&source.body,true);
            if (!visible()) return {403,{},"世界授权已改变","forbidden"};
            result.emplace_back("world_key",Value(key));
            result.emplace_back("trial_revision",Value(Str(trial,"revision")));
            result.emplace_back(section,Value(std::move(local)));
        }
    } else if (section=="schema") {
        static const Value definition=authoring_blueprint::Schema();
        if (!field.empty()) {
            if (role && !role->Director() && !role->fields.contains(field)) return {403,{},"请选择本角色负责的字段","forbidden"};
            const auto* schema=FieldSchema(definition,field);
            if (!schema) return invalid("找不到指定的蓝图字段");
            result.emplace_back("field",Value(field));
            result.emplace_back("blueprint_schema",*schema);
        } else result.emplace_back("blueprint_schema",role && !role->Director()?SectionsSchema(*role):definition);
    } else {
        auto page=ComposerInfo(actor,section);
        for (auto& [name,value]:std::get<Obj>(page.data)) result.emplace_back(std::move(name),std::move(value));
    }
    const auto member=std::find_if(result.begin(),result.end(),[&](const auto& pair){return pair.first==section;});
    auto* rows=member!=result.end()?std::get_if<Arr>(&member->second.data):nullptr;
    if (!rows && (Member(args,"limit") || Member(args,"cursor"))) return invalid("仅列表资料可以分页");
    if (rows) {
        u64 limit=32,start=0;
        if (Member(args,"limit") && (!sub_detail::ReadU64Json(args,"limit",limit) || !limit || limit>128))
            return invalid("每次可取 1 至 128 项");
        const auto cursor=Str(args,"cursor");
        if (rows->size()>limit || Member(args,"cursor")) {
            const auto identity=Json(member->second);
            if (identity.empty()) return {413,{},"请按能力分类检索此目录","catalog_limit"};
            const auto tag=Sha256::HashPrefixedHex(Json(Value(Arr{actor.ToValue(),Value(role?role->id:"studio"),
                Value(section),Value(key),Value(Sha256::HashPrefixedHex(identity))})))+"/";
            if (Member(args,"cursor") && (!cursor.starts_with(tag) ||
                !ParseRevisionU64(std::string_view(cursor).substr(tag.size()),start) || !start || start>=rows->size()))
                return {409,{},"分区、授权或资料已变化，请重新读取第一页","catalog_changed"};
            const auto end=(std::min)(rows->size(),static_cast<std::size_t>(start+limit));
            const bool more=end<rows->size();
            rows->resize(end);
            rows->erase(rows->begin(),rows->begin()+static_cast<std::ptrdiff_t>(start));
            if (more) result.emplace_back("next_cursor",Value(tag+std::to_string(end)));
        }
    }
    return {200,Value(std::move(result)),{},{}};
}

void WorldLoomHostApp::RestrictCreationTools(Hooks& hooks,const Role* role) {
    const CommonScope scope{CommonResourceRef{config_.authority,"project","studio"}};
    const auto allowed=[this,scope](const Caller& actor,std::string_view grant) {
        return actor && wb_.Authorization().HasActiveGrant(*actor,grant,scope,CurrentIso8601Utc());
    };
    const auto read=[allowed](const Caller& actor){return allowed(actor,"draft:read") && allowed(actor,"task:manage");};
    const auto submit=[allowed,read](const Caller& actor) {
        return read(actor) && allowed(actor,"world:preview") && allowed(actor,"draft:edit");
    };
    if (role) hooks.channel={};
    hooks.admission=[this,role,allowed](const Caller& caller) -> std::string {
        if (!caller) return role?"该创作入口需要对应角色的凭证":"";
        const auto* bound=PrincipalRole(*caller);
        if (bound==role) return {};
        if (bound) return "该身份的创作入口是 "+bound->Endpoint();
        if (role && allowed(caller,"draft:edit") && allowed(caller,"world:publish") &&
            !wb_.Authorization().ProposalsOnly(*caller)) return {};
        return "该身份不能连接此创作角色";
    };
    hooks.discover=[role,read,submit,base=std::move(hooks.discover)](const Caller& caller,Obj& body,std::string_view now) {
        base(caller,body,now);
        if (!caller || caller->subject.starts_with("player:")) return;
        for (auto& [key,value]:body) {
            auto* rows=std::get_if<Arr>(&value.data);
            if (!rows) continue;
            if (key=="tools") {
                if (role) for (auto& row:*rows) NarrowDescriptor(row,*role);
                AddCreationTools(*rows,role,read(caller),role && !role->Director() && submit(caller),submit(caller));
            } else if (role && key=="serviceProfiles") {
                for (auto& profile:*rows) {
                    auto* raw=Entry(profile,"tools");
                    auto* tools=raw?std::get_if<Arr>(&raw->data):nullptr;
                    if (tools) std::erase_if(*tools,[&](const auto& tool){return !role->Allows(Str(tool,"name"));});
                }
                std::erase_if(*rows,[](const auto& profile) {
                    const auto* raw=Member(profile,"tools");
                    const auto* list=raw?std::get_if<Arr>(&raw->data):nullptr;
                    return !list || list->empty();
                });
            } else if (role && (key=="worldloomTaskTools" || key=="worldloomTaskInputReviews"))
                std::erase_if(*rows,[&](const Value& item){
                    const auto* name=std::get_if<std::string>(&item.data);
                    return !name || !role->Allows(*name);
                });
        }
        if (std::any_of(body.begin(),body.end(),[](const auto& entry){return entry.first=="serverInfo";})) {
            body.emplace_back("worldloomCreationRoles",Directory());
            if (role) {
                body.emplace_back("worldloomCreationRole",Describe(*role));
                body.emplace_back("instructions",Value(role->responsibility));
            }
        }
    };
    hooks.call=[this,role,base=std::move(hooks.call)](const Caller& caller,std::string_view name,const Value& args,
        std::string_view now,Hooks::Cancellation cancel) -> std::optional<Reply> {
        if (!caller || caller->subject.starts_with("player:")) {
            if (role) return Denied();
            return base(caller,name,args,now,std::move(cancel));
        }
        if (role) {
            if (!role->Allows(name)) return Denied();
            if (const auto* commands=role->Commands(name);commands && !commands->contains(Str(args,"op")))
                return Denied();
        }
        if (name==directory) {
            if (const auto* fields=std::get_if<Obj>(&args.data);!fields || !fields->empty())
                return Respond({400,{},"目录不接受额外参数","invalid_arguments"});
            Obj data{{"ok",Value(true)},{"roles",Directory()}};
            if (role) data.emplace_back("role",Describe(*role));
            return Reply{Value(std::move(data)),false};
        }
        if (name==collaborate || name==assemble || (role && name==role->Tool())) {
            if (persistence_failed_.load()) return Respond({503,{},"宿主存储不可用","persistence_failed"});
            ++total_mcp_calls_;
            return Respond(CreationParts(*caller,role,name,args,cancel.get()));
        }
        return base(caller,name,args,now,std::move(cancel));
    };
    hooks.resources=[this,role,read,base=std::move(hooks.resources)](const Caller& caller) {
        auto list=base(caller);
        if (!caller || caller->subject.starts_with("player:")) return list;
        if (role) std::erase_if(list,[&](const auto& entry){return !role->Resource(entry.uri);});
        list.push_back({"worldloom://studio/roles","创作角色","职责、地址与各角色负责的字段",Sha256::HashPrefixedHex(Json(Directory()))});
        if (read(caller)) {
            Arr revisions;
            std::lock_guard lock(planning_mutex_);
            for (const auto& [id,item]:creation_parts_) {
                revisions.emplace_back(id);
                const auto* owner=Find(Str(item,"role"));
                if (owner && (!role || role->Director() || role==owner))
                    list.push_back({"worldloom://part/"+id,Str(item,"title"),std::string(owner->title)+" · "+Str(item,"project_id"),id});
            }
            list.push_back({"worldloom://studio/parts","协作提交","按作品分组的角色提交和版本",Sha256::HashPrefixedHex(Json(Value(std::move(revisions))))});
        }
        return list;
    };
    hooks.lookup=[role,base=std::move(hooks.lookup)](const Caller& caller,std::string_view uri,std::optional<Hooks::Resource>& item){
        if (role && !role->Resource(uri)) {item.reset();return true;}
        return base && base(caller,uri,item);
    };
    hooks.read=[this,role,base=std::move(hooks.read)](const Caller& caller,std::string_view uri)->std::optional<Value>{
        if (role && !role->Resource(uri)) return {};
        if (!caller || caller->subject.starts_with("player:")) return base(caller,uri);
        if (uri=="worldloom://studio/roles") return Directory();
        constexpr std::string_view part_prefix="worldloom://part/";
        if (uri=="worldloom://studio/parts" || uri.starts_with(part_prefix)) {
            Obj req{{"op",Value(uri.starts_with(part_prefix)?"read":"list")}};
            if (uri.starts_with(part_prefix)) req.emplace_back("part_id",Value(std::string(uri.substr(part_prefix.size()))));
            auto value=CreationParts(*caller,role,collaborate,Value(std::move(req)),nullptr);
            if (value.status!=200) return {};
            return std::move(value.body);
        }
        return base(caller,uri);
    };
}
} // namespace worldloom::apps
