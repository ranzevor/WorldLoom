// 在真实草稿操作的每个分配点注入一次失败，比较非空输出和完整历史。
#include <worldloom/package/world_package_draft_codec.hpp>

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
const char* stage = "construct";
bool trace = false;

void TraceFailure() noexcept {
#if defined(_WIN32)
    if (!trace) return;
    static const bool symbols = ::SymInitialize(::GetCurrentProcess(), nullptr, TRUE) != FALSE;
    if (!symbols) return;
    void* frames[32];
    const auto count = ::CaptureStackBackTrace(0, 32, frames, nullptr);
    alignas(SYMBOL_INFO) char storage[sizeof(SYMBOL_INFO) + 512]{};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(storage);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO); symbol->MaxNameLen = 511;
    std::fprintf(stderr, "injection stage=%s offset=%zu\n", stage, offset);
    for (USHORT i = 0; i < count; ++i) {
        DWORD64 displacement = 0;
        if (::SymFromAddr(::GetCurrentProcess(), reinterpret_cast<DWORD64>(frames[i]), &displacement, symbol))
            std::fprintf(stderr, "  %s\n", symbol->Name);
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

namespace {
using namespace worldloom::package;

void Require(bool value, const char* detail) {
    if (!value) { std::fprintf(stderr, "FAIL setup %s\n", detail); std::exit(2); }
}

WorldPackageManifest Manifest(u32 id, WorldPackageRole role) {
    WorldPackageManifest value;
    value.package_id = id; value.version = {1, 0, 0}; value.role = role;
    value.definition_version = 17; value.time_domain_version = 23;
    return value;
}

struct Fixture {
    WorldPackageDraft draft{9001};
    WorldPackageManifest addition = Manifest(603, WorldPackageRole::CONTENT);
    WorldPackageManifest replacement = Manifest(602, WorldPackageRole::WORLD_TEMPLATE);
    WorldPackageDraftDocument input, document;
    WorldPackagePreviewCheckpoint preview;
    std::vector<WorldPackageLockEntry> lock;
    std::vector<WorldPackageDraftMergeDiagnostic> diagnostics;
    std::vector<u64> queries{3, 8, 13};
    std::string error;
    WorldPackageDiagnostic diagnostic;

    explicit Fixture(bool full_history = false) {
        const auto foundation = Manifest(601, WorldPackageRole::FOUNDATION);
        replacement.dependency_count = 1;
        replacement.dependencies[0] = {601, ConstraintOp::OP_EXACT, {1, 0, 0}};
        Require(draft.AddManifest(foundation) == ErrorCode::SUCCESS, "foundation");
        Require(draft.AddManifest(replacement) == ErrorCode::SUCCESS, "world");
        Require(draft.AddManifest(addition) == ErrorCode::SUCCESS, "content");
        Require(draft.Undo() == ErrorCode::SUCCESS, "seed redo");
        if (full_history) {
            auto edited = replacement;
            for (unsigned i = 1; i != 127; ++i) {
                edited.version.patch = i;
                Require(draft.ReplaceManifest(edited) == ErrorCode::SUCCESS, "fill real history");
            }
            Require(draft.Undo() == ErrorCode::SUCCESS, "full history redo");
        }
        Require(draft.ResolveLock(&lock) == ErrorCode::SUCCESS, "seed lock");
        Require(draft.ExportDocument(&input) == ErrorCode::SUCCESS, "input");
        document = input; document.draft_id = 9901; document.revision = 101;
        replacement.version.patch = 1;
        lock.resize(1); lock[0].package_id = 777;
        WorldPackageDraftMergeDiagnostic sentinel;
        sentinel.package_id = 778; sentinel.selected = true;
        diagnostics.push_back(sentinel);
        preview.lock_fingerprint = 99; preview.world_id = 889; preview.branch_id = 2;
        preview.time_domain = 3; preview.definition_version = 17;
        preview.time_domain_version = 23; preview.preview_revision = 8;
        preview.retained_query_ids = {2, 4};
    }
};

void Put(std::vector<u8>& output, u64 value) {
    for (unsigned shift = 0; shift != 64; shift += 8)
        output.push_back(static_cast<u8>(value >> shift));
}

void PutDocument(std::vector<u8>& output, const WorldPackageDraftDocument& document) {
    std::vector<u8> bytes;
    Require(WorldPackageDraftCodec::Encode(document, &bytes) == ErrorCode::SUCCESS, "encode document");
    Put(output, bytes.size()); output.insert(output.end(), bytes.begin(), bytes.end());
}

void PutLock(std::vector<u8>& output, std::span<const WorldPackageLockEntry> entries) {
    Put(output, entries.size());
    for (const auto& entry : entries) {
        Put(output, entry.package_id); Put(output, entry.version.major);
        Put(output, entry.version.minor); Put(output, entry.version.patch);
        Put(output, static_cast<u8>(entry.role)); Put(output, entry.definition_version);
        Put(output, entry.time_domain_version); Put(output, entry.source_descriptor_fingerprint);
    }
}

std::vector<u8> State(const Fixture& fixture) {
    std::vector<u8> result;
    WorldPackageDraftDocument document;
    Require(fixture.draft.ExportDocument(&document) == ErrorCode::SUCCESS, "state document");
    PutDocument(result, document);
    Put(result, fixture.draft.IsLocked()); Put(result, fixture.draft.LockFingerprint());
    PutLock(result, fixture.draft.LockedEntries());
    // 分别复制原始会话并真正执行全部历史，比较每一步，不只比较 CanUndo/CanRedo。
    for (bool undo : {true, false}) {
        WorldPackageDraft copy = fixture.draft;
        std::vector<u8> history;
        u64 count = 0;
        while (undo ? copy.CanUndo() : copy.CanRedo()) {
            const auto code = undo ? copy.Undo() : copy.Redo();
            Require(code == ErrorCode::SUCCESS, "history traversal");
            Require(copy.ExportDocument(&document) == ErrorCode::SUCCESS, "history document");
            PutDocument(history, document); ++count;
        }
        Put(result, count); Put(result, history.size());
        result.insert(result.end(), history.begin(), history.end());
    }
    PutDocument(result, fixture.document);
    PutLock(result, fixture.lock);
    std::vector<u8> preview;
    Require(WorldPackagePreviewCodec::Encode(fixture.preview, &preview) == ErrorCode::SUCCESS, "state preview");
    Put(result, preview.size()); result.insert(result.end(), preview.begin(), preview.end());
    Put(result, fixture.diagnostics.size());
    for (const auto& diagnostic : fixture.diagnostics) {
        Put(result, diagnostic.package_id); Put(result, static_cast<u8>(diagnostic.conflict_kind));
        for (const auto& version : {diagnostic.base_version, diagnostic.local_version,
                                   diagnostic.remote_version, diagnostic.resolved_version}) {
            Put(result, version.major); Put(result, version.minor); Put(result, version.patch);
        }
        Put(result, diagnostic.selected);
    }
    return result;
}

ErrorCode Operate(Fixture& fixture, std::string_view name) {
    if (name.ends_with("_history")) name.remove_suffix(8);
    if (name == "add") return fixture.draft.AddManifest(fixture.addition, &fixture.error, &fixture.diagnostic);
    if (name == "replace") return fixture.draft.ReplaceManifest(fixture.replacement, &fixture.error, &fixture.diagnostic);
    if (name == "undo") return fixture.draft.Undo(&fixture.error, &fixture.diagnostic);
    if (name == "redo") return fixture.draft.Redo(&fixture.error, &fixture.diagnostic);
    if (name == "lock") return fixture.draft.ResolveLock(&fixture.lock, &fixture.error, &fixture.diagnostic);
    if (name == "import") return fixture.draft.ImportDocument(fixture.input, &fixture.error, &fixture.diagnostic);
    if (name == "export") return fixture.draft.ExportDocument(&fixture.document, &fixture.error);
    if (name == "preview") return fixture.draft.CreatePreviewCheckpoint(
        7, 889, 5, 3, 17, 23, fixture.draft.Revision(), WorldPackagePreviewPhase::LOCKED,
        fixture.queries, &fixture.preview, &fixture.error);
    if (name == "merge") return fixture.draft.MergeRemoteDocument(
        fixture.input, fixture.input, WorldPackageDraftMergeStrategy::REJECT, &fixture.diagnostics,
        &fixture.error, &fixture.diagnostic);
    return ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID;
}

bool Scan(std::string_view name) {
    Fixture measured(name.ends_with("_history"));
    armed = true; remaining = std::numeric_limits<std::size_t>::max(); calls = 0;
    const auto measured_code = Operate(measured, name);
    armed = false;
    Require(measured_code == ErrorCode::SUCCESS, "measured operation");
    const auto total = calls;
    const auto expected = State(measured);
    for (offset = 0; offset < total; ++offset) {
        Fixture fixture(name.ends_with("_history"));
        const auto before = State(fixture);
        auto code = ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
        armed = true; remaining = offset;
        try { code = Operate(fixture, name); } catch (const std::bad_alloc&) {}
        armed = false;
        if (code == ErrorCode::SUCCESS || State(fixture) != before) {
            std::fprintf(stderr, "FAIL stage=%s offset=%zu code=%u state_and_outputs_retained=%d\n",
                stage, offset, static_cast<unsigned>(code), State(fixture) == before); return false;
        }
        if (Operate(fixture, name) != ErrorCode::SUCCESS || State(fixture) != expected) {
            std::fprintf(stderr, "FAIL retry stage=%s offset=%zu\n", stage, offset); return false;
        }
    }
    std::printf("PASS stage=%s recovered_allocations=%zu full_history_and_outputs=1\n", stage, total);
    return true;
}
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    trace = argc > 2;
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s allocation_offset=%zu\n", stage, offset);
        std::_Exit(86);
    });
    const std::string_view selected = argc > 1 ? argv[1] : "all";
    if (selected == "all" || selected == "construct") {
        armed = true; remaining = std::numeric_limits<std::size_t>::max(); calls = 0;
        { WorldPackageDraft value(93); }
        armed = false;
        const auto total = calls;
        for (offset = 0; offset < total; ++offset) {
            bool threw = false;
            armed = true; remaining = offset;
            try { WorldPackageDraft value(93); } catch (const std::bad_alloc&) { threw = true; }
            armed = false;
            if (!threw) return 1;
        }
        std::printf("PASS stage=construct recovered_allocations=%zu\n", total);
    }
    for (const char* name : {"add", "replace", "undo", "redo", "lock", "import", "export", "preview", "merge",
                             "add_history", "undo_history", "redo_history"}) {
        if (selected != "all" && selected != name) continue;
        stage = name;
        if (!Scan(name)) return 1;
    }
    return 0;
}
