#include <worldloom/kernel/numerics.hpp>
#include <worldloom/package/evolution_and_solver_service.hpp>

namespace worldloom::package {

CoupledSolveOutcome CoupledSolverService::SolveSynchronous(
        const CoupledSolverConfig& cfg,
        const std::function<double(double)>& eval_x_from_y,
        const std::function<double(double)>& eval_y_from_x,
        double prev_boundary_x,
        double prev_boundary_y) {
    CoupledSolveOutcome out;
    out.boundary_x=prev_boundary_x;
    out.boundary_y=prev_boundary_y;
    out.x=cfg.initial_x;
    out.y=cfg.initial_y;
    std::vector<double> state{out.x,out.y};
    const std::array<kernel::numerics::Tolerance,2> bounds{{
        {cfg.max_residual,0.},{cfg.max_residual,0.}
    }};
    kernel::numerics::Report report;
    const auto update=[&](double,std::span<const double> inputs,std::span<double> next) {
        if (!eval_x_from_y || !eval_y_from_x) return false;
        next[0]=eval_x_from_y(inputs[1]);
        next[1]=eval_y_from_x(inputs[0]);
        return true;
    };
    const auto observe=[&](std::span<const double> candidate) {
        out.x=candidate[0];
        out.y=candidate[1];
        out.temp_candidates.emplace_back(out.x,out.y);
        ++out.rounds_executed;
        return !cfg.require_non_negative || (out.x>=0. && out.y>=0.);
    };
    using Status=kernel::numerics::Status;
    const auto status=kernel::numerics::FixedPoint(state,bounds,cfg.max_rounds,1.,update,observe,report);
    if (report.errors.size()==2) {
        out.final_residual_x=report.errors[0];
        out.final_residual_y=report.errors[1];
    }
    if (status==Status::Finished) {
        out.converged=true;
        out.adopted=true;
        out.boundary_x=state[0];
        out.boundary_y=state[1];
    } else {
        const auto code=status==Status::Exhausted?core::ServiceErrorCode::WL_BUDGET_EXHAUSTED:
            status==Status::InvalidSettings?core::ServiceErrorCode::WL_SCHEMA_INVALID:core::ServiceErrorCode::WL_RULE_REJECTED;
        out.error=core::CommonServiceError::Make(code,"execute",status==Status::Exhausted?
            "Fixed-point iteration exhausted before meeting the residual bounds":
            status==Status::InvalidSettings?"Invalid iteration settings":"Coupled model returned an invalid candidate",
            {cfg.solver_ref.resource});
    }
    return out;
}

CoupledSolveOutcome CoupledSolverService::SolveOnWorldRuntime(
        kernel::WorldRuntime& rt,
        kernel::PersistentIdentity entity,
        core::u32 field_x,
        core::u32 field_y,
        const CoupledSolverConfig& cfg,
        const std::function<double(double)>& eval_x_from_y,
        const std::function<double(double)>& eval_y_from_x
    ) {
    auto tx=rt.BeginTransaction();
    tx.require_exact_revision=true;
    const auto snap=rt.Snapshot();
    const auto x=evo_detail::ReadEvoF64(snap,entity,field_x),y=evo_detail::ReadEvoF64(snap,entity,field_y);
    if (!x || !y || field_x==field_y || snap.revision!=tx.base_revision) {
        CoupledSolveOutcome fail;
        fail.error=core::CommonServiceError::Make(snap.revision!=tx.base_revision?
            core::ServiceErrorCode::WL_REVISION_CONFLICT:core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "read","The solver needs two distinct numeric fields at one revision",{cfg.solver_ref.resource});
        return fail;
    }
    CoupledSolverConfig settings=cfg;
    settings.initial_x=*x;
    settings.initial_y=*y;
    auto out=SolveSynchronous(settings,eval_x_from_y,eval_y_from_x,*x,*y);
    if (!out.converged) return out;
    std::string reason;
    auto code=rt.SetFieldInTx(tx,entity,field_x,kernel::PropertyValue(out.x));
    if (code==core::ErrorCode::SUCCESS) code=rt.SetFieldInTx(tx,entity,field_y,kernel::PropertyValue(out.y));
    if (code==core::ErrorCode::SUCCESS) code=rt.CommitTransaction(tx,&reason);
    if (code!=core::ErrorCode::SUCCESS) {
        out.adopted=false;
        out.boundary_x=*x;
        out.boundary_y=*y;
        out.error=core::CommonServiceError::Make(code==core::ErrorCode::ERR_WORLD_STALE_REVISION?
            core::ServiceErrorCode::WL_REVISION_CONFLICT:core::ServiceErrorCode::WL_RULE_REJECTED,"decide",
            reason.empty()?"The world rejected the coupled state update":reason,{cfg.solver_ref.resource});
    }
    return out;
}

core::ErrorCode CoupledSolverService::IntegrateOdeOnWorldRuntime(
        kernel::WorldRuntime& rt,
        kernel::PersistentIdentity actor,
        const kernel::WorldOdeBinding& binding,
        double dt,
        const kernel::OdeDerivativeFn& deriv,
        double max_substep_dt) {
    auto tx=rt.BeginTransaction();
    tx.require_exact_revision=true;
    if (!rt.HasEntity(actor)) return core::ErrorCode::ERR_WORLD_INVALID_ID;
    const auto boundary=rt.Snapshot();
    if (boundary.revision!=tx.base_revision) return core::ErrorCode::ERR_WORLD_STALE_REVISION;
    std::vector<kernel::StateMutation> mutations;
    if (!binding.StepSnapshot(boundary,dt,deriv,mutations,max_substep_dt))
        return core::ErrorCode::ERR_ODE_SOLVER_DIVERGENCE;
    std::set<std::pair<kernel::PersistentIdentity,core::u32>> writes;
    for (const auto& update:mutations) {
        if (!writes.emplace(update.entity,update.field_id).second) return core::ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
        const auto code=rt.MutateInTx(tx,update);
        if (code!=core::ErrorCode::SUCCESS) return code;
    }
    return rt.CommitTransaction(tx);
}

SharedConstraintArbiter::SharedConstraintArbiter(std::int64_t available,std::string authority)
    :available_(available),authority_(std::move(authority)) {}

void SharedConstraintArbiter::BindWorldRuntime(kernel::WorldRuntime* runtime,kernel::PersistentIdentity entity,
                                               core::u32 field) {
    live_runtime_=runtime;
    bound_entity_=entity;
    bound_field_id_=field;
    if (runtime) {
        const auto value=runtime->ReadField(entity,field);
        const auto* n=value ? std::get_if<core::i64>(&value->StorageValue()) : nullptr;
        available_=n ? *n : 0;
    }
}

JointConstraintOutcome SharedConstraintArbiter::TryJointAdopt(
    kernel::WorldRuntime& target,std::span<const kernel::StateMutation> mutations,std::string_view receipt,
    std::optional<std::pair<kernel::PersistentIdentity,core::u32>> resource,std::int64_t amount) {
    JointConstraintOutcome out;
    using Service=core::ServiceErrorCode;
    const auto reject=[&](Service code,std::string message) {
        out.error=core::CommonServiceError::Make(code,"decide",std::move(message),{});
        return out;
    };
    if (receipt.empty() || amount<0 || (amount && !resource) || (mutations.empty() && !amount))
        return reject(Service::WL_SCHEMA_INVALID,"A joint adoption needs a receipt and explicit effects");
    auto tx=target.BeginTransaction();
    out.total_consumed=amount;
    out.available_after=available_;
    if (resource) {
        const auto& [entity,field]=*resource;
        const auto current=target.ReadFieldInTx(tx,entity,field);
        const auto* n=current ? std::get_if<core::i64>(&current->StorageValue()) : nullptr;
        if (!n) return reject(Service::WL_SCHEMA_INVALID,"The selected resource needs a signed integer balance");
        out.available_after=*n;
        if (amount>*n) return reject(Service::WL_BUDGET_EXHAUSTED,"Insufficient shared resource");
        if (amount && target.AddFieldInTx(tx,entity,field,kernel::PropertyValue(-amount))!=core::ErrorCode::SUCCESS)
            return reject(Service::WL_EXECUTION_FAILED,"Cannot reserve the shared resource");
    }
    std::map<std::pair<kernel::PersistentIdentity,core::u32>,kernel::MutationOp> writes;
    for (const auto& mutation:mutations) {
        const auto key=std::pair{mutation.entity,mutation.field_id};
        const auto [previous,first]=writes.emplace(key,mutation.operation);
        if ((resource && *resource==key) || (!first && (previous->second!=kernel::MutationOp::ADD ||
            mutation.operation!=kernel::MutationOp::ADD)))
            return reject(Service::WL_CONTENT_CONFLICT,"Overlapping effects need an explicit composition rule");
        if (target.MutateInTx(tx,mutation)!=core::ErrorCode::SUCCESS)
            return reject(Service::WL_EXECUTION_FAILED,"Cannot stage the requested joint effect");
    }
    std::string reason;
    const auto committed=target.CommitTransaction(tx,&reason);
    if (committed!=core::ErrorCode::SUCCESS)
        return reject(committed==core::ErrorCode::ERR_WORLD_STALE_REVISION ? Service::WL_REVISION_CONFLICT :
                      Service::WL_EXECUTION_FAILED,reason.empty() ? "Joint adoption rejected" : reason);
    out.available_after-=amount;
    available_=out.available_after;
    out.adopted=true;
    out.joint_receipt=core::CommonResourceRef{authority_,"adoption_receipt",std::string(receipt)};
    return out;
}

JointConstraintOutcome SharedConstraintArbiter::ArbitrateAndAdoptJointly(
    const std::vector<ModelResourceContribution>& proposals,std::string_view receipt) {
    JointConstraintOutcome out;
    out.contributions=proposals;
    out.available_after=available_;
    const auto invalid=[&](const std::string& reason) {
        out.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_SCHEMA_INVALID,"decide",reason,{});
        return out;
    };
    if (receipt.empty() || proposals.empty()) return invalid("Select proposals and a receipt");
    std::vector<core::CommonResourceRef> models;
    for (const auto& proposal:proposals) {
        if (proposal.requested_consume<0 ||
            proposal.requested_consume>(std::numeric_limits<core::i64>::max)()-out.total_consumed)
            return invalid("Joint resource demand is outside its representable range");
        out.total_consumed+=proposal.requested_consume;
        models.push_back(proposal.model_ref.resource);
    }
    if (live_runtime_ && out.total_consumed) {
        auto adopted=TryJointAdopt(*live_runtime_,{},receipt,std::pair{bound_entity_,bound_field_id_},out.total_consumed);
        adopted.contributions=proposals;
        return adopted;
    }
    if (out.total_consumed>available_) {
        out.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_BUDGET_EXHAUSTED,"decide",
            "Combined demand exceeds the shared balance",std::move(models));
        return out;
    }
    available_-=out.total_consumed;
    out.available_after=available_;
    out.adopted=true;
    out.joint_receipt=core::CommonResourceRef{authority_,"adoption_receipt",std::string(receipt)};
    return out;
}

void DynamicDependencyAdoptionGuard::AddRestriction(const core::CommonResourceRef& restriction) {
    if (restriction.authority==authority_ && restrictions_.insert(restriction).second) {
        approved_=false;
        ++restriction_rev_;
    }
}

void DynamicDependencyAdoptionGuard::RemoveRestriction(const core::CommonResourceRef& restriction) {
    if (restrictions_.erase(restriction)) {
        approved_=false;
        ++restriction_rev_;
    }
}

DynamicRestrictionGuardResult DynamicDependencyAdoptionGuard::TryAdoptApproval(
        std::uint64_t candidate_read_rev,
        std::size_t candidate_observed_count
    ) {
    DynamicRestrictionGuardResult out;
    out.read_dependency_rev = candidate_read_rev;
    out.current_dependency_rev = restriction_rev_;

    if (candidate_read_rev != restriction_rev_ || candidate_observed_count != restrictions_.size()) {
        out.approved = approved_;
        if (!restrictions_.empty()) out.new_restriction = *restrictions_.begin();
        out.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_REVISION_CONFLICT,
            "decide",
            "Active restriction dependency changed since candidate evaluation; re-evaluation required",
            out.new_restriction ? std::vector<core::CommonResourceRef>{*out.new_restriction}
                                : std::vector<core::CommonResourceRef>{},
            {core::CommonRecoveryAction{"re_evaluate_candidate", out.new_restriction, "model_task:request"}});
        return out;
    }

    if (!restrictions_.empty()) {
        out.approved = approved_;
        out.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RULE_REJECTED,
            "decide",
            "Approval disallowed while active restriction relations exist",
            {*restrictions_.begin()});
        return out;
    }

    approved_ = true;
    out.adopted = true;
    out.approved = true;
    return out;
}

std::optional<AnomalyCacheRecoveryService::Balance> AnomalyCacheRecoveryService::Query(
        kernel::PersistentIdentity resource, core::u32 field) const {
    const auto found = balances_.find({resource, field});
    return found == balances_.end() ? std::nullopt : std::optional(found->second);
}

AnomalyRecoveryReport AnomalyCacheRecoveryService::Rebuild(const kernel::WorldCheckpoint& boundary,
        kernel::PersistentIdentity resource, core::u32 field, bool authorized, const core::CommonResourceRef& target) {
    AnomalyRecoveryReport result;
    if (!authorized) {
        result.error = core::CommonServiceError::Make(core::ServiceErrorCode::WL_AUTH_DENIED, "recover", "Cache recovery denied", {target});
        return result;
    }
    const auto entity = boundary.entities.find(resource);
    const auto absent = [&] {
        result.error = core::CommonServiceError::Make(core::ServiceErrorCode::WL_PERSISTENCE_FAILED, "recover",
                                                      "Missing or invalid resource or reservation in adopted boundary", {target});
        return result;
    };
    if (entity == boundary.entities.end()) return absent();
    const auto stored = entity->second.fields.find(field);
    if (stored == entity->second.fields.end()) return absent();
    const auto* available = std::get_if<core::i64>(&stored->second.StorageValue());
    if (!available) return absent();
    Balance value{boundary.revision, *available, 0};
    for (const auto& [id, action] : boundary.active_actions) {
        (void)id;
        for (const auto& reservation : action.reservations) {
            if (reservation.entity != resource || reservation.field_id != field) continue;
            const auto* delta = std::get_if<core::i64>(&reservation.value.StorageValue());
            if (reservation.operation != kernel::MutationOp::ADD || !delta || *delta > 0 ||
                *delta < value.reserved - (std::numeric_limits<core::i64>::max)()) return absent();
            value.reserved -= *delta;
        }
    }
    const auto old = Query(resource, field);
    result.anomaly_detected = !old || old->available != value.available || old->reserved != value.reserved;
    balances_.insert_or_assign({resource, field}, value);
    const auto retained = Query(resource, field);
    result.rebuilt_ok = retained == value;
    result.available_after = retained->available;
    result.reserved_after = retained->reserved;
    result.sampling_coverage = "authoritative_boundary";
    return result;
}

EvolutionChangeCoordinator::CompoundChangeClassification EvolutionChangeCoordinator::ClassifyAndCheckCompoundChange(
        bool touches_content,
        bool touches_model_binding,
        const std::map<std::string, AdoptionMode>& policy_by_category,
        bool manual_confirmed
    ) {
    CompoundChangeClassification out;
    if (touches_content) out.actual_categories.push_back("content");
    if (touches_model_binding) out.actual_categories.push_back("model_binding");
    for (const auto& cat : out.actual_categories) {
        const auto it = policy_by_category.find(cat);
        if (it == policy_by_category.end() || it->second == AdoptionMode::MANUAL_CONFIRM) {
            out.requires_manual_confirmation = true;
        }
    }
    out.adopted = !out.requires_manual_confirmation || manual_confirmed;
    return out;
}

std::optional<core::CommonServiceError> EvolutionChangeCoordinator::ValidateEvolutionPreservation(
        const std::set<std::string>& existing_unique_items,
        const std::set<std::string>& candidate_new_unique_items,
        const std::set<std::string>& active_reservations,
        const std::set<std::string>& candidate_retained_reservations,
        const core::CommonResourceRef& target
    ) {
    for (const auto& item : candidate_new_unique_items) {
        if (existing_unique_items.contains(item)) {
            return core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CONTENT_CONFLICT,
                "check",
                "Evolution candidate attempted duplicate generation of unique resource '" + item + "'",
                {target});
        }
    }
    for (const auto& r : active_reservations) {
        if (!candidate_retained_reservations.contains(r)) {
            return core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED,
                "check",
                "Evolution candidate dropped active reservation '" + r + "'",
                {target});
        }
    }
    return std::nullopt;
}

} // namespace worldloom::package
