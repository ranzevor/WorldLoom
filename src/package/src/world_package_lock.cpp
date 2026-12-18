#include <worldloom/package/world_package_lock.hpp>

namespace worldloom::package {

ErrorCode WorldPackageLockResolver::AddManifest(
        const WorldPackageManifest& manifest,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    ResetDiagnostic(diagnostic);
    const ErrorCode validation = ValidateManifest(manifest, error_message);
    if (validation != ErrorCode::SUCCESS) {
        FillDiagnostic(
            diagnostic,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            validation,
            manifest.package_id,
            0,
            0xFF,
            0xFF,
            error_message != nullptr ? *error_message : "世界包清单结构无效",
            "修正清单字段、来源描述或依赖声明后重新提交"
        );
        return validation;
    }
    for (const WorldPackageManifest& existing : manifests_) {
        if (existing.package_id == manifest.package_id) {
            if (error_message != nullptr) *error_message = "世界包标识重复";
            FillDiagnostic(
                diagnostic,
                WorldPackageDiagnosticKind::DUPLICATE_PACKAGE,
                ErrorCode::ERR_WORLD_PACKAGE_LOCK_CONFLICT,
                manifest.package_id,
                manifest.package_id,
                0xFF,
                0xFF,
                "世界包标识重复",
                "保留一个清单或为新清单分配稳定标识"
            );
            return ErrorCode::ERR_WORLD_PACKAGE_LOCK_CONFLICT;
        }
    }
    if (manifests_.size() >= kWorldPackageMaxManifests) {
        if (error_message != nullptr) *error_message = "世界包锁定集超过容量上限";
        FillDiagnostic(
            diagnostic,
            WorldPackageDiagnosticKind::CAPACITY_EXCEEDED,
            ErrorCode::ERR_WORLD_PACKAGE_LOCK_CONFLICT,
            manifest.package_id,
            0,
            0xFF,
            0xFF,
            "世界包锁定集超过容量上限",
            "拆分作者清单或提升实现容量后重新解析"
        );
        return ErrorCode::ERR_WORLD_PACKAGE_LOCK_CONFLICT;
    }
    manifests_.push_back(manifest);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageLockResolver::Resolve(
        std::vector<WorldPackageLockEntry>* output,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) const {
    ResetDiagnostic(diagnostic);
    if (output == nullptr) {
        if (error_message != nullptr) *error_message = "世界包锁定输出不能为空";
        FillDiagnostic(
            diagnostic,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            ErrorCode::ERR_WORLD_DEFINITION_INVALID,
            0,
            0,
            0xFF,
            0xFF,
            "世界包锁定输出不能为空",
            "提供可写的锁定输出容器"
        );
        return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
    }

    std::vector<std::size_t> sorted_indices = std::vector<std::size_t>(0);
    sorted_indices.reserve(manifests_.size());
    for (std::size_t index = 0; index < manifests_.size(); ++index) {
        sorted_indices.push_back(index);
    }
    std::sort(
        sorted_indices.begin(),
        sorted_indices.end(),
        [this](std::size_t left, std::size_t right) {
            return manifests_[left].package_id < manifests_[right].package_id;
        }
    );

    for (const std::size_t index : sorted_indices) {
        const WorldPackageManifest& manifest = manifests_[index];
        for (std::size_t source_index = 0;
             source_index < manifest.source_count;
             ++source_index) {
            const u32 provider_package_id =
                manifest.source_descriptors[source_index].provider_package_id;
            if (provider_package_id == 0 || provider_package_id == manifest.package_id) {
                continue;
            }
            const auto provider = std::find_if(
                manifests_.begin(),
                manifests_.end(),
                [provider_package_id](const WorldPackageManifest& candidate) {
                    return candidate.package_id == provider_package_id;
                }
            );
            if (provider == manifests_.end()) {
                if (error_message != nullptr) {
                    *error_message = "世界包来源描述的提供包缺失";
                }
                FillDiagnostic(
                    diagnostic,
                    WorldPackageDiagnosticKind::SOURCE_PROVIDER_MISSING,
                    ErrorCode::ERR_MOD_DEPENDENCY_MISSING,
                    manifest.package_id,
                    provider_package_id,
                    0xFF,
                    static_cast<u8>(source_index),
                    "世界包来源描述的提供包缺失",
                    "添加提供包清单或修改来源描述的提供包标识"
                );
                return ErrorCode::ERR_MOD_DEPENDENCY_MISSING;
            }
        }
    }

    for (const std::size_t index : sorted_indices) {
        const WorldPackageManifest& manifest = manifests_[index];
        for (std::size_t dependency_index = 0;
             dependency_index < manifest.dependency_count;
             ++dependency_index) {
            const WorldPackageDependency& dependency =
                manifest.dependencies[dependency_index];
            const auto target = std::find_if(
                manifests_.begin(),
                manifests_.end(),
                [dependency](const WorldPackageManifest& candidate) {
                    return candidate.package_id == dependency.package_id;
                }
            );
            if (target == manifests_.end()) {
                if (error_message != nullptr) *error_message = "世界包依赖缺失";
                FillDiagnostic(
                    diagnostic,
                    WorldPackageDiagnosticKind::DEPENDENCY_MISSING,
                    ErrorCode::ERR_MOD_DEPENDENCY_MISSING,
                    manifest.package_id,
                    dependency.package_id,
                    static_cast<u8>(dependency_index),
                    0xFF,
                    "世界包依赖缺失",
                    "添加被依赖包或删除该依赖声明"
                );
                return ErrorCode::ERR_MOD_DEPENDENCY_MISSING;
            }
            if (!SemVerDependencyResolver<kWorldPackageMaxManifests>::CheckVersionConstraint(
                    target->version,
                    dependency.constraint,
                    dependency.version
                )) {
                if (error_message != nullptr) *error_message = "世界包依赖版本不满足约束";
                FillDiagnostic(
                    diagnostic,
                    WorldPackageDiagnosticKind::VERSION_CONFLICT,
                    ErrorCode::ERR_SEMVER_UNRESOLVABLE_CONSTRAINT,
                    manifest.package_id,
                    dependency.package_id,
                    static_cast<u8>(dependency_index),
                    0xFF,
                    "世界包依赖版本不满足约束",
                    "调整依赖版本范围或提供满足约束的包版本"
                );
                return ErrorCode::ERR_SEMVER_UNRESOLVABLE_CONSTRAINT;
            }
        }
    }

    SemVerDependencyResolver<kWorldPackageMaxManifests> resolver;
    for (const std::size_t index : sorted_indices) {
        const WorldPackageManifest& manifest = manifests_[index];
        ModManifestNodePOD node{};
        node.mod_id = manifest.package_id;
        node.version = manifest.version;
        node.dependency_count = manifest.dependency_count;
        for (std::size_t dependency_index = 0;
             dependency_index < manifest.dependency_count;
             ++dependency_index) {
            const WorldPackageDependency& dependency =
                manifest.dependencies[dependency_index];
            node.dependencies[dependency_index] = ModDependencyEdgePOD{
                .target_mod_id = dependency.package_id,
                .constraint_op = dependency.constraint,
                .target_version = dependency.version
            };
        }
        if (!resolver.AddModManifest(node)) {
            if (error_message != nullptr) *error_message = "世界包依赖解析器容量不足";
            return resolver.GetLastErrorCode();
        }
    }

    std::array<u32, kWorldPackageMaxManifests> load_order{};
    std::size_t load_order_count = 0;
    if (!resolver.ResolveLoadOrder(load_order, load_order_count)) {
        if (error_message != nullptr) {
            *error_message = "世界包依赖缺失、版本不满足或存在循环";
        }
        const ErrorCode resolver_error = resolver.GetLastErrorCode();
        FillDiagnostic(
            diagnostic,
            resolver_error == ErrorCode::ERR_SEMVER_CYCLIC_DEPENDENCY
                ? WorldPackageDiagnosticKind::CYCLIC_DEPENDENCY
                : WorldPackageDiagnosticKind::INTERNAL_REFERENCE,
            resolver_error,
            0,
            0,
            0xFF,
            0xFF,
            error_message != nullptr
                ? *error_message
                : "世界包依赖缺失、版本不满足或存在循环",
            resolver_error == ErrorCode::ERR_SEMVER_CYCLIC_DEPENDENCY
                ? "拆分循环依赖或引入明确的分层边界"
                : "检查依赖解析器容量和清单输入"
        );
        return resolver_error;
    }

    std::vector<WorldPackageLockEntry> resolved = std::vector<WorldPackageLockEntry>(0);
    resolved.reserve(load_order_count);
    for (std::size_t order_index = 0; order_index < load_order_count; ++order_index) {
        const u32 package_id = load_order[order_index];
        const auto it = std::find_if(
            manifests_.begin(),
            manifests_.end(),
            [package_id](const WorldPackageManifest& manifest) {
                return manifest.package_id == package_id;
            }
        );
        if (it == manifests_.end()) {
            if (error_message != nullptr) *error_message = "依赖解析结果无法回指世界包";
            FillDiagnostic(
                diagnostic,
                WorldPackageDiagnosticKind::INTERNAL_REFERENCE,
                ErrorCode::ERR_WORLD_PACKAGE_LOCK_CONFLICT,
                0,
                package_id,
                0xFF,
                0xFF,
                "依赖解析结果无法回指世界包",
                "检查清单标识和解析器输出是否保持一致"
            );
            return ErrorCode::ERR_WORLD_PACKAGE_LOCK_CONFLICT;
        }
        resolved.push_back(WorldPackageLockEntry{
            .package_id = it->package_id,
            .version = it->version,
            .role = it->role,
            .definition_version = it->definition_version,
            .time_domain_version = it->time_domain_version,
            .source_descriptor_fingerprint =
                ComputeWorldPackageSourceMetadataFingerprint(
                    std::span<const WorldPackageSourceDescriptor>(
                        it->source_descriptors.data(), it->source_count
                    ),
                    std::span<const WorldPackageFieldSourceBinding>(
                        it->field_sources.data(), it->field_source_count
                    )
                )
        });
    }
    *output = std::move(resolved);
    return ErrorCode::SUCCESS;
}

void WorldPackageLockResolver::ResetDiagnostic(WorldPackageDiagnostic* diagnostic) {
    if (diagnostic != nullptr) *diagnostic = WorldPackageDiagnostic{};
}

void WorldPackageLockResolver::FillDiagnostic(
        WorldPackageDiagnostic* diagnostic,
        WorldPackageDiagnosticKind kind,
        ErrorCode code,
        u32 package_id,
        u32 related_package_id,
        u8 dependency_index,
        u8 source_index,
        const std::string& message,
        const char* remediation
    ) {
    if (diagnostic == nullptr) return;
    diagnostic->kind = kind;
    diagnostic->code = code;
    diagnostic->package_id = package_id;
    diagnostic->related_package_id = related_package_id;
    diagnostic->dependency_index = dependency_index;
    diagnostic->source_index = source_index;
    diagnostic->message = message;
    diagnostic->remediation = remediation != nullptr ? remediation : "";
}

ErrorCode WorldPackageLockResolver::ValidateManifest(
        const WorldPackageManifest& manifest,
        std::string* error_message
    ) {
    const auto fail = [error_message](const char* message) {
        if (error_message != nullptr) *error_message = message;
        return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
    };
    if (manifest.package_id == 0 || manifest.dependency_count > kWorldPackageMaxDependencies ||
        manifest.source_count > kWorldPackageMaxSourceDescriptors ||
        manifest.field_source_count > kWorldPackageMaxFieldSourceBindings ||
        manifest.definition_version == 0 || manifest.time_domain_version == 0) {
        return fail("世界包标识、依赖数量或版本元数据无效");
    }
    const u8 role = static_cast<u8>(manifest.role);
    if (role < static_cast<u8>(WorldPackageRole::FOUNDATION) ||
        role > static_cast<u8>(WorldPackageRole::PRESENTATION)) {
        return fail("世界包角色无效");
    }
    for (std::size_t index = 0; index < manifest.dependency_count; ++index) {
        const WorldPackageDependency& dependency = manifest.dependencies[index];
        if (dependency.package_id == 0 || dependency.package_id == manifest.package_id) {
            return fail("世界包依赖标识无效或形成自依赖");
        }
        const u8 constraint = static_cast<u8>(dependency.constraint);
        if (constraint < static_cast<u8>(ConstraintOp::OP_EXACT) ||
            constraint > static_cast<u8>(ConstraintOp::OP_TILDE)) {
            return fail("世界包依赖版本约束无效");
        }
        for (std::size_t previous = 0; previous < index; ++previous) {
            if (manifest.dependencies[previous].package_id == dependency.package_id) {
                return fail("世界包依赖标识重复");
            }
        }
    }
    for (std::size_t index = 0; index < manifest.source_count; ++index) {
        const WorldPackageSourceDescriptor& descriptor = manifest.source_descriptors[index];
        const u8 kind = static_cast<u8>(descriptor.kind);
        if (descriptor.source_id == 0 || descriptor.source_version == 0 ||
            descriptor.declaration_fingerprint == 0 ||
            kind < static_cast<u8>(WorldPackageSourceKind::CONCEPT) ||
            kind > static_cast<u8>(WorldPackageSourceKind::PRESENTATION)) {
            return fail("世界包来源描述标识、版本、指纹或类型无效");
        }
        for (std::size_t previous = 0; previous < index; ++previous) {
            if (manifest.source_descriptors[previous].source_id == descriptor.source_id) {
                return fail("世界包来源描述标识重复");
            }
        }
    }
    for (std::size_t index = 0; index < manifest.field_source_count; ++index) {
        const WorldPackageFieldSourceBinding& binding = manifest.field_sources[index];
        if (binding.field_id == 0 || binding.source_id == 0 ||
            binding.field_declaration_fingerprint == 0) {
            return fail("世界包字段来源绑定标识或指纹无效");
        }
        const auto source = std::find_if(
            manifest.source_descriptors.begin(),
            manifest.source_descriptors.begin() + manifest.source_count,
            [source_id = binding.source_id](const WorldPackageSourceDescriptor& descriptor) {
                return descriptor.source_id == source_id;
            }
        );
        if (source == manifest.source_descriptors.begin() + manifest.source_count) {
            return fail("世界包字段来源绑定无法回指来源描述");
        }
        for (std::size_t previous = 0; previous < index; ++previous) {
            if (manifest.field_sources[previous].field_id == binding.field_id) {
                return fail("世界包字段来源标识重复");
            }
        }
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageSourceExplainer::ExplainField(
        std::span<const WorldPackageManifest> manifests,
        std::span<const WorldPackageLockEntry> lock_entries,
        u64 expected_lock_fingerprint,
        u64 field_id,
        std::vector<WorldPackageFieldSourceExplanation>* output,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic,
        const WorldPackageFieldValueSet* value_set,
        const WorldPackageFieldContentIndex* content_index) {
    ResetDiagnostic(diagnostic);
    if (output == nullptr || field_id == 0 || lock_entries.empty() ||
        lock_entries.size() > kWorldPackageMaxManifests ||
        expected_lock_fingerprint == 0) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            0,
            0,
            "字段来源解释输入为空或锁定指纹无效",
            "提供非零字段标识、锁定集和锁定集指纹",
            error_message,
            diagnostic
        );
    }
    if (ComputeWorldPackageLockFingerprint(lock_entries) != expected_lock_fingerprint) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
            WorldPackageDiagnosticKind::INTERNAL_REFERENCE,
            0,
            0,
            "字段来源解释使用的锁定指纹与条目不匹配",
            "重新解析清单并使用同一锁定集进行解释",
            error_message,
            diagnostic
        );
    }
    // 容量校验：快照集合不合并到锁指纹，只用于进程内解释。
    // 校验失败沿用 ERR_WORLD_PACKAGE_LOCK_INVALID，避免污染既有判定式。
    if (value_set != nullptr) {
        if (value_set->snapshots.size() > kWorldPackageMaxFieldSourceBindings) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                WorldPackageDiagnosticKind::INVALID_MANIFEST,
                0,
                0,
                "字段值快照集合超过容量上限",
                "拆分快照集合或提升实现容量后重试",
                error_message,
                diagnostic
            );
        }
        for (std::size_t snapshot_index = 0; snapshot_index < value_set->snapshots.size();
             ++snapshot_index) {
            const WorldPackageFieldValueSnapshot& snapshot =
                value_set->snapshots[snapshot_index];
            const u8 kind_value = static_cast<u8>(snapshot.kind);
            if (snapshot.field_id == 0 ||
                kind_value < static_cast<u8>(WorldPackageFieldValueKind::NONE) ||
                kind_value > static_cast<u8>(WorldPackageFieldValueKind::BYTES)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    WorldPackageDiagnosticKind::INVALID_MANIFEST,
                    0,
                    0,
                    "字段值快照标识或类型无效",
                    "使用非零字段标识和已定义的快照类型",
                    error_message,
                    diagnostic
                );
            }
            if ((snapshot.kind == WorldPackageFieldValueKind::STRING ||
                 snapshot.kind == WorldPackageFieldValueKind::BYTES) &&
                snapshot.bytes.size() > kWorldPackageMaxFieldValueBytes) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    WorldPackageDiagnosticKind::INVALID_MANIFEST,
                    0,
                    0,
                    "字段值快照载荷超过容量上限",
                    "缩短字符串或字节序列后重试",
                    error_message,
                    diagnostic
                );
            }
            if (snapshot.kind == WorldPackageFieldValueKind::NONE &&
                !snapshot.bytes.empty()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    WorldPackageDiagnosticKind::INVALID_MANIFEST,
                    0,
                    0,
                    "字段值快照类型与载荷不匹配",
                    "NONE 类型快照不携带字节载荷",
                    error_message,
                    diagnostic
                );
            }
            for (std::size_t previous = 0; previous < snapshot_index; ++previous) {
                if (value_set->snapshots[previous].field_id == snapshot.field_id) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                        WorldPackageDiagnosticKind::INVALID_MANIFEST,
                        0,
                        0,
                        "字段值快照标识重复",
                        "为一个字段保留单个快照",
                        error_message,
                        diagnostic
                    );
                }
            }
        }
    }
    // 容量校验：内容索引不合并到锁指纹，只用于进程内解释。
    // 校验失败沿用 ERR_WORLD_PACKAGE_LOCK_INVALID + INVALID_MANIFEST 诊断，
    // 保持"锁定集自身非法"的既有判定语义。
    if (content_index != nullptr &&
        content_index->entries.size() > kWorldPackageMaxFieldContentIndexEntries) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            0,
            0,
            "字段内容索引超过容量上限",
            "拆分内容索引或提升实现容量后重试",
            error_message,
            diagnostic
        );
    }

    std::vector<WorldPackageFieldSourceExplanation> explained = std::vector<WorldPackageFieldSourceExplanation>(0);
    // 整个 ExplainField 调用只对同一个 field_id 解释，因此快照
    // 查找只需在解析循环前做一次；命中时把快照副本写入每条解释。
    const WorldPackageFieldValueSnapshot* snapshot_lookup = nullptr;
    if (value_set != nullptr) {
        for (const WorldPackageFieldValueSnapshot& candidate : value_set->snapshots) {
            if (candidate.field_id == field_id) {
                snapshot_lookup = &candidate;
                break;
            }
        }
    }
    try {
        for (std::size_t order_index = 0; order_index < lock_entries.size(); ++order_index) {
            const WorldPackageLockEntry& lock_entry = lock_entries[order_index];
            const u8 role = static_cast<u8>(lock_entry.role);
            if (lock_entry.package_id == 0 || lock_entry.definition_version == 0 ||
                lock_entry.time_domain_version == 0 ||
                lock_entry.source_descriptor_fingerprint == 0 ||
                role < static_cast<u8>(WorldPackageRole::FOUNDATION) ||
                role > static_cast<u8>(WorldPackageRole::PRESENTATION)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    WorldPackageDiagnosticKind::INTERNAL_REFERENCE,
                    lock_entry.package_id,
                    0,
                    "字段来源解释的锁定条目元数据无效",
                    "重新生成合法的锁定集后重试",
                    error_message,
                    diagnostic
                );
            }
            for (std::size_t previous = 0; previous < order_index; ++previous) {
                if (lock_entries[previous].package_id == lock_entry.package_id) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_LOCK_CONFLICT,
                        WorldPackageDiagnosticKind::DUPLICATE_PACKAGE,
                        lock_entry.package_id,
                        lock_entry.package_id,
                        "字段来源解释的锁定包标识重复",
                        "移除重复锁定条目并重新解析依赖",
                        error_message,
                        diagnostic
                    );
                }
            }
            const auto manifest = std::find_if(
                manifests.begin(),
                manifests.end(),
                [package_id = lock_entry.package_id](const WorldPackageManifest& candidate) {
                    return candidate.package_id == package_id;
                }
            );
            if (manifest == manifests.end()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    WorldPackageDiagnosticKind::INTERNAL_REFERENCE,
                    lock_entry.package_id,
                    lock_entry.package_id,
                    "字段来源解释无法回指锁定包清单",
                    "提供与锁定集一一对应的清单",
                    error_message,
                    diagnostic
                );
            }
            if (manifest->version != lock_entry.version ||
                manifest->role != lock_entry.role ||
                manifest->definition_version != lock_entry.definition_version ||
                manifest->time_domain_version != lock_entry.time_domain_version ||
                manifest->source_count > kWorldPackageMaxSourceDescriptors ||
                manifest->field_source_count > kWorldPackageMaxFieldSourceBindings ||
                ComputeWorldPackageSourceMetadataFingerprint(
                    std::span<const WorldPackageSourceDescriptor>(
                        manifest->source_descriptors.data(), manifest->source_count
                    ),
                    std::span<const WorldPackageFieldSourceBinding>(
                        manifest->field_sources.data(), manifest->field_source_count
                    )
                ) != lock_entry.source_descriptor_fingerprint) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    WorldPackageDiagnosticKind::INTERNAL_REFERENCE,
                    lock_entry.package_id,
                    lock_entry.package_id,
                    "字段来源解释的清单元数据与锁定条目不一致",
                    "重新解析清单并保存新的锁定集",
                    error_message,
                    diagnostic
                );
            }

            for (std::size_t binding_index = 0;
                 binding_index < manifest->field_source_count;
                 ++binding_index) {
                const WorldPackageFieldSourceBinding& binding =
                    manifest->field_sources[binding_index];
                if (binding.field_id != field_id) continue;
                const auto source = std::find_if(
                    manifest->source_descriptors.begin(),
                    manifest->source_descriptors.begin() + manifest->source_count,
                    [source_id = binding.source_id](
                        const WorldPackageSourceDescriptor& descriptor
                    ) {
                        return descriptor.source_id == source_id;
                    }
                );
                if (source == manifest->source_descriptors.begin() + manifest->source_count) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                        WorldPackageDiagnosticKind::INTERNAL_REFERENCE,
                        manifest->package_id,
                        binding.source_id,
                        "字段来源绑定无法回指来源描述",
                        "补齐字段绑定引用的来源描述",
                        error_message,
                        diagnostic
                    );
                }
                const u32 provider_package_id =
                    source->provider_package_id == 0
                        ? manifest->package_id
                        : source->provider_package_id;
                const auto provider = std::find_if(
                    lock_entries.begin(),
                    lock_entries.end(),
                    [provider_package_id](const WorldPackageLockEntry& entry) {
                        return entry.package_id == provider_package_id;
                    }
                );
                if (provider == lock_entries.end()) {
                    return Fail(
                        ErrorCode::ERR_MOD_DEPENDENCY_MISSING,
                        WorldPackageDiagnosticKind::SOURCE_PROVIDER_MISSING,
                        manifest->package_id,
                        provider_package_id,
                        "字段来源描述的提供包不在锁定集",
                        "添加提供包并重新解析锁定集",
                        error_message,
                        diagnostic
                    );
                }
                const WorldPackageFieldContentIndexEntry* content_index_lookup = nullptr;
                if (content_index != nullptr) {
                    for (const WorldPackageFieldContentIndexEntry& candidate :
                         content_index->entries) {
                        if (candidate.field_id == field_id &&
                            candidate.declaring_package_id == manifest->package_id &&
                            candidate.source_id == binding.source_id) {
                            if (content_index_lookup != nullptr) {
                                return Fail(
                                    ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
                                    WorldPackageDiagnosticKind::INVALID_MANIFEST,
                                    manifest->package_id,
                                    0,
                                    "字段内容索引包含重复来源",
                                    "为每个声明来源保留单个索引条目",
                                    error_message,
                                    diagnostic
                                );
                            }
                            content_index_lookup = &candidate;
                        }
                    }
                    if (content_index_lookup != nullptr &&
                        (content_index_lookup->package_id != provider_package_id ||
                         content_index_lookup->package_version != provider->version ||
                         (content_index_lookup->has_value &&
                          content_index_lookup->value.field_id != field_id))) {
                        return Fail(
                            ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
                            WorldPackageDiagnosticKind::INTERNAL_REFERENCE,
                            manifest->package_id,
                            provider_package_id,
                            "字段内容索引与锁定来源或字段值不一致",
                            "重新生成与锁定集对应的字段内容索引",
                            error_message,
                            diagnostic
                        );
                    }
                }
                const WorldPackageFieldValueSnapshot* value_lookup =
                    content_index != nullptr
                        ? (content_index_lookup != nullptr && content_index_lookup->has_value
                               ? &content_index_lookup->value : nullptr)
                        : snapshot_lookup;
                explained.push_back(WorldPackageFieldSourceExplanation{
                    .field_id = field_id,
                    .lock_order_index = static_cast<u32>(order_index),
                    .declaring_package_id = manifest->package_id,
                    .declaring_version = manifest->version,
                    .source_id = source->source_id,
                    .kind = source->kind,
                    .source_version = source->source_version,
                    .source_declaration_fingerprint = source->declaration_fingerprint,
                    .field_declaration_fingerprint = binding.field_declaration_fingerprint,
                    .provider_package_id = provider_package_id,
                    .provider_version = provider->version,
                    .selected = false,
                    .has_value = value_lookup != nullptr,
                    .value = value_lookup != nullptr ? *value_lookup
                                                    : WorldPackageFieldValueSnapshot{},
                    .has_content_index = content_index_lookup != nullptr,
                    .content_index_package_id =
                        content_index_lookup != nullptr ? content_index_lookup->package_id
                                                        : 0,
                    .content_index_package_version =
                        content_index_lookup != nullptr ? content_index_lookup->package_version
                                                        : SemVerVersionPOD{},
                    .content_index_fingerprint =
                        content_index_lookup != nullptr ? content_index_lookup->content_fingerprint
                                                        : 0
                });
            }
        }
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
            WorldPackageDiagnosticKind::INTERNAL_REFERENCE,
            0,
            0,
            "字段来源解释分配失败",
            "减少清单规模或检查作者输入后重试",
            error_message,
            diagnostic
        );
    }

    if (explained.empty()) {
        return Fail(
            ErrorCode::ERR_WORLD_DEFINITION_INVALID,
            WorldPackageDiagnosticKind::INTERNAL_REFERENCE,
            0,
            0,
            "锁定清单中没有该字段的来源绑定",
            "为字段声明来源绑定后重新检查组合结果",
            error_message,
            diagnostic
        );
    }
    std::size_t selected_index = explained.size() - 1;
    if (content_index != nullptr) {
        for (std::size_t index = explained.size(); index != 0; --index) {
            if (explained[index - 1].has_value) {
                selected_index = index - 1;
                break;
            }
        }
    }
    explained[selected_index].selected = true;
    *output = std::move(explained);
    return ErrorCode::SUCCESS;
}

void WorldPackageSourceExplainer::ResetDiagnostic(WorldPackageDiagnostic* diagnostic) {
    if (diagnostic != nullptr) *diagnostic = WorldPackageDiagnostic{};
}

ErrorCode WorldPackageSourceExplainer::Fail(
        ErrorCode code,
        WorldPackageDiagnosticKind kind,
        u32 package_id,
        u32 related_package_id,
        const char* message,
        const char* remediation,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic
    ) {
    if (error_message != nullptr) *error_message = message;
    if (diagnostic != nullptr) {
        diagnostic->kind = kind;
        diagnostic->code = code;
        diagnostic->package_id = package_id;
        diagnostic->related_package_id = related_package_id;
        diagnostic->message = message;
        diagnostic->remediation = remediation;
    }
    return code;
}

} // namespace worldloom::package
