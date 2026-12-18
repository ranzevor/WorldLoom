#pragma once

#include <worldloom/core/value.hpp>
#include <worldloom/kernel/class_revision.hpp>
#include <compare>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>

namespace worldloom::kernel {

using core::Value;

struct ResourceRef {
    std::string authority, kind, id;
    auto operator<=>(const ResourceRef&) const = default;
};

struct VersionRef {
    ResourceRef resource;
    std::string version, content_id;
    auto operator<=>(const VersionRef&) const = default;
};

struct DefinitionDependency {
    std::string role;
    VersionRef reference;
    bool operator==(const DefinitionDependency&) const = default;
};

struct DefinitionBody {
    VersionRef schema, semantics;
    Value content;
    std::vector<DefinitionDependency> dependencies;
    bool operator==(const DefinitionBody&) const = default;
};

enum class DefinitionError {
    NONE, INVALID_VALUE, INVALID_REFERENCE, MISSING_DEPENDENCY, UNSUPPORTED_SCHEMA,
    CONTENT_CONFLICT, STALE_CATALOG, CAPACITY_EXCEEDED, VALIDATION_FAILED,
    ALLOCATION_FAILED, PROVIDER_FAILED, CORRUPT_ARCHIVE
};

struct DefinitionDiagnostic {
    DefinitionError code = DefinitionError::NONE;
    std::string location, message;
};

struct DefinitionLimits {
    core::ValueLimits value;
    std::size_t max_entries = 4096;
    std::size_t max_archive_bytes = 64 * 1024 * 1024;
};

class DefinitionSnapshot;
using DefinitionNormalizer = std::function<DefinitionError(
    const DefinitionBody&, const DefinitionSnapshot&, Value&, DefinitionDiagnostic*, const ResourceRef*)>;

struct DefinitionRecord {
    VersionRef reference;
    DefinitionBody body;
    ResourceRef source_operation;
};

struct DefinitionEntry {
    VersionRef reference;
    std::vector<std::uint8_t> bytes;
    std::optional<DefinitionRecord> record;
    DefinitionNormalizer normalize;
};

namespace definition_detail {

using Key = std::pair<ResourceRef, std::string>;
struct State {
    std::uint64_t revision = 0;
    std::map<Key, std::shared_ptr<const DefinitionEntry>> entries;
};

inline DefinitionError Fail(DefinitionDiagnostic* diagnostic, DefinitionError code,
                            std::string_view location, std::string_view message) noexcept {
    if (diagnostic) {
        diagnostic->code = code;
        try { diagnostic->location = location; diagnostic->message = message; } catch (...) {}
    }
    return code;
}

inline bool Identifier(std::string_view text) noexcept {
    return !text.empty() && core::ValidUtf8(text, 256);
}
inline bool Valid(const ResourceRef& ref) noexcept {
    return Identifier(ref.authority) && Identifier(ref.kind) && Identifier(ref.id);
}
inline bool ContentId(std::string_view text) noexcept {
    if (text.size() != 71 || !text.starts_with("sha256:")) return false;
    return std::all_of(text.begin() + 7, text.end(), [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    });
}
inline bool Valid(const VersionRef& ref) noexcept {
    return Valid(ref.resource) && Identifier(ref.version) && ContentId(ref.content_id);
}

inline std::size_t ReferenceBytes(const VersionRef& ref) noexcept {
    return 228 + ref.resource.authority.size() + ref.resource.kind.size() +
           ref.resource.id.size() + ref.version.size();
}

inline std::string Digest(std::span<const std::uint8_t> bytes, std::string_view domain = {}) {
    worldloom::kernel::SHA256 hash;
    if (!domain.empty()) {
        hash.Update(domain);
        const std::uint8_t separator = 0;
        hash.Update(std::span<const std::uint8_t>(&separator, 1));
    }
    hash.Update(bytes);
    const auto digest = hash.Finalize();
    constexpr char hex[] = "0123456789abcdef";
    std::string result = "sha256:";
    for (const auto byte : digest.bytes) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

inline Value ToValue(const ResourceRef& ref) {
    return Value(Value::Object{{"authority", Value(ref.authority)}, {"kind", Value(ref.kind)}, {"id", Value(ref.id)}});
}
inline Value ToValue(const VersionRef& ref) {
    return Value(Value::Object{{"resource", ToValue(ref.resource)}, {"version", Value(ref.version)}, {"content_id", Value(ref.content_id)}});
}
inline Value ToValue(const DefinitionBody& body) {
    Value::Array dependencies;
    dependencies.reserve(body.dependencies.size());
    for (const auto& dependency : body.dependencies) {
        dependencies.emplace_back(Value::Object{{"role", Value(dependency.role)}, {"reference", ToValue(dependency.reference)}});
    }
    return Value(Value::Object{
        {"content", Value(Value::Object{{"schema", ToValue(body.schema)}, {"value", body.content}})},
        {"semantics", ToValue(body.semantics)}, {"dependencies", Value(std::move(dependencies))}});
}

inline const std::string* Text(const Value* value) noexcept {
    return value ? std::get_if<std::string>(&value->data) : nullptr;
}
inline bool ObjectSize(const Value& value, std::size_t count) noexcept {
    const auto* object = std::get_if<Value::Object>(&value.data);
    return object && object->size() == count;
}
inline bool Parse(const Value& value, ResourceRef& ref) {
    const auto* authority = Text(core::Member(value, "authority"));
    const auto* kind = Text(core::Member(value, "kind"));
    const auto* id = Text(core::Member(value, "id"));
    if (!ObjectSize(value, 3) || !authority || !kind || !id) return false;
    ref = {*authority, *kind, *id};
    return Valid(ref);
}
inline bool Parse(const Value& value, VersionRef& ref) {
    const auto* resource = core::Member(value, "resource");
    const auto* version = Text(core::Member(value, "version"));
    const auto* content_id = Text(core::Member(value, "content_id"));
    if (!ObjectSize(value, 3) || !resource || !version || !content_id || !Parse(*resource, ref.resource)) return false;
    ref.version = *version;
    ref.content_id = *content_id;
    return Valid(ref);
}
inline bool Parse(const Value& value, DefinitionBody& body) {
    const auto* content = core::Member(value, "content");
    const auto* semantics = core::Member(value, "semantics");
    const auto* deps = core::Member(value, "dependencies");
    if (!ObjectSize(value, 3) || !content || !ObjectSize(*content, 2) || !semantics || !deps) return false;
    const auto* schema = core::Member(*content, "schema");
    const auto* payload = core::Member(*content, "value");
    const auto* dependencies = std::get_if<Value::Array>(&deps->data);
    if (!schema || !payload || !dependencies || !Parse(*schema, body.schema) || !Parse(*semantics, body.semantics)) return false;
    body.content = *payload;
    for (const auto& item : *dependencies) {
        DefinitionDependency dependency;
        const auto* role = Text(core::Member(item, "role"));
        const auto* reference = core::Member(item, "reference");
        if (!ObjectSize(item, 2) || !role || !Identifier(*role) || !reference || !Parse(*reference, dependency.reference)) return false;
        dependency.role = *role;
        body.dependencies.push_back(std::move(dependency));
    }
    return true;
}

inline std::string Hex(std::span<const std::uint8_t> bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (auto byte : bytes) { result += digits[byte >> 4]; result += digits[byte & 15]; }
    return result;
}
inline bool Unhex(std::string_view text, std::size_t limit, std::vector<std::uint8_t>& bytes) {
    if (text.size() % 2 || text.size() / 2 > limit) return false;
    auto digit = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        return -1;
    };
    bytes.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int high = digit(text[i]), low = digit(text[i + 1]);
        if (high < 0 || low < 0) return false;
        bytes.push_back(static_cast<std::uint8_t>(high * 16 + low));
    }
    return true;
}

} // namespace definition_detail

class DefinitionSnapshot {
    std::shared_ptr<const definition_detail::State> state_;
    explicit DefinitionSnapshot(std::shared_ptr<const definition_detail::State> state) : state_(std::move(state)) {}
    friend class DefinitionCatalog;
public:
    DefinitionSnapshot() = default;
    std::uint64_t Revision() const noexcept { return state_ ? state_->revision : 0; }
    std::size_t Size() const noexcept { return state_ ? state_->entries.size() : 0; }
    std::shared_ptr<const DefinitionEntry> Lookup(const VersionRef& reference) const {
        if (!state_) return {};
        const auto found = state_->entries.find({reference.resource, reference.version});
        if (found == state_->entries.end() || found->second->reference != reference) return {};
        return found->second;
    }
};

struct CompiledDefinition {
    DefinitionBody body;
    std::vector<std::uint8_t> canonical_bytes;
    std::string content_id;
    DefinitionSnapshot catalog;
};

struct DefinitionLease {
    DefinitionSnapshot catalog;
    std::shared_ptr<const DefinitionEntry> entry;
    const DefinitionRecord* Record() const noexcept { return entry && entry->record ? &*entry->record : nullptr; }
};

struct DefinitionArtifact {
    VersionRef reference;
    std::vector<std::uint8_t> bytes;
    DefinitionNormalizer normalize;
};

struct DefinitionPublication {
    ResourceRef resource;
    std::string version;
    DefinitionBody body;
    ResourceRef source_operation;
};

struct DefinitionBatchResult {
    std::uint64_t revision = 0;
    std::vector<DefinitionLease> definitions;
};

class DefinitionCatalog {
    DefinitionLimits limits_;
    mutable std::mutex mutex_;
    std::shared_ptr<const definition_detail::State> state_ = std::make_shared<definition_detail::State>();

    DefinitionError CompileAgainst(const DefinitionBody& input, const DefinitionSnapshot& snapshot,
                                   CompiledDefinition& output, DefinitionDiagnostic* diagnostic,
                                   const ResourceRef* target = nullptr) const {
        using namespace definition_detail;
        if (!Valid(input.schema) || !Valid(input.semantics))
            return Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "body", "Schema or semantics reference is invalid");
        if (input.dependencies.size() > limits_.value.max_nodes)
            return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "dependencies", "Dependency count exceeds the configured limit");
        std::vector<std::uint8_t> input_bytes;
        const auto value_error = core::EncodeValue(input.content, input_bytes, limits_.value);
        if (value_error != core::ValueError::NONE)
            return Fail(diagnostic, value_error == core::ValueError::ALLOCATION_FAILED ? DefinitionError::ALLOCATION_FAILED : DefinitionError::INVALID_VALUE,
                        "content", "Definition content does not satisfy its encoding limits");
        const auto schema = snapshot.Lookup(input.schema);
        if (!schema || !snapshot.Lookup(input.semantics))
            return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "body", "Exact schema or semantics artifact is missing");
        if (!schema->normalize)
            return Fail(diagnostic, DefinitionError::UNSUPPORTED_SCHEMA, "content.schema", "Schema has no installed normalizer");
        for (const auto& dependency : input.dependencies) {
            if (!Identifier(dependency.role) || !Valid(dependency.reference))
                return Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "dependencies", "Dependency role or reference is invalid");
            if (!snapshot.Lookup(dependency.reference))
                return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, dependency.role, "Exact dependency is missing");
        }
        // Fixed container/key bytes plus exact payload and reference sizes in worldloom.value/1.
        std::size_t encoded_size = 0;
        const auto add_size = [&](std::size_t amount) {
            if (amount > limits_.value.max_bytes - encoded_size) return false;
            encoded_size += amount;
            return true;
        };
        if (!add_size(111) || !add_size(input_bytes.size()) ||
            !add_size(ReferenceBytes(input.schema)) || !add_size(ReferenceBytes(input.semantics)))
            return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "body", "Definition body exceeds the configured byte limit");
        for (const auto& dependency : input.dependencies) {
            if (!add_size(49) || !add_size(dependency.role.size()) || !add_size(ReferenceBytes(dependency.reference)))
                return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "dependencies", "Definition dependencies exceed the configured byte limit");
        }
        CompiledDefinition result;
        result.body = input;
        const auto normalized = schema->normalize(input, snapshot, result.body.content, diagnostic, target);
        if (normalized != DefinitionError::NONE) return normalized;
        const auto error = core::EncodeValue(ToValue(result.body), result.canonical_bytes, limits_.value);
        if (error != core::ValueError::NONE)
            return Fail(diagnostic, error == core::ValueError::ALLOCATION_FAILED ? DefinitionError::ALLOCATION_FAILED : DefinitionError::INVALID_VALUE,
                        "body", "Normalized definition exceeds its encoding contract");
        Value canonical_value;
        const auto decoded = core::DecodeValue(result.canonical_bytes, canonical_value, limits_.value);
        if (decoded != core::ValueError::NONE)
            return Fail(diagnostic, decoded == core::ValueError::ALLOCATION_FAILED ? DefinitionError::ALLOCATION_FAILED : DefinitionError::INVALID_VALUE,
                        "body", "Normalized definition could not be materialized");
        DefinitionBody canonical_body;
        if (!Parse(canonical_value, canonical_body))
            return Fail(diagnostic, DefinitionError::INVALID_VALUE, "body", "Normalized definition structure is invalid");
        result.body = std::move(canonical_body);
        result.content_id = Digest(result.canonical_bytes, "WorldLoomDefinition/1");
        result.catalog = snapshot;
        output = std::move(result);
        if (diagnostic) *diagnostic = {};
        return DefinitionError::NONE;
    }

    static DefinitionError CheckCollision(const definition_detail::State& state, const DefinitionEntry& entry,
                                          DefinitionDiagnostic* diagnostic) {
        for (const auto& [key, existing] : state.entries) {
            (void)key;
            if (existing->reference.content_id == entry.reference.content_id && existing->bytes != entry.bytes)
                return definition_detail::Fail(diagnostic, DefinitionError::CONTENT_CONFLICT, "content_id", "Content identifier matches different bytes");
        }
        return DefinitionError::NONE;
    }

    DefinitionError Publish(std::shared_ptr<const DefinitionEntry> entry, std::uint64_t expected_revision,
                            DefinitionLease* output, DefinitionDiagnostic* diagnostic) {
        using namespace definition_detail;
        std::lock_guard guard(mutex_);
        const Key key{entry->reference.resource, entry->reference.version};
        const auto found = state_->entries.find(key);
        if (found != state_->entries.end()) {
            if (found->second->reference != entry->reference || found->second->bytes != entry->bytes ||
                bool(found->second->record) != bool(entry->record) || bool(found->second->normalize) != bool(entry->normalize))
                return Fail(diagnostic, DefinitionError::CONTENT_CONFLICT, "reference", "Resource version already has different content");
            if (output) *output = {DefinitionSnapshot(state_), found->second};
            if (diagnostic) *diagnostic = {};
            return DefinitionError::NONE;
        }
        if (state_->revision != expected_revision)
            return Fail(diagnostic, DefinitionError::STALE_CATALOG, "catalog", "Catalog revision changed before publication");
        if (state_->entries.size() >= limits_.max_entries || state_->revision == (std::numeric_limits<std::uint64_t>::max)())
            return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "catalog", "Catalog capacity is exhausted");
        const auto collision = CheckCollision(*state_, *entry, diagnostic);
        if (collision != DefinitionError::NONE) return collision;
        auto next = std::make_shared<State>(*state_);
        next->entries.emplace(key, entry);
        ++next->revision;
        state_ = next;
        if (output) *output = {DefinitionSnapshot(next), std::move(entry)};
        if (diagnostic) *diagnostic = {};
        return DefinitionError::NONE;
    }

public:
    explicit DefinitionCatalog(DefinitionLimits limits = {}) : limits_(limits) {}
    explicit DefinitionCatalog(const DefinitionSnapshot& source, DefinitionLimits limits = {})
        : limits_(limits), state_(source.state_ ? source.state_ : std::make_shared<definition_detail::State>()) {}

    DefinitionLimits Limits() const noexcept { return limits_; }

    DefinitionSnapshot Snapshot() const {
        std::lock_guard guard(mutex_);
        return DefinitionSnapshot(state_);
    }

    DefinitionError RegisterArtifact(const VersionRef& reference, std::span<const std::uint8_t> bytes,
                                     std::uint64_t expected_revision, DefinitionNormalizer normalize = {},
                                     DefinitionDiagnostic* diagnostic = nullptr) noexcept {
        using namespace definition_detail;
        try {
            if (!Valid(reference)) return Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "reference", "Artifact reference is invalid");
            if (bytes.size() > limits_.value.max_bytes)
                return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "artifact", "Artifact exceeds the configured byte limit");
            if (Digest(bytes) != reference.content_id)
                return Fail(diagnostic, DefinitionError::CONTENT_CONFLICT, "artifact", "Artifact content does not match its reference");
            auto entry = std::make_shared<DefinitionEntry>();
            entry->reference = reference;
            entry->bytes.assign(bytes.begin(), bytes.end());
            entry->normalize = std::move(normalize);
            return Publish(std::move(entry), expected_revision, nullptr, diagnostic);
        } catch (const std::bad_alloc&) { return Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "artifact", "Artifact allocation failed"); }
        catch (...) { return Fail(diagnostic, DefinitionError::PROVIDER_FAILED, "artifact", "Artifact registration failed"); }
    }

    DefinitionError Compile(const DefinitionBody& input, CompiledDefinition& output,
                            DefinitionDiagnostic* diagnostic = nullptr) const noexcept {
        try { return CompileAgainst(input, Snapshot(), output, diagnostic); }
        catch (const std::bad_alloc&) { return definition_detail::Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "compile", "Definition allocation failed"); }
        catch (...) { return definition_detail::Fail(diagnostic, DefinitionError::PROVIDER_FAILED, "compile", "Definition normalizer failed"); }
    }

    DefinitionError Register(const CompiledDefinition& candidate, const ResourceRef& resource, std::string_view version,
                             const ResourceRef& source_operation, std::uint64_t expected_revision, DefinitionLease& output,
                             DefinitionDiagnostic* diagnostic = nullptr) noexcept {
        using namespace definition_detail;
        try {
            if (!Valid(resource) || !Identifier(version) || !Valid(source_operation) || source_operation.kind != "operation")
                return Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "reference", "Definition or source operation reference is invalid");
            CompiledDefinition checked;
            const auto error = CompileAgainst(candidate.body, Snapshot(), checked, diagnostic, &resource);
            if (error != DefinitionError::NONE) return error;
            if (checked.content_id != candidate.content_id || checked.canonical_bytes != candidate.canonical_bytes)
                return Fail(diagnostic, DefinitionError::CONTENT_CONFLICT, "candidate", "Compiled content or identifier was changed");
            auto entry = std::make_shared<DefinitionEntry>();
            entry->reference = {resource, std::string(version), checked.content_id};
            entry->bytes = std::move(checked.canonical_bytes);
            entry->record = DefinitionRecord{entry->reference, std::move(checked.body), source_operation};
            return Publish(std::move(entry), expected_revision, &output, diagnostic);
        } catch (const std::bad_alloc&) { return Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "register", "Definition allocation failed"); }
        catch (...) { return Fail(diagnostic, DefinitionError::PROVIDER_FAILED, "register", "Definition registration failed"); }
    }

    DefinitionError PublishBatch(std::span<const DefinitionArtifact> artifacts,
                                 std::span<const DefinitionPublication> definitions,
                                 std::uint64_t expected_revision, DefinitionBatchResult& output,
                                 DefinitionDiagnostic* diagnostic = nullptr) noexcept {
        using namespace definition_detail;
        try {
            if (artifacts.size() > limits_.max_entries || definitions.size() > limits_.max_entries - artifacts.size())
                return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "batch", "Publication batch exceeds its entry limit");
            const auto base = Snapshot();
            DefinitionCatalog prepared(base, limits_);
            for (const auto& artifact : artifacts) {
                const auto error = prepared.RegisterArtifact(artifact.reference, artifact.bytes,
                    prepared.Snapshot().Revision(), artifact.normalize, diagnostic);
                if (error != DefinitionError::NONE) return error;
            }
            std::vector<DefinitionLease> leases(definitions.size());
            std::vector<bool> complete(definitions.size(), false);
            std::size_t remaining = definitions.size();
            while (remaining) {
                bool progressed = false;
                for (std::size_t index = 0; index < definitions.size(); ++index) {
                    if (complete[index]) continue;
                    const auto& item = definitions[index];
                    CompiledDefinition candidate;
                    auto error = prepared.Compile(item.body, candidate, diagnostic);
                    if (error == DefinitionError::MISSING_DEPENDENCY) continue;
                    if (error != DefinitionError::NONE) return error;
                    error = prepared.Register(candidate, item.resource, item.version, item.source_operation,
                        prepared.Snapshot().Revision(), leases[index], diagnostic);
                    if (error != DefinitionError::NONE) return error;
                    complete[index] = true;
                    --remaining;
                    progressed = true;
                }
                if (!progressed)
                    return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "batch", "Publication batch has missing or cyclic exact dependencies");
            }
            const bool changed = prepared.state_ != base.state_;
            if (changed && base.Revision() != expected_revision)
                return Fail(diagnostic, DefinitionError::STALE_CATALOG, "batch", "Catalog revision differs from the publication baseline");
            auto published = base.state_;
            if (changed) {
                if (base.Revision() == (std::numeric_limits<std::uint64_t>::max)())
                    return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "batch", "Catalog revision is exhausted");
                auto next = std::make_shared<State>(*prepared.state_);
                next->revision = base.Revision() + 1;
                published = std::move(next);
            }
            DefinitionBatchResult result;
            result.revision = published->revision;
            result.definitions.reserve(leases.size());
            for (const auto& lease : leases)
                result.definitions.push_back({DefinitionSnapshot(published), lease.entry});
            std::lock_guard guard(mutex_);
            if (state_ != base.state_)
                return Fail(diagnostic, DefinitionError::STALE_CATALOG, "batch", "Catalog changed before batch adoption");
            state_ = std::move(published);
            output.definitions.swap(result.definitions);
            output.revision = result.revision;
            if (diagnostic) *diagnostic = {};
            return DefinitionError::NONE;
        } catch (const std::bad_alloc&) {
            return Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "batch", "Publication batch allocation failed");
        } catch (...) {
            return Fail(diagnostic, DefinitionError::PROVIDER_FAILED, "batch", "Publication batch validation failed");
        }
    }

    DefinitionLease Acquire(const VersionRef& reference) const {
        auto snapshot = Snapshot();
        auto entry = snapshot.Lookup(reference);
        if (!entry || !entry->record) return {};
        return {std::move(snapshot), std::move(entry)};
    }

    DefinitionError Export(std::vector<std::uint8_t>& output, DefinitionDiagnostic* diagnostic = nullptr) const noexcept {
        try { return Export(Snapshot(), output, diagnostic); }
        catch (const std::bad_alloc&) { return definition_detail::Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "archive", "Archive allocation failed"); }
        catch (...) { return definition_detail::Fail(diagnostic, DefinitionError::CORRUPT_ARCHIVE, "archive", "Catalog snapshot is unavailable"); }
    }

    DefinitionError Export(const DefinitionSnapshot& snapshot, std::vector<std::uint8_t>& output,
                           DefinitionDiagnostic* diagnostic = nullptr) const noexcept {
        using namespace definition_detail;
        try {
            if (!snapshot.state_)
                return Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "catalog", "Catalog snapshot is absent");
            Value::Array entries;
            for (const auto& [key, entry] : snapshot.state_->entries) {
                (void)key;
                Value::Object item{{"reference", ToValue(entry->reference)}};
                if (entry->record) {
                    item.emplace_back("body", ToValue(entry->record->body));
                    item.emplace_back("source_operation", ToValue(entry->record->source_operation));
                } else {
                    item.emplace_back("bytes", Value(Hex(entry->bytes)));
                    item.emplace_back("schema", Value(bool(entry->normalize)));
                }
                entries.emplace_back(std::move(item));
            }
            Value archive(Value::Object{{"format", Value("worldloom.definition-catalog/1")}, {"entries", Value(std::move(entries))}});
            auto limits = limits_.value;
            limits.max_bytes = limits_.max_archive_bytes;
            limits.max_string_bytes = limits_.max_archive_bytes;
            limits.max_nodes = (std::max)(limits.max_nodes, limits_.max_archive_bytes / 16u);
            const auto error = core::EncodeValue(archive, output, limits);
            if (error != core::ValueError::NONE)
                return Fail(diagnostic, error == core::ValueError::ALLOCATION_FAILED ? DefinitionError::ALLOCATION_FAILED : DefinitionError::CAPACITY_EXCEEDED,
                            "archive", "Catalog archive exceeds its encoding limits");
            if (diagnostic) *diagnostic = {};
            return DefinitionError::NONE;
        } catch (const std::bad_alloc&) { return Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "archive", "Archive allocation failed"); }
        catch (...) { return Fail(diagnostic, DefinitionError::CORRUPT_ARCHIVE, "archive", "Catalog export failed"); }
    }

    DefinitionError Restore(std::span<const std::uint8_t> bytes, std::uint64_t expected_revision,
                            DefinitionDiagnostic* diagnostic = nullptr) noexcept {
        using namespace definition_detail;
        try {
            const auto current = Snapshot();
            auto limits = limits_.value;
            limits.max_bytes = limits_.max_archive_bytes;
            limits.max_string_bytes = limits_.max_archive_bytes;
            limits.max_nodes = (std::max)(limits.max_nodes, limits_.max_archive_bytes / 16u);
            Value archive;
            const auto decoded = core::DecodeValue(bytes, archive, limits);
            if (decoded != core::ValueError::NONE)
                return Fail(diagnostic, decoded == core::ValueError::ALLOCATION_FAILED ? DefinitionError::ALLOCATION_FAILED : DefinitionError::CORRUPT_ARCHIVE,
                            "archive", "Catalog archive encoding is invalid");
            const auto* format = Text(core::Member(archive, "format"));
            const auto* list_value = core::Member(archive, "entries");
            const auto* list = list_value ? std::get_if<Value::Array>(&list_value->data) : nullptr;
            if (!ObjectSize(archive, 2) || !format || *format != "worldloom.definition-catalog/1" || !list)
                return Fail(diagnostic, DefinitionError::CORRUPT_ARCHIVE, "archive", "Catalog archive structure is invalid");
            if (list->size() > limits_.max_entries)
                return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "archive", "Archive has too many entries");
            auto next = std::make_shared<State>();
            std::map<Key, DefinitionRecord> pending;
            for (const auto& item : *list) {
                const auto* reference_value = core::Member(item, "reference");
                VersionRef reference;
                if (!ObjectSize(item, 3) || !reference_value || !Parse(*reference_value, reference))
                    return Fail(diagnostic, DefinitionError::CORRUPT_ARCHIVE, "reference", "Archived reference is invalid");
                const Key key{reference.resource, reference.version};
                if (next->entries.contains(key) || pending.contains(key))
                    return Fail(diagnostic, DefinitionError::CONTENT_CONFLICT, "reference", "Archive repeats a resource version");
                if (const auto* body = core::Member(item, "body")) {
                    DefinitionRecord record;
                    record.reference = reference;
                    const auto* source = core::Member(item, "source_operation");
                    if (!source || !Parse(*body, record.body) || !Parse(*source, record.source_operation) || record.source_operation.kind != "operation")
                        return Fail(diagnostic, DefinitionError::CORRUPT_ARCHIVE, "body", "Archived definition is invalid");
                    pending.emplace(key, std::move(record));
                } else {
                    const auto* encoded = Text(core::Member(item, "bytes"));
                    const auto* schema_value = core::Member(item, "schema");
                    const auto* is_schema = schema_value ? std::get_if<bool>(&schema_value->data) : nullptr;
                    auto entry = std::make_shared<DefinitionEntry>();
                    entry->reference = reference;
                    if (!encoded || !is_schema || !Unhex(*encoded, limits_.value.max_bytes, entry->bytes) || Digest(entry->bytes) != reference.content_id)
                        return Fail(diagnostic, DefinitionError::CORRUPT_ARCHIVE, "artifact", "Archived artifact does not match its identifier");
                    if (*is_schema) {
                        const auto installed = current.Lookup(reference);
                        if (!installed || !installed->normalize || installed->bytes != entry->bytes)
                            return Fail(diagnostic, DefinitionError::UNSUPPORTED_SCHEMA, "schema", "Install the exact schema normalizer before restoring");
                        entry->normalize = installed->normalize;
                    }
                    const auto collision = CheckCollision(*next, *entry, diagnostic);
                    if (collision != DefinitionError::NONE) return collision;
                    next->entries.emplace(key, std::move(entry));
                }
            }
            while (!pending.empty()) {
                bool progressed = false;
                for (auto it = pending.begin(); it != pending.end();) {
                    CompiledDefinition checked;
                    const auto validation_snapshot = DefinitionSnapshot(std::make_shared<const State>(*next));
                    const auto error = CompileAgainst(it->second.body, validation_snapshot, checked, diagnostic, &it->second.reference.resource);
                    if (error == DefinitionError::MISSING_DEPENDENCY) { ++it; continue; }
                    if (error != DefinitionError::NONE) return error;
                    std::vector<std::uint8_t> saved_bytes;
                    const auto encoded = core::EncodeValue(ToValue(it->second.body), saved_bytes, limits_.value);
                    if (encoded != core::ValueError::NONE)
                        return Fail(diagnostic, encoded == core::ValueError::ALLOCATION_FAILED ? DefinitionError::ALLOCATION_FAILED : DefinitionError::CORRUPT_ARCHIVE,
                                    "body", "Archived definition could not be encoded");
                    if (checked.content_id != it->second.reference.content_id || checked.canonical_bytes != saved_bytes)
                        return Fail(diagnostic, DefinitionError::CONTENT_CONFLICT, "body", "Archived definition failed semantic or content validation");
                    auto entry = std::make_shared<DefinitionEntry>();
                    entry->reference = it->second.reference;
                    entry->bytes = std::move(checked.canonical_bytes);
                    entry->record = std::move(it->second);
                    const auto collision = CheckCollision(*next, *entry, diagnostic);
                    if (collision != DefinitionError::NONE) return collision;
                    next->entries.emplace(it->first, std::move(entry));
                    it = pending.erase(it);
                    progressed = true;
                }
                if (!progressed)
                    return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "dependencies", "Archive has missing or cyclic exact dependencies");
            }
            std::lock_guard guard(mutex_);
            if (state_->revision != expected_revision)
                return Fail(diagnostic, DefinitionError::STALE_CATALOG, "catalog", "Catalog changed before archive adoption");
            if (state_->revision == (std::numeric_limits<std::uint64_t>::max)())
                return Fail(diagnostic, DefinitionError::CAPACITY_EXCEEDED, "catalog", "Catalog revision is exhausted");
            next->revision = state_->revision + 1;
            state_ = std::move(next);
            if (diagnostic) *diagnostic = {};
            return DefinitionError::NONE;
        } catch (const std::bad_alloc&) { return Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "restore", "Archive allocation failed"); }
        catch (...) { return Fail(diagnostic, DefinitionError::PROVIDER_FAILED, "restore", "Archive validation failed"); }
    }
};

} // namespace worldloom::kernel
