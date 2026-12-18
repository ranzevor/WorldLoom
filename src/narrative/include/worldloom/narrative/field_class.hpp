#pragma once

#include <worldloom/kernel/definition_catalog.hpp>
#include <set>

namespace worldloom::narrative {

using kernel::DefinitionBody;
using kernel::DefinitionDependency;
using kernel::DefinitionDiagnostic;
using kernel::DefinitionError;
using kernel::DefinitionSnapshot;
using kernel::ResourceRef;
using kernel::VersionRef;
using core::Value;

struct ClassField {
    std::string component, id, type, unit;
    Value default_value;
    std::optional<core::Decimal> minimum, maximum;
    std::optional<std::vector<Value>> allowed;
    std::optional<VersionRef> source;
};

using ClassFieldKey = std::pair<std::string, std::string>;

namespace field_class_detail {

template<class Domain>
inline bool Numeric(const Domain& field) noexcept { return field.type == "integer" || field.type == "number"; }
template<class Domain>
inline bool Matches(const Domain& field, const Value& value) noexcept {
    if (field.type == "boolean") return std::holds_alternative<bool>(value.data);
    if (field.type == "string") return std::holds_alternative<std::string>(value.data);
    const auto* number = std::get_if<core::Decimal>(&value.data);
    if (!number) return false;
    if (field.type == "number") return true;
    return field.type == "integer" && number->text.find("e-") == std::string::npos;
}
template<class Domain>
inline bool Within(const Domain& field, const Value& value) {
    if (!Matches(field, value)) return false;
    if (Numeric(field)) {
        const auto& text = std::get<core::Decimal>(value.data).text;
        if (field.minimum && core::CompareCanonicalNumbers(text, field.minimum->text) < 0) return false;
        if (field.maximum && core::CompareCanonicalNumbers(text, field.maximum->text) > 0) return false;
    }
    return !field.allowed || std::find(field.allowed->begin(), field.allowed->end(), value) != field.allowed->end();
}
inline bool CanonicalPrimitive(Value& value) {
    if (value.data.index() < 1 || value.data.index() > 3) return false;
    if (auto* number = std::get_if<core::Decimal>(&value.data)) {
        std::string normalized;
        const auto error = core::NormalizeNumber(number->text, normalized);
        if (error == core::ValueError::ALLOCATION_FAILED) throw std::bad_alloc();
        if (error != core::ValueError::NONE) return false;
        number->text = std::move(normalized);
    }
    return true;
}

inline bool AllowedMembers(const Value& value, std::initializer_list<std::string_view> allowed) {
    const auto* object = std::get_if<Value::Object>(&value.data);
    if (!object) return false;
    return std::all_of(object->begin(), object->end(), [&](const auto& member) {
        return std::find(allowed.begin(), allowed.end(), member.first) != allowed.end();
    });
}

template<class Domain>
inline bool ParseDomain(const Value& value, Domain& field) {
    using kernel::definition_detail::Text;
    const auto* type = Text(core::Member(value, "type"));
    const auto* unit = Text(core::Member(value, "unit"));
    if (!type || !unit || (*type != "boolean" && *type != "string" && *type != "integer" && *type != "number") ||
        !core::ValidUtf8(*unit, 256)) return false;
    field.type = *type;
    field.unit = *unit;
    if (!Numeric(field) && !unit->empty()) return false;
    const auto bound = [&](std::string_view key, std::optional<core::Decimal>& output) {
        const auto* input = core::Member(value, key);
        if (!input) return true;
        if (!Numeric(field)) return false;
        Value canonical = *input;
        if (!CanonicalPrimitive(canonical) || !Matches(field, canonical)) return false;
        output = std::get<core::Decimal>(std::move(canonical.data));
        return true;
    };
    if (!bound("min", field.minimum) || !bound("max", field.maximum)) return false;
    if (field.minimum && field.maximum && core::CompareCanonicalNumbers(field.minimum->text, field.maximum->text) > 0) return false;
    if (const auto* allowed = core::Member(value, "allowed")) {
        const auto* array = std::get_if<Value::Array>(&allowed->data);
        if (!array || array->empty()) return false;
        std::vector<std::pair<std::vector<std::uint8_t>, Value>> ordered;
        for (auto item : *array) {
            if (!CanonicalPrimitive(item) || !Matches(field, item)) return false;
            std::vector<std::uint8_t> bytes;
            const auto error = core::EncodeValue(item, bytes);
            if (error == core::ValueError::ALLOCATION_FAILED) throw std::bad_alloc();
            if (error != core::ValueError::NONE) return false;
            ordered.emplace_back(std::move(bytes), std::move(item));
        }
        std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        field.allowed.emplace();
        for (auto& item : ordered) {
            if (field.allowed->empty() || field.allowed->back() != item.second) field.allowed->push_back(std::move(item.second));
        }
    }
    if (field.allowed) {
        auto domain = field;
        domain.allowed.reset();
        for (const auto& allowed : *field.allowed) {
            if (!Within(domain, allowed)) return false;
        }
    }
    return true;
}

inline bool ParseField(const Value& value, ClassField& field) {
    using kernel::definition_detail::Text;
    if (!AllowedMembers(value, {"component", "id", "type", "unit", "default", "min", "max", "allowed", "source"})) return false;
    const auto* component = Text(core::Member(value, "component"));
    const auto* id = Text(core::Member(value, "id"));
    const auto* default_value = core::Member(value, "default");
    if (!component || !id || !default_value || !kernel::definition_detail::Identifier(*component) ||
        !kernel::definition_detail::Identifier(*id) || !ParseDomain(value, field)) return false;
    field.component = *component;
    field.id = *id;
    field.default_value = *default_value;
    if (!CanonicalPrimitive(field.default_value)) return false;
    if (const auto* source = core::Member(value, "source")) {
        if (const auto* text = Text(source)) {
            if (*text != "self") return false;
        } else {
            VersionRef ref;
            if (!kernel::definition_detail::Parse(*source, ref)) return false;
            field.source = std::move(ref);
        }
    }
    return Within(field, field.default_value);
}

inline Value FieldValue(const ClassField& field, bool include_source) {
    Value::Object object{{"component", Value(field.component)}, {"id", Value(field.id)},
        {"type", Value(field.type)}, {"unit", Value(field.unit)}, {"default", field.default_value}};
    if (field.minimum) object.emplace_back("min", Value(*field.minimum));
    if (field.maximum) object.emplace_back("max", Value(*field.maximum));
    if (field.allowed) object.emplace_back("allowed", Value(*field.allowed));
    if (include_source) object.emplace_back("source", field.source ? kernel::definition_detail::ToValue(*field.source) : Value("self"));
    return Value(std::move(object));
}

inline bool SameKey(const ClassField& a, const ClassField& b) noexcept { return a.component == b.component && a.id == b.id; }
inline bool KeyLess(const ClassField& a, const ClassField& b) noexcept {
    if (a.component != b.component) return core::Utf8ByteLess(a.component, b.component);
    return core::Utf8ByteLess(a.id, b.id);
}
inline bool ParseFields(const Value& value, std::vector<ClassField>& fields) {
    const auto* array = std::get_if<Value::Array>(&value.data);
    if (!array) return false;
    for (const auto& item : *array) {
        ClassField field;
        if (!ParseField(item, field)) return false;
        fields.push_back(std::move(field));
    }
    std::sort(fields.begin(), fields.end(), KeyLess);
    return std::adjacent_find(fields.begin(), fields.end(), SameKey) == fields.end();
}

inline std::string FormatFieldRef(const VersionRef& reference) {
    return reference.resource.id + "@" + reference.version + " " + reference.content_id;
}

inline void AppendUniqueFieldRef(std::vector<VersionRef>& target, const VersionRef& reference) {
    for (const auto& existing : target) {
        if (existing.resource.id == reference.resource.id && existing.version == reference.version &&
            existing.content_id == reference.content_id) {
            return;
        }
    }
    target.push_back(reference);
}

inline std::string FormatFieldRefList(const std::vector<VersionRef>& references) {
    std::string result;
    for (std::size_t idx = 0; idx < references.size(); ++idx) {
        if (idx > 0) result += ", ";
        result += FormatFieldRef(references[idx]);
    }
    return result;
}

template<class Domain>
inline bool Intersect(Domain& target, const Domain& incoming, bool require_tightening) {
    if (target.type != incoming.type || target.unit != incoming.unit) return false;
    if (require_tightening) {
        if (incoming.allowed) {
            if (incoming.allowed->empty()) return false;
            for (const auto& value : *incoming.allowed) if (!Within(target, value)) return false;
        } else {
            if (target.minimum && (!incoming.minimum || core::CompareCanonicalNumbers(incoming.minimum->text, target.minimum->text) < 0)) return false;
            if (target.maximum && (!incoming.maximum || core::CompareCanonicalNumbers(incoming.maximum->text, target.maximum->text) > 0)) return false;
            if (target.allowed) return false;
        }
    }
    if (incoming.minimum && (!target.minimum || core::CompareCanonicalNumbers(incoming.minimum->text, target.minimum->text) > 0)) target.minimum = incoming.minimum;
    if (incoming.maximum && (!target.maximum || core::CompareCanonicalNumbers(incoming.maximum->text, target.maximum->text) < 0)) target.maximum = incoming.maximum;
    if (target.minimum && target.maximum && core::CompareCanonicalNumbers(target.minimum->text, target.maximum->text) > 0) return false;
    if (incoming.allowed) {
        if (!target.allowed) target.allowed = incoming.allowed;
        else std::erase_if(*target.allowed, [&](const Value& value) {
            return std::find(incoming.allowed->begin(), incoming.allowed->end(), value) == incoming.allowed->end();
        });
    }
    if (target.allowed) {
        auto range = target;
        range.allowed.reset();
        std::erase_if(*target.allowed, [&](const Value& value) { return !Within(range, value); });
        if (target.allowed->empty()) return false;
    }
    return true;
}

using FieldContributors = std::vector<std::pair<VersionRef, ClassField>>;

inline std::string DiagnoseAncestorConflictMessage(
    const ClassField& existing,
    const FieldContributors& contributors,
    const VersionRef& incoming_ref,
    const ClassField& incoming) {
    std::vector<VersionRef> refs;
    if (existing.type != incoming.type) {
        for (const auto& contrib : contributors) {
            if (contrib.second.type == existing.type) AppendUniqueFieldRef(refs, contrib.first);
        }
        return "Inherited field conflicts on type (" + incoming.type + " from " + FormatFieldRef(incoming_ref) +
               " vs " + existing.type + " from " + FormatFieldRefList(refs) + ")";
    }
    if (existing.unit != incoming.unit) {
        for (const auto& contrib : contributors) {
            if (contrib.second.unit == existing.unit) AppendUniqueFieldRef(refs, contrib.first);
        }
        return "Inherited field conflicts on unit ('" + incoming.unit + "' from " + FormatFieldRef(incoming_ref) +
               " vs '" + existing.unit + "' from " + FormatFieldRefList(refs) + ")";
    }
    if (incoming.minimum && existing.maximum &&
        core::CompareCanonicalNumbers(incoming.minimum->text, existing.maximum->text) > 0) {
        for (const auto& contrib : contributors) {
            if (contrib.second.maximum &&
                core::CompareCanonicalNumbers(incoming.minimum->text, contrib.second.maximum->text) > 0) {
                AppendUniqueFieldRef(refs, contrib.first);
            }
        }
        return "Inherited field conflicts on minimum/maximum: minimum " + incoming.minimum->text +
               " from " + FormatFieldRef(incoming_ref) + " exceeds maximum from " + FormatFieldRefList(refs);
    }
    if (incoming.maximum && existing.minimum &&
        core::CompareCanonicalNumbers(incoming.maximum->text, existing.minimum->text) < 0) {
        for (const auto& contrib : contributors) {
            if (contrib.second.minimum &&
                core::CompareCanonicalNumbers(incoming.maximum->text, contrib.second.minimum->text) < 0) {
                AppendUniqueFieldRef(refs, contrib.first);
            }
        }
        return "Inherited field conflicts on minimum/maximum: maximum " + incoming.maximum->text +
               " from " + FormatFieldRef(incoming_ref) + " is below minimum from " + FormatFieldRefList(refs);
    }
    for (const auto& contrib : contributors) {
        ClassField merged_probe = contrib.second;
        if (!Intersect(merged_probe, incoming, false)) {
            AppendUniqueFieldRef(refs, contrib.first);
        }
    }
    if (refs.empty()) {
        for (const auto& contrib : contributors) {
            if (contrib.second.allowed || contrib.second.minimum || contrib.second.maximum) {
                AppendUniqueFieldRef(refs, contrib.first);
            }
        }
    }
    return "Inherited field conflicts on effective domain intersection between " +
           FormatFieldRef(incoming_ref) + " and " + FormatFieldRefList(refs);
}

inline void DiagnoseChildExpansion(
    const ClassField& inherited_effective,
    const FieldContributors& contributors,
    const ClassField& child_field,
    std::string& out_location,
    std::string& out_message) {
    const std::string field_path = child_field.component + "/" + child_field.id;
    std::vector<VersionRef> all_offending;
    std::vector<std::string> reasons;

    if (inherited_effective.type != child_field.type) {
        std::vector<VersionRef> refs;
        for (const auto& contrib : contributors) {
            if (contrib.second.type == inherited_effective.type) {
                AppendUniqueFieldRef(refs, contrib.first);
                AppendUniqueFieldRef(all_offending, contrib.first);
            }
        }
        reasons.push_back("type (" + child_field.type + " != " + inherited_effective.type +
                          (refs.empty() ? std::string() : " from " + FormatFieldRefList(refs)) + ")");
    }
    if (inherited_effective.unit != child_field.unit) {
        std::vector<VersionRef> refs;
        for (const auto& contrib : contributors) {
            if (contrib.second.unit == inherited_effective.unit) {
                AppendUniqueFieldRef(refs, contrib.first);
                AppendUniqueFieldRef(all_offending, contrib.first);
            }
        }
        reasons.push_back("unit ('" + child_field.unit + "' != '" + inherited_effective.unit + "'" +
                          (refs.empty() ? std::string() : " from " + FormatFieldRefList(refs)) + ")");
    }
    if (reasons.empty() && child_field.allowed) {
        if (child_field.allowed->empty()) {
            std::vector<VersionRef> refs;
            for (const auto& contrib : contributors) {
                AppendUniqueFieldRef(refs, contrib.first);
                AppendUniqueFieldRef(all_offending, contrib.first);
            }
            reasons.push_back("allowed (empty allowed set vs inherited domain" +
                              (refs.empty() ? std::string() : " from " + FormatFieldRefList(refs)) + ")");
        } else {
            std::vector<VersionRef> refs;
            for (const auto& candidate : *child_field.allowed) {
                if (!Within(inherited_effective, candidate)) {
                    for (const auto& contrib : contributors) {
                        if (!Within(contrib.second, candidate)) {
                            AppendUniqueFieldRef(refs, contrib.first);
                            AppendUniqueFieldRef(all_offending, contrib.first);
                        }
                    }
                }
            }
            if (!refs.empty()) {
                reasons.push_back("allowed (value outside inherited constraint from " + FormatFieldRefList(refs) + ")");
            } else {
                reasons.push_back("allowed/range (child field constraints yield an empty domain)");
            }
        }
    } else if (reasons.empty()) {
        if (inherited_effective.minimum &&
            (!child_field.minimum ||
             core::CompareCanonicalNumbers(child_field.minimum->text, inherited_effective.minimum->text) < 0)) {
            std::vector<VersionRef> refs;
            for (const auto& contrib : contributors) {
                if (contrib.second.minimum &&
                    (!child_field.minimum ||
                     core::CompareCanonicalNumbers(child_field.minimum->text, contrib.second.minimum->text) < 0)) {
                    AppendUniqueFieldRef(refs, contrib.first);
                    AppendUniqueFieldRef(all_offending, contrib.first);
                }
            }
            const std::string child_min = child_field.minimum ? child_field.minimum->text : "unbounded";
            reasons.push_back("minimum (" + child_min + " < " + inherited_effective.minimum->text +
                              (refs.empty() ? std::string() : " from " + FormatFieldRefList(refs)) + ")");
        }
        if (inherited_effective.maximum &&
            (!child_field.maximum ||
             core::CompareCanonicalNumbers(child_field.maximum->text, inherited_effective.maximum->text) > 0)) {
            std::vector<VersionRef> refs;
            for (const auto& contrib : contributors) {
                if (contrib.second.maximum &&
                    (!child_field.maximum ||
                     core::CompareCanonicalNumbers(child_field.maximum->text, contrib.second.maximum->text) > 0)) {
                    AppendUniqueFieldRef(refs, contrib.first);
                    AppendUniqueFieldRef(all_offending, contrib.first);
                }
            }
            const std::string child_max = child_field.maximum ? child_field.maximum->text : "unbounded";
            reasons.push_back("maximum (" + child_max + " > " + inherited_effective.maximum->text +
                              (refs.empty() ? std::string() : " from " + FormatFieldRefList(refs)) + ")");
        }
        if (inherited_effective.allowed) {
            std::vector<VersionRef> refs;
            for (const auto& contrib : contributors) {
                if (contrib.second.allowed) {
                    AppendUniqueFieldRef(refs, contrib.first);
                    AppendUniqueFieldRef(all_offending, contrib.first);
                }
            }
            reasons.push_back("allowed (child omits inherited allowed set" +
                              (refs.empty() ? std::string() : " from " + FormatFieldRefList(refs)) + ")");
        }
        if (reasons.empty()) {
            std::vector<VersionRef> refs;
            for (const auto& contrib : contributors) {
                AppendUniqueFieldRef(refs, contrib.first);
                AppendUniqueFieldRef(all_offending, contrib.first);
            }
            reasons.push_back("domain (intersection is empty" +
                              (refs.empty() ? std::string() : " with " + FormatFieldRefList(refs)) + ")");
        }
    }

    if (all_offending.empty()) {
        out_location = field_path;
    } else {
        out_location.clear();
        for (std::size_t idx = 0; idx < all_offending.size(); ++idx) {
            if (idx > 0) out_location += ", ";
            out_location += all_offending[idx].resource.id + "/" + field_path;
        }
    }

    out_message = "Child field changes type, unit or expands inherited constraint(s): ";
    for (std::size_t idx = 0; idx < reasons.size(); ++idx) {
        if (idx > 0) out_message += "; ";
        out_message += reasons[idx];
    }
}

inline bool InheritedDefaults(const Value& content, std::set<ClassFieldKey>& keys) {
    const auto* value = core::Member(content, "inherit_defaults");
    const auto* array = value ? std::get_if<Value::Array>(&value->data) : nullptr;
    if (!array) return false;
    for (const auto& item : *array) {
        const auto* component = kernel::definition_detail::Text(core::Member(item, "component"));
        const auto* id = kernel::definition_detail::Text(core::Member(item, "id"));
        if (!kernel::definition_detail::ObjectSize(item, 2) || !component || !id ||
            !kernel::definition_detail::Identifier(*component) || !kernel::definition_detail::Identifier(*id) ||
            !keys.emplace(*component, *id).second) return false;
    }
    return true;
}

inline DefinitionError NormalizeFields(const DefinitionBody& input, const DefinitionSnapshot& snapshot,
    Value& output, DefinitionDiagnostic* diagnostic, const ResourceRef* target, bool separate_defaults) {
    using kernel::definition_detail::Fail;
    const auto members_valid = separate_defaults ?
        AllowedMembers(input.content, {"identity", "fields", "inherit_defaults", "origin", "mro", "effective_fields"}) :
        AllowedMembers(input.content, {"identity", "fields", "mro", "effective_fields"});
    if (!members_valid)
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "content", "Field class has unknown members");
    const auto* identity_value = core::Member(input.content, "identity");
    const auto* fields_value = core::Member(input.content, "fields");
    ResourceRef identity;
    std::vector<ClassField> fields;
    if (!identity_value || !fields_value || !kernel::definition_detail::Parse(*identity_value, identity) ||
        identity.kind != "definition" || !ParseFields(*fields_value, fields))
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "fields", "Class identity, field type, unit, value or domain is invalid");
    if (target && *target != identity)
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "identity", "Class identity differs from the published resource");
    std::set<ClassFieldKey> inherited_defaults, default_sources;
    if (separate_defaults && !InheritedDefaults(input.content, inherited_defaults))
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "inherit_defaults", "Inherited default keys are invalid or duplicated");
    for (const auto& key : inherited_defaults)
        if (std::none_of(fields.begin(), fields.end(), [&](const auto& field) { return ClassFieldKey{field.component, field.id} == key; }))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "inherit_defaults", "Inherited default key has no local field constraint");
    auto inheritance_count = input.dependencies.size();
    const auto* origin = separate_defaults ? core::Member(input.content, "origin") : nullptr;
    if (origin) {
        VersionRef reference;
        if (!kernel::definition_detail::Parse(*origin, reference) || reference.resource.kind != "artifact")
            return Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "origin", "Class origin must reference an exact artifact");
        const auto artifact = snapshot.Lookup(reference);
        if (!artifact || artifact->record || !inheritance_count || input.dependencies.back().role != "origin" ||
            input.dependencies.back().reference != reference)
            return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "origin", "Class origin must be the final exact artifact dependency");
        --inheritance_count;
    }
    if (inheritance_count > 8)
        return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "dependencies", "Field class supports eight direct inheritance sources");
    for (auto& field : fields) field.source.reset();

    std::vector<VersionRef> universe;
    std::vector<std::vector<std::uint32_t>> parent_mros;
    std::vector<std::uint32_t> direct;
    const auto intern = [&](const VersionRef& reference) {
        auto found = std::find(universe.begin(), universe.end(), reference);
        if (found == universe.end()) { universe.push_back(reference); return static_cast<std::uint32_t>(universe.size()); }
        return static_cast<std::uint32_t>(found - universe.begin() + 1);
    };
    bool base_seen = false;
    for (const auto& dependency : std::span(input.dependencies).first(inheritance_count)) {
        if (dependency.role != "parent" && dependency.role != "trait")
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, dependency.role, "Field class dependency must be a parent or trait");
        if (dependency.role == "parent") {
            if (base_seen || !direct.empty()) return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "parent", "The base parent must be unique and precede traits");
            base_seen = true;
        }
        const auto entry = snapshot.Lookup(dependency.reference);
        if (!entry || !entry->record || entry->record->body.schema != input.schema || entry->record->body.semantics != input.semantics)
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, dependency.reference.resource.id, "Parent schema or semantics is incompatible");
        const auto* inherited_mro = core::Member(entry->record->body.content, "mro");
        const auto* ancestors = inherited_mro ? std::get_if<Value::Array>(&inherited_mro->data) : nullptr;
        if (!ancestors) return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "mro", "Parent has no compiled ancestry");
        const auto parent_id = intern(dependency.reference);
        direct.push_back(parent_id);
        std::vector<std::uint32_t> mro{parent_id};
        for (const auto& ancestor : *ancestors) {
            VersionRef reference;
            if (!kernel::definition_detail::Parse(ancestor, reference))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "mro", "Parent ancestry contains an invalid reference");
            mro.push_back(intern(reference));
        }
        parent_mros.push_back(std::move(mro));
    }
    const auto mro = worldloom::kernel::ComputeC3Linearization(0, direct, [&](std::uint32_t id) -> std::span<const std::uint32_t> {
        const auto found = std::find(direct.begin(), direct.end(), id);
        if (found == direct.end()) return {};
        return parent_mros[static_cast<std::size_t>(found - direct.begin())];
    });
    if (!mro.success)
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "mro", "C3 ancestry is inconsistent or exceeds eight sources and sixteen entries");

    std::vector<ClassField> effective;
    std::vector<FieldContributors> contributors;
    Value::Array ancestry;
    for (std::uint32_t i = 1; i < mro.count; ++i) {
        const auto& reference = universe[mro.sequence[i] - 1];
        const auto entry = snapshot.Lookup(reference);
        if (!entry || !entry->record || entry->record->body.schema != input.schema || entry->record->body.semantics != input.semantics)
            return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, reference.resource.id, "Exact ancestor is unavailable");
        const auto* declarations = core::Member(entry->record->body.content, "fields");
        std::vector<ClassField> inherited;
        std::set<ClassFieldKey> ancestor_defaults;
        if (separate_defaults && !InheritedDefaults(entry->record->body.content, ancestor_defaults))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, reference.resource.id, "Ancestor default inheritance declaration is invalid");
        if (!declarations || !ParseFields(*declarations, inherited))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, reference.resource.id, "Ancestor fields are invalid");
        for (auto& field : inherited) {
            ClassFieldKey key;
            if (separate_defaults) key = {field.component, field.id};
            const bool declares_default = !separate_defaults || !ancestor_defaults.contains(key);
            auto existing = std::find_if(effective.begin(), effective.end(), [&](const ClassField& value) { return SameKey(value, field); });
            if (existing == effective.end()) {
                field.source = reference;
                contributors.push_back({{reference, field}});
                effective.push_back(std::move(field));
            } else {
                const auto field_idx = static_cast<std::size_t>(existing - effective.begin());
                const ClassField field_copy = field;
                if (!Intersect(*existing, field, false)) {
                    return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, reference.resource.id + "/" + field.component + "/" + field.id,
                                DiagnoseAncestorConflictMessage(*existing, contributors[field_idx], reference, field_copy));
                }
                contributors[field_idx].emplace_back(reference, field_copy);
                if (separate_defaults && declares_default && !default_sources.contains(key)) {
                    existing->default_value = field.default_value;
                    existing->source = reference;
                }
            }
            if (separate_defaults && declares_default) default_sources.insert(key);
        }
        ancestry.push_back(kernel::definition_detail::ToValue(reference));
    }
    for (auto& field : fields) {
        ClassFieldKey key;
        if (separate_defaults) key = {field.component, field.id};
        const bool inherits_default = separate_defaults && inherited_defaults.contains(key);
        auto existing = std::find_if(effective.begin(), effective.end(), [&](const ClassField& value) { return SameKey(value, field); });
        if (existing == effective.end()) {
            if (inherits_default)
                return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, field.component + "/" + field.id, "Field has no inherited default declaration");
            effective.push_back(field);
            contributors.emplace_back();
        }
        else {
            const auto field_idx = static_cast<std::size_t>(existing - effective.begin());
            if (!Intersect(*existing, field, true)) {
                std::string err_location;
                std::string err_message;
                DiagnoseChildExpansion(*existing, contributors[field_idx], field, err_location, err_message);
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, err_location, err_message);
            }
            if (inherits_default) field.default_value = existing->default_value;
            else {
                existing->default_value = field.default_value;
                existing->source.reset();
            }
        }
        if (separate_defaults && !inherits_default) default_sources.insert(key);
    }
    std::sort(effective.begin(), effective.end(), KeyLess);
    Value::Array local_values, effective_values;
    for (auto& field : fields) {
        field.source.reset();
        local_values.push_back(FieldValue(field, false));
    }
    for (const auto& field : effective) {
        if (separate_defaults && !default_sources.contains({field.component, field.id}))
            return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, field.component + "/" + field.id, "Field has no explicit default source in its exact ancestry");
        if (!Within(field, field.default_value))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, field.component + "/" + field.id, "Default value violates the combined field domain");
        effective_values.push_back(FieldValue(field, true));
    }
    output = Value(Value::Object{{"identity", kernel::definition_detail::ToValue(identity)},
        {"fields", Value(std::move(local_values))}, {"mro", Value(std::move(ancestry))}, {"effective_fields", Value(std::move(effective_values))}});
    if (separate_defaults) {
        Value::Array keys;
        for (const auto& [component, id] : inherited_defaults)
            keys.emplace_back(Value::Object{{"component", Value(component)}, {"id", Value(id)}});
        std::get<Value::Object>(output.data).emplace_back("inherit_defaults", Value(std::move(keys)));
        if (origin) std::get<Value::Object>(output.data).emplace_back("origin", *origin);
    }
    return DefinitionError::NONE;
}

inline DefinitionError Normalize(const DefinitionBody& input, const DefinitionSnapshot& snapshot,
    Value& output, DefinitionDiagnostic* diagnostic, const ResourceRef* target) {
    return NormalizeFields(input, snapshot, output, diagnostic, target, false);
}

} // namespace field_class_detail

inline constexpr std::string_view kFieldClassSchema = R"json({
  "$schema":"https://json-schema.org/draft/2020-12/schema",
  "$id":"urn:worldloom:field-class:1",
  "type":"object",
  "required":["identity","fields"],
  "additionalProperties":false,
  "properties":{
    "identity":{"$ref":"#/$defs/resource"},
    "fields":{"type":"array","items":{"$ref":"#/$defs/field"}},
    "mro":{"type":"array","readOnly":true,"items":{"$ref":"#/$defs/version"}},
    "effective_fields":{"type":"array","readOnly":true,"items":{"$ref":"#/$defs/field"}}
  },
  "$defs":{
    "resource":{"type":"object","additionalProperties":false,"required":["authority","kind","id"],"properties":{
      "authority":{"type":"string","minLength":1,"maxLength":256},
      "kind":{"type":"string","minLength":1,"maxLength":256},
      "id":{"type":"string","minLength":1,"maxLength":256}}},
    "version":{"type":"object","additionalProperties":false,"required":["resource","version","content_id"],"properties":{
      "resource":{"$ref":"#/$defs/resource"},"version":{"type":"string","minLength":1,"maxLength":256},
      "content_id":{"type":"string","pattern":"^sha256:[0-9a-f]{64}$"}}},
    "field":{
    "type":"object","required":["component","id","type","unit","default"],"additionalProperties":false,
    "properties":{
      "component":{"type":"string","minLength":1,"maxLength":256},
      "id":{"type":"string","minLength":1,"maxLength":256},
      "type":{"enum":["boolean","integer","number","string"]},
      "unit":{"type":"string","maxLength":256},
      "default":{"type":["boolean","number","string"]},
      "min":{"type":"number"},"max":{"type":"number"},
      "allowed":{"type":"array","minItems":1,"items":{"type":["boolean","number","string"]}},
      "source":{"oneOf":[{"const":"self"},{"$ref":"#/$defs/version"}]}
    }
  }}
})json";

inline DefinitionError InstallFieldClassSchema(kernel::DefinitionCatalog& catalog, const ResourceRef& resource,
                                               std::uint64_t expected_revision, VersionRef& output,
                                               DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    try {
        if (resource.kind != "schema")
            return kernel::definition_detail::Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "schema", "Schema resource kind must be schema");
        const auto bytes = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(kFieldClassSchema.data()), kFieldClassSchema.size());
        VersionRef reference{resource, "1", kernel::definition_detail::Digest(bytes)};
        const auto error = catalog.RegisterArtifact(reference, bytes, expected_revision, field_class_detail::Normalize, diagnostic);
        if (error == DefinitionError::NONE) output = std::move(reference);
        return error;
    } catch (const std::bad_alloc&) {
        return kernel::definition_detail::Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "schema", "Field class schema allocation failed");
    }
}

inline DefinitionBody FieldClassBody(const VersionRef& schema, const VersionRef& semantics, const ResourceRef& identity,
                                     const std::vector<ClassField>& fields, std::vector<DefinitionDependency> parents = {}) {
    Value::Array declarations;
    for (const auto& field : fields) declarations.push_back(field_class_detail::FieldValue(field, false));
    return {schema, semantics, Value(Value::Object{{"identity", kernel::definition_detail::ToValue(identity)},
        {"fields", Value(std::move(declarations))}}), std::move(parents)};
}

} // namespace worldloom::narrative
