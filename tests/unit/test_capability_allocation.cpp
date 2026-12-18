#include "../support/capability_fixtures.hpp"
#include <cstdio>
#include <cstdlib>
#include <new>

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

namespace {
using namespace worldloom;
using namespace worldloom::package;
enum class Operation { Check, Map, Compile, Query, Restore };
constexpr std::array<std::string_view, 5> names{"check", "map", "compile", "query", "restore"};
struct Result { std::size_t calls; bool injected; };
struct Outcome { bool succeeded, allocation; };

Result Run(Operation operation, std::size_t point, bool persistent_failure) {
    tests::CapabilityFixture fixture;
    auto wanted = fixture.Contract("wanted");
    wanted.output.maximum = core::Decimal{"1001"}; wanted.absolute_error = core::Decimal{"0.10"};
    const auto requirement = fixture.Publish(wanted);
    auto offered = fixture.Contract("offered", "200");
    const auto provider = fixture.Publish(offered);
    auto map = fixture.Mapping("mapping");
    map.target = wanted.output; map.offset = core::Decimal{"1"}; map.absolute_error = core::Decimal{"0.04"};
    const auto mapping = fixture.Publish(map);
    const std::vector<kernel::VersionRef> mappings{mapping};
    fixture.query = provider;
    const auto model = fixture.AddModel();
    const auto body = fixture.SemanticBody(fixture.SemanticWorld(model, requirement, provider, mappings));
    const auto definition = fixture.definitions.Publish(body);
    const auto context = fixture.Context();
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, context, &runtime) == RuntimeError::SUCCESS);
    std::vector<std::uint8_t> saved;
    assert(runtime->Save(saved) == RuntimeError::SUCCESS);
    const auto before = runtime->Checkpoint();
    const auto* owner = runtime.get();
    const auto revision = fixture.definitions.catalog.Snapshot().Revision();
    CapabilityCompatibilityReport report;
    report.input_id = "preserved";
    Value mapped("preserved");
    const Value input(core::Decimal{"3"});
    kernel::CompiledDefinition compiled; compiled.content_id = "preserved";
    auto query = std::make_shared<const NativeCapabilityQueryResult>();
    const auto* old_query = query.get();
    kernel::DefinitionDiagnostic diagnostic;
    std::string error;
    const auto execute = [&]() -> Outcome {
        if (operation == Operation::Query || operation == Operation::Restore) {
            const auto code = operation == Operation::Query ? runtime->QueryCapability("counter.read", {10}, &query, &error) :
                DefinitionRuntimeFactory::Restore(saved, fixture.definitions.catalog, context, &runtime, &error);
            return {code == RuntimeError::SUCCESS, code == RuntimeError::ERR_WORLD_ALLOCATION_FAILED};
        }
        auto code = kernel::DefinitionError::NONE;
        switch (operation) {
            case Operation::Check:
                code = CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), requirement, provider, mappings, Value{}, report, &diagnostic);
                break;
            case Operation::Map:
                code = MapCapabilityValue(fixture.definitions.catalog.Snapshot(), mappings, input, mapped, &diagnostic);
                break;
            case Operation::Compile:
                code = fixture.definitions.catalog.Compile(body, compiled, &diagnostic);
                break;
            default: std::abort();
        }
        return {code == kernel::DefinitionError::NONE, code == kernel::DefinitionError::ALLOCATION_FAILED};
    };
    remaining = point; calls = 0; injected = false; persistent = persistent_failure; armed = true;
    const auto outcome = execute();
    armed = false;
    const Result result{calls, injected};
    if (!outcome.succeeded) {
        if (!outcome.allocation || !injected) {
            std::fprintf(stderr, "operation=%s point=%zu unexpected_error=%s %s\n", names[static_cast<unsigned>(operation)].data(), point,
                diagnostic.message.c_str(), error.c_str());
            std::abort();
        }
        assert(runtime.get() == owner && runtime->Checkpoint() == before);
        assert(report.input_id == "preserved" && compiled.content_id == "preserved");
        assert(std::get<std::string>(mapped.data) == "preserved" && query.get() == old_query);
        assert(execute().succeeded);
    }
    if (operation == Operation::Check) assert(report.status == CompatibilityStatus::SATISFIED);
    if (operation == Operation::Map) assert(std::get<core::Decimal>(mapped.data).text == "4e0");
    if (operation == Operation::Query) assert(std::get<core::Decimal>(query->value->data).text == "4e0");
    assert(runtime->Checkpoint() == before && fixture.definitions.catalog.Snapshot().Revision() == revision);
    return result;
}
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::size_t faults = 0;
    for (unsigned index = 0; index < names.size(); ++index) {
        if (argc == 2 && names[index] != argv[1]) continue;
        const auto operation = static_cast<Operation>(index);
        const auto measured = Run(operation, (std::numeric_limits<std::size_t>::max)(), false);
        assert(measured.calls && !measured.injected);
        std::printf("operation=%s measured_points=%zu\n", names[index].data(), measured.calls);
        for (const bool mode : {false, true}) {
            for (std::size_t point = 0; point <= measured.calls; ++point) {
                const auto result = Run(operation, point, mode);
                assert(result.injected == (point < measured.calls));
                faults += result.injected;
            }
        }
        std::printf("operation=%s allocation_points=%zu status=passed\n", names[index].data(), measured.calls);
    }
    std::printf("status=passed suite=capability_allocation faults=%zu\n", faults);
}
