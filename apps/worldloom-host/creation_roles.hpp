#pragma once

#include <worldloom/core/service_operations.hpp>
#include <algorithm>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace worldloom::apps::creation {

using core::Value;
using Names=std::set<std::string,std::less<>>;
inline constexpr std::string_view prefix="/mcp/creation/";
inline constexpr std::string_view collaborate="worldloom_creation_parts";
inline constexpr std::string_view assemble="worldloom_director_assemble";
inline constexpr std::string_view directory="worldloom_creation_roles";

struct Role {
    std::string id,policy;
    const char* title;
    const char* responsibility;
    Names fields;
    Names sections;
    Names tools;
    Names agent;
    Names compose;
    Names trial;
    [[nodiscard]] bool Director() const {return id=="director";}
    [[nodiscard]] std::string Endpoint() const {return std::string(prefix)+id;}
    [[nodiscard]] std::string Tool() const {
        return Director()?std::string(assemble):"worldloom_"+id+"_contribute";
    }
    [[nodiscard]] const Names* Commands(std::string_view tool) const {
        if (tool=="worldloom_authoring_agent") return &agent;
        if (tool=="worldloom_authoring_compose") return &compose;
        if (tool=="worldloom_authoring_trial") return &trial;
        return nullptr;
    }
    [[nodiscard]] bool Allows(std::string_view name) const {
        if (const auto* actions=Commands(name)) return !actions->empty();
        if (name==collaborate || name==directory || name==Tool() || name=="worldloom_authoring_catalog") return true;
        if (!name.starts_with("worldloom_")) return false;
        return tools.contains(name.substr(10));
    }
    [[nodiscard]] bool Resource(std::string_view uri) const {
        if (!uri.starts_with("worldloom://")) return false;
        const auto tail=uri.substr(12);
        if (tail=="studio/roles" || tail=="studio/catalog" || tail=="studio/projects" || tail=="studio/parts" ||
            tail.starts_with("brief/") || tail.starts_with("part/") || tail.starts_with("offer/")) return true;
        if (tail=="studio/models" || tail.starts_with("provider/")) return sections.contains("models");
        if (tail=="studio/classes") return sections.contains("classes");
        if (tail=="studio/offers" || tail.starts_with("draft/") || tail.starts_with("task/") ||
            tail.starts_with("output/")) return Director();
        if (tail.starts_with("trial/")) return trial.contains("open");
        if (tail.starts_with("model-task/") || tail.starts_with("extension/")) return id=="modeling" || Director();
        if (tail.starts_with("objective/") || tail.starts_with("evaluation/") ||
            tail.starts_with("active-objective/")) return tools.contains("list_objectives");
        return false;
    }
    [[nodiscard]] core::AuthorizationService::RolePolicy Grants() const {
        Names rights{"capability:list","definition:read","draft:read","draft:edit","world:preview",
            "world:query","operation:read","operation:deliver","task:manage"};
        if (Director()) rights.insert({"draft:create","draft:validate","definition:compile","definition:register",
            "budget:read","runtime:read","model_task:request","policy:read","audit:read"});
        if (id=="modeling") rights.insert({"extension:develop","extension:build","extension:test","model:register",
            "model_task:claim","model_task:submit","model_task:request","budget:read"});
        if (id=="systems" || id=="play") rights.insert({"runtime:read","model_task:request"});
        if (id=="release") rights.insert("world:publish");
        return {policy,std::move(rights),id!="release"};
    }
};

[[nodiscard]] Value ContributionSchema(const Role& role);
[[nodiscard]] bool ReadPart(const Value& data,std::string_view authority,std::string& id);

inline const std::vector<Role>& Roles() {
    static const auto roles=[] {
        std::vector<Role> list;
        const auto add=[&](std::string id,const char* title,const char* purpose,Names fields,Names fields_catalog,Names tools,
                           Names agent,Names compose,Names trial) {
            const bool director=id=="director";
            fields_catalog.insert({"overview","schema","projects","worlds","native_extensions"});
            tools.insert({"list_capabilities","get_operation","query_entity"});
            agent.insert({"briefs","read_brief","comment","cancel"});
            list.push_back({id,director?"creator_agent":"creator_"+id,title,purpose,std::move(fields),std::move(fields_catalog),
                std::move(tools),std::move(agent),std::move(compose),std::move(trial)});
        };
        add("director","创作统筹","分派需求，组合各角色提交的版本，预览、保存草稿并提交作者决定。",
            {"title","summary","native_extensions"},{"packages","planning","classes","graphs","graphics","models","registered","computation","world_models"},
            {"get_world_draft","create_draft_branch","merge_world_draft","query_world","get_world_runtime",
             "list_operations","explain_operation","get_definition","list_tasks","get_task","create_task",
             "revise_task_plan","control_task","get_resource_budget","list_resource_budgets","check_compatibility",
             "register_objective","propose_objective","list_objectives","get_objective","evaluate_objective",
             "list_classes","get_class_revision","get_model_task","request_model_task","list_model_tasks","preview_world",
             "compile_definition","register_definition","create_world_draft","edit_world_draft","validate_world_draft"},
            {"brief","revise_brief","close_brief","plan","commission","watch","offer","offer_receipt","list","inspect",
             "withdraw","stage","preview_offer","map_graphic","couple"},
            {"opening","preview","save","define","source","sample","stage_pages","patch_pages","resume","rehearse","calculate","resolve_artifact"},
            {"open","edit","undo","redo","step","act","sequence","reset","sample","receipt","observe"});
        add("space","空间与地理","定义连续场、空间度量与邻域，读取点、剖面和区域。",
            {"computation.layers","computation.neighborhoods"},{"computation","models","world_models"},
            {"query_world","check_compatibility"},{},{"opening","sample","calculate"},{"open","sample","observe"});
        add("systems","时间与演化","设置时钟、演化法则、计算绑定与状态约束。",
            {"clock","laws","computation.bindings","semantics.constraints"},{"planning","computation","graphs","models","world_models"},
            {"query_world","get_world_runtime","check_compatibility","list_objectives","get_objective","evaluate_objective"},
            {},{"opening","calculate","sample"},{"open","observe","sample"});
        add("population","对象与群体","组织属性、对象、生态与社会关系、群体演化和类型实例。",
            {"fields","entities","links","relation_fields","step_links","population","semantics.types"},
            {"classes","computation","models"},{"list_classes","get_class_revision","query_world","check_compatibility"},
            {},{"opening","sample"},{"open","observe"});
        add("play","玩法与角色","设计行动、参与角色、目标和角色决策，按角色视角试演。",
            {"gameplay","actions"},{"classes","planning","models","computation"},
            {"query_world","list_objectives","get_objective","evaluate_objective","get_action_result"},
            {},{"opening","rehearse"},{"open","observe"});
        add("visual","视觉与交互","为作品配置视图、图形、视角与数据通道。",
            {"views","application"},{"graphics","classes"},{"query_world"},{"map_graphic"},{"opening","sample"},{"open","observe","sample"});
        add("modeling","模型开发","建立数学模型与语义模型，处理扩展、模型制品和计算委托。",
            {"computation.models","semantics.models","native_extensions"},{"models","registered","computation","graphs","world_models"},
            {"check_compatibility","list_extensions","get_extension","create_extension","update_extension","build_extension",
             "test_extension","register_model","get_model_task","list_model_tasks","request_model_task","claim_model_task",
             "submit_model_result","update_model_lease","list_provider_contracts","get_resource_budget","list_resource_budgets"},
            {"synthesize","couple"},{"calculate","resolve_artifact","check_model"},{"observe"});
        add("data","数据与资源","创作数据集、连续场与稀疏分页资源。",
            {"computation.layers","entities","fields"},{"computation","models","classes"},
            {"query_world"},{},{"opening","sample"},{"open","sample","observe"});
        add("extension","扩展开发","编写公开 SDK 扩展并提交作品依赖和模型接线。",
            {"native_extensions","computation.models"},{"computation","models","registered"},
            {"list_extensions","get_extension"},{},{"opening","calculate","resolve_artifact"},{});
        add("build","独立构建","通过本地工具链装配扩展，提交可供作品引用的版本。",
            {"native_extensions"},{"models","registered"},{"list_extensions","get_extension","check_compatibility"},
            {},{"opening","resolve_artifact"},{});
        add("interaction","操作与输入","创作输入、快捷键、行动参数和视图交互。",
            {"views","application","actions"},{"graphics","classes","models"},
            {"query_world"},{},{"opening","sample"},{"open","observe"});
        add("release","交付与发行","准备可交付的依赖和发布内容，按授权导出作品。",
            {"title","summary","native_extensions"},{"packages","registered"},
            {"check_compatibility","get_definition","list_extensions","get_extension","authoring_delivery","authoring_release"},
            {},{"opening","resolve_artifact"},{});
        return list;
    }();
    return roles;
}

inline const Role* Find(std::string_view id) {
    if (id.empty()) return nullptr;
    for (const auto& role:Roles()) if (role.id==id) return &role;
    return nullptr;
}
inline const Role* Assigned(std::string_view policy) {
    for (const auto& role:Roles()) if (role.policy==policy) return &role;
    return nullptr;
}
inline Value Strings(const Names& names) {
    Value::Array rows;
    for (const auto& name:names) rows.emplace_back(name);
    return Value(std::move(rows));
}
inline Value Describe(const Role& role) {
    Value::Object row{{"id",Value(role.id)},{"role",Value(role.policy)},{"title",Value(role.title)},
        {"description",Value(role.responsibility)},{"endpoint",Value(role.Endpoint())},{"tool",Value(role.Tool())},
        {"sections",Strings(role.sections)},{"fields",Strings(role.fields)}};
    if (role.Director() || role.id=="extension" || role.id=="data" || role.id=="build" ||
        role.id=="visual" || role.id=="interaction" || role.id=="release") {
        row.emplace_back("local_workspace",Value(Value::Object{{"transport",Value("stdio")},
            {"server",Value("worldloom-workshop")},{"role",Value(role.id)}}));
    }
    return Value(std::move(row));
}
inline Value Directory() {
    Value::Array rows;
    for (const auto& role:Roles()) rows.emplace_back(Describe(role));
    return Value(std::move(rows));
}

} // namespace worldloom::apps::creation
