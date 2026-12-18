#include "../support/definition_fixtures.hpp"
#include <worldloom/narrative/class_definition.hpp>
#include <worldloom/narrative/class_operation.hpp>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0;
void Observe() {
    if (!armed) return;
    ++calls;
    if (!remaining) {
        injected = true;
        if (!persistent) armed = false;
        throw std::bad_alloc();
    }
    --remaining;
}
}

void* operator new(std::size_t size) {
    Observe();
    if (auto* pointer = std::malloc(size ? size : 1)) return pointer;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }
void* operator new(std::size_t size, std::align_val_t alignment) {
    Observe();
    const auto align = static_cast<std::size_t>(alignment);
#if defined(_WIN32)
    if (auto* pointer = ::_aligned_malloc(size ? size : 1, align)) return pointer;
#else
    const auto bytes = size ? size : align;
    if (bytes > (std::numeric_limits<std::size_t>::max)() - align + 1) throw std::bad_alloc();
    if (auto* pointer = std::aligned_alloc(align, (bytes + align - 1) / align * align)) return pointer;
#endif
    throw std::bad_alloc();
}
void* operator new[](std::size_t size, std::align_val_t alignment) { return ::operator new(size, alignment); }
void operator delete(void* pointer, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(pointer);
#else
    std::free(pointer);
#endif
}
void operator delete[](void* pointer, std::align_val_t alignment) noexcept { ::operator delete(pointer, alignment); }
void operator delete(void* pointer, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(pointer, alignment); }
void operator delete[](void* pointer, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(pointer, alignment); }

namespace {
using namespace worldloom;
using namespace worldloom::kernel;
enum class Operation { Compile, Register, Export, Restore, Batch, ClassCompile, OperationCompile };
struct Result { std::size_t calls; bool injected; };

Result Run(Operation operation, std::size_t point, bool persistent_failure) {
    tests::DefinitionFixture fixture;
    const auto root = fixture.Publish(fixture.Body("root", {tests::NumberField()}));
    const auto body = fixture.Body("child", {tests::NumberField("5", "0", "10")}, {{"parent", root.Record()->reference}});
    CompiledDefinition candidate;
    assert(fixture.catalog.Compile(body, candidate) == DefinitionError::NONE);
    CompiledDefinition compiled_output = candidate;
    compiled_output.content_id = "preserved";
    DefinitionLease registered_output = root;
    std::vector<std::uint8_t> archived_output{9, 8, 7}, archive;
    assert(fixture.catalog.Export(archive) == DefinitionError::NONE);
    DefinitionBody behavior_body;
    if (operation == Operation::ClassCompile) {
        VersionRef schema;
        assert(narrative::InstallClassDefinitionSchema(fixture.catalog, {"test", "schema", "class"},
            fixture.catalog.Snapshot().Revision(), schema) == DefinitionError::NONE);
        const auto model = tests::InstallArtifact(fixture.catalog, "behavior-model", "behavior-model/1", "model");
        const auto capability = tests::InstallArtifact(fixture.catalog, "behavior", "behavior-capability/1", "capability");
        behavior_body = narrative::ClassDefinitionBody(schema, fixture.semantics, {"test", "definition", "behavior-child"},
            {tests::NumberField()}, {{"perform", model, capability, 37, {}}});
    }
    if (operation == Operation::OperationCompile) {
        VersionRef schema;
        assert(narrative::InstallClassOperationSchema(fixture.catalog, {"test", "schema", "operation-class"},
            fixture.catalog.Snapshot().Revision(), schema) == DefinitionError::NONE);
        const auto model = tests::InstallArtifact(fixture.catalog, "operation-model", "operation-model/1", "model");
        const auto capability = tests::InstallArtifact(fixture.catalog, "operation", "operation-capability/1", "capability");
        narrative::ClassOperationConstraint condition;
        condition.field = {"actor", "stats", "health"}; condition.type = "number"; condition.unit = "points";
        condition.minimum = core::Decimal{"1"}; condition.maximum = core::Decimal{"10"};
        narrative::ClassOperationContract contract;
        contract.behavior = "perform"; contract.eligibility = {condition}; contract.outcomes = {condition};
        contract.writes = {{"actor", "stats", "health"}};
        const auto operation_parent = fixture.Publish(narrative::ClassOperationBody(schema, fixture.semantics,
            {"test", "definition", "operation-parent"}, {tests::NumberField()}, {{"perform", model, capability, 37, {}}}, {contract}));
        condition.maximum = core::Decimal{"8"}; contract.eligibility = {condition};
        behavior_body = narrative::ClassOperationBody(schema, fixture.semantics, {"test", "definition", "operation-child"},
            {}, {}, {contract}, {{"parent", operation_parent.Record()->reference}});
    }
    const auto before = fixture.catalog.Snapshot();
    const ResourceRef target{"test", "definition", "child"};
    DefinitionDiagnostic diagnostic;
    const std::array<DefinitionPublication, 1> publications{{{target, "1", body, fixture.operation}}};
    DefinitionBatchResult batch_output{777, {root}};
    const auto execute = [&]() {
        switch (operation) {
            case Operation::Compile: return fixture.catalog.Compile(body, compiled_output, &diagnostic);
            case Operation::Register: return fixture.catalog.Register(candidate, target, "1", fixture.operation, before.Revision(), registered_output, &diagnostic);
            case Operation::Export: return fixture.catalog.Export(archived_output, &diagnostic);
            case Operation::Restore: return fixture.catalog.Restore(archive, before.Revision(), &diagnostic);
            case Operation::Batch: return fixture.catalog.PublishBatch({}, publications, before.Revision(), batch_output, &diagnostic);
            case Operation::ClassCompile: return fixture.catalog.Compile(behavior_body, compiled_output, &diagnostic);
            case Operation::OperationCompile: return fixture.catalog.Compile(behavior_body, compiled_output, &diagnostic);
        }
        std::abort();
    };
    remaining = point;
    calls = 0;
    injected = false;
    persistent = persistent_failure;
    armed = true;
    const auto error = execute();
    armed = false;
    const Result result{calls, injected};
    if (error == DefinitionError::NONE) {
        assert(!result.injected);
    } else {
        if (error != DefinitionError::ALLOCATION_FAILED || !result.injected) {
            std::fprintf(stderr, "operation=%u point=%zu persistent=%d error=%u injected=%d calls=%zu\n",
                static_cast<unsigned>(operation), point, persistent_failure, static_cast<unsigned>(error), result.injected, result.calls);
        }
        assert(error == DefinitionError::ALLOCATION_FAILED && result.injected);
        assert(fixture.catalog.Snapshot().Revision() == before.Revision());
        assert(fixture.catalog.Snapshot().Size() == before.Size());
        assert(compiled_output.content_id == "preserved");
        assert(registered_output.entry == root.entry);
        assert((archived_output == std::vector<std::uint8_t>{9, 8, 7}));
        assert(fixture.catalog.Acquire(root.Record()->reference).entry == root.entry);
        assert(batch_output.revision == 777 && batch_output.definitions.size() == 1 && batch_output.definitions[0].entry == root.entry);
        assert(execute() == DefinitionError::NONE);
    }
    assert(candidate.content_id != "preserved");
    assert(root.Record()->body == before.Lookup(root.Record()->reference)->record->body);
    return result;
}
}

int main(int argc, char** argv) {
    const bool batch_only = argc == 2 && std::string_view(argv[1]) == "batch";
    const bool class_only = argc == 2 && std::string_view(argv[1]) == "class";
    const bool operation_only = argc == 2 && std::string_view(argv[1]) == "operations";
    if (argc > 1 && !batch_only && !class_only && !operation_only) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::size_t total = 0;
    for (const auto operation : {Operation::Compile, Operation::Register, Operation::Export, Operation::Restore, Operation::Batch, Operation::ClassCompile, Operation::OperationCompile}) {
        if (batch_only && operation != Operation::Batch) continue;
        if (class_only && operation != Operation::ClassCompile) continue;
        if (operation_only && operation != Operation::OperationCompile) continue;
        const auto measured = Run(operation, (std::numeric_limits<std::size_t>::max)(), false);
        assert(measured.calls > 0 && !measured.injected);
        for (const bool mode : {false, true}) {
            for (std::size_t point = 0; point <= measured.calls; ++point) {
                const auto result = Run(operation, point, mode);
                assert(result.injected == (point < measured.calls));
                total += result.injected;
            }
        }
        std::printf("operation=%u allocation_points=%zu status=passed\n", static_cast<unsigned>(operation), measured.calls);
    }
    std::printf("status=passed suite=definition_allocation fault_points=%zu\n", total);
}
