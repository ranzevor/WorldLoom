#include "blueprint_agent.hpp"
#include "blueprint_play.hpp"

#include <string_view>
#include <utility>

namespace worldloom::apps::blueprint_agent {
namespace {
using namespace core;

ServiceResult Fail(int status, std::string reason, std::string code = "invalid_command") {
    return {status,{},std::move(reason),std::move(code)};
}

std::string Text(const Value& source, std::string_view key) {
    std::string result;
    (void)common_detail::ReadString(source,key,result);
    return result;
}

} // namespace

bool Role::Matches(const core::Value& view, bool companion) const {
    const auto* participant=Member(view,companion ? "companion" : "player");
    core::u64 entity{};
    return participant && Text(*participant,"role_id")==id &&
           sub_detail::ReadU64Json(*participant,"actor_id",entity) && entity==actor;
}

bool Role::Seated(const RuntimeWorld& world, const core::CommonPrincipalRef& principal, bool companion) const {
    const auto seat=world.play_seats.find({principal.subject,companion});
    if (seat==world.play_seats.end() || seat->second!=id) return false;
    if (!world.gameplay) return false;
    const auto* assigned=world.gameplay->Find(id);
    return assigned && assigned->actor==actor && assigned->agent_allowed==agent_allowed;
}

Role AssignedRole(const RuntimeWorld& world, const core::CommonPrincipalRef& principal,
                  bool companion) {
    const auto* seat=blueprint_play::ObserverRole(world,principal,companion);
    return seat ? Role{seat->id,seat->actor,seat->agent_allowed} : Role{};
}

ServiceResult Decide(const Value& input) {
    const bool direct=Member(input,"rule_id")!=nullptr;
    const bool named=Member(input,"action_name")!=nullptr;
    const bool target=Member(input,"target")!=nullptr;
    const bool by_name=Member(input,"target_name")!=nullptr;
    const bool parameters=Member(input,"parameters")!=nullptr;
    const auto one=[&](const char* field) {
        const auto id=Text(input,field);
        if (id.empty() || direct || named || target || by_name || parameters)
            return Fail(400,"取消、签名和撤回会签需要单独指定编号");
        return ServiceResult{200,Value(Value::Object{{field,Value(id)}}),{},{}};
    };
    const bool cancel=Member(input,"cancel_action")!=nullptr;
    const bool sign=Member(input,"sign_intent")!=nullptr;
    const bool withdraw=Member(input,"withdraw_intent")!=nullptr;
    if (cancel+sign+withdraw>1 || Member(input,"actions")) return Fail(400,"每项只指定一个行动");
    if (cancel) return one("cancel_action");
    if (sign) return one("sign_intent");
    if (withdraw) return one("withdraw_intent");
    if (direct==named || (target && by_name)) return Fail(400,"行动和目标分别使用一个名称或编号");
    Value::Object command;
    for (const auto field:{"rule_id","action_name","target","target_name","parameters"})
        if (const auto* data=Member(input,field)) command.emplace_back(field,*data);
    return {200,Value(std::move(command)),{},{}};
}

} // namespace worldloom::apps::blueprint_agent
