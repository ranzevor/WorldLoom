// 在真实候选推进及比较提交的每个分配点注入单次失败。
#include <worldloom/kernel/world_temporal_evolution.hpp>

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <new>
#include <string_view>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif

namespace {
thread_local bool armed = false;
thread_local std::size_t remaining = 0, calls = 0;
std::size_t offset = 0;
const char* stage = "prepare";
bool trace = false;
std::size_t trace_offset = std::numeric_limits<std::size_t>::max();
void TraceFailure() noexcept {
#if defined(_WIN32)
    if (!trace || (trace_offset != std::numeric_limits<std::size_t>::max() && offset != trace_offset)) return;
    static const bool symbols = ::SymInitialize(::GetCurrentProcess(), nullptr, TRUE) != FALSE;
    if (!symbols) return;
    std::fprintf(stderr, "injection stage=%s offset=%zu\n", stage, offset);
    void* frames[32];
    const auto count = ::CaptureStackBackTrace(0, 32, frames, nullptr);
    alignas(SYMBOL_INFO) char storage[sizeof(SYMBOL_INFO) + 512]{};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(storage);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO); symbol->MaxNameLen = 511;
    for (USHORT i = 0; i < count; ++i) {
        DWORD64 displacement = 0;
        if (::SymFromAddr(::GetCurrentProcess(), reinterpret_cast<DWORD64>(frames[i]), &displacement, symbol)) {
            std::fprintf(stderr, "  %s\n", symbol->Name);
        }
    }
#endif
}
}
void* operator new(std::size_t size) {
    if (armed) {
        ++calls;
        if (remaining == 0) { armed = false; TraceFailure(); throw std::bad_alloc(); }
        --remaining;
    }
    if (void* pointer = std::malloc(size == 0 ? 1 : size)) return pointer;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

int main(int argc, char** argv) {
    trace = argc > 1;
    if (argc > 2) trace_offset = std::strtoull(argv[2], nullptr, 10);
    using namespace worldloom::core;
    using namespace worldloom::kernel;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s allocation_offset=%zu\n", stage, offset); std::_Exit(86);
    });
    WorldRuntime source({105, 1}, 1, 0, 2, 1);
    if (!source.CreateEntity({7}, {{1, PropertyValue(i64{12})}, {2, PropertyValue("retained text")}}).Succeeded()) return 2;
    if (source.RegisterRule(201, [reason = std::string("实际资源边界")](const ActionSnapshot&) {
        ActionEvaluation result; result.state = ActionState::COMPLETED; result.reason = reason;
        result.mutations.push_back({{7}, 1, MutationOp::ADD, PropertyValue(i64{2})}); return result;
    }) != ErrorCode::SUCCESS) return 3;
    WorldTemporalEvolutionModel model;
    model.next_boundary = [](const WorldRuntime& runtime, WorldTime target, std::optional<WorldTime>* next, std::string*) {
        if (runtime.GetWorldTime() < target) *next = runtime.GetWorldTime() + 1; else next->reset();
        return ErrorCode::SUCCESS;
    };
    model.process_due = [](WorldRuntime& runtime, WorldTime, std::string*) {
        ActionRequest request; request.address = runtime.GetAddress(); request.actor = {7}; request.rule_id = 201;
        request.parameters = "nonempty deterministic input";
        const auto receipt = runtime.SubmitAction(request);
        return receipt.Succeeded() ? ErrorCode::SUCCESS : receipt.error_code;
    };
    const auto before = source.ExportCheckpoint();
    WorldTemporalEvolutionCandidate candidate;
    armed = true; remaining = std::numeric_limits<std::size_t>::max(); calls = 0;
    const auto measured = WorldTemporalEvolution::Prepare(source, 2, 2, model, &candidate);
    armed = false;
    if (measured != ErrorCode::SUCCESS) return 4;
    const auto total = calls;
    const auto prior = candidate.Runtime(); const auto prepared = prior->ExportCheckpoint();
    for (offset = 0; offset < total; ++offset) {
        armed = true; remaining = offset;
        const auto code = WorldTemporalEvolution::Prepare(source, 2, 2, model, &candidate);
        armed = false;
        if (code == ErrorCode::SUCCESS || candidate.Runtime() != prior ||
            prior->ExportCheckpoint() != prepared || source.ExportCheckpoint() != before) {
            std::printf("FAIL prepare allocation_offset=%zu\n", offset); return 1;
        }
    }
    std::printf("PASS prepare recovered_allocations=%zu\n", total);
    stage = "commit";
    armed = true; remaining = std::numeric_limits<std::size_t>::max(); calls = 0;
    const auto committed = WorldTemporalEvolution::Commit(source, candidate);
    armed = false;
    if (committed != ErrorCode::SUCCESS || source.ExportCheckpoint() != prepared) return 5;
    const auto commit_total = calls;
    if (source.RestoreCheckpoint(before) != ErrorCode::SUCCESS) return 6;
    if (WorldTemporalEvolution::Prepare(source, 2, 2, model, &candidate) != ErrorCode::SUCCESS) return 7;
    for (offset = 0; offset < commit_total; ++offset) {
        armed = true; remaining = offset;
        const auto code = WorldTemporalEvolution::Commit(source, candidate);
        armed = false;
        if (code == ErrorCode::SUCCESS || source.ExportCheckpoint() != before ||
            candidate.Runtime()->ExportCheckpoint() != prepared) {
            std::printf("FAIL commit allocation_offset=%zu\n", offset); return 1;
        }
    }
    std::printf("PASS commit recovered_allocations=%zu\n", commit_total);
    stage = "rule-replacement";
    const auto registry = [] {
        auto runtime = std::make_unique<WorldRuntime>(WorldAddress{106, 1});
        if (!runtime->CreateEntity({7}, {{1, PropertyValue(i64{12})}}).Succeeded()) std::abort();
        if (runtime->RegisterRule(201, [](const ActionSnapshot&) {
            ActionEvaluation result; result.state = ActionState::COMPLETED;
            result.mutations.push_back({{7}, 1, MutationOp::ADD, PropertyValue(i64{1})});
            return result;
        }) != ErrorCode::SUCCESS) std::abort();
        return runtime;
    };
    RuleDefinition replacement;
    replacement.evaluator = [reason = std::string("拥有非空文本资源的替换规则，复制失败不得改变既有绑定")](const ActionSnapshot&) {
        ActionEvaluation result; result.state = ActionState::COMPLETED; result.reason = reason;
        result.mutations.push_back({{7}, 1, MutationOp::ADD, PropertyValue(i64{5})}); return result;
    };
    auto measured_registry = registry();
    armed = true; remaining = std::numeric_limits<std::size_t>::max(); calls = 0;
    const auto replacement_code = measured_registry->RegisterRuleSet(201, replacement);
    armed = false;
    if (replacement_code != ErrorCode::SUCCESS) return 8;
    const auto registry_total = calls;
    for (offset = 0; offset < registry_total; ++offset) {
        auto runtime = registry();
        const auto boundary = runtime->CaptureAdoptionBoundary();
        auto code = ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
        armed = true; remaining = offset;
        try { code = runtime->RegisterRuleSet(201, replacement); } catch (const std::bad_alloc&) {}
        armed = false;
        if (code == ErrorCode::SUCCESS || !runtime->MatchesAdoptionBoundary(boundary)) {
            std::printf("FAIL rule-replacement allocation_offset=%zu\n", offset); return 1;
        }
        std::unique_ptr<WorldRuntime> verifier;
        if (runtime->CloneForCheckpoint(boundary.checkpoint, &verifier) != ErrorCode::SUCCESS) return 9;
        ActionRequest request; request.address = verifier->GetAddress(); request.actor = {7}; request.rule_id = 201;
        if (!verifier->SubmitAction(request).Succeeded() ||
            std::get<i64>(verifier->ReadField({7}, 1)->StorageValue()) != 13) return 10;
    }
    std::printf("PASS rule-replacement recovered_allocations=%zu\n", registry_total);
    return 0;
}
