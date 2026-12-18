#pragma once

#include "typed_expression.hpp"
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace worldloom::apps::computation {

class AdaptiveBinding {
    using Value=core::Value;
    using Scalar=typed::Scalar;
    using Id=core::u32;
    using Integer=core::i64;
    struct Term {
        std::string feature;
        std::size_t port{};
        Id field{};
        double low{},high{};
    };
    std::vector<Term> terms_;
    std::vector<Id> writes_;
    Id observation_{},revision_{},enabled_{},sample_{},consumed_{};
    Integer updates_{};
    double rate_{},epsilon_{},limit_{};
    std::optional<double> cutoff_;
    bool apply_{};

    static bool Number(const Value& object,const char* name,double& value) {
        Scalar property;
        const auto* raw=core::Member(object,name);
        if (!raw || !typed::FromJson(*raw,property) || !property.IsNumeric()) return false;
        value=typed::Real(property);
        return std::isfinite(value);
    }
    static bool Positive(const Value& object,const char* name,auto& value) {
        const auto* raw=core::Member(object,name);
        const auto* integer=raw?std::get_if<core::Decimal>(&raw->data):nullptr;
        Integer number{};
        if (!integer || !core::ParseJsonInteger(integer->text,number) || number<=0 ||
            !std::in_range<std::remove_reference_t<decltype(value)>>(number)) return false;
        value=static_cast<std::remove_reference_t<decltype(value)>>(number);
        return true;
    }
    static bool Allowed(const Value& object,std::initializer_list<std::string_view> allowed) {
        const auto* fields=std::get_if<Value::Object>(&object.data);
        return fields && std::all_of(fields->begin(),fields->end(),[&](const auto& item) {
            return std::find(allowed.begin(),allowed.end(),item.first)!=allowed.end();
        });
    }
    static Value IdValue(Id field) {return Value(core::Decimal{std::to_string(field)});}
public:
    [[nodiscard]] const std::vector<Id>& Writes() const noexcept {return writes_;}
    [[nodiscard]] bool Configure(const Value& config,const Value::Array& ports,Id output,std::string& issue) {
        const auto fail=[&](const std::string& message){return typed::Fail(issue,message);};
        if (!Allowed(config,{"method","observation","revision","enabled","sample","consumed","rate",
                         "epsilon","max_delta","max_updates","cutoff","output","terms"}) ||
            !core::Member(config,"method") || *core::Member(config,"method")!=Value("normalized_lms") ||
            !Positive(config,"observation",observation_) || !Positive(config,"revision",revision_) ||
            !Positive(config,"max_updates",updates_) || updates_>typed::exact ||
            !Number(config,"rate",rate_) || rate_<=0 || rate_>=2 ||
            !Number(config,"epsilon",epsilon_) || epsilon_<=0 ||
            !Number(config,"max_delta",limit_) || limit_<=0 ||
            (core::Member(config,"enabled") && !Positive(config,"enabled",enabled_)) ||
            (core::Member(config,"cutoff") && (!Number(config,"cutoff",cutoff_.emplace()) || *cutoff_<=0)))
            return fail("运行校准需要观测与修订属性、0 到 2 之间的学习率、正的稳定项、调整幅度和更新上限");
        if (core::Member(config,"sample") || core::Member(config,"consumed")) {
            if (!Positive(config,"sample",sample_) || !Positive(config,"consumed",consumed_))
                return fail("按样本更新需要同时指定样本编号和已采用编号");
        }
        const auto* policy=core::Member(config,"output");
        if (!policy || (*policy!=Value("before") && *policy!=Value("after")))
            return fail("请指定按本次更新前还是更新后的权重输出");
        apply_=*policy==Value("after");
        std::set<Id> fields{output};
        for (const auto field:{observation_,revision_,enabled_,sample_,consumed_})
            if (field && !fields.insert(field).second) return fail("校准状态、样本、观测和输出需使用不同属性");
        writes_.push_back(revision_);
        if (consumed_) writes_.push_back(consumed_);
        const auto* raw=core::Member(config,"terms");
        const auto* list=raw?std::get_if<Value::Array>(&raw->data):nullptr;
        if (!list || list->empty() || list->size()>ports.size()+2) return fail("请设置至少一个可调权重");
        std::set<std::string> assigned;
        for (const auto& item:*list) {
            auto& term=terms_.emplace_back();
            const auto* key=core::Member(item,"feature");
            const auto* name=key?std::get_if<std::string>(&key->data):nullptr;
            if (!Allowed(item,{"field","feature","min","max"}) || !name || !assigned.insert(*name).second ||
                !Positive(item,"field",term.field) || !fields.insert(term.field).second ||
                !Number(item,"min",term.low) || !Number(item,"max",term.high) || term.high<=term.low)
                return fail("权重的属性和特征不能重复，并需要有效上下界");
            term.feature=*name;
            if (*name!="bias" && *name!="model") {
                if (!name->starts_with("port:")) return fail("特征使用 bias、model 或 port:端口名");
                const auto at=std::find(ports.begin(),ports.end(),Value(name->substr(5)));
                if (at==ports.end()) return fail("校准引用了不存在的输入端口 "+*name);
                term.port=static_cast<std::size_t>(at-ports.begin());
            }
            writes_.push_back(term.field);
        }
        return true;
    }

    [[nodiscard]] bool References(const std::map<Id,std::string>& fields,Id output,std::string& issue) const {
        const auto matches=[&](Id id,const char* kind) {return !id || (fields.contains(id) && fields.at(id)==kind);};
        if (!matches(output,"real") || (!matches(observation_,"int") && !matches(observation_,"real")) ||
            !matches(revision_,"int") || !matches(enabled_,"bool") || !matches(sample_,"int") || !matches(consumed_,"int"))
            return typed::Fail(issue,"校准观测值需为数值，输出为小数，修订和样本编号为整数，学习开关为布尔值");
        for (const auto& term:terms_) if (!matches(term.field,"real"))
            return typed::Fail(issue,"校准权重需要小数属性 "+std::to_string(term.field));
        return true;
    }

    void Dependencies(Value::Array& reads,kernel::PersistentIdentity owner) const {
        const auto field=[&](Id key,const std::string& name) {
            if (key) reads.emplace_back(Value::Object{{"entity",Value(std::to_string(owner.value))},
                {"field",IdValue(key)},{"port",Value(name)}});
        };
        field(revision_,"adaptation.revision");
        field(observation_,"adaptation.observation");
        field(enabled_,"adaptation.enabled");
        field(sample_,"adaptation.sample");
        field(consumed_,"adaptation.consumed");
        for (const auto& term:terms_) field(term.field,"adaptation."+term.feature);
    }

    [[nodiscard]] bool Update(const kernel::WorldSnapshot& snapshot,kernel::PersistentIdentity owner,
            std::span<const Scalar> input,Scalar& prediction,std::vector<kernel::StateMutation>& writes,
            Value* trace,std::string& issue) const {
        const auto fail=[&](const std::string& message){return typed::Fail(issue,message);};
        const auto read=[&](Id field){return snapshot.ReadField(owner,field);};
        const auto integer=[&](Id field,Integer& value) {
            const auto property=read(field);
            const auto* number=property?std::get_if<Integer>(&property->StorageValue()):nullptr;
            if (!number) return false;
            value=*number;
            return true;
        };
        Integer revision{},sample{},consumed{};
        if (!prediction.IsNumeric() || !typed::Valid(prediction) || !integer(revision_,revision) ||
            revision<0 || revision>typed::exact) return fail("运行校准需要数值预测和有效的状态修订");
        const auto observed=read(observation_);
        if (!observed || !observed->IsNumeric() || !typed::Valid(*observed)) return fail("无法读取校准观测值");
        const double observed_value=typed::Real(*observed),raw=typed::Real(prediction);
        bool enabled=true;
        if (enabled_) {
            const auto value=read(enabled_);
            const auto* flag=value?std::get_if<bool>(&value->StorageValue()):nullptr;
            if (!flag) return fail("无法读取学习开关");
            enabled=*flag;
        }
        if (sample_ && (!integer(sample_,sample) || !integer(consumed_,consumed)))
            return fail("无法读取样本编号");
        const auto status=!enabled?"frozen":revision>=updates_?"limit":sample_ && sample<=consumed?"seen":"updated";
        const bool update=std::string_view(status)=="updated";
        std::vector<double> features,weights;
        double before=raw,norm=std::sqrt(epsilon_);
        for (const auto& term:terms_) {
            const auto value=read(term.field);
            const auto* weight=value?std::get_if<double>(&value->StorageValue()):nullptr;
            if (!weight || !std::isfinite(*weight) || *weight<term.low || *weight>term.high)
                return fail("权重缺失或不在声明范围内 "+std::to_string(term.field));
            double feature=1;
            if (term.feature=="model") feature=raw;
            else if (term.feature!="bias") {
                if (term.port>=input.size() || !input[term.port].IsNumeric()) return fail("校准特征需要数值端口");
                feature=typed::Real(input[term.port]);
            }
            before=std::fma(*weight,feature,before);
            norm=std::hypot(norm,feature);
            weights.push_back(*weight);
            features.push_back(feature);
        }
        const double residual=observed_value-before;
        if (!std::isfinite(before) || !std::isfinite(residual) || !std::isfinite(norm) || norm<=0)
            return fail("校准预测超出可表示范围");
        const double gradient=cutoff_ ? std::clamp(residual,-*cutoff_,*cutoff_):residual;
        double after=raw;
        Value::Array terms;
        const auto store=[&](Id key,Scalar value) {
            writes.push_back({owner,key,kernel::MutationOp::SET,std::move(value)});
        };
        for (std::size_t i=0;i<terms_.size();++i) {
            const auto& term=terms_[i];
            double next=weights[i];
            if (update && features[i]!=0) {
                const double step=(gradient/norm)*(features[i]/norm)*rate_;
                if (std::isnan(step)) return fail("权重变化无法表示");
                next=std::clamp(next+std::clamp(step,-limit_,limit_),term.low,term.high);
            }
            if (update && next!=weights[i]) store(term.field,Scalar(next));
            after=std::fma(next,features[i],after);
            if (trace) terms.emplace_back(Value::Object{{"field",IdValue(term.field)},
                {"feature",Value(term.feature)},{"value",typed::ToJson(Scalar(features[i]))},
                {"before",typed::ToJson(Scalar(weights[i]))},{"after",typed::ToJson(Scalar(next))}});
        }
        if (!std::isfinite(after)) return fail("校准后的结果超出可表示范围");
        if (update) {
            store(revision_,Scalar(revision+1));
            if (consumed_) store(consumed_,Scalar(sample));
        }
        prediction=Scalar(apply_?after:before);
        if (trace) {
            Value::Object data{{"method",Value("normalized_lms")},{"status",Value(status)},
                {"output",Value(apply_?"after":"before")},{"base",typed::ToJson(Scalar(raw))},
                {"observed",typed::ToJson(*observed)},{"before",typed::ToJson(Scalar(before))},
                {"after",typed::ToJson(Scalar(after))},{"revision_field",IdValue(revision_)},
                {"revision",typed::ToJson(Scalar(revision+(update?1:0)))},{"terms",Value(std::move(terms))}};
            if (sample_) {
                data.emplace_back("sample",Value(std::to_string(sample)));
                data.emplace_back("consumed_field",IdValue(consumed_));
            }
            *trace=Value(std::move(data));
        }
        return true;
    }
};
} // namespace worldloom::apps::computation
