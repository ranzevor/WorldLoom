#pragma once

#include <worldloom/core/json.hpp>
#include <worldloom/package/objective_window.hpp>
#include <worldloom/core/common_schema.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace worldloom::package {

class TaskProgram {
    using Value=core::Value;
    using Array=Value::Array;
    using Object=Value::Object;

    static bool Fail(std::string& error,std::string message) {
        error=std::move(message);
        return false;
    }

    static bool ValidPath(const Value& raw) {
        const auto* items=std::get_if<Array>(&raw.data);
        if (!items || items->size()>24) return false;
        for (const auto& item:*items) {
            if (const auto* name=std::get_if<std::string>(&item.data)) {
                if (name->empty()) return false;
            } else {
                const auto* n=std::get_if<core::Decimal>(&item.data);
                core::u64 index{};
                if (!n || !core::ParseJsonInteger(n->text,index) || !index) return false;
            }
        }
        return true;
    }

    static const Value* Follow(const Value& start,const Value& path) {
        if (!ValidPath(path)) return nullptr;
        const Value* current=&start;
        for (const auto& part:std::get<Array>(path.data)) {
            if (const auto* key=std::get_if<std::string>(&part.data)) current=core::Member(*current,*key);
            else {
                const auto* array=std::get_if<Array>(&current->data);
                core::u64 n{};
                if (!array || !core::ParseJsonInteger(std::get<core::Decimal>(part.data).text,n) || !n || n>array->size()) return nullptr;
                current=&(*array)[static_cast<std::size_t>(n-1)];
            }
            if (!current) break;
        }
        return current;
    }

    static bool References(Value& data,const std::set<std::string>* allowed,const Array* results,
                           unsigned depth,std::size_t& remaining,std::string& error,const Value* round=nullptr) {
        if (depth>64 || !remaining) return Fail(error,"任务步骤的输入层数或项数过多");
        --remaining;
        if (auto* object=std::get_if<Object>(&data.data)) {
            if (core::Member(data,"$step")) {
                const auto name=Text(data,"$step");
                const auto* path=core::Member(data,"path");
                const auto convert=core::Member(data,"as")!=nullptr;
                if ((convert && Text(data,"as")!="number") || object->size()!=1u+(path?1u:0u)+(convert?1u:0u) ||
                    name.empty() || (allowed && !allowed->contains(name)) ||
                    (path && !ValidPath(*path))) return Fail(error,"只能引用前面步骤的已有结果 "+name);
                if (results) {
                    const auto row=std::find_if(results->begin(),results->end(),[&](const auto& entry){return Text(entry,"id")==name;});
                    const auto* value=row!=results->end() && Text(*row,"state")!="skipped" && Text(*row,"state")!="declined"?core::Member(*row,"value"):nullptr;
                    if (name=="@round") value=round;
                    if (value && path) value=Follow(*value,*path);
                    if (!value) return Fail(error,"步骤 "+name+" 没有提供指定结果");
                    std::string encoded;
                    if (core::SerializeCanonicalJson(*value,encoded)!=core::JsonError::NONE ||
                        encoded.size()/16>=remaining) return Fail(error,"步骤输入过大，请选取需要的字段");
                    remaining-=encoded.size()/16;
                    if (convert) {
                        if (!Number(*value)) return Fail(error,"步骤 "+name+" 需要可精确传递的数值");
                        if (const auto* text=std::get_if<std::string>(&value->data)) {
                            Value parsed;
                            if (core::ParseJson(*text,parsed)!=core::JsonError::NONE || !std::holds_alternative<core::Decimal>(parsed.data))
                                return Fail(error,"步骤 "+name+" 的结果不是十进制数");
                            data=std::move(parsed);
                        } else data=*value;
                    } else data=*value;
                }
                return true;
            }
            for (auto& [_,entry]:*object)
                if (!References(entry,allowed,results,depth+1,remaining,error,round)) return false;
        } else if (auto* entries=std::get_if<Array>(&data.data)) {
            for (auto& entry:*entries)
                if (!References(entry,allowed,results,depth+1,remaining,error,round)) return false;
        }
        return true;
    }

    static const Array* Conditions(const Value& data) {
        const auto* items=core::Member(data,"conditions");
        return items?std::get_if<Array>(&items->data):nullptr;
    }

    static std::optional<double> Number(const Value& value) {
        const auto* decimal=std::get_if<core::Decimal>(&value.data);
        const auto* text=decimal?&decimal->text:std::get_if<std::string>(&value.data);
        if (!text || text->empty()) return {};
        double result{};
        const auto* end=text->data()+text->size();
        const auto r=std::from_chars(text->data(),end,result);
        if (r.ec!=std::errc{} || r.ptr!=end || !std::isfinite(result) || std::abs(result)>9007199254740991.) return {};
        return result;
    }

    static bool ObservationPaths(const Value& window,const Value& collect,std::string& error) {
        const auto* fields=std::get_if<Object>(&collect.data);
        const auto* inputs=core::Member(collect,"args");
        const auto* paths=inputs?std::get_if<Array>(&inputs->data):nullptr;
        const auto* output=core::Member(collect,"expected");
        const auto* weight=core::Member(collect,"weight");
        if (!fields || !paths || paths->empty() || paths->size()>16 ||
            !std::all_of(paths->begin(),paths->end(),ValidPath) ||
            !output || !ValidPath(*output) || (weight && !ValidPath(*weight)))
            return Fail(error,"采集观测需要指定 1 至 16 个输入路径、一个结果路径和可选的权重路径");
        for (const auto& [key,_]:*fields) if (key!="args" && key!="expected" && key!="weight" && key!="lag")
            return Fail(error,"未知的采样配置 "+key);
        if (const auto* lag=core::Member(collect,"lag")) {
            const auto amount=Number(*lag);
            const auto amount_samples=Number(*core::Member(window,"samples"));
            if (!amount || !amount_samples || *amount<0 || *amount!=std::floor(*amount) || *amount+2>*amount_samples)
                return Fail(error,"滞后以实际读数次数计算，需至少留出两组完整观测");
        }
        return true;
    }

    static bool Collect(const Value& config,const Value& response,const Value* prior,Value& report,std::string& error) {
        const auto* collect=core::Member(config,"collect");
        if (!collect) return true;
        const auto* lag=core::Member(*collect,"lag");
        const auto delay=lag?static_cast<std::size_t>(*Number(*lag)):0u;
        const auto read=[&](const Value& path)->const Value* {
            const auto* value=Follow(response,path);
            if (!value || std::holds_alternative<std::monostate>(value->data) ||
                std::holds_alternative<Array>(value->data) || std::holds_alternative<Object>(value->data)) return nullptr;
            return value;
        };
        Array arguments;
        for (const auto& path:std::get<Array>(core::Member(*collect,"args")->data)) {
            const auto* value=read(path);
            if (!value) return Fail(error,"本次查询没有给出所选输入属性的可见标量");
            arguments.push_back(*value);
        }
        const auto* expected=read(*core::Member(*collect,"expected"));
        const auto* weight_path=core::Member(*collect,"weight");
        const auto* weight=weight_path?read(*weight_path):nullptr;
        if (!expected || (weight_path && (!weight || !Number(*weight) || *Number(*weight)<=0)))
            return Fail(error,"本次查询没有给出结果标量或有效的正权重");
        std::string size;
        if (core::SerializeCanonicalJson(Value(Array{Value(arguments),*expected,weight?*weight:Value{}}),size)!=core::JsonError::NONE ||
            size.size()>768) return Fail(error,"每组观测最多 768 字节，请缩短选取的属性");
        Array observations,queue;
        const auto count=std::get<Array>(core::Member(report,"points")->data).size();
        if (prior && count>1) {
            const auto load=[&](const char* key,Array& result,std::size_t length) {
                if (!length) return true;
                const auto* saved=core::Member(*prior,key);
                const auto* list=saved?std::get_if<Array>(&saved->data):nullptr;
                if (!list || list->size()!=length) return false;
                result=*list;
                return true;
            };
            const auto waiting=(std::min)(count-1,delay);
            if (!load("waiting_inputs",queue,waiting) || !load("observations",observations,count-1-waiting))
                return Fail(error,"此前的采样记录与取样位置不一致");
        }
        queue.emplace_back(std::move(arguments));
        if (queue.size()>delay) {
            Object row{{"args",std::move(queue.front())},{"expected",*expected}};
            queue.erase(queue.begin());
            if (weight) row.emplace_back("weight",*weight);
            observations.emplace_back(std::move(row));
        }
        auto& fields=std::get<Object>(report.data);
        fields.emplace_back("observations",Value(std::move(observations)));
        if (delay) {
            fields.emplace_back("lag",Value(core::Decimal{std::to_string(delay)}));
            if (count<static_cast<std::size_t>(*Number(*core::Member(config,"samples"))))
                fields.emplace_back("waiting_inputs",Value(std::move(queue)));
        }
        return true;
    }

    static bool Criteria(const Value& config,const std::set<std::string>& prior,bool guard,std::string& error) {
        const auto* list=Conditions(config);
        const auto mode=Text(config,"mode");
        if (!list || list->empty() || list->size()>64 ||
            (core::Member(config,"mode") && mode!="all" && mode!="any"))
            return Fail(error,"步骤条件需要 1 至 64 项判据，组合方式可选 all 或 any");
        for (const auto& [key,_]:std::get<Object>(config.data))
            if (key!="mode" && key!="conditions") return Fail(error,"未知的判据设置 "+key);
        for (const auto& item:*list) {
            const auto* path=core::Member(item,"path");
            const auto* wanted=core::Member(item,"value");
            const auto* tolerance=core::Member(item,"tolerance");
            const auto op=Text(item,"op");
            const auto source=Text(item,"step");
            if (!path || !ValidPath(*path) || (guard ? !prior.contains(source) : core::Member(item,"step")!=nullptr))
                return Fail(error,"执行条件需要前序步骤标识和路径，结果条件只使用本步输出中的路径");
            const bool existence=op=="present" || op=="absent";
            const bool ordered=op=="lt" || op=="lte" || op=="gt" || op=="gte";
            if (existence==bool(wanted) || (!existence && !ordered && op!="eq" && op!="ne" &&
                op!="contains" && op!="count" && op!="at_least" && op!="at_most"))
                return Fail(error,"步骤条件的比较方式或目标值无效");
            if (ordered && !Number(*wanted)) return Fail(error,"大小比较需要数值");
            if (op=="count" || op=="at_least" || op=="at_most") {
                const auto n=Number(*wanted);
                if (!n || *n<0 || std::floor(*n)!=*n) return Fail(error,"数量条件需要非负整数");
            }
            if (tolerance && ((op!="eq" && op!="ne") || !Number(*tolerance) || *Number(*tolerance)<0. || !Number(*wanted)))
                return Fail(error,"数值相等或不等才可设置非负误差");
            for (const auto& [key,_]:std::get<Object>(item.data))
                if (key!="step" && key!="path" && key!="op" && key!="value" && key!="tolerance")
                    return Fail(error,"未知的条件字段 "+key);
        }
        return true;
    }

    static bool Meets(const Value& condition,const Value* value) {
        const auto op=Text(condition,"op");
        if (op=="absent") return !value;
        if (!value) return false;
        if (op=="present") return true;
        const auto* expected=core::Member(condition,"value");
        if (!expected) return false;
        if (op=="contains") {
            if (const auto* array=std::get_if<Array>(&value->data))
                return std::find(array->begin(),array->end(),*expected)!=array->end();
            const auto* key=std::get_if<std::string>(&expected->data);
            if (!key) return false;
            if (const auto* text=std::get_if<std::string>(&value->data)) return text->find(*key)!=text->npos;
            return core::Member(*value,*key)!=nullptr;
        }
        if (op=="count" || op=="at_least" || op=="at_most") {
            const auto* array=std::get_if<Array>(&value->data);
            const auto* object=std::get_if<Object>(&value->data);
            if (!array && !object) return false;
            const auto count=static_cast<double>(array?array->size():object->size());
            const auto wanted=*Number(*expected);
            return op=="count"?count==wanted:op=="at_least"?count>=wanted:count<=wanted;
        }
        const auto* tolerance=core::Member(condition,"tolerance");
        if ((op=="eq" || op=="ne") && !tolerance) return (*value==*expected)==(op=="eq");
        const auto left=Number(*value),right=Number(*expected);
        if (!left || !right) return false;
        if (tolerance) return (std::abs(*left-*right)<=*Number(*tolerance))==(op=="eq");
        return op=="lt"?*left<*right:op=="lte"?*left<=*right:op=="gt"?*left>*right:*left>=*right;
    }

public:
    static constexpr auto tools=std::to_array<std::string_view>({
        "worldloom_authoring_catalog","worldloom_authoring_agent","worldloom_authoring_compose","worldloom_authoring_trial","worldloom_authoring_release",
        "worldloom_list_capabilities","worldloom_check_compatibility","worldloom_get_world_draft","worldloom_get_definition",
        "worldloom_get_extension","worldloom_create_extension","worldloom_update_extension","worldloom_build_extension",
        "worldloom_test_extension","worldloom_register_model","worldloom_get_model_task","worldloom_request_model_task",
        "worldloom_query_world","worldloom_evaluate_objective","worldloom_query_entity",
        "worldloom_list_objectives","worldloom_get_objective","worldloom_get_task",
        "worldloom_register_objective","worldloom_propose_objective",
        "worldloom_list_classes","worldloom_get_class_revision","worldloom_create_class_revision",
        "worldloom_list_extensions","worldloom_list_provider_contracts","worldloom_list_model_tasks",
        "worldloom_get_change_candidate","worldloom_get_world_runtime","worldloom_get_action_result",
        "worldloom_plan_branch_adoption","worldloom_plan_history_change","worldloom_plan_world_migration",
        "worldloom_list_world_connections","worldloom_list_external_connections","worldloom_list_connection_operations",
        "worldloom_get_connection_endpoints","worldloom_get_world_connection","worldloom_get_external_connection",
        "worldloom_get_external_operation","worldloom_plan_external_connection","worldloom_plan_world_connection",
        "worldloom_list_operations","worldloom_explain_operation",
        "worldloom_create_world_draft","worldloom_edit_world_draft","worldloom_create_draft_branch",
        "worldloom_compile_definition","worldloom_register_definition","worldloom_validate_world_draft",
        "worldloom_preview_world","worldloom_publish_world","worldloom_create_world","worldloom_create_world_branch",
        "worldloom_get_resource_budget","worldloom_list_resource_budgets","worldloom_list_change_candidates",
        "worldloom_resolve_adoption_policy","worldloom_list_application_bindings","worldloom_get_application_binding",
        "worldloom_list_subscriptions","worldloom_read_subscription","worldloom_get_control_binding",
        "worldloom_list_control_intents","worldloom_get_history_change","worldloom_get_data_retention",
        "worldloom_request_world_advancement","worldloom_submit_action","worldloom_advance_action",
        "worldloom_plan_data_retention","worldloom_merge_world_draft"
    });

    static std::string Text(const Value& row,std::string_view property) {
        std::string text;
        (void)core::common_detail::ReadString(row,property,text);
        return text;
    }

    static bool AuthorDecision(std::string_view tool) noexcept {
        return tool=="worldloom_authoring_release" || tool=="worldloom_publish_world" || tool=="worldloom_create_world" ||
            tool=="worldloom_create_world_branch" || tool=="worldloom_register_definition";
    }

    static bool InputReview(const Value& step) {
        const auto tool=Text(step,"tool");
        const auto* arguments=core::Member(step,"arguments");
        return Text(step,"approval")=="author" || AuthorDecision(tool) ||
            (tool=="worldloom_merge_world_draft" && arguments && Text(*arguments,"op")=="apply");
    }

    static std::string Collaboration(std::string_view tool,const Value& input) {
        if (tool!="worldloom_authoring_agent") return {};
        const auto op=Text(input,"op");
        if (op=="read_brief") return "brief";
        if (op=="offer_receipt") return "offer";
        return {};
    }

    static std::string SignalKey(const core::CommonResourceRef& source) {
        return source.kind=="instance"?source.id:source.kind+"/"+source.id;
    }

    static bool WatchesInstance(std::string_view tool) noexcept {
        return tool=="worldloom_query_world" || tool=="worldloom_query_entity" ||
            tool=="worldloom_get_world_runtime" || tool=="worldloom_get_action_result" ||
            tool=="worldloom_evaluate_objective";
    }

    static std::size_t StartAt(const Value& repeat,const Array& program) {
        if (!core::Member(repeat,"from")) return 0;
        const auto start=Text(repeat,"from");
        const auto found=std::find_if(program.begin(),program.end(),[&](const auto& step){return Text(step,"id")==start;});
        return static_cast<std::size_t>(found-program.begin());
    }

    static core::u64 Limit(const Value& repeat) {
        const auto* raw=core::Member(repeat,"max_rounds");
        const auto value=raw?Number(*raw):std::nullopt;
        if (!value || *value<2. || *value>128. || !std::isfinite(*value) || std::floor(*value)!=*value) return 0;
        return static_cast<core::u64>(*value);
    }

    static core::u64 DispatchLimit(const Value& config) {
        const auto* raw=core::Member(config,"max_calls");
        if (!raw) return 0;
        const auto* number=std::get_if<core::Decimal>(&raw->data);
        core::u64 limit{};
        if (!number || !core::ParseJsonInteger(number->text,limit)) return 0;
        return limit;
    }

    static bool Completion(const Value& config,const Array& program,core::u64 spent,std::string& error) {
        const auto* members=std::get_if<Object>(&config.data);
        if (program.empty() || !members || members->empty())
            return Fail(error,"请为可执行计划指定任务完成条件");
        for (const auto& [name,_]:*members) if (name!="criteria" && name!="outputs" && name!="tools" && name!="max_calls")
            return Fail(error,"未知的任务约定 "+name);
        std::set<std::string> ids;
        for (const auto& item:program) ids.insert(Text(item,"id"));
        if (const auto* criteria=core::Member(config,"criteria");criteria && !Criteria(*criteria,ids,true,error)) return false;
        if (const auto* outputs=core::Member(config,"outputs")) {
            const auto* names=std::get_if<Object>(&outputs->data);
            if (!names || names->empty() || names->size()>64) return Fail(error,"任务可以指定 1 至 64 份交付物");
            for (const auto& [name,binding]:*names) {
                const auto* fields=std::get_if<Object>(&binding.data);
                const auto* path=core::Member(binding,"path");
                if (name.empty() || name.size()>128 || !fields || fields->size()!=2 || !path || !ValidPath(*path) ||
                    !ids.contains(Text(binding,"step")))
                    return Fail(error,"每份交付物需要名称、来源步骤和结果路径 "+name);
            }
        }
        if (const auto* raw=core::Member(config,"tools")) {
            const auto* allowed=std::get_if<Array>(&raw->data);
            if (!allowed || allowed->empty()) return Fail(error,"请列出任务允许使用的工具");
            std::set<std::string> permit;
            for (const auto& item:*allowed) {
                const auto* name=std::get_if<std::string>(&item.data);
                if (!name || std::find(tools.begin(),tools.end(),*name)==tools.end() || !permit.insert(*name).second)
                    return Fail(error,"任务使用了未知工具或有重复的工具名");
            }
            for (const auto& step:program) if (!permit.contains(Text(step,"tool")))
                return Fail(error,"步骤使用了任务约定之外的工具 "+Text(step,"id"));
        }
        const auto limit=DispatchLimit(config);
        if (core::Member(config,"max_calls") && (!limit || limit<spent))
            return Fail(error,"任务调用上限应为正整数，且不能小于已分派次数");
        return true;
    }

    static const Value* Deliverable(const Value& binding,const Array& results,const Value*& record) {
        const auto step=Text(binding,"step");
        const auto found=std::find_if(results.begin(),results.end(),[&](const auto& item){return Text(item,"id")==step;});
        record=found==results.end()?nullptr:&*found;
        const auto* data=record?core::Member(*record,"value"):nullptr;
        const auto state=record?Text(*record,"state"):std::string{};
        const auto* path=core::Member(binding,"path");
        if (!data || !path || state=="skipped" || state=="declined" || state=="unmet") return nullptr;
        return Follow(*data,*path);
    }

    static bool Fulfilled(const Value& config,const Array& results,Object& summary) {
        bool ready=true;
        if (const auto* gate=core::Member(config,"criteria")) {
            Value assessment;
            ready=Evaluate(*gate,nullptr,results,assessment);
            summary.emplace_back("criteria",std::move(assessment));
        }
        if (const auto* raw=core::Member(config,"outputs")) {
            Object deliveries;
            for (const auto& [name,binding]:std::get<Object>(raw->data)) {
                const Value* row=nullptr;
                const auto* output=Deliverable(binding,results,row);
                const bool present=output && !std::holds_alternative<std::monostate>(output->data);
                Object source=std::get<Object>(binding.data);
                source.emplace_back("ready",Value(present));
                if (row) for (const auto* key:{"operation","run_key","plan_revision","round","executor","state"})
                    if (const auto* item=core::Member(*row,key)) source.emplace_back(key,*item);
                ready=ready && present;
                deliveries.emplace_back(name,Value(std::move(source)));
            }
            summary.emplace_back("outputs",Value(std::move(deliveries)));
        }
        return ready;
    }

    static core::u64 RequiredRun(const Value& config) {
        const auto* raw=core::Member(config,"consecutive");
        if (!raw) return 1;
        const auto number=Number(*raw);
        if (!number || *number<1 || *number>128 || std::floor(*number)!=*number) return 0;
        return static_cast<core::u64>(*number);
    }

    static bool ConvergenceSpec(const Value& repeat,std::string& error) {
        const auto* rules=core::Member(repeat,"convergence");
        if (!rules) return true;
        const auto* entries=std::get_if<Object>(&rules->data);
        const auto* transfer=core::Member(repeat,"carry");
        const auto* fields=core::Member(*rules,"terms");
        const auto* terms=fields?std::get_if<Object>(&fields->data):nullptr;
        const auto successes=RequiredRun(*rules);
        if (!entries || !terms || terms->empty() || !transfer || !successes || successes>Limit(repeat) ||
            entries->size()!=(core::Member(*rules,"consecutive")?2u:1u))
            return Fail(error,"收敛条件需要轮次间的传值和对应误差范围，连续达标轮数不能超过任务上限");
        for (const auto& [name,tolerance]:*terms) {
            const auto* slot=core::Member(*transfer,name);
            const auto* initial=slot?core::Member(*slot,"initial"):nullptr;
            const auto* absolute=core::Member(tolerance,"absolute");
            const auto* relative=core::Member(tolerance,"relative");
            const auto a=absolute?Number(*absolute):std::nullopt;
            const auto b=relative?Number(*relative):std::optional<double>{0.};
            if (!initial || !Number(*initial) || !a || !b || *a<0 || *b<0 || *b>=1 ||
                std::get<Object>(tolerance.data).size()!=(relative?2u:1u))
                return Fail(error,name+" 需要数值初值、非负绝对误差和小于 1 的非负相对误差");
        }
        return true;
    }

    static bool Converged(const Value& config,const Value& carry,const Value& from,const Value& to,
                          const Array& results,const Array& rounds,Object& outcome,bool& met,std::string& error) {
        const auto as_text=[](double number) {
            char buffer[64];
            const auto written=std::to_chars(buffer,buffer+sizeof(buffer),number,std::chars_format::general);
            return Value(std::string(buffer,written.ptr));
        };
        Object observations;
        bool close=true;
        for (const auto& [name,tolerance]:std::get<Object>(core::Member(config,"terms")->data)) {
            const auto* before=core::Member(from,name);
            const auto* after=core::Member(to,name);
            const auto source=Text(*core::Member(carry,name),"step");
            const auto entry=std::find_if(results.begin(),results.end(),[&](const auto& row){return Text(row,"id")==source;});
            if (!before || !after || entry==results.end() ||
                (Text(*entry,"state")!="executed" && Text(*entry,"state")!="approved"))
                return Fail(error,name+" 本轮没有已接受的计算结果");
            const auto a=Number(*before),b=Number(*after);
            if (!a || !b) return Fail(error,name+" 的读数超出收敛判定的数值范围");
            const auto delta=std::abs(*b-*a);
            const auto* relative=core::Member(tolerance,"relative");
            const auto scale=(std::max)(std::abs(*a),std::abs(*b));
            const auto bound=*Number(*core::Member(tolerance,"absolute"))+(relative?*Number(*relative):0.)*scale;
            const bool within=delta<=bound;
            observations.emplace_back(name,Value(Object{{"from",*before},{"to",*after},{"delta",as_text(delta)},
                {"bound",as_text(bound)},{"met",Value(within)}}));
            close=close && within;
        }
        const auto required=RequiredRun(config);
        core::u64 count=close?1:0;
        if (close && !rounds.empty()) {
            if (const auto* previous=core::Member(rounds.back(),"convergence")) {
                const auto* latest=core::Member(*previous,"successes");
                const auto run=latest?Number(*latest):std::nullopt;
                if (run && *run>0 && *run<=128) count+=static_cast<core::u64>(*run);
            }
        }
        met=count>=required;
        outcome.emplace_back("convergence",Value(Object{{"terms",Value(std::move(observations))},
            {"successes",Value(core::Decimal{core::FormatRevisionU64(count)})},
            {"consecutive",Value(core::Decimal{core::FormatRevisionU64(required)})},{"met",Value(met)}}));
        return true;
    }

    static bool Repetition(const Value& repeat,const Array& program,bool has_instance,std::string& error) {
        const auto* fields=std::get_if<Object>(&repeat.data);
        const auto start=StartAt(repeat,program);
        if (!fields || !Limit(repeat) || start>=program.size())
            return Fail(error,"重复计划需要有效的起始步骤和 2 至 128 轮的上限");
        for (const auto& [key,_]:*fields) if (key!="from" && key!="max_rounds" && key!="trigger" &&
            key!="until" && key!="carry" && key!="convergence") return Fail(error,"无法识别的重复设置 "+key);
        const auto action=Text(repeat,"trigger");
        if (action!="manual" && action!="immediate" && action!="world_change")
            return Fail(error,"重复任务的触发方式为 manual、immediate 或 world_change");
        if (action=="world_change" && !has_instance) return Fail(error,"等待世界变化需要绑定运行实例");
        std::set<std::string> names;
        for (const auto& step:program) names.insert(Text(step,"id"));
        if (const auto* gate=core::Member(repeat,"until");gate && !Criteria(*gate,names,true,error)) return false;
        if (const auto* raw=core::Member(repeat,"carry")) {
            const auto* items=std::get_if<Object>(&raw->data);
            if (!items || items->empty() || items->size()>32) return Fail(error,"每轮可以向后传递 1 至 32 项结果");
            for (const auto& [key,spec]:*items) {
                const auto* path=core::Member(spec,"path");
                if (key.empty() || key.size()>96 || !names.contains(Text(spec,"step")) ||
                    !path || !ValidPath(*path) || !core::Member(spec,"initial") || std::get<Object>(spec.data).size()!=3)
                    return Fail(error,"轮次之间的传值需要初值、有效步骤和结果路径");
            }
        }
        return ConvergenceSpec(repeat,error);
    }

    static bool Memory(const Value& repeat,const Array* results,const Value& previous,Value& memory,std::string& error) {
        Object values;
        const auto* outputs=core::Member(repeat,"carry");
        if (outputs) for (const auto& [name,binding]:std::get<Object>(outputs->data)) {
            const Value* value=core::Member(binding,"initial");
            if (results) {
                const auto source=Text(binding,"step");
                const auto it=std::find_if(results->begin(),results->end(),[&](const auto& step){return Text(step,"id")==source;});
                if (it==results->end()) return Fail(error,"未取得上一轮的步骤 "+source);
                if (Text(*it,"state")=="skipped") value=core::Member(previous,name);
                else {
                    const auto* raw=core::Member(*it,"value");
                    value=raw?Follow(*raw,*core::Member(binding,"path")):nullptr;
                }
                if (!value) return Fail(error,"轮次传值缺少结果 "+name);
            }
            values.emplace_back(name,*value);
        }
        memory=Value(std::move(values));
        core::JsonLimits limits;
        limits.max_bytes=128u*1024u;
        limits.max_nodes=16384u;
        std::string bytes;
        return core::SerializeCanonicalJson(memory,bytes,nullptr,limits)==core::JsonError::NONE ||
            Fail(error,"每轮传值应在 128 KiB 内，请使用更具体的结果路径");
    }

    static bool Read(const Value& raw,Array& program,std::string& error,const Value* repeat=nullptr,bool instance=false) {
        const auto* steps=std::get_if<Array>(&raw.data);
        if (!steps || steps->empty() || steps->size()>32) return Fail(error,"自动执行计划需要 1 至 32 步");
        std::set<std::string> prior;
        std::size_t limit=500000;
        for (const auto& step:*steps) {
            const auto name=Text(step,"id"),tool=Text(step,"tool");
            const auto* input=core::Member(step,"arguments");
            const auto* data=std::get_if<Object>(&step.data);
            if (!data || name.empty() || name.size()>64 || name.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=name.npos || prior.contains(name))
                return Fail(error,"任务步骤需要不重复的英文或数字标识");
            if (std::find(std::begin(tools),std::end(tools),tool)==std::end(tools) || !input || !std::holds_alternative<Object>(input->data))
                return Fail(error,"请选择可执行的创作工具并提供 arguments");
            for (const auto& [key,_]:*data) if (key!="tool" && key!="id" && key!="arguments" && key!="select" && key!="title" &&
                key!="when" && key!="accept" && key!="review" && key!="wait" && key!="approval" && key!="window")
                return Fail(error,"无法识别任务步骤设置 "+key);
            if (const auto* gate=core::Member(step,"when");gate && !Criteria(*gate,prior,true,error)) return false;
            if (const auto* gate=core::Member(step,"accept");gate && !Criteria(*gate,prior,false,error)) return false;
            if (core::Member(step,"approval") && Text(step,"approval")!="author")
                return Fail(error,"执行前由作者审阅输入时需指定 approval=author");
            if (tool=="worldloom_get_task" && (Text(*input,"output").empty() || Text(*input,"completion_id").empty() ||
                !core::Member(*input,"expected_plan_revision") || (!core::Member(*input,"task") && !core::Member(*input,"task_id"))))
                return Fail(error,"任务间读取需要来源任务、准确修订、交付物名称和任务约定标识");
            if (tool=="worldloom_merge_world_draft" && Text(*input,"op")!="plan" && Text(*input,"op")!="apply")
                return Fail(error,"请在任务计划中指定合并操作 plan 或 apply");
            if (core::Member(step,"review") && Text(step,"review")!="author")
                return Fail(error,"人工确认步骤需要指定 review=author");
            if (core::Member(step,"wait")) {
                bool wait{};
                const bool observer=tool.starts_with("worldloom_get_") || tool.starts_with("worldloom_list_") ||
                    tool=="worldloom_query_world" || tool=="worldloom_query_entity" ||
                    tool=="worldloom_evaluate_objective" || tool=="worldloom_authoring_catalog" ||
                    !Collaboration(tool,*input).empty();
                if (!core::common_detail::ReadBool(step,"wait",wait) || (wait && (!observer || !core::Member(step,"accept"))))
                    return Fail(error,"仅只读步骤可在目标尚未达到时等待新结果");
            }
            if (const auto* config=core::Member(step,"window")) {
                bool wait{};
                if ((tool!="worldloom_evaluate_objective" && tool!="worldloom_query_world" && tool!="worldloom_query_entity") ||
                    !core::common_detail::ReadBool(step,"wait",wait) || !wait || !core::Member(step,"accept"))
                    return Fail(error,"持续观察用于当前实例查询或目标评价，需要 accept 和 wait");
                ObjectiveWindow window;
                if (!window.Configure(*config,error)) return false;
                if (const auto* collect=core::Member(*config,"collect");collect && !ObservationPaths(*config,*collect,error)) return false;
            }
            if (tool=="worldloom_authoring_agent") {
                const auto op=Text(*input,"op");
                if (op!="plan" && op!="offer" && op!="synthesize" && op!="stage" && op!="inspect" && op!="preview_offer" &&
                    op!="read_brief" && op!="offer_receipt")
                    return Fail(error,"任务中可执行规划、推导、读取需求和回执、查看与预览提议、提交提议或送入试运行");
                const auto kind=Collaboration(tool,*input);
                if (!kind.empty() && (!core::Member(*input,kind+"_id") || core::Member(*input,"request_id")))
                    return Fail(error,"任务读取协作结果需要指定提议或需求的编号");
            }
            if (tool=="worldloom_authoring_trial") {
                const auto op=Text(*input,"op");
                if (op!="open" && op!="observe" && op!="sample" && op!="receipt" && op!="step" && op!="act" && op!="sequence" && op!="reset" && op!="edit")
                    return Fail(error,"任务中的实例操作仅限独立试运行");
            }
            if (const auto* pick=core::Member(step,"select")) {
                const auto* fields=std::get_if<Object>(&pick->data);
                if (!fields || fields->empty() || fields->size()>64)
                    return Fail(error,"select 应按结果名指定字段路径");
                for (const auto& [label,path]:*fields) if (label.empty() || !ValidPath(path)) return Fail(error,"结果路径无效");
            }
            Value draft=*input;
            if (repeat) prior.insert("@round");
            if (!References(draft,&prior,nullptr,0,limit,error)) return false;
            if (repeat) prior.erase("@round");
            prior.insert(name);
        }
        if (repeat && !Repetition(*repeat,*steps,instance,error)) return false;
        program=*steps;
        return true;
    }

    static bool Input(const Value& step,const Array& results,Value& resolved,std::string& error,const Value* round=nullptr) {
        const auto* arguments=core::Member(step,"arguments");
        if (!arguments) return Fail(error,"任务步骤缺少输入");
        resolved=*arguments;
        std::size_t budget=500000;
        if (!References(resolved,nullptr,&results,0,budget,error,round)) return false;
        if (const auto* op=core::Member(*arguments,"op");op && *op!=Value(Text(resolved,"op")))
            return Fail(error,"执行操作必须在计划中明确指定");
        return true;
    }

    static bool Evaluate(const Value& config,const Value* output,const Array& results,Value& details) {
        const auto* conditions=Conditions(config);
        if (!conditions) return false;
        const bool any=Text(config,"mode")=="any";
        bool met=!any;
        Array comparisons;
        for (const auto& condition:*conditions) {
            const Value* source=output;
            if (!source) {
                const auto ref=Text(condition,"step");
                const auto prior=std::find_if(results.begin(),results.end(),[&](const auto& row){return Text(row,"id")==ref;});
                if (prior!=results.end() && Text(*prior,"state")!="skipped" && Text(*prior,"state")!="declined") source=core::Member(*prior,"value");
            }
            const auto* actual=source?Follow(*source,*core::Member(condition,"path")):nullptr;
            const bool passed=Meets(condition,actual);
            met=any?(met || passed):(met && passed);
            Object entry{{"condition",condition},{"present",Value(bool(actual))},{"met",Value(passed)}};
            if (actual) {
                if (const auto* array=std::get_if<Array>(&actual->data)) entry.emplace_back("count",Value(std::to_string(array->size())));
                else if (const auto* object=std::get_if<Object>(&actual->data)) entry.emplace_back("count",Value(std::to_string(object->size())));
                else entry.emplace_back("actual",*actual);
            }
            comparisons.emplace_back(std::move(entry));
        }
        details=Value(Object{{"mode",Value(any?"any":"all")},{"met",Value(met)},{"results",Value(std::move(comparisons))}});
        return met;
    }

    static bool Assess(const Value& step,const Array& results,Value& output,const Value& prior,Value& details,
                       bool& met,bool& final,bool& changed,std::string& error) {
        const auto* gate=core::Member(step,"accept");
        if (!gate) {
            met=true;
            return true;
        }
        met=Evaluate(*gate,&output,results,details);
        const auto* config=core::Member(step,"window");
        if (!config) return true;
        const auto* last=Text(prior,"id")==Text(step,"id")?core::Member(prior,"window"):nullptr;
        ObjectiveWindow window;
        ObjectiveWindow::Decision choice;
        if (!window.Configure(*config,error) || !window.Observe(output,met,last,choice,error)) return false;
        changed=choice.changed;
        final=choice.complete;
        if (!changed) {
            details=prior;
            met=false;
            return true;
        }
        if (!Collect(*config,output,last,choice.report,error)) return false;
        auto& fields=std::get<Object>(details.data);
        for (auto& [key,value]:fields) if (key=="met") value=Value(choice.satisfied);
        fields.emplace_back("sample_met",Value(met));
        fields.emplace_back("window",choice.report);
        std::get<Object>(output.data).emplace_back("window",std::move(choice.report));
        met=choice.proceed;
        return true;
    }

    static bool Selectable(const Value& step,const Value& reply,std::string& error) {
        if (const auto* fields=core::Member(step,"select"))
            for (const auto& [name,path]:std::get<Object>(fields->data)) if (!Follow(reply,path))
                return Fail(error,"步骤结果不含指定的字段 "+name);
        return true;
    }

    static Value Result(const Value& step,const Value& reply) {
        const auto* fields=core::Member(step,"select");
        if (!fields) return reply;
        Object picked;
        for (const auto& [label,path]:std::get<Object>(fields->data))
            if (const auto* value=Follow(reply,path)) picked.emplace_back(label,*value);
        return Value(std::move(picked));
    }
};

} // namespace worldloom::package
