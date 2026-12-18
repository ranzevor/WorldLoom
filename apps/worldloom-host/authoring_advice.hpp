#pragma once

#include "authoring_schema.hpp"
#include <algorithm>
#include <worldloom/package/objective_window.hpp>

namespace worldloom::apps::authoring {

// The same objective is used by a live observation and by each independently
// projected route. The queued plan pins its actual observation's version.
struct AdviceTrigger {
    using Value=core::Value;
    using Object=Value::Object;
    using Array=Value::Array;
    Value query,record,sample,window,expected;
    std::string when,outcome;

    [[nodiscard]] bool Projects() const noexcept {return outcome!="ignore";}
    [[nodiscard]] bool Required() const noexcept {return outcome=="require";}

    bool Read(const Value& trigger,bool scheduling,std::string& error) {
        using authoring_schema::Str;
        const auto* config=std::get_if<Object>(&trigger.data);
        const auto fail=[&](std::string why){error=std::move(why);return false;};
        if (!config) return fail("请指定观察条件");
        for (const auto& [key,_]:*config)
            if (key!="when" && key!="outcome" && key!="objective" && key!="active_id" &&
                key!="expected_objective" && key!="samples" && key!="spacing" && key!="max_gap")
                return fail("未知的观察选项 "+key);
        const auto* active=core::Member(trigger,"active_id");
        const auto* ref=core::Member(trigger,"objective");
        if ((ref==nullptr)==(active==nullptr) || (active && Str(trigger,"active_id").empty()))
            return fail("请固定一个目标版本或跟随已采用的目标");
        if (ref) query=Value(Object{{"objective",*ref}});
        else query=Value(Object{{"active_id",*active}});
        when=core::Member(trigger,"when")?Str(trigger,"when"):(scheduling?"unmet":"always");
        outcome=core::Member(trigger,"outcome")?Str(trigger,"outcome"):(when=="met"?"ignore":"require");
        if ((when!="unmet" && when!="met" && (scheduling || when!="always")) ||
            (outcome!="require" && outcome!="prefer" && outcome!="ignore") ||
            (when=="always" && !Projects()))
            return fail("请指定提出建议的条件及目标在预测结果中的用途");
        if (const auto* pinned=core::Member(trigger,"expected_objective")) {
            if (scheduling || !std::holds_alternative<Object>(pinned->data))
                return fail("等待前无需锁定观察结果");
            expected=*pinned;
        }
        const auto* samples=core::Member(trigger,"samples");
        if (!samples && (core::Member(trigger,"spacing") || core::Member(trigger,"max_gap")))
            return fail("指定采样间隔前请先选择观察次数");
        if (samples) {
            if (!scheduling) return fail("连续观察请使用 watch 创建任务");
            Object values{{"mode",Value("all")},{"on_unmet",Value("continue")},{"samples",*samples}};
            for (const auto key:{"spacing","max_gap"})
                if (const auto* v=core::Member(trigger,key)) values.emplace_back(key,*v);
            window=Value(std::move(values));
            package::ObjectiveWindow observer;
            if (!observer.Configure(window,error)) return false;
        }
        return true;
    }

    bool Bind(Value source,std::string& error) {
        const auto* ref=core::Member(source,"objective");
        const auto* criteria=core::Member(source,"criteria");
        if (!ref || !criteria || authoring_schema::Str(*criteria,"view")!="author") {
            error="创作建议需要该实例中按作者视角登记的目标";
            return false;
        }
        if (std::holds_alternative<Object>(expected.data) && expected!=*ref) {
            error="世界已采用另一个目标版本，请按新条件重新观察";
            return false;
        }
        record=std::move(source);
        return true;
    }

    bool Observe(Value current,std::string& error) {
        const auto* actual=core::Member(current,"objective");
        const auto* version=core::Member(record,"objective");
        bool met{};
        if (!actual || !version || *actual!=*version || !core::common_detail::ReadBool(current,"satisfied",met)) {
            error="世界采用的目标已变化，无法沿用原先的观察";
            return false;
        }
        if ((when=="met" && !met) || (when=="unmet" && met)) {
            error="世界当前状态已不符合提出建议的条件";
            return false;
        }
        sample=std::move(current);
        return true;
    }

    Value Describe() const {
        Object data{{"title",Value(authoring_schema::Str(record,"title"))},{"when",Value(when)},
            {"outcome",Value(outcome)},{"objective",*core::Member(record,"objective")}};
        for (const auto key:{"active_id","revision","evaluated_time","criteria_id","satisfied","conditions","mode"})
            if (const auto* item=core::Member(sample,key)) data.emplace_back(key,*item);
        if (!core::Member(sample,"active_id"))
            if (const auto* name=core::Member(query,"active_id")) data.emplace_back("active_id",*name);
        return Value(std::move(data));
    }

    Value Program(const Value& original,const std::string& base,const std::string& fingerprint) const {
        using authoring_schema::Str;
        Value filter(Object{{"path",Value(Array{Value("satisfied")})},{"op",Value("eq")},{"value",Value(when=="met")}});
        const auto title=Str(record,"title");
        Object observe{{"tool",Value("worldloom_evaluate_objective")},{"id",Value("observe")},
            {"title",Value("观察 "+title)},{"arguments",query},{"wait",Value(true)},
            {"accept",Value(Object{{"conditions",Value(Array{std::move(filter)})}})}};
        if (std::holds_alternative<Object>(window.data)) observe.emplace_back("window",window);
        auto config=std::get<Object>(query.data);
        config.emplace_back("when",Value(when));
        config.emplace_back("outcome",Value(outcome));
        config.emplace_back("expected_objective",Value(Object{{"$step",Value("observe")},{"path",Value(Array{Value("objective")})}}));
        auto args=std::get<Object>(original.data);
        std::erase_if(args,[](const auto& row){
            return row.first=="op" || row.first=="request_id" || row.first=="monitor" ||
                row.first=="base_id" || row.first=="budget_ref";
        });
        args.emplace_back("op",Value("offer"));
        args.emplace_back("monitor",Value(std::move(config)));
        args.emplace_back("base_id",Value(base));
        Object propose{{"id",Value("suggest")},{"tool",Value("worldloom_authoring_agent")},
            {"title",Value("独立推演后向作者提出修改")},{"arguments",Value(std::move(args))},
            {"select",Value(Object{{"offer",Value(Array{Value("offer")})},{"plan_id",Value(Array{Value("plan_id")})}})}};
        Object outputs{{"offer",Value(Object{{"step",Value("suggest")},{"path",Value(Array{Value("offer")})}})},
            {"observation",Value(Object{{"step",Value("observe")},{"path",Value(Array{Value("conditions")})}})}};
        Object data{{"title",Value("观察与建议 · "+title)},{"intent",Value(Str(original,"intent"))},
            {"program",Value(Array{Value(std::move(observe)),Value(std::move(propose))})},
            {"completion",Value(Object{{"outputs",Value(std::move(outputs))}})},{"request_identity",Value(fingerprint)}};
        if (const auto* budget=core::Member(original,"budget_ref")) data.emplace_back("budget_ref",*budget);
        return Value(std::move(data));
    }
};

} // namespace worldloom::apps::authoring
