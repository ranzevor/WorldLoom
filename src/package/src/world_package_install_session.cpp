#include <worldloom/package/world_package_install_session.hpp>

namespace worldloom::package {

ErrorCode WorldPackageInstallSessionCodec::Encode(
        const WorldPackageInstallSessionIndex& index,
        std::vector<u8>* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            "install session index output is null",
            error_message
        );
    }
    if (index.entries.size() > kWorldPackageMaxManifests) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            "install session index exceeds maximum manifest count",
            error_message
        );
    }
    // 索引内部条目必须与 header 一致（编码时以 entries 为准，重建头字段）。
    try {
        // 先把所有条目写成字节序列。
        std::vector<u8> entry_bytes = std::vector<u8>(0);
        entry_bytes.reserve(index.entries.size() * kWorldPackageInstallSessionEntryBytes);
        for (const WorldPackageInstalledEntry& entry : index.entries) {
            for (const u32 value :
                 {entry.package_id, entry.major, entry.minor, entry.patch,
                  entry.bundle_fingerprint_lo, entry.bundle_fingerprint_hi,
                  entry.ref_count}) {
                entry_bytes.push_back(static_cast<u8>(value & 0xFFu));
                entry_bytes.push_back(static_cast<u8>((value >> 8) & 0xFFu));
                entry_bytes.push_back(static_cast<u8>((value >> 16) & 0xFFu));
                entry_bytes.push_back(static_cast<u8>((value >> 24) & 0xFFu));
            }
        }
        // index_fingerprint 是对"entry_count(4) + entry_bytes_total(4)"这 8
        // 字节小端头部做 FNV-1a，与 ComputeWorldPackageContentFingerprint
        // 复用同一个算法，但输入是索引自身的结构描述，不是发布内容。
        std::vector<u8> fingerprint_input = std::vector<u8>(0);
        fingerprint_input.reserve(8);
        const u32 entry_count = static_cast<u32>(index.entries.size());
        const u32 entry_bytes_total =
            static_cast<u32>(index.entries.size() * kWorldPackageInstallSessionEntryBytes);
        for (unsigned int shift = 0; shift < 32; shift += 8) {
            fingerprint_input.push_back(static_cast<u8>((entry_count >> shift) & 0xFFu));
        }
        for (unsigned int shift = 0; shift < 32; shift += 8) {
            fingerprint_input.push_back(
                static_cast<u8>((entry_bytes_total >> shift) & 0xFFu)
            );
        }
        const u64 index_fingerprint_value =
            ComputeWorldPackageContentFingerprint(fingerprint_input);
        const u32 index_fingerprint_lo = static_cast<u32>(index_fingerprint_value & 0xFFFFFFFFu);
        const u32 index_fingerprint_hi =
            static_cast<u32>((index_fingerprint_value >> 32) & 0xFFFFFFFFu);

        std::vector<u8> bytes = std::vector<u8>(0);
        bytes.reserve(kWorldPackageInstallSessionIndexHeaderBytes + entry_bytes.size());
        for (const u8 value : {
                 static_cast<u8>(kWorldPackageInstallSessionMagic & 0xFFu),
                 static_cast<u8>((kWorldPackageInstallSessionMagic >> 8) & 0xFFu),
                 static_cast<u8>((kWorldPackageInstallSessionMagic >> 16) & 0xFFu),
                 static_cast<u8>((kWorldPackageInstallSessionMagic >> 24) & 0xFFu),
                 static_cast<u8>(kWorldPackageInstallSessionSchemaVersion & 0xFFu),
                 static_cast<u8>((kWorldPackageInstallSessionSchemaVersion >> 8) & 0xFFu),
                 static_cast<u8>((kWorldPackageInstallSessionSchemaVersion >> 16) & 0xFFu),
                 static_cast<u8>((kWorldPackageInstallSessionSchemaVersion >> 24) & 0xFFu),
                 static_cast<u8>(entry_count & 0xFFu),
                 static_cast<u8>((entry_count >> 8) & 0xFFu),
                 static_cast<u8>((entry_count >> 16) & 0xFFu),
                 static_cast<u8>((entry_count >> 24) & 0xFFu),
                 static_cast<u8>(0u),
                 static_cast<u8>(0u),
                 static_cast<u8>(0u),
                 static_cast<u8>(0u),
                 static_cast<u8>(index_fingerprint_lo & 0xFFu),
                 static_cast<u8>((index_fingerprint_lo >> 8) & 0xFFu),
                 static_cast<u8>((index_fingerprint_lo >> 16) & 0xFFu),
                 static_cast<u8>((index_fingerprint_lo >> 24) & 0xFFu),
                 static_cast<u8>(index_fingerprint_hi & 0xFFu),
                 static_cast<u8>((index_fingerprint_hi >> 8) & 0xFFu),
                 static_cast<u8>((index_fingerprint_hi >> 16) & 0xFFu),
                 static_cast<u8>((index_fingerprint_hi >> 24) & 0xFFu)
             }) {
            bytes.push_back(value);
        }
        bytes.insert(bytes.end(), entry_bytes.begin(), entry_bytes.end());
        *output = std::move(bytes);
        return ErrorCode::SUCCESS;
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            "install session index encode allocation failed",
            error_message
        );
    }
}

ErrorCode WorldPackageInstallSessionCodec::Decode(
        std::span<const u8> input,
        WorldPackageInstallSessionIndex* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            "install session index output is null",
            error_message
        );
    }
    try {
        if (input.size() < kWorldPackageInstallSessionIndexHeaderBytes) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                "install session index header truncated",
                error_message
            );
        }
        ByteReader header(input.first(kWorldPackageInstallSessionIndexHeaderBytes));
        u32 magic = 0;
        u32 schema_version = 0;
        u32 entry_count = 0;
        u32 reserved = 0;
        u32 index_fingerprint_lo = 0;
        u32 index_fingerprint_hi = 0;
        if (!header.ReadU32(&magic) || !header.ReadU32(&schema_version) ||
            !header.ReadU32(&entry_count) || !header.ReadU32(&reserved) ||
            !header.ReadU32(&index_fingerprint_lo) ||
            !header.ReadU32(&index_fingerprint_hi)) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                "install session index header fields unreadable",
                error_message
            );
        }
        const u64 index_fingerprint_value =
            (static_cast<u64>(index_fingerprint_hi) << 32) |
            static_cast<u64>(index_fingerprint_lo);
        if (magic != kWorldPackageInstallSessionMagic) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                "install session index magic mismatch",
                error_message
            );
        }
        if (schema_version != kWorldPackageInstallSessionSchemaVersion) {
            // WIN1 schema v1 是 24 字节条目布局，v2 追加 ref_count 后变为 28 字节。
            // 不引入自动迁移，避免宿主静默把无引用计数语义的历史索引当作用户
            // 未使用状态的 v2 索引。
            const char* reason = (schema_version == 1)
                ? "install session index schema v1 is no longer supported"
                : "install session index schema version unsupported";
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                reason,
                error_message
            );
        }
        if (reserved != 0) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                "install session index reserved field nonzero",
                error_message
            );
        }
        if (entry_count > kWorldPackageMaxManifests) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                "install session index entry count exceeds maximum",
                error_message
            );
        }
        const u64 entry_bytes_total =
            static_cast<u64>(entry_count) * kWorldPackageInstallSessionEntryBytes;
        if (entry_bytes_total > input.size() - kWorldPackageInstallSessionIndexHeaderBytes) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                "install session index entry bytes missing",
                error_message
            );
        }
        if (kWorldPackageInstallSessionIndexHeaderBytes + entry_bytes_total !=
            input.size()) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                "install session index trailing bytes",
                error_message
            );
        }
        // 索引自身指纹校验：与 Encode 相同的算法与输入。
        std::vector<u8> fingerprint_input = std::vector<u8>(0);
        fingerprint_input.reserve(8);
        for (unsigned int shift = 0; shift < 32; shift += 8) {
            fingerprint_input.push_back(static_cast<u8>((entry_count >> shift) & 0xFFu));
        }
        for (unsigned int shift = 0; shift < 32; shift += 8) {
            fingerprint_input.push_back(
                static_cast<u8>(
                    (static_cast<u32>(entry_bytes_total) >> shift) & 0xFFu
                )
            );
        }
        const u64 expected_fingerprint =
            ComputeWorldPackageContentFingerprint(fingerprint_input);
        if (expected_fingerprint != index_fingerprint_value) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                "install session index fingerprint mismatch",
                error_message
            );
        }

        const std::size_t entry_table_offset = kWorldPackageInstallSessionIndexHeaderBytes;
        ByteReader table(input.subspan(
            entry_table_offset,
            static_cast<std::size_t>(entry_bytes_total)
        ));
        std::vector<WorldPackageInstalledEntry> entries = std::vector<WorldPackageInstalledEntry>(0);
        entries.reserve(entry_count);
        for (u32 i = 0; i < entry_count; ++i) {
            WorldPackageInstalledEntry entry;
            if (!table.ReadU32(&entry.package_id) ||
                !table.ReadU32(&entry.major) || !table.ReadU32(&entry.minor) ||
                !table.ReadU32(&entry.patch) ||
                !table.ReadU32(&entry.bundle_fingerprint_lo) ||
                !table.ReadU32(&entry.bundle_fingerprint_hi) ||
                !table.ReadU32(&entry.ref_count)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                    "install session index entry fields unreadable",
                    error_message
                );
            }
            if (entry.BundleFingerprint() == 0) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                    "install session index entry bundle fingerprint zero",
                    error_message
                );
            }
            if (entry.ref_count > kWorldPackageInstallSessionMaxRefCount) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                    "install session index entry reference count exceeds maximum",
                    error_message
                );
            }
            // (package_id, version) 无重复。
            const SemVerVersionPOD entry_version = entry.Version();
            for (const WorldPackageInstalledEntry& existing : entries) {
                if (existing.package_id == entry.package_id &&
                    existing.Version() == entry_version) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                        "install session index duplicate package and version",
                        error_message
                    );
                }
            }
            entries.push_back(entry);
        }

        WorldPackageInstallSessionIndex index;
        index.header.magic = magic;
        index.header.schema_version = schema_version;
        index.header.entry_count = entry_count;
        index.header.reserved = reserved;
        index.header.index_fingerprint_lo =
            static_cast<u32>(index_fingerprint_value & 0xFFFFFFFFu);
        index.header.index_fingerprint_hi =
            static_cast<u32>((index_fingerprint_value >> 32) & 0xFFFFFFFFu);
        index.entries = std::move(entries);
        *output = std::move(index);
        return ErrorCode::SUCCESS;
    } catch (...) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            "install session index decode allocation failed",
            error_message
        );
    }
}

ErrorCode WorldPackageInstallSessionCodec::Fail(
        ErrorCode code,
        const char* reason,
        std::string* error_message
    ) {
    if (error_message != nullptr) *error_message = reason;
    return code;
}

WorldPackageInstallSessionPersistReceipt WorldPackageInstallSessionStore::SaveToFile(
        const WorldPackageInstallSessionIndex& index,
        const std::string& path,
        std::vector<u8>* encoded_output,
        const WorldPackageInstallSessionStore::ReplaceCallback& replace_callback,
        const WorldPackageInstallSessionStore::FlushCallback& flush_callback,
        const WorldPackageInstallSessionStore::DirectorySyncCallback& dir_sync_callback,
        const WorldPackageInstallSessionStore::LockAcquireCallback& lock_acquire_callback,
        const WorldPackageInstallSessionStore::LockReleaseCallback& lock_release_callback) {
    WorldPackageInstallSessionPersistReceipt receipt;
    if (path.empty()) {
        receipt.error_code = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
        return receipt;
    }

    LockScope scope;
    scope.acquire = &lock_acquire_callback;
    scope.release = &lock_release_callback;
    scope.lock_path = path + ".lock";
    if (!scope.Acquire(&receipt)) return receipt;

    std::vector<u8> encoded = std::vector<u8>(0);
    std::string encode_error = std::string(0, '\0');
    const ErrorCode encode_code = WorldPackageInstallSessionCodec::Encode(
        index, &encoded, &encode_error);
    receipt.bytes = encoded.size();
    receipt.error_code = encode_code;
    receipt.encoded = encode_code == ErrorCode::SUCCESS;
    if (receipt.encoded && encoded_output != nullptr) *encoded_output = encoded;
    if (encode_code == ErrorCode::SUCCESS) {
        worldloom::core::PersistEncodedFile(encoded, path,
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID, &receipt,
            replace_callback, flush_callback, dir_sync_callback);
    }
    scope.Release(&receipt);
    return receipt;
}

ErrorCode WorldPackageInstallSessionStore::LoadFromFile(
        const std::string& path,
        WorldPackageInstallSessionIndex* output,
        std::string* error_message) {
    return LoadFromFileImpl(path, output, error_message, true);
}

ErrorCode WorldPackageInstallSessionStore::LoadFromFileImpl(
        const std::string& path,
        WorldPackageInstallSessionIndex* output,
        std::string* error_message,
        bool recover
    ) {
    if (output == nullptr) {
        if (error_message != nullptr) *error_message = "install session index output is null";
        return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
    }
    if (path.empty()) {
        if (error_message != nullptr) *error_message = "install session index path is empty";
        return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
    }
    ScopedExclusiveLock file_lock(recover ? path + ".lock" : "");
    if (recover && !file_lock.Acquired()) {
        if (error_message != nullptr) *error_message = "install session index is busy";
        return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED;
    }

    // 断电恢复：目标文件缺失或损坏时，尝试把残留 .tmp 提升为目标。
    // 提升只在 tmp 字节可被 Codec 解码成功时发生；tmp 也是半成品时直接删除。
    const std::string tmp_path = path + ".tmp";
    std::error_code exists_ec;
    if (recover && std::filesystem::exists(worldloom::core::PlatformPath(tmp_path), exists_ec) && !exists_ec) {
        WorldPackageInstallSessionIndex candidate;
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
            if (promoted) {
                std::error_code remove_ec;
                std::filesystem::remove(worldloom::core::PlatformPath(tmp_path), remove_ec);
                // 通过正常路径继续读取（避免二次进入恢复分支）。
            } else {
                if (error_message != nullptr) *error_message = "install session index recovery failed to promote temporary file";
                return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_RECOVERY_FAILED;
            }
        } else {
            // tmp 是半成品：清理后继续读目标（宿主可能仍能读到旧版有效索引）。
            std::error_code remove_ec;
            std::filesystem::remove(worldloom::core::PlatformPath(tmp_path), remove_ec);
        }
    }

    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) {
        if (error_message != nullptr) *error_message = "install session index cannot be opened";
        return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
    }
    try {
        std::vector<u8> bytes{
            std::istreambuf_iterator<char>(stream),
            std::istreambuf_iterator<char>()
        };
        if (!stream.eof() && stream.fail()) {
            if (error_message != nullptr) *error_message = "install session index read stream failed";
            return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
        }
        return WorldPackageInstallSessionCodec::Decode(bytes, output, error_message);
    } catch (...) {
        if (error_message != nullptr) *error_message = "install session index read allocation failed";
        return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
    }
}

ErrorCode WorldPackageInstallSession::OpenOrCreate(
        const std::string& root,
        WorldPackageInstallSession* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            "install session output is null",
            error_message
        );
    }
    if (root.empty()) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,
            "root path is empty",
            error_message
        );
    }
    std::error_code create_error;
    if (!worldloom::core::EnsureDirectoryTree(worldloom::core::PlatformPath(root))) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,
            "cannot create install session root directory",
            error_message
        );
    }
    if (!std::filesystem::is_directory(worldloom::core::PlatformPath(root), create_error) ||
        create_error) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,
            "install session root path is not a directory",
            error_message
        );
    }

    ScopedExclusiveLock session_lock(root + "/.install-session.lock");
    if (!session_lock.Acquired()) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED,
            "install session is busy",
            error_message
        );
    }
    const std::string index_path = root + "/.install-index";
    const std::string temporary_path = index_path + ".tmp";
    const bool index_exists = std::filesystem::exists(worldloom::core::PlatformPath(index_path), create_error);
    if (create_error) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                    "cannot inspect install session index", error_message);
    }
    const bool temporary_exists = std::filesystem::exists(worldloom::core::PlatformPath(temporary_path), create_error);
    if (create_error) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_RECOVERY_FAILED,
                    "cannot inspect temporary install session index", error_message);
    }

    // 目标缺失也必须先恢复有效临时索引，不能让空索引保存清除已有 .tmp。
    if (index_exists || temporary_exists) {
        WorldPackageInstallSessionIndex index;
        const ErrorCode load_code = WorldPackageInstallSessionStore::LoadFromFile(
            index_path,
            &index,
            error_message
        );
        if (load_code == ErrorCode::SUCCESS) {
            *output = WorldPackageInstallSession(root, index);
            return ErrorCode::SUCCESS;
        }
        if (index_exists || load_code != ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID) {
            return load_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED
                || load_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_RECOVERY_FAILED
                ? load_code
                : ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
        }

        // 无目标、无有效临时索引：只在恢复路径已清理临时文件时创建空索引。
        // 文件查询或清理失败不能降级成覆盖写入。
        const bool remaining_index = std::filesystem::exists(worldloom::core::PlatformPath(index_path), create_error);
        if (create_error || remaining_index) return load_code;
        const bool remaining_temporary = std::filesystem::exists(worldloom::core::PlatformPath(temporary_path), create_error);
        if (create_error || remaining_temporary) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_RECOVERY_FAILED,
                        "temporary install session index was not recovered or removed", error_message);
        }
    }

    // 空索引：entry_count = 0，index_fingerprint 由 Codec 计算。
    WorldPackageInstallSessionIndex empty_index;
    empty_index.header.magic = kWorldPackageInstallSessionMagic;
    empty_index.header.schema_version = kWorldPackageInstallSessionSchemaVersion;
    empty_index.header.entry_count = 0;
    empty_index.header.reserved = 0;
    const WorldPackageInstallSessionPersistReceipt receipt =
        WorldPackageInstallSessionStore::SaveToFile(empty_index, index_path);
    if (!receipt.Succeeded()) {
        return receipt.error_code;
    }
    *output = WorldPackageInstallSession(root, empty_index);
    if (error_message != nullptr) error_message->clear();
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageInstallSession::Install(
        const WorldPackageInstallableBundle& bundle,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence) {
    if (root_.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,
                    "install session is not open", error_message);
    }
    ScopedExclusiveLock session_lock(SessionLockPath());
    if (!session_lock.Acquired()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED,
                    "install session is busy", error_message);
    }
    const ErrorCode refresh_code = RefreshIndex(error_message);
    if (refresh_code != ErrorCode::SUCCESS) return refresh_code;
    // 先检查原入口的头部及重复安装，再准备全部候选；此时尚无包目录副作用。
    if (bundle.header.magic != kWorldPackageInstallableMagic ||
        bundle.header.schema_version != kWorldPackageInstallableSchemaVersion ||
        bundle.entries.empty() ||
        bundle.header.entry_count != bundle.entries.size() ||
        bundle.header.entry_count > kWorldPackageMaxManifests ||
        bundle.header.release_fingerprint == 0) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            "install session bundle header is invalid",
            error_message
        );
    }
    // 2. 检查索引内是否有重复条目。
    for (const WorldPackageInstallableBundleEntry& bundle_entry : bundle.entries) {
        const SemVerVersionPOD version = bundle_entry.Version();
        if (FindEntry(bundle_entry.package_id, version) != nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_DUPLICATE,
                ("package already installed (package_id=" +
                 std::to_string(bundle_entry.package_id) + ", version=" +
                 std::to_string(bundle_entry.major) + "." +
                 std::to_string(bundle_entry.minor) + "." +
                 std::to_string(bundle_entry.patch) + ")").c_str(),
                error_message
            );
        }
    }
    if (index_.entries.size() > kWorldPackageMaxManifests ||
        bundle.entries.size() > kWorldPackageMaxManifests - index_.entries.size()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                    "install session index exceeds maximum manifest count", error_message);
    }
    // Encode 只验证布局；Decode 才核对发布清单、内容指纹及逐条对应。
    std::vector<u8> bundle_bytes(0);
    WorldPackageInstallableBundle checked_bundle;
    if (WorldPackageInstallableBundleCodec::Encode(bundle, &bundle_bytes) != ErrorCode::SUCCESS ||
        WorldPackageInstallableBundleCodec::Decode(bundle_bytes, &checked_bundle) != ErrorCode::SUCCESS) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                    "install session bundle content is invalid", error_message);
    }
    WorldPackageInstallSessionIndex candidate;
    candidate.entries = index_.entries;
    candidate.entries.reserve(index_.entries.size() + bundle.entries.size());
    std::vector<PreparedInstallPath> paths(0);
    paths.reserve(bundle.entries.size());
    for (const WorldPackageInstallableBundleEntry& bundle_entry : bundle.entries) {
        WorldPackageInstalledEntry entry;
        entry.package_id = bundle_entry.package_id;
        entry.major = bundle_entry.major;
        entry.minor = bundle_entry.minor;
        entry.patch = bundle_entry.patch;
        entry.SetBundleFingerprint(bundle.header.release_fingerprint);
        entry.ref_count = 0;
        std::string subdir(root_);
        subdir.append("/").append(entry.SubdirectoryName());
        std::string bundle_path(subdir);
        bundle_path.append("/bundle.wlr1");
        paths.emplace_back(subdir, bundle_path);
        candidate.entries.push_back(entry);
    }
    std::vector<u8> index_bytes(0);
    WorldPackageInstallSessionIndex checked_index;
    if (WorldPackageInstallSessionCodec::Encode(candidate, &index_bytes) != ErrorCode::SUCCESS ||
        WorldPackageInstallSessionCodec::Decode(index_bytes, &checked_index) != ErrorCode::SUCCESS) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                    "install session candidate index is invalid", error_message);
    }
    const std::string index_path = IndexPath();
    OwnedInstallDirectories cleanup(paths);
    ErrorCode failure = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID;
    const char* reason = "cannot prepare installed bundle files";
    try {
        for (const auto& path : paths) {
            // 原生创建成功后只递增计数，不再分配或转换路径；既有目标不归本次清理。
            if (!CreateInstallDirectory(path.directory)) {
                reason = "cannot create package subdirectory";
                if (!cleanup.Rollback()) failure = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROLLBACK_FAILED;
                return InstallFailure(failure, reason, error_message);
            }
            cleanup.Created();
            const auto bundle_receipt = WorldPackageInstallableBundleStore::SaveToFile(
                checked_bundle, path.bundle_path);
            if (!bundle_receipt.Succeeded()) {
                reason = "cannot write bundle file into package subdirectory";
                if (!cleanup.Rollback()) failure = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROLLBACK_FAILED;
                return InstallFailure(failure, reason, error_message);
            }
        }
        failure = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
        reason = "cannot persist install session index";
        const auto receipt = WorldPackageInstallSessionStore::SaveToFile(
            checked_index, index_path, nullptr, index_persistence.replace, index_persistence.flush,
            index_persistence.sync_directory, index_persistence.acquire_lock, index_persistence.release_lock);
        if (receipt.replaced) {
            // 索引已可见：先无抛出解除目录清理并采用候选，再交付可能分配的诊断。
            cleanup.Committed();
            index_.entries.swap(checked_index.entries);
            index_.header = checked_index.header;
        }
        if (receipt.Succeeded()) return ErrorCode::SUCCESS;
        failure = receipt.error_code;
        if (receipt.replaced) {
            return InstallFailure(failure,
                "install index was replaced; persistence confirmation failed; installed bundles were retained",
                error_message);
        }
        if (!cleanup.Rollback()) {
            failure = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROLLBACK_FAILED;
        }
        return InstallFailure(failure, reason, error_message);
    } catch (...) {
        if (!cleanup.Rollback()) {
            failure = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROLLBACK_FAILED;
        }
        return InstallFailure(failure, reason, error_message);
    }
}

ErrorCode WorldPackageInstallSession::Uninstall(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence) {
    if (root_.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,
                    "install session is not open", error_message);
    }
    ScopedExclusiveLock session_lock(SessionLockPath());
    if (!session_lock.Acquired()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED,
                    "install session is busy", error_message);
    }
    const ErrorCode refresh_code = RefreshIndex(error_message);
    if (refresh_code != ErrorCode::SUCCESS) return refresh_code;
    const WorldPackageInstalledEntry* entry = FindEntry(package_id, version);
    if (entry == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_NOT_INSTALLED,
            ("package not installed (package_id=" + std::to_string(package_id) +
             ", version=" + std::to_string(version.major) + "." +
             std::to_string(version.minor) + "." + std::to_string(version.patch) +
             ")").c_str(),
            error_message
        );
    }
    // ref_count > 0 时拒绝卸载，保证宿主仍在使用中的包不会被
    // 从磁盘与索引中移除。内存与磁盘状态均不修改。
    if (entry->ref_count > 0) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_IN_USE,
            ("package is referenced and cannot be uninstalled (package_id=" +
             std::to_string(package_id) + ", version=" +
             std::to_string(version.major) + "." + std::to_string(version.minor) +
             "." + std::to_string(version.patch) + ", ref_count=" +
             std::to_string(entry->ref_count) + ")").c_str(),
            error_message
        );
    }
    const std::string subdir = root_ + "/" + entry->SubdirectoryName();
    // Commit the new index before any irreversible deletion. A pre-replace
    // failure leaves both old index and bundle usable; a later failure may
    // leave an unreferenced directory, never an installed entry with no bundle.
    WorldPackageInstallSessionIndex candidate = index_;
    candidate.entries.erase(std::remove_if(candidate.entries.begin(), candidate.entries.end(),
        [package_id, version](const WorldPackageInstalledEntry& value) {
            return value.package_id == package_id && value.Version() == version;
        }), candidate.entries.end());
    const auto receipt = WorldPackageInstallSessionStore::SaveToFile(
        candidate, IndexPath(), nullptr, index_persistence.replace, index_persistence.flush,
        index_persistence.sync_directory, index_persistence.acquire_lock, index_persistence.release_lock);
    if (receipt.replaced) index_.entries.swap(candidate.entries);
    if (!receipt.Succeeded()) {
        return Fail(receipt.error_code,
            receipt.replaced ? "uninstall index replaced; durability unconfirmed; bundle retained for read-only recovery" :
                               "uninstall index not replaced; original bundle and index retained",
            error_message);
    }
    std::error_code fs_error;
    std::filesystem::remove_all(worldloom::core::PlatformPath(subdir), fs_error);
    if (fs_error) return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,
        "uninstall index committed; unreferenced bundle directory requires cleanup", error_message);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageInstallSession::LoadBundle(
        u32 package_id,
        const SemVerVersionPOD& version,
        WorldPackageInstallableBundle* output,
        std::string* error_message) {
    if (output == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            "install session bundle output is null",
            error_message
        );
    }
    const WorldPackageInstalledEntry* entry = FindEntry(package_id, version);
    if (entry == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_NOT_INSTALLED,
            ("package not installed (package_id=" + std::to_string(package_id) +
             ", version=" + std::to_string(version.major) + "." +
             std::to_string(version.minor) + "." + std::to_string(version.patch) +
             ")").c_str(),
            error_message
        );
    }
    std::string bundle_path(root_);
    bundle_path.append("/").append(entry->SubdirectoryName()).append("/bundle.wlr1");
    WorldPackageInstallableBundle candidate;
    const ErrorCode load_code = WorldPackageInstallableBundleStore::LoadFromFile(
        bundle_path,
        &candidate,
        error_message
    );
    if (load_code != ErrorCode::SUCCESS) return load_code;
    if (candidate.header.release_fingerprint != entry->BundleFingerprint()) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            "installed bundle fingerprint mismatch",
            error_message
        );
    }
    *output = std::move(candidate);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldPackageInstallSession::AcquireReference(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence) {
    return AcquireReferenceWithReceipt(package_id, version, error_message, index_persistence).error_code;
}

WorldPackageInstallReferenceReceipt WorldPackageInstallSession::AcquireReferenceWithReceipt(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence) {
    WorldPackageInstallReferenceReceipt receipt;
    try {
        receipt.error_code = AcquireReferenceImpl(package_id, version, error_message, index_persistence, &receipt);
    } catch (...) {
        receipt.error_code = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
        SetReferenceExceptionMessage(error_message);
    }
    return receipt;
}

ErrorCode WorldPackageInstallSession::ReleaseReference(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence) {
    return ReleaseReferenceWithReceipt(package_id, version, error_message, index_persistence).error_code;
}

WorldPackageInstallReferenceReceipt WorldPackageInstallSession::ReleaseReferenceWithReceipt(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence) {
    WorldPackageInstallReferenceReceipt receipt;
    try {
        receipt.error_code = ReleaseReferenceImpl(package_id, version, error_message, index_persistence, &receipt);
    } catch (...) {
        receipt.error_code = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
        SetReferenceExceptionMessage(error_message);
    }
    return receipt;
}

void WorldPackageInstallSession::SetReferenceExceptionMessage(std::string* error_message) noexcept {
    // 诊断文本也可能分配失败，不能使本次引用修改的事实回执丢失。
    try { if (error_message != nullptr) *error_message = "reference operation preparation failed"; }
    catch (...) {}
}

ErrorCode WorldPackageInstallSession::AcquireReferenceImpl(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence,
        WorldPackageInstallReferenceReceipt* result
    ) {
    if (root_.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,
                    "install session is not open", error_message);
    }
    ScopedExclusiveLock session_lock(SessionLockPath());
    if (!session_lock.Acquired()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED,
                    "install session is busy", error_message);
    }
    const ErrorCode refresh_code = RefreshIndex(error_message);
    if (refresh_code != ErrorCode::SUCCESS) return refresh_code;
    const WorldPackageInstalledEntry* entry = FindEntry(package_id, version);
    if (entry == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_NOT_INSTALLED,
            ("package not installed (package_id=" + std::to_string(package_id) +
             ", version=" + std::to_string(version.major) + "." +
             std::to_string(version.minor) + "." + std::to_string(version.patch) +
             ")").c_str(),
            error_message
        );
    }
    result->count_known = true;
    result->count_before = result->count_after = entry->ref_count;
    if (entry->ref_count >= kWorldPackageInstallSessionMaxRefCount) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            ("reference count overflow (package_id=" + std::to_string(package_id) +
             ", version=" + std::to_string(version.major) + "." +
             std::to_string(version.minor) + "." + std::to_string(version.patch) +
             ", ref_count=" + std::to_string(entry->ref_count) + ")").c_str(),
            error_message
        );
    }
    return AdjustReferenceCount(package_id, version, +1, error_message, index_persistence, result);
}

ErrorCode WorldPackageInstallSession::ReleaseReferenceImpl(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence,
        WorldPackageInstallReferenceReceipt* result
    ) {
    if (root_.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,
                    "install session is not open", error_message);
    }
    ScopedExclusiveLock session_lock(SessionLockPath());
    if (!session_lock.Acquired()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED,
                    "install session is busy", error_message);
    }
    const ErrorCode refresh_code = RefreshIndex(error_message);
    if (refresh_code != ErrorCode::SUCCESS) return refresh_code;
    const WorldPackageInstalledEntry* entry = FindEntry(package_id, version);
    if (entry == nullptr) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_NOT_INSTALLED,
            ("package not installed (package_id=" + std::to_string(package_id) +
             ", version=" + std::to_string(version.major) + "." +
             std::to_string(version.minor) + "." + std::to_string(version.patch) +
             ")").c_str(),
            error_message
        );
    }
    result->count_known = true;
    result->count_before = result->count_after = entry->ref_count;
    if (entry->ref_count == 0) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_IN_USE,
            ("reference count underflow (package_id=" + std::to_string(package_id) +
             ", version=" + std::to_string(version.major) + "." +
             std::to_string(version.minor) + "." + std::to_string(version.patch) +
             ")").c_str(),
            error_message
        );
    }
    return AdjustReferenceCount(package_id, version, -1, error_message, index_persistence, result);
}

u32 WorldPackageInstallSession::GetReferenceCount(
        u32 package_id,
        const SemVerVersionPOD& version
    ) const noexcept {
    const WorldPackageInstalledEntry* entry = FindEntry(package_id, version);
    return entry != nullptr ? entry->ref_count : 0;
}

WorldPackageInstallSession::WorldPackageInstallSession(
        const std::string& root,
        const WorldPackageInstallSessionIndex& index
    ): root_(root), index_(index) {}

WorldPackageInstallSessionPersistReceipt WorldPackageInstallSession::PersistIndex(
        const WorldPackageInstallSessionIndexPersistenceCallbacks& callbacks
    ) {
    return WorldPackageInstallSessionStore::SaveToFile(
        index_, IndexPath(), nullptr, callbacks.replace, callbacks.flush,
        callbacks.sync_directory, callbacks.acquire_lock, callbacks.release_lock);
}

ErrorCode WorldPackageInstallSession::RefreshIndex(std::string* error_message) {
    if (root_.empty()) {
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,
                    "install session is not open", error_message);
    }
    WorldPackageInstallSessionIndex fresh;
    const ErrorCode code = WorldPackageInstallSessionStore::LoadFromFile(
        IndexPath(), &fresh, error_message);
    if (code == ErrorCode::SUCCESS) index_ = std::move(fresh);
    return code;
}

const WorldPackageInstalledEntry* WorldPackageInstallSession::FindEntry(
        u32 package_id,
        const SemVerVersionPOD& version
    ) const noexcept {
    for (const WorldPackageInstalledEntry& entry : index_.entries) {
        if (entry.package_id == package_id && entry.Version() == version) {
            return &entry;
        }
    }
    return nullptr;
}

ErrorCode WorldPackageInstallSession::Fail(
        ErrorCode code,
        const char* reason,
        std::string* error_message
    ) {
    if (error_message != nullptr) *error_message = reason;
    return code;
}

ErrorCode WorldPackageInstallSession::InstallFailure(
        ErrorCode code, const char* reason, std::string* error_message
    ) noexcept {
    try {
        if (error_message != nullptr) {
            *error_message = code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROLLBACK_FAILED
                ? "cannot roll back package subdirectories created during install" : reason;
        }
    } catch (...) {}
    return code;
}

ErrorCode WorldPackageInstallSession::AdjustReferenceCount(
        u32 package_id,
        const SemVerVersionPOD& version,
        i32 delta,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence,
        WorldPackageInstallReferenceReceipt* result
    ) {
    WorldPackageInstalledEntry* entry = nullptr;
    for (WorldPackageInstalledEntry& candidate : index_.entries) {
        if (candidate.package_id == package_id && candidate.Version() == version) {
            entry = &candidate;
            break;
        }
    }
    if (entry == nullptr) {
        return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_NOT_INSTALLED;
    }
    const u32 old_value = entry->ref_count;
    entry->ref_count = static_cast<u32>(static_cast<i32>(old_value) + delta);
    WorldPackageInstallSessionPersistReceipt receipt;
    try {
        receipt = PersistIndex(index_persistence);
    } catch (...) {
        // SaveToFile 的可见替换及其后确认由公共文件路径捕获并报告；
        // 到这里的异常发生于该路径之前，撤销内存预记账。
        entry->ref_count = old_value;
        return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
    }
    result->applied = receipt.replaced;
    result->count_after = receipt.replaced ? entry->ref_count : old_value;
    if (!receipt.Succeeded()) {
        if (!receipt.replaced) {
            entry->ref_count = old_value;
            return receipt.error_code;
        }
        return Fail(receipt.error_code,
                    "reference count index was replaced; persistence confirmation failed; new count was retained",
                    error_message);
    }
    return ErrorCode::SUCCESS;
}

} // namespace worldloom::package
