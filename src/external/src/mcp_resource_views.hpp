#pragma once

#include <worldloom/external/mcp_bridge_service.hpp>

namespace worldloom::external::mcp_detail {

struct ResourceView {
    std::string_view family, title, purpose, primary, secondary, first_label, second_label;

    [[nodiscard]] std::string Pattern() const {
        std::string text="worldloom://";
        text+=family;
        text+="/{";
        text+=primary;
        if (!secondary.empty()) {
            text+="}/{";
            text+=secondary;
        }
        return text+"}";
    }

    [[nodiscard]] std::string Name() const {
        std::string name="worldloom_";
        name+=family;
        std::replace(name.begin(),name.end(),'-','_');
        return name;
    }
};

inline constexpr ResourceView views[]={
    {"studio","创作工作台","读取作品目录、提议或有权使用的能力。","collection",{},"目录",{}},
    {"draft","作品修订","读取对应草稿的可编辑定义。","draft_id",{},"作品编号",{}},
    {"offer","提议回执","读取提议的来源修订、处理决定及反馈。","offer_id",{},"提议编号",{}},
    {"brief","创作需求","取回委托原文、选择范围、对话与引用的作品修订。","brief_id",{},"需求编号",{}},
    {"trial","试运行","取回创作世界的试运行状态和待应用编辑。","world_key",{},"世界分支",{}},
    {"active-objective","现行目标","取得当前采用的评价标准、确切版本和生效来源。","world_key","objective_id","世界分支","目标标识"},
    {"evaluation","目标评价","按当前视角取得达标情况、实际测量值与时间边界。","world_key","objective_id","世界分支","目标标识"},
    {"objective","世界目标","读取该世界当前身份可用的目标版本、观察视角和完成条件。","world_key","content_id","世界分支","内容标识"},
    {"output","任务交付物","取得已完成任务的命名结果和来源步骤。","task_id","name","任务编号","交付物名称"},
    {"task","协作任务","读取任务计划、请求及当前结果。","task_id",{},"任务编号",{}},
    {"extension","开发任务","读取扩展接口、源码、依赖和构建产物状态。","scope_id","extension_id","作用范围","开发任务编号"},
    {"provider","计算提供者","读取可用的能力契约版本、输入与交付格式。","scope_id","content_id","作用范围","契约标识"},
    {"model-task","模型计算","读取当前身份有权处理的模型任务。","task_id",{},"计算任务编号",{}},
    {"checkpoints","世界历史","取回当前分支可读取的存档边界。","world_key",{},"世界分支",{}},
    {"assignment","队友委托","读取当前队友的未完成目标与逐轮行动回执。","world_key",{},"世界分支",{}},
    {"play","角色观察","以当前玩家身份取得同伴及可见的世界状态。","world_key",{},"世界分支",{}},
    {"control","角色意图","查看控制交接和主体的行动意图。","world_key","actor_id","世界分支","主体编号"},
    {"connection","世界连接","取得连接的当前配置与操作约定。","world_key","connection_id","世界分支","连接编号"},
    {"subscription","应用订阅","读取当前应用的订阅状态。","world_key","subscription_id","世界分支","订阅编号"}
};

class ResourceViews {
    using Value=core::Value;
    using Resource=McpRequestTools::Resource;
    using Parameters=std::map<std::string,std::string,std::less<>>;
    struct Selection {
        const Resource* entry{};
        Parameters ids;
    };
    std::map<std::string_view,std::vector<Selection>> visible_;

    static int Hex(char ch) {
        if (ch>='0' && ch<='9') return ch-'0';
        if (ch>='a' && ch<='f') return ch-'a'+10;
        if (ch>='A' && ch<='F') return ch-'A'+10;
        return -1;
    }
    static bool Decode(std::string_view raw,std::string& out) {
        if (raw.empty() || raw.find('/')!=std::string_view::npos) return false;
        for (std::size_t i=0;i<raw.size();++i) {
            if (raw[i]!='%') {out.push_back(raw[i]);continue;}
            if (i+2>=raw.size()) return false;
            const auto high=Hex(raw[i+1]),low=Hex(raw[i+2]);
            if (high<0 || low<0 || (high==0 && low==0)) return false;
            out.push_back(static_cast<char>(high*16+low));
            i+=2;
        }
        return core::ValidUtf8(out,8192);
    }

    static bool Options(const ResourceView& view,const Value* args,Parameters& out) {
        if (!args) return true;
        const auto* fields=std::get_if<Value::Object>(&args->data);
        if (!fields) return false;
        for (const auto& [key,value]:*fields) {
            if (key.empty() || (key!=view.primary && key!=view.secondary && key!="revision" && key!="note")) return false;
            const auto* text=std::get_if<std::string>(&value.data);
            if (!text || !out.emplace(key,*text).second) return false;
        }
        return true;
    }

    static Value Text(std::string_view text) {return Value(std::string(text));}
    static Value Arg(std::string_view key,std::string_view title,bool required=true) {
        return Value(Value::Object{{"name",Text(key)},{"description",Text(title)},{"required",Value(required)}});
    }

    const ResourceView* Find(std::string_view name,bool uri) const {
        for (const auto& view:views)
            if (visible_.contains(view.family) && (uri?view.Pattern():view.Name())==name) return &view;
        return nullptr;
    }

public:
    explicit ResourceViews(const std::vector<Resource>& catalog) {
        constexpr std::string_view prefix="worldloom://";
        for (const auto& entry:catalog) {
            std::string_view path(entry.uri);
            if (!path.starts_with(prefix)) continue;
            path.remove_prefix(prefix.size());
            const auto end=path.find('/');
            if (end==path.npos) continue;
            const auto family=path.substr(0,end);
            path.remove_prefix(end+1);
            const auto divider=path.find('/');
            for (const auto& view:views) {
                if (family!=view.family || (divider==path.npos)!=view.secondary.empty()) continue;
                Selection item{&entry,{}};
                if (!Decode(path.substr(0,divider),item.ids[std::string(view.primary)])) break;
                if (!view.secondary.empty() && !Decode(path.substr(divider+1),item.ids[std::string(view.secondary)])) break;
                item.ids.emplace("revision",entry.revision);
                visible_[view.family].push_back(std::move(item));
                break;
            }
        }
    }

    [[nodiscard]] std::string Revision() const {
        std::string keys;
        for (const auto& entry:visible_) {keys+=entry.first;keys+='/';}
        return core::Sha256::HashPrefixedHex(keys);
    }
    [[nodiscard]] Value List(bool resources) const {
        Value::Array rows;
        for (const auto& view:views) {
            if (!visible_.contains(view.family)) continue;
            Value::Object row{{"name",resources?Text(view.family):Value(view.Name())},
                {"title",Text(view.title)},{"description",Text(view.purpose)}};
            if (resources) {
                row.emplace_back("uriTemplate",Value(view.Pattern()));
                row.emplace_back("mimeType",Value("application/json"));
            } else {
                Value::Array fields{Arg(view.primary,view.first_label)};
                if (!view.secondary.empty()) fields.push_back(Arg(view.secondary,view.second_label));
                fields.push_back(Arg("revision","只读取这一修订",false));
                fields.push_back(Arg("note","附上本次协作要求的原文",false));
                row.emplace_back("arguments",Value(std::move(fields)));
            }
            rows.emplace_back(std::move(row));
        }
        return Value(Value::Object{{resources?"resourceTemplates":"prompts",Value(std::move(rows))}});
    }

    [[nodiscard]] Value Complete(const Value& id,const Value& params) const {
        const auto* ref=core::Member(params,"ref");
        const auto* arg=core::Member(params,"argument");
        std::string type,target,key,prefix;
        if (!ref || !arg || !core::common_detail::ReadString(*ref,"type",type) ||
            (type!="ref/prompt" && type!="ref/resource") ||
            !core::common_detail::ReadString(*ref,type=="ref/prompt"?"name":"uri",target) ||
            !core::common_detail::ReadString(*arg,"name",key) ||
            !core::common_detail::ReadString(*arg,"value",prefix))
            return MakeJsonRpcError(id,-32602,"Expected a reference and an argument name and prefix");
        const bool uri=type=="ref/resource";
        const auto* view=Find(target,uri);
        if (!view || key.empty() || (key!=view->primary && key!=view->secondary && (uri || (key!="revision" && key!="note"))))
            return MakeJsonRpcError(id,-32602,"Unknown template or argument");
        Parameters supplied;
        if (const auto* context=core::Member(params,"context");context &&
            (!std::holds_alternative<Value::Object>(context->data) || !Options(*view,core::Member(*context,"arguments"),supplied)))
            return MakeJsonRpcError(id,-32602,"Invalid argument context");
        std::set<std::string> choices;
        for (const auto& row:visible_.at(view->family)) {
            const auto option=row.ids.find(key);
            if (option==row.ids.end() || option->second.empty() || !option->second.starts_with(prefix)) continue;
            const bool matches=std::all_of(supplied.begin(),supplied.end(),[&](const auto& field) {
                if (field.first==key || field.first=="note" || field.second.empty()) return true;
                const auto other=row.ids.find(field.first);
                return other!=row.ids.end() && other->second==field.second;
            });
            if (matches) choices.insert(option->second);
        }
        Value::Array suggestions;
        for (const auto& choice:choices) {
            if (suggestions.size()==100) break;
            suggestions.emplace_back(choice);
        }
        Value::Object answer{{"hasMore",Value(suggestions.size()<choices.size())},
            {"total",MakeIntDecimalValue(static_cast<std::int64_t>(choices.size()))},{"values",Value(std::move(suggestions))}};
        return MakeJsonRpcResult(id,Value(Value::Object{{"completion",Value(std::move(answer))}}));
    }

    [[nodiscard]] Value Get(const Value& id,const Value& params,const McpRequestTools::Caller& caller,
                            const McpRequestTools& tools) const {
        std::string name;
        if (!core::common_detail::ReadString(params,"name",name)) return MakeJsonRpcError(id,-32602,"Name required");
        const auto* view=Find(name,false);
        Parameters args;
        if (!view || !Options(*view,core::Member(params,"arguments"),args) || !args.contains(view->primary) ||
            (!view->secondary.empty() && !args.contains(view->secondary)))
            return MakeJsonRpcError(id,-32602,"Unknown context or missing arguments");
        for (const auto& row:visible_.at(view->family)) {
            if (!std::all_of(row.ids.begin(),row.ids.end(),[&](const auto& item) {
                return (item.first=="revision" && !args.contains("revision")) || args.at(item.first)==item.second;
            })) continue;
            const auto& entry=*row.entry;
            auto value=tools.read(caller,entry.uri);
            if (!value) break;
            if (args.contains("revision")) {
                const auto now=tools.resources(caller);
                if (std::none_of(now.begin(),now.end(),[&](const auto& r) {
                    return r.uri==entry.uri && r.revision==entry.revision;
                })) break;
            }
            auto text=EncodeResultJson(*value);
            if (text.empty()) return MakeJsonRpcError(id,-32603,"Resource exceeds the JSON document limit");
            Value::Object embedded{{"uri",Value(entry.uri)},{"mimeType",Value("application/json")},{"text",Value(std::move(text))}};
            Value::Array messages;
            const auto add=[&](Value::Object content) {
                messages.emplace_back(Value::Object{{"role",Value("user")},{"content",Value(std::move(content))}});
            };
            if (args.contains("note") && !args.at("note").empty())
                add({{"type",Value("text")},{"text",Value(args.at("note"))}});
            add({{"type",Value("resource")},{"resource",Value(std::move(embedded))}});
            return MakeJsonRpcResult(id,Value(Value::Object{{"description",Value(entry.name)},
                {"messages",Value(std::move(messages))},{"_meta",Value(Value::Object{{"worldloom/revision",Value(entry.revision)}})}}));
        }
        return MakeJsonRpcError(id,-32002,"Requested context unavailable or revised");
    }
};

} // namespace worldloom::external::mcp_detail
