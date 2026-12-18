#pragma once
#include <worldloom/core/operation_progress.hpp>

#include "../worldloom-runtime/response_surface.hpp"
#include "authoring_schema.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <vector>

namespace worldloom::apps::authoring {

class Calibration {
    using Value=core::Value;
    using Array=Value::Array;
    using Object=Value::Object;
    using Surface=computation::ResponseSurface;
    using Vector=std::vector<double>;
    using Size=std::size_t;
    using Scalar=computation::typed::Scalar;
    struct Observation {
        Vector x;
        double value{},weight{1.};
    };
    std::vector<Observation> samples_;
    Vector low_,high_;
    const std::atomic_bool& cancelled_;
    core::u64& budget_;
    Size arity_{};
    std::string family_;
    bool quadratic_{};

    static bool Fail(std::string& error,std::string reason) {error=std::move(reason);return false;}
    static Value Real(double value) {return computation::typed::ToJson(Scalar(value));}
    static Value Count(Size value) {return computation::typed::ToJson(Scalar(static_cast<core::i64>(value)));}
    static Value Json(const Vector& data) {
        Array result;
        for (const auto number:data) result.push_back(Real(number));
        return Value(std::move(result));
    }
    static const Array* Items(const Value& row,const char* name) {
        const auto* value=core::Member(row,name);
        return value?std::get_if<Array>(&value->data):nullptr;
    }
    static bool Only(const Value& row,std::initializer_list<std::string_view> keys) {
        const auto* data=std::get_if<Object>(&row.data);
        return data && std::all_of(data->begin(),data->end(),[&](const auto& pair) {
            return std::find(keys.begin(),keys.end(),pair.first)!=keys.end();
        });
    }

    bool Read(const Array& rows,std::string& error) {
        if (rows.size()<2 || rows.size()>4096) return Fail(error,"数值建模需要 2 至 4096 组观测");
        low_.assign(arity_,(std::numeric_limits<double>::max)());
        high_.assign(arity_,-(std::numeric_limits<double>::max)());
        samples_.reserve(rows.size());
        for (const auto& row:rows) {
            if (cancelled_.load()) return false;
            const auto* args=Items(row,"args");
            const auto* expected=core::Member(row,"expected");
            const auto result=expected?Surface::Number(*expected):std::nullopt;
            const auto lead="第 "+std::to_string(samples_.size()+1)+" 组观测";
            if (!Only(row,{"args","expected","weight"}) || !args || args->size()!=arity_ || !result)
                return Fail(error,lead+"需要与端口数一致的输入及一个数值输出");
            auto& sample=samples_.emplace_back();
            sample.value=*result;
            if (const auto* weight=core::Member(row,"weight")) {
                const auto w=Surface::Number(*weight);
                if (!w || *w<=0.) return Fail(error,lead+"的权重必须为正数");
                sample.weight=*w;
            }
            for (Size i=0;i<arity_;++i) {
                const auto value=Surface::Number((*args)[i]);
                if (!value) return Fail(error,lead+"的输入必须是有限数值");
                low_[i]=(std::min)(low_[i],*value);
                high_[i]=(std::max)(high_[i],*value);
                sample.x.push_back(*value);
            }
        }
        return true;
    }

    // Update triangular R and Q^T y with one observation at a time. This
    // avoids forming the normal equations and squaring the condition number.
    static void Insert(std::vector<Vector>& upper,Vector& row) {
        const auto n=upper.size();
        for (Size i=0;i<n;++i) {
            if (row[i]==0.) continue;
            auto& pivot=upper[i];
            const double radius=std::hypot(pivot[i],row[i]);
            const double c=pivot[i]/radius,s=row[i]/radius;
            pivot[i]=radius;
            for (Size j=i+1;j<=n;++j) {
                const double old=pivot[j];
                pivot[j]=c*old+s*row[j];
                row[j]=-s*old+c*row[j];
            }
        }
    }

    bool Estimate(double ridge,Vector& weights,Vector& coefficients,std::string& error) {
        const auto n=Surface::Terms(arity_,quadratic_);
        const auto work=static_cast<core::u64>((samples_.size()+n)*n*(n+1)/32+samples_.size());
        if (budget_<work) return Fail(error,"响应曲面的输入项和观测数量超过本次计算额度");
        budget_-=work;
        std::vector<Vector> upper(n,Vector(n+1,0.));
        if (ridge>0.) for (Size i=1;i<n;++i) upper[i][i]=std::sqrt(ridge);
        Vector row(n+1);
        for (Size k=0;k<samples_.size();++k) {
            if (cancelled_.load()) return false;
            const auto& sample=samples_[k];
            row[0]=1.;
            for (Size i=0;i<arity_;++i) row[i+1]=Surface::Scale(sample.x[i],low_[i],high_[i]);
            if (quadratic_) {
                Size offset=arity_+1;
                for (Size i=1;i<=arity_;++i)
                    for (Size j=i;j<=arity_;++j) row[offset++]=row[i]*row[j];
            }
            row[n]=sample.value;
            const auto weight=std::sqrt(weights[k]);
            for (auto& value:row) value*=weight;
            Insert(upper,row);
        }
        const auto tolerance=(std::max)(std::numeric_limits<double>::min(),upper.front().front())*
            std::numeric_limits<double>::epsilon()*static_cast<double>((std::max)(n,samples_.size()))*8.;
        coefficients.assign(n,0.);
        for (Size count=n;count>0;--count) {
            const Size i=count-1;
            if (std::abs(upper[i][i])<=tolerance)
                return Fail(error,"观测无法独立确定各个系数。可补充不同输入的观测、减少变量或设置正则强度");
            auto v=upper[i][n];
            for (Size j=i+1;j<n;++j) v-=upper[i][j]*coefficients[j];
            v/=upper[i][i];
            if (!std::isfinite(v) || std::abs(v)>static_cast<double>(computation::typed::exact))
                return Fail(error,"曲面系数超出精确数值范围，请调整观测单位");
            coefficients[i]=v;
        }
        return true;
    }

    bool Spline(Object& curve,std::string& error) const {
        if (arity_!=1) return Fail(error,"分段插值只接受一个输入端口");
        std::map<double,std::pair<double,double>> nodes;
        for (const auto& sample:samples_) {
            auto& [weight,mean]=nodes[sample.x.front()];
            weight+=sample.weight;
            mean+=(sample.value-mean)*sample.weight/weight;
        }
        if (nodes.size()<2) return Fail(error,"需要至少两个不同的横坐标");
        Vector x,y;
        for (const auto& [at,pair]:nodes) {
            x.push_back(at);
            y.push_back(pair.second);
        }
        curve.emplace_back("x",Json(x));
        curve.emplace_back("y",Json(y));
        return true;
    }

    bool Regression(const Value& config,Object& surface,Size& iterations,std::string& error) {
        double ridge{},huber{};
        if (const auto* entry=core::Member(config,"ridge")) {
            const auto n=Surface::Number(*entry);
            if (!n || *n<0.) return Fail(error,"正则强度不能为负数");
            ridge=*n;
        }
        if (const auto* entry=core::Member(config,"huber")) {
            const auto n=Surface::Number(*entry);
            if (!n || *n<=0.) return Fail(error,"稳健估计的残差阈值必须大于零");
            huber=*n;
        }
        Vector weights,prior;
        for (const auto& sample:samples_) weights.push_back(sample.weight);
        surface.emplace_back("lower",Json(low_));
        surface.emplace_back("upper",Json(high_));
        surface.emplace_back("coefficients",Value(Array{}));
        for (Size pass=0;pass<(huber?16u:1u);++pass) {
            Vector coefficients;
            if (!Estimate(ridge,weights,coefficients,error)) return false;
            surface.back().second=Json(coefficients);
            ++iterations;
            core::OperationProgress::Report("估计响应系数",iterations,huber?16u:1u);
            if (!huber) break;
            if (!prior.empty()) {
                double difference=0.;
                for (Size i=0;i<prior.size();++i) {
                    const auto relative=std::abs(coefficients[i]-prior[i])/(1.+std::abs(prior[i]));
                    difference=(std::max)(difference,relative);
                }
                if (difference<1e-10) break;
            }
            prior=std::move(coefficients);
            Surface model;
            if (!model.Read(Value(surface),arity_,error)) return false;
            for (Size i=0;i<samples_.size();++i) {
                const auto& sample=samples_[i];
                double output{};
                if (!model.Evaluate(sample.x,output,error)) return false;
                const auto diff=std::abs(output-sample.value);
                weights[i]=diff<=huber?sample.weight:sample.weight*huber/diff;
            }
        }
        return true;
    }

public:
    Calibration(const std::atomic_bool& cancelled,core::u64& remaining):cancelled_(cancelled),budget_(remaining) {}

    bool Derive(Value& spec,Value& details,std::string& error) {
        using authoring_schema::Str;
        const auto* config=core::Member(spec,"synthesize");
        const auto* ports=Items(spec,"inputs");
        const auto* rows=config?Items(*config,"observations"):nullptr;
        if (!ports || ports->empty() || ports->size()>16 || !rows ||
            !Only(spec,{"id","version","description","inputs","profile","synthesize"}) ||
            (core::Member(spec,"profile") && Str(spec,"profile")!="typed" && Str(spec,"profile")!="response") ||
            !Only(*config,{"observations","family","outside","result","ridge","huber","threshold"}))
            return Fail(error,"请声明模型标识、版本、用途、数值端口和响应建模设置");
        arity_=ports->size();
        family_=Str(*config,"family");
        quadratic_=family_=="quadratic";
        const bool curve=family_=="linear_spline" || family_=="monotone_cubic";
        if (!curve && !quadratic_ && family_!="linear") return Fail(error,"未知的响应建模方式");
        if (curve && (core::Member(*config,"huber") || core::Member(*config,"ridge")))
            return Fail(error,"分段曲线直接按节点插值，无需正则或稳健估计设置");
        if (budget_<rows->size()) return Fail(error,"观测数量超过本次计算额度");
        budget_-=rows->size();
        if (!Read(*rows,error)) return false;
        Object surface{{"family",Value(family_)},
            {"outside",Value(core::Member(*config,"outside")?Str(*config,"outside"):"hold")},
            {"result",Value(core::Member(*config,"result")?Str(*config,"result"):"real")}};
        if (const auto* threshold=core::Member(*config,"threshold")) surface.emplace_back("threshold",*threshold);
        Size iterations{};
        if (curve) {
            if (!Spline(surface,error)) return false;
        } else if (!Regression(*config,surface,iterations,error)) return false;
        const Value coefficients(std::move(surface));
        Surface model;
        if (!model.Read(coefficients,arity_,error)) return false;
        double squared=0.,mass=0.,absolute=0.,maximum=0.;
        Array predictions;
        predictions.reserve(samples_.size());
        Size largest{};
        for (Size i=0;i<samples_.size();++i) {
            if (cancelled_.load()) return false;
            const auto& sample=samples_[i];
            double value{};
            if (!model.Evaluate(sample.x,value,error)) return false;
            const auto output=model.Output(value);
            predictions.push_back(computation::typed::ToJson(output));
            const auto difference=std::abs(value-sample.value);
            if (difference>maximum) {maximum=difference;largest=i;}
            squared+=sample.weight*difference*difference;
            absolute+=sample.weight*difference;
            mass+=sample.weight;
        }
        details=Value(Object{{"family",Value(family_)},{"observations",Count(samples_.size())},
            {"iterations",Count(iterations)},{"rmse",Real(std::sqrt(squared/mass))},{"mae",Real(absolute/mass)},
            {"max_error",Real(maximum)},{"largest_residual_at",Count(largest+1)},{"response",coefficients},
            {"predictions",Value(std::move(predictions))}});
        auto& fields=std::get<Object>(spec.data);
        std::erase_if(fields,[](const auto& item){return item.first=="synthesize" || item.first=="profile";});
        fields.emplace_back("profile",Value("response"));
        fields.emplace_back("response",coefficients);
        fields.emplace_back("tests",Value(Array{}));
        return true;
    }
};

} // namespace worldloom::apps::authoring
