#include "../support/definition_fixtures.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

using namespace worldloom;
using namespace worldloom::kernel;
using core::Value;

void TestClassFieldsAndDependencies() {
    tests::DefinitionFixture fixture;
    const auto base = fixture.Publish(fixture.Body("base", {tests::NumberField()}));
    const auto trait = fixture.Publish(fixture.Body("trait", {tests::NumberField("5", "0", "10")}));
    const auto child_field = tests::NumberField("5", "0", "80");
    const std::string field_path = child_field.component + "/" + child_field.id;
    auto body = fixture.Body("child", {child_field},
        {{"parent", base.Record()->reference}, {"trait", trait.Record()->reference}});
    CompiledDefinition output;
    output.content_id = "preserved";
    DefinitionDiagnostic diagnostic;
    assert(fixture.catalog.Compile(body, output, &diagnostic) == DefinitionError::VALIDATION_FAILED);
    assert(output.content_id == "preserved");
    const auto& trait_ref = trait.Record()->reference;
    const std::string trait_tag = trait_ref.resource.id + "@" + trait_ref.version + " " + trait_ref.content_id;
    assert(diagnostic.location == "trait/" + field_path);
    assert(diagnostic.message.find("maximum") != std::string::npos);
    assert(diagnostic.message.find(trait_tag) != std::string::npos);
    assert(diagnostic.message.find("base@") == std::string::npos);

    auto unbounded_field = child_field;
    unbounded_field.maximum.reset();
    auto unbounded_body = fixture.Body("child_unbounded", {unbounded_field},
        {{"parent", base.Record()->reference}, {"trait", trait.Record()->reference}});
    DefinitionDiagnostic unbounded_diag;
    assert(fixture.catalog.Compile(unbounded_body, output, &unbounded_diag) == DefinitionError::VALIDATION_FAILED);
    assert(unbounded_diag.location.find("trait/" + field_path) != std::string::npos);
    assert(unbounded_diag.message.find("maximum") != std::string::npos);
    assert(unbounded_diag.message.find("unbounded") != std::string::npos);
    assert(unbounded_diag.message.find(trait_tag) != std::string::npos);

    const auto min_trait = fixture.Publish(fixture.Body("min_trait", {tests::NumberField("15", "10", "100")}));
    const auto& min_trait_ref = min_trait.Record()->reference;
    const std::string min_trait_tag =
        min_trait_ref.resource.id + "@" + min_trait_ref.version + " " + min_trait_ref.content_id;
    auto min_expand_body = fixture.Body("child_min_expand", {tests::NumberField("20", "5", "90")},
        {{"parent", base.Record()->reference}, {"trait", min_trait_ref}});
    DefinitionDiagnostic min_diag;
    assert(fixture.catalog.Compile(min_expand_body, output, &min_diag) == DefinitionError::VALIDATION_FAILED);
    assert(min_diag.location == "min_trait/" + field_path);
    assert(min_diag.message.find("minimum") != std::string::npos);
    assert(min_diag.message.find(min_trait_tag) != std::string::npos);
    assert(min_diag.message.find("base@") == std::string::npos);

    const auto high_trait = fixture.Publish(fixture.Body("high_trait", {tests::NumberField("60", "50", "100")}));
    auto conflict_body = fixture.Body("child_conflict", {tests::NumberField("20", "10", "20")},
        {{"parent", trait_ref}, {"trait", high_trait.Record()->reference}});
    DefinitionDiagnostic conflict_diag;
    assert(fixture.catalog.Compile(conflict_body, output, &conflict_diag) == DefinitionError::VALIDATION_FAILED);
    assert(conflict_diag.message.find(trait_tag) != std::string::npos);
    assert(conflict_diag.message.find(high_trait.Record()->reference.content_id) != std::string::npos);

    auto valid_body = fixture.Body("child_valid", {tests::NumberField("3", "0", "5")},
        {{"parent", base.Record()->reference}, {"trait", trait_ref}});
    assert(fixture.catalog.Compile(valid_body, output, &diagnostic) == DefinitionError::NONE);
    body = fixture.Body("child", {tests::NumberField("5", "0", "5")}, body.dependencies);
    const auto child = fixture.Publish(body);
    const auto* effective = core::Member(child.Record()->body.content, "effective_fields");
    const auto& fields = std::get<Value::Array>(effective->data);
    assert(fields.size() == 1);
    assert(std::get<core::Decimal>(core::Member(fields[0], "max")->data).text == "5e0");
    assert(*core::Member(fields[0], "source") == Value("self"));

    auto wrong_unit = tests::NumberField("5", "0", "5", "metres");
    auto invalid = fixture.Body("invalid-unit", {wrong_unit}, body.dependencies);
    assert(fixture.catalog.Compile(invalid, output) == DefinitionError::VALIDATION_FAILED);
    wrong_unit = tests::NumberField();
    wrong_unit.type = "integer";
    invalid = fixture.Body("invalid-type", {wrong_unit}, body.dependencies);
    assert(fixture.catalog.Compile(invalid, output) == DefinitionError::VALIDATION_FAILED);
    invalid = fixture.Body("invalid-default", {tests::NumberField("6", "0", "5")}, body.dependencies);
    assert(fixture.catalog.Compile(invalid, output) == DefinitionError::VALIDATION_FAILED);
    invalid = body;
    invalid.dependencies[0].reference.content_id.back() = invalid.dependencies[0].reference.content_id.back() == '0' ? '1' : '0';
    assert(fixture.catalog.Compile(invalid, output) == DefinitionError::MISSING_DEPENDENCY);
    invalid = body;
    invalid.semantics = tests::InstallArtifact(fixture.catalog, "other-semantics", "other/1");
    assert(fixture.catalog.Compile(invalid, output) == DefinitionError::VALIDATION_FAILED);
}

void TestExactDecimalDomainsAndCanonicalization() {
    tests::DefinitionFixture fixture;
    auto field = tests::NumberField("9007199254740993", "9007199254740992", "9007199254740994");
    field.type = "integer";
    const auto base = fixture.Publish(fixture.Body("large-integer", {field}));
    auto child_field = field;
    child_field.default_value = Value(core::Decimal{"9007199254740993.0"});
    child_field.maximum = core::Decimal{"9007199254740993"};
    auto body = fixture.Body("large-child", {child_field}, {{"parent", base.Record()->reference}});
    const auto child = fixture.Publish(body);
    child_field.minimum = core::Decimal{"9007199254740991"};
    CompiledDefinition output;
    assert(fixture.catalog.Compile(fixture.Body("bad-integer", {child_field}, body.dependencies), output) == DefinitionError::VALIDATION_FAILED);

    auto enumeration = tests::NumberField("2", "0", "10");
    enumeration.allowed = std::vector<Value>{Value(core::Decimal{"3"}), Value(core::Decimal{"2.0"}), Value(core::Decimal{"2"})};
    auto enum_body = fixture.Body("enum", {enumeration});
    CompiledDefinition first, reordered;
    assert(fixture.catalog.Compile(enum_body, first) == DefinitionError::NONE);
    std::reverse(enumeration.allowed->begin(), enumeration.allowed->end());
    enumeration.default_value = Value(core::Decimal{"20e-1"});
    assert(fixture.catalog.Compile(fixture.Body("enum", {enumeration}), reordered) == DefinitionError::NONE);
    assert(first.content_id == reordered.content_id && first.canonical_bytes == reordered.canonical_bytes);
    const auto enum_parent = fixture.Publish(enum_body);
    enumeration.minimum = core::Decimal{"-100"};
    enumeration.maximum = core::Decimal{"100"};
    enumeration.allowed = std::vector<Value>{Value(core::Decimal{"2"})};
    assert(fixture.catalog.Compile(fixture.Body("enum-child", {enumeration}, {{"parent", enum_parent.Record()->reference}}), reordered) == DefinitionError::NONE);
    assert(child.Record()->body.dependencies[0].reference == base.Record()->reference);
}

void TestImmutableVersionsAndRegistration() {
    tests::DefinitionFixture fixture;
    const auto original_base = fixture.Publish(fixture.Body("base", {tests::NumberField("5", "0", "10")}));
    const auto child_body = fixture.Body("child", {}, {{"parent", original_base.Record()->reference}});
    const auto child = fixture.Publish(child_body);
    const auto latest_base = fixture.Publish(fixture.Body("base", {tests::NumberField("50", "0", "100")}), "2");
    CompiledDefinition same_child;
    assert(fixture.catalog.Compile(child_body, same_child) == DefinitionError::NONE);
    assert(same_child.content_id == child.Record()->reference.content_id);
    auto new_body = child_body;
    new_body.dependencies[0].reference = latest_base.Record()->reference;
    CompiledDefinition new_child;
    assert(fixture.catalog.Compile(new_body, new_child) == DefinitionError::NONE);
    assert(new_child.content_id != same_child.content_id);
    const auto snapshot = fixture.catalog.Snapshot();
    auto tampered = same_child;
    tampered.canonical_bytes[0] ^= 1;
    DefinitionLease output = child;
    assert(fixture.catalog.Register(tampered, {"test", "definition", "child"}, "2", fixture.operation, snapshot.Revision(), output) == DefinitionError::CONTENT_CONFLICT);
    assert(output.entry == child.entry && fixture.catalog.Snapshot().Revision() == snapshot.Revision());
    assert(fixture.catalog.Register(same_child, {"test", "definition", "different"}, "1", fixture.operation, snapshot.Revision(), output) == DefinitionError::VALIDATION_FAILED);
    assert(fixture.catalog.Register(new_child, {"test", "definition", "child"}, "2", fixture.operation, snapshot.Revision() - 1, output) == DefinitionError::STALE_CATALOG);
    assert(fixture.catalog.Register(same_child, {"test", "definition", "child"}, "1", fixture.operation, 0, output) == DefinitionError::NONE);
    assert(output.entry == child.entry && fixture.catalog.Snapshot().Revision() == snapshot.Revision());
}

void TestC3DefaultSource() {
    tests::DefinitionFixture fixture;
    const auto root = fixture.Publish(fixture.Body("root", {tests::NumberField("1")}));
    const auto left = fixture.Publish(fixture.Body("left", {}, {{"parent", root.Record()->reference}}));
    const auto right = fixture.Publish(fixture.Body("right", {tests::NumberField("2")}, {{"parent", root.Record()->reference}}));
    const auto child = fixture.Publish(fixture.Body("diamond", {}, {{"parent", left.Record()->reference}, {"trait", right.Record()->reference}}));
    const auto& fields = std::get<Value::Array>(core::Member(child.Record()->body.content, "effective_fields")->data);
    assert(std::get<core::Decimal>(core::Member(fields[0], "default")->data).text == "2e0");
    VersionRef source;
    assert(definition_detail::Parse(*core::Member(fields[0], "source"), source));
    assert(source == right.Record()->reference);
    const auto& mro = std::get<Value::Array>(core::Member(child.Record()->body.content, "mro")->data);
    assert(mro.size() == 3);
    auto invalid = fixture.Body("duplicate", {}, {{"parent", root.Record()->reference}, {"trait", root.Record()->reference}});
    CompiledDefinition output;
    assert(fixture.catalog.Compile(invalid, output) == DefinitionError::VALIDATION_FAILED);
}

void TestArchiveAndLeaseLifetime() {
    tests::DefinitionFixture fixture;
    const auto old_base = fixture.Publish(fixture.Body("z-base", {tests::NumberField("5", "0", "10")}));
    const auto old_child = fixture.Publish(fixture.Body("a-child", {}, {{"parent", old_base.Record()->reference}}));
    fixture.Publish(fixture.Body("z-base", {tests::NumberField("50", "0", "100")}), "2");
    std::vector<std::uint8_t> bytes;
    assert(fixture.catalog.Export(bytes) == DefinitionError::NONE);
    const auto directory = std::filesystem::current_path() / ("definitions-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(std::filesystem::create_directory(directory));
    const auto path = directory / "catalog.bin";
    { std::ofstream file(path, std::ios::binary); file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())); assert(file.good()); }
    std::vector<std::uint8_t> disk;
    { std::ifstream file(path, std::ios::binary); disk.assign(std::istreambuf_iterator<char>(file), {}); assert(!file.bad()); }
    assert(disk == bytes);
    tests::DefinitionFixture restored;
    assert(restored.catalog.Restore(disk, restored.catalog.Snapshot().Revision()) == DefinitionError::NONE);
    auto recovered = restored.catalog.Acquire(old_child.Record()->reference);
    assert(recovered.Record() && recovered.Record()->body == old_child.Record()->body);
    assert(recovered.catalog.Lookup(old_base.Record()->reference));
    std::vector<std::uint8_t> again;
    assert(restored.catalog.Export(again) == DefinitionError::NONE && again == bytes);
    auto broken = bytes;
    broken.back() ^= 1;
    const auto before = restored.catalog.Snapshot();
    assert(restored.catalog.Restore(broken, before.Revision()) != DefinitionError::NONE);
    assert(restored.catalog.Snapshot().Revision() == before.Revision());
    DefinitionCatalog missing_provider;
    assert(missing_provider.Restore(bytes, 0) == DefinitionError::UNSUPPORTED_SCHEMA);
    assert(missing_provider.Snapshot().Size() == 0);
    tests::DefinitionFixture empty;
    std::vector<std::uint8_t> replacement;
    assert(empty.catalog.Export(replacement) == DefinitionError::NONE);
    assert(restored.catalog.Restore(replacement, before.Revision()) == DefinitionError::NONE);
    assert(!restored.catalog.Acquire(old_child.Record()->reference).Record());
    assert(recovered.catalog.Lookup(old_base.Record()->reference) && recovered.Record()->body == old_child.Record()->body);
    assert(std::filesystem::remove(path));
    assert(std::filesystem::remove(directory));
}

void TestConcurrentRegistration() {
    tests::DefinitionFixture fixture;
    auto a = fixture.Body("thread-a", {tests::NumberField()});
    auto b = fixture.Body("thread-b", {tests::NumberField()});
    CompiledDefinition ca, cb;
    assert(fixture.catalog.Compile(a, ca) == DefinitionError::NONE && fixture.catalog.Compile(b, cb) == DefinitionError::NONE);
    const auto revision = fixture.catalog.Snapshot().Revision();
    std::atomic<bool> start{false};
    DefinitionError first{}, second{};
    std::thread left([&] {
        while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
        DefinitionLease output;
        first = fixture.catalog.Register(ca, {"test", "definition", "thread-a"}, "1", fixture.operation, revision, output);
    });
    std::thread right([&] {
        while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
        DefinitionLease output;
        second = fixture.catalog.Register(cb, {"test", "definition", "thread-b"}, "1", fixture.operation, revision, output);
    });
    start.store(true, std::memory_order_release);
    left.join(); right.join();
    assert((first == DefinitionError::NONE && second == DefinitionError::STALE_CATALOG) ||
           (second == DefinitionError::NONE && first == DefinitionError::STALE_CATALOG));
    assert(fixture.catalog.Snapshot().Revision() == revision + 1);
}

void TestAtomicBatchPublication() {
    tests::DefinitionFixture fixture;
    const auto before = fixture.catalog.Snapshot();
    auto parent = fixture.Body("batch-parent", {tests::NumberField()});
    CompiledDefinition compiled;
    assert(fixture.catalog.Compile(parent, compiled) == DefinitionError::NONE);
    const VersionRef parent_ref{{"test", "definition", "batch-parent"}, "1", compiled.content_id};
    const auto child = fixture.Body("batch-child", {}, {{"parent", parent_ref}});
    const std::vector<std::uint8_t> raw_source{1, 2, 3};
    const VersionRef source_ref{{"test", "artifact", "legacy-source"}, "1", definition_detail::Digest(raw_source)};
    const std::array<DefinitionArtifact, 1> artifacts{{{source_ref, raw_source, {}}}};
    std::array<DefinitionPublication, 2> publications{{
        {{"test", "definition", "batch-child"}, "1", child, fixture.operation},
        {parent_ref.resource, "1", parent, fixture.operation},
    }};
    DefinitionBatchResult output;
    assert(fixture.catalog.PublishBatch(artifacts, publications, before.Revision(), output) == DefinitionError::NONE);
    assert(output.revision == before.Revision() + 1 && output.definitions.size() == 2);
    const auto child_ref = output.definitions[0].Record()->reference;
    for (const auto& lease : output.definitions) {
        assert(lease.catalog.Revision() == output.revision);
        assert(lease.catalog.Lookup(parent_ref) && lease.catalog.Lookup(child_ref) && lease.catalog.Lookup(source_ref));
    }
    assert(before.Size() + 3 == fixture.catalog.Snapshot().Size());
    assert(!before.Lookup(parent_ref) && !before.Lookup(source_ref));
    assert(fixture.catalog.PublishBatch(artifacts, publications, before.Revision(), output) == DefinitionError::NONE);
    assert(output.revision == before.Revision() + 1);

    std::vector<std::uint8_t> bytes;
    assert(fixture.catalog.Export(bytes) == DefinitionError::NONE);
    tests::DefinitionFixture restored;
    assert(restored.catalog.Restore(bytes, restored.catalog.Snapshot().Revision()) == DefinitionError::NONE);
    assert(restored.catalog.Acquire(child_ref).catalog.Lookup(parent_ref));
    assert(restored.catalog.Snapshot().Lookup(source_ref)->bytes == raw_source);

    publications[0] = {{"test", "definition", "aborted-batch"}, "1",
        fixture.Body("aborted-batch", {}), fixture.operation};
    publications[1] = {{"test", "definition", "invalid-batch"}, "1",
        fixture.Body("invalid-batch", {tests::NumberField("12", "0", "5")}), fixture.operation};
    const auto saved = fixture.catalog.Snapshot();
    const auto saved_output = output.definitions;
    assert(fixture.catalog.PublishBatch({}, publications, saved.Revision(), output) == DefinitionError::VALIDATION_FAILED);
    assert(fixture.catalog.Snapshot().Revision() == saved.Revision() && output.revision == saved.Revision());
    assert(output.definitions[0].entry == saved_output[0].entry);

    publications[0] = {{"test", "definition", "new-batch"}, "1",
        fixture.Body("new-batch", {}), fixture.operation};
    assert(fixture.catalog.PublishBatch({}, std::span(publications).first(1), before.Revision(), output) == DefinitionError::STALE_CATALOG);
    assert(fixture.catalog.Snapshot().Size() == saved.Size());
}

void TestConcurrentBatchPublication() {
    tests::DefinitionFixture fixture;
    const auto revision = fixture.catalog.Snapshot().Revision();
    const std::array<DefinitionPublication, 1> left{{
        {{"test", "definition", "left"}, "1", fixture.Body("left", {}), fixture.operation}}};
    const std::array<DefinitionPublication, 1> right{{
        {{"test", "definition", "right"}, "1", fixture.Body("right", {}), fixture.operation}}};
    std::atomic<bool> start{false};
    DefinitionError first{}, second{};
    DefinitionBatchResult first_output, second_output;
    std::thread a([&] {
        while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
        first = fixture.catalog.PublishBatch({}, left, revision, first_output);
    });
    std::thread b([&] {
        while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
        second = fixture.catalog.PublishBatch({}, right, revision, second_output);
    });
    start.store(true, std::memory_order_release);
    a.join(); b.join();
    assert((first == DefinitionError::NONE && second == DefinitionError::STALE_CATALOG) ||
           (second == DefinitionError::NONE && first == DefinitionError::STALE_CATALOG));
    assert(fixture.catalog.Snapshot().Revision() == revision + 1);
    assert((first_output.definitions.empty()) != (second_output.definitions.empty()));
}

int main() {
    TestClassFieldsAndDependencies();
    TestExactDecimalDomainsAndCanonicalization();
    TestImmutableVersionsAndRegistration();
    TestC3DefaultSource();
    TestArchiveAndLeaseLifetime();
    TestConcurrentRegistration();
    TestAtomicBatchPublication();
    TestConcurrentBatchPublication();
    std::cout << "status=passed suite=definition_catalog scenarios=8\n";
}
