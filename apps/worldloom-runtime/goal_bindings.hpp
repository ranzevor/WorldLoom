#pragma once

#include "action_arguments.hpp"
#include "computation.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace worldloom::apps::blueprint_play {

class GoalBindings {
    using Value=core::Value;
    using Scalar=kernel::PropertyValue;
    using Object=Value::Object;
    using Array=Value::Array;
    using u64=core::u64;
public:
    struct Term {
        std::string port,source,part;
        std::size_t index{};
        u64 subject{};
        core::u32 field{};
        double confidence{};
        std::string basis,channel;
        double scale{1},offset{};
        bool clamp{true};
        Value spec;
    };
    struct Input {
        std::optional<double> current,goal;
        const computation::ProbeFrame* frame{};
        std::optional<Scalar> remembered;
        Value origin;
    };
    struct Candidate {
        ActionArguments::Values values;
        Array origins;
    };

    static Value Schema(const Value& identifier) {
        const auto number=Value(Object{{"type",Value("number")}});
        const auto choice=[](std::initializer_list<const char*> options){
            Array rows;
            for (const auto* item:options) rows.emplace_back(item);
            return Value(Object{{"type",Value("string")},{"enum",Value(std::move(rows))}});
        };
        Object fields{{"rule_id",identifier},{"port",Value(Object{{"type",Value("string")}})},
            {"source",choice({"reading","metric","condition","memory"})},
            {"subject_id",identifier},{"field_id",identifier},{"min_confidence",number},
            {"basis",choice({"known","observed","reported","asserted"})},{"channel",Value(Object{{"type",Value("string")}})},
            {"index",Value(Object{{"type",Value("integer")},{"minimum",Value(core::Decimal{"1"})},
                                   {"maximum",Value(core::Decimal{"32"})}})},
            {"part",choice({"current","goal","delta","gap","course","arc","u","v","end_u","end_v"})},
            {"scale",number},{"offset",number},{"clamp",Value(Object{{"type",Value("boolean")}})}};
        return Value(Object{{"type",Value("object")},{"properties",Value(std::move(fields))},
            {"required",Value(Array{Value("rule_id"),Value("port"),Value("source")})},
            {"additionalProperties",Value(false)}});
    }

    static std::optional<double> Number(const Value* input) {
        Scalar value;
        if (!input || !computation::typed::FromJson(*input,value) || !value.IsNumeric() ||
            !computation::typed::Valid(value)) return {};
        return computation::typed::Real(value);
    }

    template<class Find>
    bool Read(const Value& goal,const Find& lookup,std::string& error) {
        data_.clear();
        const auto* field=core::Member(goal,"bindings");
        if (!field) return true;
        const auto* records=std::get_if<Array>(&field->data);
        const auto fail=[&](std::string reason){error=std::move(reason);return false;};
        if (!records || records->empty() || records->size()>64) return fail("请选择 1 至 64 个动态参数");
        std::set<std::pair<u64,std::string>> assigned;
        const auto* fixed=core::Member(goal,"parameters");
        const auto id=[](const Value* input,u64& out){
            if (!input) return false;
            if (const auto* n=std::get_if<core::Decimal>(&input->data)) return core::ParseJsonInteger(n->text,out);
            const auto* name=std::get_if<std::string>(&input->data);
            return name && core::ParseJsonInteger(*name,out);
        };
        for (const auto& row:*records) {
            u64 rule{},slot{};
            Term term;
            if (!id(core::Member(row,"rule_id"),rule) || !rule ||
                !core::common_detail::ReadString(row,"port",term.port) ||
                !core::common_detail::ReadString(row,"source",term.source) ||
                (term.source!="memory" && (!id(core::Member(row,"index"),slot) || slot<1 ||
                 !core::common_detail::ReadString(row,"part",term.part))))
                return fail("动态参数需要行动、参数名、来源、序号及读取项");
            const bool remembered=term.source=="memory";
            const auto* arguments=lookup(rule);
            if (!arguments || !assigned.emplace(rule,term.port).second ||
                std::none_of(arguments->ports.begin(),arguments->ports.end(),[&](const auto& port) {
                    return port.id==term.port && (remembered || port.Numeric());
                })) return fail("动态参数须为该角色允许的输入，同一个参数不能重复指定");
            if (fixed && core::Member(*fixed,std::to_string(rule)))
                return fail("同一行动请在固定候选组和动态参数之间选一种");
            if (remembered) {
                u64 reference{};
                if (!id(core::Member(row,"subject_id"),term.subject) || !term.subject ||
                    !id(core::Member(row,"field_id"),reference) || !reference || !std::in_range<core::u32>(reference) ||
                    core::Member(row,"index") || core::Member(row,"part"))
                    return fail("记忆输入需要消息中的对象编号和属性编号");
                term.field=static_cast<core::u32>(reference);
                if (const auto* quality=core::Member(row,"min_confidence")) {
                    const auto required=Number(quality);
                    if (!required || *required<0. || *required>1.) return fail("记忆的最低置信度应在 0 到 1 之间");
                    term.confidence=*required;
                }
                term.basis="known";
                if (core::Member(row,"basis") && (!core::common_detail::ReadString(row,"basis",term.basis) ||
                    (term.basis!="known" && term.basis!="observed" && term.basis!="reported" && term.basis!="asserted")))
                    return fail("请选择直接观察、转述、声称或已知读数");
                if (core::Member(row,"channel") &&
                    (!core::common_detail::ReadString(row,"channel",term.channel) || term.channel.empty()))
                    return fail("请选择记忆通道");
                term.part="current";
            } else {
                for (const auto* label:{"subject_id","field_id","min_confidence","basis","channel"})
                    if (core::Member(row,label)) return fail("只有角色记忆输入可以筛选来源与置信度");
                const auto* group=term.source=="reading"?"readings":term.source=="condition"?"conditions":
                                  term.source=="metric"?"metrics":nullptr;
                const auto* raw=group?core::Member(goal,group):nullptr;
                const auto* list=raw?std::get_if<Array>(&raw->data):nullptr;
                if (!list || slot>list->size()) return fail("动态参数引用了不存在的目标项");
                term.index=static_cast<std::size_t>(slot-1);
                const auto& target=(*list)[term.index];
                const auto& part=term.part;
                if (part=="goal" || part=="delta" || part=="current" || part=="gap") {
                    if (!Number(core::Member(target,"value"))) return fail("动态参数的目标项需要数值");
                } else if (term.source!="reading") return fail("请从空间量测取坐标和方向");
                else if (part!="u" && part!="v") {
                    if (part!="course" && part!="arc" && part!="end_u" && part!="end_v")
                        return fail("无法识别动态参数的量测项");
                    if (!core::Member(target,"to")) return fail("航向、夹角和终点坐标需要两点间的量测");
                }
            }
            if (core::Member(row,"clamp") && !core::common_detail::ReadBool(row,"clamp",term.clamp))
                return fail("clamp 需要开关值");
            for (const auto* key:{"offset","scale"}) if (const auto* parameter=core::Member(row,key)) {
                const auto n=Number(parameter);
                if (!n) return fail("缩放和偏移需要数值");
                if (std::string_view(key)=="offset") term.offset=*n;
                else term.scale=*n;
            }
            term.spec=row;
            data_[rule].push_back(std::move(term));
        }
        return true;
    }

    template<class Evaluate>
    bool Resolve(u64 rule,const ActionArguments& ports,const Evaluate& read,Candidate& output) const {
        output={};
        const auto rows=data_.find(rule);
        if (rows==data_.end()) return true;
        for (const auto& item:rows->second) {
            const auto found=std::find_if(ports.ports.begin(),ports.ports.end(),[&](const auto& port){
                return item.port==port.id;
            });
            if (found==ports.ports.end()) return false;
            const auto input=read(item);
            if (item.source=="memory" && !input.remembered) return false;
            if (!found->Numeric()) {
                if (!input.remembered || item.scale!=1. || item.offset!=0.) return false;
                const auto raw=computation::typed::ToJson(*input.remembered);
                Scalar accepted;
                if (!found->Convert(raw,accepted)) return false;
                output.values.emplace(item.port,accepted);
                output.origins.emplace_back(Object{{"binding",item.spec},{"input",raw},{"value",raw},{"origin",input.origin}});
                continue;
            }
            const auto value=Select(input,item.part);
            if (!value || !std::isfinite(*value)) return false;
            double n=std::fma(*value,item.scale,item.offset);
            if (!std::isfinite(n)) return false;
            if (found->kind=="int") n=std::round(n);
            const double proposed=n;
            if (item.clamp) {
                if (found->low) n=(std::max)(n,*found->low);
                if (found->high) n=(std::min)(n,*found->high);
            }
            if (found->kind=="int" && std::abs(n)>9007199254740991.) return false;
            const Scalar raw=found->kind=="int"?Scalar(static_cast<core::i64>(n)):Scalar(n);
            Scalar accepted;
            if (!computation::typed::Valid(raw) ||
                !found->Convert(computation::typed::ToJson(raw),accepted)) return false;
            output.values.emplace(item.port,accepted);
            output.origins.emplace_back(Object{{"binding",item.spec},{"input",computation::typed::ToJson(Scalar(*value))},
                {"value",computation::typed::ToJson(accepted)},{"clamped",Value(proposed!=n)}});
            if (input.remembered) std::get<Object>(output.origins.back().data).emplace_back("origin",input.origin);
        }
        return true;
    }

private:
    std::map<u64,std::vector<Term>> data_;
    static std::optional<double> Select(const Input& value,const std::string& part) {
        if (!value.current) return {};
        if (part=="current") return value.current;
        if (part=="goal") return value.goal;
        if (part=="delta" && value.goal) return *value.goal-*value.current;
        if (part=="gap" && value.goal) return *value.current-*value.goal;
        if (!value.frame) return {};
        if (part=="course") return value.frame->course;
        if (part=="arc") return value.frame->arc;
        if (part=="u") return value.frame->u;
        if (part=="v") return value.frame->v;
        if (part=="end_u") return value.frame->end_u;
        if (part=="end_v") return value.frame->end_v;
        return {};
    }
};

} // namespace worldloom::apps::blueprint_play
