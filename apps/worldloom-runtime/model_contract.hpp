#pragma once

#include "typed_expression.hpp"
#include <worldloom/core/common_schema.hpp>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <map>
#include <vector>
#include <optional>
#include <span>

namespace worldloom::apps::computation {

struct PortContract {
    using Scalar=kernel::PropertyValue;
    using Value=core::Value;
    std::string kind,semantic,unit;
    std::optional<double> low,high,absolute_error,gain;
    core::i64 multiple{1};

    static bool Fail(std::string& reason,std::string problem) {
        reason=std::move(problem);return false;
    }
    bool Numeric() const {return kind=="real" || kind=="int" || kind=="number";}

    bool Read(const Value& spec,bool input,std::string& problem) {
        const auto* fields=std::get_if<Value::Object>(&spec.data);
        if (!fields || !core::common_detail::ReadString(spec,"kind",kind) ||
            (!Numeric() && kind!="text" && kind!="bool"))
            return Fail(problem,"端口类型需要 int、real、number、bool 或 text");
        for (const auto& [key,value]:*fields) {
            if (key=="kind") continue;
            if (key=="semantic" || key=="unit") {
                auto& target=key=="semantic"?semantic:unit;
                if (!core::common_detail::ReadString(spec,key,target) || target.empty() || !core::ValidUtf8(target,128))
                    return Fail(problem,"语义和单位需要非空文本");
                continue;
            }
            Scalar data;
            if (!Numeric() || !typed::FromJson(value,data) || !data.IsNumeric() || !typed::Valid(data))
                return Fail(problem,"数值契约项无效 "+key);
            const double amount=typed::Real(data);
            if (key=="min" || key=="max") {
                if (kind=="int" && (std::trunc(amount)!=amount || std::abs(amount)>9007199254740991.))
                    return Fail(problem,"整数端口需要精确整数边界");
                (key=="min"?low:high)=amount;
            } else if (key=="multiple" && kind=="int" && amount>0 && std::trunc(amount)==amount && amount<=9007199254740991.)
                multiple=static_cast<core::i64>(amount);
            else if (key=="gain" && input && amount>=0) gain=amount;
            else if (key=="absolute_error" && amount>=0) absolute_error=amount;
            else return Fail(problem,"无法应用端口约束 "+key);
        }
        if (low && high && (*low>*high || (kind=="int" &&
            std::ceil(*low/static_cast<double>(multiple))>std::floor(*high/static_cast<double>(multiple)))))
            return Fail(problem,"端口没有可用的值域");
        return true;
    }

    bool Accept(const Scalar& value,std::string& error) const {
        const auto& raw=value.StorageValue();
        if (kind=="text") return std::holds_alternative<std::string>(raw) || Fail(error,"需要文本");
        if (kind=="bool") return std::holds_alternative<bool>(raw) || Fail(error,"需要开关值");
        if (!value.IsNumeric() || !typed::Valid(value)) return Fail(error,"需要有效数值");
        if (kind=="int") {
            const auto* n=std::get_if<core::i64>(&raw);
            if (!n) return Fail(error,"需要整数");
            if (*n%multiple) return Fail(error,"整数必须可被 "+std::to_string(multiple)+" 整除");
        }
        if (kind=="real" && !std::holds_alternative<double>(raw)) return Fail(error,"需要实数");
        const double n=typed::Real(value);
        if ((low && n<*low) || (high && n>*high)) return Fail(error,"数值超出端口范围");
        return true;
    }

    // Values flow from supplied to expected. Inputs and outputs therefore
    // compare in opposite directions when matching two model contracts.
    bool Allows(const PortContract& supplied,std::string& error,bool accuracy=true) const {
        if (kind!=supplied.kind && !(kind=="number" && supplied.Numeric()))
            return Fail(error,"类型不匹配 · "+supplied.kind+" → "+kind);
        if (!semantic.empty() && semantic!=supplied.semantic) return Fail(error,"语义不匹配 · 需要 "+semantic);
        if (!unit.empty() && unit!=supplied.unit) return Fail(error,"单位不匹配 · 需要 "+unit);
        if (low && (!supplied.low || *supplied.low<*low)) return Fail(error,"来源可能低于接收范围");
        if (high && (!supplied.high || *supplied.high>*high)) return Fail(error,"来源可能高于接收范围");
        if (multiple>1 && supplied.multiple%multiple) return Fail(error,"来源不能保证整除");
        if (accuracy && absolute_error && (!supplied.absolute_error || *supplied.absolute_error>*absolute_error))
            return Fail(error,"来源没有满足所需的绝对误差上界");
        return true;
    }
};

struct ModelContract {
    using Scalar=kernel::PropertyValue;
    using Value=core::Value;
    std::vector<PortContract> inputs;
    PortContract output;
    Value spec;

    bool Read(const Value& raw,const Value::Array& ports,std::string& error) {
        const auto* fields=std::get_if<Value::Object>(&raw.data);
        const auto* parameters=core::Member(raw,"inputs");
        const auto* entries=parameters?std::get_if<Value::Object>(&parameters->data):nullptr;
        const auto* result=core::Member(raw,"output");
        if (!fields || fields->size()!=2 || !entries || entries->size()!=ports.size() || !result)
            return PortContract::Fail(error,"契约应包含全部 inputs 端口和一个 output");
        inputs.clear();
        for (const auto& key:ports) {
            const auto* name=std::get_if<std::string>(&key.data);
            const auto* entry=name?core::Member(*parameters,*name):nullptr;
            if (!entry) return PortContract::Fail(error,"输入名称与模型契约不一致");
            if (!inputs.emplace_back().Read(*entry,true,error))
                return PortContract::Fail(error,"输入 "+*name+" · "+error);
        }
        if (!output.Read(*result,false,error)) return PortContract::Fail(error,"输出 · "+error);
        spec=raw;
        return true;
    }

    bool Compatible(const ModelContract& requested,std::string& error) const {
        if (requested.inputs.size()!=inputs.size()) return PortContract::Fail(error,"端口数量不同");
        for (std::size_t i=0;i<inputs.size();++i) {
            const auto& declared=inputs[i];
            const auto& expected=requested.inputs[i];
            if (!expected.semantic.empty() && declared.semantic!=expected.semantic)
                return PortContract::Fail(error,"第 "+std::to_string(i+1)+" 个端口不具备所需语义 "+expected.semantic);
            if (!expected.unit.empty() && declared.unit!=expected.unit)
                return PortContract::Fail(error,"第 "+std::to_string(i+1)+" 个端口不具备所需单位 "+expected.unit);
            if (!declared.Allows(expected,error))
                return PortContract::Fail(error,"第 "+std::to_string(i+1)+" 个输入 · "+error);
            if (expected.gain && (!declared.gain || *declared.gain>*expected.gain))
                return PortContract::Fail(error,"未满足第 "+std::to_string(i+1)+" 个输入的误差放大上限");
        }
        return requested.output.Allows(output,error);
    }

    bool Accept(std::span<const Scalar> values,std::string& error) const {
        if (inputs.size()!=values.size()) return PortContract::Fail(error,"输入数量不符合模型契约");
        for (std::size_t i=0;i<values.size();++i) if (!inputs[i].Accept(values[i],error))
            return PortContract::Fail(error,"第 "+std::to_string(i+1)+" 个输入 · "+error);
        return true;
    }

    static bool Merge(PortContract& current,const PortContract& required,std::string& error) {
        if (current.kind.empty()) {current=required;current.gain.reset();return true;}
        const auto same=[](std::string& current_id,const std::string& extra) {
            if (current_id.empty()) current_id=extra;
            return extra.empty() || current_id==extra;
        };
        if (!same(current.semantic,required.semantic) || !same(current.unit,required.unit))
            return PortContract::Fail(error,"同一个外部端口接入了含义或单位不同的参数");
        if (current.kind=="number" && required.Numeric()) current.kind=required.kind;
        if (current.kind!=required.kind && !(required.kind=="number" && current.Numeric()))
            return PortContract::Fail(error,"同一个外部端口接入了类型不一致的参数");
        if (required.low && (!current.low || *current.low<*required.low)) current.low=required.low;
        if (required.high && (!current.high || *current.high>*required.high)) current.high=required.high;
        if (required.absolute_error && (!current.absolute_error || *current.absolute_error>*required.absolute_error))
            current.absolute_error=required.absolute_error;
        const auto a=current.multiple/std::gcd(current.multiple,required.multiple);
        if (a>9007199254740991LL/required.multiple)
            return PortContract::Fail(error,"外部端口的整除要求没有可表示的公倍数");
        current.multiple=a*required.multiple;
        if (current.low && current.high && *current.low>*current.high)
            return PortContract::Fail(error,"外部端口的范围没有交集");
        return true;
    }

    static Value Describe(const PortContract& port) {
        Value::Object fields{{"kind",Value(port.kind)}};
        if (!port.semantic.empty()) fields.emplace_back("semantic",Value(port.semantic));
        if (!port.unit.empty()) fields.emplace_back("unit",Value(port.unit));
        if (port.low) fields.emplace_back("min",typed::ToJson(Scalar(*port.low)));
        if (port.high) fields.emplace_back("max",typed::ToJson(Scalar(*port.high)));
        if (port.multiple!=1) fields.emplace_back("multiple",Value(core::Decimal{std::to_string(port.multiple)}));
        if (port.absolute_error) fields.emplace_back("absolute_error",typed::ToJson(Scalar(*port.absolute_error)));
        if (port.gain) fields.emplace_back("gain",typed::ToJson(Scalar(*port.gain)));
        return Value(std::move(fields));
    }

    // The outer ports of a composed model are the intersection of the
    // contracts actually attached to them. Do not invent missing endpoints.
    static bool Compose(Value& model,std::string& error) {
        if (core::Member(model,"contract")) return true;
        const auto* items=core::Member(model,"nodes");
        const auto* list=items?std::get_if<Value::Array>(&items->data):nullptr;
        if (!list) return true;
        const auto* names=core::Member(model,"inputs");
        const auto* ports=names?std::get_if<Value::Array>(&names->data):nullptr;
        const auto* final=core::Member(model,"output");
        if (!ports || !final) return true;
        std::map<std::string,PortContract> sources;
        std::optional<PortContract> receiver;
        for (const auto& item:*list) {
            const auto* child=core::Member(item,"model");
            const auto* links=core::Member(item,"arguments");
            const auto* contract=child?core::Member(*child,"contract"):nullptr;
            const auto* inputs=contract?core::Member(*contract,"inputs"):nullptr;
            const auto* args=links?std::get_if<Value::Object>(&links->data):nullptr;
            if (!args || !inputs) continue;
            for (const auto& [slot,argument]:*args) {
                std::string name;
                if (!core::common_detail::ReadString(argument,"input",name)) continue;
                const auto* data=core::Member(*inputs,slot);
                PortContract spec;
                if (!data || !spec.Read(*data,true,error) || !Merge(sources[name],spec,error)) {
                    error="组合输入 "+name+" · "+error;
                    return false;
                }
            }
            const auto* key=core::Member(item,"id");
            if (key && *key==*final) {
                const auto* output=core::Member(*contract,"output");
                if (!output || !receiver.emplace().Read(*output,false,error)) return false;
                // A leaf's own implementation error is not a guarantee for
                // the whole graph. A composite bound must cover every edge.
                receiver->absolute_error.reset();
            }
        }
        if (!receiver || sources.size()!=ports->size()) return true;
        Value::Object named;
        for (const auto& port:*ports) {
            const auto* id=std::get_if<std::string>(&port.data);
            if (!id || !sources.contains(*id)) return true;
            named.emplace_back(*id,Describe(sources.at(*id)));
        }
        std::get<Value::Object>(model.data).emplace_back("contract",Value(Value::Object{
            {"inputs",Value(std::move(named))},{"output",Describe(*receiver)}}));
        return true;
    }

    static Value Schema() {
        using Object=Value::Object;
        using Array=Value::Array;
        const auto text=Value(Object{{"type",Value("string")}});
        const auto n=Value(Object{{"type",Value("number")}});
        const auto nonnegative=Value(Object{{"type",Value("number")},{"minimum",Value(core::Decimal{"0"})}});
        const auto row=[&](bool input) {
            Object fields{{"kind",Value(Object{{"type",Value("string")},{"enum",Value(Array{
                Value("int"),Value("real"),Value("number"),Value("bool"),Value("text")})}})},
                {"unit",text},{"semantic",text},{"min",n},{"max",n},{"absolute_error",nonnegative},
                {"multiple",Value(Object{{"type",Value("integer")},{"minimum",Value(core::Decimal{"1"})}})}};
            if (input) fields.emplace_back("gain",nonnegative);
            return Value(Object{{"type",Value("object")},{"required",Value(Array{Value("kind")})},
                {"properties",Value(std::move(fields))},{"additionalProperties",Value(false)}});
        };
        return Value(Object{{"type",Value("object")},{"required",Value(Array{Value("inputs"),Value("output")})},
            {"additionalProperties",Value(false)},{"properties",Value(Object{
                {"inputs",Value(Object{{"type",Value("object")},{"additionalProperties",row(true)}})},
                {"output",row(false)}})}});
    }
};

// The offset is expressed in destination units. Integer conversions
// preserve exactness, including when the unreduced product would overflow.
struct UnitConversion {
    core::i64 numerator{1},denominator{1},offset{};
    bool exact{};

    bool Read(const core::Value& spec,const ModelContract& signature,std::string& error) {
        const auto* fields=std::get_if<core::Value::Object>(&spec.data);
        if (!fields || signature.inputs.size()!=1 || !signature.inputs.front().Numeric() ||
            !signature.output.Numeric() || signature.output.kind=="number" ||
            signature.inputs.front().semantic.empty() || signature.inputs.front().semantic!=signature.output.semantic ||
            signature.inputs.front().unit.empty() || signature.output.unit.empty())
            return PortContract::Fail(error,"换算需要一个数值输入、一个明确的数值输出、相同的语义和两端单位");
        const auto read=[&](const core::Value& value,core::i64& n){
            const auto* number=std::get_if<core::Decimal>(&value.data);
            return number && core::ParseJsonInteger(number->text,n) && n>=-9007199254740991LL && n<=9007199254740991LL;
        };
        for (const auto& [key,number]:*fields) {
            if (key=="numerator" && read(number,numerator) && numerator) continue;
            if (key=="denominator" && read(number,denominator) && denominator>0) continue;
            if (key=="offset" && read(number,offset)) continue;
            return PortContract::Fail(error,"换算需要非零整数分子、正整数分母和整数偏移");
        }
        if (!core::Member(spec,"numerator") || !core::Member(spec,"denominator"))
            return PortContract::Fail(error,"请给出换算比例");
        const auto divisor=std::gcd(numerator,denominator);
        numerator/=divisor;
        denominator/=divisor;
        exact=signature.output.kind=="int";
        const auto& source=signature.inputs.front();
        if (exact && source.kind!="int") return PortContract::Fail(error,"精确整数换算的输入需要整数");
        if (source.gain && *source.gain<std::abs(static_cast<double>(numerator)/static_cast<double>(denominator)))
            return PortContract::Fail(error,"输入误差放大上界低于实际换算比例");
        return true;
    }

    bool Run(std::span<const kernel::PropertyValue> values,kernel::PropertyValue& output,std::string& error) const {
        using Scalar=kernel::PropertyValue;
        if (values.size()!=1 || !values.front().IsNumeric() || !typed::Valid(values.front()))
            return PortContract::Fail(error,"换算需要一个有限数值");
        if (exact) {
            const auto* value=std::get_if<core::i64>(&values.front().StorageValue());
            if (!value || *value%denominator) return PortContract::Fail(error,"无法精确表示为目标单位的整数");
            const auto n=*value/denominator;
            if (std::abs(n)>18014398509481982LL/std::abs(numerator))
                return PortContract::Fail(error,"换算结果超出可精确表示的范围");
            output=Scalar(n*numerator+offset);
        } else {
            const auto factor=static_cast<double>(numerator)/static_cast<double>(denominator);
            output=Scalar(std::fma(typed::Real(values.front()),factor,static_cast<double>(offset)));
        }
        return typed::Valid(output) || PortContract::Fail(error,"换算结果超出可表示的范围");
    }
};

} // namespace worldloom::apps::computation
