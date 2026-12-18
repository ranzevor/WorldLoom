// 安装的分配故障必须保护非空旧安装，并以真实索引替换区分回滚和采用。
#include <worldloom/package/world_package_install_session.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::package;

namespace {
thread_local bool armed = false;
thread_local bool injected = false;
thread_local std::size_t remaining = 0, calls = 0;
const char* current_stage = "setup";
std::size_t current_offset = 0;

void Arm(std::size_t budget) noexcept {
    remaining = budget;
    calls = 0;
    injected = false;
    armed = true;
}
}

void* operator new(std::size_t size) {
    if (armed) {
        ++calls;
        if (remaining == 0) {
            // 只失败一次，让生产清理继续使用真实文件系统和分配器。
            armed = false;
            injected = true;
            throw std::bad_alloc();
        }
        --remaining;
    }
    if (void* pointer = std::malloc(size == 0 ? 1 : size)) return pointer;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

namespace {
enum class Stage { Install, Replace, PostReplace, PostSync, PostRelease };
constexpr std::array<Stage, 5> kStages{
    Stage::Install, Stage::Replace, Stage::PostReplace, Stage::PostSync, Stage::PostRelease};
const char* Name(Stage stage) noexcept {
    switch (stage) {
        case Stage::Install: return "install";
        case Stage::Replace: return "index_replace";
        case Stage::PostReplace: return "post_replace_confirmation";
        case Stage::PostSync: return "post_sync_diagnostic";
        case Stage::PostRelease: return "post_release_diagnostic";
    }
    return "unknown";
}
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void Success(ErrorCode code, const char* message) {
    if (code != ErrorCode::SUCCESS) {
        std::fprintf(stderr, "operation=%s actual_code=%u\n", message, static_cast<unsigned>(code));
        throw std::runtime_error(message);
    }
}
std::vector<u8> ReadBytes(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    Require(stream.is_open(), "真实文件必须可读");
    std::vector<u8> bytes{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    Require(!stream.bad(), "真实文件读取完整");
    return bytes;
}
void WriteMarker(const std::filesystem::path& path) {
    const std::array<char, 6> bytes{'o', 'l', 'd', '\0', 'x', 'y'};
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    stream.close();
    Require(!stream.fail(), "既有包标记真实写入");
}

WorldPackageInstallableBundle MakeBundle(u32 foundation_id) {
    const std::array<u8, 3> foundation{0x11, 0x22, 0x33};
    const std::array<u8, 5> world_template{0x44, 0x55, 0x66, 0x77, 0x88};
    const std::vector<WorldPackageLockEntry> lock{
        {foundation_id, {1, 2, 3}, WorldPackageRole::FOUNDATION, 17, 23, foundation_id * 10},
        {foundation_id + 1, {2, 3, 4}, WorldPackageRole::WORLD_TEMPLATE, 17, 23, foundation_id * 10 + 1}};
    const std::vector<WorldPackageReleaseContentDescriptor> descriptors{
        {foundation_id, {1, 2, 3}, ComputeWorldPackageContentFingerprint(foundation), foundation.size()},
        {foundation_id + 1, {2, 3, 4}, ComputeWorldPackageContentFingerprint(world_template), world_template.size()}};
    WorldPackageReleaseDocument release;
    Success(WorldPackageReleaseBuilder::Build(lock, descriptors, &release), "构造真实发布清单");
    const std::vector<WorldPackageContentBlob> blobs{
        {foundation_id, {1, 2, 3}, foundation}, {foundation_id + 1, {2, 3, 4}, world_template}};
    WorldPackageInstallableBundle bundle;
    Success(WorldPackageInstallableBundleCodec::Build(release, blobs, &bundle), "构造真实安装单元");
    return bundle;
}

WorldPackageInstalledEntry ExpectedEntry(u32 id, bool world_template, u64 fingerprint, u32 references) {
    WorldPackageInstalledEntry entry;
    entry.package_id = id;
    entry.major = world_template ? 2 : 1;
    entry.minor = world_template ? 3 : 2;
    entry.patch = world_template ? 4 : 3;
    entry.SetBundleFingerprint(fingerprint);
    entry.ref_count = references;
    return entry;
}
bool SameEntries(const std::vector<WorldPackageInstalledEntry>& actual,
                 const std::vector<WorldPackageInstalledEntry>& expected) {
    if (actual.size() != expected.size()) return false;
    for (std::size_t i = 0; i < actual.size(); ++i) {
        const auto& a = actual[i];
        const auto& e = expected[i];
        if (a.package_id != e.package_id || a.major != e.major || a.minor != e.minor ||
            a.patch != e.patch || a.BundleFingerprint() != e.BundleFingerprint() || a.ref_count != e.ref_count) return false;
    }
    return true;
}
std::vector<u8> IndexBytes(const std::vector<WorldPackageInstalledEntry>& entries) {
    WorldPackageInstallSessionIndex index;
    index.entries = entries;
    std::vector<u8> bytes(0);
    Success(WorldPackageInstallSessionCodec::Encode(index, &bytes), "编码独立预期索引");
    return bytes;
}

struct Fixture {
    std::filesystem::path root;
    WorldPackageInstallSession session;
    WorldPackageInstallableBundle old_bundle, new_bundle;
    std::vector<WorldPackageInstalledEntry> old_entries, new_entries;
    std::vector<u8> old_index, new_index, old_package, new_package, marker;

    explicit Fixture(const std::filesystem::path& path)
        : root(path), old_bundle(MakeBundle(1200)), new_bundle(MakeBundle(1300)) {
        Require(!std::filesystem::exists(root), "每个故障点使用独立新目录");
        Success(WorldPackageInstallSession::OpenOrCreate(root.string(), &session), "打开真实安装根目录");
        Success(session.Install(old_bundle), "建立非空旧安装");
        Success(session.AcquireReference(1200, {1, 2, 3}), "建立旧包非零引用");
        old_entries = {
            ExpectedEntry(1200, false, old_bundle.header.release_fingerprint, 1),
            ExpectedEntry(1201, true, old_bundle.header.release_fingerprint, 0)};
        new_entries = old_entries;
        new_entries.push_back(ExpectedEntry(1300, false, new_bundle.header.release_fingerprint, 0));
        new_entries.push_back(ExpectedEntry(1301, true, new_bundle.header.release_fingerprint, 0));
        old_index = IndexBytes(old_entries);
        new_index = IndexBytes(new_entries);
        Success(WorldPackageInstallableBundleCodec::Encode(old_bundle, &old_package), "编码预期旧包内容");
        Success(WorldPackageInstallableBundleCodec::Encode(new_bundle, &new_package), "编码预期新包内容");
        for (const auto& entry : old_entries) WriteMarker(Directory(entry) / "old-marker.bin");
        marker = ReadBytes(Directory(old_entries.front()) / "old-marker.bin");
        Verify(false);
    }
    std::filesystem::path Directory(const WorldPackageInstalledEntry& entry) const {
        return root / entry.SubdirectoryName();
    }
    void Verify(bool adopted) const {
        Require(ReadBytes(root / ".install-index") == (adopted ? new_index : old_index), "索引真实字节等于独立预期");
        Require(SameEntries(session.ListInstalled(), adopted ? new_entries : old_entries), "同对象内存条目和引用一致");
        for (const auto& entry : old_entries) {
            Require(ReadBytes(Directory(entry) / "bundle.wlr1") == old_package, "旧包真实字节未改变");
            Require(ReadBytes(Directory(entry) / "old-marker.bin") == marker, "旧包额外文件未改变");
        }
        for (std::size_t i = old_entries.size(); i < new_entries.size(); ++i) {
            const auto directory = Directory(new_entries[i]);
            if (adopted) Require(ReadBytes(directory / "bundle.wlr1") == new_package, "已采用的新包完整保留");
            else Require(!std::filesystem::exists(directory), "当前失败包与此前创建包全部清理");
        }
        // 先检查临时文件，再重开；恢复入口不能代替当前调用的清理。
        Require(!std::filesystem::exists(root / ".install-index.tmp"), "索引临时文件在重开前已清理");
    }
    void Reopen(bool adopted) const {
        WorldPackageInstallSession reopened;
        Success(WorldPackageInstallSession::OpenOrCreate(root.string(), &reopened), "重开真实磁盘安装");
        Require(SameEntries(reopened.ListInstalled(), adopted ? new_entries : old_entries), "重开结果与可见索引一致");
        Verify(adopted);
    }
};

struct Outcome { std::size_t allocations; bool failed_allocation; };
Outcome Run(const std::filesystem::path& root, Stage stage, std::size_t budget, bool expect_injection) {
    Fixture fixture(root);
    std::string message(0, '\0');
    WorldPackageInstallSessionIndexPersistenceCallbacks callbacks;
    std::size_t callback_hits = 0;
    bool real_operation_ok = true;
    if (stage == Stage::Replace || stage == Stage::PostReplace) {
        callbacks.replace = [&](const std::string& temporary, const std::string& destination) {
            ++callback_hits;
            if (stage == Stage::Replace) Arm(budget);
            const bool replaced = AtomicReplaceFile(temporary, destination);
            if (stage == Stage::Replace) armed = false;
            real_operation_ok = replaced;
            if (stage == Stage::PostReplace && replaced) Arm(budget);
            return replaced;
        };
    } else if (stage == Stage::PostSync) {
        callbacks.sync_directory = [&](const std::string& directory, std::string*) {
            ++callback_hits;
            real_operation_ok = SyncDirectory(directory);
            if (real_operation_ok) Arm(budget);
            return false;
        };
    } else if (stage == Stage::PostRelease) {
        callbacks.release_lock = [&](const std::string& lock, std::string*) {
            ++callback_hits;
            real_operation_ok = ReleaseExclusiveLock(lock);
            if (real_operation_ok) Arm(budget);
            return false;
        };
    }
    ErrorCode code = ErrorCode::SUCCESS;
    bool threw = false;
    if (stage == Stage::Install) Arm(budget);
    try { code = fixture.session.Install(fixture.new_bundle, &message, callbacks); }
    catch (const std::bad_alloc&) { threw = true; }
    armed = false;
    const Outcome outcome{calls, injected};
    std::printf("case stage=%s offset=%zu injected=%d calls=%zu code=%u threw=%d root=%s\n",
                Name(stage), budget, injected, calls, static_cast<unsigned>(code), threw, root.string().c_str());
    if (stage != Stage::Install) Require(callback_hits == 1, "定点注入必须实际触达索引阶段");
    Require(outcome.failed_allocation == expect_injection, "实测偏移必须实际失败，哨兵必须无分配失败");
    if (stage != Stage::Replace || !expect_injection) Require(real_operation_ok, "注入前真实平台步骤必须成功");
    const auto disk = ReadBytes(root / ".install-index");
    const bool adopted = disk == fixture.new_index;
    Require(adopted || disk == fixture.old_index, "磁盘索引不得出现旧/新以外的第三状态");
    Require(!adopted || !threw, "已采用安装不得因诊断分配失败外抛");
    Require(adopted || threw || code != ErrorCode::SUCCESS, "未采用安装不得报告成功");
    if (stage == Stage::Replace && expect_injection) {
        Require(!adopted && !threw && code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
                "真实替换分配失败必须正常拒绝并保留旧索引");
    }
    if (stage == Stage::PostReplace || stage == Stage::PostSync || stage == Stage::PostRelease) {
        Require(adopted && !threw, "真实索引替换后必须采用且正常返回");
    }
    if (stage == Stage::PostReplace && expect_injection) {
        Require(code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED, "替换后实际分配失败必须保留目录确认错误");
    }
    if (stage == Stage::PostSync) Require(code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED, "诊断分配失败仍报告目录确认错误");
    if (stage == Stage::PostRelease) Require(code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED, "诊断分配失败仍报告释放锁确认错误");
    if (!expect_injection && (stage == Stage::Install || stage == Stage::Replace || stage == Stage::PostReplace)) {
        Require(adopted && !threw && code == ErrorCode::SUCCESS, "无故障哨兵必须真实安装成功");
    }
    fixture.Verify(adopted);
    fixture.Reopen(adopted);
    if (!adopted) {
        Success(fixture.session.Install(fixture.new_bundle), "同对象在故障后重试安装");
        fixture.Verify(true);
        fixture.Reopen(true);
    }
    std::string duplicate_message(0, '\0');
    Require(fixture.session.Install(fixture.new_bundle, &duplicate_message) ==
                ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_DUPLICATE, "同对象重复安装明确拒绝");
    fixture.Verify(true);
    fixture.Reopen(true);
    std::error_code cleanup_error;
    std::filesystem::remove_all(root, cleanup_error);
    Require(!cleanup_error, "成功回归夹具真实清理");
    return outcome;
}
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s allocation_offset=%zu\n", current_stage, current_offset);
        std::_Exit(86);
    });
    // 可选 stage、起点、终点用于定位；无参数时包含全部实际分配点和无故障哨兵。
    const std::string selected = argc > 1 ? argv[1] : "all";
    const std::size_t begin = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 0;
    const std::size_t end = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : std::numeric_limits<std::size_t>::max();
    bool found = false;
    std::size_t serial = 0, groups = 0;
    const auto sandbox = std::filesystem::current_path() /
        ("wia-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        Require(std::filesystem::create_directory(sandbox), "建立独立分配回归目录");
        const auto next = [&]() {
            char name[32]{};
            std::snprintf(name, sizeof(name), "c%08zu", serial++);
            return sandbox / name;
        };
        for (const Stage stage : kStages) {
            if (selected != "all" && selected != Name(stage)) continue;
            found = true;
            current_stage = Name(stage);
            current_offset = std::numeric_limits<std::size_t>::max();
            const auto measurement = Run(next(), stage, current_offset, false);
            const std::size_t total = measurement.allocations;
            Require(total > 0, "定点分配阶段必须有真实分配，不可触达点不能算通过");
            std::printf("measured stage=%s allocations=%zu\n", current_stage, total);
            std::size_t checked = 0;
            for (current_offset = begin; current_offset <= total && current_offset < end; ++current_offset) {
                Run(next(), stage, current_offset, current_offset < total);
                ++checked;
                ++groups;
            }
            std::printf("PASS stage=%s allocations=%zu checked=%zu range=[%zu,%zu) sentinel=%d\n",
                        current_stage, total, checked, begin, current_offset, begin <= total && total < end);
        }
        Require(found, "阶段名称必须有效");
        Require(groups > 0, "至少检查一个真实故障点或哨兵");
        std::error_code cleanup_error;
        std::filesystem::remove(sandbox, cleanup_error);
        Require(!cleanup_error, "全部成功后删除空沙盒");
        std::printf("PASS installation allocation groups=%zu\n", groups);
    } catch (const std::exception& error) {
        armed = false;
        std::fprintf(stderr, "FAIL stage=%s allocation_offset=%zu check=%s retained=%s\n",
                     current_stage, current_offset, error.what(), sandbox.string().c_str());
        return 1;
    }
    return 0;
}
