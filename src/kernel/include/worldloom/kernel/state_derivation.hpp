#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/definition_catalog.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <charconv>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace worldloom::kernel {

/**
 * @brief Named/ID'd prototype field overlay layer (Class default / Trait / Buff).
 */
struct PrototypeFieldLayer {
    u64 layer_id = 0;
    std::string label;
    std::map<u32, PropertyValue> fields;
};

/**
 * @brief Result of compacting local overrides against derived prototype + trait layers.
 */
struct CompactionOutcome {
    std::map<u32, PropertyValue> minimal_overrides;
    usize stripped_derived_fields = 0;
    bool purely_derived = false;
};

/**
 * @brief Schema-driven 3-tier state derivation engine:
 *        Tier 1 (Base Prototype Defaults) -> Tier 2 (Ordered Trait Overlays) -> Tier 3 (Local Entity Fields).
 *
 * Replaces the 32-byte raw offset limit with full arbitrary-field PropertyValue derivation
 * aligned with WorldRuntime::EntityState and DefinitionCatalog.
 */
class SchemaStateDerivationEngine {
public:
    [[nodiscard]] static std::map<u32, PropertyValue> DeriveDefaultFields(
        const std::map<u32, PropertyValue>& base_prototype,
        std::span<const PrototypeFieldLayer> traits
    ) {
        std::map<u32, PropertyValue> result = base_prototype;
        for (const auto& trait : traits) {
            for (const auto& [field_id, val] : trait.fields) {
                result.insert_or_assign(field_id, val);
            }
        }
        return result;
    }

    [[nodiscard]] static std::map<u32, PropertyValue> DeriveFields(
        const std::map<u32, PropertyValue>& base_prototype,
        std::span<const PrototypeFieldLayer> traits,
        const std::map<u32, PropertyValue>& local_overrides
    ) {
        std::map<u32, PropertyValue> result = DeriveDefaultFields(base_prototype, traits);
        for (const auto& [field_id, val] : local_overrides) {
            result.insert_or_assign(field_id, val);
        }
        return result;
    }

    [[nodiscard]] static CompactionOutcome ComputeMinimalOverrides(
        const std::map<u32, PropertyValue>& base_prototype,
        std::span<const PrototypeFieldLayer> traits,
        const std::map<u32, PropertyValue>& effective_fields
    ) {
        const auto defaults = DeriveDefaultFields(base_prototype, traits);
        CompactionOutcome out;
        for (const auto& [field_id, val] : effective_fields) {
            const auto it = defaults.find(field_id);
            if (it != defaults.end() && it->second == val) {
                ++out.stripped_derived_fields;
            } else {
                out.minimal_overrides.emplace(field_id, val);
            }
        }
        out.purely_derived = out.minimal_overrides.empty();
        return out;
    }

    [[nodiscard]] static std::vector<StateMutation> BuildDiffMutations(
        PersistentIdentity entity,
        const std::map<u32, PropertyValue>& before_fields,
        const std::map<u32, PropertyValue>& target_fields
    ) {
        std::vector<StateMutation> out;
        if (!entity.IsValid()) return out;
        for (const auto& [field_id, val] : target_fields) {
            const auto it = before_fields.find(field_id);
            if (it != before_fields.end() && it->second == val) continue;
            out.push_back(StateMutation{entity, field_id, MutationOp::SET, val});
        }
        return out;
    }

    /**
     * @brief Reads prototype default fields from a DefinitionRecord whose content holds a
     *        "default_fields" JSON/Value object keyed by numeric field IDs (e.g. {"101": 100}).
     */
    [[nodiscard]] static std::map<u32, PropertyValue> ExtractCatalogDefaults(
        const DefinitionLease& lease,
        std::string_view section_key = "default_fields"
    ) {
        std::map<u32, PropertyValue> out;
        if (!lease.entry || !lease.entry->record) return out;
        const core::Value* section = core::Member(lease.entry->record->body.content, section_key);
        if (!section) return out;
        const auto* obj = std::get_if<core::Value::Object>(&section->data);
        if (!obj) return out;
        for (const auto& [k, v] : *obj) {
            u32 field_id = 0;
            const auto res = std::from_chars(k.data(), k.data() + k.size(), field_id);
            if (res.ec != std::errc{} || res.ptr != k.data() + k.size() || field_id == 0) continue;
            if (const auto* b = std::get_if<bool>(&v.data)) {
                out.emplace(field_id, PropertyValue(*b));
            } else if (const auto* s = std::get_if<std::string>(&v.data)) {
                out.emplace(field_id, PropertyValue(*s));
            } else if (const auto* dec = std::get_if<core::Decimal>(&v.data)) {
                const bool has_fraction =
                    dec->text.find('.') != std::string::npos ||
                    dec->text.find('e') != std::string::npos ||
                    dec->text.find('E') != std::string::npos;
                if (!has_fraction) {
                    i64 iv = 0;
                    const auto ires = std::from_chars(
                        dec->text.data(), dec->text.data() + dec->text.size(), iv);
                    if (ires.ec == std::errc{} && ires.ptr == dec->text.data() + dec->text.size()) {
                        out.emplace(field_id, PropertyValue(iv));
                        continue;
                    }
                    u64 uv = 0;
                    const auto ures = std::from_chars(
                        dec->text.data(), dec->text.data() + dec->text.size(), uv);
                    if (ures.ec == std::errc{} && ures.ptr == dec->text.data() + dec->text.size()) {
                        out.emplace(field_id, PropertyValue(uv));
                        continue;
                    }
                }
                double d = 0.0;
                const auto dres = std::from_chars(
                    dec->text.data(), dec->text.data() + dec->text.size(), d, std::chars_format::general);
                if (dres.ec == std::errc{}) out.emplace(field_id, PropertyValue(d));
            }
        }
        return out;
    }

    [[nodiscard]] static std::map<u32, PropertyValue> DeriveFromCatalog(
        const DefinitionSnapshot& catalog,
        const VersionRef& prototype_ref,
        std::span<const PrototypeFieldLayer> traits,
        const EntityState& entity
    ) {
        const auto entry = catalog.Lookup(prototype_ref);
        DefinitionLease lease{catalog, entry};
        const auto base = ExtractCatalogDefaults(lease);
        return DeriveFields(base, traits, entity.fields);
    }
};

} // namespace worldloom::kernel
