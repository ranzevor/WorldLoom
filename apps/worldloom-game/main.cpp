#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

#include "../worldloom-runtime/game_server.hpp"

#include <atomic>
#include <array>
#include <streambuf>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <csignal>
#include <spawn.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using worldloom::apps::GameImage;
using worldloom::apps::GameOptions;
using worldloom::apps::GameServer;

std::atomic_flag requested{};

#ifdef _WIN32
std::atomic_flag finished{};

BOOL WINAPI Control(DWORD event) {
    switch (event) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
        requested.test_and_set();
        return TRUE;
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        // Windows can terminate the process as soon as this handler returns.
        // Keep only this console thread waiting while main saves and stops.
        requested.test_and_set();
        finished.wait(false);
        return TRUE;
    default:
        return FALSE;
    }
}

struct Console {
    const UINT code_page = GetConsoleOutputCP();
    Console() {
        if (!SetConsoleCtrlHandler(Control,TRUE)) throw std::runtime_error("无法注册退出处理程序");
        if (code_page) SetConsoleOutputCP(CP_UTF8);
    }
    ~Console() {
        if (code_page) SetConsoleOutputCP(code_page);
        finished.test_and_set();
        finished.notify_all();
        SetConsoleCtrlHandler(Control,FALSE);
    }
};

fs::path Root() {
    std::wstring path(512,L'\0');
    for (;;) {
        const DWORD size = GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
        if (!size) throw std::runtime_error("无法定位游戏目录");
        if (size < path.size()) return fs::path(path.substr(0,size)).parent_path();
        path.resize(path.size()*2);
    }
}

fs::path UserGames() {
    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA",nullptr,0);
    if (size) {
        std::wstring path(size,L'\0');
        const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA",path.data(),size);
        if (length && length < size) return fs::path(path.substr(0,length))/L"WorldLoom"/L"Games";
    }
    throw std::runtime_error("找不到用户数据目录，请用 --data-dir 指定存档位置");
}

std::string Utf8(const wchar_t* value) {
    const auto bytes = fs::path(value).u8string();
    return {reinterpret_cast<const char*>(bytes.data()),bytes.size()};
}

void OpenBrowser(const std::string& url) {
    const std::wstring address(url.begin(),url.end());
    const auto result = ShellExecuteW(nullptr,L"open",address.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result)<=32) std::cerr << "请在浏览器中打开 " << url << '\n';
}
#else
void Signal(int) noexcept {
    requested.test_and_set(std::memory_order_relaxed);
}

fs::path Root() {
    return fs::read_symlink("/proc/self/exe").parent_path();
}

fs::path UserGames() {
    if (const char* data = std::getenv("XDG_DATA_HOME"); data && fs::path(data).is_absolute())
        return fs::path(data)/"WorldLoom"/"Games";
    if (const char* home = std::getenv("HOME"); home && *home)
        return fs::path(home)/".local"/"share"/"WorldLoom"/"Games";
    throw std::runtime_error("找不到用户数据目录，请用 --data-dir 指定存档位置");
}

std::string Utf8(const char* value) { return value; }

void OpenBrowser(std::string url) {
    char command[] = "xdg-open";
    char* args[] = {command,url.data(),nullptr};
    pid_t child{};
    if (posix_spawnp(&child,command,nullptr,nullptr,args,environ)!=0) {
        std::cerr << "请在浏览器中打开 " << url << '\n';
        return;
    }
    // Some desktops keep the opener alive for the entire browser session.
    std::thread([child] {
        while (waitpid(child,nullptr,0)<0 && errno==EINTR) {}
    }).detach();
}
#endif

std::uint16_t Port(std::string_view value) {
    std::uint16_t port{};
    const auto end = value.data()+value.size();
    const auto result = std::from_chars(value.data(),end,port);
    if (result.ec!=std::errc{} || result.ptr!=end)
        throw std::invalid_argument("端口应为 0 到 65535 之间的整数");
    return port;
}

class CompanionInput final : public std::streambuf {
    const GameServer& game_;
    std::array<char,8192> buffer_{};
protected:
    int_type underflow() override {
        if (gptr() && gptr()<egptr()) return traits_type::to_int_type(*gptr());
        while (!requested.test() && !game_.QuitRequested()) {
#ifdef _WIN32
            const HANDLE source=GetStdHandle(STD_INPUT_HANDLE);
            if (!source || source==INVALID_HANDLE_VALUE) break;
            DWORD size=static_cast<DWORD>(buffer_.size());
            const auto kind=GetFileType(source);
            if (kind==FILE_TYPE_PIPE) {
                DWORD ready{};
                if (!PeekNamedPipe(source,nullptr,0,nullptr,&ready,nullptr)) break;
                if (!ready) {std::this_thread::sleep_for(25ms);continue;}
                if (ready<size) size=ready;
            } else if (kind==FILE_TYPE_CHAR && WaitForSingleObject(source,50)==WAIT_TIMEOUT) continue;
            DWORD n{};
            if (!ReadFile(source,buffer_.data(),size,&n,nullptr) || !n) break;
#else
            pollfd input{STDIN_FILENO,POLLIN,0};
            const auto ready=::poll(&input,1,50);
            if (!ready || (ready<0 && errno==EINTR)) continue;
            if (ready<0 || (input.revents & (POLLERR|POLLNVAL))) break;
            const auto n=::read(STDIN_FILENO,buffer_.data(),buffer_.size());
            if (n<0 && (errno==EINTR || errno==EAGAIN)) continue;
            if (n<=0) break;
#endif
            auto* begin=buffer_.data();
            setg(begin,begin,begin+n);
            return traits_type::to_int_type(*begin);
        }
        return traits_type::eof();
    }
public:
    explicit CompanionInput(const GameServer& server):game_(server) {}
};

int Run(int argc, fs::path::value_type** argv) {
    GameOptions options;
    bool browser = true;
    bool explicit_port = false;
    std::string companion;
    for (int i=1; i<argc; ++i) {
        const auto flag = Utf8(argv[i]);
        if (flag=="--help") {
            std::cout << "游戏启动选项\n"
                         "  --host ADDRESS     网页版监听地址，默认 127.0.0.1\n"
                         "  --port PORT        桌面版默认 0，网页版默认 8080，0 为自动分配\n"
                         "  --mcp-stdio NAME   为指定玩家开启队友 MCP，标准输入结束后保存并退出\n"
                         "  --no-browser       不自动打开浏览器\n"
                         "  --data-dir PATH    指定存档根目录\n"
                         "  --help             显示启动选项\n";
            return 0;
        }
        if (flag=="--no-browser") { browser=false; continue; }
        if (flag!="--host" && flag!="--port" && flag!="--data-dir" && flag!="--mcp-stdio")
            throw std::invalid_argument("未知启动选项，请使用 --help 查看用法");
        if (++i>=argc || !*argv[i] || Utf8(argv[i]).starts_with("--"))
            throw std::invalid_argument(flag+" 缺少参数");
        if (flag=="--mcp-stdio") {
            if (!companion.empty()) throw std::invalid_argument("一次只能指定一个标准输入输出玩家");
            companion=Utf8(argv[i]);
        } else if (flag=="--data-dir") options.saves = fs::path(argv[i]);
        else if (flag=="--host") options.bind = Utf8(argv[i]);
        else { options.port=Port(Utf8(argv[i])); explicit_port=true; }
    }

    const fs::path root = Root();
    GameImage image;
    std::string error;
    if (!GameImage::Read(root,image,error)) throw std::runtime_error(error);
    const bool desktop = image.Mode()=="desktop";
    if (!desktop && image.Mode()!="web") throw std::runtime_error("不支持的游戏启动方式");
    if (desktop && options.bind!="127.0.0.1") throw std::invalid_argument("桌面版仅支持本机连接");
    if (!desktop && !explicit_port) options.port=8080;
    options.client = root/"client";
    options.packages = root/"worlds";
    if (options.saves.empty()) options.saves = desktop ? UserGames() : root/"saves";

    auto server = std::make_unique<GameServer>(std::move(options));
    if (!server->Start(image,error)) throw std::runtime_error(error);
    const auto url = "http://127.0.0.1:"+std::to_string(server->BoundPort())+"/play/";
    (companion.empty()?std::cout:std::cerr) << "listening on " << url << std::endl;
    if (desktop && browser) OpenBrowser(url);
    if (!companion.empty()) {
        CompanionInput stream(*server);
        std::istream peer(&stream);
        if (!server->ServeCompanion(companion,peer,std::cout,std::cerr,error)) throw std::runtime_error(error);
    } else {
        while (!requested.test() && !server->QuitRequested()) std::this_thread::sleep_for(50ms);
    }
    // The HTTP worker that accepted quit still needs to deliver its response.
    if (server->QuitRequested()) std::this_thread::sleep_for(200ms);
    const bool saved = server->Save(error);
    server->Stop();
    if (!saved) throw std::runtime_error(error);
    return 0;
}
} // namespace

int main(int argc,[[maybe_unused]] char** argv) {
    try {
#ifdef _WIN32
        Console console;
        const auto release = [](LPWSTR* ptr){ LocalFree(reinterpret_cast<HLOCAL>(ptr)); };
        std::unique_ptr<LPWSTR,decltype(release)> args(CommandLineToArgvW(GetCommandLineW(),&argc),release);
        if (!args) throw std::runtime_error("无法读取启动参数");
        return Run(argc,args.get());
#else
        if (std::signal(SIGINT,Signal)==SIG_ERR || std::signal(SIGTERM,Signal)==SIG_ERR ||
            std::signal(SIGHUP,Signal)==SIG_ERR) throw std::runtime_error("无法注册退出处理程序");
        return Run(argc,argv);
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
