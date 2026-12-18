#include "../worldloom-runtime/execution_bindings.hpp"
#include "graphic_library.hpp"
#include "graph_library.hpp"
#include "authoring_blueprint.hpp"
#include "authoring_package.hpp"
#include "authoring_schema.hpp"
#include "../worldloom-runtime/calculation_registry.hpp"
#include "../worldloom-runtime/model_contract.hpp"
#include "authoring_pipeline.hpp"
#include "authoring_plan.hpp"
#include "authoring_source.hpp"
#include "studio_support.hpp"
#include "authoring_trial.hpp"
#include "world_reads.hpp"

#include <worldloom/core/sha256.hpp>
#include <worldloom/core/json_schema.hpp>

#include <algorithm>
#include <utility>

namespace worldloom::apps {
namespace {

using namespace core;
using namespace kernel;
using namespace package;
using authoring::TrialResult;

using namespace authoring_schema;
using sub_detail::DecU64;
using sub_detail::ReadU64Json;

TrialResult Reject(int status, std::string error, std::string code = "invalid_proposal") {
    return {status, {}, std::move(error), std::move(code)};
}

TrialResult Success(Value result) {
    return {200, std::move(result), {}, {}};
}

const Value::Array& Rows(const Value& parent,std::string_view key) {
    static const Value::Array empty;
    const auto* value=Member(parent,key);
    const auto* rows=value ? std::get_if<Value::Array>(&value->data) : nullptr;
    return rows ? *rows : empty;
}

// Version references are expanded once, before computing the preview identity.
// All subsequent operations use the self-contained definition returned to the author.
bool ExpandLibrary(Value& proposal,const auto& library,std::string& error) {
    std::optional<Value::Array> available;
    package::native::Dependencies selected;
    if (!package::native::Local()->Resolve(proposal,selected,error)) return false;
    const auto process=[&](Value& graph,bool semantic) {
        auto* parts=std::get_if<Value::Object>(&graph.data);
        if (!parts) {error="计算定义需要对象";return false;}
        for (auto& [key,value]:*parts) {
            if (key!="models") continue;
            auto* models=std::get_if<Value::Array>(&value.data);
            if (!models) {error="模型需要列表";return false;}
            for (auto& model:*models) {
                if (!authoring::ResolveDefinition(model,[&](std::string_view id)->const Value* {
                    if (!available) available=library();
                    const auto found=std::find_if(available->begin(),available->end(),[&](const Value& entry){
                        return Str(entry,"content_id")==id && computation::AcceptsDependencies(entry,selected) &&
                            (semantic || Str(entry,"level")!="L4_CORE_SEMANTICS");
                    });
                    return found==available->end() ? nullptr : Member(*found,"model");
                },error)) return false;
            }
        }
        return true;
    };
    const auto expand=[&](auto&& self,Value& section,unsigned depth)->bool {
        auto* fields=std::get_if<Value::Object>(&section.data);
        if (!fields) {error="提案、行动与对象变化需要对象定义";return false;}
        for (auto& [key,value]:*fields) {
            if ((key=="actions" && depth==0) || (key=="population" && depth<2)) {
                auto* items=std::get_if<Value::Array>(&value.data);
                if (!items) {error="行动与对象变化需要列表";return false;}
                for (auto& item:*items) if (!self(self,item,key=="actions" ? 1u : 2u)) return false;
            } else if ((key=="computation" || (key=="semantics" && !depth)) && !process(value,key=="semantics")) return false;
        }
        return true;
    };
    return expand(expand,proposal,0u);
}

std::optional<Value> ContractCases(const ExtensionTaskRecord& task,bool internal) {
    if (task.test_inputs.empty() || task.test_inputs.size()>256) return std::nullopt;
    Value::Array tests;
    for (const auto& item:task.test_inputs) {
        const auto& args=Rows(item,internal && !task.dependencies.empty() ? "artifact_args" : "args");
        i64 expected{};
        if (args.size()!=(internal ? task.inputs : task.ports).size() ||
            !sub_detail::ReadI64Json(item,"expected",expected) || !std::in_range<i32>(expected)) return std::nullopt;
        Value::Array parameters;
        for (const auto& value:args) {
            i64 argument{};
            if (!sub_detail::ReadI64Json(Value(Value::Object{{"v",value}}),"v",argument) ||
                !std::in_range<i32>(argument)) return std::nullopt;
            parameters.push_back(DecI64(argument));
        }
        tests.emplace_back(Value::Object{{"args",Value(std::move(parameters))},{"expected",DecI64(expected)}});
    }
    return Value(std::move(tests));
}

std::string ModelDescription(const ExtensionTaskRecord& task) {
    return task.description.empty() ? task.capability_id : task.description;
}

std::optional<Value> RegisteredFunction(const ExtensionTaskRecord& task) {
    computation::ModelVersion version;
    if (!version.Read(Value(task.model_version))) return std::nullopt;
    if (task.toolchain=="worldloom_scalar") {
        Value source;
        JsonLimits limits;
        limits.max_bytes=1048576;
        limits.max_nodes=65536;
        limits.max_string_bytes=1048576;
        if (ParseJson(task.source_code,source,nullptr,limits)!=JsonError::NONE) return {};
        const auto profile=Str(source,"profile");
        if (profile!="typed" && profile!="conversion" && profile!="response" && profile!="composition" && profile!="distribution") return {};
        auto* body=std::get_if<Value::Object>(&source.data);
        if (!body) return {};
        for (const auto& [key,value]:*body) {
            (void)value;
            if (key!="profile" && key!="contract" && key!="conversion" && key!="expression" && key!="response" && key!="distribution" && key!="nodes" && key!="output") return {};
        }
        body->emplace_back("id",Value(task.capability_id));
        body->emplace_back("version",version.ToValue());
        body->emplace_back("description",Value(ModelDescription(task)));
        body->emplace_back("inputs",core::op_detail::ToStringArray(task.inputs));
        body->emplace_back("tests",Value(Value::Array{}));
        return source;
    }
    if (task.artifact_format=="native_shared" || task.artifact_format=="worker_exe") {
        const auto handle=package::InstalledCalculation::Find(task.execution_key);
        if (!handle || handle->Artifact()!=task.built_artifact_content_id) return {};
        const auto name=task.dependencies.empty()?task.capability_id:"function."+handle->Binding().substr(7);
        return Value(Value::Object{{"id",Value(name)},{"version",version.ToValue()},
            {"description",Value(ModelDescription(task))},{"profile",Value("registered_i64")},
            {"artifact",Value(handle->Artifact())},{"binding",Value(handle->Binding())},
            {"inputs",Value(handle->Ports())},{"tests",Value(Value::Array{})}});
    }
    if (task.source_code.size()>16384) return std::nullopt;
    const auto built=ExtensionWasmCompiler::CompileToWasm(task.source_code);
    if (!built.ok || ext_detail::EncodeHexBytes(built.wasm_bytes)!=task.compiled_wasm_hex) return std::nullopt;
    auto tests=ContractCases(task,true);
    if (!tests) return std::nullopt;
    const auto id=task.dependencies.empty() ? task.capability_id :
        "function."+core::Sha256::HashPrefixedHex(task.built_artifact_content_id).substr(7);
    return Value(Value::Object{{"id",Value(id)},{"version",version.ToValue()},
        {"description",Value(ModelDescription(task))},{"profile",Value("wasm_c_subset")},
        {"source",Value(task.source_code)},{"entry",Value(task.entry)},
        {"inputs",core::op_detail::ToStringArray(task.inputs)},{"tests",std::move(*tests)}});
}

class ModelLibrary {
    std::map<CommonVersionRef,const ExtensionTaskRecord*> catalog_;
public:
    explicit ModelLibrary(const std::vector<ExtensionTaskRecord>& tasks) {
        for (const auto& task:tasks) catalog_.emplace(*task.built_artifact_ref,&task);
    }
    std::optional<Value> Expand(const ExtensionTaskRecord& root) {
        ExtensionFlow flow;
        std::string reason;
        if (!flow.Bind(root,[&](const CommonVersionRef& ref) {
            const auto found=catalog_.find(ref);
            return found==catalog_.end() ? nullptr : found->second;
        },reason) || flow.ports!=root.ports) return std::nullopt;
        return Definition(flow);
    }
    static std::optional<Value> Definition(const ExtensionFlow& flow) {
        if (flow.nodes.empty()) return std::nullopt;
        const auto& root=*flow.nodes.back().task;
        const auto label=[](std::size_t index) {return "invoke"+std::to_string(index+1);};
        Value::Array nodes;
        for (const auto& call:flow.nodes) {
            const auto& task=*call.task;
            auto function=RegisteredFunction(task);
            if (!function || flow.nodes.size()==1) return function;
            Value::Object arguments;
            for (const auto& src:call.arguments) {
                const auto& name=task.inputs.at(arguments.size());
                arguments.emplace_back(name,Value(Value::Object{
                    {src.external ? "input" : "node",Value(src.external ? flow.ports.at(src.index) : label(src.index))}}));
            }
            nodes.emplace_back(Value::Object{{"id",Value(label(nodes.size()))},{"model",std::move(*function)},
                {"arguments",Value(std::move(arguments))}});
        }
        computation::ModelVersion version;
        auto cases=root.toolchain=="worldloom_scalar" || std::any_of(flow.nodes.begin(),flow.nodes.end(),[](const auto& item){
            return item.task->artifact_format=="native_shared" || item.task->artifact_format=="worker_exe";
        })?std::optional<Value>(Value(Value::Array{})):ContractCases(root,false);
        if (!cases || !version.Read(Value(root.model_version))) return std::nullopt;
        Value assembled(Value::Object{{"id",Value(root.capability_id)},{"version",version.ToValue()},
            {"description",Value(ModelDescription(root))},{"profile",Value("composition")},
            {"inputs",core::op_detail::ToStringArray(flow.ports)},{"output",Value(label(nodes.size()-1))},
            {"nodes",Value(std::move(nodes))},{"tests",std::move(*cases)}});
        std::string issue;
        if (!computation::ModelContract::Compose(assembled,issue)) return std::nullopt;
        return assembled;
    }
};

} // namespace

bool WorldLoomHostApp::BuildScalar(const package::ExtensionFlow& graph,package::CompiledScalar& output,std::string& diagnostic) {
    auto definition=ModelLibrary::Definition(graph);
    if (!definition) {
        diagnostic="请提供计算主体，包含 profile 和对应的 expression、conversion、response、distribution 或 nodes 与 output，可附 contract。依赖需要可交付的确切版本。";
        return false;
    }
    return computation::CompileScalar(*definition,output.evaluate,output.content_id,diagnostic);
}

std::vector<core::CommonVersionRef> WorldLoomHostApp::BlueprintArtifacts(const Value& content) const {
    const auto sources=ext_wb_.RegisteredModelSources();
    if (sources.empty()) return {};
    ModelLibrary compiler(sources);
    std::map<CommonVersionRef,const ExtensionTaskRecord*> index;
    std::map<std::string,CommonVersionRef> candidates;
    for (const auto& source:sources) {
        const auto& artifact=*source.built_artifact_ref;
        index.emplace(artifact,&source);
        std::string id;
        const auto item=compiler.Expand(source);
        if (item && ComputeValueContentId(*item,id)) candidates.emplace(std::move(id),artifact);
    }
    std::set<CommonVersionRef> pinned;
    const auto append=[&](auto&& self,const CommonVersionRef& ref)->void {
        if (!pinned.insert(ref).second) return;
        const auto found=index.find(ref);
        if (found!=index.end()) for (const auto& dep:found->second->dependencies) self(self,dep.reference);
    };
    const auto inspect=[&](auto&& self,const Value& definition,unsigned depth)->void {
        if (depth>8) return;
        std::string id;
        if (!ComputeValueContentId(definition,id)) return;
        if (Str(definition,"profile")=="registered_i64") {
            const auto key=Str(definition,"artifact");
            for (const auto& [ref,_]:index) if (ref.content_id==key) append(append,ref);
        }
        const auto match=candidates.find(id);
        if (match!=candidates.end()) append(append,match->second);
        for (const auto& node:Rows(definition,"nodes"))
            if (const auto* model=Member(node,"model")) self(self,*model,depth+1);
    };
    const auto inspect_graph=[&](const Value* graph) {
        if (graph) for (const auto& model:Rows(*graph,"models")) inspect(inspect,model,0);
    };
    inspect_graph(Member(content,"semantics"));
    for (const auto& rule:Rows(content,"rules")) {
        inspect_graph(Member(rule,"computation"));
        for (const auto& change:Rows(rule,"population")) inspect_graph(Member(change,"computation"));
    }
    return {pinned.begin(),pinned.end()};
}

core::Value WorldLoomHostApp::ProjectList() const {
    Value::Array projects;
    const auto workbench=wb_.InspectWorkbenchState();
    const auto* drafts=Member(workbench,"drafts");
    const auto* rows=drafts ? std::get_if<Value::Array>(&drafts->data) : nullptr;
    if (rows) for (const auto& row:*rows) {
        const auto* draft=Member(row,"draft");
        const auto* content=Member(row,"content");
        const auto* body=content ? Member(*content,"value") : nullptr;
        if (!draft || !body || Member(*body,"instance_edits")) continue;
        Value::Object project{{"draft",*draft},{"title",Value(Str(*body,"title"))}};
        CommonSnapshotRef version;
        if (CommonSnapshotRef::FromValue(*draft,version)) {
            const auto origin=wb_.DraftOrigin(version.resource);
            if (origin) project.emplace_back("origin",origin->ToValue());
        }
        projects.emplace_back(std::move(project));
    }
    return Value(std::move(projects));
}

Value::Array WorldLoomHostApp::GraphAssets(const CommonPrincipalRef& actor) {
    const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
    const auto now=CurrentIso8601Utc();
    if (!wb_.Authorization().HasActiveGrant(actor,"draft:read",project,now) ||
        !wb_.Authorization().HasActiveGrant(actor,"capability:list",project,now)) return {};
    return authoring::GraphLibrary::Collect(wb_.InspectWorkbenchState());
}

Value::Array WorldLoomHostApp::GraphicAssets(const CommonPrincipalRef& actor) {
    const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
    const auto now=CurrentIso8601Utc();
    if (!wb_.Authorization().HasActiveGrant(actor,"draft:read",project,now) ||
        !wb_.Authorization().HasActiveGrant(actor,"capability:list",project,now)) return {};
    return authoring::GraphicLibrary::FromDrafts(wb_.InspectWorkbenchState());
}

Value::Array WorldLoomHostApp::ComputationLibrary(const CommonPrincipalRef& actor,const Value* instance,bool instance_only) {
    const CommonScope scope{CommonResourceRef{config_.authority,"project","studio"}};
    Value::Array library;
    std::set<std::string> seen,semantic_seen;
    if (!instance_only) {
        library=computation::InstalledProviders();
        for (const auto& entry:library) seen.insert(Str(entry,"content_id"));
    }
    const auto now=CurrentIso8601Utc();
    const bool can_read_projects=!instance_only && wb_.Authorization().HasActiveGrant(actor,"draft:read",scope,now);
    if (can_read_projects && wb_.Authorization().HasActiveGrant(actor,"capability:list",scope,now)) {
        const auto tasks=ext_wb_.RegisteredModelSources();
        ModelLibrary registered(tasks);
        for (const auto& task:tasks) {
            auto model=registered.Expand(task);
            std::string id,error;
            if (!model || !computation::CheckModel(*model,id,error) ||
                !(task.extension_level=="L4_CORE_SEMANTICS" ? semantic_seen : seen).insert(id).second) continue;
            library.emplace_back(Value::Object{{"model",std::move(*model)},{"content_id",Value(id)},
                {"project",Value("已登记扩展")},{"level",Value(task.extension_level)},{"artifact",task.built_artifact_ref->ToValue()},
                {"format",Value(task.artifact_format)}});
        }
    }
    const auto expand=[&](auto&& self,const Value& host,bool semantic,const std::string& project,
                          const std::string& parent,unsigned depth)->void {
        if (depth>=8 || Str(host,"profile")!="composition") return;
        for (const auto& node:Rows(host,"nodes")) {
            const auto* child=Member(node,"model");
            if (!child) continue;
            std::string id,error;
            if (!computation::CheckModel(*child,id,error) || seen.contains(id) ||
                !(semantic?semantic_seen:seen).insert(id).second) continue;
            Value::Object entry{{"model",*child},{"content_id",Value(id)},{"project",Value(project)},
                {"parent_content_id",Value(parent)},{"node",Value(Str(node,"id"))}};
            if (const auto* context=package::native::Scope::Current()) computation::IncludeDependencies(entry,*child,*context);
            if (semantic) entry.emplace_back("level",Value("L4_CORE_SEMANTICS"));
            library.emplace_back(std::move(entry));
            self(self,*child,semantic,project,id,depth+1);
        }
    };
    const auto extract=[&](const Value* body,bool local) {
        if (!body || Member(*body,"instance_edits")) return;
        package::native::Dependencies work;
        std::string load_error;
        if (!package_loader_.Extensions()->Resolve(*body,work,load_error,false)) return;
        const package::native::Scope binding(work);
        const auto caption=(local?"当前世界 · ":"")+Str(*body,"title");
        const auto include=[&](const std::vector<const Value*>& graphs,const Value::Array& pins,bool semantics) {
            std::size_t count=0;
            for (const auto* graph:graphs) if (graph) count+=Rows(*graph,"models").size();
            if (pins.size()!=count) return;
            std::size_t at=0;
            for (const auto* graph:graphs) if (graph) for (const auto& model:Rows(*graph,"models")) {
                const auto* pin=std::get_if<std::string>(&pins[at++].data);
                if (!pin || seen.contains(*pin) || (semantics && semantic_seen.contains(*pin))) continue;
                // This index lists immutable pins. Compilation binds the exact
                // provider when the author actually selects a definition.
                const auto& id=*pin;
                (semantics ? semantic_seen : seen).insert(id);
                Value::Object entry{{"model",model},{"content_id",Value(id)},{"project",Value(caption)}};
                computation::IncludeDependencies(entry,model,work);
                if (semantics) entry.emplace_back("level",Value("L4_CORE_SEMANTICS"));
                library.emplace_back(std::move(entry));
                expand(expand,model,semantics,caption,id,0);
            }
        };
        include({Member(*body,"semantics")},Rows(*body,"semantics_lock"),true);
        for (const auto& rule:Rows(*body,"rules")) {
            include({Member(rule,"computation")},Rows(rule,"model_lock"),false);
            std::vector<const Value*> graphs;
            for (const auto& change:Rows(rule,"population")) graphs.push_back(Member(change,"computation"));
            include(graphs,Rows(rule,"population_lock"),false);
        }
    };
    if (instance) extract(instance,true);
    if (can_read_projects) {
        const auto state=wb_.InspectWorkbenchState();
        for (const auto& row:Rows(state,"drafts")) {
            const auto* content=Member(row,"content");
            if (content) extract(Member(*content,"value"),false);
        }
    }
    for (auto& item:library) {
        const auto* definition=Member(item,"model");
        computation::ExecutionBindings bound;
        if (!definition || !bound.Include(*definition)) continue;
        auto& data=std::get<Value::Object>(item.data);
        data.emplace_back("platform",Value(bound.artifacts.empty()?"portable":package::PackageExecutionPlatform()));
        if (!bound.artifacts.empty()) data.emplace_back("execution_bindings",bound.Describe());
    }
    return library;
}

core::CommonToolResult WorldLoomHostApp::Capabilities(const CommonPrincipalRef& actor,
        const CommonRequestContext& request,const Value& input,std::string_view now) {
    const auto deny=[](std::string message,ServiceErrorCode code=ServiceErrorCode::WL_SCHEMA_INVALID) {
        CommonToolResult result;
        result.error=CommonServiceError::Make(code,"read",std::move(message));
        return result;
    };
    const auto& scope=request.scope;
    const auto allowed=[&](std::string_view permission) {
        return wb_.Authorization().HasActiveGrant(actor,permission,scope,now);
    };
    if (!allowed("capability:list")) return deny("无权读取能力目录",ServiceErrorCode::WL_AUTH_DENIED);
    std::vector<std::string> filters,ports;
    u64 limit=64;
    if ((Member(input,"limit") && (!ReadU64Json(input,"limit",limit) || !limit || limit>256)) ||
        (Member(input,"categories") && !op_detail::ReadStringArray(input,"categories",filters)) ||
        (Member(input,"ports") && !op_detail::ReadStringArray(input,"ports",ports)))
        return deny("请按类别与端口名称列表筛选，每页 1 至 256 个条目");
    bool definitions{};
    if (Member(input,"include_model") && (!common_detail::ReadBool(input,"include_model",definitions) ||
        (definitions && (!allowed("draft:read") || limit>16)))) return deny("读取模型正文需要草稿读取权限，每页最多 16 项");
    const auto capability=Str(input,"capability_id"),release=Str(input,"version");
    const auto content=Str(input,"content_id"),availability=Str(input,"availability");
    const auto accepts=[&](std::string_view category) {
        return filters.empty() || std::find(filters.begin(),filters.end(),category)!=filters.end();
    };
    const auto envelope=[&](std::string_view cursor) {
        Value::Object query{{"limit",DecU64(256)}};
        if (!cursor.empty()) query.emplace_back("cursor",Value(std::string(cursor)));
        return Value(Value::Object{{"contract_version",Value("1")},{"context",request.ToValue()},{"input",Value(std::move(query))}});
    };
    std::vector<CommonCapabilityDescriptor> candidates;
    CommonCapabilityPage page;
    std::string cursor;
    do {
        const auto base=wb_.InvokeToolValue("worldloom_list_capabilities",envelope(cursor),actor,now);
        if (!base.Succeeded() || !base.data) return base;
        CommonCapabilityPage group;
        if (!CommonCapabilityPage::FromValue(base.data->value,group))
            return deny("无法读取目录版本",ServiceErrorCode::WL_EXECUTION_FAILED);
        if (!cursor.empty() && page.catalog!=group.catalog)
            return deny("能力目录有新版本，请重新读取",ServiceErrorCode::WL_REVISION_CONFLICT);
        page.catalog=group.catalog;
        candidates.insert(candidates.end(),group.entries.begin(),group.entries.end());
        cursor=group.next_cursor.value_or("");
    } while (!cursor.empty());
    const auto typed=wb_.SchemaRefFor("TypedValue"),identifier=wb_.SchemaRefFor("Identifier");
    const auto problem=wb_.SchemaRefFor("ServiceError");
    const auto add=[&](std::string category,std::string id,std::string version,std::string digest,
                       std::string stage,Value details,std::vector<CommonDependency> dependencies={}) {
        if (!accepts(category) || id.empty() || version.empty()) return;
        if (digest.empty() && !ComputeValueContentId(details,digest)) return;
        CommonCapabilityDescriptor entry;
        entry.reference={{config_.authority,"capability",std::move(id)},std::move(version),std::move(digest)};
        entry.input_schema=typed;
        entry.output_schema=typed;
        entry.error_schema=problem;
        entry.execution={identifier,Value(std::move(category))};
        entry.combination={typed,std::move(details)};
        entry.retention={identifier,Value(stage=="adopted"?"world":stage=="draft"?"draft":"catalog")};
        entry.validation={identifier,Value(stage)};
        entry.availability=std::move(stage);
        entry.compatible_profiles={request.service_profile};
        entry.dependencies=std::move(dependencies);
        candidates.push_back(std::move(entry));
    };
    const auto model=[&](const Value& definition,std::string digest,std::string stage,std::string category,
                         Value::Object metadata) {
        if (!accepts(category)) return;
        computation::ModelVersion revision;
        const auto* version=Member(definition,"version");
        if (!version || !revision.Read(*version)) return;
        auto profile=Str(definition,"profile");
        if (profile.empty()) profile=Member(definition,"provider")?"provider":"i32";
        if (definitions && (content.empty() || content==digest)) metadata.emplace_back("model_spec",definition);
        metadata.emplace_back("profile",Value(profile));
        metadata.emplace_back("description",Value(Str(definition,"description")));
        metadata.emplace_back("inputs",Value(Rows(definition,"inputs")));
        if (const auto* signature=Member(definition,"contract")) metadata.emplace_back("contract",*signature);
        metadata.emplace_back("tool",Value("worldloom_authoring_compose"));
        if (const auto* data=Member(definition,"response")) metadata.emplace_back("family",Value(Str(*data,"family")));
        if (const auto* data=Member(definition,"distribution")) {
            metadata.emplace_back("family",Value(Str(*data,"kind")));
            metadata.emplace_back("stream",Value(Str(*data,"stream")));
        }
        std::vector<CommonDependency> dependencies;
        for (const auto& step:Rows(definition,"nodes")) {
            const auto* child=Member(step,"model");
            const auto* number=child?Member(*child,"version"):nullptr;
            computation::ModelVersion child_version;
            std::string key,diagnostic;
            if (!number || !child_version.Read(*number) || !computation::CheckModel(*child,key,diagnostic)) continue;
            dependencies.push_back({Str(step,"id"),{{config_.authority,"capability",Str(*child,"id")},child_version.Label(),key}});
        }
        add(std::move(category),Str(definition,"id"),revision.Label(),std::move(digest),std::move(stage),
            Value(std::move(metadata)),std::move(dependencies));
    };
    if (accepts("model") || accepts("semantics")) {
        const auto library=ComputationLibrary(actor);
        for (const auto& item:library) {
            const auto* definition=Member(item,"model");
            if (!definition) continue;
            const auto source=Str(item,"project");
            Value::Object metadata{{"project",Value(source)}};
            if (const auto* artifact=Member(item,"artifact")) metadata.emplace_back("artifact",*artifact);
            if (const auto* platform=Member(item,"platform")) metadata.emplace_back("platform",*platform);
            if (const auto* bindings=Member(item,"execution_bindings")) metadata.emplace_back("execution_bindings",*bindings);
            if (const auto* format=Member(item,"format")) metadata.emplace_back("format",*format);
            if (const auto* declared=Member(item,"native_extensions")) metadata.emplace_back("native_extensions",*declared);
            model(*definition,Str(item,"content_id"),Member(item,"artifact") || Member(item,"native_extensions")?"registered":"draft",
                Str(item,"level")=="L4_CORE_SEMANTICS"?"semantics":"model",std::move(metadata));
        }
    }
    if (accepts("graph") && allowed("draft:read")) {
        for (auto& asset:GraphAssets(actor)) {
            const auto digest=Str(asset,"content_id");
            if (!definitions) std::erase_if(std::get<Value::Object>(asset.data),[](const auto& field) {
                return field.first=="graph";
            });
            add("graph","graph."+digest.substr(7,24),"1.0.0",digest,"draft",std::move(asset));
        }
    }
    if (accepts("presentation") && allowed("draft:read")) {
        for (auto& panel:GraphicAssets(actor)) {
            const auto digest=Str(panel,"content_id");
            if (!definitions) std::erase_if(std::get<Value::Object>(panel.data),[](const auto& item) {
                return item.first=="graphics";
            });
            add("presentation","graphics."+digest.substr(7,24),"1.0.0",digest,"draft",std::move(panel));
        }
    }
    if (accepts("class") && allowed("definition:read")) {
        const auto classes=ext_wb_.ClassVersions();
        for (const auto& row:std::get<Value::Array>(classes.data)) {
            const auto* ref=Member(row,"reference");
            if (!ref) continue;
            const auto* resource=Member(*ref,"resource");
            add("class",resource?Str(*resource,"id"):Str(row,"class_name"),Str(*ref,"version"),Str(*ref,"content_id"),
                "registered",Value(Value::Object{{"reference",*ref},{"title",Value(Str(row,"class_name"))},
                    {"tool",Value("worldloom_get_class_revision")}}));
        }
    }
    if (accepts("package") && allowed("draft:read")) (void)package_loader_.Discover(config_.packages_dir);
    if (accepts("package") && allowed("draft:read")) for (const auto* pkg:package_loader_.ListPackages()) {
        if (!pkg || !authoring_package::Supported(*pkg)) continue;
        add("package",pkg->package_id,pkg->version_text,pkg->content_digest,"registered",
            Value(Value::Object{{"title",Value(pkg->display_name)},{"dimensions",DecI64(pkg->dimensions)},
                {"parameters",pkg->instantiation_params_schema},{"tool",Value("worldloom_authoring_compose")}}));
    }
    for (const bool extensions:{false,true}) {
        if (extensions ? (!accepts("extension") || !allowed("extension:develop")) :
            (!accepts("provider") || !(allowed("model_task:claim") || allowed("model_task:request") || allowed("model:register")))) continue;
        const auto tool=extensions?"worldloom_list_extensions":"worldloom_list_provider_contracts";
        do {
            const auto listed=ext_wb_.InvokeToolValue(tool,envelope(cursor),actor,now);
            if (!listed.Succeeded() || !listed.data) return listed;
            for (const auto& row:Rows(listed.data->value,"items")) {
                if (extensions) {
                    add("extension",Str(row,"capability_id"),Str(row,"version"),"",Str(row,"status"),row);
                } else {
                    CommonVersionRef model_ref;
                    bool enabled=false;
                    if (common_detail::ReadStruct(row,"model_ref",model_ref) && common_detail::ReadBool(row,"enabled",enabled))
                        add("provider",model_ref.resource.id,model_ref.version,model_ref.content_id,enabled?"registered":"disabled",row);
                }
            }
            cursor=Str(listed.data->value,"next_cursor");
        } while (!cursor.empty());
    }
    if (scope.instance && scope.world && scope.branch) {
        const auto key=ScopedWorldKey(config_.authority,*scope.world,scope);
        std::lock_guard guard(worlds_mutex_);
        if (!key || !worlds_.contains(*key) || !CanAccessHostedWorld(actor,worlds_.at(*key),"world:query"))
            return deny("当前身份无法查看该实例",ServiceErrorCode::WL_AUTH_DENIED);
        const auto& world=worlds_.at(*key);
        const auto* runtime=world.ActiveRuntime();
        if (!runtime) return deny("实例没有运行边界",ServiceErrorCode::WL_REVISION_CONFLICT);
        const bool author=CanAccessHostedWorld(actor,world,"draft:edit");
        const auto version=std::to_string(runtime->GetDefinitionVersion());
        const auto* role=author?nullptr:blueprint_play::ObserverRole(world,actor);
        const auto snapshot=runtime->Snapshot();
        const blueprint_play::Perception sight(world,snapshot,role);
        const auto adopted=[&](std::string category,std::string id,Value data) {
            if (!accepts(category)) return;
            Value::Object fields{{"world_key",Value(*key)},{"description",Value(id)},{"definition",std::move(data)}};
            add(std::move(category),std::move(id),version,"","adopted",Value(std::move(fields)));
        };
        for (const auto& [n,field]:world.field_defs) {
            if (author || (field.visibility=="public" && sight.Field(n))) adopted("property",field.name,field.ToValue());
        }
        if (author) {
            for (const auto& [_,entry]:world.categories) adopted("category",entry.id,entry.ToValue());
            for (const auto& [_,entry]:world.relation_types) adopted("relation",entry.name,entry.ToValue());
            for (const auto& entry:world.views) adopted("view",Str(entry,"id"),entry);
            if (world.gameplay) for (const auto& entry:Rows(world.gameplay->source,"roles"))
                adopted("role",Str(entry,"id"),entry);
            const auto list_models=[&](const Value& owner,std::string_view member,std::string_view pins,std::string type) {
                const auto* graph=Member(owner,member);
                if (!graph) return;
                const auto& versions=Rows(owner,pins);
                const auto& data=Rows(*graph,"models");
                if (versions.size()!=data.size()) return;
                for (std::size_t i=0;i<versions.size();++i) {
                    const auto* hash=std::get_if<std::string>(&versions[i].data);
                    if (hash) model(data[i],*hash,"adopted",type,Value::Object{{"world_key",Value(*key)}});
                }
            };
            if (world.rule_bridge) {
                Value::Object meaning;
                world.rule_bridge->SaveSemantics(meaning);
                list_models(Value(std::move(meaning)),"semantics","semantics_lock","semantics");
            }
            for (const auto& rule:world.rules) {
                if (rule.rule_id==AuthorMutationRule) continue;
                const auto row=rule.ToValue();
                const auto name=rule.title.empty()?rule.name:rule.title;
                Value::Object properties{{"name",Value(name)},{"rule_id",DecU64(rule.rule_id)},{"mode",Value(rule.mode)},
                    {"requires_target",Value(blueprint_play::UsesTarget(rule))},{"parameter",Value(blueprint_play::NeedsParameter(rule))}};
                if (!rule.arguments.Empty()) properties.emplace_back("arguments",rule.arguments.Describe());
                if (rule.Timed()) properties.emplace_back("duration",DecI64(rule.duration));
                if (rule.interval_ms) properties.emplace_back("interval_ms",DecU64(rule.interval_ms));
                if (rule.IsAdvance() && rule.timeline) properties.emplace_back("time_domains",rule.timeline->Definition());
                adopted(rule.IsAdvance()?"time":"rule",name,Value(std::move(properties)));
                list_models(row,"computation","model_lock","model");
                const auto& pinned=Rows(row,"population_lock");
                std::size_t at=0;
                for (const auto& change:Rows(row,"population")) {
                    const auto* graph=Member(change,"computation");
                    if (!graph) continue;
                    for (const auto& definition:Rows(*graph,"models")) {
                        if (at>=pinned.size()) break;
                        if (const auto* pin=std::get_if<std::string>(&pinned[at++].data))
                            model(definition,*pin,"adopted","model",Value::Object{{"world_key",Value(*key)}});
                    }
                }
            }
        }
        if (const auto program=world.LayerProgram()) {
            const auto access=sight.Layers(world);
            const auto layers=computation::Layers(*program,author?nullptr:&access);
            if (const auto* data=std::get_if<Value::Array>(&layers.data)) for (const auto& layer:*data)
                adopted("space",Str(layer,"id"),layer);
        }
    }
    Value::Array stamp;
    std::set<std::string> unique;
    std::vector<CommonCapabilityDescriptor> selected;
    for (auto& entry:candidates) {
        const auto* category=std::get_if<std::string>(&entry.execution.value.data);
        if (!category || !accepts(*category) || (!capability.empty() && entry.reference.resource.id!=capability) ||
            (!release.empty() && entry.reference.version!=release) || (!content.empty() && entry.reference.content_id!=content) ||
            (!availability.empty() && entry.availability!=availability)) continue;
        const auto& names=Rows(entry.combination.value,"inputs");
        if (std::any_of(ports.begin(),ports.end(),[&](const auto& port) {
            return std::find(names.begin(),names.end(),Value(port))==names.end();
        })) continue;
        auto identity=authoring::DefinitionId(entry.ToValue());
        if (identity.empty()) return deny("能力条目无法表示",ServiceErrorCode::WL_EXECUTION_FAILED);
        if (!unique.insert(identity).second) continue;
        stamp.emplace_back(std::move(identity));
        selected.push_back(std::move(entry));
    }
    const auto identity=authoring::DefinitionId(Value(Value::Array{scope.ToValue(),actor.ToValue(),page.catalog.ToValue(),
        request.service_profile.ToValue(),Value(std::move(stamp))}));
    if (identity.empty()) return deny("无法固定能力目录边界",ServiceErrorCode::WL_EXECUTION_FAILED);
    u64 offset{};
    if (Member(input,"cursor")) {
        cursor=Str(input,"cursor");
        const auto length=identity.size();
        if (!cursor.starts_with(identity+"/") || !ParseRevisionU64(std::string_view(cursor).substr(length+1),offset) ||
            offset>=selected.size()) return deny("目录版本、条件或授权已变化，请重新读取",ServiceErrorCode::WL_REVISION_CONFLICT);
    }
    const auto end=(std::min)(selected.size(),static_cast<std::size_t>(offset+limit));
    for (std::size_t i=static_cast<std::size_t>(offset);i<end;++i) page.entries.push_back(std::move(selected[i]));
    page.complete=end==selected.size();
    if (!page.complete) page.next_cursor=identity+"/"+std::to_string(end);
    CommonToolResult response;
    response.data=CommonTypedValue{wb_.SchemaRefFor("CapabilityPage"),page.ToValue()};
    return response;
}

core::CommonToolResult WorldLoomHostApp::Compatibility(const CommonPrincipalRef& actor,
        const CommonRequestContext& request,const Value& input,std::string_view now) {
    using Array=Value::Array;
    using Fields=Value::Object;
    const auto fail=[](std::string issue,ServiceErrorCode code=ServiceErrorCode::WL_SCHEMA_INVALID) {
        CommonToolResult reply;
        reply.error=CommonServiceError::Make(code,"read",std::move(issue));
        return reply;
    };
    const auto can=[&](std::string_view permission) {
        return wb_.Authorization().HasActiveGrant(actor,permission,request.scope,now);
    };
    const auto id=Str(input,"capability_id"),category=Str(input,"category");
    CommonVersionRef ref;
    if (id.empty() || !common_detail::ReadStruct(input,"reference",ref) ||
        ref.resource.authority!=config_.authority || ref.resource.id!=id || ref.content_id.empty() || Member(input,"model"))
        return fail("请提供目录中的确切 reference 及对应的 capability_id");
    const auto* needs=Member(input,"requirements");
    const auto* fields=needs?std::get_if<Fields>(&needs->data):nullptr;
    if (needs && !fields) return fail("使用要求需要对象");
    bool isolated{},controlled{};
    if ((Member(input,"require_process_fault_isolation") &&
        !common_detail::ReadBool(input,"require_process_fault_isolation",isolated)) ||
        (Member(input,"require_controlled_memory") && !common_detail::ReadBool(input,"require_controlled_memory",controlled)))
        return fail("隔离与受控内存要求使用开关值");
    const auto* goal=needs?Member(*needs,"goal"):nullptr;
    const auto* constraint=needs?Member(*needs,"constraint"):nullptr;
    const auto* source=needs?Member(*needs,"source"):nullptr;
    if ((goal && constraint) || (bool(goal || constraint)!=bool(source))) return fail("请给一个模型目标或语义约束指定作品来源");
    const bool compose=source!=nullptr;
    if (compose && (!can("draft:read") || !can("draft:edit") || !can("world:preview")))
        return fail("当前身份不能连接作品定义",ServiceErrorCode::WL_AUTH_DENIED);
    Fields query{{"capability_id",Value(id)},{"version",Value(ref.version)},{"content_id",Value(ref.content_id)},
        {"limit",DecU64(16)}};
    if (compose) query.emplace_back("include_model",Value(true));
    if (!category.empty()) query.emplace_back("categories",Value(Array{Value(category)}));
    const auto scan=Capabilities(actor,request,Value(std::move(query)),now);
    if (scan.error || !scan.data) return scan;
    CommonCapabilityPage page;
    if (!CommonCapabilityPage::FromValue(scan.data->value,page))
        return fail("目录没有返回可读取的版本",ServiceErrorCode::WL_EXECUTION_FAILED);
    Array findings,missing;
    const auto note=[&](std::string key,bool met,std::string reason,Value detail={}) {
        if (!met) missing.emplace_back(key);
        Fields row{{"requirement",Value(std::move(key))},{"met",Value(met)},{"reason",Value(std::move(reason))}};
        if (!std::holds_alternative<std::monostate>(detail.data)) row.emplace_back("actual",std::move(detail));
        findings.emplace_back(std::move(row));
    };
    Fields report{{"reference",ref.ToValue()},{"capability_id",Value(id)},{"catalog",page.catalog.ToValue()}};
    const auto finish=[&]() {
        report.emplace_back("compatible",Value(missing.empty()));
        report.emplace_back("findings",Value(std::move(findings)));
        report.emplace_back("missing_guarantees",Value(std::move(missing)));
        CommonToolResult response;
        response.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),Value(std::move(report))};
        return response;
    };
    const CommonCapabilityDescriptor* match=nullptr;
    for (const auto& item:page.entries) {
        if (item.reference!=ref) continue;
        if (match && match->execution.value!=item.execution.value) return fail("多种能力使用此版本，请指定 category");
        if (!match || item.availability=="adopted") match=&item;
    }
    if (!match) {
        note("reference",false,"当前身份和范围内没有此版本");
        return finish();
    }
    const auto& selected=*match;
    const auto* label=std::get_if<std::string>(&selected.execution.value.data);
    if (!label) return fail("能力没有可用于选择的类别");
    const auto& kind=*label;
    const auto& data=selected.combination.value;
    const auto* config=Member(data,"definition");
    const auto& metadata=config?*config:data;
    const auto& ports=Rows(data,"inputs");
    const auto& stage=selected.availability;
    report.emplace_back("category",Value(kind));
    report.emplace_back("availability",Value(stage));
    report.emplace_back("inputs",Value(ports));
    report.emplace_back("dependencies",common_detail::ToValueArray(selected.dependencies));
    const bool usable=stage=="registered" || stage=="adopted" || stage=="draft" || stage=="available";
    note("availability",usable,usable?"本范围能够读取此实现":"该能力当前不能用于请求",Value(stage));
    const bool profile=std::find(selected.compatible_profiles.begin(),selected.compatible_profiles.end(),
                                 request.service_profile)!=selected.compatible_profiles.end();
    note("profile",profile,profile?"支持请求的服务配置":"需要切换到受支持的服务配置",request.service_profile.ToValue());
    if (fields) for (const auto& [key,expected]:*fields) {
        if (key=="source" || key=="goal" || key=="constraint") continue;
        if (key=="availability") {
            const bool ok=expected==Value(stage);
            note(key,ok,ok?"采用状态符合要求":"当前采用状态与要求不符",Value(stage));
        } else if (key=="ports") {
            const auto* required=std::get_if<Array>(&expected.data);
            if (!required) return fail("ports 需要有序端口列表");
            const bool ok=Member(data,"inputs") && ports==*required;
            note(key,ok,ok?"端口及顺序一致":"端口或顺序有差异",Value(ports));
        } else if (key=="contract") {
            const auto* supplied=Member(data,"contract");
            computation::ModelContract provider,consumer;
            std::string issue;
            if (!consumer.Read(expected,ports,issue)) return fail(issue);
            if (!supplied) note(key,false,"此版本未声明端口契约");
            else {
                const bool ok=provider.Read(*supplied,ports,issue) && provider.Compatible(consumer,issue);
                note(key,ok,ok?"输入范围及结果满足使用要求":issue,*supplied);
            }
        } else if (key=="mapping") {
            const auto* mappings=std::get_if<Fields>(&expected.data);
            if (!mappings) return fail("mapping 需要从调用方端口到实现端口的对应表");
            std::set<std::string> actual;
            bool matches=mappings->size()==ports.size() && Member(data,"inputs");
            for (const auto& [from,to]:*mappings) {
                const auto* target=std::get_if<std::string>(&to.data);
                if (from.empty() || !target || !actual.insert(*target).second ||
                    std::find(ports.begin(),ports.end(),to)==ports.end()) matches=false;
            }
            note(key,matches,matches?"映射覆盖全部端口":"请为每个实际端口指定唯一来源",Value(ports));
        } else if (key=="dependencies") {
            const auto* deps=std::get_if<Array>(&expected.data);
            if (!deps) return fail("dependencies 需要依赖列表");
            std::set<std::string> roles;
            for (const auto& item:*deps) {
                CommonDependency dependency;
                if (!CommonDependency::FromValue(item,dependency) || !roles.insert(dependency.role).second)
                    return fail("请按 role 与 reference 声明确切依赖");
                const auto it=std::find_if(selected.dependencies.begin(),selected.dependencies.end(),
                    [&](const auto& entry){return entry.role==dependency.role;});
                const bool ok=it!=selected.dependencies.end() && it->reference==dependency.reference;
                note("dependency/"+dependency.role,ok,ok?"依赖版本一致":"依赖缺失或内容版本不符",
                    it==selected.dependencies.end()?Value{}:it->reference.ToValue());
            }
        } else if (key=="properties") {
            const auto* required=std::get_if<Fields>(&expected.data);
            if (!required) return fail("properties 需要指定元数据键与期望值");
            for (const auto& [name,wanted]:*required) {
                const auto* value=Member(metadata,name);
                const bool ok=value && *value==wanted;
                note("property/"+name,ok,ok?"属性一致":"属性不存在或值不同",value?*value:Value{});
            }
        } else if (key=="parameters" || key=="task_input" || key=="task_output") {
            const auto* raw=Member(data,key=="parameters"?"parameters":key=="task_input"?"input_schema":"output_schema");
            std::string problem;
            core::JsonSchema contract;
            core::SchemaViolation violation;
            const bool ready=raw && core::JsonSchema::Create(*raw,contract,&problem);
            const bool ok=ready && contract.Validate(expected,&violation);
            if (!ready && problem.empty()) problem="能力没有声明此类数据格式";
            if (!ok && ready) problem=violation.instance_path+" · "+violation.keyword+" · "+violation.message;
            note(key,ok,ok?"数据符合契约":problem);
        } else return fail("未知的使用要求 "+key);
    }
    if (isolated || controlled) {
        CommonVersionRef artifact;
        if (!common_detail::ReadStruct(data,"artifact",artifact)) {
            note("isolation",false,"该能力没有可提供隔离保证的已登记执行制品");
        } else {
            const Value check(Fields{{"capability_id",Value(id)},{"model",artifact.ToValue()},
                {"require_process_fault_isolation",Value(isolated)},{"require_controlled_memory",Value(controlled)}});
            const Value envelope(Fields{{"contract_version",Value("1")},{"context",request.ToValue()},{"input",check}});
            const auto report_binding=ext_wb_.InvokeToolValue("worldloom_check_compatibility",envelope,actor,now);
            if (!report_binding.data || report_binding.error) return report_binding;
            bool compatible=false;
            (void)common_detail::ReadBool(report_binding.data->value,"compatible",compatible);
            note("isolation",compatible,compatible?"已登记制品及依赖满足隔离要求":"现有执行绑定未提供全部隔离能力",
                report_binding.data->value);
        }
    }
    if (compose) {
        if (kind!="model" && !(constraint && kind=="semantics"))
            return fail("请选择可接入目标的计算模型，核心语义模型仅用于约束");
        const auto* spec=Member(data,"model_spec");
        if (!spec || !Member(*spec,"version")) {
            note("composition",false,"该目录项没有可直接接入作品的模型定义");
            return finish();
        }
        const auto* proposal=Member(*source,"proposal");
        const auto world=Str(*source,"world_key");
        const auto draft=Str(*source,"draft_id");
        if (int(proposal!=nullptr)+int(!world.empty())+int(!draft.empty())!=1 ||
            (!draft.empty() && Str(*source,"expected_revision").empty()) || Member(*source,"original"))
            return fail("使用要求的 source 需要 proposal、world_key 或带 expected_revision 的 draft_id");
        if (!world.empty() && (!request.scope.instance || world!=request.scope.instance->id))
            return fail("目标世界必须与调用范围一致");
        std::string problem;
        authoring::ComputationPlan plan;
        if (proposal) plan.proposal=*proposal;
        else {
            Value trial;
            auto base=EditableSource(actor,*source,trial);
            if (base.status!=200) return fail(base.error,base.status==403?ServiceErrorCode::WL_AUTH_DENIED:
                ServiceErrorCode::WL_REVISION_CONFLICT);
            if (!authoring_source::ToProposal(base.body,plan.proposal,problem)) return fail(problem);
        }
        const auto base=authoring::DefinitionId(plan.proposal);
        if (const auto* expected=Member(*source,"base_id");expected && *expected!=Value(base))
            return fail("目标开局已改变",ServiceErrorCode::WL_REVISION_CONFLICT);
        report.emplace_back("base_id",Value(base));
        auto rule=goal?*goal:*constraint;
        auto* options=std::get_if<Fields>(&rule.data);
        if (!options || Member(rule,"develop") || Member(rule,"commission") || Member(rule,"select") ||
            (Member(rule,"content_id") && Str(rule,"content_id")!=ref.content_id) ||
            (Member(rule,"model") && Str(rule,"model")!=id) ||
            (Member(rule,"version") && *Member(rule,"version")!=*Member(*spec,"version")))
            return fail("绑定条件与所选内容版本不一致");
        if (!Member(rule,"content_id")) options->emplace_back("content_id",Value(ref.content_id));
        Value task(Fields{{goal?"goals":"constraints",Value(Array{std::move(rule)})}});
        auto library=ComputationLibrary(actor);
        if (std::none_of(library.begin(),library.end(),[&](const auto& row){return Str(row,"content_id")==ref.content_id;})) {
            Fields definition{{"content_id",Value(ref.content_id)},{"model",*spec},{"project",Value("当前实例")}};
            if (const auto* deps=Member(data,"native_extensions")) definition.emplace_back("native_extensions",*deps);
            if (kind=="semantics") definition.emplace_back("level",Value("L4_CORE_SEMANTICS"));
            library.emplace_back(std::move(definition));
        }
        const std::atomic_bool live{false};
        Value body;
        const bool wired=authoring::PlanDefinition(task,std::move(library),live,plan,problem,{}) &&
            authoring_blueprint::Compile(plan.proposal,body,problem) &&
            authoring_pipeline::ReadBlueprint("composition",body,true,problem).has_value();
        if (wired) {
            report.emplace_back("bindings",Value(std::move(plan.operations)));
            report.emplace_back("execution_order",Value(std::move(plan.dependencies)));
            report.emplace_back("model_versions",Value(std::move(plan.revisions)));
        }
        note("composition",wired,wired?"输入、输出、依赖和作用范围已能组成目标定义":problem);
    }
    report.emplace_back("stage",Value(compose?"composition":isolated || controlled?"execution_binding":"declaration"));
    return finish();
}

Value WorldLoomHostApp::ComposerInfo(const CommonPrincipalRef& actor,std::string_view section) {
    const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
    const bool discover=wb_.Authorization().HasActiveGrant(actor,"capability:list",project,CurrentIso8601Utc());
    if (section=="overview") return Value(Value::Object{{"ok",Value(true)},
        {"attributes",Value("每个对象按属性定义顺序提交 values。null 表示不具备该属性。")}}); 
    if (section=="schema") return Value(Value::Object{{"blueprint_schema",authoring_blueprint::Schema()}});
    if (section=="planning") return Value(Value::Object{{"planning",authoring::PlanningContract()}});
    if (section=="graphics") return Value(Value::Object{{"graphics",Value(GraphicAssets(actor))}});
    if (section=="graphs") return Value(Value::Object{{"graphs",Value(GraphAssets(actor))}});
    if (section=="models") return Value(Value::Object{{"models",Value(ComputationLibrary(actor))}});
    if (section=="native_extensions") return Value(Value::Object{{"native_extensions",
        discover?package_loader_.Extensions()->Inventory():Value(Value::Array{})}});
    if (section=="registered") return Value(Value::Object{{"registered",discover?ext_wb_.RegisteredInterfaces():Value(Value::Array{})}});
    if (section=="classes") return Value(Value::Object{{"classes",wb_.Authorization().HasActiveGrant(actor,"definition:read",project,CurrentIso8601Utc())?
        ext_wb_.ClassVersions():Value(Value::Array{})}});
    Value::Array packages,issues;
    if ((section.empty() || section=="packages") && wb_.Authorization().HasActiveGrant(actor,"draft:read",project,CurrentIso8601Utc())) {
        for (const auto& issue:package_loader_.Discover(config_.packages_dir)) issues.emplace_back(issue);
        for (const auto* pkg:package_loader_.ListPackages()) {
            if (!pkg) continue;
            if (!authoring_package::Supported(*pkg)) {
                issues.emplace_back(pkg->package_id+" · 没有可用的编辑器或运行环境");
                continue;
            }
            packages.emplace_back(authoring_package::CatalogEntry(*pkg));
        }
    }
    if (section=="packages") return Value(Value::Object{{"packages",Value(std::move(packages))},
        {"package_issues",Value(std::move(issues))}});
    Value::Object computation_details{
            {"profiles",Value(Value::Array{Value("i32"),Value("typed"),Value("response"),Value("conversion"),Value("distribution"),Value("composition"),Value("wasm_c_subset"),Value("registered_i64"),Value("provider")})},
            {"input_guide",Value("输入按声明顺序读取步初 self:字段号、entity:对象号:字段号、in:字段号:关系名、out:字段号:关系名、time、const:整数或 literal:JSON。result:绑定标识读取同一步上游结果。关系可用 in.count、out.mean、in.min、out.max、in.any、out.all 等统计。guard 使用布尔属性或结果，联立组内共同判断。可用 schedule 设置执行周期，evolution 定义 rk4、dopri5 或 fixed_point 数值组。dopri5 以 duration、max_step 和 attempts 控制自适应积分，fixed_point 用 iterations 和可选 relaxation 控制联立求解。两者可分别为每个变量声明绝对容差 tolerance 和相对容差 relative，state:绑定标识读取组内状态，instant 读取积分时刻。participants 可声明协作模型。select 用 when 对输入做条件选择，compare 用 absolute 与 relative 记录对照误差，required 为真时需要一致，require 通过 inputs 从 $result 读取候选并返回开关判定。多项选择同时成立时停止计算。每个属性由一个绑定写入，candidate 为真的绑定只产生当次候选，候选必须由下游计算或条件读取。")},
            {"contract",computation::ModelContract::Schema()},
            {"conversion",Value("换算主体填写 numerator、denominator 和可选的目标单位偏移 offset。输出为整数时须精确整除。contract.inputs 与 contract.output 应使用同一语义并分别声明单位。")},
            {"response",Value("响应模型用 profile=response。response 中 family 选 linear、quadratic、linear_spline 或 monotone_cubic。线性和二次模型的 lower、upper 按端口顺序限定区间并映射到 [-1,1]。coefficients 按截距、一次项、i≤j 的交互项排列。曲线用严格递增的 x 数组和等长的 y 数组。outside 管理域外输入，result 决定输出类型。")},
            {"composition",Value("组合模型用 profile=composition、nodes 和 output。每个节点提供 id、完整 model 和以端口名称为键的 arguments。参数的来源为 {input:组合端口}、{node:节点标识} 或 {literal:常量}。output 指向最终输出节点。")},
            {"population",Value("自动推进和行动均可定义 population。顶层 population 条目可用 opening 指定开局批次名称，按数组顺序各执行一次，不消耗时间。名称不可重复，已有世界仅执行新增名称对应的批次。开局 spawn 可附 roster 指定成员的 index、id、name，index 按出生次序从 1 起，id 在 2147483648 至 4294967295 之间并保持唯一。可直接用此身份配置角色、法则和视图。用 entity、category 或行动中的 role 选择对象，when 筛选属性，generated_only 限定运行中产生的对象。spawn 按 name、kind、copies、capacity、inherit、assign、link 创建。世界可用 role=world 独立产生对象。match 通过 from、to、label、policy 和可选的 computation 成本模型按容量分配关系。evolve 为匹配对象逐一执行 computation，写入 actor。retire 退出生成对象，on_links 可选 close 或 block。")},
            {"actions",Value("actions 按 name 扩展或定义行动。computation 可读 actor:字段号、target:字段号、argument、actor_id、target_id，输出 entity 可填 actor、target 或对象号。elapsed 表示本次行动经过的世界时间。行动的 links 和自动推进的 step_links 可用 connect、disconnect 改变关系。when 按本次写入后指定对象和字段的布尔值判断。")},
            {"semantics",Value("semantics 包含 models、constraints。state 控制开局和每次写入后的状态，transition 控制一次变化。作用范围支持 world、all、entity:编号、category:类别、with:字段号、actor、target。输入默认引用候选状态，before: 读取变化前，total:字段号 求已具备属性的总量，population:字段号 统计持有数量，present:字段号 查询是否持有，changed:字段号 读取本次变化。还可用 subject_id、actor_id、target_id、rule_id、elapsed、time、entity_count、relation_count。约束模型应返回布尔值，整数接口使用 0 或 1。")},
            {"raster",Value("图层输入 raster 从本层栅格采样。按从北至南、每行从西至东的像元中心，连续存放无符号 8 位索引。blocks 为独立 Base64 数据块，按顺序拼接。用 scale 和 bias 线性换算，或用 levels 依次给出全部 256 个值。多帧时按时间顺序存放，以世界时间 epoch 为首帧，period 为全部帧的循环周期。application.surfaces 按图层标识指定色标、取样和着色表达式。")},
            {"sampling",Value("layers 绑定混合类型模型。输入支持 u、v、x、y、z、radius、time、latitude、longitude、entity:对象号:属性号、layer:图层标识、literal:JSON。球面经纬度为毫度。绑定参数 sample:图层标识:本对象横坐标属性号:纵坐标属性号 读取连续场。sample 查询用 layer、u、v 读取一点，用 layer、level、x、y、size 读取瓦片，沿线传 layer、path（2–64 个 u、v 途经点）与 samples，区域传 layer、area（left、top、right、bottom）及可选 tolerance、budget、min_depth、max_depth。坐标按投影归一化，路线按空间度量等距采样，区域按实际面积加权。")},
            {"adaptation",Value("绑定可声明 normalized_lms 校准。预测结果加上各特征与运行权重的乘积之和。状态、学习开关、样本编号和调整上限由当前对象持有，配置见 planning.adaptation。")},
            {"neighborhoods",Value("计算图中以 neighborhoods 声明空间邻域。输入 near.统计方式:属性编号:邻域标识 使用本对象位置选择可见数值、布尔或最近对象，参数见 planning.near。")},
            {"regions",Value("图层的 regions 使用局部距离按列表顺序叠加。id 为区域名，center 选 {u,v}、{entity,x_field,y_field} 或 {population,x_field,y_field}，population 指定在场的新生对象类别。extent 为与图层半径同单位的作用半径。op 选 set、add、scale、min、max，value 和 extent 可用数值、{entity,field} 或中心对象的 {field}。feather 是 0 到 1 的羽化比例。start 包含起点，end 不含终点。作者单点查询还返回 contributions。")},
            {"native_extensions",Value("作品在 native_extensions 中按 id 和 version 声明原生依赖。可从同名目录分区读取本机的安装版本。目录模型的 native_extensions 需并入作品声明。")},
            {"dependencies",Value("扩展用 dependencies 的 role=input:参数名、reference=已登记的版本引用连接上游模型。按声明的输入顺序展开，同名输入共享参数。登记目录的 inputs 是展开后的公开端口，parameters 是函数的原始参数。")},
    };
    if (!section.empty()) return Value(Value::Object{{"computation",Value(std::move(computation_details))}});
    computation_details.emplace_back("registered",discover ? ext_wb_.RegisteredInterfaces() : Value(Value::Array{}));
    computation_details.emplace_back("library",Value(ComputationLibrary(actor)));
    return Value(Value::Object{{"ok",Value(true)},{"packages",Value(std::move(packages))},
        {"package_issues",Value(std::move(issues))},
        {"native_extensions",discover?package_loader_.Extensions()->Inventory():Value(Value::Array{})},
        {"blueprint_schema",authoring_blueprint::Schema()},{"planning",authoring::PlanningContract()},
        {"graphics",Value(GraphicAssets(actor))},{"graphs",Value(GraphAssets(actor))},
        {"classes",wb_.Authorization().HasActiveGrant(actor,"definition:read",project,CurrentIso8601Utc()) ?
            ext_wb_.ClassVersions() : Value(Value::Array{})},
        {"attributes",Value("每个对象按属性定义顺序提交 values。null 表示此对象不拥有该属性。具体的零、关闭和空文字各自保留原始含义。")},
        {"computation",Value(std::move(computation_details))}});
}

bool WorldLoomHostApp::PreviewProposal(Value proposal, u64 steps,
                                       Value& result, Value& content, std::string& error, bool nearby, const std::atomic_bool* cancelled,u64* advanced,authoring::Measurements* measurements) {
    const auto kind = Str(proposal, "kind");
    auto trial = std::make_unique<HostedWorldSession>();
    trial->world_id = "preview";
    trial->world_key = "preview@main";
    const LoadedWorldPackage* definition = nullptr;
    if (kind == "blueprint") {
        if (!authoring_blueprint::Compile(proposal, content, error)) return false;
        const auto blueprint = authoring_pipeline::ReadBlueprint("preview", content, true, error);
        if (!blueprint || !PrepareBlueprintSessionLocked(*blueprint, *trial, &error)) return false;
    } else if (kind == "package") {
        (void)package_loader_.Discover(config_.packages_dir);
        definition = package_loader_.FindPackage(Str(proposal, "package_id"));
        if (!definition || !authoring_package::Supported(*definition)) { error = "没有匹配的可创作世界包"; return false; }
        if (!authoring_package::Prepare(package_loader_, *definition, proposal, *trial, content, error, nearby)) return false;
    } else {
        error = "请选择通用蓝图或已安装的世界包";
        return false;
    }
    if (!steps) {
        Value::Object opening{{"ok",Value(true)},{"projection_only",Value(true)},{"steps",DecU64(0)},
            {"proposal",std::move(proposal)},{"initial",authoring::DescribeOpening(*trial,definition)}};
        if (kind=="blueprint" && !trial->AdvanceRule()) opening.emplace_back("event_driven",Value(true));
        result=Value(std::move(opening));
        return true;
    }
    Value initial, preview;
    if (!authoring::RunPreview(*trial, steps, initial, preview, error, definition,cancelled,advanced,measurements)) return false;
    const auto canonical = Json(Value(Value::Array{proposal, content, DecU64(steps)}));
    if (canonical.empty()) { error = "无法确定提案版本"; return false; }
    result = Value(Value::Object{{"ok", Value(true)}, {"proposal", proposal}, {"initial", std::move(initial)},
        {"preview", std::move(preview)}, {"steps", DecU64(steps)}, {"preview_id", Value(Sha256::HashPrefixedHex(canonical))}});
    if (kind=="blueprint" && std::none_of(trial->rules.begin(),trial->rules.end(),[](const auto& rule){return rule.IsAdvance();}))
        std::get<Value::Object>(result.data).emplace_back("event_driven",Value(true));
    return true;
}

ServiceResult WorldLoomHostApp::EditableSource(const CommonPrincipalRef& actor,const Value& source,Value& trial,const Value* selection) {
    const auto key=Str(source,"world_key");
    bool original{};
    if (Member(source,"original") && !common_detail::ReadBool(source,"original",original))
        return Reject(400,"original 需要开关值","invalid_source");
    if (key.empty() || original) return ResolveGameSource(actor,source);
    Value::Object document{{"op",Value("open")},{"world_key",Value(key)},{"detail",Value("edits")}};
    if (selection) document.emplace_back("selection",*selection);
    auto open=HandleTrial(actor,Value(std::move(document)));
    if (open.status!=200) return open;
    trial=std::move(open.body);
    auto resolved=ResolveGameSource(actor,source);
    if (resolved.status!=200) return resolved;
    std::string error;
    if (!authoring_source::ApplyEdits(resolved.body,Rows(trial,"changes"),error))
        return Reject(409,error,"opening_edit_failed");
    return resolved;
}

ServiceResult WorldLoomHostApp::ResumeProposal(const CommonPrincipalRef& actor,const Value& request,u64 steps,const std::atomic_bool* cancelled) {
    const bool from_draft=Member(request,"draft_id")!=nullptr;
    if (from_draft==bool(Member(request,"world_key")) ||
        (from_draft && (Str(request,"draft_id").empty() || Str(request,"expected_revision").empty() ||
                        Member(request,"original"))) ||
        (!from_draft && (Str(request,"world_key").empty() || Member(request,"expected_revision"))) ||
        Member(request,"proposal"))
        return Reject(400,"请选择一份带修订号的作品或一个世界开局","invalid_source");
    Value::Object selection;
    for (const auto* key : {"world_key","draft_id","expected_revision","original"})
        if (const auto* value=Member(request,key)) selection.emplace_back(key,*value);
    Value trial;
    auto resolved=EditableSource(actor,Value(std::move(selection)),trial);
    if (resolved.status!=200) return resolved;
    const auto& original=resolved.body;
    const auto read_only=[&](std::string message) {
        auto result=Reject(409,std::move(message),"non_editable_source");
        if (from_draft) result.body=Value(Value::Object{{"content",original}});
        return result;
    };
    const auto* package=Member(original,"package_source");
    const auto* metadata=package ? Member(*package,"opening") : &original;
    if (package) {
        const auto* installed=package_loader_.FindPackage(Str(*package,"package_id"));
        if (!installed || installed->content_digest!=Str(*package,"content_id") ||
            installed->version_text!=Str(*package,"version"))
            return read_only("当前安装的世界包版本与开局不一致");
    }
    Value proposal,result,content;
    std::string error;
    if (!authoring_source::ToProposal(original,proposal,error) ||
        !PreviewProposal(std::move(proposal),steps,result,content,error,false,cancelled))
        return cancelled && cancelled->load() ? Reject(409,"已取消读取","cancelled") : read_only(error);
    if (package) {
        const auto* checked=Member(content,"package_source");
        const auto* prior=Member(*package,"dependency_lock");
        const auto* current=checked ? Member(*checked,"dependency_lock") : nullptr;
        if (!prior || !current || Json(*prior)!=Json(*current) ||
            Str(*checked,"content_id")!=Str(*package,"content_id"))
            return read_only("当前世界包依赖与开局不一致");
    }
    auto& fields=std::get<Value::Object>(result.data);
    if (!from_draft) {
        bool immutable{};
        (void)common_detail::ReadBool(request,"original",immutable);
        if (!immutable) {
            const auto id=authoring::DefinitionId(*Member(result,"proposal"));
            if (id.empty()) return Reject(422,"无法固定本次开局版本");
            fields.emplace_back("definition_id",Value(id));
            fields.emplace_back("trial_revision",Value(Str(trial,"revision")));
            fields.emplace_back("trial_draft_id",Value(Str(trial,"draft_id")));
            fields.emplace_back("pending_edits",DecU64(Rows(trial,"changes").size()));
            fields.emplace_back("world_models",Value(ComputationLibrary(actor,&content,true)));
        }
    }
    fields.emplace_back("intent",Value(metadata ? Str(*metadata,"intent") : ""));
    return Success(std::move(result));
}

authoring::TrialResult WorldLoomHostApp::SaveProject(const CommonPrincipalRef& actor,const Value& request,
                                                     const Value& content,CommonToolResult* receipt,const Value* original_input) {
    const auto now=CurrentIso8601Utc();
    const CommonScope scope{CommonResourceRef{config_.authority,"project","studio"}};
    const auto allowed=[&](std::string_view action) {return wb_.Authorization().HasActiveGrant(actor,action,scope,now);};
    const bool revise=Member(request,"draft_id") || Member(request,"expected_revision");
    if (!allowed("draft:edit") || !allowed("world:preview") ||
        !(revise ? allowed("draft:read") : allowed("draft:create")))
        return Reject(403,"当前身份没有保存这份作品的权限","forbidden");
    const auto confirmation=Str(request,"request_id");
    if (Empty(confirmation) || !ValidUtf8(confirmation,120))
        return Reject(400,"请指定 1 至 120 字的保存请求编号","invalid_request");
    const auto key="compose-"+Sha256::HashPrefixedHex(confirmation).substr(7);
    CommonToolResult result;
    CommonSnapshotRef previous{{config_.authority,"world_draft",Str(request,"draft_id")},Str(request,"expected_revision")};
    if (revise) {
        if (previous.resource.id.empty() || previous.revision.empty())
            return Reject(400,"请选择作品并指定要更新的修订","invalid_source");
        const auto base=wb_.GetStoredDraftRevision(previous);
        if (!base) {
            if (!wb_.GetStoredDraft(previous.resource)) return Reject(404,"找不到作品","not_found");
            return Reject(409,"找不到基准修订，请重新读取作品","revision_conflict");
        }
        const auto* before=Member(base->content.value,"package_source");
        const auto* after=Member(content,"package_source");
        if (bool(before)!=bool(after)) return Reject(409,"世界类型已改变，请另存为新作品","source_changed");
        if (before) for (const auto* field:{"package_id","version","content_id","dependency_lock"}) {
            const auto* original=Member(*before,field);
            const auto* proposed=Member(*after,field);
            if (!original || !proposed || *original!=*proposed)
                return Reject(409,"世界包或依赖已改变，请另存为新作品","source_changed");
        }
        Value proposal;
        std::string error;
        const bool replace=Str(request,"op")=="define";
        if (replace && (before || Str(base->content.value,"domain")!="custom" ||
            !Member(base->content.value,"entities") || !Member(base->content.value,"fields") ||
            Member(base->content.value,"instance_edits")))
            return Reject(409,"完整定义只能写入通用作品草稿，不能修改实例或已绑定的包","source_changed");
        if (!base->dependencies.empty() || (!replace && !authoring_source::ToProposal(base->content.value,proposal,error)))
            return Reject(409,error.empty() ? "这份作品具有独立依赖，请另存为新作品" : error,"non_editable_source");
        const CommonTypedValue patch{wb_.SchemaRefFor("TypedValue"),Value(Value::Object{{"replace_definition",content}})};
        const auto body=studio_detail::MakeToolArgs(scope,wb_.ScalarProfileRef(),key,Value(Value::Object{
            {"draft",previous.ToValue()},{"edits",Value(Value::Array{patch.ToValue()})}}));
        result=wb_.InvokeHostedPackageToolValue("worldloom_edit_world_draft",body,actor,now,content,original_input);
    } else {
        const auto body=studio_detail::MakeToolArgs(scope,wb_.ScalarProfileRef(),key,Value(Value::Object{
            {"schema",wb_.SchemaRefFor("DefinitionBody").ToValue()},{"semantics",wb_.RelationsSemanticsRef().ToValue()}}));
        result=wb_.CreatePreviewedDraft(body,actor,now,content);
    }
    if (receipt) *receipt=result;
    if (result.error) {
        switch (result.error->code) {
        case ServiceErrorCode::WL_AUTH_DENIED:return Reject(403,"当前身份不能更新这份作品","forbidden");
        case ServiceErrorCode::WL_REVISION_CONFLICT:return Reject(409,"作品已有新修订，请重新打开或另存为新作品","revision_conflict");
        case ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT:return Reject(409,"保存编号已用于另一份提案","save_conflict");
        default:return Reject(400,result.error->reason,"draft_edit_failed");
        }
    }
    CommonDraftRecord draft;
    if (!result.Succeeded() || !result.data) return Reject(500,"保存操作没有返回作品修订","draft_edit_failed");
    if (revise) {
        CommonDraftEditResult edited;
        if (!CommonDraftEditResult::FromValue(result.data->value,edited) ||
            edited.draft.draft.resource!=previous.resource || edited.draft.draft.revision==previous.revision)
            return Reject(500,"无法读取更新后的修订","invalid_draft_result");
        draft=std::move(edited.draft);
    } else if (!CommonDraftRecord::FromValue(result.data->value,draft))
        return Reject(500,"无法读取已保存的作品","invalid_draft_result");
    EmitStudioEvent(revise ? "draft_edited" : "draft_created",draft.draft.ToValue());
    return Success(Value(Value::Object{{"ok",Value(true)},{"draft",draft.ToValue()}}));
}

ServiceResult WorldLoomHostApp::OpenCalculationSource(const CommonPrincipalRef& actor,const Value& input,
        CommonSnapshotRef& pin,HostedWorldSession* scene) {
    const auto key=Str(input,"world_key");
    const auto id=Str(input,"draft_id");
    if (key.empty()==id.empty() || (id.empty()!=Str(input,"expected_revision").empty()) ||
        Member(input,"original") || Member(input,"proposal") || Member(input,"release_ref") ||
        (!id.empty() && Member(input,"trial_revision")))
        return Reject(400,"请选择已保存作品的修订或指定世界的当前开局","invalid_source");
    Value trial;
    Value::Object source;
    if (!key.empty()) source.emplace_back("world_key",Value(key));
    else {
        source.emplace_back("draft_id",Value(id));
        source.emplace_back("expected_revision",Value(Str(input,"expected_revision")));
    }
    auto loaded=EditableSource(actor,Value(std::move(source)),trial);
    if (loaded.status!=200) return loaded;
    if (!id.empty()) pin={{config_.authority,"world_draft",id},Str(input,"expected_revision")};
    else {
        std::string problem;
        Value definition;
        if (!authoring_source::ToProposal(loaded.body,definition,problem)) return Reject(409,problem,"non_editable_source");
        const auto hash=authoring::DefinitionId(definition);
        if (hash.empty() || (Member(input,"content_id") && Str(input,"content_id")!=hash) ||
            (Member(input,"trial_revision") && Str(input,"trial_revision")!=Str(trial,"revision")))
            return Reject(409,"编辑中的开局修订已改变，请刷新来源","revision_conflict");
        pin={{config_.authority,"world_definition",hash},Str(trial,"revision")};
    }
    if (scene) {
        auto opening=PreparePlaySession(loaded.body,*scene);
        if (opening.status!=200) return opening;
        if (!scene->ActiveRuntime()) return Reject(409,"无法读取该开局中的对象","invalid_opening");
    }
    return Success(Value(Value::Object{{"ok",Value(true)},{"boundary",pin.ToValue()},{"title",Value(Str(loaded.body,"title"))}}));
}

authoring::TrialResult WorldLoomHostApp::Compose(const CommonPrincipalRef& actor, const Value& request, Value& content,CommonToolResult* receipt,
                                                       const std::atomic_bool* cancelled,const Value* original_input) {
    const auto op = Str(request, "op");
    const auto stopped=[&]{return cancelled && cancelled->load();};
    const auto aborted=[]{return Reject(409,"已取消本次创作操作","cancelled");};
    if (stopped()) return aborted();
    if (op=="opening") {
        CommonSnapshotRef pin;
        const auto* query=Member(request,"query");
        auto scene=query?std::make_unique<HostedWorldSession>():std::unique_ptr<HostedWorldSession>{};
        auto result=OpenCalculationSource(actor,request,pin,scene.get());
        if (result.status!=200 || !query) return result;
        if (stopped()) return aborted();
        const auto type=Str(*query,"op");
        auto& rows=std::get<Value::Object>(result.body.data);
        rows.emplace_back("world_time",sub_detail::DecI64(scene->ActiveRuntime()->GetWorldTime()));
        if (type=="fields") {
            Value::Array fields;
            for (const auto& [_,field]:scene->field_defs) fields.push_back(field.ToValue());
            rows.emplace_back("fields",Value(std::move(fields)));
            return result;
        }
        if (type!="entities" && type!="aggregate" && type!="relations" && type!="neighbors")
            return Reject(400,"开局查询提供 fields、entities、aggregate、relations 与 neighbors","invalid_query");
        const auto snapshot=scene->ActiveRuntime()->Snapshot();
        scene->world_key=pin.resource.kind=="world_definition"?Str(request,"world_key"):pin.resource.id;
        auto options=*query;
        auto& selection=std::get<Value::Object>(options.data);
        std::erase_if(selection,[](const auto& field){return field.first=="cursor";});
        const auto signature=authoring::DefinitionId(Value(Value::Array{actor.ToValue(),pin.ToValue(),Value(scene->world_key),options}));
        if (signature.empty()) return Reject(400,"开局读取范围无效","invalid_query");
        const blueprint_play::Perception sight(*scene,snapshot,nullptr);
        reading::Page page;
        std::lock_guard guard(worlds_mutex_);
        if (!query_pages_) query_pages_=std::make_shared<reading::Reads>();
        if (!page.Read(*query_pages_,*scene,*scene,snapshot,*query,type,signature,"opening","0",true,nullptr,sight,cancelled))
            return Reject(page.conflict?409:400,page.reason,page.conflict?"revision_conflict":"invalid_query");
        for (auto& [name,value]:page.rows) studio_detail::UpsertField(rows,name,std::move(value));
        if (!page.cursor.empty()) studio_detail::UpsertField(rows,"next_cursor",Value(page.cursor));
        return result;
    }
    if (op=="resolve_artifact") {
        const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
        if (!wb_.Authorization().HasActiveGrant(actor,"capability:list",project,CurrentIso8601Utc()))
            return Reject(403,"当前身份不能读取登记制品","forbidden");
        CommonVersionRef reference;
        if (!common_detail::ReadStruct(request,"artifact",reference))
            return Reject(400,"请提供确切的制品版本");
        const auto tasks=ext_wb_.RegisteredModelSources();
        const auto source=std::find_if(tasks.begin(),tasks.end(),[&](const auto& task){
            return task.built_artifact_ref==reference;
        });
        if (source==tasks.end()) return Reject(404,"模型未登记或当前平台不能载入此版本","model_unavailable");
        ModelLibrary library(tasks);
        auto model=library.Expand(*source);
        std::string id,error;
        if (!model || !computation::CheckModel(*model,id,error))
            return Reject(422,error.empty()?"模型依赖未就绪":error,"model_unavailable");
        computation::ExecutionBindings binding;
        if (!binding.Include(*model)) return Reject(422,binding.issue,"invalid_binding");
        return Success(Value(Value::Object{{"ok",Value(true)},{"content_id",Value(id)},
            {"artifact",reference.ToValue()},{"level",Value(source->extension_level)},{"model",std::move(*model)},
            {"platform",Value(binding.artifacts.empty()?"portable":package::PackageExecutionPlatform())},
            {"execution_bindings",binding.Describe()}}));
    }
    if (op=="calculate") {
        const auto* args=Member(request,"arguments");
        const auto* named=args ? std::get_if<Value::Object>(&args->data) : nullptr;
        const auto* model=Member(request,"model_spec");
        const auto* artifact=Member(request,"artifact");
        const auto selected=Str(request,"content_id");
        if (!named || int(model!=nullptr)+int(artifact!=nullptr)+int(!selected.empty())!=1)
            return Reject(400,"请指定命名参数及一份模型定义、内容标识或产物引用");
        if (Member(request,"world_key") && (selected.empty() || Str(request,"world_key").empty()))
            return Reject(400,"按世界求值需要指定 world_key 和已采用的 content_id");
        if (artifact) {
            const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
            const auto now=CurrentIso8601Utc();
            if (!wb_.Authorization().HasActiveGrant(actor,"capability:list",project,now) ||
                !wb_.Authorization().HasActiveGrant(actor,"model_task:request",project,now))
                return Reject(403,"当前身份不能调用登记产物","forbidden");
            CommonVersionRef reference;
            if (!CommonVersionRef::FromValue(*artifact,reference)) return Reject(400,"产物引用需要 resource、version、content_id");
            const auto item=ext_wb_.RegisteredVersion(reference);
            if (!item) return Reject(404,"找不到该版本的计算模型","model_unavailable");
            const auto source=ext_wb_.GetExtensionTask(item->source_task_ref);
            if (!source || source->ports.size()!=named->size())
                return Reject(400,"需要为每个输入端口提供一个参数");
            if (item->artifact_format=="worldloom_scalar") {
                Value answer;
                std::string reason;
                if (!ext_wb_.CalculateScalar(reference,*args,answer,reason)) return Reject(422,reason,"calculation_failed");
                const char* type=std::holds_alternative<bool>(answer.data)?"bool":
                    std::holds_alternative<std::string>(answer.data)?"text":"number";
                return Success(Value(Value::Object{{"ok",Value(true)},{"artifact",reference.ToValue()},
                    {"type",Value(type)},{"value",std::move(answer)}}));
            }
            std::vector<std::int64_t> numbers;
            for (const auto& port:source->ports) {
                core::i64 number{};
                if (!sub_detail::ReadI64Json(*args,port,number)) return Reject(400,"请输入有效整数 "+port);
                numbers.push_back(number);
            }
            std::int64_t answer{};
            if (!ext_wb_.EvaluateRegisteredModelI64(reference,numbers,answer))
                return Reject(422,"模型无法按登记契约求值","calculation_failed");
            return Success(Value(Value::Object{{"ok",Value(true)},{"artifact",reference.ToValue()},
                {"type",Value("i64")},{"value",Value(std::to_string(answer))}}));
        }
        Value::Array catalog;
        const Value* dependencies=&request;
        const auto local=Str(request,"world_key");
        if (!model) {
            if (!local.empty()) {
                Value trial;
                auto source=EditableSource(actor,Value(Value::Object{{"world_key",Value(local)}}),trial);
                if (source.status!=200) return source;
                catalog=ComputationLibrary(actor,&source.body,true);
            } else catalog=ComputationLibrary(actor);
            for (const auto& item:catalog)
                if (Str(item,"content_id")==selected) {model=Member(item,"model");dependencies=&item;break;}
            if (!model) return Reject(404,"当前目录找不到指定内容版本","model_unavailable");
        }
        Value value,definition=*model;
        std::string pinned,error;
        package::native::Dependencies work;
        if (!package_loader_.Extensions()->Resolve(*dependencies,work,error)) return Reject(422,error,"missing_extension");
        const package::native::Scope binding(work);
        if (!authoring::ResolveDefinition(definition,[&](std::string_view id)->const Value* {
            if (catalog.empty()) catalog=ComputationLibrary(actor);
            for (const auto& item:catalog) if (Str(item,"content_id")==id && computation::AcceptsDependencies(item,work)) return Member(item,"model");
            return nullptr;
        },error)) return Reject(400,error,"model_unavailable");
        if (!computation::Calculate(definition,*args,value,pinned,error)) return Reject(422,error,"calculation_failed");
        if (!local.empty()) {
            std::lock_guard guard(worlds_mutex_);
            const auto found=worlds_.find(local);
            if (found==worlds_.end() || !CanAccessHostedWorld(actor,found->second,"world:query") ||
                !CanAccessHostedWorld(actor,found->second,"draft:edit") || !CanAccessHostedWorld(actor,found->second,"world:preview"))
                return Reject(403,"世界授权已改变","forbidden");
        }
        if (!selected.empty() && selected!=pinned) return Reject(409,"目录版本与计算模型不一致","model_changed");
        return Success(Value(Value::Object{{"ok",Value(true)},{"content_id",Value(pinned)},{"value",std::move(value)}}));
    }
    if (op=="source") {
        const auto id=Str(request,"draft_id"),rev=Str(request,"expected_revision");
        if (id.empty() || rev.empty()) return Reject(400,"请指定要编辑的作品修订","invalid_source");
        auto source=ResolveGameSource(actor,Value(Value::Object{{"draft_id",Value(id)},{"expected_revision",Value(rev)}}));
        if (source.status!=200) return source;
        const auto* query=Member(request,"query");
        if (query && Str(*query,"format")=="proposal") {
            Value proposal;
            std::string reason;
            if (!authoring_source::ToProposal(source.body,proposal,reason)) return Reject(409,reason,"non_editable_source");
            return Success(Value(Value::Object{{"ok",Value(true)},{"draft_id",Value(id)},{"revision",Value(rev)},
                {"intent",Value(Str(source.body,"intent"))},{"proposal",std::move(proposal)}}));
        }
        return Success(Value(Value::Object{{"ok",Value(true)},{"draft_id",Value(id)},{"revision",Value(rev)},
            {"definition",std::move(source.body)}}));
    }
    if (op=="patch_pages" || op=="stage_pages") return PatchDraft(actor,request,content,receipt,cancelled);
    if (op=="sample" && Member(request,"draft_id")) return SampleDraft(actor,request,nullptr,cancelled);
    if (op=="sample") {
        const auto* submitted=Member(request,"proposal");
        const auto* query=Member(request,"query");
        u64 step{};
        if (!submitted || Str(*submitted,"kind")!="blueprint" || !query ||
            (Member(request,"at_step") && (!ReadU64Json(request,"at_step",step) || step>1000)))
            return Reject(400,"请提交蓝图、采样范围和 0 到 1000 的步号");
        auto input=*submitted;
        std::string reason;
        if (!ExpandLibrary(input,[&]{return ComputationLibrary(actor);},reason) ||
            !authoring_blueprint::Compile(input,content,reason)) return Reject(400,reason);
        const auto bp=authoring_pipeline::ReadBlueprint("sampling",content,true,reason);
        auto scene=std::make_unique<HostedWorldSession>();
        if (!bp || !PrepareBlueprintSessionLocked(*bp,*scene,&reason)) return Reject(400,reason);
        const auto program=scene->LayerProgram();
        if (!program) return Reject(400,"此世界没有连续场","invalid_layer");
        if (step) {
            Value initial,preview;
            if (!authoring::RunPreview(*scene,step,initial,preview,reason,nullptr,cancelled))
                return stopped() ? aborted() : Reject(400,reason);
        }
        Value tile;
        if (!computation::SampleLayer(*program,scene->runtime->Snapshot(),*query,nullptr,tile,reason,cancelled,scene->Timeline().get()))
            return stopped() ? aborted() : Reject(400,reason,"invalid_layer");
        return Success(std::move(tile));
    }
    if (op=="check_model") {
        const auto* spec=Member(request,"model_spec");
        if (!spec) return Reject(400,"请提供待验证的 model_spec");
        std::string content_id,error;
        package::native::Dependencies work;
        if (!package_loader_.Extensions()->Resolve(request,work,error)) return Reject(422,error,"missing_extension");
        const package::native::Scope binding(work);
        Value definition=*spec;
        std::optional<Value::Array> catalog;
        if (!authoring::ResolveDefinition(definition,[&](std::string_view id)->const Value* {
            if (!catalog) catalog=ComputationLibrary(actor);
            for (const auto& item:*catalog) if (Str(item,"content_id")==id && computation::AcceptsDependencies(item,work)) return Member(item,"model");
            return nullptr;
        },error)) return Reject(400,error,"model_unavailable");
        if (!computation::CheckModel(definition,content_id,error)) return Reject(422,error,"model_failed");
        return Success(Value(Value::Object{{"ok",Value(true)},{"content_id",Value(content_id)},
            {"tests_passed",DecU64(Rows(definition,"tests").size())},{"model",std::move(definition)}}));
    }
    if (op=="rehearse") {
        auto body=request;
        if (const auto* sequence=Member(request,"sequence")) {
            if (!Member(*sequence,"trial_inputs") || Member(request,"trial_inputs"))
                return Reject(400,"具名序列需要提供 trial_inputs，不能与独立的输入列表同时使用");
            auto& fields=std::get<Value::Object>(body.data);
            std::erase_if(fields,[](const auto& entry){return entry.first=="sequence";});
            for (const auto* field:{"trial_inputs","role_id","view","query"})
                if (const auto* value=Member(*sequence,field);value && !Member(request,field))
                    fields.emplace_back(field,*value);
        }
        if (Member(body,"proposal")) {
            for (auto& [key,value]:std::get<Value::Object>(body.data)) if (key=="proposal") {
                std::string reason;
                if (!ExpandLibrary(value,[&]{return ComputationLibrary(actor);},reason)) return Reject(400,reason);
            }
        }
        return RehearseWorld(actor,body,cancelled);
    }
    if (op=="define") {
        const auto* input=Member(request,"proposal");
        const bool revising=Member(request,"draft_id") || Member(request,"expected_revision");
        if (!input || Str(*input,"kind")!="blueprint" || Str(request,"request_id").empty() ||
            (revising && (Str(request,"draft_id").empty() || Str(request,"expected_revision").empty())))
            return Reject(400,"请提交蓝图和请求编号。修改作品时需同时指定作品和基准修订","invalid_source");
        for (const auto& [key,_]:std::get<Value::Object>(request.data))
            if (key!="op" && key!="draft_id" && key!="expected_revision" && key!="request_id" &&
                key!="intent" && key!="proposal") return Reject(400,"完整定义不接受运行或应用参数 "+key,"invalid_source");
        auto proposal=*input;
        std::string error;
        if (!ExpandLibrary(proposal,[&]{return ComputationLibrary(actor);},error) ||
            !authoring_blueprint::Compile(proposal,content,error)) return Reject(400,error,"invalid_definition");
        const auto intent=Str(request,"intent");
        if (!intent.empty()) std::get<Value::Object>(content.data).emplace_back("intent",Value(intent));
        if (stopped()) return aborted();
        return SaveProject(actor,request,content,receipt,original_input);
    }
    const bool save=op=="save";
    if (save && (Member(request,"world_key") || Member(request,"original") || Member(request,"trial_inputs") ||
        Member(request,"instance_edits") || Member(request,"replace_definition") || Member(request,"source_world_key")))
        return Reject(400,"保存作品时只能提交已预览的提案","reserved_draft_source");
    if (!save && op!="preview" && op!="resume")
        return Reject(400,"未知的世界创作操作");
    u64 steps=op=="resume" ? 0 : 8;
    if (Member(request,"steps") && (!ReadU64Json(request,"steps",steps) || !steps || steps>1000))
        return Reject(400,"试跑步数须为 1 至 1000");
    if (op=="resume") return ResumeProposal(actor,request,steps,cancelled);

    Value proposal,result;
    std::string error;
    const auto* input=Member(request,"proposal");
    if (!input || Member(request,"source")) return Reject(400,"请提供结构化世界提案");
    proposal=*input;
    if (!ExpandLibrary(proposal,[&]{return ComputationLibrary(actor);},error)) return Reject(400,error);
    const auto placement=Str(request,"placement");
    if (Member(request,"placement") && (op!="preview" || Str(proposal,"kind")!="package" ||
        (placement!="exact" && placement!="nearby")))
        return Reject(400,"仅预览世界包开局时可用 exact 或 nearby 选址");
    const auto expected=Str(request,"preview_id");
    if (save && expected.empty()) return Reject(409,"请先试跑提案再保存","preview_conflict");
    if (!PreviewProposal(std::move(proposal),steps,result,content,error,placement=="nearby",cancelled))
        return stopped() ? aborted() : Reject(400,error);
    if (stopped()) return aborted();
    if (save) {
        if (expected!=Str(result,"preview_id"))
            return Reject(409,"提案、步数或依赖版本已更改，请重新试跑","preview_conflict");
        auto& data=std::get<Value::Object>(content.data);
        const auto intent=Str(request,"intent");
        if (!intent.empty()) {
            auto package=std::find_if(data.begin(),data.end(),[](const auto& item){return item.first=="package_source";});
            if (package==data.end()) data.emplace_back("intent",Value(intent));
            else for (auto& [key,item] : std::get<Value::Object>(package->second.data))
                if (key=="opening") std::get<Value::Object>(item.data).emplace_back("intent",Value(intent));
        }
        return SaveProject(actor,request,content,receipt);
    }
    return Success(std::move(result));
}

} // namespace worldloom::apps
