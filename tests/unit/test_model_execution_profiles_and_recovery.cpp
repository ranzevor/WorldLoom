#include <worldloom/package/model_execution_service.hpp>
#include <worldloom/core/sha256.hpp>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::package;

namespace {

unsigned g_checks = 0;
unsigned g_failures = 0;

void Check(bool ok, const char* msg) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAILURE #%u: %s\n", g_failures, msg);
    }
}

void Require(bool ok, const char* msg) {
    Check(ok, msg);
    if (!ok) {
        std::fprintf(stderr, "ABORTING due to failed requirement: %s\n", msg);
        std::exit(1);
    }
}

class SyntheticDriverModule final : public ::worldloom::driver::IWorldDriver {
public:
    SyntheticDriverModule(
        std::string name,
        bool fail_init,
        std::shared_ptr<bool> shutdown_flag
    ) noexcept
        : name_(std::move(name)), fail_init_(fail_init), shutdown_flag_(std::move(shutdown_flag)) {}

    [[nodiscard]] ::worldloom::core::ErrorCode Initialize(const ::worldloom::driver::WorldDriverInitParams& params) noexcept override {
        if (fail_init_) return ::worldloom::core::ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        cap_key_ = params.capability_key;
        priority_ = params.priority;
        initialized_ = true;
        return ::worldloom::core::ErrorCode::SUCCESS;
    }

    [[nodiscard]] ::worldloom::core::ErrorCode Step(
        const ::worldloom::driver::WorldDriverContext& ctx,
        ::worldloom::driver::WorldPatchBatch& out_patches
    ) noexcept override {
        if (!initialized_) return ::worldloom::core::ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        ++steps_executed_;
        (void)out_patches.PushSet(
            ::worldloom::kernel::PersistentIdentity{1},
            1,
            ::worldloom::kernel::PropertyValue(static_cast<::worldloom::core::u64>(ctx.execution_tick)));
        return ::worldloom::core::ErrorCode::SUCCESS;
    }

    [[nodiscard]] ::worldloom::core::ErrorCode Shutdown() noexcept override {
        initialized_ = false;
        if (shutdown_flag_) *shutdown_flag_ = true;
        return ::worldloom::core::ErrorCode::SUCCESS;
    }

    [[nodiscard]] std::string_view GetCapabilityKey() const noexcept override { return cap_key_; }
    [[nodiscard]] ::worldloom::core::u32 GetPriority() const noexcept override { return priority_; }
    [[nodiscard]] std::string_view GetDriverName() const noexcept override { return name_; }
    [[nodiscard]] int StepsExecuted() const noexcept { return steps_executed_; }

private:
    std::string name_;
    bool fail_init_;
    std::shared_ptr<bool> shutdown_flag_;
    std::string cap_key_{"sim.synthetic"};
    ::worldloom::core::u32 priority_{100};
    bool initialized_{false};
    int steps_executed_{0};
};

CommonVersionRef MakeVer(std::string kind, std::string id, std::string ver) {
    return CommonVersionRef{
        CommonResourceRef{"example", std::move(kind), std::move(id)},
        ver,
        Sha256::HashPrefixedHex(ver + ":" + id)};
}

CommonScope MakeScope() {
    CommonScope s;
    s.project = CommonResourceRef{"example", "project", "P-EXEC"};
    s.world = CommonResourceRef{"example", "world", "W-EXEC"};
    s.instance = CommonResourceRef{"example", "instance", "I-EXEC"};
    return s;
}

CommonRequestContext MakeCtx(const CommonScope& s, std::string bk, std::vector<CommonResourceRef> budgets = {}) {
    CommonRequestContext ctx;
    ctx.scope = s;
    ctx.service_profile = MakeVer("service_profile", "profile-a", "1");
    ctx.purpose = "exec_test";
    ctx.business_key = std::move(bk);
    ctx.budget_refs = std::move(budgets);
    return ctx;
}

void TestExExec01ProcessIsolation() {
    ModelExecutionService exec("example");
    const CommonPrincipalRef actor{"example", "exec-admin"};
    const CommonScope scope = MakeScope();
    exec.Authorization().GrantPermission(actor, "execution:attach", scope);
    exec.Authorization().GrantPermission(actor, "model_task:execute", scope);

    const CommonVersionRef model_ref = MakeVer("model", "physics-solver", "1");
    const CommonResourceRef inst_ref{"example", "instance", "I-EXEC"};

    // Candidate 1: in-process native call only provides readonly input and candidate output.
    ExecutionBindingDeclaration native_decl;
    native_decl.binding_ref = MakeVer("execution_binding", "native-inproc", "1");
    native_decl.model_ref = model_ref;
    native_decl.artifact_content_id = model_ref.content_id;
    native_decl.profile_kind = ExecutionProfileKind::IN_PROCESS_NATIVE;
    native_decl.execution_principal = actor;
    native_decl.provides_readonly_input = true;
    native_decl.provides_candidate_output = true;
    native_decl.provides_process_fault_isolation = false;
    exec.RegisterExecutionBinding(native_decl);

    ExecutionIsolationRequirements reqs;
    reqs.require_readonly_input = true;
    reqs.require_candidate_output = true;
    reqs.require_process_fault_isolation = true;

    const IsolationCheckReport inproc_rep =
        exec.TryAttachBindingToInstance(inst_ref, reqs, native_decl.binding_ref, actor, scope);
    Check(!inproc_rep.compatible &&
              inproc_rep.error.has_value() &&
              inproc_rep.error->code == ServiceErrorCode::WL_CAPABILITY_MISSING &&
              !inproc_rep.missing_guarantees.empty() &&
              inproc_rep.missing_guarantees.front() == "process_fault_isolation" &&
              !exec.GetAttachedInstanceBinding(inst_ref).has_value() &&
              exec.GetExecutionBindingDeclaration(native_decl.binding_ref)->lifecycle_stage ==
                  CatalogModelLifecycleStage::REGISTERED,
          "EX-EXEC-01: In-process binding rejected for missing process fault isolation without advancing stage");

    // Candidate 2: dedicated worker process profile providing isolation, exit detection, result query, and recovery.
    ExecutionBindingDeclaration worker_decl = native_decl;
    worker_decl.binding_ref = MakeVer("execution_binding", "worker-proc", "1");
    worker_decl.profile_kind = ExecutionProfileKind::WORKER_PROCESS;
    worker_decl.adapter_id = "worker.process";
    worker_decl.provides_process_fault_isolation = true;
    worker_decl.provides_exit_detection_and_recovery = true;
    exec.RegisterExecutionBinding(worker_decl);

    const IsolationCheckReport worker_rep =
        exec.TryAttachBindingToInstance(inst_ref, reqs, worker_decl.binding_ref, actor, scope);
    Check(worker_rep.compatible &&
              exec.GetAttachedInstanceBinding(inst_ref) == worker_decl.binding_ref &&
              worker_rep.interface_readonly_scope.starts_with("checked:") &&
              worker_rep.process_fault_isolation_scope.starts_with("checked:"),
          "EX-EXEC-01: Worker process binding passes check & records separate interface and fault scopes");

}

void TestExExec02InitAndHostCallPermissions() {
    ModelExecutionService exec("example");
    const CommonPrincipalRef actor{"example", "ext-host"};
    const CommonPrincipalRef ext_principal{"remote.partner", "svc-runner"};
    const CommonResourceRef ext_permit{"example", "external_permit", "perm-42"};
    const CommonScope scope = MakeScope();
    exec.Authorization().GrantPermission(actor, "execution:initialize", scope);
    exec.Authorization().GrantPermission(actor, "model_task:execute", scope);
    exec.Authorization().GrantPermission(actor, "operation:read", scope);
    exec.Authorization().GrantPermission(actor, "operation:deliver", scope);
    exec.RegisterExternalExecutionPermit(ext_principal, ext_permit);

    const CommonResourceRef budget_ref{"example", "budget", "exec-init-bud"};
    Require(exec.Budgets().CreateRootBudget(budget_ref, scope.project, "credits", 100), "create budget");

    ExecutionBindingDeclaration decl;
    decl.binding_ref = MakeVer("execution_binding", "wasm-sandbox-v1", "1");
    decl.model_ref = MakeVer("model", "eco-sim", "2");
    decl.artifact_content_id = decl.model_ref.content_id;
    decl.profile_kind = ExecutionProfileKind::WASM_SANDBOX;
    decl.adapter_id = "wasm.deterministic";
    decl.execution_principal = actor;
    decl.provides_controlled_memory = true;
    decl.allowed_init_files = {"F/weights.bin", "F/config.json"};
    decl.allowed_runtime_files = {};
    decl.allowed_world_views = {"V/ecosystems"};
    decl.allowed_network_endpoints = {"https://inference.approved.local/eval"};
    decl.allowed_host_tools = {"host_rng_stream"};
    exec.RegisterExecutionBinding(decl);

    // Catalog lookup returns exact registered declaration.
    const auto cat_entry = exec.GetExecutionBindingDeclaration(decl.binding_ref);
    Check(cat_entry.has_value() && cat_entry->allowed_init_files.contains("F/weights.bin") &&
              cat_entry->allowed_world_views.contains("V/ecosystems"),
          "EX-EXEC-02: Catalog read returns registered file F and view V declarations");

    // Initialize associates execution profile & resource budget.
    const auto init_res = exec.InitializeExecutionBinding(
        decl.binding_ref, actor, MakeCtx(scope, "bk-init-wasm", {budget_ref}), 15);
    Check(init_res.Succeeded() &&
              exec.Budgets().GetBudget(budget_ref)->consumed == 15u,
          "EX-EXEC-02: Binding initialization links operation with execution profile and budget");

    // Allowed init read vs denied runtime read of init-only file vs denied unlisted file/network/view.
    Check(exec.EvaluateHostCall(decl.binding_ref, {ExecutionCallPhase::INITIALIZE, "file_read", "F/weights.bin"}).allowed,
          "EX-EXEC-02: Allowed file F readable during initialize");
    const HostCallResult runtime_f = exec.EvaluateHostCall(
        decl.binding_ref, {ExecutionCallPhase::RUNTIME, "file_read", "F/weights.bin"});
    Check(!runtime_f.allowed && runtime_f.violated_scope == "file_scope" &&
              runtime_f.error->code == ServiceErrorCode::WL_AUTH_DENIED,
          "EX-EXEC-02: Init-only file F rejected during runtime phase");
    const HostCallResult unauth_file = exec.EvaluateHostCall(
        decl.binding_ref, {ExecutionCallPhase::INITIALIZE, "file_read", "etc/passwd"});
    Check(!unauth_file.allowed && unauth_file.violated_scope == "file_scope" &&
              unauth_file.error->code == ServiceErrorCode::WL_AUTH_DENIED,
          "EX-EXEC-02: Unlisted file access rejected with file_scope error");
    const HostCallResult unauth_view = exec.EvaluateHostCall(
        decl.binding_ref, {ExecutionCallPhase::RUNTIME, "world_view_read", "V/hidden_gm_state"});
    Check(!unauth_view.allowed && unauth_view.violated_scope == "world_view_scope",
          "EX-EXEC-02: Out-of-view world state read rejected");
    const HostCallResult unauth_net = exec.EvaluateHostCall(
        decl.binding_ref, {ExecutionCallPhase::RUNTIME, "network_call", "https://exfil.unapproved.invalid"});
    Check(!unauth_net.allowed && unauth_net.violated_scope == "network_scope",
          "EX-EXEC-02: Unauthorized network target rejected cleanly");

    // External operation requires independent external execution identity & permit.
    const HostCallResult ext_denied = exec.EvaluateHostCall(
        decl.binding_ref, {ExecutionCallPhase::RUNTIME, "external_operation", "https://inference.approved.local/eval"});
    Check(!ext_denied.allowed && ext_denied.violated_scope == "external_permit_scope",
          "EX-EXEC-02: External operation without permit rejected");
    const HostCallResult ext_ok = exec.EvaluateHostCall(
        decl.binding_ref,
        {ExecutionCallPhase::RUNTIME, "external_operation", "https://inference.approved.local/eval", ext_principal, ext_permit});
    Check(ext_ok.allowed, "EX-EXEC-02: External operation succeeds with registered external identity & permit");

}

void TestExExec04HotSwapAndInFlightLease() {
    ModelExecutionService exec("example");
    const auto d1_shutdown = std::make_shared<bool>(false);
    const auto d2_shutdown = std::make_shared<bool>(false);
    const auto d2_bad_shutdown = std::make_shared<bool>(false);

    const CommonVersionRef m1 = MakeVer("model", "driver-sim", "1");
    const CommonVersionRef m2_bad = MakeVer("model", "driver-sim-bad", "2");
    const CommonVersionRef m2 = MakeVer("model", "driver-sim", "2");

    ::worldloom::driver::WorldDriverInitParams init_p{"sim.synthetic", 100, {}};
    Require(exec.RegisterOrHotSwapDriver(
        std::make_unique<SyntheticDriverModule>("D1", false, d1_shutdown), init_p, m1),
        "install initial driver D1");

    // In-flight call E holds an owning lease on D1.
    InFlightDriverLease lease_e = exec.AcquireInFlightLease(
        CommonResourceRef{"example", "operation", "op-e"}, 10u, "state-range-rev10");

    // Failed initialization of D2 preserves active D1 cleanly!
    const bool bad_swap = exec.RegisterOrHotSwapDriver(
        std::make_unique<SyntheticDriverModule>("D2_BAD", true, d2_bad_shutdown), init_p, m2_bad);
    Check(!bad_swap && *d2_bad_shutdown &&
              exec.GetActiveDriverBorrowed() != nullptr &&
              exec.GetActiveDriverBorrowed()->GetDriverName() == "D1" && !*d1_shutdown,
          "EX-EXEC-04: Failed D2 init preserves active D1 entry untouched");

    // Successful hot-swap to D2 keeps D1 alive under lease E until E releases.
    const bool good_swap = exec.RegisterOrHotSwapDriver(
        std::make_unique<SyntheticDriverModule>("D2", false, d2_shutdown), init_p, m2);
    Check(good_swap &&
              exec.GetActiveDriverBorrowed()->GetDriverName() == "D2" &&
              !*d1_shutdown,
          "EX-EXEC-04: Hot-swap moves active pointer to D2 while in-flight lease E keeps D1 alive");

    // Lease E finishes stepping in its original D1 scope.
    ::worldloom::driver::WorldDriverContext dctx{};
    dctx.execution_tick = 42;
    ::worldloom::driver::WorldPatchBatch patches;
    const auto step_rc = lease_e.ExecuteStep(dctx, patches);
    Check(step_rc == ::worldloom::core::ErrorCode::SUCCESS && patches.Size() == 1u &&
              std::get<::worldloom::core::u64>(patches.Patches()[0].value.StorageValue()) == 42u,
          "EX-EXEC-04: In-flight lease E executes cleanly on D1 in original range");

    // Releasing final lease E shuts down & destroys D1 automatically.
    lease_e.Release();
    Check(*d1_shutdown && !*d2_shutdown,
          "EX-EXEC-04: Releasing final lease E triggers D1 Shutdown() & destruction while D2 remains active");
}

} // namespace

int main() {
    TestExExec01ProcessIsolation();
    TestExExec02InitAndHostCallPermissions();
    TestExExec04HotSwapAndInFlightLease();

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %u/%u checks\n", g_failures, g_checks);
        return 1;
    }
    std::printf("status=passed suite=model_execution_profiles_and_recovery checks=%u\n", g_checks);
    return 0;
}
