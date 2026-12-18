#pragma once
#include <worldloom/core/operation_progress.hpp>

#include "authoring_schema.hpp"
#include "../worldloom-runtime/computation.hpp"
#include <worldloom/core/sha256.hpp>
#include "../worldloom-runtime/typed_expression.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <deque>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace worldloom::apps::authoring {

// Size-ordered search over the runtime's typed operators. Keep a representative
// per observation vector and input mask. An undefined intermediate on one row
// can still occur on the unused side of a lazy conditional.
class ModelSynthesis {
public:
    struct SourceModel {
        const core::Value* definition{};
        std::string content;
        std::string source;
    };
private:
    using Value=core::Value;
    using Array=Value::Array;
    using Object=Value::Object;
    using Scalar=computation::typed::Scalar;
    using Expression=computation::typed::Expression;
    using Datum=std::optional<Scalar>;
    using Column=std::vector<Datum>;
    using Size=std::size_t;
    struct Term {
        std::string code;
        core::u32 ports{};
        Column values;
        std::vector<Size> variables{};
    };
    struct Operator {
        std::string name;
        Size arity{};
        bool function{};
        bool commutes{};
    };

    const std::atomic_bool& cancelled_;
    core::u64& remaining_;
    std::vector<std::deque<Term>> bank_;
    std::vector<Operator> grammar_;
    std::vector<Scalar> expected_;
    std::set<std::string> known_;
    std::vector<std::string> solutions_;
    core::u32 all_ports_{};
    std::optional<core::u32> required_;
    std::vector<core::u32> masks_;
    core::u64 candidates_{},limit_{60000};
    Size bytes_{},size_{};
    bool memory_limit_{};
    static constexpr Size storage_budget=32*1024*1024;

    static bool Reject(std::string& error,std::string problem) {
        error=std::move(problem);
        return false;
    }
    static const Array* Items(const Value& obj,std::string_view name) {
        const auto* raw=core::Member(obj,name);
        return raw ? std::get_if<Array>(&raw->data) : nullptr;
    }

    bool Grammar(const Value& config,std::string& error) {
        static const std::set<std::string> binary{"+","-","*","/","%","==","!=","<","<=",">",">=","&&","||"};
        const auto* supplied=Items(config,"operations");
        if (!supplied || supplied->empty() || supplied->size()>40)
            return Reject(error,"请指定 1 至 40 个允许使用的运算");
        std::set<std::string> seen;
        for (const auto& value:*supplied) {
            const auto* op=std::get_if<std::string>(&value.data);
            if (!op || !seen.insert(*op).second) return Reject(error,"运算标识需要唯一的字符串");
            const Size fn=Expression::Arity(*op);
            const Size n=fn ? fn : *op=="!" || *op=="neg" ? 1u : binary.contains(*op) ? 2u : *op=="choose" ? 3u : 0u;
            if (!n) return Reject(error,"运算不可用 "+*op);
            grammar_.push_back(Operator{*op,n,fn!=0,*op=="*" || *op=="==" || *op=="!=" ||
                *op=="min" || *op=="max" || *op=="hypot"});
        }
        return true;
    }

    static void Append(std::string& key,const Datum& datum) {
        if (!datum) {key.push_back('_');return;}
        const auto& value=datum->StorageValue();
        if (const auto* text=std::get_if<std::string>(&value)) {
            key.push_back('s');
            key+=std::to_string(text->size());
            key.push_back('/');
            key+=*text;
        } else if (const auto* flag=std::get_if<bool>(&value)) key.push_back(*flag ? 't' : 'f');
        else if (const auto* integer=std::get_if<core::i64>(&value)) {
            key.push_back('i');
            key+=std::to_string(*integer);
        } else {
            char buf[48];
            const auto result=std::to_chars(buf,buf+sizeof(buf),std::get<core::f64>(value));
            key.push_back('r');
            key.append(buf,result.ptr);
        }
        key.push_back('|');
    }

    bool Stop() const {
        return !remaining_ || candidates_>=limit_ || memory_limit_ || cancelled_.load() || solutions_.size()>=8;
    }

    void Keep(Term term) {
        if (term.code.size()>1024) return;
        bool fit=required_?(term.ports && (term.ports & *required_)==*required_):term.ports==all_ports_;
        std::string key=std::to_string(term.ports)+"/";
        bool useful=false;
        for (Size i=0;i<term.values.size();++i) {
            const auto& value=term.values[i];
            useful=useful || value.has_value();
            if (fit && (!value || !computation::typed::Matches(*value,expected_[i]))) fit=false;
            Append(key,value);
        }
        if (!useful) return;
        if (fit && solutions_.size()<8 && std::find(solutions_.begin(),solutions_.end(),term.code)==solutions_.end()) {
            masks_.push_back(term.ports);
            signatures_.push_back(term.variables);
            solutions_.push_back(term.code);
        }
        if (!known_.insert(key).second) return;
        bytes_+=key.size()*2+term.code.size()+sizeof(Term)+term.values.size()*sizeof(Datum)+term.variables.size()*sizeof(Size)+96;
        if (bytes_>storage_budget) {memory_limit_=true;return;}
        bank_[size_].push_back(std::move(term));
    }

    bool Read(const Value& spec,const Value& config,std::string& error) {
        const auto* options=std::get_if<Object>(&config.data);
        if (!options) return Reject(error,"synthesize 需要推导设置");
        for (const auto& [key,_]:*options)
            if (key!="observations" && key!="operations" && key!="constants" && key!="max_nodes" &&
                key!="max_candidates" && key!="discover" && key!="max_bindings" && key!="content_ids" && key!="select_match")
                return Reject(error,"未知的推导设置 "+key);
        core::u64 nodes=9;
        if ((core::Member(config,"max_nodes") && (!sub_detail::ReadU64Json(config,"max_nodes",nodes) || !nodes || nodes>19)) ||
            (core::Member(config,"max_candidates") && (!sub_detail::ReadU64Json(config,"max_candidates",limit_) ||
             limit_<32 || limit_>200000)))
            return Reject(error,"推导的表达式节点上限为 1 至 19，候选上限为 32 至 200000");
        if (!Grammar(config,error)) return false;
        const auto* names=Items(spec,"inputs");
        const auto* rows=Items(config,"observations");
        if (!names || names->empty() || names->size()>16 || !rows || rows->size()<2 || rows->size()>32)
            return Reject(error,"请提供 1 至 16 个输入端口和 2 至 32 行观测数据");
        bank_.resize(static_cast<Size>(nodes)+1);
        std::vector<Term> ports;
        std::set<std::string> labels;
        for (const auto& input:*names) {
            const auto* name=std::get_if<std::string>(&input.data);
            if (!name || name->empty() || name->size()>64 || ((*name)[0]>='0' && (*name)[0]<='9') ||
                name->find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789")!=name->npos ||
                *name=="true" || *name=="false" || *name=="null" || !labels.insert(*name).second)
                return Reject(error,"输入端口需要互不重复的英文标识，首字符不能是数字");
            const auto bit=core::u32{1}<<ports.size();
            ports.push_back(Term{*name,bit,{},{ports.size()}});
            all_ports_|=bit;
        }
        std::set<std::string> patterns;
        for (const auto& row:*rows) {
            const auto* args=Items(row,"args");
            const auto* output=core::Member(row,"expected");
            if (!args || args->size()!=ports.size() || !output || std::get<Object>(row.data).size()!=2)
                return Reject(error,"每行需按端口顺序填写 args 和 expected");
            std::string key;
            for (Size i=0;i<ports.size();++i) {
                Scalar value;
                if (!computation::typed::FromJson((*args)[i],value)) return Reject(error,"观测输入需要有效标量");
                ports[i].values.emplace_back(std::move(value));
                Append(key,ports[i].values.back());
            }
            if (!patterns.insert(key).second) return Reject(error,"同一组输入只能提供一个期望结果");
            if (!computation::typed::FromJson(*output,expected_.emplace_back())) return Reject(error,"观测输出需要有效标量");
        }
        size_=1;
        for (auto& port:ports) Keep(std::move(port));
        if (core::Member(config,"constants")) {
            const auto* constants=Items(config,"constants");
            if (!constants || constants->size()>24) return Reject(error,"常量需要至多 24 项的标量列表");
            for (const auto& value:*constants) {
                Scalar number;
                if (!computation::typed::FromJson(value,number)) return Reject(error,"仅支持整数、小数、文本和布尔常量");
                Keep(Term{computation::typed::Display(number),0,Column(rows->size(),Datum{number})});
            }
        }
        return true;
    }

    struct Feature {
        const SourceModel* origin{};
        std::string symbol;
        std::vector<Size> wires;
    };
    std::vector<Feature> features_;
    std::vector<std::vector<Size>> signatures_;
    Size inspected_{},evaluated_{},budget_hit_{};

    bool Discover(const Value& spec,const Value& config,const std::vector<SourceModel>& library,std::string& error) {
        bool enabled=false;
        if (core::Member(config,"discover") && !core::common_detail::ReadBool(config,"discover",enabled))
            return Reject(error,"discover 选择是否允许模型复用");
        const auto* choices=Items(config,"content_ids");
        if (core::Member(config,"content_ids") && (!choices || choices->empty() || choices->size()>64))
            return Reject(error,"请按列表指定 1 至 64 个模型内容标识");
        if (!enabled) {
            if (choices || core::Member(config,"max_bindings")) return Reject(error,"指定复用范围时需要启用 discover");
            return true;
        }
        std::set<std::string> chosen,available;
        if (choices) for (const auto& item:*choices) {
            const auto* id=std::get_if<std::string>(&item.data);
            if (!id || id->empty() || !chosen.insert(*id).second) return Reject(error,"复用的模型内容标识需要唯一");
        }
        core::u64 budget=256;
        if (core::Member(config,"max_bindings") && (!sub_detail::ReadU64Json(config,"max_bindings",budget) ||
            !budget || budget>4096)) return Reject(error,"模型连线数量上限为 1 至 4096");
        const auto& names=*Items(spec,"inputs");
        const auto& rows=*Items(config,"observations");
        std::set<std::string> reserved;
        for (const auto& name:names) reserved.insert(std::get<std::string>(name.data));
        struct CandidateModel {
            const SourceModel* model;
            const Array* ports;
            std::vector<std::vector<Size>> targets;
            Size named{};
        };
        std::vector<CandidateModel> candidates;
        for (const auto& source:library) {
            if (!source.definition || (!chosen.empty() && !chosen.contains(source.content)) ||
                !available.insert(source.content).second) continue;
            const auto& model=*source.definition;
            if (chosen.empty() && authoring_schema::Str(model,"profile")=="distribution") continue;
            const auto* ports=Items(model,"inputs");
            if (!ports || ports->empty() || ports->size()>names.size() ||
                (authoring_schema::Str(model,"id")==authoring_schema::Str(spec,"id") &&
                 core::Member(spec,"version") && core::Member(model,"version") &&
                 *core::Member(spec,"version")==*core::Member(model,"version"))) {
                if (!chosen.empty()) return Reject(error,"所选版本无法连接到当前输入 "+source.content);
                continue;
            }
            CandidateModel trial{&source,ports,{},0};
            for (const auto& port:*ports) {
                auto& options=trial.targets.emplace_back();
                const auto target=std::find(names.begin(),names.end(),port);
                if (target!=names.end()) ++trial.named;
                for (Size i=0;i<names.size();++i) options.push_back(i);
                if (target!=names.end()) std::swap(options.front(),options[static_cast<Size>(target-names.begin())]);
            }
            candidates.push_back(std::move(trial));
        }
        for (const auto& id:chosen) if (!available.contains(id)) return Reject(error,"复用能力已不在当前目录 "+id);
        std::sort(candidates.begin(),candidates.end(),[&](const auto& a,const auto& b) {
            if (a.named!=b.named) return a.named>b.named;
            if (a.ports->size()!=b.ports->size()) return a.ports->size()>b.ports->size();
            return a.model->content<b.model->content;
        });
        Size serial=0;
        for (const auto& item:candidates) {
            if (cancelled_.load()) return Reject(error,"推导已取消");
            if (Stop() || evaluated_>=budget) {++budget_hit_;break;}
            ++inspected_;
            computation::ScalarCall call;
            std::string content,issue;
            if (!computation::CompileScalar(*item.model->definition,call,content,issue) || content!=item.model->content) {
                if (chosen.contains(item.model->content)) return Reject(error,"所选模型无法按指定内容使用 "+issue);
                continue;
            }
            const Size per_model=(std::max)(Size{1},static_cast<Size>((budget-evaluated_)/(candidates.size()+1-inspected_)));
            const Size end=evaluated_+per_model;
            std::vector<Size> path;
            const auto feed=[&](const auto& self,core::u32 mask)->void {
                if (Stop() || evaluated_>=end) {++budget_hit_;return;}
                if (path.size()<item.ports->size()) {
                    for (const auto index:item.targets[path.size()]) {
                        const auto flag=core::u32{1}<<index;
                        if (mask&flag) continue;
                        path.push_back(index);
                        self(self,mask|flag);
                        path.pop_back();
                        if (Stop() || evaluated_>=end) break;
                    }
                    return;
                }
                ++evaluated_;
                --remaining_;
                core::OperationProgress::Report("匹配已有计算",evaluated_,budget);
                Term output;
                output.ports=mask;
                for (const auto& row:rows) {
                    if (cancelled_.load()) return;
                    const auto& input=*Items(row,"args");
                    Array args;
                    for (const auto i:path) args.push_back(input[i]);
                    Value answer;
                    Scalar value;
                    issue.clear();
                    if (!call(args,answer,issue) || !computation::typed::FromJson(answer,value)) return;
                    output.values.emplace_back(std::move(value));
                }
                do {output.code="feature_"+std::to_string(++serial);} while (reserved.contains(output.code));
                output.variables.push_back(names.size()+features_.size());
                features_.push_back(Feature{item.model,output.code,path});
                Keep(std::move(output));
            };
            feed(feed,0);
        }
        return true;
    }

    Value Assemble(const Value& spec,Size formula,Array& dependencies) const {
        const auto& names=*Items(spec,"inputs");
        const auto& features=signatures_[formula];
        const auto& code=solutions_[formula];
        Object arguments;
        Array used,nodes;
        for (const auto variable:features) {
            if (variable<names.size()) {
                const auto& name=names[variable];
                arguments.emplace_back(std::get<std::string>(name.data),Value(Object{{"input",name}}));
                used.push_back(name);
                continue;
            }
            const auto& feature=features_[variable-names.size()];
            const auto& origin=*feature.origin;
            const auto& definition=*origin.definition;
            const auto& ports=*Items(definition,"inputs");
            Object mapping;
            for (Size i=0;i<feature.wires.size();++i)
                mapping.emplace_back(std::get<std::string>(ports[i].data),Value(Object{{"input",names[feature.wires[i]]}}));
            const auto alias=Value(feature.symbol);
            arguments.emplace_back(feature.symbol,Value(Object{{"node",alias}}));
            used.push_back(alias);
            dependencies.emplace_back(Object{{"node",alias},{"id",*core::Member(definition,"id")},
                {"version",*core::Member(definition,"version")},{"content_id",Value(origin.content)},
                {"source",Value(origin.source)},{"arguments",Value(mapping)}});
            nodes.emplace_back(Object{{"id",alias},{"model",definition},{"arguments",Value(std::move(mapping))}});
        }
        auto output=spec;
        auto& body=std::get<Object>(output.data);
        std::erase_if(body,[](const auto& f){return f.first=="synthesize" || f.first=="profile";});
        if (required_) {
            Array selected;
            for (Size i=0;i<names.size();++i)
                if (masks_[formula]&(core::u32{1}<<i)) selected.push_back(names[i]);
            for (auto& [name,entry]:body) if (name=="inputs") entry=Value(std::move(selected));
        }
        if (!core::Member(output,"tests")) body.emplace_back("tests",Value(Array{}));
        if (nodes.empty()) {
            body.emplace_back("profile",Value("typed"));
            body.emplace_back("expression",Value(code));
        } else {
            std::string last=code;
            if (nodes.size()!=1 || code!=authoring_schema::Str(nodes.front(),"id")) {
                const auto reference=core::Sha256::HashPrefixedHex(code);
                last="reduce";
                Value operation(Object{{"profile",Value("typed")},{"id",Value("reduce_"+reference.substr(7,24))},
                    {"version",sub_detail::DecI64(1)},{"description",Value("按组合端口计算最终读数")},
                    {"inputs",Value(std::move(used))},{"expression",Value(code)},{"tests",Value(Array{})}});
                nodes.emplace_back(Object{{"id",Value(last)},{"model",std::move(operation)},{"arguments",Value(std::move(arguments))}});
            }
            body.emplace_back("profile",Value("composition"));
            body.emplace_back("nodes",Value(std::move(nodes)));
            body.emplace_back("output",Value(last));
        }
        return output;
    }

    using Args=std::array<const Term*,3>;
    static Datum Calculate(const Operator& op,const Args& args,Size row) {
        const auto& a=args[0]->values[row];
        if (!a) return {};
        std::string reason;
        Scalar out;
        if (op.function) {
            std::array<core::f64,3> values{};
            for (Size j=0;j<op.arity;++j) {
                const auto& v=args[j]->values[row];
                if (!v || !v->IsNumeric()) return {};
                values[j]=computation::typed::Real(*v);
            }
            if (!Expression::Apply(op.name,values,out,reason)) return {};
        } else if (op.arity==1) {
            if (!Expression::Unary(op.name=="neg" ? "-" : "!",*a,out,reason)) return {};
        } else if (op.name=="choose" || op.name=="&&" || op.name=="||") {
            const auto* test=std::get_if<bool>(&a->StorageValue());
            if (!test) return {};
            if (op.name=="choose") return args[*test ? 1 : 2]->values[row];
            if ((op.name=="&&" && !*test) || (op.name=="||" && *test)) return a;
            const auto& b=args[1]->values[row];
            if (!b || !std::holds_alternative<bool>(b->StorageValue())) return {};
            return b;
        } else {
            const auto& b=args[1]->values[row];
            if (!b || !computation::typed::Binary(op.name,*a,*b,out,reason)) return {};
        }
        return out;
    }

    void Candidate(const Operator& op,const Args& args) {
        if (op.commutes && args[0]->code>args[1]->code) return;
        --remaining_;
        ++candidates_;
        core::OperationProgress::Report("推导表达式",candidates_,limit_);
        Term term;
        if (op.function) term.code=op.name;
        else if (op.arity==1) term.code=op.name=="neg" ? "-" : "!";
        term.code.push_back('(');
        for (Size i=0;i<op.arity;++i) {
            term.ports|=args[i]->ports;
            for (const auto variable:args[i]->variables)
                if (std::find(term.variables.begin(),term.variables.end(),variable)==term.variables.end())
                    term.variables.push_back(variable);
            if (i) term.code+=op.function ? "," : op.arity==2 ? op.name : i==1 ? "?" : ":";
            term.code+=args[i]->code;
        }
        term.code.push_back(')');
        if (term.code.size()>1024) return;
        term.values.reserve(expected_.size());
        for (Size row=0;row<expected_.size();++row) term.values.push_back(Calculate(op,args,row));
        Keep(std::move(term));
    }

    void Enumerate(const Operator& op,Size index,Size nodes,Args& args) {
        const Size needed=op.arity-index-1;
        if (nodes<=needed) return;
        for (Size width=needed ? 1 : nodes;width<=nodes-needed;++width) {
            if (needed==1 && bank_[nodes-width].empty()) continue;
            for (const auto& term:bank_[width]) {
                if (Stop()) return;
                args[index]=&term;
                if (needed) Enumerate(op,index+1,nodes-width,args);
                else Candidate(op,args);
            }
        }
    }

public:
    ModelSynthesis(const std::atomic_bool& cancelled,core::u64& budget,
                   std::optional<core::u32> required=std::nullopt)
        :cancelled_(cancelled),remaining_(budget),required_(required) {}

    bool Solve(Value& spec,Value& details,std::string& error,const std::vector<SourceModel>& library) {
        const auto* settings=core::Member(spec,"synthesize");
        if (!settings || core::Member(spec,"formula") || core::Member(spec,"expression") ||
            core::Member(spec,"decision_table") || core::Member(spec,"provider") || core::Member(spec,"source") ||
            (core::Member(spec,"profile") && authoring_schema::Str(spec,"profile")!="typed"))
            return Reject(error,"推导需要独立的计算规格");
        if (!Read(spec,*settings,error) || !Discover(spec,*settings,library,error)) return false;
        while (solutions_.empty() && size_+1<bank_.size() && !Stop()) {
            ++size_;
            Args args{};
            for (const auto& op:grammar_) {
                if (Stop()) break;
                Enumerate(op,0,size_-1,args);
            }
        }
        if (cancelled_.load()) return Reject(error,"推导已取消");
        if (solutions_.empty()) return Reject(error,
            (Stop() ? "推导达到候选或内存上限" : "在允许的运算和节点数内没有得到匹配公式")+
            std::string("，已枚举 ")+std::to_string(candidates_)+" 个表达式。可调整运算、常量或节点数");
        core::u64 chosen=1;
        if (core::Member(*settings,"select_match") && (!sub_detail::ReadU64Json(*settings,"select_match",chosen) ||
            !chosen || chosen>solutions_.size())) return Reject(error,"指定序号不在当前候选范围内");
        Array formulas,alternatives;
        Value result;
        for (Size i=0;i<solutions_.size();++i) {
            Array dependencies;
            auto candidate=Assemble(spec,i,dependencies);
            const auto selected_inputs=*core::Member(candidate,"inputs");
            if (i+1==chosen) result=std::move(candidate);
            formulas.emplace_back(solutions_[i]);
            alternatives.emplace_back(Object{{"position",sub_detail::DecU64(i+1)},{"formula",Value(solutions_[i])},{"inputs",selected_inputs},
                {"dependencies",Value(std::move(dependencies))}});
        }
        details=Value(Object{{"expression",Value(solutions_[static_cast<Size>(chosen-1)])},{"candidates",sub_detail::DecU64(candidates_)},
            {"nodes",sub_detail::DecU64(size_)},{"observations",sub_detail::DecU64(expected_.size())},
            {"models_considered",sub_detail::DecU64(inspected_)},{"bindings_considered",sub_detail::DecU64(evaluated_)},
            {"selected",sub_detail::DecU64(chosen)},{"alternatives",Value(std::move(alternatives))},
            {"matches",Value(std::move(formulas))},{"limited",Value(Stop() || budget_hit_!=0)}});
        spec=std::move(result);
        return true;
    }
};

} // namespace worldloom::apps::authoring
