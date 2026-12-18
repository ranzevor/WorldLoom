#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/kernel/world_values.hpp>

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <tuple>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace worldloom::narrative {

using namespace worldloom::core;

/**
 * @brief Stateless Noisy-OR Bayesian evidence fusion kernel.
 */
[[nodiscard]] inline f32 FuseBeliefEvidence(
    f32 c_old,
    f32 c_obs,
    f32 trust_weight = 1.0f
) noexcept {
    if (!std::isfinite(c_old)) c_old = 0.0f;
    if (!std::isfinite(c_obs)) c_obs = 0.0f;
    if (!std::isfinite(trust_weight)) trust_weight = 0.0f;
    const f32 clamped_old = std::clamp(c_old, 0.0f, 1.0f);
    const f32 clamped_obs = std::clamp(c_obs, 0.0f, 1.0f);
    const f32 clamped_trust = std::clamp(trust_weight, 0.0f, 1.0f);
    const f32 effective_obs = clamped_obs * clamped_trust;
    return std::clamp(1.0f - (1.0f - clamped_old) * (1.0f - effective_obs), 0.0f, 1.0f);
}

struct BeliefKey {
    kernel::PersistentIdentity subject{};
    u64 predicate_id{0};
    constexpr auto operator<=>(const BeliefKey&) const noexcept = default;
};

inline u64 ObservationAge(kernel::WorldTime current,kernel::WorldTime observed) noexcept {
    return current>observed ? static_cast<u64>(current)-static_cast<u64>(observed) : 0;
}

struct ObservationEvidence {
    kernel::PropertyValue claim;
    std::string subject_name;
    std::string channel;
    std::string origin_role;
    kernel::PersistentIdentity origin{},speaker{};
    kernel::WorldTime observed{},received{};
    u64 source_revision{},received_revision{},hops{};
    bool asserted{};
    f32 confidence{1.f};
    f32 decay{};
    std::optional<kernel::WorldTime> valid_through;

    [[nodiscard]] bool Direct() const noexcept {return hops==0;}
    [[nodiscard]] bool Active(kernel::WorldTime now) const noexcept {
        return received<=now && (!valid_through || now<=*valid_through);
    }
    [[nodiscard]] f32 Strength(kernel::WorldTime now) const noexcept {
        if (!Active(now)) return 0;
        const auto elapsed=static_cast<double>(ObservationAge(now,received));
        return static_cast<f32>(confidence*std::exp(-static_cast<double>(decay)*elapsed));
    }

    void LimitAge(std::optional<u64> age) {
        if (!age) return;
        const auto maximum=(std::numeric_limits<kernel::WorldTime>::max)();
        if (*age>static_cast<u64>(maximum)) return;
        if (observed>maximum-static_cast<kernel::WorldTime>(*age)) return;
        const auto bound=observed+static_cast<kernel::WorldTime>(*age);
        if (!valid_through || *valid_through>bound) valid_through=bound;
    }
};

struct EvidenceAssessment {
    const ObservationEvidence* selected{};
    f32 confidence{};
    usize supporting{},opposing{};
    bool expired{};
    [[nodiscard]] const char* Status() const noexcept {
        if (!selected) return expired?"expired":"unknown";
        if (opposing) return "disputed";
        return selected->Direct()?"observed":selected->asserted?"asserted":"reported";
    }
};

struct EpistemicBeliefRecord {
    BeliefKey key{};
    kernel::PropertyValue claim_value{};
    f32 confidence{1.0f};
    f32 decay_lambda{0.05f};
    kernel::WorldTime last_observed_time{0};
    kernel::PersistentIdentity source_actor{};
    u64 source_fact_id{0};
    bool is_direct_observation{false};
    bool is_debunked{false};
    std::vector<ObservationEvidence> sources{};

    [[nodiscard]] EvidenceAssessment Assess(kernel::WorldTime now) const noexcept {
        EvidenceAssessment result;
        if (is_debunked) return result;
        u64 direct_revision{};
        for (const auto& entry:sources) {
            if (entry.received>now) continue;
            if (entry.Direct()) direct_revision=(std::max)(direct_revision,entry.source_revision);
            if (!entry.Active(now)) {result.expired=true;continue;}
            const auto credibility=entry.Strength(now);
            const auto* prior=result.selected;
            if (!prior || std::tuple{entry.observed,entry.source_revision,entry.Direct(),credibility}>
                    std::tuple{prior->observed,prior->source_revision,prior->Direct(),result.confidence}) {
                result.selected=&entry;
                result.confidence=credibility;
            }
        }
        if (result.selected && result.selected->source_revision<direct_revision) result.selected=nullptr;
        if (!result.selected) {result.confidence=0;return result;}
        for (const auto& entry:sources) {
            if (!entry.Active(now) || entry.source_revision<direct_revision) continue;
            if (entry.claim==result.selected->claim) ++result.supporting;
            else ++result.opposing;
        }
        return result;
    }

};

[[nodiscard]] inline f32 ComputeDecayedConfidence(
    const EpistemicBeliefRecord& belief,
    kernel::WorldTime current_time,
    f64 time_unit_seconds = 1.0
) noexcept {
    if (!belief.sources.empty()) return belief.Assess(current_time).confidence;
    if (belief.is_debunked || !std::isfinite(belief.confidence)) return 0.0f;
    if (current_time <= belief.last_observed_time || !std::isfinite(time_unit_seconds) || time_unit_seconds <= 0.0) {
        return std::clamp(belief.confidence, 0.0f, 1.0f);
    }
    const f64 elapsed_sec = static_cast<f64>(ObservationAge(current_time,belief.last_observed_time)) * time_unit_seconds;
    const f64 decayed = static_cast<f64>(belief.confidence) *
                        std::exp(-static_cast<f64>(std::max(0.0f, belief.decay_lambda)) * elapsed_sec);
    return std::clamp(static_cast<f32>(decayed), 0.0f, 1.0f);
}

/**
 * @brief Dynamic schema-predicate epistemic belief store keyed by (PersistentIdentity, u64 predicate_id)
 *        with explicit time units, Bayesian evidence fusion, fact debunking, and WorldRuntime serialization.
 */
class EpistemicBeliefStore {
public:
    explicit EpistemicBeliefStore(usize max_capacity = 0) noexcept : max_capacity_(max_capacity) {}

    void Clear() noexcept { records_.clear(); }
    [[nodiscard]] usize Size() const noexcept { return records_.size(); }
    [[nodiscard]] usize MaxCapacity() const noexcept { return max_capacity_; }
    void SetMaxCapacity(usize cap) noexcept { max_capacity_ = cap; }

    [[nodiscard]] const EpistemicBeliefRecord* FindBelief(
        kernel::PersistentIdentity subject,
        u64 predicate_id
    ) const noexcept {
        const auto it = records_.find(BeliefKey{subject, predicate_id});
        return it == records_.end() ? nullptr : &it->second;
    }

    [[nodiscard]] EpistemicBeliefRecord* FindBelief(
        kernel::PersistentIdentity subject,
        u64 predicate_id
    ) noexcept {
        const auto it = records_.find(BeliefKey{subject, predicate_id});
        return it == records_.end() ? nullptr : &it->second;
    }

    bool InsertOrUpdate(EpistemicBeliefRecord rec) {
        if (!rec.key.subject.IsValid() || rec.key.predicate_id == 0 ||
            !std::isfinite(rec.confidence) || !std::isfinite(rec.decay_lambda)) {
            return false;
        }
        rec.confidence = std::clamp(rec.confidence, 0.0f, 1.0f);
        if (records_.contains(rec.key)) {
            records_[rec.key] = std::move(rec);
            return true;
        }
        if (max_capacity_ > 0 && records_.size() >= max_capacity_) {
            EvictWeakest();
        }
        records_.emplace(rec.key, std::move(rec));
        return true;
    }

    // Store one current report per original observer. The author can allow
    // relay through other actors, but a relay never becomes a new source.
    bool Record(const BeliefKey& key,ObservationEvidence observation) {
        if (!key.subject.IsValid() || !key.predicate_id || !observation.origin.IsValid() ||
            !observation.claim.IsPresent() || observation.received<observation.observed ||
            !std::isfinite(observation.confidence) || observation.confidence<0 || observation.confidence>1 ||
            !std::isfinite(observation.decay) || observation.decay<0) return false;
        const auto now=observation.received;
        auto* current=FindBelief(key.subject,key.predicate_id);
        EpistemicBeliefRecord fresh;
        auto& entry=current?*current:fresh;
        entry.key=key;
        auto match=std::find_if(entry.sources.begin(),entry.sources.end(),[&](const auto& held) {
            return held.origin==observation.origin && held.origin_role==observation.origin_role;
        });
        if (match!=entry.sources.end()) {
            if (match->source_revision>observation.source_revision) return false;
            if (match->source_revision==observation.source_revision) {
                if (match->Direct() || !match->Active(now) || !(match->claim==observation.claim) ||
                    match->observed!=observation.observed || observation.confidence<=match->Strength(now)) return false;
                if (match->valid_through && (!observation.valid_through || *observation.valid_through>*match->valid_through))
                    observation.valid_through=match->valid_through;
            }
            *match=std::move(observation);
        } else entry.sources.push_back(std::move(observation));
        entry.is_debunked=false;
        Refresh(entry,now);
        return current || InsertOrUpdate(std::move(fresh));
    }

    void Retain(kernel::WorldTime now,std::optional<u64> keep_for,usize capacity) {
        max_capacity_=capacity;
        for (auto it=records_.begin();it!=records_.end();) {
            auto& record=it->second;
            if (record.sources.empty()) {
                if (keep_for && ObservationAge(now,record.last_observed_time)>*keep_for) {
                    it=records_.erase(it);
                    continue;
                }
            } else {
                if (keep_for) std::erase_if(record.sources,[&](const auto& entry) {
                    return ObservationAge(now,entry.observed)>*keep_for;
                });
                if (record.sources.empty()) {it=records_.erase(it);continue;}
                Refresh(record,now);
            }
            ++it;
        }
        while (max_capacity_ && records_.size()>max_capacity_) EvictWeakest();
    }

    bool FuseObservation(
        kernel::PersistentIdentity subject,
        u64 predicate_id,
        kernel::PropertyValue claim_value,
        f32 obs_confidence,
        f32 trust_weight,
        kernel::WorldTime now,
        f64 time_unit_seconds = 1.0,
        kernel::PersistentIdentity source_actor = {},
        u64 source_fact_id = 0,
        bool is_direct = false
    ) {
        if (!subject.IsValid() || predicate_id == 0 || !claim_value.IsPresent() ||
            !std::isfinite(obs_confidence) || !std::isfinite(trust_weight)) {
            return false;
        }
        auto* existing = FindBelief(subject, predicate_id);
        if (existing && source_fact_id && existing->source_fact_id==source_fact_id && existing->source_actor==source_actor)
            return existing->claim_value==claim_value;
        if (existing && existing->claim_value == claim_value && !existing->is_debunked && existing->sources.empty()) {
            const f32 decayed = ComputeDecayedConfidence(*existing, now, time_unit_seconds);
            existing->confidence = FuseBeliefEvidence(decayed, obs_confidence, trust_weight);
            existing->last_observed_time = now;
            if (is_direct) {
                existing->is_direct_observation = true;
                existing->source_fact_id = source_fact_id;
            }
            return true;
        }
        const f32 initial_c = FuseBeliefEvidence(0.0f, obs_confidence, trust_weight);
        if (existing && initial_c <= ComputeDecayedConfidence(*existing, now, time_unit_seconds) && !is_direct) {
            return true;
        }
        EpistemicBeliefRecord next{};
        next.key = BeliefKey{subject, predicate_id};
        next.claim_value = std::move(claim_value);
        next.confidence = initial_c;
        next.decay_lambda = is_direct ? 0.001f : 0.05f;
        next.last_observed_time = now;
        next.source_actor = source_actor;
        next.source_fact_id = source_fact_id;
        next.is_direct_observation = is_direct;
        next.is_debunked = false;
        return InsertOrUpdate(std::move(next));
    }

    void ExecuteFactDebunking(
        kernel::PersistentIdentity subject,
        u64 predicate_id,
        const kernel::PropertyValue& true_value,
        u64 fact_id,
        kernel::WorldTime now
    ) {
        if (auto* existing = FindBelief(subject, predicate_id)) {
            if (!(existing->claim_value == true_value)) {
                existing->is_debunked = true;
                existing->confidence = 0.0f;
            }
        }
        EpistemicBeliefRecord truth{};
        truth.key = BeliefKey{subject, predicate_id};
        truth.claim_value = true_value;
        truth.confidence = 1.0f;
        truth.decay_lambda = 0.001f;
        truth.last_observed_time = now;
        truth.source_fact_id = fact_id;
        truth.is_direct_observation = true;
        truth.is_debunked = false;
        static_cast<void>(InsertOrUpdate(std::move(truth)));
    }

    usize PruneBelowConfidence(f32 min_confidence, kernel::WorldTime now, f64 time_unit_seconds = 1.0) {
        usize removed = 0;
        for (auto it = records_.begin(); it != records_.end();) {
            if (ComputeDecayedConfidence(it->second, now, time_unit_seconds) < min_confidence) {
                it = records_.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
        return removed;
    }

    [[nodiscard]] const std::map<BeliefKey, EpistemicBeliefRecord>& Records() const noexcept {
        return records_;
    }

    [[nodiscard]] static core::JsonLimits StorageLimits() noexcept {
        auto limits=core::JsonLimits{};
        limits.max_bytes=64u*1024u*1024u;
        limits.max_nodes=4u*1024u*1024u;
        limits.max_container_items=limits.max_nodes;
        limits.max_string_bytes=16u*1024u*1024u;
        return limits;
    }

    [[nodiscard]] std::string SerializeToJson() const {
        Value::Array arr;
        arr.reserve(records_.size());
        for (const auto& [k, rec] : records_) {
            arr.emplace_back(Value::Object{
                {"subject", Value(Decimal{std::to_string(k.subject.value)})},
                {"predicate", Value(Decimal{std::to_string(k.predicate_id)})},
                {"kind", Value(Decimal{std::to_string(static_cast<u64>(rec.claim_value.Kind()))})},
                {"claim", PropertyToValue(rec.claim_value)},
                {"confidence", Value(Decimal{FormatCanonicalFloat(rec.confidence)})},
                {"decay_lambda", Value(Decimal{FormatCanonicalFloat(rec.decay_lambda)})},
                {"last_observed", Value(Decimal{std::to_string(rec.last_observed_time)})},
                {"source_actor", Value(Decimal{std::to_string(rec.source_actor.value)})},
                {"source_fact_id", Value(Decimal{std::to_string(rec.source_fact_id)})},
                {"direct", Value(rec.is_direct_observation)},
                {"debunked", Value(rec.is_debunked)}
            });
            if (!rec.sources.empty()) {
                Value::Array sources;
                for (const auto& source:rec.sources) sources.push_back(Pack(source));
                std::get<Value::Object>(arr.back().data).emplace_back("sources",Value(std::move(sources)));
            }
        }
        std::string out;
        const Value root(Value::Object{{"beliefs",Value(std::move(arr))},
            {"capacity",Value(Decimal{std::to_string(max_capacity_)})}});
        if (SerializeCanonicalJson(root,out,nullptr,StorageLimits())!=JsonError::NONE)
            throw std::length_error("无法编码角色的认知记录");
        return out;
    }

    [[nodiscard]] bool DeserializeFromJson(std::string_view json_text) {
        Value root;
        if (ParseJson(json_text,root,nullptr,StorageLimits())!=JsonError::NONE) return false;
        const Value* arr_val = core::Member(root, "beliefs");
        const auto* arr = arr_val ? std::get_if<Value::Array>(&arr_val->data) : nullptr;
        if (!arr) return false;
        u64 declared=max_capacity_;
        if (core::Member(root,"capacity") && !ReadU64(root,"capacity",declared)) return false;
        if (declared>(std::numeric_limits<usize>::max)()) return false;
        const auto capacity=declared?(std::max)(static_cast<usize>(declared),arr->size()):usize{};
        EpistemicBeliefStore candidate(capacity);
        for (const auto& item : *arr) {
            EpistemicBeliefRecord rec{};
            if (!ReadU64(item, "subject", rec.key.subject.value) ||
                !ReadU64(item, "predicate", rec.key.predicate_id) ||
                !ReadF32(item, "confidence", rec.confidence) ||
                !ReadF32(item, "decay_lambda", rec.decay_lambda) ||
                !ReadI64(item, "last_observed", rec.last_observed_time)) {
                return false;
            }
            u64 kind_u64 = 0;
            if (!ReadU64(item, "kind", kind_u64)) return false;
            const Value* claim_v = core::Member(item, "claim");
            if (!claim_v || !ValueToProperty(*claim_v, static_cast<kernel::PropertyValueKind>(kind_u64), rec.claim_value)) {
                return false;
            }
            static_cast<void>(ReadU64(item, "source_actor", rec.source_actor.value));
            static_cast<void>(ReadU64(item, "source_fact_id", rec.source_fact_id));
            if (const auto* b = core::Member(item, "direct")) {
                if (const auto* bv = std::get_if<bool>(&b->data)) rec.is_direct_observation = *bv;
            }
            if (const auto* b = core::Member(item, "debunked")) {
                if (const auto* bv = std::get_if<bool>(&b->data)) rec.is_debunked = *bv;
            }
            if (const auto* field=core::Member(item,"sources")) {
                const auto* list=std::get_if<Value::Array>(&field->data);
                if (!list) return false;
                for (const auto& raw:*list) if (!Unpack(raw,rec.sources.emplace_back())) return false;
            }
            if (!candidate.InsertOrUpdate(std::move(rec))) return false;
        }
        *this = std::move(candidate);
        return true;
    }

private:
    static void Refresh(EpistemicBeliefRecord& record,kernel::WorldTime now) {
        const auto assessment=record.Assess(now);
        const auto& winner=assessment.selected?*assessment.selected:record.sources.back();
        record.claim_value=winner.claim;
        record.last_observed_time=winner.observed;
        record.source_actor=winner.origin;
        record.source_fact_id=winner.source_revision;
        record.is_direct_observation=winner.Direct();
        record.confidence=assessment.confidence;
        record.decay_lambda=0;
    }

    static Value Pack(const ObservationEvidence& item) {
        Value::Object row{
            {"kind",Value(Decimal{std::to_string(static_cast<u64>(item.claim.Kind()))})},
            {"claim",PropertyToValue(item.claim)},
            {"subject_name",Value(item.subject_name)},{"channel",Value(item.channel)},{"role",Value(item.origin_role)},
            {"origin",Value(Decimal{std::to_string(item.origin.value)})},
            {"speaker",Value(Decimal{std::to_string(item.speaker.value)})},
            {"observed",Value(Decimal{std::to_string(item.observed)})},
            {"received",Value(Decimal{std::to_string(item.received)})},
            {"source_revision",Value(Decimal{std::to_string(item.source_revision)})},
            {"received_revision",Value(Decimal{std::to_string(item.received_revision)})},
            {"hops",Value(Decimal{std::to_string(item.hops)})},
            {"confidence",Value(Decimal{FormatCanonicalFloat(item.confidence)})},
            {"decay",Value(Decimal{FormatCanonicalFloat(item.decay)})}};
        if (item.asserted) row.emplace_back("asserted",Value(true));
        if (item.valid_through) row.emplace_back("valid_through",Value(Decimal{std::to_string(*item.valid_through)}));
        return Value(std::move(row));
    }

    static bool Unpack(const Value& data,ObservationEvidence& item) {
        const auto text=[&](const char* key,std::string& out) {
            const auto* raw=core::Member(data,key);
            const auto* value=raw ? std::get_if<std::string>(&raw->data) : nullptr;
            if (value) out=*value;
            return value!=nullptr;
        };
        u64 kind{};
        if (const auto* asserted=core::Member(data,"asserted")) {
            const auto* value=std::get_if<bool>(&asserted->data);
            if (!value) return false;
            item.asserted=*value;
        }
        const auto* claim=core::Member(data,"claim");
        return claim && ReadU64(data,"kind",kind) &&
            ValueToProperty(*claim,static_cast<kernel::PropertyValueKind>(kind),item.claim) &&
            text("subject_name",item.subject_name) && text("channel",item.channel) && text("role",item.origin_role) &&
            ReadU64(data,"origin",item.origin.value) && item.origin.IsValid() && ReadU64(data,"speaker",item.speaker.value) &&
            ReadI64(data,"observed",item.observed) && ReadI64(data,"received",item.received) &&
            item.received>=item.observed && ReadU64(data,"source_revision",item.source_revision) &&
            ReadU64(data,"received_revision",item.received_revision) && ReadU64(data,"hops",item.hops) &&
            ReadF32(data,"confidence",item.confidence) && item.confidence>=0 && item.confidence<=1 &&
            ReadF32(data,"decay",item.decay) && item.decay>=0 && std::isfinite(item.decay) &&
            (!core::Member(data,"valid_through") || ReadI64(data,"valid_through",item.valid_through.emplace()));
    }

    void EvictWeakest() noexcept {
        if (records_.empty()) return;
        auto victim = records_.begin();
        f32 lowest = 1e9f;
        for (auto it = records_.begin(); it != records_.end(); ++it) {
            const f32 score = it->second.is_debunked ? (it->second.confidence * 0.01f) : it->second.confidence;
            if (score < lowest) {
                lowest = score;
                victim = it;
            }
        }
        records_.erase(victim);
    }

    [[nodiscard]] static Value PropertyToValue(const kernel::PropertyValue& p) {
        switch (p.Kind()) {
            case kernel::PropertyValueKind::BOOLEAN:
                return Value(std::get<bool>(p.StorageValue()));
            case kernel::PropertyValueKind::SIGNED_INTEGER:
                return Value(Decimal{std::to_string(std::get<i64>(p.StorageValue()))});
            case kernel::PropertyValueKind::UNSIGNED_INTEGER:
                return Value(Decimal{std::to_string(std::get<u64>(p.StorageValue()))});
            case kernel::PropertyValueKind::REAL:
                return Value(Decimal{FormatCanonicalFloat(std::get<f64>(p.StorageValue()))});
            case kernel::PropertyValueKind::TEXT:
                return Value(std::get<std::string>(p.StorageValue()));
            default:
                return Value{};
        }
    }

    [[nodiscard]] static bool ValueToProperty(
        const Value& v,
        kernel::PropertyValueKind kind,
        kernel::PropertyValue& out
    ) {
        switch (kind) {
            case kernel::PropertyValueKind::BOOLEAN:
                if (const auto* b = std::get_if<bool>(&v.data)) { out = kernel::PropertyValue(*b); return true; }
                return false;
            case kernel::PropertyValueKind::SIGNED_INTEGER:
                if (const auto* d = std::get_if<Decimal>(&v.data)) {
                    i64 iv = 0;
                    if (ParseDecimalI64(d->text, iv)) {
                        out = kernel::PropertyValue(iv);
                        return true;
                    }
                }
                return false;
            case kernel::PropertyValueKind::UNSIGNED_INTEGER:
                if (const auto* d = std::get_if<Decimal>(&v.data)) {
                    u64 uv = 0;
                    if (ParseDecimalU64(d->text, uv)) {
                        out = kernel::PropertyValue(uv);
                        return true;
                    }
                }
                return false;
            case kernel::PropertyValueKind::REAL:
                if (const auto* d = std::get_if<Decimal>(&v.data)) {
                    f64 r = 0.0;
                    const auto res = std::from_chars(d->text.data(), d->text.data() + d->text.size(), r, std::chars_format::general);
                    if (res.ec == std::errc{} && std::isfinite(r)) { out = kernel::PropertyValue(r); return true; }
                }
                return false;
            case kernel::PropertyValueKind::TEXT:
                if (const auto* s = std::get_if<std::string>(&v.data)) { out = kernel::PropertyValue(*s); return true; }
                return false;
            default:
                return false;
        }
    }

    static std::string FormatCanonicalFloat(f64 v) {
        if (!std::isfinite(v) || v == 0.0) return "0";
        char buf[64];
        const auto result=std::to_chars(buf,buf+sizeof(buf),v);
        std::string out;
        if (result.ec==std::errc{} && NormalizeNumber(std::string_view(buf,static_cast<std::size_t>(result.ptr-buf)),out)==ValueError::NONE)
            return out;
        return {};
    }

    static bool ParseDecimalIntParts(std::string_view text, bool& out_neg, u64& out_mag) noexcept {
        if (text.empty()) return false;
        size_t pos = 0;
        out_neg = (text[pos] == '-');
        if (out_neg) ++pos;
        if (pos >= text.size()) return false;

        const size_t int_start = pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
        const std::string_view int_digits = text.substr(int_start, pos - int_start);

        std::string_view frac_digits;
        if (pos < text.size() && text[pos] == '.') {
            ++pos;
            const size_t frac_start = pos;
            while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
            frac_digits = text.substr(frac_start, pos - frac_start);
            if (frac_digits.empty()) return false;
        }
        const size_t total_digits = int_digits.size() + frac_digits.size();
        if (total_digits == 0) return false;

        i64 exp = 0;
        if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
            ++pos;
            bool exp_neg = false;
            if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) {
                exp_neg = (text[pos] == '-');
                ++pos;
            }
            if (pos >= text.size()) return false;
            u64 exp_mag = 0;
            const auto res = std::from_chars(text.data() + pos, text.data() + text.size(), exp_mag);
            if (res.ec != std::errc{} || res.ptr != text.data() + text.size() || exp_mag > 1000000ULL) {
                return false;
            }
            exp = exp_neg ? -static_cast<i64>(exp_mag) : static_cast<i64>(exp_mag);
        } else if (pos != text.size()) {
            return false;
        }

        auto digit_at = [&](size_t idx) noexcept -> char {
            return idx < int_digits.size() ? int_digits[idx] : frac_digits[idx - int_digits.size()];
        };
        size_t first_nz = 0;
        while (first_nz < total_digits && digit_at(first_nz) == '0') ++first_nz;
        if (first_nz == total_digits) {
            out_neg = false;
            out_mag = 0;
            return true;
        }
        size_t last_nz = total_digits - 1;
        while (last_nz > first_nz && digit_at(last_nz) == '0') --last_nz;

        const i64 eff_exp = exp - static_cast<i64>(frac_digits.size()) +
                            static_cast<i64>(total_digits - 1 - last_nz);
        if (eff_exp < 0) return false;

        u64 mag = 0;
        const u64 max_u64 = (std::numeric_limits<u64>::max)();
        for (size_t i = first_nz; i <= last_nz; ++i) {
            const u64 d = static_cast<u64>(digit_at(i) - '0');
            if (mag > (max_u64 - d) / 10ULL) return false;
            mag = mag * 10ULL + d;
        }
        for (i64 k = 0; k < eff_exp; ++k) {
            if (mag > max_u64 / 10ULL) return false;
            mag *= 10ULL;
        }
        out_mag = mag;
        return true;
    }

    static bool ParseDecimalU64(std::string_view text, u64& out) noexcept {
        bool neg = false;
        u64 mag = 0;
        if (!ParseDecimalIntParts(text, neg, mag) || (neg && mag != 0)) return false;
        out = mag;
        return true;
    }

    static bool ParseDecimalI64(std::string_view text, i64& out) noexcept {
        bool neg = false;
        u64 mag = 0;
        if (!ParseDecimalIntParts(text, neg, mag)) return false;
        const u64 max_pos = static_cast<u64>((std::numeric_limits<i64>::max)());
        if (!neg) {
            if (mag > max_pos) return false;
            out = static_cast<i64>(mag);
            return true;
        }
        const u64 max_neg = max_pos + 1ULL;
        if (mag > max_neg) return false;
        out = (mag == max_neg) ? (std::numeric_limits<i64>::min)() : -static_cast<i64>(mag);
        return true;
    }

    static bool ReadU64(const Value& obj, std::string_view key, u64& out) noexcept {
        const Value* m = core::Member(obj, key);
        if (!m) return false;
        if (const auto* d = std::get_if<Decimal>(&m->data)) {
            return ParseDecimalU64(d->text, out);
        }
        return false;
    }
    static bool ReadI64(const Value& obj, std::string_view key, i64& out) noexcept {
        const Value* m = core::Member(obj, key);
        if (!m) return false;
        if (const auto* d = std::get_if<Decimal>(&m->data)) {
            return ParseDecimalI64(d->text, out);
        }
        return false;
    }
    static bool ReadF32(const Value& obj, std::string_view key, f32& out) noexcept {
        const Value* m = core::Member(obj, key);
        if (!m) return false;
        if (const auto* d = std::get_if<Decimal>(&m->data)) {
            f64 r = 0.0;
            const auto res = std::from_chars(d->text.data(), d->text.data() + d->text.size(), r, std::chars_format::general);
            if (res.ec == std::errc{} && std::isfinite(r)) { out = static_cast<f32>(r); return true; }
        }
        return false;
    }

    usize max_capacity_{0};
    std::map<BeliefKey, EpistemicBeliefRecord> records_;
};

} // namespace worldloom::narrative
