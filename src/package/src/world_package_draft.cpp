#include <worldloom/package/world_package_draft.hpp>

namespace worldloom::package {

ErrorCode WorldPackageDraftMerger::Merge(
        const WorldPackageDraftDocument& base,
        const WorldPackageDraftDocument& local,
        const WorldPackageDraftDocument& remote,
        WorldPackageDraftMergeStrategy strategy,
        std::vector<WorldPackageManifest>* output_manifests,
        std::vector<WorldPackageDraftMergeDiagnostic>* output_diagnostics,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    if (output_manifests == nullptr || output_diagnostics == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_CONFLICT,
            "作者草稿合并输出参数不能为空",
            error_message,
            diagnostic
        );
    }

    if (strategy != WorldPackageDraftMergeStrategy::KEEP_LOCAL &&
        strategy != WorldPackageDraftMergeStrategy::KEEP_REMOTE &&
        strategy != WorldPackageDraftMergeStrategy::REJECT) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_CONFLICT,
                    "作者草稿合并策略无效", error_message, diagnostic);
    }

    if (!ValidateDocument(base) || !ValidateDocument(local) || !ValidateDocument(remote)) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
            "作者草稿合并输入文档标识、修订或清单数量无效",
            error_message,
            diagnostic
        );
    }
    if (base.draft_id != local.draft_id || base.draft_id != remote.draft_id) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_BASE_MISMATCH,
            "作者草稿合并输入文档不属于同一草稿分支",
            error_message,
            diagnostic
        );
    }
    if (HasDuplicatePackageId(base.manifests) ||
        HasDuplicatePackageId(local.manifests) ||
        HasDuplicatePackageId(remote.manifests)) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
            "作者草稿合并输入文档存在重复清单标识",
            error_message,
            diagnostic
        );
    }

    // 三方文档各自通过 WorldPackageLockResolver::AddManifest 校验；失败时
    // 沿用原错误码（例如 ERR_WORLD_DEFINITION_INVALID），诊断信息保留。
    const WorldPackageDraftDocument* documents[]{&base, &local, &remote};
    for (const auto* document : documents) {
        WorldPackageLockResolver validator;
        for (const WorldPackageManifest& manifest : document->manifests) {
            const ErrorCode code = validator.AddManifest(manifest, error_message, diagnostic);
            if (code != ErrorCode::SUCCESS) return code;
        }
    }

    // 合并结果与诊断先在工作副本上构建，全部成功后再交换到输出参数，
    // 保持"失败不污染输出"的既有失败模式。
    std::vector<u32> ids(0);
    for (const WorldPackageManifest& manifest : base.manifests) ids.push_back(manifest.package_id);
    for (const WorldPackageManifest& manifest : local.manifests) ids.push_back(manifest.package_id);
    for (const WorldPackageManifest& manifest : remote.manifests) ids.push_back(manifest.package_id);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

    std::vector<WorldPackageManifest> merged_manifests(0);
    std::vector<WorldPackageDraftMergeDiagnostic> merged_diagnostics(0);
    merged_manifests.reserve(ids.size());
    merged_diagnostics.reserve(ids.size());

    for (u32 package_id : ids) {
        const WorldPackageManifest* base_entry = FindManifest(base.manifests, package_id);
        const WorldPackageManifest* local_entry = FindManifest(local.manifests, package_id);
        const WorldPackageManifest* remote_entry = FindManifest(remote.manifests, package_id);

        WorldPackageDraftMergeDiagnostic diagnostic_entry;
        diagnostic_entry.package_id = package_id;
        if (base_entry != nullptr) diagnostic_entry.base_version = base_entry->version;
        if (local_entry != nullptr) diagnostic_entry.local_version = local_entry->version;
        if (remote_entry != nullptr) diagnostic_entry.remote_version = remote_entry->version;

        // 空端点也是候选删除；先判断双方相同和真正单侧修改，再裁定冲突。
        const WorldPackageManifest* selected = nullptr;
        if (OptionalManifestEquals(local_entry, remote_entry)) selected = local_entry;
        else if (OptionalManifestEquals(local_entry, base_entry)) selected = remote_entry;
        else if (OptionalManifestEquals(remote_entry, base_entry)) selected = local_entry;
        else {
            diagnostic_entry.conflict_kind = ClassifyConflict(local_entry, remote_entry);
            if (strategy == WorldPackageDraftMergeStrategy::REJECT) {
                return Fail(ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_CONFLICT,
                            "作者草稿两端作出不同修改，REJECT 拒绝整次采用",
                            error_message, diagnostic);
            }
            selected = strategy == WorldPackageDraftMergeStrategy::KEEP_LOCAL ? local_entry : remote_entry;
        }
        if (selected != nullptr) {
            merged_manifests.push_back(*selected);
            diagnostic_entry.selected = true;
            diagnostic_entry.resolved_version = selected->version;
        }
        merged_diagnostics.push_back(diagnostic_entry);
    }

    // 7. 合并结果容量检查。
    if (merged_manifests.size() > kWorldPackageMaxManifests) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_VERSION_INVALID,
            "作者草稿合并结果超出清单容量上限",
            error_message,
            diagnostic
        );
    }

    // 全部成功再交换输出，避免中途失败污染调用方状态。
    output_manifests->swap(merged_manifests);
    output_diagnostics->swap(merged_diagnostics);
    return ErrorCode::SUCCESS;
}

bool WorldPackageDraftMerger::ValidateDocument(
        const WorldPackageDraftDocument& document
    ) noexcept {
    return document.schema_version == kWorldPackageDraftSchemaVersion &&
        document.draft_id != 0 &&
        document.revision != 0 &&
        document.manifests.size() <= kWorldPackageMaxManifests;
}

bool WorldPackageDraftMerger::HasDuplicatePackageId(
        const std::vector<WorldPackageManifest>& manifests
    ) {
    std::vector<u32> ids(0);
    ids.reserve(manifests.size());
    for (const WorldPackageManifest& manifest : manifests) {
        ids.push_back(manifest.package_id);
    }
    std::sort(ids.begin(), ids.end());
    return std::adjacent_find(ids.begin(), ids.end()) != ids.end();
}

const WorldPackageManifest* WorldPackageDraftMerger::FindManifest(
        const std::vector<WorldPackageManifest>& manifests,
        u32 package_id
    ) noexcept {
    for (const WorldPackageManifest& manifest : manifests) {
        if (manifest.package_id == package_id) return &manifest;
    }
    return nullptr;
}

bool WorldPackageDraftMerger::ManifestEquals(
        const WorldPackageManifest& a, const WorldPackageManifest& b
    ) noexcept {
    return a.package_id == b.package_id && a.version == b.version && a.role == b.role &&
        a.definition_version == b.definition_version && a.time_domain_version == b.time_domain_version &&
        !DependenciesDiffer(a, b) && !SourceDescriptorsDiffer(a, b) && !FieldSourcesDiffer(a, b);
}

bool WorldPackageDraftMerger::OptionalManifestEquals(
        const WorldPackageManifest* a, const WorldPackageManifest* b
    ) noexcept {
    return a == nullptr || b == nullptr ? a == b : ManifestEquals(*a, *b);
}

bool WorldPackageDraftMerger::DependenciesDiffer(
        const WorldPackageManifest& a, const WorldPackageManifest& b
    ) noexcept {
    if (a.dependency_count != b.dependency_count) return true;
    for (std::size_t i = 0; i < a.dependency_count; ++i) {
        const auto& left = a.dependencies[i];
        const WorldPackageDependency* right = nullptr;
        for (std::size_t j = 0; j < b.dependency_count; ++j)
            if (b.dependencies[j].package_id == left.package_id) { right = &b.dependencies[j]; break; }
        if (right == nullptr || left.constraint != right->constraint || left.version != right->version) return true;
    }
    return false;
}

bool WorldPackageDraftMerger::SourceDescriptorsDiffer(
        const WorldPackageManifest& a, const WorldPackageManifest& b
    ) noexcept {
    if (a.source_count != b.source_count) return true;
    for (std::size_t i = 0; i < a.source_count; ++i) {
        const auto& left = a.source_descriptors[i];
        const WorldPackageSourceDescriptor* right = nullptr;
        for (std::size_t j = 0; j < b.source_count; ++j)
            if (b.source_descriptors[j].source_id == left.source_id) { right = &b.source_descriptors[j]; break; }
        if (right == nullptr || left.provider_package_id != right->provider_package_id ||
            left.kind != right->kind || left.source_version != right->source_version ||
            left.declaration_fingerprint != right->declaration_fingerprint) return true;
    }
    return false;
}

bool WorldPackageDraftMerger::FieldSourcesDiffer(
        const WorldPackageManifest& a, const WorldPackageManifest& b
    ) noexcept {
    if (a.field_source_count != b.field_source_count) return true;
    for (std::size_t i = 0; i < a.field_source_count; ++i) {
        const auto& left = a.field_sources[i];
        const WorldPackageFieldSourceBinding* right = nullptr;
        for (std::size_t j = 0; j < b.field_source_count; ++j)
            if (b.field_sources[j].field_id == left.field_id) { right = &b.field_sources[j]; break; }
        if (right == nullptr || left.source_id != right->source_id ||
            left.field_declaration_fingerprint != right->field_declaration_fingerprint) return true;
    }
    return false;
}

WorldPackageDraftMergeConflictKind WorldPackageDraftMerger::ClassifyConflict(
        const WorldPackageManifest* local, const WorldPackageManifest* remote
    ) noexcept {
    if (local == nullptr || remote == nullptr) return WorldPackageDraftMergeConflictKind::DELETE_MODIFY_CONFLICT;
    if (local->version != remote->version) return WorldPackageDraftMergeConflictKind::VERSION_CONFLICT;
    if (local->role != remote->role) return WorldPackageDraftMergeConflictKind::ROLE_CONFLICT;
    if (DependenciesDiffer(*local, *remote)) return WorldPackageDraftMergeConflictKind::DEPENDENCY_CONFLICT;
    if (FieldSourcesDiffer(*local, *remote)) return WorldPackageDraftMergeConflictKind::FIELD_SOURCE_CONFLICT;
    return WorldPackageDraftMergeConflictKind::METADATA_CONFLICT;
}

ErrorCode WorldPackageDraftMerger::Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic
    ) {
    if (error_message != nullptr) *error_message = message;
    if (diagnostic != nullptr) {
        *diagnostic = WorldPackageDiagnostic{};
        diagnostic->kind = WorldPackageDiagnosticKind::INTERNAL_REFERENCE;
        diagnostic->code = code;
        diagnostic->message = message;
        diagnostic->remediation = "修正作者草稿后重新提交合并";
    }
    return code;
}

WorldPackageDraft::WorldPackageDraft(u64 draft_id): draft_id_(draft_id == 0 ? 1 : draft_id) {}

ErrorCode WorldPackageDraft::AddManifest(
        const WorldPackageManifest& manifest,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    WorldPackageLockResolver validator;
    for (const WorldPackageManifest& existing : manifests_) {
        const ErrorCode existing_code = validator.AddManifest(existing);
        if (existing_code != ErrorCode::SUCCESS) {
            return Fail(
                existing_code,
                "作者草稿中的既有清单无法再次校验",
                error_message,
                diagnostic
            );
        }
    }
    const ErrorCode code = validator.AddManifest(manifest, error_message, diagnostic);
    if (code != ErrorCode::SUCCESS) return code;
    if (!EnsureRevisionAvailable(error_message, diagnostic)) return last_error_;
    if (!EnsureHistoryAvailable(error_message, diagnostic)) return last_error_;
    try {
        std::vector<WorldPackageManifest> next = manifests_;
        next.push_back(manifest);
        undo_history_.push_back(manifests_);
        redo_history_.clear();
        manifests_.swap(next);
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
            "作者草稿撤销历史或清单分配失败",
            error_message,
            diagnostic
        );
    }
    ++revision_;
    last_error_ = ErrorCode::SUCCESS;
    InvalidateLock();
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageDraft::ReplaceManifest(
        const WorldPackageManifest& manifest,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    const auto target = std::find_if(
        manifests_.begin(),
        manifests_.end(),
        [package_id = manifest.package_id](const WorldPackageManifest& existing) {
            return existing.package_id == package_id;
        }
    );
    if (target == manifests_.end()) {
        return Fail(
            ErrorCode::ERR_WORLD_DEFINITION_INVALID,
            "作者草稿中没有可替换的世界包清单",
            error_message,
            diagnostic
        );
    }

    WorldPackageLockResolver validator;
    for (const WorldPackageManifest& existing : manifests_) {
        if (&existing == &*target) continue;
        const ErrorCode existing_code = validator.AddManifest(existing);
        if (existing_code != ErrorCode::SUCCESS) {
            return Fail(
                existing_code,
                "作者草稿中的既有清单无法再次校验",
                error_message,
                diagnostic
            );
        }
    }
    const ErrorCode code = validator.AddManifest(manifest, error_message, diagnostic);
    if (code != ErrorCode::SUCCESS) return code;
    if (!EnsureRevisionAvailable(error_message, diagnostic)) return last_error_;
    if (!EnsureHistoryAvailable(error_message, diagnostic)) return last_error_;
    try {
        std::vector<WorldPackageManifest> next = manifests_;
        const auto next_target = std::find_if(
            next.begin(),
            next.end(),
            [package_id = manifest.package_id](const WorldPackageManifest& existing) {
                return existing.package_id == package_id;
            }
        );
        if (next_target == next.end()) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                "作者草稿替换目标在提交前消失",
                error_message,
                diagnostic
            );
        }
        *next_target = manifest;
        undo_history_.push_back(manifests_);
        redo_history_.clear();
        manifests_.swap(next);
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
            "作者草稿撤销历史或清单分配失败",
            error_message,
            diagnostic
        );
    }
    ++revision_;
    last_error_ = ErrorCode::SUCCESS;
    InvalidateLock();
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageDraft::Clear() noexcept {
    if (revision_ == std::numeric_limits<u64>::max()) {
        last_error_ = ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
        return last_error_;
    }
    manifests_.clear();
    DiscardHistory();
    InvalidateLock();
    ++revision_;
    last_error_ = ErrorCode::SUCCESS;
    return ErrorCode::SUCCESS;
}

void WorldPackageDraft::DiscardHistory() noexcept {
    undo_history_.clear();
    redo_history_.clear();
}

ErrorCode WorldPackageDraft::Undo(
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    if (undo_history_.empty()) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_HISTORY_EMPTY,
            "作者草稿没有可撤销的编辑",
            error_message,
            diagnostic
        );
    }
    if (!EnsureRevisionAvailable(error_message, diagnostic)) return last_error_;
    try {
        redo_history_.push_back(manifests_);
        manifests_.swap(undo_history_.back());
        undo_history_.pop_back();
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
            "作者草稿重做历史分配失败",
            error_message,
            diagnostic
        );
    }
    ++revision_;
    last_error_ = ErrorCode::SUCCESS;
    InvalidateLock();
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageDraft::Redo(
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    if (redo_history_.empty()) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_HISTORY_EMPTY,
            "作者草稿没有可重做的编辑",
            error_message,
            diagnostic
        );
    }
    if (!EnsureRevisionAvailable(error_message, diagnostic)) return last_error_;
    try {
        undo_history_.push_back(manifests_);
        manifests_.swap(redo_history_.back());
        redo_history_.pop_back();
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
            "作者草稿撤销历史分配失败",
            error_message,
            diagnostic
        );
    }
    ++revision_;
    last_error_ = ErrorCode::SUCCESS;
    InvalidateLock();
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageDraft::ResolveLock(
        std::vector<WorldPackageLockEntry>* output,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_DEFINITION_INVALID,
            "作者草稿锁定输出不能为空",
            error_message,
            diagnostic
        );
    }
    if (manifests_.empty()) {
        return Fail(
            ErrorCode::ERR_WORLD_DEFINITION_INVALID,
            "作者草稿没有可锁定的世界包清单",
            error_message,
            diagnostic
        );
    }
    WorldPackageLockResolver resolver;
    for (const WorldPackageManifest& manifest : manifests_) {
        const ErrorCode add_code = resolver.AddManifest(manifest);
        if (add_code != ErrorCode::SUCCESS) {
            return Fail(
                add_code,
                "作者草稿清单无法进入锁定解析器",
                error_message,
                diagnostic
            );
        }
    }

    std::vector<WorldPackageLockEntry> resolved(0);
    const ErrorCode resolve_code = resolver.Resolve(
        &resolved,
        error_message,
        diagnostic
    );
    if (resolve_code != ErrorCode::SUCCESS) return resolve_code;
    const u64 fingerprint = ComputeWorldPackageLockFingerprint(
        std::span<const WorldPackageLockEntry>(resolved.data(), resolved.size())
    );
    if (fingerprint == 0) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
            "作者草稿锁定结果缺少有效指纹",
            error_message,
            diagnostic
        );
    }
    // 两份交付副本先完成分配，再用不分配的交换共同采用锁定和输出。
    auto owned_entries = resolved;
    locked_entries_.swap(owned_entries);
    output->swap(resolved);
    lock_fingerprint_ = fingerprint;
    locked_ = true;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageDraft::CreatePreviewCheckpoint(
        u64 scenario_seed,
        u64 world_id,
        u64 branch_id,
        u32 time_domain,
        u64 definition_version,
        u64 time_domain_version,
        u64 preview_revision,
        WorldPackagePreviewPhase phase,
        const std::vector<u64>& retained_query_ids,
        WorldPackagePreviewCheckpoint* output,
        std::string* error_message) const {
    if (output == nullptr) {
        return FailConst(
            ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
            "作者草稿预览输出不能为空",
            error_message
        );
    }
    if (!locked_) {
        return FailConst(
            ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
            "作者草稿尚未成功锁定，不能创建预览检查点",
            error_message
        );
    }
    WorldPackagePreviewCheckpoint checkpoint;
    checkpoint.lock_fingerprint = lock_fingerprint_;
    checkpoint.scenario_seed = scenario_seed;
    checkpoint.world_id = world_id;
    checkpoint.branch_id = branch_id;
    checkpoint.time_domain = time_domain;
    checkpoint.definition_version = definition_version;
    checkpoint.time_domain_version = time_domain_version;
    checkpoint.preview_revision = preview_revision;
    checkpoint.phase = phase;
    checkpoint.retained_query_ids = retained_query_ids;
    std::vector<u8> ignored_encoding(0);
    const ErrorCode validation = WorldPackagePreviewCodec::Encode(
        checkpoint,
        &ignored_encoding,
        error_message
    );
    if (validation != ErrorCode::SUCCESS) return validation;
    output->retained_query_ids.swap(checkpoint.retained_query_ids);
    output->schema_version = checkpoint.schema_version;
    output->lock_fingerprint = checkpoint.lock_fingerprint;
    output->scenario_seed = checkpoint.scenario_seed;
    output->world_id = checkpoint.world_id;
    output->branch_id = checkpoint.branch_id;
    output->time_domain = checkpoint.time_domain;
    output->definition_version = checkpoint.definition_version;
    output->time_domain_version = checkpoint.time_domain_version;
    output->preview_revision = checkpoint.preview_revision;
    output->phase = checkpoint.phase;
    return ErrorCode::SUCCESS;
}

std::span<const WorldPackageLockEntry> WorldPackageDraft::LockedEntries() const noexcept {
    return std::span<const WorldPackageLockEntry>(
        locked_entries_.data(),
        locked_entries_.size()
    );
}

ErrorCode WorldPackageDraft::ExportDocument(
        WorldPackageDraftDocument* output,
        std::string* error_message) const {
    if (output == nullptr) {
        return FailConst(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
            "作者草稿文档输出不能为空",
            error_message
        );
    }
    try {
        WorldPackageDraftDocument document;
        document.draft_id = draft_id_;
        document.revision = revision_;
        document.manifests = manifests_;
        output->manifests.swap(document.manifests);
        output->schema_version = document.schema_version;
        output->draft_id = document.draft_id;
        output->revision = document.revision;
        return ErrorCode::SUCCESS;
    } catch (...) {
        return FailConst(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
            "作者草稿文档导出分配失败",
            error_message
        );
    }
}

ErrorCode WorldPackageDraft::MergeRemoteDocument(
        const WorldPackageDraftDocument& base,
        const WorldPackageDraftDocument& remote,
        WorldPackageDraftMergeStrategy strategy,
        std::vector<WorldPackageDraftMergeDiagnostic>* output_diagnostics,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    if (output_diagnostics == nullptr) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_CONFLICT,
                    "作者草稿合并诊断输出不能为空", error_message, diagnostic);
    }
    if (!EnsureRevisionAvailable(error_message, diagnostic)) return last_error_;
    WorldPackageDraftDocument local;
    const ErrorCode local_code = ExportDocument(&local, error_message);
    if (local_code != ErrorCode::SUCCESS) return local_code;

    std::vector<WorldPackageManifest> merged(0);
    std::vector<WorldPackageDraftMergeDiagnostic> prepared_diagnostics(0);
    const ErrorCode merge_code = WorldPackageDraftMerger::Merge(
        base,
        local,
        remote,
        strategy,
        &merged,
        &prepared_diagnostics,
        error_message,
        diagnostic
    );
    if (merge_code != ErrorCode::SUCCESS) return merge_code;

    WorldPackageDraftDocument merged_document;
    merged_document.schema_version = kWorldPackageDraftSchemaVersion;
    merged_document.draft_id = local.draft_id;
    merged_document.revision = local.revision + 1;
    merged_document.manifests.swap(merged);
    const auto import_code = ImportDocument(merged_document, error_message, diagnostic);
    if (import_code != ErrorCode::SUCCESS) return import_code;
    // 导入失败不能先交付成功诊断；最后的交换不分配。
    output_diagnostics->swap(prepared_diagnostics);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageDraft::MergeRemoteDocumentDryRun(
        const WorldPackageDraftDocument& base,
        const WorldPackageDraftDocument& remote,
        WorldPackageDraftMergeStrategy strategy,
        std::vector<WorldPackageManifest>* output_manifests,
        std::vector<WorldPackageDraftMergeDiagnostic>* output_diagnostics,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) const {
    WorldPackageDraftDocument local;
    const ErrorCode local_code = ExportDocument(&local, error_message);
    if (local_code != ErrorCode::SUCCESS) return local_code;
    return WorldPackageDraftMerger::Merge(
        base,
        local,
        remote,
        strategy,
        output_manifests,
        output_diagnostics,
        error_message,
        diagnostic
    );
}

ErrorCode WorldPackageDraft::ImportDocument(
        const WorldPackageDraftDocument& document,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    if (document.schema_version != kWorldPackageDraftSchemaVersion) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_VERSION,
            "作者草稿文档版本不受当前读取器支持",
            error_message,
            diagnostic
        );
    }
    if (document.draft_id == 0 || document.revision == 0 ||
        document.manifests.size() > kWorldPackageMaxManifests) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
            "作者草稿文档标识、修订或清单数量无效",
            error_message,
            diagnostic
        );
    }
    WorldPackageLockResolver validator;
    for (const WorldPackageManifest& manifest : document.manifests) {
        const ErrorCode code = validator.AddManifest(
            manifest,
            error_message,
            diagnostic
        );
        if (code != ErrorCode::SUCCESS) return code;
    }
    try {
        std::vector<WorldPackageManifest> imported = document.manifests;
        manifests_ = std::move(imported);
        draft_id_ = document.draft_id;
        revision_ = document.revision;
        undo_history_.clear();
        redo_history_.clear();
        InvalidateLock();
        last_error_ = ErrorCode::SUCCESS;
        return ErrorCode::SUCCESS;
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
            "作者草稿文档导入分配失败",
            error_message,
            diagnostic
        );
    }
}

bool WorldPackageDraft::EnsureHistoryAvailable(
        std::string* error_message, WorldPackageDiagnostic* diagnostic
    ) {
    // 新编辑将丢弃重做栈；只有即将保留的撤销栈决定是否满额。
    if (undo_history_.size() < kWorldPackageDraftMaxHistoryEntries) return true;
    last_error_ = ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID;
    (void)Fail(last_error_, "作者草稿历史容量已满，请显式放弃历史或撤销后编辑",
               error_message, diagnostic);
    return false;
}

bool WorldPackageDraft::EnsureRevisionAvailable(
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic
    ) {
    if (revision_ == std::numeric_limits<u64>::max()) {
        last_error_ = ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
        (void)Fail(
            last_error_,
            "作者草稿修订序列已耗尽",
            error_message,
            diagnostic
        );
        return false;
    }
    last_error_ = ErrorCode::SUCCESS;
    return true;
}

void WorldPackageDraft::InvalidateLock() noexcept {
    locked_ = false;
    lock_fingerprint_ = 0;
    locked_entries_.clear();
}

ErrorCode WorldPackageDraft::Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic
    ) {
    if (error_message != nullptr) *error_message = message;
    if (diagnostic != nullptr) {
        *diagnostic = WorldPackageDiagnostic{};
        diagnostic->kind = WorldPackageDiagnosticKind::INTERNAL_REFERENCE;
        diagnostic->code = code;
        diagnostic->message = message;
        diagnostic->remediation = "修正作者草稿后重新提交";
    }
    return code;
}

ErrorCode WorldPackageDraft::FailConst(
        ErrorCode code,
        const char* message,
        std::string* error_message
    ) {
    if (error_message != nullptr) *error_message = message;
    return code;
}

} // namespace worldloom::package
