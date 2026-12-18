#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json.hpp>

#include <algorithm>
#include <charconv>
#include <string>
#include <string_view>
#include <variant>

namespace worldloom::package {

// Samples refer to committed boundaries. An interval between readings is never
// filled in by interpolating the condition or counting missed notifications.
class ObjectiveWindow {
    using Value=core::Value;
    using Array=Value::Array;
    using Object=Value::Object;
    using u64=core::u64;
    using i64=core::i64;
    u64 size_{},spacing_{},maximum_gap_{},required_{};
    std::string mode_,failure_;

    template<class T>
    static bool ReadInteger(const Value& source,std::string_view name,T& target) {
        const auto* value=core::Member(source,name);
        if (!value) return false;
        const auto* decimal=std::get_if<core::Decimal>(&value->data);
        const auto* text=decimal?&decimal->text:std::get_if<std::string>(&value->data);
        if (!text || text->empty()) return false;
        const auto* end=text->data()+text->size();
        const auto result=std::from_chars(text->data(),end,target);
        return result.ec==std::errc{} && result.ptr==end;
    }

    static Value N(u64 value) {return Value(core::Decimal{std::to_string(value)});}

    static bool Error(std::string& issue,std::string reason) {
        issue=std::move(reason);
        return false;
    }

public:
    struct Decision {
        bool complete{},satisfied{},proceed{},changed{};
        Value report;
    };

    bool Configure(const Value& config,std::string& error) {
        using core::Member;
        const auto* fields=std::get_if<Object>(&config.data);
        if (!fields || !ReadInteger(config,"samples",size_) || size_<2 || size_>1024)
            return Error(error,"持续观察需要 2 至 1024 次实际取样");
        for (const auto& [name,_]:*fields)
            if (name!="samples" && name!="mode" && name!="required" && name!="spacing" &&
                name!="max_gap" && name!="on_unmet" && name!="collect") return Error(error,"未知的观察设置 "+name);
        if ((Member(config,"spacing") && !ReadInteger(config,"spacing",spacing_)) ||
            (Member(config,"max_gap") && (!ReadInteger(config,"max_gap",maximum_gap_) ||
                !maximum_gap_ || maximum_gap_<spacing_)))
            return Error(error,"取样间隔需非负，最大允许间断需为正且不小于取样间隔");
        if (!core::common_detail::ReadString(config,"mode",mode_) ||
            (mode_!="all" && mode_!="any" && mode_!="at_least" && mode_!="consecutive"))
            return Error(error,"请指定持续观察要求 all、any、at_least 或 consecutive");
        if (mode_=="all" || mode_=="any") {
            if (Member(config,"required")) return Error(error,"只在累计或连续达标时指定 required");
            required_=mode_=="all"?size_:1;
        } else if (!ReadInteger(config,"required",required_) || !required_ || required_>size_) {
            return Error(error,"达标次数应位于 1 与取样数之间");
        }
        failure_="stop";
        if (Member(config,"on_unmet") && (!core::common_detail::ReadString(config,"on_unmet",failure_) ||
            (failure_!="stop" && failure_!="continue"))) return Error(error,"未达标后请选择 stop 或 continue");
        return true;
    }

    bool Observe(const Value& response,bool passed,const Value* prior,Decision& decision,std::string& error) const {
        using core::Member;
        u64 revision{};
        i64 time{};
        if (const auto* boundary=Member(response,"boundary")) {
            const auto* moment=Member(response,"world_time");
            if (!moment || !ReadInteger(*boundary,"revision",revision) || !ReadInteger(*moment,"value",time))
                return Error(error,"组合查询缺少实际世界修订或时刻");
        } else {
            bool complete=true;
            if (!ReadInteger(response,"revision",revision) ||
                !ReadInteger(response,Member(response,"evaluated_time")?"evaluated_time":"world_time",time) ||
                (Member(response,"complete") && (!core::common_detail::ReadBool(response,"complete",complete) || !complete)))
                return Error(error,"持续观察需要带修订和世界时刻的完整结果");
        }
        const auto* criterion=Member(response,"criteria_id");
        const auto* objective=Member(response,"objective");
        Array points;
        u64 restarts{},standard_changes{};
        if (prior) {
            const auto* saved=Member(*prior,"points");
            const auto* history=saved?std::get_if<Array>(&saved->data):nullptr;
            if (!history || history->empty() || history->size()>=size_ || !ReadInteger(*prior,"restarts",restarts))
                return Error(error,"无法接续所选步骤的观察记录");
            u64 previous{};
            i64 last{};
            if (!ReadInteger(history->back(),"revision",previous) || !ReadInteger(history->back(),"time",last))
                return Error(error,"上次观察缺少确切时刻或修订");
            if (revision<previous || time<last || (revision==previous && time!=last))
                return Error(error,"世界已回到另一时间边界，请重新安排观察");
            if (Member(*prior,"standard_changes") && !ReadInteger(*prior,"standard_changes",standard_changes))
                return Error(error,"无法读取先前的判据变更次数");
            const auto* old=Member(*prior,"criteria_id");
            const bool switched=(criterion==nullptr)!=(old==nullptr) || (criterion && old && *criterion!=*old);
            const auto elapsed=static_cast<u64>(time)-static_cast<u64>(last);
            if (switched) {
                ++restarts;
                ++standard_changes;
            } else if (revision==previous || elapsed<spacing_) {
                decision.report=*prior;
                return true;
            } else if (maximum_gap_ && elapsed>maximum_gap_) ++restarts;
            else points=*history;
        }
        points.emplace_back(Object{{"revision",Value(std::to_string(revision))},{"time",Value(std::to_string(time))},
            {"met",Value(passed)}});
        if (objective) {
            const auto* version=Member(*objective,"version");
            if (version) std::get<Object>(points.back().data).emplace_back("objective_version",*version);
        }
        u64 hits{},best{},current{};
        for (const auto& entry:points) {
            bool met{};
            if (!core::common_detail::ReadBool(entry,"met",met)) return Error(error,"观察记录缺少达标结果");
            if (met) {
                ++hits;
                ++current;
                best=(std::max)(best,current);
            } else current=0;
        }
        decision.changed=true;
        decision.complete=points.size()==size_;
        decision.satisfied=decision.complete && (mode_=="consecutive"?best:hits)>=required_;
        decision.proceed=decision.complete && (decision.satisfied || failure_=="continue");
        Object metrics{{"observed",N(points.size())},{"samples",N(size_)},{"matched",N(hits)},
            {"current_streak",N(current)},{"longest_streak",N(best)},{"mode",Value(mode_)},
            {"required",N(required_)},{"spacing",N(spacing_)},{"restarts",N(restarts)},
            {"complete",Value(decision.complete)},{"on_unmet",Value(failure_)},{"points",Value(std::move(points))}};
        if (criterion) metrics.emplace_back("criteria_id",*criterion);
        if (objective) metrics.emplace_back("objective",*objective);
        if (standard_changes) metrics.emplace_back("standard_changes",N(standard_changes));
        if (maximum_gap_) metrics.emplace_back("max_gap",N(maximum_gap_));
        if (decision.complete) metrics.emplace_back("satisfied",Value(decision.satisfied));
        decision.report=Value(std::move(metrics));
        return true;
    }
};

} // namespace worldloom::package
