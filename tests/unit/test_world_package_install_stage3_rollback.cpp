// 包副本保存失败时，本次新建目录与未采用索引必须一起回滚。
#include <worldloom/package/world_package_install_session.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <utility>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace worldloom::core;
using namespace worldloom::package;

namespace {
int checks=0, failures=0;
void Check(bool condition,const char* message) {
    ++checks;
    if (!condition) { ++failures; std::cerr << "FAIL " << message << '\n'; }
}
std::vector<u8> ReadBytes(const std::filesystem::path& path) {
    std::ifstream stream(path,std::ios::binary);
    assert(stream.is_open());
    return {std::istreambuf_iterator<char>(stream),std::istreambuf_iterator<char>()};
}
WorldPackageInstallableBundle Bundle() {
    const std::array<u8,3> foundation{0x10,0x20,0x30};
    const std::array<u8,4> world_template{0x40,0x50,0x60,0x70};
    const std::vector<WorldPackageLockEntry> entries{
        {920,{1,0,0},WorldPackageRole::FOUNDATION,17,23,0x9201},
        {921,{2,1,0},WorldPackageRole::WORLD_TEMPLATE,17,23,0x9211}};
    const std::vector<WorldPackageReleaseContentDescriptor> descriptors{
        {920,{1,0,0},ComputeWorldPackageContentFingerprint(foundation),foundation.size()},
        {921,{2,1,0},ComputeWorldPackageContentFingerprint(world_template),world_template.size()}};
    WorldPackageReleaseDocument release;std::string message;
    assert(WorldPackageReleaseBuilder::Build(entries,descriptors,&release,&message)==ErrorCode::SUCCESS);
    const std::vector<WorldPackageContentBlob> blobs{
        {920,{1,0,0},foundation},{921,{2,1,0},world_template}};
    WorldPackageInstallableBundle result;
    assert(WorldPackageInstallableBundleCodec::Build(release,blobs,&result,&message)==ErrorCode::SUCCESS);
    return result;
}

// 根目录与包目录仍可创建，bundle 锁/临时文件超过普通本机路径边界。
// 本回归要求合法失败后的清理，不要求安装支持超长文件路径。
std::size_t FileLimit(const std::filesystem::path& sandbox) {
#if defined(_WIN32)
    (void)sandbox;
    return MAX_PATH;
#else
    const long configured=::pathconf(sandbox.c_str(),_PC_PATH_MAX);
    assert(configured>0);
    return static_cast<std::size_t>(configured);
#endif
}
std::filesystem::path Root(const std::filesystem::path& sandbox, std::size_t root_length) {
    std::filesystem::path path(sandbox);
    assert(path.native().size()+2<root_length);
    while(path.native().size()<root_length) {
        const auto remaining=root_length-path.native().size();
        assert(remaining>=2);
        const auto component=remaining==102?std::size_t{99}:std::min<std::size_t>(remaining-1,100);
        path/=std::string(component,'r');
    }
    return path;
}
}

void TestFirstSaveFailure() {
    const auto sandbox=std::filesystem::temp_directory_path()/
        ("install-stage3-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(EnsureDirectoryTree(sandbox));
    const auto root=Root(sandbox, FileLimit(sandbox)-35);
    WorldPackageInstallSession session;std::string message;
    const auto opened=WorldPackageInstallSession::OpenOrCreate(root.string(),&session,&message);
    Check(opened==ErrorCode::SUCCESS,"合法安装根目录已打开");
    if(opened!=ErrorCode::SUCCESS) {std::cerr<<message<<'\n';return;}
    const auto index=root/".install-index";
    const auto before=ReadBytes(index);
    const auto first=root/"package_920_v1.0.0", second=root/"package_921_v2.1.0";
    Check(!std::filesystem::exists(first)&&!std::filesystem::exists(second),"两个包目录均非既有资源");
    const auto code=session.Install(Bundle(),&message);
    std::cout<<"code="<<static_cast<unsigned>(code)<<" message="<<message
             <<" root_length="<<root.native().size()<<" first_length="<<first.native().size()
             <<" lock_length="<<(first/"bundle.wlr1.lock").native().size()<<" root="<<root.string()<<'\n';
    Check(code==ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,"真实包副本保存失败已报告");
    Check(message=="cannot write bundle file into package subdirectory","失败发生于包目录建立后的真实保存");
    Check(session.ListInstalled().empty(),"会话内存索引保持原空状态");
    Check(ReadBytes(index)==before,"磁盘索引字节保持原样");
    WorldPackageInstallSessionIndex decoded;
    Check(WorldPackageInstallSessionStore::LoadFromFile(index.string(),&decoded,&message)==ErrorCode::SUCCESS&&decoded.entries.empty(),"实际磁盘索引可读且未采用包条目");
    Check(!std::filesystem::exists(first),"首包本次新建目录已回滚");
    Check(!std::filesystem::exists(second),"第二包目录未创建");
    if(failures==0) {std::error_code error;std::filesystem::remove_all(sandbox,error);Check(!error,"成功回归夹具已清理");}
}

namespace {
WorldPackageInstallableBundle Build(const std::vector<std::pair<u32, SemVerVersionPOD>>& keys) {
    const std::array<u8, 4> content{11, 23, 37, 51};
    std::vector<WorldPackageLockEntry> entries(0);
    std::vector<WorldPackageReleaseContentDescriptor> descriptors(0);
    std::vector<WorldPackageContentBlob> blobs(0);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const auto [id, version] = keys[i];
        entries.push_back({id, version, i == 0 ? WorldPackageRole::FOUNDATION : WorldPackageRole::WORLD_TEMPLATE,
            17, 23, static_cast<u64>(id) + 1});
        descriptors.push_back({id, version, ComputeWorldPackageContentFingerprint(content), content.size()});
        blobs.push_back({id, version, content});
    }
    WorldPackageReleaseDocument release;
    WorldPackageInstallableBundle bundle;
    assert(WorldPackageReleaseBuilder::Build(entries, descriptors, &release) == ErrorCode::SUCCESS);
    assert(WorldPackageInstallableBundleCodec::Build(release, blobs, &bundle) == ErrorCode::SUCCESS);
    return bundle;
}

std::filesystem::path Sandbox(const char* name, bool native_temp = false) {
    const auto base = native_temp ? std::filesystem::temp_directory_path() : std::filesystem::current_path();
    const auto path = base / (std::string("is3-") + name + "-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(EnsureDirectoryTree(path));
    return path;
}

void Write(const std::filesystem::path& path, std::span<const u8> bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    assert(file.is_open());
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    file.close();
    assert(!file.fail());
}

std::vector<u8> MemoryBytes(const WorldPackageInstallSession& session) {
    WorldPackageInstallSessionIndex index;
    index.entries = session.ListInstalled();
    std::vector<u8> bytes(0);
    assert(WorldPackageInstallSessionCodec::Encode(index, &bytes) == ErrorCode::SUCCESS);
    return bytes;
}

struct InstalledBaseline {
    WorldPackageInstallSession session;
    std::filesystem::path root;
    std::vector<u8> index_bytes;
    std::vector<u8> old_bundle_bytes;
    explicit InstalledBaseline(const std::filesystem::path& path) : root(path) {
        assert(WorldPackageInstallSession::OpenOrCreate(root.string(), &session) == ErrorCode::SUCCESS);
        const auto old_bundle = Build({{7, {1, 0, 0}}, {8, {1, 0, 0}}});
        assert(session.Install(old_bundle) == ErrorCode::SUCCESS);
        assert(session.AcquireReference(7, {1, 0, 0}) == ErrorCode::SUCCESS);
        index_bytes = ReadBytes(root / ".install-index");
        old_bundle_bytes = ReadBytes(root / "package_7_v1.0.0/bundle.wlr1");
    }
    void CheckOldFiles() {
        Check(ReadBytes(root / "package_7_v1.0.0/bundle.wlr1") == old_bundle_bytes, "已有基础包字节保持");
        Check(ReadBytes(root / "package_8_v1.0.0/bundle.wlr1") == old_bundle_bytes, "已有世界包字节保持");
        Check(session.GetReferenceCount(7, {1, 0, 0}) == 1, "已有包引用保持");
    }
    void CheckUnchanged() {
        Check(MemoryBytes(session) == index_bytes, "非空内存索引保持");
        Check(ReadBytes(root / ".install-index") == index_bytes, "非空磁盘索引原字节保持");
        WorldPackageInstallSession reopened;
        Check(WorldPackageInstallSession::OpenOrCreate(root.string(), &reopened) == ErrorCode::SUCCESS,
            "失败后重新打开安装会话");
        Check(MemoryBytes(reopened) == index_bytes, "重新打开得到原非空索引");
        CheckOldFiles();
    }
};

void RemoveFixture(const std::filesystem::path& root) {
    std::error_code error;
    std::filesystem::remove_all(root, error);
    Check(!error, "已完成夹具清理");
}

void TestSecondSaveFailure() {
    const auto sandbox = Sandbox("second-save", true);
    constexpr u32 large = std::numeric_limits<u32>::max();
    const auto bundle = Build({{1, {1, 0, 0}}, {large, {large, large, large}}});
    WorldPackageInstalledEntry second_entry;
    second_entry.package_id = large;
    second_entry.major = second_entry.minor = second_entry.patch = large;
    // 首包路径可完整保存；次包目录仍合法，但其包文件锁超过本机路径上限。
    const auto limit = FileLimit(sandbox);
    const auto root = Root(sandbox, limit - 16 - 1 - second_entry.SubdirectoryName().size());
    InstalledBaseline state(root);
    const auto first = root / "package_1_v1.0.0";
    const auto second = root / second_entry.SubdirectoryName();
    Check((first / "bundle.wlr1.lock").native().size() < limit, "首包完整保存路径在本机边界内");
    Check(second.native().size() < limit && (second / "bundle.wlr1.lock").native().size() >= limit,
        "次包失败窗口在目录创建之后");
    // 用正式 Store 先证明相同首包路径能够保存，再删除这次准备目录。
    assert(EnsureDirectoryTree(first));
    Check(WorldPackageInstallableBundleStore::SaveToFile(bundle, (first / "bundle.wlr1").string()).Succeeded(),
        "首包路径的真实保存控制通过");
    RemoveFixture(first);
    std::string message;
    const auto code = state.session.Install(bundle, &message);
    Check(code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,
        "次包保存失败返回安装文件错误");
    Check(message == "cannot write bundle file into package subdirectory", "次包失败发生于真实保存阶段");
    Check(!std::filesystem::exists(first), "次包保存失败清理已成功保存的首包");
    Check(!std::filesystem::exists(second), "次包保存失败清理当前新建目录");
    state.CheckUnchanged();
    if (failures == 0) RemoveFixture(sandbox);
}

void TestExistingTargets() {
    const std::array<u8, 5> sentinel{3, 8, 13, 21, 34};
    for (const bool second : {false, true}) {
        for (const int kind : {0, 1, 2}) {
            const auto root = Sandbox("existing");
            InstalledBaseline state(root);
            const auto target = root / (second ? "package_921_v2.1.0" : "package_920_v1.0.0");
            if (kind == 2) Write(target, sentinel);
            else {
                assert(EnsureDirectoryTree(target));
                if (kind == 1) {
                    Write(target / "sentinel.bin", sentinel);
                    Write(target / "bundle.wlr1", sentinel);
                }
            }
            int replace_calls = 0;
            WorldPackageInstallSessionIndexPersistenceCallbacks callbacks;
            callbacks.replace = [&](const std::string&, const std::string&) { ++replace_calls; return false; };
            const auto code = state.session.Install(Bundle(), nullptr, callbacks);
            Check(code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID, "既有未登记目标拒绝安装");
            Check(replace_calls == 0, "既有目标拒绝发生于索引写回前");
            Check(std::filesystem::exists(target), "既有目标未被回滚误删");
            if (kind == 2 && std::filesystem::is_regular_file(target)) {
                Check(ReadBytes(target) == std::vector<u8>(sentinel.begin(), sentinel.end()), "既有文件原字节保持");
            } else if (kind == 1) {
                for (const char* name : {"sentinel.bin", "bundle.wlr1"}) {
                    Check(std::filesystem::exists(target / name) &&
                        ReadBytes(target / name) == std::vector<u8>(sentinel.begin(), sentinel.end()),
                        "既有目录内容原字节保持");
                }
            } else if (kind == 0 && std::filesystem::is_directory(target)) {
                Check(std::filesystem::is_empty(target), "既有空目录保持空");
            }
            if (second) Check(!std::filesystem::exists(root / "package_920_v1.0.0"), "既有次目标失败清理本次首目录");
            state.CheckUnchanged();
            if (failures == 0) RemoveFixture(root);
        }
    }
}

void TestCompleteBundleValidation() {
    for (const int corruption : {0, 1, 2}) {
        const auto root = Sandbox("invalid");
        InstalledBaseline state(root);
        auto bundle = Bundle();
        if (corruption == 0) bundle.content_bytes.back() ^= 1;
        if (corruption == 1) bundle.entries.back().package_id = 922;
        if (corruption == 2) bundle.release_document_bytes.back() ^= 1;
        std::vector<u8> encoded(0);
        Check(WorldPackageInstallableBundleCodec::Encode(bundle, &encoded) == ErrorCode::SUCCESS,
            "布局编码本身不代替内容校验");
        int calls = 0;
        WorldPackageInstallSessionIndexPersistenceCallbacks callbacks;
        callbacks.replace = [&](const std::string& tmp, const std::string& dst) { ++calls; return AtomicReplaceFile(tmp, dst); };
        Check(state.session.Install(bundle, nullptr, callbacks) == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            "完整包内容不一致在副作用前拒绝");
        Check(calls == 0, "非法内容不写安装索引");
        Check(!std::filesystem::exists(root / "package_920_v1.0.0") &&
            !std::filesystem::exists(root / "package_921_v2.1.0"), "非法内容不创建包目录");
        state.CheckUnchanged();
        if (failures == 0) RemoveFixture(root);
    }
}

void TestIndexBoundaries() {
    for (const int mode : {0, 1, 2, 3, 4, 5}) {
        const auto root = Sandbox("index");
        InstalledBaseline state(root);
        WorldPackageInstallSessionIndexPersistenceCallbacks callbacks;
        int failure_calls = 0;
        if (mode == 0) callbacks.flush = [&](std::string*) { ++failure_calls; return false; };
        if (mode == 1) callbacks.replace = [&](const std::string&, const std::string&) { ++failure_calls; return false; };
        if (mode == 2) callbacks.acquire_lock = [&](const std::string&, std::string*) { ++failure_calls; return false; };
        if (mode == 3) callbacks.sync_directory = [&](const std::string&, std::string*) { ++failure_calls; return false; };
        if (mode == 4) callbacks.sync_directory = [&](const std::string&, std::string*) -> bool { ++failure_calls; throw 1; };
        if (mode == 5) callbacks.release_lock = [&](const std::string& path, std::string*) {
            ++failure_calls;
            assert(ReleaseExclusiveLock(path));
            return false;
        };
        const auto expected = mode == 1 ? ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID :
            mode == 2 ? ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED :
            mode == 5 ? ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED : ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
        Check(state.session.Install(Bundle(), nullptr, callbacks) == expected, "索引阶段失败码保持");
        Check(failure_calls == 1, "故障边界只执行一次");
        const bool adopted = mode >= 3;
        Check(std::filesystem::exists(root / "package_920_v1.0.0") == adopted &&
            std::filesystem::exists(root / "package_921_v2.1.0") == adopted, "目录与索引是否采用一致");
        if (!adopted) {
            state.CheckUnchanged();
            Check(state.session.Install(Bundle()) == ErrorCode::SUCCESS, "未采用且清理成功后同会话重试");
        } else {
            Check(state.session.Install(Bundle()) == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_DUPLICATE,
                "已采用确认失败后的重试不重复安装");
        }
        WorldPackageInstallSession reopened;
        Check(WorldPackageInstallSession::OpenOrCreate(root.string(), &reopened) == ErrorCode::SUCCESS,
            "索引边界后的安装状态可重新打开");
        Check(reopened.ListInstalled().size() == 4 && MemoryBytes(reopened) == MemoryBytes(state.session),
            "重新打开与当前四包状态一致");
        WorldPackageInstallableBundle loaded;
        Check(reopened.LoadBundle(920, {1, 0, 0}, &loaded) == ErrorCode::SUCCESS && loaded.content_bytes == Bundle().content_bytes,
            "已采用新包能真实读取");
        state.CheckOldFiles();
        if (failures == 0) RemoveFixture(root);
    }
}

void TestCapacity() {
    for (const u32 count : {62u, 63u, 64u}) {
        const auto root = Sandbox("capacity");
        WorldPackageInstallSession session;
        assert(WorldPackageInstallSession::OpenOrCreate(root.string(), &session) == ErrorCode::SUCCESS);
        std::vector<std::pair<u32, SemVerVersionPOD>> keys(0);
        for (u32 i = 0; i < count; ++i) keys.push_back({1000 + i, {1, 0, 0}});
        Check(session.Install(Build(keys)) == ErrorCode::SUCCESS && session.ListInstalled().size() == count,
            "实际临界容量安装基线通过");
        const auto before = ReadBytes(root / ".install-index");
        if (count == 62) {
            Check(session.Install(Bundle()) == ErrorCode::SUCCESS && session.ListInstalled().size() == 64,
                "非空62包增加两包达到64边界");
            WorldPackageInstallSession reopened;
            Check(WorldPackageInstallSession::OpenOrCreate(root.string(), &reopened) == ErrorCode::SUCCESS &&
                MemoryBytes(reopened) == MemoryBytes(session), "64包边界真实重开一致");
            if (failures == 0) RemoveFixture(root);
            continue;
        }
        const auto target = root / "package_920_v1.0.0";
        assert(EnsureDirectoryTree(target));
        const std::array<u8, 3> sentinel{4, 6, 9};
        Write(target / "sentinel.bin", sentinel);
        Check(session.Install(Bundle()) == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
            "安装总容量在包目录副作用前拒绝");
        Check(std::filesystem::exists(target / "sentinel.bin") &&
            ReadBytes(target / "sentinel.bin") == std::vector<u8>(sentinel.begin(), sentinel.end()), "容量拒绝保护既有目标");
        Check(MemoryBytes(session) == before && ReadBytes(root / ".install-index") == before, "容量拒绝保护原非空索引");
        Check(!std::filesystem::exists(root / "package_921_v2.1.0"), "容量拒绝不创建第二包目录");
        if (failures == 0) RemoveFixture(root);
    }
}

void TestRefreshBaseline() {
    const auto root = Sandbox("refresh");
    InstalledBaseline state(root);
    WorldPackageInstallSession other;
    assert(WorldPackageInstallSession::OpenOrCreate(root.string(), &other) == ErrorCode::SUCCESS);
    assert(other.AcquireReference(7, {1, 0, 0}) == ErrorCode::SUCCESS);
    const auto authoritative = ReadBytes(root / ".install-index");
    Check(state.session.GetReferenceCount(7, {1, 0, 0}) == 1, "原会话仍有陈旧引用缓存");
    WorldPackageInstallSessionIndexPersistenceCallbacks callbacks;
    callbacks.replace = [](const std::string&, const std::string&) { return false; };
    Check(state.session.Install(Bundle(), nullptr, callbacks) == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_INDEX_INVALID,
        "陈旧会话安装在索引替换前失败");
    Check(MemoryBytes(state.session) == authoritative && ReadBytes(root / ".install-index") == authoritative,
        "安装失败保护持锁刷新后的权威索引");
    Check(state.session.GetReferenceCount(7, {1, 0, 0}) == 2, "安装失败不恢复陈旧引用值");
    Check(!std::filesystem::exists(root / "package_920_v1.0.0") &&
        !std::filesystem::exists(root / "package_921_v2.1.0"), "陈旧会话失败仍清理所有新目录");
    Check(state.session.Install(Bundle()) == ErrorCode::SUCCESS && state.session.GetReferenceCount(7, {1, 0, 0}) == 2,
        "陈旧会话安装重试保留其他会话记账");
    if (failures == 0) RemoveFixture(root);
}

void TestCleanupFailureContinues() {
    const auto root = Sandbox("cleanup", true);
    InstalledBaseline state(root);
    const auto first = root / "package_920_v1.0.0";
    const auto second = root / "package_921_v2.1.0";
    WorldPackageInstallSessionIndexPersistenceCallbacks callbacks;
#if defined(_WIN32)
    HANDLE pinned = INVALID_HANDLE_VALUE;
    callbacks.replace = [&](const std::string&, const std::string&) {
        pinned = ::CreateFileW((second / "bundle.wlr1").c_str(), GENERIC_READ, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(pinned != INVALID_HANDLE_VALUE);
        return false;
    };
#else
    const uid_t original = ::geteuid();
    callbacks.replace = [&](const std::string&, const std::string&) {
        assert(::chmod(root.c_str(), 0777) == 0 && ::chmod(first.c_str(), 0777) == 0 && ::chmod(second.c_str(), 0500) == 0);
        if (original == 0) assert(::seteuid(65534) == 0);
        return false;
    };
#endif
    const auto code = state.session.Install(Bundle(), nullptr, callbacks);
#if defined(_WIN32)
    assert(::CloseHandle(pinned));
#else
    if (original == 0) assert(::seteuid(original) == 0);
    assert(::chmod(second.c_str(), 0700) == 0);
#endif
    Check(code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROLLBACK_FAILED, "真实删除失败返回回滚错误");
    Check(std::filesystem::exists(second), "真实不能删除的拥有目录保留为待清理资源");
    Check(!std::filesystem::exists(first), "一个清理失败后仍继续其他拥有目录");
    state.CheckUnchanged();
    Check(state.session.Install(Bundle()) == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_SESSION_ROOT_INVALID,
        "回滚残留目标阻止覆写重试");
    if (failures == 0) RemoveFixture(root);
}
}

int main() {
    TestFirstSaveFailure();
    TestSecondSaveFailure();
    TestExistingTargets();
    TestCompleteBundleValidation();
    TestIndexBoundaries();
    TestCapacity();
    TestRefreshBaseline();
    TestCleanupFailureContinues();
    std::cout << "checks=" << checks << " failures=" << failures << '\n';
    return failures == 0 ? 0 : 1;
}
