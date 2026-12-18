// 只链接 worldloom::kernel，验证公开持久化头及实际文件、锁和回执边界。
#include <worldloom/kernel/world_persistence.hpp>

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string_view>

namespace {
using namespace worldloom::core;
using namespace worldloom::kernel;

const std::filesystem::path kRoot = "kernel-persistence-contract";

std::vector<u8> ReadBytes(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    assert(stream.is_open());
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

struct RuntimeFixture {
    WorldRuntime runtime{WorldAddress{.world_id = 17, .branch_id = 3}, 2};
    RuntimeFixture() {
        assert(runtime.CreateEntity(PersistentIdentity{1},
            {{7, PropertyValue(i64{11})}}).Succeeded());
    }
};

void TestLockUnwindReleasesRealHandle() {
    const std::string path = (kRoot / "unwind.lock").string();
    CheckpointPersistReceipt receipt;
    try {
        WorldPersistenceStore::LockScope scope;
        scope.lock_path = path;
        assert(scope.Acquire(&receipt));
        throw std::runtime_error("保存主体意外异常");
    } catch (const std::runtime_error&) {}
    WorldPersistenceStore::LockScope next;
    next.lock_path = path;
    assert(next.Acquire(&receipt));
    next.Release(&receipt);
    assert(receipt.lock_released);
}

void TestCheckpointLockReceipt() {
    RuntimeFixture fixture;
    auto& runtime = fixture.runtime;
    const std::string path = (kRoot / "receipt.checkpoint").string();
    const auto receipt = WorldPersistenceStore::SaveToFile(runtime, path);
    assert(receipt.Succeeded());
    assert(receipt.lock_acquired && receipt.lock_released);
}

void TestJournalLockReceipt() {
    RuntimeFixture fixture;
    auto& runtime = fixture.runtime;
    const std::string path = (kRoot / "receipt.journal").string();
    const auto receipt = WorldEventJournal::SaveToFile(runtime, path);
    assert(receipt.Succeeded());
    assert(receipt.lock_acquired && receipt.lock_released);
}

void TestCheckpointFailureMatrix() {
    RuntimeFixture fixture;
    auto& runtime = fixture.runtime;
    const std::string path = (kRoot / "matrix.checkpoint").string();
    const auto saved = WorldPersistenceStore::SaveToFile(runtime, path);
    assert(saved.Succeeded());
    const auto old_bytes = ReadBytes(path);
    assert(runtime.CreateEntity(PersistentIdentity{2},
        {{7, PropertyValue(i64{29})}}).Succeeded());
    std::vector<u8> expected;
    assert(WorldCheckpointCodec::Encode(runtime.ExportCheckpoint(), &expected) ==
           ErrorCode::SUCCESS);

    for (int failure = 0; failure < 6; ++failure) {
        // 每轮还原旧目标；false 与异常分别覆盖同步、替换、目录同步。
        { std::ofstream stream(path, std::ios::binary | std::ios::trunc);
          stream.write(reinterpret_cast<const char*>(old_bytes.data()), old_bytes.size()); }
        int flush_calls = 0;
        int replace_calls = 0;
        int directory_calls = 0;
        const auto receipt = WorldPersistenceStore::SaveToFile(runtime, path, nullptr,
            [&](const std::string& tmp, const std::string& destination) {
                ++replace_calls;
                assert(tmp == path + ".tmp" && destination == path);
                if (failure == 2) return false;
                if (failure == 3) throw std::runtime_error("替换异常");
                std::filesystem::remove(destination);
                std::filesystem::rename(tmp, destination);
                return true;
            },
            [&](std::string*) {
                ++flush_calls;
                assert(ReadBytes(path + ".tmp") == expected);
                if (failure == 0) return false;
                if (failure == 1) throw std::runtime_error("同步异常");
                return SyncFileSync(path + ".tmp", nullptr);
            },
            [&](const std::string& directory, std::string*) {
                ++directory_calls;
                assert(directory == kRoot.string());
                assert(ReadBytes(path) == expected);
                if (failure == 4) return false;
                throw std::runtime_error("目录同步异常");
            });
        assert(receipt.encoded && receipt.lock_acquired && receipt.lock_released);
        assert(receipt.bytes == expected.size() && receipt.revision == runtime.GetRevision());
        assert(receipt.error_code == ((failure == 2 || failure == 3)
            ? ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED
            : ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED));
        assert(!receipt.Succeeded() && !receipt.synced_dir);
        assert(receipt.synced_file == (failure >= 2));
        assert(flush_calls == 1 && replace_calls == (failure >= 2 ? 1 : 0));
        assert(directory_calls == (failure >= 4 ? 1 : 0));
        assert(!std::filesystem::exists(path + ".tmp"));
        assert(ReadBytes(path) == (failure >= 4 ? expected : old_bytes));
        // persisted 保留既有流写入确认；替换失败会明确撤销该标记。
        assert(receipt.persisted == (failure != 2 && failure != 3));
    }

    // 释放确认错误不能覆盖替换的主体错误，回调也只能调用一次。
    for (bool replace_ok : {false, true}) {
        int releases = 0;
        const auto receipt = WorldPersistenceStore::SaveToFile(runtime, path, nullptr,
            replace_ok ? WorldPersistenceStore::ReplaceCallback{} :
                WorldPersistenceStore::ReplaceCallback{
                    [](const std::string&, const std::string&) { return false; }},
            {}, {}, {},
            [&](const std::string& lock, std::string*) {
                ++releases;
                WorldPersistenceStore::LockScope closer;
                closer.lock_path = lock;
                closer.owned = true;
                CheckpointPersistReceipt closed;
                closer.Release(&closed);
                assert(closed.lock_released);
                // 关闭实际句柄，然后模拟未收到释放确认。
                return false;
            });
        assert(releases == 1 && receipt.lock_acquired && !receipt.lock_released);
        assert(receipt.error_code == (replace_ok
            ? ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED
            : ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED));
    }

    CheckpointPersistReceipt held_receipt;
    WorldPersistenceStore::LockScope held;
    held.lock_path = path + ".lock";
    assert(held.Acquire(&held_receipt));
    const auto before = ReadBytes(path);
    const auto busy = WorldPersistenceStore::SaveToFile(runtime, path);
    assert(busy.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(!busy.lock_acquired && !busy.lock_released && !busy.encoded);
    assert(ReadBytes(path) == before);
    held.Release(&held_receipt);

    // 不可清理的临时目录在编码前失败，保留输出哨兵。
    std::filesystem::create_directory(path + ".tmp");
    { std::ofstream stream(path + ".tmp/blocker"); stream << "held"; }
    std::vector<u8> output{0x81};
    const auto blocked = WorldPersistenceStore::SaveToFile(runtime, path, &output);
    assert(blocked.error_code == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
    assert(!blocked.encoded && !blocked.persisted && blocked.lock_released);
    assert(output == std::vector<u8>{0x81} && ReadBytes(path) == before);
    std::filesystem::remove_all(path + ".tmp");
}

void TestJournalRetainsAppendSemantics() {
    RuntimeFixture fixture;
    auto& runtime = fixture.runtime;
    const std::string path = (kRoot / "append.journal").string();
    assert(WorldEventJournal::SaveToFile(runtime, path).Succeeded());
    const auto first = ReadBytes(path);
    assert(runtime.CreateEntity(PersistentIdentity{2}, {}).Succeeded());
    std::vector<u8> frame;
    assert(WorldEventJournal::Save(runtime, &frame).Succeeded());
    const auto failed = WorldEventJournal::SaveToFile(runtime, path,
        [](std::string*) -> bool { throw std::runtime_error("追加同步异常"); });
    assert(failed.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(failed.encoded && failed.persisted && !failed.synced_file && !failed.synced_dir);
    assert(failed.lock_acquired && failed.lock_released);
    auto expected = first;
    expected.insert(expected.end(), frame.begin(), frame.end());
    assert(ReadBytes(path) == expected);
    assert(!std::filesystem::exists(path + ".tmp"));
    const auto dir_failed = WorldEventJournal::SaveToFile(runtime, path, {},
        [](const std::string&, std::string*) { return false; });
    assert(dir_failed.persisted && dir_failed.synced_file && !dir_failed.synced_dir);
    assert(dir_failed.lock_acquired && dir_failed.lock_released);
    expected.insert(expected.end(), frame.begin(), frame.end());
    assert(ReadBytes(path) == expected);
    const auto latest = WorldEventJournal::ReadLatest(expected);
    assert(latest.Succeeded() && latest.revision == runtime.GetRevision());
}
} // namespace

int main(int argc, char** argv) {
    std::filesystem::remove_all(kRoot);
    std::filesystem::create_directory(kRoot);
    const std::string_view selected = argc > 1 ? argv[1] : "";
    if (selected.empty() || selected == "unwind") TestLockUnwindReleasesRealHandle();
    if (selected.empty() || selected == "checkpoint") TestCheckpointLockReceipt();
    if (selected.empty() || selected == "journal") TestJournalLockReceipt();
    if (selected.empty()) {
        TestCheckpointFailureMatrix();
        TestJournalRetainsAppendSemantics();
    }
    std::filesystem::remove_all(kRoot);
    std::cout << "Kernel persistence contracts passed.\n";
}
