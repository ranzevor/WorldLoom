#include <worldloom/kernel/branch_history_lifecycle_service.hpp>

namespace worldloom::kernel {

void BranchAndAdoptionService::SeedSourceBranch(BranchContextState b) {
    const u64 branch_seq = ++next_branch_seq_;
    auto rt = std::make_unique<WorldRuntime>(
        WorldAddress{world_id_, branch_seq}, 1, static_cast<WorldTime>(b.t), 1, 1);
    detail_bhl::InstallBranchRules(*rt);

    const std::map<u32, PropertyValue> fields{
        {detail_bhl::kBranchFieldTime, PropertyValue(b.t)},
        {detail_bhl::kBranchFieldCounter, PropertyValue(b.c)},
        {detail_bhl::kBranchFieldInputX, PropertyValue(b.x)},
        {detail_bhl::kBranchFieldResourceR, PropertyValue(b.resource_r)},
        {detail_bhl::kBranchFieldGold, PropertyValue(b.gold)},
        {detail_bhl::kBranchFieldStock, PropertyValue(b.stock)},
        {detail_bhl::kBranchFieldDefVersion, PropertyValue(b.definition_version)},
    };
    static_cast<void>(rt->CreateEntity(detail_bhl::kBranchRootEntity, fields));

    for (auto& act : b.actions) {
        if (!act.completed && act.kernel_action_id == 0) {
            ActionRequest req;
            req.address = rt->GetAddress();
            req.actor = detail_bhl::kBranchRootEntity;
            req.rule_id = detail_bhl::kRuleBranchLongAction;
            req.parameters = "0|0";
            const auto rec = rt->StartLongAction(req);
            if (rec.Succeeded()) {
                act.kernel_action_id = rec.action_id;
            }
        }
    }

    BranchEntry entry;
    entry.state = std::move(b);
    entry.runtime = std::move(rt);
    entry.boundary_checkpoints[entry.state.source_revision] = entry.runtime->ExportCheckpoint();
    entry.boundary_checkpoints[static_cast<u64>(entry.state.t > 0 ? entry.state.t : 0)] =
        entry.boundary_checkpoints[entry.state.source_revision];
    if (entry.state.t == 0) {
        entry.boundary_checkpoints[1] = entry.boundary_checkpoints[entry.state.source_revision];
    }

    slot_to_branch_[entry.state.metadata_slot] = entry.state.stable_branch_id;
    branches_[entry.state.stable_branch_id] = std::move(entry);
}

const WorldRuntime* BranchAndAdoptionService::GetBranchRuntime(std::string_view stable_branch_id) const noexcept {
    const auto it = branches_.find(std::string(stable_branch_id));
    return it == branches_.end() ? nullptr : it->second.ActiveRuntime();
}

WorldRuntime* BranchAndAdoptionService::GetBranchRuntime(std::string_view stable_branch_id) noexcept {
    const auto it = branches_.find(std::string(stable_branch_id));
    return it == branches_.end() ? nullptr : it->second.ActiveRuntime();
}

void BranchAndAdoptionService::BindLiveWorldRuntime(
        std::string stable_branch_id,
        WorldRuntime* live_runtime,
        std::uint64_t metadata_slot) {
    if (live_runtime == nullptr) return;
    BranchEntry entry;
    entry.state.stable_branch_id = stable_branch_id;
    entry.state.metadata_slot = metadata_slot;
    entry.state.source_revision = live_runtime->GetRevision();
    entry.state.t = live_runtime->GetWorldTime();
    entry.live_runtime = live_runtime;
    entry.fork_base_checkpoint = live_runtime->ExportCheckpoint();
    entry.boundary_checkpoints[entry.state.source_revision] = *entry.fork_base_checkpoint;
    if (metadata_slot != 0) slot_to_branch_[metadata_slot] = stable_branch_id;
    branches_[std::move(stable_branch_id)] = std::move(entry);
}

std::optional<BranchContextState> BranchAndAdoptionService::CreateBranchFromRuntime(
        std::string_view src_branch_id,
        std::string new_branch_id,
        WorldAddress child_address,
        std::unique_ptr<WorldRuntime>* out_cloned_runtime,
        core::CommonServiceError* err_out) {
    const auto sit = branches_.find(std::string(src_branch_id));
    if (sit == branches_.end() || sit->second.ActiveRuntime() == nullptr) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide",
                "Source branch runtime not found for live fork", {});
        }
        return std::nullopt;
    }
    const WorldRuntime* src_rt = sit->second.ActiveRuntime();
    std::unique_ptr<WorldRuntime> cloned;
    std::string clone_err;
    const ErrorCode rc = src_rt->CloneForBranch(child_address, &cloned, &clone_err);
    if (rc != ErrorCode::SUCCESS || !cloned) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_EXECUTION_FAILED, "execute",
                clone_err.empty() ? "WorldRuntime::CloneForBranch failed" : clone_err, {});
        }
        return std::nullopt;
    }
    const WorldCheckpoint base_cp = src_rt->ExportCheckpoint();
    BranchEntry child;
    child.state.stable_branch_id = new_branch_id;
    child.state.source_branch_id = std::string(src_branch_id);
    child.state.source_revision = base_cp.revision;
    child.state.t = base_cp.time;
    child.fork_base_checkpoint = base_cp;
    child.boundary_checkpoints[base_cp.revision] = base_cp;
    if (out_cloned_runtime != nullptr) {
        child.live_runtime = cloned.get();
        *out_cloned_runtime = std::move(cloned);
    } else {
        child.runtime = std::move(cloned);
    }
    const BranchContextState out_state = child.state;
    branches_[std::move(new_branch_id)] = std::move(child);
    return out_state;
}

RuntimeBranchAdoptionPlan BranchAndAdoptionService::PlanRuntimeBranchAdoption(
        std::string_view target_branch_id,
        std::string_view source_branch_id) const {
    RuntimeBranchAdoptionPlan plan;
    const auto tit = branches_.find(std::string(target_branch_id));
    const auto sit = branches_.find(std::string(source_branch_id));
    if (tit == branches_.end() || sit == branches_.end() ||
        tit->second.ActiveRuntime() == nullptr || sit->second.ActiveRuntime() == nullptr) {
        plan.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide",
            "Target or source branch runtime missing for adoption plan", {});
        return plan;
    }
    const WorldCheckpoint target_cp = tit->second.ActiveRuntime()->ExportCheckpoint();
    const WorldCheckpoint source_cp = sit->second.ActiveRuntime()->ExportCheckpoint();
    const WorldCheckpoint base_cp = sit->second.fork_base_checkpoint.value_or(target_cp);

    auto find_field = [](const EntityState* ent, u32 fid) -> const PropertyValue* {
        if (!ent) return nullptr;
        const auto it = ent->fields.find(fid);
        return it == ent->fields.end() ? nullptr : &it->second;
    };
    auto opt_eq = [](const PropertyValue* a, const PropertyValue* b) {
        if (!a && !b) return true;
        if (!a || !b) return false;
        return *a == *b;
    };

    std::set<PersistentIdentity> all_entities;
    for (const auto& [eid, _] : base_cp.entities) all_entities.insert(eid);
    for (const auto& [eid, _] : target_cp.entities) all_entities.insert(eid);
    for (const auto& [eid, _] : source_cp.entities) all_entities.insert(eid);

    for (const auto& eid : all_entities) {
        const auto bit = base_cp.entities.find(eid);
        const auto t_it = target_cp.entities.find(eid);
        const auto s_it = source_cp.entities.find(eid);
        const EntityState* b_ent = (bit == base_cp.entities.end()) ? nullptr : &bit->second;
        const EntityState* t_ent = (t_it == target_cp.entities.end()) ? nullptr : &t_it->second;
        const EntityState* s_ent = (s_it == source_cp.entities.end()) ? nullptr : &s_it->second;
        if (!t_ent && !s_ent) continue;
        if (t_ent && s_ent && t_ent->fields == s_ent->fields) continue;
        if (!t_ent && s_ent) {
            if (b_ent != nullptr) {
                plan.conflicts.push_back("entity:" + std::to_string(eid.value) + ":deleted_on_target_modified_on_source");
            } else {
                for (const auto& [fid, val] : s_ent->fields) {
                    plan.candidate_mutations.push_back(StateMutation{eid, fid, MutationOp::SET, val});
                }
            }
            continue;
        }
        if (t_ent && !s_ent) {
            if (b_ent != nullptr && t_ent->fields != b_ent->fields) {
                plan.conflicts.push_back("entity:" + std::to_string(eid.value) + ":modified_on_target_deleted_on_source");
            }
            continue;
        }
        std::set<u32> fids;
        if (b_ent) for (const auto& [fid, _] : b_ent->fields) fids.insert(fid);
        for (const auto& [fid, _] : t_ent->fields) fids.insert(fid);
        for (const auto& [fid, _] : s_ent->fields) fids.insert(fid);
        for (const u32 fid : fids) {
            const auto* bf = find_field(b_ent, fid);
            const auto* tf = find_field(t_ent, fid);
            const auto* sf = find_field(s_ent, fid);
            if (opt_eq(tf, sf)) continue;
            if (opt_eq(tf, bf)) {
                if (sf) {
                    plan.candidate_mutations.push_back(StateMutation{eid, fid, MutationOp::SET, *sf});
                }
            } else if (opt_eq(sf, bf)) {
                // Only target changed; keep target.
            } else {
                plan.conflicts.push_back(
                    "entity:" + std::to_string(eid.value) + ":field:" + std::to_string(fid) + ":divergent_write");
            }
        }
    }

    if (!plan.conflicts.empty()) {
        plan.compatible = false;
        plan.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CONTENT_CONFLICT, "decide",
            "Runtime branch adoption has " + std::to_string(plan.conflicts.size()) + " semantic conflict(s)", {});
        return plan;
    }
    plan.compatible = true;
    return plan;
}

bool BranchAndAdoptionService::ApplyRuntimeBranchAdoption(
        std::string_view target_branch_id,
        std::string_view source_branch_id,
        core::CommonServiceError* err_out) {
    const auto plan = PlanRuntimeBranchAdoption(target_branch_id, source_branch_id);
    if (!plan.compatible) {
        if (err_out && plan.error) *err_out = *plan.error;
        return false;
    }
    auto tit = branches_.find(std::string(target_branch_id));
    if (tit == branches_.end() || tit->second.ActiveRuntime() == nullptr) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "execute", "Target branch runtime missing", {});
        }
        return false;
    }
    WorldRuntime* target_rt = tit->second.ActiveRuntime();
    if (plan.candidate_mutations.empty()) return true;

    const auto existing = target_rt->Snapshot();
    std::map<PersistentIdentity, std::map<u32, PropertyValue>> to_create;
    std::vector<StateMutation> to_update;
    for (const auto& m : plan.candidate_mutations) {
        if (!existing.HasEntity(m.entity)) {
            to_create[m.entity][m.field_id] = m.value;
        } else {
            to_update.push_back(m);
        }
    }
    for (const auto& [eid, fields] : to_create) {
        const auto cr = target_rt->CreateEntity(eid, fields);
        if (!cr.Succeeded()) {
            if (err_out) {
                *err_out = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_EXECUTION_FAILED, "execute",
                    "Failed to create adopted branch entity", {});
            }
            return false;
        }
    }
    if (!to_update.empty()) {
        auto tx = target_rt->BeginTransaction();
        for (const auto& m : to_update) {
            const ErrorCode sc = target_rt->SetFieldInTx(tx, m.entity, m.field_id, m.value);
            if (sc != ErrorCode::SUCCESS) {
                if (err_out) {
                    *err_out = core::CommonServiceError::Make(
                        core::ServiceErrorCode::WL_EXECUTION_FAILED, "execute",
                        "Failed to stage adopted branch mutation", {});
                }
                return false;
            }
        }
        const ErrorCode cc = target_rt->CommitTransaction(tx);
        if (cc != ErrorCode::SUCCESS) {
            if (err_out) {
                *err_out = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_REVISION_CONFLICT, "execute",
                    "Target world revision conflicted during branch adoption", {});
            }
            return false;
        }
    }
    tit->second.state.source_revision = target_rt->GetRevision();
    tit->second.state.t = target_rt->GetWorldTime();
    return true;
}

bool BranchAndAdoptionService::ExportBranchCheckpoint(
        std::string_view stable_branch_id,
        WorldCheckpoint* out_checkpoint,
        std::vector<u8>* out_wlc1) const {
    const auto it = branches_.find(std::string(stable_branch_id));
    if (it == branches_.end() || it->second.ActiveRuntime() == nullptr) return false;
    const WorldCheckpoint cp = it->second.ActiveRuntime()->ExportCheckpoint();
    if (out_checkpoint != nullptr) *out_checkpoint = cp;
    if (out_wlc1 != nullptr) {
        return WorldCheckpointCodec::Encode(cp, out_wlc1) == ErrorCode::SUCCESS;
    }
    return true;
}

std::optional<BranchContextState> BranchAndAdoptionService::GetBranchByStableRef(
        std::string_view stable_branch_id,
        core::CommonServiceError* err_out) const {
    const auto it = branches_.find(std::string(stable_branch_id));
    if (it == branches_.end()) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "read", "Branch not found", {});
        }
        return std::nullopt;
    }
    if (!it->second.state.source_archive_available) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_PERSISTENCE_FAILED,
                "read",
                "Missing source boundary required to materialize archived branch context",
                {core::CommonResourceRef{authority_, "branch", std::string(stable_branch_id)}},
                {core::CommonRecoveryAction{"restore_source_boundary", std::nullopt, "world:restore"}});
        }
        return std::nullopt;
    }
    return ProjectBranchState(it->second);
}

void BranchAndAdoptionService::SetSourceArchiveAvailable(std::string_view stable_branch_id, bool avail) {
    const auto it = branches_.find(std::string(stable_branch_id));
    if (it != branches_.end()) it->second.state.source_archive_available = avail;
}

std::int64_t BranchAndAdoptionService::QueryY(std::string_view stable_branch_id) const {
    const auto& entry = branches_.at(std::string(stable_branch_id));
    const auto snap = entry.runtime->Snapshot();
    const i64 x = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldInputX)
        .value_or(entry.state.x);
    const std::string def_v =
        detail_bhl::ReadTextField(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldDefVersion)
            .value_or(entry.state.definition_version);
    return (def_v == "V2") ? (2 * x) : x;
}

bool BranchAndAdoptionService::StartBranchLongAction(
        std::string_view stable_branch_id,
        std::string action_id,
        std::int64_t duration,
        std::int64_t cost_r,
        std::int64_t reward_c) {
    auto it = branches_.find(std::string(stable_branch_id));
    if (it == branches_.end() || !it->second.runtime) return false;
    auto& entry = it->second;
    ActionRequest req;
    req.address = entry.runtime->GetAddress();
    req.actor = detail_bhl::kBranchRootEntity;
    req.rule_id = detail_bhl::kRuleBranchLongAction;
    req.parameters = std::to_string(cost_r) + "|" + std::to_string(reward_c);
    const auto rec = entry.runtime->StartLongAction(req);
    if (!rec.Succeeded()) return false;

    InFlightBranchAction act;
    act.action_id = std::move(action_id);
    act.start_time = entry.runtime->GetWorldTime();
    act.duration = duration;
    act.cost_paid = cost_r;
    act.completed = false;
    act.origin_source = std::string(stable_branch_id);
    act.kernel_action_id = rec.action_id;
    entry.state.actions.push_back(std::move(act));
    SyncCachedFromRuntime(entry);
    return true;
}

void BranchAndAdoptionService::AdvanceBranchCounter(std::string_view stable_branch_id, std::int64_t delta_ticks) {
    auto& entry = branches_.at(std::string(stable_branch_id));
    for (std::int64_t i = 0; i < delta_ticks; ++i) {
        ActionRequest req;
        req.address = entry.runtime->GetAddress();
        req.actor = detail_bhl::kBranchRootEntity;
        req.rule_id = detail_bhl::kRuleBranchStep;
        req.parameters = "1";
        const auto step_receipt = entry.runtime->SubmitAction(req);
        if (!step_receipt.Succeeded()) break;

        const WorldTime now = entry.runtime->GetWorldTime();
        for (auto& act : entry.state.actions) {
            if (!act.completed && now >= (act.start_time + act.duration)) {
                if (act.kernel_action_id != 0) {
                    const auto fin = entry.runtime->AdvanceLongAction(
                        act.kernel_action_id, ActionState::COMPLETED, now);
                    if (fin.Succeeded() && fin.state == ActionState::COMPLETED) {
                        act.completed = true;
                    }
                } else {
                    act.completed = true;
                }
            }
        }
        const u64 step_idx = static_cast<u64>(now > 0 ? now : 0);
        entry.boundary_checkpoints[step_idx] = entry.runtime->ExportCheckpoint();
    }
    SyncCachedFromRuntime(entry);
    entry.state.step_log.push_back("advance_to_t=" + std::to_string(entry.state.t));
}

std::optional<BranchContextState> BranchAndAdoptionService::CreateBranchFromBoundary(
        std::string_view src_branch_id,
        std::string new_branch_id,
        std::uint64_t slot,
        std::uint64_t fixed_rev,
        std::string target_def_version,
        std::string target_policy,
        bool has_policy_selected,
        bool has_required_migration,
        bool authorized,
        bool inherit_world_actions,
        core::CommonServiceError* err_out) {
    if (!authorized) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_AUTH_DENIED, "accept", "Unauthorized branch creation", {});
        }
        return std::nullopt;
    }
    const auto src_it = branches_.find(std::string(src_branch_id));
    if (src_it == branches_.end()) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Source branch not found", {});
        }
        return std::nullopt;
    }
    const auto& src_entry = src_it->second;
    const auto& src = src_entry.state;
    if (!has_policy_selected) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED, "accept", "Missing branch policy selection", {});
        }
        return std::nullopt;
    }
    if (target_def_version != src.definition_version && !has_required_migration) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CAPABILITY_MISSING,
                "check",
                "Missing semantic mapping/migration for target branch definition version",
                {});
        }
        return std::nullopt;
    }

    WorldCheckpoint base_cp = src_entry.runtime->ExportCheckpoint();
    if (const auto cp_it = src_entry.boundary_checkpoints.find(fixed_rev);
        cp_it != src_entry.boundary_checkpoints.end()) {
        base_cp = cp_it->second;
    }

    const u64 child_branch_seq = ++next_branch_seq_;
    const WorldAddress child_addr{base_cp.address.world_id, child_branch_seq};

    std::unique_ptr<WorldRuntime> parent_at_boundary;
    if (WorldRuntime::CreateFromCheckpoint(
            base_cp, detail_bhl::MakeBranchInstallation(base_cp), &parent_at_boundary) != ErrorCode::SUCCESS) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_PERSISTENCE_FAILED, "accept", "Failed to materialize boundary checkpoint", {});
        }
        return std::nullopt;
    }

    std::unique_ptr<WorldRuntime> child_rt;
    if (parent_at_boundary->CloneForBranch(child_addr, &child_rt) != ErrorCode::SUCCESS) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_PERSISTENCE_FAILED, "accept", "Failed to clone branch runtime", {});
        }
        return std::nullopt;
    }

    // Apply migrated definition version onto the cloned branch runtime
    if (target_def_version != src.definition_version) {
        auto tx = child_rt->BeginTransaction();
        static_cast<void>(child_rt->SetFieldInTx(
            tx, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldDefVersion, PropertyValue(target_def_version)));
        static_cast<void>(child_rt->CommitTransaction(tx));
    }

    // If caller explicitly declined inheriting active world actions, cancel cloned active actions
    if (!inherit_world_actions) {
        const auto cloned_cp = child_rt->ExportCheckpoint();
        for (const auto& [aid, active] : cloned_cp.active_actions) {
            (void)active;
            static_cast<void>(child_rt->AdvanceLongAction(aid, ActionState::CANCELLED, child_rt->GetWorldTime()));
        }
    }

    BranchEntry child_entry;
    child_entry.runtime = std::move(child_rt);
    child_entry.state.stable_branch_id = std::move(new_branch_id);
    child_entry.state.metadata_slot = slot;
    child_entry.state.source_branch_id = src.stable_branch_id;
    child_entry.state.source_revision = fixed_rev;
    child_entry.state.definition_version = std::move(target_def_version);
    child_entry.state.completion_policy = std::move(target_policy);
    if (inherit_world_actions) {
        for (const auto& act : src.actions) {
            if (act.start_time <= child_entry.runtime->GetWorldTime()) {
                child_entry.state.actions.push_back(act);
            }
        }
    }
    child_entry.state.step_log.push_back(
        "fork_from:" + child_entry.state.source_branch_id + "@r" + std::to_string(fixed_rev));
    SyncCachedFromRuntime(child_entry);
    child_entry.boundary_checkpoints[fixed_rev] = child_entry.runtime->ExportCheckpoint();

    BranchContextState projected = ProjectBranchState(child_entry);
    slot_to_branch_[slot] = child_entry.state.stable_branch_id;
    branches_.emplace(child_entry.state.stable_branch_id, std::move(child_entry));
    return projected;
}

core::CommonToolResult BranchAndAdoptionService::CombineBranchStockTransfers(
        std::string_view target_branch_id,
        const std::vector<std::pair<std::int64_t, std::int64_t>>& gold_stock_deltas, // (+gold, -stock_delta)
        bool independent_issuance,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx
    ) {
    auto& entry = branches_.at(std::string(target_branch_id));
    const core::Value input = core::common_detail::MakeObject(core::Value::Object{
        {"target", core::Value{std::string(target_branch_id)}},
        {"count", core::Value{core::FormatRevisionU64(gold_stock_deltas.size())}},
    });
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_apply_branch_adoption", actor, ctx, input, auth_, "branch:adopt", {ctx.scope.project});
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    std::int64_t total_dg = 0;
    std::int64_t total_ds = 0;
    for (const auto& [dg, ds] : gold_stock_deltas) {
        total_dg += dg;
        if (!independent_issuance) total_ds += ds;
    }

    const auto boundary = entry.runtime->CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> candidate;
    if (entry.runtime->CloneForCheckpoint(boundary.checkpoint, &candidate) != ErrorCode::SUCCESS) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_PERSISTENCE_FAILED, "decide", "Failed to clone branch candidate", {ctx.scope.project}),
            std::nullopt, {}, &fail);
        return fail;
    }

    ActionRequest req;
    req.address = candidate->GetAddress();
    req.actor = detail_bhl::kBranchRootEntity;
    req.rule_id = detail_bhl::kRuleBranchStockTransfer;
    req.parameters = std::to_string(total_dg) + "|" + std::to_string(total_ds);
    const auto action_receipt = candidate->SubmitAction(req);
    if (!action_receipt.Succeeded() || action_receipt.state != ActionState::COMPLETED) {
        const auto snap = entry.runtime->Snapshot();
        const i64 cur_stock = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldStock)
            .value_or(entry.state.stock);
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED,
                "decide",
                "Combined branch deltas violate non-negative shared stock (" + std::to_string(cur_stock + total_ds) + ")",
                {ctx.scope.project}),
            std::nullopt, {}, &fail);
        return fail;
    }

    const ErrorCode commit_code = entry.runtime->CommitCandidateIfUnchanged(boundary, *candidate);
    if (commit_code != ErrorCode::SUCCESS) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide", "Branch modified concurrently before adoption", {ctx.scope.project}),
            std::nullopt, {}, &fail);
        return fail;
    }

    SyncCachedFromRuntime(entry);
    const core::CommonTypedValue data{
        core::CommonVersionRef{core::CommonResourceRef{authority_, "schema", "TypedValue"}, "1", "sha256:s"},
        core::common_detail::MakeObject(core::Value::Object{
            {"gold", core::Value{std::to_string(entry.state.gold)}},
            {"stock", core::Value{std::to_string(entry.state.stock)}},
        })};
    return ops_.RecordAdoptionApplied(
        op_ref,
        core::CommonResourceRef{authority_, "adoption_decision", "dec-" + op_ref.id},
        {core::CommonSnapshotRef{core::CommonResourceRef{authority_, "branch", std::string(target_branch_id)},
                                 core::FormatRevisionU64(entry.runtime->GetRevision())}},
        {core::CommonResourceRef{authority_, "branch_receipt", "brec-" + op_ref.id}},
        {}, data, {});
}

SlotMergeResult BranchAndAdoptionService::EvaluateRuntimeFieldMerge(
        std::string_view base_branch_id,
        std::string_view left_branch_id,
        std::string_view right_branch_id,
        PersistentIdentity entity,
        u32 field_id
    ) const {
    SlotMergeResult res;
    const auto* base_rt = GetBranchRuntime(base_branch_id);
    const auto* left_rt = GetBranchRuntime(left_branch_id);
    const auto* right_rt = GetBranchRuntime(right_branch_id);
    if (!base_rt || !left_rt || !right_rt) {
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "check", "Branch runtime missing for merge", {});
        return res;
    }
    const i64 bv = detail_bhl::ReadI64Field(base_rt->Snapshot(), entity, field_id).value_or(0);
    const i64 lv = detail_bhl::ReadI64Field(left_rt->Snapshot(), entity, field_id).value_or(bv);
    const i64 rv = detail_bhl::ReadI64Field(right_rt->Snapshot(), entity, field_id).value_or(bv);
    if (lv != bv && rv != bv && lv != rv) {
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CONTENT_CONFLICT, "check", "Conflicting concurrent modifications on WorldRuntime field", {});
        return res;
    }
    res.ok = true;
    res.merged_value = (lv == bv) ? rv : lv;
    return res;
}

SlotMergeResult BranchAndAdoptionService::EvaluateSlotMerge(
        std::int64_t base_value,
        const SlotCandidateDelta& left,
        const SlotCandidateDelta& right,
        bool has_identity_mapping,
        bool has_op_composition_rule) {
    SlotMergeResult res;
    if (left.persistent_identity != right.persistent_identity && !has_identity_mapping) {
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CONTENT_CONFLICT,
            "check",
            "Same container slot holds distinct persistent identities without explicit mapping",
            {});
        return res;
    }
    if (left.birth_origin != right.birth_origin && !has_identity_mapping) {
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CONTENT_CONFLICT,
            "check",
            "Distinct object birth origins collide in same slot",
            {});
        return res;
    }
    if (left.unit != right.unit || left.value_type != right.value_type) {
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CAPABILITY_MISSING,
            "check",
            "Incompatible unit or field type across branch deltas",
            {});
        return res;
    }
    if (left.op_kind != right.op_kind && !has_op_composition_rule) {
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RULE_REJECTED,
            "check",
            "Conflicting operation semantics (SET vs ADD) without composition policy",
            {});
        return res;
    }
    std::int64_t v = base_value;
    if (left.op_kind == SlotOpKind::ADD_DELTA && right.op_kind == SlotOpKind::ADD_DELTA) {
        v = base_value + left.operand + right.operand;
    } else if (left.op_kind == SlotOpKind::SET_EXACT && right.op_kind == SlotOpKind::SET_EXACT &&
               left.operand == right.operand) {
        v = left.operand;
    } else if (!has_op_composition_rule) {
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CONTENT_CONFLICT, "check", "Incompatible SET values", {});
        return res;
    } else {
        v = base_value + left.operand + right.operand;
    }
    res.ok = true;
    res.merged_value = v;
    return res;
}

FieldMergeOutcome BranchAndAdoptionService::MergeFieldFixtures(
        const std::vector<std::pair<std::string, std::string>>& target_items,
        const std::vector<std::pair<std::string, std::string>>& source_items,
        std::size_t max_capacity,
        bool reject_duplicate_keys,
        bool obligation_changed_since_candidate
    ) {
    FieldMergeOutcome out;
    if (obligation_changed_since_candidate) {
        out.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_REVISION_CONFLICT,
            "decide",
            "Related resource or obligation changed before adoption; re-check candidate",
            {});
        return out;
    }
    auto ingest = [&](const std::vector<std::pair<std::string, std::string>>& vec, std::string_view src_tag) -> bool {
        std::set<std::string> local_keys;
        for (const auto& [k, v] : vec) {
            if (!local_keys.insert(k).second && reject_duplicate_keys) {
                out.error = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_SCHEMA_INVALID,
                    "accept",
                    "Duplicate key in fixture: " + k,
                    {});
                return false;
            }
            out.merged_fields[k] = v;
            out.sources.push_back(std::string(src_tag) + ":" + k);
        }
        return true;
    };
    if (!ingest(target_items, "target") || !ingest(source_items, "source")) {
        return out;
    }
    if (out.merged_fields.size() > max_capacity) {
        out.merged_fields.clear();
        out.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_BUDGET_EXHAUSTED,
            "check",
            "Merged field count exceeds container capacity",
            {});
        return out;
    }
    out.ok = true;
    return out;
}

void BranchAndAdoptionService::SyncCachedFromRuntime(BranchAndAdoptionService::BranchEntry& entry) {
    if (!entry.runtime) return;
    const auto snap = entry.runtime->Snapshot();
    entry.state.t = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldTime)
        .value_or(static_cast<i64>(snap.time));
    entry.state.c = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldCounter)
        .value_or(entry.state.c);
    entry.state.x = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldInputX)
        .value_or(entry.state.x);
    entry.state.resource_r = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldResourceR)
        .value_or(entry.state.resource_r);
    entry.state.gold = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldGold)
        .value_or(entry.state.gold);
    entry.state.stock = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldStock)
        .value_or(entry.state.stock);
    if (const auto dv = detail_bhl::ReadTextField(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldDefVersion)) {
        entry.state.definition_version = *dv;
    }
}

BranchContextState BranchAndAdoptionService::ProjectBranchState(const BranchAndAdoptionService::BranchEntry& entry) {
    BranchContextState out = entry.state;
    if (entry.runtime) {
        const auto snap = entry.runtime->Snapshot();
        out.t = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldTime)
            .value_or(static_cast<i64>(snap.time));
        out.c = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldCounter)
            .value_or(out.c);
        out.x = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldInputX)
            .value_or(out.x);
        out.resource_r = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldResourceR)
            .value_or(out.resource_r);
        out.gold = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldGold)
            .value_or(out.gold);
        out.stock = detail_bhl::ReadI64Field(snap, detail_bhl::kBranchRootEntity, detail_bhl::kBranchFieldStock)
            .value_or(out.stock);
    }
    return out;
}

HistoryAndRecomputeService::HistoryAndRecomputeService(std::string authority): authority_(std::move(authority)), auth_(authority_), ops_(authority_) {
    runtime_ = std::make_unique<WorldRuntime>(WorldAddress{1, 1}, 1, 10, 1, 1);
    detail_bhl::InstallHistoryRules(*runtime_);

    HistoryRevisionSnapshot r1;
    r1.revision = 1;
    r1.world_time = 10;
    r1.founded_time = 2;
    r1.resource = 3;
    r1.obligation_due_time = 12;
    r1.n_accumulated = 4;

    const std::map<u32, PropertyValue> init_fields{
        {detail_bhl::kHistFieldWorldTime, PropertyValue(r1.world_time)},
        {detail_bhl::kHistFieldFoundedTime, PropertyValue(r1.founded_time)},
        {detail_bhl::kHistFieldTownName, PropertyValue(r1.town_name)},
        {detail_bhl::kHistFieldResource, PropertyValue(r1.resource)},
        {detail_bhl::kHistFieldDueTime, PropertyValue(r1.obligation_due_time)},
        {detail_bhl::kHistFieldNAccumulated, PropertyValue(r1.n_accumulated)},
        {detail_bhl::kHistFieldDepRev, PropertyValue(static_cast<u64>(r1.dependency_rev))},
        {detail_bhl::kHistFieldEligible, PropertyValue(false)},
    };
    static_cast<void>(runtime_->CreateEntity(detail_bhl::kHistRootEntity, init_fields));
    RecordCheckpointLocked(1u, r1);
    latest_rev_ = 1u;
}

std::optional<std::vector<u8>> HistoryAndRecomputeService::GetEncodedCheckpoint(std::uint64_t rev) const {
    const auto it = revision_wlc1_.find(rev);
    if (it == revision_wlc1_.end()) return std::nullopt;
    return it->second;
}

std::optional<std::string> HistoryAndRecomputeService::QueryActorBKnowledgeOfT2(
        std::uint64_t rev,
        bool query_historic_state_at_t2
    ) const {
    const auto& snap = revisions_.at(rev);
    if (query_historic_state_at_t2) {
        if (!snap.b_learned_at_time.has_value() || *snap.b_learned_at_time > 2) {
            return std::nullopt; // At t=2, actor B did not yet know A's birthplace.
        }
    }
    return snap.b_knows_birthplace;
}

bool HistoryAndRecomputeService::CompleteBirthplace(
        std::string city,
        std::string source_note,
        bool allow_conflict_override,
        core::CommonServiceError* err_out) {
    const auto& cur = revisions_.at(latest_rev_);
    if (cur.a_birthplace.has_value() && *cur.a_birthplace != city && !allow_conflict_override) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CONTENT_CONFLICT,
                "decide",
                "Proposed birthplace conflicts with confirmed history '" + *cur.a_birthplace + "'",
                {});
        }
        return false;
    }
    HistoryRevisionSnapshot next = cur;
    next.revision = ++latest_rev_;
    next.a_birthplace = std::move(city);
    next.a_birthplace_source = std::move(source_note);

    auto tx = runtime_->BeginTransaction();
    static_cast<void>(runtime_->SetFieldInTx(
        tx, detail_bhl::kHistRootEntity, detail_bhl::kHistFieldBirthplace, PropertyValue(*next.a_birthplace)));
    static_cast<void>(runtime_->SetFieldInTx(
        tx, detail_bhl::kHistRootEntity, detail_bhl::kHistFieldBirthplaceSource, PropertyValue(next.a_birthplace_source)));
    static_cast<void>(runtime_->CommitTransaction(tx));

    RecordCheckpointLocked(next.revision, next);
    return true;
}

void HistoryAndRecomputeService::RecordActorBLearnedBirthplace(std::int64_t learned_at_t) {
    const auto& cur = revisions_.at(latest_rev_);
    HistoryRevisionSnapshot next = cur;
    next.revision = ++latest_rev_;
    next.world_time = (std::max)(next.world_time, learned_at_t);
    next.b_knows_birthplace = next.a_birthplace;
    next.b_learned_at_time = learned_at_t;

    if (static_cast<WorldTime>(next.world_time) > runtime_->GetWorldTime()) {
        static_cast<void>(runtime_->AdvanceTime(static_cast<WorldTime>(next.world_time)));
    }
    auto tx = runtime_->BeginTransaction();
    if (next.b_knows_birthplace.has_value()) {
        static_cast<void>(runtime_->SetFieldInTx(
            tx, detail_bhl::kHistRootEntity, detail_bhl::kHistFieldBKnowsBirthplace, PropertyValue(*next.b_knows_birthplace)));
    }
    static_cast<void>(runtime_->SetFieldInTx(
        tx, detail_bhl::kHistRootEntity, detail_bhl::kHistFieldBLearnedTime, PropertyValue(learned_at_t)));
    static_cast<void>(runtime_->SetFieldInTx(
        tx, detail_bhl::kHistRootEntity, detail_bhl::kHistFieldWorldTime, PropertyValue(next.world_time)));
    static_cast<void>(runtime_->CommitTransaction(tx));

    RecordCheckpointLocked(next.revision, next);
}

void HistoryAndRecomputeService::SetArchiveDistrictDescription(std::string old_name) {
    const auto& cur = revisions_.at(latest_rev_);
    HistoryRevisionSnapshot next = cur;
    next.revision = ++latest_rev_;
    next.archive_old_district_name = std::move(old_name);

    auto tx = runtime_->BeginTransaction();
    static_cast<void>(runtime_->SetFieldInTx(
        tx, detail_bhl::kHistRootEntity, detail_bhl::kHistFieldArchiveDistrict, PropertyValue(next.archive_old_district_name)));
    static_cast<void>(runtime_->CommitTransaction(tx));

    RecordCheckpointLocked(next.revision, next);
}

void HistoryAndRecomputeService::RegisterInheritanceEligibility() {
    const auto& cur = revisions_.at(latest_rev_);
    HistoryRevisionSnapshot next = cur;
    next.revision = ++latest_rev_;
    next.a_eligible_registered = true;

    auto tx = runtime_->BeginTransaction();
    static_cast<void>(runtime_->SetFieldInTx(
        tx, detail_bhl::kHistRootEntity, detail_bhl::kHistFieldEligible, PropertyValue(true)));
    static_cast<void>(runtime_->CommitTransaction(tx));

    RecordCheckpointLocked(next.revision, next);
}

void HistoryAndRecomputeService::AdvanceDependencyRevision() {
    auto& cur = revisions_.at(latest_rev_);
    ++cur.dependency_rev;
    auto tx = runtime_->BeginTransaction();
    static_cast<void>(runtime_->SetFieldInTx(
        tx, detail_bhl::kHistRootEntity, detail_bhl::kHistFieldDepRev, PropertyValue(static_cast<u64>(cur.dependency_rev))));
    static_cast<void>(runtime_->CommitTransaction(tx));
    revision_checkpoints_[latest_rev_] = runtime_->ExportCheckpoint();
    std::vector<u8> bytes;
    if (WorldCheckpointCodec::Encode(revision_checkpoints_[latest_rev_], &bytes) == ErrorCode::SUCCESS) {
        revision_wlc1_[latest_rev_] = std::move(bytes);
    }
}

HistoryAndRecomputeService::RecomputePreview HistoryAndRecomputeService::PreviewHistoricalAddition(std::int64_t added_n) const {
    const auto& cur = revisions_.at(latest_rev_);
    const auto live_snap = runtime_->Snapshot();
    const i64 source_n = detail_bhl::ReadI64Field(
        live_snap, detail_bhl::kHistRootEntity, detail_bhl::kHistFieldNAccumulated).value_or(cur.n_accumulated);

    // Execute isolated candidate recomputation inside a cloned WorldRuntime without mutating runtime_.
    const WorldCheckpoint& cp = revision_checkpoints_.at(latest_rev_);
    std::unique_ptr<WorldRuntime> preview_rt;
    i64 preview_n = source_n + added_n;
    if (WorldRuntime::CreateFromCheckpoint(cp, detail_bhl::MakeHistoryInstallation(cp), &preview_rt) == ErrorCode::SUCCESS) {
        ActionRequest req;
        req.address = preview_rt->GetAddress();
        req.actor = detail_bhl::kHistRootEntity;
        req.rule_id = detail_bhl::kRuleHistAddAccumulated;
        req.parameters = std::to_string(added_n);
        const auto rec = preview_rt->SubmitAction(req);
        if (rec.Succeeded()) {
            preview_n = detail_bhl::ReadI64Field(
                preview_rt->Snapshot(), detail_bhl::kHistRootEntity, detail_bhl::kHistFieldNAccumulated)
                .value_or(preview_n);
        }
    }

    RecomputePreview p;
    p.source_n = source_n;
    p.preview_n = preview_n;
    p.external_op_executions = external_exec_count_; // Reading prior op O does not re-execute it.
    p.captured_dep_rev = cur.dependency_rev;
    return p;
}

void HistoryAndRecomputeService::SeedCompletedExternalOp(std::string op_id) {
    completed_external_ops_.insert(std::move(op_id));
    external_exec_count_ = completed_external_ops_.size();
}

void HistoryAndRecomputeService::RunCorrectiveExternalOp(std::string op_id) {
    if (completed_external_ops_.insert(std::move(op_id)).second) {
        ++external_exec_count_;
    }
}

core::CommonToolResult HistoryAndRecomputeService::AdoptRecomputeCandidate(
        std::int64_t target_n,
        std::uint64_t expected_dep_rev,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx
    ) {
    const core::Value input = core::common_detail::MakeObject(core::Value::Object{
        {"target_n", core::Value{std::to_string(target_n)}},
        {"expected_dep_rev", core::Value{core::FormatRevisionU64(expected_dep_rev)}},
    });
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_apply_history_change", actor, ctx, input, auth_, "history:adopt", {ctx.scope.project});
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    const auto& cur = revisions_.at(latest_rev_);
    if (expected_dep_rev != cur.dependency_rev) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT,
                "decide",
                "Related world relation or dependency changed since history candidate preparation",
                {ctx.scope.project}),
            std::nullopt, {}, &fail);
        return fail;
    }

    const auto boundary = runtime_->CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> candidate;
    if (runtime_->CloneForCheckpoint(boundary.checkpoint, &candidate) == ErrorCode::SUCCESS) {
        auto tx = candidate->BeginTransaction();
        static_cast<void>(candidate->SetFieldInTx(
            tx, detail_bhl::kHistRootEntity, detail_bhl::kHistFieldNAccumulated, PropertyValue(target_n)));
        static_cast<void>(candidate->CommitTransaction(tx));
        const ErrorCode adopt_code = runtime_->CommitCandidateIfUnchanged(boundary, *candidate);
        if (adopt_code != ErrorCode::SUCCESS) {
            core::CommonToolResult fail;
            (void)ops_.TransitionStatus(
                op_ref, core::OperationStatus::REJECTED, std::nullopt,
                core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide", "History head changed during adoption", {ctx.scope.project}),
                std::nullopt, {}, &fail);
            return fail;
        }
    }

    HistoryRevisionSnapshot next = cur;
    next.revision = ++latest_rev_;
    next.n_accumulated = detail_bhl::ReadI64Field(
        runtime_->Snapshot(), detail_bhl::kHistRootEntity, detail_bhl::kHistFieldNAccumulated).value_or(target_n);
    RecordCheckpointLocked(next.revision, next);

    const core::CommonTypedValue data{
        core::CommonVersionRef{core::CommonResourceRef{authority_, "schema", "TypedValue"}, "1", "sha256:s"},
        core::common_detail::MakeObject(core::Value::Object{
            {"n_accumulated", core::Value{std::to_string(next.n_accumulated)}},
            {"revision", core::Value{core::FormatRevisionU64(next.revision)}},
        })};
    return ops_.RecordAdoptionApplied(
        op_ref,
        core::CommonResourceRef{authority_, "adoption_decision", "dec-" + op_ref.id},
        {core::CommonSnapshotRef{ctx.scope.project, core::FormatRevisionU64(next.revision)}},
        {core::CommonResourceRef{authority_, "history_receipt", "hrec-" + op_ref.id}},
        {}, data, {});
}

void HistoryAndRecomputeService::RecordCheckpointLocked(std::uint64_t rev, HistoryRevisionSnapshot snap_view) {
    revisions_.insert_or_assign(rev, std::move(snap_view));
    const auto cp = runtime_->ExportCheckpoint();
    revision_checkpoints_[rev] = cp;
    std::vector<u8> bytes;
    if (WorldCheckpointCodec::Encode(cp, &bytes) == ErrorCode::SUCCESS) {
        revision_wlc1_[rev] = std::move(bytes);
    }
}

EntityLifecycleAndTopologyService::EntityLifecycleAndTopologyService(std::string authority): authority_(std::move(authority)), auth_(authority_), ops_(authority_) {
    runtime_ = std::make_unique<WorldRuntime>(
        WorldAddress{1, 1}, 1, 0, 1, 1, detail_bhl::MakeLifecycleRelationOptions());
    auto pending_fact = pending_fact_;
    auto pending_close = pending_close_id_;
    static_cast<void>(runtime_->RegisterRule(
        detail_bhl::kRuleLifeAddRelation,
        [pending_fact](const ActionSnapshot& snap) -> ActionEvaluation {
            ActionEvaluation ev;
            if (!pending_fact->has_value()) {
                ev.state = ActionState::REJECTED;
                ev.reason = "missing_pending_fact";
                return ev;
            }
            const auto& pf = **pending_fact;
            ev.state = ActionState::COMPLETED;
            RelationFactSpec spec;
            spec.type = detail_bhl::kTopologyRelationType;
            spec.endpoints = {{1, pf.from_pid}, {2, pf.to_pid}};
            spec.attributes.emplace(1, PropertyValue(pf.fact_id));
            spec.attributes.emplace(2, PropertyValue(pf.kind));
            spec.begin = snap.time;
            ev.relation_effects.push_back(RelationEffect{RelationEffectKind::CREATE, RelationIdentity{}, spec});
            return ev;
        },
        RuleImplementationSource{"worldloom.lifecycle.add_relation", 1, 1}));
    static_cast<void>(runtime_->RegisterRule(
        detail_bhl::kRuleLifeCloseRelation,
        [pending_close](const ActionSnapshot&) -> ActionEvaluation {
            ActionEvaluation ev;
            if (!pending_close->IsValid()) {
                ev.state = ActionState::REJECTED;
                ev.reason = "missing_close_relation_id";
                return ev;
            }
            ev.state = ActionState::COMPLETED;
            ev.relation_effects.push_back(
                RelationEffect{RelationEffectKind::CLOSE, *pending_close, RelationFactSpec{}});
            return ev;
        },
        RuleImplementationSource{"worldloom.lifecycle.close_relation", 1, 1}));
}

void EntityLifecycleAndTopologyService::UpsertEntity(EntityRecord rec) {
    const PersistentIdentity pid = EnsureEntityInRuntime(rec.entity_ref, rec.resource, rec.decommissioned);
    auto tx = runtime_->BeginTransaction();
    static_cast<void>(runtime_->SetFieldInTx(tx, pid, detail_bhl::kLifeFieldResource, PropertyValue(rec.resource)));
    static_cast<void>(runtime_->SetFieldInTx(tx, pid, detail_bhl::kLifeFieldDecommissioned, PropertyValue(rec.decommissioned)));
    static_cast<void>(runtime_->CommitTransaction(tx));
    entities_.insert_or_assign(rec.entity_ref, std::move(rec));
}

std::optional<EntityRecord> EntityLifecycleAndTopologyService::ResolveEntityHistorical(const core::CommonResourceRef& ref) const {
    const auto it = entities_.find(ref);
    if (it == entities_.end()) return std::nullopt;
    EntityRecord out = it->second;
    if (const auto pid_it = ref_to_pid_.find(ref); pid_it != ref_to_pid_.end()) {
        const auto snap = runtime_->Snapshot();
        if (const auto v = detail_bhl::ReadI64Field(snap, pid_it->second, detail_bhl::kLifeFieldResource)) {
            out.resource = *v;
        }
        if (const auto d = snap.ReadField(pid_it->second, detail_bhl::kLifeFieldDecommissioned)) {
            if (const auto* b = std::get_if<bool>(&d->StorageValue())) out.decommissioned = *b;
        }
    }
    return out;
}

bool EntityLifecycleAndTopologyService::TryDecommissionEntity(
        const core::CommonResourceRef& target,
        bool obligations_handled,
        bool actions_handled,
        bool reservations_handled,
        bool controls_handled,
        core::CommonServiceError* err_out) {
    auto it = entities_.find(target);
    if (it == entities_.end()) return false;
    auto& e = it->second;
    if ((!e.active_obligations.empty() && !obligations_handled) ||
        (!e.in_flight_actions.empty() && !actions_handled) ||
        (!e.reservations.empty() && !reservations_handled) ||
        (!e.control_bindings.empty() && !controls_handled)) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED,
                "check",
                "Cannot decommission entity with unhandled active obligations, actions, reservations, or controls",
                {target});
        }
        return false;
    }
    const PersistentIdentity pid = EnsureEntityInRuntime(target, e.resource, e.decommissioned);
    auto tx = runtime_->BeginTransaction();
    static_cast<void>(runtime_->SetFieldInTx(tx, pid, detail_bhl::kLifeFieldDecommissioned, PropertyValue(true)));
    static_cast<void>(runtime_->CommitTransaction(tx));

    e.decommissioned = true;
    if (obligations_handled) e.active_obligations.clear();
    if (actions_handled) e.in_flight_actions.clear();
    if (reservations_handled) e.reservations.clear();
    if (controls_handled) e.control_bindings.clear();
    return true;
}

EntityLifecycleAndTopologyService::LiveLifecycleOutcome
EntityLifecycleAndTopologyService::ExecuteLifecycleOperation(
        LifecycleOpKind op,
        PersistentIdentity primary_entity,
        const std::vector<PersistentIdentity>& secondary_entities,
        bool obligations_handled,
        bool actions_handled,
        bool controls_handled,
        u32 decommissioned_field_id) {
    LiveLifecycleOutcome out;
    out.op = op;
    WorldRuntime* rt = live_runtime_ != nullptr ? live_runtime_ : runtime_.get();
    if (rt == nullptr) {
        out.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_EXECUTION_FAILED, "execute", "No WorldRuntime bound for lifecycle operation", {});
        return out;
    }
    const WorldCheckpoint cp = rt->ExportCheckpoint();
    const auto primary_it = cp.entities.find(primary_entity);
    if (primary_it == cp.entities.end()) {
        out.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide",
            "Target entity not found in authoritative WorldRuntime", {});
        return out;
    }

    if (op == LifecycleOpKind::RETIRE) {
        if (!obligations_handled && cp.relations.IsPresent() && cp.relations.Get() != nullptr) {
            for (const auto& [rid, fact] : cp.relations.Get()->facts) {
                if (fact.IsCancelled() || fact.closed.has_value()) continue;
                for (const auto& ep : fact.spec.endpoints) {
                    if (ep.entity == primary_entity) {
                        out.blockers.push_back("open_relation:" + std::to_string(rid.value));
                        break;
                    }
                }
            }
        }
        if (!actions_handled) {
            for (const auto& [aid, act] : cp.active_actions) {
                if (act.request.actor == primary_entity || act.request.target == primary_entity) {
                    out.blockers.push_back("active_long_action:" + std::to_string(aid));
                }
            }
        }
        if (!controls_handled) {
            for (const auto& [ref, rec] : entities_) {
                (void)ref;
                const auto pid_it = ref_to_pid_.find(rec.entity_ref);
                if (pid_it != ref_to_pid_.end() && pid_it->second == primary_entity && !rec.control_bindings.empty()) {
                    out.blockers.push_back("active_control_bindings:" + std::to_string(rec.control_bindings.size()));
                }
            }
        }
        if (!out.blockers.empty()) {
            out.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED, "check",
                "Cannot retire entity with active live relations, long actions, or control bindings", {});
            return out;
        }
        if (decommissioned_field_id != 0) {
            auto tx = rt->BeginTransaction();
            static_cast<void>(rt->SetFieldInTx(tx, primary_entity, decommissioned_field_id, PropertyValue(true)));
            if (rt->CommitTransaction(tx) != ErrorCode::SUCCESS) {
                out.error = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_REVISION_CONFLICT, "execute",
                    "Failed to commit entity retirement on WorldRuntime", {});
                return out;
            }
        }
        out.ok = true;
        return out;
    }

    if (op == LifecycleOpKind::SPLIT) {
        if (secondary_entities.empty()) {
            out.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide",
                "Split operation requires at least one target identity", {});
            return out;
        }
        for (const auto& child_id : secondary_entities) {
            const auto cr = rt->CreateEntity(child_id, primary_it->second.fields);
            if (!cr.Succeeded()) {
                out.error = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_EXECUTION_FAILED, "execute",
                    "Failed to create split child entity on WorldRuntime", {});
                return out;
            }
            out.created_entities.push_back(cr.identity);
        }
        out.ok = true;
        return out;
    }

    if (op == LifecycleOpKind::MERGE) {
        if (secondary_entities.empty()) {
            out.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide",
                "Merge operation requires at least one source entity", {});
            return out;
        }
        auto tx = rt->BeginTransaction();
        for (const auto& src_id : secondary_entities) {
            const auto sit = cp.entities.find(src_id);
            if (sit == cp.entities.end()) {
                out.error = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide",
                    "Merge source entity missing in WorldRuntime", {});
                return out;
            }
            for (const auto& [fid, val] : sit->second.fields) {
                if (!primary_it->second.fields.contains(fid)) {
                    static_cast<void>(rt->SetFieldInTx(tx, primary_entity, fid, val));
                }
            }
            if (decommissioned_field_id != 0) {
                static_cast<void>(rt->SetFieldInTx(tx, src_id, decommissioned_field_id, PropertyValue(true)));
            }
        }
        if (rt->CommitTransaction(tx) != ErrorCode::SUCCESS) {
            out.error = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT, "execute",
                "Failed to commit entity merge on WorldRuntime", {});
            return out;
        }
        out.ok = true;
        return out;
    }

    out.error = core::CommonServiceError::Make(
        core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide", "Unsupported lifecycle operation", {});
    return out;
}

core::CommonToolResult EntityLifecycleAndTopologyService::SplitEntity(
        const core::CommonResourceRef& source_entity,
        const std::vector<EntityLifecycleAndTopologyService::SplitTargetSpec>& targets,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx
    ) {
    core::Value::Array t_arr;
    for (const auto& t : targets) {
        t_arr.push_back(core::common_detail::MakeObject(core::Value::Object{
            {"target", t.target.ToValue()},
            {"share", core::Value{std::to_string(t.resource_share)}},
        }));
    }
    const core::Value input = core::common_detail::MakeObject(core::Value::Object{
        {"source", source_entity.ToValue()},
        {"targets", core::Value{std::move(t_arr)}},
    });
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_split_entity", actor, ctx, input, auth_, "entity:split", {source_entity});
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    auto sit = entities_.find(source_entity);
    if (sit == entities_.end() || sit->second.decommissioned) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED, "decide", "Source unavailable", {source_entity}),
            std::nullopt, {}, &fail);
        return fail;
    }

    // Check unique item exclusivity & resource conservation before mutating state.
    std::int64_t share_sum = 0;
    std::set<std::string> assigned_items;
    for (const auto& sp : targets) {
        share_sum += sp.resource_share;
        for (const auto& u : sp.unique_items) {
            if (!assigned_items.insert(u).second) {
                core::CommonToolResult conflict;
                (void)ops_.TransitionStatus(
                    op_ref, core::OperationStatus::REJECTED, std::nullopt,
                    core::CommonServiceError::Make(
                        core::ServiceErrorCode::WL_CONTENT_CONFLICT,
                        "check",
                        "Unique item '" + u + "' assigned to multiple split targets",
                        {source_entity, sp.target}),
                    std::nullopt, {}, &conflict);
                return conflict;
            }
        }
    }
    if (share_sum != sit->second.resource || assigned_items != sit->second.unique_items) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED,
                "check",
                "Split violates exact resource/item conservation",
                {source_entity}),
            std::nullopt, {}, &fail);
        return fail;
    }

    const PersistentIdentity src_pid = EnsureEntityInRuntime(source_entity, sit->second.resource, false);
    auto tx = runtime_->BeginTransaction();
    static_cast<void>(runtime_->SetFieldInTx(tx, src_pid, detail_bhl::kLifeFieldDecommissioned, PropertyValue(true)));
    static_cast<void>(runtime_->SetFieldInTx(tx, src_pid, detail_bhl::kLifeFieldResource, PropertyValue(i64{0})));
    for (const auto& sp : targets) {
        const PersistentIdentity dst_pid = AllocateIdentity(sp.target);
        if (!runtime_->HasEntity(dst_pid)) {
            static_cast<void>(runtime_->CreateEntityInTx(
                tx, WorldRuntime::DefaultPartitionFor(dst_pid), dst_pid,
                {{detail_bhl::kLifeFieldResource, PropertyValue(sp.resource_share)},
                 {detail_bhl::kLifeFieldDecommissioned, PropertyValue(false)},
                 {detail_bhl::kLifeFieldRefKey, PropertyValue(sp.target.id)}}));
        } else {
            static_cast<void>(runtime_->SetFieldInTx(tx, dst_pid, detail_bhl::kLifeFieldResource, PropertyValue(sp.resource_share)));
            static_cast<void>(runtime_->SetFieldInTx(tx, dst_pid, detail_bhl::kLifeFieldDecommissioned, PropertyValue(false)));
        }
    }
    if (runtime_->CommitTransaction(tx) != ErrorCode::SUCCESS) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide", "Split OCC commit failed", {source_entity}),
            std::nullopt, {}, &fail);
        return fail;
    }

    const std::vector<std::string> inherited_obligations(
        sit->second.active_obligations.begin(), sit->second.active_obligations.end());
    sit->second.decommissioned = true;
    sit->second.resource = 0;
    sit->second.unique_items.clear();

    for (std::size_t idx = 0; idx < targets.size(); ++idx) {
        EntityRecord child;
        child.entity_ref = targets[idx].target;
        child.resource = targets[idx].resource_share;
        child.unique_items.insert(targets[idx].unique_items.begin(), targets[idx].unique_items.end());
        if (idx == 0) {
            child.active_obligations.insert(inherited_obligations.begin(), inherited_obligations.end());
        }
        entities_.insert_or_assign(child.entity_ref, std::move(child));
    }

    const core::CommonTypedValue data{
        core::CommonVersionRef{core::CommonResourceRef{authority_, "schema", "TypedValue"}, "1", "sha256:s"},
        core::common_detail::MakeObject(core::Value::Object{
            {"source_decommissioned", core::Value{true}},
            {"total_resource", core::Value{std::to_string(share_sum)}},
        })};
    return ops_.RecordAdoptionApplied(
        op_ref,
        core::CommonResourceRef{authority_, "adoption_decision", "dec-" + op_ref.id},
        {core::CommonSnapshotRef{source_entity, core::FormatRevisionU64(runtime_->GetRevision())}},
        {core::CommonResourceRef{authority_, "split_receipt", "srec-" + op_ref.id}},
        {}, data, {});
}

core::CommonToolResult EntityLifecycleAndTopologyService::MergeEntities(
        const std::vector<core::CommonResourceRef>& source_entities,
        const core::CommonResourceRef& target_entity,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx
    ) {
    core::Value::Array s_arr;
    for (const auto& s : source_entities) s_arr.push_back(s.ToValue());
    const core::Value input = core::common_detail::MakeObject(core::Value::Object{
        {"sources", core::Value{std::move(s_arr)}},
        {"target", target_entity.ToValue()},
    });
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_merge_entities", actor, ctx, input, auth_, "entity:merge", {target_entity});
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    EntityRecord merged;
    merged.entity_ref = target_entity;
    for (const auto& sref : source_entities) {
        auto sit = entities_.find(sref);
        if (sit == entities_.end() || sit->second.decommissioned) {
            core::CommonToolResult fail;
            (void)ops_.TransitionStatus(
                op_ref, core::OperationStatus::REJECTED, std::nullopt,
                core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_RULE_REJECTED, "decide", "Merge source missing or decommissioned", {sref}),
                std::nullopt, {}, &fail);
            return fail;
        }
        merged.resource += sit->second.resource;
        merged.unique_items.insert(sit->second.unique_items.begin(), sit->second.unique_items.end());
        merged.active_obligations.insert(
            sit->second.active_obligations.begin(), sit->second.active_obligations.end());
    }

    auto tx = runtime_->BeginTransaction();
    for (const auto& sref : source_entities) {
        const PersistentIdentity spid = EnsureEntityInRuntime(sref, entities_.at(sref).resource, false);
        static_cast<void>(runtime_->SetFieldInTx(tx, spid, detail_bhl::kLifeFieldDecommissioned, PropertyValue(true)));
        static_cast<void>(runtime_->SetFieldInTx(tx, spid, detail_bhl::kLifeFieldResource, PropertyValue(i64{0})));
    }
    const PersistentIdentity tgt_pid = AllocateIdentity(target_entity);
    if (!runtime_->HasEntity(tgt_pid)) {
        static_cast<void>(runtime_->CreateEntityInTx(
            tx, WorldRuntime::DefaultPartitionFor(tgt_pid), tgt_pid,
            {{detail_bhl::kLifeFieldResource, PropertyValue(merged.resource)},
             {detail_bhl::kLifeFieldDecommissioned, PropertyValue(false)},
             {detail_bhl::kLifeFieldRefKey, PropertyValue(target_entity.id)}}));
    } else {
        static_cast<void>(runtime_->SetFieldInTx(tx, tgt_pid, detail_bhl::kLifeFieldResource, PropertyValue(merged.resource)));
        static_cast<void>(runtime_->SetFieldInTx(tx, tgt_pid, detail_bhl::kLifeFieldDecommissioned, PropertyValue(false)));
    }
    if (runtime_->CommitTransaction(tx) != ErrorCode::SUCCESS) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide", "Merge OCC commit failed", {target_entity}),
            std::nullopt, {}, &fail);
        return fail;
    }

    for (const auto& sref : source_entities) {
        auto& src = entities_.at(sref);
        src.decommissioned = true;
        src.resource = 0;
        src.unique_items.clear();
        src.active_obligations.clear();
    }
    entities_.insert_or_assign(target_entity, merged);

    const core::CommonTypedValue data{
        core::CommonVersionRef{core::CommonResourceRef{authority_, "schema", "TypedValue"}, "1", "sha256:s"},
        core::common_detail::MakeObject(core::Value::Object{
            {"merged_resource", core::Value{std::to_string(merged.resource)}},
        })};
    return ops_.RecordAdoptionApplied(
        op_ref,
        core::CommonResourceRef{authority_, "adoption_decision", "dec-" + op_ref.id},
        {core::CommonSnapshotRef{target_entity, core::FormatRevisionU64(runtime_->GetRevision())}},
        {core::CommonResourceRef{authority_, "merge_receipt", "mrec-" + op_ref.id}},
        {}, data, {});
}

void EntityLifecycleAndTopologyService::AddRelationFact(RelationFactRecord fact, bool rebuild_projection) {
    const PersistentIdentity from_pid = EnsureEntityInRuntime(fact.from, 0, false);
    const PersistentIdentity to_pid = EnsureEntityInRuntime(fact.to, 0, false);

    *pending_fact_ = PendingFact{from_pid, to_pid, fact.fact_id, fact.kind};
    ActionRequest req;
    req.address = runtime_->GetAddress();
    req.actor = from_pid;
    req.target = to_pid;
    req.rule_id = detail_bhl::kRuleLifeAddRelation;
    const auto receipt = runtime_->SubmitAction(req);
    pending_fact_->reset();
    if (receipt.Succeeded() && !receipt.relation_changes.empty()) {
        const auto rel_id = receipt.relation_changes.front().identity;
        fact_id_to_rel_id_[fact.fact_id] = rel_id;
    }

    facts_.push_back(std::move(fact));
    ++facts_rev_;
    if (rebuild_projection) RebuildTopologyProjection();
}

void EntityLifecycleAndTopologyService::CloseRelationFact(std::string_view fact_id, std::uint64_t closed_rev, bool rebuild_projection) {
    if (const auto rel_it = fact_id_to_rel_id_.find(std::string(fact_id));
        rel_it != fact_id_to_rel_id_.end()) {
        *pending_close_id_ = rel_it->second;
        ActionRequest req;
        req.address = runtime_->GetAddress();
        req.actor = PersistentIdentity{1};
        req.rule_id = detail_bhl::kRuleLifeCloseRelation;
        static_cast<void>(runtime_->SubmitAction(req));
        *pending_close_id_ = RelationIdentity{};
    }

    for (auto& f : facts_) {
        if (f.fact_id == fact_id && f.active) {
            f.active = false;
            f.closed_rev = closed_rev;
            ++facts_rev_;
        }
    }
    if (rebuild_projection) RebuildTopologyProjection();
}

void EntityLifecycleAndTopologyService::RebuildTopologyProjection() {
    projected_edges_.clear();
    static_cast<void>(csr_graph_.BuildFromRuntime(*runtime_, runtime_->GetWorldTime()));
    const auto snap = runtime_->Snapshot();
    if (snap.relations.IsPresent() && snap.relations.Get() != nullptr) {
        for (const auto& [rid, rfact] : snap.relations.Get()->facts) {
            (void)rid;
            if (rfact.IsCancelled() || rfact.closed.has_value() || rfact.spec.endpoints.size() < 2) continue;
            const PersistentIdentity u_pid = rfact.spec.endpoints[0].entity;
            const PersistentIdentity v_pid = rfact.spec.endpoints[1].entity;
            const auto u_it = pid_to_ref_.find(u_pid);
            const auto v_it = pid_to_ref_.find(v_pid);
            if (u_it == pid_to_ref_.end() || v_it == pid_to_ref_.end()) continue;
            std::string fid;
            if (const auto ait = rfact.spec.attributes.find(1); ait != rfact.spec.attributes.end()) {
                if (const auto* s = std::get_if<std::string>(&ait->second.StorageValue())) fid = *s;
            }
            if (!fid.empty()) {
                projected_edges_[std::make_pair(u_it->second, v_it->second)].push_back(std::move(fid));
            }
        }
    }
    projection_rev_ = facts_rev_;
}

std::size_t EntityLifecycleAndTopologyService::FactCountForPair(
        const core::CommonResourceRef& u,
        const core::CommonResourceRef& v,
        bool active_only
    ) const {
    std::size_t c = 0;
    for (const auto& f : facts_) {
        if (f.from == u && f.to == v && (!active_only || f.active)) ++c;
    }
    return c;
}

EntityLifecycleAndTopologyService::TopologyQueryView EntityLifecycleAndTopologyService::QueryTopologyEdge(
        const core::CommonResourceRef& u,
        const core::CommonResourceRef& v
    ) const {
    TopologyQueryView view;
    const auto it = projected_edges_.find(std::make_pair(u, v));
    if (it != projected_edges_.end() && !it->second.empty()) {
        view.has_edge = true;
        view.backing_facts = it->second;
    }
    view.projection_revision = projection_rev_;
    view.authoritative_facts_revision = facts_rev_;
    view.stale_projection = (projection_rev_ != facts_rev_);
    return view;
}

PersistentIdentity EntityLifecycleAndTopologyService::AllocateIdentity(const core::CommonResourceRef& ref) {
    if (const auto it = ref_to_pid_.find(ref); it != ref_to_pid_.end()) {
        return it->second;
    }
    const PersistentIdentity pid{next_pid_++};
    ref_to_pid_.emplace(ref, pid);
    pid_to_ref_.emplace(pid, ref);
    return pid;
}

PersistentIdentity EntityLifecycleAndTopologyService::EnsureEntityInRuntime(
        const core::CommonResourceRef& ref,
        i64 resource,
        bool decommissioned
    ) {
    const PersistentIdentity pid = AllocateIdentity(ref);
    if (!runtime_->HasEntity(pid)) {
        static_cast<void>(runtime_->CreateEntity(pid, {
            {detail_bhl::kLifeFieldResource, PropertyValue(resource)},
            {detail_bhl::kLifeFieldDecommissioned, PropertyValue(decommissioned)},
            {detail_bhl::kLifeFieldRefKey, PropertyValue(ref.id)},
        }));
    }
    return pid;
}

} // namespace worldloom::kernel
