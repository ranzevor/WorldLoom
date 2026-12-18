#include <worldloom/package/world_package_general_runtime.hpp>

namespace worldloom::package {

ErrorCode WorldPackageGeneralRuntimeFactory::CreateFromDefinition(
        const ::worldloom::kernel::DefinitionCatalog& catalog,
        const ::worldloom::kernel::DefinitionLease& definition,
        const ::worldloom::package::NativeRuntimeContext& context,
        std::unique_ptr<::worldloom::package::DefinitionRuntimeSession>* output,
        std::string* error_message) {
    return ::worldloom::package::DefinitionRuntimeFactory::Create(catalog, definition, context, output, error_message);
}

ErrorCode WorldPackageGeneralRuntimeFactory::RestoreFromDefinition(
        std::span<const u8> bytes,
        const ::worldloom::kernel::DefinitionCatalog& catalog,
        const ::worldloom::package::NativeRuntimeContext& context,
        std::unique_ptr<::worldloom::package::DefinitionRuntimeSession>* output,
        std::string* error_message) {
    return ::worldloom::package::DefinitionRuntimeFactory::Restore(bytes, catalog, context, output, error_message);
}

ErrorCode WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        const WorldPackageReleaseDocument& document,
        std::span<const WorldPackageContentBlob> content_inputs,
        const WorldPackageGeneralRuntimeAddress& address,
        std::span<const WorldPackageGeneralRuntimeBinding> bindings,
        std::unique_ptr<kernel::WorldRuntime>* output,
        std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics,
        std::string* error_message) {
    if (output == nullptr) {
        return detail::Fail(
            ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID,
            "通用包运行时输出指针不能为空",
            error_message
        );
    }
    std::vector<WorldPackageGeneralRuntimeDiagnostic> local_diagnostics = std::vector<WorldPackageGeneralRuntimeDiagnostic>(0);
    std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics_out =
        diagnostics != nullptr ? diagnostics : &local_diagnostics;
    return CreateRuntimeCore(
        document,
        [&document, content_inputs](
            std::vector<WorldPackageLoadedContent>* loaded,
            std::string* inner_error
        ) {
            return WorldPackageReleaseContentLoader::Load(
                document,
                content_inputs,
                loaded,
                inner_error
            );
        },
        address,
        bindings,
        nullptr,
        output,
        diagnostics_out,
        error_message,
        nullptr,
        {}
    );
}

ErrorCode WorldPackageGeneralRuntimeFactory::CreateWithReleaseDirectory(
        const WorldPackageReleaseDocument& document,
        const std::filesystem::path& directory,
        const WorldPackageGeneralRuntimeAddress& address,
        std::span<const WorldPackageGeneralRuntimeBinding> bindings,
        std::unique_ptr<kernel::WorldRuntime>* output,
        std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics,
        std::string* error_message) {
    if (output == nullptr) {
        return detail::Fail(
            ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID,
            "通用包运行时输出指针不能为空",
            error_message
        );
    }
    std::vector<WorldPackageGeneralRuntimeDiagnostic> local_diagnostics = std::vector<WorldPackageGeneralRuntimeDiagnostic>(0);
    std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics_out =
        diagnostics != nullptr ? diagnostics : &local_diagnostics;
    return CreateRuntimeCore(
        document,
        [&document, &directory](
            std::vector<WorldPackageLoadedContent>* loaded,
            std::string* inner_error
        ) {
            return WorldPackageReleaseContentLoader::LoadFromDirectory(
                document,
                worldloom::core::PlatformPathString(directory),
                loaded,
                inner_error
            );
        },
        address,
        bindings,
        nullptr,
        output,
        diagnostics_out,
        error_message,
        nullptr,
        {}
    );
}

ErrorCode WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        const WorldPackageReleaseDocument& document,
        std::span<const WorldPackageContentBlob> content_inputs,
        const WorldPackageGeneralRuntimeAddress& address,
        std::span<const WorldPackageGeneralRuntimeBinding> bindings,
        const WorldPackageSceneRecipe* scene_recipe,
        std::unique_ptr<kernel::WorldRuntime>* output,
        std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics,
        std::string* error_message,
        WorldPackageFieldContentIndex* field_content_index,
        std::span<const WorldPackageManifest> manifests) {
    if (output == nullptr) {
        return detail::Fail(
            ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID,
            "通用包运行时输出指针不能为空",
            error_message
        );
    }
    std::vector<WorldPackageGeneralRuntimeDiagnostic> local_diagnostics = std::vector<WorldPackageGeneralRuntimeDiagnostic>(0);
    std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics_out =
        diagnostics != nullptr ? diagnostics : &local_diagnostics;
    return CreateRuntimeCore(
        document,
        [&document, content_inputs](
            std::vector<WorldPackageLoadedContent>* loaded,
            std::string* inner_error
        ) {
            return WorldPackageReleaseContentLoader::Load(
                document,
                content_inputs,
                loaded,
                inner_error
            );
        },
        address,
        bindings,
        scene_recipe,
        output,
        diagnostics_out,
        error_message,
        field_content_index,
        manifests
    );
}

ErrorCode WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndRelationScene(
        const WorldPackageReleaseDocument& document,
        std::span<const WorldPackageContentBlob> content_inputs,
        const WorldPackageGeneralRuntimeAddress& address,
        std::span<const WorldPackageGeneralRuntimeBinding> bindings,
        const WorldPackageSceneRecipe* scene_recipe,
        const kernel::RelationOptions& relation_options,
        std::unique_ptr<kernel::WorldRuntime>* output,
        std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics,
        std::string* error_message,
        WorldPackageFieldContentIndex* field_content_index,
        std::span<const WorldPackageManifest> manifests) {
    if (output == nullptr) {
        return detail::Fail(
            ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID,
            "通用包运行时输出指针不能为空",
            error_message
        );
    }
    std::vector<WorldPackageGeneralRuntimeDiagnostic> local_diagnostics = std::vector<WorldPackageGeneralRuntimeDiagnostic>(0);
    std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics_out =
        diagnostics != nullptr ? diagnostics : &local_diagnostics;
    return CreateRuntimeCore(
        document,
        [&document, content_inputs](
            std::vector<WorldPackageLoadedContent>* loaded,
            std::string* inner_error
        ) {
            return WorldPackageReleaseContentLoader::Load(
                document,
                content_inputs,
                loaded,
                inner_error
            );
        },
        address,
        bindings,
        scene_recipe,
        output,
        diagnostics_out,
        error_message,
        field_content_index,
        manifests,
        &relation_options
    );
}

ErrorCode WorldPackageGeneralRuntimeFactory::CreateWithReleaseDirectoryAndScene(
        const WorldPackageReleaseDocument& document,
        const std::filesystem::path& directory,
        const WorldPackageGeneralRuntimeAddress& address,
        std::span<const WorldPackageGeneralRuntimeBinding> bindings,
        const WorldPackageSceneRecipe* scene_recipe,
        std::unique_ptr<kernel::WorldRuntime>* output,
        std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics,
        std::string* error_message,
        WorldPackageFieldContentIndex* field_content_index,
        std::span<const WorldPackageManifest> manifests) {
    if (output == nullptr) {
        return detail::Fail(
            ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID,
            "通用包运行时输出指针不能为空",
            error_message
        );
    }
    std::vector<WorldPackageGeneralRuntimeDiagnostic> local_diagnostics = std::vector<WorldPackageGeneralRuntimeDiagnostic>(0);
    std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics_out =
        diagnostics != nullptr ? diagnostics : &local_diagnostics;
    return CreateRuntimeCore(
        document,
        [&document, &directory](
            std::vector<WorldPackageLoadedContent>* loaded,
            std::string* inner_error
        ) {
            return WorldPackageReleaseContentLoader::LoadFromDirectory(
                document,
                worldloom::core::PlatformPathString(directory),
                loaded,
                inner_error
            );
        },
        address,
        bindings,
        scene_recipe,
        output,
        diagnostics_out,
        error_message,
        field_content_index,
        manifests
    );
}

bool WorldPackageGeneralRuntimeFactory::MapFieldValueToPropertyValue(
        const WorldPackageFieldValueSnapshot& snapshot,
        kernel::PropertyValue* output,
        std::string* error_message
    ) {
    using worldloom::kernel::PropertyValueKind;
    switch (snapshot.kind) {
        case WorldPackageFieldValueKind::NONE: {
            if (error_message != nullptr) {
                *error_message = "场景配方跳过 kind==NONE 字段";
            }
            return false;
        }
        case WorldPackageFieldValueKind::INTEGER: {
            *output = kernel::PropertyValue(snapshot.value_i64);
            return true;
        }
        case WorldPackageFieldValueKind::ENUM: {
            *output = kernel::PropertyValue(snapshot.value_i64);
            return true;
        }
        case WorldPackageFieldValueKind::BOOLEAN: {
            *output = kernel::PropertyValue(snapshot.value_i64 != 0);
            return true;
        }
        case WorldPackageFieldValueKind::REAL: {
            u64 bits = snapshot.value_f64_bits;
            f64 value = 0;
            std::memcpy(&value, &bits, sizeof(value));
            *output = kernel::PropertyValue(value);
            return true;
        }
        case WorldPackageFieldValueKind::STRING: {
            *output = kernel::PropertyValue(
                std::string(snapshot.bytes.begin(), snapshot.bytes.end()));
            return true;
        }
        case WorldPackageFieldValueKind::BYTES:
        default: {
            if (error_message != nullptr) {
                *error_message = "场景配方不支持 BYTES 字段映射";
            }
            return false;
        }
    }
}

ErrorCode WorldPackageGeneralRuntimeFactory::MergeFieldSets(
        const WorldPackageReleaseDocument& document,
        std::span<const WorldPackageLoadedContent> loaded,
        std::vector<WorldPackageGeneralRuntimeFactory::FieldPoolEntry>* snapshot_pool,
        std::vector<WorldPackageGeneralRuntimeFactory::FieldPoolEntry>* contributions,
        u32* failed_package_id,
        std::string* error_message
    ) {
    if (snapshot_pool == nullptr) {
        if (error_message != nullptr) *error_message = "场景快照池输出为空";
        return ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID;
    }
    snapshot_pool->clear();
    if (contributions != nullptr) contributions->clear();
    for (const WorldPackageReleaseEntry& entry : document.entries) {
        const WorldPackageLoadedContent* content = nullptr;
        for (const WorldPackageLoadedContent& candidate : loaded) {
            if (candidate.package_id == entry.lock_entry.package_id &&
                candidate.version == entry.lock_entry.version) {
                content = &candidate;
                break;
            }
        }
        if (content == nullptr) continue;
        WorldPackageFieldValueSet parsed;
        std::string inner_error = std::string(0, '\0');
        const ErrorCode parse_code =
            WorldPackageContentParser::Parse(*content, &parsed, &inner_error);
        if (parse_code != ErrorCode::SUCCESS) {
            if (failed_package_id != nullptr) {
                *failed_package_id = entry.lock_entry.package_id;
            }
            if (error_message != nullptr) *error_message = inner_error;
            return parse_code;
        }
        for (const WorldPackageFieldValueSnapshot& snapshot : parsed.snapshots) {
            FieldPoolEntry contribution;
            contribution.package_id = entry.lock_entry.package_id;
            contribution.package_version = entry.lock_entry.version;
            contribution.content_fingerprint = entry.content_fingerprint;
            contribution.snapshot = snapshot;
            if (contributions != nullptr) contributions->push_back(contribution);
            bool replaced = false;
            for (FieldPoolEntry& existing : *snapshot_pool) {
                if (existing.snapshot.field_id == snapshot.field_id) {
                    existing.package_id = entry.lock_entry.package_id;
                    existing.package_version = entry.lock_entry.version;
                    existing.content_fingerprint = entry.content_fingerprint;
                    existing.snapshot = snapshot;
                    replaced = true;
                    break;
                }
            }
            if (!replaced) {
                snapshot_pool->push_back(contribution);
            }
        }
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageGeneralRuntimeFactory::ValidateSceneRecipe(
        const WorldPackageSceneRecipe* scene_recipe,
        WorldPackageSceneLoadDiagnostic* diagnostic_out,
        std::string* error_message
    ) {
    if (scene_recipe == nullptr || scene_recipe->entities.empty()) {
        return ErrorCode::SUCCESS;
    }
    const auto FailScene = [&](
        ErrorCode code,
        const char* message,
        u64 entity_id = 0,
        u64 field_id = 0
    ) {
        if (diagnostic_out != nullptr) {
            diagnostic_out->original_code = code;
            diagnostic_out->entity_id = entity_id;
            diagnostic_out->field_id = field_id;
            diagnostic_out->message = message;
        }
        if (error_message != nullptr) *error_message = message;
        return code;
    };
    if (scene_recipe->entities.size() > kWorldPackageMaxSceneEntities) {
        return FailScene(
            ErrorCode::ERR_WORLD_PACKAGE_SCENE_ENTITY_CAPACITY_EXCEEDED,
            "场景配方实体数量超出容量上限"
        );
    }
    std::vector<u64> seen_entity_ids = std::vector<u64>(0);
    for (const WorldPackageSceneEntitySpec& entity : scene_recipe->entities) {
        if (entity.field_ids.size() > kWorldPackageMaxFieldValueBytes) {
            return FailScene(
                ErrorCode::ERR_WORLD_PACKAGE_SCENE_FIELD_CAPACITY_EXCEEDED,
                "场景配方单实体字段数量超出容量上限",
                entity.entity_id
            );
        }
        if (entity.entity_id != 0) {
            for (u64 previous_id : seen_entity_ids) {
                if (previous_id == entity.entity_id) {
                    return FailScene(
                        ErrorCode::ERR_WORLD_PACKAGE_SCENE_ENTITY_DUPLICATE,
                        "场景配方包含重复实体标识",
                        entity.entity_id
                    );
                }
            }
            seen_entity_ids.push_back(entity.entity_id);
        }
    }
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageGeneralRuntimeFactory::LoadSceneEntities(
        kernel::WorldRuntime& candidate,
        const WorldPackageSceneRecipe& scene_recipe,
        std::span<const WorldPackageGeneralRuntimeFactory::FieldPoolEntry> snapshot_pool,
        WorldPackageSceneLoadDiagnostic* diagnostic_out,
        std::string* error_message
    ) {
    using worldloom::kernel::EntityReceipt;
    using worldloom::kernel::PersistentIdentity;
    const auto FailScene = [&](
        ErrorCode code,
        const std::string& message,
        u64 entity_id = 0,
        u64 field_id = 0,
        ErrorCode original_code = ErrorCode::SUCCESS
    ) {
        if (diagnostic_out != nullptr) {
            diagnostic_out->original_code =
                original_code != ErrorCode::SUCCESS ? original_code : code;
            diagnostic_out->entity_id = entity_id;
            diagnostic_out->field_id = field_id;
            diagnostic_out->message = message;
        }
        if (error_message != nullptr) *error_message = message;
        return code;
    };
    // 先创建显式身份，再创建自动身份；配方中两类条目的排列不应造成碰撞。
    for (const bool automatic_phase : {false, true}) {
        for (const WorldPackageSceneEntitySpec& entity : scene_recipe.entities) {
            if ((entity.entity_id == 0) != automatic_phase) continue;
            std::map<u32, kernel::PropertyValue> initial_fields;
            for (u64 field_id : entity.field_ids) {
                if (field_id > static_cast<u64>(std::numeric_limits<u32>::max())) {
                    return FailScene(
                        ErrorCode::ERR_WORLD_PACKAGE_SCENE_FIELD_ID_OUT_OF_RANGE,
                        "场景配方字段标识超出 u32 范围",
                        entity.entity_id,
                        field_id
                    );
                }
                const FieldPoolEntry* pool_entry = nullptr;
                for (const FieldPoolEntry& pool : snapshot_pool) {
                    if (pool.snapshot.field_id == field_id) {
                        pool_entry = &pool;
                        break;
                    }
                }
                if (pool_entry == nullptr) {
                    return FailScene(
                        ErrorCode::ERR_WORLD_PACKAGE_SCENE_FIELD_MISSING,
                        "场景配方引用的字段在快照池中缺失",
                        entity.entity_id,
                        field_id
                    );
                }
                if (pool_entry->snapshot.kind == WorldPackageFieldValueKind::NONE) {
                    continue;
                }
                kernel::PropertyValue property_value;
                std::string mapping_error = std::string(0, '\0');
                if (!MapFieldValueToPropertyValue(
                        pool_entry->snapshot, &property_value, &mapping_error)) {
                    return FailScene(
                        ErrorCode::ERR_WORLD_PACKAGE_SCENE_FIELD_TYPE_UNSUPPORTED,
                        mapping_error.empty() ? "场景配方字段类型不支持" : mapping_error,
                        entity.entity_id,
                        field_id
                    );
                }
                initial_fields[static_cast<u32>(field_id)] = property_value;
            }
            const EntityReceipt receipt = candidate.CreateEntity(
                PersistentIdentity{entity.entity_id},
                initial_fields
            );
            if (!receipt.Succeeded()) {
                return FailScene(
                    ErrorCode::ERR_WORLD_PACKAGE_SCENE_ENTITY_CREATE_FAILED,
                    "场景配方写入初始实体失败",
                    entity.entity_id,
                    0,
                    receipt.error_code
                );
            }
        }
    }
    return ErrorCode::SUCCESS;
}

} // namespace worldloom::package
