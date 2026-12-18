#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/file_persistence.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/driver/patch_compaction.hpp>
#include <worldloom/driver/service_router.hpp>
#include <worldloom/kernel/definition_catalog.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/package/agent_extension_service.hpp>
#include <worldloom/package/authoring_workbench_service.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/package/host_ffi_binding.hpp>
#include <worldloom/package/model_execution_service.hpp>
#include <worldloom/package/native_model_definition.hpp>
#include <worldloom/package/process_worker_sandbox.hpp>
#include <worldloom/package/wasm_bytecode_vm.hpp>
#include <worldloom/package/wasm_sandbox.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::driver;
using namespace worldloom::kernel;
using namespace worldloom::package;

namespace {

unsigned g_checks = 0;
unsigned g_failures = 0;

void Check(bool ok, const char* msg) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAILURE #%u: %s\n", g_failures, msg);
        std::fflush(stderr);
    }
}

void Require(bool ok, const char* msg) {
    Check(ok, msg);
    if (!ok) {
        std::fprintf(stderr, "ABORTING due to failed requirement: %s\n", msg);
        std::fflush(stderr);
        std::exit(1);
    }
}

std::filesystem::path MakeTempDir(std::string_view tag) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path p =
        std::filesystem::temp_directory_path() / ("wl_p2_" + std::string(tag) + "_" + std::to_string(stamp));
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
    std::filesystem::create_directories(p, ec);
    return p;
}

void RemoveTempDir(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
}

int RunTestWorkerMode() {
    return RunWorkerProcessLoop([](const Value& req, Value& resp) -> bool {
        std::string op;
        (void)common_detail::ReadString(req, "op", op);
        bool hang = false;
        (void)common_detail::ReadBool(req, "simulate_hang", hang);

        if (hang) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5000));
            return false;
        }

        if (op == "wasm_eval") {
            std::string hex;
            std::string x_str = "0";
            (void)common_detail::ReadString(req, "wasm_hex", hex);
            (void)common_detail::ReadString(req, "x", x_str);
            std::int64_t x = 0;
            (void)AuthoringWorkbenchService::ParseSignedI64(x_str, x);
            std::vector<u8> bytes;
            WasmBytecodeModule mod;
            if (!ext_detail::DecodeHexBytes(hex, bytes) || !WasmBytecodeModule::Decode(bytes, mod)) {
                resp = common_detail::MakeObject(Value::Object{{"ok", Value{false}}});
                return true;
            }
            WasmSandboxInstance sb(9u, 0u, 1u, 100'000ULL);
            WasmSandboxHost vm;
            if (vm.Instantiate(mod, sb) != ErrorCode::SUCCESS) {
                resp = common_detail::MakeObject(Value::Object{{"ok", Value{false}}});
                return true;
            }
            std::vector<WasmValue> out;
            const std::array<WasmValue, 1> args{WasmValue::MakeI32(static_cast<int32_t>(x))};
            if (vm.CallExport("fib", args, out) != ErrorCode::SUCCESS || out.empty()) {
                resp = common_detail::MakeObject(Value::Object{{"ok", Value{false}}});
                return true;
            }
            resp = common_detail::MakeObject(Value::Object{
                {"ok", Value{true}},
                {"result", Value{std::to_string(out[0].AsI32())}},
            });
            return true;
        }

        std::string x_str = "0";
        (void)common_detail::ReadString(req, "x", x_str);
        std::int64_t x = 0;
        (void)AuthoringWorkbenchService::ParseSignedI64(x_str, x);
        resp = common_detail::MakeObject(Value::Object{
            {"ok", Value{true}},
            {"result", Value{std::to_string(x * 3 + 1)}},
        });
        return true;
    });
}

class RuntimeSnapshotProvider final : public IEntityStateSnapshotProvider {
public:
    void SetEntityPosition(PersistentIdentity id, double x, double y, double z) {
        positions_[id.value] = ComponentTransformPOD{x, y, z};
    }

    [[nodiscard]] bool GetPosition(
        PersistentIdentity entity,
        ComponentTransformPOD& out_pos
    ) const noexcept override {
        const auto it = positions_.find(entity.value);
        if (it == positions_.end()) return false;
        out_pos = it->second;
        return true;
    }

    [[nodiscard]] size_t QueryEntitiesInRadius(
        double center_x, double center_y, double radius,
        std::span<u64> out_entity_ids
    ) const noexcept override {
        size_t count = 0;
        const double r_sq = radius * radius;
        for (const auto& [raw_id, pos] : positions_) {
            if (count >= out_entity_ids.size()) break;
            const double dx = pos.x - center_x;
            const double dy = pos.y - center_y;
            if (dx * dx + dy * dy <= r_sq) out_entity_ids[count++] = raw_id;
        }
        return count;
    }

private:
    std::unordered_map<u64, ComponentTransformPOD> positions_;
};

void AppendLEB32S(std::vector<uint8_t>& c, int32_t v) { wasm_vm_detail::AppendS32Leb(c, v); }
void AppendLEB32U(std::vector<uint8_t>& c, uint32_t v) { wasm_vm_detail::AppendU32Leb(c, v); }
void AppendLEB64S(std::vector<uint8_t>& c, int64_t v) { wasm_vm_detail::AppendS64Leb(c, v); }
void AppendF64(std::vector<uint8_t>& c, double v) {
    const uint64_t bits = std::bit_cast<uint64_t>(v);
    for (int i = 0; i < 8; ++i) c.push_back(static_cast<uint8_t>((bits >> (i * 8)) & 0xFFULL));
}

void TestWasmBytecodeVmAndTransactionalIsolation() {
    // 1. Decoder rejects invalid magic/header.
    WasmBytecodeModule bad_mod;
    std::string diag;
    const std::vector<uint8_t> bad_bytes{0x00, 0x01, 0x02, 0x03, 0x01, 0x00, 0x00, 0x00};
    Check(!WasmBytecodeModule::Decode(bad_bytes, bad_mod, &diag) && !diag.empty(),
          "P2-Wasm: Decoder rejects malformed Wasm magic");

    // 2. Compile C-subset Fibonacci & bitwise logic to real .wasm MVP bytecode and run in WasmSandboxHost.
    const auto fib_res = ExtensionWasmCompiler::CompileToWasm(R"(
        int fib(int n) {
            if (n <= 1) { return n; }
            int a = 0;
            int b = 1;
            int k = 2;
            while (k <= n) {
                int c = a + b;
                a = b;
                b = c;
                k = k + 1;
            }
            return b;
        }
    )");
    Require(fib_res.ok, "compile C-subset fib to Wasm");
    WasmBytecodeModule fib_mod;
    Require(WasmBytecodeModule::Decode(fib_res.wasm_bytes, fib_mod), "decode compiled fib Wasm");
    WasmSandboxInstance fib_sb(10u, 0u, 1u, 100'000ULL);
    WasmSandboxHost fib_vm;
    Require(fib_vm.Instantiate(fib_mod, fib_sb) == ErrorCode::SUCCESS, "instantiate fib Wasm");
    std::vector<WasmValue> fib_out;
    const std::array<WasmValue, 1> fib_arg{WasmValue::MakeI32(10)};
    Check(fib_vm.CallExport("fib", fib_arg, fib_out) == ErrorCode::SUCCESS &&
              fib_out.size() == 1u && fib_out[0].AsI32() == 55,
          "P2-Wasm: Compiled Wasm loop executes fib(10) == 55 inside WasmSandboxHost");

    // 3. Full FFI + Data segments + Policy check + WorldRuntime patch commit + Trap Rollback.
    WasmBinaryBuilder builder;
    builder.SetMemory(1u, kMaxWasmPagesAllowed, true, "memory");
    const uint32_t imp_tick = builder.AddImportFunc("worldloom", "host_get_world_tick", {}, {WasmValType::I64});
    const uint32_t imp_pos = builder.AddImportFunc(
        "worldloom", "host_get_transform", {WasmValType::I64, WasmValType::I32}, {WasmValType::I32});
    const uint32_t imp_real = builder.AddImportFunc(
        "worldloom", "host_emit_real_patch",
        {WasmValType::I64, WasmValType::I32, WasmValType::I32, WasmValType::F64}, {WasmValType::I32});
    const uint32_t imp_field = builder.AddImportFunc(
        "worldloom", "host_emit_field_patch",
        {WasmValType::I64, WasmValType::I32, WasmValType::I32, WasmValType::I64}, {WasmValType::I32});
    const uint32_t imp_check = builder.AddImportFunc(
        "worldloom", "host_check_call",
        {WasmValType::I32, WasmValType::I32, WasmValType::I32, WasmValType::I32}, {WasmValType::I32});
    const uint32_t imp_cand = builder.AddImportFunc(
        "worldloom", "host_emit_candidate_json",
        {WasmValType::I32, WasmValType::I32}, {WasmValType::I32});

    auto add_str = [&](uint32_t off, std::string_view s) {
        builder.AddDataSegment(off, std::vector<uint8_t>(s.begin(), s.end()));
    };
    add_str(0x100u, "file_read");       // len 9
    add_str(0x120u, "F/weights.bin");   // len 13
    add_str(0x140u, "etc/passwd");      // len 10
    add_str(0x180u, "{\"step\":77}");   // len 11

    // worldloom_step(tick: i64) -> i32
    std::vector<uint8_t> step_code;
    // host_check_call("file_read", "F/weights.bin") -> drop
    step_code.push_back(0x41u); AppendLEB32S(step_code, 0x100);
    step_code.push_back(0x41u); AppendLEB32S(step_code, 9);
    step_code.push_back(0x41u); AppendLEB32S(step_code, 0x120);
    step_code.push_back(0x41u); AppendLEB32S(step_code, 13);
    step_code.push_back(0x10u); AppendLEB32U(step_code, imp_check);
    step_code.push_back(0x1Au);
    // host_get_transform(100, 0x200) -> drop
    step_code.push_back(0x42u); AppendLEB64S(step_code, 100);
    step_code.push_back(0x41u); AppendLEB32S(step_code, 0x200);
    step_code.push_back(0x10u); AppendLEB32U(step_code, imp_pos);
    step_code.push_back(0x1Au);
    // host_emit_real_patch(100, 1, ADD=1, f64.load(0x200) + 2.5) -> drop
    step_code.push_back(0x42u); AppendLEB64S(step_code, 100);
    step_code.push_back(0x41u); AppendLEB32S(step_code, 1);
    step_code.push_back(0x41u); AppendLEB32S(step_code, static_cast<int32_t>(WorldPatchOp::ADD));
    step_code.push_back(0x41u); AppendLEB32S(step_code, 0x200);
    step_code.push_back(0x2Bu); AppendLEB32U(step_code, 3u); AppendLEB32U(step_code, 0u); // f64.load align=8 off=0
    step_code.push_back(0x44u); AppendF64(step_code, 2.5);
    step_code.push_back(0xA0u); // f64.add
    step_code.push_back(0x10u); AppendLEB32U(step_code, imp_real);
    step_code.push_back(0x1Au);
    // host_emit_field_patch(100, 2, SET=0, host_get_world_tick()) -> drop
    step_code.push_back(0x42u); AppendLEB64S(step_code, 100);
    step_code.push_back(0x41u); AppendLEB32S(step_code, 2);
    step_code.push_back(0x41u); AppendLEB32S(step_code, static_cast<int32_t>(WorldPatchOp::SET));
    step_code.push_back(0x10u); AppendLEB32U(step_code, imp_tick);
    step_code.push_back(0x10u); AppendLEB32U(step_code, imp_field);
    step_code.push_back(0x1Au);
    // host_emit_candidate_json(0x180, 11) -> drop
    step_code.push_back(0x41u); AppendLEB32S(step_code, 0x180);
    step_code.push_back(0x41u); AppendLEB32S(step_code, 11);
    step_code.push_back(0x10u); AppendLEB32U(step_code, imp_cand);
    step_code.push_back(0x1Au);
    // return 0
    step_code.push_back(0x41u); AppendLEB32S(step_code, 0);
    step_code.push_back(0x0Bu);
    static_cast<void>(builder.AddFunction({WasmValType::I64}, {WasmValType::I32}, {}, step_code, "worldloom_step"));

    // Function: oob_after_stage() -> () : emits candidate & patch BEFORE OOB load!
    std::vector<uint8_t> oob_code;
    oob_code.push_back(0x41u); AppendLEB32S(oob_code, 0x180);
    oob_code.push_back(0x41u); AppendLEB32S(oob_code, 11);
    oob_code.push_back(0x10u); AppendLEB32U(oob_code, imp_cand);
    oob_code.push_back(0x1Au);
    oob_code.push_back(0x42u); AppendLEB64S(oob_code, 100);
    oob_code.push_back(0x41u); AppendLEB32S(oob_code, 2);
    oob_code.push_back(0x41u); AppendLEB32S(oob_code, static_cast<int32_t>(WorldPatchOp::SET));
    oob_code.push_back(0x42u); AppendLEB64S(oob_code, 999);
    oob_code.push_back(0x10u); AppendLEB32U(oob_code, imp_field);
    oob_code.push_back(0x1Au);
    oob_code.push_back(0x41u); AppendLEB32S(oob_code, 0x02000000);
    oob_code.push_back(0x28u); AppendLEB32U(oob_code, 2u); AppendLEB32U(oob_code, 0u); // OOB i32.load
    oob_code.push_back(0x1Au);
    oob_code.push_back(0x0Bu);
    static_cast<void>(builder.AddFunction({}, {}, {}, oob_code, "oob_after_stage"));

    // Function: unauth_call() -> () : attempts forbidden file_read("etc/passwd")
    std::vector<uint8_t> unauth_code;
    unauth_code.push_back(0x41u); AppendLEB32S(unauth_code, 0x100);
    unauth_code.push_back(0x41u); AppendLEB32S(unauth_code, 9);
    unauth_code.push_back(0x41u); AppendLEB32S(unauth_code, 0x140);
    unauth_code.push_back(0x41u); AppendLEB32S(unauth_code, 10);
    unauth_code.push_back(0x10u); AppendLEB32U(unauth_code, imp_check);
    unauth_code.push_back(0x1Au);
    unauth_code.push_back(0x0Bu);
    static_cast<void>(builder.AddFunction({}, {}, {}, unauth_code, "unauth_call"));

    // Function: div_zero() -> i32
    std::vector<uint8_t> div0_code;
    div0_code.push_back(0x41u); AppendLEB32S(div0_code, 10);
    div0_code.push_back(0x41u); AppendLEB32S(div0_code, 0);
    div0_code.push_back(0x6Du); // i32.div_s
    div0_code.push_back(0x0Bu);
    static_cast<void>(builder.AddFunction({}, {WasmValType::I32}, {}, div0_code, "div_zero"));

    // Function: inf_loop() -> ()
    std::vector<uint8_t> loop_code;
    loop_code.push_back(0x03u); loop_code.push_back(0x40u); // loop
    loop_code.push_back(0x0Cu); AppendLEB32U(loop_code, 0u); // br 0
    loop_code.push_back(0x0Bu);
    loop_code.push_back(0x0Bu);
    static_cast<void>(builder.AddFunction({}, {}, {}, loop_code, "inf_loop"));

    // Function: try_grow(delta: i32) -> i32
    std::vector<uint8_t> grow_code{0x20u, 0x00u, 0x40u, 0x00u, 0x0Bu};
    static_cast<void>(builder.AddFunction({WasmValType::I32}, {WasmValType::I32}, {}, grow_code, "try_grow"));

    const std::vector<uint8_t> ffi_wasm = builder.Build();

    ModelExecutionService exec("worldloom.local");
    ExecutionBindingDeclaration decl;
    decl.binding_ref = CommonVersionRef{CommonResourceRef{"worldloom.local", "execution_binding", "wasm-vm"}, "1", "h1"};
    decl.model_ref = CommonVersionRef{CommonResourceRef{"worldloom.local", "model", "m-vm"}, "1", "h2"};
    decl.artifact_content_id = "h2";
    decl.profile_kind = ExecutionProfileKind::WASM_SANDBOX;
    decl.provides_controlled_memory = true;
    decl.allowed_runtime_files = {"F/weights.bin"};
    decl.max_memory_bytes = 2ULL * kWasmPageSizeBytes; // 2 pages cap
    exec.RegisterExecutionBinding(decl);

    WorldRuntime rt(WorldAddress{200, 1});
    const PersistentIdentity e100{100};
    Require(rt.CreateEntity(e100, {{1u, PropertyValue(1.0)}, {2u, PropertyValue(u64{0})}}).Succeeded(), "rt e100");
    RuntimeSnapshotProvider snap_provider;
    snap_provider.SetEntityPosition(e100, 10.0, 20.0, 30.0);

    WasmSandboxInstance sb(20u, 0x1122u, 1u, 10'000ULL);
    WorldPatchBatch patches;
    std::vector<WasmValue> results;
    const std::array<WasmValue, 1> step_args{WasmValue::MakeI64(42)};
    const WasmExecutionReport step_rep = exec.ExecuteWasmBytecode(
        decl.binding_ref, sb, ffi_wasm, "worldloom_step", step_args, &results, &patches, &snap_provider, 42u);
    Require(step_rep.completed && !step_rep.trapped && patches.Size() == 2u, "Wasm step completed with 2 FFI patches");
    Require(patches.ApplyToRuntime(rt, RuleId{7}, e100).Succeeded(), "apply Wasm patches to WorldRuntime");
    const auto s1 = rt.Snapshot();
    const double f1 = std::get<double>(s1.ReadField(e100, 1u)->StorageValue());
    const u64 f2 = std::get<u64>(s1.ReadField(e100, 2u)->StorageValue());
    Check(std::abs(f1 - 13.5) < 1e-9 && f2 == 42u &&
              step_rep.candidate.has_value(),
          "P2-Wasm: ExecuteWasmBytecode reads transform via FFI and commits patches into WorldRuntime");

    // Trap 1: OOB read after staged candidate & patch discards all staged output cleanly.
    WorldPatchBatch rollback_patches;
    const WasmExecutionReport oob_rep = exec.ExecuteWasmBytecode(
        decl.binding_ref, sb, ffi_wasm, "oob_after_stage", {}, nullptr, &rollback_patches);
    Check(oob_rep.trapped && oob_rep.partial_output_discarded && rollback_patches.Empty() &&
              !oob_rep.candidate && sb.State() == ModRuntimeState::STATE_PAUSED,
          "P2-Wasm: OOB memory trap discards staged patches & candidate");

    // Trap 2: Unauthorized host file_read traps with WL_AUTH_DENIED host_error.
    sb.Resume();
    const WasmExecutionReport unauth_rep = exec.ExecuteWasmBytecode(
        decl.binding_ref, sb, ffi_wasm, "unauth_call", {}, nullptr, &rollback_patches);
    Check(unauth_rep.trapped && unauth_rep.host_error.has_value() &&
              unauth_rep.host_error->code == ServiceErrorCode::WL_AUTH_DENIED,
          "P2-Wasm: Unauthorized host import trapped with WL_AUTH_DENIED");

    // Trap 3: Div-by-zero triggers 3rd consecutive trap -> STATE_DISABLED_TRAP.
    sb.Resume();
    const WasmExecutionReport div_rep = exec.ExecuteWasmBytecode(
        decl.binding_ref, sb, ffi_wasm, "div_zero");
    Check(div_rep.trapped && sb.State() == ModRuntimeState::STATE_DISABLED_TRAP,
          "P2-Wasm: Consecutive 3 traps isolate sandbox to STATE_DISABLED_TRAP");

    // Fresh sandbox: max_memory_bytes = 2 pages cap enforced, plus fuel-exhausted infinite loop.
    WasmSandboxInstance mem_sb(21u, 0x3344u, 1u, 500ULL);
    std::vector<WasmValue> grow1, grow2;
    const std::array<WasmValue, 1> g_arg{WasmValue::MakeI32(1)};
    const auto g1_rep = exec.ExecuteWasmBytecode(decl.binding_ref, mem_sb, ffi_wasm, "try_grow", g_arg, &grow1);
    const auto g2_rep = exec.ExecuteWasmBytecode(decl.binding_ref, mem_sb, ffi_wasm, "try_grow", g_arg, &grow2);
    Check(g1_rep.completed && !grow1.empty() && grow1[0].AsI32() == 1 &&
              g2_rep.completed && !grow2.empty() && grow2[0].AsI32() == -1 &&
              mem_sb.GetMemory().AllocatedPages() == 2u,
          "P2-Wasm: memory.grow respects ExecutionBindingDeclaration::max_memory_bytes");

    const auto inf_rep = exec.ExecuteWasmBytecode(decl.binding_ref, mem_sb, ffi_wasm, "inf_loop");
    Check(inf_rep.trapped && inf_rep.trap_code == ErrorCode::ERR_WASM_FUEL_EXHAUSTED &&
              inf_rep.fuel_consumed == 500ULL,
          "P2-Wasm: Infinite Wasm loop terminates deterministically on fuel budget");

    // Also verify WasmDriverAdapter works inside WorldCapabilityRouter!
    auto parsed_ffi_mod = std::make_shared<WasmBytecodeModule>();
    Require(WasmBytecodeModule::Decode(ffi_wasm, *parsed_ffi_mod), "decode ffi mod for router");
    WorldCapabilityRouter router;
    auto adapter = std::make_shared<WasmDriverAdapter>(parsed_ffi_mod, 55u, 100'000ULL, &snap_provider);
    // Note: without host file binding on WasmDriverAdapter, test pure fib module in WasmDriverAdapter or pure patch Wasm!
    WasmBinaryBuilder drv_b;
    drv_b.SetMemory(1u, 4u);
    const uint32_t d_imp = drv_b.AddImportFunc(
        "worldloom", "host_emit_field_patch",
        {WasmValType::I64, WasmValType::I32, WasmValType::I32, WasmValType::I64}, {WasmValType::I32});
    std::vector<uint8_t> dcode;
    dcode.push_back(0x42u); AppendLEB64S(dcode, 100);
    dcode.push_back(0x41u); AppendLEB32S(dcode, 2);
    dcode.push_back(0x41u); AppendLEB32S(dcode, static_cast<int32_t>(WorldPatchOp::SET));
    dcode.push_back(0x20u); dcode.push_back(0x00u); // tick param (i64)
    dcode.push_back(0x10u); AppendLEB32U(dcode, d_imp);
    dcode.push_back(0x1Au);
    dcode.push_back(0x41u); AppendLEB32S(dcode, 0);
    dcode.push_back(0x0Bu);
    static_cast<void>(drv_b.AddFunction({WasmValType::I64}, {WasmValType::I32}, {}, dcode, "worldloom_step"));
    auto drv_mod = std::make_shared<WasmBytecodeModule>();
    Require(WasmBytecodeModule::Decode(drv_b.Build(), *drv_mod), "decode pure driver wasm");
    auto pure_adapter = std::make_shared<WasmDriverAdapter>(drv_mod, 56u, 50'000ULL);
    Require(pure_adapter->Initialize(WorldDriverInitParams{std::string(CapabilityKeys::kPhysicsCcd), 100u, {}}) == ErrorCode::SUCCESS, "init WasmDriverAdapter");
    Require(router.RegisterDriver(std::string(CapabilityKeys::kPhysicsCcd), pure_adapter, 100u) == ErrorCode::SUCCESS, "register WasmDriverAdapter");
    WorldDriverContext dctx{};
    dctx.execution_tick = 123u;
    WorldPatchBatch drv_patches;
    Require(router.DispatchCapability(CapabilityKeys::kPhysicsCcd, dctx, drv_patches) == ErrorCode::SUCCESS, "dispatch WasmDriverAdapter");
    Check(drv_patches.Size() == 1u &&
              std::get<u64>(drv_patches.Patches()[0].value.StorageValue()) == 123u,
          "P2-Wasm: WasmDriverAdapter executes via WorldCapabilityRouter and emits WorldFieldPatch");
}

void TestProcessWorkerSubprocessIpc(const std::string& self_exe) {
    ModelExecutionService exec("worldloom.local");
    const CommonPrincipalRef actor{"worldloom.local", "worker-admin"};
    CommonScope scope;
    scope.project = CommonResourceRef{"worldloom.local", "project", "P-IPC"};
    scope.world = CommonResourceRef{"worldloom.local", "world", "W-IPC"};
    scope.instance = CommonResourceRef{"worldloom.local", "instance", "I-IPC"};
    exec.Authorization().GrantPermission(actor, "model_task:execute", scope);

    ExecutionBindingDeclaration wdecl;
    wdecl.binding_ref = CommonVersionRef{CommonResourceRef{"worldloom.local", "execution_binding", "proc-w"}, "1", "pw1"};
    wdecl.model_ref = CommonVersionRef{CommonResourceRef{"worldloom.local", "model", "proc-m"}, "1", "pm1"};
    wdecl.artifact_content_id = "pm1";
    wdecl.profile_kind = ExecutionProfileKind::WORKER_PROCESS;
    wdecl.provides_process_fault_isolation = true;
    wdecl.provides_exit_detection_and_recovery = true;
    wdecl.timeout_ms = 2000ULL;
    exec.RegisterExecutionBinding(wdecl);

    auto make_ctx = [&](std::string bk) {
        CommonRequestContext c;
        c.scope = scope;
        c.service_profile = CommonVersionRef{CommonResourceRef{"worldloom.local", "service_profile", "p"}, "1", "h"};
        c.purpose = "p2_ipc_test";
        c.business_key = std::move(bk);
        return c;
    };

    // Case A: Real child process execution (including Wasm-inside-worker evaluation).
    const auto fib_res = ExtensionWasmCompiler::CompileToWasm(
        "int fib(int n) { if (n <= 1) return n; int a = 0; int b = 1; int k = 2; "
        "while (k <= n) { int c = a + b; a = b; b = c; k = k + 1; } return b; }");
    Require(fib_res.ok, "compile wasm for worker");
    const Value req_wasm = common_detail::MakeObject(Value::Object{
        {"op", Value{"wasm_eval"}},
        {"wasm_hex", Value{ext_detail::EncodeHexBytes(fib_res.wasm_bytes)}},
        {"x", Value{"12"}},
    });
    const auto rec_ok = exec.ExecuteWorkerTaskLive(
        wdecl.binding_ref, self_exe, {"--wl-p2-worker"}, "", actor, make_ctx("bk-ok"), req_wasm);
    Check(rec_ok.state == WorkerTaskState::COMPLETED &&
              rec_ok.commit_count == 1u &&
              rec_ok.reassignment_count == 0u &&
              rec_ok.worker_instance_id.starts_with("pid-") &&
              rec_ok.output.has_value() && rec_ok.output->value == Value("144"),
          "P2-IPC: OS worker child process speaks WLW1 pipe protocol and returns fib(12) == 144");

    const Value req_hang = common_detail::MakeObject(Value::Object{
        {"op", Value{"eval"}},
        {"simulate_hang", Value{true}},
    });
    const auto t0 = std::chrono::steady_clock::now();
    const auto rec_hang = exec.ExecuteWorkerTaskLive(
        wdecl.binding_ref, self_exe, {"--wl-p2-worker"}, "", actor, make_ctx("bk-hang"), req_hang, 0u, 150ULL);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    Check(rec_hang.state == WorkerTaskState::FAILED && elapsed_ms < 2500,
          "P2-IPC: Hung worker is terminated within timeout_ms");

}

void TestNativeCompilerToolchainHotSwapAndWorkbench() {
    HostCxxToolchainInfo tc;
    std::string tc_diag;
    Require(NativeExtensionCompiler::DetectHostCxxToolchain(tc, &tc_diag),
            "P2-Toolchain: Host C++20 compiler toolchain detected");

    const auto tool_dir = MakeTempDir("toolchain");

    // 1. Real compiler rejects invalid C++ and returns real compiler diagnostics.
    const auto bad_compile = NativeExtensionCompiler::CompileSharedLibrary(
        "int broken( { return ;; }", tool_dir.string(), "bad-mod");
    Check(!bad_compile.ok && !bad_compile.diagnostics.empty(),
          "P2-Toolchain: Invalid C++ produces real compiler failure diagnostic");

    // 2. Compile V1 & V2 native shared drivers, test hot-swap with InFlightDriverLease on live WorldRuntime!
    const auto v1_art = NativeExtensionCompiler::CompileSharedLibrary(R"(
        WORLDLOOM_EXT_API std::int64_t worldloom_ext_query_i64(std::int64_t t, std::int64_t) {
            return (t + 1) % 4;
        }
        WORLDLOOM_EXT_API std::int32_t worldloom_ext_step(
            std::uint64_t tick, WorldLoomExtPatchC* out, std::uint32_t max_p, std::uint32_t* out_n
        ) {
            if (!out || max_p == 0 || !out_n) return -1;
            out[0] = WorldLoomExtPatchC{1ULL, 1u, 2u /*ADD*/, 0.0, 5ULL + tick, 0u};
            *out_n = 1u;
            return 0;
        }
    )", tool_dir.string(), "drv-shared-v1");
    Require(v1_art.ok, "compile V1 shared library");

    const auto v2_art = NativeExtensionCompiler::CompileSharedLibrary(R"(
        WORLDLOOM_EXT_API std::int64_t worldloom_ext_query_i64(std::int64_t t, std::int64_t) {
            return (t + 2) % 4;
        }
        WORLDLOOM_EXT_API std::int32_t worldloom_ext_step(
            std::uint64_t tick, WorldLoomExtPatchC* out, std::uint32_t max_p, std::uint32_t* out_n
        ) {
            if (!out || max_p == 0 || !out_n) return -1;
            out[0] = WorldLoomExtPatchC{1ULL, 1u, 2u /*ADD*/, 0.0, 20ULL + tick, 0u};
            *out_n = 1u;
            return 0;
        }
    )", tool_dir.string(), "drv-shared-v2");
    Require(v2_art.ok && v1_art.content_id != v2_art.content_id, "compile V2 shared library");

    {
        auto lib_v1 = std::make_shared<DynamicLibraryHandle>();
        Require(lib_v1->Open(v1_art.output_path), "load V1 DLL/SO");
        auto lib_v2 = std::make_shared<DynamicLibraryHandle>();
        Require(lib_v2->Open(v2_art.output_path), "load V2 DLL/SO");

        ModelExecutionService hot_exec("worldloom.local");
        const CommonVersionRef mv1{CommonResourceRef{"worldloom.local", "model", "native-step"}, "1", v1_art.content_id};
        const CommonVersionRef mv2{CommonResourceRef{"worldloom.local", "model", "native-step"}, "2", v2_art.content_id};
        const WorldDriverInitParams dip{"sim.native_ext", 100u, {}};
        Require(hot_exec.RegisterOrHotSwapDriver(
            std::make_unique<NativeSharedDriver>(lib_v1, "NativeV1"), dip, mv1), "install V1 native driver");
        auto lease_v1 = hot_exec.AcquireInFlightLease(
            CommonResourceRef{"worldloom.local", "op", "lease-1"}, 1u, "r1");
        Require(hot_exec.RegisterOrHotSwapDriver(
            std::make_unique<NativeSharedDriver>(lib_v2, "NativeV2"), dip, mv2), "hot-swap to V2 native driver");

        WorldRuntime rta(WorldAddress{210, 1});
        WorldRuntime rtb(WorldAddress{211, 1});
        Require(rta.CreateEntity(PersistentIdentity{1}, {{1u, PropertyValue(u64{10})}}).Succeeded(), "rta e1");
        Require(rtb.CreateEntity(PersistentIdentity{1}, {{1u, PropertyValue(u64{10})}}).Succeeded(), "rtb e1");

        WorldDriverContext dctx{};
        dctx.execution_tick = 2u;
        WorldPatchBatch b1, b2;
        Require(lease_v1.ExecuteStep(dctx, b1) == ErrorCode::SUCCESS, "execute lease V1");
        Require(hot_exec.GetActiveDriverBorrowed()->Step(dctx, b2) == ErrorCode::SUCCESS, "execute active V2");
        Require(b1.ApplyToRuntime(rta, RuleId{1}, PersistentIdentity{1}).Succeeded(), "apply V1 patch");
        Require(b2.ApplyToRuntime(rtb, RuleId{2}, PersistentIdentity{1}).Succeeded(), "apply V2 patch");
        Check(std::get<u64>(rta.Snapshot().ReadField(PersistentIdentity{1}, 1u)->StorageValue()) == 17u &&
                  std::get<u64>(rtb.Snapshot().ReadField(PersistentIdentity{1}, 1u)->StorageValue()) == 32u,
              "P2-Toolchain: Hot-swap keeps V1 InFlightDriverLease isolated while V2 serves new steps");
        lease_v1.Release();

        // Register compiled native library as formal DefinitionCatalog NativeModelProvider!
        const ResourceRef imp_r{"worldloom.local", "artifact", "native-dll"};
        const ResourceRef sch_r{"worldloom.local", "schema", "native-params"};
        const ResourceRef cap_r{"worldloom.local", "capability", "query.native_phase"};
        DefinitionCatalog cat2;
        auto reg_art = [&](ResourceRef r, std::string payload) {
            std::vector<u8> bytes(payload.begin(), payload.end());
            VersionRef ref{r, "1", definition_detail::Digest(bytes)};
            Require(cat2.RegisterArtifact(ref, bytes, cat2.Snapshot().Revision(), {}, nullptr) == DefinitionError::NONE, "reg cat art");
            return ref;
        };
        const VersionRef imp_v = reg_art(imp_r, "dll-impl");
        const VersionRef sch_v = reg_art(sch_r, "schema-json");
        const VersionRef cap_v = reg_art(cap_r, "cap-doc");
        NativeModelDescriptor ndesc;
        ndesc.contract.key = {"native_phase", 1u};
        ndesc.contract.profile = WorldRuntimeProfile::RELATIONS;
        ndesc.contract.rule_sources[10u] = {"native.phase", 1u, 99ULL};
        ndesc.implementation = imp_v;
        ndesc.parameter_schema = sch_v;
        ndesc.fields = {{{"Agent", "phase"}, PropertyValueKind::SIGNED_INTEGER, "ticks"}};
        ndesc.capabilities = {{cap_v, 10u, ""}};
        auto qfn = lib_v2->GetSymbol<ExtQueryI64Fn>("worldloom_ext_query_i64");
        Require(qfn != nullptr, "symbol worldloom_ext_query_i64");
        NativeModelProvider provider = BuildNativeModelProviderFromQuery(
            ResourceRef{"worldloom.local", "model", "native_phase"},
            ndesc,
            [qfn](int64_t a, int64_t b) { return qfn(a, b); });
        VersionRef mref_out;
        Require(RegisterNativeModelArtifact(cat2, provider, cat2.Snapshot().Revision(), mref_out) == DefinitionError::NONE,
                "P2-Toolchain: RegisterNativeModelArtifact accepts compiled NativeModelProvider");
        WorldModelDefinition wdef;
        std::string idiag;
        const std::vector<NativeFieldBinding> field_bindings{
            NativeFieldBinding{{"Agent", "phase"}, 1u, PropertyValueKind::SIGNED_INTEGER}};
        const auto inst_rc = provider.instantiate(Value(), field_bindings, wdef, &idiag);
        Check(inst_rc == ErrorCode::SUCCESS && wdef.bind != nullptr,
              "P2-Toolchain: NativeModelProvider instantiates WorldModelDefinition rules from compiled DLL");
    }

    // 3. Compile worker executable via NativeExtensionCompiler and invoke over WLW1 pipe!
    const auto wexe_art = NativeExtensionCompiler::CompileWorkerExecutable(R"(
        WORLDLOOM_EXT_API std::int64_t worldloom_ext_query_i64(std::int64_t t, std::int64_t) {
            return t * 7 + 3;
        }
    )", tool_dir.string(), "worker-mul7");
    Require(wexe_art.ok, "compile worker executable");
    {
        ProcessWorkerSandboxHost whost;
        Require(whost.Start(wexe_art.output_path, {}), "start compiled worker executable");
        Value wresp;
        Require(whost.SendRequestWithTimeout(
            common_detail::MakeObject(Value::Object{{"op", Value{"query"}}, {"x", Value{"5"}}}),
            wresp, 5000ULL), "query compiled worker exe");
        const Value* rval = Member(wresp, "result");
        Check(rval != nullptr && *rval == Value(Decimal{"38e0"}),
              "P2-Toolchain: Compiled worker executable computes (5*7+3 == 38) over WLW1 pipe");
        whost.Stop();
    }

    // 4. Full AgentExtensionWorkbench end-to-end custom Wasm & native_cxx extension flows + cold reload!
    auto wb_dir = MakeTempDir("wb_ext");
    {
        AuthoringWorkbenchService wb("worldloom.local");
        ModelExecutionService exec(wb.Authorization(), wb.Operations(), wb.Budgets(), "worldloom.local");
        AgentExtensionWorkbench ext(wb, exec);
        ext.SetArtifactOutputDirectory(tool_dir.string());

        const CommonPrincipalRef author{"worldloom.local", "author"};
        const CommonScope scope{
            CommonResourceRef{"worldloom.local", "project", "P-EXT"},
            CommonResourceRef{"worldloom.local", "world", "W-EXT"},
            CommonResourceRef{"worldloom.local", "instance", "I-EXT"},
            std::nullopt, std::nullopt};
        const CommonScope wild{scope.project, std::nullopt, std::nullopt, std::nullopt, std::nullopt};
        for (const char* act : {
                 "capability:list", "definition:compile", "definition:register", "definition:read",
                 "draft:create", "draft:edit", "draft:read", "draft:validate",
                 "world:preview", "world:publish", "world:create", "world:query", "world:action",
                 "extension:develop", "extension:build", "extension:test", "model:register",
                 "operation:deliver", "operation:read"}) {
            wb.Authorization().GrantPermission(author, act, wild);
        }

        auto mk = [&](std::string bk, Value inp) {
            CommonRequestContext ctx;
            ctx.scope = scope;
            ctx.service_profile = wb.ScalarProfileRef();
            ctx.purpose = "p2_ext_wb";
            ctx.business_key = std::move(bk);
            return Value(Value::Object{
                {"contract_version", Value("1")},
                {"context", ctx.ToValue()},
                {"input", std::move(inp)},
            });
        };

        // The Wasm and native implementations have distinct contracts for the same capability.
        const auto ce_wasm = ext.InvokeToolValue("worldloom_create_extension", mk("ce-w", Value(Value::Object{
            {"extension_level", Value("L3_MODEL")},
            {"capability_id", Value("query.schedule.index")},
        })), author);
        Require(ce_wasm.Succeeded(), "create wasm ext");
        ExtensionTaskRecord rec_w;
        Require(ExtensionTaskRecord::FromValue(ce_wasm.data->value, rec_w), "parse rec_w");
        Require(ext.InvokeToolValue("worldloom_update_extension", mk("ue-w", Value(Value::Object{
            {"extension_task", rec_w.task_ref.ToValue()},
            {"source_code", Value("int index(int t) { return (t + 2) % 4; }")},
        })), author).Succeeded(), "update custom wasm source");
        const auto be_wasm = ext.InvokeToolValue("worldloom_build_extension", mk("be-w", Value(Value::Object{
            {"extension_task", rec_w.task_ref.ToValue()},
        })), author);
        Require(be_wasm.Succeeded(), "build custom wasm");
        ExtensionTaskRecord built_w;
        Require(ExtensionTaskRecord::FromValue(be_wasm.data->value, built_w) &&
                    built_w.artifact_format == "wasm" && !built_w.compiled_wasm_hex.empty(),
                "P2-Workbench: Built Wasm extension stores compiled .wasm bytecode");
        Require(ext.InvokeToolValue("worldloom_test_extension", mk("te-w", Value(Value::Object{
            {"extension_task", rec_w.task_ref.ToValue()},
            {"tests", Value(Value::Array{Value(Value::Object{
                {"args", Value(Value::Array{Value("2")})}, {"expected", Value("0")}})})},
        })), author).Succeeded(), "test custom wasm");
        Require(ext.InvokeToolValue("worldloom_register_model", mk("rm-w", Value(Value::Object{
            {"extension_task", rec_w.task_ref.ToValue()},
            {"artifact", built_w.built_artifact_ref->ToValue()},
            {"capability_id", Value("query.schedule.index")},
        })), author).Succeeded(), "register custom wasm");

        std::int64_t p_at_2 = -1;
        Check(ext.EvaluateRegisteredCapabilityI64("query.schedule.index", 2, p_at_2) && p_at_2 == 0,
              "P2-Workbench: Custom compiled Wasm evaluates (2+2)%4 == 0");

        // Publish a native implementation using the scalar query ABI.
        const auto ce_nat = ext.InvokeToolValue("worldloom_create_extension", mk("ce-n", Value(Value::Object{
            {"extension_level", Value("L3_MODEL")},
            {"capability_id", Value("query.schedule.index")},
            {"toolchain", Value("native_cxx")},
            {"target_platform", Value("native_shared")},
        })), author);
        Require(ce_nat.Succeeded(), "create native_cxx ext");
        ExtensionTaskRecord rec_n;
        Require(ExtensionTaskRecord::FromValue(ce_nat.data->value, rec_n), "parse rec_n");
        Require(ext.InvokeToolValue("worldloom_update_extension", mk("ue-n", Value(Value::Object{
            {"extension_task", rec_n.task_ref.ToValue()},
            {"source_code", Value("WORLDLOOM_EXT_API std::int64_t worldloom_ext_query_i64(std::int64_t t, std::int64_t) { return (t + 3) % 4; }")},
        })), author).Succeeded(), "update native_cxx source");
        const auto be_nat = ext.InvokeToolValue("worldloom_build_extension", mk("be-n", Value(Value::Object{
            {"extension_task", rec_n.task_ref.ToValue()},
        })), author);
        Require(be_nat.Succeeded(), "build native_cxx");
        ExtensionTaskRecord built_n;
        Require(ExtensionTaskRecord::FromValue(be_nat.data->value, built_n) &&
                    built_n.artifact_format == "native_shared" && !built_n.compiled_binary_path.empty(),
                "P2-Workbench: native_cxx compiles real shared DLL");
        Require(ext.InvokeToolValue("worldloom_test_extension", mk("te-n", Value(Value::Object{
            {"extension_task", rec_n.task_ref.ToValue()},
            {"tests", Value(Value::Array{
                Value(Value::Object{{"args", Value(Value::Array{Value("0")})}, {"expected", Value("3")}}),
                Value(Value::Object{{"args", Value(Value::Array{Value("1")})}, {"expected", Value("0")}})})},
        })), author).Succeeded(), "test native_cxx");
        Require(ext.InvokeToolValue("worldloom_register_model", mk("rm-n", Value(Value::Object{
            {"extension_task", rec_n.task_ref.ToValue()},
            {"artifact", built_n.built_artifact_ref->ToValue()},
            {"capability_id", Value("query.schedule.index")},
        })), author).Succeeded(), "register native_cxx");

        // Bind the registered capability through the draft and publication path.
        const auto d_r = ext.InvokeToolValue("worldloom_create_world_draft", mk("d0", Value(Value::Object{
            {"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
            {"semantics", wb.ScalarSemanticsRef().ToValue()},
        })), author);
        CommonDraftRecord drec;
        Require(d_r.Succeeded() && CommonDraftRecord::FromValue(d_r.data->value, drec), "drec");
        const auto ed_r = ext.InvokeToolValue("worldloom_edit_world_draft", mk("ed", Value(Value::Object{
            {"draft", drec.draft.ToValue()},
            {"edits", Value(Value::Array{
                CommonTypedValue{wb.SchemaRefFor("TypedValue"), Value(Value::Object{{"key", Value("required_query")}, {"value", Value("query.schedule.index")}})}.ToValue(),
            })},
        })), author);
        CommonDraftEditResult ed;
        Require(ed_r.Succeeded() && CommonDraftEditResult::FromValue(ed_r.data->value, ed), "ed");
        const auto val_r = ext.InvokeToolValue("worldloom_validate_world_draft", mk("val", Value(Value::Object{
            {"draft", ed.draft.draft.ToValue()},
            {"catalog", wb.CatalogSnapshotRef().ToValue()},
            {"semantics", wb.ScalarSemanticsRef().ToValue()},
            {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
        })), author);
        CommonValidationReport vrep;
        Require(val_r.Succeeded() && CommonValidationReport::FromValue(val_r.data->value, vrep) && vrep.outcome == "satisfied", "val");
        const auto prev_r = ext.InvokeToolValue("worldloom_preview_world", mk("prev", Value(Value::Object{
            {"draft", ed.draft.draft.ToValue()},
            {"validation", vrep.reference.ToValue()},
            {"recipe", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("n-prev")}.ToValue()},
            {"inputs", Value(Value::Array{})},
            {"queries", Value(Value::Array{})},
            {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
        })), author);
        CommonPreviewResult prep;
        Require(prev_r.Succeeded() && CommonPreviewResult::FromValue(prev_r.data->value, prep), "prev");
        const auto pub_r = ext.InvokeToolValue("worldloom_publish_world", mk("pub", Value(Value::Object{
            {"draft", ed.draft.draft.ToValue()},
            {"validation", vrep.reference.ToValue()},
            {"preview", prep.reference.ToValue()},
            {"dependencies", Value(Value::Array{})},
        })), author);
        CommonWorldReleaseRecord rel;
        Require(pub_r.Succeeded() && CommonWorldReleaseRecord::FromValue(pub_r.data->value, rel), "pub");
        const auto cw_r = ext.InvokeToolValue("worldloom_create_world", mk("cw", Value(Value::Object{
            {"release", rel.reference.ToValue()},
            {"initial", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value(Value::Object{{"initial_time", Value("0")}})}.ToValue()},
            {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
        })), author);
        CommonInstanceResult inst;
        Require(cw_r.Succeeded() && CommonInstanceResult::FromValue(cw_r.data->value, inst), "cw");

        const auto opening = ext.GetExtensionWorldSnapshot(inst.world);
        std::int64_t index{};
        Check(opening && ext.EvaluateRegisteredCapabilityI64("query.schedule.index", opening->time, index) &&
              index == 3 && opening == wb.GetWorldKernelSnapshot(inst.world),
              "P2-Workbench: Native query at the initial world time yields index 3");

        Require(ext.SaveToDirectory(wb_dir.string()), "save workbench");
        AuthoringWorkbenchService wb2("worldloom.local");
        ModelExecutionService exec2(wb2.Authorization(), wb2.Operations(), wb2.Budgets(), "worldloom.local");
        AgentExtensionWorkbench ext2(wb2, exec2);
        ext2.SetArtifactOutputDirectory(tool_dir.string());
        Require(ext2.LoadFromDirectory(wb_dir.string()), "reload workbench");
        wb2.WithWorldKernelRuntime(inst.world, [](WorldRuntime& runtime) { (void)runtime.AdvanceTime(1); });
        const auto resumed = ext2.GetExtensionWorldSnapshot(inst.world);
        Check(resumed && resumed->time == 1 && ext2.GetLoadedNativeLibrary("query.schedule.index") != nullptr &&
              ext2.EvaluateRegisteredCapabilityI64("query.schedule.index", resumed->time, index) && index == 0,
              "P2-Workbench: Cold reload uses the native artifact at the advanced world time");
    }

    RemoveTempDir(wb_dir);
    RemoveTempDir(tool_dir);
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string_view(argv[1]) == "--wl-p2-worker") {
        return RunTestWorkerMode();
    }
    try {
        TestWasmBytecodeVmAndTransactionalIsolation();
        TestProcessWorkerSubprocessIpc(argv[0]);
        TestNativeCompilerToolchainHotSwapAndWorkbench();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "UNCAUGHT EXCEPTION: %s\n", e.what());
        std::fflush(stderr);
        return 1;
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %u/%u checks\n", g_failures, g_checks);
        return 1;
    }
    std::printf("P2 sandbox and toolchain checks: %u/%u passed\n", g_checks, g_checks);
    return 0;
}
