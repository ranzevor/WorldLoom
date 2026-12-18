#pragma once

#include "creation_roles.hpp"

#include <chrono>
#include <charconv>

namespace worldloom::apps::access {

using core::AuthorizationService;
using core::CommonScope;
using core::CommonResourceRef;
using core::Value;

struct Duty {
    const char* label;
    const char* purpose;
    AuthorizationService::RolePolicy policy;
};

inline const std::vector<Duty>& Directory() {
    static const auto entries=[] {
        std::vector<Duty> duties;
        for (const auto& role:creation::Roles()) duties.push_back({role.title,role.responsibility,role.Grants()});
        const std::vector<Duty> other{
        {"模型开发者","开发和登记模型，在授权范围内读取需求与模型结果。",
            {"developer",{"capability:list","definition:read","draft:read","extension:develop","extension:build",
                "extension:test","model:register","operation:read","operation:deliver","model_task:request","model_task:claim",
                "model_task:submit","task:manage","budget:read"},true}},
        {"计算提供者","领取契约允许的计算任务和提交结果。",
            {"provider",{"capability:list","model_task:claim","model_task:submit","operation:read"},true}},
        {"变化审阅者","读取变更、作出审核决定和撤回本人审核。",
            {"change_reviewer",{"policy:read","policy:review","policy:revoke_review","definition:read","draft:read",
                "world:query","operation:read","audit:read"},false}},
        {"共同作者","共同编辑与采用提案、发布、创建实例和管理作品。",
            {"coauthor",{"capability:list","definition:read","definition:compile","definition:register","draft:read","draft:edit",
                "draft:create","draft:validate","world:preview","world:publish","world:create","world:migrate","world:query",
                "world:action","world:interact","world:checkpoint","world:restore","operation:read","operation:deliver",
                "model_task:request","runtime:read","task:manage","budget:read","policy:admin","policy:adopt","policy:read"},false}},
        {"应用与集成","读取世界、管理应用绑定和订阅，按授权提交行动。",
            {"application",{"capability:list","world:query","runtime:read","binding:read","binding:manage",
                "subscription:manage","world:action","runtime:advance","operation:read","budget:read","model_task:request"},false}},
        {"实例运维","装卸和暂停实例，推进世界，管理存档和恢复。",
            {"operator",{"world:query","runtime:read","runtime:manage","runtime:advance","world:checkpoint","world:restore",
                "retention:manage","lifecycle:manage","operation:read","operation:recover","audit:read","budget:read"},false}},
        {"外部执行方","为指定实例交付外部输入，读取待执行操作并回传结果。",
            {"executor",{"world:query","external:input","external:execute","operation:read"},false}},
        {"连接与控制管理","为世界建立连接和控制来源，处理交接。",
            {"integrator",{"world:query","runtime:read","binding:read","control:manage","connection:manage","external:manage",
                "external:input","external:execute","operation:read","world:action","policy:read"},false}},
        {"资源管理","管理项目或实例的预算与用量。",
            {"steward",{"budget:manage","budget:read","operation:read"},false}},
        {"观察者","读取授权范围内的状态与能力。",
            {"reader",{"capability:list","definition:read","world:query","runtime:read","operation:read","binding:read"},false}}
        };
        duties.insert(duties.end(),other.begin(),other.end());
        return duties;
    }();
    return entries;
}

inline const Duty* Find(std::string_view role) {
    const auto& all=Directory();
    const auto at=std::find_if(all.begin(),all.end(),[&](const Duty& duty){return duty.policy.id==role;});
    return at==all.end()?nullptr:&*at;
}

inline Value Duties() {
    Value::Array roles;
    for (const auto& duty:Directory()) {
        Value::Array permissions;
        for (const auto& action:duty.policy.actions) permissions.emplace_back(action);
        roles.emplace_back(Value::Object{{"id",Value(duty.policy.id)},{"title",Value(duty.label)},
            {"purpose",Value(duty.purpose)},{"proposals_only",Value(duty.policy.proposals_only)},
            {"permissions",Value(std::move(permissions))}});
    }
    return Value(std::move(roles));
}

inline CommonScope Scope(const std::string& authority,const auto& session) {
    return CommonScope{CommonResourceRef{authority,"project","studio"},CommonResourceRef{authority,"world",session.world_id},
        CommonResourceRef{authority,"instance",session.world_key},CommonResourceRef{authority,"branch",session.branch_id}};
}

inline bool Expiry(std::string_view iso) {
    if (iso.size()!=20 || iso[4]!='-' || iso[7]!='-' || iso[10]!='T' || iso[13]!=':' || iso[16]!=':' || iso[19]!='Z')
        return false;
    const auto part=[&](int offset,int count) {
        unsigned result{};
        const auto* p=iso.data()+offset;
        const auto [ptr,ec]=std::from_chars(p,p+count,result);
        return ptr==p+count && ec==std::errc{} ? result : 10000u;
    };
    const auto y=part(0,4),m=part(5,2),d=part(8,2);
    return y>=1 && y<=9999 && m<=12 && d<=31 && part(11,2)<24 && part(14,2)<60 && part(17,2)<60 &&
        std::chrono::year_month_day{std::chrono::year(static_cast<int>(y)),std::chrono::month(m),std::chrono::day(d)}.ok();
}

} // namespace worldloom::apps::access
