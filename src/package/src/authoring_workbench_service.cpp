#include <worldloom/package/authoring_workbench_service.hpp>

namespace worldloom::package {

namespace {

bool MatchesHostedDraft(const CommonDraftRecord& draft, const core::Value* bound_source) {
    if (core::Member(draft.content.value, "instance_edits")) return false;
    const auto* source = core::Member(draft.content.value, "package_source");
    return source ? bound_source && *source == *bound_source : !bound_source;
}

bool SamePackageOrigin(const core::Value& a, const core::Value& b) {
    for (const auto key : {"package_id", "version", "content_id", "dependency_lock"}) {
        const auto* original = core::Member(a, key);
        const auto* updated = core::Member(b, key);
        if (!original || !updated || *original != *updated) return false;
    }
    return true;
}

} // namespace

AuthoringWorkbenchService::AuthoringWorkbenchService(std::string authority): authority_(std::move(authority)),
          auth_(authority_),
          ops_(authority_),
          compat_(authority_),
          policies_(authority_) {
    InitBuiltinsLocked();
}

std::optional<kernel::WorldSnapshot> AuthoringWorkbenchService::GetWorldKernelSnapshot(
        const core::CommonResourceRef& world_ref
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = worlds_.find(world_ref);
    if (it == worlds_.end()) return std::nullopt;
    if (it->second.runtime) {
        if (const auto* rt = it->second.runtime->KernelRuntime()) {
            return rt->Snapshot();
        }
    }
    return std::nullopt;
}

bool AuthoringWorkbenchService::RegisterWorldRuntimeFactory(core::CommonVersionRef schema, AuthoringWorkbenchService::WorldRuntimeFactory factory) {
    std::lock_guard<std::mutex> lock(mutex_);
    return factory && runtime_factories_.try_emplace(std::move(schema), std::move(factory)).second;
}

void AuthoringWorkbenchService::BindHostedCheckpoints(HostedCheckpointAccess access) {
    std::lock_guard<std::mutex> lock(mutex_);
    hosted_checkpoint_ = std::move(access);
}

core::CommonVersionRef AuthoringWorkbenchService::SchemaRefFor(std::string_view def_name) const {
    return core::CommonVersionRef{
        core::CommonResourceRef{authority_, "schema", std::string(def_name)},
        "1",
        common_schema_cid_};
}

core::CommonSnapshotRef AuthoringWorkbenchService::CatalogSnapshotRef() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return core::CommonSnapshotRef{catalog_ref_, core::FormatRevisionU64(catalog_revision_)};
}

void AuthoringWorkbenchService::SetCatalogRevision(std::uint64_t rev) {
    std::lock_guard<std::mutex> lock(mutex_);
    catalog_revision_ = rev;
}

std::uint64_t AuthoringWorkbenchService::AdvanceCatalogRevision() {
    std::lock_guard<std::mutex> lock(mutex_);
    return ++catalog_revision_;
}

void AuthoringWorkbenchService::SetProfilePreviewAdapterAvailable(const core::CommonVersionRef& profile_ref, bool available) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = profiles_.find(profile_ref);
    if (it != profiles_.end()) it->second.preview_adapter_available = available;
}

void AuthoringWorkbenchService::SetProfileOrderGuardAvailable(const core::CommonVersionRef& profile_ref, bool available) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = profiles_.find(profile_ref);
    if (it != profiles_.end()) it->second.order_guard_available = available;
}

void AuthoringWorkbenchService::SetProfileLimits(const core::CommonVersionRef& profile_ref, const core::CommonLimits& limits) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = profiles_.find(profile_ref);
    if (it != profiles_.end()) it->second.profile.limits = limits;
}

void AuthoringWorkbenchService::SetSimulateNextPersistFailure(bool fail) {
    std::lock_guard<std::mutex> lock(mutex_);
    simulate_next_persist_failure_ = fail;
}

std::string AuthoringWorkbenchService::PersistenceDirectory() const {
    std::lock_guard lock(mutex_);
    return directory_;
}

bool AuthoringWorkbenchService::SetPersistenceDirectory(const std::string& dir) {
    if (!core::IsValidPathString(dir)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    directory_ = dir;
    std::error_code ec;
    std::filesystem::create_directories(::worldloom::core::PlatformPath(dir), ec);
    if (ec) return false;
    return ops_.SetPersistenceDirectory((::worldloom::core::PlatformPath(dir) / "ops").string()) &&
           policies_.SetPersistenceDirectory((::worldloom::core::PlatformPath(dir) / "policies").string());
}

bool AuthoringWorkbenchService::RegisterDomainSchema(
        const core::CommonVersionRef& schema_ref,
        const core::Value& schema_doc
    ) {
    core::JsonSchema compiled;
    if (!core::JsonSchema::Create(schema_doc, compiled)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    domain_schemas_.insert_or_assign(schema_ref, std::move(compiled));
    domain_schema_docs_.insert_or_assign(schema_ref, schema_doc);
    return true;
}

void AuthoringWorkbenchService::RegisterCapability(CommonCapabilityDescriptor desc) {
    std::lock_guard<std::mutex> lock(mutex_);
    UpsertCapabilityLocked(std::move(desc));
}

std::vector<CommonServiceProfile> AuthoringWorkbenchService::ListServiceProfiles() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<CommonServiceProfile> out;
    for (const auto& [ref, entry] : profiles_) {
        (void)ref;
        out.push_back(entry.profile);
    }
    return out;
}

std::optional<CommonServiceProfile> AuthoringWorkbenchService::GetServiceProfile(
        const core::CommonVersionRef& ref
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = profiles_.find(ref);
    if (it == profiles_.end()) return std::nullopt;
    return it->second.profile;
}

std::vector<CommonWorldReleaseRecord> AuthoringWorkbenchService::Releases() const {
    std::lock_guard guard(mutex_);
    std::vector<CommonWorldReleaseRecord> rows;
    rows.reserve(releases_.size());
    for (const auto& [_,release]:releases_) rows.push_back(release);
    return rows;
}

std::optional<CommonWorldReleaseRecord> AuthoringWorkbenchService::Release(const core::CommonVersionRef& reference) const {
    std::lock_guard guard(mutex_);
    const auto found=releases_.find(reference);
    if (found==releases_.end()) return std::nullopt;
    return found->second;
}

std::optional<core::CommonSnapshotRef> AuthoringWorkbenchService::CurrentDraft(const core::CommonResourceRef& ref) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found=drafts_.find(ref);
    if (found==drafts_.end() || found->second.revisions.empty()) return std::nullopt;
    return found->second.revisions.rbegin()->second.draft;
}

std::optional<CommonDraftRecord> AuthoringWorkbenchService::GetStoredDraft(const core::CommonResourceRef& draft_ref) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = drafts_.find(draft_ref);
    if (it == drafts_.end() || it->second.revisions.empty()) return std::nullopt;
    return it->second.revisions.rbegin()->second;
}

std::optional<core::Value> AuthoringWorkbenchService::InstanceDelivery(
        const core::CommonResourceRef& draft,std::string_view offer_id) const {
    if (offer_id.empty() || draft.kind!="world_draft" || draft.authority!=authority_ ||
        !draft.id.starts_with("instance-edits-")) return {};
    std::lock_guard lock(mutex_);
    const auto found=drafts_.find(draft);
    if (found==drafts_.end() || found->second.revisions.empty()) return {};
    const auto& head=found->second.revisions.rbegin()->second;
    const auto* details=core::Member(head.content.value,"instance_edits");
    const auto* deliveries=details?core::Member(*details,"deliveries"):nullptr;
    const auto* rows=deliveries?std::get_if<core::Value::Array>(&deliveries->data):nullptr;
    if (!rows) return {};
    for (auto it=rows->rbegin();it!=rows->rend();++it) {
        const auto* key=core::Member(*it,"offer_id");
        const auto* id=key?std::get_if<std::string>(&key->data):nullptr;
        if (id && *id==offer_id) return *it;
    }
    return {};
}

bool AuthoringWorkbenchService::StoreInstanceEdits(
        const core::CommonSnapshotRef& expected, core::Value edits,
        core::CommonSnapshotRef& updated, const std::function<bool()>& commit) {
    const auto& ref = expected.resource;
    std::uint64_t revision = 0;
    if (ref.authority != authority_ || ref.kind != "world_draft" || !ref.id.starts_with("instance-edits-") ||
        !core::ParseRevisionU64(expected.revision, revision) ||
        revision == (std::numeric_limits<std::uint64_t>::max)() ||
        !std::holds_alternative<core::Value::Object>(edits.data)) return false;
    std::lock_guard lock(mutex_);
    const auto it = drafts_.find(ref);
    if (it == drafts_.end()) {
        if (revision != 0) return false;
    } else if (it->second.latest_revision != revision || it->second.revisions.empty() ||
               !core::Member(it->second.revisions.rbegin()->second.content.value, "instance_edits")) {
        return false;
    }
    CommonDraftRecord next;
    next.draft = {ref, core::FormatRevisionU64(revision + 1)};
    next.catalog = {catalog_ref_, core::FormatRevisionU64(catalog_revision_)};
    next.semantics = relations_semantics_ref_;
    next.content = {SchemaRefFor("DefinitionBody"), core::Value(core::Value::Object{{"instance_edits", std::move(edits)}})};
    StoredDraft candidate;
    candidate.latest_revision = revision + 1;
    auto result = next.draft;
    candidate.revisions.emplace(revision + 1, std::move(next));
    // Allocate before committing. The host serializes whole-host saves with
    // this operation, and supplies its normal durable boundary when applying.
    auto [slot, fresh] = drafts_.try_emplace(ref);
    try {
        if (commit && !commit()) {
            if (fresh) drafts_.erase(slot);
            return false;
        }
    } catch (...) {
        if (fresh) drafts_.erase(slot);
        throw;
    }
    slot->second.revisions.swap(candidate.revisions);
    slot->second.latest_revision = revision + 1;
    updated = std::move(result);
    return true;
}

std::optional<CommonDraftRecord> AuthoringWorkbenchService::GetStoredDraftRevision(
        const core::CommonSnapshotRef& draft
    ) const {
    std::uint64_t revision = 0;
    if (!core::ParseRevisionU64(draft.revision, revision)) return std::nullopt;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = drafts_.find(draft.resource);
    if (it == drafts_.end()) return std::nullopt;
    const auto record = it->second.revisions.find(revision);
    if (record == it->second.revisions.end() || record->second.draft != draft) return std::nullopt;
    return record->second;
}

std::optional<CommonDefinitionRecord> AuthoringWorkbenchService::GetStoredDefinition(
        const core::CommonVersionRef& def_ref
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = definitions_.find(def_ref);
    if (it == definitions_.end()) return std::nullopt;
    return it->second.record;
}

bool AuthoringWorkbenchService::SeedRawDefinitionForCollisionCheck(
        const CommonDefinitionRecord& rec,
        std::vector<std::uint8_t> canonical_bytes
    ) {
    std::lock_guard<std::mutex> lock(mutex_);
    StoredDefinition sd;
    sd.record = rec;
    sd.canonical_bytes = std::move(canonical_bytes);
    definitions_.insert_or_assign(rec.reference, sd);
    definitions_by_content_id_.insert_or_assign(rec.reference.content_id, rec.reference);
    return true;
}

bool AuthoringWorkbenchService::ParseSignedI64(std::string_view text, std::int64_t& out) noexcept {
    if (text.empty()) return false;
    std::int64_t parsed = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed, 10);
    if (ec != std::errc{} || ptr != text.data() + text.size()) return false;
    out = parsed;
    return true;
}

bool AuthoringWorkbenchService::ValidateToolResult(
        std::string_view tool_name,
        const core::CommonToolResult& res,
        core::SchemaViolation* viol) {
    return core::ValidateCommonDefinition(ResultDefNameForTool(tool_name), res.ToValue(), viol);
}

core::CommonToolResult AuthoringWorkbenchService::InvokeToolJson(
        std::string_view tool_name,
        std::string_view arguments_json,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp) {
    core::Value args;
    core::JsonDiagnostic jdiag;
    core::JsonLimits jlimits;
    jlimits.max_bytes = 4u * 1024u * 1024u;
    jlimits.max_nodes = 131072u;
    jlimits.max_string_bytes = 1024u * 1024u;
    const auto err = core::ParseJson(arguments_json, args, &jdiag, jlimits);
    if (err != core::JsonError::NONE) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "accept",
            "JSON request rejected: " + jdiag.message,
            {});
    }
    return InvokeToolValue(tool_name, args, principal, now_timestamp);
}

core::CommonToolResult AuthoringWorkbenchService::InvokeToolValue(
        std::string_view tool_name,
        const core::Value& arguments,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp) {
    return InvokeToolValueImpl(tool_name, arguments, principal, now_timestamp, nullptr);
}

core::CommonToolResult AuthoringWorkbenchService::CreatePreviewedDraft(const core::Value& arguments,
        const core::CommonPrincipalRef& principal,std::string_view now_timestamp,const core::Value& opening) {
    return InvokeToolValueImpl("worldloom_create_world_draft",arguments,principal,now_timestamp,&opening);
}

core::CommonToolResult AuthoringWorkbenchService::InvokeHostedPackageToolValue(
        std::string_view tool_name, const core::Value& arguments,
        const core::CommonPrincipalRef& principal, std::string_view now_timestamp,
        const core::Value& package_source, const core::Value* original_input) {
    return InvokeToolValueImpl(tool_name, arguments, principal, now_timestamp, &package_source, nullptr, nullptr, nullptr, original_input);
}

core::CommonToolResult AuthoringWorkbenchService::InvokeHostedInstance(
        const core::Value& arguments,const core::CommonPrincipalRef& actor,std::string_view now,
        const core::Value* source,const kernel::WorldRuntime& prepared) {
    return InvokeToolValueImpl("worldloom_create_world",arguments,actor,now,source,nullptr,nullptr,&prepared);
}

core::CommonToolResult AuthoringWorkbenchService::InvokeHostedBlueprintValidation(
        const core::Value& arguments,const core::CommonPrincipalRef& actor,std::string_view now,
        const std::vector<core::CommonVersionRef>& artifacts) {
    return InvokeToolValueImpl("worldloom_validate_world_draft",arguments,actor,now,nullptr,nullptr,&artifacts);
}

core::CommonToolResult AuthoringWorkbenchService::InvokeHostedPackagePreview(
        const core::Value& arguments,const core::CommonPrincipalRef& actor,std::string_view now,
        const core::Value& source,const core::Value& result) {
    return InvokeToolValueImpl("worldloom_preview_world",arguments,actor,now,&source,&result);
}

core::CommonToolResult AuthoringWorkbenchService::InvokeHostedBlueprintPreview(
        const core::Value& arguments, const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp, const core::Value& trial_result) {
    return InvokeToolValueImpl("worldloom_preview_world", arguments, principal, now_timestamp, nullptr, &trial_result);
}

core::CommonToolResult AuthoringWorkbenchService::RejectHostedDraftMutation(
        const core::CommonResourceRef& operation, const core::CommonResourceRef& target) {
    core::CommonToolResult rejected;
    (void)ops_.TransitionStatus(
        operation, core::OperationStatus::REJECTED, std::nullopt,
        core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RULE_REJECTED, "decide",
            "Reserved draft content requires its matching host workflow", {target}),
        std::nullopt, {}, &rejected);
    return rejected;
}

core::CommonToolResult AuthoringWorkbenchService::InvokeToolValueImpl(
        std::string_view tool_name, const core::Value& arguments,
        const core::CommonPrincipalRef& principal, std::string_view now_timestamp,
        const core::Value* package_source, const core::Value* trial_result,
        const std::vector<core::CommonVersionRef>* artifacts,const kernel::WorldRuntime* prepared,
        const core::Value* original_input) {
    // Check duplicate keys or invalid UTF-8 in programmatic Value tree.
    std::string canonical_probe;
    core::JsonDiagnostic jdiag;
    core::JsonLimits jlimits;
    jlimits.max_bytes = 8u * 1024u * 1024u;
    jlimits.max_nodes = 262144u;
    jlimits.max_string_bytes = 4u * 1024u * 1024u;
    if (core::SerializeCanonicalJson(arguments, canonical_probe, &jdiag, jlimits) != core::JsonError::NONE) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "accept",
            "Invalid JSON value structure: " + jdiag.message,
            {});
    }

    // Check contract_version before schema validation so "2" reports WL_PROTOCOL_UNSUPPORTED cleanly.
    const core::Value* cv = core::Member(arguments, "contract_version");
    if (const auto* cv_str = cv ? std::get_if<std::string>(&cv->data) : nullptr) {
        if (*cv_str != "1") {
            core::CommonServiceError proto_err = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_PROTOCOL_UNSUPPORTED,
                "accept",
                "Unsupported contract_version '" + *cv_str + "'; supported contract_version is '1'",
                {},
                {core::CommonRecoveryAction{"use_contract_version_1",
                                            core::CommonResourceRef{authority_, "service", "common"},
                                            "service:discover"}});
            proto_err.details = core::CommonTypedValue{
                SchemaRefFor("Identifier"),
                core::Value{core::Value::Array{core::Value{"1"}}}};
            core::CommonToolResult res;
            res.error = std::move(proto_err);
            return res;
        }
    }

    const auto req_def = RequestDefNameForTool(tool_name);
    if (!req_def) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_CAPABILITY_MISSING,
            "accept",
            "Unknown or unsupported tool '" + std::string(tool_name) + "'",
            {});
    }

    core::SchemaViolation viol;
    if (!core::ValidateCommonDefinition(*req_def, arguments, &viol)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "accept",
            "Request schema violation at " + viol.instance_path + ": " + viol.message,
            {});
    }

    const core::Value* ctx_val = core::Member(arguments, "context");
    const core::Value* input_val = core::Member(arguments, "input");
    core::CommonRequestContext ctx;
    if (ctx_val == nullptr || input_val == nullptr ||
        !core::CommonRequestContext::FromValue(*ctx_val, ctx)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "accept",
            "Invalid RequestContext or missing input",
            {});
    }

    // Validate every Revision string in context and input fits unsigned 64-bit integer.
    std::string overflow_field;
    if (!ValidateAllRevisionRangesLocked(arguments, "", overflow_field)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "accept",
            "Revision string at '" + overflow_field + "' exceeds uint64 range",
            {ctx.scope.project});
    }

    std::unique_lock<std::mutex> lock(mutex_);
    const auto prof_it = profiles_.find(ctx.service_profile);
    if (prof_it == profiles_.end()) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_CAPABILITY_MISSING,
            "accept",
            "Unknown service_profile referenced in context",
            {ctx.service_profile.resource});
    }
    const auto& prof_entry = prof_it->second;

    // Enforce active ServiceProfile limits against request size, depth, items, string length.
    if (!EnforceProfileLimits(prof_entry.profile.limits, canonical_probe.size(), arguments, viol)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "accept",
            "ServiceProfile limit exceeded: " + viol.message,
            {ctx.service_profile.resource});
    }

    // Validate any embedded TypedValue fields whose schema is registered in domain_schemas_.
    std::string dom_err;
    if (!ValidateDomainTypedValuesLocked(arguments, "", dom_err)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "accept",
            "Domain schema validation failed: " + dom_err,
            {ctx.scope.project});
    }

    // Check expected target uniqueness (DS3-API-04).
    std::set<core::CommonResourceRef> seen_expected;
    for (const auto& exp : ctx.expected) {
        if (!seen_expected.insert(exp.resource).second) {
            return MakePreAcceptanceError(
                core::ServiceErrorCode::WL_SCHEMA_INVALID,
                "accept",
                "Duplicate target in context.expected",
                {exp.resource});
        }
    }

    // Profile capability gating for tools (e.g. EX-API-01 Profile B preview adapter missing).
    if (tool_name == "worldloom_preview_world" && !prof_entry.preview_adapter_available) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_CAPABILITY_MISSING,
            "accept",
            "Selected service_profile lacks native preview capability adapter",
            {ctx.service_profile.resource},
            {core::CommonRecoveryAction{
                "create_extension_task",
                ctx.service_profile.resource,
                "extension:create"}});
    }

    if (tool_name == "worldloom_list_capabilities") {
        return HandleListCapabilitiesLocked(principal, ctx, *input_val, now_timestamp);
    }
    if (tool_name == "worldloom_get_definition") {
        return HandleGetDefinitionLocked(principal, ctx, *input_val, now_timestamp);
    }
    if (tool_name == "worldloom_get_world_draft") {
        return HandleGetWorldDraftLocked(principal, ctx, *input_val, now_timestamp);
    }
    if (tool_name == "worldloom_query_world") {
        return HandleQueryWorldLocked(principal, ctx, *input_val, now_timestamp);
    }
    if (tool_name == "worldloom_get_operation") {
        return HandleGetOperationLocked(principal, ctx, *input_val, now_timestamp);
    }

    // Mutating tools enter persistent OperationService lifecycle.
    if (tool_name == "worldloom_compile_definition") {
        return HandleCompileDefinitionLocked(principal, ctx, *input_val, prof_entry, now_timestamp, package_source);
    }
    if (tool_name == "worldloom_register_definition") {
        return HandleRegisterDefinitionLocked(principal, ctx, *input_val, prof_entry, now_timestamp);
    }
    if (tool_name == "worldloom_create_world_draft") {
        return HandleCreateWorldDraftLocked(principal,ctx,*input_val,prof_entry,now_timestamp,package_source);
    }
    if (tool_name == "worldloom_edit_world_draft") {
        return HandleEditWorldDraftLocked(principal, ctx, *input_val, prof_entry, now_timestamp, package_source, original_input);
    }
    if (tool_name == "worldloom_validate_world_draft") {
        return HandleValidateWorldDraftLocked(principal, ctx, *input_val, prof_entry, now_timestamp, package_source,artifacts);
    }
    if (tool_name == "worldloom_preview_world") {
        return HandlePreviewWorldLocked(principal, ctx, *input_val, prof_entry, now_timestamp, package_source, trial_result);
    }
    if (tool_name == "worldloom_publish_world") {
        return HandlePublishWorldLocked(principal, ctx, *input_val, prof_entry, now_timestamp, package_source);
    }
    if (tool_name == "worldloom_create_world") {
        return HandleCreateWorldLocked(principal,ctx,*input_val,prof_entry,now_timestamp,package_source,prepared);
    }
    if (tool_name == "worldloom_create_checkpoint") {
        return HandleCreateCheckpointLocked(principal, ctx, *input_val, prof_entry, now_timestamp, lock);
    }
    if (tool_name == "worldloom_restore_checkpoint") {
        return HandleRestoreCheckpointLocked(principal, ctx, *input_val, prof_entry, now_timestamp, lock);
    }

    return MakePreAcceptanceError(
        core::ServiceErrorCode::WL_CAPABILITY_MISSING,
        "accept",
        "Tool not handled",
        {});
}

core::CommonToolResult AuthoringWorkbenchService::RecoverInstancePersistence(
        const core::CommonResourceRef& failed_op_ref,
        const core::CommonPrincipalRef& actor,
        const core::CommonRequestContext& ctx,
        std::string_view now_timestamp) {
    std::lock_guard<std::mutex> lock(mutex_);
    core::CommonRequestContext rctx = ctx;
    rctx.parent_operation=failed_op_ref;
    core::Value input(core::Value::Object{{"target_operation", failed_op_ref.ToValue()}});
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_recover_operation", actor, rctx, input, auth_,
        "operation:recover", {failed_op_ref}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation) return accepted;
    if (accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto r_op = accepted.operation->operation;
    (void)ops_.TransitionStatus(r_op, core::OperationStatus::RUNNING);

    const auto orig_res = ops_.GetOperation(
        core::CommonOperationLookup{failed_op_ref, std::nullopt, std::nullopt},
        actor, auth_, now_timestamp,&ctx.scope);
    if (!orig_res.operation) {
        core::CommonToolResult failed;
        const auto err = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "recover", "Original operation not found", {failed_op_ref});
        (void)ops_.TransitionStatus(r_op, core::OperationStatus::FAILED, std::nullopt, err, std::nullopt, {}, &failed);
        return failed;
    }
    const auto orig_snap = *orig_res.operation;
    if (orig_snap.adoption.stage != core::AdoptionStage::APPLIED || !orig_snap.adoption.decision ||
        orig_snap.recovery_operation || !operation_instances_.contains(failed_op_ref) ||
        !worlds_.contains(operation_instances_.at(failed_op_ref)) ||
        std::none_of(orig_snap.persistence.begin(),orig_snap.persistence.end(),[](const auto& row){
            return row.status==core::PersistenceStatus::FAILED;
        })) {
        core::CommonToolResult failed;
        const auto err = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_RULE_REJECTED, "recover", "Original operation did not reach applied stage", {failed_op_ref});
        (void)ops_.TransitionStatus(r_op, core::OperationStatus::FAILED, std::nullopt, err, std::nullopt, {}, &failed);
        return failed;
    }

    const auto auth_dec = auth_.ValidateAuthorizationBoundary(
        *orig_snap.adoption.decision, actor, "operation:recover",
        rctx.scope, {failed_op_ref}, orig_snap.adoption.stage, now_timestamp);
    if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        core::CommonToolResult failed;
        (void)ops_.TransitionStatus(r_op, core::OperationStatus::FAILED, std::nullopt, auth_dec.error, std::nullopt, {}, &failed);
        return failed;
    }

    // Complete durable save for the world without re-creating entities or re-charging budgets.
    const bool save_failed = std::exchange(simulate_next_persist_failure_, false) ||
        (!directory_.empty() && !SaveLocked(directory_));
    if (save_failed) {
        core::CommonToolResult failed;
        (void)ops_.TransitionStatus(r_op, core::OperationStatus::FAILED, std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_PERSISTENCE_FAILED, "recover",
                "Failed to save workbench state", {failed_op_ref}), std::nullopt, {}, &failed);
        return failed;
    }

    std::optional<core::CommonTypedValue> restored_data;
    const auto inst_it = operation_instances_.find(failed_op_ref);
    if (inst_it != operation_instances_.end()) {
        const auto w_it = worlds_.find(inst_it->second);
        if (w_it != worlds_.end()) {
            restored_data = core::CommonTypedValue{
                SchemaRefFor("InstanceResult"), w_it->second.last_instance.ToValue()};
        }
    }
    (void)ops_.LinkRecoveryOperation(failed_op_ref, r_op);

    std::vector<core::CommonPersistenceReceipt> p_receipts;
    for (auto pr : orig_snap.persistence) {
        pr.status = core::PersistenceStatus::CONFIRMED;
        p_receipts.push_back(std::move(pr));
    }
    if (p_receipts.empty()) {
        p_receipts.push_back(core::CommonPersistenceReceipt{
            core::CommonSnapshotRef{failed_op_ref, orig_snap.revision},
            wlj1_storage_ref_,
            directory_.empty() ? core::PersistenceLevel::MEMORY : core::PersistenceLevel::DURABLE, SaveBoundaryStatusLocked(),
            core::CommonResourceRef{authority_, "persistence_receipt", "prec-" + r_op.id}});
    }

    return ops_.RecordAdoptionApplied(
        r_op,
        *orig_snap.adoption.decision,
        orig_snap.adoption.boundaries,
        orig_snap.adoption.receipts,
        orig_snap.artifacts,
        restored_data,
        std::move(p_receipts));
}

core::CommonToolResult AuthoringWorkbenchService::RunQueuedOperationWithBoundaryCheck(
        const core::CommonResourceRef& op_ref,
        const core::CommonResourceRef& prior_auth_decision_ref,
        const core::CommonPrincipalRef& actor,
        std::string_view required_action,
        const core::CommonScope& scope,
        const core::CommonTypedValue& completion_data,
        std::string_view now_timestamp) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto b_dec = auth_.ValidateAuthorizationBoundary(
        prior_auth_decision_ref, actor, required_action, scope,
        {op_ref}, core::AdoptionStage::NOT_DECIDED, now_timestamp);
    if (b_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        core::CommonToolResult rejected;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            b_dec.error, std::nullopt, {}, &rejected);
        return rejected;
    }
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);
    core::CommonToolResult completed;
    (void)ops_.TransitionStatus(
        op_ref, core::OperationStatus::COMPLETED, std::nullopt,
        std::nullopt, completion_data, {}, &completed);
    return completed;
}

std::optional<core::CommonSnapshotRef> AuthoringWorkbenchService::DraftOrigin(const core::CommonResourceRef& resource) const {
    std::lock_guard guard(mutex_);
    const auto row=drafts_.find(resource);
    return row==drafts_.end() ? std::nullopt : row->second.origin;
}

std::optional<CommonDraftRecord> AuthoringWorkbenchService::CreateDraftBranch(
        const core::CommonResourceRef& base_draft_ref,
        std::string_view new_branch_id,std::string_view expected_revision
    ) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = drafts_.find(base_draft_ref);
    if (it == drafts_.end() || it->second.revisions.empty()) return std::nullopt;
    const CommonDraftRecord base = it->second.revisions.rbegin()->second;
    if (new_branch_id.empty() || new_branch_id.starts_with("instance-edits-") || !core::ValidUtf8(new_branch_id,128) ||
        core::Member(base.content.value,"instance_edits") ||
        (!expected_revision.empty() && base.draft.revision!=expected_revision)) return std::nullopt;
    CommonDraftRecord forked = base;
    forked.draft.resource.id = std::string(new_branch_id);
    forked.draft.revision = "0";
    StoredDraft sd;
    sd.latest_revision = 0;
    sd.origin=base.draft;
    sd.revisions.emplace(0, forked);
    // Releases pin (resource, revision). Reusing any draft ID would replace its published history.
    if (!drafts_.try_emplace(forked.draft.resource, std::move(sd)).second) return std::nullopt;
    if (!directory_.empty()) (void)SaveLocked(directory_);
    return forked;
}

std::optional<CommonDraftRecord> AuthoringWorkbenchService::MergeWorldDraft(
        const core::CommonResourceRef& target_draft_ref,
        const core::CommonResourceRef& branch_draft_ref,
        core::CommonServiceError* err_out) {
    return MergeWorldDraftWithReport(target_draft_ref, branch_draft_ref, nullptr, err_out);
}

std::optional<CommonDraftRecord> AuthoringWorkbenchService::MergeWorldDraftWithReport(
        const core::CommonResourceRef& target_draft_ref,
        const core::CommonResourceRef& branch_draft_ref,
        observability::JsonValueMergeResult* report_out,
        core::CommonServiceError* err_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto tit = drafts_.find(target_draft_ref);
    auto bit = drafts_.find(branch_draft_ref);
    if (tit == drafts_.end() || bit == drafts_.end() ||
        tit->second.revisions.empty() || bit->second.revisions.empty()) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "execute", "Draft not found for merge");
        }
        return std::nullopt;
    }
    CommonDraftRecord merged = tit->second.revisions.rbegin()->second;
    const CommonDraftRecord& source = bit->second.revisions.rbegin()->second;
    if (!MatchesHostedDraft(merged, nullptr) || !MatchesHostedDraft(source, nullptr)) {
        if (err_out) *err_out = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_CONTENT_CONFLICT, "execute", "Hosted drafts require their bound world editor");
        return std::nullopt;
    }

    if (!bit->second.origin || bit->second.origin->resource!=target_draft_ref || !bit->second.revisions.contains(0) ||
        target_draft_ref==branch_draft_ref || source.semantics!=merged.semantics || source.content.schema!=merged.content.schema ||
        core::Member(source.content.value,"rules") || core::Member(merged.content.value,"rules")) {
        if (err_out) *err_out=core::CommonServiceError::Make(core::ServiceErrorCode::WL_CONTENT_CONFLICT,
            "execute","Use the matching branch origin and its bound world editor");
        return std::nullopt;
    }
    const auto& base_value=bit->second.revisions.at(0).content.value;

    auto merge_res = observability::WorldThreeWayMerger::MergeJsonValues(
        base_value, merged.content.value, source.content.value);
    if (report_out) *report_out = merge_res;
    if (merge_res.status != observability::SemanticMergeStatus::SUCCESS || !merge_res.merged.has_value()) {
        if (err_out) {
            std::string msg = "Three-way draft merge conflict at:";
            core::Value::Array c_arr;
            for (const auto& c : merge_res.conflicts) {
                msg += " " + c.json_pointer + " (" + c.detail + ");";
                core::Value::Object co;
                core::common_detail::PutField(co, "path", core::Value{c.json_pointer});
                core::common_detail::PutField(co, "reason", core::Value{static_cast<std::string>(c.detail)});
                c_arr.push_back(core::common_detail::MakeObject(std::move(co)));
            }
            auto err = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CONTENT_CONFLICT, "execute", msg, {target_draft_ref, branch_draft_ref});
            err.details = core::CommonTypedValue{SchemaRefFor("Identifier"), core::Value{std::move(c_arr)}};
            *err_out = std::move(err);
        }
        return std::nullopt;
    }
    merged.content.value = std::move(*merge_res.merged);

    // 3-way deterministic merge of dependencies list (preserving unique entries).
    for (const auto& dep : source.dependencies) {
        const bool exists = std::any_of(
            merged.dependencies.begin(), merged.dependencies.end(),
            [&](const auto& d) { return d == dep; });
        if (!exists) merged.dependencies.push_back(dep);
    }

    ++tit->second.latest_revision;
    merged.draft.revision = core::FormatRevisionU64(tit->second.latest_revision);
    tit->second.revisions.emplace(tit->second.latest_revision, merged);
    if (!directory_.empty()) (void)SaveLocked(directory_);
    return merged;
}

std::string WorldMigrationPlan::Identity() const {
    const core::Value binding(core::Value::Array{world.ToValue(),source_release.ToValue(),target_release.ToValue(),
        core::Value(core::FormatRevisionU64(source_revision)),core::Value(compatible),core::Value(strategy),
        core::op_detail::ToStringArray(warnings),core::op_detail::ToStringArray(manual_items)});
    std::string key;
    if (core::SerializeCanonicalJson(binding,key)!=core::JsonError::NONE) return {};
    return core::Sha256::HashPrefixedHex(key);
}

WorldMigrationPlan AuthoringWorkbenchService::PlanWorldMigration(
        const core::CommonResourceRef& world_ref,
        const core::CommonVersionRef& target_release_ref
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    WorldMigrationPlan plan;
    plan.world = world_ref;
    plan.target_release = target_release_ref;
    const auto wit = worlds_.find(world_ref);
    const auto rit = releases_.find(target_release_ref);
    if (wit == worlds_.end() || rit == releases_.end()) {
        plan.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide", "World or target release missing", {world_ref});
        return plan;
    }
    plan.source_release = wit->second.last_instance.release;
    plan.source_revision = wit->second.revision;
    if (wit->second.runtime) {
        const auto head = wit->second.runtime->Query(core::Value("status"));
        if (head) plan.source_revision = head->revision;
        if (!head) {
            plan.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_EXECUTION_FAILED,"read",
                "Cannot read the current release boundary",{world_ref});
            return plan;
        }
        if (!wit->second.runtime->PlanMigrationTo(rit->second,plan)) {
            plan.compatible=false;
            if (!plan.error) plan.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED,
                "decide","Cannot plan adoption of the specified release",{world_ref});
        }
        return plan;
    }
    plan.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_CAPABILITY_MISSING,"decide",
        "Resolve hosted release changes through the authoring trial",{world_ref});
    return plan;
}

std::optional<CommonInstanceResult> AuthoringWorkbenchService::ApplyWorldMigration(
        const core::CommonResourceRef& world_ref,
        const core::CommonVersionRef& target_release_ref,
        const core::CommonPrincipalRef& actor,
        const core::CommonScope& scope,
        core::CommonServiceError* err_out,
        std::string_view now_timestamp,std::optional<std::string_view> expected_plan) {
    const auto auth_dec = auth_.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            world_ref, actor, "world:migrate", {world_ref}, scope,
            "apply_world_migration", target_release_ref.content_id, core::AuthorizationPhase::DECIDE},
        now_timestamp);
    if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        if (err_out && auth_dec.error) *err_out = *auth_dec.error;
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto wit = worlds_.find(world_ref);
    auto rit = releases_.find(target_release_ref);
    if (wit == worlds_.end() || rit == releases_.end()) {
        if (err_out) {
            *err_out = core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide", "World or target release missing");
        }
        return std::nullopt;
    }
    auto& w = wit->second;
    if (w.runtime) {
        WorldMigrationPlan plan;
        plan.world = world_ref;
        plan.source_release = w.last_instance.release;
        plan.target_release = target_release_ref;
        const auto current=w.runtime->Query(core::Value("status"));
        if (!current) {
            if (err_out) *err_out=core::CommonServiceError::Make(core::ServiceErrorCode::WL_EXECUTION_FAILED,"read",
                "Cannot read the release boundary",{world_ref});
            return std::nullopt;
        }
        plan.source_revision=current->revision;
        if (!w.runtime->PlanMigrationTo(rit->second, plan) || !plan.compatible) {
            if (err_out) {
                *err_out = plan.error.value_or(core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_RULE_REJECTED, "decide",
                    "Target release migration plan is not compatible", {world_ref}));
            }
            return std::nullopt;
        }
        if (expected_plan && (expected_plan->empty() || *expected_plan!=plan.Identity())) {
            if (err_out) *err_out=core::CommonServiceError::Make(core::ServiceErrorCode::WL_REVISION_CONFLICT,
                "decide","The selected release, source boundary or adoption plan has changed",{world_ref});
            return std::nullopt;
        }
        std::string mig_err;
        if (!w.runtime->ApplyMigrationTo(rit->second, &mig_err)) {
            if (err_out) {
                *err_out = core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_RULE_REJECTED, "execute",
                    mig_err.empty() ? "Runtime migration execution failed" : mig_err, {world_ref});
            }
            return std::nullopt;
        }
        w.last_instance.release = target_release_ref;
        if (const auto head = w.runtime->Query(core::Value("status"))) {
            w.revision = head->revision;
            w.world_time = head->time;
        } else {
            if (err_out) *err_out=core::CommonServiceError::Make(core::ServiceErrorCode::WL_EXECUTION_FAILED,
                "deliver","The runtime applied the release but did not provide its new boundary",{world_ref});
            return std::nullopt;
        }
        w.last_instance.boundary.revision = core::FormatRevisionU64(w.revision);
        if (!directory_.empty()) (void)SaveLocked(directory_);
        return w.last_instance;
    }
    if (err_out) *err_out=core::CommonServiceError::Make(core::ServiceErrorCode::WL_CAPABILITY_MISSING,"decide",
        "Use a hosted authoring trial to adopt a release",{world_ref});
    return std::nullopt;
}

bool AuthoringWorkbenchService::SaveToDirectory(const std::string& dir) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return SaveLocked(dir);
}

bool AuthoringWorkbenchService::LoadFromDirectory(const std::string& dir) {
    if (!core::IsValidPathString(dir)) return false;
    const std::string wb_path = (::worldloom::core::PlatformPath(dir) / "workbench.json").string();
    core::Value doc;
    if (!core::op_detail::ReadJsonFile(wb_path, doc)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    AuthoringWorkbenchService loaded(authority_);
    loaded.runtime_factories_ = runtime_factories_;
    if (!loaded.LoadStateFromValueLocked(doc)) return false;
    const std::string ops_dir = (::worldloom::core::PlatformPath(dir) / "ops").string();
    const bool has_ops = std::filesystem::is_regular_file(::worldloom::core::PlatformPath(ops_dir) / "operations.json");
    if (has_ops && !loaded.ops_.LoadFromDirectory(ops_dir)) return false;
    const std::string pol_dir = (::worldloom::core::PlatformPath(dir) / "policies").string();
    const bool has_policies = std::filesystem::is_regular_file(::worldloom::core::PlatformPath(pol_dir) / "adoption_policies.json");
    if (has_policies && !loaded.policies_.LoadFromDirectory(pol_dir)) return false;

    if (has_ops) ops_.TakeLoadedState(std::move(loaded.ops_));
    if (has_policies) policies_.TakeLoadedState(std::move(loaded.policies_));
    auth_.TakeLoadedState(std::move(loaded.auth_));
    authority_ = std::move(loaded.authority_);
    catalog_revision_ = loaded.catalog_revision_;
    next_candidate_seq_ = loaded.next_candidate_seq_;
    next_def_seq_ = loaded.next_def_seq_;
    next_draft_seq_ = loaded.next_draft_seq_;
    next_val_seq_ = loaded.next_val_seq_;
    next_preview_seq_ = loaded.next_preview_seq_;
    next_release_seq_ = loaded.next_release_seq_;
    next_world_seq_ = loaded.next_world_seq_;
    next_ckpt_seq_ = loaded.next_ckpt_seq_;
    candidates_ = std::move(loaded.candidates_);
    definitions_ = std::move(loaded.definitions_);
    definitions_by_content_id_ = std::move(loaded.definitions_by_content_id_);
    drafts_ = std::move(loaded.drafts_);
    validations_ = std::move(loaded.validations_);
    previews_ = std::move(loaded.previews_);
    releases_ = std::move(loaded.releases_);
    worlds_ = std::move(loaded.worlds_);
    checkpoints_ = std::move(loaded.checkpoints_);
    operation_instances_ = std::move(loaded.operation_instances_);
    directory_ = dir;
    return true;
}

bool AuthoringWorkbenchService::MatchesRuntimeScope(const AuthoringWorkbenchService::StoredWorld& world, const core::CommonScope& scope) {
    return !world.runtime || (scope.project == world.runtime_scope.project &&
        (!scope.world || *scope.world == world.last_instance.world) &&
        (!scope.instance || *scope.instance == world.last_instance.instance) &&
        (!scope.branch || *scope.branch == world.last_instance.branch));
}

const CommonDefinitionRecord* AuthoringWorkbenchService::RuntimeDefinition(const std::vector<core::CommonDependency>& deps) const {
    const CommonDefinitionRecord* result = nullptr;
    for (const auto& dep : deps) {
        if (dep.role != "world_runtime") continue;
        const auto definition = definitions_.find(dep.reference);
        if (result || definition == definitions_.end() ||
            !runtime_factories_.contains(definition->second.record.body.content.schema)) return nullptr;
        result = &definition->second.record;
    }
    return result;
}

std::unique_ptr<AuthoringWorldRuntime> AuthoringWorkbenchService::MakeRuntime(
        const CommonInstanceResult& instance, const CommonDefinitionRecord& definition,
        const core::Value* saved, std::string& error
    ) const {
    return runtime_factories_.at(definition.body.content.schema)(instance, definition, saved, error);
}

bool AuthoringWorkbenchService::RuntimeCheckpointContentId(const core::Value& data, std::string& content_id) {
    core::ValueLimits limits;
    limits.max_bytes = 128u * 1024u * 1024u;
    limits.max_string_bytes = limits.max_bytes;
    limits.max_nodes = 4u * 1024u * 1024u;
    return core::ComputeValueContentId(data, content_id, limits);
}

std::optional<std::string_view> AuthoringWorkbenchService::RequestDefNameForTool(std::string_view tool) noexcept {
    if (tool == "worldloom_list_capabilities") return "ListCapabilitiesRequest";
    if (tool == "worldloom_compile_definition") return "CompileDefinitionRequest";
    if (tool == "worldloom_register_definition") return "RegisterDefinitionRequest";
    if (tool == "worldloom_get_definition") return "GetDefinitionRequest";
    if (tool == "worldloom_create_world_draft") return "CreateWorldDraftRequest";
    if (tool == "worldloom_get_world_draft") return "GetWorldDraftRequest";
    if (tool == "worldloom_edit_world_draft") return "EditWorldDraftRequest";
    if (tool == "worldloom_validate_world_draft") return "ValidateWorldDraftRequest";
    if (tool == "worldloom_preview_world") return "PreviewWorldRequest";
    if (tool == "worldloom_publish_world") return "PublishWorldRequest";
    if (tool == "worldloom_create_world") return "CreateWorldRequest";
    if (tool == "worldloom_query_world") return "QueryWorldRequest";
    if (tool == "worldloom_create_checkpoint") return "CreateCheckpointRequest";
    if (tool == "worldloom_restore_checkpoint") return "RestoreCheckpointRequest";
    if (tool == "worldloom_get_operation") return "GetOperationRequest";
    return std::nullopt;
}

std::string AuthoringWorkbenchService::ResultDefNameForTool(std::string_view tool) {
    if (tool == "worldloom_list_capabilities") return "ListCapabilitiesResult";
    if (tool == "worldloom_compile_definition") return "CompileDefinitionResult";
    if (tool == "worldloom_register_definition") return "RegisterDefinitionResult";
    if (tool == "worldloom_get_definition") return "GetDefinitionResult";
    if (tool == "worldloom_create_world_draft") return "CreateWorldDraftResult";
    if (tool == "worldloom_get_world_draft") return "GetWorldDraftResult";
    if (tool == "worldloom_edit_world_draft") return "EditWorldDraftResult";
    if (tool == "worldloom_validate_world_draft") return "ValidateWorldDraftResult";
    if (tool == "worldloom_preview_world") return "PreviewWorldResult";
    if (tool == "worldloom_publish_world") return "PublishWorldResult";
    if (tool == "worldloom_create_world") return "CreateWorldResult";
    if (tool == "worldloom_query_world") return "QueryWorldResult";
    if (tool == "worldloom_create_checkpoint") return "CreateCheckpointResult";
    if (tool == "worldloom_restore_checkpoint") return "RestoreCheckpointResult";
    if (tool == "worldloom_get_operation") return "GetOperationResult";
    return "ToolResult";
}

core::CommonToolResult AuthoringWorkbenchService::MakePreAcceptanceError(
        core::ServiceErrorCode code,
        std::string phase,
        std::string reason,
        std::vector<core::CommonResourceRef> targets,
        std::vector<core::CommonRecoveryAction> recovery) {
    core::CommonToolResult res;
    res.error = core::CommonServiceError::Make(
        code, std::move(phase), std::move(reason), std::move(targets), std::move(recovery));
    return res;
}

bool AuthoringWorkbenchService::ValidateAllRevisionRangesLocked(
        const core::Value& v,
        std::string_view key_hint,
        std::string& bad_path
    ) {
    if (const auto* arr = std::get_if<core::Value::Array>(&v.data)) {
        for (std::size_t i = 0; i < arr->size(); ++i) {
            const std::string sub = std::string(key_hint) + "[" + std::to_string(i) + "]";
            if (!ValidateAllRevisionRangesLocked((*arr)[i], sub, bad_path)) return false;
        }
        return true;
    }
    if (const auto* obj = std::get_if<core::Value::Object>(&v.data)) {
        for (const auto& [k, elem] : *obj) {
            const std::string sub = key_hint.empty() ? k : (std::string(key_hint) + "." + k);
            if ((k == "revision" || k.rfind("max_", 0) == 0)) {
                if (const auto* s = std::get_if<std::string>(&elem.data)) {
                    std::uint64_t parsed = 0;
                    if (!core::ParseRevisionU64(*s, parsed)) {
                        bad_path = sub;
                        return false;
                    }
                }
            }
            if (!ValidateAllRevisionRangesLocked(elem, sub, bad_path)) return false;
        }
    }
    return true;
}

void AuthoringWorkbenchService::InspectValueMetrics(
        const core::Value& v,
        std::size_t depth,
        std::size_t& max_depth,
        std::size_t& max_coll,
        std::size_t& max_str
    ) {
    max_depth = (std::max)(max_depth, depth);
    if (const auto* s = std::get_if<std::string>(&v.data)) {
        max_str = (std::max)(max_str, s->size());
    } else if (const auto* arr = std::get_if<core::Value::Array>(&v.data)) {
        max_coll = (std::max)(max_coll, arr->size());
        for (const auto& item : *arr) InspectValueMetrics(item, depth + 1u, max_depth, max_coll, max_str);
    } else if (const auto* obj = std::get_if<core::Value::Object>(&v.data)) {
        max_coll = (std::max)(max_coll, obj->size());
        for (const auto& [k, val] : *obj) {
            max_str = (std::max)(max_str, k.size());
            InspectValueMetrics(val, depth + 1u, max_depth, max_coll, max_str);
        }
    }
}

bool AuthoringWorkbenchService::EnforceProfileLimits(
        const core::CommonLimits& limits,
        std::size_t serialized_bytes,
        const core::Value& arguments,
        core::SchemaViolation& viol
    ) {
    std::uint64_t max_req = 1048576, max_depth = 64, max_coll = 4096, max_str = 262144, max_def = 262144;
    (void)core::ParseRevisionU64(limits.max_request_bytes, max_req);
    (void)core::ParseRevisionU64(limits.max_depth, max_depth);
    (void)core::ParseRevisionU64(limits.max_collection_items, max_coll);
    (void)core::ParseRevisionU64(limits.max_string_bytes, max_str);
    (void)core::ParseRevisionU64(limits.max_definition_bytes, max_def);
    if (serialized_bytes > max_req) {
        viol.message = "Request size exceeds max_request_bytes";
        return false;
    }
    std::size_t obs_depth = 0, obs_coll = 0, obs_str = 0;
    InspectValueMetrics(arguments, 0, obs_depth, obs_coll, obs_str);
    if (obs_depth > max_depth) {
        viol.message = "Nesting depth exceeds max_depth";
        return false;
    }
    if (obs_coll > max_coll) {
        viol.message = "Collection size exceeds max_collection_items";
        return false;
    }
    if (obs_str > max_str) {
        viol.message = "String byte length exceeds max_string_bytes";
        return false;
    }
    if (const core::Value* inp = core::Member(arguments, "input")) {
        if (const core::Value* body = core::Member(*inp, "body")) {
            std::string body_json;
            (void)core::SerializeCanonicalJson(*body, body_json);
            if (body_json.size() > max_def) {
                viol.message = "Definition size exceeds max_definition_bytes";
                return false;
            }
        }
    }
    return true;
}

bool AuthoringWorkbenchService::ValidateDomainTypedValuesLocked(
        const core::Value& v,
        std::string_view path,
        std::string& err_msg
    ) const {
    if (const auto* arr = std::get_if<core::Value::Array>(&v.data)) {
        for (std::size_t i = 0; i < arr->size(); ++i) {
            if (!ValidateDomainTypedValuesLocked((*arr)[i], std::string(path) + "[" + std::to_string(i) + "]", err_msg)) {
                return false;
            }
        }
        return true;
    }
    if (const auto* obj = std::get_if<core::Value::Object>(&v.data)) {
        core::CommonTypedValue tv;
        if (core::Member(v, "schema") != nullptr && core::Member(v, "value") != nullptr && obj->size() == 2u &&
            core::CommonTypedValue::FromValue(v, tv)) {
            const auto it = domain_schemas_.find(tv.schema);
            if (it != domain_schemas_.end()) {
                core::SchemaViolation dviol;
                if (!it->second.Validate(tv.value, &dviol)) {
                    err_msg = dviol.message + " at " + std::string(path) + dviol.instance_path;
                    return false;
                }
            }
        }
        for (const auto& [k, child] : *obj) {
            if (!ValidateDomainTypedValuesLocked(child, std::string(path) + "/" + k, err_msg)) {
                return false;
            }
        }
    }
    return true;
}

core::CommonVersionRef AuthoringWorkbenchService::MakeRef(std::string kind, std::string id, std::string version) const {
    return core::CommonVersionRef{
        core::CommonResourceRef{authority_, std::move(kind), std::move(id)},
        version,
        core::Sha256::HashPrefixedHex(authority_ + ":" + version + ":" + id)};
}

void AuthoringWorkbenchService::InitBuiltinsLocked() {
    common_schema_cid_ = core::Sha256::HashPrefixedHex(core::CommonSchemaV1Json());
    catalog_ref_ = core::CommonResourceRef{authority_, "catalog", "default"};

    scalar_semantics_ref_ = MakeRef("semantics", "scalar", "1");
    relations_semantics_ref_ = MakeRef("semantics", "relations", "1");
    ref_v2_semantics_ref_ = MakeRef("semantics", "reference", "2");
    wlc1_v2_exec_ref_ = MakeRef("execution_profile", "wlc1-schema2", "2");
    wlc1_v3_exec_ref_ = MakeRef("execution_profile", "wlc1-schema3", "3");
    wlj1_storage_ref_ = MakeRef("storage_profile", "wlj1", "1");
    wal1_storage_ref_ = MakeRef("storage_profile", "wal1", "1");
    const auto auth_bind_ref = MakeRef("authorization_binding", "common-auth-v1", "1");

    scalar_profile_ref_ = MakeRef("service_profile", "profile-a-scalar", "1");
    relations_profile_ref_ = MakeRef("service_profile", "profile-b-relations", "1");

    const auto scalar_cap = MakeRef("capability", "scalar.authoring", "1");
    const auto rel_cap = MakeRef("capability", "relations.runtime", "1");
    const auto model_reg_cap = MakeRef("capability", "model.registry", "1");
    const auto wal_cap = MakeRef("capability", "storage.wal1", "1");

    std::vector<CommonToolBinding> scalar_tools;
    for (const auto& name : kFirstBatchToolNames) {
        const auto req_name = RequestDefNameForTool(name);
        CommonToolBinding tb;
        tb.name = name;
        tb.input_schema = SchemaRefFor(*req_name);
        tb.output_schema = SchemaRefFor(ResultDefNameForTool(name));
        if (name == "worldloom_list_capabilities" || name == "worldloom_get_definition" ||
            name == "worldloom_get_world_draft" || name == "worldloom_query_world" ||
            name == "worldloom_get_operation") {
            tb.completion_scope = "read";
            tb.persistence = "recoverable";
        } else if (name == "worldloom_register_definition") {
            tb.completion_scope = "catalog";
        } else if (name == "worldloom_create_world_draft" || name == "worldloom_edit_world_draft" ||
                   name == "worldloom_validate_world_draft") {
            tb.completion_scope = "draft";
        } else if (name == "worldloom_preview_world") {
            tb.completion_scope = "preview";
        } else if (name == "worldloom_publish_world") {
            tb.completion_scope = "release";
        } else if (name == "worldloom_create_world" || name == "worldloom_create_checkpoint" ||
                   name == "worldloom_restore_checkpoint") {
            tb.completion_scope = "instance";
        }
        tb.required_checks = {SchemaRefFor(*req_name)};
        scalar_tools.push_back(std::move(tb));
    }

    CommonServiceProfile profile_a;
    profile_a.reference = scalar_profile_ref_;
    profile_a.capabilities = {scalar_cap, model_reg_cap, wal_cap};
    profile_a.semantics = {scalar_semantics_ref_, ref_v2_semantics_ref_};
    profile_a.execution_profiles = {wlc1_v2_exec_ref_};
    profile_a.storage_profiles = {wlj1_storage_ref_, wal1_storage_ref_};
    profile_a.authorization_binding = auth_bind_ref;
    profile_a.tools = scalar_tools;
    profiles_.emplace(scalar_profile_ref_, ProfileEntry{profile_a, true, true});

    CommonServiceProfile profile_b;
    profile_b.reference = relations_profile_ref_;
    profile_b.capabilities = {rel_cap, model_reg_cap, wal_cap};
    profile_b.semantics = {relations_semantics_ref_, ref_v2_semantics_ref_};
    profile_b.execution_profiles = {wlc1_v3_exec_ref_};
    profile_b.storage_profiles = {wlj1_storage_ref_, wal1_storage_ref_};
    profile_b.authorization_binding = auth_bind_ref;
    for (const auto& tb : scalar_tools) {
        if (tb.name != "worldloom_preview_world") profile_b.tools.push_back(tb);
    }
    profiles_.emplace(relations_profile_ref_, ProfileEntry{profile_b, false, true});

    auto make_cap_desc = [&](const core::CommonVersionRef& cap_ref,
                             const std::vector<core::CommonVersionRef>& comp_profs,
                             std::string cat) {
        CommonCapabilityDescriptor d;
        d.reference = cap_ref;
        d.input_schema = SchemaRefFor("TypedValue");
        d.output_schema = SchemaRefFor("TypedValue");
        d.error_schema = SchemaRefFor("ServiceError");
        d.execution = core::CommonTypedValue{SchemaRefFor("Identifier"), core::Value{std::move(cat)}};
        d.combination = core::CommonTypedValue{SchemaRefFor("Identifier"), core::Value{"exact"}};
        d.retention = core::CommonTypedValue{SchemaRefFor("Identifier"), core::Value{"retained"}};
        d.validation = core::CommonTypedValue{SchemaRefFor("Identifier"), core::Value{"declared"}};
        d.compatible_profiles = comp_profs;
        return d;
    };
    UpsertCapabilityLocked(make_cap_desc(scalar_cap, {scalar_profile_ref_}, "authoring"));
    UpsertCapabilityLocked(make_cap_desc(rel_cap, {relations_profile_ref_}, "relations"));
    UpsertCapabilityLocked(make_cap_desc(model_reg_cap, {scalar_profile_ref_, relations_profile_ref_}, "model"));
    UpsertCapabilityLocked(make_cap_desc(wal_cap, {scalar_profile_ref_, relations_profile_ref_}, "storage"));
}

void AuthoringWorkbenchService::UpsertCapabilityLocked(CommonCapabilityDescriptor desc) {
    for (auto& existing : capabilities_) {
        if (existing.reference == desc.reference) {
            existing = std::move(desc);
            return;
        }
    }
    capabilities_.push_back(std::move(desc));
}

core::CommonToolResult AuthoringWorkbenchService::HandleListCapabilitiesLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    ) {
    const auto auth_dec = auth_.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            catalog_ref_, principal, "capability:list", {catalog_ref_}, ctx.scope,
            ctx.purpose, ctx.service_profile.content_id, core::AuthorizationPhase::EXECUTE},
        now_timestamp);
    if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        core::CommonToolResult denied;
        denied.error = auth_dec.error;
        return denied;
    }

    const auto invalid=[](std::string message) {
        core::CommonToolResult result;
        result.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_SCHEMA_INVALID,"read",std::move(message));
        return result;
    };
    std::vector<std::string> categories;
    if (core::Member(input,"categories") && !core::op_detail::ReadStringArray(input,"categories",categories))
        return invalid("categories must be a list of capability categories");
    std::uint64_t count=50;
    if (const auto* field=core::Member(input,"limit")) {
        const auto* number=std::get_if<core::Decimal>(&field->data);
        if (!number || !core::ParseJsonInteger(number->text,count) || !count || count>256)
            return invalid("limit must be between 1 and 256");
    }
    const auto limit=static_cast<std::size_t>(count);
    std::size_t offset{};
    if (core::Member(input,"cursor")) {
        std::string cursor;
        std::uint64_t position{};
        if (!core::common_detail::ReadString(input,"cursor",cursor) || !core::ParseRevisionU64(cursor,position) ||
            position>capabilities_.size()) return invalid("Capability page cursor is outside the catalog");
        offset=static_cast<std::size_t>(position);
    }

    std::vector<CommonCapabilityDescriptor> matched;
    for (const auto& cap : capabilities_) {
        const bool prof_match = std::find(cap.compatible_profiles.begin(),
                                          cap.compatible_profiles.end(),
                                          ctx.service_profile) != cap.compatible_profiles.end();
        if (!prof_match) continue;
        if (!categories.empty()) {
            const auto* cat_str = std::get_if<std::string>(&cap.execution.value.data);
            if (!cat_str || std::find(categories.begin(), categories.end(), *cat_str) == categories.end()) {
                continue;
            }
        }
        matched.push_back(cap);
    }

    CommonCapabilityPage page;
    page.catalog = core::CommonSnapshotRef{catalog_ref_, core::FormatRevisionU64(catalog_revision_)};
    const std::size_t end = (std::min)(matched.size(), offset + limit);
    for (std::size_t i = offset; i < end; ++i) page.entries.push_back(matched[i]);
    page.complete = (end >= matched.size());
    if (!page.complete) page.next_cursor = std::to_string(end);

    core::CommonToolResult res;
    res.data = core::CommonTypedValue{SchemaRefFor("CapabilityPage"), page.ToValue()};
    return res;
}

core::CommonToolResult AuthoringWorkbenchService::HandleCompileDefinitionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const AuthoringWorkbenchService::ProfileEntry&,
        std::string_view now_timestamp, const core::Value* package_source
    ) {
    core::CommonSnapshotRef draft_ref;
    core::CommonSnapshotRef cat_ref;
    CommonDefinitionBody body;
    if (!core::common_detail::ReadStruct(input, "draft", draft_ref) ||
        !core::common_detail::ReadStruct(input, "catalog", cat_ref) ||
        !core::common_detail::ReadStruct(input, "body", body)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid compile input", {ctx.scope.project});
    }

    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_compile_definition", principal, ctx, input, auth_,
        "definition:compile", {draft_ref.resource, cat_ref.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    const auto draft_it = drafts_.find(draft_ref.resource);
    std::uint64_t draft_revision = 0;
    const auto* draft = draft_it != drafts_.end() && core::ParseRevisionU64(draft_ref.revision, draft_revision) &&
        draft_it->second.revisions.contains(draft_revision) ? &draft_it->second.revisions.at(draft_revision) : nullptr;
    if ((draft && !MatchesHostedDraft(*draft, package_source)) ||
        core::Member(body.content.value, "instance_edits") ||
        (!package_source && core::Member(body.content.value, "package_source")) ||
        (package_source && (!draft || draft->content.value != body.content.value ||
                            draft->semantics != body.semantics || draft->dependencies != body.dependencies))) {
        return RejectHostedDraftMutation(op_ref, draft_ref.resource);
    }

    // Verify referenced catalog revision matches expected if specified.
    std::uint64_t cat_rev_num = 0;
    (void)core::ParseRevisionU64(cat_ref.revision, cat_rev_num);
    if (cat_rev_num > catalog_revision_) {
        core::CommonToolResult rej;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT, "execute",
                "Referenced catalog revision does not exist yet", {cat_ref.resource}),
            std::nullopt, {}, &rej);
        return rej;
    }

    std::string content_id;
    if (!ComputeCommonDefinitionContentId(body, content_id)) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::FAILED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_EXECUTION_FAILED, "execute",
                "Failed to canonicalize DefinitionBody"),
            std::nullopt, {}, &fail);
        return fail;
    }

    ++next_candidate_seq_;
    const core::CommonSnapshotRef cand_ref{
        core::CommonResourceRef{authority_, "definition_candidate", "cand-" + std::to_string(next_candidate_seq_)},
        "1"};

    CommonCompiledDefinition compiled;
    compiled.candidate = cand_ref;
    compiled.body = body;
    compiled.canonicalization = "worldloom.value/1";
    compiled.content_id = content_id;
    compiled.evidence = {SchemaRefFor("DefinitionBody")};

    std::vector<std::uint8_t> can_bytes;
    (void)core::EncodeValue(body.ToValue(), can_bytes);
    candidates_.insert_or_assign(
        cand_ref, StoredCompiledCandidate{compiled,std::move(can_bytes)});

    const core::CommonTypedValue data{SchemaRefFor("CompiledDefinition"), compiled.ToValue()};
    core::CommonToolResult done;
    (void)ops_.TransitionStatus(
        op_ref, core::OperationStatus::COMPLETED, std::nullopt, std::nullopt, data, {}, &done);
    if (!directory_.empty()) (void)SaveLocked(directory_);
    return done;
}

core::CommonToolResult AuthoringWorkbenchService::HandleRegisterDefinitionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const AuthoringWorkbenchService::ProfileEntry& prof_entry,
        std::string_view now_timestamp
    ) {
    core::CommonSnapshotRef cand_ref;
    core::CommonSnapshotRef cat_ref;
    if (!core::common_detail::ReadStruct(input, "candidate", cand_ref) ||
        !core::common_detail::ReadStruct(input, "catalog", cat_ref)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid register input", {ctx.scope.project});
    }

    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_register_definition", principal, ctx, input, auth_,
        "definition:register", {cand_ref.resource, cat_ref.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    // EX-API-07 profile order guard gate.
    if (!prof_entry.order_guard_available) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CAPABILITY_MISSING, "decide",
                "ServiceProfile lacks required authorization ordering guard", {ctx.service_profile.resource}),
            std::nullopt, {}, &fail);
        return fail;
    }

    // Check explicit context.expected precondition against current catalog revision (EX-API-04).
    for (const auto& exp : ctx.expected) {
        if (exp.resource == catalog_ref_ && exp.revision != core::FormatRevisionU64(catalog_revision_)) {
            core::CommonToolResult conflict;
            (void)ops_.TransitionStatus(
                op_ref, core::OperationStatus::REJECTED, std::nullopt,
                core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide",
                    "Expected catalog revision " + exp.revision + " does not match current catalog revision " +
                        core::FormatRevisionU64(catalog_revision_),
                    {catalog_ref_},
                    {core::CommonRecoveryAction{"read_catalog_and_recheck", catalog_ref_, "definition:read"}}),
                std::nullopt, {}, &conflict);
            return conflict;
        }
    }

    const auto cit = candidates_.find(cand_ref);
    if (cit == candidates_.end()) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide",
                "Compiled candidate not found", {cand_ref.resource}),
            std::nullopt, {}, &fail);
        return fail;
    }
    const auto& stored_cand = cit->second;

    // Verify candidate body/content_id/domain schema consistency at registration time.
    std::string actual_cid;
    std::string dom_err;
    if (!ComputeCommonDefinitionContentId(stored_cand.compiled.body, actual_cid) ||
        actual_cid != stored_cand.compiled.content_id ||
        !ValidateDomainTypedValuesLocked(stored_cand.compiled.body.ToValue(), "/body", dom_err)) {
        core::CommonToolResult mismatch;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CONTENT_CONFLICT, "decide",
                "Candidate body, content_id, and schema failed consistency check", {cand_ref.resource}),
            std::nullopt, {}, &mismatch);
        return mismatch;
    }

    // Check dependencies exist when referencing other catalog definitions.
    for (const auto& dep : stored_cand.compiled.body.dependencies) {
        if (dep.role == "definition" && !definitions_.contains(dep.reference)) {
            core::CommonToolResult missing_dep;
            (void)ops_.TransitionStatus(
                op_ref, core::OperationStatus::REJECTED, std::nullopt,
                core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide",
                    "Required dependency definition is unavailable", {dep.reference.resource}),
                std::nullopt, {}, &missing_dep);
            return missing_dep;
        }
    }

    // Check existing content_id registration for reuse vs WL_CONTENT_CONFLICT (EX-API-04).
    const auto existing_cid_it = definitions_by_content_id_.find(actual_cid);
    if (existing_cid_it != definitions_by_content_id_.end()) {
        const auto& existing_sd = definitions_.at(existing_cid_it->second);
        if (existing_sd.canonical_bytes != stored_cand.canonical_bytes) {
            core::CommonToolResult clash;
            (void)ops_.TransitionStatus(
                op_ref, core::OperationStatus::REJECTED, std::nullopt,
                core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_CONTENT_CONFLICT, "decide",
                    "Content ID collision with different canonical definition bytes", {existing_sd.record.reference.resource}),
                std::nullopt, {}, &clash);
            return clash;
        }
        const core::CommonTypedValue reuse_data{
            SchemaRefFor("DefinitionRecord"), existing_sd.record.ToValue()};
        core::CommonToolResult done;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::COMPLETED, std::nullopt, std::nullopt,
            reuse_data, {existing_sd.record.reference}, &done);
        if (!directory_.empty()) (void)SaveLocked(directory_);
        return done;
    }

    ++next_def_seq_;
    ++catalog_revision_;
    const core::CommonVersionRef def_ref{
        core::CommonResourceRef{authority_, "definition", "def-" + std::to_string(next_def_seq_)},
        "1",
        actual_cid};
    CommonDefinitionRecord record;
    record.reference = def_ref;
    record.body = stored_cand.compiled.body;
    record.canonicalization = "worldloom.value/1";
    record.source_operation = op_ref;

    definitions_.emplace(def_ref, StoredDefinition{record, stored_cand.canonical_bytes});
    definitions_by_content_id_.emplace(actual_cid, def_ref);
    const core::CommonTypedValue data{SchemaRefFor("DefinitionRecord"), record.ToValue()};
    const core::CommonResourceRef dec_ref{authority_, "adoption_decision", "dec-" + op_ref.id};
    std::vector<core::CommonSnapshotRef> boundaries{
        core::CommonSnapshotRef{catalog_ref_, core::FormatRevisionU64(catalog_revision_)}};
    std::vector<core::CommonResourceRef> receipts{
        core::CommonResourceRef{authority_, "catalog_receipt", "crec-" + op_ref.id}};
    std::vector<core::CommonPersistenceReceipt> p_receipts{
        core::CommonPersistenceReceipt{
            core::CommonSnapshotRef{catalog_ref_, core::FormatRevisionU64(catalog_revision_)},
            prof_entry.profile.storage_profiles.front(),
            directory_.empty() ? core::PersistenceLevel::MEMORY : core::PersistenceLevel::DURABLE, SaveBoundaryStatusLocked(),
            core::CommonResourceRef{authority_, "persistence_receipt", "prec-" + op_ref.id}}};
    auto applied = ops_.RecordAdoptionApplied(
        op_ref, dec_ref, std::move(boundaries), std::move(receipts), {def_ref}, data, std::move(p_receipts));
    return applied;
}

core::CommonToolResult AuthoringWorkbenchService::HandleGetDefinitionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    ) {
    core::CommonVersionRef def_ref;
    if (!core::common_detail::ReadStruct(input, "definition", def_ref)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid get_definition input", {});
    }
    const auto auth_dec = auth_.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            def_ref.resource, principal, "definition:read", {def_ref.resource},
            ctx.scope, ctx.purpose, def_ref.content_id, core::AuthorizationPhase::DELIVER},
        now_timestamp);
    if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        core::CommonToolResult denied;
        denied.error = auth_dec.error;
        return denied;
    }
    const auto it = definitions_.find(def_ref);
    if (it == definitions_.end()) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "deliver",
            "Definition not found", {def_ref.resource});
    }
    core::CommonToolResult res;
    res.data = core::CommonTypedValue{SchemaRefFor("DefinitionRecord"), it->second.record.ToValue()};
    return res;
}

core::CommonToolResult AuthoringWorkbenchService::HandleCreateWorldDraftLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const AuthoringWorkbenchService::ProfileEntry& prof_entry,
        std::string_view now_timestamp,const core::Value* opening
    ) {
    std::optional<core::CommonVersionRef> sch_ref,sem_ref;
    if (core::Member(input,"template") || !core::common_detail::ReadOptStruct(input,"schema",sch_ref) ||
        !core::common_detail::ReadOptStruct(input,"semantics",sem_ref) || !sch_ref || !sem_ref)
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
            "Specify the data schema and semantics of the new draft",{ctx.scope.project});

    auto identity=input;
    if (opening) {
        if (!std::holds_alternative<core::Value::Object>(opening->data) ||
            core::Member(*opening,"instance_edits") || core::Member(*opening,"source_world_key") ||
            core::Member(*opening,"opening_unavailable") ||
            !auth_.HasActiveGrant(principal,"draft:edit",ctx.scope,now_timestamp) ||
            !auth_.HasActiveGrant(principal,"world:preview",ctx.scope,now_timestamp))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_AUTH_DENIED,"accept",
                "A previewed opening and draft editing permission are required",{ctx.scope.project});
        std::string id;
        if (!core::ComputeValueContentId(*opening,id))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
                "The opening cannot be identified",{ctx.scope.project});
        std::get<core::Value::Object>(identity.data).emplace_back("opening_content_id",core::Value(std::move(id)));
    }
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_create_world_draft", principal, ctx, identity, auth_,
        "draft:create", {ctx.scope.project}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    core::CommonResourceRef draft_res{authority_, "world_draft", {}};
    do {
        if (next_draft_seq_ == (std::numeric_limits<std::uint64_t>::max)()) {
            core::CommonToolResult failed;
            (void)ops_.TransitionStatus(op_ref, core::OperationStatus::FAILED, std::nullopt,
                core::CommonServiceError::Make(core::ServiceErrorCode::WL_EXECUTION_FAILED, "execute",
                    "Draft identifier sequence exhausted", {ctx.scope.project}), std::nullopt, {}, &failed);
            return failed;
        }
        draft_res.id = "draft-" + std::to_string(++next_draft_seq_);
    } while (drafts_.contains(draft_res));
    CommonDraftRecord rec;
    rec.draft = core::CommonSnapshotRef{draft_res, "0"};
    rec.catalog = core::CommonSnapshotRef{catalog_ref_, core::FormatRevisionU64(catalog_revision_)};
    rec.semantics=*sem_ref;
    rec.content=core::CommonTypedValue{*sch_ref,opening ? *opening : core::Value(core::Value::Object{})};

    StoredDraft sd;
    sd.latest_revision = 0;
    sd.revisions.emplace(0, rec);
    drafts_.emplace(draft_res, std::move(sd));

    const core::CommonTypedValue data{SchemaRefFor("DraftRecord"), rec.ToValue()};
    const core::CommonResourceRef dec_ref{authority_, "adoption_decision", "dec-" + op_ref.id};
    std::vector<core::CommonSnapshotRef> boundaries{rec.draft};
    std::vector<core::CommonResourceRef> receipts{
        core::CommonResourceRef{authority_, "draft_receipt", "drec-" + op_ref.id}};
    std::vector<core::CommonPersistenceReceipt> p_receipts{
        core::CommonPersistenceReceipt{
            rec.draft, prof_entry.profile.storage_profiles.front(),
            directory_.empty() ? core::PersistenceLevel::MEMORY : core::PersistenceLevel::DURABLE, SaveBoundaryStatusLocked(),
            core::CommonResourceRef{authority_, "persistence_receipt", "prec-" + op_ref.id}}};
    auto applied = ops_.RecordAdoptionApplied(
        op_ref, dec_ref, std::move(boundaries), std::move(receipts), {}, data, std::move(p_receipts));
    return applied;
}

core::CommonToolResult AuthoringWorkbenchService::HandleGetWorldDraftLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    ) {
    core::CommonResourceRef draft_res;
    std::optional<std::string> rev_str;
    if (!core::common_detail::ReadStruct(input, "draft", draft_res) ||
        !core::common_detail::ReadOptString(input, "revision", rev_str)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid get_world_draft input", {});
    }
    const auto auth_dec = auth_.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            draft_res, principal, "draft:read", {draft_res},
            ctx.scope, ctx.purpose, draft_res.id, core::AuthorizationPhase::DELIVER},
        now_timestamp);
    if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        core::CommonToolResult denied;
        denied.error = auth_dec.error;
        return denied;
    }
    const auto it = drafts_.find(draft_res);
    if (it == drafts_.end() || it->second.revisions.empty()) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "deliver", "Draft not found", {draft_res});
    }
    std::uint64_t target_rev = it->second.latest_revision;
    if (core::Member(it->second.revisions.rbegin()->second.content.value, "instance_edits"))
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_AUTH_DENIED, "deliver",
            "Use the scoped world editor to inspect instance edits", {draft_res});
    if (rev_str) {
        if (!core::ParseRevisionU64(*rev_str, target_rev)) {
            return MakePreAcceptanceError(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid revision", {draft_res});
        }
    }
    const auto rit = it->second.revisions.find(target_rev);
    if (rit == it->second.revisions.end()) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_REVISION_CONFLICT, "deliver", "Draft revision not found", {draft_res});
    }
    core::CommonToolResult res;
    res.data = core::CommonTypedValue{SchemaRefFor("DraftRecord"), rit->second.ToValue()};
    return res;
}

core::CommonToolResult AuthoringWorkbenchService::HandleEditWorldDraftLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const AuthoringWorkbenchService::ProfileEntry& prof_entry,
        std::string_view now_timestamp, const core::Value* package_source, const core::Value* original_input
    ) {
    core::CommonSnapshotRef draft_snap;
    std::vector<core::CommonTypedValue> edits;
    if (!core::common_detail::ReadStruct(input, "draft", draft_snap) ||
        !core::common_detail::ReadArray(input, "edits", edits) || edits.empty()) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid edit_world_draft input", {});
    }
    // Only the host can supply an independently bound, previewed definition.
    // Validate this before replay so an ordinary patch cannot invoke the
    // replacement path, including by reusing a prior business key.
    const core::Value* replacement=nullptr;
    for (const auto& edit : edits) {
        const auto* body=core::Member(edit.value,"replace_definition");
        if (!body) continue;
        if (!package_source || *package_source!=*body || edits.size()!=1 ||
            std::get<core::Value::Object>(edit.value.data).size()!=1 ||
            !std::holds_alternative<core::Value::Object>(body->data) ||
            core::Member(*body,"instance_edits") || core::Member(*body,"source_world_key") ||
            core::Member(*body,"opening_unavailable"))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_AUTH_DENIED,"accept",
                "Replacing a definition requires its confirmed host preview", {draft_snap.resource});
        replacement=body;
        package_source=core::Member(*replacement,"package_source");
    }
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_edit_world_draft", principal, ctx, original_input && replacement ? *original_input : input, auth_,
        "draft:edit", {draft_snap.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    auto dit = drafts_.find(draft_snap.resource);
    if (dit == drafts_.end() || dit->second.revisions.empty()) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide", "Draft not found", {draft_snap.resource}),
            std::nullopt, {}, &fail);
        return fail;
    }
    auto& sd = dit->second;
    if (draft_snap.revision != core::FormatRevisionU64(sd.latest_revision)) {
        core::CommonToolResult conflict;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide",
                "Draft baseline revision mismatch", {draft_snap.resource}),
            std::nullopt, {}, &conflict);
        return conflict;
    }

    CommonDraftRecord next_rec = sd.revisions.at(sd.latest_revision);
    const auto* origin = core::Member(sd.revisions.at(sd.latest_revision).content.value, "package_source");
    if (core::Member(next_rec.content.value, "instance_edits") ||
        (origin && (!package_source || !SamePackageOrigin(*origin, *package_source))) ||
        (!origin && package_source && (replacement || sd.latest_revision != 0)) ||
        (replacement && !next_rec.dependencies.empty())) {
        return RejectHostedDraftMutation(op_ref, draft_snap.resource);
    }
    if (replacement) {
        // Replace the document in one OCC revision. Optional authoring fields
        // removed in Studio must disappear, while the source link stays pinned.
        const auto* source=core::Member(sd.revisions.at(sd.latest_revision).content.value,"source_world_key");
        next_rec.content.value=*replacement;
        if (source) std::get<core::Value::Object>(next_rec.content.value.data).emplace_back("source_world_key",*source);
    } else for (const auto& ed : edits) {
        if (package_source) {
            std::string key;
            if (!core::common_detail::ReadString(ed.value, "key", key) || core::Member(ed.value, "dependency") ||
                (key != "title" && key != "package_source" && (origin || key != "source_world_key"))) {
                return RejectHostedDraftMutation(op_ref, draft_snap.resource);
            }
        }
        if (const core::Value* key_v = core::Member(ed.value, "key")) {
            if (const auto* ks = std::get_if<std::string>(&key_v->data)) {
                const core::Value* val_v = core::Member(ed.value, "value");
                if (val_v != nullptr) {
                    auto* obj = std::get_if<core::Value::Object>(&next_rec.content.value.data);
                    if (obj != nullptr) {
                        auto f = std::find_if(obj->begin(), obj->end(), [&](const auto& p) { return p.first == *ks; });
                        if (f == obj->end()) obj->emplace_back(*ks, *val_v);
                        else f->second = *val_v;
                    }
                }
            }
        }
        if (const core::Value* dep_v = core::Member(ed.value, "dependency")) {
            core::CommonDependency dep;
            if (core::CommonDependency::FromValue(*dep_v, dep)) {
                next_rec.dependencies.push_back(std::move(dep));
            }
        }
    }
    if (!MatchesHostedDraft(next_rec, package_source)) {
        return RejectHostedDraftMutation(op_ref, draft_snap.resource);
    }
    ++sd.latest_revision;
    next_rec.draft.revision = core::FormatRevisionU64(sd.latest_revision);
    next_rec.catalog = core::CommonSnapshotRef{catalog_ref_, core::FormatRevisionU64(catalog_revision_)};
    sd.revisions.emplace(sd.latest_revision, next_rec);

    CommonDraftEditResult edit_res;
    edit_res.draft = next_rec;
    edit_res.changes = edits;

    const core::CommonTypedValue data{SchemaRefFor("DraftEditResult"), edit_res.ToValue()};
    const core::CommonResourceRef dec_ref{authority_, "adoption_decision", "dec-" + op_ref.id};
    auto applied = ops_.RecordAdoptionApplied(
        op_ref, dec_ref, {next_rec.draft},
        {core::CommonResourceRef{authority_, "draft_receipt", "drec-" + op_ref.id}},
        {}, data,
        {core::CommonPersistenceReceipt{
            next_rec.draft, prof_entry.profile.storage_profiles.front(),
            directory_.empty() ? core::PersistenceLevel::MEMORY : core::PersistenceLevel::DURABLE, SaveBoundaryStatusLocked(),
            core::CommonResourceRef{authority_, "persistence_receipt", "prec-" + op_ref.id}}});
    return applied;
}

core::CommonToolResult AuthoringWorkbenchService::HandleValidateWorldDraftLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const AuthoringWorkbenchService::ProfileEntry&,
        std::string_view now_timestamp, const core::Value* package_source,
        const std::vector<core::CommonVersionRef>* artifacts
    ) {
    core::CommonSnapshotRef draft_snap, cat_snap;
    core::CommonVersionRef sem_ref, exec_ref;
    if (!core::common_detail::ReadStruct(input, "draft", draft_snap) ||
        !core::common_detail::ReadStruct(input, "catalog", cat_snap) ||
        !core::common_detail::ReadStruct(input, "semantics", sem_ref) ||
        !core::common_detail::ReadStruct(input, "execution_profile", exec_ref)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid validate_world_draft input", {});
    }
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_validate_world_draft", principal, ctx, input, auth_,
        "draft:validate", {draft_snap.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    const auto dit = drafts_.find(draft_snap.resource);
    std::uint64_t rev_num = 0;
    if (dit == drafts_.end() || !core::ParseRevisionU64(draft_snap.revision, rev_num) ||
        !dit->second.revisions.contains(rev_num)) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT, "execute", "Draft revision missing", {draft_snap.resource}),
            std::nullopt, {}, &fail);
        return fail;
    }

    const auto& draft_rec = dit->second.revisions.at(rev_num);
    if (!MatchesHostedDraft(draft_rec, package_source)) {
        return RejectHostedDraftMutation(op_ref, draft_snap.resource);
    }
    CommonValidationReport rep;
    rep.draft = draft_snap;
    rep.catalog = cat_snap;
    rep.semantics = sem_ref;
    rep.execution_profile = exec_ref;
    rep.outcome = "satisfied";
    if (artifacts) for (const auto& ref:*artifacts)
        rep.bindings.push_back(core::CommonTypedValue{SchemaRefFor("VersionRef"),ref.ToValue()});
    core::u64 requested_catalog{};
    const bool stale=cat_snap.resource!=catalog_ref_ || !core::ParseRevisionU64(cat_snap.revision,requested_catalog) ||
        requested_catalog>catalog_revision_;
    const bool mismatch=sem_ref!=draft_rec.semantics ||
        (sem_ref==relations_semantics_ref_ && exec_ref!=wlc1_v3_exec_ref_) ||
        (sem_ref==scalar_semantics_ref_ && exec_ref!=wlc1_v2_exec_ref_);
    if (stale || mismatch) {
        rep.outcome="incomplete";
        rep.diagnostics.push_back(core::CommonServiceError::Make(
            stale ? core::ServiceErrorCode::WL_REVISION_CONFLICT : core::ServiceErrorCode::WL_SCHEMA_INVALID,"execute",
            stale ? "The capability catalog does not identify an available revision" :
                    "The requested semantics or execution profile does not match this draft",{draft_snap.resource}));
    }
    if (!package_source && !artifacts && !RequiresRuntime(draft_rec.dependencies)) {
        rep.outcome="incomplete";
        rep.diagnostics.push_back(core::CommonServiceError::Make(core::ServiceErrorCode::WL_CAPABILITY_MISSING,
            "execute","No executable world definition is bound to this draft",{draft_snap.resource}));
    }
    for (const auto& dep : draft_rec.dependencies) {
        if (dep.role == "definition" && !definitions_.contains(dep.reference)) {
            rep.outcome = "incomplete";
            rep.diagnostics.push_back(core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CAPABILITY_MISSING, "execute",
                "Missing referenced definition dependency", {dep.reference.resource}));
        }
    }
    if (RequiresRuntime(draft_rec.dependencies) && !RuntimeDefinition(draft_rec.dependencies)) {
        rep.outcome = "incomplete";
        rep.diagnostics.push_back(core::CommonServiceError::Make(core::ServiceErrorCode::WL_CAPABILITY_MISSING, "execute",
            "Draft requires one registered world runtime definition", {draft_snap.resource}));
    }
    if (rep.outcome=="satisfied") rep.checks.push_back(core::CommonTypedValue{
        SchemaRefFor("Identifier"), core::Value{artifacts ? "blueprint" : package_source ? "package" : "world_runtime"}});
    std::string rep_cid;
    (void)core::ComputeValueContentId(rep.ToValue(),rep_cid);
    ++next_val_seq_;
    rep.reference = core::CommonVersionRef{
        core::CommonResourceRef{authority_, "validation_report", "val-" + std::to_string(next_val_seq_)},
        "1", rep_cid};
    validations_.insert_or_assign(rep.reference, rep);

    const core::CommonTypedValue data{SchemaRefFor("ValidationReport"), rep.ToValue()};
    core::CommonToolResult done;
    (void)ops_.TransitionStatus(
        op_ref, core::OperationStatus::COMPLETED, std::nullopt, std::nullopt, data, {rep.reference}, &done);
    if (!directory_.empty()) (void)SaveLocked(directory_);
    return done;
}

core::CommonToolResult AuthoringWorkbenchService::HandlePreviewWorldLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const AuthoringWorkbenchService::ProfileEntry&,
        std::string_view now_timestamp, const core::Value* package_source, const core::Value* trial_result
    ) {
    core::CommonSnapshotRef draft_snap;
    core::CommonVersionRef val_ref, exec_ref;
    core::CommonTypedValue recipe;
    std::vector<core::CommonTypedValue> inputs, queries;
    if (!core::common_detail::ReadStruct(input, "draft", draft_snap) ||
        !core::common_detail::ReadStruct(input, "validation", val_ref) ||
        !core::common_detail::ReadStruct(input, "recipe", recipe) ||
        !core::common_detail::ReadArray(input, "inputs", inputs) ||
        !core::common_detail::ReadArray(input, "queries", queries) ||
        !core::common_detail::ReadStruct(input, "execution_profile", exec_ref)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid preview_world input", {});
    }
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_preview_world", principal, ctx, input, auth_,
        "world:preview", {draft_snap.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    const auto vit = validations_.find(val_ref);
    if (vit == validations_.end() || vit->second.outcome != "satisfied" || vit->second.draft != draft_snap || vit->second.execution_profile!=exec_ref) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED, "execute",
                "Preview requires a satisfied ValidationReport for the requested draft revision", {val_ref.resource}),
            std::nullopt, {}, &fail);
        return fail;
    }

    const auto dit = drafts_.find(draft_snap.resource);
    std::uint64_t drev = 0;
    (void)core::ParseRevisionU64(draft_snap.revision, drev);
    const auto* draft = dit != drafts_.end() && dit->second.revisions.contains(drev)
        ? &dit->second.revisions.at(drev) : nullptr;
    core::CommonSnapshotRef trial_draft;
    if (!draft || !MatchesHostedDraft(*draft, package_source) ||
        (trial_result && (!draft->dependencies.empty() ||
                          !core::common_detail::ReadStruct(*trial_result, "draft", trial_draft) || trial_draft != draft_snap))) {
        return RejectHostedDraftMutation(op_ref, draft_snap.resource);
    }

    CommonPreviewResult prev;
    prev.draft = draft_snap;
    prev.validation = val_ref;
    prev.execution_profile = exec_ref;
    prev.boundary = core::CommonSnapshotRef{
        core::CommonResourceRef{authority_, "preview_boundary", "pbound-" + op_ref.id}, "1"};
    prev.recipe = recipe;
    prev.inputs = inputs;
    prev.queries = queries;
    prev.sources = {val_ref};
    for (const auto& candidate:vit->second.bindings) {
        core::CommonVersionRef ref;
        if (candidate.schema==SchemaRefFor("VersionRef") && core::CommonVersionRef::FromValue(candidate.value,ref))
            prev.sources.push_back(std::move(ref));
    }
    std::unique_ptr<AuthoringWorldRuntime> runtime;
    if (draft && RequiresRuntime(draft->dependencies)) {
        const auto* definition = RuntimeDefinition(draft->dependencies);
        CommonInstanceResult instance;
        instance.world = ctx.scope.world.value_or(draft_snap.resource);
        instance.instance = prev.boundary.resource;
        instance.branch = {authority_, "branch", "preview"};
        instance.boundary = prev.boundary;
        instance.execution_profile = exec_ref;
        std::string error;
        if (definition && vit->second.draft == draft_snap && vit->second.execution_profile == exec_ref) {
            runtime = MakeRuntime(instance, *definition, nullptr, error);
        }
        const auto head = runtime ? runtime->Query(core::Value("status")) : std::nullopt;
        if (!head) {
            core::CommonToolResult failed;
            (void)ops_.TransitionStatus(op_ref, core::OperationStatus::REJECTED, std::nullopt,
                core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED, "execute",
                    error.empty() ? "Cannot preview the validated world runtime" : error, {draft_snap.resource}),
                std::nullopt, {}, &failed);
            return failed;
        }
        prev.boundary.revision = core::FormatRevisionU64(head->revision);
        prev.sources.push_back(definition->reference);
    }
    const auto reject=[&](std::string reason) {
        core::CommonToolResult failed;
        (void)ops_.TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED,"execute",std::move(reason),
                {draft_snap.resource}),std::nullopt,{},&failed);
        return failed;
    };
    if (!runtime && !trial_result) return reject("A preview requires an isolated execution of this draft");
    if (runtime && !inputs.empty()) return reject("This runtime has no declared input adapter");
    if (trial_result) {
        const auto* revision=core::Member(*trial_result,"revision");
        if (!revision) return reject("Trial has no revision boundary");
        if (const auto* number=std::get_if<core::Decimal>(&revision->data)) prev.boundary.revision=number->text;
        else if (const auto* text=std::get_if<std::string>(&revision->data)) prev.boundary.revision=*text;
        else return reject("Invalid trial revision");
    }
    for (const auto& query:queries) {
        if (runtime) {
            const auto answer=runtime->Query(query.value);
            if (!answer) return reject("Unsupported runtime observation");
            prev.results.push_back(core::CommonTypedValue{SchemaRefFor("TypedValue"),answer->data});
            continue;
        }
        const auto* key=std::get_if<std::string>(&query.value.data);
        if (!key) return reject("Choose a named world observation");
        const auto* observation=core::Member(*trial_result,*key);
        if (!observation && (*key=="fields" || *key=="rules" || *key=="categories" || *key=="relation_types" ||
            *key=="gameplay" || *key=="semantics")) observation=core::Member(draft->content.value,*key);
        if (*key=="trial") observation=trial_result;
        if (!observation) return reject("Unavailable observation "+*key);
        prev.results.push_back(core::CommonTypedValue{SchemaRefFor("TypedValue"),*observation});
    }
    std::string prev_cid;
    if (!core::ComputeValueContentId(prev.ToValue(),prev_cid)) return reject("Cannot identify the preview result");
    ++next_preview_seq_;
    prev.reference = core::CommonVersionRef{
        core::CommonResourceRef{authority_, "preview_result", "prev-" + std::to_string(next_preview_seq_)},
        "1", prev_cid};
    previews_.insert_or_assign(prev.reference, prev);

    const core::CommonTypedValue data{SchemaRefFor("PreviewResult"), prev.ToValue()};
    core::CommonToolResult done;
    (void)ops_.TransitionStatus(
        op_ref, core::OperationStatus::COMPLETED, std::nullopt, std::nullopt, data, {prev.reference}, &done);
    if (!directory_.empty()) (void)SaveLocked(directory_);
    return done;
}

core::CommonToolResult AuthoringWorkbenchService::HandlePublishWorldLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const AuthoringWorkbenchService::ProfileEntry& prof_entry,
        std::string_view now_timestamp, const core::Value* package_source
    ) {
    core::CommonSnapshotRef draft_snap;
    core::CommonVersionRef val_ref, prev_ref;
    std::vector<core::CommonDependency> deps;
    if (!core::common_detail::ReadStruct(input, "draft", draft_snap) ||
        !core::common_detail::ReadStruct(input, "validation", val_ref) ||
        !core::common_detail::ReadStruct(input, "preview", prev_ref) ||
        !core::common_detail::ReadArray(input, "dependencies", deps)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid publish_world input", {});
    }
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_publish_world", principal, ctx, input, auth_,
        "world:publish", {draft_snap.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    const auto dit = drafts_.find(draft_snap.resource);
    std::uint64_t drev = 0;
    const auto validation = validations_.find(val_ref);
    const auto preview = previews_.find(prev_ref);
    if (dit == drafts_.end() || !core::ParseRevisionU64(draft_snap.revision, drev) ||
        !dit->second.revisions.contains(drev) ||
        validation == validations_.end() || validation->second.draft != draft_snap || validation->second.outcome != "satisfied" ||
        preview == previews_.end() || preview->second.draft != draft_snap || preview->second.validation != val_ref) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED, "decide",
                "Publish requires matching draft, validation, and preview records", {draft_snap.resource}),
            std::nullopt, {}, &fail);
        return fail;
    }

    const auto& draft_rec = dit->second.revisions.at(drev);
    if (!MatchesHostedDraft(draft_rec, package_source)) {
        return RejectHostedDraftMutation(op_ref, draft_snap.resource);
    }
    CommonWorldReleaseRecord rel;
    rel.draft = draft_snap;
    rel.semantics = draft_rec.semantics;
    rel.dependencies = deps;
    for (const auto& supplied:deps) {
        if (supplied.role=="model" || (supplied.role=="definition" && !definitions_.contains(supplied.reference)))
            return RejectHostedDraftMutation(op_ref,draft_snap.resource);
    }
    for (const auto& binding:validation->second.bindings) {
        core::CommonVersionRef ref;
        if (binding.schema==SchemaRefFor("VersionRef") && core::CommonVersionRef::FromValue(binding.value,ref))
            rel.dependencies.push_back(core::CommonDependency{"model",std::move(ref)});
    }
    rel.validation = val_ref;
    rel.preview = prev_ref;
    for (const auto& d : draft_rec.dependencies) {
        if (d.role == "definition") rel.definitions.push_back(d.reference);
        if (d.role == "world_runtime") {
            rel.definitions.push_back(d.reference);
            rel.dependencies.push_back(d);
        }
    }
    for (const auto& d : deps) {
        if (d.role == "definition") rel.definitions.push_back(d.reference);
    }

    std::string rel_cid;
    core::Value::Object rel_content{
        {"schema", draft_rec.content.schema.ToValue()},
        {"semantics", draft_rec.semantics.ToValue()},
        {"content", draft_rec.content.ToValue()},
        {"definitions", core::common_detail::ToValueArray(rel.definitions)},
        {"dependencies",core::common_detail::ToValueArray(rel.dependencies)},
    };
    if (RequiresRuntime(rel.dependencies)) {
        const auto* definition = RuntimeDefinition(rel.dependencies);
        const auto& sources = preview->second.sources;
        if (!definition || std::find(sources.begin(), sources.end(), definition->reference) == sources.end()) {
            core::CommonToolResult failed;
            (void)ops_.TransitionStatus(op_ref, core::OperationStatus::REJECTED, std::nullopt,
                core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED, "decide",
                    "World runtime release requires its validated and previewed definition", {draft_snap.resource}),
                std::nullopt, {}, &failed);
            return failed;
        }
        rel_content.emplace_back("runtime", definition->reference.ToValue());
    }
    (void)core::ComputeValueContentId(core::common_detail::MakeObject(std::move(rel_content)), rel_cid);
    ++next_release_seq_;
    rel.reference = core::CommonVersionRef{
        core::CommonResourceRef{authority_, "world_release", "rel-" + std::to_string(next_release_seq_)},
        std::to_string(next_release_seq_), rel_cid};
    releases_.emplace(rel.reference, rel);

    const core::CommonTypedValue data{SchemaRefFor("WorldReleaseRecord"), rel.ToValue()};
    const core::CommonResourceRef dec_ref{authority_, "adoption_decision", "dec-" + op_ref.id};
    auto applied = ops_.RecordAdoptionApplied(
        op_ref, dec_ref, {draft_snap},
        {core::CommonResourceRef{authority_, "release_receipt", "rrec-" + op_ref.id}},
        {rel.reference}, data,
        {core::CommonPersistenceReceipt{
            core::CommonSnapshotRef{rel.reference.resource, "1"},
            prof_entry.profile.storage_profiles.front(),
            directory_.empty() ? core::PersistenceLevel::MEMORY : core::PersistenceLevel::DURABLE, SaveBoundaryStatusLocked(),
            core::CommonResourceRef{authority_, "persistence_receipt", "prec-" + op_ref.id}}});
    return applied;
}

core::CommonToolResult AuthoringWorkbenchService::HandleCreateWorldLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const AuthoringWorkbenchService::ProfileEntry& prof_entry,
        std::string_view now_timestamp,const core::Value* package_source,const kernel::WorldRuntime* prepared
    ) {
    core::CommonVersionRef rel_ref, exec_ref;
    core::CommonTypedValue initial;
    if (!core::common_detail::ReadStruct(input, "release", rel_ref) ||
        !core::common_detail::ReadStruct(input, "initial", initial) ||
        !core::common_detail::ReadStruct(input, "execution_profile", exec_ref)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid create_world input", {});
    }
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_create_world", principal, ctx, input, auth_,
        "world:create", {ctx.scope.project}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    const auto rit = releases_.find(rel_ref);
    if (rit == releases_.end()) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide",
                "World release not found", {rel_ref.resource}),
            std::nullopt, {}, &fail);
        return fail;
    }

    const auto& published = rit->second.draft;
    const auto dit = drafts_.find(published.resource);
    std::uint64_t published_revision = 0;
    if (dit == drafts_.end() || !core::ParseRevisionU64(published.revision, published_revision) ||
        !dit->second.revisions.contains(published_revision) ||
        !MatchesHostedDraft(dit->second.revisions.at(published_revision), package_source)) {
        return RejectHostedDraftMutation(op_ref, rel_ref.resource);
    }

    if (!prof_entry.order_guard_available) {
        core::CommonToolResult missing_guard;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CAPABILITY_MISSING, "decide",
                "Missing required authorization sequence guard before adoption decision",
                {ctx.service_profile.resource}),
            std::nullopt, {}, &missing_guard);
        return missing_guard;
    }

    if (RequiresRuntime(rit->second.dependencies)==(prepared!=nullptr)) {
        core::CommonToolResult missing;
        (void)ops_.TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_CAPABILITY_MISSING,"decide",
                "Select the runtime bound to this world release",{rel_ref.resource}),std::nullopt,{},&missing);
        return missing;
    }
    core::u64 initial_world_rev=prepared ? prepared->GetRevision() : 0;
    core::i64 initial_t=prepared ? prepared->GetWorldTime() : 0;

    if (ctx.scope.world && worlds_.contains(*ctx.scope.world)) {
        core::CommonToolResult conflict;
        (void)ops_.TransitionStatus(op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide",
                "The requested world already exists", {*ctx.scope.world}), std::nullopt, {}, &conflict);
        return conflict;
    }
    do {
        ++next_world_seq_;
    } while (!ctx.scope.world && worlds_.contains({authority_, "world", "world-" + std::to_string(next_world_seq_)}));
    const core::CommonResourceRef world_res = ctx.scope.world.value_or(
        core::CommonResourceRef{authority_, "world", "world-" + std::to_string(next_world_seq_)});
    const core::CommonResourceRef inst_res = ctx.scope.instance.value_or(
        core::CommonResourceRef{authority_, "instance", "inst-" + std::to_string(next_world_seq_)});
    const core::CommonResourceRef branch_res = ctx.scope.branch.value_or(
        core::CommonResourceRef{authority_, "branch", "main"});

    CommonInstanceResult inst;
    inst.world = world_res;
    inst.instance = inst_res;
    inst.branch = branch_res;
    inst.release = rel_ref;
    inst.boundary = core::CommonSnapshotRef{world_res, core::FormatRevisionU64(initial_world_rev)};
    inst.execution_profile = exec_ref;

    StoredWorld sw;
    if (RequiresRuntime(rit->second.dependencies)) {
        const auto* definition = RuntimeDefinition(rit->second.dependencies);
        std::string error;
        if (definition) sw.runtime = MakeRuntime(inst, *definition, nullptr, error);
        const auto head = sw.runtime ? sw.runtime->Query(core::Value("status")) : std::nullopt;
        if (!head) {
            core::CommonToolResult failed;
            (void)ops_.TransitionStatus(op_ref, core::OperationStatus::REJECTED, std::nullopt,
                core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED, "decide",
                    error.empty() ? "Cannot instantiate the published world definition" : error, {world_res}),
                std::nullopt, {}, &failed);
            return failed;
        }
        initial_world_rev = head->revision;
        initial_t = head->time;
        inst.boundary.revision = core::FormatRevisionU64(head->revision);
        sw.runtime_scope = ctx.scope;
        sw.runtime_scope.world = world_res;
        sw.runtime_scope.instance = inst_res;
        sw.runtime_scope.branch = branch_res;
    }
    sw.last_instance = inst;
    sw.revision = initial_world_rev;
    sw.world_time = initial_t;
    const core::CommonResourceRef dec_ref{authority_, "adoption_decision", "J-" + op_ref.id};
    (void)ops_.RecordAdoptionDecision(op_ref, dec_ref);
    worlds_.emplace(world_res, std::move(sw));
    operation_instances_.insert_or_assign(op_ref, world_res);

    const core::CommonTypedValue data{SchemaRefFor("InstanceResult"), inst.ToValue()};
    const auto persistence = SaveBoundaryStatusLocked();

    std::vector<core::CommonPersistenceReceipt> p_receipts{
        core::CommonPersistenceReceipt{
            inst.boundary, prof_entry.profile.storage_profiles.front(),
            directory_.empty() ? core::PersistenceLevel::MEMORY : core::PersistenceLevel::DURABLE,
            persistence,
            core::CommonResourceRef{authority_, "persistence_receipt", "prec-" + op_ref.id}}};
    auto applied = ops_.RecordAdoptionApplied(
        op_ref, dec_ref, {inst.boundary},
        {core::CommonResourceRef{authority_, "world_receipt", "wrec-" + op_ref.id}},
        {rel_ref}, data, std::move(p_receipts));
    return applied;
}

core::CommonToolResult AuthoringWorkbenchService::HandleQueryWorldLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    ) {
    core::CommonSnapshotRef world_snap;
    core::CommonTypedValue query, view;
    if (!core::common_detail::ReadStruct(input, "world", world_snap) ||
        !core::common_detail::ReadStruct(input, "query", query) ||
        !core::common_detail::ReadStruct(input, "view", view)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid query_world input", {});
    }
    const auto auth_dec = auth_.EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            world_snap.resource, principal, "world:query", {world_snap.resource},
            ctx.scope, ctx.purpose, world_snap.resource.id, core::AuthorizationPhase::DELIVER},
        now_timestamp);
    if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        core::CommonToolResult denied;
        denied.error = auth_dec.error;
        return denied;
    }
    const auto wit = worlds_.find(world_snap.resource);
    if (wit == worlds_.end()) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "deliver", "World not found", {world_snap.resource});
    }
    const auto& w = wit->second;
    const auto& rel = releases_.at(w.last_instance.release);
    CommonWorldQueryResult qres;
    qres.boundary = w.last_instance.boundary;
    qres.semantics = rel.semantics;
    qres.world_time = core::CommonTypedValue{
        SchemaRefFor("Identifier"), core::Value{std::to_string(w.world_time)}};
    qres.view = view;
    core::Value::Object state_obj;
    if (w.runtime) {
        if (!MatchesRuntimeScope(w, ctx.scope)) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "deliver",
                "Query scope differs from the runtime instance", {world_snap.resource});
        }
        const auto observation = w.runtime->Query(query.value);
        if (!observation) {
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_RULE_REJECTED, "deliver",
                "World runtime does not provide the requested query", {world_snap.resource});
        }
        qres.boundary.revision = core::FormatRevisionU64(observation->revision);
        qres.world_time.value = core::Value(std::to_string(observation->time));
        state_obj.emplace_back("runtime", observation->data);
    } else {
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"deliver",
            "Select the hosted world instance and branch to read its state",{world_snap.resource});
    }
    state_obj.emplace_back("release", rel.ToValue());
    qres.answer = core::CommonTypedValue{
        SchemaRefFor("TypedValue"), core::common_detail::MakeObject(std::move(state_obj))};
    qres.coverage = core::CommonTypedValue{
        SchemaRefFor("Identifier"), core::Value{"read_only_adopted_boundary"}};
    core::CommonToolResult res;
    res.data = core::CommonTypedValue{SchemaRefFor("WorldQueryResult"), qres.ToValue()};
    return res;
}

core::CommonToolResult AuthoringWorkbenchService::ApplyHostedCheckpoint(
        std::unique_lock<std::mutex>& lock, const core::CommonResourceRef& operation,
        const core::CommonScope& scope, const core::CommonSnapshotRef& target,
        const core::CommonVersionRef& storage, const core::CommonVersionRef* restore,
        const core::CommonVersionRef* execution,const core::CommonPrincipalRef& principal,
        const core::CommonTypedValue* destination) {
    auto level=core::PersistenceLevel::MEMORY;
    core::CommonVersionRef checkpoint;
    core::CommonSnapshotRef boundary;
    auto access = hosted_checkpoint_;
    lock.unlock();
    std::optional<core::CommonServiceError> error;
    try {
        if (storage!=DefaultStorageProfileRef() && storage!=WalStorageProfileRef())
            error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
                "The requested checkpoint storage profile is not available",{target.resource});
        else error=access(principal,scope,target,restore,execution,destination,checkpoint,boundary,level);
    } catch (const std::exception& ex) {
        error = core::CommonServiceError::Make(core::ServiceErrorCode::WL_EXECUTION_FAILED, "execute", ex.what(), {target.resource});
    } catch (...) {
        error = core::CommonServiceError::Make(core::ServiceErrorCode::WL_EXECUTION_FAILED, "execute", "Hosted checkpoint failed", {target.resource});
    }
    lock.lock();
    if (error) {
        core::CommonToolResult failure;
        const auto status = error->code == core::ServiceErrorCode::WL_PERSISTENCE_FAILED || error->code == core::ServiceErrorCode::WL_EXECUTION_FAILED
            ? core::OperationStatus::FAILED : core::OperationStatus::REJECTED;
        (void)ops_.TransitionStatus(operation, status, std::nullopt, *error, std::nullopt, {}, &failure);
        return failure;
    }
    std::vector<core::CommonPersistenceReceipt> receipts{{boundary, storage, level,
        core::PersistenceStatus::CONFIRMED, {authority_, "persistence_receipt", "checkpoint-" + operation.id}}};
    const core::CommonTypedValue result = restore
        ? core::CommonTypedValue{SchemaRefFor("RestoreResult"), CommonRestoreResult{boundary, checkpoint, *execution, storage, receipts}.ToValue()}
        : core::CommonTypedValue{SchemaRefFor("CheckpointResult"), CommonCheckpointResult{checkpoint, boundary, storage, receipts}.ToValue()};
    auto applied = ops_.RecordAdoptionApplied(operation, {authority_, "adoption_decision", "dec-" + operation.id},
        {boundary}, {{authority_, "receipt", "rec-" + operation.id}}, {checkpoint}, result, receipts);
    if (!directory_.empty()) (void)SaveLocked(directory_);
    return applied;
}

core::CommonToolResult AuthoringWorkbenchService::HandleCreateCheckpointLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const AuthoringWorkbenchService::ProfileEntry&,
        std::string_view now_timestamp, std::unique_lock<std::mutex>& lock
    ) {
    core::CommonSnapshotRef world_snap;
    core::CommonTypedValue dest;
    core::CommonVersionRef store_prof;
    if (!core::common_detail::ReadStruct(input, "world", world_snap) ||
        !core::common_detail::ReadStruct(input, "destination", dest) ||
        !core::common_detail::ReadStruct(input, "storage_profile", store_prof)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid create_checkpoint input", {});
    }
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_create_checkpoint", principal, ctx, input, auth_,
        "world:checkpoint", {world_snap.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    auto wit = worlds_.find(world_snap.resource);
    if (wit==worlds_.end() || !wit->second.runtime) {
        if (hosted_checkpoint_)
            return ApplyHostedCheckpoint(lock,op_ref,ctx.scope,world_snap,store_prof,nullptr,nullptr,principal,&dest);
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "execute", "World not found", {world_snap.resource}),
            std::nullopt, {}, &fail);
        return fail;
    }

    auto& w = wit->second;
    std::optional<AuthoringRuntimeSnapshot> native;
    auto boundary = w.last_instance.boundary;
    if (w.runtime) {
        if (MatchesRuntimeScope(w, ctx.scope)) native = w.runtime->Save();
        if (!native || (world_snap.revision != "0" && world_snap.revision != core::FormatRevisionU64(native->revision))) {
            core::CommonToolResult failed;
            (void)ops_.TransitionStatus(op_ref, core::OperationStatus::REJECTED, std::nullopt,
                core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED, "execute",
                    "Checkpoint requires a saved runtime at the requested instance boundary", {world_snap.resource}),
                std::nullopt, {}, &failed);
            return failed;
        }
        boundary.revision = core::FormatRevisionU64(native->revision);
    }
    StoredCheckpoint ck;
    ck.world_ref = world_snap.resource;
    ck.release = w.last_instance.release;
    ck.storage_profile = store_prof;
    ck.revision=native->revision;
    ck.world_time=native->time;
    ck.runtime=std::move(native->data);
    std::string ckpt_cid;
    const bool identified=RuntimeCheckpointContentId(*ck.runtime,ckpt_cid);
    if (!identified) {
        core::CommonToolResult failed;
        (void)ops_.TransitionStatus(op_ref, core::OperationStatus::FAILED, std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_PERSISTENCE_FAILED, "execute",
                "Cannot identify the runtime checkpoint content", {world_snap.resource}), std::nullopt, {}, &failed);
        return failed;
    }
    ++next_ckpt_seq_;
    const core::CommonVersionRef ckpt_ref{
        core::CommonResourceRef{authority_, "checkpoint", "ckpt-" + std::to_string(next_ckpt_seq_)},
        std::to_string(next_ckpt_seq_), ckpt_cid};
    ck.checkpoint_ref = ckpt_ref;
    checkpoints_.emplace(ckpt_ref, std::move(ck));
    w.checkpoints.push_back(ckpt_ref);

    CommonCheckpointResult cpres;
    cpres.checkpoint = ckpt_ref;
    cpres.boundary = boundary;
    cpres.storage_profile = store_prof;
    const auto persistence = SaveBoundaryStatusLocked();
    cpres.persistence = {core::CommonPersistenceReceipt{
        boundary, store_prof,
        directory_.empty() ? core::PersistenceLevel::MEMORY : core::PersistenceLevel::DURABLE,
        persistence,
        core::CommonResourceRef{authority_, "persistence_receipt", "ckptrec-" + op_ref.id}}};

    const core::CommonTypedValue data{SchemaRefFor("CheckpointResult"), cpres.ToValue()};
    auto applied = ops_.RecordAdoptionApplied(
        op_ref, core::CommonResourceRef{authority_, "adoption_decision", "dec-" + op_ref.id},
        {cpres.boundary}, {core::CommonResourceRef{authority_, "receipt", "crec-" + op_ref.id}},
        {ckpt_ref}, data, cpres.persistence);
    return applied;
}

core::CommonToolResult AuthoringWorkbenchService::HandleRestoreCheckpointLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        const AuthoringWorkbenchService::ProfileEntry&,
        std::string_view now_timestamp, std::unique_lock<std::mutex>& lock
    ) {
    core::CommonVersionRef ckpt_ref, exec_ref, store_ref;
    core::CommonSnapshotRef target_snap;
    if (!core::common_detail::ReadStruct(input, "checkpoint", ckpt_ref) ||
        !core::common_detail::ReadStruct(input, "target", target_snap) ||
        !core::common_detail::ReadStruct(input, "execution_profile", exec_ref) ||
        !core::common_detail::ReadStruct(input, "storage_profile", store_ref)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid restore_checkpoint input", {});
    }
    auto accepted = ops_.SubmitOrReplayMutation(
        "worldloom_restore_checkpoint", principal, ctx, input, auth_,
        "world:restore", {target_snap.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)ops_.TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    const auto cit = checkpoints_.find(ckpt_ref);
    auto wit = worlds_.find(target_snap.resource);
    if ((wit==worlds_.end() || !wit->second.runtime) && hosted_checkpoint_)
        return ApplyHostedCheckpoint(lock,op_ref,ctx.scope,target_snap,store_ref,&ckpt_ref,&exec_ref,principal,nullptr);
    if (cit == checkpoints_.end() || wit == worlds_.end()) {
        core::CommonToolResult fail;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide", "Checkpoint or target world not found"),
            std::nullopt, {}, &fail);
        return fail;
    }
    auto& w = wit->second;
    const auto head = w.runtime ? w.runtime->Query(core::Value("status")) : std::nullopt;
    const auto revision = head ? head->revision : w.revision;
    if ((target_snap.revision != core::FormatRevisionU64(revision) && !(w.runtime && target_snap.revision == "0")) ||
        (w.runtime && (!head || !MatchesRuntimeScope(w, ctx.scope)))) {
        core::CommonToolResult conflict;
        (void)ops_.TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide",
                "Target world revision mismatch for restore", {target_snap.resource}),
            std::nullopt, {}, &conflict);
        return conflict;
    }

    const auto& checkpoint = cit->second;
    if (checkpoint.world_ref != w.last_instance.world || checkpoint.release != w.last_instance.release ||
        revision == (std::numeric_limits<std::uint64_t>::max)()) {
        core::CommonToolResult failed;
        (void)ops_.TransitionStatus(op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED, "decide",
                "Checkpoint owner, release or target revision is incompatible with restore", {target_snap.resource}),
            std::nullopt, {}, &failed);
        return failed;
    }
    {
        const auto* definition = RuntimeDefinition(releases_.at(w.last_instance.release).dependencies);
        auto target = w.last_instance;
        std::string error;
        std::unique_ptr<AuthoringWorldRuntime> restored;
        if (w.runtime && checkpoint.runtime && definition) {
            target.boundary.revision = core::FormatRevisionU64(revision + 1);
            restored = MakeRuntime(target, *definition, &*checkpoint.runtime, error);
        }
        const auto restored_head = restored ? restored->Query(core::Value("status")) : std::nullopt;
        if (!restored_head) {
            core::CommonToolResult failed;
            (void)ops_.TransitionStatus(op_ref, core::OperationStatus::REJECTED, std::nullopt,
                core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED, "decide",
                    error.empty() ? "Checkpoint does not belong to this runtime instance" : error, {target.world}),
                std::nullopt, {}, &failed);
            return failed;
        }
        w.runtime = std::move(restored);
        w.world_time = restored_head->time;
        w.revision = restored_head->revision;
    }
    w.last_instance.boundary.revision = core::FormatRevisionU64(w.revision);

    CommonRestoreResult rres;
    rres.target = w.last_instance.boundary;
    rres.checkpoint = ckpt_ref;
    rres.execution_profile = exec_ref;
    rres.storage_profile = store_ref;
    const auto persistence = SaveBoundaryStatusLocked();
    rres.persistence = {core::CommonPersistenceReceipt{
        rres.target, store_ref,
        directory_.empty() ? core::PersistenceLevel::MEMORY : core::PersistenceLevel::DURABLE,
        persistence,
        core::CommonResourceRef{authority_, "persistence_receipt", "rstrec-" + op_ref.id}}};

    const core::CommonTypedValue data{SchemaRefFor("RestoreResult"), rres.ToValue()};
    auto applied = ops_.RecordAdoptionApplied(
        op_ref, core::CommonResourceRef{authority_, "adoption_decision", "dec-" + op_ref.id},
        {rres.target}, {core::CommonResourceRef{authority_, "receipt", "rrec-" + op_ref.id}},
        {ckpt_ref}, data, rres.persistence);
    return applied;
}

core::CommonToolResult AuthoringWorkbenchService::HandleGetOperationLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    ) {
    core::CommonOperationLookup lookup;
    if (!core::common_detail::ReadStruct(input, "lookup", lookup)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid get_operation lookup", {});
    }
    return ops_.GetOperation(lookup, principal, auth_, now_timestamp,&ctx.scope);
}

std::optional<core::Value> AuthoringWorkbenchService::SaveStateToValueLocked() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "authority", core::Value{authority_});
    core::common_detail::PutField(e, "catalog_revision", core::Value{core::FormatRevisionU64(catalog_revision_)});
    core::common_detail::PutField(e, "next_cand_seq", core::Value{core::FormatRevisionU64(next_candidate_seq_)});
    core::common_detail::PutField(e, "next_def_seq", core::Value{core::FormatRevisionU64(next_def_seq_)});
    core::common_detail::PutField(e, "next_draft_seq", core::Value{core::FormatRevisionU64(next_draft_seq_)});
    core::common_detail::PutField(e, "next_val_seq", core::Value{core::FormatRevisionU64(next_val_seq_)});
    core::common_detail::PutField(e, "next_prev_seq", core::Value{core::FormatRevisionU64(next_preview_seq_)});
    core::common_detail::PutField(e, "next_rel_seq", core::Value{core::FormatRevisionU64(next_release_seq_)});
    core::common_detail::PutField(e, "next_world_seq", core::Value{core::FormatRevisionU64(next_world_seq_)});
    core::common_detail::PutField(e, "next_ckpt_seq", core::Value{core::FormatRevisionU64(next_ckpt_seq_)});

    core::common_detail::PutField(e, "auth", auth_.ToValue());

    core::Value::Array candidates, validations, previews, operation_instances;
    for (const auto& [_, item] : candidates_) candidates.push_back(item.compiled.ToValue());
    for (const auto& [_, item] : validations_) validations.push_back(item.ToValue());
    for (const auto& [_, item] : previews_) previews.push_back(item.ToValue());
    for (const auto& [operation, world] : operation_instances_) {
        operation_instances.emplace_back(core::Value::Object{{"operation", operation.ToValue()}, {"world", world.ToValue()}});
    }
    core::common_detail::PutField(e, "candidates", core::Value(std::move(candidates)));
    core::common_detail::PutField(e, "validations", core::Value(std::move(validations)));
    core::common_detail::PutField(e, "previews", core::Value(std::move(previews)));
    core::common_detail::PutField(e, "operation_instances", core::Value(std::move(operation_instances)));

    std::vector<CommonDefinitionRecord> def_vec;
    for (const auto& [ref, sd] : definitions_) { (void)ref; def_vec.push_back(sd.record); }
    core::common_detail::PutField(e, "definitions", core::common_detail::ToValueArray(def_vec));

    core::Value::Array dr_arr;
    for (const auto& [res, sd] : drafts_) {
        core::Value::Object o;
        core::common_detail::PutField(o, "resource", res.ToValue());
        core::common_detail::PutField(o, "latest_revision", core::Value{core::FormatRevisionU64(sd.latest_revision)});
        std::vector<CommonDraftRecord> revs;
        for (const auto& [rn, dr] : sd.revisions) { (void)rn; revs.push_back(dr); }
        core::common_detail::PutField(o, "revisions", core::common_detail::ToValueArray(revs));
        if (sd.origin) core::common_detail::PutField(o,"origin",sd.origin->ToValue());
        dr_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }
    core::common_detail::PutField(e, "drafts", core::Value{std::move(dr_arr)});

    std::vector<CommonWorldReleaseRecord> rel_vec;
    for (const auto& [ref, rel] : releases_) { (void)ref; rel_vec.push_back(rel); }
    core::common_detail::PutField(e, "releases", core::common_detail::ToValueArray(rel_vec));

    core::Value::Array w_arr;
    for (const auto& [ref, sw] : worlds_) {
        core::Value::Object o;
        auto instance = sw.last_instance;
        auto revision = sw.revision;
        auto time = sw.world_time;
        if (sw.runtime) {
            auto saved = sw.runtime->Save();
            if (!saved) return std::nullopt;
            revision = saved->revision;
            time = saved->time;
            instance.boundary.revision = core::FormatRevisionU64(revision);
            core::common_detail::PutField(o, "runtime", std::move(saved->data));
            core::common_detail::PutField(o, "runtime_scope", sw.runtime_scope.ToValue());
        }
        core::common_detail::PutField(o, "world", ref.ToValue());
        core::common_detail::PutField(o, "instance", instance.ToValue());
        core::common_detail::PutField(o, "revision", core::Value{core::FormatRevisionU64(revision)});
        core::common_detail::PutField(o, "world_time", core::Value{std::to_string(time)});
        w_arr.push_back(core::common_detail::MakeObject(std::move(o)));
    }
    core::common_detail::PutField(e, "worlds", core::Value{std::move(w_arr)});
    core::Value::Array runtime_checkpoints;
    for (const auto& [reference, checkpoint] : checkpoints_) {
        if (checkpoint.runtime) {
            runtime_checkpoints.emplace_back(core::Value::Object{
                {"reference", reference.ToValue()}, {"world", checkpoint.world_ref.ToValue()},
                {"revision", core::Value(core::FormatRevisionU64(checkpoint.revision))},
                {"time", core::Value(std::to_string(checkpoint.world_time))},
                {"release", checkpoint.release.ToValue()}, {"storage_profile", checkpoint.storage_profile.ToValue()},
                {"runtime", *checkpoint.runtime}});
            continue;
        }
        return std::nullopt;
    }
    if (!runtime_checkpoints.empty()) {
        core::common_detail::PutField(e, "runtime_checkpoints", core::Value(std::move(runtime_checkpoints)));
    }
    return core::common_detail::MakeObject(std::move(e));
}

bool AuthoringWorkbenchService::LoadStateFromValueLocked(const core::Value& v) {
    std::string auth_name;
    std::uint64_t cat_rev = 0;
    const core::Value* auth_v = core::Member(v, "auth");
    std::vector<CommonDefinitionRecord> def_vec;
    std::vector<CommonWorldReleaseRecord> rel_vec;
    const core::Value* dr_val = core::Member(v, "drafts");
    const core::Value* w_val = core::Member(v, "worlds");
    const auto* dr_arr = dr_val ? std::get_if<core::Value::Array>(&dr_val->data) : nullptr;
    const auto* w_arr = w_val ? std::get_if<core::Value::Array>(&w_val->data) : nullptr;
    if (!core::common_detail::ReadString(v, "authority", auth_name) ||
        !core::op_detail::ReadU64String(v, "catalog_revision", cat_rev) ||
        !core::op_detail::ReadU64String(v, "next_cand_seq", next_candidate_seq_) ||
        !core::op_detail::ReadU64String(v, "next_def_seq", next_def_seq_) ||
        !core::op_detail::ReadU64String(v, "next_draft_seq", next_draft_seq_) ||
        !core::op_detail::ReadU64String(v, "next_val_seq", next_val_seq_) ||
        !core::op_detail::ReadU64String(v, "next_prev_seq", next_preview_seq_) ||
        !core::op_detail::ReadU64String(v, "next_rel_seq", next_release_seq_) ||
        !core::op_detail::ReadU64String(v, "next_world_seq", next_world_seq_) ||
        !core::op_detail::ReadU64String(v, "next_ckpt_seq", next_ckpt_seq_) ||
        auth_v == nullptr ||
        !core::AuthorizationService::FromValue(*auth_v, auth_) ||
        !core::common_detail::ReadArray(v, "definitions", def_vec) ||
        !core::common_detail::ReadArray(v, "releases", rel_vec) ||
        dr_arr == nullptr || w_arr == nullptr) {
        return false;
    }
    authority_ = std::move(auth_name);
    catalog_revision_ = cat_rev;
    if (core::Member(v, "candidates")) {
        std::vector<CommonCompiledDefinition> records;
        if (!core::common_detail::ReadArray(v, "candidates", records)) return false;
        for (auto& candidate : records) {
            std::vector<std::uint8_t> bytes;
            std::string cid;
            const auto body = candidate.body.ToValue();
            if (core::EncodeValue(body, bytes) != core::ValueError::NONE ||
                !ComputeCommonDefinitionContentId(candidate.body, cid) || candidate.content_id != cid) return false;
            const auto ref = candidate.candidate;
            if (!candidates_.emplace(ref, StoredCompiledCandidate{std::move(candidate),std::move(bytes)}).second) return false;
        }
    }
    auto load_reports = [&v](const char* name, auto& target) {
        if (!core::Member(v, name)) return true;
        std::vector<typename std::decay_t<decltype(target)>::mapped_type> records;
        if (!core::common_detail::ReadArray(v, name, records)) return false;
        for (auto& record : records) {
            const auto ref = record.reference;
            if (!target.emplace(ref, std::move(record)).second) return false;
        }
        return true;
    };
    if (!load_reports("validations", validations_) || !load_reports("previews", previews_)) return false;
    definitions_.clear();
    definitions_by_content_id_.clear();
    for (auto& d : def_vec) {
        std::vector<std::uint8_t> can_bytes;
        std::string content_id;
        const auto body = d.body.ToValue();
        if (core::EncodeValue(body, can_bytes) != core::ValueError::NONE ||
            !ComputeCommonDefinitionContentId(d.body, content_id) || content_id != d.reference.content_id) return false;
        const auto reference = d.reference;
        if (!definitions_by_content_id_.emplace(reference.content_id, reference).second ||
            !definitions_.emplace(reference, StoredDefinition{std::move(d), std::move(can_bytes)}).second) return false;
    }
    drafts_.clear();
    for (const auto& item : *dr_arr) {
        core::CommonResourceRef r;
        std::uint64_t lr = 0;
        std::vector<CommonDraftRecord> revs;
        if (!core::common_detail::ReadStruct(item, "resource", r) ||
            !core::op_detail::ReadU64String(item, "latest_revision", lr) ||
            !core::common_detail::ReadArray(item, "revisions", revs)) return false;
        StoredDraft sd;
        sd.latest_revision = lr;
        if (!core::common_detail::ReadOptStruct(item,"origin",sd.origin)) return false;
        for (auto& dr : revs) {
            std::uint64_t rn = 0;
            if (!core::ParseRevisionU64(dr.draft.revision, rn)) return false;
            sd.revisions.emplace(rn, std::move(dr));
        }
        drafts_.emplace(std::move(r), std::move(sd));
    }
    releases_.clear();
    for (auto& rel : rel_vec) releases_.emplace(rel.reference, std::move(rel));

    worlds_.clear();
    for (const auto& item : *w_arr) {
        core::CommonResourceRef wref;
        CommonInstanceResult inst;
        std::uint64_t rev{};
        std::string wt;
        if (!core::common_detail::ReadStruct(item,"world",wref) || !core::common_detail::ReadStruct(item,"instance",inst) ||
            !core::op_detail::ReadU64String(item,"revision",rev) || !core::common_detail::ReadString(item,"world_time",wt))
            return false;
        StoredWorld sw;
        sw.last_instance = std::move(inst);
        sw.revision = rev;
        if (!ParseSignedI64(wt, sw.world_time)) return false;
        if (const auto* saved = core::Member(item, "runtime")) {
            const auto release = releases_.find(sw.last_instance.release);
            const auto* definition = release == releases_.end() ? nullptr : RuntimeDefinition(release->second.dependencies);
            if (!definition || !core::common_detail::ReadStruct(item, "runtime_scope", sw.runtime_scope) ||
                sw.runtime_scope.world != wref || sw.last_instance.world != wref ||
                sw.runtime_scope.instance != sw.last_instance.instance ||
                sw.runtime_scope.branch != sw.last_instance.branch || sw.last_instance.boundary.resource != wref ||
                sw.last_instance.boundary.revision != core::FormatRevisionU64(rev)) return false;
            std::string error;
            sw.runtime = MakeRuntime(sw.last_instance, *definition, saved, error);
            const auto head = sw.runtime ? sw.runtime->Query(core::Value("status")) : std::nullopt;
            if (!head || head->revision != rev || head->time != sw.world_time) return false;
        } else {
            const auto release = releases_.find(sw.last_instance.release);
            if (release != releases_.end() && RequiresRuntime(release->second.dependencies)) return false;
        }
        if (!worlds_.emplace(std::move(wref), std::move(sw)).second) return false;
    }
    if (const auto* mappings = core::Member(v, "operation_instances")) {
        const auto* rows = std::get_if<core::Value::Array>(&mappings->data);
        if (!rows) return false;
        for (const auto& row : *rows) {
            core::CommonResourceRef operation, world;
            if (!core::common_detail::ReadStruct(row, "operation", operation) ||
                !core::common_detail::ReadStruct(row, "world", world) || !worlds_.contains(world) ||
                !operation_instances_.emplace(operation, world).second) return false;
        }
    }
    checkpoints_.clear();
    if (const auto* saved = core::Member(v, "runtime_checkpoints")) {
        const auto* items = std::get_if<core::Value::Array>(&saved->data);
        if (!items) return false;
        for (const auto& item : *items) {
            StoredCheckpoint checkpoint;
            std::string time, content_id;
            const auto* native = core::Member(item, "runtime");
            if (!native || !core::common_detail::ReadStruct(item, "reference", checkpoint.checkpoint_ref) ||
                !core::common_detail::ReadStruct(item, "world", checkpoint.world_ref) ||
                !core::common_detail::ReadStruct(item, "release", checkpoint.release) ||
                !core::common_detail::ReadStruct(item, "storage_profile", checkpoint.storage_profile) ||
                !core::op_detail::ReadU64String(item, "revision", checkpoint.revision) ||
                !core::common_detail::ReadString(item, "time", time) || !ParseSignedI64(time, checkpoint.world_time) ||
                !RuntimeCheckpointContentId(*native, content_id) || content_id != checkpoint.checkpoint_ref.content_id) return false;
            auto world = worlds_.find(checkpoint.world_ref);
            if (world == worlds_.end() || !world->second.runtime || world->second.last_instance.release != checkpoint.release) {
                return false;
            }
            checkpoint.runtime = *native;
            world->second.checkpoints.push_back(checkpoint.checkpoint_ref);
            const auto reference = checkpoint.checkpoint_ref;
            if (!checkpoints_.emplace(reference, std::move(checkpoint)).second) return false;
        }
    }
    return true;
}

core::PersistenceStatus AuthoringWorkbenchService::SaveBoundaryStatusLocked() {
    if (std::exchange(simulate_next_persist_failure_, false)) return core::PersistenceStatus::FAILED;
    return directory_.empty() || SaveLocked(directory_) ? core::PersistenceStatus::CONFIRMED : core::PersistenceStatus::FAILED;
}

bool AuthoringWorkbenchService::SaveLocked(const std::string& dir) const {
    if (!core::IsValidPathString(dir)) return false;
    const std::string wb_path = (::worldloom::core::PlatformPath(dir) / "workbench.json").string();
    const auto state = SaveStateToValueLocked();
    return state && core::op_detail::WriteJsonFileAtomically(wb_path, *state) &&
           ops_.SaveToDirectory((::worldloom::core::PlatformPath(dir) / "ops").string()) &&
           policies_.SaveToDirectory((::worldloom::core::PlatformPath(dir) / "policies").string());
}

core::Value CommonToolBinding::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "name", core::Value{name});
    core::common_detail::PutField(e, "input_schema", input_schema.ToValue());
    core::common_detail::PutField(e, "output_schema", output_schema.ToValue());
    core::common_detail::PutField(e, "completion_scope", core::Value{completion_scope});
    core::common_detail::PutField(e, "required_checks", core::common_detail::ToValueArray(required_checks));
    core::common_detail::PutField(e, "persistence", core::Value{persistence});
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonToolBinding::FromValue(const core::Value& v, CommonToolBinding& out) {
    CommonToolBinding c;
    if (!core::common_detail::ReadString(v, "name", c.name) ||
        !core::common_detail::ReadStruct(v, "input_schema", c.input_schema) ||
        !core::common_detail::ReadStruct(v, "output_schema", c.output_schema) ||
        !core::common_detail::ReadString(v, "completion_scope", c.completion_scope) ||
        !core::common_detail::ReadArray(v, "required_checks", c.required_checks) ||
        !core::common_detail::ReadString(v, "persistence", c.persistence)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonServiceProfile::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "reference", reference.ToValue());
    core::common_detail::PutField(e, "contract_version", core::Value{contract_version});
    core::common_detail::PutField(e, "capabilities", core::common_detail::ToValueArray(capabilities));
    core::common_detail::PutField(e, "semantics", core::common_detail::ToValueArray(semantics));
    core::common_detail::PutField(e, "execution_profiles", core::common_detail::ToValueArray(execution_profiles));
    core::common_detail::PutField(e, "storage_profiles", core::common_detail::ToValueArray(storage_profiles));
    core::common_detail::PutField(e, "authorization_binding", authorization_binding.ToValue());
    core::common_detail::PutField(e, "limits", limits.ToValue());
    core::common_detail::PutField(e, "evidence", core::common_detail::ToValueArray(evidence));
    core::common_detail::PutField(e, "tools", core::common_detail::ToValueArray(tools));
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonServiceProfile::FromValue(const core::Value& v, CommonServiceProfile& out) {
    CommonServiceProfile c;
    if (!core::common_detail::ReadStruct(v, "reference", c.reference) ||
        !core::common_detail::ReadString(v, "contract_version", c.contract_version) ||
        c.contract_version != "1" ||
        !core::common_detail::ReadArray(v, "capabilities", c.capabilities) ||
        !core::common_detail::ReadArray(v, "semantics", c.semantics) ||
        !core::common_detail::ReadArray(v, "execution_profiles", c.execution_profiles) ||
        !core::common_detail::ReadArray(v, "storage_profiles", c.storage_profiles) ||
        !core::common_detail::ReadStruct(v, "authorization_binding", c.authorization_binding) ||
        !core::common_detail::ReadStruct(v, "limits", c.limits) ||
        !core::common_detail::ReadArray(v, "evidence", c.evidence) ||
        !core::common_detail::ReadArray(v, "tools", c.tools)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonCapabilityDescriptor::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "reference", reference.ToValue());
    core::common_detail::PutField(e, "input_schema", input_schema.ToValue());
    core::common_detail::PutField(e, "output_schema", output_schema.ToValue());
    core::common_detail::PutField(e, "error_schema", error_schema.ToValue());
    if (state_schema) core::common_detail::PutField(e, "state_schema", state_schema->ToValue());
    core::common_detail::PutField(e, "dependencies", core::common_detail::ToValueArray(dependencies));
    core::common_detail::PutField(e, "execution", execution.ToValue());
    core::common_detail::PutField(e, "combination", combination.ToValue());
    core::common_detail::PutField(e, "retention", retention.ToValue());
    core::common_detail::PutField(e, "validation", validation.ToValue());
    core::common_detail::PutField(e, "availability", core::Value{availability});
    core::common_detail::PutField(e, "compatible_profiles", core::common_detail::ToValueArray(compatible_profiles));
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonCapabilityDescriptor::FromValue(const core::Value& v, CommonCapabilityDescriptor& out) {
    CommonCapabilityDescriptor c;
    if (!core::common_detail::ReadStruct(v, "reference", c.reference) ||
        !core::common_detail::ReadStruct(v, "input_schema", c.input_schema) ||
        !core::common_detail::ReadStruct(v, "output_schema", c.output_schema) ||
        !core::common_detail::ReadStruct(v, "error_schema", c.error_schema) ||
        !core::common_detail::ReadOptStruct(v, "state_schema", c.state_schema) ||
        !core::common_detail::ReadArray(v, "dependencies", c.dependencies) ||
        !core::common_detail::ReadStruct(v, "execution", c.execution) ||
        !core::common_detail::ReadStruct(v, "combination", c.combination) ||
        !core::common_detail::ReadStruct(v, "retention", c.retention) ||
        !core::common_detail::ReadStruct(v, "validation", c.validation) ||
        !core::common_detail::ReadString(v, "availability", c.availability) ||
        !core::common_detail::ReadArray(v, "compatible_profiles", c.compatible_profiles)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonCapabilityPage::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "catalog", catalog.ToValue());
    core::common_detail::PutField(e, "entries", core::common_detail::ToValueArray(entries));
    core::common_detail::PutField(e, "complete", core::Value{complete});
    if (!complete && next_cursor) core::common_detail::PutField(e, "next_cursor", core::Value{*next_cursor});
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonCapabilityPage::FromValue(const core::Value& v, CommonCapabilityPage& out) {
    CommonCapabilityPage c;
    if (!core::common_detail::ReadStruct(v, "catalog", c.catalog) ||
        !core::common_detail::ReadArray(v, "entries", c.entries) ||
        !core::common_detail::ReadBool(v, "complete", c.complete) ||
        !core::common_detail::ReadOptString(v, "next_cursor", c.next_cursor)) {
        return false;
    }
    if (!c.complete && !c.next_cursor) return false;
    out = std::move(c);
    return true;
}

core::Value CommonDefinitionBody::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "content", content.ToValue());
    core::common_detail::PutField(e, "semantics", semantics.ToValue());
    core::common_detail::PutField(e, "dependencies", core::common_detail::ToValueArray(dependencies));
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonDefinitionBody::FromValue(const core::Value& v, CommonDefinitionBody& out) {
    CommonDefinitionBody c;
    if (!core::common_detail::ReadStruct(v, "content", c.content) ||
        !core::common_detail::ReadStruct(v, "semantics", c.semantics) ||
        !core::common_detail::ReadArray(v, "dependencies", c.dependencies)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonCompiledDefinition::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "candidate", candidate.ToValue());
    core::common_detail::PutField(e, "body", body.ToValue());
    core::common_detail::PutField(e, "canonicalization", core::Value{canonicalization});
    core::common_detail::PutField(e, "content_id", core::Value{content_id});
    core::common_detail::PutField(e, "evidence", core::common_detail::ToValueArray(evidence));
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonCompiledDefinition::FromValue(const core::Value& v, CommonCompiledDefinition& out) {
    CommonCompiledDefinition c;
    if (!core::common_detail::ReadStruct(v, "candidate", c.candidate) ||
        !core::common_detail::ReadStruct(v, "body", c.body) ||
        !core::common_detail::ReadString(v, "canonicalization", c.canonicalization) ||
        c.canonicalization != "worldloom.value/1" ||
        !core::common_detail::ReadString(v, "content_id", c.content_id) ||
        !core::common_detail::ReadArray(v, "evidence", c.evidence)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonDefinitionRecord::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "reference", reference.ToValue());
    core::common_detail::PutField(e, "body", body.ToValue());
    core::common_detail::PutField(e, "canonicalization", core::Value{canonicalization});
    core::common_detail::PutField(e, "source_operation", source_operation.ToValue());
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonDefinitionRecord::FromValue(const core::Value& v, CommonDefinitionRecord& out) {
    CommonDefinitionRecord c;
    if (!core::common_detail::ReadStruct(v, "reference", c.reference) ||
        !core::common_detail::ReadStruct(v, "body", c.body) ||
        !core::common_detail::ReadString(v, "canonicalization", c.canonicalization) ||
        c.canonicalization != "worldloom.value/1" ||
        !core::common_detail::ReadStruct(v, "source_operation", c.source_operation)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonDraftRecord::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "draft", draft.ToValue());
    core::common_detail::PutField(e, "content", content.ToValue());
    core::common_detail::PutField(e, "semantics", semantics.ToValue());
    core::common_detail::PutField(e, "catalog", catalog.ToValue());
    core::common_detail::PutField(e, "dependencies", core::common_detail::ToValueArray(dependencies));
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonDraftRecord::FromValue(const core::Value& v, CommonDraftRecord& out) {
    CommonDraftRecord c;
    if (!core::common_detail::ReadStruct(v, "draft", c.draft) ||
        !core::common_detail::ReadStruct(v, "content", c.content) ||
        !core::common_detail::ReadStruct(v, "semantics", c.semantics) ||
        !core::common_detail::ReadStruct(v, "catalog", c.catalog) ||
        !core::common_detail::ReadArray(v, "dependencies", c.dependencies)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonDraftEditResult::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "draft", draft.ToValue());
    core::common_detail::PutField(e, "changes", core::common_detail::ToValueArray(changes));
    core::common_detail::PutField(e, "diagnostics", core::common_detail::ToValueArray(diagnostics));
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonDraftEditResult::FromValue(const core::Value& v, CommonDraftEditResult& out) {
    CommonDraftEditResult c;
    if (!core::common_detail::ReadStruct(v, "draft", c.draft) ||
        !core::common_detail::ReadArray(v, "changes", c.changes) ||
        !core::common_detail::ReadArray(v, "diagnostics", c.diagnostics)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonValidationReport::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "reference", reference.ToValue());
    core::common_detail::PutField(e, "draft", draft.ToValue());
    core::common_detail::PutField(e, "catalog", catalog.ToValue());
    core::common_detail::PutField(e, "semantics", semantics.ToValue());
    core::common_detail::PutField(e, "execution_profile", execution_profile.ToValue());
    core::common_detail::PutField(e, "outcome", core::Value{outcome});
    core::common_detail::PutField(e, "checks", core::common_detail::ToValueArray(checks));
    core::common_detail::PutField(e, "diagnostics", core::common_detail::ToValueArray(diagnostics));
    core::common_detail::PutField(e, "bindings", core::common_detail::ToValueArray(bindings));
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonValidationReport::FromValue(const core::Value& v, CommonValidationReport& out) {
    CommonValidationReport c;
    if (!core::common_detail::ReadStruct(v, "reference", c.reference) ||
        !core::common_detail::ReadStruct(v, "draft", c.draft) ||
        !core::common_detail::ReadStruct(v, "catalog", c.catalog) ||
        !core::common_detail::ReadStruct(v, "semantics", c.semantics) ||
        !core::common_detail::ReadStruct(v, "execution_profile", c.execution_profile) ||
        !core::common_detail::ReadString(v, "outcome", c.outcome) ||
        !core::common_detail::ReadArray(v, "checks", c.checks) ||
        !core::common_detail::ReadArray(v, "diagnostics", c.diagnostics) ||
        !core::common_detail::ReadArray(v, "bindings", c.bindings)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonPreviewResult::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "reference", reference.ToValue());
    core::common_detail::PutField(e, "draft", draft.ToValue());
    core::common_detail::PutField(e, "validation", validation.ToValue());
    core::common_detail::PutField(e, "execution_profile", execution_profile.ToValue());
    core::common_detail::PutField(e, "boundary", boundary.ToValue());
    core::common_detail::PutField(e, "recipe", recipe.ToValue());
    core::common_detail::PutField(e, "inputs", core::common_detail::ToValueArray(inputs));
    core::common_detail::PutField(e, "queries", core::common_detail::ToValueArray(queries));
    core::common_detail::PutField(e, "results", core::common_detail::ToValueArray(results));
    core::common_detail::PutField(e, "sources", core::common_detail::ToValueArray(sources));
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonPreviewResult::FromValue(const core::Value& v, CommonPreviewResult& out) {
    CommonPreviewResult c;
    if (!core::common_detail::ReadStruct(v, "reference", c.reference) ||
        !core::common_detail::ReadStruct(v, "draft", c.draft) ||
        !core::common_detail::ReadStruct(v, "validation", c.validation) ||
        !core::common_detail::ReadStruct(v, "execution_profile", c.execution_profile) ||
        !core::common_detail::ReadStruct(v, "boundary", c.boundary) ||
        !core::common_detail::ReadStruct(v, "recipe", c.recipe) ||
        !core::common_detail::ReadArray(v, "inputs", c.inputs) ||
        !core::common_detail::ReadArray(v, "queries", c.queries) ||
        !core::common_detail::ReadArray(v, "results", c.results) ||
        !core::common_detail::ReadArray(v, "sources", c.sources)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonWorldReleaseRecord::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "reference", reference.ToValue());
    core::common_detail::PutField(e, "draft", draft.ToValue());
    core::common_detail::PutField(e, "definitions", core::common_detail::ToValueArray(definitions));
    core::common_detail::PutField(e, "semantics", semantics.ToValue());
    core::common_detail::PutField(e, "dependencies", core::common_detail::ToValueArray(dependencies));
    core::common_detail::PutField(e, "validation", validation.ToValue());
    core::common_detail::PutField(e, "preview", preview.ToValue());
    core::common_detail::PutField(e, "policies", core::common_detail::ToValueArray(policies));
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonWorldReleaseRecord::FromValue(const core::Value& v, CommonWorldReleaseRecord& out) {
    CommonWorldReleaseRecord c;
    if (!core::common_detail::ReadStruct(v, "reference", c.reference) ||
        !core::common_detail::ReadStruct(v, "draft", c.draft) ||
        !core::common_detail::ReadArray(v, "definitions", c.definitions) ||
        !core::common_detail::ReadStruct(v, "semantics", c.semantics) ||
        !core::common_detail::ReadArray(v, "dependencies", c.dependencies) ||
        !core::common_detail::ReadStruct(v, "validation", c.validation) ||
        !core::common_detail::ReadStruct(v, "preview", c.preview) ||
        !core::common_detail::ReadArray(v, "policies", c.policies)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonInstanceResult::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "world", world.ToValue());
    core::common_detail::PutField(e, "instance", instance.ToValue());
    core::common_detail::PutField(e, "branch", branch.ToValue());
    core::common_detail::PutField(e, "release", release.ToValue());
    core::common_detail::PutField(e, "boundary", boundary.ToValue());
    core::common_detail::PutField(e, "execution_profile", execution_profile.ToValue());
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonInstanceResult::FromValue(const core::Value& v, CommonInstanceResult& out) {
    CommonInstanceResult c;
    if (!core::common_detail::ReadStruct(v, "world", c.world) ||
        !core::common_detail::ReadStruct(v, "instance", c.instance) ||
        !core::common_detail::ReadStruct(v, "branch", c.branch) ||
        !core::common_detail::ReadStruct(v, "release", c.release) ||
        !core::common_detail::ReadStruct(v, "boundary", c.boundary) ||
        !core::common_detail::ReadStruct(v, "execution_profile", c.execution_profile)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonWorldQueryResult::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "boundary", boundary.ToValue());
    core::common_detail::PutField(e, "semantics", semantics.ToValue());
    core::common_detail::PutField(e, "world_time", world_time.ToValue());
    core::common_detail::PutField(e, "view", view.ToValue());
    core::common_detail::PutField(e, "answer", answer.ToValue());
    core::common_detail::PutField(e, "coverage", coverage.ToValue());
    if (next_cursor) core::common_detail::PutField(e, "next_cursor", core::Value{*next_cursor});
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonWorldQueryResult::FromValue(const core::Value& v, CommonWorldQueryResult& out) {
    CommonWorldQueryResult c;
    if (!core::common_detail::ReadStruct(v, "boundary", c.boundary) ||
        !core::common_detail::ReadStruct(v, "semantics", c.semantics) ||
        !core::common_detail::ReadStruct(v, "world_time", c.world_time) ||
        !core::common_detail::ReadStruct(v, "view", c.view) ||
        !core::common_detail::ReadStruct(v, "answer", c.answer) ||
        !core::common_detail::ReadStruct(v, "coverage", c.coverage) ||
        !core::common_detail::ReadOptString(v, "next_cursor", c.next_cursor)) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonCheckpointResult::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "checkpoint", checkpoint.ToValue());
    core::common_detail::PutField(e, "boundary", boundary.ToValue());
    core::common_detail::PutField(e, "storage_profile", storage_profile.ToValue());
    core::common_detail::PutField(e, "persistence", core::common_detail::ToValueArray(persistence));
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonCheckpointResult::FromValue(const core::Value& v, CommonCheckpointResult& out) {
    CommonCheckpointResult c;
    if (!core::common_detail::ReadStruct(v, "checkpoint", c.checkpoint) ||
        !core::common_detail::ReadStruct(v, "boundary", c.boundary) ||
        !core::common_detail::ReadStruct(v, "storage_profile", c.storage_profile) ||
        !core::common_detail::ReadArray(v, "persistence", c.persistence) ||
        c.persistence.empty()) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value CommonRestoreResult::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "target", target.ToValue());
    core::common_detail::PutField(e, "checkpoint", checkpoint.ToValue());
    core::common_detail::PutField(e, "execution_profile", execution_profile.ToValue());
    core::common_detail::PutField(e, "storage_profile", storage_profile.ToValue());
    core::common_detail::PutField(e, "persistence", core::common_detail::ToValueArray(persistence));
    return core::common_detail::MakeObject(std::move(e));
}

bool CommonRestoreResult::FromValue(const core::Value& v, CommonRestoreResult& out) {
    CommonRestoreResult c;
    if (!core::common_detail::ReadStruct(v, "target", c.target) ||
        !core::common_detail::ReadStruct(v, "checkpoint", c.checkpoint) ||
        !core::common_detail::ReadStruct(v, "execution_profile", c.execution_profile) ||
        !core::common_detail::ReadStruct(v, "storage_profile", c.storage_profile) ||
        !core::common_detail::ReadArray(v, "persistence", c.persistence) ||
        c.persistence.empty()) {
        return false;
    }
    out = std::move(c);
    return true;
}

core::Value AuthoringWorkbenchService::InspectWorkbenchState() const {
    std::lock_guard<std::mutex> lock(mutex_);
    core::Value::Object out;
    core::common_detail::PutField(out, "authority", core::Value{authority_});
    core::common_detail::PutField(out, "catalog_ref", catalog_ref_.ToValue());
    core::common_detail::PutField(out, "catalog_revision", core::Value{core::FormatRevisionU64(catalog_revision_)});

    core::Value::Array defs_arr;
    defs_arr.reserve(definitions_.size());
    for (const auto& [_, sd] : definitions_) {
        defs_arr.push_back(sd.record.ToValue());
    }
    core::common_detail::PutField(out, "definitions", core::Value{std::move(defs_arr)});

    core::Value::Array drafts_arr;
    drafts_arr.reserve(drafts_.size());
    for (const auto& [_, sd] : drafts_) {
        if (sd.revisions.empty() || core::Member(sd.revisions.rbegin()->second.content.value, "instance_edits")) continue;
        const auto rit = sd.revisions.find(sd.latest_revision);
        if (rit != sd.revisions.end()) {
            drafts_arr.push_back(rit->second.ToValue());
        } else {
            drafts_arr.push_back(sd.revisions.rbegin()->second.ToValue());
        }
    }
    core::common_detail::PutField(out, "drafts", core::Value{std::move(drafts_arr)});

    core::Value::Array vals_arr;
    vals_arr.reserve(validations_.size());
    for (const auto& [_, val] : validations_) {
        vals_arr.push_back(val.ToValue());
    }
    core::common_detail::PutField(out, "validations", core::Value{std::move(vals_arr)});

    core::Value::Array prevs_arr;
    prevs_arr.reserve(previews_.size());
    for (const auto& [_, prev] : previews_) {
        prevs_arr.push_back(prev.ToValue());
    }
    core::common_detail::PutField(out, "previews", core::Value{std::move(prevs_arr)});

    core::Value::Array rels_arr;
    rels_arr.reserve(releases_.size());
    for (const auto& [_, rel] : releases_) {
        rels_arr.push_back(rel.ToValue());
    }
    core::common_detail::PutField(out, "releases", core::Value{std::move(rels_arr)});

    core::Value::Array worlds_arr;
    worlds_arr.reserve(worlds_.size());
    for (const auto& [_, sw] : worlds_) {
        core::Value::Object wobj;
        core::common_detail::PutField(wobj, "instance", sw.last_instance.ToValue());
        core::common_detail::PutField(wobj, "revision", core::Value{core::FormatRevisionU64(sw.revision)});
        core::common_detail::PutField(wobj, "world_time", core::Value{std::to_string(sw.world_time)});
        core::common_detail::PutField(wobj, "checkpoint_count", core::Value{std::to_string(sw.checkpoints.size())});
        worlds_arr.push_back(core::common_detail::MakeObject(std::move(wobj)));
    }
    core::common_detail::PutField(out, "worlds", core::Value{std::move(worlds_arr)});

    core::Value::Array ckpts_arr;
    ckpts_arr.reserve(checkpoints_.size());
    for (const auto& [_, sc] : checkpoints_) {
        core::Value::Object cobj;
        core::common_detail::PutField(cobj, "checkpoint", sc.checkpoint_ref.ToValue());
        core::common_detail::PutField(cobj, "world", sc.world_ref.ToValue());
        core::common_detail::PutField(cobj, "revision", core::Value{core::FormatRevisionU64(sc.revision)});
        core::common_detail::PutField(cobj, "world_time", core::Value{std::to_string(sc.world_time)});
        core::common_detail::PutField(cobj, "release", sc.release.ToValue());
        ckpts_arr.push_back(core::common_detail::MakeObject(std::move(cobj)));
    }
    core::common_detail::PutField(out, "checkpoints", core::Value{std::move(ckpts_arr)});

    return core::common_detail::MakeObject(std::move(out));
}

} // namespace worldloom::package
