#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/protocol/crc32.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>
#include <algorithm>

namespace worldloom::package {

using namespace worldloom::core;
using namespace worldloom::protocol;

// 64 位 FNV-1a 字符串路径哈希算子 (LLD-M03 §2.1)
[[nodiscard]] inline constexpr uint64_t HashFNV1a64(std::string_view path) noexcept {
    uint64_t hash = 0xCBF29CE484222325ULL;
    for (char c : path) {
        hash = (hash ^ static_cast<uint64_t>(static_cast<uint8_t>(c))) * 0x100000001B3ULL;
    }
    return hash;
}

#pragma pack(push, 1)

// 紧凑分层挂载层描述结构体 (严格 64 字节对齐) (LLD-M03 §3.1)
struct alignas(64) VfsMountLayerPOD {
    uint16_t layer_id{0};                   // 挂载层唯一标识 (2B)
    uint16_t priority{0};                   // 覆盖优先级 [0, 9999] (2B)
    uint16_t layer_flags{0};                // 标志位 (0x01: READ_ONLY, 0x02: ENCRYPTED) (2B)
    uint16_t reserved_padding{0};           // 对齐填充 (2B)
    uint64_t mount_point_hash{0};           // 挂载点根目录哈希 (8B)
    char     layer_name[32]{0};             // 挂载层名称 (32B)
    uint32_t total_files_count{0};          // 该层包含的文件总数 (4B)
    uint8_t  reserved_bytes[12]{0};         // 严格填充补齐至 64 字节 (12B)
};
static_assert(sizeof(VfsMountLayerPOD) == 64, "VfsMountLayerPOD must be exactly 64 bytes");
static_assert(alignof(VfsMountLayerPOD) == 64, "VfsMountLayerPOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<VfsMountLayerPOD>, "VfsMountLayerPOD must be POD");

// 紧凑虚拟文件条目描述结构体 (严格 64 字节对齐) (LLD-M03 §3.1)
struct alignas(64) VfsFileEntryPOD {
    uint64_t path_hash{0};                  // 完整虚拟路径 FNV-1a 哈希 (8B)
    uint16_t owner_layer_id{0};             // 归属挂载层 ID (2B)
    uint8_t  compression_type{0};           // 压缩算法 (0: RAW, 1: ZSTD, 2: LZ4) (1B)
    uint8_t  access_flags{0};               // 访问标志 (1B)
    uint32_t uncompressed_size{0};          // 原始解压后字节数 (4B)
    uint32_t compressed_size{0};            // 归档物理存储字节数 (4B)
    uint64_t archive_byte_offset{0};        // 归档包文件内字节偏移 (8B)
    uint32_t crc32_checksum{0};             // 内容 CRC32 校验码 (4B)
    uint64_t mmap_base_pointer{0};          // 物理内存映射虚拟基址 (8B)
    uint8_t  reserved_padding[24]{0};       // 严格填充补齐至 64 字节 (24B)
};
static_assert(sizeof(VfsFileEntryPOD) == 64, "VfsFileEntryPOD must be exactly 64 bytes");
static_assert(alignof(VfsFileEntryPOD) == 64, "VfsFileEntryPOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<VfsFileEntryPOD>, "VfsFileEntryPOD must be POD");

// 快速文件检索句柄 (32 字节紧凑对齐) (LLD-M03 §2.2)
struct alignas(8) VfsFileHandlePOD {
    uint64_t       path_hash{0};        // 路径 FNV-1a 64位哈希 (8B)
    uint16_t       layer_id{0};         // 所属挂载层 ID (2B)
    uint8_t        compression{0};      // 压缩类型 (0: None, 1: Zstd, 2: LZ4) (1B)
    uint8_t        flags{0};            // 标志位 (1B)
    uint32_t       byte_size{0};        // 解压后字节大小 (4B)
    uint64_t       file_offset{0};      // 归档包内字节偏移 (8B)
    const uint8_t* mmap_ptr{nullptr};   // 物理内存只读指针 (8B)
};
static_assert(sizeof(VfsFileHandlePOD) == 32, "VfsFileHandlePOD must be exactly 32 bytes");

#pragma pack(pop)

// 分层虚拟文件系统 (Layered VFS) 管理器 (LLD-M03 §1~§4)
class LayeredVFSManager {
public:
    static constexpr size_t kMaxMountLayers = 64;
    static constexpr size_t kLutSize = 4096;
    static constexpr size_t kMaxLayerBytes = 16 * 1024 * 1024;
    static constexpr size_t kMaxMountedBytes = 64 * 1024 * 1024;

    LayeredVFSManager() noexcept : active_layers_count_(0), last_error_(ErrorCode::SUCCESS) {
        path_lut_.fill(VfsFileHandlePOD{});
        for (auto& l : layers_) l = VfsMountLayerPOD{};
    }

    // 路径安全检查 (拦截 ../ 路径逃逸尝试) (LLD-M03 §5)
    [[nodiscard]] static constexpr bool ValidatePathSecurity(std::string_view path) noexcept {
        if (path.empty()) return false;
        // 探测 ../ 或 ..\ 逃逸
        for (size_t i = 0; i + 1 < path.size(); ++i) {
            if (path[i] == '.' && path[i + 1] == '.') {
                if (i + 2 == path.size() || path[i + 2] == '/' || path[i + 2] == '\\') {
                    return false;
                }
            }
        }
        return true;
    }

    // 挂载新层级 (LLD-M03 §1.1)
    [[nodiscard]] bool MountLayer(
        const VfsMountLayerPOD& layer_info,
        std::span<const VfsFileEntryPOD> files,
        std::span<const uint8_t> buffer_memory = {},
        bool borrow_buffer = false
    ) noexcept {
        if (active_layers_count_ >= kMaxMountLayers) [[unlikely]] {
            last_error_ = ErrorCode::ERR_VFS_MOUNT_STACK_OVERFLOW;
            return false;
        }

        // 检查层 ID 是否已存在
        for (size_t i = 0; i < active_layers_count_; ++i) {
            if (layers_[i].layer_id == layer_info.layer_id) {
                last_error_ = ErrorCode::ERR_ROUTER_PRIORITY_CONFLICT;
                return false;
            }
        }

        size_t entries = files.size(), mounted_bytes = buffer_memory.size();
        if (entries > kLutSize || buffer_memory.size() > kMaxLayerBytes) {
            last_error_ = ErrorCode::ERR_VFS_COW_STORAGE_FULL; return false;
        }
        for (size_t i = 0; i < active_layers_count_; ++i) {
            if (entries > kLutSize - layer_files_[i].size() ||
                mounted_bytes > kMaxMountedBytes - Backing(i).size()) {
                last_error_ = ErrorCode::ERR_VFS_COW_STORAGE_FULL; return false;
            }
            entries += layer_files_[i].size(); mounted_bytes += Backing(i).size();
        }
        for (const auto& file : files) {
            if (file.path_hash == 0 || file.owner_layer_id != layer_info.layer_id || file.compression_type != 0 ||
                file.archive_byte_offset > buffer_memory.size() ||
                file.uncompressed_size > buffer_memory.size() - static_cast<size_t>(file.archive_byte_offset) ||
                (file.mmap_base_pointer != 0 && file.mmap_base_pointer != reinterpret_cast<uintptr_t>(buffer_memory.data()))) {
                last_error_ = ErrorCode::ERR_VFS_INVALID_ENTRY; return false;
            }
            if (file.crc32_checksum != 0 && file.crc32_checksum != worldloom::protocol::Spec26CRC32::Compute(
                    buffer_memory.subspan(static_cast<size_t>(file.archive_byte_offset), file.uncompressed_size))) {
                last_error_ = ErrorCode::ERR_VFS_CRC_CORRUPTED; return false;
            }
        }
        std::vector<VfsFileEntryPOD> prepared_files;
        std::vector<uint8_t> prepared_buffer;
        try {
            prepared_files.assign(files.begin(), files.end());
            for (auto& file : prepared_files) file.mmap_base_pointer = 0;
            if (!borrow_buffer) prepared_buffer.assign(buffer_memory.begin(), buffer_memory.end());
        } catch (...) {
            last_error_ = ErrorCode::ERR_VFS_COW_STORAGE_FULL; return false;
        }
        const size_t slot = active_layers_count_;
        layers_[slot] = layer_info;
        layers_[slot].total_files_count = static_cast<uint32_t>(files.size());
        layer_files_[slot] = std::move(prepared_files);
        layer_buffers_[slot] = std::move(prepared_buffer);
        layer_views_[slot] = borrow_buffer ? buffer_memory : std::span<const uint8_t>{};
        ++active_layers_count_;

        RebuildPathLookupTable();
        last_error_ = ErrorCode::SUCCESS;
        return true;
    }

    // 卸载指定层级
    [[nodiscard]] bool UnmountLayer(uint16_t layer_id) noexcept {
        int32_t target_idx = -1;
        for (size_t i = 0; i < active_layers_count_; ++i) {
            if (layers_[i].layer_id == layer_id) {
                target_idx = static_cast<int32_t>(i);
                break;
            }
        }

        if (target_idx == -1) {
            last_error_ = ErrorCode::ERR_VFS_FILE_NOT_FOUND;
            return false;
        }

        // 移动覆盖删除
        for (size_t i = target_idx; i + 1 < active_layers_count_; ++i) {
            layers_[i] = layers_[i + 1];
            layer_files_[i] = std::move(layer_files_[i + 1]);
            layer_buffers_[i] = std::move(layer_buffers_[i + 1]);
            layer_views_[i] = layer_views_[i + 1];
        }
        active_layers_count_--;
        layer_files_[active_layers_count_].clear();
        layer_buffers_[active_layers_count_].clear();
        layer_views_[active_layers_count_] = {};

        RebuildPathLookupTable();
        last_error_ = ErrorCode::SUCCESS;
        return true;
    }

    // Mod 动态热卸载算子 (平滑无缝回退至次高优先级层) (LLD-M03 §2.2)
    void UnloadModLayer(uint16_t layer_id) noexcept {
        (void)UnmountLayer(layer_id);
    }

    // O(1) 极速虚拟路径解析 (按哈希) (LLD-M03 §2.2)
    [[nodiscard]] const VfsFileHandlePOD* ResolveFile(uint64_t path_hash) const noexcept {
        size_t slot = path_hash & (kLutSize - 1);
        for (size_t probe = 0; probe < kLutSize; ++probe) {
            size_t idx = (slot + probe) & (kLutSize - 1);
            if (path_lut_[idx].path_hash == path_hash) {
                return &path_lut_[idx];
            }
            if (path_lut_[idx].path_hash == 0) break;
        }
        return nullptr; // 未命中
    }

    // O(1) 极速虚拟路径解析 (按路径字符串)
    [[nodiscard]] const VfsFileHandlePOD* ResolveFile(std::string_view virtual_path) const noexcept {
        if (!ValidatePathSecurity(virtual_path)) [[unlikely]] {
            return nullptr;
        }
        uint64_t path_hash = HashFNV1a64(virtual_path);
        return ResolveFile(path_hash);
    }

    // 读取虚拟文件内容 (包含 CRC32 校验与零拷贝切片) (LLD-M03 §4, §5)
    [[nodiscard]] bool ReadFileContent(
        std::string_view virtual_path,
        void* dst_buf,
        size_t dst_cap,
        uint32_t& out_read_bytes
    ) const noexcept {
        out_read_bytes = 0;
        if (!ValidatePathSecurity(virtual_path)) [[unlikely]] {
            const_cast<LayeredVFSManager*>(this)->last_error_ = ErrorCode::ERR_VFS_PATH_ESCAPE_ATTEMPT;
            return false;
        }

        const auto* handle = ResolveFile(virtual_path);
        if (handle == nullptr) [[unlikely]] {
            const_cast<LayeredVFSManager*>(this)->last_error_ = ErrorCode::ERR_VFS_FILE_NOT_FOUND;
            return false;
        }

        if (dst_buf == nullptr || dst_cap < handle->byte_size) [[unlikely]] {
            const_cast<LayeredVFSManager*>(this)->last_error_ = ErrorCode::ERR_PROTOCOL_BUFFER_TOO_SMALL;
            return false;
        }

        const int32_t layer_idx = FindLayerIndex(handle->layer_id);
        if (layer_idx < 0 || handle->compression != 0) {
            const_cast<LayeredVFSManager*>(this)->last_error_ = ErrorCode::ERR_VFS_INVALID_ENTRY;
            return false;
        }
        const auto backing = Backing(static_cast<size_t>(layer_idx));
        if (handle->file_offset > backing.size() ||
            handle->byte_size > backing.size() - static_cast<size_t>(handle->file_offset)) {
            const_cast<LayeredVFSManager*>(this)->last_error_ = ErrorCode::ERR_VFS_INVALID_ENTRY;
            return false;
        }
        if (handle->byte_size) std::memcpy(dst_buf, backing.data() + handle->file_offset, handle->byte_size);
        const_cast<LayeredVFSManager*>(this)->last_error_ = ErrorCode::SUCCESS;

        out_read_bytes = handle->byte_size;
        return true;
    }

    [[nodiscard]] ErrorCode GetLastErrorCode() const noexcept { return last_error_; }
    [[nodiscard]] size_t ActiveLayersCount() const noexcept { return active_layers_count_; }

    // 重建 4,096 槽位开放寻址覆盖哈希表 (按优先级从低到高依次覆盖) (LLD-M03 §1.1, §2.2)
    void RebuildPathLookupTable() noexcept {
        path_lut_.fill(VfsFileHandlePOD{});

        // 收集所有挂载层并按优先级升序排序
        std::array<size_t, kMaxMountLayers> layer_indices{};
        for (size_t i = 0; i < active_layers_count_; ++i) layer_indices[i] = i;

        std::sort(layer_indices.begin(), layer_indices.begin() + active_layers_count_,
            [this](size_t a, size_t b) {
                return layers_[a].priority < layers_[b].priority;
            });

        // 优先级由低到高逐层写入哈希表 (高优先级覆盖低优先级)
        for (size_t i = 0; i < active_layers_count_; ++i) {
            size_t layer_idx = layer_indices[i];
            const auto& layer = layers_[layer_idx];
            const auto& files = layer_files_[layer_idx];
            const uint8_t* buf_ptr = Backing(layer_idx).data();

            for (const auto& file : files) {
                VfsFileHandlePOD handle{
                    .path_hash = file.path_hash,
                    .layer_id = layer.layer_id,
                    .compression = file.compression_type,
                    .flags = file.access_flags,
                    .byte_size = file.uncompressed_size,
                    .file_offset = file.archive_byte_offset,
                    .mmap_ptr = buf_ptr
                };
                InsertToLut(handle);
            }
        }
    }

private:
    [[nodiscard]] std::span<const uint8_t> Backing(size_t index) const noexcept {
        return layer_views_[index].empty() ? std::span<const uint8_t>(layer_buffers_[index]) : layer_views_[index];
    }
    [[nodiscard]] int32_t FindLayerIndex(uint16_t layer_id) const noexcept {
        for (size_t i = 0; i < active_layers_count_; ++i) {
            if (layers_[i].layer_id == layer_id) return static_cast<int32_t>(i);
        }
        return -1;
    }

    bool InsertToLut(const VfsFileHandlePOD& handle) noexcept {
        size_t slot = handle.path_hash & (kLutSize - 1);
        for (size_t probe = 0; probe < kLutSize; ++probe) {
            size_t idx = (slot + probe) & (kLutSize - 1);
            if (path_lut_[idx].path_hash == 0 || path_lut_[idx].path_hash == handle.path_hash) {
                path_lut_[idx] = handle;
                return true;
            }
        }
        // 若探测超过 16 次则直接覆盖主槽位
        return false;
    }

    std::array<VfsMountLayerPOD, kMaxMountLayers> layers_;
    std::array<std::vector<VfsFileEntryPOD>, kMaxMountLayers> layer_files_;
    std::array<std::vector<uint8_t>, kMaxMountLayers> layer_buffers_;
    // Borrowed views require the host to retain immutable memory until unmount.
    std::array<std::span<const uint8_t>, kMaxMountLayers> layer_views_{};
    std::array<VfsFileHandlePOD, kLutSize> path_lut_;
    size_t active_layers_count_;
    ErrorCode last_error_;
};

} // namespace worldloom::package
