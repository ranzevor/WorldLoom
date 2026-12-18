#include "../worldloom-runtime/presentation_assets.hpp"
#include "studio_access.hpp"
#include "studio_support.hpp"

namespace worldloom::apps {
using namespace studio_detail;

[[nodiscard]] std::string EncodeHexBytesLocal(std::span<const u8> bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2u);
    for (u8 b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0Fu]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

external::WorldHttpApiResponse WorldLoomHostApp::HandleApiGet(
    std::string_view path,
    std::string_view query,
    const std::map<std::string, std::string>& headers
) {
    if (path=="/api/v1/game")
        return JsonResponse(200,Value(Value::Object{{"ok",Value(true)},{"mode",Value("library")},{"saving",Value(false)}}));
    if (path=="/api/v1/editor-modules") {
        Value::Array names;
        for (const auto& id:presentation::Editors(*package_loader_.Extensions())) names.emplace_back(id);
        return JsonResponse(200,Value(Value::Object{{"ok",Value(true)},{"editors",Value(std::move(names))}}));
    }
    if (path == "/api/v1/status") {
        std::size_t world_count = 0;
        {
            std::lock_guard<std::mutex> lock(worlds_mutex_);
            world_count = worlds_.size();
        }
        std::set<std::string> mcp_tool_names;
        for (const auto& prof : ext_wb_.ListServiceProfiles()) {
            for (const auto& tb : prof.tools) mcp_tool_names.insert(tb.name);
        }
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "service", Value{"worldloom_host"});
        common_detail::PutField(out, "authority", Value{config_.authority});
        common_detail::PutField(out, "bound_port", MakeDecimalU64(server_.BoundPort()));
        common_detail::PutField(out, "studio_enabled", Value{!config_.studio_root.empty()});
        common_detail::PutField(out, "client_enabled", Value{!config_.client_root.empty()});
        if (!config_.client_root.empty()) {
            common_detail::PutField(out, "client_play_url", Value{"/play/"});
        }
        common_detail::PutField(out, "data_dir", Value{config_.data_dir.string()});
        common_detail::PutField(out, "hosted_world_count", MakeDecimalU64(world_count));
        common_detail::PutField(out, "packages_count", MakeDecimalU64(package_loader_.ListPackages().size()));
        common_detail::PutField(out, "mcp_tools_count", MakeDecimalU64(mcp_tool_names.size()));
        {
            const auto tctx = SchedulerSnapshot();
            Value::Object sched;
            common_detail::PutField(sched, "current_tick", MakeDecimalU64(tctx.current_tick_count));
            common_detail::PutField(sched, "last_frame_work_us", MakeDecimalU64(tctx.last_frame_work_us));
            common_detail::PutField(sched, "circuit_breaker_level", MakeDecimalU64(tctx.circuit_breaker_level));
            common_detail::PutField(sched, "dag_stages", MakeDecimalU64(dag_exec_count_));
            common_detail::PutField(sched, "active_ws_world_clients", MakeDecimalU64(ActiveWorldClientCount()));
            common_detail::PutField(out, "scheduler", common_detail::MakeObject(std::move(sched)));
        }
        common_detail::PutField(out, "auth_required", Value{true});
        common_detail::PutField(out, "api_requests", MakeDecimalU64(total_api_requests_.load()));
        common_detail::PutField(out, "mcp_calls", MakeDecimalU64(total_mcp_calls_.load()));
        common_detail::PutField(out, "server_time_utc", Value{CurrentIso8601Utc()});
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    CommonPrincipalRef caller;
    {
        const std::string_view required_perm =
            (path == "/api/v1/principals" || path == "/api/v1/auth/state") ? "auth:manage"
            : path == "/api/v1/authoring/composer" ? "draft:edit"
            : path.starts_with("/api/v1/authoring/") ? "draft:read"
            : (path == "/api/v1/audit") ? "audit:read"
            : (path == "/api/v1/worlds/inspect") ? ""
            : "world:query";
        int auth_status = 401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers, nullptr, query, required_perm, &caller, &auth_status, &auth_err)) {
            return ErrorResponse(auth_status, auth_err, auth_status == 401 ? "unauthorized" : "forbidden");
        }
    }

    std::string world;
    if (MatchWorldSubpath(path,"/manifest",world)) return GameManifest(caller,world);
    if (caller.subject.starts_with("player:")) {
        if (path=="/api/v1/worlds") {
            std::lock_guard lock(worlds_mutex_);
            Value::Array library;
            for (const auto& [key,session]:worlds_) {
                if (!session.ActiveRuntime() || !CanAccessHostedWorld(caller,session,"world:query")) continue;
                library.emplace_back(Value::Object{
                    {"world_key",Value(key)},{"world_id",Value(session.world_id)},{"branch_id",Value(session.branch_id)},
                    {"title",Value(session.title)},{"summary",Value(session.summary)},
                    {"dimensions",MakeDecimalI64(session.projection ? session.projection->Dimensions() : 0)}});
            }
            return JsonResponse(200,Value(Value::Object{{"ok",Value(true)},{"worlds",Value(std::move(library))}}));
        }
        if (path=="/api/v1/worlds/inspect")
            return WorldInspection(path,query,caller);
        return ErrorResponse(403,"请用玩家入口查看游戏","forbidden");
    }

    if (path == "/api/v1/authoring/projects")
        return JsonResponse(200,Value(Value::Object{{"ok",Value(true)},{"projects",ProjectList()},
            {"persistent",Value(!config_.data_dir.empty())}}));
    if (path == "/api/v1/authoring/composer") return JsonResponse(200, ComposerInfo(caller));

    if (path == "/api/v1/packages") {
        (void)package_loader_.Discover(config_.packages_dir);
        Value::Array arr;
        for (const auto* pkg : package_loader_.ListPackages()) {
            if (!pkg) continue;
            Value::Object po;
            if (pkg->native_extensions) pkg->native_extensions->Write(po);
            common_detail::PutField(po, "package_id", Value{pkg->package_id});
            common_detail::PutField(po, "display_name", Value{pkg->display_name});
            common_detail::PutField(po, "version", Value{pkg->version_text});
            common_detail::PutField(po, "schema", Value{pkg->schema});
            common_detail::PutField(po, "is_spatial", Value{pkg->is_spatial});
            common_detail::PutField(po, "dimensions", MakeDecimalI64(pkg->dimensions));
            common_detail::PutField(po, "lock_verified", Value{pkg->lock_verified});
            common_detail::PutField(po, "content_digest", Value{pkg->content_digest});
            Value::Array caps, drvs, deps;
            for (const auto& c : pkg->capability_bindings) caps.push_back(Value{c});
            for (const auto& d : pkg->driver_capabilities) drvs.push_back(Value{d});
            for (const auto& dep : pkg->dependencies) {
                Value::Object dp;
                common_detail::PutField(dp, "package_id", Value{dep.package_id});
                common_detail::PutField(dp, "version_constraint", Value{dep.version_constraint});
                deps.push_back(common_detail::MakeObject(std::move(dp)));
            }
            common_detail::PutField(po, "capability_bindings", Value{std::move(caps)});
            common_detail::PutField(po, "driver_capabilities", Value{std::move(drvs)});
            common_detail::PutField(po, "dependencies", Value{std::move(deps)});
            common_detail::PutField(po, "renderer_binding", pkg->renderer_binding_json);
            common_detail::PutField(po, "instantiation_params_schema", pkg->instantiation_params_schema);
            arr.push_back(common_detail::MakeObject(std::move(po)));
        }
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "packages", Value{std::move(arr)});
        Value::Array issues;
        for (const auto& issue:package_loader_.DiscoveryIssues()) issues.emplace_back(issue);
        common_detail::PutField(out,"package_issues",Value(std::move(issues)));
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    if (path == "/api/v1/audit") {
        std::lock_guard<std::mutex> lock(worlds_mutex_);
        const auto entries = ext_wb_.SnapshotAudit();
        const auto vres = observability::CryptographicAuditLedger{}.VerifyChainIntegrity(entries);
        Value::Array earr;
        const std::size_t start_i = entries.size() > 128u ? entries.size() - 128u : 0u;
        for (std::size_t i = start_i; i < entries.size(); ++i) {
            const auto& e = entries[i];
            Value::Object eo;
            common_detail::PutField(eo, "sequence_id", MakeDecimalU64(e.sequence_id));
            common_detail::PutField(eo, "timestamp_tick", MakeDecimalU64(e.timestamp_tick));
            common_detail::PutField(eo, "action_opcode", MakeDecimalU64(e.action_opcode));
            common_detail::PutField(eo, "actor_guid", MakeDecimalU64(e.actor_guid));
            common_detail::PutField(eo, "payload_bytes_len", MakeDecimalU64(e.payload_bytes_len));
            common_detail::PutField(eo, "payload_sha_half", Value{EncodeHexBytesLocal(e.payload_sha_half)});
            common_detail::PutField(eo, "prev_entry_hash_prefix", Value{EncodeHexBytesLocal(e.prev_entry_hash_prefix)});
            common_detail::PutField(eo, "entry_hash_prefix", Value{EncodeHexBytesLocal(e.entry_hash_prefix)});
            earr.push_back(common_detail::MakeObject(std::move(eo)));
        }
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "chain_valid", Value{vres.valid});
        common_detail::PutField(out, "corrupted_seq_id", MakeDecimalU64(vres.corrupted_seq_id));
        common_detail::PutField(out, "total_entries", MakeDecimalU64(entries.size()));
        common_detail::PutField(out, "entries", Value{std::move(earr)});
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    if (path == "/api/v1/profiles") {
        Value::Array arr;
        for (const auto& p : ext_wb_.ListServiceProfiles()) arr.push_back(p.ToValue());
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "profiles", Value{std::move(arr)});
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    if (path=="/api/v1/principals") {
        std::lock_guard guard(worlds_mutex_);
        const auto now=CurrentIso8601Utc();
        auto& auth=wb_.Authorization();
        const auto revision=auth.AuthorityRevision();
        Value::Array people,scopes;
        for (const auto& [token,details]:principal_directory_) {
            if (details.first=="player") continue;
            CommonPrincipalRef person;
            if (!auth.DescribeBinding(token,person)) continue;
            const bool managed=details.first.starts_with("managed/");
            const auto role=managed?details.first.substr(8):details.first;
            const auto effective=auth.AccessFor(person,now);
            Value::Array actions,entries;
            std::set<std::string> names;
            for (const auto& grant:effective.grants) {
                if (names.insert(grant.action).second) actions.emplace_back(grant.action);
                Value::Object item{{"scope",grant.scope_filter.ToValue()},{"action",Value(grant.action)}};
                if (grant.expires_at) item.emplace_back("expires_at",Value(*grant.expires_at));
                entries.emplace_back(std::move(item));
            }
            people.emplace_back(Value::Object{{"principal",person.ToValue()},{"label",Value(details.second)},
                {"role",Value(role)},{"managed",Value(managed)},{"grants",Value(std::move(entries))},
                {"actions",Value(std::move(actions))},{"proposals_only",Value(auth.ProposalsOnly(person))}});
        }
        const auto instances=[&](const auto& entries) {
            for (const auto& [key,world]:entries)
                scopes.emplace_back(Value::Object{{"title",Value(world.title)},{"world_key",Value(key)},
                    {"scope",access::Scope(config_.authority,world).ToValue()}});
        };
        instances(worlds_);instances(unloaded_);
        return JsonResponse(200,Value(Value::Object{{"ok",Value(true)},{"principals",Value(std::move(people))},
            {"authority_revision",Value(std::to_string(revision))},{"roles",access::Duties()},
            {"instances",Value(std::move(scopes))}}));
    }

    if (path == "/api/v1/authoring/state") {
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "scalar_profile_ref", wb_.ScalarProfileRef().ToValue());
        common_detail::PutField(out, "relations_profile_ref", wb_.RelationsProfileRef().ToValue());
        common_detail::PutField(out, "definition_body_schema_ref", wb_.SchemaRefFor("DefinitionBody").ToValue());
        common_detail::PutField(out, "typed_value_schema_ref", wb_.SchemaRefFor("TypedValue").ToValue());
        common_detail::PutField(out, "identifier_schema_ref", wb_.SchemaRefFor("Identifier").ToValue());
        common_detail::PutField(out, "scalar_semantics_ref", wb_.ScalarSemanticsRef().ToValue());
        common_detail::PutField(out, "relations_semantics_ref", wb_.RelationsSemanticsRef().ToValue());
        common_detail::PutField(out, "default_exec_profile_ref", wb_.DefaultExecutionProfileRef().ToValue());
        common_detail::PutField(out, "relations_exec_profile_ref", wb_.RelationsExecutionProfileRef().ToValue());
        common_detail::PutField(out, "default_storage_profile_ref", wb_.DefaultStorageProfileRef().ToValue());
        common_detail::PutField(out, "catalog_snapshot_ref", wb_.CatalogSnapshotRef().ToValue());
        auto workbench = wb_.InspectWorkbenchState();
        // The package picker lists the latest version. Drafts can refer to other installed versions.
        Value::Array schemas;
        std::set<std::pair<std::string, std::string>> seen;
        const auto* drafts = Member(workbench, "drafts");
        if (const auto* rows = drafts ? std::get_if<Value::Array>(&drafts->data) : nullptr) {
            for (const auto& row : *rows) {
                const auto* content = Member(row, "content");
                const auto* value = content ? Member(*content, "value") : nullptr;
                const auto* source = value ? Member(*value, "package_source") : nullptr;
                std::string id, digest, version;
                if (!source || !common_detail::ReadString(*source, "package_id", id) || id.empty() ||
                    !common_detail::ReadString(*source, "content_id", digest) || digest.empty() ||
                    !common_detail::ReadString(*source, "version", version)) continue;
                const auto* pkg = package_loader_.FindPackage(id, digest);
                if (!pkg || !pkg->lock_verified || pkg->version_text != version || !seen.emplace(id, digest).second) continue;
                schemas.emplace_back(Value::Object{
                    {"package_id", Value{id}}, {"content_id", Value{digest}}, {"version", Value{version}},
                    {"display_name", Value{pkg->display_name}}, {"instantiation_params_schema", pkg->instantiation_params_schema}});
            }
        }
        common_detail::PutField(out, "package_schemas", Value{std::move(schemas)});
        common_detail::PutField(out, "workbench", std::move(workbench));
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    if (path == "/api/v1/worlds") {
        std::lock_guard<std::mutex> lock(worlds_mutex_);
        Value::Array arr;
        for (const auto& [wkey, sess] : worlds_) {
            const auto* rt = sess.ActiveRuntime();
            if (!rt) continue;
            PartitionedWorldSnapshot pages;
            const auto snap = sess.generic_shared
                ? rt->FilteredSnapshotWithPartitions(sess.SnapshotFilter(), pages)
                : rt->Snapshot();
            std::size_t active_ents = sess.generic_shared ? pages.EntityCount() : snap.entities.size();
            for (const auto& [pid, label] : sess.entity_labels) {
                if (label.retired && (sess.generic_shared ? pages.HasEntity(pid) : snap.HasEntity(pid)))
                    --active_ents;
            }
            std::size_t open_rels = 0, closed_rels = 0, scheduled_rels=0;
            if (snap.relations.IsPresent() && snap.relations.Get() != nullptr) {
                for (const auto& [_, fact] : snap.relations.Get()->facts) {
                    if (!RelationTerm::Open(fact,snap.time)) ++closed_rels;
                    else if (snap.time<fact.spec.begin) ++scheduled_rels;
                    else ++open_rels;
                }
            }
            Value::Object wo;
            common_detail::PutField(wo, "world_key", Value{wkey});
            common_detail::PutField(wo, "world_id", Value{sess.world_id});
            common_detail::PutField(wo, "branch_id", Value{sess.branch_id});
            common_detail::PutField(wo, "parent_branch", Value{sess.parent_branch});
            common_detail::PutField(wo, "template_id", Value{sess.template_id});
            common_detail::PutField(wo, "package_id", Value{sess.package_id});
            common_detail::PutField(wo, "domain", Value{sess.domain});
            common_detail::PutField(wo, "domain_label", Value{sess.domain_label});
            common_detail::PutField(wo, "title", Value{sess.title});
            common_detail::PutField(wo, "summary", Value{sess.summary});
            common_detail::PutField(wo, "is_spatial", Value{sess.projection ? sess.projection->IsSpatial() : false});
            common_detail::PutField(wo, "dimensions", MakeDecimalI64(sess.projection ? sess.projection->Dimensions() : 0));
            common_detail::PutField(wo, "play_url", Value{"/play/?world=" + wkey});
            common_detail::PutField(wo, "definition_version", MakeDecimalU64(rt->GetDefinitionVersion()));
            common_detail::PutField(wo, "revision", MakeDecimalU64(snap.revision));
            common_detail::PutField(wo, "world_time", MakeDecimalI64(snap.time));
            common_detail::PutField(wo, "entity_count", MakeDecimalU64(active_ents));
            common_detail::PutField(wo, "relation_count", MakeDecimalU64(open_rels));
            common_detail::PutField(wo, "closed_relation_count", MakeDecimalU64(closed_rels));
            common_detail::PutField(wo, "scheduled_relation_count", MakeDecimalU64(scheduled_rels));
            common_detail::PutField(wo, "rule_count", MakeDecimalU64(sess.rules.size()));
            common_detail::PutField(wo, "active_action_count", MakeDecimalU64(sess.ActiveRuntime()?sess.ActiveRuntime()->ActiveActions().size():0u));
            common_detail::PutField(wo, "checkpoint_count", MakeDecimalU64(sess.checkpoints.size()));
            if (sess.workbench_release_ref) {
                common_detail::PutField(wo, "release_ref", sess.workbench_release_ref->ToValue());
            }
            if (sess.workbench_world_ref) {
                common_detail::PutField(wo, "workbench_world_ref", sess.workbench_world_ref->ToValue());
            }
            arr.push_back(common_detail::MakeObject(std::move(wo)));
        }
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "worlds", Value{std::move(arr)});
        Value::Array unavailable;
        const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
        if (wb_.Authorization().HasActiveGrant(caller,"draft:read",project,CurrentIso8601Utc())) {
            for (const auto& [key,entry]:unavailable_) {
                std::string title;
                (void)common_detail::ReadString(entry.first,"title",title);
                unavailable.emplace_back(Value::Object{{"world_key",Value(key)},{"title",Value(title)},{"reason",Value(entry.second)}});
            }
        }
        common_detail::PutField(out,"unavailable",Value(std::move(unavailable)));
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    if (path.starts_with("/api/v1/worlds/")) return WorldInspection(path,query,caller);
    if (path == "/api/v1/auth/state") {
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "authorization", SanitizeAuthStateForHttp(wb_.Authorization().ToValue()));
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    if (path == "/api/v1/budgets") {
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "budgets", wb_.Budgets().ToValue());
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    if (path == "/api/v1/telemetry") {
        std::vector<observability::TelemetryMetricSamplePOD> buf(64);
        core::usize n_samples = 0;
        double ewma = 0.0;
        u32 spikes = 0;
        u64 write_cursor = 0;
        {
            std::lock_guard<std::mutex> lock(telemetry_mutex_);
            n_samples = telemetry_ring_.ReadBatch(telemetry_read_cursor_, buf);
            ewma = telemetry_agg_.GetEWMA();
            spikes = telemetry_agg_.GetSpikeAlertCount();
            write_cursor = telemetry_ring_.GetWriteCursor();
        }
        std::vector<f64> lats;
        lats.reserve(n_samples);
        for (core::usize i = 0; i < n_samples; ++i) {
            lats.push_back(static_cast<f64>(buf[i].duration_ns) / 1000.0);
        }
        const auto quant = observability::TelemetryAggregator::ComputeQuantiles(lats);

        u64 agg_submitted = 0, agg_committed = 0, agg_rejected = 0, agg_ck_exp = 0, agg_ck_rst = 0;
        u64 time_backlog_steps = 0;
        u64 durable_ns = 0;
        u64 failed_rules = 0;
        Value::Array scheduled_ns, scheduled_calls, scheduled_ids;
        WorldWalBoundaryMetrics wal{};
        {
            std::lock_guard<std::mutex> lock(worlds_mutex_);
            durable_ns = durability_ns_;
            failed_rules = scheduled_rule_failures_;
            for (const auto& [id,n] : scheduled_rule_calls_) {
                scheduled_ids.push_back(MakeDecimalU64(id));
                scheduled_ns.push_back(MakeDecimalU64(scheduled_rule_ns_.at(id)));
                scheduled_calls.push_back(MakeDecimalU64(n));
            }
            for (const auto& [_, sess] : worlds_) {
                const auto* rt = sess.ActiveRuntime();
                if (!rt) continue;
                const auto m = rt->GetRuntimeMetrics();
                time_backlog_steps = (std::max<u64>)(time_backlog_steps, sess.world_tick_phase / 1'000'000'000ull);
                agg_submitted += m.incremental_commits + m.occ_commits;
                agg_committed += m.incremental_commits;
                agg_rejected += m.occ_conflicts;
                agg_ck_exp += m.full_checkpoint_checks;
                agg_ck_rst += m.full_world_copies;
                if (sess.durable_store) {
                    const auto w = sess.durable_store->BoundaryMetrics();
                    wal.boundaries += w.boundaries;
                    wal.rotations += w.rotations;
                    wal.record_bytes += w.record_bytes;
                    wal.write_and_sync_ns += w.write_and_sync_ns;
                    wal.rotation_ns += w.rotation_ns;
                    wal.pending_boundaries += w.pending_boundaries;
                    wal.failed_writers += w.failed_writers;
                }
            }
        }

        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "api_requests", MakeDecimalU64(total_api_requests_.load()));
        common_detail::PutField(out, "mcp_calls", MakeDecimalU64(total_mcp_calls_.load()));
        common_detail::PutField(out, "ring_write_cursor", MakeDecimalU64(write_cursor));
        common_detail::PutField(out, "ewma_us", MakeDecimalF64(ewma));
        common_detail::PutField(out, "p50_us", MakeDecimalF64(quant.p50_us));
        common_detail::PutField(out, "p90_us", MakeDecimalF64(quant.p90_us));
        {
            std::array<core::u64, 6> ns{}, totals{};
            const auto tctx = SchedulerSnapshot(&ns, &totals);
            Value::Array total_ns;
            for (const auto v : totals) total_ns.push_back(MakeDecimalU64(v));
            Value::Array st_ns;
            for (const auto v : ns) st_ns.push_back(MakeDecimalU64(v));
            Value::Array st_us;
            for (const auto v : tctx.stage_work_us) st_us.push_back(MakeDecimalU64(v));
            Value::Object sched;
            common_detail::PutField(sched, "current_tick", MakeDecimalU64(tctx.current_tick_count));
            common_detail::PutField(sched, "last_frame_work_us", MakeDecimalU64(tctx.last_frame_work_us));
            common_detail::PutField(sched, "circuit_breaker_level", MakeDecimalU64(tctx.circuit_breaker_level));
            common_detail::PutField(sched, "stage_work_us", Value{std::move(st_us)});
            common_detail::PutField(sched, "stage_work_ns", Value{std::move(st_ns)});
            common_detail::PutField(sched, "stage_total_ns", Value{std::move(total_ns)});
            common_detail::PutField(sched, "scheduled_rule_total_ns", Value{std::move(scheduled_ns)});
            common_detail::PutField(sched,"scheduled_rule_ids",Value{std::move(scheduled_ids)});
        common_detail::PutField(sched, "scheduled_rule_calls", Value{std::move(scheduled_calls)});
            common_detail::PutField(sched, "scheduled_rule_failures", MakeDecimalU64(failed_rules));
            common_detail::PutField(sched, "durability_total_ns", MakeDecimalU64(durable_ns));
            common_detail::PutField(sched, "wal", common_detail::MakeObject({
                {"boundaries", MakeDecimalU64(wal.boundaries)}, {"rotations", MakeDecimalU64(wal.rotations)},
                {"record_bytes", MakeDecimalU64(wal.record_bytes)}, {"write_and_sync_ns", MakeDecimalU64(wal.write_and_sync_ns)},
                {"rotation_ns", MakeDecimalU64(wal.rotation_ns)}, {"pending_boundaries", MakeDecimalU64(wal.pending_boundaries)},
                {"failed_writers", MakeDecimalU64(wal.failed_writers)}}));
            common_detail::PutField(sched, "world_time_backlog_steps", MakeDecimalU64(time_backlog_steps));
            {
                std::lock_guard guard(ws_clients_mutex_);
                common_detail::PutField(sched, "pending_ws_commands", MakeDecimalU64(pending_ws_commands_.size()));
            }
            common_detail::PutField(sched, "kinematic_steps", MakeDecimalU64(TotalKinematicSteps()));
            common_detail::PutField(sched, "causal_flushes", MakeDecimalU64(TotalCausalFlushes()));
            common_detail::PutField(sched, "active_ws_world_clients", MakeDecimalU64(ActiveWorldClientCount()));
            common_detail::PutField(out, "scheduler", common_detail::MakeObject(std::move(sched)));
        }
        common_detail::PutField(out, "p99_us", MakeDecimalF64(quant.p99_us));
        common_detail::PutField(out, "spike_alerts", MakeDecimalU64(spikes));
        common_detail::PutField(out, "last_eval_us", MakeDecimalU64(last_eval_us_.load()));
        common_detail::PutField(out, "runtime_submitted_actions", MakeDecimalU64(agg_submitted));
        common_detail::PutField(out, "runtime_committed_actions", MakeDecimalU64(agg_committed));
        common_detail::PutField(out, "runtime_rejected_actions", MakeDecimalU64(agg_rejected));
        common_detail::PutField(out, "runtime_checkpoint_exports", MakeDecimalU64(agg_ck_exp));
        common_detail::PutField(out, "runtime_checkpoint_restores", MakeDecimalU64(agg_ck_rst));
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    return ErrorResponse(404, "unknown API endpoint: " + std::string(path), "not_found");
}


} // namespace worldloom::apps
