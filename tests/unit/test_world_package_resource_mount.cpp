// DS3 契约 11：资产挂载点。
// WorldPackageResourceMount 是包级索引：(package_id, version) → 已校验内容副本。
// 与 LLD-M03 字节级 VFS 是两条独立接口；本测试只覆盖索引语义。

#include <worldloom/package/world_package_resource_mount.hpp>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::package;

namespace {

static_assert(
    std::is_trivially_copyable_v<WorldPackageResourceKey>,
    "资源键必须可平凡复制"
);
static_assert(sizeof(WorldPackageResourceKey) == 16, "资源键字节布局锁定");

constexpr u32 kFoundationPackageId = 920;
constexpr u32 kTemplatePackageId = 921;
constexpr u32 kExtraPackageId = 922;
constexpr SemVerVersionPOD kFoundationVersion{1, 0, 0};
constexpr SemVerVersionPOD kTemplateVersion{2, 1, 0};

std::vector<u8> MakeFoundationContent() { return {0x10, 0x20, 0x30}; }
std::vector<u8> MakeTemplateContent() { return {0x40, 0x50, 0x60, 0x70}; }

WorldPackageResourceKey MakeFoundationKey() {
    return WorldPackageResourceKey{.package_id = kFoundationPackageId,
                                   .version = kFoundationVersion};
}

WorldPackageResourceKey MakeTemplateKey() {
    return WorldPackageResourceKey{.package_id = kTemplatePackageId,
                                   .version = kTemplateVersion};
}

std::shared_ptr<const WorldPackageLoadedContent> MakeContent(
    u32 package_id,
    const SemVerVersionPOD& version,
    const std::vector<u8>& bytes
) {
    return std::make_shared<const WorldPackageLoadedContent>(
        WorldPackageLoadedContent{
            .package_id = package_id,
            .version = version,
            .bytes = bytes
        }
    );
}

}  // namespace

// 测试 1：非法键（package_id=0 或 version=(0,0,0)）拒绝且 message 标注 invalid。
void TestResourceMountRejectsInvalidKey() {
    WorldPackageResourceMount mount;
    std::string message;

    const WorldPackageResourceKey zero_package{.package_id = 0, .version = kFoundationVersion};
    auto foundation = MakeContent(
        kFoundationPackageId, kFoundationVersion, MakeFoundationContent()
    );
    const ErrorCode code_a = mount.Mount(zero_package, foundation, &message);
    assert(code_a == ErrorCode::ERR_WORLD_PACKAGE_RESOURCE_MOUNT_KEY_INVALID);
    assert(message.find("invalid resource key") != std::string::npos);
    assert(mount.Size() == 0);

    const WorldPackageResourceKey zero_version{.package_id = kFoundationPackageId,
                                               .version = SemVerVersionPOD{0, 0, 0}};
    message.clear();
    const ErrorCode code_b = mount.Mount(zero_version, foundation, &message);
    assert(code_b == ErrorCode::ERR_WORLD_PACKAGE_RESOURCE_MOUNT_KEY_INVALID);
    assert(message.find("invalid resource key") != std::string::npos);
    assert(mount.Size() == 0);

    std::cout << "[PASS] TestResourceMountRejectsInvalidKey\n";
}

// 测试 2：同键二次 Mount 返回同错误码，message 标注 duplicate；Size 保持 1。
void TestResourceMountRejectsDuplicateKey() {
    WorldPackageResourceMount mount;
    std::string message;

    const WorldPackageResourceKey key = MakeFoundationKey();
    auto first = MakeContent(
        kFoundationPackageId, kFoundationVersion, MakeFoundationContent()
    );
    auto second = MakeContent(
        kFoundationPackageId, kFoundationVersion, MakeTemplateContent()
    );
    assert(mount.Mount(key, first, &message) == ErrorCode::SUCCESS);
    assert(mount.Size() == 1);

    message.clear();
    const ErrorCode code = mount.Mount(key, second, &message);
    assert(code == ErrorCode::ERR_WORLD_PACKAGE_RESOURCE_MOUNT_KEY_INVALID);
    assert(message.find("duplicate resource key") != std::string::npos);
    assert(mount.Size() == 1);

    // 已挂载的仍是第一份字节
    const WorldPackageLoadedContent* found = mount.Find(key);
    assert(found != nullptr);
    assert(found->bytes == MakeFoundationContent());

    std::cout << "[PASS] TestResourceMountRejectsDuplicateKey\n";
}

// 测试 3：Mount 两条不同键后 Find 命中/未命中；Clear 后 Empty、Size=0。
void TestResourceMountFindAndClear() {
    WorldPackageResourceMount mount;
    std::string message;

    assert(mount.Mount(
        MakeFoundationKey(),
        MakeContent(kFoundationPackageId, kFoundationVersion, MakeFoundationContent()),
        &message
    ) == ErrorCode::SUCCESS);
    assert(mount.Mount(
        MakeTemplateKey(),
        MakeContent(kTemplatePackageId, kTemplateVersion, MakeTemplateContent()),
        &message
    ) == ErrorCode::SUCCESS);
    assert(mount.Size() == 2);
    assert(!mount.Empty());

    const WorldPackageLoadedContent* foundation = mount.Find(MakeFoundationKey(), &message);
    assert(foundation != nullptr);
    assert(foundation->package_id == kFoundationPackageId);
    assert(foundation->bytes == MakeFoundationContent());

    const WorldPackageLoadedContent* missing = mount.Find(
        WorldPackageResourceKey{.package_id = kExtraPackageId, .version = kFoundationVersion},
        &message
    );
    assert(missing == nullptr);
    assert(message.find("resource key not mounted") != std::string::npos);
    assert(message.find("package_id=" + std::to_string(kExtraPackageId)) != std::string::npos);

    mount.Clear();
    assert(mount.Size() == 0);
    assert(mount.Empty());
    assert(mount.Find(MakeFoundationKey()) == nullptr);

    std::cout << "[PASS] TestResourceMountFindAndClear\n";
}

// 测试 4：Mount 后释放原 vector，Find 返回的字节仍与初始一致。
// 这是"共享所有权"契约的验证：mount 内部持有 shared_ptr，原 vector 释放
// 不影响索引内条目字节。
void TestResourceMountRetainsContentAcrossBinder() {
    WorldPackageResourceMount mount;
    std::string message;

    const std::vector<u8> initial_bytes = MakeFoundationContent();
    WorldPackageResourceMountEntry entry = MakeContent(
        kFoundationPackageId, kFoundationVersion, initial_bytes
    );
    assert(mount.Mount(MakeFoundationKey(), entry, &message) == ErrorCode::SUCCESS);

    // 释放原 shared_ptr 与 vector；索引里仍有引用
    entry.reset();

    const WorldPackageLoadedContent* found = mount.Find(MakeFoundationKey(), &message);
    assert(found != nullptr);
    assert(found->bytes == initial_bytes);
    assert(found->package_id == kFoundationPackageId);

    std::cout << "[PASS] TestResourceMountRetainsContentAcrossBinder\n";
}

// 测试 5：容量边界。Mount 前 N=kWorldPackageMaxManifests 次成功（size 达上限），
// 第 N+1 次失败 message 含 capacity exceeded。
void TestResourceMountCapacityBoundary() {
    WorldPackageResourceMount mount;
    std::string message;

    for (u32 id = 1; id <= static_cast<u32>(kWorldPackageMaxManifests); ++id) {
        const WorldPackageResourceKey key{
            .package_id = id,
            .version = SemVerVersionPOD{1, 0, 0}
        };
        auto entry = MakeContent(id, SemVerVersionPOD{1, 0, 0}, MakeFoundationContent());
        const ErrorCode code = mount.Mount(key, std::move(entry), &message);
        assert(code == ErrorCode::SUCCESS);
    }
    assert(mount.Size() == kWorldPackageMaxManifests);

    // 第 N+1 次（N = kWorldPackageMaxManifests）
    const u32 last_package_id = static_cast<u32>(kWorldPackageMaxManifests) + 1;
    const WorldPackageResourceKey last_key{
        .package_id = last_package_id,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    auto last_entry = MakeContent(
        last_package_id, SemVerVersionPOD{1, 0, 0}, MakeFoundationContent()
    );
    message.clear();
    const ErrorCode code = mount.Mount(last_key, last_entry, &message);
    assert(code == ErrorCode::ERR_WORLD_PACKAGE_RESOURCE_MOUNT_KEY_INVALID);
    assert(message.find("capacity exceeded") != std::string::npos);
    assert(mount.Size() == kWorldPackageMaxManifests);

    std::cout << "[PASS] TestResourceMountCapacityBoundary\n";
}

int main() {
    TestResourceMountRejectsInvalidKey();
    TestResourceMountRejectsDuplicateKey();
    TestResourceMountFindAndClear();
    TestResourceMountRetainsContentAcrossBinder();
    TestResourceMountCapacityBoundary();
    std::cout << "world_package_resource_mount: all tests passed\n";
    return 0;
}
