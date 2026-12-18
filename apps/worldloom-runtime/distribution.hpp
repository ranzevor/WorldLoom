#pragma once

#include "typed_expression.hpp"
#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/sha256.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <optional>
#include <set>
#include <span>
#include <string_view>

namespace worldloom::apps::computation {

// A draw belongs to its declared stream and key tuple. No evaluation advances
// shared state, including speculative steps, retries, field tiles and RK stages.
class Distribution {
    using Value=core::Value;
    using Scalar=typed::Scalar;
    using I=core::i64;
    using U=core::u64;
    using Size=std::size_t;
    using Keys=std::initializer_list<std::string_view>;

    struct Parameter {
        std::optional<Size> index;
        Scalar constant;

        const Scalar& At(std::span<const Scalar> values) const {return index?values[*index]:constant;}
    };
    struct Outcome {Parameter weight,value;};

    std::string kind_,seed_,stream_;
    std::vector<Size> coordinates_;
    Parameter minimum_,maximum_,probability_;
    std::vector<Outcome> outcomes_;

    static bool Only(const Value& object,Keys names) {
        const auto* fields=std::get_if<Value::Object>(&object.data);
        return fields && std::all_of(fields->begin(),fields->end(),[&](const auto& item) {
            return std::find(names.begin(),names.end(),item.first)!=names.end();
        });
    }
    static bool Exact(const Scalar& value,I& result) {
        const auto* integer=std::get_if<I>(&value.StorageValue());
        if (!integer || *integer< -typed::exact || *integer>typed::exact) return false;
        result=*integer;
        return true;
    }
    static bool Numeric(const Scalar& value) {
        return value.IsNumeric() && typed::Valid(value) && std::isfinite(typed::Real(value));
    }
    static bool Word(std::string_view payload,U& word) {
        const auto digest=core::Sha256::HashPrefixedHex(std::string(payload));
        if (digest.size()<16) return false;
        const auto* start=digest.data()+digest.size()-16;
        const auto result=std::from_chars(start,start+16,word,16);
        return result.ec==std::errc{} && result.ptr==start+16;
    }
    static bool Below(const std::string& payload,U word,U span,U& index) {
        // Discard the incomplete block instead of biasing smaller residues.
        const U skip=(U{0}-span)%span;
        for (U i=1;word<skip;++i)
            if (!Word(payload+"/"+std::to_string(i),word)) return false;
        index=word%span;
        return true;
    }

public:
    bool Read(const Value& config,const Value::Array& ports,std::string& issue) {
        const auto fail=[&](std::string text){issue=std::move(text);return false;};
        using core::Member;
        if (ports.empty() || !core::common_detail::ReadString(config,"kind",kind_) ||
            !core::common_detail::ReadString(config,"seed",seed_) || !core::ValidUtf8(seed_,256) || seed_.empty() ||
            !core::common_detail::ReadString(config,"stream",stream_) || !core::ValidUtf8(stream_,96) ||
            stream_.find_first_not_of(" \t\r\n")==stream_.npos)
            return fail("概率模型需要种子、流名称及至少一个用于抽取的输入端口");
        std::set<Size> used;
        const auto bind=[&](const Value& name,std::optional<Size>& result) {
            const auto port=std::find(ports.begin(),ports.end(),name);
            if (port==ports.end()) return false;
            result=static_cast<Size>(port-ports.begin());
            used.insert(*result);
            return true;
        };
        const auto read=[&](const Value& object,const char* key,Parameter& parameter) {
            const auto* value=Member(object,key);
            if (!value) return false;
            if (const auto* port=Member(*value,"input")) return Only(*value,{"input"}) && bind(*port,parameter.index);
            return typed::FromJson(*value,parameter.constant);
        };
        if (const auto* keys=Member(config,"keys")) {
            const auto* list=std::get_if<Value::Array>(&keys->data);
            if (!list || list->empty() || list->size()>ports.size()) return fail("请选择用于抽取的端口");
            for (const auto& name:*list) {
                std::optional<Size> index;
                if (!bind(name,index) || used.size()!=coordinates_.size()+1) return fail("抽取键的端口未声明或重复");
                coordinates_.push_back(*index);
            }
        } else for (Size i=0;i<ports.size();++i) {coordinates_.push_back(i);used.insert(i);}
        if (kind_=="integer" || kind_=="uniform") {
            if (!Only(config,{"kind","stream","seed","keys","min","max"}) ||
                !read(config,"min",minimum_) || !read(config,"max",maximum_))
                return fail("均匀抽取需要上下界");
            for (const auto* port:{&minimum_,&maximum_}) if (!port->index) {
                I n{};
                if (!Numeric(port->constant) || (kind_=="integer" && !Exact(port->constant,n)))
                    return fail("上下界需要相应类型的数值");
            }
            if (!minimum_.index && !maximum_.index &&
                (typed::Real(minimum_.constant)>typed::Real(maximum_.constant) ||
                 (kind_=="uniform" && typed::Real(minimum_.constant)==typed::Real(maximum_.constant))))
                return fail("均匀抽取的区间为空");
        } else if (kind_=="bernoulli") {
            if (!Only(config,{"kind","stream","seed","keys","probability"}) ||
                !read(config,"probability",probability_) || (!probability_.index &&
                (!Numeric(probability_.constant) || typed::Real(probability_.constant)<0 || typed::Real(probability_.constant)>1)))
                return fail("概率应为 0 至 1 的数值或已声明的端口");
        } else if (kind_=="choice") {
            const auto* source=Member(config,"outcomes");
            const auto* rows=source?std::get_if<Value::Array>(&source->data):nullptr;
            if (!Only(config,{"kind","stream","seed","keys","outcomes"}) || !rows || rows->empty() || rows->size()>256)
                return fail("加权抽取需要 1 至 256 个候选");
            bool nonzero=false;
            U total{};
            for (const auto& row:*rows) {
                auto& outcome=outcomes_.emplace_back();
                if (!Only(row,{"value","weight"}) || !read(row,"value",outcome.value) || !read(row,"weight",outcome.weight))
                    return fail("每个候选需要结果值和权重");
                if (!outcome.weight.index) {
                    I weight{};
                    if (!Exact(outcome.weight.constant,weight) || weight<0 ||
                        static_cast<U>(weight)>static_cast<U>(typed::exact)-total) return fail("权重需要非负整数且合计不能越界");
                    total+=static_cast<U>(weight);
                    if (weight>0) nonzero=true;
                } else nonzero=true;
            }
            if (!nonzero) return fail("至少需要一个权重大于零的候选");
        } else return fail("未知的概率分布");
        return used.size()==ports.size() || fail("有输入既未用于抽取也未绑定分布参数");
    }

    bool Run(std::span<const Scalar> args,Scalar& out,std::string& issue) const {
        const auto fail=[&](std::string value){issue=std::move(value);return false;};
        Value::Array key{Value(seed_),Value(stream_)};
        for (const auto i:coordinates_) {
            if (i>=args.size() || !typed::Valid(args[i])) return fail("抽取键需要有效的标量输入");
            key.push_back(typed::ToJson(args[i]));
        }
        std::string bytes;
        U word{};
        if (core::SerializeCanonicalJson(Value(std::move(key)),bytes)!=core::JsonError::NONE || !Word(bytes,word))
            return fail("无法编码抽取键");
        const auto unit=static_cast<double>(word>>11)*0x1.0p-53;
        if (kind_=="integer") {
            I low{},high{};
            U index{};
            if (!Exact(minimum_.At(args),low) || !Exact(maximum_.At(args),high) || high<low ||
                !Below(bytes,word,static_cast<U>(high-low)+1,index)) return fail("整数抽取的上下界无效");
            out=Scalar(low+static_cast<I>(index));
        } else if (kind_=="uniform") {
            const auto& lo=minimum_.At(args);
            const auto& hi=maximum_.At(args);
            if (!Numeric(lo) || !Numeric(hi) || typed::Real(lo)>=typed::Real(hi)) return fail("连续抽取上界必须大于下界");
            const auto low=typed::Real(lo),high=typed::Real(hi);
            out=Scalar((std::min)(std::lerp(low,high,unit),std::nextafter(high,low)));
        } else if (kind_=="bernoulli") {
            const auto& p=probability_.At(args);
            if (!Numeric(p) || typed::Real(p)<0 || typed::Real(p)>1) return fail("当前概率不在 0 至 1 之间");
            out=Scalar(unit<typed::Real(p));
        } else {
            U total{},index{};
            for (const auto& row:outcomes_) {
                I weight{};
                if (!Exact(row.weight.At(args),weight) || weight<0 ||
                    static_cast<U>(weight)>static_cast<U>(typed::exact)-total) return fail("当前权重无效");
                total+=static_cast<U>(weight);
            }
            if (!total || !Below(bytes,word,total,index)) return fail("当前没有可选结果");
            for (const auto& row:outcomes_) {
                const auto weight=static_cast<U>(std::get<I>(row.weight.At(args).StorageValue()));
                if (index<weight) {out=row.value.At(args);break;}
                index-=weight;
            }
        }
        return typed::Valid(out) || fail("抽取结果超出属性范围");
    }
};

} // namespace worldloom::apps::computation
