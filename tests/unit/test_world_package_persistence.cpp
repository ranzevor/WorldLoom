// 七种包文件共享阶段的故障矩阵，使用真实编码器、文件和锁回调。
#include <worldloom/core/file_persistence.hpp>
#include <worldloom/package/world_package_author_evidence.hpp>
#include <worldloom/package/world_package_draft_codec.hpp>
#include <worldloom/package/world_package_install_session.hpp>
#include <worldloom/package/world_package_lock_codec.hpp>
#include <worldloom/kernel/world_persistence.hpp>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <type_traits>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
using worldloom::core::ErrorCode;
using worldloom::core::u8;
using worldloom::core::u32;
using namespace worldloom::package;
const std::filesystem::path kRoot = "package-persistence-contract";

void WriteBytes(const std::string& path, const std::vector<u8>& bytes) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    assert(stream.is_open());
    stream.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    stream.close();
    assert(!stream.fail());
}
std::vector<u8> ReadBytes(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    assert(stream.is_open());
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

// Windows 连续替换夹具偶尔短暂返回访问拒绝/共享冲突。正向回调有限重试，
// 并逐次确认旧目标和临时字节仍在，确保测试到达预设故障阶段。
// 生产默认替换仍只执行一次，不隐藏平台返回的写入失败。
bool ReplaceFixtureFile(const std::string& tmp, const std::string& destination,
    const std::vector<u8>& expected, const std::vector<u8>& original) {
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (worldloom::core::AtomicReplaceFile(tmp, destination)) return true;
#if defined(_WIN32)
        const DWORD error = ::GetLastError();
        if (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION) {
            std::cerr << "Replacement system error=" << error << '\n';
            return false;
        }
        assert(ReadBytes(tmp) == expected && ReadBytes(destination) == original);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
#else
        (void)expected;
        (void)original;
        return false;
#endif
    }
    return false;
}

struct Documents {
    WorldPackageDraftDocument draft;
    WorldPackageLockDocument lock;
    WorldPackagePreviewCheckpoint preview;
    WorldPackageReleaseDocument release;
    WorldPackageAuthorEvidence evidence;
    WorldPackageInstallableBundle bundle;
    WorldPackageInstallSessionIndex index;
    Documents() {
        for (u32 id : {7001u, 7002u}) {
            WorldPackageManifest manifest;
            manifest.package_id = id;
            manifest.version = SemVerVersionPOD{1, 0, 0};
            manifest.role = id == 7001 ? WorldPackageRole::FOUNDATION : WorldPackageRole::WORLD_TEMPLATE;
            manifest.definition_version = 17;
            manifest.time_domain_version = 23;
            if (id == 7002) {
                manifest.dependency_count = 1;
                manifest.dependencies[0] = WorldPackageDependency{
                    .package_id = 7001, .constraint = ConstraintOp::OP_EXACT,
                    .version = SemVerVersionPOD{1, 0, 0}};
            }
            draft.manifests.push_back(manifest);
        }
        WorldPackageLockResolver resolver;
        for (const auto& manifest : draft.manifests)
            assert(resolver.AddManifest(manifest) == ErrorCode::SUCCESS);
        assert(resolver.Resolve(&lock.entries) == ErrorCode::SUCCESS);
        lock.fingerprint = ComputeWorldPackageLockFingerprint(lock.entries);
        const std::vector<u8> first{0, 0xFF, 2, 0x80};
        const std::vector<u8> second{3, 4, 5};
        const std::vector<WorldPackageReleaseContentDescriptor> descriptors{
            {.package_id = 7001, .version = {1, 0, 0},
             .content_fingerprint = ComputeWorldPackageContentFingerprint(first), .content_size = first.size()},
            {.package_id = 7002, .version = {1, 0, 0},
             .content_fingerprint = ComputeWorldPackageContentFingerprint(second), .content_size = second.size()}
        };
        assert(WorldPackageReleaseBuilder::Build(lock.entries, descriptors, &release) == ErrorCode::SUCCESS);
        const std::vector<WorldPackageContentBlob> blobs{
            {.package_id = 7001, .version = {1, 0, 0}, .bytes = first},
            {.package_id = 7002, .version = {1, 0, 0}, .bytes = second}
        };
        assert(WorldPackageInstallableBundleCodec::Build(release, blobs, &bundle) == ErrorCode::SUCCESS);
        preview.lock_fingerprint = lock.fingerprint;
        preview.scenario_seed = 81;
        preview.world_id = 17;
        preview.branch_id = 3;
        preview.time_domain = 2;
        preview.definition_version = 17;
        preview.time_domain_version = 23;
        preview.preview_revision = 4;
        preview.phase = WorldPackagePreviewPhase::LOCKED;
        preview.retained_query_ids = {11, 29};
        // 作者证据由真实预览行动生成；schema 2 不接受只有规则名和修订的手写记录。
        worldloom::kernel::WorldRuntime evidence_runtime({17, 3}, 2, 0, 17, 23);
        assert(evidence_runtime.CreateEntity({1}, {{7, worldloom::kernel::PropertyValue(worldloom::core::i64{9})}}).Succeeded());
        assert(evidence_runtime.RegisterRule(7, [](const worldloom::kernel::ActionSnapshot& snapshot) {
            worldloom::kernel::ActionEvaluation result;
            result.state = worldloom::kernel::ActionState::COMPLETED;
            result.mutations.push_back({snapshot.request.target, 7, worldloom::kernel::MutationOp::ADD,
                worldloom::kernel::PropertyValue(worldloom::core::i64{std::stoll(snapshot.request.parameters)})});
            return result;
        }) == ErrorCode::SUCCESS);
        WorldPackageAuthorEvidenceBuilder evidence_builder(evidence_runtime);
        assert(evidence_builder.SetIdentity(release.release_fingerprint, lock.fingerprint) == ErrorCode::SUCCESS);
        assert(evidence_builder.SetPreviewSessionId("persistence-session") == ErrorCode::SUCCESS);
        assert(evidence_builder.RecordAction(1, 7) == ErrorCode::SUCCESS);
        evidence = evidence_builder.Document();
        evidence.queries.push_back({.query_id = 11, .subject_entity_id = "entity-1", .field_ids = {"7"}});
        for (u32 id : {7001u, 7002u}) {
            WorldPackageInstalledEntry entry;
            entry.package_id = id;
            entry.major = 1;
            entry.ref_count = id == 7001 ? 3 : 0;
            entry.SetBundleFingerprint(bundle.header.release_fingerprint);
            index.entries.push_back(entry);
        }
    }
};

void TestCompatibilityEntrypointsShareRegistry() {
    assert((std::is_same_v<worldloom::package::ScopedExclusiveLock, worldloom::core::ScopedExclusiveLock>));
    assert(static_cast<const void*>(&worldloom::package::lock_detail::GetRegistry()) ==
           static_cast<const void*>(&worldloom::core::lock_detail::GetRegistry()));
    const std::string path = (kRoot / "compatibility.lock").string();
    assert(worldloom::core::AcquireExclusiveLock(path));
    assert(!worldloom::package::AcquireExclusiveLock(path));
    assert(worldloom::package::ReleaseExclusiveLock(path));
    assert(worldloom::package::AcquireExclusiveLock(path));
    assert(!worldloom::core::AcquireExclusiveLock(path));
    assert(worldloom::core::ReleaseExclusiveLock(path));
}

template<class Store, class Codec, class Document>
void TestStoreFailureMatrix(const Document& document, const char* name, ErrorCode write_error) {
    const std::string path = (kRoot / name).string();
    std::vector<u8> expected;
    assert(Codec::Encode(document, &expected) == ErrorCode::SUCCESS && !expected.empty());
    std::vector<u8> output;
    const auto saved = Store::SaveToFile(document, path, &output);
    assert(saved.Succeeded() && saved.lock_acquired && saved.lock_released);
    assert(saved.synced_file && saved.synced_dir && saved.bytes == expected.size());
    assert(output == expected && ReadBytes(path) == expected);
    const std::vector<u8> old_bytes{0x83, 0, 0xFF, 0x14};
    // 0/1 文件同步，2/3 替换，4/5 目录同步，6/7 释放确认，8/9 获取失败。
    for (int failure = 0; failure < 10; ++failure) {
        WriteBytes(path, old_bytes);
        output = {0x51};
        std::vector<int> phases;
        const auto receipt = Store::SaveToFile(document, path, &output,
            [&](const std::string& tmp, const std::string& destination) {
                phases.push_back(3);
                assert(tmp == path + ".tmp" && destination == path);
                if (failure == 2) return false;
                if (failure == 3) throw std::runtime_error("替换异常");
                return ReplaceFixtureFile(tmp, destination, expected, old_bytes);
            },
            [&](std::string*) {
                phases.push_back(2);
                assert(ReadBytes(path + ".tmp") == expected && ReadBytes(path) == old_bytes);
                if (failure == 0) return false;
                if (failure == 1) throw std::runtime_error("文件同步异常");
                return worldloom::core::SyncFileSync(path + ".tmp", nullptr);
            },
            [&](const std::string& parent, std::string*) {
                phases.push_back(4);
                assert(parent == kRoot.string() && ReadBytes(path) == expected);
                if (failure == 4) return false;
                if (failure == 5) throw std::runtime_error("目录同步异常");
                return worldloom::core::SyncDirectory(parent);
            },
            [&](const std::string& lock, std::string*) {
                phases.push_back(1);
                assert(lock == path + ".lock");
                if (failure == 8) return false;
                if (failure == 9) throw std::runtime_error("获取锁异常");
                return worldloom::core::AcquireExclusiveLock(lock);
            },
            [&](const std::string& lock, std::string*) {
                phases.push_back(5);
                assert(worldloom::core::ReleaseExclusiveLock(lock));
                if (failure == 6) return false;
                if (failure == 7) throw std::runtime_error("释放确认异常");
                return true;
            });
        const ErrorCode expected_error = failure < 2 || failure == 4 || failure == 5
            ? ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED : failure < 4 ? write_error
            : failure < 8 ? ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED
            : ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED;
        if (receipt.error_code != expected_error) {
            std::cerr << name << " failure=" << failure << " actual="
                << static_cast<u32>(receipt.error_code) << " expected="
                << static_cast<u32>(expected_error) << " written=" << receipt.written
                << " synced_file=" << receipt.synced_file << " replaced=" << receipt.replaced << " phases=";
            for (const auto phase : phases) std::cerr << phase;
            std::cerr << '\n';
        }
        assert(receipt.error_code == expected_error && !receipt.Succeeded());
        assert(receipt.encoded == (failure < 8) && receipt.written == (failure < 8));
        assert(receipt.lock_acquired == (failure < 8));
        assert(receipt.lock_released == (failure < 6));
        assert(receipt.synced_file == (failure >= 2 && failure < 8));
        assert(receipt.replaced == (failure >= 4 && failure < 8));
        assert(receipt.synced_dir == (failure == 6 || failure == 7));
        assert(output == (failure < 8 ? expected : std::vector<u8>{0x51}));
        assert(ReadBytes(path) == (receipt.replaced ? expected : old_bytes));
        assert(!std::filesystem::exists(path + ".tmp"));
        const std::vector<int> expected_phases = failure < 2 ? std::vector<int>{1, 2, 5}
            : failure < 4 ? std::vector<int>{1, 2, 3, 5}
            : failure < 8 ? std::vector<int>{1, 2, 3, 4, 5} : std::vector<int>{1};
        assert(phases == expected_phases);
        assert(worldloom::core::AcquireExclusiveLock(path + ".lock"));
        assert(worldloom::core::ReleaseExclusiveLock(path + ".lock"));
    }
    // 主体失败优先于释放确认失败。
    int releases = 0;
    const auto combined = Store::SaveToFile(document, path, nullptr,
        [](const std::string&, const std::string&) { return false; }, {}, {}, {},
        [&](const std::string& lock, std::string*) {
            ++releases;
            assert(worldloom::core::ReleaseExclusiveLock(lock));
            return false;
        });
    assert(combined.error_code == write_error && releases == 1);
    assert(combined.lock_acquired && !combined.lock_released && !combined.replaced);
    assert(ReadBytes(path) == old_bytes);

    // 不可删除的临时目录阻止写入，原有编码输出时序继续有效。
    std::filesystem::create_directory(path + ".tmp");
    WriteBytes(path + ".tmp/blocker", old_bytes);
    const auto blocked = Store::SaveToFile(document, path, &output);
    assert(blocked.error_code == write_error && blocked.encoded && !blocked.written);
    assert(blocked.lock_acquired && blocked.lock_released && !blocked.replaced);
    assert(output == expected && ReadBytes(path) == old_bytes);
    std::filesystem::remove_all(path + ".tmp");

    // 恢复路径同样使用公共替换工具；持有保存锁时不得提升临时文件。
    WriteBytes(path + ".tmp", expected);
    Document restored;
    assert(worldloom::core::AcquireExclusiveLock(path + ".lock"));
    assert(Store::LoadFromFile(path, &restored) == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(ReadBytes(path) == old_bytes && ReadBytes(path + ".tmp") == expected);
    assert(worldloom::core::ReleaseExclusiveLock(path + ".lock"));
    assert(Store::LoadFromFile(path, &restored) == ErrorCode::SUCCESS);
    std::vector<u8> recovered;
    assert(Codec::Encode(restored, &recovered) == ErrorCode::SUCCESS && recovered == expected);
    assert(ReadBytes(path) == expected && !std::filesystem::exists(path + ".tmp"));
    std::cout << name << ": fault matrix and recovery passed.\n";
}

void WriteCompatibilitySamples(const Documents& docs, const std::filesystem::path& root) {
    std::filesystem::create_directories(root);
    assert(WorldPackageLockStore::SaveToFile(docs.lock, (root / "lock.bin").string()).Succeeded());
    assert(WorldPackageDraftStore::SaveToFile(docs.draft, (root / "draft.bin").string()).Succeeded());
    assert(WorldPackagePreviewStore::SaveToFile(docs.preview, (root / "preview.bin").string()).Succeeded());
    assert(WorldPackageReleaseStore::SaveToFile(docs.release, (root / "release.bin").string()).Succeeded());
    assert(WorldPackageAuthorEvidenceStore::SaveToFile(docs.evidence, (root / "evidence.bin").string()).Succeeded());
    assert(WorldPackageInstallableBundleStore::SaveToFile(docs.bundle, (root / "bundle.bin").string()).Succeeded());
    assert(WorldPackageInstallSessionStore::SaveToFile(docs.index, (root / "index.bin").string()).Succeeded());
    worldloom::kernel::WorldRuntime runtime({.world_id = 17, .branch_id = 3}, 2);
    assert(runtime.CreateEntity(worldloom::kernel::PersistentIdentity{1},
        {{7, worldloom::kernel::PropertyValue(worldloom::core::i64{11})}}).Succeeded());
    assert(worldloom::kernel::WorldPersistenceStore::SaveToFile(runtime, (root / "checkpoint.bin").string()).Succeeded());
    assert(worldloom::kernel::WorldEventJournal::SaveToFile(runtime, (root / "journal.bin").string()).Succeeded());
}
} // namespace

int main(int argc, char** argv) {
    Documents docs;
    if (argc == 3 && std::string(argv[1]) == "samples") {
        WriteCompatibilitySamples(docs, argv[2]);
        return 0;
    }
    std::filesystem::remove_all(kRoot);
    std::filesystem::create_directory(kRoot);
    TestCompatibilityEntrypointsShareRegistry();
    TestStoreFailureMatrix<WorldPackageLockStore, WorldPackageLockCodec>(docs.lock, "lock.bin",
        ErrorCode::ERR_WORLD_PACKAGE_LOCK_WRITE_FAILED);
    TestStoreFailureMatrix<WorldPackageDraftStore, WorldPackageDraftCodec>(docs.draft, "draft.bin",
        ErrorCode::ERR_WORLD_PACKAGE_DRAFT_WRITE_FAILED);
    TestStoreFailureMatrix<WorldPackagePreviewStore, WorldPackagePreviewCodec>(docs.preview, "preview.bin",
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_WRITE_FAILED);
    TestStoreFailureMatrix<WorldPackageReleaseStore, WorldPackageReleaseCodec>(docs.release, "release.bin",
        ErrorCode::ERR_WORLD_PACKAGE_RELEASE_WRITE_FAILED);
    TestStoreFailureMatrix<WorldPackageAuthorEvidenceStore, WorldPackageAuthorEvidenceCodec>(docs.evidence, "evidence.bin",
        ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_WRITE_FAILED);
    TestStoreFailureMatrix<WorldPackageInstallableBundleStore, WorldPackageInstallableBundleCodec>(docs.bundle, "bundle.bin",
        ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_WRITE_FAILED);
    TestStoreFailureMatrix<WorldPackageInstallSessionStore, WorldPackageInstallSessionCodec>(docs.index, "index.bin",
        ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID);
    std::filesystem::remove_all(kRoot);
}
