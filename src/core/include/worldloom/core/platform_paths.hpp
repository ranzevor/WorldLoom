#pragma once

#include <worldloom/core/directory_entries.hpp>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace worldloom::core {

// 与本机文件 API 的窄路径编码对应；Windows 使用当前 ANSI/OEM 文件编码，
// POSIX 保留原始字节。拒绝 NUL、非法编码与不可表示/最佳匹配替换；
// 转换、容量或分配失败允许向调用边界传播，不能静默指向另一文件名。
[[nodiscard]] std::filesystem::path PlatformPath(std::string_view input);

// 与 path::operator/= 相同的词法组合政策，借用两个输入，拥有返回值。
// 通过复制和显式 prvalue 返回避开某些实现中 operator/ 的 noexcept 空路径。
[[nodiscard]] inline std::filesystem::path PlatformPathJoin(
    const std::filesystem::path& base, const std::filesystem::path& suffix
) {
    if (base.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos ||
        suffix.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) {
        throw std::invalid_argument("路径包含 NUL");
    }
    std::filesystem::path result(base);
    result /= suffix;
    return std::filesystem::path(result);
}

[[nodiscard]] std::string PlatformPathString(const std::filesystem::path& path);

#if defined(_WIN32)
namespace detail {
// 只解析已经规范为反斜线的本机路径；根本身必须先由文件 API 确认。
// UNC 根不能被拆成待创建的服务器或共享，扩展 UNC 标记不区分大小写。
[[nodiscard]] std::optional<std::size_t> DirectoryTreePrefixEnd(std::wstring_view path) noexcept;
} // namespace detail
#endif

// 创建缺失的父目录；已有目录不重复请求创建。只操作给定路径的前缀，
// 不删除或替换任何已有对象。系统/分配失败返回 false，已经创建的前缀保留。
[[nodiscard]] bool EnsureDirectoryTree(const std::filesystem::path& directory);

} // namespace worldloom::core
