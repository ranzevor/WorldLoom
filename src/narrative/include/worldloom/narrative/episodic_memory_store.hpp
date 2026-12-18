#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/kernel/world_values.hpp>

#include <algorithm>
#include <optional>
#include <array>
#include <bit>
#include <charconv>
#include <stdexcept>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace worldloom::narrative {

using namespace worldloom::core;

inline constexpr u16 MEMORY_FLAG_NONE      = 0x0000;
inline constexpr u16 MEMORY_FLAG_TRAUMATIC = 0x0001;
inline constexpr u16 MEMORY_FLAG_PERMANENT = 0x0002;

struct EpisodicMemoryRecord {
    u64 memory_id{0};
    kernel::WorldTime timestamp{0};
    float3 spatial_pos{0.0f, 0.0f, 0.0f};
    f32 significance{1.0f};
    kernel::PersistentIdentity primary_actor{};
    u64 event_type_id{0};
    u32 context_feature_hash{0};
    std::string summary;
    u32 access_count{0};
    u16 flags{MEMORY_FLAG_NONE};
    std::string channel{},speaker_role{},channel_title{};
    u64 revision{},reply_rule{},reply_revision{};
};

struct MemoryRetrievalQuery {
    float3 query_pos{0.0f, 0.0f, 0.0f};
    kernel::PersistentIdentity query_actor{};
    u32 query_feature_hash{0};
    kernel::WorldTime current_time{0};
    f64 time_unit_seconds{1.0};
    f32 spatial_ref_dist{20.0f};
    f32 decay_lambda{0.005f};
};

struct ScoredMemory {
    usize slot_idx{SIZE_MAX};
    f32 score{-1.0f};
    bool operator>(const ScoredMemory& o) const noexcept { return score > o.score; }
    bool operator<(const ScoredMemory& o) const noexcept { return score < o.score; }
};

template <u32 kK = 5>
class TopKMemoryCollector {
public:
    TopKMemoryCollector() noexcept = default;

    void Consider(usize slot, f32 score) noexcept {
        if constexpr (kK == 0) return;
        if (!std::isfinite(score)) return;
        if (count_ < kK) {
            heap_[count_++] = ScoredMemory{slot, score};
            std::push_heap(heap_.begin(), heap_.begin() + count_, std::greater<ScoredMemory>{});
        } else if (score > heap_[0].score) {
            std::pop_heap(heap_.begin(), heap_.begin() + kK, std::greater<ScoredMemory>{});
            heap_[kK - 1] = ScoredMemory{slot, score};
            std::push_heap(heap_.begin(), heap_.begin() + kK, std::greater<ScoredMemory>{});
        }
    }

    [[nodiscard]] std::span<const ScoredMemory> GetResults() const noexcept {
        return std::span<const ScoredMemory>(heap_.data(), count_);
    }

    [[nodiscard]] std::array<ScoredMemory, kK> GetSortedResults() const noexcept {
        std::array<ScoredMemory, kK> sorted = heap_;
        const u32 n = std::min(count_, kK);
        std::sort(sorted.begin(), sorted.begin() + n,
            [](const ScoredMemory& a, const ScoredMemory& b) { return a.score > b.score; });
        return sorted;
    }

private:
    std::array<ScoredMemory, kK> heap_{};
    u32 count_{0};
};

[[nodiscard]] inline f32 ComputeSimHashSimilarity(u32 h1, u32 h2) noexcept {
    return 1.0f - static_cast<f32>(std::popcount(h1 ^ h2)) / 32.0f;
}

/**
 * @brief Dynamic schema/identity episodic memory store with explicit time-domain decay,
 *        permanent-memory eviction protection, Top-K retrieval, and JSON serialization.
 */
class DynamicAgentMemoryStore {
public:
    explicit DynamicAgentMemoryStore(usize capacity = 256, f64 time_unit_seconds = 1.0) noexcept
        : capacity_(capacity), time_unit_seconds_(time_unit_seconds) {}

    [[nodiscard]] usize Size() const noexcept { return records_.size(); }
    [[nodiscard]] usize Capacity() const noexcept { return capacity_; }
    [[nodiscard]] bool IsFull() const noexcept { return capacity_ > 0 && records_.size() >= capacity_; }

    void Retain(kernel::WorldTime now,std::optional<u64> keep_for,usize capacity) {
        capacity_=capacity;
        if (keep_for) std::erase_if(records_,[&](const auto& rec) {
            return now>rec.timestamp && static_cast<u64>(now)-static_cast<u64>(rec.timestamp)>*keep_for;
        });
        if (capacity_ && records_.size()>capacity_) {
            std::sort(records_.begin(),records_.end(),[](const auto& a,const auto& b) {return a.memory_id>b.memory_id;});
            records_.resize(capacity_);
        }
    }

    void Clear() noexcept { records_.clear(); }

    [[nodiscard]] const EpisodicMemoryRecord* GetRecord(usize slot) const noexcept {
        return slot < records_.size() ? &records_[slot] : nullptr;
    }

    [[nodiscard]] EpisodicMemoryRecord* GetRecord(usize slot) noexcept {
        return slot < records_.size() ? &records_[slot] : nullptr;
    }

    [[nodiscard]] std::span<const EpisodicMemoryRecord> Records() const noexcept { return records_; }

    bool Respond(u64 rule,u64 to,u64 revision) {
        EpisodicMemoryRecord* selected=nullptr;
        for (auto& entry:records_) {
            if (!entry.reply_rule || entry.reply_rule!=rule || entry.reply_revision ||
                entry.primary_actor.value!=to || entry.revision>=revision) continue;
            if (!selected || entry.memory_id<selected->memory_id) selected=&entry;
        }
        if (!selected) return false;
        selected->reply_revision=revision;
        return true;
    }

    usize InsertMemory(EpisodicMemoryRecord rec) {
        if (!std::isfinite(rec.significance)) return SIZE_MAX;
        rec.significance = std::clamp(rec.significance, 0.0f, 1.0f);
        if (capacity_ == 0 || records_.size() < capacity_) {
            const usize slot = records_.size();
            records_.push_back(std::move(rec));
            return slot;
        }
        usize victim = SIZE_MAX;
        f32 min_score = (std::numeric_limits<f32>::infinity)();
        for (usize i = 0; i < records_.size(); ++i) {
            if (records_[i].flags & MEMORY_FLAG_PERMANENT) continue;
            const f64 age_sec = rec.timestamp > records_[i].timestamp
                ? static_cast<f64>(rec.timestamp - records_[i].timestamp) * time_unit_seconds_
                : 0.0;
            const f32 ret = records_[i].significance *
                static_cast<f32>(1.0 / (1.0 + 0.005 * age_sec)) *
                (1.0f + 0.05f * static_cast<f32>(records_[i].access_count));
            if (ret < min_score) {
                min_score = ret;
                victim = i;
            }
        }
        if (victim == SIZE_MAX) return SIZE_MAX;
        records_[victim] = std::move(rec);
        return victim;
    }

    [[nodiscard]] f32 EvaluateMemoryScore(
        const EpisodicMemoryRecord& rec,
        const MemoryRetrievalQuery& q
    ) const noexcept {
        const f64 age_sec = (q.current_time > rec.timestamp)
            ? static_cast<f64>(static_cast<u64>(q.current_time)-static_cast<u64>(rec.timestamp)) * q.time_unit_seconds
            : 0.0;
        const f32 time_decay = static_cast<f32>(1.0 / (1.0 + static_cast<f64>(q.decay_lambda) * age_sec));
        const f32 semantic_sim = ComputeSimHashSimilarity(q.query_feature_hash, rec.context_feature_hash);
        const f32 dist = Length(q.query_pos - rec.spatial_pos);
        const f32 spatial_prox = 1.0f / (1.0f + dist / std::max(0.1f, q.spatial_ref_dist));
        const f32 actor_match = (q.query_actor.IsValid() && q.query_actor == rec.primary_actor) ? 1.0f : 0.0f;
        return rec.significance * time_decay *
               (0.50f * semantic_sim + 0.30f * spatial_prox + 0.20f * actor_match);
    }

    [[nodiscard]] std::vector<ScoredMemory> QueryTopK(
        usize k,
        const MemoryRetrievalQuery& q,
        bool include_permanent = true
    ) const {
        if (k == 0 || records_.empty()) return {};
        std::vector<ScoredMemory> all;
        all.reserve(records_.size());
        for (usize i = 0; i < records_.size(); ++i) {
            if (!include_permanent && (records_[i].flags & MEMORY_FLAG_PERMANENT)) continue;
            const f32 score = EvaluateMemoryScore(records_[i], q);
            if (std::isfinite(score)) all.push_back(ScoredMemory{i, score});
        }
        const usize n = std::min(k, all.size());
        std::partial_sort(all.begin(), all.begin() + n, all.end(),
            [](const ScoredMemory& a, const ScoredMemory& b) { return a.score > b.score; });
        all.resize(n);
        return all;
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
        for (const auto& r : records_) {
            arr.emplace_back(Value::Object{
                {"memory_id", Value(Decimal{std::to_string(r.memory_id)})},
                {"timestamp", Value(Decimal{std::to_string(r.timestamp)})},
                {"x", Value(Decimal{FormatCanonicalFloat(r.spatial_pos.x)})},
                {"y", Value(Decimal{FormatCanonicalFloat(r.spatial_pos.y)})},
                {"z", Value(Decimal{FormatCanonicalFloat(r.spatial_pos.z)})},
                {"significance", Value(Decimal{FormatCanonicalFloat(r.significance)})},
                {"actor", Value(Decimal{std::to_string(r.primary_actor.value)})},
                {"event_type", Value(Decimal{std::to_string(r.event_type_id)})},
                {"feature_hash", Value(Decimal{std::to_string(r.context_feature_hash)})},
                {"summary", Value(r.summary)},
                {"access_count", Value(Decimal{std::to_string(r.access_count)})},
                {"flags", Value(Decimal{std::to_string(r.flags)})}
            });
            if (!r.channel.empty()) {
                auto& fields=std::get<Value::Object>(arr.back().data);
                fields.emplace_back("channel",Value(r.channel));
                fields.emplace_back("channel_title",Value(r.channel_title));
                fields.emplace_back("speaker_role",Value(r.speaker_role));
                fields.emplace_back("revision",Value(Decimal{std::to_string(r.revision)}));
                if (r.reply_rule) fields.emplace_back("reply_rule",Value(Decimal{std::to_string(r.reply_rule)}));
                if (r.reply_revision) fields.emplace_back("reply_revision",Value(Decimal{std::to_string(r.reply_revision)}));
            }
        }
        std::string out;
        const Value root(Value::Object{{"memories",Value(std::move(arr))},
            {"capacity",Value(Decimal{std::to_string(capacity_)})}});
        if (SerializeCanonicalJson(root,out,nullptr,StorageLimits())!=JsonError::NONE)
            throw std::length_error("无法编码角色的经历记录");
        return out;
    }

    [[nodiscard]] bool DeserializeFromJson(std::string_view json_text) {
        Value root;
        if (ParseJson(json_text,root,nullptr,StorageLimits())!=JsonError::NONE) return false;
        const Value* arr_val = core::Member(root, "memories");
        const auto* arr = arr_val ? std::get_if<Value::Array>(&arr_val->data) : nullptr;
        if (!arr) return false;
        u64 declared=capacity_;
        if (core::Member(root,"capacity") && !ReadU64(root,"capacity",declared)) return false;
        if (declared>(std::numeric_limits<usize>::max)()) return false;
        const auto capacity=declared?(std::max)(static_cast<usize>(declared),arr->size()):usize{};
        DynamicAgentMemoryStore candidate(capacity,time_unit_seconds_);
        for (const auto& item : *arr) {
            EpisodicMemoryRecord r{};
            u64 hash_u64 = 0, acc_u64 = 0, flg_u64 = 0;
            if (!ReadU64(item, "memory_id", r.memory_id) ||
                !ReadI64(item, "timestamp", r.timestamp) ||
                !ReadF32(item, "x", r.spatial_pos.x) ||
                !ReadF32(item, "y", r.spatial_pos.y) ||
                !ReadF32(item, "z", r.spatial_pos.z) ||
                !ReadF32(item, "significance", r.significance)) {
                return false;
            }
            static_cast<void>(ReadU64(item, "actor", r.primary_actor.value));
            static_cast<void>(ReadU64(item, "event_type", r.event_type_id));
            if (ReadU64(item, "feature_hash", hash_u64)) r.context_feature_hash = static_cast<u32>(hash_u64);
            if (ReadU64(item, "access_count", acc_u64)) r.access_count = static_cast<u32>(acc_u64);
            if (ReadU64(item, "flags", flg_u64)) r.flags = static_cast<u16>(flg_u64);
            if (const auto* s = core::Member(item, "summary")) {
                if (const auto* str = std::get_if<std::string>(&s->data)) r.summary = *str;
            }
            if (core::Member(item,"channel")) {
                const auto read=[&](const char* name,std::string& field) {
                    const auto* raw=core::Member(item,name);
                    const auto* text=raw?std::get_if<std::string>(&raw->data):nullptr;
                    if (!text || text->empty()) return false;
                    field=*text;
                    return true;
                };
                if ((core::Member(item,"reply_rule") && !ReadU64(item,"reply_rule",r.reply_rule)) ||
                    (core::Member(item,"reply_revision") && !ReadU64(item,"reply_revision",r.reply_revision))) return false;
                if (!read("channel",r.channel) || !read("channel_title",r.channel_title) ||
                    !read("speaker_role",r.speaker_role) || !ReadU64(item,"revision",r.revision)) return false;
            }
            if (candidate.InsertMemory(std::move(r))==SIZE_MAX) return false;
        }
        *this = std::move(candidate);
        return true;
    }

private:
    static std::string FormatCanonicalFloat(f64 v) {
        if (!std::isfinite(v) || v == 0.0) return "0";
        char buf[64];
        const auto digits=std::to_chars(buf,buf+sizeof(buf),v);
        std::string value;
        if (digits.ec==std::errc{} && core::NormalizeNumber(std::string_view(buf,static_cast<usize>(digits.ptr-buf)),
            value)==core::ValueError::NONE) return value;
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

    usize capacity_{256};
    f64 time_unit_seconds_{1.0};
    std::vector<EpisodicMemoryRecord> records_;
};

} // namespace worldloom::narrative
