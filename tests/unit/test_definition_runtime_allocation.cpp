#include "../support/class_operation_fixtures.hpp"
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#if defined(_WIN32)
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0;
unsigned active_operation = 0;
bool operation_contracts = false;
std::size_t active_point = 0;
#if defined(_WIN32)
void* failure_frames[48]{};
USHORT failure_frame_count = 0;
#endif
void Observe() {
    if (!armed) return;
    ++calls;
    if (!remaining) {
#if defined(_WIN32)
        if (!injected) failure_frame_count = ::CaptureStackBackTrace(0, 48, failure_frames, nullptr);
#endif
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
enum class Operation { Create, Submit, Advance, Save, Restore };
struct Result { std::size_t calls; bool injected; bool completed; bool allocation_code; };

Result Run(Operation operation, std::size_t point, bool persistent_failure) {
    tests::RuntimeFixture fixture;
    const auto model = fixture.AddModel();
    if (operation_contracts) {
        kernel::VersionRef schema;
        assert(narrative::InstallClassOperationSchema(fixture.definitions.catalog, {"test", "schema", "operation-class"},
            fixture.definitions.catalog.Snapshot().Revision(), schema) == kernel::DefinitionError::NONE);
        auto field = tests::NumberField("3", "0", "20", "count");
        field.id = "count"; field.type = "integer";
        fixture.entity_class = fixture.definitions.Publish(narrative::ClassOperationBody(schema, fixture.definitions.semantics,
            {"test", "definition", "operation-counter"}, {field}, {{"increment", model, fixture.action, 37, {}}}, {tests::CounterOperation()}));
    }
    const auto definition = fixture.PublishWorld(fixture.World(model));
    auto context = fixture.Context();
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, context, &runtime) == RuntimeError::SUCCESS);
    std::vector<std::uint8_t> saved, bytes{9, 8, 7};
    assert(runtime->Save(saved) == RuntimeError::SUCCESS);
    worldloom::kernel::ActionRequest request;
    request.address = context.address; request.actor = {10}; request.target = {10}; request.rule_id = 37; request.request_id = 1;
    auto receipt = std::make_shared<const worldloom::kernel::ActionReceipt>();
    const auto* old_receipt = receipt.get();
    auto* old_owner = runtime.get();
    const auto checkpoint = runtime->Checkpoint();
    const auto catalog_revision = fixture.definitions.catalog.Snapshot().Revision();
    std::string error;
    const auto execute = [&]() {
        switch (operation) {
            case Operation::Create: return DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, context, &runtime, &error);
            case Operation::Submit: return runtime->SubmitAction(request, &receipt, &error);
            case Operation::Advance: return runtime->AdvanceModel(model, 1, 1, &error);
            case Operation::Save: return runtime->Save(bytes, &error);
            case Operation::Restore: return DefinitionRuntimeFactory::Restore(saved, fixture.definitions.catalog, context, &runtime, &error);
        }
        std::abort();
    };
    remaining = point; calls = 0; injected = false; persistent = persistent_failure; armed = true;
    const auto code = execute();
    armed = false;
    const Result result{calls, injected, code == RuntimeError::SUCCESS, code == RuntimeError::ERR_WORLD_ALLOCATION_FAILED};
    if (code != RuntimeError::SUCCESS) {
        assert(result.injected);
        if (!result.allocation_code) {
            std::fprintf(stderr, "unexpected_error code=%u message=%s\n", static_cast<unsigned>(code), error.c_str());
            std::terminate();
        }
        assert(runtime.get() == old_owner && runtime->Checkpoint() == checkpoint);
        assert(receipt.get() == old_receipt);
        assert((bytes == std::vector<std::uint8_t>{9, 8, 7}));
        assert(execute() == RuntimeError::SUCCESS);
    }
    if (operation == Operation::Submit || operation == Operation::Advance) assert(tests::Count(*runtime) == 5);
    else assert(tests::Count(*runtime) == 3);
    if (operation == Operation::Create || operation == Operation::Restore) assert(runtime.get() != old_owner);
    if (operation == Operation::Save) assert(bytes == saved);
    assert(fixture.definitions.catalog.Snapshot().Revision() == catalog_revision);
    return result;
}
}

int main(int argc, char** argv) {
    operation_contracts = argc == 2 && std::string_view(argv[1]) == "operations";
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "terminate operation=%u point=%zu persistent=%d injected=%d calls=%zu\n",
            active_operation, active_point, persistent, injected, calls);
#if defined(_WIN32)
        if (::SymInitialize(::GetCurrentProcess(), nullptr, TRUE)) {
            alignas(SYMBOL_INFO) char storage[sizeof(SYMBOL_INFO) + 512]{};
            auto* symbol = reinterpret_cast<SYMBOL_INFO*>(storage);
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            symbol->MaxNameLen = 511;
            for (USHORT i = 0; i < failure_frame_count; ++i) {
                DWORD64 displacement = 0;
                if (::SymFromAddr(::GetCurrentProcess(), reinterpret_cast<DWORD64>(failure_frames[i]), &displacement, symbol))
                    std::fprintf(stderr, "  %s\n", symbol->Name);
            }
        }
#endif
        std::_Exit(86);
    });
    if (argc == 4) {
        active_operation = static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10));
        active_point = static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10));
        Run(static_cast<Operation>(active_operation), active_point, argv[3][0] == '1');
        return 0;
    }
    std::size_t faults = 0, recovered = 0, allocation_errors = 0;
    for (const auto operation : {Operation::Create, Operation::Submit, Operation::Advance, Operation::Save, Operation::Restore}) {
        active_operation = static_cast<unsigned>(operation);
        const auto measured = Run(operation, (std::numeric_limits<std::size_t>::max)(), false);
        assert(measured.calls && measured.completed && !measured.injected);
        std::printf("operation=%u measured_points=%zu\n", active_operation, measured.calls);
        for (const bool mode : {false, true}) {
            for (std::size_t point = 0; point <= measured.calls; ++point) {
                active_point = point;
                const auto result = Run(operation, point, mode);
                assert(result.injected == (point < measured.calls));
                faults += result.injected;
                recovered += result.injected && result.completed;
                allocation_errors += result.allocation_code;
            }
        }
        std::printf("operation=%u allocation_points=%zu status=passed\n", static_cast<unsigned>(operation), measured.calls);
    }
    std::printf("status=passed suite=definition_runtime_allocation faults=%zu recovered=%zu allocation_errors=%zu\n", faults, recovered, allocation_errors);
}
