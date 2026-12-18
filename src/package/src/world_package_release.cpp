#include <worldloom/package/world_package_release.hpp>

namespace worldloom::package {

ErrorCode WorldPackageReleaseBuilder::Build(
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const WorldPackageReleaseContentDescriptor> content_descriptors,
        WorldPackageReleaseDocument* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
            "世界包发布描述输出不能为空",
            error_message
        );
    }
    if (lock_entries.empty() || lock_entries.size() > kWorldPackageMaxManifests ||
        content_descriptors.size() > kWorldPackageMaxManifests) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
            "世界包发布描述的锁定集或内容描述数量无效",
            error_message
        );
    }
    const u64 lock_fingerprint = ComputeWorldPackageLockFingerprint(lock_entries);
    if (lock_fingerprint == 0) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
            "世界包发布描述缺少有效锁定指纹",
            error_message
        );
    }
    try {
        WorldPackageReleaseDocument document;
        document.lock_fingerprint = lock_fingerprint;
        document.entries.reserve(lock_entries.size());
        for (const WorldPackageLockEntry& lock_entry : lock_entries) {
            const u8 role = static_cast<u8>(lock_entry.role);
            if (lock_entry.package_id == 0 || lock_entry.definition_version == 0 ||
                lock_entry.time_domain_version == 0 ||
                lock_entry.source_descriptor_fingerprint == 0 ||
                role < static_cast<u8>(WorldPackageRole::FOUNDATION) ||
                role > static_cast<u8>(WorldPackageRole::PRESENTATION)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                    "世界包发布描述包含无效锁定条目",
                    error_message
                );
            }
            for (const WorldPackageReleaseEntry& existing : document.entries) {
                if (existing.lock_entry.package_id == lock_entry.package_id) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                        "世界包发布描述的锁定条目标识重复",
                        error_message
                    );
                }
            }
            const auto descriptor = std::find_if(
                content_descriptors.begin(),
                content_descriptors.end(),
                [&lock_entry](const WorldPackageReleaseContentDescriptor& candidate) {
                    return candidate.package_id == lock_entry.package_id &&
                           candidate.version == lock_entry.version;
                }
            );
            if (descriptor == content_descriptors.end()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISSING,
                    "世界包发布描述缺少锁定条目的内容指纹",
                    error_message
                );
            }
            if (descriptor->content_fingerprint == 0) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                    "世界包内容指纹不能为空",
                    error_message
                );
            }
            document.entries.push_back(WorldPackageReleaseEntry{
                .lock_entry = lock_entry,
                .content_fingerprint = descriptor->content_fingerprint,
                .content_size = descriptor->content_size
            });
        }
        if (document.entries.size() != content_descriptors.size()) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包内容描述包含未锁定的额外条目",
                error_message
            );
        }
        document.release_fingerprint = ComputeWorldPackageReleaseFingerprint(
            document.lock_fingerprint,
            std::span<const WorldPackageReleaseEntry>(
                document.entries.data(),
                document.entries.size()
            )
        );
        *output = std::move(document);
        return ErrorCode::SUCCESS;
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
            "世界包发布描述分配失败",
            error_message
        );
    }
}

ErrorCode WorldPackageReleaseBuilder::Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    ) {
    if (error_message != nullptr) *error_message = message;
    return code;
}

ErrorCode WorldPackageReleaseCodec::Encode(
        const WorldPackageReleaseDocument& document,
        std::vector<u8>* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
            "世界包发布描述编码输出不能为空",
            error_message
        );
    }
    if (document.schema_version != kWorldPackageReleaseSchemaVersion) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_VERSION,
            "世界包发布描述版本不受当前编码器支持",
            error_message
        );
    }
    const ErrorCode valid = Validate(document, error_message);
    if (valid != ErrorCode::SUCCESS) return valid;

    try {
        ByteWriter payload;
        if (!payload.PutU64(static_cast<u64>(document.entries.size())) ||
            !payload.PutU64(document.lock_fingerprint) ||
            !payload.PutU64(document.release_fingerprint)) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包发布描述载荷无法编码",
                error_message
            );
        }
        for (const WorldPackageReleaseEntry& entry : document.entries) {
            if (!WriteEntry(entry, &payload)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                    "世界包发布条目无法编码",
                    error_message
                );
            }
        }
        if (payload.bytes.size() > kWorldPackageReleaseMaxPayloadBytes) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包发布描述载荷超过允许大小",
                error_message
            );
        }

        ByteWriter encoded;
        if (!encoded.PutU32(kWorldPackageReleaseMagic) ||
            !encoded.PutU32(document.schema_version) ||
            !encoded.PutU64(static_cast<u64>(payload.bytes.size())) ||
            !encoded.PutU64(Checksum(payload.bytes)) ||
            !encoded.PutBytes(payload.bytes)) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包发布描述头部无法编码",
                error_message
            );
        }
        *output = std::move(encoded.bytes);
        return ErrorCode::SUCCESS;
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
            "世界包发布描述编码分配失败",
            error_message
        );
    }
}

ErrorCode WorldPackageReleaseCodec::Decode(
        std::span<const u8> input,
        WorldPackageReleaseDocument* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
            "世界包发布描述解码输出不能为空",
            error_message
        );
    }
    try {
        if (input.size() < kWorldPackageReleaseHeaderBytes) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包发布描述头部不完整",
                error_message
            );
        }
        ByteReader header(input.first(kWorldPackageReleaseHeaderBytes));
        u32 magic = 0;
        u32 version = 0;
        u64 payload_bytes = 0;
        u64 checksum = 0;
        if (!header.ReadU32(&magic) || !header.ReadU32(&version) ||
            !header.ReadU64(&payload_bytes) || !header.ReadU64(&checksum) ||
            !header.Done()) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包发布描述头部字段无法读取",
                error_message
            );
        }
        if (magic != kWorldPackageReleaseMagic) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包发布描述魔数不匹配",
                error_message
            );
        }
        if (version != kWorldPackageReleaseSchemaVersion) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_VERSION,
                "世界包发布描述版本尚未支持",
                error_message
            );
        }
        if (payload_bytes > kWorldPackageReleaseMaxPayloadBytes ||
            payload_bytes != static_cast<u64>(input.size() - kWorldPackageReleaseHeaderBytes)) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包发布描述载荷长度与头部不一致",
                error_message
            );
        }
        const auto payload = input.subspan(kWorldPackageReleaseHeaderBytes);
        if (Checksum(payload) != checksum) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包发布描述校验值不匹配",
                error_message
            );
        }

        WorldPackageReleaseDocument decoded;
        decoded.schema_version = version;
        ByteReader reader(payload);
        std::size_t count = 0;
        if (!reader.ReadCount(&count) || !reader.ReadU64(&decoded.lock_fingerprint) ||
            !reader.ReadU64(&decoded.release_fingerprint)) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包发布描述载荷字段缺失",
                error_message
            );
        }
        decoded.entries.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
            WorldPackageReleaseEntry entry;
            if (!ReadEntry(&reader, &entry)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                    "世界包发布条目字段缺失或无效",
                    error_message
                );
            }
            decoded.entries.push_back(entry);
        }
        if (!reader.Done()) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包发布描述包含未声明的尾部数据",
                error_message
            );
        }
        const ErrorCode valid = Validate(decoded, error_message);
        if (valid != ErrorCode::SUCCESS) return valid;
        *output = std::move(decoded);
        return ErrorCode::SUCCESS;
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
            "世界包发布描述解码分配失败",
            error_message
        );
    }
}

ErrorCode WorldPackageReleaseCodec::Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    ) {
    if (error_message != nullptr) *error_message = message;
    return code;
}

u64 WorldPackageReleaseCodec::Checksum(std::span<const u8> bytes) noexcept {
    u64 result = 14695981039346656037ull;
    for (const u8 byte : bytes) {
        result ^= static_cast<u64>(byte);
        result *= 1099511628211ull;
    }
    return result;
}

bool WorldPackageReleaseCodec::WriteEntry(
        const WorldPackageReleaseEntry& entry,
        WorldPackageReleaseCodec::ByteWriter* writer
    ) {
    return writer != nullptr && writer->PutU32(entry.lock_entry.package_id) &&
           writer->PutU32(entry.lock_entry.version.major) &&
           writer->PutU32(entry.lock_entry.version.minor) &&
           writer->PutU32(entry.lock_entry.version.patch) &&
           writer->PutU8(static_cast<u8>(entry.lock_entry.role)) &&
           writer->PutU64(entry.lock_entry.definition_version) &&
           writer->PutU64(entry.lock_entry.time_domain_version) &&
           writer->PutU64(entry.lock_entry.source_descriptor_fingerprint) &&
           writer->PutU64(entry.content_fingerprint) &&
           writer->PutU64(entry.content_size);
}

bool WorldPackageReleaseCodec::ReadEntry(
        WorldPackageReleaseCodec::ByteReader* reader,
        WorldPackageReleaseEntry* entry
    ) {
    if (reader == nullptr || entry == nullptr) return false;
    u8 role = 0;
    if (!reader->ReadU32(&entry->lock_entry.package_id) ||
        !reader->ReadVersion(&entry->lock_entry.version) ||
        !reader->ReadU8(&role) ||
        !reader->ReadU64(&entry->lock_entry.definition_version) ||
        !reader->ReadU64(&entry->lock_entry.time_domain_version) ||
        !reader->ReadU64(&entry->lock_entry.source_descriptor_fingerprint) ||
        !reader->ReadU64(&entry->content_fingerprint) ||
        !reader->ReadU64(&entry->content_size)) {
        return false;
    }
    entry->lock_entry.role = static_cast<WorldPackageRole>(role);
    return true;
}

ErrorCode WorldPackageReleaseCodec::Validate(
        const WorldPackageReleaseDocument& document,
        std::string* error_message
    ) {
    if (document.entries.empty() ||
        document.entries.size() > kWorldPackageMaxManifests ||
        document.lock_fingerprint == 0 || document.release_fingerprint == 0) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
            "世界包发布描述标识、指纹或条目数量无效",
            error_message
        );
    }

    std::array<WorldPackageLockEntry, kWorldPackageMaxManifests> lock_entries{};
    for (std::size_t index = 0; index < document.entries.size(); ++index) {
        const WorldPackageReleaseEntry& entry = document.entries[index];
        const u8 role = static_cast<u8>(entry.lock_entry.role);
        if (entry.lock_entry.package_id == 0 ||
            entry.lock_entry.definition_version == 0 ||
            entry.lock_entry.time_domain_version == 0 ||
            entry.lock_entry.source_descriptor_fingerprint == 0 ||
            entry.content_fingerprint == 0 ||
            role < static_cast<u8>(WorldPackageRole::FOUNDATION) ||
            role > static_cast<u8>(WorldPackageRole::PRESENTATION)) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                "世界包发布条目元数据无效",
                error_message
            );
        }
        for (std::size_t previous = 0; previous < index; ++previous) {
            if (document.entries[previous].lock_entry.package_id ==
                entry.lock_entry.package_id) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
                    "世界包发布条目标识重复",
                    error_message
                );
            }
        }
        lock_entries[index] = entry.lock_entry;
    }

    if (document.lock_fingerprint != ComputeWorldPackageLockFingerprint(
            std::span<const WorldPackageLockEntry>(
                lock_entries.data(),
                document.entries.size()
            ))) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
            "世界包发布描述的锁定指纹与条目不匹配",
            error_message
        );
    }
    if (document.release_fingerprint != ComputeWorldPackageReleaseFingerprint(
            document.lock_fingerprint,
            std::span<const WorldPackageReleaseEntry>(
                document.entries.data(),
                document.entries.size()
            ))) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID,
            "世界包发布描述的内容指纹与条目不匹配",
            error_message
        );
    }
    return ErrorCode::SUCCESS;
}

std::string WorldPackageReleaseContentLoader::CanonicalContentFileName(
        const WorldPackageReleaseEntry& entry
    ) {
    std::string result("package-");
    result.append(std::to_string(entry.lock_entry.package_id)).append("-");
    result.append(std::to_string(entry.lock_entry.version.major)).append(".");
    result.append(std::to_string(entry.lock_entry.version.minor)).append(".");
    result.append(std::to_string(entry.lock_entry.version.patch)).append(".bin");
    // 明确复制返回，避免调试代理在 noexcept 临时字符串移动中分配。
    return std::string(result);
}

ErrorCode WorldPackageReleaseContentLoader::Load(
        const WorldPackageReleaseDocument& document,
        std::span<const WorldPackageContentBlob> blobs,
        std::vector<WorldPackageLoadedContent>* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
            "世界包发布内容输出不能为空",
            error_message
        );
    }
    std::vector<u8> ignored_encoding = std::vector<u8>(0);
    const ErrorCode document_code = WorldPackageReleaseCodec::Encode(
        document,
        &ignored_encoding,
        error_message
    );
    if (document_code != ErrorCode::SUCCESS) return document_code;
    if (blobs.size() != document.entries.size()) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
            "世界包发布内容数量与发布描述不一致",
            error_message
        );
    }

    try {
        std::vector<WorldPackageLoadedContent> loaded = std::vector<WorldPackageLoadedContent>(0);
        loaded.reserve(document.entries.size());
        for (const WorldPackageReleaseEntry& entry : document.entries) {
            const auto blob = std::find_if(
                blobs.begin(),
                blobs.end(),
                [&entry](const WorldPackageContentBlob& candidate) {
                    return candidate.package_id == entry.lock_entry.package_id &&
                           candidate.version == entry.lock_entry.version;
                }
            );
            if (blob == blobs.end() ||
                (blob->bytes.data() == nullptr && !blob->bytes.empty())) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE,
                    "世界包发布内容未由宿主提供",
                    error_message
                );
            }
            const std::size_t duplicate_count = static_cast<std::size_t>(std::count_if(
                blobs.begin(),
                blobs.end(),
                [&entry](const WorldPackageContentBlob& candidate) {
                    return candidate.package_id == entry.lock_entry.package_id &&
                           candidate.version == entry.lock_entry.version;
                }
            ));
            if (duplicate_count != 1) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
                    "世界包发布内容包含重复匹配片段",
                    error_message
                );
            }
            if (blob->bytes.size() != entry.content_size ||
                ComputeWorldPackageContentFingerprint(blob->bytes) !=
                    entry.content_fingerprint) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISMATCH,
                    "世界包发布内容大小或指纹不匹配",
                    error_message
                );
            }
            const WorldPackageLoadedContent content{
                .package_id = entry.lock_entry.package_id,
                .version = entry.lock_entry.version,
                .bytes = std::vector<u8>(blob->bytes.begin(), blob->bytes.end())
            };
            // 内容复制可传播分配失败；调试容器的 noexcept 移动会分配代理。
            loaded.push_back(content);
        }
        for (const WorldPackageContentBlob& blob : blobs) {
            const auto expected = std::find_if(
                document.entries.begin(),
                document.entries.end(),
                [&blob](const WorldPackageReleaseEntry& entry) {
                    return entry.lock_entry.package_id == blob.package_id &&
                           entry.lock_entry.version == blob.version;
                }
            );
            if (expected == document.entries.end()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
                    "世界包发布内容包含未锁定的额外片段",
                    error_message
                );
            }
        }
        *output = std::move(loaded);
        return ErrorCode::SUCCESS;
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
            "世界包发布内容副本分配失败",
            error_message
        );
    }
}

ErrorCode WorldPackageReleaseContentLoader::LoadFromDirectory(
        const WorldPackageReleaseDocument& document,
        const std::string& directory,
        std::vector<WorldPackageLoadedContent>* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
            "世界包发布内容输出不能为空",
            error_message
        );
    }
    std::vector<u8> ignored_encoding = std::vector<u8>(0);
    const ErrorCode document_code = WorldPackageReleaseCodec::Encode(
        document,
        &ignored_encoding,
        error_message
    );
    if (document_code != ErrorCode::SUCCESS) return document_code;
    if (directory.empty()) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE,
            "世界包发布内容目录路径为空",
            error_message
        );
    }

    try {
        const std::filesystem::path root = worldloom::core::PlatformPath(directory);
        std::error_code filesystem_error;
        if (!std::filesystem::is_directory(root, filesystem_error) || filesystem_error) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE,
                "世界包发布内容目录无法打开",
                error_message
            );
        }

        std::vector<std::string> expected_names = std::vector<std::string>(0);
        expected_names.reserve(document.entries.size());
        std::vector<std::vector<u8>> storage = std::vector<std::vector<u8>>(0);
        storage.reserve(document.entries.size());
        std::vector<WorldPackageContentBlob> blobs = std::vector<WorldPackageContentBlob>(0);
        blobs.reserve(document.entries.size());

        for (const WorldPackageReleaseEntry& entry : document.entries) {
            const std::string file_name = CanonicalContentFileName(entry);
            if (std::find(expected_names.begin(), expected_names.end(), file_name) !=
                expected_names.end()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
                    "世界包发布内容文件名重复",
                    error_message
                );
            }
            expected_names.push_back(file_name);
            const std::filesystem::path file_path = worldloom::core::PlatformPathJoin(root, worldloom::core::PlatformPath(file_name));
            if (!std::filesystem::is_regular_file(file_path, filesystem_error) ||
                filesystem_error) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE,
                    "世界包发布内容文件缺失或不可读取",
                    error_message
                );
            }
            const u64 file_size = std::filesystem::file_size(file_path, filesystem_error);
            if (filesystem_error ||
                file_size != entry.content_size ||
                file_size > static_cast<u64>(std::numeric_limits<std::size_t>::max()) ||
                file_size > static_cast<u64>(std::numeric_limits<std::streamsize>::max())) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISMATCH,
                    "世界包发布内容文件大小不匹配",
                    error_message
                );
            }

            std::ifstream stream(file_path, std::ios::binary);
            if (!stream.is_open()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE,
                    "世界包发布内容文件无法打开",
                    error_message
                );
            }
            storage.emplace_back(static_cast<std::size_t>(file_size));
            std::vector<u8>& bytes = storage.back();
            if (!bytes.empty()) {
                stream.read(
                    reinterpret_cast<char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size())
                );
                if (stream.gcount() != static_cast<std::streamsize>(bytes.size()) ||
                    stream.fail()) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE,
                        "世界包发布内容文件读取不完整",
                        error_message
                    );
                }
            }
            blobs.push_back(WorldPackageContentBlob{
                .package_id = entry.lock_entry.package_id,
                .version = entry.lock_entry.version,
                .bytes = std::span<const u8>(bytes.data(), bytes.size())
            });
        }

        ErrorCode traversal_code = ErrorCode::SUCCESS;
        const bool traversed = worldloom::core::VisitDirectoryEntryNames(root, [&](const std::filesystem::path& name) {
            const std::string candidate_name = worldloom::core::PlatformPathString(name);
            if (std::find(expected_names.begin(), expected_names.end(), candidate_name) ==
                expected_names.end()) {
                traversal_code = Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
                    "世界包发布内容目录包含未声明文件",
                    error_message
                );
                return false;
            }
            if (!std::filesystem::is_regular_file(worldloom::core::PlatformPathJoin(root, name))) {
                traversal_code = Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
                    "世界包发布内容目录包含非普通文件",
                    error_message
                );
                return false;
            }
            return true;
        });
        if (traversal_code != ErrorCode::SUCCESS) return traversal_code;
        if (!traversed) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE,
                        "世界包发布内容目录遍历失败", error_message);
        }

        return Load(
            document,
            std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
            output,
            error_message
        );
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE,
            "世界包发布内容目录读取失败",
            error_message
        );
    }
}

ErrorCode WorldPackageReleaseContentLoader::Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    ) {
    if (error_message != nullptr) *error_message = message;
    return code;
}

WorldPackageReleasePersistReceipt WorldPackageReleaseStore::SaveToFile(
        const WorldPackageReleaseDocument& document,
        const std::string& path,
        std::vector<u8>* encoded_output,
        const WorldPackageReleaseStore::ReplaceCallback& replace_callback,
        const WorldPackageReleaseStore::FlushCallback& flush_callback,
        const WorldPackageReleaseStore::DirectorySyncCallback& dir_sync_callback,
        const WorldPackageReleaseStore::LockAcquireCallback& lock_acquire_callback,
        const WorldPackageReleaseStore::LockReleaseCallback& lock_release_callback) {
    WorldPackageReleasePersistReceipt receipt;
    if (path.empty()) {
        receipt.error_code = ErrorCode::ERR_WORLD_PACKAGE_RELEASE_WRITE_FAILED;
        return receipt;
    }

    LockScope scope;
    scope.acquire = &lock_acquire_callback;
    scope.release = &lock_release_callback;
    scope.lock_path = path + ".lock";
    if (!scope.Acquire(&receipt)) return receipt;

    std::vector<u8> encoded = std::vector<u8>(0);
    std::string encode_error = std::string(0, '\0');
    const ErrorCode encode_code = WorldPackageReleaseCodec::Encode(
        document, &encoded, &encode_error);
    receipt.bytes = encoded.size();
    receipt.error_code = encode_code;
    // 发布描述沿用既有编码失败回执；此接口只处理文件阶段。
    receipt.encoded = true;
    if (encoded_output != nullptr) *encoded_output = encoded;
    if (encode_code == ErrorCode::SUCCESS) {
        worldloom::core::PersistEncodedFile(encoded, path,
            ErrorCode::ERR_WORLD_PACKAGE_RELEASE_WRITE_FAILED, &receipt,
            replace_callback, flush_callback, dir_sync_callback);
    }
    scope.Release(&receipt);
    return receipt;
}

ErrorCode WorldPackageReleaseStore::LoadFromFile(
        const std::string& path,
        WorldPackageReleaseDocument* output,
        std::string* error_message) {
    return LoadFromFileImpl(path, output, error_message, true);
}

ErrorCode WorldPackageReleaseStore::LoadFromFileImpl(
        const std::string& path,
        WorldPackageReleaseDocument* output,
        std::string* error_message,
        bool recover
    ) {
    if (output == nullptr) {
        if (error_message != nullptr) *error_message = "世界包发布描述读取输出不能为空";
        return ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID;
    }
    if (path.empty()) {
        if (error_message != nullptr) *error_message = "世界包发布描述路径不能为空";
        return ErrorCode::ERR_WORLD_PACKAGE_RELEASE_READ_FAILED;
    }
    std::error_code lock_probe_error;
    const bool recover_tmp = recover && std::filesystem::exists(
        worldloom::core::PlatformPath(path + ".tmp"), lock_probe_error) && !lock_probe_error;
    ScopedExclusiveLock file_lock(recover_tmp ? path + ".lock" : "");
    if (recover_tmp && !file_lock.Acquired()) {
        if (error_message != nullptr) *error_message = "世界包发布描述正在被其他操作使用";
        return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED;
    }

    // 断电恢复：残留 .tmp 可解码时提升为目标文件；半成品直接清理。
    const std::string tmp_path = path + ".tmp";
    std::error_code exists_ec;
    if (recover_tmp && std::filesystem::exists(worldloom::core::PlatformPath(tmp_path), exists_ec) && !exists_ec) {
        WorldPackageReleaseDocument candidate;
        std::string decode_error = std::string(0, '\0');
        const ErrorCode decode_code = LoadFromFileImpl(
            tmp_path,
            &candidate,
            &decode_error,
            false
        );
        if (decode_code == ErrorCode::SUCCESS) {
            const bool promoted = worldloom::core::AtomicReplaceFile(tmp_path, path);
            if (!promoted) {
                if (error_message != nullptr) *error_message = "release recovery failed to promote temporary file";
                return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_RECOVERY_FAILED;
            }
            std::error_code remove_ec;
            std::filesystem::remove(worldloom::core::PlatformPath(tmp_path), remove_ec);
        } else {
            std::error_code remove_ec;
            std::filesystem::remove(worldloom::core::PlatformPath(tmp_path), remove_ec);
        }
    }

    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) {
        if (error_message != nullptr) *error_message = "世界包发布描述无法打开";
        return ErrorCode::ERR_WORLD_PACKAGE_RELEASE_READ_FAILED;
    }
    try {
        std::vector<u8> encoded{
            std::istreambuf_iterator<char>(stream),
            std::istreambuf_iterator<char>()
        };
        if (!stream.eof() && stream.fail()) {
            if (error_message != nullptr) *error_message = "世界包发布描述读取流失败";
            return ErrorCode::ERR_WORLD_PACKAGE_RELEASE_READ_FAILED;
        }
        return WorldPackageReleaseCodec::Decode(encoded, output, error_message);
    } catch (...) {
        if (error_message != nullptr) *error_message = "世界包发布描述读取分配失败";
        return ErrorCode::ERR_WORLD_PACKAGE_RELEASE_READ_FAILED;
    }
}

ErrorCode WorldPackageContentIndex::BuildFieldContentIndex(
        std::span<const WorldPackageManifest> manifests,
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const WorldPackageReleaseEntry> release_entries,
        const WorldPackageFieldValueSet* value_set,
        WorldPackageFieldContentIndex* output,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    if (output == nullptr ||
        lock_entries.empty() ||
        lock_entries.size() > kWorldPackageMaxManifests ||
        release_entries.size() > kWorldPackageMaxManifests) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            0,
            0,
            "字段内容索引输入无效",
            "提供非空且未超容量的锁定集与发布描述集合",
            error_message,
            diagnostic
        );
    }
    for (const WorldPackageReleaseEntry& release : release_entries) {
        if (release.content_fingerprint == 0) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
                WorldPackageDiagnosticKind::INVALID_MANIFEST,
                release.lock_entry.package_id,
                0,
                "发布描述条目声明的包内容指纹为零",
                "为每个发布包声明非零内容指纹后重试",
                error_message,
                diagnostic
            );
        }
    }
    // value_set 若非空，复用 DS3-PACK-16 的容量/结构校验。
    // 内容索引只用于进程内解释，校验失败沿用 CONTENT_INDEX_INVALID，
    // 与 DS3-PACK-16 ExplainField 沿用 LOCK_INVALID 的语义在结构上对齐。
    if (value_set != nullptr) {
        if (value_set->snapshots.size() > kWorldPackageMaxFieldSourceBindings) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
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
                    ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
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
                    ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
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
                    ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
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
                        ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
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

    // 遍历 manifests 收集候选条目；同一 field_id 可能被多个包声明，
    // 每条候选都进入索引，供作者回溯"字段实际来自哪个包内容"。
    std::vector<WorldPackageFieldContentIndexEntry> candidates = std::vector<WorldPackageFieldContentIndexEntry>(0);
    candidates.reserve(kWorldPackageMaxFieldContentIndexEntries);
    for (const WorldPackageManifest& manifest : manifests) {
        if (manifest.package_id == 0 || manifest.definition_version == 0 ||
            manifest.time_domain_version == 0 ||
            manifest.source_count > kWorldPackageMaxSourceDescriptors ||
            manifest.field_source_count > kWorldPackageMaxFieldSourceBindings) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
                WorldPackageDiagnosticKind::INVALID_MANIFEST,
                manifest.package_id,
                0,
                "清单元数据无效",
                "使用非零包标识和定义版本后重试",
                error_message,
                diagnostic
            );
        }
        for (std::size_t binding_index = 0; binding_index < manifest.field_source_count;
             ++binding_index) {
            const WorldPackageFieldSourceBinding& binding =
                manifest.field_sources[binding_index];
            if (binding.field_id == 0) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
                    WorldPackageDiagnosticKind::INVALID_MANIFEST,
                    manifest.package_id,
                    0,
                    "字段绑定声明的字段标识为零",
                    "为每个字段绑定使用非零字段标识后重试",
                    error_message,
                    diagnostic
                );
            }
            const auto source = std::find_if(
                manifest.source_descriptors.begin(),
                manifest.source_descriptors.begin() + manifest.source_count,
                [source_id = binding.source_id](const WorldPackageSourceDescriptor& candidate) {
                    return candidate.source_id == source_id;
                }
            );
            if (source == manifest.source_descriptors.begin() + manifest.source_count) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
                    WorldPackageDiagnosticKind::INVALID_MANIFEST,
                    manifest.package_id,
                    0,
                    "字段绑定无法回指来源描述",
                    "补齐对应 source_id 的来源描述后重试",
                    error_message,
                    diagnostic
                );
            }
            const u32 provider_package_id =
                source->provider_package_id == 0
                    ? manifest.package_id
                    : source->provider_package_id;
            const auto provider = std::find_if(
                lock_entries.begin(), lock_entries.end(),
                [provider_package_id](const WorldPackageLockEntry& candidate) {
                    return candidate.package_id == provider_package_id;
                }
            );
            const WorldPackageReleaseEntry* release_match = provider == lock_entries.end()
                ? nullptr
                : FindReleaseEntry(release_entries, provider->package_id, provider->version);
            if (release_match == nullptr) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_MISSING_RELEASE,
                    WorldPackageDiagnosticKind::SOURCE_PROVIDER_MISSING,
                    provider_package_id,
                    0,
                    "字段来源包在发布描述中缺失",
                    "补齐对应版本的发布描述条目后重试",
                    error_message,
                    diagnostic
                );
            }
            WorldPackageFieldContentIndexEntry entry{};
            entry.field_id = binding.field_id;
            entry.declaring_package_id = manifest.package_id;
            entry.package_id = provider_package_id;
            entry.package_version = provider->version;
            entry.source_id = binding.source_id;
            entry.content_fingerprint = release_match->content_fingerprint;
            entry.field_declaration_fingerprint = binding.field_declaration_fingerprint;
            if (candidates.size() == kWorldPackageMaxFieldContentIndexEntries) {
                return Fail(ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_CAPACITY_EXCEEDED,
                            WorldPackageDiagnosticKind::INVALID_MANIFEST, 0, 0,
                            "字段内容索引超过容量上限", "拆分清单或提升实现容量后重试",
                            error_message, diagnostic);
            }
            candidates.push_back(entry);
        }
    }

    // 聚合的 value_set 没有包身份；多个声明共享 field_id 时无法确定
    // 快照属于哪一包，因此只为唯一声明附值，不猜测覆盖来源。
    if (value_set != nullptr) {
        for (const WorldPackageFieldValueSnapshot& snapshot : value_set->snapshots) {
            WorldPackageFieldContentIndexEntry* unique_entry = nullptr;
            for (WorldPackageFieldContentIndexEntry& entry : candidates) {
                if (entry.field_id != snapshot.field_id) continue;
                if (unique_entry != nullptr) {
                    unique_entry = nullptr;
                    break;
                }
                unique_entry = &entry;
            }
            if (unique_entry != nullptr) {
                unique_entry->value_fingerprint = snapshot.value_fingerprint;
                unique_entry->value = snapshot;
                unique_entry->has_value = true;
            }
        }
    }

    // 结果超出容量时不写 output，保持传入状态。
    if (candidates.size() > kWorldPackageMaxFieldContentIndexEntries) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_CAPACITY_EXCEEDED,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            0,
            0,
            "字段内容索引超过容量上限",
            "拆分清单或提升实现容量后重试",
            error_message,
            diagnostic
        );
    }

    // 排序定长位置索引，再复制输出；避免嵌套 bytes 在排序/扩容时进入
    // 调试代理的 noexcept 移动。候选数量有公开上限，失败保护旧输出。
    std::vector<std::size_t> order(candidates.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(
        order.begin(),
        order.end(),
        [&candidates](std::size_t left, std::size_t right) {
            const auto& lhs = candidates[left];
            const auto& rhs = candidates[right];
            if (lhs.field_id != rhs.field_id) return lhs.field_id < rhs.field_id;
            if (lhs.declaring_package_id != rhs.declaring_package_id) {
                return lhs.declaring_package_id < rhs.declaring_package_id;
            }
            return lhs.source_id < rhs.source_id;
        }
    );
    std::vector<WorldPackageFieldContentIndexEntry> sorted = std::vector<WorldPackageFieldContentIndexEntry>(0);
    sorted.reserve(candidates.size());
    for (const auto index : order) sorted.push_back(candidates[index]);
    output->entries.swap(sorted);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageContentIndex::BuildRuleSourceIndex(
        std::span<const WorldPackageRuleSourceBinding> bindings,
        WorldPackageRuleSourceIndex* output,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    if (output == nullptr ||
        bindings.size() > kWorldPackageMaxRuleSourceEntries) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_RULE_SOURCE_INVALID,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            0,
            0,
            "规则来源索引输入无效",
            "提供非空输出与未超容量的绑定集合",
            error_message,
            diagnostic
        );
    }
    std::vector<WorldPackageRuleSourceEntry> entries = std::vector<WorldPackageRuleSourceEntry>(0);
    for (std::size_t binding_index = 0; binding_index < bindings.size(); ++binding_index) {
        const WorldPackageRuleSourceBinding& binding = bindings[binding_index];
        if (binding.rule_id == 0 || binding.package_id == 0 ||
            binding.content_fingerprint == 0) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RULE_SOURCE_INVALID,
                WorldPackageDiagnosticKind::INVALID_MANIFEST,
                binding.package_id,
                binding.rule_id,
                "规则来源绑定的标识或内容指纹为零",
                "使用非零规则标识、包标识与内容指纹后重试",
                error_message,
                diagnostic
            );
        }
        for (const WorldPackageRuleSourceEntry& previous : entries) {
            if (previous.rule_id == binding.rule_id) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RULE_SOURCE_DUPLICATE,
                    WorldPackageDiagnosticKind::DUPLICATE_PACKAGE,
                    binding.package_id,
                    binding.rule_id,
                    "规则来源索引包含重复规则标识",
                    "为每个规则标识保留单个来源绑定后重试",
                    error_message,
                    diagnostic
                );
            }
        }
        entries.push_back(WorldPackageRuleSourceEntry{
            .rule_id = binding.rule_id,
            .package_id = binding.package_id,
            .package_version = binding.package_version,
            .definition_version = binding.definition_version,
            .time_domain_version = binding.time_domain_version,
            .content_fingerprint = binding.content_fingerprint
        });
    }
    std::sort(
        entries.begin(),
        entries.end(),
        [](const WorldPackageRuleSourceEntry& lhs,
           const WorldPackageRuleSourceEntry& rhs) {
            if (lhs.rule_id != rhs.rule_id) return lhs.rule_id < rhs.rule_id;
            return lhs.package_id < rhs.package_id;
        }
    );
    output->entries = std::move(entries);
    return ErrorCode::SUCCESS;
}

const WorldPackageFieldContentIndexEntry* WorldPackageContentIndex::FindField(
        const WorldPackageFieldContentIndex& index,
        u64 field_id
    ) {
    for (const WorldPackageFieldContentIndexEntry& entry : index.entries) {
        if (entry.field_id == field_id) return &entry;
    }
    return nullptr;
}

const WorldPackageRuleSourceEntry* WorldPackageContentIndex::FindRule(
        const WorldPackageRuleSourceIndex& index,
        u32 rule_id
    ) {
    for (const WorldPackageRuleSourceEntry& entry : index.entries) {
        if (entry.rule_id == rule_id) return &entry;
    }
    return nullptr;
}

const WorldPackageReleaseEntry* WorldPackageContentIndex::FindReleaseEntry(
        std::span<const WorldPackageReleaseEntry> releases,
        u32 package_id,
        const SemVerVersionPOD& version
    ) {
    for (const WorldPackageReleaseEntry& release : releases) {
        if (release.lock_entry.package_id == package_id &&
            release.lock_entry.version == version) {
            return &release;
        }
    }
    return nullptr;
}

ErrorCode WorldPackageContentIndex::Fail(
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

ErrorCode WorldPackageContentParser::Parse(
        const WorldPackageLoadedContent& content,
        WorldPackageFieldValueSet* output,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            content.package_id,
            0,
            "World package content parser output is null",
            "Pass a non-null WorldPackageFieldValueSet",
            error_message,
            diagnostic
        );
    }
    if (content.bytes.size() < kWorldPackageContentHeaderBytes) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            content.package_id,
            0,
            "World package content blob is shorter than WLP1 header",
            "Provide at least kWorldPackageContentHeaderBytes bytes",
            error_message,
            diagnostic
        );
    }

    WorldPackageContentHeader header{};
    std::memcpy(
        &header,
        content.bytes.data(),
        sizeof(WorldPackageContentHeader)
    );

    if (header.magic != kWorldPackageContentMagic) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_MAGIC,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            content.package_id,
            0,
            "World package content parser magic mismatch",
            "Rebuild content blob with kWorldPackageContentMagic",
            error_message,
            diagnostic
        );
    }
    if (header.schema_version != kWorldPackageContentSchemaVersion) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_VERSION,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            content.package_id,
            0,
            "World package content parser schema version is unsupported",
            "Emit WLP1 with schema_version "
            "kWorldPackageContentSchemaVersion",
            error_message,
            diagnostic
        );
    }

    // header_fingerprint 覆盖 magic + schema_version + entry_count 三段共 12 字节。
    u64 recomputed_hash = 0xCBF29CE484222325ull;
    const auto feed = [&recomputed_hash](u8 value) {
        recomputed_hash = (recomputed_hash ^ static_cast<u64>(value)) *
            0x100000001B3ull;
    };
    const auto feed_u32 = [&feed](u32 value) {
        for (unsigned int shift = 0; shift < 32; shift += 8) {
            feed(static_cast<u8>((value >> shift) & 0xFFu));
        }
    };
    feed_u32(header.magic);
    feed_u32(header.schema_version);
    feed_u32(header.entry_count);
    if (recomputed_hash != header.header_fingerprint) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_HEADER_FINGERPRINT,
            WorldPackageDiagnosticKind::INVALID_MANIFEST,
            content.package_id,
            0,
            "World package content parser header fingerprint mismatch",
            "Recompute FNV-1a over magic + schema_version + entry_count",
            error_message,
            diagnostic
        );
    }

    if (header.entry_count == 0 ||
        header.entry_count > kWorldPackageMaxFieldSourceBindings) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_CAPACITY_EXCEEDED,
            WorldPackageDiagnosticKind::CAPACITY_EXCEEDED,
            content.package_id,
            0,
            "World package content parser exceeds local capacity",
            "Keep entry_count within kWorldPackageMaxFieldSourceBindings",
            error_message,
            diagnostic
        );
    }

    std::vector<WorldPackageFieldValueSnapshot> pending = std::vector<WorldPackageFieldValueSnapshot>(0);
    pending.reserve(static_cast<std::size_t>(header.entry_count));

    std::size_t cursor = kWorldPackageContentHeaderBytes;
    const std::size_t total = content.bytes.size();

    for (u32 index = 0; index < header.entry_count; ++index) {
        if (cursor + kWorldPackageContentFieldEntryBytes > total) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_TRUNCATED,
                WorldPackageDiagnosticKind::INVALID_MANIFEST,
                content.package_id,
                0,
                "World package content parser encountered truncated entry header",
                "Emit at least kWorldPackageContentFieldEntryBytes bytes per entry",
                error_message,
                diagnostic
            );
        }

        WorldPackageContentFieldEntry entry{};
        std::memcpy(
            &entry,
            content.bytes.data() + cursor,
            sizeof(WorldPackageContentFieldEntry)
        );
        cursor += kWorldPackageContentFieldEntryBytes;

        if (entry.field_id == 0) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID,
                WorldPackageDiagnosticKind::INVALID_MANIFEST,
                content.package_id,
                0,
                "World package content parser received zero field_id",
                "Assign non-zero field_id in WLP1 entry",
                error_message,
                diagnostic
            );
        }

        bool duplicate = false;
        for (const WorldPackageFieldValueSnapshot& snapshot : pending) {
            if (snapshot.field_id == entry.field_id) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_DUPLICATE_FIELD,
                WorldPackageDiagnosticKind::DUPLICATE_PACKAGE,
                content.package_id,
                0,
                "World package content parser contains duplicate field_id",
                "Remove duplicate WLP1 entry for this field_id",
                error_message,
                diagnostic
            );
        }

        if (!ValidateEntryShape(entry)) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID,
                WorldPackageDiagnosticKind::INVALID_MANIFEST,
                content.package_id,
                0,
                "World package content parser received invalid entry shape",
                "Match value_size to kind and enforce BOOLEAN is 0/1",
                error_message,
                diagnostic
            );
        }

        if (cursor + static_cast<std::size_t>(entry.value_size) > total) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_TRUNCATED,
                WorldPackageDiagnosticKind::INVALID_MANIFEST,
                content.package_id,
                0,
                "World package content parser encountered truncated payload",
                "Emit value_size bytes of payload after entry header",
                error_message,
                diagnostic
            );
        }

        WorldPackageFieldValueSnapshot snapshot{};
        snapshot.field_id = entry.field_id;
        snapshot.kind = entry.kind;
        snapshot.value_fingerprint = entry.has_value_fingerprint ?
            entry.value_fingerprint : 0;

        const u8* payload = content.bytes.data() + cursor;
        cursor += static_cast<std::size_t>(entry.value_size);

        switch (entry.kind) {
            case WorldPackageFieldValueKind::NONE:
                break;
            case WorldPackageFieldValueKind::INTEGER:
            case WorldPackageFieldValueKind::ENUM:
                snapshot.value_i64 = static_cast<i64>(
                    LoadLittleEndian<u64, i64>(payload)
                );
                break;
            case WorldPackageFieldValueKind::REAL:
                snapshot.value_f64_bits = LoadLittleEndian<u64, u64>(payload);
                break;
            case WorldPackageFieldValueKind::BOOLEAN: {
                i64 flag = static_cast<i64>(
                    LoadLittleEndian<u64, i64>(payload)
                );
                if (flag != 0 && flag != 1) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID,
                        WorldPackageDiagnosticKind::INVALID_MANIFEST,
                        content.package_id,
                        0,
                        "World package content parser received BOOLEAN payload outside 0/1",
                        "Emit 8-byte little-endian 0 or 1 for BOOLEAN entries",
                        error_message,
                        diagnostic
                    );
                }
                snapshot.value_i64 = flag;
                break;
            }
            case WorldPackageFieldValueKind::STRING:
            case WorldPackageFieldValueKind::BYTES:
                snapshot.bytes.assign(payload, payload + static_cast<std::size_t>(entry.value_size));
                break;
            default:
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID,
                    WorldPackageDiagnosticKind::INVALID_MANIFEST,
                    content.package_id,
                    0,
                    "World package content parser received out-of-range kind",
                    "Restrict kind to WorldPackageFieldValueKind enum range",
                    error_message,
                    diagnostic
                );
        }

        pending.push_back(snapshot);
    }

    output->snapshots.swap(pending);
    return ErrorCode::SUCCESS;
}

bool WorldPackageContentParser::ValidateEntryShape(
        const WorldPackageContentFieldEntry& entry
    ) noexcept {
    switch (entry.kind) {
        case WorldPackageFieldValueKind::NONE:
            return entry.value_size == 0;
        case WorldPackageFieldValueKind::INTEGER:
        case WorldPackageFieldValueKind::REAL:
        case WorldPackageFieldValueKind::ENUM:
        case WorldPackageFieldValueKind::BOOLEAN:
            return entry.value_size == 8;
        case WorldPackageFieldValueKind::STRING:
        case WorldPackageFieldValueKind::BYTES:
            return entry.value_size > 0 &&
                entry.value_size <= kWorldPackageMaxFieldValueBytes;
        default:
            return false;
    }
}

ErrorCode WorldPackageContentParser::Fail(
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
