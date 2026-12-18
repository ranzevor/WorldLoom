// 定向注入可恢复的单次分配失败，验证真实运行时候选复制；独立进程执行。
#include <worldloom/package/world_package_author_adoption.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <new>
#if defined(_WIN32)
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif

namespace {
thread_local bool armed = false;
thread_local std::size_t remaining = 0;
thread_local std::size_t allocation_calls = 0;
std::size_t current_offset = 0;
const char* stage = "clone";

bool SamePatches(const std::vector<worldloom::kernel::AtomicComponentPatch>& left,
                 const std::vector<worldloom::kernel::AtomicComponentPatch>& right) {
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(),
        [](const auto& a, const auto& b) {
            return a.target_entity_idx == b.target_entity_idx && a.target_entity_gen == b.target_entity_gen &&
                a.component_type_id == b.component_type_id && a.field_offset == b.field_offset &&
                a.op_code == b.op_code && a.data_type == b.data_type && a.reserved_flags == b.reserved_flags &&
                std::memcmp(&a.payload_value, &b.payload_value, sizeof(a.payload_value)) == 0;
        });
}

bool SamePatchSet(const worldloom::package::WorldPackageAuthorAdoptionPatchSet& left,
                  const worldloom::package::WorldPackageAuthorAdoptionPatchSet& right) {
    return SamePatches(left.patches, right.patches) && left.identity_to_slot == right.identity_to_slot &&
        left.component_to_field == right.component_to_field && left.component_is_signed == right.component_is_signed &&
        left.next_component_type_id == right.next_component_type_id;
}

// 诊断可单独更新，已经交付的完整采用候选及全部解释输出必须共同保留。
bool SamePreparedOutput(const worldloom::package::WorldPackageAuthorAdoptionOutput& left,
                        const worldloom::package::WorldPackageAuthorAdoptionOutput& right) {
    return SamePatches(left.trunk_patches, right.trunk_patches) && SamePatches(left.fork_patches, right.fork_patches) &&
        SamePatches(left.merged_patches, right.merged_patches) && left.migrated_checkpoint == right.migrated_checkpoint &&
        left.fork_revision_before == right.fork_revision_before && left.fork_revision_after == right.fork_revision_after &&
        left.merge_conflict_count == right.merge_conflict_count && left.typed_diffs == right.typed_diffs &&
        left.adopted_requests == right.adopted_requests && left.scalar_projection_complete == right.scalar_projection_complete &&
        SamePatchSet(left.patch_set, right.patch_set) &&
        left.source_boundary.checkpoint == right.source_boundary.checkpoint &&
        left.source_boundary.binding_generation == right.source_boundary.binding_generation &&
        left.source_boundary.owner == right.source_boundary.owner && left.prepared_runtime == right.prepared_runtime;
}
}
void* operator new(std::size_t size) {
    if (armed) {
        ++allocation_calls;
        if (remaining == 0) { armed = false; throw std::bad_alloc(); }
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

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s allocation_offset=%zu\n", stage, current_offset);
#if defined(_WIN32)
        if (::SymInitialize(::GetCurrentProcess(), nullptr, TRUE)) {
            void* frames[20];
            const auto count = ::CaptureStackBackTrace(0, 20, frames, nullptr);
            alignas(SYMBOL_INFO) char storage[sizeof(SYMBOL_INFO) + 512]{};
            auto* symbol = reinterpret_cast<SYMBOL_INFO*>(storage);
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO); symbol->MaxNameLen = 511;
            for (USHORT i = 0; i < count; ++i) {
                DWORD64 displacement = 0;
                if (::SymFromAddr(::GetCurrentProcess(), reinterpret_cast<DWORD64>(frames[i]), &displacement, symbol)) {
                    std::fprintf(stderr, "  %s\n", symbol->Name);
                }
            }
        }
#endif
        std::_Exit(86);
    });
    using namespace worldloom::kernel;
    WorldRuntime source({61, 12}, 3, 0, 17, 23);
    if (!source.CreateEntity({7}, {{91, PropertyValue(worldloom::core::i64{10})}, {92, PropertyValue("old text")}}).Succeeded()) return 2;
    if (source.RegisterRule(903, [](const ActionSnapshot& snapshot) {
        ActionEvaluation result; result.state = ActionState::COMPLETED;
        result.mutations.push_back({snapshot.request.actor, 91, MutationOp::ADD, PropertyValue(worldloom::core::i64{1})});
        result.mutations.push_back({snapshot.request.actor, 92, MutationOp::SET, PropertyValue("new text")});
        return result;
    }) != worldloom::core::ErrorCode::SUCCESS) return 3;
    ActionRequest request;
    request.address = source.GetAddress(); request.actor = {7}; request.rule_id = 903; request.request_id = 1;
    request.parameters.assign(100, 'x');
    if (!source.SubmitAction(request).Succeeded()) return 4;
    const auto before = source.ExportCheckpoint();
    std::unique_ptr<WorldRuntime> candidate;
    armed = true;
    remaining = std::numeric_limits<std::size_t>::max();
    const auto measured = source.CloneForCheckpoint(before, &candidate);
    armed = false;
    if (measured != worldloom::core::ErrorCode::SUCCESS) return 5;
    const auto total = allocation_calls;
    std::printf("measured_allocations=%zu\n", total);
    for (current_offset = 0; current_offset < total; ++current_offset) {
        const auto prior = candidate.get();
        armed = true; remaining = current_offset;
        const auto code = source.CloneForCheckpoint(before, &candidate);
        armed = false;
        if (code == worldloom::core::ErrorCode::SUCCESS || candidate.get() != prior ||
            candidate->ExportCheckpoint() != before || source.ExportCheckpoint() != before) {
            std::printf("FAIL allocation_offset=%zu\n", current_offset);
            return 6;
        }
    }
    std::printf("PASS recovered_allocations=%zu\n", total);
    using namespace worldloom::package;
    auto branch = before;
    if (source.ExportCheckpointForBranch({61, 13}, &branch) != worldloom::core::ErrorCode::SUCCESS) return 7;
    std::unique_ptr<WorldRuntime> fork;
    if (source.CloneForCheckpoint(branch, &fork) != worldloom::core::ErrorCode::SUCCESS) return 8;
    WorldPackageAuthorEvidenceBuilder builder(*fork);
    if (builder.SetIdentity(88, 77) != worldloom::core::ErrorCode::SUCCESS ||
        builder.SetPreviewSessionId("allocation-preview") != worldloom::core::ErrorCode::SUCCESS) return 9;
    auto preview_request = request;
    preview_request.address = fork->GetAddress(); preview_request.request_id = 2;
    if (builder.RecordAction(preview_request) != worldloom::core::ErrorCode::SUCCESS ||
        builder.SetMigrationPlan({17, 17, 23, 23, "recorded action", false, "restore checkpoint", {}}) !=
            worldloom::core::ErrorCode::SUCCESS ||
        builder.CommitDecision(WorldPackageAuthorEvidenceDecision::ADOPT_PENDING) != worldloom::core::ErrorCode::SUCCESS) return 10;
    const auto evidence = builder.Document();
    const auto fork_before = fork->ExportCheckpoint();
    std::vector<worldloom::core::u8> bytes(0);
    WorldPackageAuthorEvidence decoded;
    WorldPackageAuthorAdoptionInput input{&evidence, &before, &source, fork.get(), {}, nullptr, {}, 88, 77, {}};
    WorldPackageAuthorAdoptionOutput output;
    WorldPackageAuthorAdoptionPatchSet derived_patch_set;
    for (const auto task : {0, 1, 2, 3, 4, 5}) {
        stage = task == 0 ? "encode" : task == 1 ? "decode" : task == 2 ? "adopt" :
            task == 3 ? "commit" : task == 4 ? "derive" : "derive_alias";
        const auto execute = [&]() {
            if (task == 0) return WorldPackageAuthorEvidenceCodec::Encode(evidence, &bytes);
            if (task == 1) return WorldPackageAuthorEvidenceCodec::Decode(bytes, &decoded);
            if (task == 2) return AdoptTo(input, &output);
            if (task == 3) return CommitAuthorAdoption(source, output);
            return DeriveForkPatches(input, task == 4 ? &derived_patch_set : &output.patch_set, &output);
        };
        armed = true; remaining = std::numeric_limits<std::size_t>::max(); allocation_calls = 0;
        const auto code = execute();
        armed = false;
        if (code != worldloom::core::ErrorCode::SUCCESS) return 11;
        const auto calls = allocation_calls;
        if (task == 3) {
            if (source.RestoreCheckpoint(before) != worldloom::core::ErrorCode::SUCCESS) return 13;
            output.source_boundary = source.CaptureAdoptionBoundary();
        }
        for (current_offset = 0; current_offset < calls; ++current_offset) {
            const auto prior_bytes = bytes;
            const auto prior_decoded = decoded;
            const auto prior_output = output;
            const auto prior_patch_set = derived_patch_set;
            armed = true; remaining = current_offset;
            auto result = worldloom::core::ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
            // 公开候选构造可以传播分配异常；仍必须保护全部已交付输出。
            try { result = execute(); } catch (const std::bad_alloc&) {}
            armed = false;
            if (result == worldloom::core::ErrorCode::SUCCESS ||
                (task == 0 && bytes != prior_bytes) || (task == 1 && decoded != prior_decoded) ||
                (task >= 2 && !SamePreparedOutput(output, prior_output)) ||
                !SamePatchSet(derived_patch_set, prior_patch_set) ||
                source.ExportCheckpoint() != before || fork->ExportCheckpoint() != fork_before) {
                std::printf("FAIL stage=%s allocation_offset=%zu\n", stage, current_offset);
                return 12;
            }
        }
        std::printf("PASS stage=%s recovered_allocations=%zu\n", stage, calls);
    }
    return 0;
}
