#pragma once
#include <worldloom/core/operation_progress.hpp>

#include "authoring_blueprint.hpp"
#include "authoring_pipeline.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"
#include "world_reads.hpp"
#include "authoring_schema.hpp"
#include "../worldloom-runtime/runtime_support.hpp"
#include "../worldloom-runtime/typed_expression.hpp"
#include <worldloom/package/objective.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace worldloom::apps::authoring {

// The author selects scalar leaves. Evaluation reads the changing world,
// including its generated objects and pending actions, at declared boundaries.
class DesignSearch {
    using Value=core::Value;
    using Object=Value::Object;
    using Array=Value::Array;
    using Scalar=kernel::PropertyValue;
    using Size=std::size_t;
    using Position=std::vector<Size>;
    using Prepare=std::function<std::unique_ptr<HostedWorldSession>(const Value&,std::string&)>;
    struct Variable {
        Value* cell{};
        Value original;
        Array domain;
        std::string name;
        Size initial{};
    };
    struct Target {
        std::vector<kernel::PersistentIdentity> subjects;
        core::u32 field{};
        std::string op,aggregate;
        Value source,query;
        std::vector<computation::Probe> probes;
        double weight{1};
        core::u64 at{};
        bool throughout{},required{},disjunction{};
        std::vector<package::ObjectiveCondition> predicates;
    };
    struct Trajectory {
        std::string id,title;
        double weight{1.0};
        Array timeline;
        std::vector<Target> targets;
    };
    struct Score {
        double distance{};
        Size missed{},changed{},required_misses{};
        std::vector<double> gaps;
        Array metrics,outcomes;
        struct Span {
            Size position{};
            core::u64 observed{},missed{},first_miss{};
            double worst{-1};
            bool failed{};
        };
        std::map<Size,Span> spans;
        void Summarize() {
            for (const auto& [_,item]:spans) {
                auto& row=std::get<Object>(metrics.at(item.position).data);
                row.emplace_back("observed",sub_detail::DecU64(item.observed));
                row.emplace_back("missed",sub_detail::DecU64(item.missed));
                if (item.missed) row.emplace_back("first_miss",sub_detail::DecU64(item.first_miss));
            }
        }
        auto Rank() const {return std::tuple{required_misses!=0,required_misses,missed!=0,distance,missed,changed};}
    };
    std::vector<Variable> variables_;
    std::vector<Trajectory> routes_;
    Size observations_{};
    core::u64 length_{};
    bool worst_{};
    double weights_{};
    core::u64 limit_{32},combinations_{1};
    bool closest_{};
    std::string basis_,selection_;

    static bool Fail(std::string& error,std::string reason) {
        error=std::move(reason);
        return false;
    }
    static Value* Child(Value& root,std::string_view key) {
        auto* items=std::get_if<Object>(&root.data);
        if (items) for (auto& [name,value]:*items) if (name==key) return &value;
        return nullptr;
    }
    static Array* Rows(Value& root,std::string_view key) {
        auto* p=Child(root,key);
        return p ? std::get_if<Array>(&p->data) : nullptr;
    }
    static const Array* List(const Value& root,std::string_view key) {
        const auto* p=core::Member(root,key);
        return p ? std::get_if<Array>(&p->data) : nullptr;
    }
    static bool Known(const Value& obj,std::initializer_list<std::string_view> keys) {
        const auto* rows=std::get_if<Object>(&obj.data);
        return rows && std::all_of(rows->begin(),rows->end(),[&](const auto& item){
            return std::find(keys.begin(),keys.end(),item.first)!=keys.end();
        });
    }

    static std::optional<Size> Locate(const Value& row,std::string_view key,const Array& table) {
        if (!core::Member(row,key)) return {};
        core::u64 n{};
        if (sub_detail::ReadU64Json(row,key,n) && n && n<=table.size()) return static_cast<Size>(n-1);
        const auto label=authoring_schema::Str(row,key);
        if (label.empty()) return {};
        std::optional<Size> found;
        for (Size i=0;i<table.size();++i) {
            if (authoring_schema::Str(table[i],"name")!=label &&
                (key!="field" || authoring_schema::Str(table[i],"semantic")!=label)) continue;
            if (found) return {};
            found=i;
        }
        return found;
    }

    static bool ReadNumber(const Value& row,std::string_view key,double& out) {
        const auto* raw=core::Member(row,key);
        Scalar value;
        if (!raw || !computation::typed::FromJson(*raw,value) || !value.IsNumeric()) return false;
        out=computation::typed::Real(value);
        return true;
    }

    bool ReadVariable(Value& proposal,const Value& row,Variable& variable,std::string& error) {
        using authoring_schema::Str;
        const auto param=Str(row,"parameter");
        const bool action=core::Member(row,"action")!=nullptr;
        const bool law=core::Member(row,"law")!=nullptr;
        const bool path=core::Member(row,"path")!=nullptr;
        if (!Known(row,{"entity","field","law","action","parameter","values","min","max","step","path"}) ||
            (path && !Known(row,{"path","values","min","max","step"})) || (action && law) || ((action || law) && (core::Member(row,"entity") || core::Member(row,"field"))))
            return Fail(error,"每个变量只选择一个初始属性、法则参数或行动参数");
        if (path) {
            const auto* parts=List(row,"path");
            if (!parts || parts->empty() || parts->size()>32) return Fail(error,"调整路径需要 1 至 32 项名称或序号");
            auto* item=&proposal;
            for (const auto& part:*parts) {
                if (!variable.name.empty()) variable.name+=" / ";
                if (const auto* key=std::get_if<std::string>(&part.data)) {
                    variable.name+=*key;
                    item=Child(*item,*key);
                } else {
                    auto* values=std::get_if<Array>(&item->data);
                    const auto* number=std::get_if<core::Decimal>(&part.data);
                    core::u64 n{};
                    if (!values || !number || !core::ParseJsonInteger(number->text,n) || !n || n>values->size())
                        return Fail(error,"调整路径中的序号从 1 开始，且必须指向已有的项");
                    variable.name+=number->text;
                    item=&(*values)[static_cast<Size>(n-1)];
                }
                if (!item) return Fail(error,"调整路径不存在 "+variable.name);
            }
            variable.cell=item;
        } else if (action || law) {
            auto* rows=Rows(proposal,action ? "actions" : "laws");
            const auto index=rows ? Locate(row,action ? "action" : "law",*rows) : std::nullopt;
            if (!index || (action && param!="duration" && param!="elapsed" && param!="reserve") ||
                (law && param!="amount" && param!="period" && param!="threshold" && param!="otherwise"))
                return Fail(error,"请从作品中选择已有的法则和参数");
            auto& definition=(*rows)[*index];
            auto* base=action && param=="reserve" ? Child(definition,"reserve") : &definition;
            variable.cell=base ? Child(*base,param=="reserve" ? "amount" : param) : nullptr;
            variable.name=Str(definition,"name")+" · "+param;
        } else {
            auto* objects=Rows(proposal,"entities");
            const auto* fields=List(proposal,"fields");
            const auto entity=objects ? Locate(row,"entity",*objects) : std::nullopt;
            const auto field=fields ? Locate(row,"field",*fields) : std::nullopt;
            if (!entity || !field || core::Member(row,"parameter")) return Fail(error,"请选择已有的对象和属性");
            auto& item=(*objects)[*entity];
            auto* values=Rows(item,"values");
            if (values && *field<values->size()) variable.cell=&(*values)[*field];
            variable.name=Str(item,"name")+" · "+Str((*fields)[*field],"name");
        }
        Scalar old;
        if (!variable.cell || !computation::typed::FromJson(*variable.cell,old)) return Fail(error,"未找到可调整的初始值 "+variable.name);
        variable.original=*variable.cell;
        if (const auto* choices=List(row,"values")) {
            if (core::Member(row,"min") || core::Member(row,"max") || core::Member(row,"step") ||
                choices->empty() || choices->size()>256) return Fail(error,"请提供 1 至 256 个候选值，或指定范围与步长");
            for (const auto& choice:*choices) {
                Scalar item;
                if (!computation::typed::FromJson(choice,item) ||
                    (!(old.IsNumeric() && item.IsNumeric()) && item.Kind()!=old.Kind()))
                    return Fail(error,variable.name+" 的候选类型与原值不同");
                if (std::find(variable.domain.begin(),variable.domain.end(),choice)!=variable.domain.end())
                    return Fail(error,variable.name+" 的候选值重复");
                variable.domain.push_back(choice);
            }
        } else {
            double lo{},hi{},step{};
            if (core::Member(row,"values") || !old.IsNumeric() || !ReadNumber(row,"min",lo) || !ReadNumber(row,"max",hi) ||
                !ReadNumber(row,"step",step) || lo>hi || step<=0 || (hi-lo)/step>65535)
                return Fail(error,"数值范围需要上下限和正步长，单个变量最多 65536 个位置");
            const double count=(hi-lo)/step;
            const auto upper=static_cast<Size>(std::floor(count+8*std::numeric_limits<double>::epsilon()*(std::max)(1.0,count)));
            for (Size i=0;i<=upper;++i) {
                const double x=(std::min)(hi,std::fma(static_cast<double>(i),step,lo));
                const auto choice=computation::typed::ToJson(Scalar(x));
                if (!variable.domain.empty() && variable.domain.back()==choice) return Fail(error,"步长小于可表示的数值精度");
                variable.domain.push_back(choice);
            }
        }
        const auto found=std::find(variable.domain.begin(),variable.domain.end(),variable.original);
        if (found!=variable.domain.end()) variable.initial=static_cast<Size>(found-variable.domain.begin());
        else if (old.IsNumeric()) {
            double best=(std::numeric_limits<double>::max)();
            for (Size i=0;i<variable.domain.size();++i) {
                Scalar value;
                if (!computation::typed::FromJson(variable.domain[i],value)) return Fail(error,"候选值超出精确范围");
                const auto gap=std::abs(computation::typed::Real(value)-computation::typed::Real(old));
                if (gap<best) {best=gap;variable.initial=i;}
            }
        }
        combinations_=(std::min)(core::u64{257},combinations_*static_cast<core::u64>(variable.domain.size()));
        return true;
    }

    static bool ReadTarget(const Value& row,const Value& proposal,const Array& fields,Trajectory& route,std::string& error) {
        using authoring_schema::Str;
        if (!Known(row,{"entity","category","field","aggregate","op","value","tolerance","weight","at",
                        "query","metric","probe","generated","throughout","required"}) ||
            !core::Member(row,"value")) return Fail(error,"结果目标需要具体的观测与期望值");
        Target metric;
        metric.op=Str(row,"op");
        if (metric.op!="eq" && metric.op!="ne" && metric.op!="lt" && metric.op!="lte" && metric.op!="gt" && metric.op!="gte")
            return Fail(error,"目标比较支持 eq、ne、lt、lte、gt、gte");
        if (core::Member(row,"throughout") && !core::common_detail::ReadBool(row,"throughout",metric.throughout))
            return Fail(error,"全过程目标应使用布尔开关");
        if (core::Member(row,"required") && !core::common_detail::ReadBool(row,"required",metric.required))
            return Fail(error,"必需目标使用布尔开关");
        metric.at=route.timeline.size();
        if (core::Member(row,"at") && (!sub_detail::ReadU64Json(row,"at",metric.at) || metric.at>route.timeline.size()))
            return Fail(error,"目标观测位置必须在本次行动序列以内，0 表示初始状态");
        if (core::Member(row,"weight") && (!ReadNumber(row,"weight",metric.weight) || metric.weight<=0))
            return Fail(error,"目标权重必须为正数");
        const auto* query=core::Member(row,"query");
        const auto* probe=core::Member(row,"probe");
        if (query || probe) {
            if ((query && probe) || core::Member(row,"field") || core::Member(row,"entity") || core::Member(row,"category") ||
                core::Member(row,"aggregate") || core::Member(row,"generated"))
                return Fail(error,"每项目标只选择一种观测来源");
            if (probe) {
                if (core::Member(row,"metric") || !Known(*probe,{"layer","at","to"}))
                    return Fail(error,"连续场观测需要图层、起点和可选的终点");
                auto data=std::get<Object>(probe->data);
                data.emplace_back("op",Value(metric.op));
                data.emplace_back("value",*core::Member(row,"value"));
                if (const auto* tolerance=core::Member(row,"tolerance")) data.emplace_back("tolerance",*tolerance);
                if (!computation::ReadProbes(Value(Array{Value(std::move(data))}),metric.probes,error)) return false;
            } else {
                const auto op=Str(*query,"op");
                const bool groups=op=="aggregate";
                if ((!groups && op!="relations" && op!="entities" && op!="neighbors") ||
                    !Known(*query,{"op","stage","label","entity_id","direction","type_id","other_id","filter",
                                 "space","retired","measures"})) return Fail(error,"目标查询需要不分页的对象、关系、空间邻域或合计");
                metric.query=*query;
                if (op=="entities" || (groups && !core::Member(*query,"space"))) {
                    auto& spec=std::get<Object>(metric.query.data);
                    if (!core::Member(*query,"retired")) spec.emplace_back("retired",Value(false));
                }
                metric.aggregate=Str(row,"metric");
                if ((groups && metric.aggregate.empty()) || (!groups && core::Member(row,"metric")))
                    return Fail(error,"汇总查询请指定 metric 作为指标名，其他查询直接统计匹配数量");
            }
        } else {
            const auto field=Locate(row,"field",fields);
            if (core::Member(row,"metric") || (!field && (core::Member(row,"field") || Str(row,"aggregate")!="count")) ||
                (field && !std::in_range<core::u32>(*field+1))) return Fail(error,"目标属性不存在或不唯一");
            if (field) metric.field=static_cast<core::u32>(*field+1);
            if (core::Member(row,"entity")) {
                const auto subject=authoring_schema::OpeningSubject::Find(proposal,*core::Member(row,"entity"));
                if (!subject.entry || !field || core::Member(row,"category") || core::Member(row,"aggregate") || core::Member(row,"generated"))
                    return Fail(error,"单个对象的目标需要开局中的对象或具名成员及属性");
                metric.subjects.push_back(kernel::PersistentIdentity{subject.id});
            } else {
                const auto group=Str(row,"category");
                const auto operation=Str(row,"aggregate");
                if ((core::Member(row,"category") && group.empty()) || (operation!="sum" && operation!="mean" &&
                    operation!="min" && operation!="max" && operation!="count")) return Fail(error,"请选择群体目标的统计方式");
                Object filter;
                if (!group.empty()) filter.emplace_back("category",Value(group));
                if (const auto* source=core::Member(row,"generated")) {
                    if (!std::holds_alternative<bool>(source->data)) return Fail(error,"对象来源必须是布尔值");
                    filter.emplace_back("generated",*source);
                }
                Object data{{"retired",Value(false)},{"filter",Value(std::move(filter))}};
                if (metric.field) {
                    metric.aggregate="observed";
                    Value measure(Object{{"field_id",sub_detail::DecU64(metric.field)},{"id",Value(metric.aggregate)},
                        {"op",Value(operation=="count"?"present":operation)}});
                    data.emplace_back("op",Value("aggregate"));
                    data.emplace_back("measures",Value(Array{std::move(measure)}));
                } else data.emplace_back("op",Value("entities"));
                metric.query=Value(std::move(data));
            }
        }
        metric.source=row;
        route.targets.push_back(std::move(metric));
        return true;
    }

    static std::optional<Scalar> Measure(const HostedWorldSession& session,const Target& target,
              std::optional<kernel::WorldSnapshot>& frame,const std::atomic_bool& cancelled,std::string& error) {
        if (!target.subjects.empty()) return session.ActiveRuntime()->ReadField(target.subjects.front(),target.field);
        if (!frame) frame=session.ActiveRuntime()->Snapshot();
        if (!target.probes.empty()) {
            const auto program=session.LayerProgram();
            if (!program) {error="作品没有可观测的连续场";return {};}
            std::vector<double> samples;
            if (!computation::Observe(*program,*frame,session.Timeline().get(),target.probes,samples,error) ||
                samples.size()!=1) return {};
            return Scalar(samples.front());
        }
        const auto operation=authoring_schema::Str(target.query,"op");
        reading::ReadSet dataset;
        const blueprint_play::Perception sight(session,*frame,nullptr);
        if (!reading::Populate(dataset,session,*frame,target.query,operation,true,nullptr,sight,false,0,1,&cancelled,error,true)) return {};
        if (operation!="aggregate") return Scalar(static_cast<core::i64>(dataset.matched));
        if (dataset.rows.empty()) {
            const auto* measures=List(target.query,"measures");
            if (measures) for (const auto& item:*measures) if (authoring_schema::Str(item,"id")==target.aggregate) {
                const auto method=authoring_schema::Str(item,"op");
                if (method=="count" || method=="present" || method=="true_count" || method=="sum") return Scalar(core::i64{0});
            }
            return {};
        }
        Value record;
        if (dataset.rows.size()!=1 || core::ParseJson(dataset.rows.front().text,record)!=core::JsonError::NONE) return {};
        const auto* values=core::Member(record,"values");
        const auto* actual=values?core::Member(*values,target.aggregate):nullptr;
        Scalar result;
        if (!actual || !computation::typed::FromJson(*actual,result)) return {};
        return result;
    }

    static std::optional<package::ObjectiveMatch> AssessGoal(const Target& target,const kernel::WorldSnapshot& frame,
                                                        Array& readings,std::string& error) {
        const bool any=target.disjunction;
        package::ObjectiveMatch outcome{!any,any?(std::numeric_limits<double>::max)():0.};
        for (const auto& condition:target.predicates) {
            const auto reading=condition.ReadAt(frame);
            if (!reading) {
                error="无法取得目标「"+authoring_schema::Str(target.source,"title")+"」的第 "+
                    std::to_string(readings.size()+1)+" 项读数";
                return {};
            }
            const auto& result=reading->decision;
            outcome.satisfied=any?(outcome.satisfied || result.satisfied):(outcome.satisfied && result.satisfied);
            outcome.distance=any?(std::min)(outcome.distance,result.distance):(std::max)(outcome.distance,result.distance);
            readings.emplace_back(Object{{"condition",condition.Spec()},{"actual",authoring_pipeline::EditorValue(reading->actual)},
                {"included",sub_detail::DecU64(reading->included)},{"satisfied",Value(result.satisfied)},
                {"distance",sub_detail::DecF64(result.distance)}});
        }
        return outcome;
    }

    static bool Observe(const Trajectory& route,const HostedWorldSession& session,core::u64 at,Score& score,std::string& error,const std::atomic_bool& cancelled) {
        std::optional<kernel::WorldSnapshot> state;
        for (Size i=0;i<route.targets.size();++i) {
            const auto& target=route.targets[i];
            if (target.at!=at && (!target.throughout || at>target.at)) continue;
            if (cancelled.load()) return false;
            std::optional<Scalar> actual;
            std::optional<package::ObjectiveMatch> match;
            Array readings;
            if (target.predicates.empty()) {
                actual=Measure(session,target,state,cancelled,error);
                if (!actual) return Fail(error,error.empty()?"目标位置缺少可读取的属性或无法汇总":error);
                match=package::Objective::Compare(*actual,target.source,target.op);
            } else {
                if (!state) state=session.ActiveRuntime()->Snapshot();
                match=AssessGoal(target,*state,readings,error);
                if (!match) return false;
                actual=Scalar(match->satisfied);
            }
            if (!match) return Fail(error,"目标属性和期望值的类型或比较方式不兼容");
            const auto gap=match->distance/(target.throughout?static_cast<double>(target.at+1):1.);
            score.gaps[i]+=gap;
            score.distance+=target.weight*gap;
            if (!std::isfinite(score.distance) || !std::isfinite(score.gaps[i])) return Fail(error,"加权目标距离超出有限数值范围");
            Size position=score.metrics.size();
            if (target.throughout) {
                auto& span=score.spans[i];
                if (!span.observed) span.position=position;
                ++span.observed;
                const bool first_failure=!match->satisfied && !span.failed;
                if (!match->satisfied) ++span.missed;
                if (first_failure) {
                    ++score.missed;
                    if (target.required) ++score.required_misses;
                    span.first_miss=at;
                    span.failed=true;
                }
                if (!first_failure && ((span.failed && match->satisfied) || match->distance<=span.worst)) continue;
                span.worst=match->distance;
                position=span.position;
            } else if (!match->satisfied) {
                ++score.missed;
                if (target.required) ++score.required_misses;
            }
            if (position==score.metrics.size()) score.metrics.emplace_back();
            score.metrics[position]=Value(Object{{"target",target.source},{"index",sub_detail::DecU64(i+1)},{"at",sub_detail::DecU64(at)},
                {"world_time",sub_detail::DecI64(session.ActiveRuntime()->GetWorldTime())},
                {"actual",authoring_pipeline::EditorValue(*actual)},{"satisfied",Value(match->satisfied)},
                {"distance",authoring_pipeline::EditorValue(Scalar(match->distance))}});
            if (!readings.empty()) std::get<Object>(score.metrics[position].data).emplace_back("conditions",Value(std::move(readings)));
        }
        return true;
    }

    bool Traverse(const Trajectory& route,const Value& proposal,const Prepare& prepare,const std::atomic_bool& cancelled,
             core::u64& charged,Score& score,std::string& error) const {
        auto session=prepare(proposal,error);
        if (!session || !Observe(route,*session,0,score,error,cancelled)) return false;
        bool readable=true;
        std::string issue;
        const bool ran=authoring_pipeline::ReplayInputs(*session,route.timeline,
            [&](HostedWorldSession& world,const kernel::ActionRequest& request) {
                if (!readable || cancelled.load()) return kernel::ActionReceipt{};
                return runtime_detail::SubmitSessionAction(world,request);
            },issue,nullptr,[&](const HostedWorldSession& current,core::u64 at) {
                ++charged;
                if (readable) readable=Observe(route,current,at,score,error,cancelled);
            });
        if (readable && !ran) error=std::move(issue);
        if (ran && readable) score.Summarize();
        return ran && readable && !cancelled.load();
    }

    bool Run(const Value& proposal,const Prepare& prepare,const std::atomic_bool& cancelled,
             core::u64& charged,Score& score,std::string& error) const {
        score.gaps.reserve(observations_);
        for (const auto& route:routes_) {
            if (cancelled.load()) return false;
            Score result;
            result.gaps.resize(route.targets.size());
            if (!Traverse(route,proposal,prepare,cancelled,charged,result,error)) {
                if (!route.id.empty() && !error.empty()) error=route.title+" · "+error;
                return false;
            }
            score.missed+=result.missed;
            score.required_misses+=result.required_misses;
            score.gaps.insert(score.gaps.end(),result.gaps.begin(),result.gaps.end());
            score.distance=worst_?(std::max)(score.distance,result.distance):
                std::fma(route.weight/weights_,result.distance,score.distance);
            if (!std::isfinite(score.distance)) return Fail(error,"路线距离超出数值范围");
            for (auto& item:result.metrics) {
                if (!route.id.empty()) {
                    auto& fields=std::get<Object>(item.data);
                    fields.emplace_back("route",Value(route.id));
                    fields.emplace_back("route_title",Value(route.title));
                }
                score.metrics.push_back(std::move(item));
            }
            if (!route.id.empty()) score.outcomes.emplace_back(Object{{"id",Value(route.id)},{"title",Value(route.title)},
                {"weight",sub_detail::DecF64(route.weight)},{"steps",sub_detail::DecU64(route.timeline.size())},
                {"unmet",sub_detail::DecU64(result.missed)},{"required_misses",sub_detail::DecU64(result.required_misses)},
                {"weighted_distance",sub_detail::DecF64(result.distance)},{"satisfied",Value(!result.missed)}});
        }
        return !cancelled.load();
    }

    Position Next(core::u64 index,const Position& best) const {
        // Enumerate finite small grids exactly. Larger spaces alternate a
        // low-discrepancy sequence with shrinking polls around the incumbent.
        static constexpr std::array<core::u64,12> primes{2,3,5,7,11,13,17,19,23,29,31,37};
        Position point;
        const bool exact=combinations_<=limit_;
        const bool local=!best.empty() && index%3!=0;
        const Size poll=static_cast<Size>(index/3)*2+(index%3==2 ? 1 : 0);
        for (Size i=0;i<variables_.size();++i) {
            const auto& variable=variables_[i];
            const auto n=variable.domain.size();
            if (exact) {
                point.push_back(static_cast<Size>(index%n));
                index/=n;
            } else if (!index) point.push_back(variable.initial);
            else if (local) {
                const auto radius=(std::max)(Size{1},n>>(std::min)(Size{16},1+poll/(2*variables_.size())));
                const auto center=best[i];
                if (poll/2%variables_.size()!=i) point.push_back(center);
                else if (poll%2) point.push_back((std::min)(n-1,center+radius));
                else point.push_back(center>radius ? center-radius : 0);
            } else {
                const auto base=primes[i];
                double fraction{},scale=1;
                for (auto number=index;number;number/=base) {
                    scale/=static_cast<double>(base);
                    fraction+=static_cast<double>(number%base)*scale;
                }
                point.push_back((std::min)(n-1,static_cast<Size>(fraction*static_cast<double>(n))));
            }
        }
        return point;
    }

public:
    // A numeric slot in a shared criterion refers to the common source.
    // Remap only world references, never numeric values inside action payloads.
    static bool BindComparison(const Value& before,const Value& after,Value& options,std::string& error) {
        using authoring_schema::Str;
        if (Str(before,"kind")!="blueprint" || Str(after,"kind")!="blueprint")
            return Fail(error,"比较方案需要共同的通用世界定义");
        const Array empty;
        const auto rows=[&](const Value& world,const char* key)->const Array& {
            const auto* list=List(world,key);
            return list?*list:empty;
        };
        const auto remap=[&](const char* table,Value& value) {
            core::u64 id{};
            const auto* number=std::get_if<core::Decimal>(&value.data);
            const auto* text=std::get_if<std::string>(&value.data);
            if ((!number && !text) || !core::ParseJsonInteger(number?number->text:*text,id) || !id) return true;
            const auto& source=rows(before,table);
            const auto& candidate=rows(after,table);
            const std::string kind=table;
            if (kind=="entities" && id>=(core::u64{1}<<31)) return true;
            if (id>source.size()) return Fail(error,"共同定义没有 "+kind+" 第 "+std::to_string(id)+" 项，请按名称引用新增项");
            const auto index=static_cast<Size>(id-1);
            const auto name=Str(source[index],"name");
            const auto named=[&](const auto& row){return Str(row,"name")==name;};
            if (index<candidate.size() && source[index]==candidate[index]) return true;
            if (name.empty() || std::count_if(source.begin(),source.end(),named)!=1 ||
                std::count_if(candidate.begin(),candidate.end(),named)!=1)
                return Fail(error,"比较时无法唯一匹配 "+kind+" 第 "+std::to_string(id)+" 项 "+name);
            const auto item=std::find_if(candidate.begin(),candidate.end(),named);
            const auto target=static_cast<core::u64>(item-candidate.begin())+1;
            if (kind=="fields") for (const auto key:{"kind","unit","semantic"}) {
                auto x=Str(source[index],key),y=Str(*item,key);
                if (std::string_view(key)=="kind") {
                    if (x.empty()) x="int";
                    if (y.empty()) y="int";
                }
                if (x!=y) return Fail(error,"不同方案中的观测属性类型、单位或语义不一致 "+name);
            }
            value=sub_detail::DecU64(target);
            return true;
        };
        const auto address=[&](Value& item,const char* name,const char* table) {
            auto* value=Child(item,name);
            return !value || remap(table,*value);
        };
        const auto ids=authoring_blueprint::ResolveRuleNumbers(before);
        if (!ids.error.empty()) return Fail(error,ids.error);
        if (auto* commands=Rows(options,"timeline")) for (auto& command:*commands) {
            if (Str(command,"op")!="act") continue;
            if (!address(command,"actor","entities") || !address(command,"target","entities")) return false;
            if (!core::Member(command,"rule_id")) continue;
            core::u64 rule{};
            if (!sub_detail::ReadU64Json(command,"rule_id",rule)) return Fail(error,"比较行动需要有效编号");
            const auto action=std::find_if(ids.actions.begin(),ids.actions.end(),[&](const auto& pair){return pair.second==rule;});
            if (action==ids.actions.end()) return Fail(error,"共同定义没有行动 #"+std::to_string(rule)+"，请用 action_name 指定新行动");
            auto& items=std::get<Object>(command.data);
            if (core::Member(command,"action_name")) {
                if (Str(command,"action_name")!=action->first) return Fail(error,"行动名称和共同定义中的编号不一致");
            } else items.emplace_back("action_name",Value(action->first));
            std::erase_if(items,[](const auto& kv){return kv.first=="rule_id";});
        }
        if (auto* vars=Rows(options,"variables")) for (auto& row:*vars) {
            if (!address(row,"entity","entities") || !address(row,"field","fields") ||
                !address(row,"action","actions") || !address(row,"law","laws")) return false;
            if (auto* path=Rows(row,"path");path && path->size()>=2) {
                const auto* table=std::get_if<std::string>(&path->front().data);
                if (!table || (*table!="entities" && *table!="fields" && *table!="actions" && *table!="laws")) continue;
                if (!remap(table->c_str(),path->at(1))) return false;
                if (*table=="entities" && path->size()==4 && path->at(2)==Value("values") && !remap("fields",path->at(3)))
                    return false;
            }
        }
        const auto location=[&](Value& point) {
            return address(point,"entity_id","entities") && address(point,"x_field","fields") &&
                address(point,"y_field","fields") && address(point,"z_field","fields");
        };
        if (auto* targets=Rows(options,"targets")) for (auto& row:*targets) {
            if (!address(row,"entity","entities") || !address(row,"field","fields")) return false;
            if (auto* probe=Child(row,"probe")) for (const auto key:{"at","to"})
                if (auto* point=Child(*probe,key);point && !location(*point)) return false;
            auto* query=Child(row,"query");
            if (!query) continue;
            if (!address(*query,"entity_id","entities") || !address(*query,"other_id","entities")) return false;
            if (auto* measures=Rows(*query,"measures")) for (auto& item:*measures)
                if (!address(item,"field_id","fields")) return false;
            if (auto* space=Child(*query,"space")) {
                if (!location(*space)) return false;
                if (auto* where=Child(*space,"where");where && !address(*where,"field","fields")) return false;
            }
            if (auto* filter=Child(*query,"filter")) {
                if (auto* fields=Rows(*filter,"fields")) for (auto& field:*fields) if (!remap("fields",field)) return false;
                if (auto* objects=Rows(*filter,"objects")) for (auto& subject:*objects) if (!remap("entities",subject)) return false;
                if (auto* where=Rows(*filter,"where")) for (auto& test:*where)
                    if (!address(test,"field_id","fields")) return false;
                if (auto* anchor=Child(*filter,"adjacent");anchor && !address(*anchor,"entity_id","entities")) return false;
            }
        }
        if (auto* paths=Rows(options,"routes")) for (auto& path:*paths) {
            if (core::Member(path,"routes")) return Fail(error,"行动路线不能嵌套");
            if (!BindComparison(before,after,path,error)) return false;
        }
        return true;
    }

    bool Read(Value& proposal,const Value& options,core::u64 steps,std::string& error,
              const Value* objective=nullptr,bool required=true) {
        const Array fixed;
        const auto* vars=core::Member(options,"variables")?List(options,"variables"):&fixed;
        const auto* goals=core::Member(options,"targets")?List(options,"targets"):&fixed;
        const auto* fields=List(proposal,"fields");
        const auto* objects=List(proposal,"entities");
        const auto mode=authoring_schema::Str(options,"mode");
        if (authoring_schema::Str(proposal,"kind")!="blueprint" || !objects || !fields)
            return Fail(error,"结果寻优需要通用蓝图");
        if (!Known(options,{"variables","targets","timeline","mode","max_trials","selection","routes","balance"}) ||
            !vars || vars->size()>12 || !goals || goals->size()>64 ||
            (core::Member(options,"mode") && mode!="match" && mode!="nearest") ||
            (core::Member(options,"max_trials") && (!sub_detail::ReadU64Json(options,"max_trials",limit_) || !limit_ || limit_>256)))
            return Fail(error,"请指定至多 12 个变量、1 至 64 个目标、1 至 256 组试运行，mode 可选 match 或 nearest");
        closest_=mode=="nearest";
        if (core::Member(options,"selection")) {
            selection_=authoring_schema::Str(options,"selection");
            if (selection_.empty()) return Fail(error,"选择参数方案需要候选标识");
        }
        package::WorldObjective registered;
        std::vector<package::ObjectiveCondition> predicates;
        Value problem=options;
        if (objective) {
            const auto* spec=core::Member(*objective,"criteria");
            const auto* ref=core::Member(*objective,"objective");
            if (!spec || !ref || !registered.Read(*spec,predicates,error) || registered.view!="author")
                return Fail(error,error.empty()?"只可按作者视角登记的世界目标比较创作结果":error);
            std::get<Object>(problem.data).emplace_back("objective",*ref);
        }

        std::erase_if(std::get<Object>(problem.data),[](const auto& row){return row.first=="selection";});
        if (!core::ComputeValueContentId(Value(Array{proposal,std::move(problem),sub_detail::DecU64(steps)}),basis_))
            return Fail(error,"无法固定当前参数范围及目标");
        std::set<Value*> cells;
        for (const auto& item:*vars) {
            auto& variable=variables_.emplace_back();
            if (!ReadVariable(proposal,item,variable,error)) return false;
            if (!cells.insert(variable.cell).second) return Fail(error,"请勿重复调整同一个参数");
        }
        const auto* choices=List(options,"routes");
        if (core::Member(options,"routes") && (!choices || choices->empty() || choices->size()>16))
            return Fail(error,"请指定 1 至 16 条行动路线");
        const auto aggregation=authoring_schema::Str(options,"balance");
        if (core::Member(options,"balance") && (!choices || (aggregation!="average" && aggregation!="worst")))
            return Fail(error,"路线距离可选按权重平均 average 或取最差路线 worst");
        worst_=aggregation=="worst";
        Array common;
        if (core::Member(options,"timeline")) {
            const auto* input=List(options,"timeline");
            if (!input || input->size()>1000) return Fail(error,"行动序列至多 1000 项");
            common=*input;
        } else if (!choices) common.assign(static_cast<Size>(steps),Value(Object{{"op",Value("step")}}));
        std::set<std::string> route_ids;
        for (Size index=0;index<(choices?choices->size():1);++index) {
            auto& route=routes_.emplace_back();
            route.timeline=common;
            const auto* more=&fixed;
            if (choices) {
                const auto& choice=choices->at(index);
                route.id=authoring_schema::Str(choice,"id");
                route.title=authoring_schema::Str(choice,"title");
                if (route.title.empty()) route.title=route.id;
                const auto* suffix=List(choice,"timeline");
                if (core::Member(choice,"targets")) more=List(choice,"targets");
                if (!Known(choice,{"id","title","timeline","targets","weight"}) || route.id.empty() ||
                    route.id.size()>128 || route.title.size()>256 || !route_ids.insert(route.id).second || !suffix || !more ||
                    route.timeline.size()+suffix->size()>1000 || more->size()+goals->size()>64)
                    return Fail(error,"路线需要唯一标识和后续行动。包含共同部分后每条至多 1000 项行动和 64 项结果目标");
                if (core::Member(choice,"weight") && (worst_ || !ReadNumber(choice,"weight",route.weight) ||
                    route.weight<=0. || !std::isfinite(route.weight)))
                    return Fail(error,"只有按权重平均时可以给路线指定正数权重");
                route.timeline.insert(route.timeline.end(),suffix->begin(),suffix->end());
            }
            if (more->empty() && goals->empty() && !objective) return Fail(error,"每条路线至少需要一个共同或独立目标");
            for (const auto& item:*goals) if (!ReadTarget(item,proposal,*fields,route,error)) return false;
            for (const auto& item:*more) if (!ReadTarget(item,proposal,*fields,route,error)) return false;
            if (objective) {
                auto& target=route.targets.emplace_back();
                target.required=required;
                target.predicates=predicates;
                target.disjunction=registered.mode=="any";
                target.at=route.timeline.size();
                target.source=Value(Object{{"objective",*core::Member(*objective,"objective")},
                    {"title",Value(authoring_schema::Str(*objective,"title"))},{"mode",Value(registered.mode)},
                    {"required",Value(required)},{"op",Value("eq")},{"value",Value(true)}});
            }
            observations_+=route.targets.size();
            if (observations_>256) return Fail(error,"所有路线合计至多 256 项结果目标");
            length_+=static_cast<core::u64>(route.timeline.size());
            weights_+=route.weight;
            if (!std::isfinite(weights_)) return Fail(error,"路线权重之和超出数值范围");
        }
        return true;
    }

    core::u64 Reservation() const {
        return (std::min)(limit_,combinations_)*length_;
    }

    bool Select(Value& proposal,const Prepare& prepare,const std::atomic_bool& cancelled,
                core::u64& charged,Value& result,std::string& error) const {
        if (variables_.empty()) {
            Score score;
            if (!Run(proposal,prepare,cancelled,charged,score,error)) return false;
            const bool eligible=!score.required_misses && (closest_ || !score.missed);
            std::string identity;
            if (!core::ComputeValueContentId(Value(Array{Value(basis_),Value(score.metrics)}),identity))
                return Fail(error,"无法固定候选方案的读数");
            if (!selection_.empty() && identity!=selection_) return Fail(error,"当前来源或模型计算结果已改变");
            result=Value(Object{{"satisfied",Value(!score.missed)},{"eligible",Value(eligible)},{"changed",sub_detail::DecU64(0)},
                {"attempts",sub_detail::DecU64(1)},{"ineligible",sub_detail::DecU64(eligible?0u:1u)},{"exhaustive",Value(true)},
                {"rejected",sub_detail::DecU64(0)},{"unmet",sub_detail::DecU64(score.missed)},
                {"required_misses",sub_detail::DecU64(score.required_misses)},{"parameters",Value(Array{})},
                {"routes",Value(std::move(score.outcomes))},{"balance",Value(worst_?"worst":"average")},{"measurements",Value(std::move(score.metrics))},{"selection",Value(std::move(identity))},
                {"weighted_distance",authoring_pipeline::EditorValue(Scalar(score.distance))}});
            return eligible || Fail(error,"当前方案未满足必需的结果目标");
        }
        struct Candidate {
            std::string id;
            Position position;
            Size changed{},missed{};
            double weighted{};
            std::vector<double> gap;
            bool Dominates(const Candidate& other) const {
                if (changed>other.changed || missed>other.missed) return false;
                for (Size i=0;i<gap.size();++i) if (gap[i]>other.gap[i]) return false;
                return true;
            }
        };
        std::vector<Candidate> frontier;
        Position best,chosen;
        Score score,preferred;
        std::set<Position> tried;
        core::u64 rejected{},ineligible{};
        std::string reason,best_id;
        const auto parameters=[&](const Position& point) {
            Array values;
            for (Size i=0;i<point.size();++i) {
                const auto& variable=variables_[i];
                values.emplace_back(Object{{"name",Value(variable.name)},{"before",variable.original},
                    {"value",variable.domain[point[i]]}});
            }
            return values;
        };
        for (core::u64 k=0;k<limit_*32 && tried.size()<limit_ && tried.size()<combinations_;++k) {
            if (cancelled.load()) return false;
            auto position=Next(k,best);
            if (!tried.insert(position).second) continue;
            core::OperationProgress::Report("参数组合",tried.size(),(std::min)(limit_,combinations_));
            Score current;
            for (Size i=0;i<position.size();++i) {
                const auto& slot=variables_[i];
                *slot.cell=slot.domain[position[i]];
                if (*slot.cell!=slot.original) ++current.changed;
            }
            std::string issue;
            if (!Run(proposal,prepare,cancelled,charged,current,issue)) {
                ++rejected;
                if (reason.empty()) reason=std::move(issue);
                continue;
            }
            const bool eligible=current.required_misses==0 && (closest_ || !current.missed);
            std::string id;
            if (!core::ComputeValueContentId(Value(Array{Value(basis_),Value(parameters(position)),Value(current.metrics)}),id))
                return Fail(error,"无法固定目标候选和观测值");
            if (eligible) {
                Candidate candidate{id,position,current.changed,current.missed,current.distance,current.gaps};
                if (std::none_of(frontier.begin(),frontier.end(),[&](const auto& item){return item.Dominates(candidate);})) {
                    std::erase_if(frontier,[&](const auto& item){return candidate.Dominates(item);});
                    frontier.push_back(std::move(candidate));
                }
                if (id==selection_) {chosen=position;preferred=current;}
            } else ++ineligible;
            if (best.empty() || current.Rank()<score.Rank()) {
                best=std::move(position);
                score=std::move(current);
                best_id=std::move(id);
                if (!score.missed && !score.changed) break;
            }
        }
        if (cancelled.load()) return false;
        if (best.empty()) return Fail(error,reason.empty()?"本次没有可执行的候选":reason);
        if (!selection_.empty()) {
            if (chosen.empty() || !std::any_of(frontier.begin(),frontier.end(),[&](const auto& point){
                return point.id==selection_;
            })) return Fail(error,"已选参数方案、可选范围或实际读数发生变化，请重新获取候选");
            best=std::move(chosen);
            score=std::move(preferred);
            best_id=selection_;
        }
        const bool eligible=!score.required_misses && (closest_ || !score.missed);
        Object report{{"satisfied",Value(!score.missed)},{"eligible",Value(eligible)},
            {"attempts",sub_detail::DecU64(tried.size())},{"ineligible",sub_detail::DecU64(ineligible)},
            {"exhaustive",Value(tried.size()==combinations_)},{"rejected",sub_detail::DecU64(rejected)},
            {"weighted_distance",authoring_pipeline::EditorValue(Scalar(score.distance))},
            {"unmet",sub_detail::DecU64(score.missed)},{"required_misses",sub_detail::DecU64(score.required_misses)},
            {"changed",sub_detail::DecU64(score.changed)},{"parameters",Value(parameters(best))},{"routes",Value(std::move(score.outcomes))},{"balance",Value(worst_?"worst":"average")},{"measurements",Value(std::move(score.metrics))}};
        if (rejected) report.emplace_back("first_rejection",Value(reason));
        if (!eligible) {
            result=Value(std::move(report));
            return Fail(error,"本次尝试 "+std::to_string(tried.size())+" 组参数，最接近的方案仍有 "+
                std::to_string(closest_?score.required_misses:score.missed)+" 项必需目标未满足");
        }
        std::sort(frontier.begin(),frontier.end(),[](const auto& a,const auto& b) {
            return std::tie(a.weighted,a.missed,a.changed,a.id)<std::tie(b.weighted,b.missed,b.changed,b.id);
        });
        Array alternatives;
        for (const auto& option:frontier) {
            if (option.id==best_id) continue;
            Array gaps;
            for (const auto value:option.gap) gaps.push_back(authoring_pipeline::EditorValue(Scalar(value)));
            alternatives.emplace_back(Object{{"selection",Value(option.id)},{"parameters",Value(parameters(option.position))},
                {"unmet",sub_detail::DecU64(option.missed)},{"changed",sub_detail::DecU64(option.changed)},
                {"weighted_distance",authoring_pipeline::EditorValue(Scalar(option.weighted))},{"distances",Value(std::move(gaps))}});
        }
        report.emplace_back("selection",Value(best_id));
        report.emplace_back("alternatives",Value(std::move(alternatives)));
        for (Size i=0;i<best.size();++i) *variables_[i].cell=variables_[i].domain[best[i]];
        result=Value(std::move(report));
        return true;
    }
};

} // namespace worldloom::apps::authoring
