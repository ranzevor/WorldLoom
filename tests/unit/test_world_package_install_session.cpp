// DS3 契约 13：包安装/卸载会话。
// 安装根目录 + 单个索引文件 + 每包一个子目录，子目录内嵌一份 WLR1 bundle 副本。

#include <worldloom/package/world_package_install_session.hpp>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::package;

namespace {

// 字节宽度与布局锁定。
static_assert(std::is_trivially_copyable_v<WorldPackageInstallSessionIndexHeader>);
static_assert(std::is_trivially_copyable_v<WorldPackageInstalledEntry>);
static_assert(sizeof(WorldPackageInstallSessionIndexHeader) == 24, "actual size");
static_assert(sizeof(WorldPackageInstalledEntry) == 28);
static_assert(kWorldPackageInstallSessionIndexHeaderBytes == 24);
static_assert(kWorldPackageInstallSessionEntryBytes == 28);
static_assert(kWorldPackageInstallSessionMagic == 0x314E4957u);

constexpr u32 kFoundationPackageId = 920;
constexpr u32 kTemplatePackageId = 921;
constexpr u32 kAlternatePackageId = 922;
constexpr u64 kDefinitionVersion = 17;
constexpr u64 kTimeDomainVersion = 23;
constexpr SemVerVersionPOD kFoundationVersion{1, 0, 0};
constexpr SemVerVersionPOD kTemplateVersion{2, 1, 0};
constexpr SemVerVersionPOD kAlternateVersion{3, 0, 0};

std::vector<u8> MakeFoundationContent() { return {0x10, 0x20, 0x30}; }
std::vector<u8> MakeTemplateContent() { return {0x40, 0x50, 0x60, 0x70}; }
std::vector<u8> MakeAlternateContent() { return {0xA0, 0xB0}; }

WorldPackageLockEntry MakeFoundationEntry() {
    WorldPackageLockEntry entry;
    entry.package_id = kFoundationPackageId;
    entry.version = kFoundationVersion;
    entry.role = WorldPackageRole::FOUNDATION;
    entry.definition_version = kDefinitionVersion;
    entry.time_domain_version = kTimeDomainVersion;
    entry.source_descriptor_fingerprint = 0x9201;
    return entry;
}

WorldPackageLockEntry MakeTemplateEntry() {
    WorldPackageLockEntry entry;
    entry.package_id = kTemplatePackageId;
    entry.version = kTemplateVersion;
    entry.role = WorldPackageRole::WORLD_TEMPLATE;
    entry.definition_version = kDefinitionVersion;
    entry.time_domain_version = kTimeDomainVersion;
    entry.source_descriptor_fingerprint = 0x9211;
    return entry;
}

WorldPackageLockEntry MakeAlternateEntry() {
    WorldPackageLockEntry entry;
    entry.package_id = kAlternatePackageId;
    entry.version = kAlternateVersion;
    entry.role = WorldPackageRole::FOUNDATION;
    entry.definition_version = kDefinitionVersion;
    entry.time_domain_version = kTimeDomainVersion;
    entry.source_descriptor_fingerprint = 0x9221;
    return entry;
}

// 结构体保留 blob 字节的独立所有权：span 指向 vector，
// vector 与 blob 数组在同一作用域内保持活动，避免 span 悬空。
struct BlobHolder {
    std::vector<std::vector<u8>> underlying;
    std::vector<WorldPackageContentBlob> blobs;
};

// 构造"foundation + template"两份内容对应的 blob 数组，供 BuildReleaseDocument 与 Build 使用。
BlobHolder MakeBlobs() {
    BlobHolder holder;
    holder.underlying.push_back(MakeFoundationContent());
    holder.underlying.push_back(MakeTemplateContent());
    holder.blobs.push_back(WorldPackageContentBlob{
        .package_id = kFoundationPackageId,
        .version = kFoundationVersion,
        .bytes = std::span<const u8>(holder.underlying[0].data(), holder.underlying[0].size())
    });
    holder.blobs.push_back(WorldPackageContentBlob{
        .package_id = kTemplatePackageId,
        .version = kTemplateVersion,
        .bytes = std::span<const u8>(holder.underlying[1].data(), holder.underlying[1].size())
    });
    return holder;
}

// 构造"foundation + alternate"两份内容对应的 blob 数组，用于安装第二份 bundle。
BlobHolder MakeBlobsFoundationAndAlternate() {
    BlobHolder holder;
    holder.underlying.push_back(MakeFoundationContent());
    holder.underlying.push_back(MakeAlternateContent());
    holder.blobs.push_back(WorldPackageContentBlob{
        .package_id = kFoundationPackageId,
        .version = kFoundationVersion,
        .bytes = std::span<const u8>(holder.underlying[0].data(), holder.underlying[0].size())
    });
    holder.blobs.push_back(WorldPackageContentBlob{
        .package_id = kAlternatePackageId,
        .version = kAlternateVersion,
        .bytes = std::span<const u8>(holder.underlying[1].data(), holder.underlying[1].size())
    });
    return holder;
}

WorldPackageReleaseDocument BuildReleaseDocument(
    bool include_alternate_instead_of_template,
    std::string* error_message
) {
    const WorldPackageLockEntry second =
        include_alternate_instead_of_template ? MakeAlternateEntry() : MakeTemplateEntry();
    const std::vector<WorldPackageLockEntry> lock_entries{MakeFoundationEntry(), second};
    const std::vector<WorldPackageReleaseContentDescriptor> descriptors{
        WorldPackageReleaseContentDescriptor{
            .package_id = kFoundationPackageId,
            .version = kFoundationVersion,
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(MakeFoundationContent().data(),
                                    MakeFoundationContent().size())
            ),
            .content_size = MakeFoundationContent().size()
        },
        WorldPackageReleaseContentDescriptor{
            .package_id = second.package_id,
            .version = second.version,
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(
                    (include_alternate_instead_of_template ? MakeAlternateContent()
                                                            : MakeTemplateContent())
                        .data(),
                    (include_alternate_instead_of_template ? MakeAlternateContent()
                                                            : MakeTemplateContent())
                        .size()
                )
            ),
            .content_size =
                (include_alternate_instead_of_template ? MakeAlternateContent()
                                                        : MakeTemplateContent())
                    .size()
        }
    };
    WorldPackageReleaseDocument document;
    assert(WorldPackageReleaseBuilder::Build(
        std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
        std::span<const WorldPackageReleaseContentDescriptor>(
            descriptors.data(), descriptors.size()
        ),
        &document,
        error_message
    ) == ErrorCode::SUCCESS);
    return document;
}

// 构造最小 WLR1 bundle（复用 DS3-PACK-10 的 Build 模式）。
WorldPackageInstallableBundle BuildBundle(
    bool include_alternate_instead_of_template,
    std::string* error_message
) {
    WorldPackageReleaseDocument document =
        BuildReleaseDocument(include_alternate_instead_of_template, error_message);
    const BlobHolder blob_holder =
        include_alternate_instead_of_template ? MakeBlobsFoundationAndAlternate()
                                              : MakeBlobs();
    const std::vector<WorldPackageContentBlob>& blobs = blob_holder.blobs;
    WorldPackageInstallableBundle bundle;
    assert(WorldPackageInstallableBundleCodec::Build(
               document,
               blobs,
               &bundle,
               error_message
           ) == ErrorCode::SUCCESS);
    return bundle;
}

// 临时根目录：进入本函数时创建，退出作用域时删除。
struct TempRoot {
    std::filesystem::path path;
    TempRoot(const std::string& suffix) {
        const std::filesystem::path base = std::filesystem::temp_directory_path();
        path = base / (std::string("worldloom_install_session_") + suffix);
        std::error_code error;
        std::filesystem::remove_all(path, error);
        std::filesystem::create_directories(path, error);
        assert(!error);
    }
    ~TempRoot() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
    std::string str() const { return path.string(); }
};

} // namespace

// 测试 1：OpenOrCreate 空根目录，索引文件与根目录存在，ListInstalled 为空。
void TestInstallSessionOpenOrCreateEmptyRoot() {
    TempRoot root("empty");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);
    assert(session.Root() == root.str());
    assert(std::filesystem::exists(std::filesystem::path(root.str()) / ".install-index"));
    assert(session.ListInstalled().empty());
    std::cout << "[PASS] TestInstallSessionOpenOrCreateEmptyRoot\n";
}

// 测试 2：OpenOrCreate 拒绝空 root 字符串。
void TestInstallSessionRejectsEmptyRoot() {
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate("", &session, &message) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID);
    assert(!message.empty());
    std::cout << "[PASS] TestInstallSessionRejectsEmptyRoot\n";
}

// 测试 3：Install 后 ListInstalled 返回两条，每条 bundle_fingerprint 与 bundle.header.release_fingerprint 一致，两个子目录在磁盘上。
void TestInstallSessionInstallAndList() {
    TempRoot root("install");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);

    const std::vector<WorldPackageInstalledEntry> installed = session.ListInstalled();
    assert(installed.size() == 2);
    for (const WorldPackageInstalledEntry& entry : installed) {
        assert(entry.BundleFingerprint() == bundle.header.release_fingerprint);
    }
    assert(std::filesystem::exists(
        std::filesystem::path(root.str()) /
            installed[0].SubdirectoryName() / "bundle.wlr1"
    ));
    assert(std::filesystem::exists(
        std::filesystem::path(root.str()) /
            installed[1].SubdirectoryName() / "bundle.wlr1"
    ));
    std::cout << "[PASS] TestInstallSessionInstallAndList\n";
}

// 测试 4：Install 后再 Install 同一 bundle 返回 DUPLICATE；索引不变。
void TestInstallSessionRejectsDuplicateInstall() {
    TempRoot root("dup");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);
    assert(session.Install(bundle, &message) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_DUPLICATE);
    assert(session.ListInstalled().size() == 2);
    std::cout << "[PASS] TestInstallSessionRejectsDuplicateInstall\n";
}

// 测试 5：安装第二份 bundle 但共享 foundation 的 (package_id, version) 返回 DUPLICATE；索引不变。
void TestInstallSessionRejectsPartialDuplicate() {
    TempRoot root("partial-dup");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle first = BuildBundle(false, &message);
    assert(session.Install(first, &message) == ErrorCode::SUCCESS);
    WorldPackageInstallableBundle second = BuildBundle(true, &message);
    // second 与 first 共享 foundation 条目 → 重复。
    assert(session.Install(second, &message) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_DUPLICATE);
    assert(session.ListInstalled().size() == 2);
    // 索引未新增 alternate 条目。
    bool has_alternate = false;
    for (const WorldPackageInstalledEntry& entry : session.ListInstalled()) {
        if (entry.package_id == kAlternatePackageId && entry.Version() == kAlternateVersion) {
            has_alternate = true;
            break;
        }
    }
    assert(!has_alternate);
    std::cout << "[PASS] TestInstallSessionRejectsPartialDuplicate\n";
}

// 测试 6：Install 后 LoadBundle 与原始 bundle 逐字段一致（header、entries、release_document_bytes、content_bytes）。
void TestInstallSessionLoadBundleRoundTrip() {
    TempRoot root("round-trip");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);

    WorldPackageInstallableBundle loaded;
    assert(session.LoadBundle(kFoundationPackageId, kFoundationVersion, &loaded, &message) ==
           ErrorCode::SUCCESS);
    assert(loaded.header.magic == bundle.header.magic);
    assert(loaded.header.schema_version == bundle.header.schema_version);
    assert(loaded.header.entry_count == bundle.header.entry_count);
    assert(loaded.header.release_fingerprint == bundle.header.release_fingerprint);
    assert(loaded.header.release_document_bytes == bundle.header.release_document_bytes);
    assert(loaded.release_document_bytes == bundle.release_document_bytes);
    assert(loaded.content_bytes == bundle.content_bytes);
    assert(loaded.entries.size() == bundle.entries.size());
    for (std::size_t i = 0; i < bundle.entries.size(); ++i) {
        assert(loaded.entries[i].package_id == bundle.entries[i].package_id);
        assert(loaded.entries[i].major == bundle.entries[i].major);
        assert(loaded.entries[i].minor == bundle.entries[i].minor);
        assert(loaded.entries[i].patch == bundle.entries[i].patch);
        assert(loaded.entries[i].content_offset == bundle.entries[i].content_offset);
        assert(loaded.entries[i].content_size == bundle.entries[i].content_size);
    }
    std::cout << "[PASS] TestInstallSessionLoadBundleRoundTrip\n";
}

// 测试 7：Install 后 Uninstall 一条；ListInstalled 剩 1 条；子目录不存在；LoadBundle 返回 NOT_INSTALLED。
void TestInstallSessionUninstall() {
    TempRoot root("uninstall");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);
    assert(session.ListInstalled().size() == 2);

    assert(session.Uninstall(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::SUCCESS);
    assert(session.ListInstalled().size() == 1);

    // 索引里只剩 template 条目。
    const WorldPackageInstalledEntry remaining = session.ListInstalled().front();
    assert(remaining.package_id == kTemplatePackageId);
    assert(remaining.Version() == kTemplateVersion);

    // foundation 子目录已不存在。
    WorldPackageInstalledEntry foundation_entry;
    foundation_entry.package_id = kFoundationPackageId;
    foundation_entry.major = kFoundationVersion.major;
    foundation_entry.minor = kFoundationVersion.minor;
    foundation_entry.patch = kFoundationVersion.patch;
    assert(!std::filesystem::exists(
        std::filesystem::path(root.str()) / foundation_entry.SubdirectoryName()
    ));
    // template 子目录仍在。
    assert(std::filesystem::exists(
        std::filesystem::path(root.str()) / remaining.SubdirectoryName()
    ));

    // LoadBundle 对已卸载的条目返回 NOT_INSTALLED。
    WorldPackageInstallableBundle loaded;
    assert(session.LoadBundle(kFoundationPackageId, kFoundationVersion, &loaded, &message) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_NOT_INSTALLED);
    std::cout << "[PASS] TestInstallSessionUninstall\n";
}

// 测试 8：Uninstall 从未安装的 key 返回 NOT_INSTALLED；索引不变。
void TestInstallSessionUninstallRejectsNotInstalled() {
    TempRoot root("never-installed");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);

    assert(session.Uninstall(kAlternatePackageId, kAlternateVersion, &message) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_NOT_INSTALLED);
    assert(session.ListInstalled().size() == 2);
    std::cout << "[PASS] TestInstallSessionUninstallRejectsNotInstalled\n";
}

// 测试 9：Install → 关闭 session → 重新 OpenOrCreate → ListInstalled 恢复 2 条 → 再 Uninstall 生效。
void TestInstallSessionIndexPersistenceAcrossReopen() {
    TempRoot root("reopen");
    {
        WorldPackageInstallSession session;
        std::string message;
        assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
               ErrorCode::SUCCESS);
        WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
        assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);
        assert(session.ListInstalled().size() == 2);
    }
    // 离开作用域，session 销毁；磁盘索引保留。
    WorldPackageInstallSession reopened;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &reopened, &message) ==
           ErrorCode::SUCCESS);
    assert(reopened.ListInstalled().size() == 2);
    assert(reopened.Uninstall(kTemplatePackageId, kTemplateVersion, &message) ==
           ErrorCode::SUCCESS);
    assert(reopened.ListInstalled().size() == 1);
    assert(reopened.ListInstalled().front().package_id == kFoundationPackageId);
    std::cout << "[PASS] TestInstallSessionIndexPersistenceAcrossReopen\n";
}

// 测试 10：注入 flush_callback 返回 false → SaveToFile 返回 ERR_WORLD_PERSISTENCE_SYNC_FAILED，
// synced_file == false，目标文件保留旧字节。
void TestInstallSessionSyncFileCallbackFailure() {
    TempRoot root("flush-fail");
    const std::string index_path = root.str() + "/.install-index";

    // 先写入一份初始索引以确立"旧字节"基线。
    WorldPackageInstallSessionIndex empty_index;
    empty_index.header.magic = kWorldPackageInstallSessionMagic;
    empty_index.header.schema_version = kWorldPackageInstallSessionSchemaVersion;
    empty_index.header.entry_count = 0;
    empty_index.header.reserved = 0;
    {
        std::string message;
        const WorldPackageInstallSessionPersistReceipt initial =
            WorldPackageInstallSessionStore::SaveToFile(empty_index, index_path, nullptr, {}, {}, {});
        assert(initial.Succeeded());
    }
    // 抓取旧字节内容。
    std::ifstream old_stream(index_path, std::ios::binary);
    assert(old_stream.is_open());
    std::vector<u8> old_bytes{
        std::istreambuf_iterator<char>(old_stream),
        std::istreambuf_iterator<char>()
    };
    old_stream.close();

    // 准备新索引（带一个条目）。
    WorldPackageInstallSessionIndex new_index = empty_index;
    WorldPackageInstalledEntry entry;
    entry.package_id = kFoundationPackageId;
    entry.major = kFoundationVersion.major;
    entry.minor = kFoundationVersion.minor;
    entry.patch = kFoundationVersion.patch;
    entry.SetBundleFingerprint(0x1234567890ABCDEFu);
    new_index.header.entry_count = 1;
    new_index.entries.push_back(entry);

    const WorldPackageInstallSessionPersistReceipt receipt =
        WorldPackageInstallSessionStore::SaveToFile(
            new_index,
            index_path,
            nullptr,
            {},
            [](std::string* message) {
                if (message != nullptr) *message = "injected flush failure";
                return false;
            },
            {}
        );

    assert(receipt.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(!receipt.synced_file);
    assert(receipt.written);
    assert(!receipt.replaced);

    // 目标文件必须仍是旧字节。
    std::ifstream after_stream(index_path, std::ios::binary);
    assert(after_stream.is_open());
    std::vector<u8> after_bytes{
        std::istreambuf_iterator<char>(after_stream),
        std::istreambuf_iterator<char>()
    };
    after_stream.close();
    assert(after_bytes == old_bytes);

    // .tmp 应被清理。
    assert(!std::filesystem::exists(std::filesystem::path(index_path + ".tmp")));
    std::cout << "[PASS] TestInstallSessionSyncFileCallbackFailure\n";
}

// 测试 11：注入 dir_sync_callback 返回 false → synced_file == true，replaced == true，
// synced_dir == false，error_code == ERR_WORLD_PERSISTENCE_SYNC_FAILED，
// 目标文件已被新版本替换（显式失败模式，不回滚）。
void TestInstallSessionSyncDirectoryCallbackFailure() {
    TempRoot root("dirsync-fail");
    const std::string index_path = root.str() + "/.install-index";

    // 先写入旧索引。
    WorldPackageInstallSessionIndex empty_index;
    empty_index.header.magic = kWorldPackageInstallSessionMagic;
    empty_index.header.schema_version = kWorldPackageInstallSessionSchemaVersion;
    empty_index.header.entry_count = 0;
    empty_index.header.reserved = 0;
    {
        const WorldPackageInstallSessionPersistReceipt initial =
            WorldPackageInstallSessionStore::SaveToFile(empty_index, index_path, nullptr, {}, {}, {});
        assert(initial.Succeeded());
    }
    std::ifstream old_stream(index_path, std::ios::binary);
    std::vector<u8> old_bytes{
        std::istreambuf_iterator<char>(old_stream),
        std::istreambuf_iterator<char>()
    };
    old_stream.close();

    WorldPackageInstallSessionIndex new_index = empty_index;
    WorldPackageInstalledEntry entry;
    entry.package_id = kTemplatePackageId;
    entry.major = kTemplateVersion.major;
    entry.minor = kTemplateVersion.minor;
    entry.patch = kTemplateVersion.patch;
    entry.SetBundleFingerprint(0xFEDCBA0987654321u);
    new_index.header.entry_count = 1;
    new_index.entries.push_back(entry);

    const WorldPackageInstallSessionPersistReceipt receipt =
        WorldPackageInstallSessionStore::SaveToFile(
            new_index,
            index_path,
            nullptr,
            {},
            {},
            [](const std::string& directory_path, std::string* message) {
                assert(!directory_path.empty());
                if (message != nullptr) *message = "injected dir sync failure";
                return false;
            }
        );

    assert(receipt.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(receipt.synced_file);
    assert(receipt.replaced);
    assert(!receipt.synced_dir);

    // 目标文件已被替换成新版本（非旧字节）。
    std::ifstream after_stream(index_path, std::ios::binary);
    std::vector<u8> after_bytes{
        std::istreambuf_iterator<char>(after_stream),
        std::istreambuf_iterator<char>()
    };
    after_stream.close();
    assert(after_bytes != old_bytes);
    // 且能被 Decode 成功，条目数等于新索引。
    WorldPackageInstallSessionIndex decoded;
    std::string message;
    assert(WorldPackageInstallSessionCodec::Decode(
               std::span<const u8>(after_bytes.data(), after_bytes.size()),
               &decoded,
               &message) == ErrorCode::SUCCESS);
    assert(decoded.header.entry_count == 1);
    assert(decoded.entries.size() == 1);
    assert(decoded.entries[0].package_id == kTemplatePackageId);

    // .tmp 应已被替换消耗，不存在残留。
    assert(!std::filesystem::exists(std::filesystem::path(index_path + ".tmp")));
    std::cout << "[PASS] TestInstallSessionSyncDirectoryCallbackFailure\n";
}

// 测试 12：先令 flush_callback 失败，再注入 replace_callback；验证 .tmp 被清理，
// 目标文件字节保持旧值不变。
void TestInstallSessionSyncFileFailureKeepsOldTarget() {
    TempRoot root("sync-keeps-old");
    const std::string index_path = root.str() + "/.install-index";

    WorldPackageInstallSessionIndex empty_index;
    empty_index.header.magic = kWorldPackageInstallSessionMagic;
    empty_index.header.schema_version = kWorldPackageInstallSessionSchemaVersion;
    empty_index.header.entry_count = 0;
    empty_index.header.reserved = 0;
    {
        const WorldPackageInstallSessionPersistReceipt initial =
            WorldPackageInstallSessionStore::SaveToFile(empty_index, index_path, nullptr, {}, {}, {});
        assert(initial.Succeeded());
    }
    std::ifstream old_stream(index_path, std::ios::binary);
    std::vector<u8> old_bytes{
        std::istreambuf_iterator<char>(old_stream),
        std::istreambuf_iterator<char>()
    };
    old_stream.close();

    WorldPackageInstallSessionIndex new_index = empty_index;
    WorldPackageInstalledEntry entry;
    entry.package_id = kFoundationPackageId;
    entry.major = kFoundationVersion.major;
    entry.minor = kFoundationVersion.minor;
    entry.patch = kFoundationVersion.patch;
    entry.SetBundleFingerprint(0x0102030405060708u);
    new_index.header.entry_count = 1;
    new_index.entries.push_back(entry);

    bool replace_called = false;
    const WorldPackageInstallSessionPersistReceipt receipt =
        WorldPackageInstallSessionStore::SaveToFile(
            new_index,
            index_path,
            nullptr,
            [&replace_called](const std::string& temporary_path,
                              const std::string& destination_path) {
                replace_called = true;
                assert(!temporary_path.empty());
                assert(!destination_path.empty());
                return true;
            },
            [](std::string* message) {
                if (message != nullptr) *message = "injected flush failure";
                return false;
            },
            {}
        );

    assert(receipt.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(!receipt.synced_file);
    // 失败发生在 replace 之前，因此 replace_callback 不应被调用。
    assert(!replace_called);
    assert(!receipt.replaced);

    // .tmp 必须被清理。
    assert(!std::filesystem::exists(std::filesystem::path(index_path + ".tmp")));

    // 目标文件仍是旧字节。
    std::ifstream after_stream(index_path, std::ios::binary);
    std::vector<u8> after_bytes{
        std::istreambuf_iterator<char>(after_stream),
        std::istreambuf_iterator<char>()
    };
    after_stream.close();
    assert(after_bytes == old_bytes);
    std::cout << "[PASS] TestInstallSessionSyncFileFailureKeepsOldTarget\n";
}

// 测试 13：正常路径下 PersistReceipt 全字段为真，Decode 结果与输入一致，index_fingerprint 稳定。
void TestInstallSessionRoundTripPreservesFingerprint() {
    TempRoot root("round-trip-fingerprint");
    const std::string index_path = root.str() + "/.install-index";

    WorldPackageInstallSessionIndex index;
    index.header.magic = kWorldPackageInstallSessionMagic;
    index.header.schema_version = kWorldPackageInstallSessionSchemaVersion;
    index.header.entry_count = 2;
    index.header.reserved = 0;

    WorldPackageInstalledEntry e1;
    e1.package_id = kFoundationPackageId;
    e1.major = kFoundationVersion.major;
    e1.minor = kFoundationVersion.minor;
    e1.patch = kFoundationVersion.patch;
    e1.SetBundleFingerprint(0x1122334455667788u);

    WorldPackageInstalledEntry e2;
    e2.package_id = kTemplatePackageId;
    e2.major = kTemplateVersion.major;
    e2.minor = kTemplateVersion.minor;
    e2.patch = kTemplateVersion.patch;
    e2.SetBundleFingerprint(0x8877665544332211u);

    index.entries.push_back(e1);
    index.entries.push_back(e2);

    std::vector<u8> encoded;
    const WorldPackageInstallSessionPersistReceipt receipt =
        WorldPackageInstallSessionStore::SaveToFile(index, index_path, &encoded);

    assert(receipt.error_code == ErrorCode::SUCCESS);
    assert(receipt.encoded);
    assert(receipt.written);
    assert(receipt.replaced);
    assert(receipt.synced_file);
    assert(receipt.synced_dir);
    assert(receipt.Succeeded());
    assert(!encoded.empty());

    // Decode 结果与输入一致（header 字段、条目字段、指纹拆分字段）。
    WorldPackageInstallSessionIndex decoded;
    std::string message;
    assert(WorldPackageInstallSessionCodec::Decode(
               std::span<const u8>(encoded.data(), encoded.size()),
               &decoded,
               &message) == ErrorCode::SUCCESS);

    assert(decoded.header.magic == index.header.magic);
    assert(decoded.header.schema_version == index.header.schema_version);
    assert(decoded.header.entry_count == index.header.entry_count);
    assert(decoded.header.reserved == 0);
    // index_fingerprint 由 Encode 计算并写入字节流，不回填到输入结构体。
    // 因此只验证 decoded 自身指纹非零且与重复编码一致。
    assert(decoded.header.index_fingerprint_lo != 0 ||
           decoded.header.index_fingerprint_hi != 0);
    assert(decoded.entries.size() == 2);
    assert(decoded.entries[0].package_id == e1.package_id);
    assert(decoded.entries[0].major == e1.major);
    assert(decoded.entries[0].minor == e1.minor);
    assert(decoded.entries[0].patch == e1.patch);
    assert(decoded.entries[0].BundleFingerprint() == 0x1122334455667788u);
    assert(decoded.entries[1].package_id == e2.package_id);
    assert(decoded.entries[1].BundleFingerprint() == 0x8877665544332211u);

    // index_fingerprint 稳定：同一索引重复编码，指纹字段不变。
    std::vector<u8> encoded_again;
    assert(WorldPackageInstallSessionCodec::Encode(index, &encoded_again, &message) ==
           ErrorCode::SUCCESS);
    assert(encoded_again == encoded);
    WorldPackageInstallSessionIndex decoded_again;
    assert(WorldPackageInstallSessionCodec::Decode(
               std::span<const u8>(encoded_again.data(), encoded_again.size()),
               &decoded_again,
               &message) == ErrorCode::SUCCESS);
    assert(decoded_again.header.index_fingerprint_lo == decoded.header.index_fingerprint_lo);
    assert(decoded_again.header.index_fingerprint_hi == decoded.header.index_fingerprint_hi);
    std::cout << "[PASS] TestInstallSessionRoundTripPreservesFingerprint\n";
}

// 测试 14：默认回调路径（无注入），SaveToFile 一次调用后 synced_file 与 synced_dir 均为真。
// 该测试依赖系统 fsync 返回 0；Windows 原生 MSVC 与 WSL 均应满足。
void TestInstallSessionDefaultCallbackPathInvokesRealFsync() {
    TempRoot root("default-fsync");
    const std::string index_path = root.str() + "/.install-index";

    WorldPackageInstallSessionIndex index;
    index.header.magic = kWorldPackageInstallSessionMagic;
    index.header.schema_version = kWorldPackageInstallSessionSchemaVersion;
    index.header.entry_count = 0;
    index.header.reserved = 0;

    const WorldPackageInstallSessionPersistReceipt receipt =
        WorldPackageInstallSessionStore::SaveToFile(index, index_path);

    assert(receipt.error_code == ErrorCode::SUCCESS);
    assert(receipt.encoded);
    assert(receipt.written);
    assert(receipt.replaced);
    assert(receipt.synced_file);
    assert(receipt.synced_dir);
    assert(receipt.Succeeded());

    // 目标文件已被写入且可被 Decode。
    assert(std::filesystem::exists(std::filesystem::path(index_path)));
    WorldPackageInstallSessionIndex decoded;
    std::string message;
    assert(WorldPackageInstallSessionStore::LoadFromFile(index_path, &decoded, &message) ==
           ErrorCode::SUCCESS);
    assert(decoded.header.entry_count == 0);
    std::cout << "[PASS] TestInstallSessionDefaultCallbackPathInvokesRealFsync\n";
}

// 测试 15：lock_acquire_callback 返回 false → SaveToFile 返回 LOCK_ACQUIRE_FAILED，
// 全阶段字段为假，目标文件、.tmp、.lock 均未被创建（主体流程从未开始）。
void TestInstallSessionLockAcquireFailure() {
    TempRoot root("lock-acquire-fail");
    const std::string index_path = root.str() + "/.install-index";

    WorldPackageInstallSessionIndex empty_index;
    empty_index.header.magic = kWorldPackageInstallSessionMagic;
    empty_index.header.schema_version = kWorldPackageInstallSessionSchemaVersion;
    empty_index.header.entry_count = 0;
    empty_index.header.reserved = 0;

    const WorldPackageInstallSessionPersistReceipt receipt =
        WorldPackageInstallSessionStore::SaveToFile(
            empty_index,
            index_path,
            nullptr,
            {},
            {},
            {},
            [](const std::string&, std::string* message) {
                if (message != nullptr) *message = "锁被占用";
                return false;
            }
        );

    assert(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(!receipt.lock_acquired);
    assert(!receipt.lock_released);
    assert(!receipt.recovered);
    assert(!receipt.encoded);
    assert(!receipt.written);
    assert(!receipt.replaced);
    assert(!receipt.synced_file);
    assert(!receipt.synced_dir);

    // 主体流程从未开始：目标文件、临时文件与锁文件都不应出现。
    assert(!std::filesystem::exists(std::filesystem::path(index_path)));
    assert(!std::filesystem::exists(std::filesystem::path(index_path + ".tmp")));
    assert(!std::filesystem::exists(std::filesystem::path(index_path + ".lock")));
    std::cout << "[PASS] TestInstallSessionLockAcquireFailure\n";
}

// 测试 16：lock_release_callback 返回 false → 主体（编码/写入/替换/两次 fsync）全部成功，
// 但 error_code 被释放失败覆盖为 LOCK_RELEASE_FAILED，Succeeded 为假，recovered 为假。
void TestInstallSessionLockReleaseFailure() {
    TempRoot root("lock-release-fail");
    const std::string index_path = root.str() + "/.install-index";

    WorldPackageInstallSessionIndex empty_index;
    empty_index.header.magic = kWorldPackageInstallSessionMagic;
    empty_index.header.schema_version = kWorldPackageInstallSessionSchemaVersion;
    empty_index.header.entry_count = 0;
    empty_index.header.reserved = 0;

    const WorldPackageInstallSessionPersistReceipt receipt =
        WorldPackageInstallSessionStore::SaveToFile(
            empty_index,
            index_path,
            nullptr,
            {},
            {},
            {},
            [](const std::string&, std::string*) { return true; },
            [](const std::string&, std::string* message) {
                if (message != nullptr) *message = "释放失败";
                return false;
            }
        );

    assert(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED);
    assert(receipt.lock_acquired);
    assert(!receipt.lock_released);
    assert(!receipt.Succeeded());
    assert(receipt.replaced);
    assert(receipt.synced_file);
    assert(receipt.synced_dir);
    assert(!receipt.recovered);

    // 目标文件已被新版本替换；.tmp 已被 replace 消耗。
    assert(std::filesystem::exists(std::filesystem::path(index_path)));
    assert(!std::filesystem::exists(std::filesystem::path(index_path + ".tmp")));
    std::cout << "[PASS] TestInstallSessionLockReleaseFailure\n";
}

// 测试 17：OpenOrCreate 发现残留 .tmp 且可被 Codec 解码 → 恢复分支把 .tmp 提升为目标，
// .tmp 被删除，会话加载的是恢复出的索引（空索引）。
void TestInstallSessionOpenOrCreateCleansLeftoverTmp() {
    TempRoot root("leftover-tmp");
    const std::string tmp_path = root.str() + "/.install-index.tmp";

    // 用 SaveToFile 写出一份真实可解码的索引字节，再重命名成 .tmp 残留。
    WorldPackageInstallSessionIndex empty_index;
    empty_index.header.magic = kWorldPackageInstallSessionMagic;
    empty_index.header.schema_version = kWorldPackageInstallSessionSchemaVersion;
    empty_index.header.entry_count = 0;
    empty_index.header.reserved = 0;
    const WorldPackageInstallSessionPersistReceipt seed_receipt =
        WorldPackageInstallSessionStore::SaveToFile(empty_index, root.str() + "/seed-index");
    assert(seed_receipt.Succeeded());
    std::error_code rename_error;
    std::filesystem::rename(
        std::filesystem::path(root.str() + "/seed-index"),
        std::filesystem::path(tmp_path),
        rename_error
    );
    assert(!rename_error);
    assert(std::filesystem::exists(std::filesystem::path(tmp_path)));

    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    // 恢复出的索引为空；.tmp 被提升为目标后不再存在；目标文件存在。
    assert(session.ListInstalled().empty());
    assert(!std::filesystem::exists(std::filesystem::path(tmp_path)));
    assert(std::filesystem::exists(
        std::filesystem::path(root.str()) / ".install-index"));
    std::cout << "[PASS] TestInstallSessionOpenOrCreateCleansLeftoverTmp\n";
}

// 恢复必须保留非空索引；空种子无法区分恢复与重新创建空索引。
void TestInstallSessionRecoveryPreservesNonemptyIndex() {
    TempRoot root("recover-nonempty-index");
    std::string message;
    const WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    WorldPackageInstallSession original;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &original, &message) ==
           ErrorCode::SUCCESS);
    assert(original.Install(bundle, &message) == ErrorCode::SUCCESS);
    for (u32 i = 0; i < 3; ++i) {
        assert(original.AcquireReference(kFoundationPackageId, kFoundationVersion, &message) ==
               ErrorCode::SUCCESS);
    }
    const auto expected = original.ListInstalled();
    assert(expected.size() == 2);
    const std::filesystem::path index_path = root.path / ".install-index";
    const std::filesystem::path temporary_path = root.path / ".install-index.tmp";
    std::filesystem::rename(index_path, temporary_path);

    WorldPackageInstallSession recovered;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &recovered, &message) ==
           ErrorCode::SUCCESS);
    const auto actual = recovered.ListInstalled();
    assert(actual.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        assert(actual[i].package_id == expected[i].package_id);
        assert(actual[i].Version() == expected[i].Version());
        assert(actual[i].BundleFingerprint() == expected[i].BundleFingerprint());
        assert(actual[i].ref_count == expected[i].ref_count);
        WorldPackageInstallableBundle loaded;
        assert(recovered.LoadBundle(actual[i].package_id, actual[i].Version(), &loaded, &message) ==
               ErrorCode::SUCCESS);
        assert(loaded.header.release_fingerprint == actual[i].BundleFingerprint());
    }
    assert(recovered.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 3);
    assert(!std::filesystem::exists(temporary_path));
    assert(std::filesystem::exists(index_path));
    std::cout << "[PASS] TestInstallSessionRecoveryPreservesNonemptyIndex\n";
}

void TestInstallSessionRecoveryBusyIndexPreservesTemporaryFile() {
    TempRoot root("recover-busy-nonempty-index");
    std::string message;
    WorldPackageInstallSession original;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &original, &message) ==
           ErrorCode::SUCCESS);
    assert(original.Install(BuildBundle(false, &message), &message) == ErrorCode::SUCCESS);
    const std::filesystem::path index_path = root.path / ".install-index";
    const std::filesystem::path temporary_path = root.path / ".install-index.tmp";
    std::filesystem::rename(index_path, temporary_path);
    const std::string lock_path = index_path.string() + ".lock";
    assert(AcquireExclusiveLock(lock_path));

    WorldPackageInstallSession output = original;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &output, &message) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(output.Root() == original.Root());
    assert(output.ListInstalled().size() == original.ListInstalled().size());
    assert(std::filesystem::exists(temporary_path));
    assert(!std::filesystem::exists(index_path));
    assert(ReleaseExclusiveLock(lock_path));
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &output, &message) ==
           ErrorCode::SUCCESS);
    assert(output.ListInstalled().size() == 2);
    std::cout << "[PASS] TestInstallSessionRecoveryBusyIndexPreservesTemporaryFile\n";
}

// 测试 18：OpenOrCreate 发现残留 .tmp 但不可解码（垃圾字节）→ .tmp 被删除，
// 目标文件缺失时回退写入新的空索引，会话可正常使用。
void TestInstallSessionOpenOrCreateCleansCorruptTmp() {
    TempRoot root("corrupt-tmp");
    const std::string tmp_path = root.str() + "/.install-index.tmp";

    const u8 garbage[] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02};
    {
        std::ofstream stream(tmp_path, std::ios::binary | std::ios::trunc);
        assert(stream.is_open());
        stream.write(
            reinterpret_cast<const char*>(garbage),
            static_cast<std::streamsize>(sizeof(garbage))
        );
        stream.flush();
        stream.close();
        assert(!stream.fail());
    }
    assert(std::filesystem::exists(std::filesystem::path(tmp_path)));

    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    assert(session.ListInstalled().empty());
    // 损坏的 .tmp 被清理。
    assert(!std::filesystem::exists(std::filesystem::path(tmp_path)));
    // 目标缺失 → 回退写入新的空索引。
    assert(std::filesystem::exists(
        std::filesystem::path(root.str()) / ".install-index"));
    std::cout << "[PASS] TestInstallSessionOpenOrCreateCleansCorruptTmp\n";
}

// 测试 19：遗留但未被持有的锁文件不阻止打开；锁文件本身不作为互斥判据。
void TestInstallSessionOpenOrCreateAcceptsIdleLockFile() {
    TempRoot root("leftover-lock");
    const std::string lock_path = root.str() + "/.install-index.lock";

    {
        std::ofstream stream(lock_path, std::ios::binary | std::ios::trunc);
        assert(stream.is_open());
        stream.write("stale lock payload", 16);
        stream.flush();
        stream.close();
        assert(!stream.fail());
    }
    assert(std::filesystem::exists(std::filesystem::path(lock_path)));

    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    // 锁文件保留，句柄已释放；空索引已写入。
    assert(std::filesystem::exists(std::filesystem::path(lock_path)));
    assert(session.ListInstalled().empty());
    std::cout << "[PASS] TestInstallSessionOpenOrCreateAcceptsIdleLockFile\n";
}

void TestInstallSessionOpenDoesNotBreakHeldLock() {
    TempRoot root("held-lock-open");
    WorldPackageInstallSession first;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &first, &message) ==
           ErrorCode::SUCCESS);
    const std::string lock_path = root.str() + "/.install-index.lock";
    assert(AcquireExclusiveLock(lock_path));
    WorldPackageInstallSession second;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &second, &message) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(!AcquireExclusiveLock(lock_path));
    assert(ReleaseExclusiveLock(lock_path));
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &second, &message) ==
           ErrorCode::SUCCESS);
    std::cout << "[PASS] TestInstallSessionOpenDoesNotBreakHeldLock\n";
}

void TestInstallSessionRefreshesBeforeMutation() {
    TempRoot root("two-sessions");
    std::string message;
    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    WorldPackageInstallSession first;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &first, &message) ==
           ErrorCode::SUCCESS);
    assert(first.Install(bundle, &message) == ErrorCode::SUCCESS);
    WorldPackageInstallSession second;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &second, &message) ==
           ErrorCode::SUCCESS);

    assert(first.AcquireReference(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::SUCCESS);
    assert(second.Uninstall(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_IN_USE);
    assert(second.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 1);
    assert(first.ReleaseReference(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::SUCCESS);
    assert(second.Uninstall(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::SUCCESS);
    assert(first.AcquireReference(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_NOT_INSTALLED);
    std::cout << "[PASS] TestInstallSessionRefreshesBeforeMutation\n";
}

// 测试 20：Install 阶段 3 中途失败时回滚已创建的子目录与内存索引条目。
// 失败模式：bundle 有两条目，第 2 条目目标子目录路径的同名已存在文件使 create_directories 失败。
void TestInstallSessionRollbackOnSecondEntrySubdirFailure() {
    TempRoot root("rollback-second-subdir");
    std::string message;
    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);

    // 用同名的"文件"占据第 2 条目的子目录路径，令 create_directories 失败。
    const std::filesystem::path blocker =
        std::filesystem::path(root.str()) / "package_921_v2.1.0";
    {
        std::ofstream stream(blocker, std::ios::binary | std::ios::trunc);
        assert(stream.is_open());
        stream.write("blocker", 7);
        stream.flush();
        stream.close();
    }
    assert(std::filesystem::exists(blocker));

    WorldPackageInstallSession session;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    const ErrorCode install_result = session.Install(bundle, &message);
    assert(install_result == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID);

    // 第 1 条目子目录已被回滚删除；内存索引为空；阻塞文件未被回滚误删（不在 staged_entries 内）。
    const std::filesystem::path first_subdir =
        std::filesystem::path(root.str()) / "package_920_v1.0.0";
    assert(!std::filesystem::exists(first_subdir));
    assert(session.ListInstalled().empty());
    // 磁盘索引未更新（仍是 OpenOrCreate 写入的空索引）。
    WorldPackageInstallSession reopened;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &reopened, &message) ==
           ErrorCode::SUCCESS);
    assert(reopened.ListInstalled().empty());
    std::cout << "[PASS] TestInstallSessionRollbackOnSecondEntrySubdirFailure\n";
}

// 测试 21：索引被其他持有者占用时，Install 在修改目录前失败。
void TestInstallSessionBusyIndexDoesNotMutate() {
    TempRoot root("rollback-index-write");
    std::string message;
    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);

    WorldPackageInstallSession session;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    // 模拟另一个持有者；仅创建锁文件不会阻止获取系统文件锁。
    const std::string lock_path = root.str() + "/.install-index.lock";
    assert(AcquireExclusiveLock(lock_path));

    const ErrorCode install_result = session.Install(bundle, &message);
    assert(install_result == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);

    // 没有进入目录修改阶段；内存索引保持为空。
    assert(!std::filesystem::exists(std::filesystem::path(root.str()) / "package_920_v1.0.0"));
    assert(!std::filesystem::exists(std::filesystem::path(root.str()) / "package_921_v2.1.0"));
    assert(session.ListInstalled().empty());
    assert(ReleaseExclusiveLock(lock_path));
    // 锁文件仍在，但已不被持有。
    assert(std::filesystem::exists(std::filesystem::path(lock_path)));
    std::cout << "[PASS] TestInstallSessionBusyIndexDoesNotMutate\n";
}

// 测试 22：索引被占用时，Uninstall 在删除目录前失败。
void TestUninstallBusyIndexDoesNotMutate() {
    TempRoot root("uninstall-rollback");
    std::string message;
    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);

    WorldPackageInstallSession session;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);
    assert(session.ListInstalled().size() == 2);

    // 模拟另一个持有者。
    const std::string lock_path = root.str() + "/.install-index.lock";
    assert(AcquireExclusiveLock(lock_path));

    const ErrorCode uninstall_result =
        session.Uninstall(kFoundationPackageId, kFoundationVersion, &message);
    assert(uninstall_result == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);

    // 子目录和索引都没有变化。
    assert(std::filesystem::exists(std::filesystem::path(root.str()) / "package_920_v1.0.0"));
    assert(session.ListInstalled().size() == 2);
    assert(std::filesystem::exists(std::filesystem::path(root.str()) / ".install-index"));
    assert(ReleaseExclusiveLock(lock_path));
    assert(std::filesystem::exists(std::filesystem::path(lock_path)));
    std::cout << "[PASS] TestUninstallBusyIndexDoesNotMutate\n";
}

// 测试 23：Install 阶段 3 中 create_directories 第一条即失败时回滚（staged 为空）。
// 通过让第 1 条目目标子目录路径同名的文件先占位 → 该条目的 create_directories 失败，
// 与测试 20 覆盖相似路径，但触发点在循环第一条，验证空 staged 分支。
void TestInstallSessionRollbackOnFirstEntrySubdirFailure() {
    TempRoot root("rollback-bundle-write");
    std::string message;
    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);

    // 占位第 1 条目的子目录路径。
    const std::filesystem::path blocker =
        std::filesystem::path(root.str()) / "package_920_v1.0.0";
    {
        std::ofstream stream(blocker, std::ios::binary | std::ios::trunc);
        assert(stream.is_open());
        stream.write("blocker", 7);
        stream.flush();
        stream.close();
    }
    assert(std::filesystem::exists(blocker));

    WorldPackageInstallSession session;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    const ErrorCode install_result = session.Install(bundle, &message);
    assert(install_result == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID);

    // 无子目录残留；内存索引为空。
    assert(session.ListInstalled().empty());
    // 阻塞文件不受回滚影响。
    assert(std::filesystem::exists(blocker));
    std::cout << "[PASS] TestInstallSessionRollbackOnFirstEntrySubdirFailure\n";
}

// 测试 23：AcquireReference 递增 ref_count 并写回索引。
void TestInstallSessionAcquireReferenceIncrementsCount() {
    TempRoot root("acq");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);
    assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 0);

    for (int i = 0; i < 3; ++i) {
        assert(session.AcquireReference(kFoundationPackageId, kFoundationVersion, &message) ==
               ErrorCode::SUCCESS);
    }
    assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 3);

    const std::vector<WorldPackageInstalledEntry> installed = session.ListInstalled();
    u32 max_ref = 0;
    for (const WorldPackageInstalledEntry& entry : installed) {
        if (entry.package_id == kFoundationPackageId && entry.Version() == kFoundationVersion) {
            max_ref = entry.ref_count;
        }
    }
    assert(max_ref == 3);
    std::cout << "[PASS] TestInstallSessionAcquireReferenceIncrementsCount\n";
}

// 测试 24：ReleaseReference 递减 ref_count。
void TestInstallSessionReleaseReferenceDecrementsCount() {
    TempRoot root("rel");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);

    for (int i = 0; i < 3; ++i) {
        assert(session.AcquireReference(kFoundationPackageId, kFoundationVersion, &message) ==
               ErrorCode::SUCCESS);
    }
    for (int i = 0; i < 2; ++i) {
        assert(session.ReleaseReference(kFoundationPackageId, kFoundationVersion, &message) ==
               ErrorCode::SUCCESS);
    }
    assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 1);
    std::cout << "[PASS] TestInstallSessionReleaseReferenceDecrementsCount\n";
}

// 测试 25：ReleaseReference 在 ref_count == 0 时返回 IN_USE，子目录仍存在，内存索引不变。
void TestInstallSessionReleaseReferenceUnderflow() {
    TempRoot root("underflow");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);

    const std::filesystem::path subdir =
        std::filesystem::path(root.str()) / ("package_" + std::to_string(kFoundationPackageId) +
                                              "_v1.0.0");
    assert(std::filesystem::exists(subdir));

    const ErrorCode release_code =
        session.ReleaseReference(kFoundationPackageId, kFoundationVersion, &message);
    assert(release_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_IN_USE);
    assert(!message.empty());
    assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 0);
    assert(std::filesystem::exists(subdir));
    std::cout << "[PASS] TestInstallSessionReleaseReferenceUnderflow\n";
}

// 测试 26：Uninstall 在 ref_count > 0 时拒绝；ReleaseReference 后成功。
void TestInstallSessionUninstallRejectedWhenReferenced() {
    TempRoot root("referenced");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);
    assert(session.AcquireReference(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::SUCCESS);

    const std::filesystem::path subdir =
        std::filesystem::path(root.str()) / ("package_" + std::to_string(kFoundationPackageId) +
                                              "_v1.0.0");
    assert(std::filesystem::exists(subdir));

    const ErrorCode uninstall_code =
        session.Uninstall(kFoundationPackageId, kFoundationVersion, &message);
    assert(uninstall_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_IN_USE);
    assert(!message.empty());
    assert(std::filesystem::exists(subdir));
    assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 1);
    // 索引仍记录该条目。
    bool still_installed = false;
    for (const WorldPackageInstalledEntry& entry : session.ListInstalled()) {
        if (entry.package_id == kFoundationPackageId && entry.Version() == kFoundationVersion) {
            still_installed = true;
        }
    }
    assert(still_installed);

    assert(session.ReleaseReference(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::SUCCESS);
    assert(session.Uninstall(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::SUCCESS);
    assert(!std::filesystem::exists(subdir));
    std::cout << "[PASS] TestInstallSessionUninstallRejectedWhenReferenced\n";
}

// 测试 27：AcquireReference 的引用计数通过磁盘索引持久化。
void TestInstallSessionReferenceCountPersistence() {
    TempRoot root("persist");
    {
        WorldPackageInstallSession session;
        std::string message;
        assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
               ErrorCode::SUCCESS);
        WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
        assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);
        assert(session.AcquireReference(kFoundationPackageId, kFoundationVersion, &message) ==
               ErrorCode::SUCCESS);
        assert(session.AcquireReference(kFoundationPackageId, kFoundationVersion, &message) ==
               ErrorCode::SUCCESS);
        assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 2);
        // 会话析构，磁盘索引保留 ref_count = 2。
    }

    WorldPackageInstallSession reopened;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &reopened, &message) ==
           ErrorCode::SUCCESS);
    assert(reopened.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 2);

    // 卸载仍被拒绝：磁盘 ref_count == 2 > 0。
    const ErrorCode uninstall_code =
        reopened.Uninstall(kFoundationPackageId, kFoundationVersion, &message);
    assert(uninstall_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_IN_USE);
    std::cout << "[PASS] TestInstallSessionReferenceCountPersistence\n";
}

// 测试 28：AcquireReference 达到上限后返回 INDEX_INVALID，内存索引不溢出修改。
void TestInstallSessionAcquireReferenceOverflow() {
    TempRoot root("overflow");
    WorldPackageInstallSession session;
    std::string message;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle bundle = BuildBundle(false, &message);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);

    // 连续 64 次 AcquireReference 全部成功。
    for (u32 i = 0; i < kWorldPackageInstallSessionMaxRefCount; ++i) {
        assert(session.AcquireReference(kFoundationPackageId, kFoundationVersion, &message) ==
               ErrorCode::SUCCESS);
    }
    assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) ==
           kWorldPackageInstallSessionMaxRefCount);

    // 第 65 次返回 INDEX_INVALID，内存索引仍为 64。
    const ErrorCode overflow_code =
        session.AcquireReference(kFoundationPackageId, kFoundationVersion, &message);
    assert(overflow_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID);
    assert(!message.empty());
    assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) ==
           kWorldPackageInstallSessionMaxRefCount);
    std::cout << "[PASS] TestInstallSessionAcquireReferenceOverflow\n";
}

namespace {

enum class IndexPersistenceFailure {
    FILE_SYNC,
    REPLACE,
    LOCK_ACQUIRE,
    DIRECTORY_SYNC,
    DIRECTORY_SYNC_EXCEPTION,
    LOCK_RELEASE
};

// 复用真实 Store 的故障注入点；只改变指定阶段的确认结果，不替换文件系统或世界状态。
WorldPackageInstallSessionIndexPersistenceCallbacks MakeIndexFailureCallbacks(
    IndexPersistenceFailure failure
) {
    WorldPackageInstallSessionIndexPersistenceCallbacks callbacks;
    switch (failure) {
        case IndexPersistenceFailure::FILE_SYNC:
            callbacks.flush = [](std::string*) { return false; };
            break;
        case IndexPersistenceFailure::REPLACE:
            callbacks.replace = [](const std::string&, const std::string&) { return false; };
            break;
        case IndexPersistenceFailure::LOCK_ACQUIRE:
            callbacks.acquire_lock = [](const std::string&, std::string*) { return false; };
            break;
        case IndexPersistenceFailure::DIRECTORY_SYNC:
            callbacks.sync_directory = [](const std::string&, std::string*) { return false; };
            break;
        case IndexPersistenceFailure::DIRECTORY_SYNC_EXCEPTION:
            callbacks.sync_directory = [](const std::string&, std::string*) -> bool {
                throw std::runtime_error("injected directory sync failure");
            };
            break;
        case IndexPersistenceFailure::LOCK_RELEASE:
            callbacks.release_lock = [](const std::string& path, std::string*) {
                // 真实句柄仍须关闭，以免本用例污染后续会话；报告释放确认失败。
                assert(ReleaseExclusiveLock(path));
                return false;
            };
            break;
    }
    return callbacks;
}

void AssertInstalledBundleFiles(
    WorldPackageInstallSession& session,
    const WorldPackageInstallableBundle& expected_bundle
) {
    const auto installed = session.ListInstalled();
    assert(installed.size() == expected_bundle.entries.size());
    for (const auto& entry : installed) {
        const std::filesystem::path directory =
            std::filesystem::path(session.Root()) / entry.SubdirectoryName();
        assert(std::filesystem::exists(directory / "bundle.wlr1"));
        WorldPackageInstallableBundle loaded;
        std::string message;
        assert(session.LoadBundle(entry.package_id, entry.Version(), &loaded, &message) ==
               ErrorCode::SUCCESS);
        assert(loaded.header.release_fingerprint == expected_bundle.header.release_fingerprint);
        assert(entry.BundleFingerprint() == expected_bundle.header.release_fingerprint);
    }
}

} // namespace

void TestInstallSessionPreReplaceFailuresRollback() {
    for (const auto failure : {IndexPersistenceFailure::FILE_SYNC,
                               IndexPersistenceFailure::REPLACE,
                               IndexPersistenceFailure::LOCK_ACQUIRE}) {
        TempRoot root("pre-replace-" + std::to_string(static_cast<u32>(failure)));
        std::string message;
        WorldPackageInstallSession session;
        assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
               ErrorCode::SUCCESS);
        const auto bundle = BuildBundle(false, &message);
        const auto callbacks = MakeIndexFailureCallbacks(failure);
        const auto code = session.Install(bundle, &message, callbacks);
        const auto expected_code = failure == IndexPersistenceFailure::FILE_SYNC
            ? ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED
            : failure == IndexPersistenceFailure::LOCK_ACQUIRE
                ? ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED
                : ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID;
        assert(code == expected_code);
        assert(session.ListInstalled().empty());
        assert(!std::filesystem::exists(root.path / "package_920_v1.0.0"));
        assert(!std::filesystem::exists(root.path / "package_921_v2.1.0"));
        assert(!std::filesystem::exists(root.path / ".install-index.tmp"));
        WorldPackageInstallSession reopened;
        assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &reopened, &message) ==
               ErrorCode::SUCCESS);
        assert(reopened.ListInstalled().empty());
    }
    std::cout << "[PASS] TestInstallSessionPreReplaceFailuresRollback\n";
}

void TestInstallSessionPostReplaceFailuresPreserveInstalledBundles() {
    for (const auto failure : {IndexPersistenceFailure::DIRECTORY_SYNC,
                               IndexPersistenceFailure::DIRECTORY_SYNC_EXCEPTION,
                               IndexPersistenceFailure::LOCK_RELEASE}) {
        TempRoot root("post-replace-" + std::to_string(static_cast<u32>(failure)));
        std::string message;
        WorldPackageInstallSession session;
        assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
               ErrorCode::SUCCESS);
        const auto bundle = BuildBundle(false, &message);
        const auto callbacks = MakeIndexFailureCallbacks(failure);
        const auto code = session.Install(bundle, &message, callbacks);
        assert(code == (failure == IndexPersistenceFailure::LOCK_RELEASE
            ? ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED
            : ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED));
        assert(!message.empty());
        AssertInstalledBundleFiles(session, bundle);
        WorldPackageInstallSession reopened;
        assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &reopened, &message) ==
               ErrorCode::SUCCESS);
        AssertInstalledBundleFiles(reopened, bundle);
        // 重试必须识别已采用的安装，不能再次创建或清除目录。
        assert(session.Install(bundle, &message) ==
               ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_DUPLICATE);
        AssertInstalledBundleFiles(session, bundle);
    }
    std::cout << "[PASS] TestInstallSessionPostReplaceFailuresPreserveInstalledBundles\n";
}

void TestUninstallPostReplaceFailureKeepsVisibleIndex() {
    TempRoot root("uninstall-post-replace");
    std::string message;
    WorldPackageInstallSession session;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);
    const auto bundle = BuildBundle(false, &message);
    assert(session.Install(bundle, &message) == ErrorCode::SUCCESS);
    const auto callbacks = MakeIndexFailureCallbacks(IndexPersistenceFailure::DIRECTORY_SYNC);
    assert(session.Uninstall(kFoundationPackageId, kFoundationVersion, &message, callbacks) ==
           ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(!message.empty());
    const auto actual = session.ListInstalled();
    assert(actual.size() == 1);
    assert(actual[0].package_id == kTemplatePackageId);
    // Durability is not confirmed. Retain the old bundle until read-only recovery;
    // a durable old index must never point at already deleted content.
    assert(std::filesystem::exists(root.path / "package_920_v1.0.0" / "bundle.wlr1"));
    WorldPackageInstallableBundle retained;
    assert(WorldPackageInstallableBundleStore::LoadFromFile(
        (root.path / "package_920_v1.0.0" / "bundle.wlr1").string(), &retained, &message) ==
        ErrorCode::SUCCESS);
    assert(retained.header.release_fingerprint == bundle.header.release_fingerprint);
    WorldPackageInstallSession reopened;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &reopened, &message) ==
           ErrorCode::SUCCESS);
    const auto persisted = reopened.ListInstalled();
    assert(persisted.size() == actual.size());
    assert(persisted[0].package_id == actual[0].package_id);
    assert(persisted[0].BundleFingerprint() == actual[0].BundleFingerprint());
    WorldPackageInstallableBundle remaining_bundle;
    assert(reopened.LoadBundle(kTemplatePackageId, kTemplateVersion, &remaining_bundle, &message) ==
           ErrorCode::SUCCESS);
    assert(session.Uninstall(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_NOT_INSTALLED);
    std::cout << "[PASS] TestUninstallPostReplaceFailureKeepsVisibleIndex\n";
}

void TestReferencePostReplaceFailureKeepsVisibleCounts() {
    TempRoot root("reference-post-replace");
    std::string message;
    WorldPackageInstallSession session;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);
    assert(session.Install(BuildBundle(false, &message), &message) == ErrorCode::SUCCESS);
    const auto callbacks = MakeIndexFailureCallbacks(IndexPersistenceFailure::DIRECTORY_SYNC);
    assert(session.AcquireReference(kFoundationPackageId, kFoundationVersion, &message, callbacks) ==
           ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 1);
    WorldPackageInstallSession reopened;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &reopened, &message) ==
           ErrorCode::SUCCESS);
    assert(reopened.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 1);
    assert(session.Uninstall(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_IN_USE);

    assert(session.ReleaseReference(kFoundationPackageId, kFoundationVersion, &message, callbacks) ==
           ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 0);
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &reopened, &message) ==
           ErrorCode::SUCCESS);
    assert(reopened.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 0);
    std::cout << "[PASS] TestReferencePostReplaceFailureKeepsVisibleCounts\n";
}

void TestReferencePreReplaceFailuresKeepOldCounts() {
    TempRoot root("reference-pre-replace");
    std::string message;
    WorldPackageInstallSession session;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &session, &message) ==
           ErrorCode::SUCCESS);
    assert(session.Install(BuildBundle(false, &message), &message) == ErrorCode::SUCCESS);
    const auto callbacks = MakeIndexFailureCallbacks(IndexPersistenceFailure::FILE_SYNC);
    assert(session.AcquireReference(kFoundationPackageId, kFoundationVersion, &message, callbacks) ==
           ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 0);
    WorldPackageInstallSession reopened;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &reopened, &message) ==
           ErrorCode::SUCCESS);
    assert(reopened.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 0);

    assert(session.AcquireReference(kFoundationPackageId, kFoundationVersion, &message) ==
           ErrorCode::SUCCESS);
    assert(session.ReleaseReference(kFoundationPackageId, kFoundationVersion, &message, callbacks) ==
           ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(session.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 1);
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &reopened, &message) ==
           ErrorCode::SUCCESS);
    assert(reopened.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 1);
    std::cout << "[PASS] TestReferencePreReplaceFailuresKeepOldCounts\n";
}

void TestReferenceReceiptsReportOwnVisibleChange() {
    TempRoot root("reference-receipts-shared");
    std::string message;
    WorldPackageInstallSession first, second;
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &first, &message) == ErrorCode::SUCCESS);
    assert(first.Install(BuildBundle(false, &message), &message) == ErrorCode::SUCCESS);
    assert(WorldPackageInstallSession::OpenOrCreate(root.str(), &second, &message) == ErrorCode::SUCCESS);
    const auto acquired_first = first.AcquireReferenceWithReceipt(kFoundationPackageId, kFoundationVersion);
    assert(acquired_first.Succeeded() && acquired_first.count_known && acquired_first.applied &&
           acquired_first.count_before == 0 && acquired_first.count_after == 1);
    const auto acquired_second = second.AcquireReferenceWithReceipt(kFoundationPackageId, kFoundationVersion);
    assert(acquired_second.Succeeded() && acquired_second.applied &&
           acquired_second.count_before == 1 && acquired_second.count_after == 2);
    assert(first.GetReferenceCount(kFoundationPackageId, kFoundationVersion) == 1); // 本实例缓存确实陈旧。
    const auto visible = first.ReleaseReferenceWithReceipt(kFoundationPackageId, kFoundationVersion, &message,
        MakeIndexFailureCallbacks(IndexPersistenceFailure::DIRECTORY_SYNC));
    assert(visible.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED && visible.count_known &&
           visible.applied && visible.count_before == 2 && visible.count_after == 1);
    const auto protected_old = second.ReleaseReferenceWithReceipt(kFoundationPackageId, kFoundationVersion, &message,
        MakeIndexFailureCallbacks(IndexPersistenceFailure::FILE_SYNC));
    assert(protected_old.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED && protected_old.count_known &&
           !protected_old.applied && protected_old.count_before == 1 && protected_old.count_after == 1);
    const auto released = second.ReleaseReferenceWithReceipt(kFoundationPackageId, kFoundationVersion);
    assert(released.Succeeded() && released.applied && released.count_before == 1 && released.count_after == 0);
    const auto underflow = first.ReleaseReferenceWithReceipt(kFoundationPackageId, kFoundationVersion);
    assert(!underflow.Succeeded() && underflow.count_known && !underflow.applied &&
           underflow.count_before == 0 && underflow.count_after == 0);
    const auto missing = first.AcquireReferenceWithReceipt(987654, kFoundationVersion);
    assert(!missing.Succeeded() && !missing.count_known && !missing.applied);
    std::cout << "[PASS] TestReferenceReceiptsReportOwnVisibleChange\n";
}

int main() {
    TestInstallSessionOpenOrCreateEmptyRoot();
    TestInstallSessionRejectsEmptyRoot();
    TestInstallSessionInstallAndList();
    TestInstallSessionRejectsDuplicateInstall();
    TestInstallSessionRejectsPartialDuplicate();
    TestInstallSessionLoadBundleRoundTrip();
    TestInstallSessionUninstall();
    TestInstallSessionUninstallRejectsNotInstalled();
    TestInstallSessionIndexPersistenceAcrossReopen();
    TestInstallSessionSyncFileCallbackFailure();
    TestInstallSessionSyncDirectoryCallbackFailure();
    TestInstallSessionSyncFileFailureKeepsOldTarget();
    TestInstallSessionRoundTripPreservesFingerprint();
    TestInstallSessionDefaultCallbackPathInvokesRealFsync();
    TestInstallSessionLockAcquireFailure();
    TestInstallSessionLockReleaseFailure();
    TestInstallSessionOpenOrCreateCleansLeftoverTmp();
    TestInstallSessionRecoveryPreservesNonemptyIndex();
    TestInstallSessionRecoveryBusyIndexPreservesTemporaryFile();
    TestInstallSessionOpenOrCreateCleansCorruptTmp();
    TestInstallSessionOpenOrCreateAcceptsIdleLockFile();
    TestInstallSessionOpenDoesNotBreakHeldLock();
    TestInstallSessionRefreshesBeforeMutation();
    TestInstallSessionRollbackOnSecondEntrySubdirFailure();
    TestInstallSessionBusyIndexDoesNotMutate();
    TestUninstallBusyIndexDoesNotMutate();
    TestInstallSessionRollbackOnFirstEntrySubdirFailure();
    TestInstallSessionAcquireReferenceIncrementsCount();
    TestInstallSessionReleaseReferenceDecrementsCount();
    TestInstallSessionReleaseReferenceUnderflow();
    TestInstallSessionUninstallRejectedWhenReferenced();
    TestInstallSessionReferenceCountPersistence();
    TestInstallSessionAcquireReferenceOverflow();
    TestInstallSessionPreReplaceFailuresRollback();
    TestInstallSessionPostReplaceFailuresPreserveInstalledBundles();
    TestUninstallPostReplaceFailureKeepsVisibleIndex();
    TestReferencePostReplaceFailureKeepsVisibleCounts();
    TestReferencePreReplaceFailuresKeepOldCounts();
    TestReferenceReceiptsReportOwnVisibleChange();
    std::cout << "All world package install session tests passed.\n";
    return 0;
}
