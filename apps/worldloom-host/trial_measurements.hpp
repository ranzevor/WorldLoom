#pragma once

#include "host_app.hpp"
#include "authoring_pipeline.hpp"
#include "authoring_schema.hpp"
#include <worldloom/core/sha256.hpp>
#include <charconv>
#include <cmath>
#include <optional>
#include <utility>
#include <deque>
#include <map>
#include <vector>

namespace worldloom::apps::authoring {

class Measurements {
    using Value=core::Value;
    using Array=Value::Array;
    using Object=Value::Object;
    using Id=kernel::PersistentIdentity;
    using Time=kernel::WorldTime;
    using U=core::u64;
    struct Column {
        Id fixed{};
        core::u32 field{};
        bool clock{},step{};
        bool Read(const Value& spec,const HostedWorldSession& scene) {
            if (spec==Value("time")) {clock=true;return true;}
            if (spec==Value("step")) {step=true;return true;}
            const auto* key=&spec;
            if (const auto* ref=core::Member(spec,"field")) {
                key=ref;
                if (core::Member(spec,"entity") &&
                    (!sub_detail::ReadU64Json(spec,"entity",fixed.value) ||
                     !fixed.IsValid() || !scene.entity_labels.contains(fixed))) return false;
            }
            if (const auto* name=std::get_if<std::string>(&key->data)) {
                for (const auto& [n,definition]:scene.field_defs)
                    if (definition.name==*name || (!definition.semantic.empty() && definition.semantic==*name)) {
                        if (field) return false;
                        field=n;
                    }
                return field!=0;
            }
            U n{};
            const auto* value=std::get_if<core::Decimal>(&key->data);
            if (!value || !core::ParseJsonInteger(value->text,n) || !n || !std::in_range<core::u32>(n)) return false;
            field=static_cast<core::u32>(n);
            return scene.field_defs.contains(field);
        }
        std::optional<Value> Observe(const HostedWorldSession& scene,Id object,U index) const {
            if (clock) return sub_detail::DecI64(scene.ActiveRuntime()->GetWorldTime());
            if (step) return sub_detail::DecU64(index);
            const auto id=fixed.IsValid()?fixed:object;
            const auto entity=scene.entity_labels.find(id);
            if (entity==scene.entity_labels.end() || entity->second.retired) return {};
            const auto value=scene.ActiveRuntime()->ReadField(id,field);
            if (!value) return {};
            return authoring_pipeline::EditorValue(*value);
        }
    };
    struct Sample {
        Id subject;
        Time time{};
        U step{};
        Array inputs;
        std::size_t bytes{};
    };
    std::deque<Sample> pending_;
    Array observations_,sources_;
    std::map<std::string,std::string> outputs_;
    Value source_;
    std::vector<Column> fields_;
    Column target_,weight_;
    Id subject_{};
    std::string category_;
    U first_{},last_{},lag_{},stride_{1},limit_{32},dropped_{},retired_{},repeats_{},conflicts_{};
    bool compact_{},weighted_{},numbers_{},limited_{};
    std::size_t retained_{};
    static constexpr std::size_t bytes_limit=2*1024*1024;

    static bool Numeric(const Value& value) {return std::holds_alternative<core::Decimal>(value.data);}
    static bool Weight(const Value& value) {
        const auto* raw=std::get_if<core::Decimal>(&value.data);
        if (!raw) return false;
        double n{};
        const auto* p=raw->text.data();
        const auto read=std::from_chars(p,p+raw->text.size(),n);
        return read.ec==std::errc{} && read.ptr==p+raw->text.size() && n>0 && std::isfinite(n);
    }

    void Settle(const HostedWorldSession& scene,Sample sample,U step) {
        retained_-=sample.bytes;
        const auto entity=scene.entity_labels.find(sample.subject);
        if (entity==scene.entity_labels.end() || entity->second.retired) {++retired_;return;}
        auto output=target_.Observe(scene,sample.subject,step);
        if (!output || (numbers_ && !Numeric(*output))) {++dropped_;return;}
        auto weight=weighted_?weight_.Observe(scene,sample.subject,step):std::optional<Value>{};
        if (weighted_ && (!weight || !Weight(*weight))) {++dropped_;return;}
        auto args=Value(std::move(sample.inputs));
        const auto key=core::Sha256::HashPrefixedHex(authoring_schema::Json(args));
        const auto digest=core::Sha256::HashPrefixedHex(authoring_schema::Json(*output));
        if (const auto found=outputs_.find(key);found!=outputs_.end()) {
            if (found->second==digest) {++repeats_;if (compact_) return;}
            else ++conflicts_;
        } else outputs_.emplace(key,digest);
        Object record{{"args",std::move(args)},{"expected",std::move(*output)}};
        if (weight) record.emplace_back("weight",std::move(*weight));
        const auto bytes=authoring_schema::Json(Value(record)).size();
        if (observations_.size()>=limit_ || !bytes || retained_+bytes>bytes_limit) {limited_=true;return;}
        retained_+=bytes;
        observations_.emplace_back(std::move(record));
        sources_.emplace_back(Object{{"entity",Value(std::to_string(sample.subject.value))},
            {"name",Value(entity->second.name)},{"start",sub_detail::DecU64(sample.step)},
            {"end",sub_detail::DecU64(step)},{"time",sub_detail::DecI64(sample.time)},
            {"observed_at",sub_detail::DecI64(scene.ActiveRuntime()->GetWorldTime())}});
    }

public:
    explicit Measurements(const Value& spec):source_(spec) {}
    bool Begin(const HostedWorldSession& scene,U steps,std::string& issue) {
        using core::Member;
        const auto bad=[&](std::string why){issue=std::move(why);return false;};
        if (!scene.ActiveRuntime() || !scene.UsesRoleActions()) return bad("请从具有对象和属性的作品中采集观测");
        const auto* raw=Member(source_,"inputs");
        const auto* names=raw?std::get_if<Array>(&raw->data):nullptr;
        const auto* expected=Member(source_,"output");
        if (!names || names->empty() || names->size()>16 || !expected || !target_.Read(*expected,scene))
            return bad("需要 1 至 16 项输入和一项有效的输出读数");
        const auto setting=[&](const char* key,U& n) {
            return !Member(source_,key) || sub_detail::ReadU64Json(source_,key,n);
        };
        const auto flag=[&](const char* key,bool& state) {
            return !Member(source_,key) || core::common_detail::ReadBool(source_,key,state);
        };
        last_=steps;
        if (!setting("start",first_) || !setting("end",last_) || !setting("lag",lag_) ||
            !setting("stride",stride_) || !setting("limit",limit_) || !limit_ || limit_>4096 || !stride_ ||
            last_>steps || first_>last_ || lag_>last_-first_ || !flag("distinct",compact_) || !flag("numeric",numbers_))
            return bad("观测步距、滞后或时间区间无效，单次可取 1 至 4096 行");
        if (Member(source_,"entity") && (!setting("entity",subject_.value) || !subject_.IsValid() ||
            !scene.entity_labels.contains(subject_) || Member(source_,"category")))
            return bad("请选择来源对象或按分类采集");
        if (Member(source_,"category") && (!core::common_detail::ReadString(source_,"category",category_) || category_.empty()))
            return bad("对象分类需要名称");
        if (const auto* value=Member(source_,"weight")) {
            if (!weight_.Read(*value,scene) || compact_) return bad("权重需要有效读数，并保留重复样本");
            weighted_=true;
        }
        for (const auto& input:*names)
            if (!fields_.emplace_back().Read(input,scene)) return bad("观测输入的对象、属性名或语义无法唯一定位");
        OnStep(scene,0);
        return true;
    }

    void OnStep(const HostedWorldSession& scene,U step) {
        if (limited_ || step>last_) return;
        while (!pending_.empty() && pending_.front().step+lag_==step && !limited_) {
            Settle(scene,std::move(pending_.front()),step);
            pending_.pop_front();
        }
        if (step<first_ || (step-first_)%stride_ || lag_>last_-step || limited_) return;
        const auto take=[&](Id id) {
            const auto item=scene.entity_labels.find(id);
            if (item==scene.entity_labels.end() || item->second.retired) {++retired_;return;}
            Sample sample{id,scene.ActiveRuntime()->GetWorldTime(),step,{},0};
            for (const auto& field:fields_) {
                auto value=field.Observe(scene,id,step);
                if (!value || (numbers_ && !Numeric(*value))) {++dropped_;return;}
                sample.inputs.push_back(std::move(*value));
            }
            sample.bytes=authoring_schema::Json(Value(sample.inputs)).size();
            if (pending_.size()>=8192 || !sample.bytes || retained_+sample.bytes>bytes_limit) {limited_=true;return;}
            retained_+=sample.bytes;
            if (!lag_) Settle(scene,std::move(sample),step);
            else pending_.push_back(std::move(sample));
        };
        if (subject_.IsValid()) take(subject_);
        else for (const auto& [id,item]:scene.entity_labels) {
            if (limited_) break;
            if (item.retired || (!category_.empty() && category_!=item.category)) continue;
            take(id);
        }
    }

    Value Result() {
        using sub_detail::DecU64;
        return Value(Object{{"query",std::move(source_)},{"observations",Value(std::move(observations_))},
            {"sources",Value(std::move(sources_))},{"missing",DecU64(dropped_)},{"retired",DecU64(retired_)},
            {"repeats",DecU64(repeats_)},{"conflicts",DecU64(conflicts_)},{"limited",Value(limited_)}});
    }
};

} // namespace worldloom::apps::authoring
