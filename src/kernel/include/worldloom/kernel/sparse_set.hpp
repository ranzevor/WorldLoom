#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_values.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace worldloom::kernel {

inline constexpr u32 kSparseInvalidIndex = 0xFFFFFFFFu;

/**
 * @brief On-demand paged sparse-to-dense column store keyed by PersistentIdentity (or u64 ID).
 *
 * Eliminates fixed upfront shard capacities and supports both trivial PODs and rich value types
 * while keeping contiguous dense storage and O(1) swap-and-pop removal.
 */
template <typename TValue, usize kPageSize = 4096>
class PagedSparseSet {
    static_assert(kPageSize > 0, "Page size must be positive");
public:
    PagedSparseSet() = default;
    ~PagedSparseSet() = default;
    PagedSparseSet(const PagedSparseSet&) = default;
    PagedSparseSet& operator=(const PagedSparseSet&) = default;
    PagedSparseSet(PagedSparseSet&&) noexcept = default;
    PagedSparseSet& operator=(PagedSparseSet&&) noexcept = default;

    [[nodiscard]] bool Contains(PersistentIdentity id) const noexcept {
        return FindDenseIndex(id).has_value();
    }

    [[nodiscard]] TValue* Get(PersistentIdentity id) noexcept {
        const auto dense = FindDenseIndex(id);
        return dense ? &dense_values_[*dense] : nullptr;
    }

    [[nodiscard]] const TValue* Get(PersistentIdentity id) const noexcept {
        const auto dense = FindDenseIndex(id);
        return dense ? &dense_values_[*dense] : nullptr;
    }

    bool Emplace(PersistentIdentity id, const TValue& value) {
        if (!id.IsValid()) return false;
        if (const auto dense = FindDenseIndex(id)) {
            dense_values_[*dense] = value;
            return true;
        }
        const u32 new_dense = static_cast<u32>(dense_keys_.size());
        SetSparseSlot(id.value, new_dense);
        dense_keys_.push_back(id);
        dense_values_.push_back(value);
        return true;
    }

    bool Emplace(PersistentIdentity id, TValue&& value) {
        if (!id.IsValid()) return false;
        if (const auto dense = FindDenseIndex(id)) {
            dense_values_[*dense] = std::move(value);
            return true;
        }
        const u32 new_dense = static_cast<u32>(dense_keys_.size());
        SetSparseSlot(id.value, new_dense);
        dense_keys_.push_back(id);
        dense_values_.push_back(std::move(value));
        return true;
    }

    bool Remove(PersistentIdentity id) noexcept {
        const auto dense_opt = FindDenseIndex(id);
        if (!dense_opt) return false;
        const u32 removed = *dense_opt;
        const u32 last = static_cast<u32>(dense_keys_.size() - 1);
        if (removed != last) {
            const PersistentIdentity moved_id = dense_keys_[last];
            dense_keys_[removed] = moved_id;
            dense_values_[removed] = std::move(dense_values_[last]);
            SetSparseSlotNoAlloc(moved_id.value, removed);
        }
        SetSparseSlotNoAlloc(id.value, kSparseInvalidIndex);
        dense_keys_.pop_back();
        dense_values_.pop_back();
        return true;
    }

    void Clear() noexcept {
        low_pages_.clear();
        overflow_sparse_.clear();
        dense_keys_.clear();
        dense_values_.clear();
    }

    [[nodiscard]] usize Size() const noexcept { return dense_keys_.size(); }
    [[nodiscard]] bool Empty() const noexcept { return dense_keys_.empty(); }
    [[nodiscard]] usize AllocatedPageCount() const noexcept { return low_pages_.size(); }

    [[nodiscard]] std::span<const PersistentIdentity> Keys() const noexcept { return dense_keys_; }
    [[nodiscard]] std::span<TValue> Values() noexcept { return dense_values_; }
    [[nodiscard]] std::span<const TValue> Values() const noexcept { return dense_values_; }

private:
    static constexpr u64 kMaxDirectPages = 4096;

    [[nodiscard]] std::optional<u32> FindDenseIndex(PersistentIdentity id) const noexcept {
        if (!id.IsValid()) return std::nullopt;
        const u64 page_idx = id.value / kPageSize;
        if (page_idx < kMaxDirectPages) {
            if (page_idx >= low_pages_.size() || !low_pages_[page_idx]) return std::nullopt;
            const u32 dense = (*low_pages_[page_idx])[id.value % kPageSize];
            return dense == kSparseInvalidIndex ? std::nullopt : std::optional<u32>(dense);
        }
        const auto it = overflow_sparse_.find(id.value);
        if (it == overflow_sparse_.end() || it->second == kSparseInvalidIndex) return std::nullopt;
        return it->second;
    }

    void SetSparseSlot(u64 raw_id, u32 dense_idx) {
        const u64 page_idx = raw_id / kPageSize;
        if (page_idx < kMaxDirectPages) {
            if (page_idx >= low_pages_.size()) low_pages_.resize(page_idx + 1);
            if (!low_pages_[page_idx]) {
                low_pages_[page_idx] = std::make_shared<std::array<u32, kPageSize>>();
                low_pages_[page_idx]->fill(kSparseInvalidIndex);
            }
            (*low_pages_[page_idx])[raw_id % kPageSize] = dense_idx;
            return;
        }
        overflow_sparse_[raw_id] = dense_idx;
    }

    void SetSparseSlotNoAlloc(u64 raw_id, u32 dense_idx) noexcept {
        const u64 page_idx = raw_id / kPageSize;
        if (page_idx < kMaxDirectPages) {
            if (page_idx < low_pages_.size() && low_pages_[page_idx]) {
                (*low_pages_[page_idx])[raw_id % kPageSize] = dense_idx;
            }
            return;
        }
        const auto it = overflow_sparse_.find(raw_id);
        if (it != overflow_sparse_.end()) it->second = dense_idx;
    }

    std::vector<std::shared_ptr<std::array<u32, kPageSize>>> low_pages_;
    std::unordered_map<u64, u32> overflow_sparse_;
    std::vector<PersistentIdentity> dense_keys_;
    std::vector<TValue> dense_values_;
};

template <typename TValue>
using EntityColumnStore = PagedSparseSet<TValue>;

/**
 * @brief Projects typed entity field columns from a WorldSnapshot into contiguous sparse sets,
 *        and emits WorldRuntime StateMutations back from updated columns.
 */
class WorldFieldColumnProjection {
public:
    [[nodiscard]] static EntityColumnStore<f64> ProjectRealColumn(
        const WorldSnapshot& snap,
        u32 field_id
    ) {
        EntityColumnStore<f64> col;
        for (const auto& [id, state] : snap.entities) {
            const auto fit = state.fields.find(field_id);
            if (fit == state.fields.end()) continue;
            if (const auto* v = std::get_if<f64>(&fit->second.StorageValue())) {
                col.Emplace(id, *v);
            } else if (const auto* s = std::get_if<i64>(&fit->second.StorageValue())) {
                col.Emplace(id, static_cast<f64>(*s));
            } else if (const auto* u = std::get_if<u64>(&fit->second.StorageValue())) {
                col.Emplace(id, static_cast<f64>(*u));
            }
        }
        return col;
    }

    [[nodiscard]] static EntityColumnStore<i64> ProjectIntColumn(
        const WorldSnapshot& snap,
        u32 field_id
    ) {
        EntityColumnStore<i64> col;
        for (const auto& [id, state] : snap.entities) {
            const auto fit = state.fields.find(field_id);
            if (fit == state.fields.end()) continue;
            if (const auto* s = std::get_if<i64>(&fit->second.StorageValue())) {
                col.Emplace(id, *s);
            }
        }
        return col;
    }

    [[nodiscard]] static EntityColumnStore<u8> ProjectBoolColumn(
        const WorldSnapshot& snap,
        u32 field_id
    ) {
        EntityColumnStore<u8> col;
        for (const auto& [id, state] : snap.entities) {
            const auto fit = state.fields.find(field_id);
            if (fit == state.fields.end()) continue;
            if (const auto* b = std::get_if<bool>(&fit->second.StorageValue())) {
                col.Emplace(id, static_cast<u8>(*b ? 1 : 0));
            }
        }
        return col;
    }

    [[nodiscard]] static EntityColumnStore<PropertyValue> ProjectValueColumn(
        const WorldSnapshot& snap,
        u32 field_id
    ) {
        EntityColumnStore<PropertyValue> col;
        for (const auto& [id, state] : snap.entities) {
            const auto fit = state.fields.find(field_id);
            if (fit != state.fields.end()) {
                col.Emplace(id, fit->second);
            }
        }
        return col;
    }

    template <typename TValue>
    [[nodiscard]] static std::vector<StateMutation> EmitMutationsFromColumn(
        const EntityColumnStore<TValue>& col,
        u32 field_id,
        MutationOp op = MutationOp::SET
    ) {
        std::vector<StateMutation> out;
        const auto keys = col.Keys();
        const auto vals = col.Values();
        out.reserve(keys.size());
        for (usize i = 0; i < keys.size(); ++i) {
            StateMutation m{};
            m.entity = keys[i];
            m.field_id = field_id;
            m.operation = op;
            if constexpr (std::is_same_v<TValue, PropertyValue>) {
                m.value = vals[i];
            } else {
                m.value = PropertyValue(vals[i]);
            }
            out.push_back(std::move(m));
        }
        return out;
    }
};

} // namespace worldloom::kernel
