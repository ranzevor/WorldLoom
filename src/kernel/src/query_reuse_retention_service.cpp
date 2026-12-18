#include <worldloom/kernel/query_reuse_retention_service.hpp>
#include <worldloom/core/json.hpp>
#include <fstream>

namespace worldloom::kernel {

void ComposedQueryPaginationService::SetSnapshotItems(std::uint64_t revision, std::vector<std::string> ordered_items) {
    WorldRuntime rt(WorldAddress{1, 1}, 1, static_cast<WorldTime>(revision), 1, 1);
    for (std::size_t i = 0; i < ordered_items.size(); ++i) {
        static_cast<void>(rt.CreateEntity(
            PersistentIdentity{static_cast<u64>(i + 1)},
            {{1u, PropertyValue(ordered_items[i])}}));
    }
    runtime_checkpoints_[revision] = rt.ExportCheckpoint();
    snapshots_[revision] = std::move(ordered_items);
    latest_revision_ = (std::max)(latest_revision_, revision);
}

void ComposedQueryPaginationService::BindWorldRuntime(
        std::string world_id,
        const WorldRuntime* runtime,
        PersistentIdentity value_entity,
        u32 value_field_id,
        std::string definition_id,
        bool common_boundary_ready) {
    if (runtime == nullptr) return;
    bound_worlds_[world_id] = BoundWorldRef{runtime, value_entity, value_field_id, std::move(definition_id)};
    composed_bridge_ready_[world_id] = common_boundary_ready;
    WorldBoundaryView view = ReadBoundWorldView(world_id, bound_worlds_.at(world_id));
    composed_worlds_[world_id] = std::move(view);
}

std::uint64_t ComposedQueryPaginationService::CaptureRuntimeSnapshot(
        const WorldRuntime& runtime,
        u32 label_field_id,
        std::optional<std::uint64_t> revision_override) {
    const WorldCheckpoint cp = runtime.ExportCheckpoint();
    const std::uint64_t rev = revision_override.value_or(cp.revision);
    runtime_checkpoints_[rev] = cp;
    std::vector<std::string> items;
    items.reserve(cp.entities.size());
    for (const auto& [pid, ent] : cp.entities) {
        if (const auto fit = ent.fields.find(label_field_id); fit != ent.fields.end()) {
            if (const auto* s = std::get_if<std::string>(&fit->second.StorageValue())) {
                items.push_back(*s);
                continue;
            }
        }
        items.push_back("entity:" + std::to_string(pid.value));
    }
    snapshots_[rev] = std::move(items);
    latest_revision_ = (std::max)(latest_revision_, rev);
    return rev;
}

const WorldCheckpoint* ComposedQueryPaginationService::GetCapturedCheckpoint(std::uint64_t revision) const noexcept {
    const auto it = runtime_checkpoints_.find(revision);
    return it == runtime_checkpoints_.end() ? nullptr : &it->second;
}

void ComposedQueryPaginationService::SetWorldEvaluationState(
        const std::string& branch_id,
        QueryEvalStatus status,
        std::string required_source) {
    eval_states_[branch_id] = {status, std::move(required_source)};
}

void ComposedQueryPaginationService::SetViewPermissions(
        const std::string& app_id,
        const std::string& view_version,
        std::set<std::string> hidden_items
    ) {
    hidden_by_view_[app_id + "|" + view_version] = std::move(hidden_items);
}

void ComposedQueryPaginationService::ConfigureComposedWorld(
        WorldBoundaryView view,
        bool has_common_boundary_bridge,
        bool verified_coordination
    ) {
    const std::string wid = view.world_id;
    composed_worlds_[wid] = std::move(view);
    composed_bridge_ready_[wid] = has_common_boundary_bridge && verified_coordination;
}

PagedQueryResult ComposedQueryPaginationService::StartQuery(
        const QueryCursorContext& ctx,
        PaginationMode mode,
        std::uint64_t target_revision,
        std::size_t page_size,
        std::uint64_t ttl_ticks) {
    PagedQueryResult res;
    auto ev_it = eval_states_.find(ctx.branch_id);
    if (ev_it != eval_states_.end() && ev_it->second.status != QueryEvalStatus::COMPLETED) {
        res.ok = false;
        res.complete_coverage = false;
        res.eval_status = ev_it->second.status;
        res.required_source = ev_it->second.required_source;
        res.recovery_entrypoint = "retry_or_restore_source:" + ctx.branch_id;
        res.error = core::CommonServiceError::Make(
            ev_it->second.status == QueryEvalStatus::MISSING_REQUIRED_SOURCE
                ? core::ServiceErrorCode::WL_CAPABILITY_MISSING
                : core::ServiceErrorCode::WL_EXECUTION_FAILED,
            "execute",
            "Evaluation incomplete, failed, or missing source");
        return res;
    }

    const std::uint64_t rev = (mode == PaginationMode::FIXED_SNAPSHOT) ? target_revision : latest_revision_;
    auto filtered = FilteredItems(ctx, rev);
    const std::size_t count = std::min(page_size, filtered.size());
    for (std::size_t i = 0; i < count; ++i) {
        res.items.push_back(filtered[i]);
    }
    res.observed_revisions.push_back(rev);
    res.has_more = count < filtered.size();
    res.complete_coverage = !res.has_more || (mode == PaginationMode::FIXED_SNAPSHOT);

    if (res.has_more) {
        QueryCursorRecord cur;
        cur.cursor_id = NextId("cur");
        cur.ctx = ctx;
        cur.mode = mode;
        cur.pinned_revision = rev;
        cur.offset = count;
        if (!res.items.empty()) cur.last_key = res.items.back();
        cur.page_size = page_size;
        cur.expires_at_tick = current_tick_ + ttl_ticks;
        cursors_[cur.cursor_id] = cur;
        res.next_cursor_id = cur.cursor_id;
    }
    return res;
}

PagedQueryResult ComposedQueryPaginationService::NextPage(
        const std::string& cursor_id,
        const QueryCursorContext& caller_ctx
    ) {
    PagedQueryResult res;
    auto it = cursors_.find(cursor_id);
    if (it == cursors_.end()) {
        res.ok = false;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "accept",
            "Unknown pagination cursor");
        return res;
    }
    auto& cur = it->second;
    if (caller_ctx.app_id != cur.ctx.app_id ||
        caller_ctx.branch_id != cur.ctx.branch_id ||
        caller_ctx.view_version != cur.ctx.view_version ||
        caller_ctx.filter_expr != cur.ctx.filter_expr) {
        res.ok = false;
        res.complete_coverage = false;
        res.recovery_entrypoint = "restart_query:" + caller_ctx.branch_id;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CONTENT_CONFLICT,
            "accept",
            "Cursor context mismatch (app, branch, view, or filter)");
        return res;
    }
    if (current_tick_ > cur.expires_at_tick || cur.expired) {
        cur.expired = true;
        res.ok = false;
        res.complete_coverage = false;
        res.eval_status = QueryEvalStatus::EXPIRED_CURSOR;
        res.required_source = "revision:" + std::to_string(cur.pinned_revision);
        res.recovery_entrypoint = "recreate_query_read";
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RULE_REJECTED,
            "accept",
            "Pagination cursor expired; recreate read against live boundary");
        return res;
    }

    const std::uint64_t rev = (cur.mode == PaginationMode::FIXED_SNAPSHOT)
        ? cur.pinned_revision
        : latest_revision_;
    auto filtered = FilteredItems(caller_ctx, rev);
    if (cur.mode == PaginationMode::CONTINUOUS_EVOLVING && cur.last_key.has_value()) {
        std::size_t start = 0;
        while (start < filtered.size() && filtered[start] <= *cur.last_key) {
            ++start;
        }
        const std::size_t end = std::min(start + cur.page_size, filtered.size());
        for (std::size_t i = start; i < end; ++i) {
            res.items.push_back(filtered[i]);
        }
        if (!res.items.empty()) cur.last_key = res.items.back();
        cur.offset = end;
        res.has_more = end < filtered.size();
    } else {
        const std::size_t end = std::min(cur.offset + cur.page_size, filtered.size());
        for (std::size_t i = cur.offset; i < end; ++i) {
            res.items.push_back(filtered[i]);
        }
        if (!res.items.empty()) cur.last_key = res.items.back();
        cur.offset = end;
        res.has_more = end < filtered.size();
    }
    res.observed_revisions.push_back(rev);
    res.next_cursor_id = cursor_id;
    res.trigger_object_id = cur.triggered_object_id;
    res.trigger_receipt_id = cur.triggered_receipt_id;
    return res;
}

ComposedWorldQueryResult ComposedQueryPaginationService::QueryComposedWorlds(
        const std::vector<std::string>& world_ids,
        bool require_common_boundary
    ) const {
    ComposedWorldQueryResult res;
    for (const auto& wid : world_ids) {
        if (const auto bw_it = bound_worlds_.find(wid); bw_it != bound_worlds_.end() && bw_it->second.runtime != nullptr) {
            res.per_world_results.push_back(ReadBoundWorldView(wid, bw_it->second));
        } else {
            auto w_it = composed_worlds_.find(wid);
            if (w_it == composed_worlds_.end()) {
                res.missing_condition = "unknown_world:" + wid;
                res.error = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_SCHEMA_INVALID,
                    "prepare",
                    res.missing_condition);
                return res;
            }
            res.per_world_results.push_back(w_it->second);
        }
        if (require_common_boundary) {
            auto b_it = composed_bridge_ready_.find(wid);
            if (b_it == composed_bridge_ready_.end() || !b_it->second) {
                res.ok = false;
                res.common_boundary_supported = false;
                res.missing_condition = "common_coordination_capability:" + wid;
                res.error = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_CAPABILITY_MISSING,
                    "prepare",
                    "Missing verified common boundary coordination for " + wid);
                return res;
            }
        }
    }
    res.ok = true;
    res.common_boundary_supported = require_common_boundary;
    return res;
}

PagedQueryResult ComposedQueryPaginationService::TriggerCompletionAndPaginate(
        const QueryCursorContext& ctx,
        const std::string& idempotency_key,
        const std::string& adopted_object_id,
        std::uint64_t adopted_revision,
        std::size_t page_size
    ) {
    const std::string bkey = ctx.branch_id + "|" + idempotency_key;
    if (!idempotency_key.empty() && trigger_ops_by_bkey_.contains(bkey)) {
        auto prev = trigger_ops_.at(trigger_ops_by_bkey_.at(bkey));
        prev.replayed_idempotent = true;
        return prev;
    }
    PagedQueryResult res = StartQuery(ctx, PaginationMode::FIXED_SNAPSHOT, adopted_revision, page_size);
    res.trigger_object_id = adopted_object_id;
    res.trigger_receipt_id = NextId("trigrcpt");
    if (!res.next_cursor_id.empty()) {
        cursors_[res.next_cursor_id].pinned_revision = adopted_revision;
        cursors_[res.next_cursor_id].triggered_object_id = adopted_object_id;
        cursors_[res.next_cursor_id].triggered_receipt_id = res.trigger_receipt_id;
    }
    if (!idempotency_key.empty()) {
        trigger_ops_[res.trigger_receipt_id] = res;
        trigger_ops_by_bkey_[bkey] = res.trigger_receipt_id;
    }
    return res;
}

std::vector<std::string> ComposedQueryPaginationService::FilteredItems(
        const QueryCursorContext& ctx,
        std::uint64_t revision
    ) const {
    auto s_it = snapshots_.find(revision);
    if (s_it == snapshots_.end()) return {};
    const auto h_it = hidden_by_view_.find(ctx.app_id + "|" + ctx.view_version);
    std::vector<std::string> out;
    for (const auto& item : s_it->second) {
        if (h_it != hidden_by_view_.end() && h_it->second.contains(item)) continue;
        if (!ctx.filter_expr.empty() && item.find(ctx.filter_expr) == std::string::npos) continue;
        out.push_back(item);
    }
    return out;
}

std::string ComposedQueryPaginationService::NextId(std::string_view prefix) {
    ++next_seq_;
    return std::string(prefix) + "-" + std::to_string(next_seq_);
}

WorldBoundaryView ComposedQueryPaginationService::ReadBoundWorldView(
        const std::string& world_id,
        const ComposedQueryPaginationService::BoundWorldRef& ref
    ) {
    WorldBoundaryView view;
    view.world_id = world_id;
    view.definition_id = ref.definition_id;
    if (ref.runtime == nullptr) return view;
    const auto snap = ref.runtime->Snapshot();
    view.world_time = static_cast<std::uint64_t>(snap.time > 0 ? snap.time : 0);
    view.revision = snap.revision;
    if (const auto v = snap.ReadField(ref.entity, ref.field_id)) {
        if (const auto* s = std::get_if<i64>(&v->StorageValue())) view.value = *s;
        else if (const auto* u = std::get_if<u64>(&v->StorageValue())) view.value = static_cast<i64>(*u);
    }
    return view;
}

void ContentAndComputationReuseService::BindTargetWorldRuntime(std::string world_id, WorldRuntime* runtime) {
    if (runtime != nullptr) target_runtimes_[std::move(world_id)] = runtime;
}

void ContentAndComputationReuseService::IndexWorldRuntimeSnapshot(
        const std::string& world_context,
        const WorldSnapshot& snapshot,
        u32 material_field_id) {
    auto& table = indexed_snapshot_materials_[world_context];
    table.clear();
    for (const auto& [pid, ent] : snapshot.entities) {
        if (const auto fit = ent.fields.find(material_field_id); fit != ent.fields.end()) {
            if (const auto* s = std::get_if<std::string>(&fit->second.StorageValue())) {
                table[pid.value] = *s;
            }
        }
    }
}

IndexedComputationResult ContentAndComputationReuseService::EvaluateIndexedMaterial(const IndexedMaterialRequest& req) {
    IndexedComputationResult res;
    std::optional<std::string> resolved = req.resolved_material;
    if (!resolved.has_value()) {
        if (const auto wit = indexed_snapshot_materials_.find(req.world_context);
            wit != indexed_snapshot_materials_.end()) {
            if (const auto mit = wit->second.find(req.compact_memory_index); mit != wit->second.end()) {
                resolved = mit->second;
            }
        }
    }
    if (!resolved.has_value()) {
        res.ok = false;
        res.missing_item = "resolved_material_for_index:" + std::to_string(req.compact_memory_index);
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CAPABILITY_MISSING,
            "prepare",
            "Missing resolved material for compact index");
        return res;
    }
    const std::string full_key_input = std::to_string(req.compact_memory_index) + "|" +
        *resolved + "|" + req.model_id + "|" + req.output_mode + "|" + req.world_context;
    res.material_digest = core::Sha256::HashPrefixedHex(full_key_input);
    auto c_it = material_cache_.find(res.material_digest);
    if (c_it != material_cache_.end()) {
        res = c_it->second;
        res.reused_from_cache = true;
        return res;
    }
    res.ok = true;
    res.computation_id = NextId("mat");
    res.output = "computed(" + *resolved + ")";
    material_cache_[res.material_digest] = res;
    return res;
}

bool ContentAndComputationReuseService::QueryCachedDoorView(
        const std::string& entry_id,
        const std::string& caller_id,
        bool is_author_view,
        std::string& out_visible_state,
        std::string& out_full_cause,
        core::CommonServiceError* err_out) const {
    const auto& e = internal_entries_.at(entry_id);
    if (is_author_view) {
        out_visible_state = e.visible_state;
        out_full_cause = e.hidden_cause;
        return true;
    }
    if (!e.authorized_actors.contains(caller_id)) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_AUTH_DENIED,
                "deliver",
                "Actor lacks current observation access for cached computation");
        }
        return false;
    }
    out_visible_state = e.visible_state;
    out_full_cause.clear();
    return true;
}

StatelessEvalResult ContentAndComputationReuseService::EvaluateWithDependencyCheck(const StatelessEvalRequest& req) {
    StatelessEvalResult res;
    if (!req.purpose_authorized) {
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_AUTH_DENIED,
            "accept",
            "Missing purpose authorization for reuse");
        return res;
    }
    const std::string cache_key = req.model_version + "|" + std::to_string(req.x) + "|" +
        req.persistent_state_tag + "|" + std::to_string(req.world_time) + "|" + req.external_input_tag;
    if (req.declare_stateless_reusable && stateless_cache_.contains(cache_key)) {
        const auto& cached = stateless_cache_.at(cache_key);
        res.ok = true;
        res.reused_from_cache = true;
        res.computation_id = NextId("eval");
        res.source_computation_id = cached.computation_id;
        res.model_version = req.model_version;
        res.y = cached.y;
        return res;
    }
    res.ok = true;
    res.computation_id = NextId("eval");
    res.source_computation_id = res.computation_id;
    res.model_version = req.model_version;
    const std::int64_t mult = (req.model_version == "v2") ? 3 : 2;
    res.y = mult * req.x;
    if (req.declare_stateless_reusable) {
        stateless_cache_[cache_key] = res;
    }
    return res;
}

TargetAdoptionCandidate ContentAndComputationReuseService::CreateCounterpartCandidate(
        const std::string& target_world,
        const ReusableCharacterBundle& bundle,
        const std::string& counterpart_prefix
    ) {
    TargetAdoptionCandidate cand;
    cand.target_world = target_world;
    cand.candidate_id = NextId("cand");
    cand.target_character_id = counterpart_prefix + ":" + bundle.source_character_id;
    cand.source_world = bundle.source_world;
    cand.source_character_id = bundle.source_character_id;
    cand.historical_receipt_id = bundle.external_receipt_id;
    counterparts_[cand.candidate_id] = cand;
    return cand;
}

bool ContentAndComputationReuseService::ApproveAndAdoptCounterpart(
        const std::string& candidate_id,
        bool review_approved,
        bool live_checks_passed,
        TargetAdoptionCandidate& out_adopted
    ) {
    auto& cand = counterparts_.at(candidate_id);
    if (!review_approved || !live_checks_passed) return false;
    cand.approved = true;
    cand.adopted = true;
    cand.target_adoption_receipt = NextId("trcpt");
    if (const auto rt_it = target_runtimes_.find(cand.target_world);
        rt_it != target_runtimes_.end() && rt_it->second != nullptr) {
        const auto rec = rt_it->second->CreateEntity(
            {},
            {{1u, PropertyValue(cand.target_character_id)},
             {2u, PropertyValue(cand.source_world)},
             {3u, PropertyValue(cand.source_character_id)},
             {4u, PropertyValue(cand.historical_receipt_id)}});
        if (!rec.Succeeded()) return false;
        cand.adopted_entity = rec.identity;
    }
    out_adopted = cand;
    return true;
}

void ContentAndComputationReuseService::GrantSupplementaryLicenseScope(
        const std::string& artifact_id,
        const std::string& version,
        const std::string& scope_token
    ) {
    licenses_.at(artifact_id + "@" + version).licensed_scopes.insert(scope_token);
}

ArtifactReuseCheckResult ContentAndComputationReuseService::CheckArtifactReuseScope(
        const std::string& artifact_id,
        const std::string& version,
        const std::string& target_project,
        const std::string& usage_kind // "runtime" | "training" | "redistribution"
    ) const {
    ArtifactReuseCheckResult res;
    const auto& spec = licenses_.at(artifact_id + "@" + version);
    const std::string needed = target_project + ":" + usage_kind;
    res.license_chain.push_back("origin=" + spec.origin_project + ";artifact=" + artifact_id + "@" + version);
    for (const auto& sc : spec.licensed_scopes) {
        res.license_chain.push_back("scope=" + sc);
    }
    if (!spec.licensed_scopes.contains(needed)) {
        res.authorized = false;
        res.missing_scopes.push_back(needed);
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_AUTH_DENIED,
            "prepare",
            "Technical semantics compatible, but missing license usage scope " + needed);
        return res;
    }
    res.authorized = true;
    return res;
}

std::string ContentAndComputationReuseService::NextId(std::string_view prefix) {
    ++next_seq_;
    return std::string(prefix) + "-" + std::to_string(next_seq_);
}

void DataRetentionAndDisposalService::SetStorageBudget(std::uint64_t capacity, std::uint64_t active_data_used) {
    storage_capacity_ = capacity;
    active_data_used_ = active_data_used;
}

void DataRetentionAndDisposalService::AppendNumericEvent(std::uint64_t pos, std::int64_t delta) {
    online_events_[pos] = delta;
    summary_state_ += delta;
    summary_covered_end_ = (std::max)(summary_covered_end_, pos);
}

bool DataRetentionAndDisposalService::RegisterOnlineCheckpoint(const std::string& checkpoint_id, const WorldCheckpoint& cp) {
    std::vector<u8> wlc1;
    if (WorldCheckpointCodec::Encode(cp, &wlc1) != ErrorCode::SUCCESS) return false;
    checkpoint_online_.insert(checkpoint_id);
    checkpoint_wlc1_[checkpoint_id] = std::move(wlc1);
    if (!checkpoint_storage_revs_.contains(checkpoint_id)) {
        checkpoint_storage_revs_[checkpoint_id] = 1;
    } else {
        ++checkpoint_storage_revs_[checkpoint_id];
    }
    return true;
}

bool DataRetentionAndDisposalService::IngestFromWorldRuntime(
        const WorldRuntime& runtime,
        const std::string& checkpoint_id) {
    const auto events = runtime.GetEventsAfter(0);
    for (const auto& ev : events) {
        if (!online_events_.contains(ev.event_id) && !archived_events_.contains(ev.event_id)) {
            AppendNumericEvent(ev.event_id, static_cast<std::int64_t>(ev.mutation_count > 0 ? ev.mutation_count : 1));
        }
    }
    if (!checkpoint_id.empty()) {
        return RegisterOnlineCheckpoint(checkpoint_id, runtime.ExportCheckpoint());
    }
    return true;
}

std::optional<std::vector<u8>> DataRetentionAndDisposalService::GetOnlineCheckpointWlc1(const std::string& checkpoint_id) const {
    if (!checkpoint_online_.contains(checkpoint_id)) return std::nullopt;
    const auto it = checkpoint_wlc1_.find(checkpoint_id);
    if (it == checkpoint_wlc1_.end()) return std::nullopt;
    return it->second;
}

bool DataRetentionAndDisposalService::AppendCheckpointAuditRecord(const std::string& payload_id, const WorldCheckpoint& cp) {
    std::vector<u8> wlc1;
    if (WorldCheckpointCodec::Encode(cp, &wlc1) != ErrorCode::SUCCESS) return false;
    std::string raw(reinterpret_cast<const char*>(wlc1.data()), wlc1.size());
    AppendAuditRecord(payload_id, raw);
    return true;
}

RetentionPlanResult DataRetentionAndDisposalService::PlanAndExecuteEventDisposal(
        std::uint64_t event_pos,
        const EventDisposalBlockers& blockers,
        const std::string& dedup_op_id,
        bool archive_verified,
        bool authorized_purge
    ) {
    RetentionPlanResult res;
    if (blockers.open_commitment_depends) res.blockers.push_back("open_commitment");
    if (blockers.active_dedup_receipt && !archive_verified) res.blockers.push_back("dedup_receipt:" + dedup_op_id);
    if (blockers.active_subscription_cursor && !archive_verified) res.blockers.push_back("subscription_cursor");
    if (!res.blockers.empty()) {
        res.ok = false;
        res.outcome = DisposalOutcome::BLOCKED_ACTIVE_DEPENDENCIES;
        res.retained_replicas.push_back("online");
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RULE_REJECTED,
            "prepare",
            "Event cannot be disposed until active obligations, dedup, and subscription dependencies clear");
        return res;
    }
    if (!authorized_purge) {
        res.ok = false;
        res.outcome = DisposalOutcome::DENIED_AUTH_OR_POLICY;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_AUTH_DENIED,
            "execute",
            "Caller lacks physical disposal authorization");
        return res;
    }
    if (online_events_.contains(event_pos)) {
        archived_events_[event_pos] = online_events_.at(event_pos);
        online_events_.erase(event_pos);
    }
    archived_receipts_[dedup_op_id] = "archived_receipt:" + dedup_op_id;
    res.ok = true;
    res.outcome = DisposalOutcome::COMPLETED;
    res.completed_replicas.push_back("online_purged_to_archive");
    return res;
}

std::optional<std::string> DataRetentionAndDisposalService::LookupArchivedDedupReceipt(const std::string& op_id) const {
    auto it = archived_receipts_.find(op_id);
    if (it == archived_receipts_.end()) return std::nullopt;
    return it->second;
}

RetentionPlanResult DataRetentionAndDisposalService::PlanCheckpointPurge(const std::string& checkpoint_id) {
    checkpoint_storage_revs_[checkpoint_id] = checkpoint_storage_revs_.contains(checkpoint_id)
        ? checkpoint_storage_revs_.at(checkpoint_id)
        : 1;
    checkpoint_online_.insert(checkpoint_id);
    if (!checkpoint_wlc1_.contains(checkpoint_id)) {
        WorldRuntime rt(WorldAddress{1, 1}, 1, 0, 1, 1);
        std::vector<u8> bytes;
        if (WorldCheckpointCodec::Encode(rt.ExportCheckpoint(), &bytes) == ErrorCode::SUCCESS) {
            checkpoint_wlc1_[checkpoint_id] = std::move(bytes);
        }
    }
    RetentionPlanResult res;
    res.ok = true;
    res.stage = "PLANNED";
    res.storage_revision = checkpoint_storage_revs_.at(checkpoint_id);
    checkpoint_plans_[checkpoint_id] = res;
    return res;
}

void DataRetentionAndDisposalService::AttachActiveBranchOrLease(const std::string& checkpoint_id, const std::string& ref_id) {
    checkpoint_refs_[checkpoint_id].insert(ref_id);
    ++checkpoint_storage_revs_[checkpoint_id];
}

RetentionPlanResult DataRetentionAndDisposalService::AdoptCheckpointPurge(
        const std::string& checkpoint_id,
        std::uint64_t expected_storage_rev,
        bool branches_remapped_to_archive
    ) {
    RetentionPlanResult res;
    const std::uint64_t cur_rev = checkpoint_storage_revs_[checkpoint_id];
    if (!branches_remapped_to_archive &&
        (!checkpoint_refs_[checkpoint_id].empty() || cur_rev != expected_storage_rev)) {
        res.ok = false;
        res.outcome = DisposalOutcome::BLOCKED_NEW_REFERENCES;
        res.storage_revision = cur_rev;
        res.stage = "BLOCKED_NEW_REFERENCES";
        res.retained_replicas.push_back(checkpoint_id);
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_REVISION_CONFLICT,
            "adopt",
            "Active branch or read lease created on checkpoint since plan revision");
        checkpoint_plans_[checkpoint_id] = res;
        return res;
    }
    checkpoint_online_.erase(checkpoint_id);
    checkpoint_wlc1_.erase(checkpoint_id);
    res.ok = true;
    res.outcome = DisposalOutcome::COMPLETED;
    res.stage = "ADOPTED_PURGED";
    checkpoint_plans_[checkpoint_id] = res;
    return res;
}

RetentionPlanResult DataRetentionAndDisposalService::ArchiveAndVerifyArtifacts(
        const std::string& boundary_id,
        const std::string& artifact_id,
        bool index_includes_artifact,
        bool archive_reachable
    ) {
    RetentionPlanResult res;
    online_boundaries_.insert(boundary_id);
    if (!archive_reachable || !index_includes_artifact) {
        res.ok = false;
        res.outcome = DisposalOutcome::ARCHIVE_VERIFICATION_FAILED;
        res.stage = "COPIED_VERIFICATION_FAILED";
        res.retained_replicas.push_back("online:" + boundary_id);
        res.blockers.push_back(archive_reachable ? ("missing_index:" + artifact_id) : "archive_unreachable");
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CAPABILITY_MISSING,
            "execute",
            "Archive retrieval check failed; online copy retained");
        return res;
    }
    archived_boundaries_[boundary_id] = artifact_id;
    online_boundaries_.erase(boundary_id);
    res.ok = true;
    res.outcome = DisposalOutcome::COMPLETED;
    res.stage = "SWITCHED_TO_ARCHIVE_ONLINE_PURGED";
    res.completed_replicas.push_back("archive:" + artifact_id);
    return res;
}

bool DataRetentionAndDisposalService::PurgeRawEventsAfterSummaryApproval(bool app_event_dependency_resolved) {
    if (!app_event_dependency_resolved) return false;
    online_events_.clear();
    raw_events_purged_ = true;
    return true;
}

bool DataRetentionAndDisposalService::ReplayRawEvents(
        std::vector<std::int64_t>& out_deltas,
        std::string& out_missing_range
    ) const {
    if (raw_events_purged_ && online_events_.empty()) {
        out_missing_range = "1.." + std::to_string(summary_covered_end_);
        return false;
    }
    for (const auto& [pos, delta] : online_events_) {
        (void)pos;
        out_deltas.push_back(delta);
    }
    return true;
}

std::filesystem::path DataRetentionAndDisposalService::ReplicaPath(const std::string& object_id, const std::string& replica) const {
    return archive_dir_ / "replicas" / core::Sha256::HashPrefixedHex(object_id).substr(7) /
           core::Sha256::HashPrefixedHex(replica).substr(7);
}

bool DataRetentionAndDisposalService::StoreControlledReplica(const std::string& id, const std::string& replica,
                                                            std::span<const core::u8> payload) {
    if (archive_dir_.empty() || index_path_.empty() || id.empty() || replica.empty() || disposed_objects_.contains(id)) return false;
    const auto path = ReplicaPath(id, replica);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return false;
    replicas_[id].insert(replica);
    if (!SaveDiskIndex()) return false;
    return core::WriteFileAtomically(path.string(), [&](std::ostream& out) {
        if (!payload.empty()) out.write(reinterpret_cast<const char*>(payload.data()), static_cast<std::streamsize>(payload.size()));
        return out.good();
    }, ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED).error_code == ErrorCode::SUCCESS;
}

std::optional<std::vector<core::u8>> DataRetentionAndDisposalService::ReadControlledReplica(
        const std::string& id, const std::string& replica) const {
    const auto it = replicas_.find(id);
    if (it == replicas_.end() || !it->second.contains(replica) || disposed_objects_.contains(id)) return std::nullopt;
    std::ifstream input(ReplicaPath(id, replica), std::ios::binary);
    if (!input) return std::nullopt;
    std::vector<core::u8> bytes((std::istreambuf_iterator<char>(input)), {});
    if (input.bad()) return std::nullopt;
    return bytes;
}

RetentionPlanResult DataRetentionAndDisposalService::ExecuteReplicaDisposal(const std::string& id, bool defer_backup) {
    RetentionPlanResult result;
    const auto it = replicas_.find(id);
    if (it == replicas_.end() || it->second.empty()) {
        result.outcome = DisposalOutcome::BLOCKED_ACTIVE_DEPENDENCIES;
        result.stage = "MISSING_REPLICA_LOCATIONS";
        result.blockers.push_back(id);
        return result;
    }
    if (disposed_objects_.insert(id).second && !SaveDiskIndex()) {
        disposed_objects_.erase(id);
        result.outcome = DisposalOutcome::PARTIAL_BACKUP_RETRY_PENDING;
        result.stage = "DISPOSAL_DECISION_NOT_SAVED";
        return result;
    }
    for (const auto& replica : it->second) {
        const auto path = ReplicaPath(id, replica);
        std::error_code ec;
        bool present = std::filesystem::exists(path, ec);
        if (present && !ec && !(defer_backup && replica == "backup_B") && std::filesystem::is_regular_file(path, ec)) {
            if (std::filesystem::remove(path, ec) && !ec && core::SyncDirectory(path.parent_path().string()))
                present = std::filesystem::exists(path, ec);
        }
        if (present || ec) {
            result.retained_replicas.push_back(replica);
            result.pending_steps.push_back("dispose_" + replica);
        } else result.completed_replicas.push_back(replica);
    }
    result.ok = result.retained_replicas.empty();
    result.outcome = result.ok ? DisposalOutcome::COMPLETED : DisposalOutcome::PARTIAL_BACKUP_RETRY_PENDING;
    result.stage = result.ok ? "ALL_REPLICAS_DISPOSED" : "PARTIAL_BACKUP_PENDING";
    return result;
}

bool DataRetentionAndDisposalService::RestorePrePurgeBackupReapplyingDisposal(const std::string& id, bool& accessible) {
    if (!replicas_.contains(id)) { accessible = false; return false; }
    accessible = !disposed_objects_.contains(id);
    return accessible || ExecuteReplicaDisposal(id, false).ok;
}

void DataRetentionAndDisposalService::AppendAuditRecord(const std::string& payload_id, const std::string& raw_payload) {
    const std::string p_digest = core::Sha256::HashPrefixedHex(raw_payload);
    const std::string prev = audit_chain_.empty() ? "genesis" : audit_chain_.back().chain_hash;
    const std::string ch = core::Sha256::HashPrefixedHex(prev + "|" + payload_id + "|" + p_digest);
    audit_chain_.push_back(AuditChainRecord{
        audit_chain_.size() + 1, payload_id, p_digest, prev, ch, false});
    audit_payloads_[payload_id] = raw_payload;
}

void DataRetentionAndDisposalService::DisposeAuditPayload(const std::string& payload_id) {
    audit_payloads_.erase(payload_id);
    for (auto& rec : audit_chain_) {
        if (rec.payload_id == payload_id) rec.payload_deleted = true;
    }
}

bool DataRetentionAndDisposalService::VerifyAuditChainIntegrity() const {
    std::string expected_prev = "genesis";
    for (const auto& rec : audit_chain_) {
        if (rec.prev_chain_hash != expected_prev) return false;
        const std::string expected_hash = core::Sha256::HashPrefixedHex(
            expected_prev + "|" + rec.payload_id + "|" + rec.payload_digest);
        if (rec.chain_hash != expected_hash) return false;
        expected_prev = rec.chain_hash;
    }
    return true;
}

bool DataRetentionAndDisposalService::CheckPayloadDigestAvailability(
        const std::string& payload_id,
        bool& out_payload_deleted,
        std::string& out_semantic_gap
    ) const {
    for (const auto& rec : audit_chain_) {
        if (rec.payload_id == payload_id) {
            out_payload_deleted = rec.payload_deleted || !audit_payloads_.contains(payload_id);
            if (out_payload_deleted) {
                out_semantic_gap = "original_payload_deleted:" + payload_id;
                return false;
            }
            return true;
        }
    }
    return false;
}

RetentionPlanResult DataRetentionAndDisposalService::StageArchiveWithBudget(
        const std::string& job_id,
        std::uint64_t staging_needed,
        bool simulate_lost_cleanup_response,
        bool policy_still_authorized) {
    RetentionPlanResult res;
    if (!policy_still_authorized) {
        res.ok = false;
        res.outcome = DisposalOutcome::DENIED_AUTH_OR_POLICY;
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_AUTH_DENIED,
            "execute",
            "Policy or authorization revoked before remaining cleanup step");
        return res;
    }
    const std::uint64_t free_space = (storage_capacity_ > active_data_used_)
        ? (storage_capacity_ - active_data_used_)
        : 0;
    if (staging_needed > free_space) {
        res.ok = false;
        res.outcome = DisposalOutcome::BUDGET_INSUFFICIENT;
        res.space_shortage = staging_needed - free_space;
        res.retained_replicas.push_back("active_recovery_data");
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_BUDGET_EXHAUSTED,
            "prepare",
            "Insufficient storage capacity for archive staging");
        return res;
    }
    res.stage = simulate_lost_cleanup_response ? "INDEX_SWITCHED_CLEANUP_PENDING" : "COMPLETED";
    res.ok = true;
    if (simulate_lost_cleanup_response) {
        res.pending_steps.push_back("purge_old_replica:" + job_id);
    }
    budget_jobs_[job_id] = res;
    return res;
}

RetentionPlanResult DataRetentionAndDisposalService::TakeoverPendingStorageJob(
        const std::string& job_id,
        bool live_policy_and_auth_ok
    ) {
    auto& job = budget_jobs_.at(job_id);
    if (!live_policy_and_auth_ok) {
        job.ok = false;
        job.outcome = DisposalOutcome::DENIED_AUTH_OR_POLICY;
        job.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_AUTH_DENIED,
            "recover",
            "Live policy/auth changed prior to remaining cleanup");
        return job;
    }
    job.ok = true;
    job.outcome = DisposalOutcome::COMPLETED;
    job.pending_steps.clear();
    job.stage = "COMPLETED_AFTER_TAKEOVER";
    return job;
}

void DataRetentionAndDisposalService::ConfigureDiskBacking(
        std::filesystem::path archive_dir,
        std::filesystem::path index_path) {
    archive_dir_ = std::move(archive_dir);
    index_path_ = std::move(index_path);
}

bool DataRetentionAndDisposalService::ArchiveCheckpointToDisk(
        const std::string& checkpoint_id,
        const WorldCheckpoint& cp,
        DiskArchiveEntry* out_entry,
        std::string* error_message) {
    if (checkpoint_id.empty() || archive_dir_.empty()) {
        if (error_message) *error_message = "Disk archive directory or checkpoint_id is empty";
        return false;
    }
    std::vector<u8> raw_wlc1;
    if (WorldCheckpointCodec::Encode(cp, &raw_wlc1, error_message) != ErrorCode::SUCCESS) {
        return false;
    }
    const std::vector<u8> compressed = core::GzipCompress(raw_wlc1);
    std::error_code ec;
    std::filesystem::create_directories(archive_dir_, ec);
    if (ec) {
        if (error_message) *error_message = "Failed to create archive directory: " + ec.message();
        return false;
    }
    std::string safe_id;
    safe_id.reserve(checkpoint_id.size());
    for (const char c : checkpoint_id) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            safe_id.push_back(c);
        } else {
            safe_id.push_back('_');
        }
    }
    const auto archive_path = archive_dir_ / (safe_id + ".wlc1.gz");
    const auto wr = core::WriteFileAtomically(
        archive_path.string(),
        [&compressed](std::ostream& out) {
            if (!compressed.empty()) {
                out.write(reinterpret_cast<const char*>(compressed.data()),
                          static_cast<std::streamsize>(compressed.size()));
            }
            return out.good();
        },
        ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
    if (wr.error_code != ErrorCode::SUCCESS) {
        if (error_message) *error_message = "Failed to atomically write compressed archive";
        return false;
    }

    DiskArchiveEntry entry{};
    entry.checkpoint_id = checkpoint_id;
    entry.archive_path = archive_path.string();
    entry.archive_sha256 = core::Sha256::HashPrefixedHex(compressed);
    entry.raw_wlc1_sha256 = core::Sha256::HashPrefixedHex(raw_wlc1);
    entry.world_revision = cp.revision;
    entry.world_time = cp.time;
    entry.raw_bytes = raw_wlc1.size();
    entry.compressed_bytes = compressed.size();
    entry.online_purged = false;
    disk_archives_[checkpoint_id] = entry;
    if (!VerifyDiskArchive(checkpoint_id, error_message)) {
        disk_archives_.erase(checkpoint_id);
        return false;
    }
    static_cast<void>(AppendCheckpointAuditRecord(checkpoint_id, cp));
    if (!index_path_.empty() && !SaveDiskIndex(error_message)) {
        return false;
    }
    if (out_entry) *out_entry = entry;
    return true;
}

bool DataRetentionAndDisposalService::VerifyDiskArchive(
        const std::string& checkpoint_id,
        std::string* error_message) const {
    const auto it = disk_archives_.find(checkpoint_id);
    if (it == disk_archives_.end()) {
        if (error_message) *error_message = "Archive record not found: " + checkpoint_id;
        return false;
    }
    WorldCheckpoint checkpoint;
    return ReadDiskArchive(it->second,checkpoint,error_message);
}

bool DataRetentionAndDisposalService::ReadDiskArchive(const DiskArchiveEntry& entry,
        WorldCheckpoint& checkpoint,std::string* error_message) {
    std::ifstream in(entry.archive_path, std::ios::binary);
    if (!in.is_open()) {
        if (error_message) *error_message = "Archive file missing on disk: " + entry.archive_path;
        return false;
    }
    std::vector<u8> gz_bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (core::Sha256::HashPrefixedHex(gz_bytes) != entry.archive_sha256) {
        if (error_message) *error_message = "Archive SHA-256 mismatch on disk";
        return false;
    }
    std::vector<u8> raw_wlc1;
    if (core::GzipDecompress(gz_bytes, raw_wlc1) != core::DeflateError::NONE) {
        if (error_message) *error_message = "Archive gzip decompression failed";
        return false;
    }
    if (core::Sha256::HashPrefixedHex(raw_wlc1) != entry.raw_wlc1_sha256) {
        if (error_message) *error_message = "Decompressed WLC1 SHA-256 mismatch";
        return false;
    }
    WorldCheckpoint decoded;
    if (WorldCheckpointCodec::Decode(raw_wlc1, &decoded, error_message) != ErrorCode::SUCCESS) {
        return false;
    }
    if (decoded.revision!=entry.world_revision || decoded.time!=entry.world_time || entry.raw_bytes!=raw_wlc1.size()) {
        if (error_message) *error_message="Archive boundary differs from its index";
        return false;
    }
    decoded.Swap(checkpoint);
    return true;
}

RetentionPlanResult DataRetentionAndDisposalService::PurgeOnlineCheckpointFiles(
        const std::string& checkpoint_id,
        const std::vector<std::filesystem::path>& online_files,
        std::string* error_message) {
    RetentionPlanResult res;
    if (const auto rit = checkpoint_refs_.find(checkpoint_id);
        rit != checkpoint_refs_.end() && !rit->second.empty()) {
        res.ok = false;
        res.outcome = DisposalOutcome::BLOCKED_ACTIVE_DEPENDENCIES;
        for (const auto& ref : rit->second) res.blockers.push_back("active_ref:" + ref);
        res.stage = "BLOCKED_BY_ACTIVE_REFS";
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CONTENT_CONFLICT, "decide",
            "Active branch/subscription/migration references block checkpoint purge");
        if (error_message) *error_message = "Active references block checkpoint purge";
        return res;
    }
    if (!VerifyDiskArchive(checkpoint_id, error_message)) {
        res.ok = false;
        res.outcome = DisposalOutcome::ARCHIVE_VERIFICATION_FAILED;
        res.stage = "ARCHIVE_VERIFY_FAILED";
        res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_PERSISTENCE_FAILED, "execute",
            error_message ? *error_message : "Archive verification failed");
        return res;
    }
    std::error_code ec;
    for (const auto& path : online_files) {
        if (std::filesystem::exists(path, ec)) {
            std::filesystem::remove(path, ec);
            if (ec) {
                res.ok = false;
                res.outcome = DisposalOutcome::PARTIAL_BACKUP_RETRY_PENDING;
                res.stage = "PARTIAL_DELETE_ERROR";
                if (error_message) *error_message = "Failed to remove online file: " + ec.message();
                return res;
            }
            res.completed_replicas.push_back(path.string());
        }
    }
    checkpoint_online_.erase(checkpoint_id);
    checkpoint_wlc1_.erase(checkpoint_id);
    if (auto it = disk_archives_.find(checkpoint_id); it != disk_archives_.end()) {
        it->second.online_purged = true;
    }
    if (!index_path_.empty() && !SaveDiskIndex(error_message)) {
        res.ok=false;
        res.stage="ARCHIVE_INDEX_PENDING";
        res.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_PERSISTENCE_FAILED,"execute",
            "Could not persist the archive location");
        return res;
    }
    res.ok = true;
    res.outcome = DisposalOutcome::COMPLETED;
    res.stage = "PURGED_AFTER_VERIFIED_ARCHIVE";
    return res;
}

bool DataRetentionAndDisposalService::SaveDiskIndex(std::string* error_message) const {
    if (index_path_.empty()) return true;
    std::error_code ec;
    if (index_path_.has_parent_path()) {
        std::filesystem::create_directories(index_path_.parent_path(), ec);
    }
    core::Value::Array entries;
    for (const auto& [id, e] : disk_archives_) {
        (void)id;
        entries.emplace_back(core::Value::Object{
            {"checkpoint_id", core::Value(e.checkpoint_id)},
            {"archive_path", core::Value(e.archive_path)},
            {"archive_sha256", core::Value(e.archive_sha256)},
            {"raw_wlc1_sha256", core::Value(e.raw_wlc1_sha256)},
            {"world_revision", core::Value(core::Decimal{std::to_string(e.world_revision)})},
            {"world_time", core::Value(core::Decimal{std::to_string(e.world_time)})},
            {"raw_bytes", core::Value(core::Decimal{std::to_string(e.raw_bytes)})},
            {"compressed_bytes", core::Value(core::Decimal{std::to_string(e.compressed_bytes)})},
            {"online_purged", core::Value(e.online_purged)},
        });
    }
    core::Value::Array locations;
    for (const auto& [id, names] : replicas_) {
        core::Value::Array copies;
        for (const auto& name : names) copies.emplace_back(name);
        locations.emplace_back(core::Value::Object{{"id", core::Value(id)}, {"copies", core::Value(std::move(copies))},
                                                   {"disposed", core::Value(disposed_objects_.contains(id))}});
    }
    const core::Value root(core::Value::Object{
        {"controlled_replicas", core::Value(std::move(locations))},
        {"schema", core::Value("worldloom.retention-index/1")},
        {"summary_state", core::Value(core::Decimal{std::to_string(summary_state_)})},
        {"archives", core::Value(std::move(entries))},
    });
    std::string text;
    if (core::SerializeCanonicalJson(root, text) != core::JsonError::NONE) {
        if (error_message) *error_message = "Failed to serialize retention_index.json";
        return false;
    }
    const auto wr = core::WriteFileAtomically(
        index_path_.string(),
        [&text](std::ostream& out) {
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            return out.good();
        },
        ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
    if (wr.error_code != ErrorCode::SUCCESS) {
        if (error_message) *error_message = "Failed to save retention_index.json";
        return false;
    }
    return true;
}

bool DataRetentionAndDisposalService::LoadDiskIndex(std::string* error_message) {
    if (index_path_.empty()) return true;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(index_path_, ec)) return true;
    std::ifstream in(index_path_, std::ios::binary);
    if (!in.is_open()) {
        if (error_message) *error_message = "Failed to open retention_index.json";
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    core::Value root;
    if (core::ParseJson(text, root) != core::JsonError::NONE) {
        if (error_message) *error_message = "Invalid JSON in retention_index.json";
        return false;
    }
    const auto* arr_val = core::Member(root, "archives");
    const auto* arr = arr_val ? std::get_if<core::Value::Array>(&arr_val->data) : nullptr;
    if (!arr) return true;
    std::map<std::string, DiskArchiveEntry> loaded;
    for (const auto& item : *arr) {
        DiskArchiveEntry e{};
        static_cast<void>(core::common_detail::ReadString(item, "checkpoint_id", e.checkpoint_id));
        static_cast<void>(core::common_detail::ReadString(item, "archive_path", e.archive_path));
        static_cast<void>(core::common_detail::ReadString(item, "archive_sha256", e.archive_sha256));
        static_cast<void>(core::common_detail::ReadString(item, "raw_wlc1_sha256", e.raw_wlc1_sha256));
        if (const auto* v = core::Member(item, "world_revision")) {
            if (const auto* d = std::get_if<core::Decimal>(&v->data)) e.world_revision = std::stoull(d->text);
        }
        if (const auto* v = core::Member(item, "world_time")) {
            if (const auto* d = std::get_if<core::Decimal>(&v->data)) e.world_time = std::stoll(d->text);
        }
        if (const auto* v = core::Member(item, "raw_bytes")) {
            if (const auto* d = std::get_if<core::Decimal>(&v->data)) e.raw_bytes = static_cast<std::size_t>(std::stoull(d->text));
        }
        if (const auto* v = core::Member(item, "compressed_bytes")) {
            if (const auto* d = std::get_if<core::Decimal>(&v->data)) e.compressed_bytes = static_cast<std::size_t>(std::stoull(d->text));
        }
        if (const auto* v = core::Member(item, "online_purged")) {
            if (const auto* b = std::get_if<bool>(&v->data)) e.online_purged = *b;
        }
        if (!e.checkpoint_id.empty()) loaded[e.checkpoint_id] = std::move(e);
    }
    decltype(replicas_) replicas;
    decltype(disposed_objects_) disposed;
    if (const auto* locations = core::Member(root, "controlled_replicas")) {
        const auto* rows = std::get_if<core::Value::Array>(&locations->data);
        if (!rows) return false;
        for (const auto& row : *rows) {
            std::string id; bool deleted = false;
            const auto* cv = core::Member(row, "copies");
            const auto* copies = cv ? std::get_if<core::Value::Array>(&cv->data) : nullptr;
            if (!copies || copies->empty() || !core::common_detail::ReadString(row, "id", id) || id.empty() ||
                !core::common_detail::ReadBool(row, "disposed", deleted)) return false;
            for (const auto& v : *copies) {
                const auto* name = std::get_if<std::string>(&v.data);
                if (!name || name->empty()) return false;
                replicas[id].insert(*name);
            }
            if (deleted) disposed.insert(id);
        }
    }
    disk_archives_.swap(loaded);
    replicas_.swap(replicas);
    disposed_objects_.swap(disposed);
    for (const auto& id : disposed_objects_) {
        bool accessible;
        if (!RestorePrePurgeBackupReapplyingDisposal(id, accessible)) return false;
    }
    return true;
}

} // namespace worldloom::kernel
