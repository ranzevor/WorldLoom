#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/package/process_worker_sandbox.hpp>
#include <worldloom/package/wasm_bytecode_vm.hpp>
#include <worldloom/package/world_package_author_adoption.hpp>
#include <worldloom/package/world_package_content_codec.hpp>
#include <worldloom/package/world_package_install_session.hpp>
#include <worldloom/package/world_package_preview_session.hpp>

int main() {
    using namespace worldloom::package;
    WorldPackageFieldValueSnapshot field;
    field.field_id = 1;
    field.kind = WorldPackageFieldValueKind::INTEGER;
    field.value_i64 = -2;
    std::vector<u8> bytes;
    if (WorldPackageContentCodec::Encode({&field, 1}, &bytes) != ErrorCode::SUCCESS) return 1;
    WorldPackageLoadedContent content;
    content.bytes = bytes;
    WorldPackageFieldValueSet restored;
    if (WorldPackageContentParser::Parse(content, &restored) != ErrorCode::SUCCESS) return 2;
    if (restored.snapshots.size() != 1 || restored.snapshots[0].value_i64 != -2) return 3;
    const auto compiled = ExtensionWasmCompiler::CompileToWasm("int phase(int t) { return t + 1; }");
    if (!compiled.ok) return 5;
    WasmBytecodeModule mod;
    std::string wasm_err;
    if (!WasmBytecodeModule::Decode(compiled.wasm_bytes, mod, &wasm_err)) return 6;
    WasmSandboxInstance sb(1u, 0u, 1u, 100'000ULL);
    WasmSandboxHost vm;
    if (vm.Instantiate(mod, sb, 16u, &wasm_err) != worldloom::core::ErrorCode::SUCCESS) return 7;
    std::vector<WasmValue> args{WasmValue::MakeI32(41)};
    std::vector<WasmValue> results;
    if (vm.CallExport("phase", args, results, &wasm_err) != worldloom::core::ErrorCode::SUCCESS) return 8;
    if (results.size() != 1 || results[0].AsI32() != 42) return 9;
    WorldPackageInstallSession unopened;
    const auto receipt = unopened.AcquireReferenceWithReceipt(1, {1, 0, 0});
    return !receipt.Succeeded() && !receipt.count_known && !receipt.applied ? 0 : 4;
}
