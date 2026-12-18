#pragma once

// DS3 契约 11：资产挂载点。
// 挂载索引把发布描述里承诺的 (package_id, version) 内容承诺变成宿主可枚举的
// 已校验内容副本集合。索引是"包级"的：键是 (package_id, version)，值是
// shared_ptr<const WorldPackageLoadedContent>，不引入字节级 VFS、mmap 或
// 解压流式管道（那些属于 LLD-M03，与本接口正交）。
//
// 生命周期契约：Mount 接收 shared_ptr<const WorldPackageLoadedContent>，
// 索引与调用方共享所有权；索引析构按 vector 逆序释放引用计数。Find 返回
// 裸指针，仅在调用期间与索引同寿命；调用方如需跨生命周期持有，需先
// Find 后立刻通过 .get() 得到指针前自行登记；调用方须先登记资源寿命。

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/package/world_package_lock.hpp>
#include <worldloom/package/world_package_release.hpp>

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace worldloom::package {

using namespace worldloom::core;

// 稳定键：package_id 非零，version 不取 (0,0,0)。与 WorldPackageLockEntry 的
// (package_id, version) 组合字段对齐，但只带出挂载索引需要的最小字段集。
struct WorldPackageResourceKey {
    u32 package_id = 0;
    SemVerVersionPOD version{};

    [[nodiscard]] constexpr bool operator==(const WorldPackageResourceKey& other) const noexcept {
        return package_id == other.package_id && version == other.version;
    }

    [[nodiscard]] constexpr bool operator!=(const WorldPackageResourceKey& other) const noexcept {
        return !(*this == other);
    }

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return package_id != 0 && !(version.major == 0 && version.minor == 0 && version.patch == 0);
    }
};

static_assert(std::is_trivially_copyable_v<WorldPackageResourceKey>);
static_assert(sizeof(WorldPackageResourceKey) == 16);

// 挂载条目：宿主从索引读取到"已校验内容副本的独立所有权"，
// 生命周期与索引同寿命；宿主如需跨索引生命周期持有，可自己保留 shared_ptr。
using WorldPackageResourceMountEntry = std::shared_ptr<const WorldPackageLoadedContent>;

// 挂载索引容量与发布描述/内容加载器共享 kWorldPackageMaxManifests 上限，
// 保持包级资产数量在一份 WPR1 描述的可枚举规模内。
class WorldPackageResourceMount {
public:
    WorldPackageResourceMount() = default;
    WorldPackageResourceMount(const WorldPackageResourceMount&) = delete;
    WorldPackageResourceMount& operator=(const WorldPackageResourceMount&) = delete;
    WorldPackageResourceMount(WorldPackageResourceMount&&) noexcept = default;
    WorldPackageResourceMount& operator=(WorldPackageResourceMount&&) noexcept = default;

    // 挂载一份已校验的内容副本。校验顺序：key.IsValid() → entry 非空 →
    // 无重复 → 未超容量；任一失败即拒绝且不修改索引。重复键与无效键返回
    // 同一错误码，由 message 区分具体原因，避免把"重复"当独立错误路由。
    [[nodiscard]] ErrorCode Mount(
        const WorldPackageResourceKey& key,
        WorldPackageResourceMountEntry entry,
        std::string* error_message = nullptr
    ) {
        if (!key.IsValid()) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RESOURCE_MOUNT_KEY_INVALID,
                "invalid resource key",
                error_message
            );
        }
        if (entry == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RESOURCE_MOUNT_KEY_INVALID,
                "null resource entry",
                error_message
            );
        }
        for (const Entry& existing : entries_) {
            if (existing.key == key) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_RESOURCE_MOUNT_KEY_INVALID,
                    "duplicate resource key",
                    error_message
                );
            }
        }
        if (entries_.size() >= kWorldPackageMaxManifests) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RESOURCE_MOUNT_KEY_INVALID,
                "capacity exceeded",
                error_message
            );
        }
        try {
            entries_.push_back(Entry{.key = key, .entry = std::move(entry)});
        } catch (...) {
            return Fail(ErrorCode::ERR_WORLD_ALLOCATION_FAILED,
                        "resource mount allocation failed", error_message);
        }
        return ErrorCode::SUCCESS;
    }

    // 查找：命中返回条目内的内容指针；未命中把 error_message 填上诊断信息
    // 并返回 nullptr。未命中不视为错误码错误，调用方可选择忽略 error_message。
    [[nodiscard]] const WorldPackageLoadedContent* Find(
        const WorldPackageResourceKey& key,
        std::string* error_message = nullptr
    ) const noexcept {
        for (const Entry& existing : entries_) {
            if (existing.key == key) {
                return existing.entry.get();
            }
        }
        if (error_message != nullptr) {
            error_message->clear();
            error_message->append("resource key not mounted (package_id=");
            error_message->append(std::to_string(key.package_id));
            error_message->append(", version=");
            error_message->append(std::to_string(key.version.major));
            error_message->append(".");
            error_message->append(std::to_string(key.version.minor));
            error_message->append(".");
            error_message->append(std::to_string(key.version.patch));
            error_message->append(")");
        }
        return nullptr;
    }

    [[nodiscard]] std::size_t Size() const noexcept {
        return entries_.size();
    }

    [[nodiscard]] bool Empty() const noexcept {
        return entries_.empty();
    }

    // 清空所有条目；shared_ptr 引用计数递减，索引本身存活。
    void Clear() noexcept {
        entries_.clear();
    }

private:
    struct Entry {
        WorldPackageResourceKey key{};
        WorldPackageResourceMountEntry entry{};
    };

    std::vector<Entry> entries_ = std::vector<Entry>(0);

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* reason,
        std::string* error_message
    ) {
        if (error_message != nullptr) *error_message = reason;
        return code;
    }
};

} // namespace worldloom::package
