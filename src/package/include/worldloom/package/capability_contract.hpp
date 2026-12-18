#pragma once

#include <worldloom/narrative/field_class.hpp>
#include <charconv>

namespace worldloom::package {

struct CapabilityDomain {
    ~CapabilityDomain() = default;
    std::string id;
    kernel::VersionRef meaning;
    std::string type, unit;
    std::optional<core::Decimal> minimum, maximum;
    std::optional<std::vector<core::Value>> allowed;
};

struct CapabilityContract {
    ~CapabilityContract() = default;
    kernel::ResourceRef identity;
    kernel::VersionRef meaning;
    std::vector<CapabilityDomain> inputs = std::vector<CapabilityDomain>(0);
    CapabilityDomain output;
    std::vector<std::string> phases = std::vector<std::string>(0);
    std::vector<std::string> results = std::vector<std::string>(0);
    std::vector<kernel::VersionRef> effects = std::vector<kernel::VersionRef>(0);
    std::vector<kernel::VersionRef> retained = std::vector<kernel::VersionRef>(0);
    core::Decimal absolute_error{"0"};
};

struct CapabilityMapping {
    kernel::ResourceRef identity;
    kernel::VersionRef source_meaning, target_meaning;
    CapabilityDomain source, target;
    core::Decimal scale{"1"}, offset{"0"}, absolute_error{"0"};
};

enum class CompatibilityStatus { SATISFIED, NEEDS_ADAPTATION, NEEDS_MIGRATION, UNSATISFIED, INCOMPLETE };

struct CapabilityCompatibilityReport {
    ~CapabilityCompatibilityReport() = default;
    CompatibilityStatus status = CompatibilityStatus::INCOMPLETE;
    kernel::VersionRef requirement, provider;
    std::vector<kernel::VersionRef> mappings = std::vector<kernel::VersionRef>(0);
    core::Value context;
    core::Decimal absolute_error{"0"};
    std::string input_id;
    std::vector<std::pair<std::string, std::string>> issues = std::vector<std::pair<std::string, std::string>>(0);

    void Swap(CapabilityCompatibilityReport& other) noexcept {
        using std::swap;
        swap(status, other.status);
        swap(requirement, other.requirement);
        swap(provider, other.provider);
        mappings.swap(other.mappings);
        context.data.swap(other.context.data);
        absolute_error.text.swap(other.absolute_error.text);
        input_id.swap(other.input_id);
        issues.swap(other.issues);
    }
};

namespace capability_detail {

using core::Value;
using kernel::DefinitionError;
using kernel::DefinitionDiagnostic;
using kernel::VersionRef;
using kernel::definition_detail::ToValue;
using kernel::definition_detail::Parse;
using kernel::definition_detail::Text;
using kernel::definition_detail::Fail;

inline Value DomainValue(const CapabilityDomain& domain) {
    Value::Object result{{"id", Value(domain.id)}, {"meaning", ToValue(domain.meaning)},
        {"type", Value(domain.type)}, {"unit", Value(domain.unit)}};
    if (domain.minimum) result.emplace_back("min", Value(*domain.minimum));
    if (domain.maximum) result.emplace_back("max", Value(*domain.maximum));
    if (domain.allowed) result.emplace_back("allowed", Value(*domain.allowed));
    return Value(std::move(result));
}

inline bool ReadDomain(const Value& value, CapabilityDomain& output) {
    const auto* id = Text(core::Member(value, "id"));
    const auto* meaning = core::Member(value, "meaning");
    if (!narrative::field_class_detail::AllowedMembers(value, {"id", "meaning", "type", "unit", "min", "max", "allowed"}) ||
        !id || !kernel::definition_detail::Identifier(*id) || !meaning || !Parse(*meaning, output.meaning) ||
        !narrative::field_class_detail::ParseDomain(value, output)) return false;
    output.id = *id;
    return true;
}

inline bool ReadNumber(const Value* value, core::Decimal& output, bool nonnegative = false) {
    if (!value) return false;
    auto copy = *value;
    if (!narrative::field_class_detail::CanonicalPrimitive(copy)) return false;
    const auto* number = std::get_if<core::Decimal>(&copy.data);
    if (!number || (nonnegative && core::CompareCanonicalNumbers(number->text, "0e0") < 0)) return false;
    output = *number;
    return true;
}

template<class T, class Decode>
inline bool ReadList(const Value* value, std::vector<T>& output, Decode decode) {
    const auto* array = value ? std::get_if<Value::Array>(&value->data) : nullptr;
    if (!array) return false;
    for (const auto& item : *array) {
        T result;
        if (!decode(item, result)) return false;
        output.push_back(std::move(result));
    }
    return true;
}

inline bool ReadReference(const Value& value, VersionRef& output) { return Parse(value, output); }
inline bool ReadName(const Value& value, std::string& output) {
    const auto* text = Text(&value);
    if (!text || !kernel::definition_detail::Identifier(*text)) return false;
    output = *text;
    return true;
}

template<class T>
inline bool Unique(std::vector<T>& values) {
    std::sort(values.begin(), values.end());
    return std::adjacent_find(values.begin(), values.end()) == values.end();
}

inline bool ReadContract(const Value& value, CapabilityContract& output) {
    const auto* identity = core::Member(value, "identity");
    const auto* meaning = core::Member(value, "meaning");
    const auto* result = core::Member(value, "output");
    if (!kernel::definition_detail::ObjectSize(value, 9) || !identity || !meaning || !result ||
        !Parse(*identity, output.identity) || output.identity.kind != "capability" || !Parse(*meaning, output.meaning) ||
        !ReadDomain(*result, output.output) || output.output.id != "value" ||
        !ReadList(core::Member(value, "inputs"), output.inputs, ReadDomain) ||
        !ReadList(core::Member(value, "phases"), output.phases, ReadName) || output.phases.empty() || !Unique(output.phases) ||
        !ReadList(core::Member(value, "results"), output.results, ReadName) || output.results.empty() || !Unique(output.results) ||
        !ReadList(core::Member(value, "effects"), output.effects, ReadReference) || !Unique(output.effects) ||
        !ReadList(core::Member(value, "retained"), output.retained, ReadReference) || !Unique(output.retained) ||
        !ReadNumber(core::Member(value, "absolute_error"), output.absolute_error, true)) return false;
    std::sort(output.inputs.begin(), output.inputs.end(), [](const auto& a, const auto& b) { return core::Utf8ByteLess(a.id, b.id); });
    if (!narrative::field_class_detail::Numeric(output.output) &&
        core::CompareCanonicalNumbers(output.absolute_error.text, "0e0") != 0) return false;
    return std::adjacent_find(output.inputs.begin(), output.inputs.end(), [](const auto& a, const auto& b) { return a.id == b.id; }) == output.inputs.end();
}

inline Value ContractValue(const CapabilityContract& contract) {
    Value::Array inputs, phases, results, effects, retained;
    for (const auto& input : contract.inputs) inputs.push_back(DomainValue(input));
    for (const auto& phase : contract.phases) phases.emplace_back(phase);
    for (const auto& result : contract.results) results.emplace_back(result);
    for (const auto& effect : contract.effects) effects.push_back(ToValue(effect));
    for (const auto& item : contract.retained) retained.push_back(ToValue(item));
    return Value(Value::Object{{"identity", ToValue(contract.identity)}, {"meaning", ToValue(contract.meaning)},
        {"inputs", Value(std::move(inputs))}, {"output", DomainValue(contract.output)}, {"phases", Value(std::move(phases))},
        {"results", Value(std::move(results))}, {"effects", Value(std::move(effects))}, {"retained", Value(std::move(retained))},
        {"absolute_error", Value(contract.absolute_error)}});
}

inline bool ReadMapping(const Value& value, CapabilityMapping& output) {
    const auto* identity = core::Member(value, "identity");
    const auto* source_meaning = core::Member(value, "source_meaning");
    const auto* target_meaning = core::Member(value, "target_meaning");
    const auto* source = core::Member(value, "source");
    const auto* target = core::Member(value, "target");
    return kernel::definition_detail::ObjectSize(value, 8) && identity && source_meaning && target_meaning && source && target &&
        Parse(*identity, output.identity) && output.identity.kind == "adapter" &&
        Parse(*source_meaning, output.source_meaning) && Parse(*target_meaning, output.target_meaning) &&
        ReadDomain(*source, output.source) && ReadDomain(*target, output.target) &&
        output.source.id == "value" && output.target.id == "value" &&
        narrative::field_class_detail::Numeric(output.source) && narrative::field_class_detail::Numeric(output.target) &&
        ReadNumber(core::Member(value, "scale"), output.scale) && ReadNumber(core::Member(value, "offset"), output.offset) &&
        ReadNumber(core::Member(value, "absolute_error"), output.absolute_error, true);
}

inline Value MappingValue(const CapabilityMapping& mapping) {
    return Value(Value::Object{{"identity", ToValue(mapping.identity)}, {"source_meaning", ToValue(mapping.source_meaning)},
        {"target_meaning", ToValue(mapping.target_meaning)}, {"source", DomainValue(mapping.source)}, {"target", DomainValue(mapping.target)},
        {"scale", Value(mapping.scale)}, {"offset", Value(mapping.offset)}, {"absolute_error", Value(mapping.absolute_error)}});
}

inline std::vector<kernel::DefinitionDependency> ContractDependencies(const CapabilityContract& contract) {
    std::set<VersionRef> references{contract.meaning, contract.output.meaning};
    for (const auto& input : contract.inputs) references.insert(input.meaning);
    references.insert(contract.effects.begin(), contract.effects.end());
    references.insert(contract.retained.begin(), contract.retained.end());
    std::vector<kernel::DefinitionDependency> result;
    for (const auto& reference : references) result.push_back({"meaning", reference});
    return result;
}

inline std::vector<kernel::DefinitionDependency> MappingDependencies(const CapabilityMapping& mapping) {
    const std::set<VersionRef> references{mapping.source_meaning, mapping.target_meaning, mapping.source.meaning, mapping.target.meaning};
    std::vector<kernel::DefinitionDependency> result;
    for (const auto& reference : references) result.push_back({"meaning", reference});
    return result;
}

inline DefinitionError NormalizeContract(const kernel::DefinitionBody& input, const kernel::DefinitionSnapshot&,
    Value& output, DefinitionDiagnostic* diagnostic, const kernel::ResourceRef* target) {
    CapabilityContract contract;
    if (!ReadContract(input.content, contract) || (target && contract.identity != *target))
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "capability", "Capability contract is invalid");
    if (input.dependencies != ContractDependencies(contract))
        return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "capability", "Capability semantic dependencies differ");
    output = ContractValue(contract);
    return DefinitionError::NONE;
}

inline DefinitionError NormalizeMapping(const kernel::DefinitionBody& input, const kernel::DefinitionSnapshot&,
    Value& output, DefinitionDiagnostic* diagnostic, const kernel::ResourceRef* target) {
    CapabilityMapping mapping;
    if (!ReadMapping(input.content, mapping) || (target && mapping.identity != *target))
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "adapter", "Capability mapping is invalid");
    if (input.dependencies != MappingDependencies(mapping))
        return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "adapter", "Mapping semantic dependencies differ");
    output = MappingValue(mapping);
    return DefinitionError::NONE;
}

struct DecimalParts { std::string coefficient; int exponent = 0; };

inline bool Parts(const core::Decimal& value, DecimalParts& result) {
    std::string canonical;
    const auto code = core::NormalizeNumber(value.text, canonical);
    if (code == core::ValueError::ALLOCATION_FAILED) throw std::bad_alloc();
    if (code != core::ValueError::NONE) return false;
    const auto at = canonical.find('e');
    if (at == std::string::npos || at > 4096) return false;
    const auto parsed = std::from_chars(canonical.data() + at + 1, canonical.data() + canonical.size(), result.exponent);
    if (parsed.ec != std::errc{} || parsed.ptr != canonical.data() + canonical.size() ||
        result.exponent < -4096 || result.exponent > 4096) return false;
    result.coefficient = canonical.substr(0, at);
    return true;
}

inline bool DecimalResult(std::string coefficient, int exponent, core::Decimal& output) {
    const bool negative = coefficient.starts_with('-');
    const auto digits = negative ? std::string_view(coefficient).substr(1) : std::string_view(coefficient);
    coefficient = core::value_detail::Magnitude(digits);
    if (negative && coefficient != "0") coefficient.insert(coefficient.begin(), '-');
    const auto code = core::NormalizeNumber(coefficient + "e" + std::to_string(exponent), output.text);
    if (code == core::ValueError::ALLOCATION_FAILED) throw std::bad_alloc();
    return code == core::ValueError::NONE;
}

inline bool Add(const core::Decimal& left, const core::Decimal& right, core::Decimal& output) {
    DecimalParts a, b;
    if (!Parts(left, a) || !Parts(right, b)) return false;
    const auto exponent = (std::min)(a.exponent, b.exponent);
    if (a.coefficient.size() + static_cast<std::size_t>(a.exponent - exponent) > 8192 ||
        b.coefficient.size() + static_cast<std::size_t>(b.exponent - exponent) > 8192) return false;
    a.coefficient.append(static_cast<std::size_t>(a.exponent - exponent), '0');
    b.coefficient.append(static_cast<std::size_t>(b.exponent - exponent), '0');
    return DecimalResult(core::value_detail::SignedSum(a.coefficient, b.coefficient), exponent, output);
}

inline bool Multiply(const core::Decimal& left, const core::Decimal& right, core::Decimal& output) {
    DecimalParts a, b;
    if (!Parts(left, a) || !Parts(right, b)) return false;
    const bool negative = a.coefficient.starts_with('-') != b.coefficient.starts_with('-');
    if (a.coefficient.starts_with('-')) a.coefficient.erase(0, 1);
    if (b.coefficient.starts_with('-')) b.coefficient.erase(0, 1);
    if (a.coefficient.size() * b.coefficient.size() > 1024 * 1024) return false;
    std::vector<unsigned> digits(a.coefficient.size() + b.coefficient.size(), 0);
    for (std::size_t i = a.coefficient.size(); i-- > 0;)
        for (std::size_t j = b.coefficient.size(); j-- > 0;)
            digits[i + j + 1] += static_cast<unsigned>(a.coefficient[i] - '0') * static_cast<unsigned>(b.coefficient[j] - '0');
    for (std::size_t i = digits.size(); i-- > 1;) { digits[i - 1] += digits[i] / 10; digits[i] %= 10; }
    std::string coefficient;
    if (negative) coefficient.push_back('-');
    for (const auto digit : digits) coefficient.push_back(static_cast<char>('0' + digit));
    return DecimalResult(std::move(coefficient), a.exponent + b.exponent, output);
}

inline bool Transform(const core::Decimal& value, const CapabilityMapping& mapping, core::Decimal& output) {
    core::Decimal scaled;
    return Multiply(value, mapping.scale, scaled) && Add(scaled, mapping.offset, output);
}

inline bool IsIntegralDecimal(const core::Decimal& value) {
    DecimalParts parts;
    return Parts(value, parts) && parts.exponent >= 0;
}

inline bool Contains(const CapabilityDomain& container, const CapabilityDomain& values) {
    using narrative::field_class_detail::Within;
    if (container.meaning != values.meaning || container.unit != values.unit) return false;
    const auto allowed_for_type = [&](const Value& value) {
        if (container.type == "integer") {
            const auto* number = std::get_if<core::Decimal>(&value.data);
            if (!number || !IsIntegralDecimal(*number)) return false;
        }
        return Within(container, value);
    };
    if (values.allowed) {
        if (values.allowed->empty()) return false;
        return std::all_of(values.allowed->begin(), values.allowed->end(), allowed_for_type);
    }
    if (values.minimum && values.maximum && core::CompareCanonicalNumbers(values.minimum->text, values.maximum->text) == 0)
        return allowed_for_type(Value(*values.minimum));
    if (container.type != values.type && !(container.type == "number" && values.type == "integer")) return false;
    if (container.allowed) return false;
    if (container.minimum && (!values.minimum || core::CompareCanonicalNumbers(container.minimum->text, values.minimum->text) > 0)) return false;
    if (container.maximum && (!values.maximum || core::CompareCanonicalNumbers(container.maximum->text, values.maximum->text) < 0)) return false;
    return true;
}

inline bool TransformDomain(const CapabilityDomain& input, const CapabilityMapping& mapping, CapabilityDomain& output) {
    auto result = mapping.target;
    result.allowed.reset(); result.minimum.reset(); result.maximum.reset();
    DecimalParts scale, offset;
    if (!Parts(mapping.scale, scale) || !Parts(mapping.offset, offset)) return false;
    const bool zero_scale = scale.coefficient == "0";
    result.type = ((input.type == "integer" && scale.exponent >= 0) || zero_scale) && offset.exponent >= 0 ? "integer" : "number";
    const bool reversed = scale.coefficient.starts_with('-');
    const auto endpoint = [&](const std::optional<core::Decimal>& value, std::optional<core::Decimal>& destination) {
        if (!value) return true;
        core::Decimal mapped;
        if (!Transform(*value, mapping, mapped)) return false;
        destination = std::move(mapped);
        return true;
    };
    if (!endpoint(input.minimum, reversed ? result.maximum : result.minimum) ||
        !endpoint(input.maximum, reversed ? result.minimum : result.maximum)) return false;
    if (zero_scale) {
        core::Decimal canonical_offset;
        if (!Add(core::Decimal{"0"}, mapping.offset, canonical_offset)) return false;
        result.minimum = result.maximum = canonical_offset;
    }
    if (input.allowed) {
        result.allowed.emplace();
        for (const auto& value : *input.allowed) {
            const auto* number = std::get_if<core::Decimal>(&value.data);
            core::Decimal mapped;
            if (!number || !Transform(*number, mapping, mapped)) return false;
            result.allowed->emplace_back(std::move(mapped));
        }
    }
    output = std::move(result);
    return true;
}

inline const char* StatusName(CompatibilityStatus status) noexcept {
    switch (status) {
        case CompatibilityStatus::SATISFIED: return "satisfied";
        case CompatibilityStatus::NEEDS_ADAPTATION: return "needs_adaptation";
        case CompatibilityStatus::NEEDS_MIGRATION: return "needs_migration";
        case CompatibilityStatus::UNSATISFIED: return "unsatisfied";
        case CompatibilityStatus::INCOMPLETE: return "incomplete";
    }
    return "incomplete";
}

} // namespace capability_detail

inline constexpr std::string_view kCapabilityContractSchema = R"json({
 "$schema":"https://json-schema.org/draft/2020-12/schema","$id":"urn:worldloom:capability-contract:1",
 "type":"object","additionalProperties":false,
 "required":["identity","meaning","inputs","output","phases","results","effects","retained","absolute_error"],
 "properties":{"identity":{"$ref":"urn:worldloom:field-class:1#/$defs/resource"},"meaning":{"$ref":"urn:worldloom:field-class:1#/$defs/version"},
  "inputs":{"type":"array","items":{"$ref":"#/$defs/domain"}},"output":{"$ref":"#/$defs/domain"},
  "phases":{"type":"array","minItems":1,"uniqueItems":true,"items":{"type":"string"}},
  "results":{"type":"array","minItems":1,"uniqueItems":true,"items":{"type":"string"}},
  "effects":{"type":"array","uniqueItems":true,"items":{"$ref":"urn:worldloom:field-class:1#/$defs/version"}},
  "retained":{"type":"array","uniqueItems":true,"items":{"$ref":"urn:worldloom:field-class:1#/$defs/version"}},
  "absolute_error":{"type":"number","minimum":0}},
 "$defs":{"domain":{"type":"object","additionalProperties":false,"required":["id","meaning","type","unit"],"properties":{
  "id":{"type":"string","minLength":1},"meaning":{"$ref":"urn:worldloom:field-class:1#/$defs/version"},
  "type":{"enum":["boolean","integer","number","string"]},"unit":{"type":"string"},"min":{"type":"number"},"max":{"type":"number"},
  "allowed":{"type":"array","minItems":1,"items":{"type":["boolean","number","string"]}}}}}})json";

inline constexpr std::string_view kCapabilityMappingSchema = R"json({
 "$schema":"https://json-schema.org/draft/2020-12/schema","$id":"urn:worldloom:capability-mapping:1",
 "type":"object","additionalProperties":false,"required":["identity","source_meaning","target_meaning","source","target","scale","offset","absolute_error"],
 "properties":{"identity":{"$ref":"urn:worldloom:field-class:1#/$defs/resource"},
  "source_meaning":{"$ref":"urn:worldloom:field-class:1#/$defs/version"},"target_meaning":{"$ref":"urn:worldloom:field-class:1#/$defs/version"},
  "source":{"$ref":"urn:worldloom:capability-contract:1#/$defs/domain"},"target":{"$ref":"urn:worldloom:capability-contract:1#/$defs/domain"},
  "scale":{"type":"number"},"offset":{"type":"number"},"absolute_error":{"type":"number","minimum":0}}})json";

namespace capability_detail {

inline DefinitionError Install(kernel::DefinitionCatalog& catalog, const kernel::ResourceRef& resource,
    std::string_view schema, decltype(&NormalizeContract) normalize, std::uint64_t revision,
    VersionRef& output, DefinitionDiagnostic* diagnostic) noexcept {
    try {
        if (resource.kind != "schema") return Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "schema", "Capability schema requires a schema resource");
        const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(schema.data()), schema.size());
        VersionRef reference{resource, "1", kernel::definition_detail::Digest(bytes)};
        const auto code = catalog.RegisterArtifact(reference, bytes, revision, normalize, diagnostic);
        if (code == DefinitionError::NONE) output = std::move(reference);
        return code;
    } catch (const std::bad_alloc&) { return Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "schema", "Capability schema allocation failed"); }
}

template<class T, class Read>
inline bool Load(const kernel::DefinitionSnapshot& snapshot, const VersionRef& reference,
    std::string_view expected_schema, T& output, Read read) {
    const auto entry = snapshot.Lookup(reference);
    if (!entry || !entry->record) return false;
    const auto schema = snapshot.Lookup(entry->record->body.schema);
    if (!schema || std::string_view(reinterpret_cast<const char*>(schema->bytes.data()), schema->bytes.size()) != expected_schema) return false;
    return read(entry->record->body.content, output);
}

} // namespace capability_detail

inline kernel::DefinitionError InstallCapabilityContractSchema(kernel::DefinitionCatalog& catalog, const kernel::ResourceRef& resource,
    std::uint64_t revision, kernel::VersionRef& output, kernel::DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    return capability_detail::Install(catalog, resource, kCapabilityContractSchema, capability_detail::NormalizeContract, revision, output, diagnostic);
}

inline kernel::DefinitionError InstallCapabilityMappingSchema(kernel::DefinitionCatalog& catalog, const kernel::ResourceRef& resource,
    std::uint64_t revision, kernel::VersionRef& output, kernel::DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    return capability_detail::Install(catalog, resource, kCapabilityMappingSchema, capability_detail::NormalizeMapping, revision, output, diagnostic);
}

inline kernel::DefinitionBody CapabilityContractBody(const kernel::VersionRef& schema, const kernel::VersionRef& semantics,
    const CapabilityContract& contract) {
    return {schema, semantics, capability_detail::ContractValue(contract), capability_detail::ContractDependencies(contract)};
}

inline kernel::DefinitionBody CapabilityMappingBody(const kernel::VersionRef& schema, const kernel::VersionRef& semantics,
    const CapabilityMapping& mapping) {
    return {schema, semantics, capability_detail::MappingValue(mapping), capability_detail::MappingDependencies(mapping)};
}

inline core::Value CapabilityReportValue(const CapabilityCompatibilityReport& report) {
    using namespace capability_detail;
    Value::Array mappings, issues;
    for (const auto& mapping : report.mappings) mappings.push_back(ToValue(mapping));
    for (const auto& [aspect, reason] : report.issues) issues.emplace_back(Value::Object{{"aspect", Value(aspect)}, {"reason", Value(reason)}});
    return Value(Value::Object{{"status", Value(StatusName(report.status))}, {"requirement", ToValue(report.requirement)},
        {"provider", ToValue(report.provider)}, {"mappings", Value(std::move(mappings))}, {"context", report.context},
        {"absolute_error", Value(report.absolute_error)}, {"input_id", Value(report.input_id)}, {"issues", Value(std::move(issues))}});
}

inline kernel::DefinitionError CheckCapabilityCompatibility(const kernel::DefinitionSnapshot& snapshot,
    const kernel::VersionRef& requirement, const kernel::VersionRef& provider, const std::vector<kernel::VersionRef>& mappings,
    const core::Value& context, CapabilityCompatibilityReport& output, kernel::DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    using namespace capability_detail;
    try {
        if (!kernel::definition_detail::Valid(requirement) || !kernel::definition_detail::Valid(provider) ||
            std::any_of(mappings.begin(), mappings.end(), [](const auto& ref) { return !kernel::definition_detail::Valid(ref); }))
            return Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "compatibility", "Compatibility requires exact references");
        if (mappings.size() > 64) return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "mapping", "Mapping chain exceeds 64 stages");
        CapabilityCompatibilityReport report;
        report.requirement = requirement; report.provider = provider; report.mappings = mappings; report.context = context;
        Value::Array references;
        for (const auto& mapping : mappings) references.push_back(ToValue(mapping));
        Value inputs(Value::Object{{"checker", Value("worldloom.scalar-capability/1")}, {"requirement", ToValue(requirement)},
            {"provider", ToValue(provider)}, {"mappings", Value(std::move(references))}, {"context", context}});
        std::vector<std::uint8_t> bytes;
        const auto encoded = core::EncodeValue(inputs, bytes);
        if (encoded != core::ValueError::NONE) return Fail(diagnostic,
            encoded == core::ValueError::ALLOCATION_FAILED ? DefinitionError::ALLOCATION_FAILED : DefinitionError::INVALID_VALUE,
            "compatibility", "Compatibility inputs could not be encoded");
        report.input_id = kernel::definition_detail::Digest(bytes);
        const auto issue = [&](CompatibilityStatus status, std::string aspect, std::string reason) {
            if (report.status == CompatibilityStatus::SATISFIED || status == CompatibilityStatus::UNSATISFIED) report.status = status;
            report.issues.emplace_back(std::move(aspect), std::move(reason));
        };
        CapabilityContract wanted, offered;
        if (!Load(snapshot, requirement, kCapabilityContractSchema, wanted, ReadContract) ||
            !Load(snapshot, provider, kCapabilityContractSchema, offered, ReadContract)) {
            report.issues.emplace_back("contract", "An exact capability contract or its interpreter is unavailable");
        } else {
            report.status = CompatibilityStatus::SATISFIED;
            if (snapshot.Lookup(requirement)->record->body.semantics != snapshot.Lookup(provider)->record->body.semantics)
                issue(CompatibilityStatus::NEEDS_ADAPTATION, "semantics", "Capability semantic configurations differ");
            if (wanted.inputs.size() != offered.inputs.size()) issue(CompatibilityStatus::UNSATISFIED, "inputs", "Input sets differ");
            for (const auto& input : wanted.inputs) {
                const auto found = std::find_if(offered.inputs.begin(), offered.inputs.end(), [&](const auto& item) { return item.id == input.id; });
                if (found != offered.inputs.end() && (found->meaning != input.meaning || found->unit != input.unit))
                    issue(CompatibilityStatus::NEEDS_ADAPTATION, "inputs/" + input.id, "Input meaning or unit requires an explicit mapping");
                else if (found == offered.inputs.end() || !Contains(*found, input))
                    issue(CompatibilityStatus::UNSATISFIED, "inputs/" + input.id, "Provider does not accept the required semantic input domain");
            }
            auto domain = offered.output;
            auto meaning = offered.meaning;
            CapabilityMapping combined;
            report.absolute_error = offered.absolute_error;
            bool mapping_complete = true;
            for (const auto& reference : mappings) {
                CapabilityMapping mapping;
                if (!Load(snapshot, reference, kCapabilityMappingSchema, mapping, ReadMapping)) {
                    issue(CompatibilityStatus::INCOMPLETE, "mapping", "An exact mapping or its interpreter is unavailable");
                    mapping_complete = false;
                    break;
                }
                if (meaning != mapping.source_meaning || !Contains(mapping.source, domain)) {
                    issue(CompatibilityStatus::UNSATISFIED, "mapping", "Mapping source does not cover the preceding result");
                    mapping_complete = false;
                    break;
                }
                CapabilityDomain mapped;
                core::Decimal propagated, total, combined_scale, scaled_offset, combined_offset;
                auto scale = mapping.scale;
                if (scale.text.starts_with('-')) scale.text.erase(0, 1);
                if (!Multiply(combined.scale, mapping.scale, combined_scale) ||
                    !Multiply(combined.offset, mapping.scale, scaled_offset) || !Add(scaled_offset, mapping.offset, combined_offset))
                    return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "mapping", "Exact decimal mapping exceeds the scalar arithmetic budget");
                combined.scale = std::move(combined_scale); combined.offset = std::move(combined_offset); combined.target = mapping.target;
                if (!TransformDomain(offered.output, combined, mapped) || !Multiply(report.absolute_error, scale, propagated) ||
                    !Add(propagated, mapping.absolute_error, total))
                    return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "mapping", "Exact decimal mapping exceeds the scalar arithmetic budget");
                if (!Contains(mapping.target, mapped)) issue(CompatibilityStatus::UNSATISFIED, "mapping", "Mapped results exceed the target type, precision or domain");
                domain = std::move(mapped); meaning = mapping.target_meaning; report.absolute_error = std::move(total);
            }
            if (mapping_complete) {
                if (meaning != wanted.meaning || domain.meaning != wanted.output.meaning || domain.unit != wanted.output.unit)
                    issue(CompatibilityStatus::NEEDS_ADAPTATION, "output", "Result meaning or unit requires an explicit mapping");
                else if (!Contains(wanted.output, domain)) issue(CompatibilityStatus::UNSATISFIED, "output", "Provider results exceed the required type or domain");
                if (core::CompareCanonicalNumbers(report.absolute_error.text, wanted.absolute_error.text) > 0)
                    issue(CompatibilityStatus::UNSATISFIED, "absolute_error", "Composed error " + report.absolute_error.text + " exceeds " + wanted.absolute_error.text);
            }
            for (const auto& phase : wanted.phases)
                if (std::find(offered.phases.begin(), offered.phases.end(), phase) == offered.phases.end())
                    issue(CompatibilityStatus::UNSATISFIED, "phases", "A required completion phase is unavailable");
            for (const auto& result : offered.results)
                if (std::find(wanted.results.begin(), wanted.results.end(), result) == wanted.results.end())
                    issue(CompatibilityStatus::UNSATISFIED, "results", "Provider may return an unsupported result state");
            for (const auto& effect : offered.effects)
                if (std::find(wanted.effects.begin(), wanted.effects.end(), effect) == wanted.effects.end())
                    issue(CompatibilityStatus::UNSATISFIED, "effects", "Provider has an undeclared side effect");
            for (const auto& retained : wanted.retained)
                if (std::find(offered.retained.begin(), offered.retained.end(), retained) == offered.retained.end())
                    issue(CompatibilityStatus::NEEDS_MIGRATION, "retained", "Provider does not retain a required semantic item");
        }
        output.Swap(report);
        return DefinitionError::NONE;
    } catch (const std::bad_alloc&) { return Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "compatibility", "Compatibility check allocation failed"); }
}

inline kernel::DefinitionError MapCapabilityValue(const kernel::DefinitionSnapshot& snapshot,
    const std::vector<kernel::VersionRef>& mappings, const core::Value& input, core::Value& output,
    kernel::DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    using namespace capability_detail;
    try {
        if (mappings.size() > 64) return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "mapping", "Mapping chain exceeds 64 stages");
        auto result = input;
        if (!narrative::field_class_detail::CanonicalPrimitive(result))
            return Fail(diagnostic, DefinitionError::INVALID_VALUE, "mapping", "Mapping requires a primitive value");
        for (const auto& reference : mappings) {
            CapabilityMapping mapping;
            if (!Load(snapshot, reference, kCapabilityMappingSchema, mapping, ReadMapping))
                return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "mapping", "Exact mapping is unavailable");
            const auto* number = std::get_if<core::Decimal>(&result.data);
            core::Decimal mapped;
            if (!number || !narrative::field_class_detail::Within(mapping.source, result))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "mapping", "Value is outside the mapping source domain");
            if (!Transform(*number, mapping, mapped))
                return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "mapping", "Exact decimal mapping exceeds its arithmetic budget");
            result = Value(std::move(mapped));
            if (!narrative::field_class_detail::Within(mapping.target, result))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "mapping", "Mapped value violates the target type, precision or domain");
        }
        output.data.swap(result.data);
        return DefinitionError::NONE;
    } catch (const std::bad_alloc&) { return Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "mapping", "Capability mapping allocation failed"); }
}

} // namespace worldloom::package
