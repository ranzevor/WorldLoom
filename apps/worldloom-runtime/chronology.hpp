#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/sha256.hpp>
#include <algorithm>
#include <array>
#include <map>
#include <iterator>
#include <memory>
#include <optional>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace worldloom::apps::chronology {

using core::i64;
using core::Value;
inline constexpr i64 exact=9007199254740991LL;

inline bool Identifier(std::string_view id) {
    return !id.empty() && id.size()<=64 && id.find_first_not_of(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")==id.npos;
}

inline bool Component(std::string_view part) {
    constexpr std::array choices{"tick","cycle","position","period","phase","ordinal","elapsed","length",
                                 "ratio","phase_ratio","entered","changed"};
    return std::find(choices.begin(),choices.end(),part)!=choices.end();
}

struct Point {
    i64 tick{},cycle{},position{},period{1},ordinal{1},elapsed{},length{1};
    std::string phase,title;
    bool entered{},changed{};
    [[nodiscard]] bool Starts(std::string_view event) const {
        return event.empty() || event=="sample" || (event=="tick" && changed) || (event=="phase" && entered) ||
               (event=="cycle" && cycle_started);
    }
    bool cycle_started{};
};

class Timeline {
    struct Epoch {
        i64 at{},origin{},numerator{1},denominator{1};
        bool Convert(i64 time,i64& tick) const {
            if (time<-exact || time>exact) return false;
            const auto delta=time-at;
            const auto whole=delta/denominator;
            const auto residue=(delta%denominator)*numerator;
            // Bound the whole part before multiplication. The residue product
            // is bounded by the rate limits and can be rounded toward -infinity.
            const auto magnitude=numerator<0?-numerator:numerator;
            if (magnitude && (whole>3*exact/magnitude || whole<-(3*exact/magnitude))) return false;
            tick=origin+whole*numerator+residue/denominator;
            if (residue%denominator<0) --tick;
            return tick>=-exact && tick<=exact;
        }
    };
    struct Phase {
        std::string id,title;
        i64 begin{},end{};
    };
    struct Domain {
        std::string id,title,unit,parent;
        std::optional<std::size_t> upstream;
        i64 period{};
        Epoch base;
        std::vector<Epoch> epochs;
        std::vector<Phase> phases;
        bool Read(i64 time,Point& point) const {
            const auto anchor=std::upper_bound(epochs.begin(),epochs.end(),time,
                [](i64 value,const Epoch& epoch){return value<epoch.at;});
            const auto& segment=anchor==epochs.begin()?base:*std::prev(anchor);
            if (!segment.Convert(time,point.tick)) return false;
            point.period=period;
            point.position=point.tick%period;
            if (point.position<0) point.position+=period;
            point.cycle=(point.tick-point.position)/period;
            if (phases.empty()) {
                point.length=period;
                point.elapsed=point.position;
            } else {
                const auto at=std::upper_bound(phases.begin(),phases.end(),point.position,
                    [](i64 offset,const Phase& phase){return offset<phase.end;});
                if (at==phases.end()) return false;
                point.ordinal=1+static_cast<i64>(at-phases.begin());
                point.phase=at->id;
                point.title=at->title;
                point.length=at->end-at->begin;
                point.elapsed=point.position-at->begin;
            }
            return true;
        }
    };
    std::map<std::string,std::size_t,std::less<>> names_;
    std::vector<Domain> domains_;
    std::vector<std::size_t> order_;
    Value definition_;
    std::string digest_;

    static bool Number(const Value& row,const char* name,i64& output,i64 low=-exact,i64 high=exact) {
        const auto* field=core::Member(row,name);
        const auto* number=field?std::get_if<core::Decimal>(&field->data):nullptr;
        return number && core::ParseJsonInteger(number->text,output) && output>=low && output<=high;
    }
    static bool Rate(const Value& row,Epoch& epoch) {
        return Number(row,"at",epoch.at) && Number(row,"origin",epoch.origin) &&
            Number(row,"numerator",epoch.numerator,-1000000,1000000) &&
            Number(row,"denominator",epoch.denominator,1,1000000);
    }
    static bool Name(const Value& row,std::string& id,std::string& title) {
        return core::common_detail::ReadString(row,"id",id) && Identifier(id) &&
            core::common_detail::ReadString(row,"title",title) && !title.empty() && core::ValidUtf8(title,96);
    }

    bool Compile(const Value& raw,std::string& error) {
        const auto fail=[&](std::string reason){error=std::move(reason);return false;};
        const auto* list=std::get_if<Value::Array>(&raw.data);
        if (!list || list->empty() || list->size()>64) return fail("请定义 1 至 64 个时间域");
        for (const auto& row:*list) {
            auto& domain=domains_.emplace_back();
            if (!Name(row,domain.id,domain.title) || !names_.emplace(domain.id,domains_.size()-1).second ||
                !core::common_detail::ReadString(row,"unit",domain.unit) || domain.unit.empty() ||
                !core::ValidUtf8(domain.unit,32)) return fail("时间域需要唯一标识、名称和刻度单位");
            if (!Rate(row,domain.base)) return fail(domain.title+" 需要有效的起点、初值和有理数倍率");
            if (core::Member(row,"parent") && (!core::common_detail::ReadString(row,"parent",domain.parent) ||
                !Identifier(domain.parent))) return fail("上游时间域标识无效");
            if (const auto* value=core::Member(row,"epochs")) {
                const auto* epochs=std::get_if<Value::Array>(&value->data);
                if (!epochs || epochs->size()>256) return fail("每个时间域最多设置 256 个变速点");
                for (const auto& item:*epochs) {
                    Epoch epoch;
                    if (!Rate(item,epoch) || (!domain.epochs.empty() && epoch.at<=domain.epochs.back().at))
                        return fail(domain.title+" 的变速点需要按上游时刻递增");
                    domain.epochs.push_back(epoch);
                }
            }
            if (const auto* value=core::Member(row,"phases")) {
                const auto* phases=std::get_if<Value::Array>(&value->data);
                if (!phases || phases->empty() || phases->size()>256) return fail("请声明 1 至 256 个时段");
                std::set<std::string> seen;
                for (const auto& item:*phases) {
                    auto& phase=domain.phases.emplace_back();
                    i64 duration{};
                    if (!Name(item,phase.id,phase.title) || !seen.insert(phase.id).second ||
                        !Number(item,"length",duration,1,exact-domain.period))
                        return fail("时段需要唯一的标识、名称和正整数长度");
                    phase.begin=domain.period;
                    domain.period+=duration;
                    phase.end=domain.period;
                }
            }
            if (!domain.period || core::Member(row,"period")) {
                i64 period{};
                if (!Number(row,"period",period,1) || (domain.period && domain.period!=period))
                    return fail("周期需要正整数，有时段时需与时段总长相等");
                domain.period=period;
            }
        }
        std::vector<unsigned> marks(domains_.size());
        const auto order=[&](auto&& self,std::size_t id)->bool {
            if (marks[id]==2) return true;
            if (marks[id]) return fail("时间域的上下游存在循环");
            marks[id]=1;
            auto& domain=domains_[id];
            if (!domain.parent.empty()) {
                const auto next=names_.find(domain.parent);
                if (next==names_.end()) return fail("缺少上游时间域 "+domain.parent);
                if (!self(self,next->second)) return false;
                domain.upstream=next->second;
            }
            marks[id]=2;
            order_.push_back(id);
            return true;
        };
        for (std::size_t i=0;i<domains_.size();++i) if (!order(order,i)) return false;
        if (core::CanonicalJsonSha256Hex(raw,digest_)!=core::JsonError::NONE) return fail("时间定义无法固定为版本");
        definition_=raw;
        return true;
    }

public:
    class Moment;
    [[nodiscard]] static std::shared_ptr<const Timeline> Bind(const Value& source,std::string& error) {
        auto result=std::make_shared<Timeline>();
        return result->Compile(source,error)?result:nullptr;
    }
    [[nodiscard]] const Value& Definition() const {return definition_;}
    [[nodiscard]] const std::string& Identity() const {return digest_;}
    [[nodiscard]] bool Knows(std::string_view id,std::string_view phase={}) const {
        const auto it=names_.find(id);
        if (it==names_.end()) return false;
        if (phase.empty()) return true;
        const auto& values=domains_[it->second].phases;
        return std::any_of(values.begin(),values.end(),[&](const Phase& part){return part.id==phase;});
    }
};

class Timeline::Moment {
    const Timeline* clocks_{};
    i64 time_{};
    struct Sample {Point now,previous;bool ready{};bool has_prior{};};
    std::vector<Sample> cache_;
    const Sample* At(std::size_t index) {
        auto& slot=cache_[index];
        if (slot.ready) return &slot;
        const auto& domain=clocks_->domains_[index];
        i64 time=time_,prior=time_>-exact?time_-1:time_;
        bool history=time_>-exact;
        if (domain.upstream) {
            const auto* parent=At(*domain.upstream);
            if (!parent) return nullptr;
            time=parent->now.tick;
            history=parent->has_prior;
            if (history) prior=parent->previous.tick;
        }
        if (!domain.Read(time,slot.now)) return nullptr;
        slot.has_prior=history && domain.Read(prior,slot.previous);
        slot.now.changed=!slot.has_prior || slot.now.tick!=slot.previous.tick;
        slot.now.cycle_started=!slot.has_prior || slot.now.cycle!=slot.previous.cycle;
        slot.now.entered=slot.now.cycle_started || slot.now.ordinal!=slot.previous.ordinal;
        slot.ready=true;
        return &slot;
    }
public:
    Moment(const Timeline* clocks,i64 time):clocks_(clocks),time_(time) {}
    [[nodiscard]] const Point* Read(std::string_view id) {
        if (!clocks_) return nullptr;
        const auto name=clocks_->names_.find(id);
        if (name==clocks_->names_.end()) return nullptr;
        if (cache_.empty()) cache_.resize(clocks_->domains_.size());
        const auto* value=At(name->second);
        return value?&value->now:nullptr;
    }
    [[nodiscard]] Value Describe() {
        Value::Array rows;
        if (!clocks_) return Value(std::move(rows));
        const auto number=[](i64 n) {return Value(core::Decimal{std::to_string(n)});};
        for (const auto& domain:clocks_->domains_) {
            Value::Object item{{"id",Value(domain.id)},{"title",Value(domain.title)},{"unit",Value(domain.unit)}};
            if (const auto* value=Read(domain.id)) {
                item.emplace_back("tick",number(value->tick));
                item.emplace_back("cycle",number(value->cycle));
                item.emplace_back("position",number(value->position));
                item.emplace_back("period",number(value->period));
                item.emplace_back("changed",Value(value->changed));
                item.emplace_back("cycle_started",Value(value->cycle_started));
                if (!value->phase.empty()) {
                    item.emplace_back("phase",Value(value->phase));
                    item.emplace_back("phase_title",Value(value->title));
                    item.emplace_back("ordinal",number(value->ordinal));
                    item.emplace_back("elapsed",number(value->elapsed));
                    item.emplace_back("length",number(value->length));
                    item.emplace_back("entered",Value(value->entered));
                }
            } else item.emplace_back("error",Value("时间超出精确刻度范围"));
            rows.emplace_back(std::move(item));
        }
        return Value(std::move(rows));
    }
};

using Moment=Timeline::Moment;

struct Schedule {
    i64 every{1},offset{};
    std::string domain,phase,event;
    bool operator==(const Schedule&) const=default;

    [[nodiscard]] bool Default() const {return every==1 && domain.empty();}
    [[nodiscard]] bool Disjoint(const Schedule& other) const {
        if (domain!=other.domain) return false;
        if (!phase.empty() && !other.phase.empty() && phase!=other.phase) return true;
        return (offset-other.offset)%std::gcd(every,other.every)!=0;
    }
    [[nodiscard]] bool Valid(const Timeline* timeline,std::string& error) const {
        if (domain.empty() || (timeline && timeline->Knows(domain,phase))) return true;
        error="时间域或时段不存在 "+domain+(phase.empty()?"":" · "+phase);
        return false;
    }
    [[nodiscard]] bool Due(i64 tick) const {
        auto residue=tick%every;
        if (residue<0) residue+=every;
        return residue==offset;
    }
    [[nodiscard]] std::optional<bool> Matches(Moment& clocks,i64 tick) const {
        if (domain.empty()) return Due(tick);
        const auto* time=clocks.Read(domain);
        if (!time) return {};
        return Due(time->tick) && time->Starts(event) && (phase.empty() || time->phase==phase);
    }
    bool Read(const Value& input,std::string& error,bool inline_fields=false) {
        const auto fail=[&](const char* reason){error=reason;return false;};
        const auto* row=std::get_if<Value::Object>(&input.data);
        if (!row) return fail("执行时间需要对象");
        if (!inline_fields) for (const auto& [key,_]:*row) {
            if (key!="domain" && key!="event" && key!="phase" && key!="every" && key!="offset")
                return fail("执行时间包含未知选项");
        }
        const auto number=[&](const char* name,i64& n) {
            const auto* raw=core::Member(input,name);
            if (!raw) return inline_fields;
            const auto* decimal=std::get_if<core::Decimal>(&raw->data);
            return decimal && core::ParseJsonInteger(decimal->text,n) && n>=0 && n<=exact;
        };
        if (!number("every",every) || !number("offset",offset) || every<1 || offset>=every)
            return fail("执行周期需要正整数 every 和从 0 开始的小于周期的 offset");
        if (core::Member(input,"domain") || core::Member(input,"phase") || core::Member(input,"event")) {
            if (!core::common_detail::ReadString(input,"domain",domain) || !Identifier(domain))
                return fail("请指定时间域标识");
            if (core::Member(input,"phase") && (!core::common_detail::ReadString(input,"phase",phase) || !Identifier(phase)))
                return fail("请指定存在的时段标识");
            event="sample";
            if (core::Member(input,"event") && (!core::common_detail::ReadString(input,"event",event) ||
                (event!="sample" && event!="tick" && event!="phase" && event!="cycle")))
                return fail("触发时机需要 sample、tick、phase 或 cycle");
        }
        return true;
    }
    [[nodiscard]] Value ToValue() const {
        Value::Object result{{"every",Value(core::Decimal{std::to_string(every)})},
                             {"offset",Value(core::Decimal{std::to_string(offset)})}};
        if (!domain.empty()) result.emplace_back("domain",Value(domain));
        if (!phase.empty()) result.emplace_back("phase",Value(phase));
        if (!event.empty()) result.emplace_back("event",Value(event));
        return Value(std::move(result));
    }
};

} // namespace worldloom::apps::chronology
