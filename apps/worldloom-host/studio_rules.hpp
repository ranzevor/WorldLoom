#pragma once

#include "../worldloom-runtime/world_session.hpp"

namespace worldloom::apps {
[[nodiscard]] inline kernel::RuleDefinition MakeAuthorMutateRuleDef() {
    kernel::RuleDefinition def;
    def.source = {"worldloom.host.rules", 1, AuthorMutationRule};
    def.evaluator = [](const kernel::ActionSnapshot& snap) -> kernel::ActionEvaluation {
        kernel::ActionEvaluation ev;
        const std::string_view p = snap.request.parameters;
        const auto c1 = p.find(':');
        if (c1 == std::string_view::npos) {
            ev.state = kernel::ActionState::REJECTED;
            ev.reason = "invalid_mutate_syntax";
            return ev;
        }
        const auto op = p.substr(0, c1);
        if (op=="remove_field") {
            core::u32 field{};
            if (!core::ParseJsonInteger(p.substr(c1+1),field) || !field) {
                ev.state=kernel::ActionState::REJECTED;
                ev.reason="invalid_field_id";
                return ev;
            }
            const auto current=snap.ReadField(snap.request.actor,field);
            if (!current) {
                ev.state=kernel::ActionState::REJECTED;
                ev.reason="attribute_absent";
                return ev;
            }
            ev.state=kernel::ActionState::COMPLETED;
            ev.mutations.push_back({snap.request.actor,field,kernel::MutationOp::REMOVE,*current});
            return ev;
        }
        if (op == "set" || op == "add") {
            const auto c2 = p.find(':', c1 + 1u);
            const auto c3 = (c2 == std::string_view::npos) ? std::string_view::npos : p.find(':', c2 + 1u);
            if (c2 == std::string_view::npos || c3 == std::string_view::npos) {
                ev.state = kernel::ActionState::REJECTED;
                ev.reason = "invalid_field_payload";
                return ev;
            }
            std::int64_t fid_i = 0;
            if (!sub_detail::ParseI64Text(p.substr(c1 + 1u, c2 - (c1 + 1u)), fid_i) || fid_i <= 0) {
                ev.state = kernel::ActionState::REJECTED;
                ev.reason = "invalid_field_id";
                return ev;
            }
            const auto kind = p.substr(c2 + 1u, c3 - (c2 + 1u));
            std::string decoded;
            if (!sub_detail::HexDecode(p.substr(c3 + 1u), decoded)) {
                ev.state = kernel::ActionState::REJECTED;
                ev.reason = "invalid_hex_value";
                return ev;
            }
            kernel::PropertyValue pv;
            if (kind == "bool") {
                if (decoded!="true" && decoded!="false" && decoded!="0" && decoded!="1") {
                    ev.state=kernel::ActionState::REJECTED;
                    ev.reason="invalid_bool_value";
                    return ev;
                }
                pv=kernel::PropertyValue(decoded=="1" || decoded=="true");
            } else if (kind == "real") {
                char* endp = nullptr;
                const double dv = std::strtod(decoded.c_str(), &endp);
                if (endp == decoded.c_str() || endp != decoded.c_str()+decoded.size() || !std::isfinite(dv)) {
                    ev.state = kernel::ActionState::REJECTED;
                    ev.reason = "invalid_real_value";
                    return ev;
                }
                pv = kernel::PropertyValue(core::f64{dv});
            } else if (kind == "text") {
                pv = kernel::PropertyValue(decoded);
            } else {
                std::int64_t iv = 0;
                if (!sub_detail::ParseI64Text(decoded, iv)) {
                    ev.state = kernel::ActionState::REJECTED;
                    ev.reason = "invalid_int_value";
                    return ev;
                }
                pv = kernel::PropertyValue(core::i64{iv});
            }
            ev.state = kernel::ActionState::COMPLETED;
            ev.mutations.push_back(kernel::StateMutation{
                snap.request.actor,
                static_cast<core::u32>(fid_i),
                op == "add" ? kernel::MutationOp::ADD : kernel::MutationOp::SET,
                std::move(pv)});
            return ev;
        }
        if (op == "rel_create") {
            const auto c2 = p.find(':', c1 + 1u);
            const auto c3=c2==p.npos ? p.npos:p.find(':',c2+1);
            const auto c4=c3==p.npos ? p.npos:p.find(':',c3+1);
            const auto c5=c4==p.npos ? p.npos:p.find(':',c4+1);
            core::Value properties;
            core::u64 type{};
            RelationTerm term;
            std::string note;
            if (c4==p.npos || !core::ParseJsonInteger(p.substr(c1+1,c2-c1-1),type) || !type ||
                !core::ParseJsonInteger(p.substr(c2+1,c3-c2-1),term.delay) ||
                !core::ParseJsonInteger(p.substr(c3+1,c4-c3-1),term.duration) ||
                c5==p.npos || !sub_detail::HexDecode(p.substr(c4+1,c5-c4-1),note) ||
                core::ParseJson(p.substr(c5+1),properties)!=core::JsonError::NONE ||
                !term.ReadProperties(properties,ev.reason) || !snap.request.target.IsValid()) {
                ev.state=kernel::ActionState::REJECTED;
                ev.reason="无效的关系类型、端点、名称或期限";
                return ev;
            }
            kernel::RelationEffect eff;
            eff.kind = kernel::RelationEffectKind::CREATE;
            eff.spec.type = kernel::RelationTypeKey{type, 1};
            eff.spec.endpoints = {
                kernel::RelationEndpoint{1, snap.request.actor},
                kernel::RelationEndpoint{2, snap.request.target},
            };
            if (!note.empty()) eff.spec.attributes.emplace(1, kernel::PropertyValue(note));
            if (!term.Bind(snap.time,eff.spec,ev.reason) || !term.Assign(snap.relations.Get(),eff.spec,ev.reason)) {
                ev.state=kernel::ActionState::REJECTED;
                return ev;
            }
            ev.state = kernel::ActionState::COMPLETED;
            ev.relation_effects.push_back(std::move(eff));
            return ev;
        }
        if (op == "rel_close") {
            std::int64_t rid_i = 0;
            if (!sub_detail::ParseI64Text(p.substr(c1 + 1u), rid_i) || rid_i <= 0) {
                ev.state = kernel::ActionState::REJECTED;
                ev.reason = "invalid_relation_id";
                return ev;
            }
            kernel::RelationEffect eff;
            eff.kind = kernel::RelationEffectKind::CLOSE;
            eff.identity = kernel::RelationIdentity{static_cast<core::u64>(rid_i)};
            ev.state = kernel::ActionState::COMPLETED;
            ev.relation_effects.push_back(std::move(eff));
            return ev;
        }
        ev.state = kernel::ActionState::REJECTED;
        ev.reason = "unknown_mutate_op";
        return ev;
    };
    return def;
}

[[nodiscard]] inline kernel::RuleDefinition BuildExecutableRuleDefinition(
    const HostRuleSpec& spec,
    std::shared_ptr<HostRuleRuntimeBridge> bridge
) {
    if (spec.engine_kind == "author_mutate" && spec.rule_id == AuthorMutationRule) {
        return MakeAuthorMutateRuleDef();
    }

    return BuildDeclarativeRuleDefinition(spec,std::move(bridge));
}

} // namespace worldloom::apps
