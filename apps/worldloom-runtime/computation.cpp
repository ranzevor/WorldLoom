#include <bit>
#include "indexed_pages.hpp"
#include <worldloom/package/installed_calculation.hpp>
#include "distribution.hpp"
#include "response_surface.hpp"
#include "adaptive_binding.hpp"
#include "population.hpp"
#include "computation.hpp"
#include "layer_work.hpp"
#include <worldloom/package/native_workload.hpp>
#include "calculation_registry.hpp"
#include "typed_expression.hpp"
#include "model_contract.hpp"
#include "field_regions.hpp"
#include <worldloom/sdk/v1/raster.hpp>
#include "spatial_neighbors.hpp"
#include "relation_term.hpp"
#include <worldloom/driver/chart_measures.hpp>

#include <worldloom/core/json.hpp>
#include <worldloom/core/operation_progress.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/kernel/m1_ode_solver.hpp>
#include <worldloom/kernel/numerics.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/narrative/field_class_defaults.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <numbers>
#include <array>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

namespace worldloom::apps::computation {
namespace {
using core::i32;
using core::i64;
using core::u32;
using core::u64;
using core::Value;
using kernel::PersistentIdentity;
using package::WasmValue;
using typed::Scalar;
using ModelKey = std::pair<std::string, ModelVersion>;
using Target = std::pair<PersistentIdentity, u32>;
using Slots = std::map<std::string, std::size_t>;

bool Fail(std::string& error, std::string reason) {
    error = std::move(reason);
    return false;
}

bool Record(const Value& row, std::initializer_list<std::string_view> keys) {
    const auto* object = std::get_if<Value::Object>(&row.data);
    if (!object || object->size() != keys.size()) return false;
    return std::all_of(keys.begin(), keys.end(), [&](auto key) { return Member(row, key) != nullptr; });
}

const Value::Array* Rows(const Value& row, std::string_view key) {
    const auto* item = Member(row, key);
    return item ? std::get_if<Value::Array>(&item->data) : nullptr;
}

std::string_view Text(const Value& row, std::string_view key) {
    const auto* item = Member(row, key);
    const auto* text = item ? std::get_if<std::string>(&item->data) : nullptr;
    return text ? std::string_view(*text) : std::string_view{};
}

bool Identifier(std::string_view id) {
    return !id.empty() && id.size() <= 96 &&
        id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") == id.npos;
}

template<class T>
bool Number(const Value& item, T& out) {
    const auto* number = std::get_if<core::Decimal>(&item.data);
    std::conditional_t<std::is_signed_v<T>, i64, u64> value{};
    if (!number || !core::ParseJsonInteger(number->text, value) || !std::in_range<T>(value)) return false;
    out = static_cast<T>(value);
    return true;
}

template<class T>
bool Parse(std::string_view text, T& result) {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, result);
    return ec == std::errc{} && ptr == end;
}

template<class T>
Value Decimal(T value) {
    std::string normalized;
    (void)core::NormalizeNumber(std::to_string(value), normalized);
    return Value(core::Decimal{std::move(normalized)});
}

bool Parameters(const Value::Array& inputs, Slots& slots, std::string& error) {
    for (const auto& item : inputs) {
        const auto* name = std::get_if<std::string>(&item.data);
        if (!name || name->empty() || name->size() > 48 ||
            name->find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789") != name->npos ||
            (name->front() >= '0' && name->front() <= '9'))
            return Fail(error, "输入名须为 1–48 位英文标识符");
        if (!slots.emplace(*name, slots.size()).second) return Fail(error, "输入名重复 " + *name);
    }
    return true;
}

// Re-emit just the expression tokens, assigning local names to input slots.
// Authored identifiers never become function names, imports or compiler intrinsics.
bool Expression(std::string_view expression, const Slots& slots, std::string& source, std::string& error) {
    using namespace package::wasm_cc_detail;
    source = "int compute(";
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (i) source += ',';
        source += "int p" + std::to_string(i);
    }
    source += "){return ";
    std::vector<Token> tokens;
    if (expression.empty() || expression.size() > 1024)
        return Fail(error, "请填写 1024 字节以内的纯整数表达式");
    if (expression.find('#') != expression.npos || expression.find("//") != expression.npos ||
        expression.find("/*") != expression.npos)
        return Fail(error, "整数表达式不支持注释或预处理指令");
    if (std::any_of(expression.begin(), expression.end(), [](unsigned char ch) { return ch >= 128; }))
        return Fail(error, "请使用英文参数名与半角运算符");
    if (!TokenizeCSubset(expression, tokens, error)) return Fail(error, "表达式解析失败 " + error);
    if (tokens.size() < 2 || tokens.size() > 257) return Fail(error, "表达式需要 1–256 个词元");
    int depth = 0, branches = 0, prefixes = 0;
    bool operand = true, negative = false;
    for (const auto& token : tokens) {
        if (token.kind == TokKind::END) break;
        if (token.kind == TokKind::IDENT) {
            const auto it = slots.find(token.text);
            if (it == slots.end()) return Fail(error, "未声明的输入 " + token.text);
            source += "p" + std::to_string(it->second) + " ";
        } else {
            switch (token.kind) {
            case TokKind::LPAREN:
                if (!operand) return Fail(error, "表达式不能调用函数");
                ++depth;
                break;
            case TokKind::RPAREN:
                if (--depth < 0) return Fail(error, "表达式括号不匹配");
                break;
            case TokKind::QUESTION: ++branches; break;
            case TokKind::NUMBER:
                if (token.text.find_first_not_of("0123456789") != token.text.npos ||
                    (token.text.size() > 1 && token.text.front() == '0') ||
                    token.num_val > i64{(std::numeric_limits<i32>::max)()} + (negative ? 1 : 0))
                    return Fail(error, "请使用范围内的十进制 i32 常量");
                break;
            case TokKind::PLUS: case TokKind::MINUS: case TokKind::BANG:
                if (operand && ++prefixes > 32) return Fail(error, "表达式一元运算嵌套过深");
                break;
            case TokKind::STAR: case TokKind::SLASH: case TokKind::PERCENT: case TokKind::COLON:
            case TokKind::EQ: case TokKind::NE: case TokKind::LT: case TokKind::LE: case TokKind::GT: case TokKind::GE:
                break;
            default: return Fail(error, "不支持的表达式符号 " + token.text);
            }
            source += token.text + " ";
        }
        if (depth + branches > 16) return Fail(error, "表达式括号或条件分支过多");
        negative = operand && token.kind == TokKind::MINUS;
        operand = token.kind != TokKind::NUMBER && token.kind != TokKind::IDENT && token.kind != TokKind::RPAREN;
        if (!operand) prefixes = 0;
    }
    source += ";}";
    return depth == 0 || Fail(error, "表达式括号不匹配");
}

struct ScalarFunction {
    typed::Expression expression;
    std::function<bool(std::span<const Scalar>,Scalar&,std::string&)> evaluate;

    bool Run(std::span<const Scalar> args,Scalar& value,std::string& error) const {
        return evaluate ? evaluate(args,value,error) : expression.Run(args,value,error);
    }
};

struct Model {
    ModelKey key;
    std::size_t arity{};
    Value::Array ports;
    package::native::Dependencies native_extensions;
    const Provider* provider{};
    std::optional<ScalarFunction> formula;
    std::shared_ptr<const ModelContract> contract;
    bool Formula(std::span<const Scalar> args,Scalar& result,std::string& error) const {
        if (contract && !contract->Accept(args,error)) return false;
        if (!formula || !formula->Run(args,result,error)) return false;
        if (contract && !contract->output.Accept(result,error)) return Fail(error,"输出 · "+error);
        return true;
    }
    bool integer_output{};
    package::WasmBytecodeModule module;
    std::string entry{"compute"};
};

// An invocation can only read its arguments. One page is reused within a
// single graph evaluation; neither memory nor VM state is shared across runs.
class Runner {
    std::optional<package::WasmSandboxInstance> sandbox_;
    package::WasmSandboxHost vm_;
public:
    bool Run(const Model& model, std::span<const i32> args, i32& output, std::string& error) {
        if (model.provider) {
            if (model.provider->evaluate(args, output, error)) return true;
            if (error.empty()) error = "扩展计算未能处理当前输入";
            return false;
        }
        if (!sandbox_) sandbox_.emplace(1u, 0u, core::u16{1}, 4096u);
        sandbox_->BeginTick();
        std::vector<WasmValue> inputs, results;
        inputs.reserve(args.size());
        for (auto value : args) inputs.push_back(WasmValue::MakeI32(value));
        if (vm_.Instantiate(model.module, *sandbox_, 1, &error) != core::ErrorCode::SUCCESS)
            return Fail(error, "无法载入模型 " + error);
        if (vm_.CallExport(model.entry, inputs, results, &error, 1) != core::ErrorCode::SUCCESS ||
            results.size() != 1 || results.front().type != package::WasmValType::I32)
            return Fail(error, "模型求值失败，请检查除数和整数范围 " + error);
        output = results.front().AsI32();
        return true;
    }
};

bool BindProvider(const Value& row,Model& model,std::string& implementation,std::string& error) {
    if (!Identifier(Text(row,"provider"))) return Fail(error,"扩展计算标识无效");
    model.provider=ResolveProvider(row,implementation,model.native_extensions,error);
    if (!model.provider) return false;
    if (model.provider->scalar) model.formula.emplace().evaluate=model.provider->scalar;
    return true;
}

bool Compute(const Model& model,std::vector<Scalar>& args,Runner& runner,Scalar& result,std::string& error);

struct Compilation {
    std::size_t remaining{256};
    std::map<ModelKey,std::string> pins;
};

bool CompileNested(const Value& row,Model& model,std::string& id,std::string& error,Compilation& context,unsigned depth);

struct Composition {
    struct Argument {
        enum class Kind { Port, Node, Literal };
        Kind kind{Kind::Literal};
        std::size_t index{};
        Scalar constant{};
    };
    struct Node {
        std::string id;
        Model model;
        std::vector<Argument> arguments;
    };
    std::vector<Node> nodes;
    std::vector<std::size_t> order;
    std::size_t output{};

    bool Connect(const ModelContract* outer,std::string& error) const {
        std::vector<std::optional<double>> errors(nodes.size());
        for (const auto index:order) {
            const auto& node=nodes[index];
            const auto& spec=node.model.contract;
            if (!spec) continue;
            auto bound=spec->output.absolute_error;
            for (std::size_t i=0;i<node.arguments.size();++i) {
                const auto& entry=node.arguments[i];
                const auto& receiver=spec->inputs[i];
                const auto fail=[&](const std::string& reason) {
                    return Fail(error,"节点 "+node.id+" · "+std::get<std::string>(node.model.ports[i].data)+" · "+reason);
                };
                std::string reason;
                if (entry.kind==Argument::Kind::Literal) {
                    if (!receiver.Accept(entry.constant,reason)) return fail(reason);
                    continue;
                }
                const PortContract* producer=nullptr;
                std::optional<double> incoming;
                if (entry.kind==Argument::Kind::Port) {
                    if (outer) {
                        producer=&outer->inputs[entry.index];
                        incoming=producer->absolute_error.value_or(0.);
                    }
                } else {
                    const auto& dependency=nodes[entry.index].model.contract;
                    if (dependency) producer=&dependency->output;
                    incoming=errors[entry.index];
                }
                if (producer && !receiver.Allows(*producer,reason,false)) return fail(reason);
                if (!producer && entry.kind==Argument::Kind::Node && (!receiver.unit.empty() || !receiver.semantic.empty()))
                    return fail("上游没有声明需要的含义和单位");
                if (receiver.absolute_error && (!incoming || *incoming>*receiver.absolute_error))
                    return fail("上游累计误差不满足输入精度");
                if (!bound || (incoming && *incoming==0.) || (receiver.gain && *receiver.gain==0.)) continue;
                if (!incoming || !receiver.gain) bound.reset();
                else {
                    *bound=std::fma(*incoming,*receiver.gain,*bound);
                    if (!std::isfinite(*bound)) return fail("累计误差超出数值范围");
                }
            }
            errors[index]=bound;
        }
        if (!outer) return true;
        const auto& last=nodes[output].model.contract;
        if (last && !outer->output.Allows(last->output,error,false)) return false;
        if (!last && (!outer->output.semantic.empty() || !outer->output.unit.empty()))
            return Fail(error,"输出节点没有声明组合模型需要的语义和单位");
        if (outer->output.absolute_error) {
            if (!errors[output]) return Fail(error,"无法确定组合误差，请声明节点的绝对误差和输入放大上界");
            if (*errors[output]>*outer->output.absolute_error) return Fail(error,"累计误差 "+
                typed::Display(Scalar(*errors[output]))+" 超过组合输出上界 "+
                typed::Display(Scalar(*outer->output.absolute_error)));
        }
        return true;
    }

    bool Run(std::span<const Scalar> args,Scalar& value,std::string& error) const {
        Runner runner;
        std::vector<Scalar> values(nodes.size()),arguments;
        for (auto index:order) {
            const auto& node=nodes[index];
            arguments.clear();
            for (const auto& source:node.arguments) {
                if (source.kind==Argument::Kind::Port) arguments.push_back(args[source.index]);
                else if (source.kind==Argument::Kind::Node) arguments.push_back(values[source.index]);
                else arguments.push_back(source.constant);
            }
            if (!Compute(node.model,arguments,runner,values[index],error))
                return Fail(error,"组合节点「"+node.id+"」"+error);
        }
        value=values[output];
        return true;
    }
};

bool Assemble(const Value& row,const Slots& slots,Model& model,std::string& implementation,std::string& error,
              Compilation& context,unsigned depth) {
    using Argument=Composition::Argument;
    const auto* steps=Rows(row,"nodes");
    if (!steps || steps->empty() || steps->size()>64) return Fail(error,"组合模型需要 1 至 64 个节点");
    auto graph=std::make_shared<Composition>();
    std::map<std::string,std::size_t> indices;
    implementation="worldloom.composition.v1";
    graph->nodes.reserve(steps->size());
    for (const auto& step:*steps) {
        auto& node=graph->nodes.emplace_back();
        node.id=Text(step,"id");
        if (!Record(step,{"id","model","arguments"}) || !Identifier(node.id) ||
            !indices.emplace(node.id,graph->nodes.size()-1).second)
            return Fail(error,"组合节点需要唯一标识、模型和参数");
        std::string pin;
        if (!CompileNested(*Member(step,"model"),node.model,pin,error,context,depth+1))
            return Fail(error,"组合节点「"+node.id+"」"+error);
        implementation+="|"+pin;
    }
    const auto output=indices.find(std::string(Text(row,"output")));
    if (output==indices.end()) return Fail(error,"请选择一个实际节点作为组合输出");
    graph->output=output->second;
    std::vector<std::vector<std::size_t>> upstream(steps->size());
    std::set<std::size_t> used;
    for (std::size_t i=0;i<steps->size();++i) {
        auto& node=graph->nodes[i];
        const auto& raw=*Member((*steps)[i],"arguments");
        const auto* named=std::get_if<Value::Object>(&raw.data);
        if (!named || named->size()!=node.model.arity) return Fail(error,"节点参数与模型端口数量不符 "+node.id);
        for (const auto& port:node.model.ports) {
            const auto& name=std::get<std::string>(port.data);
            const auto* ref=Member(raw,name);
            if (!ref) return Fail(error,"节点缺少输入 "+node.id+" · "+name);
            auto& argument=node.arguments.emplace_back();
            if (Record(*ref,{"input"})) {
                const auto found=slots.find(std::string(Text(*ref,"input")));
                if (found==slots.end()) return Fail(error,"找不到组合输入 "+node.id+" · "+name);
                argument.kind=Argument::Kind::Port;
                argument.index=found->second;
                used.insert(argument.index);
            } else if (Record(*ref,{"node"})) {
                const auto found=indices.find(std::string(Text(*ref,"node")));
                if (found==indices.end()) return Fail(error,"找不到上游节点 "+node.id+" · "+name);
                argument.kind=Argument::Kind::Node;
                argument.index=found->second;
                upstream[i].push_back(argument.index);
            } else if (!Record(*ref,{"literal"}) || !typed::FromJson(*Member(*ref,"literal"),argument.constant))
                return Fail(error,"组合参数需要 input、node 或 literal");
        }
    }
    std::vector<unsigned> color(graph->nodes.size());
    const auto visit=[&](auto&& self,std::size_t node)->bool {
        if (color[node]==2) return true;
        if (color[node]==1) return Fail(error,"组合依赖存在环 "+graph->nodes[node].id);
        color[node]=1;
        for (const auto id:upstream[node]) if (!self(self,id)) return false;
        color[node]=2;
        graph->order.push_back(node);
        return true;
    };
    if (!visit(visit,graph->output)) return false;
    if (graph->order.size()!=graph->nodes.size()) return Fail(error,"存在与最终输出无关的组合节点");
    if (used.size()!=slots.size()) return Fail(error,"存在未连接的组合输入");
    if (!graph->Connect(model.contract.get(),error)) return false;
    model.integer_output=graph->nodes[graph->output].model.integer_output;
    model.formula.emplace().evaluate=[graph=std::move(graph)](std::span<const Scalar> args,Scalar& value,std::string& reason){
        return graph->Run(args,value,reason);
    };
    return true;
}

bool Compile(const Value& row, Model& model, std::string& id, std::string& error) {
    Compilation context;
    return CompileNested(row,model,id,error,context,0);
}

bool CompileNested(const Value& row,Model& model,std::string& id,std::string& error,Compilation& context,unsigned depth) {
    if (depth>8 || context.remaining==0) return Fail(error,"组合计算最多嵌套 8 层，总计 256 个节点");
    --context.remaining;
    const bool builtin = Member(row, "provider") != nullptr;
    const bool conversion=Text(row,"profile")=="conversion";
    const bool composite=Text(row,"profile")=="composition";
    const bool response=Text(row,"profile")=="response";
    const bool draw=Text(row,"profile")=="distribution";
    const bool linked=Text(row,"profile")=="registered_i64";
    const bool typed_model = conversion || linked || composite || response || draw || Text(row, "profile") == "typed";
    const bool source_model = Text(row,"profile") == "wasm_c_subset";
    model.integer_output=linked || !typed_model;
    const auto match=[&](std::initializer_list<std::string_view> names) {
        const auto* props=std::get_if<Value::Object>(&row.data);
        return props && props->size()==names.size()+(Member(row,"contract")?1u:0u) &&
            std::all_of(names.begin(),names.end(),[&](auto name){return Member(row,name)!=nullptr;});
    };
    if (conversion) {
        if (!match({"id","version","description","inputs","profile","conversion","tests"}) || !Member(row,"contract"))
            return Fail(error,"换算模型需要比例和两端的端口契约");
    } else if (linked) {
        if (!match({"id","version","description","inputs","profile","binding","artifact","tests"}))
            return Fail(error,"登记制品需要固定的绑定、版本和输入端口");
    } else if (draw) {
        if (!match({"id","version","description","inputs","profile","distribution","tests"}))
            return Fail(error,"概率模型需要输入端口及 distribution 参数");
    } else if (response) {
        if (!match({"id","version","description","inputs","profile","response","tests"}))
            return Fail(error,"响应模型需要输入端口和 response 参数");
    } else if (composite) {
        if (!match({"id","version","description","inputs","profile","nodes","output","tests"}))
            return Fail(error,"组合模型需要明确的输入、节点和输出");
    } else if (source_model) {
        if (!match( {"id","version","description","inputs","profile","source","entry","tests"}))
            return Fail(error, "C 模型需要 id、version、description、inputs、profile、source、entry 和 tests");
    } else if (typed_model) {
        if (!match( {"id","version","description","inputs","profile",builtin?"provider":"expression","tests"}))
            return Fail(error, "typed 模型需要 id、version、description、inputs、profile、expression 和 tests");
    } else if (Member(row, "profile")) {
        return Fail(error, "未知的模型计算方式，请使用 typed、response、distribution、composition、conversion、wasm_c_subset 或省略 profile");
    } else if (!match( {"id","version","description","inputs",builtin ? "provider" : "expression","tests"}))
        return Fail(error, "模型需要 id、version、description、inputs、tests，且须在 expression 和 provider 中选择一项");
    model.key.first = Text(row, "id");
    if (!Identifier(model.key.first) || !model.key.second.Read(*Member(row,"version")))
        return Fail(error, "模型标识或版本无效");
    const auto description = Text(row, "description");
    if (!core::ValidUtf8(description, 512) || description.find_first_not_of(" \r\n\t") == description.npos)
        return Fail(error, "请填写 1–512 字的模型说明");
    const auto* inputs = Rows(row, "inputs");
    const auto* tests = Rows(row, "tests");
    if (!inputs || inputs->size() > 16 || !tests || tests->size() > (source_model || composite ? 256u : 32u) ||
        (!typed_model && (inputs->empty() || (!builtin && tests->empty()))))
        return Fail(error, composite ? "组合模型需要 0–16 个输入和 0–256 组测试" : typed_model ? "typed 模型需要 0–16 个输入和 0–32 组测试" :
                                         source_model ? "C 模型需要 1–16 个输入和 1–256 组测试" : "每个模型需要 1–16 个输入和 1–32 组测试");
    model.arity = inputs->size();
    model.ports=*inputs;
    if (const auto* signature=Member(row,"contract")) {
        auto definition=std::make_shared<ModelContract>();
        if (!definition->Read(*signature,*inputs,error)) return false;
        if (model.integer_output) {
            const auto fits=[&](const PortContract& port) {
                if (port.kind!="int") return false;
                if (linked) return true;
                const auto low=static_cast<double>((std::numeric_limits<i32>::min)());
                const auto high=static_cast<double>((std::numeric_limits<i32>::max)());
                return port.low && *port.low>=low && port.high && *port.high<=high;
            };
            if (!fits(definition->output) || !std::all_of(definition->inputs.begin(),definition->inputs.end(),fits))
                return Fail(error,linked?"登记制品只接受整数契约":"i32 计算的契约必须明确 32 位整数值域");
        }
        model.contract=std::move(definition);
    }
    std::string implementation;
    Slots slots;
    if (!builtin && !Parameters(*inputs, slots, error)) return false;
    if (builtin) {
        if (!BindProvider(row,model,implementation,error)) return false;
    } else if (linked) {
        auto handle=package::InstalledCalculation::Find(std::string(Text(row,"binding")));
        if (!handle || handle->Artifact()!=Text(row,"artifact"))
            return Fail(error,"找不到世界使用的登记制品 "+std::string(Text(row,"artifact")));
        if (handle->Ports()!=*inputs) return Fail(error,"登记制品的输入端口或顺序不符");
        implementation=handle->Binding();
        model.formula.emplace().evaluate=[handle=std::move(handle)](std::span<const Scalar> args,Scalar& output,std::string& issue) {
            std::array<i64,16> integers{};
            if (args.size()!=handle->Ports().size() || args.size()>integers.size()) return Fail(issue,"制品的输入端口数不一致");
            for (std::size_t i=0;i<args.size();++i) if (!typed::Integer(args[i],integers[i]))
                return Fail(issue,"制品第 "+std::to_string(i+1)+" 项输入需要整数");
            i64 result{};
            if (!handle->Run(std::span<const i64>(integers.data(),args.size()),result,issue)) return false;
            output=Scalar(result);
            return typed::Valid(output) || Fail(issue,"模型结果超出世界属性的精确整数范围");
        };
    } else if (conversion) {
        UnitConversion transform;
        if (!model.contract || !transform.Read(*Member(row,"conversion"),*model.contract,error)) return false;
        model.integer_output=transform.exact;
        model.formula.emplace().evaluate=[transform](std::span<const Scalar> args,Scalar& value,std::string& issue) {
            return transform.Run(args,value,issue);
        };
        implementation="worldloom.unit.ratio.v1";
    } else if (draw) {
        Distribution distribution;
        if (!distribution.Read(*Member(row,"distribution"),*inputs,error)) return false;
        model.formula.emplace().evaluate=[sampler=std::move(distribution)](std::span<const Scalar> args,Scalar& output,std::string& issue) {
            return sampler.Run(args,output,issue);
        };
        implementation="worldloom.distribution.keyed.v1";
    } else if (response) {
        ResponseSurface surface;
        if (!surface.Read(*Member(row,"response"),model.arity,error)) return false;
        model.formula.emplace().evaluate=[function=std::move(surface)](std::span<const Scalar> args,Scalar& output,std::string& issue) {
            return function.Run(args,output,issue);
        };
        implementation="worldloom.response.scaled.v1";
    } else if (composite) {
        if (!Assemble(row,slots,model,implementation,error,context,depth)) return false;
    } else if (typed_model) {
        if (!model.formula.emplace().expression.Compile(Text(row, "expression"), slots, error)) return false;
        implementation = "worldloom.typed.expression.v1";
    } else {
        std::string source;
        if (source_model) {
            source=Text(row,"source");
            model.entry=Text(row,"entry");
            if (source.empty() || source.size()>16384 || source.find('\0')!=std::string::npos ||
                !Identifier(model.entry)) return Fail(error,"C 模型需要 1–16384 字节源码和有效的入口函数名");
        } else if (!Expression(Text(row, "expression"), slots, source, error)) return false;
        const auto built = package::ExtensionWasmCompiler::CompileToWasm(source);
        if (!built.ok) return Fail(error, "模型编译失败 " + built.diagnostics);
        if (!package::WasmBytecodeModule::Decode(built.wasm_bytes, model.module, &error) ||
            !model.module.Imports().empty() || model.module.TotalFuncCount() != 1 || model.module.StartFunc())
            return Fail(error, "模型须为无外部调用的单一计算函数");
        const auto index=model.module.FindExportedFunc(model.entry);
        if (!index) return Fail(error,"找不到模型入口 " + model.entry);
        const auto& signature=model.module.GetFuncTypeByIndex(*index);
        if (signature.params.size()!=model.arity ||
            std::any_of(signature.params.begin(),signature.params.end(),[](auto type){return type!=package::WasmValType::I32;}) ||
            signature.results.size()!=1 || signature.results.front()!=package::WasmValType::I32)
            return Fail(error,"模型需按声明顺序接收相同数量的 int 参数并返回 int");
        implementation = built.content_id;
    }
    Runner runner;
    for (std::size_t i = 0; i < tests->size(); ++i) {
        const auto& test = (*tests)[i];
        const auto prefix = "测试 " + std::to_string(i + 1) + " ";
        const auto* values = Rows(test, "args");
        if (!Record(test, {"args","expected"}) || !values || values->size() != model.arity)
            return Fail(error, prefix + "需要与输入个数一致的 args 和 expected");
        if (model.formula) {
            Scalar expected, actual;
            std::vector<Scalar> args(model.arity);
            if (!typed::FromJson(*Member(test, "expected"), expected))
                return Fail(error, prefix + "期望值须为范围内的数值、布尔或文本");
            for (std::size_t j = 0; j < args.size(); ++j)
                if (!typed::FromJson((*values)[j], args[j]))
                    return Fail(error, prefix + "第 " + std::to_string(j + 1) + " 个参数无效");
            if (!model.Formula(args, actual, error)) return Fail(error, prefix + error);
            if (!typed::Matches(actual, expected))
                return Fail(error, prefix + "期望 " + typed::Display(expected) + "，实际 " + typed::Display(actual));
            continue;
        }
        i32 expected{}, actual{};
        if (!Number(*Member(test, "expected"), expected)) return Fail(error, prefix + "需要整数 expected");
        std::vector<i32> args(model.arity);
        for (std::size_t j = 0; j < args.size(); ++j)
            if (!Number((*values)[j], args[j])) return Fail(error, prefix + "参数超出 i32 整数范围");
        if (model.contract) {
            std::vector<Scalar> arguments;
            for (const auto number:args) arguments.emplace_back(static_cast<i64>(number));
            if (!model.contract->Accept(arguments,error)) return Fail(error,prefix+error);
        }
        if (!runner.Run(model, args, actual, error)) return Fail(error, prefix + error);
        if (model.contract && !model.contract->output.Accept(Scalar(static_cast<i64>(actual)),error))
            return Fail(error,prefix+error);
        if (actual != expected)
            return Fail(error, prefix + "期望 " + std::to_string(expected) + "，实际 " + std::to_string(actual));
    }
    const auto* profile = conversion?"worldloom.unit.ratio.v1":linked?"worldloom.registered.i64.v1":draw ? "worldloom.distribution.v1" : response ? "worldloom.response.v1" : composite ? "worldloom.composition.v1" : source_model ? "worldloom.c.i32.v1" : builtin ? (typed_model?"worldloom.native.typed/1":"worldloom.native.i32/1") : typed_model ? "worldloom.typed.v1" : "worldloom.i32.v1";
    const Value contract(Value::Array{Value(profile), row, Value(std::move(implementation))});
    if (core::CanonicalJsonSha256Hex(contract,id)!=core::JsonError::NONE) return Fail(error,"模型版本内容无效");
    const auto [found,inserted]=context.pins.emplace(model.key,id);
    if (!inserted && found->second!=id) return Fail(error,"组合中的同一模型版本对应不同实现 "+model.key.first);
    return true;
}

enum class Source { Field, In, Out, Near, Time, Constant, Result, State, Instant, Sampled };
enum class Method { Assign, Integrate, Equilibrium };

struct Evolution {
    Method method{Method::Assign};
    std::string name;
    double duration{};
    double max_step{};
    double relaxation{1.};
    u32 iterations{};
    chronology::Schedule schedule;
    bool operator==(const Evolution&) const = default;
};

struct Group {
    Evolution evolution;
    std::vector<std::size_t> members;
};

bool Positive(const Value& row,std::string_view key,double& result) {
    const auto* item=Member(row,key);
    const auto* decimal=item ? std::get_if<core::Decimal>(&item->data) : nullptr;
    if (!decimal) return false;
    const auto text=std::string_view(decimal->text);
    return Parse(text,result) && result>0 && std::isfinite(result);
}

bool MethodFor(const Value& row,bool typed_model,Evolution& evolution,kernel::numerics::Tolerance& accuracy,std::string& error) {
    const auto* object=std::get_if<Value::Object>(&row.data);
    if (!object) return Fail(error,"计算绑定需要对象");
    for (const auto& [name,_]:*object) {
        if (name!="id" && name!="model" && name!="version" && name!="entity" && name!="field" &&
            name!="inputs" && name!="evolution" && name!="schedule" && name!="guard" && name!="adaptation" && name!="candidate" && name!="participants") return Fail(error,"未知的计算绑定项 "+name);
    }
    for (const auto* key:{"id","model","version","entity","field","inputs"})
        if (!Member(row,key)) return Fail(error,"计算绑定缺少 "+std::string(key));
    if (const auto* schedule=Member(row,"schedule")) {
        if (!evolution.schedule.Read(*schedule,error)) return false;
        if (evolution.schedule.every>4294967295LL) return Fail(error,"计算周期最大为 4294967295");
    }
    const auto* spec=Member(row,"evolution");
    if (!spec) return true;
    if (!typed_model) return Fail(error,"联立方程需要混合类型模型");
    evolution.name=Text(*spec,"group");
    if (!Identifier(evolution.name)) return Fail(error,"求解组标识无效");
    const auto method=Text(*spec,"method");
    if (method=="rk4") {
        evolution.method=Method::Integrate;
        if (!Record(*spec,{"group","method","duration","substeps"}) || !Positive(*spec,"duration",evolution.duration) ||
            !Number(*Member(*spec,"substeps"),evolution.iterations) || !evolution.iterations ||
            evolution.iterations>256 || evolution.duration/evolution.iterations==0)
            return Fail(error,"积分组需要正时长 duration 和 1–256 个子步");
    } else if (method=="fixed_point" || method=="dopri5") {
        const auto* members=std::get_if<Value::Object>(&spec->data);
        const auto adaptive=method=="dopri5";
        if (!members) return Fail(error,"需要联立求解参数");
        for (const auto& [name,_]:*members) {
            if (name=="method" || name=="group" || name=="tolerance" || name=="relative") continue;
            if (adaptive && (name=="max_step" || name=="duration" || name=="attempts")) continue;
            if (!adaptive && (name=="relaxation" || name=="iterations")) continue;
            return Fail(error,"未知的联立求解参数 "+name);
        }
        if (const auto* entry=Member(*spec,"relative")) {
            const auto* value=std::get_if<core::Decimal>(&entry->data);
            if (!value || !Parse(std::string_view(value->text),accuracy.relative)) return Fail(error,"相对误差需要数值");
        }
        if (!Positive(*spec,"tolerance",accuracy.absolute) || !accuracy.Valid())
            return Fail(error,"绝对容差应为正数，相对容差应在 0 和 1 之间且不能等于 1");
        const auto* iterations=Member(*spec,adaptive?"attempts":"iterations");
        if (!iterations || !Number(*iterations,evolution.iterations) || !evolution.iterations || evolution.iterations>1024)
            return Fail(error,"需要 1–1024 次计算预算");
        if (adaptive) {
            evolution.method=Method::Integrate;
            if (!Positive(*spec,"duration",evolution.duration) || !Positive(*spec,"max_step",evolution.max_step) ||
                evolution.duration/evolution.max_step>static_cast<double>(evolution.iterations))
                return Fail(error,"积分需要正时长和最大步长，尝试次数必须足以覆盖整个区间");
        } else {
            evolution.method=Method::Equilibrium;
            if (Member(*spec,"relaxation") && (!Positive(*spec,"relaxation",evolution.relaxation) || evolution.relaxation>1.))
                return Fail(error,"不动点松弛因子应大于 0 且不超过 1");
        }
    } else return Fail(error,"未知的求解方式");
    return true;
}
enum class Aggregate { Sum, Count, Mean, Min, Max, Any, All, Nearest, Distance, Latest };
enum class Context { Fixed, Actor, Target, Argument, ActorId, TargetId };

struct Input {
    Source source{Source::Field};
    PersistentIdentity entity{};
    u32 field{};
    Scalar constant;
    std::string label;
    std::string component;
    std::size_t dependency{};
    u32 ordinate{};
    Aggregate aggregate{Aggregate::Sum};
    const spatial::Neighborhood* space{};
    Context context{Context::Fixed};
    std::string attribute{};
    bool scheduled{};
};

struct Layer {
    enum class Axis { U, V, X, Y, Z, Latitude, Longitude, Radius, Time, Object, Constant, LayerValue, Raster };
    struct Port {
        Axis axis{};
        Input input;
    };
    std::string id,projection;
    std::size_t model{};
    double radius{};
    Value descriptor;
    std::vector<Port> ports;
    std::vector<std::size_t> order;
    std::set<u32> required;
    std::set<core::u64> objects;
    std::set<std::string> upstream_ids;
    FieldRegions regions;
    std::shared_ptr<const RasterField> raster;
    bool population_inputs{};
};

struct Participant {
    enum class Role { Select, Compare, Require };
    Role role{Role::Compare};
    std::size_t model{};
    std::string id;
    std::optional<typed::Expression> when;
    std::string condition;
    std::vector<std::size_t> ports;
    double absolute{},relative{};
    bool required{};
    static constexpr auto output=(std::numeric_limits<std::size_t>::max)();
};

struct Binding {
    std::vector<Participant> participants{};
    kernel::numerics::Tolerance accuracy{};
    std::string id;
    std::size_t model{};
    Target target{};
    Context context{Context::Fixed};
    std::vector<Input> inputs;
    Value::Array sources;
    std::size_t group{},component{};
    std::optional<Input> guard;
    std::optional<AdaptiveBinding> adaptation;
    bool candidate{};
};

bool ReadInput(std::string_view text, PersistentIdentity self, bool typed_model, Input& input) {
    if (text.size() > 512 || !core::ValidUtf8(text)) return false;
    if (typed_model && text=="instant") { input.source=Source::Instant; return true; }
    if (typed_model && text.starts_with("state:")) {
        input.source=Source::State;
        input.label=text.substr(6);
        return Identifier(input.label);
    }
    if (text.starts_with("clock:")) {
        const auto sep=text.find(':',6);
        if (sep==std::string_view::npos) return false;
        input.source=Source::Time;
        input.label=text.substr(6,sep-6);
        input.component=text.substr(sep+1);
        if (!typed_model && (input.component=="ratio" || input.component=="phase_ratio" || input.component=="phase"))
            return false;
        return chronology::Identifier(input.label) && chronology::Component(input.component);
    }
    if (text == "time") {
        input.source = Source::Time;
        return true;
    }
    if (text.starts_with("const:")) {
        input.source = Source::Constant;
        i64 value{};
        if (!Parse(text.substr(6), value) || (!typed_model && !std::in_range<i32>(value))) return false;
        input.constant = Scalar(value);
        return typed::Valid(input.constant);
    }
    if (typed_model && text.starts_with("literal:")) {
        input.source = Source::Constant;
        return typed::Literal(text.substr(8), input.constant);
    }
    if (text.starts_with("result:")) {
        input.source = Source::Result;
        input.label = text.substr(7);
        return Identifier(input.label);
    }
    input.entity = self;
    if (text.starts_with("self:")) return Parse(text.substr(5), input.field) && input.field != 0;
    const auto colon = text.find(':');
    if (colon == text.npos) return false;
    const auto kind = text.substr(0, colon);
    text.remove_prefix(colon + 1);
    if (kind.starts_with("in.") || kind.starts_with("out.")) {
        const auto op=kind.substr(kind.find('.')+1);
        if (op.starts_with("edge.") || op.starts_with("scheduled.")) {
            const auto measure=op.substr(op.find('.')+1);
            const auto split=text.find(':');
            if (!split || split==text.npos || split+1>=text.size()) return false;
            input.source=kind.starts_with("in.")?Source::In:Source::Out;
            input.scheduled=op.starts_with("scheduled.");
            input.attribute=text.substr(0,split);
            input.label=text.substr(split+1);
            input.component=op;
            if (measure=="sum") input.aggregate=Aggregate::Sum;
            else if (measure=="mean" && typed_model) input.aggregate=Aggregate::Mean;
            else if (measure=="min") input.aggregate=Aggregate::Min;
            else if (measure=="max") input.aggregate=Aggregate::Max;
            else if (measure=="count") input.aggregate=Aggregate::Count;
            else if (measure=="any") input.aggregate=Aggregate::Any;
            else if (measure=="all") input.aggregate=Aggregate::All;
            else if (measure=="latest") input.aggregate=Aggregate::Latest;
            else return false;
            return core::ValidUtf8(input.attribute,64) && core::ValidUtf8(input.label,96);
        }
        if (op=="degree" || op=="pending" || op=="age" || op=="wait" || op=="remaining" ||
            op=="active" || op=="booked" || op=="expiring") {
            input.source=kind.starts_with("in.")?Source::In:Source::Out;
            input.component=op;
            input.label=text;
            return input.label.find_first_not_of(" \r\n\t")!=input.label.npos && core::ValidUtf8(text,96);
        }
    }
    const auto sep = text.find(':');
    if (sep == text.npos) return false;
    if (kind=="sample") {
        input.source=Source::Sampled;
        input.label=text.substr(0,sep);
        text.remove_prefix(sep+1);
        const auto second=text.find(':');
        return Identifier(input.label) && second!=text.npos &&
            Parse(text.substr(0,second),input.field) && input.field &&
            Parse(text.substr(second+1),input.ordinate) && input.ordinate;
    }
    if (kind == "entity")
        return Parse(text.substr(0, sep), input.entity.value) && input.entity.IsValid() &&
               Parse(text.substr(sep + 1), input.field) && input.field != 0;
    const auto dot=kind.find('.');
    const auto direction=kind.substr(0,dot);
    if (direction!="in" && direction!="out" && direction!="near") return false;
    input.source=direction=="in" ? Source::In : direction=="out"?Source::Out:Source::Near;
    if (dot!=kind.npos) {
        const auto op=kind.substr(dot+1);
        if (op=="count") input.aggregate=Aggregate::Count;
        else if (op=="mean" && typed_model) input.aggregate=Aggregate::Mean;
        else if (op=="min") input.aggregate=Aggregate::Min;
        else if (op=="max") input.aggregate=Aggregate::Max;
        else if (op=="any") input.aggregate=Aggregate::Any;
        else if (op=="all") input.aggregate=Aggregate::All;
        else if (direction=="near" && op=="nearest") input.aggregate=Aggregate::Nearest;
        else if (direction=="near" && op=="distance" && typed_model) input.aggregate=Aggregate::Distance;
        else if (op!="sum") return false;
    }
    input.label = text.substr(sep + 1);
    return input.label.find_first_not_of(" \r\n\t") != input.label.npos &&
           Parse(text.substr(0, sep), input.field) && input.field != 0;
}
} // namespace

bool ModelVersion::Read(const Value& value) {
    ordinal=0;
    tag.clear();
    if (const auto* name=std::get_if<std::string>(&value.data)) {
        if (name->empty() || name->size()>64 ||
            name->find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-+")!=name->npos)
            return false;
        if (name->find_first_not_of("0123456789")==name->npos)
            return Parse(*name,ordinal) && ordinal>0 && std::to_string(ordinal)==*name;
        tag=*name;
        return true;
    }
    return Number(value,ordinal) && ordinal>0;
}

std::string ModelVersion::Label() const {
    return tag.empty() ? std::to_string(ordinal) : tag;
}

Value ModelVersion::ToValue() const {
    return tag.empty() ? Decimal(ordinal) : Value(tag);
}

std::optional<int> ModelVersion::CompareRelease(const ModelVersion& other) const {
    if (*this==other) return 0;
    if (tag.empty() && other.tag.empty()) return ordinal>other.ordinal ? 1 : -1;
    if (tag.empty() || other.tag.empty()) return std::nullopt;
    struct Release {
        std::array<u64,3> fields{};
        std::vector<std::string_view> suffix;
    };
    const auto numeric=[](std::string_view value) {
        return !value.empty() && value.find_first_not_of("0123456789")==value.npos;
    };
    const auto parse=[&](std::string_view text,Release& result) {
        const auto plus=text.find('+');
        if (plus!=text.npos && (plus+1==text.size() || text.find('+',plus+1)!=text.npos)) return false;
        text=text.substr(0,plus);
        const auto dash=text.find('-');
        if (dash!=text.npos) {
            auto pre=text.substr(dash+1);
            while (true) {
                const auto dot=pre.find('.');
                const auto part=pre.substr(0,dot);
                if (part.empty() || (numeric(part) && part.size()>1 && part.front()=='0') ||
                    part.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-")!=part.npos) return false;
                result.suffix.push_back(part);
                if (dot==pre.npos) break;
                pre.remove_prefix(dot+1);
            }
            text=text.substr(0,dash);
        }
        for (std::size_t i=0;i<3;++i) {
            const auto dot=text.find('.');
            const auto part=text.substr(0,dot);
            if (!numeric(part) || (part.size()>1 && part.front()=='0') || !Parse(part,result.fields[i]) ||
                ((dot==text.npos)!=(i==2))) return false;
            if (dot!=text.npos) text.remove_prefix(dot+1);
        }
        return true;
    };
    Release left,right;
    if (!parse(tag,left) || !parse(other.tag,right)) return std::nullopt;
    if (left.fields!=right.fields) return left.fields>right.fields ? 1 : -1;
    if (left.suffix.empty()!=right.suffix.empty()) return left.suffix.empty() ? 1 : -1;
    for (std::size_t i=0;i<(std::min)(left.suffix.size(),right.suffix.size());++i) {
        const auto a=left.suffix[i],b=right.suffix[i];
        if (a==b) continue;
        const bool an=numeric(a),bn=numeric(b);
        if (an!=bn) return an ? -1 : 1;
        if (an && a.size()!=b.size()) return a.size()>b.size() ? 1 : -1;
        return a>b ? 1 : -1;
    }
    if (left.suffix.size()==right.suffix.size()) return 0;
    return left.suffix.size()>right.suffix.size() ? 1 : -1;
}

struct Program {
    std::vector<Model> models;
    std::vector<std::string> ids;
    std::vector<Binding> bindings;
    std::vector<Group> groups;
    std::vector<Layer> layers;
    std::map<std::string,std::size_t> layer_ids;
    std::map<std::string,spatial::Neighborhood> neighborhoods;
    std::vector<std::size_t> order;
    std::map<Target, std::string> writers;
    bool uses_relations{};
    bool action{};
    bool uses_target{};
    bool uses_argument{};
    std::set<std::string> named_arguments;
    bool dynamic{};
};

bool UsesTarget(const Program& program) noexcept {return program.uses_target;}
bool UsesArgument(const Program& program) noexcept {return program.uses_argument;}
const std::set<std::string>& NamedArguments(const Program& program) noexcept {return program.named_arguments;}

bool CompileScalar(const Value& definition,ScalarCall& call,std::string& content_id,std::string& error) {
    auto model=std::make_shared<Model>();
    if (!Compile(definition,*model,content_id,error)) return false;
    call=[model=std::move(model)](const Value::Array& arguments,Value& result,std::string& diagnostic) {
        if (arguments.size()!=model->arity) return Fail(diagnostic,"模型的输入数量与公开端口不符");
        std::vector<Scalar> values(arguments.size());
        for (std::size_t i=0;i<arguments.size();++i)
            if (!typed::FromJson(arguments[i],values[i]))
                return Fail(diagnostic,"端口「"+std::get<std::string>(model->ports[i].data)+"」的类型或数值无效");
        Scalar answer;
        Runner runner;
        if (!Compute(*model,values,runner,answer,diagnostic)) return false;
        result=typed::ToJson(answer);
        return true;
    };
    return true;
}

bool Calculate(const Value& definition,const Value& arguments,Value& result,std::string& content_id,std::string& error) {
    ScalarCall run;
    if (!CompileScalar(definition,run,content_id,error)) return false;
    const auto* ports=Rows(definition,"inputs");
    const auto* named=std::get_if<Value::Object>(&arguments.data);
    if (!ports || !named || ports->size()!=named->size())
        return Fail(error,"请为每个输入端口提供一个参数");
    Value::Array values;
    for (const auto& slot:*ports) {
        const auto& key=std::get<std::string>(slot.data);
        const auto* value=Member(arguments,key);
        if (!value) return Fail(error,"缺少端口 "+key);
        values.push_back(*value);
    }
    return run(values,result,error);
}

bool CheckModel(const Value& model, std::string& content_id, std::string& error) {
    error.clear();
    Model compiled;
    std::string id;
    if (!Compile(model, compiled, id, error)) return false;
    content_id = std::move(id);
    return true;
}

const std::vector<std::string>& ModelIds(const Program& program) noexcept {
    return program.ids;
}

namespace {
bool BindLayers(const Value::Array& layers,const std::map<ModelKey,std::size_t>& keys,
                Program& program,std::string& error) {
    using Axis=Layer::Axis;
    static const std::map<std::string,Axis> axes{
        {"u",Axis::U},{"v",Axis::V},{"x",Axis::X},{"y",Axis::Y},{"z",Axis::Z},
        {"latitude",Axis::Latitude},{"longitude",Axis::Longitude},{"radius",Axis::Radius},{"time",Axis::Time}
    };
    if (layers.empty() || layers.size()>64) return Fail(error,"连续场需要 1–64 个图层");
    for (const auto& row:layers) {
        Layer layer;
        layer.id=Text(row,"id");
        const auto* members=std::get_if<Value::Object>(&row.data);
        if (!members || !Identifier(layer.id) || !program.layer_ids.emplace(layer.id,program.layers.size()).second)
            return Fail(error,"图层标识无效或重复 "+layer.id);
        std::size_t required=0;
        for (const auto* key:{"id","title","unit","projection","radius","low","high","model","version","inputs"}) {
            if (!Member(row,key)) return Fail(error,"图层缺少必要字段 "+std::string(key));
            ++required;
        }
        for (const auto* key:{"regions","raster"}) if (Member(row,key)) ++required;
        if (members->size()!=required) return Fail(error,"图层含未定义字段 "+layer.id);
        const auto prefix="图层「"+layer.id+"」";
        layer.projection=Text(row,"projection");
        const auto title=Text(row,"title"),unit=Text(row,"unit");
        Scalar low,high;
        if ((layer.projection!="sphere" && layer.projection!="plane" && layer.projection!="torus" &&
             layer.projection!="poincare") || !Positive(row,"radius",layer.radius) || layer.radius>typed::exact ||
            title.empty() || !core::ValidUtf8(title,96) || !core::ValidUtf8(unit,24) ||
            !std::holds_alternative<std::string>(Member(row,"unit")->data) ||
            !typed::FromJson(*Member(row,"low"),low) || !typed::FromJson(*Member(row,"high"),high) ||
            !low.IsNumeric() || !high.IsNumeric() || typed::Real(low)>=typed::Real(high))
            return Fail(error,prefix+"请提供投影方式、正半径、显示范围、名称和单位");
        ModelKey key{std::string(Text(row,"model")),ModelVersion{}};
        if (!key.second.Read(*Member(row,"version")) || !keys.contains(key))
            return Fail(error,prefix+"找不到图层计算模型版本");
        layer.model=keys.at(key);
        const auto& model=program.models[layer.model];
        const auto* args=Rows(row,"inputs");
        if (!model.formula || !args || args->size()!=model.arity)
            return Fail(error,prefix+"请选用混合类型模型，并为每个参数选择输入");
        Value::Object summary;
        for (const auto* name:{"id","title","projection","radius","unit","low","high"})
            summary.emplace_back(name,*Member(row,name));
        if (const auto* raster=Member(row,"raster")) {
            auto grid=std::make_shared<RasterField>();
            if (!grid->Load(*raster,layer.projection,summary,error)) {error=prefix+error;return false;}
            layer.raster=std::move(grid);
        }
        if (!layer.regions.Configure(row,layer.projection,layer.radius,layer.required,layer.objects,error)) {error=prefix+error;return false;}
        std::string identity;
        if (core::CanonicalJsonSha256Hex(row,identity)!=core::JsonError::NONE) return Fail(error,prefix+"无法读取图层定义");
        layer.population_inputs=layer.regions.Population();
        summary.emplace_back("population_inputs",Value(layer.population_inputs));
        summary.emplace_back("content_id",Value(program.ids[layer.model]));
        summary.emplace_back("layer_id",Value(identity));
        layer.descriptor=Value(std::move(summary));
        for (const auto& raw:*args) {
            const auto* text=std::get_if<std::string>(&raw.data);
            if (!text || text->empty()) return Fail(error,prefix+"参数需要输入名称");
            auto& port=layer.ports.emplace_back();
            if (const auto it=axes.find(*text);it!=axes.end()) {
                port.axis=it->second;
                if ((port.axis==Axis::Latitude || port.axis==Axis::Longitude) && layer.projection!="sphere")
                    return Fail(error,prefix+"经纬度仅可用于球面");
            } else if (*text=="raster") {
                if (!layer.raster) return Fail(error,prefix+"读取 raster 需要提供栅格");
                port.axis=Axis::Raster;
            } else if (text->starts_with("layer:")) {
                port.axis=Axis::LayerValue;
                port.input.label=text->substr(6);
            } else {
                auto& input=port.input;
                if (!ReadInput(*text,{},true,input)) return Fail(error,prefix+"未知的参数 "+*text);
                if (input.source==Source::Field && input.entity.IsValid()) {
                    port.axis=Axis::Object;
                    layer.required.insert(input.field);
                    layer.objects.insert(input.entity.value);
                } else if (input.source==Source::Time) port.axis=Axis::Time;
                else if (input.source==Source::Constant) port.axis=Axis::Constant;
                else return Fail(error,prefix+"连续场只能读取坐标、时间、常量、对象属性或其他图层");
            }
        }
        if (layer.raster && std::none_of(layer.ports.begin(),layer.ports.end(),[](const auto& p){return p.axis==Axis::Raster;}))
            return Fail(error,prefix+"栅格需要连接到 raster 输入口");
        program.layers.push_back(std::move(layer));
    }
    std::vector<std::size_t> depth(program.layers.size());
    std::vector<std::set<std::size_t>> downstream(program.layers.size());
    for (std::size_t i=0;i<program.layers.size();++i) {
        auto& layer=program.layers[i];
        for (auto& port:layer.ports) if (port.axis==Axis::LayerValue) {
            const auto dep=program.layer_ids.find(port.input.label);
            if (dep==program.layer_ids.end()) return Fail(error,"缺少上游图层 "+port.input.label);
            port.input.dependency=dep->second;
            const auto& upstream=program.layers[dep->second];
            if (upstream.projection!=layer.projection || upstream.radius!=layer.radius)
                return Fail(error,"相连图层必须共用投影与半径 "+layer.id);
            if (downstream[dep->second].insert(i).second) ++depth[i];
        }
    }
    std::vector<std::size_t> ready;
    for (std::size_t i=0;i<depth.size();++i) if (!depth[i]) ready.push_back(i);
    for (std::size_t i=0;i<ready.size();++i) {
        auto& layer=program.layers[ready[i]];
        std::set<std::size_t> needed{ready[i]};
        for (const auto& port:layer.ports) if (port.axis==Axis::LayerValue) {
            const auto& parent=program.layers[port.input.dependency];
            needed.insert(parent.order.begin(),parent.order.end());
            layer.required.insert(parent.required.begin(),parent.required.end());
            layer.objects.insert(parent.objects.begin(),parent.objects.end());
            layer.population_inputs=layer.population_inputs || parent.population_inputs;
            layer.upstream_ids.insert(parent.id);
            layer.upstream_ids.insert(parent.upstream_ids.begin(),parent.upstream_ids.end());
        }
        for (const auto next:ready) if (needed.contains(next)) layer.order.push_back(next);
        for (const auto dst:downstream[ready[i]]) if (--depth[dst]==0) ready.push_back(dst);
    }
    if (ready.size()!=program.layers.size()) return Fail(error,"连续场图层存在循环依赖");
    for (auto& layer:program.layers) {
        auto& metadata=std::get<Value::Object>(layer.descriptor.data);
        for (auto& [name,flag]:metadata) if (name=="population_inputs") flag=Value(layer.population_inputs);
        metadata.emplace_back("max_samples",Decimal((std::min<std::size_t>)(4096,262144/layer.order.size())));
        metadata.emplace_back("max_budget",Decimal((std::min<std::size_t>)(16384,262144/layer.order.size())));
        metadata.emplace_back("max_pixels",Decimal((std::min<std::size_t>)(65536,262144/layer.order.size())));
        metadata.emplace_back("max_size",Decimal(layer.order.size()>16 ? 64 : 128));
    }
    return true;
}

bool BindInput(Program& program,const Binding& binding,std::string_view text,bool typed_model,Input& input) {
    if (text=="revision") {
        input.source=Source::Time;
        input.component="revision";
    } else if (text=="self_id") {
        input.source=Source::Constant;
        input.component="self_id";
        if (binding.target.first.IsValid()) {
            if (binding.target.first.value>static_cast<u64>(typed::exact)) return false;
            input.constant=Scalar(static_cast<i64>(binding.target.first.value));
        } else if (binding.context==Context::Actor) input.context=Context::ActorId;
        else if (binding.context==Context::Target) input.context=Context::TargetId;
        else return false;
    } else if (program.action && text.starts_with("argument:")) {
        input.source=Source::Constant;
        input.context=Context::Argument;
        input.label=std::string(text.substr(9));
        if (input.label.empty() || input.label.find_first_of(" \r\n\t:")!=input.label.npos ||
            !core::ValidUtf8(input.label,64)) return false;
        program.named_arguments.insert(input.label);
    } else if (program.action && (text=="argument" || text=="actor_id" || text=="target_id")) {
        input.source=Source::Constant;
        input.context=text=="argument" ? Context::Argument : text=="actor_id" ? Context::ActorId : Context::TargetId;
        if (input.context==Context::Argument) program.uses_argument=true;
    } else if (program.action && (text.starts_with("actor:") || text.starts_with("target:"))) {
        const bool actor=text.starts_with("actor:");
        input.context=actor ? Context::Actor : Context::Target;
        if (!Parse(text.substr(actor ? 6u : 7u),input.field) || input.field==0) return false;
    } else {
        if (!ReadInput(text,binding.target.first,typed_model,input)) return false;
        if (input.source==Source::Near) {
            const auto space=program.neighborhoods.find(input.label);
            if (space==program.neighborhoods.end()) return false;
            input.space=&space->second;
        }
        if ((input.field || input.source==Source::In || input.source==Source::Out) && !input.entity.IsValid())
            input.context=binding.context;
    }
    if (input.context==Context::Target || input.context==Context::TargetId) program.uses_target=true;
    if (input.context!=Context::Fixed) program.dynamic=true;
    return true;
}

bool BindParticipants(const Program& program,const std::map<ModelKey,std::size_t>& models,
                      const Value& declaration,Binding& binding,std::set<std::size_t>& used,std::string& error) {
    if (!Member(declaration,"participants")) return true;
    const auto* entries=Rows(declaration,"participants");
    if (!entries || entries->empty() || entries->size()>16) return Fail(error,"每项计算可以设置 1–16 个协作模型");
    const auto& active=program.models[binding.model];
    std::map<std::string,std::size_t> slots;
    for (std::size_t index=0;index<active.ports.size();++index)
        slots.emplace(std::get<std::string>(active.ports[index].data),index);
    std::set<std::string> labels;
    for (const auto& spec:*entries) {
        auto& peer=binding.participants.emplace_back();
        peer.id=Text(spec,"id");
        ModelKey key{std::string(Text(spec,"model")),ModelVersion{}};
        const auto* version=Member(spec,"version");
        if (!Identifier(peer.id) || !labels.insert(peer.id).second || !version || !key.second.Read(*version) ||
            !models.contains(key)) return Fail(error,"协作模型需要唯一标识和可用的模型版本");
        peer.model=models.at(key);
        used.insert(peer.model);
        const auto& model=program.models[peer.model];
        const auto role=Text(spec,"role");
        const auto reject=[&](std::string reason){return Fail(error,"协作模型「"+peer.id+"」"+reason);};
        using Role=Participant::Role;
        if (role=="select") peer.role=Role::Select;
        else if (role=="compare") peer.role=Role::Compare;
        else if (role=="require") peer.role=Role::Require;
        else return reject("需要 select、compare 或 require");
        for (const auto& [name,value]:std::get<Value::Object>(spec.data)) {
            if (name=="id" || name=="role" || name=="model" || name=="version" || name=="inputs" || name=="when") continue;
            if (peer.role!=Role::Compare) return reject("不支持 "+name);
            if (name=="required") {
                if (!core::common_detail::ReadBool(spec,name,peer.required)) return reject("required 需要开关值");
            } else if (name=="absolute" || name=="relative") {
                const auto* numeric=std::get_if<core::Decimal>(&value.data);
                double amount{};
                if (!numeric || !Parse(std::string_view(numeric->text),amount) || !std::isfinite(amount) || amount<0 ||
                    (name=="relative" && amount>=1)) return reject("绝对误差应非负，相对误差应非负且小于 1");
                (name=="absolute"?peer.absolute:peer.relative)=amount;
            } else return reject("不认识 "+name);
        }
        if (peer.role==Role::Select && !Member(spec,"when")) return reject("需要明确的启用条件 when");
        if (Member(spec,"when")) {
            std::string reason;
            peer.condition=Text(spec,"when");
            if (!peer.when.emplace().Compile(peer.condition,slots,reason)) return reject("条件表达式无效 "+reason);
        }
        const auto* mapping=Member(spec,"inputs");
        const auto* fields=mapping?std::get_if<Value::Object>(&mapping->data):nullptr;
        if (mapping && !fields) return reject("请按端口名指定输入来源");
        if (fields) for (const auto& [name,_]:*fields)
            if (std::find(model.ports.begin(),model.ports.end(),Value(name))==model.ports.end())
                return reject("未知的端口 "+name);
        for (std::size_t index=0;index<model.ports.size();++index) {
            const auto& name=std::get<std::string>(model.ports[index].data);
            const auto source=mapping && Member(*mapping,name)?std::string(Text(*mapping,name)):name;
            const bool result=source=="$result";
            if ((result && peer.role!=Role::Require) || (!result && !slots.contains(source)))
                return reject("找不到输入 "+source+"，只有判定模型可读取 $result");
            peer.ports.push_back(result?Participant::output:slots.at(source));
            if (active.contract && model.contract) {
                const auto& port=result?active.contract->output:active.contract->inputs[slots.at(source)];
                std::string reason;
                if (!model.contract->inputs[index].Allows(port,reason)) return reject("端口 "+name+" · "+reason);
            }
        }
        if (peer.role==Role::Require) {
            if (std::find(peer.ports.begin(),peer.ports.end(),Participant::output)==peer.ports.end() ||
                (model.contract && model.contract->output.kind!="bool"))
                return reject("判定模型必须读取 $result 并返回开关值");
        } else if (active.contract) {
            if (!model.contract) return reject("需要与主模型使用同一语义和单位的输出契约");
            const auto& a=active.contract->output;
            const auto& b=model.contract->output;
            if (a.unit!=b.unit || a.semantic!=b.semantic) return reject("输出语义或单位不同");
            std::string reason;
            if (peer.role==Role::Select && !a.Allows(b,reason)) return reject("输出 · "+reason);
        }
    }
    return true;
}

bool Bind(const Value::Array& rows, const std::map<ModelKey, std::size_t>& models,
          Program& program, std::string& error) {
    std::map<std::string, std::size_t> ids;
    std::set<std::size_t> used;
    std::set<std::pair<Context,u32>> relative_writes;
    for (const auto& layer:program.layers) used.insert(layer.model);
    std::map<std::string,std::size_t> groups;
    for (const auto& row : rows) {
        Binding binding;
        binding.id = Text(row, "id");
        if (!Identifier(binding.id) || !ids.emplace(binding.id, program.bindings.size()).second)
            return Fail(error, "模型绑定字段无效或标识重复 " + binding.id);
        const auto prefix = "绑定「" + binding.id + "」";
        ModelKey key{std::string(Text(row,"model")),ModelVersion{}};
        auto& [entity, field] = binding.target;
        if (!Member(row,"version") || !key.second.Read(*Member(row,"version")) || !models.contains(key))
            return Fail(error, prefix + "找不到模型 " + key.first + " 的指定版本");
        binding.model = models.at(key);
        used.insert(binding.model);
        Evolution mode;
        if (!MethodFor(row,program.models[binding.model].formula.has_value(),mode,binding.accuracy,error)) return Fail(error,prefix+error);
        if (Member(row,"candidate") && !core::common_detail::ReadBool(row,"candidate",binding.candidate))
            return Fail(error,prefix+"candidate 应为开关");
        if (binding.candidate && (mode.method!=Method::Assign || Member(row,"adaptation")))
            return Fail(error,prefix+"候选结果只在当次计算中使用，持续状态需要单独写入");
        binding.group=program.groups.size();
        if (mode.method!=Method::Assign) {
            const auto [it,added]=groups.emplace(mode.name,binding.group);
            binding.group=it->second;
            if (!added && program.groups[binding.group].evolution!=mode)
                return Fail(error,prefix+"求解组「"+mode.name+"」需要采用相同的算法、时间、松弛因子与计算预算");
        }
        if (binding.group==program.groups.size()) program.groups.push_back(Group{mode,{}});
        auto& members=program.groups[binding.group].members;
        binding.component=members.size();
        members.push_back(program.bindings.size());
        const auto* destination=Member(row,"entity");
        const auto* property=Member(row,"field");
        if (!destination || !property || !Number(*property,field) || !field)
            return Fail(error,prefix+"需要输出对象和属性编号");
        const auto& role=Text(row,"entity");
        if (program.action && (role=="actor" || role=="target")) {
            binding.context=role=="actor" ? Context::Actor : Context::Target;
            if (binding.context==Context::Target) program.uses_target=true;
            program.dynamic=true;
            if (!binding.candidate && !relative_writes.emplace(binding.context,field).second)
                return Fail(error,prefix+"同一个行动角色的属性有多个写入者");
        } else {
            if (!Number(*destination,entity.value) || !entity.IsValid())
                return Fail(error,prefix+"需要固定对象编号或行动中的 actor、target");
            if (!binding.candidate) {
                const auto [writer,unique]=program.writers.emplace(binding.target,binding.id);
                if (!unique) return Fail(error,prefix+"与「"+writer->second+"」同时写入同一属性，请先生成候选值再合成");
            }
        }
        if (const auto* config=Member(row,"adaptation")) {
            auto& layer=binding.adaptation.emplace();
            const auto& impl=program.models[binding.model];
            if (!impl.formula || mode.method!=Method::Assign)
                return Fail(error,prefix+"校准接在独立的数值模型输出上，请将联立求解的结果作为下游输入");
            if (!layer.Configure(*config,impl.ports,field,error)) return Fail(error,prefix+error);
            for (const auto target:layer.Writes()) {
                const bool inserted=binding.context==Context::Fixed?
                    program.writers.emplace(Target{entity,target},binding.id).second:
                    relative_writes.emplace(binding.context,target).second;
                if (!inserted) return Fail(error,prefix+"校准状态和其他写入者冲突 "+std::to_string(target));
            }
        }
        const auto* inputs = Rows(row, "inputs");
        if (!inputs || inputs->size() != program.models[binding.model].arity)
            return Fail(error, prefix + "输入个数与模型参数不一致");
        binding.sources=*inputs;
        for (const auto& value : *inputs) {
            auto& input = binding.inputs.emplace_back();
            const auto* text = std::get_if<std::string>(&value.data);
            if (!text || !BindInput(program,binding,*text,program.models[binding.model].formula.has_value(),input))
                return Fail(error, prefix + "第 " + std::to_string(binding.inputs.size()) + " 个输入引用无效");
            if (input.source==Source::Sampled) {
                const auto it=program.layer_ids.find(input.label);
                if (it==program.layer_ids.end()) return Fail(error,prefix+"缺少连续场 "+input.label);
                input.dependency=it->second;
            }
            if (input.source == Source::In || input.source == Source::Out) program.uses_relations = true;
        }
        if (Member(row,"guard")) {
            auto& guard=binding.guard.emplace();
            if (!BindInput(program,binding,Text(row,"guard"),true,guard) ||
                (guard.source!=Source::Field && guard.source!=Source::Result &&
                 !(guard.source==Source::Time && (guard.component=="entered" || guard.component=="changed")) &&
                 !((guard.source==Source::In || guard.source==Source::Out || guard.source==Source::Near) &&
                   (guard.aggregate==Aggregate::Any || guard.aggregate==Aggregate::All || guard.component=="active" ||
                    guard.component=="booked" || guard.component=="expiring"))))
                return Fail(error,prefix+"执行条件需要布尔属性、布尔结果或关系上的 any、all");
            if (guard.source==Source::In || guard.source==Source::Out) program.uses_relations=true;
        }
        if (!BindParticipants(program,models,row,binding,used,error)) return Fail(error,prefix+error);
        program.bindings.push_back(std::move(binding));
    }
    for (std::size_t i = 0; i < program.models.size(); ++i)
        if (!used.contains(i)) return Fail(error, "未使用的模型 " + program.models[i].key.first);

    // Dependencies between solving groups form a DAG. Only state references
    // inside one numerical group may feed back within the same instant.
    std::set<std::size_t> consumed;
    std::vector<std::set<std::size_t>> dependents(program.groups.size());
    std::vector<std::size_t> remaining(program.groups.size());
    for (auto& binding:program.bindings) {
        const auto& evolution=program.groups[binding.group].evolution;
        const auto prefix="绑定「"+binding.id+"」";
        for (std::size_t i=0;i<binding.inputs.size()+(binding.guard ? 1u : 0u);++i) {
            auto& input=i<binding.inputs.size() ? binding.inputs[i] : *binding.guard;
            if (input.source==Source::Instant && evolution.method!=Method::Integrate)
                return Fail(error,prefix+"仅积分组可使用连续时间");
            if (input.source!=Source::Result && input.source!=Source::State) continue;
            const auto ref=ids.find(input.label);
            if (ref==ids.end()) return Fail(error,prefix+"引用了不存在的计算 "+input.label);
            const auto& producer=program.bindings[ref->second];
            if (input.source==Source::State) {
                if (binding.group!=producer.group || evolution.method==Method::Assign)
                    return Fail(error,prefix+"求解状态只能引用同一组内的变量");
                input.dependency=producer.component;
                continue;
            }
            if (producer.group==binding.group)
                return Fail(error,prefix+"循环依赖。联立组内请读取 state，跨步反馈请读取对象属性");
            input.dependency=ref->second;
            consumed.insert(input.dependency);
            if (dependents[producer.group].insert(binding.group).second) ++remaining[binding.group];
        }
    }
    for (std::size_t i=0;i<program.bindings.size();++i)
        if (program.bindings[i].candidate && !consumed.contains(i))
            return Fail(error,"候选「"+program.bindings[i].id+"」没有接入结果或条件");
    for (std::size_t i=0;i<remaining.size();++i) if (!remaining[i]) program.order.push_back(i);
    for (std::size_t i=0;i<program.order.size();++i)
        for (const auto next:dependents[program.order[i]]) if (--remaining[next]==0) program.order.push_back(next);
    if (program.order.size()!=program.groups.size()) {
        error="同一步的结果存在循环依赖，无法计算";
        for (const auto& binding:program.bindings) if (remaining[binding.group]) error+=" "+binding.id;
        return false;
    }
    return true;
}
} // namespace

std::shared_ptr<const Program> Build(const Value& graph,std::string& error,bool action) {
    error.clear();
    const auto* models = Rows(graph, "models");
    const auto* bindings = Rows(graph, "bindings");
    const auto* layers=Rows(graph,"layers");
    const auto* spaces=Rows(graph,"neighborhoods");
    const auto* config=std::get_if<Value::Object>(&graph.data);
    if (!config || (Member(graph,"layers") && !layers) || (Member(graph,"neighborhoods") && !spaces) ||
        std::any_of(config->begin(),config->end(),[](const auto& item) {
            return item.first!="models" && item.first!="bindings" && item.first!="layers" && item.first!="neighborhoods";
        }) ||
        !models || models->empty() || models->size()>64 || !bindings || (bindings->empty() && !layers) ||
        bindings->size()>256) {
        error="计算图需要模型和对应的属性绑定或连续场";
        return {};
    }
    if (action && bindings->empty()) {
        error="行动计算需要至少一个输出";
        return {};
    }
    auto program = std::make_shared<Program>();
    program->action=action;
    std::map<ModelKey, std::size_t> keys;
    for (const auto& row : *models) {
        auto& model = program->models.emplace_back();
        if (!Compile(row, model, program->ids.emplace_back(), error)) {
            error = "模型「" + model.key.first + "」" + error;
            return {};
        }
        if (!keys.emplace(model.key, program->models.size() - 1).second) {
            error = "模型版本重复 " + model.key.first + "@" + model.key.second.Label();
            return {};
        }
    }
    if (spaces) {
        if (spaces->size()>64) {error="计算图最多支持 64 种空间邻域";return {};}
        for (const auto& row:*spaces) {
            spatial::Neighborhood spec;
            spec.id=Text(row,"id");
            if (!Identifier(spec.id) || program->neighborhoods.contains(spec.id)) {error="请指定不同的空间邻域标识";return {};}
            if (!spec.Read(row,error)) return {};
            const auto name=spec.id;
            program->neighborhoods.emplace(name,std::move(spec));
        }
    }
    if (layers && !BindLayers(*layers,keys,*program,error)) return {};
    if (!Bind(*bindings, keys, *program, error)) return {};
    return program;
}

namespace {
template<class Fn> bool VisitClockInputs(const Program& program,const Fn& accept) {
    const auto port=[&](const Input& input) {
        return input.source!=Source::Time || input.label.empty() || accept(input.label,std::string_view{});
    };
    for (const auto& group:program.groups) {
        const auto& timing=group.evolution.schedule;
        if (!timing.domain.empty() && !accept(timing.domain,timing.phase)) return false;
    }
    for (const auto& binding:program.bindings) {
        if (binding.guard && !port(*binding.guard)) return false;
        if (!std::all_of(binding.inputs.begin(),binding.inputs.end(),port)) return false;
    }
    for (const auto& layer:program.layers) for (const auto& item:layer.ports)
        if (!port(item.input)) return false;
    return true;
}
}

bool UsesTimeline(const Program& program) {
    return !VisitClockInputs(program,[](std::string_view,std::string_view){return false;});
}

bool CheckTimeline(const Program& program,const chronology::Timeline* timeline,std::string& error) {
    return VisitClockInputs(program,[&](std::string_view id,std::string_view phase) {
        if (timeline && timeline->Knows(id,phase)) return true;
        error="时间域或时段未定义 "+std::string(id)+(phase.empty()?"":" · "+std::string(phase));
        return false;
    });
}

Value::Array ExecutionOrder(const Program& program) {
    Value::Array rows;
    for (const auto id:program.order) {
        const auto& group=program.groups[id];
        const auto& mode=group.evolution;
        Value::Array entries;
        for (const auto index:group.members) {
            const auto& binding=program.bindings[index];
            Value::Array upstream;
            const auto add=[&](const Input& in) {
                if (in.source==Source::Near)
                    upstream.emplace_back(Value::Object{{"id",Value(in.label)},{"via",Value("neighborhood")}});
                if (in.source==Source::Result || in.source==Source::State || in.source==Source::Sampled)
                    upstream.emplace_back(Value::Object{{"id",Value(in.label)},{"via",Value(
                        in.source==Source::Result ? "result" : in.source==Source::State ? "state" : "sample")}});
            };
            for (const auto& input:binding.inputs) add(input);
            if (binding.guard) add(*binding.guard);
            for (const auto& peer:binding.participants)
                upstream.emplace_back(Value::Object{{"id",Value(peer.id)},{"content_id",Value(program.ids[peer.model])},
                    {"via",Value(peer.role==Participant::Role::Select?"select":peer.role==Participant::Role::Require?"require":"compare")}});
            entries.emplace_back(Value::Object{{"id",Value(binding.id)},{"content_id",Value(program.ids[binding.model])},
                {"dependencies",Value(std::move(upstream))},{"guarded",Value(binding.guard.has_value())},{"candidate",Value(binding.candidate)},{"adaptive",Value(binding.adaptation.has_value())}});
        }
        rows.emplace_back(Value::Object{{"group",Value(mode.name)},
            {"method",Value(mode.method==Method::Assign ? "assign" : mode.method==Method::Integrate ? (mode.max_step>0.?"dopri5":"rk4") : "fixed_point")},
            {"every",Decimal(mode.schedule.every)},{"offset",Decimal(mode.schedule.offset)},{"bindings",Value(std::move(entries))},
            {"domain",Value(mode.schedule.domain)},{"phase",Value(mode.schedule.phase)},{"event",Value(mode.schedule.event)}});
    }
    return rows;
}

bool ProvidesModel(const Program& program,const Value& need,std::string& issue) {
    const auto id=Text(need,"id");
    const auto version=Text(need,"version");
    const auto digest=Text(need,"content_id");
    const auto* requirements=Member(need,"contract");
    for (std::size_t i=0;i<program.models.size();++i) {
        const auto& model=program.models[i];
        if (model.key.first!=id && program.ids[i]!=id) continue;
        if (!digest.empty() && program.ids[i]!=digest) {issue="制品内容发生变化";continue;}
        if (!version.empty() && model.key.second.Label()!=version) {
            issue="计算模型版本不符";continue;
        }
        if (requirements) {
            ModelContract expected;
            if (!model.contract) {issue="该模型版本缺少端口契约";continue;}
            if (!expected.Read(*requirements,model.ports,issue) || !model.contract->Compatible(expected,issue)) continue;
        }
        return true;
    }
    return false;
}

bool ConnectPorts(const Program& program,const std::map<u32,PortContract>& fields,
                  const std::map<std::string,PortContract>& arguments,std::string& error) {
    for (const auto& binding:program.bindings) {
        const auto& model=program.models[binding.model];
        const auto& contract=model.contract;
        if (!contract) continue;
        const auto fail=[&](const std::string& port,const std::string& message) {
            return Fail(error,"绑定「"+binding.id+"」 · "+port+" · "+message);
        };
        std::string why;
        const auto& group=program.groups[binding.group];
        if (!binding.candidate && group.evolution.method!=Method::Integrate) {
            const auto at=fields.find(binding.target.second);
            if (at==fields.end()) return fail("输出","接收属性不可用");
            if (!at->second.Allows(contract->output,why)) return fail("输出",why);
        }
        for (std::size_t pos=0;pos<binding.inputs.size();++pos) {
            const auto& term=binding.inputs[pos];
            const auto& receiver=contract->inputs[pos];
            const auto& name=std::get<std::string>(model.ports[pos].data);
            const PortContract* producer=nullptr;
            if (term.source==Source::Result) {
                const auto& upstream=program.bindings[term.dependency];
                const auto& signature=program.models[upstream.model].contract;
                if (signature && !upstream.adaptation && program.groups[upstream.group].evolution.method==Method::Assign)
                    producer=&signature->output;
                else if (const auto found=fields.find(upstream.target.second);found!=fields.end())
                    producer=&found->second;
            } else if (term.source==Source::Field) {
                const auto it=fields.find(term.field);
                if (it!=fields.end()) producer=&it->second;
            } else if (term.source==Source::Constant) {
                if (term.context==Context::Argument) {
                    const auto it=arguments.find(term.label);
                    if (it!=arguments.end()) producer=&it->second;
                } else if (term.context==Context::Fixed && !receiver.Accept(term.constant,why)) return fail(name,why);
            }
            if (producer && !receiver.Allows(*producer,why)) return fail(name,why);
        }
    }
    return true;
}

bool CheckReferences(const Program& program, const std::map<u32, std::string>& fields,
                     const std::set<u64>& entities, std::string& error) {
    error.clear();
    for (const auto& [_,space]:program.neighborhoods) if (!space.References(fields,error)) return false;
    for (const auto& layer:program.layers)
        if (!layer.regions.References(fields,entities,error)) return false;
    for (const auto& layer:program.layers) for (const auto& port:layer.ports) {
        if (port.axis!=Layer::Axis::Object) continue;
        if (!entities.contains(port.input.entity.value) || !fields.contains(port.input.field))
            return Fail(error,"图层「"+layer.id+"」引用了不存在的对象或属性");
    }
    for (const auto& binding : program.bindings) {
        const bool typed_model = program.models[binding.model].formula.has_value();
        const auto check = [&](PersistentIdentity entity,u32 field,Context context,bool aggregate=false) {
            if (context==Context::Fixed && !entities.contains(entity.value))
                return Fail(error, "绑定「" + binding.id + "」找不到对象 " + std::to_string(entity.value));
            const auto it = fields.find(field);
            if (it == fields.end())
                return Fail(error, "绑定「" + binding.id + "」找不到属性 " + std::to_string(field));
            if (it->second == "int" || it->second == "bool") return true;
            if (typed_model && it->second == "real") return true;
            if (typed_model && it->second == "text") {
                if (aggregate) return Fail(error, "绑定「" + binding.id + "」不能对相邻对象的文本求和");
                return true;
            }
            return Fail(error, "绑定「" + binding.id + "」不支持属性 " + std::to_string(field) + " 的类型 " + it->second);
        };
        if (!check(binding.target.first,binding.target.second,binding.context)) return false;
        if (binding.adaptation && !binding.adaptation->References(fields,binding.target.second,error))
            return Fail(error,"绑定「"+binding.id+"」"+error);
        if (program.groups[binding.group].evolution.method!=Method::Assign && fields.at(binding.target.second)!="real")
            return Fail(error,"绑定「"+binding.id+"」的连续状态需要小数属性");
        if (binding.guard && binding.guard->source!=Source::Time) {
            const auto& cond=*binding.guard;
            const auto field=cond.source==Source::Result ? program.bindings[cond.dependency].target.second : cond.field;
            const bool relation_flag=(cond.source==Source::In || cond.source==Source::Out) && !cond.component.empty();
            if ((cond.source!=Source::Result && cond.context==Context::Fixed && !entities.contains(cond.entity.value)) ||
                (!relation_flag && (!fields.contains(field) || fields.at(field)!="bool")))
                return Fail(error,"绑定「"+binding.id+"」的执行条件必须是布尔值");
        }
        for (const auto& input : binding.inputs) {
            if (input.source==Source::Sampled) {
                for (auto fid:{input.field,input.ordinate}) {
                    const auto it=fields.find(fid);
                    if (it==fields.end() || (it->second!="int" && it->second!="real"))
                        return Fail(error,"读取连续场时需要两个数值坐标属性");
                }
                continue;
            }
            if (!input.attribute.empty()) continue;
            const bool aggregate = input.source==Source::In || input.source==Source::Out ||
                (input.source==Source::Near && input.aggregate!=Aggregate::Nearest);
            if (aggregate && (input.aggregate==Aggregate::Count || input.aggregate==Aggregate::Distance)) {
                if (!fields.contains(input.field)) return Fail(error,"关系计数的引用属性不存在");
                continue;
            }
            if (input.field && !check(input.entity,input.field,input.context,aggregate)) return false;
            if (aggregate && (input.aggregate==Aggregate::Any || input.aggregate==Aggregate::All) &&
                fields.at(input.field)!="bool") return Fail(error,"关系上的 any、all 需要布尔属性");
            if (!typed_model && input.source == Source::Result) {
                const auto field = fields.find(program.bindings[input.dependency].target.second);
                if (field != fields.end() && field->second == "text")
                    return Fail(error, "绑定「" + binding.id + "」不能将文本结果传给 i32 计算");
            }
        }
    }
    return true;
}

namespace {
using Neighborhood = std::tuple<PersistentIdentity, Source, std::string_view>;
struct RelationMembers {
    using Id=kernel::PersistentIdentity;
    std::set<Id> active,pending;
    std::optional<u64> age,wait,remaining;
    std::vector<u64> facts,scheduled;
    void Include(Id member,u64 identity,const kernel::RelationFact& fact,kernel::WorldTime time) {
        const auto delta=[](kernel::WorldTime to,kernel::WorldTime from) {
            return static_cast<u64>(to)-static_cast<u64>(from);
        };
        if (fact.spec.begin>time) {
            pending.insert(member);
            scheduled.push_back(identity);
            const auto delay=delta(fact.spec.begin,time);
            if (!wait || *wait>delay) wait=delay;
        } else {
            active.insert(member);
            facts.push_back(identity);
            const auto elapsed=delta(time,fact.spec.begin);
            if (!age || *age<elapsed) age=elapsed;
            if (fact.spec.planned_end) {
                const auto span=delta(*fact.spec.planned_end,time);
                if (!remaining || *remaining>span) remaining=span;
            }
        }
    }

    bool Read(std::string_view name,bool mixed,Scalar& out,std::string& issue) const {
        if (name=="active" || name=="booked" || name=="expiring") {
            const bool answer=name=="active"?!active.empty():name=="booked"?!pending.empty():remaining.has_value();
            out=mixed?Scalar(answer):Scalar(static_cast<i64>(answer));
            return true;
        }
        std::optional<u64> result;
        if (name=="degree") result=active.size();
        else if (name=="pending") result=pending.size();
        else if (name=="age") result=age;
        else if (name=="remaining") result=remaining;
        else if (name=="wait") result=wait;
        if (!result) return Fail(issue,"关系缺少所需的有效期或预约，请设置对应的执行条件");
        if (*result>static_cast<u64>(typed::exact)) return Fail(issue,"关系时间超出模型的整数范围");
        out=Scalar(static_cast<i64>(*result));
        return true;
    }
};

using Neighbors = std::map<Neighborhood,RelationMembers>;

bool IndexRelations(const kernel::ActionSnapshot& snapshot, Neighbors& neighbors, std::string& error) {
    const auto* relations = snapshot.relations.Get();
    if (!relations) return Fail(error, "模型所需的关系视图不可用");
    for (const auto& [id, fact] : relations->facts) {
        const auto note = fact.spec.attributes.find(1);
        if (note == fact.spec.attributes.end()) continue;
        const auto* label = std::get_if<std::string>(&note->second.StorageValue());
        if (!label || !RelationTerm::Open(fact,snapshot.time))
            continue;
        PersistentIdentity from{}, to{};
        for (const auto& endpoint : fact.spec.endpoints) {
            if (endpoint.role_id == 1) from = endpoint.entity;
            if (endpoint.role_id == 2) to = endpoint.entity;
        }
        if (!from.IsValid() || !to.IsValid()) continue;
        neighbors[{from,Source::Out,*label}].Include(to,id.value,fact,snapshot.time);
        neighbors[{to,Source::In,*label}].Include(from,id.value,fact,snapshot.time);
    }
    return true;
}

bool Narrow(const Scalar& value, i32& result) {
    if (const auto* flag = std::get_if<bool>(&value.StorageValue())) {
        result = *flag ? 1 : 0;
        return true;
    }
    i64 integer{};
    if (!typed::Integer(value, integer) || !std::in_range<i32>(integer)) return false;
    result = static_cast<i32>(integer);
    return true;
}

bool ReadField(const kernel::ActionSnapshot& snapshot, PersistentIdentity entity, u32 field, bool typed_model,
               Scalar& value, std::string& error) {
    const auto property = snapshot.ReadField(entity, field);
    if (!property) return Fail(error, "找不到对象属性");
    if (typed_model) {
        if (!typed::Valid(*property)) return Fail(error, "属性数值越界、文本超长或类型不支持");
        value = *property;
    } else {
        i32 number{};
        if (std::holds_alternative<core::f64>(property->StorageValue()) || !Narrow(*property, number))
            return Fail(error, "属性不是布尔或有效的 i32 整数");
        value = Scalar(i64{number});
    }
    return true;
}

bool LocalTime(const Input& input,chronology::Moment* moment,Scalar& value,std::string& error) {
    const auto* stamp=moment?moment->Read(input.label):nullptr;
    if (!stamp) return Fail(error,"时间域未声明或超出刻度范围 "+input.label);
    const auto& part=input.component;
    if (part=="tick") value=Scalar(stamp->tick);
    else if (part=="cycle") value=Scalar(stamp->cycle);
    else if (part=="position") value=Scalar(stamp->position);
    else if (part=="period") value=Scalar(stamp->period);
    else if (part=="phase") value=Scalar(stamp->phase);
    else if (part=="ordinal") value=Scalar(stamp->ordinal);
    else if (part=="elapsed") value=Scalar(stamp->elapsed);
    else if (part=="length") value=Scalar(stamp->length);
    else if (part=="changed") value=Scalar(stamp->changed);
    else if (part=="entered") value=Scalar(stamp->entered);
    else if (part=="ratio") value=Scalar(static_cast<double>(stamp->position)/static_cast<double>(stamp->period));
    else if (part=="phase_ratio") value=Scalar(static_cast<double>(stamp->elapsed)/static_cast<double>(stamp->length));
    else return Fail(error,"未知的时钟读数 "+part);
    return true;
}


class SpatialReaders {
    struct Cursor {
        spatial::SpatialIndex index;
        PersistentIdentity id{};
        std::vector<spatial::Match> rows;
        std::vector<PersistentIdentity> members;
    };
    std::map<const spatial::Neighborhood*,Cursor> spaces_;
public:
    const Cursor* Read(const Input& input,const kernel::ActionSnapshot& snapshot,std::string& error) {
        if (!input.space) {error="输入缺少空间邻域";return nullptr;}
        auto [it,created]=spaces_.try_emplace(input.space);
        auto& slot=it->second;
        if (created && !slot.index.Build(*input.space,snapshot,error)) {
            spaces_.erase(it);
            return nullptr;
        }
        if (slot.id!=input.entity) {
            slot.id={};
            if (!slot.index.Find(snapshot,input.entity,slot.rows,error)) return nullptr;
            slot.members.clear();
            for (const auto& row:slot.rows) slot.members.push_back(PersistentIdentity{row.entity});
            slot.id=input.entity;
        }
        return &slot;
    }
};

bool AggregateEdges(const Input& input,const kernel::ActionSnapshot& snapshot,const RelationMembers& members,
                    bool typed_model,Scalar& value,std::string& error) {
    const auto* graph=snapshot.relations.Get();
    const auto* field=RelationField::Find(graph,{1,1},input.attribute);
    if (!field) return Fail(error,"关系属性未声明 "+input.attribute);
    const auto& ids=input.scheduled?members.scheduled:members.facts;
    const auto op=input.aggregate;
    const bool logical=op==Aggregate::Any || op==Aggregate::All;
    const bool latest=op==Aggregate::Latest;
    if (logical && field->kind!=kernel::PropertyValueKind::BOOLEAN)
        return Fail(error,"关系量词需要开关属性 "+input.attribute);
    if (!logical && !latest && op!=Aggregate::Count && field->kind!=kernel::PropertyValueKind::SIGNED_INTEGER &&
        field->kind!=kernel::PropertyValueKind::REAL)
        return Fail(error,"关系统计需要数值属性 "+input.attribute);
    i64 count=0;
    value=logical?Scalar(op==Aggregate::All):Scalar(i64{0});
    for (const auto identity:ids) {
        const auto found=graph->facts.find(kernel::RelationIdentity{identity});
        if (found==graph->facts.end() || found->second.spec.type.type_id!=1) continue;
        const auto& properties=found->second.spec.attributes;
        const auto item=properties.find(field->attribute_id);
        if (item==properties.end()) continue;
        const auto& scalar=item->second;
        ++count;
        if (op==Aggregate::Count) continue;
        if (latest) value=scalar;
        else if (logical) {
            const auto* flag=std::get_if<bool>(&scalar.StorageValue());
            if (!flag) return Fail(error,"关系属性无效 "+input.attribute);
            if (*flag==(op==Aggregate::Any)) {value=scalar;break;}
        } else if (op==Aggregate::Min || op==Aggregate::Max) {
            if (count==1 || (op==Aggregate::Min ? typed::Real(scalar)<typed::Real(value) :
                typed::Real(scalar)>typed::Real(value))) value=scalar;
        } else {
            Scalar combined;
            if (!typed::Binary("+",value,scalar,combined,error)) return false;
            value=combined;
        }
    }
    if (!count && (latest || op==Aggregate::Min || op==Aggregate::Max || op==Aggregate::Mean))
        return Fail(error,"当前关系没有可读取的 "+input.attribute);
    if (op==Aggregate::Count) value=Scalar(count);
    if (op==Aggregate::Mean) value=Scalar(typed::Real(value)/static_cast<double>(count));
    if (!typed_model) {
        i32 narrowed{};
        if (!Narrow(value,narrowed)) return Fail(error,"关系读数不能用于整数模型");
        value=Scalar(static_cast<i64>(narrowed));
    }
    return typed::Valid(value) || Fail(error,"关系读数超出计算范围");
}

bool AggregateMembers(const Input& input,const kernel::ActionSnapshot& snapshot,const auto& members,
                      bool typed_model,Scalar& value,std::string& error) {
    const auto op=input.aggregate;
    const auto count=static_cast<i64>(members.size());
    if (op==Aggregate::Count) {
        i64 present=0;
        for (const auto& entity:members) if (snapshot.ReadField(entity,input.field)) ++present;
        value=Scalar(present);
        return true;
    }
    const bool logical=op==Aggregate::All || op==Aggregate::Any;
    const bool extreme=op==Aggregate::Min || op==Aggregate::Max;
    if (!count && (extreme || op==Aggregate::Mean)) return Fail(error,"空邻域没有均值或极值");
    value=logical ? Scalar(op==Aggregate::All) : Scalar(i64{0});
    bool first=true;
    for (const auto& entity:members) {
        Scalar neighbor;
        if (!ReadField(snapshot,entity,input.field,logical || typed_model,neighbor,error)) return false;
        if (logical) {
            const auto* flag=std::get_if<bool>(&neighbor.StorageValue());
            if (!flag) return Fail(error,"邻域量词需要布尔属性");
            if (*flag==(op==Aggregate::Any)) {value=neighbor; break;}
            continue;
        }
        if (const auto* flag=std::get_if<bool>(&neighbor.StorageValue()))
            neighbor=Scalar(i64{*flag ? 1 : 0});
        if (!neighbor.IsNumeric()) return Fail(error,"邻域统计需要数字或布尔属性");
        if (extreme) {
            if (first || (op==Aggregate::Min ? typed::Real(neighbor)<typed::Real(value) :
                typed::Real(neighbor)>typed::Real(value))) value=neighbor;
            first=false;
        } else {
            Scalar sum;
            if (!typed::Binary("+",value,neighbor,sum,error)) return false;
            value=sum;
        }
    }
    if (op==Aggregate::Mean) value=Scalar(typed::Real(value)/static_cast<double>(count));
    return true;
}

bool Resolve(const Input& input, const kernel::ActionSnapshot& snapshot, const Neighbors& neighbors,
             const std::vector<Scalar>& results, bool typed_model, Scalar& value, std::string& error,
             chronology::Moment* moment=nullptr,SpatialReaders* spatial=nullptr) {
    switch (input.source) {
    case Source::Sampled: case Source::State: case Source::Instant: return Fail(error,"输入缺少计算上下文");
    case Source::Time:
        if (input.component=="revision") {
            if (snapshot.revision>static_cast<u64>(typed::exact)) return Fail(error,"世界修订超出精确整数范围");
            value=Scalar(static_cast<i64>(snapshot.revision));
            return true;
        }
        if (!input.label.empty()) return LocalTime(input,moment,value,error);
        value = Scalar(snapshot.time);
        return typed::Valid(value) || Fail(error, "时间超出精确整数范围");
    case Source::Constant: value = input.constant; return true;
    case Source::Result: value = results[input.dependency]; return true;
    case Source::Field: return ReadField(snapshot, input.entity, input.field, typed_model, value, error);
    case Source::In: case Source::Out: {
        const auto it=neighbors.find({input.entity,input.source,input.label});
        static const RelationMembers empty;
        const auto& members=it==neighbors.end()?empty:it->second;
        if (!input.attribute.empty()) return AggregateEdges(input,snapshot,members,typed_model,value,error);
        if (!input.component.empty()) return members.Read(input.component,typed_model,value,error);
        return AggregateMembers(input,snapshot,members.active,typed_model,value,error);
    }
    case Source::Near: {
        const auto* selection=spatial?spatial->Read(input,snapshot,error):nullptr;
        if (!selection) return false;
        if (input.aggregate==Aggregate::Nearest || input.aggregate==Aggregate::Distance) {
            if (selection->rows.empty()) return Fail(error,"空邻域没有最近对象");
            if (input.aggregate==Aggregate::Nearest)
                return ReadField(snapshot,selection->members.front(),input.field,typed_model,value,error);
            value=Scalar(selection->rows.front().distance);
            return true;
        }
        return AggregateMembers(input,snapshot,selection->members,typed_model,value,error);
    }
    }
    return false;
}

bool WriteValue(kernel::PropertyValueKind kind, const Scalar& result, bool typed_model, Scalar& out, std::string& error) {
    using Kind=kernel::PropertyValueKind;
    if (kind==Kind::BOOLEAN) {
        if (typed_model) {
            if (!std::holds_alternative<bool>(result.StorageValue())) return Fail(error, "布尔属性需要布尔结果");
            out = result;
        } else {
            const auto value = std::get<i64>(result.StorageValue());
            if (value != 0 && value != 1) return Fail(error, "布尔输出须为 0 或 1");
            out = Scalar(value != 0);
        }
    } else if (kind==Kind::SIGNED_INTEGER) {
        i64 value{};
        if (!typed::Integer(result, value)) return Fail(error, "整数属性需要精确整数结果");
        out = Scalar(value);
    } else if (typed_model && kind==Kind::REAL) {
        if (!result.IsNumeric()) return Fail(error, "实数属性需要数值结果");
        out = Scalar(typed::Real(result));
    } else if (typed_model && kind==Kind::TEXT) {
        if (!std::holds_alternative<std::string>(result.StorageValue())) return Fail(error, "文本属性需要文本结果");
        out = result;
    } else return Fail(error, "目标属性类型不支持");
    return true;
}

using Sample=std::vector<Scalar>;

bool Visible(const Layer& layer,const LayerAccess* access) {
    if (!access) return true;
    const auto covers=[](const auto& all,const auto& required) {
        return std::includes(all.begin(),all.end(),required.begin(),required.end());
    };
    return !(layer.population_inputs && access->objects) && covers(access->fields,layer.required) && (!access->objects || covers(*access->objects,layer.objects)) &&
        (!access->layers || (access->layers->contains(layer.id) && covers(*access->layers,layer.upstream_ids)));
}

struct Location {
    double u{},v{},x{},y{},z{},latitude{},longitude{};
};

bool Locate(const Layer& layer,double u,double v,Location& point) {
    if (!std::isfinite(u) || !std::isfinite(v)) return false;
    if (layer.projection=="sphere" || layer.projection=="torus") u-=std::floor(u);
    if (layer.projection=="torus") v-=std::floor(v);
    if (u<0 || u>1 || v<0 || v>1) return false;
    point.u=u;
    point.v=v;
    if (layer.projection=="sphere") {
        const auto lon=(2*u-1)*std::numbers::pi;
        const auto lat=(0.5-v)*std::numbers::pi;
        const auto ring=layer.radius*std::cos(lat);
        point.latitude=(0.5-v)*180000;
        point.longitude=(2*u-1)*180000;
        point.x=ring*std::cos(lon);
        point.y=layer.radius*std::sin(lat);
        point.z=ring*std::sin(lon);
    } else {
        if (layer.projection=="poincare" && std::hypot(2*u-1,1-2*v)>=1) return false;
        point.x=(2*u-1)*layer.radius;
        point.y=(1-2*v)*layer.radius;
        point.z=0;
    }
    return true;
}

// The program owns immutable expressions. A query owns scratch space and only
// prepares the transitive dependencies of the requested layer.
class FieldReader {
    const Program& program_;
    const Layer& layer_;
    Sample values_;
    std::vector<Sample> args_;
    std::vector<FieldRegions::Frame> regions_;
    core::i64 time_{};
public:
    FieldReader(const Program& program,std::size_t layer) :
        program_(program),layer_(program.layers.at(layer)),values_(program.layers.size()),args_(program.layers.size()),
        regions_(program.layers.size()) {}

    bool Prepare(const kernel::WorldSnapshot& snapshot,std::string& error,chronology::Moment& moment) {
        time_=snapshot.time;
        for (const auto index:layer_.order) {
            const auto& field=program_.layers[index];
            if (!regions_[index].Prepare(field.regions,snapshot,error)) return false;
            auto& args=args_[index];
            args.resize(field.ports.size());
            for (std::size_t i=0;i<args.size();++i) {
                const auto& port=field.ports[i];
                const auto& input=port.input;
                if (port.axis==Layer::Axis::Object) {
                    auto value=snapshot.ReadField(input.entity,input.field);
                    if (!value || !typed::Valid(*value)) return Fail(error,"图层「"+field.id+"」无法读取对象属性");
                    args[i]=std::move(*value);
                } else if (port.axis==Layer::Axis::Time) {
                    if (input.label.empty()) args[i]=Scalar(snapshot.time);
                    else if (!LocalTime(input,&moment,args[i],error)) return false;
                }
                else if (port.axis==Layer::Axis::Radius) args[i]=Scalar(field.radius);
                else if (port.axis==Layer::Axis::Constant) args[i]=input.constant;
                else continue;
                if (!typed::Valid(args[i])) return Fail(error,"图层「"+field.id+"」参数超出精度范围");
            }
        }
        return true;
    }

    bool Read(const Location& point,Scalar& result,std::string& error,Value::Array* trace=nullptr) {
        using Axis=Layer::Axis;
        for (const auto index:layer_.order) {
            const auto& layer=program_.layers[index];
            auto& args=args_[index];
            for (std::size_t i=0;i<args.size();++i) {
                const auto& port=layer.ports[i];
                switch (port.axis) {
                case Axis::Raster: args[i]=Scalar(layer.raster->Read(point.u,point.v,time_)); break;
                case Axis::U: args[i]=Scalar(point.u); break;
                case Axis::V: args[i]=Scalar(point.v); break;
                case Axis::X: args[i]=Scalar(point.x); break;
                case Axis::Y: args[i]=Scalar(point.y); break;
                case Axis::Z: args[i]=Scalar(point.z); break;
                case Axis::Latitude: args[i]=Scalar(point.latitude); break;
                case Axis::Longitude: args[i]=Scalar(point.longitude); break;
                case Axis::LayerValue: args[i]=values_[port.input.dependency]; break;
                case Axis::Time: case Axis::Radius: case Axis::Object: case Axis::Constant: break;
                }
            }
            if (!program_.models[layer.model].Formula(args,values_[index],error))
                return Fail(error,"图层「"+layer.id+"」"+error);
            if (!values_[index].IsNumeric() || !typed::Valid(values_[index]))
                return Fail(error,"图层「"+layer.id+"」需要有限的数值结果");
            const auto base=trace ? typed::ToJson(values_[index]) : Value{};
            Value::Array applied;
            if (!regions_[index].Apply(point.u,point.v,values_[index],error,trace ? &applied : nullptr)) return false;
            if (trace) trace->emplace_back(Value::Object{{"layer",Value(layer.id)},{"base",base},
                {"regions",Value(std::move(applied))},{"value",typed::ToJson(values_[index])}});
        }
        result=values_[layer_.order.back()];
        return true;
    }
};

struct Readers {
    SpatialReaders spatial;
    chronology::Moment moment;
    std::map<const Program*,std::map<std::size_t,std::unique_ptr<FieldReader>>> fields;
    Readers(const chronology::Timeline* timeline,i64 time):moment(timeline,time) {}
};

bool LocateEntity(const Layer& field,const kernel::WorldSnapshot& snapshot,PersistentIdentity identity,
                  u32 x_field,u32 y_field,Location& point,std::string& error) {
    const auto x=snapshot.ReadField(identity,x_field);
    const auto y=snapshot.ReadField(identity,y_field);
    if (!x || !y || !x->IsNumeric() || !y->IsNumeric() || !typed::Valid(*x) || !typed::Valid(*y))
        return Fail(error,"读取图层需要两个有效坐标");
    const bool spherical=field.projection=="sphere";
    const auto u=0.5+typed::Real(*x)/(spherical ? 360000.0 : 2*field.radius);
    const auto v=0.5-typed::Real(*y)/(spherical ? 180000.0 : 2*field.radius);
    if (!Locate(field,u,v,point)) return Fail(error,"对象坐标超出连续场范围 "+field.id);
    if (spherical) {
        point.latitude=typed::Real(*y);
        point.longitude=std::remainder(typed::Real(*x),360000.);
        if (point.longitude>=180000) point.longitude-=360000;
    }
    return true;
}

bool At(const Program& program,const kernel::WorldSnapshot& snapshot,Readers& samples,const Input& in,
        Scalar& result,std::string& error) {
    Location point;
    if (!LocateEntity(program.layers[in.dependency],snapshot,in.entity,in.field,in.ordinate,point,error)) return false;
    auto& reader=samples.fields[&program][in.dependency];
    if (!reader) {
        auto next=std::make_unique<FieldReader>(program,in.dependency);
        if (!next->Prepare(snapshot,error,samples.moment)) return false;
        reader=std::move(next);
    }
    return reader->Read(point,result,error);
}

bool ReadArguments(const Program& program,const Binding& binding,bool typed_model,const kernel::ActionSnapshot& snapshot,
                   const Neighbors& neighbors,Readers& samples,const Sample& results,Sample& args,std::string& error) {
    args.resize(binding.inputs.size());
    for (std::size_t i=0;i<args.size();++i) {
        const auto& input=binding.inputs[i];
        if (input.source==Source::Instant || input.source==Source::State) continue;
        if (input.source==Source::Sampled) {
            if (!At(program,snapshot,samples,input,args[i],error)) return Fail(error,"绑定「"+binding.id+"」"+error);
            continue;
        }
        if (!Resolve(input,snapshot,neighbors,results,typed_model,args[i],error,&samples.moment,&samples.spatial))
            return Fail(error,"绑定「"+binding.id+"」第 "+std::to_string(i+1)+" 个输入"+error);
    }
    return true;
}

bool Compute(const Model& model,Sample& args,Runner& runner,Scalar& result,std::string& error) {
    if (model.formula) return model.Formula(args,result,error);
    std::vector<i32> integers(args.size());
    for (std::size_t i=0;i<args.size();++i) {
        if (!Narrow(args[i],integers[i]))
            return Fail(error,"第 "+std::to_string(i+1)+" 个输入无法精确转换为 i32");
        args[i]=Scalar(i64{integers[i]});
    }
    if (model.contract && !model.contract->Accept(args,error)) return false;
    i32 output{};
    if (!runner.Run(model,integers,output,error)) return false;
    result=Scalar(i64{output});
    return !model.contract || model.contract->output.Accept(result,error);
}

struct Collaboration {
    struct Activity {
        u32 evaluations{},mismatches{};
        double deviation{};
        Scalar last{};
    };
    std::vector<Activity> items;
    u32 primary{};

    Value Describe(const Program& program,const Binding& binding) const {
        Value::Array peers;
        for (std::size_t i=0;i<items.size();++i) {
            const auto& peer=binding.participants[i];
            const auto& model=program.models[peer.model];
            const auto& stats=items[i];
            Value::Object fields{{"id",Value(peer.id)},{"model",Value(model.key.first)},{"version",model.key.second.ToValue()},
                {"role",Value(peer.role==Participant::Role::Select?"select":peer.role==Participant::Role::Require?"require":"compare")},
                {"content_id",Value(program.ids[peer.model])},{"evaluations",Decimal(stats.evaluations)}};
            if (peer.when) fields.emplace_back("when",Value(peer.condition));
            Value::Object mappings;
            for (std::size_t j=0;j<peer.ports.size();++j) {
                const auto& port=std::get<std::string>(model.ports[j].data);
                mappings.emplace_back(port,peer.ports[j]==Participant::output?Value("$result"):
                    program.models[binding.model].ports[peer.ports[j]]);
            }
            fields.emplace_back("inputs",Value(std::move(mappings)));
            if (stats.evaluations) {
                fields.emplace_back("value",typed::ToJson(stats.last));
                if (peer.role==Participant::Role::Compare) {
                    fields.emplace_back("mismatches",Decimal(stats.mismatches));
                    fields.emplace_back("absolute",typed::ToJson(Scalar(peer.absolute)));
                    fields.emplace_back("relative",typed::ToJson(Scalar(peer.relative)));
                    if (stats.last.IsNumeric()) fields.emplace_back("max_difference",typed::ToJson(Scalar(stats.deviation)));
                    fields.emplace_back("required",Value(peer.required));
                }
            }
            peers.emplace_back(std::move(fields));
        }
        return Value(Value::Object{{"primary_evaluations",Decimal(primary)},{"participants",Value(std::move(peers))}});
    }
};

bool Collaborate(const Program& program,const Binding& binding,Sample& args,Runner& runner,
                 Scalar& result,Collaboration& trace,std::string& error) {
    const auto& model=program.models[binding.model];
    if (binding.participants.empty()) return Compute(model,args,runner,result,error);
    trace.items.resize(binding.participants.size());
    if (model.contract && !model.contract->Accept(args,error)) return false;
    using Role=Participant::Role;
    std::array<bool,16> enabled{};
    std::optional<std::size_t> selected;
    for (std::size_t i=0;i<binding.participants.size();++i) {
        const auto& peer=binding.participants[i];
        bool on=true;
        if (peer.when) {
            Scalar value;
            if (!peer.when->Run(args,value,error)) return false;
            const auto* yes=std::get_if<bool>(&value.StorageValue());
            if (!yes) return Fail(error,"协作模型「"+peer.id+"」启用条件需要开关值");
            on=*yes;
        }
        enabled[i]=on;
        if (on && peer.role==Role::Select) {
            if (selected) return Fail(error,"执行模型选择冲突 · "+binding.participants[*selected].id+" 与 "+peer.id);
            selected=i;
        }
    }
    const auto run=[&](std::size_t index,Scalar& output) {
        const auto& partner=binding.participants[index];
        Sample inputs;
        inputs.reserve(partner.ports.size());
        for (const auto source:partner.ports)
            inputs.push_back(source==Participant::output?result:args[source]);
        if (!Compute(program.models[partner.model],inputs,runner,output,error)) {
            error="协作模型「"+partner.id+"」"+error;
            return false;
        }
        auto& stats=trace.items[index];
        ++stats.evaluations;
        stats.last=output;
        return true;
    };
    if (selected) {
        if (!run(*selected,result)) return false;
        if (model.contract && !model.contract->output.Accept(result,error)) return false;
    } else {
        if (!Compute(model,args,runner,result,error)) return false;
        ++trace.primary;
    }
    for (std::size_t i=0;i<binding.participants.size();++i) {
        const auto& peer=binding.participants[i];
        if (!enabled[i] || peer.role==Role::Select) continue;
        Scalar response;
        if (!run(i,response)) return false;
        if (peer.role==Role::Require) {
            const auto* decision=std::get_if<bool>(&response.StorageValue());
            if (!decision || !*decision) return Fail(error,"候选结果未满足「"+peer.id+"」");
        } else {
            bool matches=result==response;
            auto& stats=trace.items[i];
            if (result.IsNumeric() && response.IsNumeric()) {
                const auto a=typed::Real(result),b=typed::Real(response);
                const auto delta=std::abs(a-b);
                const auto bound=std::fma(peer.relative,(std::max)(std::abs(a),std::abs(b)),peer.absolute);
                if (!std::isfinite(delta) || !std::isfinite(bound)) return Fail(error,"对照误差超出数值范围");
                stats.deviation=(std::max)(stats.deviation,delta);
                matches=delta<=bound;
            } else if (result.Kind()!=response.Kind() || peer.relative>0. || peer.absolute>0.)
                return Fail(error,"对照模型「"+peer.id+"」需要同类型的结果，误差只适用于数值");
            if (!matches) {
                ++stats.mismatches;
                if (peer.required) return Fail(error,"「"+peer.id+"」对照结果不一致 · "+
                    typed::Display(result)+" 与 "+typed::Display(response));
            }
        }
    }
    return true;
}

struct Solution {
    std::vector<Collaboration> activities;
    std::vector<double> values;
    std::vector<Sample> initial_inputs;
    kernel::numerics::Report report{};
    u32 rounds{};
};

// Resolve every external input once at the action boundary. Intermediate
// solver states stay local and cannot be observed through entity fields.
bool Solve(const Program& program,std::span<const Binding> bindings,const Group& group,const kernel::ActionSnapshot& snapshot,
           const Neighbors& neighbors,Readers& samples,const Sample& results,Runner& runner,Solution& solution,std::string& error) {
    const auto& law=group.evolution;
    const auto count=group.members.size();
    const auto prefix="求解组「"+law.name+"」";
    std::vector<kernel::numerics::Tolerance> accuracy;
    accuracy.reserve(count);
    for (const auto index:group.members) accuracy.push_back(bindings[index].accuracy);
    const auto finished=[&](kernel::numerics::Status status) {
        using kernel::numerics::Status;
        solution.rounds=solution.report.accepted;
        if (status==Status::Finished) return true;
        if (!error.empty()) return false;
        if (status==Status::Exhausted) {
            if (law.method==Method::Equilibrium) return Fail(error,prefix+"未在 "+std::to_string(law.iterations)+
                " 轮内收敛，最大相对容差比 "+std::to_string(solution.report.ratio));
            return Fail(error,prefix+"未能在 "+std::to_string(law.iterations)+" 次尝试内覆盖整个积分区间");
        }
        if (status==Status::LostResolution) return Fail(error,prefix+"积分步长超出可表示的时间精度");
        return Fail(error,prefix+"无法在给定容差内求解，输入或计算结果不可用");
    };
    auto& state=solution.values;
    state.resize(count);
    solution.activities.resize(count);
    std::vector<Sample> ports(count);
    for (std::size_t i=0;i<count;++i) {
        const auto& binding=bindings[group.members[i]];
        const auto& [entity,field]=binding.target;
        const auto prior=snapshot.ReadField(entity,field);
        const auto* real=prior ? std::get_if<core::f64>(&prior->StorageValue()) : nullptr;
        if (!real || !typed::Valid(*prior)) return Fail(error,prefix+"状态「"+binding.id+"」需要有限小数");
        state[i]=*real;
        if (!ReadArguments(program,binding,true,snapshot,neighbors,samples,results,ports[i],error)) return false;
    }
    const auto evaluate=[&](double instant,std::span<const double> values,std::span<double> next) {
        for (std::size_t i=0;i<count;++i) {
            const auto& binding=bindings[group.members[i]];
            const auto& model=program.models[binding.model];
            auto& args=ports[i];
            for (std::size_t j=0;j<args.size();++j) {
                const auto& port=binding.inputs[j];
                if (port.source==Source::State) args[j]=Scalar(values[port.dependency]);
                else if (port.source==Source::Instant) args[j]=Scalar(instant);
                if (!typed::Valid(args[j])) return Fail(error,prefix+"输入超出数值范围 "+binding.id);
            }
            Scalar value;
            const bool evaluated=binding.participants.empty()?model.Formula(args,value,error):
                Collaborate(program,binding,args,runner,value,solution.activities[i],error);
            if (!evaluated) return Fail(error,prefix+binding.id+" "+error);
            if (!value.IsNumeric() || !typed::Valid(value)) return Fail(error,prefix+"需要数值输出 "+binding.id);
            next[i]=typed::Real(value);
        }
        if (solution.initial_inputs.empty()) solution.initial_inputs=ports;
        return true;
    };
    std::vector<double> next(count);
    if (law.method==Method::Integrate) {
        const auto dt=law.duration/law.iterations;
        const auto* local=law.schedule.domain.empty()?nullptr:samples.moment.Read(law.schedule.domain);
        const auto start=(static_cast<double>(local?local->tick:snapshot.time)-static_cast<double>(law.schedule.offset))/
                         static_cast<double>(law.schedule.every)*law.duration;
        if (law.max_step>0.) {
            const auto status=kernel::numerics::Integrate(state,start,law.duration,law.max_step,accuracy,
                law.iterations,evaluate,solution.report);
            return finished(status);
        }
        const auto derivative=[&](double instant,std::span<const double> values,std::span<const double>,
                                  std::span<double> derivatives) {
            if (!evaluate(instant,values,derivatives))
                derivatives.front()=std::numeric_limits<double>::quiet_NaN();
        };
        for (u32 sub=0;sub<law.iterations;++sub) {
            const auto t=start+dt*sub;
            if (!std::isfinite(t) || t+dt==t || !kernel::GenericRK4Solver::StepRK4(t,state,{},dt,derivative,next))
                return !error.empty() ? false : Fail(error,prefix+"积分失败或时长超出可表示的精度");
            state.swap(next);
            ++solution.rounds;
        }
        return true;
    }
    const auto accept=[](std::span<const double>) {return true;};
    const auto status=kernel::numerics::FixedPoint(state,accuracy,law.iterations,law.relaxation,evaluate,accept,solution.report);
    return finished(status);
}
namespace chart=driver::chart;

bool ReadCoordinate(const Value& row,std::string_view key,double& number) {
    Scalar parsed;
    const auto* raw=Member(row,key);
    if (!raw || !typed::FromJson(*raw,parsed) || !parsed.IsNumeric()) return false;
    number=typed::Real(parsed);
    return true;
}

void Measurement(Value::Object& target,const chart::Statistics& stats) {
    target.emplace_back("evaluations",Decimal(stats.evaluations));
    target.emplace_back("sampled_min",typed::ToJson(Scalar(stats.minimum)));
    target.emplace_back("sampled_max",typed::ToJson(Scalar(stats.maximum)));
    target.emplace_back("mean",typed::ToJson(Scalar(stats.mean)));
    target.emplace_back("deviation",typed::ToJson(Scalar(stats.Deviation())));
}

bool MeasureField(const Layer& field,FieldReader& reader,const Value& query,
                  Value::Object& out,std::string& error,const std::atomic_bool* cancelled) {
    const auto metric=chart::Geometry(field.projection);
    if (!metric) return Fail(error,"当前空间没有指定距离与面积的度量");
    const auto limit=262144/field.order.size();
    std::size_t processed{},reading_limit{};
    const auto evaluate=[&](chart::Point coordinate,double& number) {
        if (cancelled && cancelled->load()) return Fail(error,"量测已取消");
        Location point;
        if (!Locate(field,coordinate.u,coordinate.v,point)) return Fail(error,"采样超出了图层的定义域");
        Scalar value;
        if (!reader.Read(point,value,error)) return false;
        number=typed::Real(value);
        core::OperationProgress::Report("读取空间场",++processed,reading_limit);
        return true;
    };
    if (const auto* path=Rows(query,"path")) {
        u32 count{};
        if (!Record(query,{"layer","path","samples"}) || !Number(*Member(query,"samples"),count) ||
            path->size()<2 || path->size()>64 || count<2 || count>4096 || count>limit)
            return Fail(error,"路线需要 2–64 个途经点，采样数须在 2 至 "+std::to_string((std::min<std::size_t>)(4096,limit))+" 之间");
        std::vector<chart::Point> vertices;
        for (const auto& stop:*path) {
            chart::Point p;
            if (!Record(stop,{"u","v"}) || !ReadCoordinate(stop,"u",p.u) || !ReadCoordinate(stop,"v",p.v) ||
                !chart::Inside(*metric,p)) return Fail(error,"途经点须位于图层内，u、v 取值为 0 到 1");
            vertices.push_back(p);
        }
        reading_limit=count;
        chart::Traverse line;
        const auto status=line.Along(*metric,field.radius,vertices,count,evaluate);
        if (status==chart::Resolution::Ambiguous) return Fail(error,"相邻两点位于球体的正对面，请在其中间插入一个途经点");
        if (status==chart::Resolution::Empty) return Fail(error,"路线总长度为零，请选择不同的位置");
        if (status==chart::Resolution::Interrupted) return false;
        if (status!=chart::Resolution::Complete) return Fail(error,"路线长度超出了可区分的距离精度");
        Value::Array series,stations;
        for (const auto distance:line.stations) stations.push_back(typed::ToJson(Scalar(distance)));
        series.reserve(line.values.size());
        for (const auto& [p,distance,value]:line.values) {
            series.emplace_back(Value::Object{{"u",typed::ToJson(Scalar(p.u))},{"v",typed::ToJson(Scalar(p.v))},
                {"distance",typed::ToJson(Scalar(distance))},{"value",typed::ToJson(Scalar(value))}});
        }
        out.emplace_back("length",typed::ToJson(Scalar(line.length)));
        out.emplace_back("stations",Value(std::move(stations)));
        out.emplace_back("series",Value(std::move(series)));
        out.emplace_back("integral",typed::ToJson(Scalar(line.length*line.stats.mean)));
        Measurement(out,line.stats);
        return true;
    }
    const auto* area=Member(query,"area");
    chart::Rectangle box;
    if (!area || !Record(*area,{"left","right","top","bottom"}) ||
        !ReadCoordinate(*area,"left",box.left) || !ReadCoordinate(*area,"right",box.right) ||
        !ReadCoordinate(*area,"top",box.top) || !ReadCoordinate(*area,"bottom",box.bottom) ||
        !chart::Bounded(*metric,box))
        return Fail(error,"请选择投影范围内的矩形区域，四角均须在图层内且宽高均大于零");
    chart::Survey::Settings settings;
    const auto cap=(std::min<std::size_t>)(settings.budget,limit);
    settings.budget=cap;
    double low{},high{};
    if (!ReadCoordinate(field.descriptor,"low",low) || !ReadCoordinate(field.descriptor,"high",high))
        return Fail(error,"图层未定义数值范围");
    settings.tolerance=(high-low)/200;
    for (const auto& [key,raw]:std::get<Value::Object>(query.data)) {
        if (key=="layer" || key=="area") continue;
        if (key=="tolerance" && ReadCoordinate(query,key,settings.tolerance) && settings.tolerance>=0) continue;
        if (key=="budget" && Number(raw,settings.budget) && settings.budget>=5 && settings.budget<=cap) continue;
        if (key=="min_depth" && Number(raw,settings.min_depth)) continue;
        if (key=="max_depth" && Number(raw,settings.max_depth)) continue;
        return Fail(error,"区域量测参数「"+key+"」无效，容差须非负，采样预算范围为 5 至 "+std::to_string(cap));
    }
    if (!settings.min_depth || settings.max_depth>18 || settings.min_depth>settings.max_depth)
        return Fail(error,"细分深度应在 1 至 18 之间，且下限不能超过上限");
    reading_limit=settings.budget;
    chart::Survey survey;
    const auto status=survey.Integrate(*metric,field.radius,box,settings,evaluate);
    if (status==chart::Resolution::Interrupted) return false;
    if (status==chart::Resolution::Precision) return Fail(error,"区域或细分网格过小，超出了坐标精度");
    out.emplace_back("coverage",*area);
    out.emplace_back("area",typed::ToJson(Scalar(survey.area)));
    out.emplace_back("integral",typed::ToJson(Scalar(survey.area*survey.stats.mean)));
    out.emplace_back("resolution",Value(status==chart::Resolution::Budget?"budget":
        status==chart::Resolution::Depth?"depth":"tolerance"));
    out.emplace_back("depth",Decimal(survey.deepest));
    out.emplace_back("cells",Decimal(survey.cells));
    out.emplace_back("budget",Decimal(settings.budget));
    out.emplace_back("tolerance",typed::ToJson(Scalar(settings.tolerance)));
    out.emplace_back("variation",typed::ToJson(Scalar(survey.discrepancy)));
    out.emplace_back("unresolved_groups",Decimal(survey.unresolved));
    out.emplace_back("unresolved_area",typed::ToJson(Scalar(survey.unresolved_area)));
    Measurement(out,survey.stats);
    return true;
}

} // namespace

bool Probe::Matches(double actual) const {
    if (!std::isfinite(actual)) return false;
    const auto difference=actual-expected;
    if (op=="eq") return std::abs(difference)<=tolerance;
    if (op=="ne") return std::abs(difference)>tolerance;
    if (op=="lt") return difference<-tolerance;
    if (op=="lte") return difference<=tolerance;
    if (op=="gt") return difference>tolerance;
    return op=="gte" && difference>=-tolerance;
}

Value ProbeSchema(const Value& identifier) {
    const auto object=[](Value::Object properties,Value::Array required) {
        return Value(Value::Object{{"type",Value("object")},{"properties",Value(std::move(properties))},
            {"required",Value(std::move(required))},{"additionalProperties",Value(false)}});
    };
    const auto number=Value(Value::Object{{"type",Value("number")}});
    const auto at=Value(Value::Object{{"anyOf",Value(Value::Array{
        object({{"u",number},{"v",number}},{Value("u"),Value("v")}),
        object({{"entity_id",identifier},{"x_field",identifier},{"y_field",identifier}},
            {Value("entity_id"),Value("x_field"),Value("y_field")})})}});
    const auto operation=Value(Value::Object{{"type",Value("string")},{"enum",Value(Value::Array{
        Value("eq"),Value("ne"),Value("lt"),Value("lte"),Value("gt"),Value("gte")})}});
    return object({{"layer",Value(Value::Object{{"type",Value("string")}})},{"at",at},{"to",at},
            {"op",operation},{"value",number},{"tolerance",number},
            {"throughout",Value(Value::Object{{"type",Value("boolean")}})}},
        {Value("layer"),Value("at"),Value("op"),Value("value")});
}

bool ReadProbes(const Value& items,std::vector<Probe>& probes,std::string& error) {
    const auto* list=std::get_if<Value::Array>(&items.data);
    if (!list || list->empty() || list->size()>16) return Fail(error,"请指定 1 至 16 项量测条件");
    const auto position=[](const Value* item,ProbePosition& result) {
        if (!item) return false;
        if (Record(*item,{"u","v"}))
            return ReadCoordinate(*item,"u",result.u) && ReadCoordinate(*item,"v",result.v) &&
                chart::Inside(chart::Metric::Plane,{result.u,result.v});
        const auto read=[&](const char* key,auto& target) {
            const auto* raw=Member(*item,key);
            return raw && (Number(*raw,target) || Parse(Text(*item,key),target)) && target!=0;
        };
        return Record(*item,{"entity_id","x_field","y_field"}) && read("entity_id",result.entity) &&
            read("x_field",result.x) && read("y_field",result.y);
    };
    for (const auto& row:*list) {
        auto& probe=probes.emplace_back();
        probe.layer=Text(row,"layer");
        probe.op=Text(row,"op");
        if (!Identifier(probe.layer) || !position(Member(row,"at"),probe.at) ||
            (Member(row,"to") && !position(Member(row,"to"),probe.to.emplace())))
            return Fail(error,"量测条件需要明确图层和位置，位置可用 u、v 或对象编号与两个坐标属性指定");
        if ((probe.op!="eq" && probe.op!="ne" && probe.op!="lt" && probe.op!="lte" && probe.op!="gt" && probe.op!="gte") ||
            !ReadCoordinate(row,"value",probe.expected) ||
            (Member(row,"tolerance") && (!ReadCoordinate(row,"tolerance",probe.tolerance) || probe.tolerance<0)))
            return Fail(error,"量测比较需要运算符、有限的比较值和非负容差");
        if (const auto* raw=Member(row,"throughout")) {
            const auto* flag=std::get_if<bool>(&raw->data);
            if (!flag) return Fail(error,"请指定是否要求每次行动后满足量测条件");
            probe.throughout=*flag;
        }
    }
    return true;
}

bool VisibleProbes(const Program& program,const LayerAccess& visible,const std::vector<Probe>& probes) {
    for (const auto& probe:probes) {
        const auto at=program.layer_ids.find(probe.layer);
        if (at==program.layer_ids.end()) return false;
        const auto& layer=program.layers[at->second];
        const auto metric=chart::Geometry(layer.projection);
        if (!metric || !Visible(layer,&visible)) return false;
        const auto known=[&](const ProbePosition& pos) {
            return pos.entity ? (!visible.objects || visible.objects->contains(pos.entity)) &&
                visible.fields.contains(pos.x) && visible.fields.contains(pos.y) : chart::Inside(*metric,{pos.u,pos.v});
        };
        if (!known(probe.at) || (probe.to && !known(*probe.to))) return false;
    }
    return true;
}

bool Observe(const Program& program,const kernel::WorldSnapshot& state,const chronology::Timeline* timeline,
             const std::vector<Probe>& probes,std::vector<double>& readings,std::string& error,
             std::vector<ProbeFrame>* frames) {
    readings.clear();
    if (frames) frames->clear();
    Readers readers(timeline,state.time);
    for (const auto& probe:probes) {
        const auto at=program.layer_ids.find(probe.layer);
        if (at==program.layer_ids.end()) return Fail(error,"找不到量测图层");
        const auto& layer=program.layers[at->second];
        const auto locate=[&](const ProbePosition& p,Location& result) {
            if (!p.entity) return Locate(layer,p.u,p.v,result) || Fail(error,"量测位置超出图层范围");
            const auto subject=state.entities.find(PersistentIdentity{p.entity});
            if (subject==state.entities.end() || population::Retired(subject->second)) return Fail(error,"量测对象不可见");
            return LocateEntity(layer,state,subject->first,p.x,p.y,result,error);
        };
        Location start;
        if (!locate(probe.at,start)) return false;
        ProbeFrame frame;
        frame.u=start.u;
        frame.v=start.v;
        if (probe.to) {
            const auto metric=chart::Geometry(layer.projection);
            Location end;
            if (!metric || !locate(*probe.to,end)) return false;
            const chart::Point a{start.u,start.v},b{end.u,end.v};
            readings.push_back(chart::Segment(*metric,a,b).Length(layer.radius));
            if (frames) {
                frame.end_u=b.u;
                frame.end_v=b.v;
                if (const auto direction=chart::InitialCourse(*metric,a,b)) {
                    const auto degrees=*direction*180000./std::numbers::pi;
                    frame.course=degrees<0?degrees+360000.:degrees;
                }
                if (*metric==chart::Metric::Sphere)
                    frame.arc=chart::Segment(*metric,a,b).Length(1.)*180000./std::numbers::pi;
            }
        } else {
            auto& reader=readers.fields[&program][at->second];
            if (!reader) {
                reader=std::make_unique<FieldReader>(program,at->second);
                if (!reader->Prepare(state,error,readers.moment)) return false;
            }
            Scalar value;
            if (!reader->Read(start,value,error)) return false;
            readings.push_back(typed::Real(value));
        }
        if (!std::isfinite(readings.back())) return Fail(error,"量测数值超出表示范围");
        if (frames) frames->push_back(std::move(frame));
    }
    return true;
}

Value Layers(const Program& program,const LayerAccess* visible) {
    Value::Array layers;
    for (const auto& layer:program.layers) if (Visible(layer,visible)) layers.push_back(layer.descriptor);
    return Value(std::move(layers));
}

bool IsWorkControl(const Value& query) {
    const auto* header=Member(query,"workload");
    return header && !Member(query,"read") && Text(*header,"op")!="read" &&
           Record(query,{"workload"}) && Record(*header,{"group","op","sequence"});
}

bool ControlWork(const Value& query,std::string_view owner,std::string_view scope,
                 Value& result,std::string& error) {
    if (!IsWorkControl(query)) return Fail(error,"无效的读取任务控制消息");
    return package::native::ExecuteWork(owner,scope,query,{},nullptr,result,error,
                                      [](const Value&){return false;});
}

bool ScheduledLayer(const Program& program,const kernel::WorldSnapshot& snapshot,
                    const Value& query,const LayerAccess* visible,Value& result,std::string& error,
                    const std::atomic_bool* cancelled,const chronology::Timeline* timeline,std::string* binary,
                    std::string_view owner,std::string_view scope) {
    const auto read=[&](const Value& body) {
        return SampleLayer(program,snapshot,body,visible,result,error,cancelled,timeline,binary);
    };
    if (!Member(query,"workload")) return read(query);
    package::native::WorkTargets targets;
    for (const auto& model:program.models) if (model.native_extensions) {
        for (const auto& module:model.native_extensions->modules)
            if (std::find(targets.begin(),targets.end(),module)==targets.end()) targets.push_back(module);
    }
    return package::native::ExecuteWork(owner,scope,query,targets,cancelled,result,error,read);
}

bool SampleLayer(const Program& program,const kernel::WorldSnapshot& snapshot,const Value& query,
                 const LayerAccess* visible,Value& result,std::string& error,const std::atomic_bool* cancelled,
                 const chronology::Timeline* timeline,std::string* binary) {
    const package::native::WorkScope sampling(cancelled);
    error.clear();
    if (binary) binary->clear();
    if (Member(query,"pages")) return pages::Read(snapshot,query,visible,result,error,binary);
    if (binary && (!Member(query,"region") || Member(query,"channels") || Member(query,"path") || Member(query,"area")))
        return Fail(error,"二进制网格需要单通道矩形区域");
    const auto it=program.layer_ids.find(std::string(Text(query,"layer")));
    if (it==program.layer_ids.end() || !Visible(program.layers[it->second],visible))
        return Fail(error,"当前视角没有该图层");
    const auto& field=program.layers[it->second];
    FieldReader reader(program,it->second);
    chronology::Moment moment(timeline,snapshot.time);
    if (!reader.Prepare(snapshot,error,moment)) return false;
    Value::Object out{{"ok",Value(true)},{"layer",field.descriptor},
        {"revision",Value(std::to_string(snapshot.revision))},{"world_time",Decimal(snapshot.time)}};
    if (Member(query,"path") || Member(query,"area")) {
        if (!MeasureField(field,reader,query,out,error,cancelled)) return false;
    } else if (const auto* area=Member(query,"region")) {
        double left{},top{},right{},bottom{};
        u32 columns{},rows{};
        const auto limit=(std::min<std::size_t>)(65536,262144/field.order.size());
        const auto* channels=Rows(query,"channels");
        if ((!Record(query,{"layer","region"}) && !(Record(query,{"layer","region","channels"}) &&
                channels && !channels->empty() && channels->size()<=8)) ||
            !Record(*area,{"left","top","right","bottom","columns","rows"}) ||
            !ReadCoordinate(*area,"left",left) || !ReadCoordinate(*area,"top",top) ||
            !ReadCoordinate(*area,"right",right) || !ReadCoordinate(*area,"bottom",bottom) ||
            !Number(*Member(*area,"columns"),columns) || !Number(*Member(*area,"rows"),rows) ||
            columns<2 || columns>1024 || rows<2 || rows>1024 || static_cast<std::size_t>(columns)*rows>limit ||
            !(left<right && top<bottom) || right-left>1.000000000000001 || bottom-top>1.000000000000001 ||
            left< -1 || top< -1 || right>2 || bottom>2 ||
            ((left<0 || right>1) && field.projection!="sphere" && field.projection!="torus") ||
            ((top<0 || bottom>1) && field.projection!="torus"))
            return Fail(error,"region 每边 2–1024 点，总数至多 "+std::to_string(limit)+
                "，范围为 0 到 1，环绕轴可跨接缝，跨度最多一圈");
        // Include both ends. A neighbouring request uses exactly the same edge samples.
        Value::Array pixels;
        const auto samples=static_cast<std::size_t>(columns)*rows;
        if (binary) binary->reserve(samples*8);
        else pixels.reserve(samples);
        for (u32 j=0;j<rows;++j) {
            const double v=std::lerp(top,bottom,static_cast<double>(j)/(rows-1));
            for (u32 i=0;i<columns;++i) {
                if (package::native::WorkScope::Interrupted()) return Fail(error,"区域采样已取消");
                const double u=std::lerp(left,right,static_cast<double>(i)/(columns-1));
                Location point;
                if (!Locate(field,u,v,point)) {
                    if (binary) return Fail(error,"采样点超出空间范围");
                    pixels.emplace_back();continue;
                }
                Scalar value;
                if (!reader.Read(point,value,error)) return false;
                if (binary) {
                    const auto bits=std::bit_cast<std::uint64_t>(typed::Real(value));
                    for (unsigned k=0;k<64;k+=8) binary->push_back(static_cast<char>((bits>>k)&255u));
                } else pixels.push_back(typed::ToJson(value));
            }
            core::OperationProgress::Report("读取空间场",j+1,rows);
        }
        out.emplace_back("region",*area);
        out.emplace_back("values",Value(std::move(pixels)));
        if (channels) {
            // Additional inputs are sampled under this same participant view
            // and at this same revision. Their meaning belongs to the client.
            Value::Object inputs;
            std::set<std::string> seen;
            std::size_t budget=262144;
            for (const auto& channel:*channels) {
                const auto* id=std::get_if<std::string>(&channel.data);
                if (!id || *id==field.id || !seen.insert(*id).second) return Fail(error,"附加取样需要独立的图层标识");
                const auto found=program.layer_ids.find(*id);
                if (found==program.layer_ids.end() || !Visible(program.layers[found->second],visible))
                    return Fail(error,"当前视角没有指定的取样图层");
                const auto& input=program.layers[found->second];
                if (input.projection!=field.projection || input.radius!=field.radius)
                    return Fail(error,"联合取样需要相同的空间坐标");
                const auto remaining=channels->size()-inputs.size();
                const auto work=(std::max)(std::size_t{1},input.order.size());
                const auto capacity=budget/remaining/work;
                if (capacity<4) return Fail(error,"附加取样超出计算预算");
                const auto side=static_cast<u32>(std::sqrt(static_cast<double>(capacity)));
                const u32 w=(std::min)(columns,side);
                const u32 h=(std::min)(rows,static_cast<u32>(capacity/w));
                budget-=static_cast<std::size_t>(w)*h*work;
                FieldReader additional(program,found->second);
                if (!additional.Prepare(snapshot,error,moment)) return false;
                Value::Array values;
                values.reserve(static_cast<std::size_t>(w)*h);
                for (u32 y=0;y<h;++y) for (u32 x=0;x<w;++x) {
                    if (package::native::WorkScope::Interrupted()) return Fail(error,"联合取样已取消");
                    Location point;
                    const auto u=std::lerp(left,right,static_cast<double>(x)/(w-1));
                    const auto v=std::lerp(top,bottom,static_cast<double>(y)/(h-1));
                    if (!Locate(input,u,v,point)) {values.emplace_back();continue;}
                    Scalar sample;
                    if (!additional.Read(point,sample,error)) return false;
                    values.push_back(typed::ToJson(sample));
                }
                inputs.emplace_back(*id,Value(Value::Object{{"columns",Decimal(w)},{"rows",Decimal(h)},
                    {"values",Value(std::move(values))}}));
            }
            out.emplace_back("channels",Value(std::move(inputs)));
        }
    } else if (Record(query,{"layer","u","v"})) {
        Scalar u,v,value;
        Location point;
        if (!typed::FromJson(*Member(query,"u"),u) || !typed::FromJson(*Member(query,"v"),v) ||
            !u.IsNumeric() || !v.IsNumeric() || !Locate(field,typed::Real(u),typed::Real(v),point))
            return Fail(error,"采样点超出图层范围");
        Value::Array contributions;
        if (!reader.Read(point,value,error,visible ? nullptr : &contributions)) return false;
        if (!visible) out.emplace_back("contributions",Value(std::move(contributions)));
        out.emplace_back("value",typed::ToJson(value));
        out.emplace_back("x",typed::ToJson(Scalar(point.x)));
        out.emplace_back("y",typed::ToJson(Scalar(point.y)));
        out.emplace_back("z",typed::ToJson(Scalar(point.z)));
        if (field.projection=="sphere") {
            out.emplace_back("latitude",typed::ToJson(Scalar(point.latitude)));
            out.emplace_back("longitude",typed::ToJson(Scalar(point.longitude)));
        }
    } else {
        u32 level{},x{},y{},size{};
        if (!Record(query,{"layer","level","x","y","size"}) || !Number(*Member(query,"level"),level) || level>30 ||
            !Number(*Member(query,"x"),x) || !Number(*Member(query,"y"),y) || x>=(1u<<level) || y>=(1u<<level) ||
            !Number(*Member(query,"size"),size) || size<2 || size>128 ||
            static_cast<std::size_t>(size)*size*field.order.size()>262144)
            return Fail(error,"需要有效的 0–30 级瓦片坐标和 2–128 的边长，每次至多计算 262144 个图层采样");
        Value::Array pixels;
        pixels.reserve(static_cast<std::size_t>(size)*size);
        const auto width=static_cast<double>(1u<<level);
        for (u32 j=0;j<size;++j) for (u32 i=0;i<size;++i) {
            if (package::native::WorkScope::Interrupted()) return Fail(error,"采样已取消");
            const auto u=(x+(i+0.5)/size)/width;
            const auto v=(y+(j+0.5)/size)/width;
            Location point;
            if (!Locate(field,u,v,point)) {pixels.emplace_back(); continue;}
            Scalar value;
            if (!reader.Read(point,value,error)) return false;
            pixels.push_back(typed::ToJson(value));
            if (i+1==size) core::OperationProgress::Report("读取图层",j+1,size);
        }
        out.emplace_back("tile",query);
        out.emplace_back("values",Value(std::move(pixels)));
    }
    result=Value(std::move(out));
    return true;
}

namespace {
bool AttachAction(const Program& program,const kernel::ActionSnapshot& snap,PersistentIdentity actor,
                  const ActionFrame::Arguments* parameters,
                  std::vector<Binding>& attached,std::map<Target,std::string>& writers,std::string& error) {
    if (attached.empty()) attached=program.bindings;
    const auto& request=snap.request;
    const auto identity=[&](Context kind) {
        return (kind==Context::Actor || kind==Context::ActorId) ? actor : request.target;
    };
    i64 parameter{};
    if (program.uses_argument && (!core::ParseJsonInteger(request.parameters,parameter) || !typed::Valid(Scalar(parameter))))
        return Fail(error,"行动计算需要有效的整数参数");
    const auto connect=[&](Input& input){
        if (input.context==Context::Fixed) return true;
        if (input.context==Context::Argument) {
            if (!input.label.empty()) {
                if (!parameters || !parameters->contains(input.label)) return Fail(error,"计算缺少具名参数 "+input.label);
                input.constant=parameters->at(input.label);
            } else input.constant=Scalar(parameter);
            return true;
        }
        const auto id=identity(input.context);
        if (!id.IsValid() || !snap.entities.contains(id)) return Fail(error,"行动计算引用的对象不可用");
        if (input.context==Context::ActorId || input.context==Context::TargetId) {
            if (!std::in_range<i64>(id.value) || !typed::Valid(Scalar(static_cast<i64>(id.value))))
                return Fail(error,"行动对象编号超出精确计算范围");
            input.constant=Scalar(static_cast<i64>(id.value));
        } else input.entity=id;
        return true;
    };
    for (auto& binding:attached) {
        if (binding.context!=Context::Fixed) {
            const auto id=identity(binding.context);
            if (!id.IsValid() || !snap.entities.contains(id)) return Fail(error,"行动的写入对象不可用");
            binding.target.first=id;
        }
        if (!binding.candidate) {
            const auto [prior,unique]=writers.emplace(binding.target,binding.id);
            if (!unique) return Fail(error,"本次行动的绑定「"+binding.id+"」与「"+prior->second+"」指向同一属性");
        }
        if (binding.adaptation) for (const auto field:binding.adaptation->Writes()) {
            if (!writers.emplace(Target{binding.target.first,field},binding.id).second)
                return Fail(error,"同一行动有多项计算更新校准属性 "+std::to_string(field));
        }
        for (auto& port:binding.inputs) if (!connect(port)) return false;
        if (binding.guard && !connect(*binding.guard)) return false;
    }
    return true;
}

// Record resolved identities at evaluation time. Role bindings and neighborhood
// membership may be different by the time a creator opens the event.
Value Dependencies(const Program& program,const Binding& binding,std::span<const Binding> bindings,
                   const kernel::ActionSnapshot& snapshot,const Neighbors& neighbors,SpatialReaders& spaces,bool executed) {
    Value::Array rows;
    const auto read=[&](const Input& input,const Value& port) {
        Value::Object item{{"port",port}};
        const auto field=[&](PersistentIdentity subject,u32 number) {
            item.emplace_back("entity",Value(std::to_string(subject.value)));
            item.emplace_back("field",Decimal(number));
        };
        switch (input.source) {
        case Source::Field:
            field(input.entity,input.field);
            break;
        case Source::Result:
        case Source::State: {
            const auto source=input.source==Source::Result ? input.dependency :
                program.groups[binding.group].members[input.dependency];
            const auto& producer=bindings[source];
            field(producer.target.first,producer.target.second);
            if (producer.candidate) item.emplace_back("candidate",Value(true));
            item.emplace_back(input.source==Source::Result?"result":"state",Value(producer.id));
            break;
        }
        case Source::In:
        case Source::Out: {
            if (input.component.empty()) item.emplace_back("field",Decimal(input.field));
            if (input.aggregate==Aggregate::Count && input.component.empty()) item.emplace_back("metric",Value("count"));
            if (!input.component.empty()) item.emplace_back("metric",Value(input.component));
            if (!input.attribute.empty()) item.emplace_back("attribute",Value(input.attribute));
            item.emplace_back("anchor",Value(std::to_string(input.entity.value)));
            item.emplace_back("direction",Value(input.source==Source::In?"in":"out"));
            item.emplace_back("relation",Value(input.label));
            Value::Array members;
            const auto match=neighbors.find({input.entity,input.source,input.label});
            if (match!=neighbors.end()) {
                const bool future=input.scheduled || input.component=="pending" || input.component=="wait" || input.component=="booked";
                std::set<u64> observed;
                for (const auto entity:future?match->second.pending:match->second.active) {
                    observed.insert(entity.value);
                    members.emplace_back(std::to_string(entity.value));
                    if (input.attribute.empty() && (input.aggregate==Aggregate::Any || input.aggregate==Aggregate::All)) {
                        const auto value=snapshot.ReadField(entity,input.field);
                        const auto* flag=value ? std::get_if<bool>(&value->StorageValue()) : nullptr;
                        if (flag && *flag==(input.aggregate==Aggregate::Any)) break;
                    }
                }
                Value::Array facts;
                if (const auto* graph=snapshot.relations.Get()) for (const auto id:future?match->second.scheduled:match->second.facts) {
                    const auto& fact=graph->facts.at(kernel::RelationIdentity{id});
                    const auto peer=std::find_if(fact.spec.endpoints.begin(),fact.spec.endpoints.end(),[&](const auto& endpoint){
                        return endpoint.role_id==(input.source==Source::In?1u:2u);
                    });
                    if (peer==fact.spec.endpoints.end() || !observed.contains(peer->entity.value)) continue;
                    Value::Object record{{"id",Value(std::to_string(id))},{"peer",Value(std::to_string(peer->entity.value))},
                        {"created",Value(std::to_string(fact.created.revision))},{"rule_id",Value(std::to_string(fact.created.rule_id))}};
                    RelationTerm::Describe(record,fact,snapshot.time,snapshot.relations.Get());
                    facts.emplace_back(std::move(record));
                }
                item.emplace_back("facts",Value(std::move(facts)));
            }
            item.emplace_back("members",Value(std::move(members)));
            break;
        }
        case Source::Near: {
            std::string error;
            const auto* local=spaces.Read(input,snapshot,error);
            if (!local) return;
            const auto& spec=*input.space;
            item.emplace_back("anchor",Value(std::to_string(input.entity.value)));
            item.emplace_back("neighborhood",Value(input.label));
            if (input.aggregate!=Aggregate::Distance) item.emplace_back("field",Decimal(input.field));
            if (input.aggregate==Aggregate::Count && input.component.empty()) item.emplace_back("metric",Value("count"));
            Value::Array members,distances,reads;
            const auto locate=[&](u64 id) {
                for (const auto component:{spec.x,spec.y,spec.z,spec.where}) if (component)
                    reads.emplace_back(Value::Object{{"entity",Value(std::to_string(id))},{"field",Decimal(component)}});
            };
            locate(input.entity.value);
            for (const auto& hit:local->rows) {
                members.emplace_back(std::to_string(hit.entity));
                distances.push_back(typed::ToJson(Scalar(hit.distance)));
                locate(hit.entity);
                if (input.aggregate==Aggregate::Nearest || input.aggregate==Aggregate::Distance) break;
                if (input.aggregate==Aggregate::Any || input.aggregate==Aggregate::All) {
                    const auto value=snapshot.ReadField(PersistentIdentity{hit.entity},input.field);
                    const auto* flag=value?std::get_if<bool>(&value->StorageValue()):nullptr;
                    if (flag && *flag==(input.aggregate==Aggregate::Any)) break;
                }
            }
            item.emplace_back("members",Value(std::move(members)));
            item.emplace_back("distances",Value(std::move(distances)));
            item.emplace_back("reads",Value(std::move(reads)));
            break;
        }
        case Source::Sampled: {
            field(input.entity,input.field);
            const auto& layer=program.layers[input.dependency];
            item.emplace_back("ordinate",Decimal(input.ordinate));
            item.emplace_back("layer",Value(layer.id));
            Value::Array reads;
            for (const auto n:layer.order) {
                const auto& base=program.layers[n];
                for (const auto& link:base.ports) if (link.axis==Layer::Axis::Object)
                    reads.emplace_back(Value::Object{{"layer",Value(base.id)},
                        {"entity",Value(std::to_string(link.input.entity.value))},{"field",Decimal(link.input.field)}});
            }
            item.emplace_back("reads",Value(std::move(reads)));
            break;
        }
        case Source::Time: case Source::Constant: case Source::Instant: return;
        }
        rows.emplace_back(std::move(item));
    };
    const auto& model=program.models[binding.model];
    if (executed) for (std::size_t i=0;i<binding.inputs.size();++i) read(binding.inputs[i],model.ports[i]);
    if (binding.guard) read(*binding.guard,Value("guard"));
    if (executed && binding.adaptation) binding.adaptation->Dependencies(rows,binding.target.first);
    return Value(std::move(rows));
}
} // namespace

struct ActionFrame::Storage {
    struct RunState {
        std::vector<Binding> attached;
        Sample results;
    };
    Readers samples;
    Neighbors neighbors;
    bool indexed{};
    std::map<const Program*,RunState> slots;
    Storage(const chronology::Timeline* clocks,i64 time):samples(clocks,time) {}
};

ActionFrame::ActionFrame(const kernel::ActionSnapshot& boundary,const chronology::Timeline* timeline,const Arguments* arguments)
    :boundary_(boundary),timeline_(timeline),arguments_(arguments) {}
ActionFrame::ActionFrame(const ActionFrame& frame,const kernel::ActionSnapshot& births,const FieldKinds& schema)
    :boundary_(births),timeline_(frame.timeline_),arguments_(frame.arguments_),initialization_(&schema) {}
ActionFrame::~ActionFrame()=default;

bool Evaluate(const Program& program,const kernel::ActionSnapshot& snapshot,kernel::ActionEvaluation& effects,
              std::string& error,Value::Array* trace,const chronology::Timeline* timeline) {
    return ActionFrame(snapshot,timeline).Run(program,snapshot.request.actor.value,effects,error,trace);
}

bool ActionFrame::Run(const Program& program,core::u64 actor,kernel::ActionEvaluation& effects,
                      std::string& error,Value::Array* trace) {
    error.clear();
    const auto& snapshot=boundary_;
    if (!shared_) shared_=std::make_unique<Storage>(timeline_,snapshot.time);
    auto& slots=shared_->slots[&program];
    auto& attached=slots.attached;
    std::map<Target,std::string> assigned;
    if (program.dynamic && !AttachAction(program,snapshot,PersistentIdentity{actor},arguments_,attached,assigned,error)) return false;
    const auto& bindings=program.dynamic ? attached : program.bindings;
    const auto& writers=program.dynamic ? assigned : program.writers;
    for (const auto& mutation : effects.mutations) {
        const auto writer = writers.find({mutation.entity, mutation.field_id});
        if (writer != writers.end())
            return Fail(error, "绑定「" + writer->second + "」与法则同时改写同一属性");
    }
    auto& neighbors=shared_->neighbors;
    auto& samples=shared_->samples;
    if (program.uses_relations && !shared_->indexed) {
        if (!IndexRelations(snapshot,neighbors,error)) return false;
        shared_->indexed=true;
    }
    Runner runner;
    auto& results=slots.results;
    results.resize(program.bindings.size());
    // Text mutations can allocate even on move. Keep all prior effects intact
    // until the complete graph has supplied valid, owned values.
    std::vector<kernel::StateMutation> writes;
    writes.reserve(effects.mutations.size() + results.size());
    writes.insert(writes.end(), effects.mutations.begin(), effects.mutations.end());
    Value::Array explanations;
    for (const auto group_id:program.order) {
        const auto& group=program.groups[group_id];
        const auto& law=group.evolution;
        const auto& timing=law.schedule;
        const auto* instant=timing.domain.empty()?nullptr:samples.moment.Read(timing.domain);
        if (!instant && !timing.domain.empty()) return Fail(error,"无法读取时间域 "+timing.domain);
        const bool scheduled=timing.Matches(samples.moment,snapshot.time).value_or(false);
        bool due=scheduled;
        if (scheduled) for (const auto index:group.members) {
            const auto& member=bindings[index];
            if (!member.guard) continue;
            Scalar permitted;
            if (!Resolve(*member.guard,snapshot,neighbors,results,true,permitted,error,&samples.moment,&samples.spatial)) return false;
            const auto* yes=std::get_if<bool>(&permitted.StorageValue());
            if (!yes) return Fail(error,"绑定「"+member.id+"」的执行条件不是布尔值");
            if (!*yes) {due=false;break;}
        }
        Solution solution;
        if (due && law.method!=Method::Assign && !Solve(program,bindings,group,snapshot,neighbors,samples,results,runner,solution,error))
            return false;
        for (const auto index:group.members) {
            const auto& binding=bindings[index];
            const auto& model=program.models[binding.model];
            const auto& [entity,field]=binding.target;
            const auto prefix="绑定「"+binding.id+"」";
            const auto target=snapshot.ReadField(entity,field);
            if (!target && (!initialization_ || !initialization_->contains(field) || law.method!=Method::Assign ||
                binding.adaptation || !due)) return Fail(error,prefix+"本次计算需要已有的目标属性");
            auto& result=results[index];
            Value adjustment;
            Collaboration activity;
            Sample args;
            if (!due) {
                if (!typed::Valid(*target)) return Fail(error,prefix+"上次结果不可读");
                result=*target;
            } else {
                if (law.method==Method::Assign) {
                    if (!ReadArguments(program,binding,bool(model.formula),snapshot,neighbors,samples,results,args,error)) return false;
                    if (!Collaborate(program,binding,args,runner,result,activity,error)) return Fail(error,prefix+error);
                } else {
                    args=std::move(solution.initial_inputs[binding.component]);
                    result=Scalar(solution.values[binding.component]);
                    if (!typed::Valid(result)) return Fail(error,prefix+"求解结果超出数值范围");
                }
                if (binding.adaptation && !binding.adaptation->Update(snapshot,entity,args,result,writes,
                    trace ? &adjustment : nullptr,error)) return Fail(error,prefix+error);
                Scalar write;
                if (!WriteValue(target?target->Kind():initialization_->at(field),result,bool(model.formula),write,error)) return Fail(error,prefix+error);
                result=write;
                if (!binding.candidate)
                    writes.push_back({entity,field,kernel::MutationOp::SET,std::move(write)});
            }
            if (!trace) continue;
            Value::Array values;
            for (const auto& arg:args) values.push_back(typed::ToJson(arg));
            Value::Object row{{"id",Value(binding.id)},{"model",Value(model.key.first)},
                {"version",model.key.second.ToValue()},{"entity",Decimal(entity.value)},{"field",Decimal(field)},
                {"ports",Value(model.ports)},{"sources",Value(binding.sources)},
                {"args",Value(std::move(values))},{"value",typed::ToJson(result)},{"before",target?typed::ToJson(*target):Value{}},
                {"executed",Value(due)},{"time",Decimal(snapshot.time)},{"content_id",Value(program.ids[binding.model])}};
            if (instant) {
                row.emplace_back("domain",Value(timing.domain));
                row.emplace_back("local_tick",Decimal(instant->tick));
                row.emplace_back("phase",Value(instant->phase));
            }
            if (binding.candidate) row.emplace_back("candidate",Value(true));
            if (due && binding.adaptation) row.emplace_back("adaptation",std::move(adjustment));
            if (due && !binding.participants.empty()) {
                const auto& report=law.method==Method::Assign?activity:solution.activities[binding.component];
                row.emplace_back("collaboration",report.Describe(program,binding));
            }
            if (scheduled) row.emplace_back("reads",Dependencies(program,binding,bindings,snapshot,neighbors,samples.spatial,due));
            if (!due) row.emplace_back("skipped",Value(scheduled ? "guard" : "schedule"));
            if (law.method!=Method::Assign) {
                row.emplace_back("group",Value(law.name));
                row.emplace_back("method",Value(law.method==Method::Integrate ? (law.max_step>0.?"dopri5":"rk4") : "fixed_point"));
                row.emplace_back("rounds",Decimal(solution.rounds));
                if (due) {
                    const auto& numerical=solution.report;
                    row.emplace_back("evaluations",Decimal(law.max_step>0. || law.method==Method::Equilibrium?
                        numerical.evaluations:4u*solution.rounds));
                    if (!numerical.errors.empty()) {
                        row.emplace_back("tolerance_ratio",typed::ToJson(Scalar(numerical.ratio)));
                        row.emplace_back(law.method==Method::Equilibrium?"residual":"max_local_error",
                            typed::ToJson(Scalar(numerical.errors[binding.component])));
                    }
                    if (law.max_step>0.) {
                        row.emplace_back("refinements",Decimal(numerical.rejected));
                        row.emplace_back("min_step",typed::ToJson(Scalar(numerical.shortest)));
                        row.emplace_back("max_step",typed::ToJson(Scalar(numerical.longest)));
                    }
                }
            }
            explanations.emplace_back(std::move(row));
        }
    }
    if (trace) trace->reserve(trace->size() + explanations.size());
    if (trace) std::move(explanations.begin(), explanations.end(), std::back_inserter(*trace));
    effects.mutations.swap(writes);
    return true;
}

struct SemanticProgram {
    enum class Scope { World, All, Fixed, Actor, Target, Category, WithField };
    enum class Read { Reference, Count, RelationCount, Rule, Actor, Target, Subject, Changed, Elapsed, Total, Present, Population };
    struct Argument {
        Read kind{Read::Reference};
        bool prior{};
        Input input;
    };
    struct Constraint {
        std::string id,message,category;
        std::size_t model{};
        bool transition{};
        Scope scope{Scope::World};
        u32 required_field{};
        u64 entity{};
        std::vector<Argument> inputs;
    };
    std::vector<Model> models;
    struct ClassLayout {
        struct Assignment {
            PersistentIdentity entity{};
            std::string category;
            std::string origin{"all"};
            std::vector<u32> fields;
        };
        std::string name;
        Value reference;
        std::vector<narrative::ClassField> fields;
        std::vector<Assignment> instances;
    };
    using Mapping=std::pair<std::size_t,std::size_t>;
    std::map<u64,Mapping> fixed_types;
    std::map<std::string,Mapping> initial_types,generated_types;
    std::vector<ClassLayout> types;

    bool ClassFor(PersistentIdentity object,const std::string& category,bool generated,
                  std::optional<Mapping>& selected,std::string& error) const {
        const auto& directory=generated?generated_types:initial_types;
        if (const auto match=directory.find(category);match!=directory.end()) selected=match->second;
        const auto fixed=fixed_types.find(object.value);
        if (fixed==fixed_types.end()) return true;
        if (selected && (selected->first!=fixed->second.first ||
            types.at(selected->first).instances.at(selected->second).fields!=
                types.at(fixed->second.first).instances.at(fixed->second.second).fields)) {
            error="对象 #"+std::to_string(object.value)+" 的类型或属性映射与类别「"+category+"」冲突";
            return false;
        }
        selected=fixed->second;
        return true;
    }
    std::vector<Constraint> constraints;
    bool uses_relations{};
};

namespace {
using Scope=SemanticProgram::Scope;
using Read=SemanticProgram::Read;
using Constraint=SemanticProgram::Constraint;

bool LoadTypes(SemanticProgram& program,const Value::Array& types,std::string& error) {
    std::set<kernel::VersionRef> references;
    for (const auto& item:types) {
        const auto* definition=Member(item,"definition");
        const auto* mappings=Rows(item,"instances");
        kernel::DefinitionBody body;
        kernel::VersionRef reference;
        kernel::ResourceRef identity;
        std::vector<core::u8> bytes;
        if (!Record(item,{"reference","class_name","definition","instances"}) || !definition ||
            !mappings || mappings->empty() || !kernel::definition_detail::Parse(*Member(item,"reference"),reference) ||
            !kernel::definition_detail::Parse(*definition,body) || !references.insert(reference).second ||
            !Member(body.content,"identity") || !kernel::definition_detail::Parse(*Member(body.content,"identity"),identity) ||
            identity!=reference.resource || identity.kind!="definition" || body.schema.resource.kind!="schema" ||
            body.schema.resource.id!="field-class" || body.schema.version!="2" ||
            core::EncodeValue(kernel::definition_detail::ToValue(body),bytes)!=core::ValueError::NONE ||
            kernel::definition_detail::Digest(bytes,"WorldLoomDefinition/1")!=reference.content_id)
            return Fail(error,"类型需要准确的结构化定义、版本和实例列表");
        const auto schema=narrative::kFieldClassDefaultsSchema;
        const auto expected=kernel::definition_detail::Digest(std::span(reinterpret_cast<const core::u8*>(schema.data()),schema.size()));
        if (body.schema.content_id!=expected || body.semantics.resource.kind!="semantics" ||
            body.semantics.resource.id!="field-class" || body.semantics.version!="2" || body.semantics.content_id!=expected)
            return Fail(error,"类型使用了不可识别的属性语义");
        auto& type=program.types.emplace_back();
        type.name=Text(item,"class_name");
        type.reference=*Member(item,"reference");
        const auto* fields=Member(body.content,"effective_fields");
        if (type.name.empty() || !fields || !narrative::field_class_detail::ParseFields(*fields,type.fields))
            return Fail(error,"对象类型的有效属性不可读取");
        for (const auto& row:*mappings) {
            const auto* map=Rows(row,"fields");
            auto& rule=type.instances.emplace_back();
            const SemanticProgram::Mapping slot{program.types.size()-1,type.instances.size()-1};
            if (!map || map->size()!=type.fields.size())
                return Fail(error,type.name+" 必须将每个有效属性连接到一个世界属性");
            if (Member(row,"category")) {
                rule.category=Text(row,"category");
                if (Member(row,"origin")) rule.origin=Text(row,"origin");
                if (!(Member(row,"origin")?Record(row,{"category","origin","fields"}):Record(row,{"category","fields"})) ||
                    rule.category.find_first_not_of(" \t\r\n")==std::string::npos || !core::ValidUtf8(rule.category,128) ||
                    (rule.origin!="all" && rule.origin!="initial" && rule.origin!="generated"))
                    return Fail(error,type.name+" 需要有效的对象类别和来源");
                if ((rule.origin!="generated" && !program.initial_types.emplace(rule.category,slot).second) ||
                    (rule.origin!="initial" && !program.generated_types.emplace(rule.category,slot).second))
                    return Fail(error,"重复的类别类型映射 "+rule.category);
            } else if (!Record(row,{"entity","fields"}) || !Number(*Member(row,"entity"),rule.entity.value) ||
                !rule.entity.IsValid() || !program.fixed_types.emplace(rule.entity.value,slot).second)
                return Fail(error,type.name+" 需要有效对象编号，每个对象只能直接指定一次类型");
            std::set<u32> seen;
            for (const auto& field:*map) {
                u32 id{};
                if (!Number(field,id) || !id || !seen.insert(id).second)
                    return Fail(error,type.name+" 的属性连接有重复或无效的编号");
                rule.fields.push_back(id);
            }
        }
    }
    return true;
}

bool SemanticPort(std::string_view text,const Constraint& rule,bool typed_model,SemanticProgram::Argument& port) {
    if (text.starts_with("before:")) {
        if (!rule.transition) return false;
        port.prior=true;
        text.remove_prefix(7);
    }
    if (text=="entity_count") port.kind=Read::Count;
    else if (text=="relation_count") port.kind=Read::RelationCount;
    else if (text=="subject_id" && rule.scope!=Scope::World) port.kind=Read::Subject;
    else if (text=="rule_id" && rule.transition) port.kind=Read::Rule;
    else if (text=="actor_id" && rule.transition) port.kind=Read::Actor;
    else if (text=="target_id" && rule.transition) port.kind=Read::Target;
    else if (text=="elapsed" && rule.transition) port.kind=Read::Elapsed;
    else if (text.starts_with("present:") || text.starts_with("population:")) {
        const bool present=text.starts_with("present:");
        if (present && rule.scope==Scope::World) return false;
        port.kind=present ? Read::Present : Read::Population;
        if (!Parse(text.substr(present ? 8 : 11),port.input.field) || !port.input.field) return false;
    }
    else if (text.starts_with("total:") || text.starts_with("changed:")) {
        const bool changed=text.starts_with("changed:");
        if (changed && (!rule.transition || rule.scope==Scope::World || port.prior)) return false;
        port.kind=changed ? Read::Changed : Read::Total;
        if (!Parse(text.substr(changed ? 8 : 6),port.input.field) || !port.input.field) return false;
    } else {
        auto& source=port.input;
        if (!ReadInput(text,{},typed_model,source) || source.source==Source::State || source.source==Source::Instant ||
            source.source==Source::Sampled || source.source==Source::Near || source.source==Source::Result) return false;
        if (rule.scope==Scope::World && (source.field || source.source==Source::In || source.source==Source::Out) && !source.entity.IsValid()) return false;
    }
    return true;
}

bool EvaluateSemantics(const Semantics& meaning,const kernel::ActionSnapshot* before,const kernel::ActionSnapshot& state,
                       const Categories& categories,std::string& error,const chronology::Timeline* timeline,
                       SemanticBoundary boundary=SemanticBoundary::CommittedState) {
    const auto& program=*meaning.implementation;
    const bool assembling=boundary==SemanticBoundary::OpeningBatch;
    const auto& prior=before ? *before : state;
    chronology::Moment initial(timeline,prior.time),current_time(timeline,state.time);
    if (!assembling && !program.types.empty()) {
        for (const auto& [id,slot]:program.fixed_types) if (!state.entities.contains(PersistentIdentity{id}))
            return Fail(error,program.types.at(slot.first).name+" 绑定的对象不存在 #"+std::to_string(id));
        for (const auto& [identity,entity]:state.entities) {
            const auto generated=population::Generated(entity);
            if (generated && population::Retired(entity)) continue;
            const auto label=categories.find(identity.value);
            const auto& category=label==categories.end()?std::string{}:label->second;
            std::optional<SemanticProgram::Mapping> slot;
            if (!program.ClassFor(identity,category,generated,slot,error)) return false;
            if (!slot) continue;
            const auto& type=program.types.at(slot->first);
            const auto& layout=type.instances.at(slot->second);
            for (std::size_t i=0;i<type.fields.size();++i) {
                const auto& field=type.fields[i];
                const auto stored=entity.fields.find(layout.fields[i]);
                if (stored==entity.fields.end())
                    return Fail(error,type.name+" #"+std::to_string(identity.value)+" · "+field.component+"/"+field.id+" 缺少必需的属性");
                auto value=typed::ToJson(stored->second);
                if (!narrative::field_class_detail::CanonicalPrimitive(value) ||
                    !narrative::field_class_detail::Within(field,value))
                    return Fail(error,type.name+" #"+std::to_string(identity.value)+" · "+field.component+"/"+field.id+" 的取值超出类型约定");
            }
        }
    }
    Neighbors old_links,new_links;
    if (program.uses_relations) {
        if (!IndexRelations(state,new_links,error)) return false;
        if (before && !IndexRelations(prior,old_links,error)) return false;
    }
    const auto can_read=[&](PersistentIdentity entity,const kernel::ActionSnapshot& view) {
        if (entity.value>=population::first_identity) {
            const auto it=view.entities.find(entity);
            if (it!=view.entities.end() && population::Generated(it->second)) return !population::Retired(it->second);
        }
        return categories.empty() || categories.contains(entity.value);
    };
    const auto read=[&](const SemanticProgram::Argument& port,PersistentIdentity subject,bool mixed,Scalar& value) {
        const auto& from=port.prior ? prior : state;
        const auto& links=port.prior ? old_links : new_links;
        const auto number=[&](u64 n) {
            if (n>9007199254740991ULL) return Fail(error,"编号超出表达式的精确范围");
            value=Scalar(static_cast<i64>(n));
            return true;
        };
        switch (port.kind) {
        case Read::Rule: return number(prior.request.rule_id);
        case Read::Actor: return number(prior.request.actor.value);
        case Read::Target: return number(prior.request.target.value);
        case Read::Subject: return number(subject.value);
        case Read::Elapsed: return number(static_cast<u64>(state.time)-static_cast<u64>(prior.time));
        case Read::Count:
            return number(static_cast<u64>(std::count_if(from.entities.begin(),from.entities.end(),
                [&](const auto& row){return can_read(row.first,from);})));
        case Read::RelationCount: {
            u64 n{};
            if (const auto* relations=from.relations.Get()) for (const auto& [id,_]:relations->facts)
                if (kernel::RelationModel::Query(*relations,id,from.time).status==kernel::RelationQueryStatus::ACTIVE) ++n;
            return number(n);
        }
        case Read::Present:
            value=Scalar(static_cast<bool>(from.ReadField(subject,port.input.field)));
            return true;
        case Read::Population: {
            u64 count{};
            for (const auto& [entity,_]:from.entities)
                if (can_read(entity,from) && from.ReadField(entity,port.input.field)) ++count;
            return number(count);
        }
        case Read::Changed: {
            const auto previous=prior.ReadField(subject,port.input.field);
            const auto next=state.ReadField(subject,port.input.field);
            value=Scalar(bool(previous)!=bool(next) || (previous && next && *previous!=*next));
            return true;
        }
        case Read::Total: {
            value=Scalar(i64{0});
            for (const auto& [entity,_]:from.entities) {
                if (!can_read(entity,from) || !from.ReadField(entity,port.input.field)) continue;
                Scalar item,total;
                if (!ReadField(from,entity,port.input.field,true,item,error)) return false;
                if (const auto* flag=std::get_if<bool>(&item.StorageValue())) item=Scalar(i64{*flag ? 1 : 0});
                if (!item.IsNumeric()) return Fail(error,"世界总量需要数值或布尔属性");
                if (!typed::Binary("+",value,item,total,error)) return false;
                value=total;
            }
            return true;
        }
        case Read::Reference: {
            auto input=port.input;
            if (!input.entity.IsValid()) input.entity=subject;
            return Resolve(input,from,links,{},mixed,value,error,port.prior?&initial:&current_time);
        }
        }
        return false;
    };
    Runner runner;
    for (const auto& rule:program.constraints) {
        if (rule.transition ? !before : assembling) continue;
        const auto& model=program.models[rule.model];
        const auto evaluate=[&](PersistentIdentity subject) {
            Sample args(rule.inputs.size());
            for (std::size_t index=0;index<args.size();++index)
                if (!read(rule.inputs[index],subject,model.formula.has_value(),args[index]))
                    return Fail(error,rule.id+" · "+error);
            Scalar answer;
            if (!Compute(model,args,runner,answer,error)) return Fail(error,rule.id+" · "+error);
            if (const auto* flag=std::get_if<bool>(&answer.StorageValue())) return *flag || Fail(error,rule.message);
            i64 bit{};
            if (model.integer_output && typed::Integer(answer,bit) && (bit==0 || bit==1)) return bit==1 || Fail(error,rule.message);
            return Fail(error,rule.id+" 必须返回开关值，整数接口须返回 0 或 1");
        };
        if (rule.scope==Scope::World) {
            if (!evaluate({})) return false;
        } else if (rule.scope==Scope::Category || rule.scope==Scope::All || rule.scope==Scope::WithField) {
            for (const auto& [entity,_]:state.entities) {
                if (!can_read(entity,state)) continue;
                if (rule.scope==Scope::WithField && !state.ReadField(entity,rule.required_field)) continue;
                if (rule.scope==Scope::Category) {
                    const auto found=categories.find(entity.value);
                    if (found==categories.end() || found->second!=rule.category) continue;
                }
                if (!evaluate(entity)) return false;
            }
        } else {
            const auto subject=rule.scope==Scope::Actor ? prior.request.actor :
                rule.scope==Scope::Target ? prior.request.target : PersistentIdentity{rule.entity};
            if (!subject.IsValid() && (rule.scope==Scope::Target || rule.scope==Scope::Actor)) continue;
            if (!state.HasEntity(subject) || !can_read(subject,state)) return Fail(error,rule.id+" 指向不存在的对象");
            if (!evaluate(subject)) return false;
        }
    }
    return true;
}
} // namespace

std::shared_ptr<const Semantics> DefineSemantics(const Value& source,std::string& error) {
    const auto* models=Rows(source,"models");
    const auto* constraints=Rows(source,"constraints");
    const auto* types=Rows(source,"types");
    if (!(types ? Record(source,{"models","constraints","types"}) : Record(source,{"models","constraints"})) ||
        !models || models->size()>64 || !constraints || constraints->size()>256 ||
        (types && types->empty()) || (constraints->empty() && !types)) {
        error="世界语义需要类型绑定或语义约束，最多包含 64 个模型和 256 项约束";
        return {};
    }
    auto program=std::make_shared<SemanticProgram>();
    if (types && !LoadTypes(*program,*types,error)) return {};
    std::map<ModelKey,std::size_t> indices;
    Value::Array lock;
    for (const auto& row:*models) {
        Model model;
        std::string digest;
        if (!Compile(row,model,digest,error)) return {};
        if (!indices.emplace(model.key,program->models.size()).second) {error="世界语义的模型版本重复";return {};}
        lock.emplace_back(std::move(digest));
        program->models.push_back(std::move(model));
    }
    std::set<std::string> ids;
    std::set<std::size_t> used;
    for (const auto& row:*constraints) {
        auto& constraint=program->constraints.emplace_back();
        constraint.id=Text(row,"id");
        constraint.message=Text(row,"message");
        const auto scope=Text(row,"scope");
        const auto phase=Text(row,"phase");
        ModelKey key{std::string(Text(row,"model")),ModelVersion{}};
        const auto* ports=Rows(row,"inputs");
        if (!Record(row,{"id","message","phase","scope","model","version","inputs"}) || !ports ||
            !Identifier(constraint.id) || !ids.insert(constraint.id).second || constraint.message.empty() ||
            !core::ValidUtf8(constraint.message,512) || (phase!="state" && phase!="transition") ||
            !key.second.Read(*Member(row,"version")) || !indices.contains(key)) {
            error="世界语义约束的标识、模型、时机或拒绝说明无效";return {};
        }
        constraint.transition=phase=="transition";
        constraint.model=indices.at(key);
        used.insert(constraint.model);
        const auto& model=program->models[constraint.model];
        if (model.arity!=ports->size()) {error=constraint.id+" 的约束输入数量不符";return {};}
        if (scope=="world") constraint.scope=Scope::World;
        else if (scope=="all") constraint.scope=Scope::All;
        else if (scope=="actor" && constraint.transition) constraint.scope=Scope::Actor;
        else if (scope=="target" && constraint.transition) constraint.scope=Scope::Target;
        else if (scope.starts_with("entity:") && Parse(scope.substr(7),constraint.entity) && constraint.entity)
            constraint.scope=Scope::Fixed;
        else if (scope.starts_with("with:") && Parse(scope.substr(5),constraint.required_field) && constraint.required_field)
            constraint.scope=Scope::WithField;
        else if (scope.starts_with("category:") && scope.size()>9) {
            constraint.scope=Scope::Category;
            constraint.category=scope.substr(9);
        } else {error="约束 "+constraint.id+" 的作用范围不可用";return {};}
        for (const auto& raw:*ports) {
            const auto* text=std::get_if<std::string>(&raw.data);
            auto& port=constraint.inputs.emplace_back();
            if (!text || !SemanticPort(*text,constraint,model.formula.has_value(),port)) {
                error="约束 "+constraint.id+" 的第 "+std::to_string(constraint.inputs.size())+" 项输入无效";return {};
            }
            if (port.input.source==Source::In || port.input.source==Source::Out) program->uses_relations=true;
        }
    }
    if (used.size()!=models->size()) {error="存在没有被约束使用的语义模型";return {};}
    auto result=std::make_shared<Semantics>();
    result->source=source;
    result->lock=Value(std::move(lock));
    result->implementation=std::move(program);
    if (core::CanonicalJsonSha256Hex(Value(Value::Array{result->source,result->lock}),result->identity)!=core::JsonError::NONE) {
        error="世界语义定义过大";return {};
    }
    return result;
}

bool DescribeTypes(const Semantics& meaning,const kernel::WorldSnapshot& state,Categories categories,
                   u64 subject,u64 limit,Value::Array& records,std::string& error,const std::atomic_bool* cancelled) {
    const auto& program=*meaning.implementation;
    if (!limit || limit>512) return Fail(error,"成员显示数量应为 1 到 512");
    if (subject && !state.HasEntity(PersistentIdentity{subject})) return Fail(error,"当前边界没有指定的对象");
    population::Categories(state,categories);
    struct Population {
        u64 total{},generated{};
        Value::Array members;
    };
    std::map<SemanticProgram::Mapping,Population> grouped;
    const auto add=[&](const kernel::EntityState& entity) {
        const auto id=entity.identity;
        if (population::Retired(entity)) return true;
        const bool created=population::Generated(entity);
        const auto kind=categories.find(id.value);
        std::optional<SemanticProgram::Mapping> mapping;
        if (!program.ClassFor(id,kind!=categories.end()?kind->second:std::string{},created,mapping,error)) return false;
        if (!mapping) return true;
        auto& counter=grouped[*mapping];
        ++counter.total;
        if (created) ++counter.generated;
        if (counter.members.size()<limit) counter.members.emplace_back(std::to_string(id.value));
        return true;
    };
    if (subject) {
        if (!add(state.entities.at(PersistentIdentity{subject}))) return false;
    } else for (const auto& [_,entity]:state.entities) {
        if (cancelled && cancelled->load()) return Fail(error,"已取消成员统计");
        if (!add(entity)) return false;
    }
    const auto count=[](u64 number){return Value(core::Decimal{std::to_string(number)});};
    for (std::size_t i=0;i<program.types.size();++i) {
        const auto& type=program.types[i];
        Value::Array bindings;
        for (std::size_t j=0;j<type.instances.size();++j) {
            if (subject && !grouped.contains({i,j})) continue;
            const auto& instance=type.instances[j];
            auto& members=grouped[{i,j}];
            Value::Object row{{"count",count(members.total)},{"generated",count(members.generated)},
                {"more",Value(members.members.size()<members.total)},{"members",Value(std::move(members.members))}};
            if (instance.entity.IsValid()) row.emplace_back("entity",Value(std::to_string(instance.entity.value)));
            else {
                row.emplace_back("category",Value(instance.category));
                row.emplace_back("origin",Value(instance.origin));
            }
            Value::Array fields;
            for (std::size_t n=0;n<instance.fields.size();++n) {
                const auto& spec=type.fields.at(n);
                Value::Object field{{"component",Value(spec.component)},{"key",Value(spec.id)},{"unit",Value(spec.unit)},
                    {"type",Value(spec.type)},{"field_id",count(instance.fields[n])},{"default",spec.default_value}};
                if (subject) {
                    const auto current=state.ReadField(PersistentIdentity{subject},instance.fields[n]);
                    if (current) field.emplace_back("actual",typed::ToJson(*current));
                }
                fields.emplace_back(std::move(field));
            }
            row.emplace_back("fields",Value(std::move(fields)));
            bindings.emplace_back(std::move(row));
        }
        if (!bindings.empty()) records.emplace_back(Value::Object{{"class_name",Value(type.name)},
            {"class_ref",type.reference},{"bindings",Value(std::move(bindings))}});
    }
    return true;
}

bool InitialFields(const Semantics& meaning,const std::string& category,kernel::EntityCreation& creation,std::string& error,
                   std::map<core::u32,core::Value>* defaults) {
    const auto& program=*meaning.implementation;
    std::optional<SemanticProgram::Mapping> target;
    if (!program.ClassFor(creation.identity,category,true,target,error)) return false;
    if (!target) return true;
    const auto& type=program.types.at(target->first);
    const auto& binding=type.instances.at(target->second);
    for (std::size_t n=0;n<type.fields.size();++n) {
        const auto field=binding.fields[n];
        if (creation.fields.contains(field)) continue;
        const auto& spec=type.fields[n];
        kernel::PropertyValue initial;
        if (!typed::FromJson(spec.default_value,initial)) return Fail(error,type.name+" 缺少合法的属性默认值 "+spec.id);
        if (spec.type=="number" && initial.IsNumeric()) initial=kernel::PropertyValue(typed::Real(initial));
        creation.fields.emplace(field,std::move(initial));
        if (defaults) defaults->emplace(field,Value(Value::Object{{"class_name",Value(type.name)},{"reference",type.reference},
            {"component",Value(spec.component)},{"field",Value(spec.id)}}));
    }
    return true;
}

bool CheckSemanticReferences(const Semantics& meaning,const std::map<u32,std::string>& fields,
                              const std::set<u64>& entities,std::string& error,const chronology::Timeline* timeline,
                              const std::map<u32,std::string>* units) {
    const auto& program=*meaning.implementation;
    for (const auto& type:program.types) for (const auto& object:type.instances) {
        if (object.entity.IsValid() && !entities.contains(object.entity.value)) return Fail(error,type.name+" 引用了不存在的对象");
        for (std::size_t i=0;i<type.fields.size();++i) {
            const auto& field=type.fields[i];
            const auto storage=fields.find(object.fields[i]);
            const auto* expected=field.type=="integer" ? "int" : field.type=="number" ? "real" :
                field.type=="string" ? "text" : "bool";
            if (storage==fields.end() || storage->second!=expected)
                return Fail(error,type.name+" · "+field.component+"/"+field.id+" 的世界属性类型不符");
            if (units && (!units->contains(object.fields[i]) || units->at(object.fields[i])!=field.unit))
                return Fail(error,type.name+" · "+field.component+"/"+field.id+" 的世界属性单位不符");
        }
    }
    for (const auto& rule:program.constraints) {
        if ((rule.required_field && !fields.contains(rule.required_field)) ||
            (rule.entity && !entities.contains(rule.entity))) return Fail(error,"约束作用范围不存在 "+rule.id);
        for (const auto& port:rule.inputs) {
            if (port.input.source==Source::Time && !port.input.label.empty() && (!timeline || !timeline->Knows(port.input.label)))
                return Fail(error,"约束引用的时间域不存在 "+port.input.label);
            if ((port.input.field && !fields.contains(port.input.field)) ||
                (port.input.entity.IsValid() && !entities.contains(port.input.entity.value)))
                return Fail(error,"约束引用了不存在的属性或对象 "+rule.id);
        }
    }
    return true;
}

bool CheckState(const Semantics& meaning,const kernel::WorldSnapshot& world,const Categories& categories,std::string& error,const chronology::Timeline* timeline) {
    kernel::ActionSnapshot state;
    static_cast<kernel::WorldSnapshot&>(state)=world;
    auto labels=categories;
    population::Categories(state,labels);
    return EvaluateSemantics(meaning,nullptr,state,labels,error,timeline);
}

bool Permits(const Semantics& meaning,const kernel::ActionSnapshot& before,const kernel::ActionEvaluation& effects,
             const Categories& categories,std::string& error,const chronology::Timeline* timeline,SemanticBoundary boundary) {
    const auto projection=kernel::WorldRuntime::ProjectImmediate(before,effects);
    if (!projection) return Fail(error,"无法生成符合世界状态约定的候选");
    auto state=before;
    state.time=projection->time;
    state.revision=projection->revision;
    state.next_identity=projection->next_identity;
    state.entities.insert(projection->created.begin(),projection->created.end());
    for (const auto& value:projection->values) {
        auto& fields=state.entities.at(value.entity).fields;
        if (value.operation==kernel::MutationOp::REMOVE) fields.erase(value.field_id);
        else fields.insert_or_assign(value.field_id,value.value);
    }
    if (projection->relations) state.relations=*projection->relations;
    auto labels=categories;
    population::Categories(state,labels);
    return EvaluateSemantics(meaning,&before,state,labels,error,timeline,boundary);
}

} // namespace worldloom::apps::computation
