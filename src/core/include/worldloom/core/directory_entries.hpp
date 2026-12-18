#pragma once

#include <filesystem>
#include <utility>

namespace worldloom::core {

namespace detail {

[[nodiscard]] bool VisitDirectoryEntryNamesRaw(
    const std::filesystem::path& directory,
    bool (*visitor)(void* context, const std::filesystem::path& name),
    void* context
) noexcept;

} // namespace detail

// 平台目录句柄只在调用期间拥有。visitor 借用一个文件名，返回 false 停止；
// 系统失败、分配失败或回调异常均返回 false，并关闭句柄。未承诺并发目录快照。
// 使用原生枚举，避免标准库遍历内部的非抛出路径在可恢复分配失败时终止进程。
template<class Visitor>
[[nodiscard]] bool VisitDirectoryEntryNames(const std::filesystem::path& directory, Visitor&& visitor) {
    struct State {
        Visitor& fn;
    };
    State state{visitor};
    auto trampoline = [](void* raw_ctx, const std::filesystem::path& name) noexcept -> bool {
        try {
            return static_cast<State*>(raw_ctx)->fn(name);
        } catch (...) {
            return false;
        }
    };
    return detail::VisitDirectoryEntryNamesRaw(directory, +trampoline, &state);
}

} // namespace worldloom::core
