#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #pragma push_macro("STRICT")
    #include <windows.h>
    #pragma pop_macro("STRICT")
    #include <fcntl.h>
    #include <share.h>
    #include <sys/stat.h>
    #include <stdio.h>
    #include <io.h>
    #include <time.h>
#else
    #include <dirent.h>
    #include <fcntl.h>
    #include <sys/file.h>
    #include <sys/stat.h>
    #include <sys/types.h>
    #include <sys/time.h>
    #include <time.h>
    #include <unistd.h>
#endif

#include <worldloom/core/directory_entries.hpp>
#include <worldloom/core/file_persistence.hpp>

#include <cerrno>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>

namespace worldloom::core {

std::filesystem::path PlatformPath(std::string_view input) {
    if (input.find('\0') != std::string_view::npos) throw std::invalid_argument("路径包含 NUL");
#if defined(_WIN32)
    if (input.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) throw std::length_error("路径转换长度超限");
    const auto code_page = ::AreFileApisANSI() ? ::GetACP() : ::GetOEMCP();
    const int length = input.empty() ? 0 : ::MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), nullptr, 0);
    if (!input.empty() && length == 0) throw std::system_error(static_cast<int>(::GetLastError()), std::system_category());
    std::wstring native(static_cast<std::size_t>(length), L'\0');
    if (length != 0 && ::MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), native.data(), length) != length) {
        throw std::system_error(static_cast<int>(::GetLastError()), std::system_category());
    }
    return std::filesystem::path(static_cast<const std::wstring&>(native));
#else
    return std::filesystem::path(std::string(input));
#endif
}

std::string PlatformPathString(const std::filesystem::path& path) {
    if (path.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) throw std::invalid_argument("路径包含 NUL");
#if defined(_WIN32)
    const auto& native = path.native();
    if (native.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) throw std::length_error("路径转换长度超限");
    for (std::size_t i = 0; i < native.size(); ++i) {
        const auto unit = static_cast<unsigned>(native[i]);
        if (unit >= 0xD800 && unit <= 0xDBFF) {
            if (++i == native.size() || native[i] < 0xDC00 || native[i] > 0xDFFF) {
                throw std::system_error(ERROR_NO_UNICODE_TRANSLATION, std::system_category());
            }
        } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
            throw std::system_error(ERROR_NO_UNICODE_TRANSLATION, std::system_category());
        }
    }
    const auto code_page = ::AreFileApisANSI() ? ::GetACP() : ::GetOEMCP();
    const bool unicode_page = code_page == CP_UTF8 || code_page == 54936;
    const auto flags = unicode_page ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS;
    BOOL substituted = FALSE;
    auto* substitution = unicode_page ? nullptr : &substituted;
    const int length = native.empty() ? 0 : ::WideCharToMultiByte(code_page, flags, native.data(), static_cast<int>(native.size()), nullptr, 0, nullptr, substitution);
    if (!native.empty() && length == 0) throw std::system_error(static_cast<int>(::GetLastError()), std::system_category());
    if (substituted) throw std::system_error(ERROR_NO_UNICODE_TRANSLATION, std::system_category());
    std::string output(static_cast<std::size_t>(length), '\0');
    if (length != 0 && ::WideCharToMultiByte(code_page, flags, native.data(), static_cast<int>(native.size()), output.data(), length, nullptr, substitution) != length) {
        throw std::system_error(static_cast<int>(::GetLastError()), std::system_category());
    }
    if (substituted) throw std::system_error(ERROR_NO_UNICODE_TRANSLATION, std::system_category());
    return std::string(output);
#else
    return path.native();
#endif
}

#if defined(_WIN32)
namespace detail {
std::optional<std::size_t> DirectoryTreePrefixEnd(std::wstring_view path) noexcept {
    if (path.empty()) return std::nullopt;
    const bool extended = path.starts_with(L"\\\\?\\");
    const bool extended_unc = extended && path.size() >= 8 &&
        (path[4] == L'U' || path[4] == L'u') && (path[5] == L'N' || path[5] == L'n') &&
        (path[6] == L'C' || path[6] == L'c') && path[7] == L'\\';
    if (extended && !extended_unc) {
        const auto root_end = path.find(L'\\', 4);
        if (root_end == std::wstring_view::npos || root_end == 4) return std::nullopt;
        return root_end + 1;
    }
    if (extended_unc || path.starts_with(L"\\\\")) {
        const auto server = extended_unc ? 8u : 2u;
        const auto server_end = path.find(L'\\', server);
        if (server_end == std::wstring_view::npos || server_end == server) return std::nullopt;
        const auto share_end = path.find(L'\\', server_end + 1);
        if (server_end + 1 == path.size() || share_end == server_end + 1) return std::nullopt;
        return share_end == std::wstring_view::npos ? path.size() : share_end + 1;
    }
    if (path.size() >= 2 && path[1] == L':') return path.size() >= 3 && path[2] == L'\\' ? 3 : 2;
    return path[0] == L'\\' ? 1 : 0;
}
} // namespace detail
#endif

bool EnsureDirectoryTree(const std::filesystem::path& directory) {
    try {
        if (directory.empty() || directory.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) return false;
#if defined(_WIN32)
        std::wstring buffer(directory.native());
        if (buffer.empty() || buffer.find(L'\0') != std::wstring::npos) return false;
        for (auto& character : buffer) if (character == L'/') character = L'\\';
        const auto begin = detail::DirectoryTreePrefixEnd(buffer);
        if (!begin) return false;
        for (std::size_t index = *begin; index <= buffer.size(); ++index) {
            if (index != buffer.size() && buffer[index] != L'\\') continue;
            if (index == 0) continue;
            const wchar_t saved = buffer[index];
            buffer[index] = 0;
            const auto attributes = ::GetFileAttributesW(buffer.c_str());
            bool available = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                available = ::CreateDirectoryW(buffer.c_str(), nullptr) != FALSE;
                if (!available && ::GetLastError() == ERROR_ALREADY_EXISTS) {
                    const auto appeared = ::GetFileAttributesW(buffer.c_str());
                    available = appeared != INVALID_FILE_ATTRIBUTES && (appeared & FILE_ATTRIBUTE_DIRECTORY) != 0;
                }
            }
            buffer[index] = saved;
            if (!available) return false;
        }
        return true;
#else
        std::error_code error;
        const bool created = std::filesystem::create_directories(directory, error);
        return !error && (created || std::filesystem::is_directory(directory, error)) && !error;
#endif
    } catch (...) { return false; }
}

namespace detail {

bool VisitDirectoryEntryNamesRaw(
    const std::filesystem::path& directory,
    bool (*visitor)(void* context, const std::filesystem::path& name),
    void* context
) noexcept {
    try {
        if (visitor == nullptr || directory.empty() ||
            directory.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos) {
            return false;
        }
#if defined(_WIN32)
        WIN32_FIND_DATAW data{};
        std::wstring pattern(directory.native());
        if (pattern.back() != L'\\' && pattern.back() != L'/') pattern.push_back(L'\\');
        pattern.append(L"*");
        const auto handle = ::FindFirstFileW(pattern.c_str(), &data);
        if (handle == INVALID_HANDLE_VALUE) return ::GetLastError() == ERROR_FILE_NOT_FOUND;
        struct Scope {
            HANDLE handle;
            ~Scope() noexcept { if (handle != INVALID_HANDLE_VALUE) (void)::FindClose(handle); }
        } scope{handle};
        for (;;) {
            const auto* name = data.cFileName;
            if (!(name[0] == L'.' && (name[1] == 0 || (name[1] == L'.' && name[2] == 0))) &&
                !visitor(context, std::filesystem::path(name))) return false;
            if (!::FindNextFileW(handle, &data)) {
                const auto error = ::GetLastError();
                const bool closed = ::FindClose(handle) != FALSE;
                scope.handle = INVALID_HANDLE_VALUE;
                return error == ERROR_NO_MORE_FILES && closed;
            }
        }
#else
        DIR* handle = ::opendir(directory.c_str());
        if (handle == nullptr) return false;
        struct Scope {
            DIR* handle;
            ~Scope() noexcept { if (handle != nullptr) (void)::closedir(handle); }
        } scope{handle};
        for (;;) {
            errno = 0;
            const auto* entry = ::readdir(handle);
            if (entry == nullptr) {
                const bool complete = errno == 0;
                const bool closed = ::closedir(handle) == 0;
                scope.handle = nullptr;
                return complete && closed;
            }
            const auto* name = entry->d_name;
            if (!(name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0))) &&
                !visitor(context, std::filesystem::path(name))) return false;
        }
#endif
    } catch (...) {
        return false;
    }
}

} // namespace detail

bool SyncFileDescriptor(int fd) noexcept {
    if (fd < 0) return false;
#if defined(_WIN32)
    const auto native = ::_get_osfhandle(fd);
    if (native == -1 || native == -2) return false;
    return ::FlushFileBuffers(reinterpret_cast<HANDLE>(native)) != FALSE;
#else
    int result;
    do {
#if defined(__APPLE__)
        result = ::fsync(fd);
#else
        result = ::fdatasync(fd);
#endif
    } while (result < 0 && errno == EINTR);
    return result == 0;
#endif
}

bool SyncDirectory(const std::string& path) noexcept {
    try {
        const std::string effective_path = path.empty() ? "." : path;
#if defined(_WIN32)
        const std::filesystem::path directory = worldloom::core::PlatformPath(effective_path);
        const DWORD attributes = ::GetFileAttributesW(directory.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) return false;
        HANDLE handle = ::CreateFileW(
            directory.c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        const bool flushed = ::FlushFileBuffers(handle) != FALSE;
        const bool closed = ::CloseHandle(handle) != FALSE;
        return flushed && closed;
#else
        const std::filesystem::path directory = worldloom::core::PlatformPath(effective_path);
        const int fd = ::open(directory.c_str(), O_RDONLY);
        if (fd < 0) return false;
        int result;
        do {
            result = ::fsync(fd);
        } while (result < 0 && errno == EINTR);
        const bool ok = result == 0;
        ::close(fd);
        return ok;
#endif
    } catch (...) {
        return false;
    }
}

namespace lock_detail {

Registry& GetRegistry() {
    static Registry registry;
    return registry;
}

} // namespace lock_detail

bool AcquireExclusiveLock(const std::string& lock_path) noexcept {
    if (lock_path.empty()) return false;
    try {
        auto& registry = lock_detail::GetRegistry();
        std::lock_guard<std::mutex> guard(registry.mutex);
        if (registry.owned.contains(lock_path)) return false;
#if defined(_WIN32)
        const std::filesystem::path native_path = worldloom::core::PlatformPath(lock_path);
        HANDLE handle = ::CreateFileW(native_path.c_str(), GENERIC_WRITE, 0, nullptr,
                                      OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        FILETIME now{};
        ULARGE_INTEGER ticks{};
        ::GetSystemTimeAsFileTime(&now);
        ticks.LowPart = now.dwLowDateTime;
        ticks.HighPart = now.dwHighDateTime;
        const std::uint64_t pid = ::GetCurrentProcessId();
        std::uint8_t bytes[24]{};
        for (int i = 0; i < 8; ++i) {
            bytes[i] = static_cast<std::uint8_t>((pid >> (8 * i)) & 0xff);
            bytes[8 + i] = static_cast<std::uint8_t>((ticks.QuadPart >> (8 * i)) & 0xff);
        }
        bytes[16] = 'L'; bytes[17] = 'K'; bytes[18] = '1'; bytes[19] = '3';
        DWORD written = 0;
        const bool valid = ::SetFilePointer(handle, 0, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
                           ::SetEndOfFile(handle) != FALSE &&
                           ::WriteFile(handle, bytes, sizeof(bytes), &written, nullptr) != FALSE &&
                           written == sizeof(bytes) && ::FlushFileBuffers(handle) != FALSE;
        if (!valid) {
            ::CloseHandle(handle);
            return false;
        }
        try {
            registry.owned.emplace(lock_path, reinterpret_cast<lock_detail::NativeHandle>(handle));
        } catch (...) {
            ::CloseHandle(handle);
            return false;
        }
#else
        const int fd = ::open(lock_path.c_str(), O_CREAT | O_RDWR, 0644);
        if (fd < 0) return false;
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0) { ::close(fd); return false; }
        const std::uint64_t pid = static_cast<std::uint64_t>(::getpid());
        struct timespec now{};
        if (::clock_gettime(CLOCK_REALTIME, &now) != 0) now = {};
        const std::uint64_t ticks = static_cast<std::uint64_t>(now.tv_sec) * 1000000000ULL +
                                    static_cast<std::uint64_t>(now.tv_nsec);
        std::uint8_t bytes[24]{};
        for (int i = 0; i < 8; ++i) {
            bytes[i] = static_cast<std::uint8_t>((pid >> (8 * i)) & 0xff);
            bytes[8 + i] = static_cast<std::uint8_t>((ticks >> (8 * i)) & 0xff);
        }
        bytes[16] = 'L'; bytes[17] = 'K'; bytes[18] = '1'; bytes[19] = '3';
        std::size_t total = 0;
        bool valid = ::ftruncate(fd, 0) == 0;
        while (valid && total < sizeof(bytes)) {
            const ssize_t written = ::write(fd, bytes + total, sizeof(bytes) - total);
            if (written <= 0) { valid = false; break; }
            total += static_cast<std::size_t>(written);
        }
        valid = valid && ::fsync(fd) == 0;
        if (!valid) { ::close(fd); return false; }
        try {
            registry.owned.emplace(lock_path, static_cast<lock_detail::NativeHandle>(fd));
        } catch (...) {
            ::close(fd);
            return false;
        }
#endif
        return true;
    } catch (...) {
        return false;
    }
}

bool ReleaseExclusiveLock(const std::string& lock_path) noexcept {
    try {
        auto& registry = lock_detail::GetRegistry();
        std::lock_guard<std::mutex> guard(registry.mutex);
        const auto it = registry.owned.find(lock_path);
        if (it == registry.owned.end()) return true;
#if defined(_WIN32)
        const bool ok = ::CloseHandle(reinterpret_cast<HANDLE>(it->second)) != FALSE;
#else
        const bool ok = ::close(static_cast<int>(it->second)) == 0;
#endif
        registry.owned.erase(it);
        return ok;
    } catch (...) {
        return false;
    }
}

bool AtomicReplaceFile(
    const std::string& temporary_path, const std::string& destination_path
) noexcept {
    try {
#if defined(_WIN32)
        const std::filesystem::path temporary = worldloom::core::PlatformPath(temporary_path);
        const std::filesystem::path destination = worldloom::core::PlatformPath(destination_path);
        return ::MoveFileExW(temporary.c_str(), destination.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
#else
        std::error_code error;
        std::filesystem::rename(temporary_path, destination_path, error);
        return !error;
#endif
    } catch (...) {
        return false;
    }
}

bool SyncFileSync(
    const std::string& path, std::string* error_message
) noexcept {
    try {
#if defined(_WIN32)
        const std::filesystem::path native_path = worldloom::core::PlatformPath(path);
        int fd = -1;
        if (::_wsopen_s(&fd, native_path.c_str(), _O_WRONLY, _SH_DENYNO, _S_IREAD | _S_IWRITE) != 0) {
            fd = -1;
        }
#else
        const int fd = ::open(path.c_str(), O_WRONLY);
#endif
        if (fd < 0) {
            file_detail::SetSyncError(error_message, "无法打开临时文件进行 fsync");
            return false;
        }
        const bool ok = SyncFileDescriptor(fd);
#if defined(_WIN32)
        ::_close(fd);
#else
        ::close(fd);
#endif
        if (!ok) file_detail::SetSyncError(error_message, "临时文件 fsync 失败");
        return ok;
    } catch (...) {
        file_detail::SetSyncError(error_message, "无法打开临时文件进行 fsync");
        return false;
    }
}

bool FlushPersistenceFile(
    const std::string& path, const PersistenceFlushCallback& callback
) noexcept {
    try {
        std::string error = std::string(0, '\0');
        return callback ? callback(&error) : SyncFileSync(path, &error);
    } catch (...) {
        return false;
    }
}

bool SyncPersistenceDirectory(
    const std::string& destination_path, const PersistenceDirectorySyncCallback& callback
) noexcept {
    try {
        const auto parent = worldloom::core::PlatformPathString(worldloom::core::PlatformPath(destination_path).parent_path());
        std::string error = std::string(0, '\0');
        return callback ? callback(parent, &error) : SyncDirectory(parent);
    } catch (...) {
        return false;
    }
}

} // namespace worldloom::core
