#pragma once

#include <worldloom/package/task_program.hpp>

#include <algorithm>
#include <initializer_list>
#include <set>
#include <string_view>
#include <string>
#include <utility>

namespace worldloom::apps::authoring {

class JointEvaluation {
    using Value=core::Value;
    using Object=Value::Object;
    using Array=Value::Array;
    using Program=package::TaskProgram;

    std::set<std::string> names_,delivered_;
    bool sequential_{};
    std::string issue_;

    bool Reject(std::string message) {
        issue_=std::move(message);
        return false;
    }

    static bool Allowed(const Value& row,std::initializer_list<std::string_view> allowed) {
        const auto* entries=std::get_if<Object>(&row.data);
        return entries && std::all_of(entries->begin(),entries->end(),[&](const auto& item) {
            return std::find(allowed.begin(),allowed.end(),item.first)!=allowed.end();
        });
    }

    bool Wire(Value& raw,unsigned depth=0) {
        if (depth>40) return Reject("模型输入嵌套过深");
        if (auto* entries=std::get_if<Object>(&raw.data)) {
            if (core::Member(raw,"$step")) return Reject("请用 $output 指定所需的节点读数");
            if (core::Member(raw,"$output")) {
                const auto source=Program::Text(raw,"$output");
                bool keep=false;
                if (!Allowed(raw,{"$output","raw"}) || !names_.contains(source) ||
                    (core::Member(raw,"raw") && !core::common_detail::ReadBool(raw,"raw",keep)))
                    return Reject("模型输入引用了未知节点或无效的取值方式 "+source);
                const bool ready=sequential_ && delivered_.contains(source);
                Object link{{"$step",Value(ready?"read_"+source:"@round")},
                    {"path",Value(ready?Array{Value("reading")}:Array{Value("values"),Value(source)})}};
                if (!keep) link.emplace_back("as",Value("number"));
                raw=Value(std::move(link));
            } else for (auto& item:*entries) if (!Wire(item.second,depth+1)) return false;
        } else if (auto* array=std::get_if<Array>(&raw.data))
            for (auto& item:*array) if (!Wire(item,depth+1)) return false;
        return true;
    }

    bool Assemble(const Value& spec,Object& compiled) {
        core::CommonSnapshotRef world;
        if (!Allowed(spec,{"world","order","nodes","max_rounds","consecutive"}) ||
            !core::common_detail::ReadStruct(spec,"world",world) ||
            (world.resource.kind!="world_draft" && world.resource.kind!="world" && world.resource.kind!="world_definition"))
            return Reject("联合求值需要固定的世界或草稿修订");
        const auto order=Program::Text(spec,"order");
        if (order!="simultaneous" && order!="sequential") return Reject("请选择同步更新或依次更新");
        sequential_=order=="sequential";
        const auto* raw=core::Member(spec,"nodes");
        const auto* nodes=raw?std::get_if<Array>(&raw->data):nullptr;
        if (!nodes || nodes->empty() || nodes->size()>16) return Reject("每组可以指定 1 至 16 项计算");
        for (const auto& node:*nodes) {
            const auto name=Program::Text(node,"id");
            if (name.empty() || name.size()>48 || name.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=name.npos ||
                !names_.insert(name).second) return Reject("节点需要唯一的英文或数字标识");
        }
        Array steps,receivers;
        Object terms,transfer,products;
        for (const auto& node:*nodes) {
            const auto name=Program::Text(node,"id");
            const auto send="send_"+name,receive="read_"+name;
            const auto* input=core::Member(node,"input");
            const auto* initial=core::Member(node,"initial");
            const auto* bound=core::Member(node,"absolute");
            core::CommonVersionRef model;
            const auto capability=Program::Text(node,"capability_id");
            if (!Allowed(node,{"id","input","readings","model","capability_id","provider","execution","reuse","initial","absolute","relative","path"}) ||
                !core::common_detail::ReadStruct(node,"model",model) || !input || !initial || !bound || capability.empty() ||
                model.resource.authority!=world.resource.authority)
                return Reject(name+" 需要完整模型版本、能力编号、输入、数值初值和绝对误差");
            const bool external=model.resource.kind=="provider_contract";
            const auto execution=core::Member(node,"execution")?Program::Text(node,"execution"):std::string(external?"leased":"host");
            const auto* provider=core::Member(node,"provider");
            bool reuse=false;
            if ((core::Member(node,"reuse") && !core::common_detail::ReadBool(node,"reuse",reuse)) ||
                (execution!="host" && execution!="leased") || (execution=="host" && (external || provider)) ||
                (reuse && (provider || external))) return Reject(name+" 的执行方式、复用和领取者设置不相容");
            Value payload=*input;
            if (!Wire(payload)) return false;
            Object operation{{"world",world.ToValue()},{"model",model.ToValue()},{"capability_id",Value(capability)},
                {"execution",Value(execution)},{"input",std::move(payload)}};
            if (const auto* readings=core::Member(node,"readings")) {
                const auto* sources=core::Member(*readings,"ports");
                const auto* ports=sources?std::get_if<Object>(&sources->data):nullptr;
                const auto view=Program::Text(*readings,"view");
                if (!ports || ports->empty() || ports->size()>64 ||
                    !std::holds_alternative<Object>(input->data) || !Allowed(*readings,{"view","ports"}) ||
                    (view!="author" && (view!="actor" || world.resource.kind!="world"))) return Reject("请指定读取视角、端口和确切修订。开局仅支持作者视角");
                for (const auto& [port,source]:*ports)
                    if (port.empty() || core::Member(*input,port) ||
                        (source!=Value("time") && source!=Value("revision") &&
                         (!Allowed(source,{"entity_id","field_id"}) || !core::Member(source,"entity_id") ||
                          !core::Member(source,"field_id"))))
                        return Reject(name+" 的读取端口无效或有多个来源 "+port);
                operation.emplace_back("readings",*readings);
            }
            if (provider) {
                core::CommonPrincipalRef identity;
                if (!core::CommonPrincipalRef::FromValue(*provider,identity) || identity.authority!=model.resource.authority)
                    return Reject("请指定当前服务中的提供者身份");
                operation.emplace_back("provider",identity.ToValue());
            }
            if (reuse) operation.emplace_back("reuse",Value(true));
            Array path{Value("result"),Value("value")};
            if (const auto* location=core::Member(node,"path")) {
                const auto* sub=std::get_if<Array>(&location->data);
                if (!sub) return Reject("读取模型结果需要数组形式的字段路径");
                path.insert(path.end(),sub->begin(),sub->end());
            }
            steps.emplace_back(Object{{"id",Value(send)},{"title",Value("求值 "+name+" · "+capability)},
                {"tool",Value("worldloom_request_model_task")},{"arguments",Value(std::move(operation))},
                {"select",Value(Object{{"task",Value(Array{Value("task_ref")})}})}});
            const Value from(Object{{"$step",Value(send)},{"path",Value(Array{Value("task")})}});
            (sequential_?steps:receivers).emplace_back(Object{{"id",Value(receive)},{"title",Value("取得 "+name)},
                {"tool",Value("worldloom_get_model_task")},{"arguments",Value(Object{{"model_task",from}})},
                {"select",Value(Object{{"reading",Value(std::move(path))},{"source",Value(Array{Value("task_ref")})}})}});
            delivered_.insert(name);
            Object limits{{"absolute",*bound}};
            if (const auto* relative=core::Member(node,"relative")) limits.emplace_back("relative",*relative);
            terms.emplace_back(name,Value(std::move(limits)));
            Object slot{{"step",Value(receive)},{"path",Value(Array{Value("reading")})}};
            products.emplace_back(name,Value(slot));
            slot.emplace_back("initial",*initial);
            transfer.emplace_back(name,Value(std::move(slot)));
        }
        for (auto& entry:receivers) steps.push_back(std::move(entry));
        const auto* count=core::Member(spec,"max_rounds");
        if (!count) return Reject("请给出最多求值轮数");
        Object checks{{"terms",Value(std::move(terms))}};
        if (const auto* run=core::Member(spec,"consecutive")) checks.emplace_back("consecutive",*run);
        Value repeat(Object{{"carry",Value(std::move(transfer))},{"max_rounds",*count},
            {"trigger",Value("immediate")},{"convergence",Value(std::move(checks))}});
        const auto limit=Program::Limit(repeat);
        if (!limit) return Reject("最多求值轮数需在 2 至 128 之间");
        const auto work=static_cast<core::u64>(nodes->size())*limit;
        const auto calls=work*2;
        Value completion(Object{{"outputs",Value(std::move(products))},{"tools",Value(Array{
            Value("worldloom_request_model_task"),Value("worldloom_get_model_task")})}});
        Value program(std::move(steps));
        Array accepted;
        if (!Program::Read(program,accepted,issue_,&repeat,world.resource.kind=="world") ||
            !Program::Completion(completion,accepted,0,issue_)) return false;
        compiled.emplace_back("program",std::move(program));
        compiled.emplace_back("repeat",std::move(repeat));
        compiled.emplace_back("completion",std::move(completion));
        compiled.emplace_back("max_steps",Value(core::Decimal{core::FormatRevisionU64(calls)}));
        compiled.emplace_back("max_evaluations",Value(core::Decimal{core::FormatRevisionU64(work)}));
        return true;
    }

public:
    static bool Plan(const Value& spec,Object& compiled,std::string& issue) {
        JointEvaluation planner;
        if (planner.Assemble(spec,compiled)) return true;
        issue=std::move(planner.issue_);
        return false;
    }
};

} // namespace worldloom::apps::authoring
