#include <worldloom/package/model_execution_service.hpp>

namespace worldloom::package {

core::Value ExecutionBindingDeclaration::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "binding_ref", binding_ref.ToValue());
    core::common_detail::PutField(e, "model_ref", model_ref.ToValue());
    core::common_detail::PutField(e, "artifact_content_id", core::Value{artifact_content_id});
    core::common_detail::PutField(e, "profile_kind", core::Value{std::string(ToString(profile_kind))});
    core::common_detail::PutField(e, "adapter_id", core::Value{adapter_id});
    core::common_detail::PutField(e, "adapter_version", core::Value{adapter_version});
    core::common_detail::PutField(e, "execution_principal", execution_principal.ToValue());
    core::common_detail::PutField(e, "provides_readonly_input", core::Value{provides_readonly_input});
    core::common_detail::PutField(e, "provides_candidate_output", core::Value{provides_candidate_output});
    core::common_detail::PutField(e, "provides_controlled_memory", core::Value{provides_controlled_memory});
    core::common_detail::PutField(e, "provides_process_fault_isolation", core::Value{provides_process_fault_isolation});
    core::common_detail::PutField(e, "provides_exit_detection_and_recovery", core::Value{provides_exit_detection_and_recovery});
    core::common_detail::PutField(
        e, "allowed_init_files",
        core::op_detail::ToStringArray(std::vector<std::string>(allowed_init_files.begin(), allowed_init_files.end())));
    core::common_detail::PutField(
        e, "allowed_runtime_files",
        core::op_detail::ToStringArray(std::vector<std::string>(allowed_runtime_files.begin(), allowed_runtime_files.end())));
    core::common_detail::PutField(
        e, "allowed_world_views",
        core::op_detail::ToStringArray(std::vector<std::string>(allowed_world_views.begin(), allowed_world_views.end())));
    core::common_detail::PutField(
        e, "allowed_network_endpoints",
        core::op_detail::ToStringArray(std::vector<std::string>(allowed_network_endpoints.begin(), allowed_network_endpoints.end())));
    core::common_detail::PutField(
        e, "allowed_host_tools",
        core::op_detail::ToStringArray(std::vector<std::string>(allowed_host_tools.begin(), allowed_host_tools.end())));
    core::common_detail::PutField(e, "max_memory_bytes", core::Value{core::FormatRevisionU64(max_memory_bytes)});
    core::common_detail::PutField(e, "max_fuel_per_call", core::Value{core::FormatRevisionU64(max_fuel_per_call)});
    core::common_detail::PutField(e, "timeout_ms", core::Value{core::FormatRevisionU64(timeout_ms)});
    core::common_detail::PutField(e, "allow_provider_retention", core::Value{allow_provider_retention});
    core::common_detail::PutField(e, "lifecycle_stage", core::Value{std::string(ToString(lifecycle_stage))});
    return core::common_detail::MakeObject(std::move(e));
}

bool ExecutionBindingDeclaration::FromValue(const core::Value& v, ExecutionBindingDeclaration& out) {
    ExecutionBindingDeclaration d;
    std::string pk_s, st_s;
    std::vector<std::string> init_f, run_f, views, nets, tools;
    if (!core::common_detail::ReadStruct(v, "binding_ref", d.binding_ref) ||
        !core::common_detail::ReadStruct(v, "model_ref", d.model_ref) ||
        !core::common_detail::ReadString(v, "artifact_content_id", d.artifact_content_id) ||
        !core::common_detail::ReadString(v, "profile_kind", pk_s) ||
        !ParseExecutionProfileKind(pk_s, d.profile_kind) ||
        !core::common_detail::ReadString(v, "adapter_id", d.adapter_id) ||
        !core::common_detail::ReadString(v, "adapter_version", d.adapter_version) ||
        !core::common_detail::ReadStruct(v, "execution_principal", d.execution_principal) ||
        !core::common_detail::ReadBool(v, "provides_readonly_input", d.provides_readonly_input) ||
        !core::common_detail::ReadBool(v, "provides_candidate_output", d.provides_candidate_output) ||
        !core::common_detail::ReadBool(v, "provides_controlled_memory", d.provides_controlled_memory) ||
        !core::common_detail::ReadBool(v, "provides_process_fault_isolation", d.provides_process_fault_isolation) ||
        !core::common_detail::ReadBool(v, "provides_exit_detection_and_recovery", d.provides_exit_detection_and_recovery) ||
        !core::op_detail::ReadStringArray(v, "allowed_init_files", init_f) ||
        !core::op_detail::ReadStringArray(v, "allowed_runtime_files", run_f) ||
        !core::op_detail::ReadStringArray(v, "allowed_world_views", views) ||
        !core::op_detail::ReadStringArray(v, "allowed_network_endpoints", nets) ||
        !core::op_detail::ReadStringArray(v, "allowed_host_tools", tools) ||
        !core::op_detail::ReadU64String(v, "max_memory_bytes", d.max_memory_bytes) ||
        !core::op_detail::ReadU64String(v, "max_fuel_per_call", d.max_fuel_per_call) ||
        !core::op_detail::ReadU64String(v, "timeout_ms", d.timeout_ms) ||
        !core::common_detail::ReadBool(v, "allow_provider_retention", d.allow_provider_retention) ||
        !core::common_detail::ReadString(v, "lifecycle_stage", st_s) ||
        !ParseCatalogModelLifecycleStage(st_s, d.lifecycle_stage)) {
        return false;
    }
    d.allowed_init_files.insert(init_f.begin(), init_f.end());
    d.allowed_runtime_files.insert(run_f.begin(), run_f.end());
    d.allowed_world_views.insert(views.begin(), views.end());
    d.allowed_network_endpoints.insert(nets.begin(), nets.end());
    d.allowed_host_tools.insert(tools.begin(), tools.end());
    out = std::move(d);
    return true;
}

ModelExecutionService::ModelExecutionService(std::string authority): authority_(std::move(authority)),
          owned_auth_(std::make_unique<core::AuthorizationService>(authority_)),
          owned_ops_(std::make_unique<core::OperationService>(authority_)),
          owned_budgets_(std::make_unique<core::BudgetService>()),
          auth_(*owned_auth_),
          ops_(*owned_ops_),
          budgets_(*owned_budgets_) {}

ModelExecutionService::ModelExecutionService(
        core::AuthorizationService& auth,
        core::OperationService& ops,
        core::BudgetService& budgets,
        std::string authority): authority_(std::move(authority)),
          auth_(auth),
          ops_(ops),
          budgets_(budgets) {}

core::CommonVersionRef ModelExecutionService::SchemaRefFor(std::string_view name) const {
    return core::CommonVersionRef{
        core::CommonResourceRef{authority_, "schema", std::string(name)},
        "1",
        core::Sha256::HashPrefixedHex(core::CommonSchemaV1Json())};
}

void ModelExecutionService::RegisterExecutionBinding(ExecutionBindingDeclaration decl) {
    std::lock_guard<std::mutex> lock(mutex_);
    model_to_binding_.insert_or_assign(decl.model_ref, decl.binding_ref);
    bindings_.insert_or_assign(decl.binding_ref, std::move(decl));
}

std::optional<ExecutionBindingDeclaration> ModelExecutionService::GetExecutionBindingDeclaration(
        const core::CommonVersionRef& binding_ref
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = bindings_.find(binding_ref);
    if (it == bindings_.end()) return std::nullopt;
    return it->second;
}

std::optional<ExecutionBindingDeclaration> ModelExecutionService::GetModelExecutionBinding(
        const core::CommonVersionRef& model_ref
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto mit = model_to_binding_.find(model_ref);
    if (mit == model_to_binding_.end()) return std::nullopt;
    const auto bit = bindings_.find(mit->second);
    if (bit == bindings_.end()) return std::nullopt;
    return bit->second;
}

bool ModelExecutionService::SetModelLifecycleStage(
        const core::CommonVersionRef& model_ref,
        CatalogModelLifecycleStage stage
    ) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto mit = model_to_binding_.find(model_ref);
    if (mit == model_to_binding_.end()) return false;
    auto bit = bindings_.find(mit->second);
    if (bit == bindings_.end()) return false;
    bit->second.lifecycle_stage = stage;
    return true;
}

IsolationCheckReport ModelExecutionService::CheckExecutionIsolation(
        const ExecutionIsolationRequirements& reqs,
        const ExecutionBindingDeclaration& decl
    ) const {
    IsolationCheckReport rep;
    rep.interface_readonly_scope = decl.provides_readonly_input
        ? "checked:readonly_snapshot_and_candidate_buffer"
        : "missing:readonly_input";
    rep.controlled_memory_scope = decl.provides_controlled_memory
        ? ("checked:bounded_linear_memory_max=" + std::to_string(decl.max_memory_bytes))
        : "unbounded_host_address_space";
    rep.process_fault_isolation_scope = (decl.provides_process_fault_isolation && decl.provides_exit_detection_and_recovery)
        ? "checked:isolated_worker_process_with_exit_detection_and_recovery"
        : "missing:same_process_crash_domain";
    rep.external_operation_scope = "checked:network_endpoints=" + std::to_string(decl.allowed_network_endpoints.size()) +
                                   ",host_tools=" + std::to_string(decl.allowed_host_tools.size());

    if (reqs.require_readonly_input && !decl.provides_readonly_input) {
        rep.missing_guarantees.push_back("readonly_input_interface");
    }
    if (reqs.require_candidate_output && !decl.provides_candidate_output) {
        rep.missing_guarantees.push_back("candidate_output_interface");
    }
    if (reqs.require_controlled_memory && !decl.provides_controlled_memory) {
        rep.missing_guarantees.push_back("controlled_memory_access");
    }
    if (reqs.require_process_fault_isolation &&
        (!decl.provides_process_fault_isolation || !decl.provides_exit_detection_and_recovery)) {
        rep.missing_guarantees.push_back("process_fault_isolation");
    }
    if (reqs.require_external_operation_restriction &&
        decl.profile_kind == ExecutionProfileKind::REMOTE_PROVIDER &&
        decl.execution_principal.subject.empty()) {
        rep.missing_guarantees.push_back("external_execution_principal");
    }

    rep.compatible = rep.missing_guarantees.empty();
    if (!rep.compatible) {
        rep.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CAPABILITY_MISSING,
            "check",
            "Execution profile binding lacks required isolation guarantee: " + rep.missing_guarantees.front(),
            {decl.binding_ref.resource, decl.model_ref.resource});
    }
    return rep;
}

IsolationCheckReport ModelExecutionService::TryAttachBindingToInstance(
        const core::CommonResourceRef& instance_ref,
        const ExecutionIsolationRequirements& reqs,
        const core::CommonVersionRef& binding_ref,
        const core::CommonPrincipalRef& actor,
        const core::CommonScope& scope,
        std::string_view now_timestamp) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto bit = bindings_.find(binding_ref);
    if (bit == bindings_.end()) {
        IsolationCheckReport rep;
        rep.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "check", "Binding declaration not registered", {binding_ref.resource});
        return rep;
    }
    IsolationCheckReport rep = CheckExecutionIsolation(reqs, bit->second);
    if (!rep.compatible) {
        return rep;
    }
    const auto auth_dec = auth_.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            instance_ref, actor, "execution:attach", {instance_ref, binding_ref.resource},
            scope, "attach_execution_binding", binding_ref.content_id, core::AuthorizationPhase::DECIDE},
        now_timestamp);
    if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        rep.compatible = false;
        rep.error = auth_dec.error;
        return rep;
    }
    bit->second.lifecycle_stage = CatalogModelLifecycleStage::ADOPTED;
    instance_attached_bindings_.insert_or_assign(instance_ref, binding_ref);
    return rep;
}

std::optional<core::CommonVersionRef> ModelExecutionService::GetAttachedInstanceBinding(
        const core::CommonResourceRef& instance_ref
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = instance_attached_bindings_.find(instance_ref);
    if (it == instance_attached_bindings_.end()) return std::nullopt;
    return it->second;
}

void ModelExecutionService::RegisterExternalExecutionPermit(
        const core::CommonPrincipalRef& external_principal,
        const core::CommonResourceRef& permit_ref
    ) {
    std::lock_guard<std::mutex> lock(mutex_);
    external_permits_[external_principal].insert(permit_ref);
}

core::CommonToolResult ModelExecutionService::InitializeExecutionBinding(
        const core::CommonVersionRef& binding_ref,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx,
        std::uint64_t budget_cost,
        std::string_view now_timestamp) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto bit = bindings_.find(binding_ref);
    if (bit == bindings_.end()) {
        core::CommonToolResult res;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Unknown execution binding", {binding_ref.resource});
        return res;
    }
    const core::Value input = bit->second.ToValue();
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_initialize_execution", actor, ctx, input, auth_,
        "execution:initialize", {binding_ref.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    for (const auto& bref : ctx.budget_refs) {
        core::CommonServiceError berr;
        const std::string res_id = "res-init-" + op_ref.id + "-" + bref.id;
        if (!budgets_.ReserveBudget(res_id, bref, op_ref, budget_cost,
                                    core::AdmissionShortfallPolicy::REJECT_IMMEDIATELY,
                                    ctx.business_key, nullptr, &berr)) {
            core::CommonToolResult fail;
            (void)ops_.TransitionStatus(op_ref, core::OperationStatus::FAILED, std::nullopt, berr, std::nullopt, {}, &fail);
            return fail;
        }
        (void)budgets_.MarkReservationInFlight(res_id, "exec-init-" + op_ref.id);
        (void)budgets_.SettleReservation(
            res_id, budget_cost,
            core::CommonResourceRef{authority_, "metering_receipt", "mrec-" + op_ref.id},
            std::nullopt, nullptr, &berr);
    }

    const core::CommonTypedValue data{SchemaRefFor("TypedValue"), bit->second.ToValue()};
    core::CommonToolResult done;
    (void)ops_.TransitionStatus(
        op_ref, core::OperationStatus::COMPLETED, std::nullopt, std::nullopt, data, {binding_ref}, &done);
    return done;
}

HostCallResult ModelExecutionService::EvaluateHostCall(
        const core::CommonVersionRef& binding_ref,
        const HostCallAttempt& attempt
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return EvaluateHostCallLocked(binding_ref, attempt);
}

bool ModelExecutionService::RegisterOrHotSwapDriver(
        std::unique_ptr<::worldloom::driver::IWorldDriver> new_driver,
        const ::worldloom::driver::WorldDriverInitParams& init_params,
        const core::CommonVersionRef& new_model_ref
    ) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!driver_host_.RegisterOrHotSwap(std::move(new_driver), init_params)) return false;
    active_driver_model_ref_ = new_model_ref;
    return true;
}

InFlightDriverLease ModelExecutionService::AcquireInFlightLease(
        const core::CommonResourceRef& task_op_ref,
        std::uint64_t input_world_revision,
        std::string state_range_id
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    InFlightDriverLease lease;
    lease.driver_lease = driver_host_.AcquireActiveDriver();
    lease.task_op_ref = task_op_ref;
    lease.model_ref = active_driver_model_ref_;
    lease.input_world_revision = input_world_revision;
    lease.state_range_id = std::move(state_range_id);
    return lease;
}

WasmExecutionReport ModelExecutionService::ExecuteWasmBytecode(
        const core::CommonVersionRef& binding_ref,
        ::worldloom::package::WasmSandboxInstance& sandbox,
        std::span<const std::uint8_t> wasm_bytes,
        std::string_view entry_export,
        std::span<const WasmValue> args,
        std::vector<WasmValue>* out_results,
        ::worldloom::driver::WorldPatchBatch* out_patches,
        const IEntityStateSnapshotProvider* state_provider,
        std::uint64_t world_tick,
        ExecutionCallPhase phase,
        std::string* out_diag) const {
    const auto t_start = std::chrono::steady_clock::now();
    WasmExecutionReport rep;
    rep.binding_ref = binding_ref;
    rep.fuel_budget = sandbox.GetPOD().fuel_budget_per_tick;
    rep.allocated_pages = sandbox.GetMemory().AllocatedPages();

    WasmBytecodeModule mod;
    std::string local_diag;
    if (!WasmBytecodeModule::Decode(wasm_bytes, mod, &local_diag)) {
        rep.trapped = true;
        rep.trap_code = ::worldloom::core::ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION;
        if (out_diag) *out_diag = local_diag;
        return rep;
    }
    rep.module_loaded = true;
    sandbox.BeginTick();

    std::uint16_t max_pages_cap = kMaxWasmPagesAllowed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (const auto bit = bindings_.find(binding_ref); bit != bindings_.end()) {
            const std::uint64_t pages = (std::max<std::uint64_t>)(
                1ULL, bit->second.max_memory_bytes / kWasmPageSizeBytes);
            max_pages_cap = static_cast<std::uint16_t>(
                (std::min<std::uint64_t>)(pages, kMaxWasmPagesAllowed));
        }
    }

    ::worldloom::driver::WorldPatchBatch staged_patches;
    WasmFFIBindingManager ffi(sandbox, staged_patches, state_provider);
    std::optional<core::Value> staged_candidate;
    std::optional<core::CommonServiceError> captured_host_err;

    WasmSandboxHost vm_host;
    WasmSandboxHost::HostCallPolicyFn policy_fn =
        [&](std::string_view kind, std::string_view target, core::CommonServiceError* herr) -> bool {
            std::lock_guard<std::mutex> lock(mutex_);
            const HostCallResult hres = EvaluateHostCallLocked(
                binding_ref,
                HostCallAttempt{phase, std::string(kind), std::string(target), std::nullopt, std::nullopt});
            if (!hres.allowed) {
                captured_host_err = hres.error;
                if (herr && hres.error) *herr = *hres.error;
                return false;
            }
            return true;
        };

    vm_host.BindWorldLoomHostImports(&ffi, policy_fn, &staged_candidate, world_tick);
    ErrorCode rc = vm_host.Instantiate(mod, sandbox, max_pages_cap, &local_diag);
    std::vector<WasmValue> call_res;
    if (rc == ErrorCode::SUCCESS) {
        rc = vm_host.CallExport(entry_export, args, call_res, &local_diag);
    }

    rep.instructions_executed = vm_host.InstructionsExecuted();
    rep.fuel_consumed = sandbox.GetPOD().fuel_consumed_last_tick;
    rep.allocated_pages = sandbox.GetMemory().AllocatedPages();
    const auto t_end = std::chrono::steady_clock::now();
    rep.elapsed_ns = static_cast<std::uint64_t>((std::max)(
        std::int64_t{1},
        std::chrono::duration_cast<std::chrono::nanoseconds>(t_end - t_start).count()));

    if (rc != ErrorCode::SUCCESS) {
        if (sandbox.State() == ModRuntimeState::STATE_ACTIVE_RUNNING) {
            sandbox.OnTrapTriggered(rc);
        }
        rep.trapped = true;
        rep.trap_code = sandbox.LastTrapCode() != ErrorCode::SUCCESS ? sandbox.LastTrapCode() : rc;
        rep.host_error = captured_host_err;
        rep.partial_output_discarded = staged_candidate.has_value() || (staged_patches.Size() > 0u);
        rep.completed = false;
        if (out_diag) *out_diag = local_diag;
        return rep;
    }

    if (out_patches && !staged_patches.Empty()) {
        auto merged=*out_patches;
        for (const auto& patch:staged_patches.Patches()) {
            if (merged.Push(patch)) continue;
            rep.trapped=true;
            rep.partial_output_discarded=true;
            rep.trap_code=ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
            sandbox.OnTrapTriggered(rep.trap_code);
            if (out_diag) *out_diag="The candidate includes an invalid field mutation";
            return rep;
        }
        for (const auto& effect:staged_patches.RelationEffects()) merged.PushRelationEffect(effect);
        out_patches->Swap(merged);
    }
    sandbox.EndTickSuccess();
    if (out_results != nullptr) {
        *out_results = std::move(call_res);
    }
    rep.completed = true;
    rep.candidate=std::move(staged_candidate);
    return rep;
}

bool ExecuteWorkerMessage(std::string_view executable,const std::vector<std::string>& arguments,
    const core::Value& request,std::uint64_t timeout_ms,std::uint32_t retries,core::Value& result,
    WorkerProcessTaskRecord& record,const std::string& receipt_path,const core::Value* identity) {
    using Clock=std::chrono::steady_clock;
    const auto start=Clock::now();
    const auto remaining=[&]() {
        const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count();
        const auto used=elapsed>0?static_cast<std::uint64_t>(elapsed):std::uint64_t{0};
        return timeout_ms-(std::min)(timeout_ms,used);
    };
    const auto fail=[&](std::string reason) {
        record.state=WorkerTaskState::FAILED;
        record.reason=std::move(reason);
        return false;
    };
    core::Value message=request;
    if (!receipt_path.empty()) {
        if (!identity) return fail("Worker receipt requires an invocation identity");
        message=core::Value(core::Value::Object{{"request",request},{"identity",*identity},{"receipt_path",core::Value(receipt_path)}});
    }
    const auto unpack=[&](const core::Value& response,bool receipt) {
        if (receipt || identity) {
            const auto* claim=core::Member(response,"identity");
            std::string expected,actual;
            if (!claim || !identity || core::CanonicalJsonSha256Hex(*claim,actual)!=core::JsonError::NONE ||
                core::CanonicalJsonSha256Hex(*identity,expected)!=core::JsonError::NONE || expected!=actual)
                return fail("Worker result does not match this request and artifact");
        }
        if (const auto* ok=core::Member(response,"ok");ok && *ok!=core::Value(true)) {
            std::string reason;
            (void)core::common_detail::ReadString(response,"error",reason);
            return fail(reason.empty()?"Worker rejected request":reason);
        }
        const auto* value=core::Member(response,"result");
        if (!value) return fail("Worker did not return a result");
        result=*value;
        record.result_saved_before_exit=receipt;
        record.eligible_for_commit=true;
        record.reason.clear();
        return true;
    };
    for (;;) {
        if (!remaining()) return fail("Worker execution time exhausted");
        ProcessWorkerSandboxHost worker;
        std::string error;
        if (!worker.Start(executable,arguments,"",&error)) return fail("Unable to start worker process "+error);
        record.worker_instance_id="pid-"+std::to_string(worker.WorkerPid());
        const auto budget=remaining();
        if (!budget) return fail("Worker startup consumed the available time");
        core::Value response;
        if (worker.SendRequestWithTimeout(message,response,budget,&error)) {
            worker.Stop();
            return unpack(response,false);
        }
        if (worker.TimedOut()) return fail("Worker exceeded timeout_ms");
        if (!worker.ExitedUnexpectedly()) return fail("Worker communication failed "+error);
        record.worker_exited_unexpectedly=true;
        record.state=WorkerTaskState::EXITED_PREMATURELY;
        if (!receipt_path.empty()) {
            std::error_code ec;
            const bool written=std::filesystem::is_regular_file(receipt_path,ec);
            if (written) {
                core::Value receipt;
                if (!core::op_detail::ReadJsonFile(receipt_path,receipt)) return fail("Worker receipt could not be read");
                return unpack(receipt,true);
            }
            if (ec && ec!=std::errc::no_such_file_or_directory) return fail("Worker receipt state is unknown");
        }
        if (record.reassignment_count>=retries) return fail("Worker exited before returning a result");
        ++record.reassignment_count;
        record.state=WorkerTaskState::REASSIGNED;
    }
}

WorkerProcessTaskRecord ModelExecutionService::ExecuteWorkerTaskLive(
        const core::CommonVersionRef& binding_ref,
        std::string_view worker_executable,
        const std::vector<std::string>& worker_args,
        const std::string& receipt_file_path,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx,
        const core::Value& request_payload,
        std::uint32_t max_retries,
        std::optional<std::uint64_t> override_timeout_ms,
        std::string_view now_timestamp) {
    using namespace core;
    std::unique_lock lock(mutex_);
    WorkerProcessTaskRecord record;
    const auto bit=bindings_.find(binding_ref);
    if (bit==bindings_.end() || bit->second.profile_kind!=ExecutionProfileKind::WORKER_PROCESS) {
        record.state=WorkerTaskState::FAILED;
        record.reason="Worker execution binding not found";
        return record;
    }
    const auto binding=bit->second;
    const auto timeout=(std::min)(override_timeout_ms.value_or(binding.timeout_ms),binding.timeout_ms);
    const Value content(Value::Object{{"binding",binding_ref.ToValue()},{"model",binding.model_ref.ToValue()},
        {"artifact",Value(binding.artifact_content_id)},{"payload",request_payload},
        {"worker",Value(std::string(worker_executable))},{"arguments",op_detail::ToStringArray(worker_args)},
        {"receipt",Value(receipt_file_path)},{"timeout",Value(FormatRevisionU64(timeout))},
        {"max_retries",Value(FormatRevisionU64(max_retries))}});
    auto accepted=ops_.SubmitOrReplayMutation("worldloom_worker_model_task",actor,ctx,content,auth_,
        "model_task:execute",{binding_ref.resource},now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation) {
        record.state=WorkerTaskState::FAILED;
        record.reason=accepted.error?accepted.error->reason:"Worker request not accepted";
        return record;
    }
    const auto op=accepted.operation->operation;
    if (const auto previous=worker_tasks_.find(op);previous!=worker_tasks_.end()) return previous->second;
    record.task_ref={authority_,"worker_task","wtask-"+op.id};
    record.binding_ref=binding_ref;
    record.model_ref=binding.model_ref;
    record.business_key=ctx.business_key.value_or("");
    record.operation_ref=op;
    record.interface_readonly_scope=binding.provides_readonly_input?"readonly_snapshot":"";
    record.process_fault_isolation_scope=binding.provides_process_fault_isolation?"worker_process":"";
    if (accepted.operation->status!=OperationStatus::QUEUED) {
        if (accepted.operation->status==OperationStatus::COMPLETED && accepted.data) {
            record.state=WorkerTaskState::COMPLETED;
            record.output=std::move(accepted.data);
            record.commit_count=1;
        } else {
            record.state=WorkerTaskState::FAILED;
            record.reason="The existing operation has no deliverable result";
        }
        return record;
    }
    if (!ops_.TransitionStatus(op,OperationStatus::RUNNING)) {
        record.state=WorkerTaskState::FAILED;
        record.reason="Worker operation is no longer queued";
        return record;
    }
    record.state=WorkerTaskState::RUNNING;
    worker_tasks_.emplace(op,record);
    const Value identity(Value::Object{{"operation",op.ToValue()},{"binding",binding_ref.ToValue()},
        {"artifact",Value(binding.artifact_content_id)},{"input_identity",Value(accepted.operation->input_identity)}});
    lock.unlock();
    bool produced{};
    Value output;
    try {
        produced=ExecuteWorkerMessage(worker_executable,worker_args,request_payload,timeout,max_retries,output,record,
                                      receipt_file_path,receipt_file_path.empty()?nullptr:&identity);
    } catch (const std::exception& error) {record.reason=error.what();}
    catch (...) {record.reason="Worker execution interrupted";}
    lock.lock();
    const auto current=bindings_.find(binding_ref);
    if (current==bindings_.end() || current->second.artifact_content_id!=binding.artifact_content_id ||
        current->second.model_ref!=binding.model_ref || current->second.lifecycle_stage!=binding.lifecycle_stage) {
        record.reason="Worker binding changed during execution";
        produced=false;
    }
    if (produced) {
        CommonTypedValue candidate{SchemaRefFor("TypedValue"),std::move(output)};
        if (ops_.TransitionStatus(op,OperationStatus::COMPLETED,std::nullopt,std::nullopt,candidate,{binding.model_ref})) {
            record.output=std::move(candidate);
            record.commit_count=1;
            record.state=WorkerTaskState::COMPLETED;
        } else {
            record.reason="Worker result was not accepted by the operation";
            record.state=WorkerTaskState::FAILED;
        }
    } else {
        record.state=WorkerTaskState::FAILED;
        (void)ops_.TransitionStatus(op,OperationStatus::FAILED,std::nullopt,
            CommonServiceError::Make(ServiceErrorCode::WL_EXECUTION_FAILED,"execute",record.reason,{binding_ref.resource}));
    }
    record.eligible_for_commit=record.state==WorkerTaskState::COMPLETED;
    worker_tasks_.insert_or_assign(op,record);
    return record;
}

core::Value ModelExecutionService::ToValue() const {
    std::lock_guard<std::mutex> lock(mutex_);
    core::Value::Array arr;
    for (const auto& [ref, decl] : bindings_) {
        (void)ref;
        arr.push_back(decl.ToValue());
    }
    core::Value::Object obj;
    core::common_detail::PutField(obj, "authority", core::Value{authority_});
    core::common_detail::PutField(obj, "bindings", core::Value{std::move(arr)});
    return core::common_detail::MakeObject(std::move(obj));
}

bool ModelExecutionService::LoadFromValue(const core::Value& v) {
    const core::Value* b_val = core::Member(v, "bindings");
    const auto* b_arr = b_val ? std::get_if<core::Value::Array>(&b_val->data) : nullptr;
    if (!b_arr) return false;
    decltype(bindings_) bindings;
    decltype(model_to_binding_) models;
    for (const auto& item : *b_arr) {
        ExecutionBindingDeclaration decl;
        if (!ExecutionBindingDeclaration::FromValue(item, decl)) return false;
        const auto ref = decl.binding_ref;
        models.insert_or_assign(decl.model_ref, ref);
        if (!bindings.emplace(ref, std::move(decl)).second) return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    bindings_.swap(bindings);
    model_to_binding_.swap(models);
    return true;
}

void ModelExecutionService::TakeLoadedBindings(ModelExecutionService&& source) {
    if (this == &source) return;
    std::scoped_lock lock(mutex_, source.mutex_);
    bindings_.swap(source.bindings_);
    model_to_binding_.swap(source.model_to_binding_);
}

HostCallResult ModelExecutionService::EvaluateHostCallLocked(
        const core::CommonVersionRef& binding_ref,
        const HostCallAttempt& attempt
    ) const {
    HostCallResult res;
    const auto bit = bindings_.find(binding_ref);
    if (bit == bindings_.end()) {
        res.violated_scope = "binding_scope";
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "execute", "Execution binding not found", {binding_ref.resource});
        return res;
    }
    const auto& decl = bit->second;

    if (attempt.kind == "file_read") {
        const bool is_init = (attempt.phase == ExecutionCallPhase::INITIALIZE ||
                              attempt.phase == ExecutionCallPhase::VALIDATE);
        const bool ok = is_init
            ? (decl.allowed_init_files.contains(attempt.target) || decl.allowed_runtime_files.contains(attempt.target))
            : decl.allowed_runtime_files.contains(attempt.target);
        if (!ok) {
            res.violated_scope = "file_scope";
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_AUTH_DENIED, "execute",
                "File access '" + attempt.target + "' is outside declared file scope for current phase",
                {binding_ref.resource});
            return res;
        }
        res.allowed = true;
        res.payload = core::Value{"file_content:" + attempt.target};
        return res;
    }

    if (attempt.kind == "world_view_read") {
        if (!decl.allowed_world_views.contains(attempt.target)) {
            res.violated_scope = "world_view_scope";
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_AUTH_DENIED, "execute",
                "World view '" + attempt.target + "' is outside declared allowed_world_views V",
                {binding_ref.resource});
            return res;
        }
        res.allowed = true;
        res.payload = core::Value{"view_snapshot:" + attempt.target};
        return res;
    }

    if (attempt.kind == "network_call") {
        if (!decl.allowed_network_endpoints.contains(attempt.target)) {
            res.violated_scope = "network_scope";
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_AUTH_DENIED, "execute",
                "Network endpoint '" + attempt.target + "' is not authorized in execution binding",
                {binding_ref.resource});
            return res;
        }
        res.allowed = true;
        res.payload = core::Value{"network_ok:" + attempt.target};
        return res;
    }

    if (attempt.kind == "host_tool_call") {
        if (!decl.allowed_host_tools.contains(attempt.target)) {
            res.violated_scope = "tool_scope";
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_AUTH_DENIED, "execute",
                "Host tool '" + attempt.target + "' is not bound for Wasm/model execution",
                {binding_ref.resource});
            return res;
        }
        res.allowed = true;
        res.payload = core::Value{"tool_ok:" + attempt.target};
        return res;
    }

    if (attempt.kind == "external_operation") {
        if (!attempt.external_principal.has_value() ||
            !attempt.external_permit_ref.has_value() ||
            !decl.allowed_network_endpoints.contains(attempt.target)) {
            res.violated_scope = "external_permit_scope";
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_AUTH_DENIED, "execute",
                "External operation requires authorized endpoint, external execution identity, and permit",
                {binding_ref.resource});
            return res;
        }
        const auto pit = external_permits_.find(*attempt.external_principal);
        if (pit == external_permits_.end() || !pit->second.contains(*attempt.external_permit_ref)) {
            res.violated_scope = "external_permit_scope";
            res.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_AUTH_DENIED, "execute",
                "External execution permit is not registered for principal",
                {binding_ref.resource, *attempt.external_permit_ref});
            return res;
        }
        res.allowed = true;
        res.payload = core::Value{"external_op_ok:" + attempt.target};
        return res;
    }

    res.violated_scope = "unknown_scope";
    res.error = core::CommonServiceError::Make(
        core::ServiceErrorCode::WL_SCHEMA_INVALID, "execute", "Unknown host call kind", {binding_ref.resource});
    return res;
}

} // namespace worldloom::package
