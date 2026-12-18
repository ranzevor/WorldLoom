#include "authoring_plan.hpp"
#include "authoring_blueprint.hpp"
#include "authoring_schema.hpp"
#include "model_synthesis.hpp"
#include "model_calibration.hpp"
#include "graph_library.hpp"
#include <worldloom/core/sha256.hpp>
#include <worldloom/core/service_operations.hpp>
#include <array>
#include "../worldloom-runtime/computation.hpp"
#include "../worldloom-runtime/model_contract.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <string_view>
#include <utility>

namespace worldloom::apps::authoring {
namespace {

using namespace authoring_schema;
using core::Member;
using Array=Value::Array;
using Object=Value::Object;
using Key=std::pair<std::string,computation::ModelVersion>;

const Array& Rows(const Value& parent,std::string_view name) {
    static const Array empty;
    const auto* value=Member(parent,name);
    const auto* rows=value ? std::get_if<Array>(&value->data) : nullptr;
    return rows ? *rows : empty;
}

bool Only(const Value& item,std::initializer_list<std::string_view> names) {
    const auto* object=std::get_if<Object>(&item.data);
    return object && std::all_of(object->begin(),object->end(),[&](const auto& entry){
        return std::find(names.begin(),names.end(),entry.first)!=names.end();
    });
}

void Set(Value& parent,std::string key,Value value) {
    auto& fields=std::get<Object>(parent.data);
    for (auto& [name,current] : fields) {
        if (name!=key) continue;
        current=std::move(value);
        return;
    }
    fields.emplace_back(std::move(key),std::move(value));
}

void Erase(Value& parent,std::string_view key) {
    std::erase_if(std::get<Object>(parent.data),[&](const auto& row){return row.first==key;});
}

bool Failure(std::string& error,std::string message) {
    error=std::move(message);
    return false;
}

bool Index(const Value& part,std::size_t limit,std::size_t& index) {
    const auto* d=std::get_if<core::Decimal>(&part.data);
    core::u64 n{};
    if (!d || !core::ParseJsonInteger(d->text,n) || !n || n>limit) return false;
    index=static_cast<std::size_t>(n-1);
    return true;
}

bool EditAt(Value& root,const Value& edit,std::string& error) {
    const auto& path=Rows(edit,"path");
    const auto op=Str(edit,"op");
    const auto* payload=Member(edit,"value");
    const auto* expected=Member(edit,"expected");
    if (!Only(edit,{"op","path","value","expected"}) || path.empty() || path.size()>24 ||
        (op!="set" && op!="append" && op!="insert" && op!="remove") || (op=="remove")==bool(payload))
        return Failure(error,"编辑需要 op、非空 path 和对应的 value");
    Value* node=&root;
    for (std::size_t i=0;i<path.size();++i) {
        const bool last=i+1==path.size();
        if (auto* fields=std::get_if<Object>(&node->data)) {
            const auto* key=std::get_if<std::string>(&path[i].data);
            if (!key || key->empty()) return Failure(error,"对象属性需要明确键名");
            const auto found=std::find_if(fields->begin(),fields->end(),[&](const auto& kv){return kv.first==*key;});
            if (last && op=="append" && found==fields->end() && !expected) {
                fields->emplace_back(*key,Value(Array{*payload}));
                return true;
            }
            if (last && op=="set" && found==fields->end() && !expected) {
                fields->emplace_back(*key,*payload);
                return true;
            }
            if (found==fields->end() || (last && op=="insert")) return Failure(error,"找不到对应的列表或属性");
            if (last && expected && *expected!=found->second) return Failure(error,"属性与编辑基准不符");
            if (last && op=="remove") {
                fields->erase(found);
                return true;
            }
            node=&found->second;
        } else if (auto* rows=std::get_if<Array>(&node->data)) {
            std::size_t index{};
            const bool insert=last && op=="insert";
            if (!Index(path[i],rows->size()+(insert ? 1u : 0u),index)) return Failure(error,"列表位置从 1 开始，且不能越界");
            if (last && expected && (index>=rows->size() || *expected!=(*rows)[index]))
                return Failure(error,"列表内容与编辑基准不符");
            if (insert) {
                rows->insert(rows->begin()+static_cast<Array::difference_type>(index),*payload);
                return true;
            }
            if (last && op=="remove") {
                rows->erase(rows->begin()+static_cast<Array::difference_type>(index));
                return true;
            }
            node=&(*rows)[index];
        } else return Failure(error,"不能进入标量的下级路径");
    }
    if (op=="append") {
        auto* rows=std::get_if<Array>(&node->data);
        if (!rows) return Failure(error,"追加操作需要指向列表");
        rows->push_back(*payload);
    } else if (op=="set") *node=*payload;
    else return Failure(error,"编辑操作无效");
    return true;
}

bool Formula(const Value& node,const std::set<std::string>& ports,unsigned depth,std::string& expression) {
    if (depth>32 || expression.size()>1024) return false;
    if (const auto* v=Member(node,"value")) {
        if (!Only(node,{"value"}) || std::holds_alternative<Object>(v->data) ||
            std::holds_alternative<Array>(v->data) || std::holds_alternative<std::monostate>(v->data)) return false;
        expression+=Json(*v);
        return true;
    }
    if (Member(node,"port")) {
        const auto port=Str(node,"port");
        if (!Only(node,{"port"}) || !ports.contains(port)) return false;
        expression+=port;
        return true;
    }
    if (!Only(node,{"op","args"})) return false;
    const auto op=Str(node,"op");
    const auto& args=Rows(node,"args");
    static const std::set<std::string> binary{"+","-","*","/","%","==","!=","<","<=",">",">=","&&","||"};
    const bool unary=(op=="!" || op=="-") && args.size()==1;
    const bool condition=op=="choose";
    const bool infix=!unary && binary.contains(op);
    if ((condition && args.size()!=3) || (infix && args.size()!=2) ||
        args.empty() || args.size()>3 || op.empty()) return false;
    if (unary) expression+=op;
    else if (!condition && !infix) {
        if (op.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789")!=std::string::npos) return false;
        expression+=op;
    }
    expression+="(";
    for (std::size_t i=0;i<args.size();++i) {
        if (i) expression+=condition ? (i==1 ? "?" : ":") : infix ? op : ",";
        if (!Formula(args[i],ports,depth+1,expression)) return false;
    }
    expression+=")";
    return expression.size()<=1024;
}

bool DecisionFormula(Value& model,const Value& table,std::string& error) {
    if (Member(model,"formula") || Member(model,"expression") || !Only(table,{"cases","otherwise"}) ||
        Rows(table,"cases").empty() || !Member(table,"otherwise"))
        return Failure(error,"条件表需要有序的 cases 列表和完整的 otherwise 结果");
    const auto term=[](const Value& value) {
        return std::holds_alternative<Object>(value.data) ? value : Value(Object{{"value",value}});
    };
    const auto operation=[](const std::string& name,Array args) {
        return Value(Object{{"op",Value(name)},{"args",Value(std::move(args))}});
    };
    Value formula=term(*Member(table,"otherwise"));
    const auto& branches=Rows(table,"cases");
    if (branches.size()>28) return Failure(error,"条件表嵌套超出表达式深度");
    for (auto row=branches.rbegin();row!=branches.rend();++row) {
        if (!Only(*row,{"when","then","mode"}) || !Member(*row,"then") || Rows(*row,"when").empty())
            return Failure(error,"条件表每一行都需要 when 比较列表和 then 输出");
        const auto mode=Str(*row,"mode");
        if (!mode.empty() && mode!="all" && mode!="any") return Failure(error,"条件表的 mode 应为 all 或 any");
        Value predicate;
        bool first=true;
        for (const auto& clause:Rows(*row,"when")) {
            const auto op=Str(clause,"op");
            if (!Only(clause,{"port","op","value"}) || !Member(clause,"value") ||
                (op!="==" && op!="!=" && op!="<" && op!="<=" && op!=">" && op!=">="))
                return Failure(error,"条件表需要端口、比较运算和比较值");
            auto test=operation(op,Array{Value(Object{{"port",Value(Str(clause,"port"))}}),term(*Member(clause,"value"))});
            if (first) predicate=std::move(test);
            else predicate=operation(mode=="any" ? "||" : "&&",Array{std::move(predicate),std::move(test)});
            first=false;
        }
        formula=operation("choose",Array{std::move(predicate),term(*Member(*row,"then")),std::move(formula)});
    }
    Erase(model,"decision_table");
    Set(model,"formula",std::move(formula));
    return true;
}

bool Implement(Value& spec,std::string& error) {
    if (!std::holds_alternative<Object>(spec.data)) return Failure(error,"模型需要对象");
    if (const auto* table=Member(spec,"decision_table")) if (!DecisionFormula(spec,*table,error)) return false;
    if (const auto* formula=Member(spec,"formula")) {
        if (Member(spec,"expression") || Member(spec,"source") || Member(spec,"provider") ||
            (Member(spec,"profile") && Str(spec,"profile")!="typed"))
            return Failure(error,"每个模型只能选一种实现方式");
        std::set<std::string> ports;
        for (const auto& slot:Rows(spec,"inputs")) {
            const auto* name=std::get_if<std::string>(&slot.data);
            if (!name || !ports.insert(*name).second) return Failure(error,"模型端口名必须唯一");
        }
        std::string expression;
        if (!Formula(*formula,ports,0,expression)) return Failure(error,"表达式树包含无效的端口、运算、值或嵌套");
        Erase(spec,"formula");
        Set(spec,"expression",Value(std::move(expression)));
        Set(spec,"profile",Value("typed"));
    }
    if (Str(spec,"profile")=="composition") {
        auto& fields=std::get<Object>(spec.data);
        for (auto& [key,value]:fields) if (key=="nodes") {
            auto* nodes=std::get_if<Array>(&value.data);
            if (!nodes) return Failure(error,"组合节点需要列表");
            for (auto& node:*nodes) {
                auto* data=std::get_if<Object>(&node.data);
                if (!data) return Failure(error,"组合节点需要对象");
                for (auto& [name,model]:*data) if (name=="model" && !Implement(model,error)) return false;
            }
        }
    }
    if (!Member(spec,"tests") && (Str(spec,"profile")=="typed" || Str(spec,"profile")=="conversion" || Str(spec,"profile")=="composition" || Str(spec,"profile")=="distribution" || Str(spec,"profile")=="response"))
        Set(spec,"tests",Value(Array{}));
    return true;
}

Key ModelKey(const Value& row,std::string_view name="id") {
    computation::ModelVersion revision;
    if (const auto* value=Member(row,"version"); value && !revision.Read(*value)) revision={};
    return {Str(row,name),std::move(revision)};
}

std::string Label(const Key& key) {
    return key.first+"@"+key.second.Label();
}

struct Implementation {
    Value model;
    std::string digest;
    std::string source;
};

bool DeriveModel(Value& spec,const std::atomic_bool& cancelled,core::u64& budget,Value& details,std::string& error,
                 const std::vector<ModelSynthesis::SourceModel>& library) {
    const auto* config=Member(spec,"synthesize");
    if (config && Member(*config,"family")) return Calibration(cancelled,budget).Derive(spec,details,error);
    return ModelSynthesis(cancelled,budget).Solve(spec,details,error,library);
}

Value* Slot(Value& owner,std::string_view name) {
    if (auto* fields=std::get_if<Object>(&owner.data))
        for (auto& [key,value]:*fields) if (key==name) return &value;
    return nullptr;
}

struct GraphPlanner {
    ComputationPlan& plan;
    const std::atomic_bool& cancelled;
    std::string& error;
    std::map<std::string,Implementation> catalog{};
    std::map<Key,std::set<std::string>> candidates{};
    std::map<Key,std::string> pinned{};
    std::set<std::string> supplied{};
    std::set<std::string> selected{};
    Array bindings{};
    Array layers{},neighborhoods{};
    std::string action{};
    std::set<std::string> consumed{};
    std::map<Key,std::string> provided{};
    std::map<Key,std::string> developed{};
    std::set<std::string> reused{};
    std::set<std::string> fresh{},disconnected{};
    bool semantic{};
    std::size_t population_slot{};
    std::size_t operation_start{};
    core::u64 synthesis_budget{400000};

    void Record(std::string type,std::string summary,Value details) {
        plan.operations.emplace_back(Object{{"kind",Value(std::move(type))},{"trigger",Value(action)},{"summary",Value(std::move(summary))},
                                            {"details",std::move(details)}});
        if (population_slot) Set(plan.operations.back(),"population",DecI64(static_cast<i64>(population_slot)));
    }

    bool Register(Value spec,std::string digest,std::string source,bool local,bool created=false) {
        if (created && Member(spec,"synthesize")) {
            Value details;
            std::vector<ModelSynthesis::SourceModel> references;
            for (const auto& [key,entry]:catalog) references.push_back({&entry.model,key,entry.source});
            if (!DeriveModel(spec,cancelled,synthesis_budget,details,error,references)) return false;
            auto& fields=std::get<Object>(details.data);
            fields.emplace_back("id",Value(Str(spec,"id")));
            if (const auto* version=Member(spec,"version")) fields.emplace_back("version",*version);
            if (Str(spec,"profile")=="response") Record("calibrate","构建响应模型 "+Str(spec,"id"),std::move(details));
            else {
                const auto description=Str(spec,"profile")=="composition"?"推导组合 ":"推导 ";
                const auto equation=Str(details,"expression");
                Record("synthesize",description+Str(spec,"id")+" = "+equation,std::move(details));
            }
        }
        if (local && !ResolveDefinition(spec,[&](std::string_view key)->const Value* {
                const auto found=catalog.find(std::string(key));
                return found==catalog.end() ? nullptr : &found->second.model;
            },error)) return false;
        if (!Implement(spec,error)) return false;
        if (digest.empty() && !computation::CheckModel(spec,digest,error)) return false;
        const auto key=ModelKey(spec);
        candidates[key].insert(digest);
        if (local) {
            const auto [entry,added]=pinned.emplace(key,digest);
            if (!added && entry->second!=digest)
                return Failure(error,Label(key)+" 的实现不同，请给新实现单独的版本号");
        }
        if (created) supplied.insert(digest);
        if (Str(spec,"profile")=="composition" && !catalog.contains(digest)) {
            for (const auto& part:Rows(spec,"nodes")) {
                const auto* child=Member(part,"model");
                if (!child || !Register(*child,"",source,false)) {
                    if (error.empty()) error="无法读取组合依赖 "+Str(part,"id");
                    return false;
                }
            }
        }
        catalog.try_emplace(digest,Implementation{std::move(spec),digest,std::move(source)});
        return true;
    }

    bool Load(const Value& request,Array library) {
        for (auto& item:library) {
            const auto* model=Member(item,"model");
            if (model && !Register(*model,Str(item,"content_id"),Str(item,"project"),false)) return false;
        }
        for (const auto& spec:Rows(request,"model_specs")) {
            if (cancelled.load()) return false;
            if (!Register(spec,"","task",true,true)) return false;
        }
        provided=pinned;
        const auto index=[&](const Value& part) {
            const auto* graph=Member(part,"computation");
            if (!graph) return true;
            for (auto model:Rows(*graph,"models")) {
                if (Member(model,"content_id")) continue;
                if (!ResolveDefinition(model,[&](std::string_view id)->const Value* {
                    const auto found=catalog.find(std::string(id));
                    return found==catalog.end() ? nullptr : &found->second.model;
                },error) || !Register(std::move(model),"","project",false)) return false;
            }
            return true;
        };
        const auto index_trigger=[&](const Value& owner) {
            if (!index(owner)) return false;
            for (const auto& item:Rows(owner,"population")) if (!index(item)) return false;
            return true;
        };
        if (!index_trigger(plan.proposal)) return false;
        for (const auto& trigger:Rows(plan.proposal,"actions")) if (!index_trigger(trigger)) return false;
        return true;
    }

    bool Open(const Value& container,std::string title,std::size_t slot=0) {
        action=std::move(title);
        population_slot=slot;
        operation_start=plan.operations.size();
        bindings.clear();
        layers.clear();
        neighborhoods.clear();
        fresh.clear();
        selected.clear();
        pinned=provided;
        if (const auto* graph=Member(container,"computation")) {
            if (!Only(*graph,{"models","bindings","layers","neighborhoods"})) return Failure(error,"计算图有无法使用的设置");
            for (auto key:{"models","bindings","layers","neighborhoods"}) {
                const auto* part=Member(*graph,key);
                if (part && !std::holds_alternative<Array>(part->data)) return Failure(error,"计算图的成员需要列表");
            }
            bindings=Rows(*graph,"bindings");
            layers=Rows(*graph,"layers");
            neighborhoods=Rows(*graph,"neighborhoods");
            for (const auto& model:Rows(*graph,"models")) {
                if (Member(model,"content_id")) {
                    auto it=catalog.find(Str(model,"content_id"));
                    if (it==catalog.end() || !Only(model,{"content_id"})) return Failure(error,"模型内容版本不可用");
                    if (!Register(it->second.model,it->first,it->second.source,true)) return false;
                } else if (!Register(model,"","project",true)) return false;
            }
        }
        return true;
    }

    static const Value* Port(const Implementation& item,const std::string& name) {
        const auto* contract=Member(item.model,"contract");
        const auto* inputs=contract?Member(*contract,"inputs"):nullptr;
        return inputs?Member(*inputs,name):nullptr;
    }

    static computation::PortContract Property(const Value& field) {
        computation::PortContract origin;
        origin.kind=Str(field,"kind");
        if (origin.kind.empty()) origin.kind="int";
        origin.semantic=Str(field,"semantic");
        origin.unit=Str(field,"unit");
        double bound{};
        if (sub_detail::ReadF64Json(field,"min_val",bound)) origin.low=bound;
        if (sub_detail::ReadF64Json(field,"max_val",bound)) origin.high=bound;
        return origin;
    }

    using Route=std::vector<const Implementation*>;

    // Conversions are executable catalog entries. A unit name by itself never
    // implies a factor, a conversion in the reverse direction or a rounding rule.
    bool Conversions(const computation::PortContract& from,const computation::PortContract& to,
                     Route& route,std::string& why,bool& ambiguous) const {
        ambiguous=false;
        route.clear();
        if (to.Allows(from,why)) return true;
        if (!from.Numeric() || !to.Numeric() || from.semantic.empty() || from.semantic!=to.semantic ||
            from.unit.empty() || to.unit.empty()) return false;
        struct Edge {
            const Implementation* item;
            computation::ModelContract ports;
            computation::UnitConversion operation;
        };
        std::map<std::string,std::vector<Edge>> next;
        for (const auto& [identity,item]:catalog) {
            if (Str(item.model,"profile")!="conversion") continue;
            const auto* raw=Member(item.model,"contract");
            const auto* rule=Member(item.model,"conversion");
            if (!raw || !rule) continue;
            const auto key=ModelKey(item.model);
            if (const auto chosen=pinned.find(key);chosen!=pinned.end() && chosen->second!=identity) continue;
            Edge edge{&item,{},{}};
            std::string reason;
            if (!edge.ports.Read(*raw,Rows(item.model,"inputs"),reason) ||
                edge.ports.output.semantic!=from.semantic || !edge.operation.Read(*rule,edge.ports,reason)) continue;
            next[edge.ports.inputs.front().unit].push_back(std::move(edge));
        }
        if (next.empty()) return false;
        struct State {computation::PortContract source; Route path;};
        std::vector<State> frontier{{from,{}}};
        std::map<std::string,std::size_t> reached;
        std::size_t remaining=65536;
        const auto describe=[](const Route& chain) {
            std::string description;
            for (const auto* entry:chain) {
                if (!description.empty()) description+=" → ";
                description+=Label(ModelKey(entry->model))+" "+entry->digest.substr(0,18);
            }
            return description;
        };
        for (std::size_t steps=1;!frontier.empty() && steps<=63;++steps) {
            std::vector<State> following;
            for (const auto& state:frontier) {
                const auto edges=next.find(state.source.unit);
                if (edges==next.end()) continue;
                for (const auto& edge:edges->second) {
                    if (cancelled.load() || !remaining) {
                        ambiguous=true;
                        why="换算路径搜索已中止，请显式指定连接";
                        return false;
                    }
                    --remaining;
                    std::string reason;
                    const auto& input=edge.ports.inputs.front();
                    if (!input.Allows(state.source,reason) ||
                        (edge.operation.exact && state.source.multiple%edge.operation.denominator)) continue;
                    auto dest=edge.ports.output;
                    if (dest.absolute_error) {
                        const auto gain=std::abs(static_cast<double>(edge.operation.numerator)/
                                                 static_cast<double>(edge.operation.denominator));
                        if (state.source.absolute_error) {
                            *dest.absolute_error=std::fma(*state.source.absolute_error,input.gain.value_or(gain),*dest.absolute_error);
                            if (!std::isfinite(*dest.absolute_error)) continue;
                        } else dest.absolute_error.reset();
                    }
                    auto path=state.path;
                    path.push_back(edge.item);
                    if (to.Allows(dest,reason)) {
                        if (!route.empty() && route!=path) {
                            ambiguous=true;
                            why="有多条等长换算路径，请明确指定派生模型 · "+describe(route)+" 或 "+describe(path);
                            return false;
                        }
                        route=std::move(path);
                    } else if (route.empty()) {
                        auto [at,first]=reached.emplace(edge.item->digest,steps);
                        if (!first && at->second<steps) continue;
                        following.push_back({std::move(dest),std::move(path)});
                    }
                }
            }
            if (!route.empty()) return true;
            frontier=std::move(following);
        }
        return false;
    }

    std::optional<computation::PortContract> WireContract(std::string_view wire) const {
        if (wire.starts_with("before:")) wire.remove_prefix(7);
        if (wire.starts_with("result:") || wire.starts_with("state:")) {
            const bool result=wire.starts_with("result:");
            const auto name=wire.substr(result?7:6);
            for (const auto& binding:bindings) if (Str(binding,"id")==name) {
                if (result && !Member(binding,"adaptation") && !Member(binding,"evolution")) {
                    const auto found=pinned.find(ModelKey(binding,"model"));
                    if (found!=pinned.end()) {
                        const auto model=catalog.find(found->second);
                        const auto* contract=model!=catalog.end()?Member(model->second.model,"contract"):nullptr;
                        const auto* output=contract?Member(*contract,"output"):nullptr;
                        computation::PortContract port;
                        std::string why;
                        if (output && port.Read(*output,false,why)) return port;
                    }
                }
                std::size_t index{};
                const auto* field=Member(binding,"field");
                const auto& fields=Rows(plan.proposal,"fields");
                if (field && Index(*field,fields.size(),index)) return Property(fields[index]);
            }
            return {};
        }
        if (wire.starts_with("argument:")) {
            for (const auto& trigger:Rows(plan.proposal,"actions")) if (Str(trigger,"name")==action)
                for (const auto& arg:Rows(trigger,"arguments")) if (Str(arg,"id")==wire.substr(9)) {
                    auto port=Property(arg);
                    double bound{};
                    if (sub_detail::ReadF64Json(arg,"min",bound)) port.low=bound;
                    if (sub_detail::ReadF64Json(arg,"max",bound)) port.high=bound;
                    return port;
                }
            return {};
        }
        if (!wire.starts_with("self:") && !wire.starts_with("entity:") && !wire.starts_with("target:") &&
            !wire.starts_with("actor:")) return {};
        core::u64 index{};
        const auto& fields=Rows(plan.proposal,"fields");
        if (core::ParseJsonInteger(wire.substr(wire.rfind(':')+1),index) && index && index<=fields.size())
            return Property(fields[static_cast<std::size_t>(index-1)]);
        return {};
    }

    bool AutoField(const Implementation& item,const std::string& port,std::optional<std::size_t>& result,
                   std::string& meaning,std::string& diagnostic,bool infer=false) const {
        const auto* raw=Port(item,port);
        computation::PortContract receive;
        if (raw && !receive.Read(*raw,true,diagnostic)) return false;
        meaning=receive.semantic.empty()?port:receive.semantic;
        const auto& fields=Rows(plan.proposal,"fields");
        std::vector<std::size_t> matches;
        for (std::size_t i=0;i<fields.size();++i) {
            const auto& field=fields[i];
            if (Str(field,"semantic")!=meaning &&
                (!receive.semantic.empty() || Str(field,"name")!=meaning)) continue;
            if (raw && !receive.Allows(Property(field),diagnostic)) continue;
            matches.push_back(i);
        }
        if (matches.empty() && infer && raw && !receive.unit.empty() && !receive.semantic.empty()) {
            std::size_t cost=65;
            for (std::size_t i=0;i<fields.size();++i) {
                if (Str(fields[i],"semantic")!=meaning) continue;
                Route path;
                std::string reason;
                bool ambiguous{};
                if (!Conversions(Property(fields[i]),receive,path,reason,ambiguous)) {
                    if (ambiguous) {diagnostic=reason;return false;}
                    continue;
                }
                if (path.size()>cost) continue;
                if (path.size()<cost) {cost=path.size();matches.clear();}
                matches.push_back(i);
            }
        }
        if (matches.size()>1) {
            diagnostic="多个属性满足 "+meaning+"，请明确选择输入";
            for (const auto i:matches)
                diagnostic+=" · "+Str(fields[i],"name")+" #"+std::to_string(i+1);
            return false;
        }
        if (matches.empty()) {
            if (diagnostic.empty()) diagnostic="没有与 "+meaning+" 对应的属性";
        } else result=matches.front();
        return true;
    }

    const Implementation* ByOutput(const Value& goal,const std::string& target,
                                    const computation::PortContract& expected) {
        const auto requested=ModelKey(goal,"model");
        const auto* use=Member(goal,"contract");
        const Implementation* best=nullptr;
        std::size_t distance=129;
        Key top;
        std::set<std::string> alternatives;
        std::string diagnostic;
        for (const auto& [identity,item]:catalog) {
            if (cancelled.load()) return nullptr;
            const auto key=ModelKey(item.model);
            if (requested.second && key.second!=requested.second) continue;
            if (!requested.first.empty() && key.first!=requested.first) continue;
            if (const auto locked=pinned.find(key);locked!=pinned.end() && locked->second!=identity) continue;
            const auto* contract=Member(item.model,"contract");
            const auto* output=contract?Member(*contract,"output"):nullptr;
            if (requested.first.empty() && (target.empty() || (!output?key.first!=target:Str(*output,"semantic")!=target))) continue;
            std::size_t hops=0;
            if (output) {
                computation::ModelContract provided,required;
                std::string reason;
                const auto& ports=Rows(item.model,"inputs");
                if (!provided.Read(*contract,ports,reason) ||
                    (use && (!required.Read(*use,ports,reason) || !provided.Compatible(required,reason)))) {
                    diagnostic=Label(key)+" · "+reason;
                    continue;
                }
                if (!expected.kind.empty() && !expected.Allows(provided.output,reason)) {
                    Route path;
                    bool ambiguous{};
                    if (Str(goal,"resolve")!="dependencies" || !Conversions(provided.output,expected,path,reason,ambiguous)) {
                        diagnostic=Label(key)+" · "+reason;
                        continue;
                    }
                    hops=path.size();
                }
                if (requested.first.empty() && Str(item.model,"profile")=="conversion") hops+=64;
            } else if (use) {diagnostic=Label(key)+" 未声明端口契约";continue;}
            if (best && hops>distance) continue;
            if (!best || hops<distance) {top=key;best=&item;distance=hops;alternatives.clear();continue;}
            if (Str(goal,"select")=="latest" && key.first==top.first && key.second!=top.second) {
                const auto comparison=key.second.CompareRelease(top.second);
                if (comparison && *comparison<0) continue;
                if (comparison && *comparison>0) {
                    alternatives.erase(Label(top));
                    top=key;
                    best=&item;
                    continue;
                }
            }
            alternatives.insert(Label(top));
            alternatives.insert(Label(key));
        }
        if (!alternatives.empty()) {
            error="存在多项满足要求的实现，请指定模型及内容版本";
            for (const auto& key:alternatives) {
                if (error.size()>1024) break;
                error+=" · "+key;
            }
            return nullptr;
        }
        if (!best) {
            error="找不到与目标契约相符的计算 "+target+(diagnostic.empty()?std::string{}:" · "+diagnostic);
            return nullptr;
        }
        if (Str(goal,"model").empty() && top.first!=target)
            Record("semantic_match",target+" ← "+Label(top),Value(Object{{"model",Value(top.first)},
                {"content_id",Value(best->digest)},{"contract",*Member(best->model,"contract")}}));
        return best;
    }

    const Implementation* Choose(const Value& goal,std::string capability,
                                 const computation::PortContract* receiving=nullptr) {
        const auto [requested,version]=ModelKey(goal,"model");
        if (!requested.empty()) capability=requested;
        const auto digest=Str(goal,"content_id");
        const auto* interface_use=Member(goal,"contract");
        if (interface_use && Member(goal,"develop")) {
            error="已有实现的要求与开发新实现请分别指定，开发契约应写入 develop.contract";
            return nullptr;
        }
        if (const auto* develop=Member(goal,"develop")) {
            if (Member(goal,"content_id") || Member(goal,"select") || !version || Empty(capability) ||
                !std::holds_alternative<Object>(develop->data) || Member(*develop,"content_id") ||
                !Member(*develop,"inputs") || !std::holds_alternative<Array>(Member(*develop,"inputs")->data) ||
                (Member(*develop,"id") && Str(*develop,"id")!=capability) ||
                (Member(*develop,"version") && ModelKey(*develop).second!=version)) {
                error="按需开发需要精确的模型标识、版本和 develop.inputs。内容标识或自动选择版本不能同时使用";
                return nullptr;
            }
            const Key key{capability,version};
            Value proposal=*develop;
            Set(proposal,"id",Value(capability));
            Set(proposal,"version",version.ToValue());
            std::string recipe;
            if (core::CanonicalJsonSha256Hex(proposal,recipe)!=core::JsonError::NONE) {
                error="无法确定模型开发内容 "+Label(key);
                return nullptr;
            }
            if (const auto mark=developed.find(key);mark!=developed.end() && mark->second!=recipe) {
                error=Label(key)+" 在本次规划中有两份不同的开发定义，请统一内容或指定不同的版本";
                return nullptr;
            }
            if (candidates.contains(key) || pinned.contains(key)) {
                Value exact=goal;
                Erase(exact,"develop");
                const auto* available=Choose(exact,capability);
                if (!available) return nullptr;
                if (Rows(available->model,"inputs")!=Rows(proposal,"inputs")) {
                    error=Label(key)+" 现有版本的输入端口与要求不同，请明确选择另一版本";
                    return nullptr;
                }
                if (const auto* target=Member(proposal,"contract")) {
                    const auto* offered=Member(available->model,"contract");
                    computation::ModelContract actual,required;
                    const auto& ports=Rows(proposal,"inputs");
                    if (!offered || !actual.Read(*offered,ports,error) || !required.Read(*target,ports,error) ||
                        !actual.Compatible(required,error)) {
                        error=Label(key)+" 的现有实现无法满足开发契约 · "+(offered?error:"缺少端口声明");
                        return nullptr;
                    }
                }
                if (!developed.contains(key) && reused.insert(available->digest).second)
                    Record("reuse","沿用已有实现 "+Label(key),Value(Object{{"model",Value(capability)},
                        {"version",version.ToValue()},{"content_id",Value(available->digest)},{"source",Value(available->source)}}));
                return available;
            }
            if (cancelled.load()) return nullptr;
            if (!Register(std::move(proposal),"","task",true,true)) {
                error="开发 "+Label(key)+" · "+error;
                return nullptr;
            }
            const auto& built=catalog.at(pinned.at(key));
            developed.emplace(key,std::move(recipe));
            provided.emplace(key,built.digest);
            Record("develop","已为缺少的能力建立模型 "+Label(key),Value(Object{
                {"level",Value(semantic?"L4_CORE_SEMANTICS":"L3_MODEL")},{"model",built.model},{"content_id",Value(built.digest)}}));
            return &built;
        }
        if (Member(goal,"version") && !version) {
            error="请指定正整数版本或命名版本";
            return nullptr;
        }
        if (Member(goal,"content_id")) {
            const auto found=catalog.find(digest);
            if (found==catalog.end()) { error="选择的模型内容版本不可用"; return nullptr; }
            const auto key=ModelKey(found->second.model);
            if ((!requested.empty() && key.first!=requested) || (version && key.second!=version)) {
                error="模型内容版本与所选标识或版本号不符";
                return nullptr;
            }
            if (interface_use) {
                computation::ModelContract actual,required;
                const auto* spec=Member(found->second.model,"contract");
                const auto& ports=Rows(found->second.model,"inputs");
                if (!spec) {error="所选内容没有端口契约";return nullptr;}
                if (!actual.Read(*spec,ports,error) || !required.Read(*interface_use,ports,error) ||
                    !actual.Compatible(required,error)) return nullptr;
            }
            return &found->second;
        }
        if (interface_use || (receiving && requested.empty() && !Empty(capability))) {
            if (Empty(capability) && interface_use)
                if (const auto* output=Member(*interface_use,"output")) capability=Str(*output,"semantic");
            return ByOutput(goal,capability,receiving?*receiving:computation::PortContract{});
        }
        if (Empty(capability)) {
            error="请指定模型标识或为输出属性声明精确的语义标识";
            return nullptr;
        }
        Key match{capability,version};
        if (!version) {
            for (const auto& [key,_]:candidates) {
                if (key.first!=capability) continue;
                if (match.second && Str(goal,"select")!="latest") {
                    error=capability+" 有多个版本，请指定 version、content_id 或 select=latest";
                    return nullptr;
                }
                if (match.second) {
                    const auto comparison=key.second.CompareRelease(match.second);
                    if (!comparison || !*comparison) {
                        error=capability+" 的版本无法唯一排序，请按版本或内容标识选择";
                        return nullptr;
                    }
                    if (*comparison<0) continue;
                }
                match=key;
            }
        }
        if (const auto it=pinned.find(match);it!=pinned.end()) return &catalog.at(it->second);
        if (const auto it=candidates.find(match);it!=candidates.end()) {
            if (it->second.size()==1) return &catalog.at(*it->second.begin());
            error=Label(match)+" 存在多种实现，请按 content_id 选择";
            return nullptr;
        }
        error="没有可执行的模型 "+capability+"，可以指定版本并通过 develop 提供计算定义，或在 model_specs 中定义模型";
        return nullptr;
    }

    std::string SubjectName(std::size_t index) const {
        const auto object=authoring_schema::OpeningSubject::Find(plan.proposal,sub_detail::DecU64(index+1));
        if (object.entry) return object.Name();
        return "#"+std::to_string(index+1);
    }

    bool ResolveIndex(const Value& key,std::string_view collection,std::size_t& index) {
        const auto& items=Rows(plan.proposal,collection);
        if (Index(key,items.size(),index)) return true;
        const auto* id=std::get_if<std::string>(&key.data);
        if (collection=="entities") {
            const auto subject=authoring_schema::OpeningSubject::Find(plan.proposal,key);
            if (!subject.entry || !std::in_range<std::size_t>(subject.id))
                return Failure(error,"对象不存在或名称不唯一，请用开局中的身份指定对象");
            index=static_cast<std::size_t>(subject.id-1);
            return true;
        }
        if (!id || Empty(*id)) return Failure(error,"请指定对象或属性的名称、语义标识或正整数编号");
        std::optional<std::size_t> hit;
        for (std::size_t i=0;i<items.size();++i) {
            if (Str(items[i],"name")!=*id && (collection!="fields" || Str(items[i],"semantic")!=*id)) continue;
            if (hit) return Failure(error,"引用不唯一，请用编号指定 "+*id);
            hit=i;
        }
        if (!hit) return Failure(error,"找不到对应的 "+*id);
        index=*hit;
        return true;
    }

    bool Wire(const Value& input,bool typed,std::size_t entity,bool multiple,std::string& value) {
        if (const auto* source=std::get_if<std::string>(&input.data)) {
            value=*source;
            return true;
        }
        if (semantic) {
            if (const auto* previous=Member(input,"before")) {
                if (!Only(input,{"before"}) || Member(*previous,"before") ||
                    !Wire(*previous,typed,entity,multiple,value)) return Failure(error,"变化前的输入来源无效");
                value="before:"+value;
                return true;
            }
            for (const auto* mode:{"changed","present","population","total"}) {
                if (const auto* key=Member(input,mode)) {
                    std::size_t property{};
                    if (!Only(input,{mode}) || !ResolveIndex(*key,"fields",property)) return false;
                    value=std::string(mode)+":"+std::to_string(property+1);
                    return true;
                }
            }
        }
        if (const auto* literal=Member(input,"literal")) {
            if (!Only(input,{"literal"})) return Failure(error,"常量输入只能声明 literal");
            value=(typed ? "literal:" : "const:")+Json(*literal);
            return true;
        }
        for (const auto* kind:{"result","state"}) if (Member(input,kind)) {
            if (!Only(input,{kind,"same_entity"})) return Failure(error,"依赖项需要绑定标识");
            bool scoped=multiple;
            if (Member(input,"same_entity") && !core::common_detail::ReadBool(input,"same_entity",scoped))
                return Failure(error,"same_entity 需要布尔值");
            value=std::string(kind)+":"+Str(input,kind)+(scoped ? "."+std::to_string(entity+1) : "");
            return true;
        }
        if (Member(input,"sample")) {
            std::size_t x{},y{};
            if (!Only(input,{"sample","x","y"}) || !Member(input,"x") || !Member(input,"y") ||
                !ResolveIndex(*Member(input,"x"),"fields",x) || !ResolveIndex(*Member(input,"y"),"fields",y))
                return Failure(error,"采样输入需要场标识和两个坐标属性");
            value="sample:"+Str(input,"sample")+":"+std::to_string(x+1)+":"+std::to_string(y+1);
            return true;
        }
        std::size_t field{};
        const auto* ref=Member(input,"field");
        if (!ref && Member(input,"relation") && Member(input,"attribute")) {
            const auto direction=Str(input,"direction"),metric=Str(input,"aggregate"),name=Str(input,"relation");
            const auto key=Str(input,"attribute"),phase=Str(input,"stage");
            if ((direction!="in" && direction!="out") || Empty(name) || Empty(key) || key.find(':')!=key.npos ||
                (!phase.empty() && phase!="active" && phase!="scheduled") ||
                !Only(input,{"direction","relation","aggregate","attribute","stage"}))
                return Failure(error,"关系属性需要方向、属性名和关系名");
            value=direction+(phase=="scheduled"?".scheduled.":".edge.")+(metric.empty()?"latest":metric)+":"+key+":"+name;
            return true;
        }
        if (!ref && Member(input,"relation")) {
            const auto direction=Str(input,"direction"),metric=Str(input,"aggregate"),name=Str(input,"relation");
            if ((direction!="in" && direction!="out") || Empty(name) || !Only(input,{"direction","relation","aggregate"}) ||
                (metric!="degree" && metric!="pending" && metric!="wait" && metric!="age" && metric!="remaining" &&
                 metric!="active" && metric!="booked" && metric!="expiring"))
                return Failure(error,"关系读数需要 in 或 out 方向、关系名称和有效的连接或时间读数");
            value=direction+"."+metric+":"+name;
            return true;
        }
        if (!ref) return Failure(error,"输入需要属性、常量、上游绑定或采样设置");
        if (!ResolveIndex(*ref,"fields",field)) return false;
        const auto number=std::to_string(field+1);
        if (const auto* space=Member(input,"near")) {
            if (semantic || !Only(input,{"field","near","aggregate"})) return Failure(error,"邻域输入需要属性和统计方式");
            auto name=Str(input,"near");
            if (std::holds_alternative<Object>(space->data)) {
                Value settings=*space;
                name=Str(settings,"id");
                if (name.empty()) return Failure(error,"请为邻域指定 id");
                const auto resolve=[&](Value& node,const char* key) {
                    const auto* source=Member(node,key);
                    if (!source) return true;
                    std::size_t slot{};
                    if (!ResolveIndex(*source,"fields",slot)) return false;
                    Set(node,key,DecI64(static_cast<i64>(slot+1)));
                    return true;
                };
                for (const auto* key:{"x_field","y_field","z_field"}) if (!resolve(settings,key)) return false;
                if (const auto* where=Member(settings,"where")) {
                    Value filter=*where;
                    if (!resolve(filter,"field")) return false;
                    Set(settings,"where",std::move(filter));
                }
                const auto found=std::find_if(neighborhoods.begin(),neighborhoods.end(),[&](const auto& entry){
                    return Str(entry,"id")==name;
                });
                if (found==neighborhoods.end()) {
                    neighborhoods.push_back(settings);
                    Record("neighborhood","建立空间邻域 "+name,std::move(settings));
                } else if (Json(*found)!=Json(settings)) return Failure(error,"邻域 "+name+" 已有不同的定义");
            }
            if (std::none_of(neighborhoods.begin(),neighborhoods.end(),[&](const auto& item){return Str(item,"id")==name;}))
                return Failure(error,"找不到空间邻域 "+name);
            const auto op=Str(input,"aggregate");
            value="near."+(op.empty()?std::string("sum"):op)+":"+number+":"+name;
            return true;
        }
        if (Member(input,"relation")) {
            const auto direction=Str(input,"direction");
            if (!Only(input,{"field","direction","relation","aggregate"}) || (direction!="in" && direction!="out"))
                return Failure(error,"关系输入需要 in 或 out 方向及关系名");
            auto aggregate=Str(input,"aggregate");
            value=direction+(aggregate.empty() || aggregate=="sum" ? "" : "."+aggregate)+":"+number+":"+Str(input,"relation");
            return true;
        }
        if (Member(input,"role")) {
            const auto role=Str(input,"role");
            if ((action.empty() && (!population_slot || role!="actor")) || !Only(input,{"field","role"}) || (role!="actor" && role!="target"))
                return Failure(error,"行动中的 role 需要 actor 或 target");
            value=role+":"+number;
            return true;
        }
        if (!Only(input,{"field","entity"})) return Failure(error,"输入的属性引用无效");
        if (const auto* other=Member(input,"entity")) {
            std::size_t index{};
            if (!ResolveIndex(*other,"entities",index)) return false;
            value="entity:"+std::to_string(index+1)+":"+number;
        } else value="self:"+number;
        return true;
    }

    bool Connect(const Implementation& model,const Value& goal,std::size_t entity,bool multiple,Array& args) {
        const auto* inputs=Member(goal,"inputs");
        const auto* ports=inputs ? std::get_if<Object>(&inputs->data) : nullptr;
        if (inputs && !ports) return Failure(error,"请按端口名连接输入");
        const auto& names=Rows(model.model,"inputs");
        if (ports) for (const auto& [name,_]:*ports) {
            if (std::find(names.begin(),names.end(),Value(name))==names.end()) return Failure(error,"模型没有输入端口 "+name);
        }
        const bool typed=Str(model.model,"profile")=="conversion" || Str(model.model,"profile")=="registered_i64" || Str(model.model,"profile")=="typed" || Str(model.model,"profile")=="composition" || Str(model.model,"profile")=="distribution" || Str(model.model,"profile")=="response";
        for (const auto& port:names) {
            const auto& name=std::get<std::string>(port.data);
            const auto* input=inputs ? Member(*inputs,name) : nullptr;
            std::string source;
            if (input) {
                if (!Wire(*input,typed,entity,multiple,source)) {error="输入 "+name+" · "+error; return false;}
            } else {
                std::optional<std::size_t> field;
                std::string meaning,why;
                if (!AutoField(model,name,field,meaning,why) || !field) return Failure(error,"请指定端口 "+name+" 的来源 · "+why);
                source="self:"+std::to_string(*field+1);
            }
            args.emplace_back(std::move(source));
        }
        return true;
    }

    // Derivations use internal scalar nodes. Only the final binding owns a world field.
    bool Derive(const Implementation*& result,const Value& goal,std::size_t entity,bool multiple,Array& args,
                const computation::PortContract* target_port=nullptr,const Route* converters=nullptr) {
        bool requested=Str(goal,"resolve")=="dependencies" || (converters && !converters->empty());
        if (const auto* wiring=Member(goal,"inputs")) {
            const auto* ports=std::get_if<Object>(&wiring->data);
            if (!ports) return Failure(error,"请按端口名连接输入");
            for (const auto& [_,value]:*ports) if (Member(value,"derive")) requested=true;
        }
        if (!requested) return Connect(*result,goal,entity,multiple,args);
        Array nodes,ports;
        std::set<std::string> active,port_ids;
        std::map<std::string,std::string> external,invocations;
        std::vector<const Implementation*> order;
        std::size_t remaining=256;
        const auto external_name=[&](const std::string& name,const std::string& source) {
            if (const auto found=external.find(source);found!=external.end()) return found->second;
            auto port=name;
            unsigned collision=1;
            while (!port_ids.insert(port).second) port=name.substr(0,42)+"_"+std::to_string(++collision);
            ports.emplace_back(port);
            args.emplace_back(source);
            external.emplace(source,port);
            return port;
        };
        const auto emit=[&](const Implementation& item,Object links,std::string& output) {
            const auto token=item.digest+Json(Value(links));
            if (const auto existing=invocations.find(token);existing!=invocations.end()) {
                output=existing->second;
                return true;
            }
            if (nodes.size()==64 || ports.size()>16) return Failure(error,"派生计算需要至多 64 个节点和 16 个外部输入");
            output="node"+std::to_string(nodes.size()+1);
            invocations.emplace(token,output);
            nodes.emplace_back(Object{{"id",Value(output)},{"model",item.model},{"arguments",Value(std::move(links))}});
            order.push_back(&item);
            return true;
        };
        const auto adapt=[&](const computation::PortContract& source,const computation::PortContract& receiver,
                             const std::string& name,Value& link) {
            Route path;
            bool ambiguous{};
            std::string why;
            if (!Conversions(source,receiver,path,why,ambiguous)) return Failure(error,name+" · "+why);
            if (path.empty()) return true;
            Array chain;
            for (const auto* hop:path) {
                const auto& input=std::get<std::string>(Rows(hop->model,"inputs").front().data);
                std::string node;
                if (!emit(*hop,{{input,link}},node)) return false;
                link=Value(Object{{"node",Value(node)}});
                chain.emplace_back(Object{{"id",Value(Label(ModelKey(hop->model)))},{"content_id",Value(hop->digest)},
                    {"contract",*Member(hop->model,"contract")},{"conversion",*Member(hop->model,"conversion")}});
            }
            Record("convert",name+" · "+source.unit+" → "+receiver.unit,Value(Object{
                {"semantic",Value(source.semantic)},{"path",Value(std::move(chain))}}));
            return true;
        };
        const auto walk=[&](auto&& self,const Implementation& item,const Value& step,
                            bool infer,std::string& output,const computation::PortContract* destination)->bool {
            if (cancelled.load()) return false;
            if (remaining==0 || active.size()>=64) return Failure(error,"输入派生超出计算图的节点容量");
            --remaining;
            const auto& names=Rows(item.model,"inputs");
            const auto* supplied_inputs=Member(step,"inputs");
            if (supplied_inputs) {
                const auto* fields=std::get_if<Object>(&supplied_inputs->data);
                if (!fields) return Failure(error,"派生参数需要以端口名作为键");
                for (const auto& [name,_]:*fields) if (std::find(names.begin(),names.end(),Value(name))==names.end())
                    return Failure(error,Label(ModelKey(item.model))+" 没有参数 "+name);
            }
            const auto identity=item.digest+(supplied_inputs ? Json(*supplied_inputs) : "");
            if (!active.insert(identity).second) return Failure(error,"输入派生存在循环 "+Label(ModelKey(item.model)));
            Object links;
            for (const auto& port:names) {
                const auto& name=std::get<std::string>(port.data);
                const auto* input=supplied_inputs ? Member(*supplied_inputs,name) : nullptr;
                const auto* dependency=input ? Member(*input,"derive") : nullptr;
                std::optional<std::size_t> property;
                std::string meaning=name,diagnostic;
                if (!input && !AutoField(item,name,property,meaning,diagnostic,infer))
                    return Failure(error,"输入 "+name+" · "+diagnostic);
                const bool implicit=!input && infer && !property;
                if (dependency || implicit) {
                    const Value infer_spec(Object{{"resolve",Value("dependencies")}});
                    const auto& choice=dependency ? *dependency : infer_spec;
                    if ((dependency && !Only(*input,{"derive"})) ||
                        !Only(choice,{"model","version","content_id","select","inputs","resolve","develop","contract"}) ||
                        (Member(choice,"select") && Str(choice,"select")!="latest") ||
                        (Member(choice,"resolve") && Str(choice,"resolve")!="properties" && Str(choice,"resolve")!="dependencies"))
                        return Failure(error,"派生输入 "+name+" 需要指定模型和各端口来源");
                    computation::PortContract receiver;
                    const auto* signature=Port(item,name);
                    if (signature && !receiver.Read(*signature,true,error)) return false;
                    if (signature && !receiver.semantic.empty()) meaning=receiver.semantic;
                    const auto* upstream=Choose(choice,meaning,signature?&receiver:nullptr);
                    if (!upstream) {error="无法连接 "+name+" · "+error;return false;}
                    std::string node;
                    if (!self(self,*upstream,choice,Str(choice,"resolve")!="properties",node,infer && signature?&receiver:nullptr)) {
                        error="输入 "+name+" · "+error;
                        return false;
                    }
                    links.emplace_back(name,Value(Object{{"node",Value(std::move(node))}}));
                } else if (input && Member(*input,"literal")) {
                    if (!Only(*input,{"literal"})) return Failure(error,"常量输入只能指定 literal");
                    links.emplace_back(name,*input);
                } else {
                    std::string wire;
                    if (input) {
                        if (!Wire(*input,true,entity,multiple,wire)) {error="输入 "+name+" · "+error;return false;}
                    } else {
                        if (!property) return Failure(error,"输入 "+name+" · "+diagnostic);
                        wire="self:"+std::to_string(*property+1);
                    }
                    Value link(Object{{"input",Value(external_name(name,wire))}});
                    if (infer) {
                        const auto* spec=Port(item,name);
                        const auto source=WireContract(wire);
                        if (source && spec) {
                            computation::PortContract input_contract;
                            if (!input_contract.Read(*spec,true,error) || !adapt(*source,input_contract,name,link)) return false;
                        }
                    }
                    links.emplace_back(name,std::move(link));
                }
            }
            active.erase(identity);
            if (!emit(item,std::move(links),output)) return false;
            const auto* contract=Member(item.model,"contract");
            const auto* spec=contract?Member(*contract,"output"):nullptr;
            if (destination && spec) {
                computation::PortContract provided_output;
                Value link(Object{{"node",Value(output)}});
                if (!provided_output.Read(*spec,false,error) || !adapt(provided_output,*destination,
                    Label(ModelKey(item.model))+" 输出",link)) return false;
                output=Str(link,"node");
            }
            return true;
        };
        std::string output;
        const bool infer_inputs=Str(goal,"resolve")=="dependencies";
        if (!walk(walk,*result,goal,infer_inputs,output,infer_inputs?target_port:nullptr)) return false;
        if (converters && !converters->empty()) {
            Array trace;
            for (const auto* hop:*converters) {
                const auto& port=std::get<std::string>(Rows(hop->model,"inputs").front().data);
                const Value prior(Object{{"node",Value(output)}});
                if (!emit(*hop,{{port,prior}},output)) return false;
                trace.emplace_back(Object{{"id",Value(Label(ModelKey(hop->model)))},{"content_id",Value(hop->digest)},
                    {"contract",*Member(hop->model,"contract")},{"conversion",*Member(hop->model,"conversion")}});
            }
            Record("convert","按指定路径换算输出 · "+std::to_string(trace.size())+" 步",Value(trace));
        }
        if (nodes.size()==1) {
            args.clear();
            return Connect(*result,goal,entity,multiple,args);
        }
        const auto signature=Json(Value(nodes));
        if (signature.empty()) return Failure(error,"派生模型无法固定为作品内容");
        const auto name="composition."+core::Sha256::HashPrefixedHex(signature).substr(7);
        const auto title=Str(result->model,"description");
        Value assembled(Object{{"id",Value(name)},{"version",DecI64(1)},{"description",Value(title)},
            {"profile",Value("composition")},{"nodes",Value(std::move(nodes))},{"output",Value(output)},
            {"inputs",Value(std::move(ports))},{"tests",Value(Array{})}});
        if (!computation::ModelContract::Compose(assembled,error)) return false;
        const auto key=ModelKey(assembled);
        if (!Register(std::move(assembled),"","composition",true)) return false;
        result=&catalog.at(pinned.at(key));
        if (consumed.insert(result->digest).second) {
            Array trace;
            for (const auto* item:order) {
                const auto origin=ModelKey(item->model);
                consumed.insert(item->digest);
                trace.emplace_back(Label(origin));
                plan.revisions.emplace_back(Object{{"action",Value(action)},{"model",Value(origin.first)},
                    {"version",origin.second.ToValue()},{"content_id",Value(item->digest)},{"source",Value(item->source)},
                    {"composition",Value(name)}});
            }
            Record("derive",title+" · "+std::to_string(order.size())+" 个计算节点",
                Value(Object{{"model",Value(name)},{"order",Value(std::move(trace))}}));
        }
        return true;
    }

    bool Constraints(const Value& request,const Array& library) {
        semantic=true;
        action="semantics";
        const auto* prior=Member(plan.proposal,"semantics");
        if (prior && (!Only(*prior,{"models","constraints","types"}) || !Member(*prior,"models") ||
                      !Member(*prior,"constraints"))) return Failure(error,"世界语义需要模型和约束");
        for (const auto& entry:library) {
            if (cancelled.load()) return false;
            const auto* spec=Member(entry,"model");
            if (spec && !Register(*spec,Str(entry,"content_id"),Str(entry,"project"),false)) return false;
        }
        Array rules;
        if (prior) {
            for (const auto& spec:Rows(*prior,"models")) if (!Register(spec,"","project",true)) return false;
            rules=Rows(*prior,"constraints");
        }
        for (const auto& spec:Rows(request,"semantic_specs")) if (!Register(spec,"","task",true,true)) return false;
        for (const auto& goal:Rows(request,"constraints")) {
            if (cancelled.load()) return false;
            if (!Only(goal,{"id","phase","scope","message","model","version","content_id","select","inputs","replace","resolve","develop"}) ||
                (Member(goal,"resolve") && Str(goal,"resolve")!="properties" && Str(goal,"resolve")!="dependencies") ||
                (Member(goal,"select") && Str(goal,"select")!="latest"))
                return Failure(error,"语义目标包含无效选项");
            const auto id=Str(goal,"id"),replacement=Str(goal,"replace");
            const auto previous=std::find_if(rules.begin(),rules.end(),[&](const auto& row) {
                return Str(row,"id")==replacement;
            });
            if ((Member(goal,"replace") && (Empty(replacement) || previous==rules.end())) || Empty(id) ||
                std::any_of(rules.begin(),rules.end(),[&](const auto& row) {return Str(row,"id")==id && id!=replacement;}))
                return Failure(error,"请指定唯一的约束标识，替换时需指出原约束标识");
            std::string scope=Str(goal,"scope");
            const auto* filter=Member(goal,"scope");
            if (filter && std::holds_alternative<Object>(filter->data)) {
                std::size_t i{};
                if (const auto* entity=Member(*filter,"entity");entity && Only(*filter,{"entity"})) {
                    if (!ResolveIndex(*entity,"entities",i)) return false;
                    scope="entity:"+std::to_string(i+1);
                } else if (const auto* field=Member(*filter,"with");field && Only(*filter,{"with"})) {
                    if (!ResolveIndex(*field,"fields",i)) return false;
                    scope="with:"+std::to_string(i+1);
                } else if (Only(*filter,{"category"}) && !Empty(Str(*filter,"category"))) {
                    scope="category:"+Str(*filter,"category");
                } else return Failure(error,"语义作用范围需要实体、属性或类别");
            }
            const auto* chosen=Choose(goal,id);
            if (!chosen) return false;
            Array arguments;
            if (!Derive(chosen,goal,0,false,arguments)) return false;
            const auto key=ModelKey(chosen->model);
            const auto [it,inserted]=pinned.emplace(key,chosen->digest);
            if (!inserted && it->second!=chosen->digest) return Failure(error,Label(key)+" 指向多个不同的语义实现");
            Value row(Object{{"id",Value(id)},{"phase",Value(Str(goal,"phase"))},{"scope",Value(scope)},
                {"message",Value(Str(goal,"message"))},{"model",Value(key.first)},{"version",key.second.ToValue()},
                {"inputs",Value(std::move(arguments))}});
            if (previous==rules.end()) rules.push_back(std::move(row));
            else *previous=std::move(row);
        }
        Array models;
        for (const auto& rule:rules) {
            const auto key=ModelKey(rule,"model");
            const auto ref=pinned.find(key);
            if (ref==pinned.end()) return Failure(error,"未锁定约束 "+Str(rule,"id")+" 的计算模型");
            if (selected.insert(ref->second).second) models.push_back(catalog.at(ref->second).model);
        }
        for (const auto& ref:supplied)
            if (!consumed.contains(ref) && !selected.contains(ref))
                return Failure(error,"语义模型尚未连接约束 "+Label(ModelKey(catalog.at(ref).model)));
        Object meaning{{"models",Value(std::move(models))},{"constraints",Value(std::move(rules))}};
        if (prior && Member(*prior,"types")) meaning.emplace_back("types",*Member(*prior,"types"));
        Set(plan.proposal,"semantics",Value(std::move(meaning)));
        return true;
    }

    static bool Candidate(const Value& row) {
        const auto* value=Member(row,"candidate");
        return value && *value==Value(true);
    }

    std::string AuxiliaryId(const std::string& tag,const std::string& avoid={}) const {
        for (std::size_t n=1;;++n) {
            auto id=tag+"."+std::to_string(n);
            if (id!=avoid && std::none_of(bindings.begin(),bindings.end(),[&](const auto& item){return Str(item,"id")==id;}))
                return id;
        }
    }

    bool Combine(const Value& method,Value& current,Value incoming,std::size_t entity,bool multiple,
                 const std::string& display) {
        if (Member(current,"evolution") || Member(current,"adaptation"))
            return Failure(error,"持续状态绑定不能直接转为候选，请将其结果接入独立的下游计算");
        if (!Only(method,{"with","model","version","content_id","select","inputs","develop","resolve"}) ||
            !Member(method,"inputs") || !std::holds_alternative<Object>(Member(method,"inputs")->data) ||
            (Member(method,"select") && Str(method,"select")!="latest") ||
            (Member(method,"resolve") && Str(method,"resolve")!="dependencies" && Str(method,"resolve")!="properties"))
            return Failure(error,"合成需要指定现有绑定、接收两个候选的模型和输入来源");
        const auto* merge=Choose(method,{});
        if (!merge) return false;
        const auto prior=Str(current,"id");
        const auto added=Str(incoming,"id");
        const auto existing=AuxiliaryId("prior",added);
        if (prior==added || std::any_of(bindings.begin(),bindings.end(),[&](const auto& b){return Str(b,"id")==added;}))
            return Failure(error,"请给新增候选单独的标识，合成结果沿用 "+prior);
        Object sources;
        bool left=false,right=false;
        for (const auto& [name,source]:std::get<Object>(Member(method,"inputs")->data)) {
            if (source==Value("$previous")) {
                sources.emplace_back(name,Value("result:"+existing));
                left=true;
            } else if (source==Value("$incoming")) {
                sources.emplace_back(name,Value("result:"+added));
                right=true;
            } else if (source==Value("$initial")) {
                const auto* field=std::get_if<core::Decimal>(&Member(current,"field")->data);
                core::u64 n{};
                if (!field || !core::ParseJsonInteger(field->text,n)) return Failure(error,"合成目标需要属性编号");
                sources.emplace_back(name,Value("self:"+std::to_string(n)));
            } else sources.emplace_back(name,source);
        }
        if (!left || !right) return Failure(error,"合成模型必须同时读取 $previous 与 $incoming");
        auto specification=method;
        Set(specification,"inputs",Value(std::move(sources)));
        Array inputs;
        if (!Derive(merge,specification,entity,multiple,inputs)) return false;
        const auto key=ModelKey(merge->model);
        const auto [it,inserted]=pinned.emplace(key,merge->digest);
        if (!inserted && it->second!=merge->digest) return Failure(error,"合成模型与图中同版本实现不一致 "+Label(key));
        Value final(Object{{"id",Value(prior)},{"model",Value(key.first)},{"version",key.second.ToValue()},
            {"entity",*Member(current,"entity")},{"field",*Member(current,"field")},{"inputs",Value(std::move(inputs))}});
        if (fresh.erase(prior)) fresh.insert(existing);
        Set(current,"id",Value(existing));
        Set(current,"candidate",Value(true));
        Set(incoming,"candidate",Value(true));
        for (auto& [name,source]:std::get<Object>(incoming.data)) {
            const auto redirect=[&](Value& input) {
                if (input==Value("result:"+prior)) input=Value("result:"+existing);
            };
            if (name=="inputs") for (auto& input:std::get<Array>(source.data)) redirect(input);
            if (name=="guard") redirect(source);
        }
        Record("combine",display+" · "+Label(key)+" 合成两个候选",Value(Object{
            {"previous",current},{"incoming",incoming},{"result",final}}));
        bindings.push_back(std::move(incoming));
        bindings.push_back(std::move(final));
        return true;
    }

    bool BindGoal(const Value& goal) {
        if (!Member(goal,"also")) return BindSingle(goal);
        const auto& other=Rows(goal,"also");
        if (other.empty() || other.size()>63 || !Member(goal,"field") || Member(goal,"candidate") ||
            Member(goal,"combine") || Member(goal,"adaptation") || Str(goal,"read_mode")=="current")
            return Failure(error,"联动输出需共同读取起始状态，候选合成或在线校准请按各自的绑定声明");
        auto first=goal;
        Erase(first,"also");
        std::set<std::size_t> affected;
        Array shared_ports;
        const auto bind=[&](const Value& row) {
            const auto* field=Member(row,"field");
            std::size_t index{};
            if (!field || !ResolveIndex(*field,"fields",index)) return false;
            if (!affected.insert(index).second) return Failure(error,"同组输出不能写入同一属性两次");
            return BindSingle(row,&shared_ports,affected.size()==1);
        };
        if (!bind(first)) return false;
        for (const auto& row:other) {
            if (!Only(row,{"field","id","model","version","content_id","select","develop","replace","contract","via","participants"}) ||
                !Member(row,"field")) return Failure(error,"请给每个联动输出指定属性和模型");
            Value paired=first;
            for (const auto* name:{"id","model","version","content_id","select","develop","replace","contract","via","participants"}) Erase(paired,name);
            for (const auto& [key,item]:std::get<Object>(row.data)) Set(paired,key,item);
            if (!bind(paired)) return false;
        }
        Record("shared_inputs","共用步初输入更新 "+std::to_string(affected.size())+" 个属性",
            Value(Object{{"ports",Value(std::move(shared_ports))},{"field",*Member(first,"field")},{"also",Value(other)}}));
        return true;
    }

    bool Collaborators(const Value& goal,Object& row) {
        if (!Member(goal,"participants")) return true;
        auto entries=Rows(goal,"participants");
        if (entries.empty() || entries.size()>16) return Failure(error,"请为本项计算指定 1–16 个协作模型");
        for (auto& item:entries) {
            if (!Only(item,{"id","model","version","content_id","select","contract","develop","role","inputs","when",
                            "required","absolute","relative"})) return Failure(error,"协作模型的设置项无效");
            const auto* chosen=Choose(item,{});
            if (!chosen) return false;
            const auto key=ModelKey(chosen->model);
            const auto [bound,inserted]=pinned.emplace(key,chosen->digest);
            if (!inserted && bound->second!=chosen->digest) return Failure(error,"协作模型与现有版本冲突 "+Label(key));
            for (const auto* name:{"content_id","select","contract","develop"}) Erase(item,name);
            Set(item,"model",Value(key.first));
            Set(item,"version",key.second.ToValue());
        }
        row.emplace_back("participants",Value(std::move(entries)));
        return true;
    }

    bool OutputConversions(const Value& goal,const computation::PortContract& target,Route& path,
                           computation::PortContract& required) {
        required=target;
        if (!Member(goal,"via")) return true;
        const auto& selections=Rows(goal,"via");
        if (selections.empty() || selections.size()>63 || Member(goal,"combine") || Candidate(goal))
            return Failure(error,"via 需要按输出顺序列出 1 至 63 项换算模型，用于直接写入属性");
        if (const auto* timing=Member(goal,"evolution");timing && (Str(*timing,"method")=="rk4" || Str(*timing,"method")=="dopri5"))
            return Failure(error,"积分需要导数单位，请在表达式中明确使用对应速率");
        for (auto it=selections.rbegin();it!=selections.rend();++it) {
            if (!Only(*it,{"model","version","content_id"}) ||
                (!Member(*it,"content_id") && (!Member(*it,"model") || !Member(*it,"version"))))
                return Failure(error,"每一步换算需要指定模型版本或内容标识");
            const auto* converter=Choose(*it,{});
            if (!converter) return false;
            const auto* raw=Member(converter->model,"contract");
            computation::ModelContract signature;
            if (Str(converter->model,"profile")!="conversion" || !raw ||
                !signature.Read(*raw,Rows(converter->model,"inputs"),error) || signature.inputs.size()!=1)
                return Failure(error,"输出路径只能使用声明契约的单输入换算模型");
            std::string detail;
            if (!required.Allows(signature.output,detail))
                return Failure(error,Label(ModelKey(converter->model))+" · "+detail);
            required=signature.inputs.front();
            path.push_back(converter);
        }
        std::reverse(path.begin(),path.end());
        return true;
    }

    bool BindSingle(const Value& goal,Array* shared_ports=nullptr,bool first_output=false) {
        if (!Only(goal,{"id","entity","entities","category","field","model","version","content_id","select","contract",
                        "inputs","evolution","schedule","adaptation","replace","guard","role","action","read_mode","parameter","arguments","resolve","develop","candidate","combine","via","participants"}) || !Member(goal,"field") ||
            (Member(goal,"resolve") && Str(goal,"resolve")!="dependencies" && Str(goal,"resolve")!="properties") ||
            (Member(goal,"select") && Str(goal,"select")!="latest"))
            return Failure(error,"模型目标需要输出属性、对象选择和有效的模型选项");
        std::size_t field{};
        if (!ResolveIndex(*Member(goal,"field"),"fields",field)) return false;
        const auto& target=Rows(plan.proposal,"fields")[field];
        const auto receiver=Property(target);
        Route conversion_path;
        computation::PortContract incoming_signature;
        if (!OutputConversions(goal,receiver,conversion_path,incoming_signature)) return false;
        const auto* primary=Choose(goal,Str(target,"semantic"),&incoming_signature);
        if (!primary) return false;
        if (shared_ports) {
            const auto& signature=Rows(primary->model,"inputs");
            if (first_output) *shared_ports=signature;
            else if (*shared_ports!=signature) return Failure(error,"联动输出模型的输入端口与顺序需要一致");
        }
        const auto& objects=Rows(plan.proposal,"entities");
        if ((Member(goal,"parameter") || Member(goal,"arguments")) && action.empty()) return Failure(error,"行动参数只能用于行动计算");
        const auto role=Str(goal,"role"),read_mode=Str(goal,"read_mode");
        if (Member(goal,"role") && ((!population_slot && action.empty()) || (role!="actor" && role!="target")))
            return Failure(error,"只有行动计算能按 actor 或 target 写入");
        if (!read_mode.empty() && read_mode!="current" && read_mode!="initial")
            return Failure(error,"read_mode 需要 initial 或 current");
        if (int(Member(goal,"entity")!=nullptr)+int(Member(goal,"entities")!=nullptr)+int(Member(goal,"category")!=nullptr)+int(!role.empty())!=1)
            return Failure(error,"每个目标需要指定对象、对象列表、类别或行动角色");
        std::set<std::size_t> indices;
        if (!role.empty()) indices.insert(0);
        else if (const auto* single=Member(goal,"entity")) {
            std::size_t index{};
            if (!ResolveIndex(*single,"entities",index)) return false;
            indices.insert(index);
        } else if (Member(goal,"category")) {
            const auto category=Str(goal,"category");
            if (Empty(category)) return Failure(error,"对象类别不能为空");
            for (std::size_t i=0;i<objects.size();++i) if (Str(objects[i],"category")==category) indices.insert(i);
        } else {
            for (const auto& ref:Rows(goal,"entities")) {
                std::size_t index{};
                if (!ResolveIndex(ref,"entities",index)) return false;
                if (!indices.insert(index).second) return Failure(error,"对象列表中存在重复编号");
            }
        }
        if (indices.empty()) return Failure(error,"目标没有选中任何对象");
        const bool multiple=role.empty() && !Member(goal,"entity");
        const auto replace=Str(goal,"replace");
        const auto* combine=Member(goal,"combine");
        const bool candidate=Candidate(goal);
        if ((Member(goal,"candidate") && !std::holds_alternative<bool>(Member(goal,"candidate")->data)) ||
            (candidate && (combine || Empty(Str(goal,"id")))) ||
            (combine && (Member(goal,"replace") || Empty(Str(*combine,"with")))) ||
            ((candidate || combine) && (Member(goal,"evolution") || Member(goal,"adaptation"))))
            return Failure(error,"独立候选需要 id。合成需要 combine.with，不能同时要求替换或更新持续状态");
        for (const auto entity:indices) {
            if (cancelled.load()) return false;
            const auto suffix=multiple ? "."+std::to_string(entity+1) : "";
            const auto subject=role.empty() ? DecI64(static_cast<i64>(entity+1)) : Value(role);
            const auto display=role.empty() ? SubjectName(entity) : population_slot ? "逐对象 #"+std::to_string(population_slot) : role=="actor" ? "行动者" : "行动目标";
            const auto writer=std::find_if(bindings.begin(),bindings.end(),[&](const Value& row){
                std::size_t property{};
                if (candidate && (replace.empty() || Str(row,"id")!=replace+suffix)) return false;
                return Candidate(row)==candidate && Member(row,"entity") && *Member(row,"entity")==subject && Member(row,"field") &&
                    Index(*Member(row,"field"),Rows(plan.proposal,"fields").size(),property) && property==field;
            });
            if (combine && (writer==bindings.end() || Str(*writer,"id")!=Str(*combine,"with")+suffix || bindings.size()>254))
                return Failure(error,display+" 的合成目标已变化，或计算图没有足够的绑定位置");
            if (writer!=bindings.end() && !combine && (replace.empty() || Str(*writer,"id")!=replace+suffix))
                return Failure(error,display+" 的 "+Str(target,"name")+" 已由 "+Str(*writer,"id")+" 写入，请明确指定 replace 或 combine");
            if (writer==bindings.end() && !replace.empty()) return Failure(error,"待替换的绑定已经改变");
            if (writer==bindings.end() && bindings.size()>=256) return Failure(error,"计算图的绑定超出当前工作台容量");
            auto id=Str(goal,"id");
            if (id.empty() && combine) id=AuxiliaryId("incoming");
            if (id.empty()) id=replace.empty() ? "write."+std::to_string(field+1)+(multiple ? "" : "."+(role.empty()?std::to_string(entity+1):role)) : replace;
            id+=suffix;
            if (read_mode=="current") fresh.insert(id);
            Array args;
            const auto* impl=primary;
            const auto* output_mode=Member(goal,"evolution");
            const bool direct_target=!combine && !candidate && (!output_mode || Str(*output_mode,"method")=="fixed_point");
            if (!Derive(impl,goal,entity,multiple,args,direct_target && conversion_path.empty()?&receiver:nullptr,&conversion_path)) return false;
            const auto key=ModelKey(impl->model);
            Object row{{"id",Value(id)},{"model",Value(key.first)},{"version",key.second.ToValue()},
                {"entity",subject},{"field",DecI64(static_cast<i64>(field+1))},
                {"inputs",Value(std::move(args))}};
            if (const auto* adaptive=Member(goal,"adaptation")) {
                auto config=*adaptive;
                const auto reference=[&](Value& item,const char* key_name) {
                    const auto* name=Member(item,key_name);
                    if (!name) return true;
                    std::size_t index{};
                    if (!ResolveIndex(*name,"fields",index)) return false;
                    Set(item,key_name,DecI64(static_cast<i64>(index+1)));
                    return true;
                };
                for (const auto* key_name:{"revision","observation","enabled","sample","consumed"})
                    if (!reference(config,key_name)) return false;
                auto terms=Rows(config,"terms");
                if (terms.empty()) return Failure(error,"校准需要至少一个权重");
                for (auto& item:terms) if (!reference(item,"field")) return false;
                Set(config,"terms",Value(std::move(terms)));
                row.emplace_back("adaptation",std::move(config));
            }
            for (const auto* option:{"schedule","evolution"}) {
                if (const auto* setting=Member(goal,option)) row.emplace_back(option,*setting);
            }
            if (const auto* guard=Member(goal,"guard")) {
                std::string source;
                if (!Wire(*guard,true,entity,multiple,source)) return false;
                row.emplace_back("guard",Value(std::move(source)));
            }
            const auto pinned_it=pinned.find(key);
            if (pinned_it!=pinned.end() && pinned_it->second!=impl->digest)
                return Failure(error,"同一计算图中 "+Label(key)+" 只能对应一份内容");
            pinned[key]=impl->digest;
            if (!Collaborators(goal,row)) return false;
            if (candidate) row.emplace_back("candidate",Value(true));
            Value binding(std::move(row));
            if (combine) {
                if (!Combine(*combine,*writer,std::move(binding),entity,multiple,display)) return false;
                continue;
            }
            Record(candidate?"candidate":writer==bindings.end() ? "bind" : "replace",
                   (action.empty() ? "" : action+" · ")+display+" · "+Str(target,"name")+" ← "+Label(key),binding);
            if (writer==bindings.end()) bindings.push_back(std::move(binding));
            else {
                Referenced(*writer,disconnected);
                *writer=std::move(binding);
            }
        }
        return true;
    }

    static void Referenced(const Value& row,std::set<std::string>& used) {
        const auto collect=[&](const Value& value) {
            const auto* source=std::get_if<std::string>(&value.data);
            if (source && source->starts_with("result:")) used.insert(source->substr(7));
        };
        for (const auto& value:Rows(row,"inputs")) collect(value);
        if (const auto* guard=Member(row,"guard")) collect(*guard);
    }

    bool Finish(Value& container) {
        while (!disconnected.empty()) {
            std::set<std::string> used,orphaned;
            for (const auto& row:bindings) Referenced(row,used);
            std::erase_if(bindings,[&](const Value& row) {
                const auto id=Str(row,"id");
                if (!Candidate(row) || !disconnected.contains(id) || used.contains(id)) return false;
                Referenced(row,orphaned);
                Record("detach","卸下仅供旧计算使用的候选 "+id,Value(Object{{"id",Value(id)}}));
                return true;
            });
            disconnected=std::move(orphaned);
        }
        std::map<std::pair<std::string,std::string>,std::string> writers;
        for (const auto& entry:bindings) {
            const auto* entity=Member(entry,"entity");
            const auto* field=Member(entry,"field");
            if (!entity || !field) return Failure(error,"计算绑定缺少目标对象或属性");
            std::size_t n{};
            if (!Index(*field,Rows(plan.proposal,"fields").size(),n)) return Failure(error,"计算输出需要有效属性");
            if (!Candidate(entry)) writers.emplace(std::pair{Json(*entity),std::to_string(n+1)},Str(entry,"id"));
        }
        for (auto& entry:bindings) if (fresh.contains(Str(entry,"id"))) {
            const auto self=Json(*Member(entry,"entity"));
            const auto wire=[&](Value& value) {
                const auto* source=std::get_if<std::string>(&value.data);
                if (!source) return;
                auto target=self;
                auto port=std::string_view(*source);
                if (port.starts_with("self:")) port.remove_prefix(5);
                else if (port.starts_with("actor:") || port.starts_with("target:")) {
                    const auto split=port.find(':');
                    target=Json(Value(std::string(port.substr(0,split))));
                    port.remove_prefix(split+1);
                } else if (port.starts_with("entity:")) {
                    port.remove_prefix(7);
                    const auto split=port.find(':');
                    if (split==port.npos) return;
                    const auto digits=port.substr(0,split);
                    core::i64 identity{};
                    if (!core::ParseJsonInteger(digits,identity) || identity<1) return;
                    target=Json(DecI64(identity));
                    port.remove_prefix(split+1);
                } else return;
                if (Candidate(entry) && target==self) {
                    std::size_t n{};
                    if (Index(*Member(entry,"field"),Rows(plan.proposal,"fields").size(),n) && port==std::to_string(n+1)) return;
                }
                const auto match=writers.find({target,std::string(port)});
                if (match!=writers.end() && match->second!=Str(entry,"id")) value=Value("result:"+match->second);
            };
            for (auto& [key,raw]:std::get<Object>(entry.data)) {
                if (key=="guard") wire(raw);
                if (key=="inputs") {
                    auto* inputs=std::get_if<Array>(&raw.data);
                    if (!inputs) return Failure(error,"绑定的输入需要列表");
                    for (auto& value:*inputs) wire(value);
                }
            }
            for (std::size_t i=operation_start;i<plan.operations.size();++i) {
                auto& change=plan.operations[i];
                const auto* details=Member(change,"details");
                if (details && Str(*details,"id")==Str(entry,"id") && Str(change,"trigger")==action)
                    Set(change,"details",entry);
            }
        }
        Array models;
        const auto use=[&](const Value& binding){
            const auto key=ModelKey(binding,"model");
            const auto id=pinned.find(key);
            if (id==pinned.end()) return Failure(error,"没有锁定 "+Label(key)+" 的实现");
            if (!selected.insert(id->second).second) return true;
            const auto& model=catalog.at(id->second);
            models.push_back(model.model);
            plan.revisions.emplace_back(Object{{"action",Value(action)},{"model",Value(key.first)},{"version",key.second.ToValue()},
                {"content_id",Value(model.digest)},{"source",Value(model.source)}});
            if (population_slot) Set(plan.revisions.back(),"population",DecI64(static_cast<i64>(population_slot)));
            return true;
        };
        for (const auto& layer:layers) if (!use(layer)) return false;
        for (const auto& binding:bindings) {
            if (!use(binding)) return false;
            for (const auto& peer:Rows(binding,"participants")) if (!use(peer)) return false;
        }
        consumed.insert(selected.begin(),selected.end());
        if (models.empty()) {
            Erase(container,"computation");
            return true;
        }
        Object graph{{"models",Value(std::move(models))},{"bindings",Value(std::move(bindings))}};
        if (!layers.empty()) graph.emplace_back("layers",Value(std::move(layers)));
        if (!neighborhoods.empty()) graph.emplace_back("neighborhoods",Value(std::move(neighborhoods)));
        Value item(std::move(graph));
        const auto program=computation::Build(item,error,!action.empty() || population_slot!=0);
        if (!program) return false;
        for (auto& group:computation::ExecutionOrder(*program)) {
            if (!action.empty()) Set(group,"action",Value(action));
            if (population_slot) Set(group,"population",DecI64(static_cast<i64>(population_slot)));
            plan.dependencies.push_back(std::move(group));
        }
        Set(container,"computation",std::move(item));
        return true;
    }

    bool EvolveAt(const Value& target,Array& rules,std::size_t& slot) {
        if (Index(target,rules.size(),slot)) {
            const auto method=Str(rules[slot],"op");
            if (method!="evolve" && method!="spawn" && method!="materialize")
                return Failure(error,"逐对象计算目标需要指定已有的演化、创建或展开规则");
            return true;
        }
        if (!Only(target,{"opening","entity","category","role","when","every","offset","generated_only","domain","phase","event","resolution"}) ||
            int(Member(target,"entity")!=nullptr)+int(Member(target,"category")!=nullptr)+int(Member(target,"role")!=nullptr)!=1)
            return Failure(error,"population 需要已有的演化位置，或按 entity、category、role 指定一个作用范围");
        Value selector=target;
        Set(selector,"op",Value("evolve"));
        if (const auto* ref=Member(target,"entity")) {
            std::size_t number{};
            if (!ResolveIndex(*ref,"entities",number)) return false;
            Set(selector,"entity",DecI64(static_cast<i64>(number+1)));
        }
        if (const auto* when=Member(target,"when")) {
            const auto* ref=Member(*when,"field");
            if (!ref) return Failure(error,"逐对象条件缺少属性");
            std::size_t number{};
            if (!ResolveIndex(*ref,"fields",number)) return false;
            auto gate=*when;
            Set(gate,"field",DecI64(static_cast<i64>(number+1)));
            Set(selector,"when",std::move(gate));
        }
        if (const auto* pacing=Member(target,"resolution")) {
            if (!action.empty() || !std::holds_alternative<Object>(pacing->data))
                return Failure(error,"分层演化需要自动推进下的 resolution 对象");
            const auto resolve=[&](Value& owner,const char* key) {
                const auto* ref=Member(owner,key);
                if (!ref) return true;
                std::size_t n{};
                if (!ResolveIndex(*ref,"fields",n)) return false;
                Set(owner,key,DecI64(static_cast<i64>(n+1)));
                return true;
            };
            auto settings=*pacing;
            if (!resolve(settings,"stamp") || !resolve(settings,"field")) return false;
            if (auto* region=Slot(settings,"space")) {
                for (const auto* key:{"x_field","y_field","z_field"}) if (!resolve(*region,key)) return false;
                if (auto* filter=Slot(*region,"where");filter && !resolve(*filter,"field")) return false;
            }
            Set(selector,"resolution",std::move(settings));
        }
        slot=rules.size();
        const auto equivalent=[](auto&& self,const Value& a,const Value& b)->bool {
            const auto* first=std::get_if<Object>(&a.data);
            const auto* second=std::get_if<Object>(&b.data);
            if (!first || !second) return a==b;
            if (first->size()!=second->size()) return false;
            for (const auto& [name,value]:*first) {
                const auto* other=Member(b,name);
                if (!other || !self(self,value,*other)) return false;
            }
            return true;
        };
        const auto normalize=[](Value value) {
            Erase(value,"computation");
            if (!Member(value,"every")) Set(value,"every",DecI64(1));
            if (!Member(value,"offset")) Set(value,"offset",DecI64(0));
            if (!Member(value,"generated_only")) Set(value,"generated_only",Value(false));
            return value;
        };
        const auto wanted=normalize(selector);
        for (std::size_t i=0;i<rules.size();++i) {
            if (Str(rules[i],"op")!="evolve" || !equivalent(equivalent,normalize(rules[i]),wanted)) continue;
            if (slot!=rules.size()) return Failure(error,"同一范围有多项演化，请用 population 指明位置");
            slot=i;
        }
        if (slot==rules.size()) rules.push_back(std::move(selector));
        return true;
    }

    bool Allocate(const Value& request) {
        const auto& tasks=Rows(request,"pairings");
        if (tasks.empty()) return true;
        const auto address=[&](Value& row,const char* name) {
            const auto* field=Member(row,name);
            if (!field) return true;
            std::size_t index{};
            if (!ResolveIndex(*field,"fields",index)) return false;
            Set(row,name,DecI64(static_cast<i64>(index+1)));
            return true;
        };
        auto named=Rows(plan.proposal,"actions");
        for (const auto& pairing:tasks) {
            if (cancelled.load()) return false;
            if (!Only(pairing,{"from","to","label","limit","minimum","allow_self","policy","delay","duration","properties","cost_property",
                    "action","opening","schedule","cost","replace","computation"}) ||
                !Member(pairing,"from") || !Member(pairing,"to") || Empty(Str(pairing,"label")))
                return Failure(error,"分配需要 from、to 两端和关系名 label");
            action=Str(pairing,"action");
            if (Member(pairing,"action") && Empty(action)) return Failure(error,"请指定有效的行动名称");
            Value* owner=&plan.proposal;
            if (!action.empty()) {
                auto match=std::find_if(named.begin(),named.end(),[&](const auto& item){return Str(item,"name")==action;});
                if (match==named.end()) {
                    named.emplace_back(Object{{"name",Value(action)}});
                    owner=&named.back();
                } else owner=&*match;
            }
            auto items=Rows(*owner,"population");
            Value change=pairing;
            for (const auto* key:{"action","cost","schedule","replace"}) Erase(change,key);
            Set(change,"op",Value("match"));
            for (const auto* key:{"from","to"}) {
                Value side=*Member(pairing,key);
                if (!std::holds_alternative<Object>(side.data) || !address(side,"key") || !address(side,"capacity_field"))
                    return Failure(error,"关系两端需要类别、对象或有效的属性引用");
                if (const auto* filter=Member(side,"where")) {
                    auto predicate=*filter;
                    if (!address(predicate,"field")) return false;
                    Set(side,"where",std::move(predicate));
                }
                if (Member(side,"objects")) {
                    Array ids;
                    for (const auto& object:Rows(side,"objects")) {
                        std::size_t i{};
                        if (!ResolveIndex(object,"entities",i)) return false;
                        ids.push_back(DecI64(static_cast<i64>(i+1)));
                    }
                    Set(side,"objects",Value(std::move(ids)));
                }
                Set(change,key,std::move(side));
            }
            for (const auto* property:{"properties","cost_property"})
                if (const auto* setting=Member(pairing,property)) Set(change,property,*setting);
            if (const auto* schedule=Member(pairing,"schedule")) {
                if (!Only(*schedule,{"domain","phase","every","event","offset"}))
                    return Failure(error,"请指定有效的关系分配时间");
                for (const auto& [key,value]:std::get<Object>(schedule->data)) Set(change,key,value);
            }
            std::size_t slot=items.size();
            if (const auto* replace=Member(pairing,"replace")) {
                if (!Index(*replace,items.size(),slot) || Str(items[slot],"op")!="match")
                    return Failure(error,"replace 必须指向该触发方式下的分配规则");
            }
            population_slot=slot+1;
            if (const auto* cost=Member(pairing,"cost")) {
                if (Member(pairing,"computation") || !Only(*cost,{"model","version","select","content_id","develop","inputs"}))
                    return Failure(error,"指定 cost 的模型或直接指定 computation，两者只选一个");
                pinned=provided;
                const auto* selected_model=Choose(*cost,"");
                if (!selected_model) return false;
                const auto* mapping=Member(*cost,"inputs");
                const auto* fields=mapping?std::get_if<Object>(&mapping->data):nullptr;
                const auto& ports=Rows(selected_model->model,"inputs");
                if (!fields || fields->size()!=ports.size()) return Failure(error,"请按成本模型的端口名分别指定输入");
                Array inputs;
                for (const auto& port:ports) {
                    const auto& name=std::get<std::string>(port.data);
                    const auto* raw=Member(*mapping,name);
                    if (!raw) return Failure(error,"分配模型缺少端口 "+name);
                    Value source=*raw;
                    if (!address(source,"from") || !address(source,"to")) return false;
                    inputs.push_back(std::move(source));
                }
                Set(change,"computation",Value(Object{{"models",Value(Array{selected_model->model})},{"inputs",Value(std::move(inputs))}}));
            }
            if (slot==items.size()) items.push_back(change);
            else items[slot]=change;
            Set(*owner,"population",Value(std::move(items)));
            Record("match","分配关系「"+Str(pairing,"label")+"」",std::move(change));
        }
        if (!named.empty()) Set(plan.proposal,"actions",Value(std::move(named)));
        population_slot=0;
        action.clear();
        return true;
    }

    bool PriceModel(Value& rule,const std::string& title,std::size_t position) {
        const auto* score=Member(rule,"computation");
        if (!score) return true;
        const auto& models=Rows(*score,"models");
        if (models.size()!=1) return Failure(error,"分配规则需要一个成本模型");
        auto spec=models.front();
        if (!ResolveDefinition(spec,[&](std::string_view id)->const Value* {
            const auto found=catalog.find(std::string(id));
            return found==catalog.end()?nullptr:&found->second.model;
        },error)) return false;
        std::string digest;
        if (!computation::CheckModel(spec,digest,error) || !Register(spec,digest,"project",false)) return false;
        consumed.insert(digest);
        const auto key=ModelKey(spec);
        auto graph=*score;
        Set(graph,"models",Value(Array{spec}));
        Set(rule,"computation",std::move(graph));
        plan.revisions.emplace_back(Object{{"action",Value(title)},{"model",Value(key.first)},{"version",key.second.ToValue()},
            {"population",DecI64(static_cast<i64>(position))},{"content_id",Value(digest)},{"source",Value(catalog.at(digest).source)}});
        return true;
    }

    // Each column describes an observed scalar. The selected formula keeps
    // only the columns it actually reads, including indirect model inputs.
    bool Learn(const Value& request,Array& goals) {
        const auto& programs=Rows(request,"transitions");
        if (programs.empty()) return true;
        if (programs.size()>32) return Failure(error,"一次最多处理 32 组状态变化");
        std::vector<ModelSynthesis::SourceModel> sources;
        for (const auto& [digest,entry]:catalog) sources.push_back({&entry.model,digest,entry.source});
        for (const auto& table:programs) {
            if (cancelled.load()) return false;
            const auto name=Str(table,"id");
            const auto fail=[&](std::string issue){return Failure(error,"状态变化「"+name+"」 · "+std::move(issue));};
            if (!Only(table,{"id","version","description","entity","category","entities","role","action","parameter",
                "arguments","population","guard","schedule","inputs","required","rows","operations","constants",
                "discover","content_ids","max_bindings","max_nodes","max_candidates","select_match","replace"}) ||
                Empty(name) || !core::ValidUtf8(name,72)) return fail("请填写有效的标识、范围和状态表");
            if (int(Member(table,"entity")!=nullptr)+int(Member(table,"entities")!=nullptr)+
                int(Member(table,"category")!=nullptr)+int(Member(table,"role")!=nullptr)+
                int(Member(table,"population")!=nullptr)!=1) return fail("请选择一种作用范围");
            for (const auto* key:{"inputs","select_match","replace"})
                if (const auto* map=Member(table,key);map && !std::holds_alternative<Object>(map->data))
                    return fail(std::string(key)+" 需要用字段名称映射选项");
            const auto& samples=Rows(table,"rows");
            if (samples.size()<2 || samples.size()>32) return fail("请提供 2 至 32 组变化前后的属性值");
            const auto names=[](const Value& sample,const char* key) {
                std::set<std::string> found;
                const auto* side=Member(sample,key);
                const auto* fields=side?std::get_if<Object>(&side->data):nullptr;
                if (fields) for (const auto& [column,_]:*fields) found.insert(column);
                return found;
            };
            const auto from=names(samples.front(),"before"),to=names(samples.front(),"after");
            if (from.empty() || to.empty() || from.size()>16 || to.size()>16)
                return fail("每行的 before 和 after 各需要 1 至 16 列");
            for (const auto& sample:samples) {
                if (!Only(sample,{"before","after"}) || names(sample,"before")!=from || names(sample,"after")!=to)
                    return fail("各行的输入列与结果列必须一致");
            }
            for (const auto* key:{"inputs","select_match","replace"}) if (const auto* map=Member(table,key)) {
                const auto& columns=std::string_view(key)=="inputs"?from:to;
                for (const auto& [column,_]:std::get<Object>(map->data))
                    if (!columns.contains(column)) return fail(std::string(key)+" 引用了未知列 "+column);
            }
            std::set<std::string> forced;
            if (const auto* required=Member(table,"required");required && !std::holds_alternative<Array>(required->data))
                return fail("required 需要列名数组");
            for (const auto& ref:Rows(table,"required")) {
                const auto* field=std::get_if<std::string>(&ref.data);
                if (!field || !from.contains(*field) || !forced.insert(*field).second)
                    return fail("必须参与计算的列名应在 before 中出现，不能重复");
            }
            core::u32 mask=0;
            Value ports(Object{});
            Array inputs,legend;
            const auto* overrides=Member(table,"inputs");
            for (const auto& column:from) {
                if (Empty(column) || !core::ValidUtf8(column,128)) return fail("输入列名无效");
                const auto ordinal=inputs.size();
                const auto id="v"+std::to_string(ordinal+1);
                const auto* input=overrides?Member(*overrides,column):nullptr;
                if (!input) {
                    std::size_t field{};
                    if (!ResolveIndex(Value(column),"fields",field)) return fail("请为 "+column+" 指定观测来源");
                }
                Value wire=input?*input:Value(Object{{"field",Value(column)}});
                Set(ports,id,wire);
                legend.emplace_back(Object{{"column",Value(column)},{"port",Value(id)},{"source",std::move(wire)}});
                inputs.emplace_back(id);
                if (forced.contains(column)) mask|=core::u32{1}<<ordinal;
            }
            const auto version=Member(table,"version")?*Member(table,"version"):DecI64(1);
            action=Str(table,"action");
            population_slot=0;
            for (const auto& column:to) {
                if (cancelled.load()) return false;
                std::size_t output{};
                if (!ResolveIndex(Value(column),"fields",output)) return fail("找不到结果属性 "+column);
                const auto model=name+".f"+std::to_string(output+1);
                const auto& field=Rows(plan.proposal,"fields")[output];
                const auto kind=Str(field,"kind");
                Array rows;
                for (const auto& sample:samples) {
                    const auto& before=*Member(sample,"before");
                    const auto& expected=*Member(*Member(sample,"after"),column);
                    kernel::PropertyValue property;
                    if (!sub_detail::JsonToProp(kind.empty()?"int":kind,expected,property))
                        return fail("结果属性 "+column+" 的取值与声明类型不符");
                    Array arguments;
                    for (const auto& source:from) arguments.push_back(*Member(before,source));
                    rows.emplace_back(Object{{"args",Value(std::move(arguments))},{"expected",expected}});
                }
                Value settings(Object{{"observations",Value(std::move(rows))},{"discover",Value(true)}});
                for (const auto* key:{"operations","constants","discover","content_ids","max_bindings","max_nodes","max_candidates"})
                    if (const auto* spec=Member(table,key)) Set(settings,key,*spec);
                if (!Member(settings,"operations")) {
                    Array grammar;
                    for (const auto* token:{"+","-","*","/","%","min","max","==","<",">","<=",">=","&&","||","!","neg","choose"})
                        grammar.emplace_back(token);
                    Set(settings,"operations",Value(std::move(grammar)));
                }
                if (const auto* selected=Member(table,"select_match"))
                    if (const auto* n=Member(*selected,column)) Set(settings,"select_match",*n);
                std::string description=Str(table,"description");
                if (description.empty()) description=name;
                Value spec(Object{{"id",Value(model)},{"version",version},{"description",Value(description+" · "+column)},
                    {"inputs",Value(inputs)},{"synthesize",std::move(settings)}});
                Value details;
                std::string issue;
                if (!ModelSynthesis(cancelled,synthesis_budget,mask).Solve(spec,details,issue,sources))
                    return fail("推导 "+column+" 时"+issue);
                const auto key=ModelKey(spec);
                if (!Register(spec,"","transition",true,true)) return false;
                const auto& digest=pinned.at(key);
                provided[key]=digest;
                Value goal(Object{{"field",DecI64(static_cast<i64>(output+1))},{"model",Value(model)},
                    {"version",version},{"content_id",Value(digest)},{"read_mode",Value("initial")}});
                for (const auto* item:{"entity","category","entities","role","action","parameter","arguments","population","guard","schedule"})
                    if (const auto* selected=Member(table,item)) Set(goal,item,*selected);
                if (const auto* replace=Member(table,"replace"))
                    if (const auto* id=Member(*replace,column)) Set(goal,"replace",*id);
                Value wiring(Object{});
                for (const auto& input:Rows(spec,"inputs")) {
                    const auto& id=std::get<std::string>(input.data);
                    Set(wiring,id,*Member(ports,id));
                }
                Set(goal,"inputs",std::move(wiring));
                Set(details,"id",Value(model));
                Set(details,"version",version);
                Set(details,"content_id",Value(digest));
                Set(details,"columns",Value(legend));
                Set(details,"table",Value(name));
                Set(details,"output",Value(column));
                Set(details,"target",goal);
                const auto summary=column+" ← "+Str(details,"expression");
                Record("transition",summary,std::move(details));
                if (goals.size()>=256) return fail("同一计划的输出总数不能超过 256");
                goals.push_back(std::move(goal));
            }
        }
        action.clear();
        return true;
    }

    bool AssembleTrigger(Value& section,const std::string& title,const Array& goals) {
        if (!Open(section,title)) return false;
        auto rules=Rows(section,"population");
        std::map<std::size_t,Array> batches;
        for (const auto& goal:goals) {
            const auto* range=Member(goal,"population");
            if (!range) {
                if (!BindGoal(goal)) return false;
                continue;
            }
            if (Member(goal,"role") || Member(goal,"entity") || Member(goal,"entities") || Member(goal,"category"))
                return Failure(error,"逐对象目标应在 population 内选择范围");
            std::size_t slot{};
            if (!EvolveAt(*range,rules,slot)) return false;
            auto dynamic=goal;
            Erase(dynamic,"population");
            Set(dynamic,"role",Value("actor"));
            batches[slot].push_back(std::move(dynamic));
        }
        if (!Finish(section)) return false;
        for (std::size_t i=0;i<rules.size();++i) {
            if (Str(rules[i],"op")=="match") {
                if (!PriceModel(rules[i],title,i+1)) return false;
                continue;
            }
            const bool initialization=Str(rules[i],"op")=="spawn" || Str(rules[i],"op")=="materialize";
            if (!initialization && Str(rules[i],"op")!="evolve") continue;
            if (initialization && !Member(rules[i],"computation") && !batches.contains(i)) continue;
            if (!Open(rules[i],title,i+1)) return false;
            if (const auto batch=batches.find(i);batch!=batches.end()) {
                Record(initialization?"initialize":"evolve",std::string(initialization?"新对象初值 #":"逐对象演化 #")+
                    std::to_string(i+1),[&]{
                    auto value=rules[i];
                    Erase(value,"computation");
                    return value;
                }());
                for (const auto& goal:batch->second) if (!BindGoal(goal)) return false;
            }
            if (!Finish(rules[i])) return false;
        }
        population_slot=0;
        if (!rules.empty()) Set(section,"population",Value(std::move(rules)));
        return true;
    }
};

using Positions=std::map<std::string,i64>;

Positions ActionNumbers(const Value& proposal) {
    Positions numbers;
    const auto ids=authoring_blueprint::ResolveRuleNumbers(proposal);
    for (const auto& [name,id]:ids.actions) numbers.emplace(name,static_cast<i64>(id));
    return numbers;
}

struct ActionReferences {
    struct Edit {
        Array path;
        std::string op;
    };
    std::map<i64,std::string> names;
    std::vector<Edit> changes;
    std::map<i64,i64> destinations;
    i64 previous_clock{};

    std::map<std::string,std::set<std::string>> aliases;

    explicit ActionReferences(const Value& proposal,bool inherit) {
        if (!inherit) return;
        previous_clock=static_cast<i64>(authoring_blueprint::ResolveRuleNumbers(proposal).advance);
        if (previous_clock) names.emplace(previous_clock,"时间推进");
        for (const auto& [name,id]:ActionNumbers(proposal)) names.emplace(id,name);
    }

    static Value* Lookup(Value& root,const Array& path) {
        auto* item=&root;
        for (const auto& step:path) {
            if (!item) return nullptr;
            if (const auto* name=std::get_if<std::string>(&step.data)) item=Slot(*item,*name);
            else {
                auto* items=std::get_if<Array>(&item->data);
                std::size_t index{};
                if (!items || !Index(step,items->size(),index)) return nullptr;
                item=&(*items)[index];
            }
        }
        return item;
    }

    void Changing(Value& proposal,const Value& edit) {
        if (names.empty() || Str(edit,"op")!="set") return;
        const auto& path=Rows(edit,"path");
        if (path.size()!=3 || path[2]!=Value("name") ||
            (path[0]!=Value("actions") && path[0]!=Value("laws"))) return;
        const auto* owner=Lookup(proposal,Array{path[0],path[1]});
        if (!owner || (path[0]==Value("laws") && Str(*owner,"trigger")!="action")) return;
        const auto old=Str(*owner,"name");
        const auto next=Str(edit,"value");
        if (!old.empty() && !next.empty() && old!=next) aliases[old].insert(next);
    }

    void Applied(Value& proposal,const Value& edit) {
        if (names.empty()) return;
        const auto& path=Rows(edit,"path");
        const auto* key=path.empty()?nullptr:std::get_if<std::string>(&path.front().data);
        if (!key || (*key!="gameplay" && *key!="views")) return;
        Edit change{path,Str(edit,"op")};
        if (change.op=="append") {
            const auto* list=Lookup(proposal,path);
            if (!list || !std::holds_alternative<Array>(list->data)) return;
            change.path.emplace_back(DecI64(static_cast<i64>(std::get<Array>(list->data).size())));
            change.op="insert";
        }
        changes.push_back(std::move(change));
    }

    // Walk edits backwards to distinguish inherited references from new input.
    bool Inherited(Array path) const {
        for (auto it=changes.rbegin();it!=changes.rend();++it) {
            const auto& location=it->path;
            if (path.size()<location.size() ||
                !std::equal(location.begin(),location.end()-1,path.begin())) continue;
            auto& part=path[location.size()-1];
            if (it->op=="set") {
                if (part==location.back()) return false;
                continue;
            }
            const auto* index=std::get_if<core::Decimal>(&part.data);
            const auto* changed=std::get_if<core::Decimal>(&location.back().data);
            i64 current{},position{};
            if (!index || !changed || !core::ParseJsonInteger(index->text,current) ||
                !core::ParseJsonInteger(changed->text,position) || current<position) continue;
            if (it->op=="insert" && current==position) return false;
            part=DecI64(it->op=="insert"?current-1:current+1);
        }
        return true;
    }

    bool Restore(Value& proposal,std::string& error) {
        if (names.empty() || Str(proposal,"kind")!="blueprint") return true;
        const auto ids=ActionNumbers(proposal);
        const auto next_clock=static_cast<i64>(authoring_blueprint::ResolveRuleNumbers(proposal).advance);
        for (const auto& [id,name]:names) {
            if (id==previous_clock) {
                if (id!=next_clock) destinations.emplace(id,next_clock);
                continue;
            }
            auto destination=name;
            std::set<std::string> visited;
            while (!ids.contains(destination) && visited.insert(destination).second) {
                const auto rename=aliases.find(destination);
                if (rename==aliases.end() || rename->second.size()!=1) break;
                const auto& next=*rename->second.begin();
                if (std::any_of(names.begin(),names.end(),[&](const auto& pair){return pair.second==next;})) break;
                destination=next;
            }
            const auto found=ids.find(destination);
            if (found==ids.end() || id!=found->second)
                destinations.emplace(id,found==ids.end()?0:found->second);
        }
        if (destinations.empty()) return true;
        Array path;
        const auto remap=[&](Value& ref) {
            const auto* number=std::get_if<core::Decimal>(&ref.data);
            const auto* text=std::get_if<std::string>(&ref.data);
            i64 id{};
            if ((!number && !text) || !core::ParseJsonInteger(number?number->text:*text,id)) return true;
            const auto it=destinations.find(id);
            if (it==destinations.end() || !Inherited(path)) return true;
            if (!it->second) return Failure(error,"行动「"+names.at(id)+"」仍被 "+Json(Value(path))+
                " 使用，请在同一份编辑中解除或改写引用");
            ref=text?Value(std::to_string(it->second)):DecI64(it->second);
            return true;
        };
        const auto visit=[&](const auto& self,Value& node,std::string_view group)->bool {
            if (auto* entries=std::get_if<Array>(&node.data)) {
                for (std::size_t i=0;i<entries->size();++i) {
                    path.push_back(DecI64(static_cast<i64>(i+1)));
                    auto& item=(*entries)[i];
                    if (group=="rules" || group=="allow_cancel" || group=="rule_ids" ||
                        (group=="actions" && path.front()==Value("views"))) {
                        if (!remap(item)) return false;
                    } else if (!self(self,item,group)) return false;
                    path.pop_back();
                }
            } else if (auto* fields=std::get_if<Object>(&node.data)) {
                const bool keyed=group=="parameters" || group=="costs";
                std::set<std::string> seen;
                for (auto& [name,value]:*fields) {
                    path.emplace_back(name);
                    if (keyed) {
                        Value key(name);
                        if (!remap(key)) return false;
                        name=std::get<std::string>(std::move(key.data));
                        if (!seen.insert(name).second)
                            return Failure(error,"同一行动有多个设置 "+Json(Value(path)));
                    } else if (name=="rule_id" || name=="reply_rule_id" || name=="restart_rule_id") {
                        if (!remap(value)) return false;
                    } else if (name=="roles" || name=="actions" || name=="controls" || name=="rule_ids" ||
                               name=="autonomy" || name=="after_actions" || name=="knowledge" ||
                               (name=="channels" && group=="knowledge") || name=="directives" ||
                               name=="goal" || name=="rules" || name=="allow_cancel" || name=="pending" ||
                               name=="bindings" || name=="parameters" || name=="costs" ||
                               name=="feedback" || name=="panels" || name=="interactions" ||
                               name=="scenes" || name=="endings") {
                        if (!self(self,value,name)) return false;
                    }
                    path.pop_back();
                }
            }
            return true;
        };
        for (const auto* name:{"gameplay","views"}) if (auto* section=Slot(proposal,name)) {
            path={Value(name)};
            if (!visit(visit,*section,name)) return false;
        }
        return true;
    }
};

bool NameReferences(Value& definition,std::string& error,bool inherited=false) {
    Positions objects,fields;
    auto rules=ActionNumbers(definition);
    if (const auto* clock=Member(definition,"clock")) {
        const auto id=static_cast<i64>(authoring_blueprint::ResolveRuleNumbers(definition).advance);
        for (const auto* label:{"name","title"}) {
            const auto name=Str(*clock,label);
            if (name.empty()) continue;
            if (const auto found=rules.find(name);found!=rules.end() && found->second!=id)
                return Failure(error,"推进规则和行动重名 "+name);
            rules.emplace(name,id);
        }
    }
    for (const auto& entity:Rows(definition,"entities"))
        objects.emplace(Str(entity,"name"),static_cast<i64>(objects.size()+1));
    for (const auto& batch:Rows(definition,"population")) for (const auto& actor:Rows(batch,"roster")) {
        i64 id{};
        if (!sub_detail::ReadI64Json(actor,"id",id) || !objects.emplace(Str(actor,"name"),id).second)
            return Failure(error,"开局成员和初始对象之间不能有重名，且需要指定固定身份");
    }
    for (const auto& field:Rows(definition,"fields"))
        fields.emplace(Str(field,"name"),static_cast<i64>(fields.size()+1));
    const auto resolve=[&](Value& reference,const Positions& values,bool relative=false) {
        const auto* name=std::get_if<std::string>(&reference.data);
        if (!name) return true;
        if (relative && (*name=="actor" || *name=="target")) return true;
        i64 number{};
        if (inherited && core::ParseJsonInteger(*name,number) && number>0) {
            reference=DecI64(number);
            return true;
        }
        const auto entry=values.find(*name);
        if (entry==values.end()) return Failure(error,"名称没有对应的声明 "+*name);
        reference=DecI64(entry->second);
        return true;
    };
    const auto ref=[&](Value& row,const char* key,const Positions& values,bool relative=false) {
        auto* slot=Slot(row,key);
        return !slot || resolve(*slot,values,relative);
    };
    const auto each=[&](Value& row,const char* key,const auto& visit) {
        auto* slot=Slot(row,key);
        if (!slot) return true;
        auto* entries=std::get_if<Array>(&slot->data);
        if (!entries) return Failure(error,std::string(key)+" 需要列表");
        for (auto& item:*entries) if (!visit(item)) return false;
        return true;
    };
    const auto link=[&](Value& row,bool dynamic) {
        if (!ref(row,"from",objects,dynamic) || !ref(row,"to",objects,dynamic)) return false;
        if (!each(row,"transfer",[&](Value& assignment){
            return ref(assignment,"entity",objects,dynamic) && ref(assignment,"field",fields);
        })) return false;
        if (auto* guard=Slot(row,"when")) {
            if (!ref(*guard,"entity",objects,dynamic) || !ref(*guard,"field",fields)) return false;
        }
        return true;
    };
    const auto graph=[&](Value& row,bool dynamic) {
        auto* program=Slot(row,"computation");
        if (!program) return true;
        if (!each(*program,"neighborhoods",[&](Value& area) {
            auto* filter=Slot(area,"where");
            return ref(area,"x_field",fields) && ref(area,"y_field",fields) && ref(area,"z_field",fields) &&
                (!filter || ref(*filter,"field",fields));
        })) return false;
        if (!each(*program,"layers",[&](Value& layer) {
            return each(layer,"regions",[&](Value& region) {
                auto* center=Slot(region,"center");
                if (center && (!ref(*center,"entity",objects) || !ref(*center,"x_field",fields) ||
                    !ref(*center,"y_field",fields))) return false;
                for (const auto key:{"value","extent"}) {
                    auto* value=Slot(region,key);
                    if (value && std::holds_alternative<Object>(value->data) &&
                        (!ref(*value,"entity",objects) || !ref(*value,"field",fields))) return false;
                }
                return true;
            });
        })) return false;
        return each(*program,"bindings",[&](Value& binding) {
            if (auto* config=Slot(binding,"adaptation")) {
                for (const auto* key:{"revision","observation","enabled","sample","consumed"})
                    if (!ref(*config,key,fields)) return false;
                if (!each(*config,"terms",[&](Value& term){return ref(term,"field",fields);})) return false;
            }
            return ref(binding,"field",fields) && ref(binding,"entity",objects,dynamic);
        });
    };
    const auto population=[&](Value& owner) {
        return each(owner,"population",[&](Value& change) {
            if (Str(change,"op")=="match") {
                for (const auto* name:{"from","to"}) {
                    auto* side=Slot(change,name);
                    if (!side || !ref(*side,"key",fields) || !ref(*side,"capacity_field",fields) ||
                        !each(*side,"objects",[&](Value& item){return resolve(item,objects,false);})) return false;
                    if (auto* where=Slot(*side,"where");where && !ref(*where,"field",fields)) return false;
                }
                auto* score=Slot(change,"computation");
                return !score || each(*score,"inputs",[&](Value& port) {
                    return ref(port,"from",fields) && ref(port,"to",fields);
                });
            }
            if (auto* resolution=Slot(change,"resolution")) {
                if (!ref(*resolution,"field",fields) || !ref(*resolution,"stamp",fields)) return false;
                if (auto* area=Slot(*resolution,"space")) {
                    auto* filter=Slot(*area,"where");
                    if (!ref(*area,"x_field",fields) || !ref(*area,"y_field",fields) ||
                        !ref(*area,"z_field",fields) || (filter && !ref(*filter,"field",fields))) return false;
                }
            }
            if (auto* pool=Slot(change,"pool")) {
                if (!ref(*pool,"remaining",fields) || !ref(*pool,"demand",fields) || !ref(*pool,"preserve",fields) ||
                    !each(*pool,"resources",[&](Value& entry) {
                        return ref(entry,"aggregate",fields) && ref(entry,"individual",fields);
                    })) return false;
            }
            if (auto* condition=Slot(change,"when");condition && !ref(*condition,"field",fields)) return false;
            return ref(change,"entity",objects) && graph(change,true) &&
                each(change,"assign",[&](Value& item){return ref(item,"field",fields) && ref(item,"from",fields);});
        });
    };
    if (!inherited && (!population(definition) || !each(definition,"links",[&](Value& row){return link(row,false);}) ||
        !each(definition,"step_links",[&](Value& row){return link(row,false);}) ||
        !each(definition,"laws",[&](Value& row){
            return ref(row,"entity",objects) && ref(row,"field",fields) && ref(row,"source",fields);
        }) || !each(definition,"actions",[&](Value& row){
            if (!each(row,"arguments",[&](Value& port) {
                auto* write=Slot(port,"write");
                if (!write) return true;
                const auto role=Str(*write,"to");
                return (role=="actor" || role=="target" || ref(*write,"to",objects)) && ref(*write,"field",fields);
            })) return false;
            auto* reserve=Slot(row,"reserve");
            return population(row) && (!reserve || ref(*reserve,"field",fields)) &&
                each(row,"links",[&](Value& item){return link(item,true);}) && graph(row,true);
        }) || !graph(definition,false))) return false;
    if (auto* application=Slot(definition,"application")) {
        if (!each(*application,"spaces",[&](Value& space) {
            auto* channels=Slot(space,"channels");
            if (!channels) return true;
            auto* slots=std::get_if<Object>(&channels->data);
            if (!slots) return Failure(error,"空间通道需要按标识绑定属性");
            for (auto& [_,field]:*slots) if (!resolve(field,fields)) return false;
            return true;
        })) return false;
    }
    if (!each(definition,"views",[&](Value& view) {
        if (!each(view,"feedback",[&](Value& cue) {
            return ref(cue,"field",fields) && ref(cue,"entity",objects) && ref(cue,"rule_id",rules);
        })) return false;
        return each(view,"panels",[&](Value& panel) {
            if (!each(panel,"interactions",[&](Value& button) {
                if (!ref(button,"rule_id",rules)) return false;
                if (auto* sources=Slot(button,"inputs")) {
                    auto* inputs=std::get_if<Object>(&sources->data);
                    if (!inputs) return Failure(error,"视图交互的输入需要按参数名指定");
                    for (auto& [_,source]:*inputs) if (!ref(source,"field",fields)) return false;
                }
                return true;
            })) return false;
            if (auto* channels=Slot(panel,"channels")) {
                auto* entries=std::get_if<Object>(&channels->data);
                if (!entries) return Failure(error,"坐标通道需要按名称指定属性");
                for (auto& [_,value]:*entries) if (!resolve(value,fields)) return false;
            }
            if (auto* graphics=Slot(panel,"graphics")) {
                const auto bind_graphic=[&](const auto& self,Value& value)->bool {
                    if (auto* list=std::get_if<Array>(&value.data)) {
                        for (auto& node:*list) if (!self(self,node)) return false;
                    } else if (auto* options=std::get_if<Object>(&value.data)) {
                        for (auto& [key,source]:*options) {
                            if (key=="field" || key=="reading") {
                                if (!resolve(source,fields)) return false;
                            } else if (!self(self,source)) return false;
                        }
                    }
                    return true;
                };
                if (!bind_graphic(bind_graphic,*graphics)) return false;
            }
            return ref(panel,"order_by",fields) && ref(panel,"group_by",fields) &&
                each(panel,"objects",[&](Value& id){return resolve(id,objects);}) &&
                each(panel,"fields",[&](Value& id){return resolve(id,fields);}) &&
                each(panel,"actions",[&](Value& id){return resolve(id,rules);});
        });
    })) return false;
    auto* game=Slot(definition,"gameplay");
    if (!game) return true;
    if (!ref(*game,"restart_rule_id",rules)) return false;
    if (auto* initiative=Slot(*game,"initiative");initiative && !ref(*initiative,"field",fields)) return false;
    if (!each(*game,"controls",[&](Value& control) {
        return ref(control,"actor_id",objects) &&
            each(control,"rule_ids",[&](Value& id){return resolve(id,rules);});
    })) return false;
    if (!each(*game,"roles",[&](Value& role) {
        if (auto* autonomy=Slot(role,"autonomy");autonomy && !each(*autonomy,"after_actions",[&](Value& event) {
            return ref(event,"rule_id",rules);
        })) return false;
        if (auto* vision=Slot(role,"vision");vision &&
            (!ref(*vision,"x_field",fields) || !ref(*vision,"y_field",fields) || !ref(*vision,"z_field",fields) ||
             !each(*vision,"objects",[&](Value& item){return resolve(item,objects);}) ||
             !each(*vision,"fields",[&](Value& item){return resolve(item,fields);}))) return false;
        if (auto* memory=Slot(role,"knowledge"); memory && !each(*memory,"channels",[&](Value& channel) {
            return ref(channel,"subject_id",objects) && ref(channel,"rule_id",rules) &&
                ref(channel,"reply_rule_id",rules) && ref(channel,"field_id",fields);
        })) return false;
        const auto position=[&](Value* point) {
            return !point || (ref(*point,"entity_id",objects) && ref(*point,"x_field",fields) && ref(*point,"y_field",fields));
        };
        const auto conditions=[&](Value& entry) {
            return each(entry,"conditions",[&](Value& c){return ref(c,"entity_id",objects) && ref(c,"field_id",fields);});
        };
        if (!each(role,"directives",[&](Value& entry) {
            auto* goal=Slot(entry,"goal");
            if (!goal || !conditions(entry) || !conditions(*goal) ||
                !each(*goal,"routes",[&](Value& item) {
                    return ref(item,"from",objects) && ref(item,"to",objects) &&
                        each(item,"exclude",[&](Value& id){return resolve(id,objects);});
                }) ||
                !each(entry,"knowledge",[&](Value& item){return ref(item,"entity_id",objects) && ref(item,"field_id",fields);}) ||
                !each(*goal,"readings",[&](Value& item){return position(Slot(item,"at")) && position(Slot(item,"to"));}) ||
                !each(*goal,"relations",[&](Value& item){return ref(item,"from",objects) && ref(item,"to",objects);}) ||
                !each(*goal,"metrics",[&](Value& metric){
                    auto* where=Slot(metric,"where");
                    return ref(metric,"from",objects) && ref(metric,"to",objects) &&
                        ref(metric,"entity_id",objects) && ref(metric,"field_id",fields) &&
                        (!where || ref(*where,"field_id",fields)) &&
                        each(metric,"entities",[&](Value& item){return resolve(item,objects);});
                }) ||
                !each(*goal,"bindings",[&](Value& item) {
                    return ref(item,"rule_id",rules) && ref(item,"subject_id",objects) && ref(item,"field_id",fields);
                }) ||
                !each(*goal,"allow_cancel",[&](Value& item){return resolve(item,rules);}) ||
                !each(*goal,"pending",[&](Value& item){return ref(item,"rule_id",rules);}) ||
                !each(*goal,"rules",[&](Value& item){return resolve(item,rules);})) return false;
            for (const auto* key:{"parameters","costs"}) if (auto* options=Slot(*goal,key)) {
                auto* pairs=std::get_if<Object>(&options->data);
                if (!pairs) return Failure(error,"职责需要按行动名称或编号分配成本和参数");
                std::set<std::string> seen;
                for (auto& [name,_]:*pairs) {
                    i64 numeric{};
                    const bool number=core::ParseJsonInteger(name,numeric) && numeric>0;
                    const auto it=rules.find(name);
                    if ((!inherited || !number) && it!=rules.end()) name=std::to_string(it->second);
                    else if (!number) return Failure(error,"职责中的行动不存在 "+name);
                    if (!seen.insert(name).second) return Failure(error,"职责重复指定同一行动 "+name);
                }
            }
            return true;
        })) return false;
        return ref(role,"actor_id",objects) &&
            each(role,"observed_fields",[&](Value& field){return resolve(field,fields);}) &&
            each(role,"rule_ids",[&](Value& id){return resolve(id,rules);});
    })) return false;
    for (const auto* key:{"actions","scenes","endings"}) {
        if (!each(*game,key,[&](Value& row) {
            return ref(row,"rule_id",rules) &&
                each(row,"targets",[&](Value& entity){return resolve(entity,objects);}) &&
                each(row,"conditions",[&](Value& condition) {
                    return ref(condition,"entity_id",objects) && ref(condition,"field_id",fields);
                });
        })) return false;
    }
    return true;
}

bool SetParameters(const Value& request,Value& proposal,std::string& error) {
    std::map<std::string,Value> parameters;
    for (const auto& goal:Rows(request,"goals")) if (const auto* spec=Member(goal,"parameter")) {
        const auto name=Str(goal,"action");
        const auto [existing,added]=parameters.emplace(name,*spec);
        if (!added && Json(existing->second)!=Json(*spec)) return Failure(error,"行动参数的范围不一致 "+name);
    }
    std::map<std::string,Value> named;
    for (const auto& goal:Rows(request,"goals")) if (const auto* spec=Member(goal,"arguments")) {
        const auto title=Str(goal,"action");
        const auto [it,added]=named.emplace(title,*spec);
        if (parameters.contains(title) || (!added && Json(it->second)!=Json(*spec)))
            return Failure(error,"行动输入存在冲突 "+title);
    }
    if (!named.empty()) {
        auto entries=Rows(proposal,"actions");
        for (const auto& [title,ports]:named) {
            const auto entry=std::find_if(entries.begin(),entries.end(),[&](const auto& item){return Str(item,"name")==title;});
            if (entry==entries.end()) return Failure(error,"具名输入没有对应行动 "+title);
            if (const auto* existing=Member(*entry,"arguments");existing && Json(*existing)!=Json(ports))
                return Failure(error,"已有行动输入不同，请通过显式编辑更新 "+title);
            Set(*entry,"arguments",ports);
        }
        Set(proposal,"actions",Value(std::move(entries)));
    }
    if (parameters.empty()) return true;
    const auto* current=Member(proposal,"gameplay");
    if (!current || !std::holds_alternative<Object>(current->data)) return Failure(error,"请先定义参与角色再设置玩家参数");
    Value game=*current;
    const auto numbers=ActionNumbers(proposal);
    auto actions=Rows(game,"actions");
    for (const auto& [name,spec]:parameters) {
        const auto found=numbers.find(name);
        if (found==numbers.end()) return Failure(error,"行动参数缺少对应行动 "+name);
        const auto id=found->second;
        const auto it=std::find_if(actions.begin(),actions.end(),[&](const Value& item) {
            i64 number{};
            return sub_detail::ReadI64Json(item,"rule_id",number) && number==id;
        });
        if (it==actions.end()) actions.emplace_back(Object{{"rule_id",DecI64(id)},{"parameter",spec}});
        else Set(*it,"parameter",spec);
    }
    Set(game,"actions",Value(std::move(actions)));
    Set(proposal,"gameplay",std::move(game));
    return true;
}

} // namespace

bool ResolveDefinition(Value& model,const ResolveModel& lookup,std::string& error) {
    std::size_t budget=256;
    std::set<std::string> chain;
    const auto visit=[&](auto&& self,Value& item,unsigned depth)->bool {
        if (depth>8 || budget==0) return Failure(error,"组合计算的依赖数量或深度超出上限");
        --budget;
        const auto identifier=Str(item,"content_id");
        if (Member(item,"content_id")) {
            if (identifier.empty() || !Only(item,{"content_id"})) return Failure(error,"模型引用需要唯一的 content_id");
            if (!chain.insert(identifier).second) return Failure(error,"模型目录引用形成环");
            const auto* pin=lookup(identifier);
            if (!pin) return Failure(error,"找不到当前身份可用的模型版本 "+identifier);
            item=*pin;
        }
        if (Str(item,"profile")=="composition") {
            auto* raw=Slot(item,"nodes");
            auto* nodes=raw ? std::get_if<Array>(&raw->data) : nullptr;
            if (!nodes || nodes->empty() || nodes->size()>64) return Failure(error,"组合计算需要 1 至 64 个节点");
            for (auto& node:*nodes) {
                auto* child=Slot(node,"model");
                if (!child) return Failure(error,"组合节点缺少模型 "+Str(node,"id"));
                if (!self(self,*child,depth+1)) return false;
            }
        }
        if (!identifier.empty()) chain.erase(identifier);
        return true;
    };
    return visit(visit,model,0);
}

bool DefineObjects(const Value& seed,ComputationPlan& result,std::string& error,const Value& classes) {
    if (!Only(seed,{"title","summary","objects","fields","relation_fields","links","laws","actions","step_links","population","gameplay","views","application","native_extensions","semantics","computation","clock"}) ||
        Empty(Str(seed,"title")) || Empty(Str(seed,"summary")) || !Member(seed,"objects") ||
        !std::holds_alternative<Array>(Member(seed,"objects")->data))
        return Failure(error,"新世界需要名称、简介和具名对象列表");
    auto objects=Rows(seed,"objects");
    if (objects.size()>512) return Failure(error,"单份手工对象表最多包含 512 个对象");
    auto schema=Rows(seed,"fields");
    if (Member(seed,"fields") && !std::holds_alternative<Array>(Member(seed,"fields")->data))
        return Failure(error,"属性声明需要列表");
    const auto* directory=std::get_if<Array>(&classes.data);
    Array bindings;
    std::map<std::string,std::size_t> types;
    for (std::size_t index=0;index<objects.size();++index) {
        auto& object=objects[index];
        const auto* ref=Member(object,"class_ref");
        if (!ref) {
            if (Member(object,"mapping")) return Failure(error,"只有已绑定类型的对象能指定属性映射");
            continue;
        }
        if (!directory) return Failure(error,"当前身份无权使用类型目录");
        const auto identity=Json(*ref);
        const auto found=std::find_if(directory->begin(),directory->end(),[&](const auto& entry) {
            return Member(entry,"reference") && Json(*Member(entry,"reference"))==identity;
        });
        if (identity.empty() || found==directory->end()) return Failure(error,"对象引用的类型版本不可用 "+Str(object,"name"));
        auto* properties=Slot(object,"properties");
        if (!properties || !std::holds_alternative<Object>(properties->data)) return Failure(error,"请提供对象的初始属性表");
        const auto* mapping=Member(object,"mapping");
        if (mapping && !std::holds_alternative<Object>(mapping->data)) return Failure(error,"属性映射需要以组件名和属性名作为键");
        const auto& definition=*Member(*Member(*found,"definition"),"content");
        const auto& fields=Rows(*Member(definition,"value"),"effective_fields");
        Array field_map;
        std::set<std::string> assigned,consumed;
        for (const auto& field:fields) {
            const auto port=Str(field,"component")+"."+Str(field,"id");
            auto key=Str(field,"id");
            if (mapping && Member(*mapping,port)) {
                key=Str(*mapping,port);
                consumed.insert(port);
            }
            if (Empty(key) || !core::ValidUtf8(key,48) || !assigned.insert(key).second)
                return Failure(error,"请用 mapping 为 "+port+" 设置独立的世界属性名");
            const auto type=Str(field,"type");
            const auto storage=std::string(type=="integer" ? "int" : type=="number" ? "real" :
                type=="string" ? "text" : "bool");
            const auto unit=Str(field,"unit");
            if (!Member(*properties,key)) Set(*properties,key,*Member(field,"default"));
            auto local=std::find_if(schema.begin(),schema.end(),[&](const auto& row){return Str(row,"name")==key;});
            if (local==schema.end()) {
                schema.emplace_back(Object{{"name",Value(key)},{"kind",Value(storage)},{"unit",Value(unit)}});
                field_map.push_back(DecI64(static_cast<i64>(schema.size())));
            } else {
                if ((Member(*local,"kind") && Str(*local,"kind")!=storage) ||
                    (Member(*local,"unit") && Str(*local,"unit")!=unit)) return Failure(error,"世界属性类型或单位冲突 "+key);
                Set(*local,"kind",Value(storage));
                Set(*local,"unit",Value(unit));
                field_map.push_back(DecI64(static_cast<i64>(local-schema.begin()+1)));
            }
        }
        if (mapping && consumed.size()!=std::get<Object>(mapping->data).size()) return Failure(error,"mapping 包含类型没有声明的属性");
        const auto [it,inserted]=types.emplace(identity,bindings.size());
        if (inserted) {
            Value contract=*found;
            Set(contract,"instances",Value(Array{}));
            bindings.push_back(std::move(contract));
            const auto name=Str(*found,"class_name");
            result.operations.emplace_back(Object{{"kind",Value("type")},{"summary",Value("采用类型 "+name+" @"+Str(*ref,"version"))},
                {"details",*ref}});
        }
        auto& entries=std::get<Array>(Slot(bindings[it->second],"instances")->data);
        entries.emplace_back(Object{{"entity",DecI64(static_cast<i64>(index+1))},{"fields",Value(std::move(field_map))}});
        if (!Member(object,"category")) Set(object,"category",*Member(*found,"class_name"));
        Erase(object,"class_ref");
        Erase(object,"mapping");
    }
    std::set<std::string> declared,identities;
    std::map<std::string,std::string> kinds;
    for (auto& field:schema) {
        const auto name=Str(field,"name");
        if (Empty(name) || !declared.insert(name).second) return Failure(error,"属性名为空或重复 "+name);
        kinds[name]=Str(field,"kind");
        if (!Member(field,"unit")) Set(field,"unit",Value(""));
    }
    for (const auto& entity:objects) {
        const auto name=Str(entity,"name");
        const auto* data=Member(entity,"properties");
        const auto* properties=data ? std::get_if<Object>(&data->data) : nullptr;
        if (!properties || Empty(name) || !identities.insert(name).second || !Only(entity,{"name","category","properties"}))
            return Failure(error,"每个对象需要独立名称和 properties 属性表，可选 category");
        for (const auto& [key,value]:*properties) {
            if (Empty(key) || !core::ValidUtf8(key,48)) return Failure(error,"对象含有无效属性名称 "+name);
            std::string type;
            if (const auto* n=std::get_if<core::Decimal>(&value.data)) {
                i64 integer{};
                type=core::ParseJsonInteger(n->text,integer) ? "int" : "real";
            } else if (std::holds_alternative<std::string>(value.data)) type="text";
            else if (std::holds_alternative<bool>(value.data)) type="bool";
            else return Failure(error,"请填写数值、文字或开关。没有的属性可以省略 "+name+" · "+key);
            auto& kind=kinds[key];
            if (kind.empty()) kind=type;
            if (kind==type || (kind=="real" && type=="int")) continue;
            if (kind=="int" && type=="real" && !declared.contains(key)) kind="real";
            else return Failure(error,"属性类型冲突 "+name+" · "+key+" 需要 "+kind+"，收到 "+type);
        }
    }
    if (kinds.size()>128) return Failure(error,"手工对象表最多 128 项属性");
    for (const auto& [key,kind]:kinds) if (!declared.contains(key))
        schema.emplace_back(Object{{"name",Value(key)},{"unit",Value("")},{"kind",Value(kind)}});
    for (auto& field:schema) {
        const auto& kind=kinds.at(Str(field,"name"));
        if (kind.empty()) return Failure(error,"未使用的属性需要明确存储类型 "+Str(field,"name"));
        if (kind=="int") Erase(field,"kind"); else Set(field,"kind",Value(kind));
    }
    Array entities;
    for (const auto& object:objects) {
        const auto& data=*Member(object,"properties");
        Array values;
        for (const auto& field:schema) {
            const auto* value=Member(data,Str(field,"name"));
            values.push_back(value ? *value : Value{});
        }
        Object entity{{"name",*Member(object,"name")},{"values",Value(std::move(values))}};
        if (const auto* category=Member(object,"category")) entity.emplace_back("category",*category);
        entities.emplace_back(std::move(entity));
    }
    auto& proposal=result.proposal;
    proposal=seed;
    Erase(proposal,"objects");
    Set(proposal,"kind",Value("blueprint"));
    Set(proposal,"entities",Value(std::move(entities)));
    Set(proposal,"fields",Value(std::move(schema)));
    if (!bindings.empty()) {
        if (!Member(proposal,"semantics")) Set(proposal,"semantics",Value(Object{
            {"models",Value(Array{})},{"constraints",Value(Array{})}}));
        auto* meaning=Slot(proposal,"semantics");
        if (!std::holds_alternative<Object>(meaning->data) || Member(*meaning,"types"))
            return Failure(error,"使用 class_ref 时由对象表生成类型实例，请移除重复的 types");
        Set(*meaning,"types",Value(std::move(bindings)));
    }
    for (const auto* key:{"laws","links"}) if (!Member(proposal,key)) Set(proposal,key,Value(Array{}));
    result.operations.emplace_back(Object{{"kind",Value("define")},{"summary",Value("创建 "+std::to_string(objects.size())+
        " 个对象，整理 "+std::to_string(kinds.size())+" 项属性")},{"details",*Member(proposal,"fields")}});
    return true;
}

bool SynthesizeModel(Value& spec,const std::atomic_bool& cancelled,Value& details,std::string& digest,std::string& error,
                     const Value::Array& library) {
    core::u64 budget=200000;
    std::vector<ModelSynthesis::SourceModel> references;
    for (const auto& entry:library)
        if (Str(entry,"level")!="L4_CORE_SEMANTICS") references.push_back({Member(entry,"model"),Str(entry,"content_id"),Str(entry,"project")});
    return DeriveModel(spec,cancelled,budget,details,error,references) && computation::CheckModel(spec,digest,error);
}

namespace {
bool BindClasses(const Value& request,ComputationPlan& result,const Value& library,std::string& error) {
    const auto& bindings=Rows(request,"type_bindings");
    if (bindings.empty()) return !Member(request,"type_bindings") || Failure(error,"请至少选择一个类型绑定");
    auto& world=result.proposal;
    if (Str(world,"kind")!="blueprint") return Failure(error,"类型绑定需要可编辑的通用世界");
    if (!Member(world,"semantics"))
        Set(world,"semantics",Value(Object{{"constraints",Value(Array{})},{"models",Value(Array{})}}));
    auto& meaning=*Slot(world,"semantics");
    if (!std::holds_alternative<Object>(meaning.data)) return Failure(error,"世界语义格式无效");
    auto types=Rows(meaning,"types");
    const auto* directory=std::get_if<Array>(&library.data);
    const auto& fields=Rows(world,"fields");
    for (const auto& item:bindings) {
        const auto* ref=Member(item,"class_ref");
        const auto* selection=Member(item,"entity");
        const auto* remap=Member(item,"mapping");
        const auto origin=Member(item,"origin")?Str(item,"origin"):"all";
        bool defaults=false;
        if (!ref || !Only(item,{"class_ref","entity","category","origin","mapping","initialize"}) ||
            bool(selection)==bool(Member(item,"category")) || (selection && Member(item,"origin")) ||
            (remap && !std::holds_alternative<Object>(remap->data)) ||
            (Member(item,"initialize") && !core::common_detail::ReadBool(item,"initialize",defaults)))
            return Failure(error,"请指定 class_ref、对象或类别，以及可选的属性 mapping");
        const auto identity=Json(*ref);
        const auto same=[&](const auto& row){
            const auto* version=Member(row,"reference");
            return version && !identity.empty() && Json(*version)==identity;
        };
        auto found=std::find_if(types.begin(),types.end(),same);
        if (found==types.end()) {
            if (!directory) return Failure(error,"请使用作品已采用的类型或当前身份可读取的版本");
            const auto match=std::find_if(directory->begin(),directory->end(),same);
            if (match==directory->end()) return Failure(error,"指定的类型版本不可用");
            auto contract=*match;
            Set(contract,"instances",Value(Array{}));
            types.push_back(std::move(contract));
            found=std::prev(types.end());
        }
        const auto* spec=Member(*found,"definition");
        const auto* content=spec?Member(*spec,"content"):nullptr;
        const auto* body=content?Member(*content,"value"):nullptr;
        if (!body || !Member(*body,"effective_fields")) return Failure(error,"类型定义没有可读取的有效属性");
        const auto& ports=Rows(*body,"effective_fields");
        Array mapping;
        std::set<std::size_t> used;
        std::set<std::string> assigned;
        for (const auto& port:ports) {
            const auto key=Str(port,"component")+"."+Str(port,"id");
            const auto* code=remap?Member(*remap,key):nullptr;
            if (code) assigned.insert(key);
            std::optional<std::size_t> match;
            std::size_t index{};
            if (code && Index(*code,fields.size(),index)) match=index;
            else {
                const auto* chosen=code?std::get_if<std::string>(&code->data):nullptr;
                if (code && (!chosen || Empty(*chosen))) return Failure(error,"字段 "+key+" 的目标引用无效");
                for (std::size_t i=0;i<fields.size();++i) {
                    const auto name=Str(fields[i],"name"),semantic=Str(fields[i],"semantic");
                    if (chosen?name!=*chosen && semantic!=*chosen:
                        (name!=key && semantic!=key && name!=Str(port,"id"))) continue;
                    if (match) return Failure(error,"有多项属性匹配 "+key+"，请在 mapping 中指定编号");
                    match=i;
                }
            }
            if (!match || !used.insert(*match).second) return Failure(error,"请为 "+key+" 选择独立的世界属性");
            const auto& field=fields[*match];
            const auto kind=Str(port,"type");
            const auto storage=kind=="integer"?"int":kind=="number"?"real":kind=="string"?"text":"bool";
            const auto actual=Member(field,"kind")?Str(field,"kind"):"int";
            if (storage!=actual || Str(field,"unit")!=Str(port,"unit")) return Failure(error,"类型或单位不一致 "+key);
            mapping.push_back(sub_detail::DecU64(*match+1));
        }
        if (remap && assigned.size()!=std::get<Object>(remap->data).size()) return Failure(error,"存在类型未定义的输入");
        Object entry{{"fields",Value(mapping)}};
        std::string caption;
        core::u64 subject{};
        if (selection) {
            const auto object=OpeningSubject::Find(world,*selection);
            if (!object.entry) return Failure(error,"请选择开局对象或具名成员");
            caption=object.Name();
            subject=object.id;
            entry.emplace_back("entity",sub_detail::DecU64(subject));
        } else {
            caption=Str(item,"category");
            if (Empty(caption) || (origin!="initial" && origin!="generated" && origin!="all"))
                return Failure(error,"需要非空类别和有效的成员来源");
            entry.emplace_back("category",Value(caption));
            entry.emplace_back("origin",Value(origin));
        }
        if (defaults && origin!="generated") {
            auto* table=Slot(world,"entities");
            auto* members=table?std::get_if<Array>(&table->data):nullptr;
            if (!members) return Failure(error,"当前开局没有对象表");
            for (std::size_t i=0;i<members->size();++i) {
                auto& object=members->at(i);
                const auto kind=Member(object,"category")?Str(object,"category"):"entity";
                if (subject?subject!=i+1:kind!=caption) continue;
                auto* slots=Slot(object,"values");
                auto* values=slots?std::get_if<Array>(&slots->data):nullptr;
                if (!values) return Failure(error,"开局对象缺少属性表");
                for (std::size_t n=0;n<mapping.size();++n) {
                    std::size_t at{};
                    const auto* initial=Member(ports[n],"default");
                    if (!initial || !Index(mapping[n],fields.size(),at)) return Failure(error,"类型属性缺少默认值");
                    if (values->size()<=at) values->resize(at+1);
                    if (std::holds_alternative<std::monostate>(values->at(at).data)) values->at(at)=*initial;
                }
            }
        }
        Value assignment(std::move(entry));
        auto instances=Rows(*found,"instances");
        if (std::find(instances.begin(),instances.end(),assignment)==instances.end()) instances.push_back(assignment);
        Set(*found,"instances",Value(std::move(instances)));
        result.operations.emplace_back(Object{{"kind",Value("type")},{"summary",Value(caption+" · "+
            Str(*found,"class_name")+" @"+Str(*ref,"version"))},{"details",Value(Object{{"reference",*ref},
            {"assignment",std::move(assignment)},{"initialize",Value(defaults)}})}});
    }
    Set(meaning,"types",Value(std::move(types)));
    return true;
}
} // namespace

bool PlanDefinition(const Value& request,Value::Array library,const std::atomic_bool& cancelled,
                    ComputationPlan& result,std::string& error,const Array& graphs,const Value& classes) {
    if (!std::holds_alternative<Object>(result.proposal.data)) return Failure(error,"需要世界定义");
    GraphPlanner planner{result,cancelled,error};
    const bool seed=Member(request,"seed")!=nullptr;
    ActionReferences actions_before(result.proposal,!seed && Str(result.proposal,"kind")=="blueprint");
    for (const auto& edit:Rows(request,"edits")) {
        if (cancelled.load()) return false;
        actions_before.Changing(result.proposal,edit);
        if (!EditAt(result.proposal,edit,error)) { error+=" · "+Json(Value(Rows(edit,"path"))); return false; }
        actions_before.Applied(result.proposal,edit);
        planner.Record("edit",Str(edit,"op")+" "+Json(Value(Rows(edit,"path"))),edit);
    }
    package::native::Dependencies modules;
    if (!package::native::Local()->Resolve(result.proposal,modules,error)) return false;
    const package::native::Scope native_scope(modules);
    std::erase_if(library,[&](const auto& item){return !computation::AcceptsDependencies(item,modules);});
    if (Member(request,"seed")) {
        // Bind fixed object references before assembling the per-trigger graphs.
        // Rules referenced by roles may be introduced by a calculation goal.
        auto* game=Slot(result.proposal,"gameplay");
        std::optional<Value> gameplay;
        if (game) {
            gameplay=*game;
            Erase(result.proposal,"gameplay");
        }
        std::optional<Value> views;
        if (const auto* rows=Member(result.proposal,"views")) {
            views=*rows;
            Erase(result.proposal,"views");
        }
        if (!NameReferences(result.proposal,error)) return false;
        if (views) Set(result.proposal,"views",std::move(*views));
        if (gameplay) Set(result.proposal,"gameplay",std::move(*gameplay));
    }
    if (cancelled.load() || !BindClasses(request,result,classes,error) ||
        !GraphLibrary::Assemble(Rows(request,"graphs"),graphs,result,error)) return false;
    if (!Rows(request,"constraints").empty() || !Rows(request,"semantic_specs").empty()) {
        if (Str(result.proposal,"kind")!="blueprint") return Failure(error,"语义目标需要通用世界定义");
        GraphPlanner semantics{result,cancelled,error};
        if (!semantics.Constraints(request,library)) return false;
    }
    for (auto& [name,section]:std::get<Object>(result.proposal.data)) {
        if (name!="semantics") continue;
        auto* body=std::get_if<Object>(&section.data);
        if (!body) return Failure(error,"语义约束需要对象");
        for (auto& [key,value]:*body) if (key=="models") {
            auto* models=std::get_if<Array>(&value.data);
            if (!models) return Failure(error,"语义模型需要列表");
            for (auto& spec:*models) {
                if (!ResolveDefinition(spec,[&](std::string_view id)->const Value* {
                    const auto found=std::find_if(library.begin(),library.end(),[&](const Value& entry){return Str(entry,"content_id")==id;});
                    return found==library.end() ? nullptr : Member(*found,"model");
                },error)) return false;
                if (!Implement(spec,error)) return false;
            }
        }
        const auto definition=computation::DefineSemantics(section,error);
        if (!definition) return false;
        const auto& pins=std::get<Array>(definition->lock.data);
        const auto& models=Rows(section,"models");
        for (std::size_t i=0;i<models.size();++i)
            result.revisions.emplace_back(Object{{"model",Value(Str(models[i],"id"))},{"version",*Member(models[i],"version")},
                {"content_id",pins[i]},{"source",Value("semantics")}});
        for (const auto& row:Rows(section,"constraints")) planner.Record("semantics",Str(row,"id")+" · "+Str(row,"message"),row);
    }
    std::erase_if(library,[](const Value& entry){return Str(entry,"level")=="L4_CORE_SEMANTICS";});
    auto intended=Rows(request,"goals");
    const bool models=!intended.empty() || !Rows(request,"transitions").empty() || !Rows(request,"model_specs").empty() || !Rows(request,"pairings").empty();
    if (models && Str(result.proposal,"kind")!="blueprint") return Failure(error,"计算目标需要可编辑的通用世界定义");
    if (models || Member(result.proposal,"computation") || Member(result.proposal,"actions") || Member(result.proposal,"population")) {
        if (!planner.Load(request,std::move(library)) || !planner.Learn(request,intended) || !planner.Allocate(request)) return false;
        std::map<std::string,Array> goals;
        for (const auto& goal:intended) {
            const auto title=Str(goal,"action");
            if (Member(goal,"action") && Empty(title)) return Failure(error,"请为行动目标指定名称");
            goals[title].push_back(goal);
        }
        const auto bind=[&](Value& section,const std::string& title) {
            const auto it=goals.find(title);
            if (it==goals.end()) return planner.AssembleTrigger(section,title,{});
            if (!planner.AssembleTrigger(section,title,it->second)) return false;
            goals.erase(it);
            return true;
        };
        if (!bind(result.proposal,"")) return false;
        auto actions=Rows(result.proposal,"actions");
        for (auto& action:actions) {
            if (Empty(Str(action,"name"))) return Failure(error,"行动名称不能为空");
            if (!bind(action,Str(action,"name"))) return false;
        }
        while (!goals.empty()) {
            const auto name=goals.begin()->first;
            Value action(Object{{"name",Value(name)}});
            if (!bind(action,name)) return false;
            actions.push_back(std::move(action));
        }
        if (!actions.empty()) Set(result.proposal,"actions",Value(std::move(actions)));
        for (const auto& id:planner.supplied)
            if (!planner.consumed.contains(id)) return Failure(error,"新模型未接入任何目标 "+Label(ModelKey(planner.catalog.at(id).model)));
    }
    if (!actions_before.Restore(result.proposal,error)) return false;
    if (Str(result.proposal,"kind")=="blueprint" && !NameReferences(result.proposal,error,!seed)) return false;
    if (!Rows(request,"transitions").empty()) {
        auto expanded=request;
        Set(expanded,"goals",Value(std::move(intended)));
        if (!SetParameters(expanded,result.proposal,error)) return false;
    } else if (!SetParameters(request,result.proposal,error)) return false;
    if (result.operations.empty()) planner.Record("compose",Str(result.proposal,"title"),Value(Object{}));
    return !cancelled.load();
}

bool CreateCommission(const Value& request,const Value& proposal,const Array& library,const Value& boundary,
                      std::string_view base_id,const std::atomic_bool& cancelled,Array& program,Array& decisions,
                      std::string& error) {
    using namespace core;
    const auto fixed=[](auto&& self,const Value& item,unsigned depth)->bool {
        if (depth>60 || Member(item,"$step")) return false;
        if (const auto* fields=std::get_if<Object>(&item.data)) {
            for (const auto& field:*fields) if (!self(self,field.second,depth+1)) return false;
        } else if (const auto* array=std::get_if<Array>(&item.data))
            for (const auto& value:*array) if (!self(self,value,depth+1)) return false;
        return true;
    };
    if (!fixed(fixed,request,0)) return Failure(error,"委托需要直接的输入值，步骤引用由创作任务生成");
    const auto ref=[](const std::string& id,const char* name) {
        return Value(Object{{"$step",Value(id)},{"path",Value(Array{Value(name)})}});
    };
    struct Entry {std::string content;bool semantics;const Value* model;};
    std::multimap<Key,Entry> pool;
    const auto collect=[&](const Value& spec,bool semantic,std::string pin) {
        const auto key=ModelKey(spec);
        if (!key.first.empty() && key.second)
            pool.emplace(key,Entry{std::move(pin),semantic,&spec});
    };
    for (const auto& item:library) if (const auto* model=Member(item,"model"))
        collect(*model,Str(item,"level")=="L4_CORE_SEMANTICS",Str(item,"content_id"));
    const auto index=[&](auto&& self,const Value& model,bool semantic,unsigned depth)->void {
        if (depth>8) return;
        collect(model,semantic,{});
        for (const auto& node:Rows(model,"nodes")) if (const auto* nested=Member(node,"model"))
            self(self,*nested,semantic,depth+1);
    };
    const auto graph=[&](const Value* section,bool semantic) {
        if (section) for (const auto& spec:Rows(*section,"models")) index(index,spec,semantic,0);
    };
    const auto trigger=[&](const Value& section) {
        graph(Member(section,"computation"),false);
        for (const auto& change:Rows(section,"population")) graph(Member(change,"computation"),false);
    };
    trigger(proposal);
    for (const auto& action:Rows(proposal,"actions")) trigger(action);
    graph(Member(proposal,"semantics"),true);
    Array deliveries;
    std::map<Key,std::pair<Value,Value>> dispatches;
    Value plan=request;
    for (const auto* k:{"request_id","plan_id","budget_ref"}) Erase(plan,k);
    Set(plan,"op",Value("offer"));
    Set(plan,"base_id",Value(std::string(base_id)));
    const auto compile_request=[&](const Key& key,const Value& ticket,const Value& source,
            const Value& ports,bool semantic,Value& goal)->bool {
        if (!Only(source,{"definition","description","source_code","toolchain","entry","inputs","dependencies","cases"}))
            return Failure(error,"扩展实现需要结构化定义或工具链与源码，以及该版本的契约输入");
        const auto index_number=std::to_string(dispatches.size()+1);
        const auto declare="declare_"+index_number,write="source_"+index_number,build="build_"+index_number;
        const auto exercise="contract_"+index_number,registration="register_"+index_number,resolve="binding_"+index_number;
        const auto* definition=Member(source,"definition");
        const auto* local_inputs=Member(source,"inputs");
        const auto& inputs=local_inputs?*local_inputs:ports;
        auto description=Str(source,"description");
        auto source_code=Str(source,"source_code");
        auto toolchain=Str(source,"toolchain"),entry=Str(source,"entry");
        Value cases=Member(source,"cases")?*Member(source,"cases"):Value{};
        if (definition) {
            if (Member(source,"source_code") || !std::holds_alternative<Object>(definition->data))
                return Failure(error,"请单独提供结构化定义或扩展源码");
            auto spec=*definition;
            if ((Member(spec,"inputs") && *Member(spec,"inputs")!=inputs) ||
                (Member(spec,"id") && Str(spec,"id")!=key.first) ||
                (Member(spec,"version") && ModelKey(spec).second!=key.second))
                return Failure(error,"模型定义与委托标识、版本或端口不一致");
            Set(spec,"id",Value(key.first));
            Set(spec,"version",key.second.ToValue());
            Set(spec,"inputs",inputs);
            if (description.empty()) description=Str(spec,"description");
            if (description.empty()) description=key.first;
            Set(spec,"description",Value(description));
            if (Member(spec,"synthesize")) {
                Value derivation;
                std::string digest;
                if (!SynthesizeModel(spec,cancelled,derivation,digest,error,library)) return false;
                decisions.emplace_back(Object{{"action",Value("synthesize")},{"model",Value(Label(key))},
                    {"content_id",Value(digest)},{"derivation",std::move(derivation)}});
            }
            if (!ResolveDefinition(spec,[&](std::string_view pin)->const Value* {
                    const auto it=std::find_if(library.begin(),library.end(),[&](const Value& item){
                        return Str(item,"content_id")==pin && (semantic || Str(item,"level")!="L4_CORE_SEMANTICS");
                    });
                    return it==library.end()?nullptr:Member(*it,"model");
                },error) || !Implement(spec,error)) return false;
            if (!Member(source,"cases") && Member(spec,"tests")) cases=*Member(spec,"tests");
            const auto profile=Str(spec,"profile");
            if (profile=="wasm_c_subset") {
                if ((!toolchain.empty() && toolchain!="wasm_c_subset") ||
                    (!entry.empty() && entry!=Str(spec,"entry"))) return Failure(error,"Wasm 入口与工具链不一致");
                toolchain=profile;
                source_code=Str(spec,"source");
                entry=Str(spec,"entry");
            } else {
                if ((profile!="typed" && profile!="conversion" && profile!="response" && profile!="distribution" && profile!="composition") ||
                    (!toolchain.empty() && toolchain!="worldloom_scalar") || (!entry.empty() && entry!="value"))
                    return Failure(error,"请选择表达式、单位换算、响应、分布、组合模型或明确的 Wasm 定义");
                for (const auto* name:{"inputs","id","version","description","tests"}) Erase(spec,name);
                source_code=Json(spec);
                toolchain="worldloom_scalar";
                entry="value";
            }
        }
        const auto* declared_cases=std::get_if<Array>(&cases.data);
        const auto* parameters=std::get_if<Array>(&inputs.data);
        if (!declared_cases || declared_cases->empty() || declared_cases->size()>256 || !parameters || parameters->size()>16)
            return Failure(error,"登记扩展需要用户给定的契约用例和明确的输入参数");
        std::set<std::string> distinct;
        for (const auto& parameter:*parameters) {
            const auto* name=std::get_if<std::string>(&parameter.data);
            if (!name || Empty(*name) || !distinct.insert(*name).second) return Failure(error,"模型参数名无效或重复");
        }
        for (const auto& item:*declared_cases)
            if (!Only(item,{"args","expected"}) || !Member(item,"expected") || !Member(item,"args") ||
                !std::holds_alternative<Array>(Member(item,"args")->data) || Rows(item,"args").size()!=std::get<Array>(ports.data).size())
                return Failure(error,"每组契约需要按公开端口顺序填写 args，并给出 expected");
        std::string platform;
        if (toolchain=="worldloom_scalar") {platform="portable";if (entry.empty()) entry="value";}
        else if (toolchain=="wasm_c_subset") platform="wasm32";
        else if (toolchain=="native_cxx" && !semantic) {platform="native_shared";if (entry.empty()) entry="worldloom_ext_query_i64";}
        else if (toolchain=="worker_cxx" && !semantic) platform="worker_process";
        if (platform.empty() || Empty(entry) || Empty(source_code))
            return Failure(error,"扩展缺少工具链、入口或源码。核心约束需要可移植的实现");
        if (program.size()+deliveries.size()+7>32) return Failure(error,"开发步骤超过单项任务的执行容量");
        const auto step=[&](const std::string& id,std::string title,const char* tool,Object arguments,Object select={},
                            bool approval=false) {
            Object item{{"id",Value(id)},{"title",Value(std::move(title)+" "+Label(key))},
                {"tool",Value(tool)},{"arguments",Value(std::move(arguments))}};
            if (!select.empty()) item.emplace_back("select",Value(std::move(select)));
            if (approval) item.emplace_back("approval",Value("author"));
            program.emplace_back(std::move(item));
        };
        const auto route=[](const char* property){return Value(Array{Value(property)});};
        Object metadata{{"extension_level",Value(semantic?"L4_CORE_SEMANTICS":"L3_MODEL")},
            {"capability_id",Value(key.first)},{"model_version",Value(key.second.Label())},{"inputs",inputs},
            {"toolchain",Value(toolchain)},{"entry",Value(entry)},{"target_platform",Value(platform)},
            {"abi_version",Value("1")},{"description",Value(description)}};
        if (const auto* version=Member(boundary,"resource");version && Str(*version,"kind")=="world_draft")
            metadata.emplace_back("target_draft",boundary);
        step(declare,"声明版本","worldloom_create_extension",std::move(metadata),{{"task",route("task_ref")}});
        const auto task=ref(declare,"task");
        Object code{{"extension_task",task},{"source_code",Value(std::move(source_code))}};
        if (const auto* pins=Member(source,"dependencies")) code.emplace_back("dependencies",*pins);
        step(write,"写入实现","worldloom_update_extension",std::move(code),
             {{"source",route("implementation_id")},{"ports",route("ports")}});
        Set(program.back(),"accept",Value(Object{{"conditions",Value(Array{Value(Object{
            {"path",route("ports")},{"op",Value("eq")},{"value",ports}})})}}));
        step(build,"构建制品","worldloom_build_extension",{{"extension_task",task},
            {"expected_source",ref(write,"source")}},{{"artifact",route("built_artifact_ref")}});
        const auto artifact=ref(build,"artifact");
        step(exercise,"执行指定契约","worldloom_test_extension",{{"extension_task",task},
            {"expected_artifact",artifact},{"tests",std::move(cases)}},{{"stage",route("stage")}});
        Set(program.back(),"accept",Value(Object{{"conditions",Value(Array{Value(Object{
            {"path",route("stage")},{"op",Value("eq")},{"value",Value("tested")}})})}}));
        step(registration,"登记能力","worldloom_register_model",{{"extension_task",task},{"artifact",artifact},
            {"capability_id",Value(key.first)}},{},true);
        step(resolve,"锁定作品引用","worldloom_authoring_compose",{{"op",Value("resolve_artifact")},{"artifact",artifact}},
            {{"content_id",route("content_id")},{"platform",route("platform")},{"artifact",route("artifact")}});
        const auto pin=ref(resolve,"content_id");
        Set(goal,"content_id",pin);
        dispatches.emplace(key,std::pair{ticket,pin});
        decisions.emplace_back(Object{{"action",Value("implement")},{"model",Value(Label(key))},
            {"level",Value(semantic?"L4_CORE_SEMANTICS":"L3_MODEL")},{"toolchain",Value(toolchain)},
            {"step",Value(declare)},{"delivery",Value(resolve)}});
        return true;
    };
    std::map<Key,bool> levels;
    const auto dispatch=[&](Value& goal,const Value& ticket,bool semantic)->bool {
        const auto key=ModelKey(goal,"model");
        const auto* ports=Member(ticket,"ports");
        std::vector<std::string> required;
        CommonVersionRef contract;
        const auto* implementation=Member(ticket,"implementation");
        const bool valid=implementation?Only(ticket,{"ports","implementation"}):
            (Only(ticket,{"model","input","ports","provider","path"}) && Member(ticket,"input") &&
                common_detail::ReadStruct(ticket,"model",contract) && contract.resource.kind=="provider_contract");
        if (!valid ||
            !ports || !op_detail::ReadStringArray(ticket,"ports",required) || required.size()>16 ||
            std::set<std::string>(required.begin(),required.end()).size()!=required.size() ||
            std::any_of(required.begin(),required.end(),[](const auto& name){return Empty(name);}) ||
            Empty(key.first) || !key.second || Member(goal,"select") || Member(goal,"content_id") || Member(goal,"develop"))
            return Failure(error,"委托需要目标标识、版本、端口和开发实现，或已登记的提供者契约及其任务输入");
        Array path{Value("result"),Value("value")};
        if (const auto* route=Member(ticket,"path")) {
            const auto* parts=std::get_if<Array>(&route->data);
            if (!parts || parts->size()>21) return Failure(error,"模型结果路径需要至多 21 个键名或序号");
            path.insert(path.end(),parts->begin(),parts->end());
        }
        const auto [start,end]=pool.equal_range(key);
        std::map<std::string,const Value*> matches;
        for (auto it=start;it!=end;++it) {
            const auto& entry=it->second;
            if (entry.semantics && !semantic) continue;
            auto id=entry.content;
            if (id.empty() && !computation::CheckModel(*entry.model,id,error)) return false;
            matches.try_emplace(std::move(id),entry.model);
        }
        if (!matches.empty()) {
            if (matches.size()!=1) return Failure(error,Label(key)+" 存在多个实现。请移除这项委托并按内容标识选择");
            const auto& [pin,model]=*matches.begin();
            if (!Member(*model,"inputs") || *Member(*model,"inputs")!=*ports)
                return Failure(error,Label(key)+" 已有模型的端口不同，请另选版本");
            Set(goal,"content_id",Value(pin));
            decisions.emplace_back(Object{{"action",Value("reuse")},{"model",Value(Label(key))},{"content_id",Value(pin)}});
            return true;
        }
        if (const auto previous=dispatches.find(key);previous!=dispatches.end()) {
            if (previous->second.first!=ticket) return Failure(error,Label(key)+" 有相互冲突的委托");
            if (levels.at(key) && !semantic) return Failure(error,"核心语义扩展不能接入普通计算");
            Set(goal,implementation?"content_id":"develop",previous->second.second);
            return true;
        }
        levels.emplace(key,semantic);
        if (implementation) return compile_request(key,ticket,*implementation,*ports,semantic,goal);
        if (program.size()+deliveries.size()+3>32) return Failure(error,"开发委托超过单项任务可用的 32 个步骤");
        const auto order=std::to_string(dispatches.size()+1);
        const auto send="request_"+order,receive="result_"+order;
        Object payload{{"model",contract.ToValue()},{"capability_id",Value(contract.resource.id)},
            {"world",boundary},{"input",*Member(ticket,"input")}};
        if (const auto* provider=Member(ticket,"provider")) {
            CommonPrincipalRef identity;
            if (!CommonPrincipalRef::FromValue(*provider,identity) || identity.authority!=contract.resource.authority)
                return Failure(error,"领取者需要使用当前服务中的身份");
            payload.emplace_back("provider",identity.ToValue());
        }
        program.emplace_back(Object{{"id",Value(send)},{"title",Value("申请开发 "+Label(key))},
            {"tool",Value("worldloom_request_model_task")},{"arguments",Value(std::move(payload))},
            {"select",Value(Object{{"task",Value(Array{Value("task_ref")})}})}});
        Array acceptance;
        const auto equals=[&](const char* name,Value expected) {
            auto location=path;
            location.emplace_back(name);
            acceptance.emplace_back(Object{{"path",Value(std::move(location))},{"op",Value("eq")},{"value",std::move(expected)}});
        };
        equals("id",Value(key.first));
        equals("version",key.second.ToValue());
        equals("inputs",*ports);
        deliveries.emplace_back(Object{{"id",Value(receive)},{"title",Value("接收已采纳的 "+Label(key))},
            {"tool",Value("worldloom_get_model_task")},{"arguments",Value(Object{{"model_task",ref(send,"task")}})},
            {"select",Value(Object{{"model",Value(std::move(path))}})},
            {"accept",Value(Object{{"mode",Value("all")},{"conditions",Value(std::move(acceptance))}})}});
        const auto definition=ref(receive,"model");
        Set(goal,"develop",definition);
        dispatches.emplace(key,std::pair{ticket,definition});
        decisions.emplace_back(Object{{"action",Value("request")},{"model",Value(Label(key))},
            {"contract",contract.ToValue()},{"step",Value(send)},{"delivery",Value(receive)}});
        return true;
    };
    const auto visit=[&](auto&& self,Value& goal,bool semantic)->bool {
        if (cancelled.load()) return false;
        if (const auto* raw=Member(goal,"commission")) {
            Value ticket=*raw;
            Erase(goal,"commission");
            if (!dispatch(goal,ticket,semantic)) return false;
        }
        if (auto* siblings=Slot(goal,"also")) {
            auto* entries=std::get_if<Array>(&siblings->data);
            if (!entries || entries->size()>63) return Failure(error,"联动输出需要模型列表");
            for (auto& entry:*entries) if (!self(self,entry,semantic)) return false;
        }
        if (auto* inputs=Slot(goal,"inputs")) {
            auto* fields=std::get_if<Object>(&inputs->data);
            if (!fields) return Failure(error,"输入需要按名称组织");
            for (auto& [_,source]:*fields)
                if (auto* child=Slot(source,"derive");child && !self(self,*child,semantic)) return false;
        }
        return true;
    };
    for (const auto& [name,semantic]:std::array<std::pair<const char*,bool>,2>{{{"goals",false},{"constraints",true}}})
        if (auto* raw=Slot(plan,name)) {
            auto* goals=std::get_if<Array>(&raw->data);
            if (!goals) return Failure(error,"委托需要模型目标或语义约束列表");
            for (auto& goal:*goals) if (!visit(visit,goal,semantic)) return false;
        }
    if (decisions.empty()) return Failure(error,"请在目标、约束或派生输入中指定 commission");
    for (auto& delivery:deliveries) program.push_back(std::move(delivery));
    program.emplace_back(Object{{"id",Value("offer")},{"title",Value("组合作品，独立运行后提交给作者")},
        {"tool",Value("worldloom_authoring_agent")},{"arguments",std::move(plan)},
        {"select",Value(Object{{"offer",Value(Array{Value("offer")})},{"plan_id",Value(Array{Value("plan_id")})}})}});
    return true;
}

Value PlanningContract() {
    return Value(Object{
        {"seed",Value("按对象组织新作品。title、summary、objects 必填。每个对象含唯一 name、可选 category 和 properties 属性表。可用 fields 按名称声明单位、类型、范围或可见性。省略的属性不属于该对象。links、laws、actions、step_links 和 gameplay 可按名称引用对象、属性和行动。")},
        {"types",Value("每个对象可引用类型目录中的 class_ref。用 mapping 把组件名.属性名对应到自定义属性名。properties 未填写的类型属性取所选版本的默认值。有效范围、允许值和组件来源会随作品保存。")},
        {"edits",Value("按顺序执行 set、insert、append、remove。path 为键名与从 1 开始的列表位置组成的数组，可用 expected 限定旧值。末级列表不存在时 append 创建列表。plan 返回 change_set，按原顺序选取 op 和 path。非 remove 项从 proposal 的 source_path 或 path 取 value，携带原始来源与 base_id 作为 edits 重新规划。数组位置从 1 开始。")},
        {"graphs",Value("graphs 从作品库引入整组计算。content_id 选择保存的图，prefix 为绑定、图层、邻域与求解组添加前缀。目标行动用 action，逐对象位置用 population。fields、objects、attributes、relations、categories、arguments、clocks 通过原引用到目标引用的映射接线。属性自动匹配同类型、同单位的语义或名称。mode 默认 append，replace 显式替换目标位置的整份计算。")},
        {"rehearsals",Value("每项填写唯一的 title 和 trial_inputs，可指定 role_id、view、query。角色按 seat_id 和 as_agent 入席，提交 rule_id、目标 goal 或职责 directive。任务可将命名序列交给 worldloom_authoring_compose 的 rehearse 操作，传递 proposal 及 sequence。")},
        {"transitions",Value("状态表给出 id、可选 version、作用范围和 2 至 32 个 rows。每行 before、after 都是属性名到标量的映射，相同列名可以同时出现。默认从当前对象读取 before，inputs 可按列名指定和 goals 相同的端口来源。输出直接写入 after 对应的属性。范围选择 entity、entities、category、population 或行动 role。可指定 action、arguments、parameter、guard、schedule。每个输出选择能解释现有变化的输入子集，required 列出必用列。discover 默认为 true，可用 content_ids、operations、constants、max_nodes、max_candidates 限定搜索。输出模型标识为 id.f属性号。select_match 和 replace 按结果属性名分别指定候选序号与被替换的绑定。")},
        {"goals",Value("目标可用 action 指定行动，未指定时按每步计算。用 entity、entities、category 或行动中的 role 指定对象，用 field 指定属性。名称、编号或精确语义均可引用。指定 model 和 version、content_id，或按输出属性 semantic 精确选择。存在多个版本时，正整数版本或标准语义版本可用 select=latest。命名版本请指定完整标签。replace 指定已有绑定。")},
        {"briefs",Value("作者用 brief 发送 title、intent、assignee、可选作品来源和 selection 开局对象编号。briefs 按世界或草稿列出对话与可协作身份。read_brief 读取对话。comment 回复，revise_brief 由作者刷新作品来源、要求和选区。传入 brief_id 和 expected_brief_revision 可按当前需求规划及提交提议。作者 resolve 退回时可以附 note。")},
        {"implementation",Value("在 commission 中指定 ports 与 implementation 可编排扩展开发任务。definition 可用推导、公式、决策表、组合、分布、响应或 Wasm 模型，也可用 toolchain、entry 和 source_code 提供源码。inputs 与 dependencies 声明底层端口和确切的上游引用。cases 按公开端口给出契约输入和对应结果。登记由作者审阅后执行，随后按制品引用回到原作品。")},
        {"commission",Value("op=commission 用 request_id 和已保存草稿或运行世界建立可执行任务。给目标、语义约束或 derive 指定 model、version 和 commission。后者含提供者契约引用 model、传给提供者的 input、按顺序排列的 ports、可选的领取者 provider 和返回值内的模型路径 path。现有版本优先。所缺模型由提供者经 MCP 交付，结果必须含 id、version、inputs 和实现。用 control_task 开始任务，接收候选后继续，产物进入作者提议。")},
        {"combine",Value("候选值使用输出属性的类型和当前值作为未执行时的初值，不写入世界。带 id 的目标指定 candidate=true，再通过 result 接入下游。已有绑定可用 combine.with 指定标识，把新旧计算都转为候选。combine 选择模型、输入、版本和可选 develop，inputs 中分别使用 $previous 和 $incoming，还可用 $initial 读取原值。合成结果保留原绑定标识。")},
        {"develop",Value("计算目标、语义约束和每个 derive 输入都可指定 model、version 和 develop。先找精确版本并匹配 inputs 顺序。仅当该版本不存在时才使用 develop 中的说明、端口和计算定义构建。如果同一版本已有多种内容，需去掉 develop 并指定 content_id。开发定义支持 formula、decision_table、synthesize、组合模型、表达式或可移植源代码。")},
        {"population",Value("goals 的 population 可替代固定对象选择。指定已有 evolve 在 population 中从 1 开始的位置，或提供 {category}、{entity}、{role}，可加 when、every、offset、generated_only。运行时逐个匹配并执行，同一范围的多个计算共用依赖图。self 与 actor 均指当前匹配对象。")},
        {"time_domains",Value("clock 可指定 interval_ms 和 domains。时间域声明 id、title、unit，起点 at 对应 origin，倍率为 numerator/denominator。parent 选上游时间域。period 给出周期，或按 phases 的 id、title、length 划分时段。epochs 按 at 递增切换倍率与起点。输入 clock:域标识:读数 可取 tick、cycle、position、period、phase、ordinal、elapsed、length、ratio、phase_ratio、entered、changed。计算 schedule 可用 domain、phase 和 event=sample、tick、phase 或 cycle。")},
        {"knowledge",Value("角色 observed_fields 指定可记录的属性。knowledge.observe 可选 changes 或 sight，confidence 表示亲历置信度，half_life、valid_for、retain_for 按世界时间计。channels 中的 id、title、from_role、rule_id、subject_id、field_id 和 audience 定义行动完成后传递的读数，audience 选 target 或 named，trust 调整可信度，relay 允许转述。职责 knowledge 数组按 entity_id、field_id、state 选择触发状态，可选 min_confidence、op 和 value。")},
        {"adaptation",Value("为数值模型目标声明 normalized_lms 运行校准。observation 与 revision 指定观测和修订属性，terms 用 feature、field、min、max 声明附加的偏置 bias、基准预测 model 或输入 port:名称。rate、epsilon、max_delta、max_updates 指定学习率、稳定项、每次调整上限和修订上限。output 可选 before 或 after。可选 enabled 开关，sample 与 consumed 整数属性去重，cutoff 限制残差。")},
        {"resolution",Value("自动 evolve 可设置 resolution，按 field 数值、space 最近邻距离或 network 从 category 按 direction 和可选 label 传播的最少跳数选择频率。bands 按 through 递增，每档设置 every 和可选 offset。区间外由 resolution.every、offset 指定，周期按上层刻度间隔计。spread 用对象编号错峰，stamp 将实际更新时刻写入整数属性，未结行动涉及的对象保持基础频率。")},
        {"graphics",Value("自绘场景在视图中用 type=marks 和 graphics 定义。plan 可以按 graphics 数组接入目录里的 content_id，board 选目标视图，board_title 指定新建视图名称。fields 将源编号映射到目标属性编号，缺省按语义或名称、类型及单位匹配。categories、relations 按原名映射分类和关系。不携带原面板的对象筛选或角色权限。")},
        {"reaction",Value("autonomy.after_actions 声明触发自主反应的行动，各项给出 rule_id、phase（completed、started、cancelled）和 participant（visible、self、target）。on_clock 另行启用定时决策。每次外部行动与到期结算后，符合条件的角色各响应一次。")},
        {"initiative",Value("gameplay.initiative 编排同一时刻应行动的自主角色。planning 选择 sequential 逐个观察或 common 共同观察边界。order 选择 declared 按声明顺序、rotate 逐轮轮换、field 按公开数值属性 field 排序，descending 默认 true。共同观察后仍按最新状态逐项结算，已不满足条件的意图会记录为 preempted。")},
        {"measure",Value("plan 可指定 measure。inputs 和 output 选择属性号、名称、语义、{field,entity?}、time 或 step。entity 选一个对象，category 选一组。start、end 为包含边界的步号，stride 选择取样步距，lag 指输出比输入晚多少步。缺值、对象退出、重复和同输入异输出分别计数。distinct 合并重复，numeric 只取数值，weight 可提供正数权重。measurements.observations 可直接接入推导。")},
        {"relation_fields",Value("关系属性按 name、kind 和可选 unit 声明，kind 可用 int、real、bool、text。links 或关系变化的 properties 按名称设置值。renew 继承原属性，null 删除该项。transfer 按 name、entity、field 指定开步来源，op 选择 set 或 add。模型输入使用 direction、relation、attribute、stage 和 aggregate，stage 选择 active 或 scheduled，统计支持 count、sum、mean、min、max、any、all、latest。原始端口写作 in.edge.统计:属性名:关系名 或 out.scheduled.统计:属性名:关系名。")},
        {"near",Value("模型输入可用 field、near、aggregate。near 为邻域标识或包含 id、metric、distance、x_field、y_field 的定义。可选 limit、where、include_self 和 generated_only。球面使用经纬毫度和 radius，圆盘使用 radius，环面用 width 和 height，平面可加 z_field。统计支持 sum、count、mean、min、max、any、all、nearest、distance。")},
        {"readings",Value("职责 goal.readings 每项含 layer、at、op、value，可用 tolerance 声明绝对容差。at 为 u、v，或 entity_id、x_field、y_field 组成的位置。提供同格式的 to 时比较距离。throughout 为真时起点和每步均须达到指定条件。")},
        {"directives",Value("gameplay.roles 的 directives 是按顺序选择的角色职责。每项含 id、title、可选的触发 conditions 和 goal。目标使用 conditions、relations、routes、population、pending、outcome 或时间范围。routes 按 from、to 寻找可见关系路径，可指定 label 或 costs、方向、深度、绕行列表、成本上限与全程约束。rules 限定允许的行动，costs 和 parameters 是按行动名或编号组织的表。")},
        {"constraints",Value("语义目标声明 id、phase、scope、message，模型和输入选择同计算目标。phase 选 state 或 transition。scope 选 world、all、actor、target，或 {entity}、{category}、{with:属性名}。{total:属性} 汇总实际持有属性的对象，{population:属性} 统计其数量，{present:属性} 判断当前对象是否拥有属性。转移还可读 {changed:属性} 和 {before:来源}。新模型写入 semantic_specs。replace 指定需要替换的约束标识。")},
        {"derive",Value("当目标指定 resolve=dependencies，缺少精确属性来源的端口会按同名计算模型向上连接。也可给端口设置 {derive:{model,version,inputs}} 直接指定上游，继续按名称或嵌套派生各个输入。所有中间结果都在组合内计算，相同的调用共用一个节点。resolve=properties 只自动匹配属性。")},
        {"initialization",Value("population 指向 spawn 或 materialize 的序号时，计算图在新对象建立时执行一次。actor 是本次新建对象，可以读取继承属性、assign 初值和分配的个体资源。没有初值的属性可由直接赋值型模型计算。已休眠的个体重新展开时不再初始化。")},
        {"also",Value("同一计算目标可用 also 数组为其他属性指定 field、model、version、content_id 或 develop。各输出读取相同的步初输入，端口和顺序需一致，调度与守卫共用，替换已有绑定需分别给出 replace。")},
        {"inputs",Value("participants 按模型版本、role 和 id 指定协作计算。select 通过 when 指定类型化条件，compare 对照本次实际结果，require 模型通过 inputs 读取 $result 后决定能否继续。inputs 按端口名映射。可使用来源字符串、{field,entity?}、{literal}、{result}、{state}、{sample,x,y} 或 {field,direction,relation,aggregate?}。count 按实际具有指定属性的邻居计数。无属性关系指标可省略 field，aggregate 支持 degree、pending、age、wait、remaining、active、booked、expiring。缺省按端口名精确匹配本对象属性。read_mode 选 initial 读取起始状态，current 把已有写入绑定连接为上游，读取本身仍使用起始值。行动可读 {role,field}、argument、actor_id、target_id。具名参数可在 goals[].arguments 随行动计算一起提出，或使用 actions[].arguments 声明 id、kind、label，可选 min、max、options、default、samples、write。计算通过 argument:名称 取值。写入属性可给 write 设置 to、field 和 op，to 为 actor、target 或对象编号。在已有角色的世界里用 parameter 指定 label、min、max。批量绑定的标识附加 .对象号，依赖可用 same_entity 选择作用范围。")},
        {"pairings",Value("按 label 分配关系，from、to 分别按 category 或 objects 选取对象。容量用 capacity 或 capacity_field，双方 key 按相等值分组，where 限制条件。policy=extend 保留已有关系，rebalance 在所选对象内按最大连接数、最小总成本、最大保留量依次优化。minimum、limit 限定数量，delay、duration 限定有效期。默认每步执行，可用 action、schedule 选择触发方式，replace 指定对象变化序号。cost 选择确切模型及版本或 develop，inputs 按端口名指定 {from:属性}、{to:属性}、{literal:值}、{context:time|linked|from_id|to_id|from_category|to_category}。负成本或 false 排除连接。")},
        {"type_bindings",Value("每项使用 class_ref 指定类型版本，用 entity 指定对象或用 category 及 origin=initial、generated 或 all 选择类别成员。mapping 按 组件.属性 指定世界属性名、语义或编号。initialize 为真时只为开局对象缺失的值填入类型默认值，动态生成的成员按继承、显式赋值和默认值确定初值。")},
        {"monitor",Value("已登记的作者目标用 objective 指定版本，或用 active_id 跟随生效版本。直接规划 when=always。watch 建立等待任务，when=unmet 或 met，samples 为连续取样次数，spacing 指定观测间隔，max_gap 限制间断。观察达到条件才提交提议。outcome 用 require、prefer、ignore 指定各路线终点必须满足、优先满足或不使用该目标。")},
        {"tune",Value("variables 按 entity、field 指定初值，按 law、parameter 指定 amount、period、threshold、otherwise，或按 action、parameter 指定 duration、elapsed、reserve。也可以用 path 选择定义中的标量，序号从 1 开始。使用 values 列表或 min、max、step 设置允许值。targets 指定 entity、field、op、value，可选 weight、tolerance 和行动序号 at。群体用 aggregate=sum、mean、min、max、count 和可选 category、generated 替代 entity。省略 field 时 count 统计所有在场成员。query 使用 entities、neighbors、relations 的匹配数量，或 aggregate 的指定 metric。probe 用 layer、at 和可选 to 量测场值或距离。throughout 为真时从开局到指定位置逐次评价。timeline 含 step、act 或 cancel 操作，缺省按 steps 推进。指定 routes 时从同一开局沿每条路线分别执行共同 timeline 与各自的 timeline，未指定共同部分时从开局分开。各路线用 id 标识，可以有 title、weight 和独立 targets。balance 可选按权重平均 average 或以最差路线为准 worst。max_trials 为 1 至 256。默认 match 要求全部满足，nearest 选择加权距离最小的已运行候选。")},
        {"synthesize",Value("可在 model_specs 或 semantic_specs 中用 synthesize 代替公式。observations 给出 2 至 32 行 args 与 expected，args 按 inputs 顺序填写。operations 列出允许使用的算术、比较、逻辑、数学函数或 choose、neg，constants 列出可选标量。每个输入均参与公式。discover 开启目录搜索，content_ids 可以限定可用的版本，max_bindings 控制模型端口映射总数。选中的能力编入组合图，alternatives 给出各个结果的依赖与连线，select_match 从 1 开始选择。按节点数搜索并保留首个匹配的公式，max_nodes 默认为 9，max_candidates 默认为 60000。op=synthesize 携带 model_spec 可单独推导并查看同规模候选。")},
        {"calibration",Value("数值建模在 synthesize 指定 family。linear、quadratic 用加权最小二乘法，可加 ridge 正则和 huber 残差阈值。linear_spline 与 monotone_cubic 插值接受一个输入，对同一横坐标取加权平均。observations 提供 2 至 4096 行 args、expected 与可选正数 weight。outside 选 hold、extend 或 reject。result 选 real、nearest、floor、ceil 或 flag，flag 需要 threshold。返回可复用的 response 模型和舍入前的残差。")},
        {"contract",Value("resolve 设为 dependencies 时，语义相同的跨单位输入与写入可按登记的有向换算契约自动连接，优先直接连接或唯一最短路径。输入可用 derive 显式指定换算模型，输出的 via 数组按顺序列出 model 和 version 或 content_id。模型可用 contract 声明 inputs 的具名端口和一个 output。每项指定 kind 为 int、real、number、bool 或 text，可附 semantic、unit、min、max、multiple、absolute_error。输入的 gain 表示该输入误差传入结果的放大上界。profile 选 conversion 时必须有同语义的数值输入和输出，conversion 提供整数 numerator 和正整数 denominator，可附目标单位的整数 offset。输出为 int 时须精确换算。")},
        {"model_specs",Value("提供完整计算模型，或声明 id、version、description、inputs 与 formula 运算树。叶子是 {port}、{value}，节点是 {op,args}，choose 表示条件分支。也可用 decision_table 提供 cases 和 otherwise。每行含 mode、when 和 then，when 是由 port、op、value 组成的比较列表。")},
        {"distribution",Value("概率模型 profile 为 distribution。distribution 指定 seed 和 stream 文本，keys 按顺序选作抽取键的端口，缺省使用所有端口。可接入 self_id、revision、time 或任意属性。kind=integer 的 min 和 max 都包含在范围内，uniform 不含上界，bernoulli 用 probability，choice 用 outcomes，每项提供 value 和非负整数 weight。分布参数可填写标量或 {input:端口名}。同种子、流名及抽取键产生相同的随机位。")},
        {"composition",Value("profile 为 composition 的模型声明 inputs、nodes、output。每个节点以 id 指名，model 使用完整模型或 {content_id}，arguments 将端口连接到 {input}、{node}、{literal} 之一。")},
        {"source",Value("seed、proposal、world_key、带 expected_revision 的 draft_id 四选一。只有 world_key 的 plan 可用 stage 放入对应世界的独立试运行。")}
    });
}

} // namespace worldloom::apps::authoring
