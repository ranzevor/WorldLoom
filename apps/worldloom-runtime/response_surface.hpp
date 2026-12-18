#pragma once

#include "typed_expression.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace worldloom::apps::computation {

// A portable numeric function. Both authored tables and calibrated surfaces
// evaluate solely from the coefficients carried by their content version.
class ResponseSurface {
    using Value=core::Value;
    using Scalar=typed::Scalar;
    using Array=Value::Array;
    std::string family_,outside_,result_;
    std::vector<double> lower_,upper_,coefficients_,abscissa_,values_,slopes_;
    double threshold_{};

    static bool ArrayOfNumbers(const Value& data,std::string_view key,std::vector<double>& numbers) {
        const auto* field=core::Member(data,key);
        const auto* entries=field?std::get_if<Array>(&field->data):nullptr;
        if (!entries || entries->size()>4096) return false;
        for (const auto& entry:*entries) {
            const auto n=Number(entry);
            if (!n) return false;
            numbers.push_back(*n);
        }
        return true;
    }

    static std::string Option(const Value& data,std::string_view key) {
        const auto* raw=core::Member(data,key);
        const auto* text=raw?std::get_if<std::string>(&raw->data):nullptr;
        return text?*text:"";
    }

    static double Endpoint(double h0,double h1,double d0,double d1) {
        const auto slope=((2*h0+h1)*d0-h0*d1)/(h0+h1);
        if ((slope>0)!=(d0>0) || d0==0) return 0.;
        if ((d0>0)!=(d1>0) && std::abs(slope)>std::abs(3*d0)) return 3*d0;
        return slope;
    }

    bool Curve(std::string& error) {
        const auto n=values_.size();
        if (n<2 || abscissa_.size()!=n) return typed::Fail(error,"横坐标与数值需要等长，至少两组节点");
        std::vector<double> widths(n-1),delta(n-1);
        for (std::size_t i=0;i+1<n;++i) {
            const auto h=abscissa_[i+1]-abscissa_[i];
            if (!(h>0)) return typed::Fail(error,"插值节点的横坐标必须严格递增");
            widths[i]=h;
            delta[i]=(values_[i+1]-values_[i])/h;
            if (!std::isfinite(delta[i])) return typed::Fail(error,"插值节点间距过小");
        }
        lower_.push_back(abscissa_.front());
        upper_.push_back(abscissa_.back());
        slopes_.assign(n,delta.front());
        slopes_.back()=delta.back();
        if (n==2 || family_=="linear_spline") return true;
        slopes_.front()=Endpoint(widths[0],widths[1],delta[0],delta[1]);
        slopes_.back()=Endpoint(widths[n-2],widths[n-3],delta[n-2],delta[n-3]);
        for (std::size_t i=1;i+1<n;++i) {
            const auto left=delta[i-1],right=delta[i];
            if (!left || !right || (left>0)!=(right>0)) slopes_[i]=0;
            else {
                const auto a=2*widths[i]+widths[i-1],b=widths[i]+2*widths[i-1];
                slopes_[i]=(a+b)/(a/left+b/right);
            }
        }
        if (!std::all_of(slopes_.begin(),slopes_.end(),[](double slope){return std::isfinite(slope);}))
            return typed::Fail(error,"插值斜率超过数值范围");
        return true;
    }

    double Sample(double x) const {
        if (x<=abscissa_.front()) return values_.front()+(x-abscissa_.front())*slopes_.front();
        if (x>=abscissa_.back()) return values_.back()+(x-abscissa_.back())*slopes_.back();
        const auto j=static_cast<std::size_t>(std::upper_bound(abscissa_.begin(),abscissa_.end(),x)-abscissa_.begin());
        const auto i=j-1;
        const auto h=abscissa_[j]-abscissa_[i],t=(x-abscissa_[i])/h;
        if (family_=="linear_spline") return std::lerp(values_[i],values_[j],t);
        const auto s=1.-t;
        return (1+2*t)*s*s*values_[i]+t*s*s*h*slopes_[i]+t*t*(3-2*t)*values_[j]-t*t*s*h*slopes_[j];
    }

public:
    static std::optional<double> Number(const Value& value) {
        const auto* n=std::get_if<core::Decimal>(&value.data);
        if (!n) return std::nullopt;
        double v{};
        const auto* end=n->text.data()+n->text.size();
        const auto r=std::from_chars(n->text.data(),end,v);
        if (r.ec!=std::errc{} || r.ptr!=end || !std::isfinite(v) || std::abs(v)>static_cast<double>(typed::exact))
            return std::nullopt;
        return v;
    }

    static std::size_t Terms(std::size_t arity,bool quadratic) {
        return 1+arity+(quadratic?arity*(arity+1)/2:0);
    }

    static double Scale(double number,double low,double high) {
        return high==low ? 0. : 2.*((number-low)/(high-low)) - 1.;
    }

    bool Read(const Value& data,std::size_t arity,std::string& error) {
        const auto* object=std::get_if<Value::Object>(&data.data);
        if (!object || !arity || arity>16) return typed::Fail(error,"响应模型需要 1 至 16 个数值端口");
        family_=Option(data,"family");
        outside_=Option(data,"outside");
        result_=Option(data,"result");
        const bool curve=family_=="linear_spline" || family_=="monotone_cubic";
        for (const auto& [key,_]:*object) {
            if (key=="family" || key=="outside" || key=="result" || (key=="threshold" && result_=="flag")) continue;
            if (curve ? (key=="x" || key=="y") : (key=="lower" || key=="upper" || key=="coefficients")) continue;
            return typed::Fail(error,"响应模型含有未声明的参数 "+key);
        }
        if (outside_!="hold" && outside_!="extend" && outside_!="reject")
            return typed::Fail(error,"域外取值必须指定 hold、extend 或 reject");
        if (result_=="flag") {
            const auto* cut=core::Member(data,"threshold");
            const auto n=cut?Number(*cut):std::nullopt;
            if (!n) return typed::Fail(error,"逻辑结果需要有效的阈值");
            threshold_=*n;
        } else if (result_!="real" && result_!="nearest" && result_!="floor" && result_!="ceil")
            return typed::Fail(error,"请选择小数、整数舍入或逻辑输出");
        if (curve) {
            if (arity!=1 || !ArrayOfNumbers(data,"x",abscissa_) || !ArrayOfNumbers(data,"y",values_))
                return typed::Fail(error,"分段曲线需要一个输入及数值数组 x 和 y");
            return Curve(error);
        }
        if (family_!="linear" && family_!="quadratic") return typed::Fail(error,"未知的响应函数类型");
        if (!ArrayOfNumbers(data,"lower",lower_) || !ArrayOfNumbers(data,"upper",upper_) ||
            !ArrayOfNumbers(data,"coefficients",coefficients_) || lower_.size()!=arity || upper_.size()!=arity ||
            coefficients_.size()!=Terms(arity,family_=="quadratic")) return typed::Fail(error,"响应范围与系数数量不匹配");
        for (std::size_t i=0;i<arity;++i)
            if (lower_[i]>upper_[i]) return typed::Fail(error,"响应模型输入下限高于上限");
        return true;
    }

    bool Evaluate(std::span<const double> args,double& value,std::string& error) const {
        if (args.size()!=lower_.size()) return typed::Fail(error,"响应模型输入数量不匹配");
        std::array<double,16> x{};
        for (std::size_t i=0;i<args.size();++i) {
            auto v=args[i];
            if (!std::isfinite(v)) return typed::Fail(error,"响应模型需要有限数值");
            const auto low=lower_[i],high=upper_[i];
            if (v<low || v>high) {
                if (outside_=="reject") return typed::Fail(error,"端口 "+std::to_string(i+1)+" 取值超出响应范围");
                if (outside_=="hold") v=std::clamp(v,low,high);
            }
            x[i]=abscissa_.empty()?Scale(v,low,high):v;
        }
        if (!abscissa_.empty()) value=Sample(x[0]);
        else {
            value=coefficients_[0];
            std::size_t k=1;
            for (std::size_t i=0;i<args.size();++i) value+=x[i]*coefficients_[k++];
            if (family_=="quadratic")
                for (std::size_t i=0;i<args.size();++i)
                    for (std::size_t j=i;j<args.size();++j) value+=x[i]*x[j]*coefficients_[k++];
        }
        if (!std::isfinite(value) || std::abs(value)>static_cast<double>(typed::exact))
            return typed::Fail(error,"响应结果超出数值范围");
        return true;
    }

    bool Run(std::span<const Scalar> args,Scalar& out,std::string& error) const {
        std::array<double,16> numbers{};
        if (args.size()>numbers.size()) return typed::Fail(error,"响应模型输入太多");
        for (std::size_t i=0;i<args.size();++i) {
            if (!args[i].IsNumeric() || !typed::Valid(args[i])) return typed::Fail(error,"响应模型输入需要数值");
            numbers[i]=typed::Real(args[i]);
        }
        double value{};
        if (!Evaluate(std::span<const double>(numbers.data(),args.size()),value,error)) return false;
        out=Output(value);
        return true;
    }

    [[nodiscard]] Scalar Output(double value) const {
        if (result_=="flag") return Scalar(value>=threshold_);
        if (result_=="real") return Scalar(value);
        const auto whole=result_=="floor"?std::floor(value):result_=="ceil"?std::ceil(value):std::round(value);
        return Scalar(static_cast<core::i64>(whole));
    }
};

} // namespace worldloom::apps::computation
