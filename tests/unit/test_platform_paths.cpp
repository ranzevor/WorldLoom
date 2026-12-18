// 原生路径和目录边界：实际文件、编码拒绝、回调清理及逐分配点失败。
#include <worldloom/core/platform_paths.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <exception>
#include <limits>
#include <new>
#include <vector>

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
thread_local bool armed = false;
thread_local std::size_t remaining = 0, allocations = 0;
unsigned checks = 0, failures = 0;
const char* stage = "setup";
std::size_t injection = 0;
void Check(bool valid, const char* message) {
    ++checks;
    if (!valid) { ++failures; std::fprintf(stderr, "FAIL %s\n", message); }
}
template<class Call>
void AllocationScan(Call&& call, const char* name) {
    stage = name;
    armed = true; remaining = std::numeric_limits<std::size_t>::max(); allocations = 0;
    const bool measured = call();
    armed = false;
    Check(measured, name);
    const auto count = allocations;
    for (std::size_t offset = 0; offset < count; ++offset) {
        injection = offset;
        armed = true; remaining = offset;
        bool success = false;
        try { success = call(); } catch (const std::bad_alloc&) {}
        armed = false;
        Check(!success, "分配失败不能报告完成");
    }
    Check(call(), "失败后可重试原生边界");
    std::printf("allocations %s=%zu\n", name, count);
}
}
void* operator new(std::size_t bytes) {
    if (armed) {
        ++allocations;
        if (remaining == 0) { armed = false; throw std::bad_alloc(); }
        --remaining;
    }
    if (auto* result = std::malloc(bytes == 0 ? 1 : bytes)) return result;
    throw std::bad_alloc();
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
#if defined(__GNUC__) && !defined(__clang__)
#define WORLDLOOM_NOINLINE __attribute__((noinline))
#else
#define WORLDLOOM_NOINLINE
#endif
WORLDLOOM_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
#undef WORLDLOOM_NOINLINE

int main() {
    using namespace worldloom::core;
    namespace fs = std::filesystem;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s offset=%zu\n", stage, injection);
        std::_Exit(86);
    });
    try {
        const auto relative = fs::path("platform-paths-") += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto root = fs::absolute(relative);
        Check(EnsureDirectoryTree(root / "one" / "two"), "创建实际绝对多级目录");
        Check(EnsureDirectoryTree(relative / "relative" / ".." / "leaf"), "相对路径和父路径分量");
        Check(EnsureDirectoryTree(root / "one" / "two" / ""), "已有目录及尾分隔符幂等");
        Check(!EnsureDirectoryTree(fs::path("")), "空目录不能被报告为创建成功");
        std::ofstream(root / "blocked") << "existing-file";
        Check(!EnsureDirectoryTree(root / "blocked" / "child") && fs::is_regular_file(root / "blocked"), "文件阻挡不能被替换");
        Check(!EnsureDirectoryTree(root / "blocked"), "已有文件不是目录");
        std::ifstream input(root / "blocked"); std::string payload; input >> payload; input.close();
        Check(payload == "existing-file", "失败保护原文件内容");
        const auto narrow = PlatformPathString(root / "one" / "two");
        Check(PlatformPath(narrow) == root / "one" / "two", "本机编码路径往返");
        bool rejected = false;
        try { (void)PlatformPath(std::string_view("valid\0suffix", 12)); } catch (const std::invalid_argument&) { rejected = true; }
        Check(rejected, "窄路径拒绝嵌入 NUL");
        auto native_nul = root.native(); native_nul.push_back(0); native_nul.append(root.native());
        const fs::path embedded_nul(native_nul);
        rejected = false;
        try { (void)PlatformPathString(embedded_nul); } catch (const std::invalid_argument&) { rejected = true; }
        Check(rejected && !EnsureDirectoryTree(embedded_nul), "本机路径拒绝 NUL，不能截断为合法前缀");

        const auto listing = root / "listing";
        Check(EnsureDirectoryTree(listing), "准备目录枚举");
        std::ofstream(listing / "first.bin") << "first";
        std::ofstream(listing / "second.bin") << "second";
        Check(EnsureDirectoryTree(listing / "folder"), "枚举包含真实子目录");
        std::vector<fs::path> names;
        Check(VisitDirectoryEntryNames(listing, [&](const fs::path& name) { names.push_back(name); return true; }), "枚举实际文件名");
        std::sort(names.begin(), names.end());
        Check(names == std::vector<fs::path>{"first.bin", "folder", "second.bin"}, "排除点目录并返回全部三项");
        unsigned visited = 0;
        Check(!VisitDirectoryEntryNames(listing, [&](const fs::path&) { ++visited; return false; }) && visited == 1, "回调拒绝停止枚举");
        Check(!VisitDirectoryEntryNames(listing, [](const fs::path&) -> bool { throw std::runtime_error("visitor"); }), "回调异常关闭句柄");
        Check(!VisitDirectoryEntryNames(root / "blocked", [](const fs::path&) { return true; }), "文件不能冒充空目录");
        Check(!VisitDirectoryEntryNames(root / "absent", [](const fs::path&) { return true; }), "缺失目录不能冒充空目录");
        Check(!VisitDirectoryEntryNames(fs::path(""), [](const fs::path&) { return true; }) &&
              !VisitDirectoryEntryNames(embedded_nul, [](const fs::path&) { return true; }), "枚举拒绝空路径及 NUL 截断");
        Check(VisitDirectoryEntryNames(root / "one" / "two", [](const fs::path&) { return true; }), "真实空目录可枚举");

#if defined(_WIN32)
        const auto unicode = root / fs::path(L"灯塔-听泉-\U0001F9ED") / L"深层";
        Check(EnsureDirectoryTree(unicode) && fs::is_directory(unicode), "原生宽路径创建中文及非 BMP 目录");
        std::ofstream(unicode / L"观测.bin") << "unicode";
        unsigned unicode_names = 0;
        Check(VisitDirectoryEntryNames(unicode, [&](const fs::path& name) {
            ++unicode_names; return name == fs::path(L"观测.bin");
        }) && unicode_names == 1, "宽路径枚举保留中文文件名");
        const auto extended = fs::path(std::wstring(L"\\\\?\\") + root.native()) / L"extended" / L"leaf";
        Check(EnsureDirectoryTree(extended) && fs::is_directory(extended), "扩展绝对盘符路径");
        const auto root_relative = root.relative_path() / L"root-relative";
        Check(EnsureDirectoryTree(fs::path(L"\\") / root_relative) && fs::is_directory(root / "root-relative"), "当前盘根路径");
        const auto drive_relative = fs::path(root.root_name().native() + relative.native()) / L"drive-relative";
        Check(EnsureDirectoryTree(drive_relative) && fs::is_directory(root / "drive-relative"), "当前盘相对路径");
        // U+10FFFF 在 ANSI/OEM 的传统页不可表示；转换不能静默变成 '?'。
        const auto code_page = ::AreFileApisANSI() ? ::GetACP() : ::GetOEMCP();
        if (code_page != CP_UTF8 && code_page != 54936) {
            rejected = false;
            try { (void)PlatformPathString(fs::path(L"\U0010FFFF")); } catch (const std::system_error&) { rejected = true; }
            Check(rejected, "不可表示路径拒绝有损替换");
        }
        rejected = false;
        try { (void)PlatformPathString(fs::path(std::wstring(1, wchar_t{0xD800}))); } catch (const std::system_error&) { rejected = true; }
        Check(rejected, "孤立代理项不能变成另一文件名");
        for (unsigned byte = 0; byte < 256; ++byte) {
            if (!::IsDBCSLeadByteEx(code_page, static_cast<BYTE>(byte))) continue;
            rejected = false;
            const char invalid[] = {static_cast<char>(byte)};
            try { (void)PlatformPath(std::string_view(invalid, 1)); } catch (const std::system_error&) { rejected = true; }
            Check(rejected, "不完整多字节编码拒绝替换");
            break;
        }
        Check(detail::DirectoryTreePrefixEnd(L"\\\\?\\uNc\\s\\a\\tail") == 12 &&
              detail::DirectoryTreePrefixEnd(L"\\\\?\\UNC\\s\\a") == 11 &&
              detail::DirectoryTreePrefixEnd(L"\\\\s\\a\\tail") == 6, "UNC 和混合大小写扩展根不可拆成创建前缀");
        Check(!detail::DirectoryTreePrefixEnd(L"\\\\?\\UNC\\s\\\\a") &&
              !detail::DirectoryTreePrefixEnd(L"\\\\server") &&
              !detail::DirectoryTreePrefixEnd(L"\\\\?\\"), "无共享或空根拒绝创建");
        DWORD before = 0, after = 0;
        Check(::GetProcessHandleCount(::GetCurrentProcess(), &before) != FALSE, "读取原生句柄基线");
#else
        const std::string raw("name-\xFF", 6);
        Check(PlatformPathString(PlatformPath(raw)) == raw, "POSIX 保留非 UTF8 原始字节");
#endif
        const auto exact = root / "one" / "two";
        const auto suffix = fs::path("one") / "two";
        Check(PlatformPathJoin(root, suffix) == exact, "路径组合保留相对后缀");
        Check(PlatformPathJoin(root, exact) == exact, "绝对后缀按标准词法替换根");
        rejected = false;
        try { (void)PlatformPathJoin(root, embedded_nul); } catch (const std::invalid_argument&) { rejected = true; }
        Check(rejected, "路径组合拒绝 NUL 截断");
        AllocationScan([&] { return PlatformPathJoin(root, suffix) == exact; }, "native-path-join");
        AllocationScan([&] { return PlatformPath(narrow) == exact; }, "narrow-to-native");
        AllocationScan([&] { return PlatformPathString(exact) == narrow; }, "native-to-narrow");
        AllocationScan([&] { return EnsureDirectoryTree(exact); }, "directory-create");
        AllocationScan([&] {
            unsigned count = 0;
            return VisitDirectoryEntryNames(listing, [&](const fs::path&) { ++count; return true; }) && count == 3;
        }, "directory-visit");
#if defined(_WIN32)
        Check(::GetProcessHandleCount(::GetCurrentProcess(), &after) != FALSE && after == before, "枚举失败和异常后无句柄增加");
#endif
    } catch (const std::exception& error) {
        armed = false; Check(false, error.what());
    }
    std::printf("checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
