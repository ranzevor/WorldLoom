#include <worldloom/package/world_package_author_evidence.hpp>

namespace worldloom::package {

WorldPackageAuthorEvidenceBuilder::WorldPackageAuthorEvidenceBuilder(
        worldloom::kernel::WorldRuntime& runtime,
        std::string* error_message): runtime_(runtime)
        , error_message_(error_message) {
    doc_.world_id = static_cast<u64>(runtime.GetAddress().world_id);
    doc_.branch_id = static_cast<u64>(runtime.GetAddress().branch_id);
    doc_.time_domain = static_cast<u32>(runtime.GetTimeDomain());
    doc_.definition_version = static_cast<u64>(runtime.GetDefinitionVersion());
    doc_.time_domain_version = static_cast<u64>(runtime.GetTimeDomainVersion());
}

ErrorCode WorldPackageAuthorEvidenceBuilder::SetIdentity(
        u64 release_fingerprint,
        u64 lock_fingerprint,
        std::string* error_message) {
    if (doc_.phase == WorldPackageAuthorEvidencePhase::FROZEN) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账已冻结，不能修改", error_message);
    }
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    if (release_fingerprint == 0 || lock_fingerprint == 0) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账缺少发布或锁定指纹", error_message);
    }
    doc_.release_fingerprint = release_fingerprint;
    doc_.lock_fingerprint = lock_fingerprint;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageAuthorEvidenceBuilder::SetPreviewSessionId(
        const std::string& session_id,
        std::string* error_message) {
    if (doc_.phase == WorldPackageAuthorEvidencePhase::FROZEN) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账已冻结，不能修改", error_message);
    }
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    if (session_id.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账预览会话标识不能为空", error_message);
    }
    doc_.preview_session_id = session_id;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageAuthorEvidenceBuilder::RecordAction(
        u64 request_key, worldloom::kernel::RuleId rule_id, std::string* error_message) {
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    worldloom::kernel::ActionRequest request;
    request.address = runtime_.GetAddress();
    request.actor = {1};
    request.target = {1};
    request.rule_id = rule_id;
    request.request_id = request_key;
    request.parameters = std::to_string(request_key);
    return RecordAction(request, worldloom::kernel::RequestKind::SUBMIT_ACTION, error_message);
}

ErrorCode WorldPackageAuthorEvidenceBuilder::RecordAction(
        const worldloom::kernel::ActionRequest& request,
        worldloom::kernel::RequestKind kind,
        std::string* error_message) {
    if (doc_.phase == WorldPackageAuthorEvidencePhase::FROZEN) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账已冻结，不能追加行动", error_message);
    }
    if (!detail::ValidEvidenceRequest(kind, request) || request.address != runtime_.GetAddress()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据行动请求、种类或地址不完整", error_message);
    }
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    for (const auto& recorded : doc_.actions) {
        if (recorded.request_key == request.request_id) {
            if (recorded.request_kind == kind && recorded.request == request) return ErrorCode::SUCCESS;
            return Fail(ErrorCode::ERR_WORLD_REQUEST_CONFLICT,
                "作者证据请求键已用于不同内容", error_message);
        }
    }
    if (doc_.actions.size() >= kWorldPackageAuthorEvidenceMaxActions) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
            "作者证据台账行动条数达到容量", error_message);
    }
    if (request.parameters.size() >= kWorldPackageAuthorEvidenceMaxPayloadBytes) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
            "完整行动参数超过台账载荷容量", error_message);
    }
    try {
        const auto boundary = runtime_.CaptureAdoptionBoundary();
        if (!worldloom::kernel::WorldRuntime::IsScalarCheckpointRepresentation(boundary.checkpoint)) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_VERSION,
                "当前作者证据格式尚不支持完整关系检查点", error_message);
        }
        if (boundary.checkpoint.definition_version != doc_.definition_version ||
            boundary.checkpoint.time_domain_version != doc_.time_domain_version) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_VERSION,
                "作者证据收集期间运行时版本改变", error_message);
        }
        if (boundary.checkpoint.receipts.contains(request.request_id)) {
            return Fail(ErrorCode::ERR_WORLD_REQUEST_CONFLICT,
                "请求键在证据收集前已使用，不能追认为新行动", error_message);
        }
        if (kind == worldloom::kernel::RequestKind::ADVANCE_LONG_ACTION) {
            const auto it = boundary.checkpoint.actions.find(request.action_id);
            if (it == boundary.checkpoint.actions.end() ||
                it->second.request.actor != request.actor || it->second.request.target != request.target ||
                it->second.request.rule_id != request.rule_id || it->second.request.parameters != request.parameters ||
                (request.expected_revision != 0 && request.expected_revision != boundary.checkpoint.revision)) {
                return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                    "长行动阶段的完整请求与来源行动不一致", error_message);
            }
        }
        std::vector<WorldPackageAuthorEvidenceAction> actions(0);
        actions.reserve(doc_.actions.size() + 1);
        actions.insert(actions.end(), doc_.actions.begin(), doc_.actions.end());
        WorldPackageAuthorEvidenceAction action;
        action.request_key = request.request_id;
        action.revision_before = boundary.checkpoint.revision;
        action.rule_id = std::to_string(request.rule_id);
        action.request_kind = kind;
        action.request = request;
        actions.push_back(action);
        std::unique_ptr<worldloom::kernel::WorldRuntime> candidate;
        auto code = runtime_.CloneForCheckpoint(boundary.checkpoint, &candidate, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        worldloom::kernel::ActionReceipt receipt;
        switch (kind) {
            case worldloom::kernel::RequestKind::SUBMIT_ACTION: receipt = candidate->SubmitAction(request); break;
            case worldloom::kernel::RequestKind::START_LONG_ACTION: receipt = candidate->StartLongAction(request); break;
            case worldloom::kernel::RequestKind::ADVANCE_LONG_ACTION:
                receipt = candidate->AdvanceLongAction(request.action_id, request.requested_state,
                    request.at_time, request.request_id); break;
            default: return ErrorCode::ERR_WORLD_ACTION_INVALID;
        }
        if (!receipt.Succeeded() || receipt.revision <= boundary.checkpoint.revision) {
            return Fail(receipt.Succeeded() ? ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID : receipt.error_code,
                "作者证据行动未产生可记录的发布", error_message);
        }
        actions.back().action_id = receipt.action_id;
        actions.back().revision_after = receipt.revision;
        actions.back().result_state = receipt.state;
        code = runtime_.CommitCandidateIfUnchanged(boundary, *candidate, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        doc_.actions.swap(actions);
        last_snapshot_revision_ = receipt.revision;
        return ErrorCode::SUCCESS;
    } catch (...) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据行动候选准备失败", error_message);
    }
}

ErrorCode WorldPackageAuthorEvidenceBuilder::RecordAdvanceLongAction(
        worldloom::kernel::ActionId action_id, worldloom::kernel::ActionState state,
        std::optional<worldloom::kernel::WorldTime> at_time, u64 request_key,
        std::string* error_message) {
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    const auto action = runtime_.GetAction(action_id);
    if (!action) return ErrorCode::ERR_WORLD_ACTION_NOT_FOUND;
    auto request = action->request;
    request.request_id = request_key;
    request.expected_revision = 0;
    request.action_id = action_id;
    request.requested_state = state;
    request.at_time = at_time;
    return RecordAction(request, worldloom::kernel::RequestKind::ADVANCE_LONG_ACTION, error_message);
}

ErrorCode WorldPackageAuthorEvidenceBuilder::RecordQuery(
        u64 query_id,
        const std::string& subject_entity_id,
        std::span<const std::string> field_ids,
        std::string* error_message) {
    if (doc_.phase == WorldPackageAuthorEvidencePhase::FROZEN) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账已冻结，不能追加查询", error_message);
    }
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    if (doc_.queries.size() >= kWorldPackageAuthorEvidenceMaxQueries) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
            "作者证据台账查询条数达到容量上限", error_message);
    }
    if (query_id == 0 || subject_entity_id.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账查询标识或主体实体不能为空", error_message);
    }
    if (field_ids.size() > kWorldPackageAuthorEvidenceMaxFieldDiffs) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
            "查询字段数量超过台账容量", error_message);
    }
    for (const auto& field : field_ids) {
        if (field.empty()) return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "查询字段标识不能为空", error_message);
    }
    WorldPackageAuthorEvidenceQuery query;
    query.query_id = query_id;
    query.subject_entity_id = subject_entity_id;
    query.field_ids.assign(field_ids.begin(), field_ids.end());
    doc_.queries.push_back(query);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageAuthorEvidenceBuilder::DiffSnapshots(u64 revision_at, std::string* error_message) {
    if (doc_.phase == WorldPackageAuthorEvidencePhase::FROZEN) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账已冻结，不能追加差异", error_message);
    }
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    try {
        const auto current = runtime_.Snapshot();
        if (!worldloom::kernel::WorldRuntime::IsScalarSnapshotRepresentation(current)) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_VERSION,
                "当前作者差异格式尚不支持完整关系快照", error_message);
        }
        if (revision_at != current.revision || revision_at < last_snapshot_revision_) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "差异修订必须等于当前快照且不回退", error_message);
        }
        auto added = detail::TypedEvidenceDiff(last_snapshot_fields_, current.entities, revision_at);
        if (added.size() > kWorldPackageAuthorEvidenceMaxFieldDiffs - doc_.field_diffs.size()) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
                "作者证据台账字段差异达到容量", error_message);
        }
        std::vector<WorldPackageFieldDiff> diffs(0);
        diffs.reserve(doc_.field_diffs.size() + added.size());
        diffs.insert(diffs.end(), doc_.field_diffs.begin(), doc_.field_diffs.end());
        diffs.insert(diffs.end(), added.begin(), added.end());
        auto fields = current.entities;
        doc_.field_diffs.swap(diffs);
        last_snapshot_fields_.swap(fields);
        last_snapshot_revision_ = revision_at;
        return ErrorCode::SUCCESS;
    } catch (...) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账类型化差异准备失败", error_message);
    }
}

ErrorCode WorldPackageAuthorEvidenceBuilder::AddPendingAction(
        u64 revision,
        u64 action_id,
        const std::string& note,
        std::string* error_message) {
    if (doc_.phase == WorldPackageAuthorEvidencePhase::FROZEN) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账已冻结，不能修改", error_message);
    }
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    if (doc_.pending_actions.size() >= kWorldPackageAuthorEvidenceMaxPendingActions) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
            "作者证据台账待办行动条数达到容量上限", error_message);
    }
    if (revision == 0 || action_id == 0 || note.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账待办行动缺少修订、行动或说明", error_message);
    }
    WorldPackageAuthorEvidencePendingAction entry;
    entry.revision = revision;
    entry.action_id = action_id;
    entry.note = note;
    doc_.pending_actions.push_back(entry);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageAuthorEvidenceBuilder::AddNonAutomatableItem(
        const std::string& target,
        const std::string& reason,
        const std::string& owner,
        std::string* error_message) {
    if (doc_.phase == WorldPackageAuthorEvidencePhase::FROZEN) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账已冻结，不能修改", error_message);
    }
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    if (doc_.non_automatable_items.size() >= kWorldPackageAuthorEvidenceMaxNonAutomatable) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
            "作者证据台账不可自动化条目达到容量上限", error_message);
    }
    if (target.empty() || reason.empty() || owner.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账不可自动化条目缺少对象、原因或负责人", error_message);
    }
    WorldPackageNonAutomatableItem item;
    item.target = target;
    item.reason = reason;
    item.owner = owner;
    doc_.non_automatable_items.push_back(item);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageAuthorEvidenceBuilder::SetMigrationPlan(
        const WorldPackageMigrationPlan& plan,
        std::string* error_message) {
    if (doc_.phase == WorldPackageAuthorEvidencePhase::FROZEN) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账已冻结，不能修改", error_message);
    }
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    if (plan.source_definition_version == 0 || plan.target_definition_version == 0 ||
        plan.source_time_domain_version == 0 || plan.target_time_domain_version == 0 ||
        plan.transformed_objects.empty() || plan.recovery_method.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账迁移计划缺少版本或恢复方式", error_message);
    }
    if (plan.target_definition_version < plan.source_definition_version ||
        plan.target_time_domain_version < plan.source_time_domain_version ||
        plan.source_definition_version != doc_.definition_version ||
        plan.source_time_domain_version != doc_.time_domain_version) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账迁移目标版本不得降级", error_message);
    }
    if (plan.acceptance_query_ids.size() > kWorldPackageAuthorEvidenceMaxAcceptanceQueries) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
            "作者证据台账验收查询数量超过容量上限", error_message);
    }
    for (const std::string& query_id : plan.acceptance_query_ids) {
        if (query_id.empty()) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账验收查询标识不能为空", error_message);
        }
    }
    try {
        auto prepared = plan;
        std::swap(doc_.migration_plan, prepared);
    } catch (...) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据迁移计划复制失败", error_message);
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageAuthorEvidenceBuilder::CommitDecision(
        WorldPackageAuthorEvidenceDecision decision,
        std::string* error_message) {
    if (doc_.phase == WorldPackageAuthorEvidencePhase::FROZEN) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账已冻结，不能重复提交决策", error_message);
    }
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    if (decision != WorldPackageAuthorEvidenceDecision::DISCARDED &&
        decision != WorldPackageAuthorEvidenceDecision::ADOPT_PENDING) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账决策值非法", error_message);
    }
    const WorldPackageMigrationPlan& plan = doc_.migration_plan;
    if (plan.source_definition_version == 0 || plan.target_definition_version == 0 ||
        plan.source_time_domain_version == 0 || plan.target_time_domain_version == 0 ||
        plan.transformed_objects.empty() || plan.recovery_method.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账决策需要完整的迁移计划", error_message);
    }
    if (plan.target_definition_version < plan.source_definition_version ||
        plan.target_time_domain_version < plan.source_time_domain_version) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账迁移目标版本不得降级", error_message);
    }
    try {
        auto prepared = doc_;
        prepared.decision = decision;
        prepared.phase = WorldPackageAuthorEvidencePhase::FROZEN;
        const auto code = ValidateCompleteAuthorEvidence(prepared, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        doc_.decision = decision;
        doc_.phase = WorldPackageAuthorEvidencePhase::FROZEN;
    } catch (...) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据冻结准备失败", error_message);
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageAuthorEvidenceBuilder::Freeze(std::string* error_message) {
    if (doc_.phase == WorldPackageAuthorEvidencePhase::FROZEN) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
            "作者证据台账已冻结，不能重复提交", error_message);
    }
    if (const auto code = RequireScalarContext(error_message); code != ErrorCode::SUCCESS) return code;
    try {
        auto prepared = doc_;
        prepared.phase = WorldPackageAuthorEvidencePhase::FROZEN;
        const auto code = ValidateCompleteAuthorEvidence(prepared, error_message);
        if (code != ErrorCode::SUCCESS) return code;
        doc_.phase = WorldPackageAuthorEvidencePhase::FROZEN;
    } catch (...) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据冻结准备失败", error_message);
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageAuthorEvidenceBuilder::RequireScalarContext(std::string* error_message) const {
    if (runtime_.GetProfile() == worldloom::kernel::WorldRuntimeProfile::SCALAR) return ErrorCode::SUCCESS;
    return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_VERSION,
        "当前 WAE1 作者证据工作流尚不支持关系 profile", error_message);
}

ErrorCode WorldPackageAuthorEvidenceBuilder::Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    ) {
    if (error_message != nullptr) *error_message = message;
    return code;
}

ErrorCode WorldPackageAuthorEvidenceCodec::Encode(
        const WorldPackageAuthorEvidence& evidence,
        std::vector<u8>* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账编码输出不能为空", error_message);
    }
    if (evidence.schema_version != kWorldPackageAuthorEvidenceSchemaVersion) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_VERSION,
            "作者证据台账版本不受当前编码器支持", error_message);
    }
    const ErrorCode valid = Validate(evidence, error_message);
    if (valid != ErrorCode::SUCCESS) return valid;

    try {
        ByteWriter payload;
        if (!WriteIdentity(payload, evidence) ||
            !WriteEnumerations(payload, evidence) ||
            !WritePreviewSessionId(payload, evidence.preview_session_id) ||
            !payload.PutU32(evidence.origin_schema_version) ||
            !WriteActions(payload, evidence.actions) ||
            !WriteQueries(payload, evidence.queries) ||
            !WriteFieldDiffs(payload, evidence.field_diffs) ||
            !WritePendingActions(payload, evidence.pending_actions) ||
            !WriteNonAutomatableItems(payload, evidence.non_automatable_items) ||
            !WriteMigrationPlan(payload, evidence.migration_plan)) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
                "作者证据台账载荷无法编码或超过容量", error_message);
        }
        if (payload.bytes.size() > kWorldPackageAuthorEvidenceMaxPayloadBytes) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
                "作者证据台账载荷超过允许大小", error_message);
        }

        ByteWriter encoded(kWorldPackageAuthorEvidenceMaxPayloadBytes + kWorldPackageAuthorEvidenceHeaderBytes);
        if (!encoded.PutU32(kWorldPackageAuthorEvidenceMagic) ||
            !encoded.PutU32(evidence.schema_version) ||
            !encoded.PutU64(static_cast<u64>(payload.bytes.size())) ||
            !encoded.PutU64(Checksum(payload.bytes)) ||
            !encoded.PutBytes(payload.bytes)) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账头部无法编码", error_message);
        }
        *output = std::move(encoded.bytes);
        return ErrorCode::SUCCESS;
    } catch (...) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账编码分配失败", error_message);
    }
}

ErrorCode WorldPackageAuthorEvidenceCodec::Decode(
        std::span<const u8> input,
        WorldPackageAuthorEvidence* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账解码输出不能为空", error_message);
    }
    try {
        if (input.size() < kWorldPackageAuthorEvidenceHeaderBytes) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账头部不完整", error_message);
        }
        ByteReader header(input.first(kWorldPackageAuthorEvidenceHeaderBytes));
        u32 magic = 0;
        u32 version = 0;
        u64 payload_bytes = 0;
        u64 checksum = 0;
        if (!header.ReadU32(&magic) || !header.ReadU32(&version) ||
            !header.ReadU64(&payload_bytes) || !header.ReadU64(&checksum) ||
            !header.Done()) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账头部字段无法读取", error_message);
        }
        if (magic != kWorldPackageAuthorEvidenceMagic) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账魔数不匹配", error_message);
        }
        if (version != 1 && version != kWorldPackageAuthorEvidenceSchemaVersion) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_VERSION,
                "作者证据台账版本尚未支持", error_message);
        }
        if (payload_bytes > kWorldPackageAuthorEvidenceMaxPayloadBytes ||
            payload_bytes != static_cast<u64>(input.size() - kWorldPackageAuthorEvidenceHeaderBytes)) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账载荷长度与头部不一致", error_message);
        }
        const auto payload = input.subspan(kWorldPackageAuthorEvidenceHeaderBytes);
        if (Checksum(payload) != checksum) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账校验值不匹配", error_message);
        }

        WorldPackageAuthorEvidence decoded;
        decoded.schema_version = version;
        ByteReader reader(payload);
        if (!ReadIdentity(reader, decoded) ||
            !ReadEnumerations(reader, decoded) ||
            !ReadPreviewSessionId(reader, decoded.preview_session_id) ||
            !ReadOrigin(reader, version, decoded) ||
            !ReadActions(reader, decoded.actions, version) ||
            !ReadQueries(reader, decoded.queries) ||
            !ReadFieldDiffs(reader, decoded.field_diffs, version) ||
            !ReadPendingActions(reader, decoded.pending_actions) ||
            !ReadNonAutomatableItems(reader, decoded.non_automatable_items) ||
            !ReadMigrationPlan(reader, decoded.migration_plan)) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账载荷字段缺失", error_message);
        }
        if (!reader.Done()) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账包含未声明的尾部数据", error_message);
        }
        if (version == 1) {
            for (auto& action : decoded.actions) {
                u64 rule = 0;
                if (!detail::ParseEvidenceRuleId(action.rule_id, &rule)) {
                    return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                        "旧作者证据规则编号无效", error_message);
                }
                action.request.address = {decoded.world_id, decoded.branch_id};
                action.request.actor = {1};
                action.request.target = {1};
                action.request.rule_id = rule;
                action.request.request_id = action.request_key;
                action.request.expected_revision = action.revision_before;
                action.request.parameters = std::to_string(action.request_key);
                action.result_state_known = false;
            }
        }
        decoded.schema_version = kWorldPackageAuthorEvidenceSchemaVersion;
        const ErrorCode valid = Validate(decoded, error_message);
        if (valid != ErrorCode::SUCCESS) return valid;
        *output = std::move(decoded);
        return ErrorCode::SUCCESS;
    } catch (...) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账解码分配失败", error_message);
    }
}

ErrorCode WorldPackageAuthorEvidenceCodec::Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    ) {
    if (error_message != nullptr) *error_message = message;
    return code;
}

u64 WorldPackageAuthorEvidenceCodec::Checksum(std::span<const u8> bytes) noexcept {
    u64 result = 14695981039346656037ull;
    for (const u8 byte : bytes) {
        result ^= static_cast<u64>(byte);
        result *= 1099511628211ull;
    }
    return result;
}

bool WorldPackageAuthorEvidenceCodec::WriteIdentity(
        WorldPackageAuthorEvidenceCodec::ByteWriter& writer,
        const WorldPackageAuthorEvidence& evidence
    ) {
    return writer.PutU64(evidence.release_fingerprint) &&
        writer.PutU64(evidence.lock_fingerprint) &&
        writer.PutU64(evidence.world_id) &&
        writer.PutU64(evidence.branch_id) &&
        writer.PutU32(evidence.time_domain) &&
        writer.PutU64(evidence.definition_version) &&
        writer.PutU64(evidence.time_domain_version);
}

bool WorldPackageAuthorEvidenceCodec::ReadIdentity(
        WorldPackageAuthorEvidenceCodec::ByteReader& reader,
        WorldPackageAuthorEvidence& evidence
    ) {
    return reader.ReadU64(&evidence.release_fingerprint) &&
        reader.ReadU64(&evidence.lock_fingerprint) &&
        reader.ReadU64(&evidence.world_id) &&
        reader.ReadU64(&evidence.branch_id) &&
        reader.ReadU32(&evidence.time_domain) &&
        reader.ReadU64(&evidence.definition_version) &&
        reader.ReadU64(&evidence.time_domain_version);
}

bool WorldPackageAuthorEvidenceCodec::WriteEnumerations(
        WorldPackageAuthorEvidenceCodec::ByteWriter& writer,
        const WorldPackageAuthorEvidence& evidence
    ) {
    return writer.PutU8(static_cast<u8>(evidence.phase)) &&
        writer.PutU8(static_cast<u8>(evidence.decision));
}

bool WorldPackageAuthorEvidenceCodec::ReadEnumerations(
        WorldPackageAuthorEvidenceCodec::ByteReader& reader,
        WorldPackageAuthorEvidence& evidence
    ) {
    u8 phase = 0;
    u8 decision = 0;
    if (!reader.ReadU8(&phase) || !reader.ReadU8(&decision)) return false;
    evidence.phase = static_cast<WorldPackageAuthorEvidencePhase>(phase);
    evidence.decision = static_cast<WorldPackageAuthorEvidenceDecision>(decision);
    return true;
}

bool WorldPackageAuthorEvidenceCodec::WritePreviewSessionId(
        WorldPackageAuthorEvidenceCodec::ByteWriter& writer,
        const std::string& session_id
    ) {
    return writer.PutString(session_id);
}

bool WorldPackageAuthorEvidenceCodec::ReadPreviewSessionId(
        WorldPackageAuthorEvidenceCodec::ByteReader& reader,
        std::string& session_id
    ) {
    return reader.ReadString(&session_id);
}

bool WorldPackageAuthorEvidenceCodec::ReadOrigin(WorldPackageAuthorEvidenceCodec::ByteReader& reader, u32 version, WorldPackageAuthorEvidence& doc) {
    if (version == 1) { doc.origin_schema_version = 1; return true; }
    return reader.ReadU32(&doc.origin_schema_version);
}

bool WorldPackageAuthorEvidenceCodec::WriteRequest(WorldPackageAuthorEvidenceCodec::ByteWriter& writer, const worldloom::kernel::ActionRequest& request) {
    return writer.PutU64(request.address.world_id) && writer.PutU64(request.address.branch_id) &&
        writer.PutU64(request.actor.value) && writer.PutU64(request.target.value) &&
        writer.PutU64(request.rule_id) && writer.PutU64(request.request_id) &&
        writer.PutU64(request.expected_revision) && writer.PutU8(request.at_time.has_value() ? 1 : 0) &&
        (!request.at_time || writer.PutU64(std::bit_cast<u64>(*request.at_time))) &&
        writer.PutString(request.parameters) && writer.PutU64(request.action_id) &&
        writer.PutU8(static_cast<u8>(request.requested_state));
}

bool WorldPackageAuthorEvidenceCodec::ReadRequest(WorldPackageAuthorEvidenceCodec::ByteReader& reader, worldloom::kernel::ActionRequest& request) {
    u8 has_time = 0;
    u8 state = 0;
    u64 time = 0;
    if (!reader.ReadU64(&request.address.world_id) || !reader.ReadU64(&request.address.branch_id) ||
        !reader.ReadU64(&request.actor.value) || !reader.ReadU64(&request.target.value) ||
        !reader.ReadU64(&request.rule_id) || !reader.ReadU64(&request.request_id) ||
        !reader.ReadU64(&request.expected_revision) || !reader.ReadU8(&has_time) || has_time > 1 ||
        (has_time && !reader.ReadU64(&time)) || !reader.ReadString(&request.parameters) ||
        !reader.ReadU64(&request.action_id) || !reader.ReadU8(&state)) return false;
    if (has_time) request.at_time = std::bit_cast<i64>(time);
    request.requested_state = static_cast<worldloom::kernel::ActionState>(state);
    return true;
}

bool WorldPackageAuthorEvidenceCodec::WriteValue(WorldPackageAuthorEvidenceCodec::ByteWriter& writer, const worldloom::kernel::PropertyValue& value) {
    using worldloom::kernel::PropertyValueKind;
    if (!writer.PutU8(static_cast<u8>(value.Kind()))) return false;
    switch (value.Kind()) {
        case PropertyValueKind::NONE: return true;
        case PropertyValueKind::BOOLEAN: return writer.PutU8(std::get<bool>(value.StorageValue()) ? 1 : 0);
        case PropertyValueKind::SIGNED_INTEGER: return writer.PutU64(std::bit_cast<u64>(std::get<i64>(value.StorageValue())));
        case PropertyValueKind::UNSIGNED_INTEGER: return writer.PutU64(std::get<u64>(value.StorageValue()));
        case PropertyValueKind::REAL: return writer.PutU64(std::bit_cast<u64>(std::get<worldloom::core::f64>(value.StorageValue())));
        case PropertyValueKind::TEXT: return writer.PutString(std::get<std::string>(value.StorageValue()));
        default: return false;
    }
}

bool WorldPackageAuthorEvidenceCodec::ReadValue(WorldPackageAuthorEvidenceCodec::ByteReader& reader, worldloom::kernel::PropertyValue& value) {
    using worldloom::kernel::PropertyValue;
    using worldloom::kernel::PropertyValueKind;
    u8 kind = 0;
    u8 boolean = 0;
    u64 bits = 0;
    std::string text = std::string(0, '\0');
    if (!reader.ReadU8(&kind)) return false;
    switch (static_cast<PropertyValueKind>(kind)) {
        case PropertyValueKind::NONE: value = PropertyValue{}; return true;
        case PropertyValueKind::BOOLEAN:
            if (!reader.ReadU8(&boolean) || boolean > 1) return false;
            value = PropertyValue(boolean != 0); return true;
        case PropertyValueKind::SIGNED_INTEGER:
            if (!reader.ReadU64(&bits)) return false;
            value = PropertyValue(std::bit_cast<i64>(bits)); return true;
        case PropertyValueKind::UNSIGNED_INTEGER:
            if (!reader.ReadU64(&bits)) return false;
            value = PropertyValue(bits); return true;
        case PropertyValueKind::REAL:
            if (!reader.ReadU64(&bits)) return false;
            value = PropertyValue(std::bit_cast<worldloom::core::f64>(bits));
            return std::isfinite(std::get<worldloom::core::f64>(value.StorageValue()));
        case PropertyValueKind::TEXT:
            if (!reader.ReadString(&text)) return false;
            value = PropertyValue(std::move(text)); return true;
        default: return false;
    }
}

bool WorldPackageAuthorEvidenceCodec::WriteActions(
        WorldPackageAuthorEvidenceCodec::ByteWriter& writer,
        const std::vector<WorldPackageAuthorEvidenceAction>& actions
    ) {
    if (!writer.PutU64(static_cast<u64>(actions.size()))) return false;
    for (const auto& action : actions) {
        if (!writer.PutU64(action.request_key) ||
            !writer.PutU64(action.action_id) ||
            !writer.PutU64(action.revision_before) ||
            !writer.PutU64(action.revision_after) ||
            !writer.PutString(action.rule_id) || !writer.PutU8(static_cast<u8>(action.request_kind)) ||
            !WriteRequest(writer, action.request) || !writer.PutU8(static_cast<u8>(action.result_state)) ||
            !writer.PutU8(action.result_state_known ? 1 : 0)) {
            return false;
        }
    }
    return true;
}

bool WorldPackageAuthorEvidenceCodec::ReadActions(
        WorldPackageAuthorEvidenceCodec::ByteReader& reader,
        std::vector<WorldPackageAuthorEvidenceAction>& actions, u32 version
    ) {
    std::size_t count = 0;
    if (!reader.ReadCount(&count, kWorldPackageAuthorEvidenceMaxActions)) return false;
    actions.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        WorldPackageAuthorEvidenceAction action;
        if (!reader.ReadU64(&action.request_key) ||
            !reader.ReadU64(&action.action_id) ||
            !reader.ReadU64(&action.revision_before) ||
            !reader.ReadU64(&action.revision_after) ||
            !reader.ReadString(&action.rule_id)) {
            return false;
        }
        if (version >= 2) {
            u8 kind = 0;
            u8 state = 0;
            u8 state_known = 0;
            if (!reader.ReadU8(&kind) || !ReadRequest(reader, action.request) || !reader.ReadU8(&state) ||
                !reader.ReadU8(&state_known) || state_known > 1) return false;
            action.request_kind = static_cast<worldloom::kernel::RequestKind>(kind);
            action.result_state = static_cast<worldloom::kernel::ActionState>(state);
            action.result_state_known = state_known != 0;
        }
        actions.push_back(action);
    }
    return true;
}

bool WorldPackageAuthorEvidenceCodec::WriteQueries(
        WorldPackageAuthorEvidenceCodec::ByteWriter& writer,
        const std::vector<WorldPackageAuthorEvidenceQuery>& queries
    ) {
    if (!writer.PutU64(static_cast<u64>(queries.size()))) return false;
    for (const auto& query : queries) {
        if (!writer.PutU64(query.query_id) ||
            !writer.PutString(query.subject_entity_id) ||
            !writer.PutU64(static_cast<u64>(query.field_ids.size()))) {
            return false;
        }
        for (const auto& field : query.field_ids) {
            if (!writer.PutString(field)) return false;
        }
    }
    return true;
}

bool WorldPackageAuthorEvidenceCodec::ReadQueries(
        WorldPackageAuthorEvidenceCodec::ByteReader& reader,
        std::vector<WorldPackageAuthorEvidenceQuery>& queries
    ) {
    std::size_t count = 0;
    if (!reader.ReadCount(&count, kWorldPackageAuthorEvidenceMaxQueries)) return false;
    queries.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        WorldPackageAuthorEvidenceQuery query;
        if (!reader.ReadU64(&query.query_id) ||
            !reader.ReadString(&query.subject_entity_id)) {
            return false;
        }
        std::size_t field_count = 0;
        if (!reader.ReadCount(&field_count, kWorldPackageAuthorEvidenceMaxFieldDiffs)) {
            return false;
        }
        query.field_ids.reserve(field_count);
        for (std::size_t field_index = 0; field_index < field_count; ++field_index) {
            std::string field = std::string(0, '\0');
            if (!reader.ReadString(&field)) return false;
            query.field_ids.push_back(field);
        }
        queries.push_back(query);
    }
    return true;
}

bool WorldPackageAuthorEvidenceCodec::WriteFieldDiffs(
        WorldPackageAuthorEvidenceCodec::ByteWriter& writer,
        const std::vector<WorldPackageFieldDiff>& diffs
    ) {
    if (!writer.PutU64(static_cast<u64>(diffs.size()))) return false;
    for (const auto& diff : diffs) {
        if (!writer.PutU64(diff.entity_id) ||
            !writer.PutString(diff.field_id) ||
            !writer.PutU8(static_cast<u8>(diff.kind)) ||
            !writer.PutU8(static_cast<u8>(diff.present_before ? 1u : 0u)) ||
            !writer.PutU8(static_cast<u8>(diff.present_after ? 1u : 0u)) ||
            !writer.PutU64(static_cast<u64>(diff.integer_delta)) ||
            !writer.PutU64(diff.revision_at) || !WriteValue(writer, diff.before_value) ||
            !WriteValue(writer, diff.after_value)) {
            return false;
        }
    }
    return true;
}

bool WorldPackageAuthorEvidenceCodec::ReadFieldDiffs(
        WorldPackageAuthorEvidenceCodec::ByteReader& reader,
        std::vector<WorldPackageFieldDiff>& diffs, u32 version
    ) {
    std::size_t count = 0;
    if (!reader.ReadCount(&count, kWorldPackageAuthorEvidenceMaxFieldDiffs)) return false;
    diffs.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        WorldPackageFieldDiff diff;
        u8 kind = 0;
        u8 present_before = 0;
        u8 present_after = 0;
        u64 integer_delta = 0;
        if (!reader.ReadU64(&diff.entity_id) ||
            !reader.ReadString(&diff.field_id) ||
            !reader.ReadU8(&kind) ||
            !reader.ReadU8(&present_before) ||
            !reader.ReadU8(&present_after) ||
            !reader.ReadU64(&integer_delta) ||
            !reader.ReadU64(&diff.revision_at)) {
            return false;
        }
        if (present_before > 1 || present_after > 1) return false;
        if (version >= 2 && (!ReadValue(reader, diff.before_value) || !ReadValue(reader, diff.after_value))) return false;
        diff.kind = static_cast<WorldPackageFieldDiffKind>(kind);
        diff.present_before = present_before != 0;
        diff.present_after = present_after != 0;
        diff.integer_delta = std::bit_cast<i64>(integer_delta);
        diffs.push_back(diff);
    }
    return true;
}

bool WorldPackageAuthorEvidenceCodec::WritePendingActions(
        WorldPackageAuthorEvidenceCodec::ByteWriter& writer,
        const std::vector<WorldPackageAuthorEvidencePendingAction>& pending
    ) {
    if (!writer.PutU64(static_cast<u64>(pending.size()))) return false;
    for (const auto& entry : pending) {
        if (!writer.PutU64(entry.revision) ||
            !writer.PutU64(entry.action_id) ||
            !writer.PutString(entry.note)) {
            return false;
        }
    }
    return true;
}

bool WorldPackageAuthorEvidenceCodec::ReadPendingActions(
        WorldPackageAuthorEvidenceCodec::ByteReader& reader,
        std::vector<WorldPackageAuthorEvidencePendingAction>& pending
    ) {
    std::size_t count = 0;
    if (!reader.ReadCount(&count, kWorldPackageAuthorEvidenceMaxPendingActions)) return false;
    pending.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        WorldPackageAuthorEvidencePendingAction entry;
        if (!reader.ReadU64(&entry.revision) ||
            !reader.ReadU64(&entry.action_id) ||
            !reader.ReadString(&entry.note)) {
            return false;
        }
        pending.push_back(entry);
    }
    return true;
}

bool WorldPackageAuthorEvidenceCodec::WriteNonAutomatableItems(
        WorldPackageAuthorEvidenceCodec::ByteWriter& writer,
        const std::vector<WorldPackageNonAutomatableItem>& items
    ) {
    if (!writer.PutU64(static_cast<u64>(items.size()))) return false;
    for (const auto& item : items) {
        if (!writer.PutString(item.target) ||
            !writer.PutString(item.reason) ||
            !writer.PutString(item.owner)) {
            return false;
        }
    }
    return true;
}

bool WorldPackageAuthorEvidenceCodec::ReadNonAutomatableItems(
        WorldPackageAuthorEvidenceCodec::ByteReader& reader,
        std::vector<WorldPackageNonAutomatableItem>& items
    ) {
    std::size_t count = 0;
    if (!reader.ReadCount(&count, kWorldPackageAuthorEvidenceMaxNonAutomatable)) return false;
    items.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        WorldPackageNonAutomatableItem item;
        if (!reader.ReadString(&item.target) ||
            !reader.ReadString(&item.reason) ||
            !reader.ReadString(&item.owner)) {
            return false;
        }
        items.push_back(item);
    }
    return true;
}

bool WorldPackageAuthorEvidenceCodec::WriteMigrationPlan(
        WorldPackageAuthorEvidenceCodec::ByteWriter& writer,
        const WorldPackageMigrationPlan& plan
    ) {
    if (!writer.PutU64(plan.source_definition_version) ||
        !writer.PutU64(plan.target_definition_version) ||
        !writer.PutU64(plan.source_time_domain_version) ||
        !writer.PutU64(plan.target_time_domain_version) ||
        !writer.PutString(plan.transformed_objects) ||
        !writer.PutU8(static_cast<u8>(plan.keep_old_rules ? 1u : 0u)) ||
        !writer.PutString(plan.recovery_method) ||
        !writer.PutU64(static_cast<u64>(plan.acceptance_query_ids.size()))) {
        return false;
    }
    for (const auto& query_id : plan.acceptance_query_ids) {
        if (!writer.PutString(query_id)) return false;
    }
    return true;
}

bool WorldPackageAuthorEvidenceCodec::ReadMigrationPlan(
        WorldPackageAuthorEvidenceCodec::ByteReader& reader,
        WorldPackageMigrationPlan& plan
    ) {
    u8 keep_old_rules = 0;
    if (!reader.ReadU64(&plan.source_definition_version) ||
        !reader.ReadU64(&plan.target_definition_version) ||
        !reader.ReadU64(&plan.source_time_domain_version) ||
        !reader.ReadU64(&plan.target_time_domain_version) ||
        !reader.ReadString(&plan.transformed_objects) ||
        !reader.ReadU8(&keep_old_rules) ||
        !reader.ReadString(&plan.recovery_method)) {
        return false;
    }
    if (keep_old_rules > 1) return false;
    plan.keep_old_rules = keep_old_rules != 0;
    std::size_t count = 0;
    if (!reader.ReadCount(&count, kWorldPackageAuthorEvidenceMaxAcceptanceQueries)) {
        return false;
    }
    plan.acceptance_query_ids.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        std::string query_id = std::string(0, '\0');
        if (!reader.ReadString(&query_id)) return false;
        plan.acceptance_query_ids.push_back(query_id);
    }
    return true;
}

ErrorCode WorldPackageAuthorEvidenceCodec::Validate(
        const WorldPackageAuthorEvidence& evidence,
        std::string* error_message) {
    try { return ValidateImpl(evidence, error_message); }
    catch (...) { return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
        "作者证据校验准备失败", error_message); }
}

ErrorCode WorldPackageAuthorEvidenceCodec::ValidateImpl(
        const WorldPackageAuthorEvidence& evidence, std::string* error_message
    ) {
    if (evidence.schema_version != kWorldPackageAuthorEvidenceSchemaVersion ||
        (evidence.origin_schema_version != 1 && evidence.origin_schema_version != 2)) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_VERSION,
            "作者证据版本或来源版本无效", error_message);
    }
    if (evidence.release_fingerprint == 0 || evidence.lock_fingerprint == 0 ||
        evidence.world_id == 0 || evidence.branch_id == 0 ||
        evidence.time_domain == 0 || evidence.definition_version == 0 ||
        evidence.time_domain_version == 0) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账缺少指纹、世界身份或版本元数据", error_message);
    }
    if (evidence.preview_session_id.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账缺少预览会话标识", error_message);
    }
    const u8 phase = static_cast<u8>(evidence.phase);
    if (phase < static_cast<u8>(WorldPackageAuthorEvidencePhase::COLLECTING) ||
        phase > static_cast<u8>(WorldPackageAuthorEvidencePhase::FROZEN)) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账阶段无效", error_message);
    }
    const u8 decision = static_cast<u8>(evidence.decision);
    if (decision < static_cast<u8>(WorldPackageAuthorEvidenceDecision::NONE) ||
        decision > static_cast<u8>(WorldPackageAuthorEvidenceDecision::ADOPT_PENDING)) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据台账决策值无效", error_message);
    }
    if (evidence.actions.size() > kWorldPackageAuthorEvidenceMaxActions ||
        evidence.queries.size() > kWorldPackageAuthorEvidenceMaxQueries ||
        evidence.field_diffs.size() > kWorldPackageAuthorEvidenceMaxFieldDiffs ||
        evidence.pending_actions.size() > kWorldPackageAuthorEvidenceMaxPendingActions ||
        evidence.non_automatable_items.size() > kWorldPackageAuthorEvidenceMaxNonAutomatable) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
            "作者证据台账超出容量上限", error_message);
    }
    u64 previous_revision_before = 0;
    std::set<u64> request_keys;
    std::map<u64, const WorldPackageAuthorEvidenceAction*> source_actions;
    for (const auto& action : evidence.actions) {
        if (action.request_key == 0 || action.action_id == 0 || action.rule_id.empty()) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账行动缺少请求键、行动或规则标识", error_message);
        }
        u64 rule = 0;
        const auto result_state = static_cast<u8>(action.result_state);
        if (!request_keys.insert(action.request_key).second ||
            !detail::ParseEvidenceRuleId(action.rule_id, &rule) ||
            !detail::ValidEvidenceRequest(action.request_kind, action.request) ||
            action.request.rule_id != rule || action.request.request_id != action.request_key ||
            action.request.address != worldloom::kernel::WorldAddress{evidence.world_id, evidence.branch_id} ||
            (action.request_kind == worldloom::kernel::RequestKind::ADVANCE_LONG_ACTION && action.request.action_id != action.action_id) ||
            result_state < static_cast<u8>(worldloom::kernel::ActionState::PREPARED) ||
            result_state > static_cast<u8>(worldloom::kernel::ActionState::FAILED)) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据完整请求与元数据不一致或请求键重复", error_message);
        }
        if (!action.result_state_known && evidence.origin_schema_version != 1) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "新证据不能省略来源结果阶段", error_message);
        }
        if (action.request.expected_revision != 0 && action.request.expected_revision != action.revision_before) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "来源请求修订前置与记录不一致", error_message);
        }
        if (action.request_kind != worldloom::kernel::RequestKind::ADVANCE_LONG_ACTION) {
            if (!source_actions.emplace(action.action_id, &action).second) {
                return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                    "不同来源启动不能共用行动身份", error_message);
            }
        } else if (const auto previous = source_actions.find(action.action_id); previous != source_actions.end()) {
            const auto& started = *previous->second;
            if (started.request_kind != worldloom::kernel::RequestKind::START_LONG_ACTION ||
                started.request.actor != action.request.actor || started.request.target != action.request.target ||
                started.request.rule_id != action.request.rule_id || started.request.parameters != action.request.parameters) {
                return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                    "来源长行动阶段与启动的主体或参数不一致", error_message);
            }
        }
        if (action.revision_before >= action.revision_after) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账行动前后修订必须严格递增", error_message);
        }
        if (action.revision_before < previous_revision_before) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账行动必须按修订单调不降", error_message);
        }
        previous_revision_before = action.revision_after;
    }
    for (const auto& query : evidence.queries) {
        if (query.query_id == 0 || query.subject_entity_id.empty()) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账查询标识或主体实体不能为空", error_message);
        }
        if (query.field_ids.size() > kWorldPackageAuthorEvidenceMaxFieldDiffs) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
                "作者证据查询字段数量超过容量", error_message);
        }
        for (const auto& field : query.field_ids) {
            if (field.empty()) return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据查询字段标识为空", error_message);
        }
    }
    u64 previous_diff_revision = 0;
    for (const auto& diff : evidence.field_diffs) {
        const u8 kind = static_cast<u8>(diff.kind);
        if (kind < static_cast<u8>(WorldPackageFieldDiffKind::INTEGER) ||
            kind > static_cast<u8>(WorldPackageFieldDiffKind::VALUE)) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账字段差异种类无效", error_message);
        }
        if (diff.field_id.empty() || diff.revision_at == 0) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账字段差异缺少标识或修订", error_message);
        }
        if (evidence.origin_schema_version >= 2) {
            const auto finite = [](const worldloom::kernel::PropertyValue& value) {
                return value.Kind() != worldloom::kernel::PropertyValueKind::REAL ||
                    std::isfinite(std::get<worldloom::core::f64>(value.StorageValue()));
            };
            using worldloom::kernel::PropertyValueKind;
            const bool both_present = diff.present_before && diff.present_after;
            bool delta_valid = true;
            if (diff.kind == WorldPackageFieldDiffKind::INTEGER) {
                delta_valid = both_present && diff.before_value.Kind() == PropertyValueKind::SIGNED_INTEGER &&
                    diff.after_value.Kind() == PropertyValueKind::SIGNED_INTEGER;
                if (delta_valid) {
                    const auto lhs = std::get<i64>(diff.before_value.StorageValue());
                    const auto rhs = std::get<i64>(diff.after_value.StorageValue());
                    delta_valid = !((lhs < 0 && rhs > std::numeric_limits<i64>::max() + lhs) ||
                        (lhs > 0 && rhs < std::numeric_limits<i64>::min() + lhs));
                    if (delta_valid) delta_valid = rhs - lhs == diff.integer_delta;
                }
            }
            if (!delta_valid || (diff.kind == WorldPackageFieldDiffKind::PRESENCE) == both_present ||
                (diff.kind == WorldPackageFieldDiffKind::REAL &&
                    (diff.before_value.Kind() != PropertyValueKind::REAL || diff.after_value.Kind() != PropertyValueKind::REAL))) {
                return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                    "作者证据差异种类或整数差与前后值不一致", error_message);
            }
            if (diff.entity_id == 0 || (!diff.present_before && !diff.present_after) ||
                (!diff.present_before && diff.before_value.IsPresent()) ||
                (!diff.present_after && diff.after_value.IsPresent()) ||
                (diff.present_before && diff.present_after && diff.before_value == diff.after_value) ||
                !finite(diff.before_value) || !finite(diff.after_value)) {
                return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                    "作者证据字段差异的类型化值与存在标记不一致", error_message);
            }
        }
        if (diff.revision_at < previous_diff_revision) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账字段差异修订必须单调不降", error_message);
        }
        previous_diff_revision = diff.revision_at;
    }
    for (const auto& entry : evidence.pending_actions) {
        if (entry.revision == 0 || entry.action_id == 0 || entry.note.empty()) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账待办行动缺少修订、行动或说明", error_message);
        }
    }
    for (const auto& item : evidence.non_automatable_items) {
        if (item.target.empty() || item.reason.empty() || item.owner.empty()) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账不可自动化条目缺少对象、原因或负责人", error_message);
        }
    }
    const WorldPackageMigrationPlan& plan = evidence.migration_plan;
    if (evidence.decision != WorldPackageAuthorEvidenceDecision::NONE) {
        if (evidence.phase != WorldPackageAuthorEvidencePhase::FROZEN) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
                "作者证据台账决策必须冻结阶段", error_message);
        }
        if (plan.source_definition_version == 0 || plan.target_definition_version == 0 ||
            plan.source_time_domain_version == 0 || plan.target_time_domain_version == 0 ||
            plan.transformed_objects.empty() || plan.recovery_method.empty()) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT,
                "作者证据台账决策需要完整的迁移计划", error_message);
        }
    }
    if (plan.source_definition_version != 0 &&
        (plan.source_definition_version != evidence.definition_version ||
         plan.source_time_domain_version != evidence.time_domain_version ||
         plan.target_definition_version == 0 || plan.target_time_domain_version == 0)) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
            "作者证据迁移来源必须等于记录版本", error_message);
    }
    if (plan.source_definition_version != 0) {
        if (plan.target_definition_version < plan.source_definition_version) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账迁移目标定义版本不得降级", error_message);
        }
        if (plan.target_time_domain_version < plan.source_time_domain_version) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账迁移目标时间域版本不得降级", error_message);
        }
    }
    if (plan.acceptance_query_ids.size() > kWorldPackageAuthorEvidenceMaxAcceptanceQueries) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
            "作者证据台账验收查询数量超过容量上限", error_message);
    }
    for (const auto& query_id : plan.acceptance_query_ids) {
        if (query_id.empty()) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                "作者证据台账验收查询标识不能为空", error_message);
        }
    }
    return ErrorCode::SUCCESS;
}

WorldPackageAuthorEvidencePersistReceipt WorldPackageAuthorEvidenceStore::SaveToFile(
        const WorldPackageAuthorEvidence& evidence,
        const std::string& path,
        std::vector<u8>* encoded_output,
        const WorldPackageAuthorEvidenceStore::ReplaceCallback& replace_callback,
        const WorldPackageAuthorEvidenceStore::FlushCallback& flush_callback,
        const WorldPackageAuthorEvidenceStore::DirectorySyncCallback& dir_sync_callback,
        const WorldPackageAuthorEvidenceStore::LockAcquireCallback& lock_acquire_callback,
        const WorldPackageAuthorEvidenceStore::LockReleaseCallback& lock_release_callback) {
    WorldPackageAuthorEvidencePersistReceipt receipt;
    if (path.empty()) {
        receipt.error_code = ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_WRITE_FAILED;
        return receipt;
    }

    LockScope scope;
    scope.acquire = &lock_acquire_callback;
    scope.release = &lock_release_callback;
    scope.lock_path = path + ".lock";
    if (!scope.Acquire(&receipt)) return receipt;

    std::vector<u8> encoded = std::vector<u8>(0);
    std::string encode_error = std::string(0, '\0');
    const ErrorCode encode_code = WorldPackageAuthorEvidenceCodec::Encode(
        evidence, &encoded, &encode_error);
    receipt.bytes = encoded.size();
    receipt.error_code = encode_code;
    receipt.encoded = encode_code == ErrorCode::SUCCESS;
    if (receipt.encoded && encoded_output != nullptr) *encoded_output = encoded;
    if (encode_code == ErrorCode::SUCCESS) {
        worldloom::core::PersistEncodedFile(encoded, path,
            ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_WRITE_FAILED, &receipt,
            replace_callback, flush_callback, dir_sync_callback);
    }
    scope.Release(&receipt);
    return receipt;
}

ErrorCode WorldPackageAuthorEvidenceStore::LoadFromFile(
        const std::string& path,
        WorldPackageAuthorEvidence* output,
        std::string* error_message) {
    return LoadFromFileImpl(path, output, error_message, true);
}

ErrorCode WorldPackageAuthorEvidenceStore::LoadFromFileImpl(
        const std::string& path,
        WorldPackageAuthorEvidence* output,
        std::string* error_message,
        bool recover
    ) {
    if (output == nullptr) {
        if (error_message != nullptr) {
            *error_message = "作者证据台账读取输出不能为空";
        }
        return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID;
    }
    if (path.empty()) {
        if (error_message != nullptr) *error_message = "作者证据台账路径不能为空";
        return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_READ_FAILED;
    }
    std::error_code lock_probe_error;
    const bool recover_tmp = recover && std::filesystem::exists(
        std::filesystem::path(path + ".tmp"), lock_probe_error) && !lock_probe_error;
    ScopedExclusiveLock file_lock(recover_tmp ? path + ".lock" : "");
    if (recover_tmp && !file_lock.Acquired()) {
        if (error_message != nullptr) *error_message = "作者证据台账正在被其他操作使用";
        return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED;
    }

    // 断电恢复：目标文件缺失或损坏时，尝试把残留 .tmp 提升为目标。
    // 提升只在 tmp 字节可被 Codec 解码成功时发生；tmp 也是半成品时直接删除。
    const std::string tmp_path = path + ".tmp";
    std::error_code exists_ec;
    if (recover_tmp && std::filesystem::exists(std::filesystem::path(tmp_path), exists_ec) && !exists_ec) {
        WorldPackageAuthorEvidence candidate;
        std::string decode_error = std::string(0, '\0');
        const ErrorCode decode_code = LoadFromFileImpl(
            tmp_path,
            &candidate,
            &decode_error,
            false
        );
        if (decode_code == ErrorCode::SUCCESS) {
            // tmp 完整：提升为目标。
            const bool promoted = worldloom::core::AtomicReplaceFile(tmp_path, path);
            if (!promoted) {
                if (error_message != nullptr) *error_message = "作者证据台账恢复提升临时文件失败";
                return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_RECOVERY_FAILED;
            }
            std::error_code remove_ec;
            std::filesystem::remove(std::filesystem::path(tmp_path), remove_ec);
        } else {
            // tmp 是半成品：清理后继续读目标（宿主可能仍能读到旧版有效台账）。
            std::error_code remove_ec;
            std::filesystem::remove(std::filesystem::path(tmp_path), remove_ec);
        }
    }

    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) {
        if (error_message != nullptr) *error_message = "作者证据台账无法打开";
        return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_READ_FAILED;
    }
    try {
        std::vector<u8> encoded{
            std::istreambuf_iterator<char>(stream),
            std::istreambuf_iterator<char>()
        };
        if (!stream.eof() && stream.fail()) {
            if (error_message != nullptr) {
                *error_message = "作者证据台账读取流失败";
            }
            return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_READ_FAILED;
        }
        return WorldPackageAuthorEvidenceCodec::Decode(
            encoded,
            output,
            error_message
        );
    } catch (...) {
        if (error_message != nullptr) {
            *error_message = "作者证据台账读取分配失败";
        }
        return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_READ_FAILED;
    }
}

} // namespace worldloom::package
