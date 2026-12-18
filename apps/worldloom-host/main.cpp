#include <charconv>
#include "host_app.hpp"
#include "creation_roles.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <thread>

#include <array>
#include <random>
#include <map>
#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {
class PrivateFile {
#ifdef _WIN32
    HANDLE file_=INVALID_HANDLE_VALUE;
    std::filesystem::path path_;
    BY_HANDLE_FILE_INFORMATION identity_{};
    bool created_=false;
#else
    int file_=-1;
    std::filesystem::path path_;
#endif
public:
    PrivateFile()=default;
    PrivateFile(const PrivateFile&)=delete;
    PrivateFile& operator=(const PrivateFile&)=delete;
    bool Create(const std::filesystem::path& path,const std::string& contents) {
#ifdef _WIN32
        PSECURITY_DESCRIPTOR acl=nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:P(A;;FA;;;OW)",SDDL_REVISION_1,&acl,nullptr)) return false;
        SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES),acl,FALSE};
        path_=path;
        file_=CreateFileW(path.c_str(),GENERIC_WRITE|DELETE,FILE_SHARE_READ,
                          &security,CREATE_NEW,FILE_ATTRIBUTE_TEMPORARY,nullptr);
        LocalFree(acl);
        if (file_==INVALID_HANDLE_VALUE) return false;
        DWORD written{};
        created_=GetFileInformationByHandle(file_,&identity_) &&
            WriteFile(file_,contents.data(),static_cast<DWORD>(contents.size()),&written,nullptr) &&
            written==contents.size() && FlushFileBuffers(file_);
        if (!created_) {
            FILE_DISPOSITION_INFO disposition{TRUE};
            SetFileInformationByHandle(file_,FileDispositionInfo,&disposition,sizeof(disposition));
        }
        CloseHandle(file_);
        file_=INVALID_HANDLE_VALUE;
        return created_;
#else
        path_=path;
        file_=::open(path.c_str(),O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC,0600);
        return file_>=0 && ::write(file_,contents.data(),contents.size())==static_cast<ssize_t>(contents.size());
#endif
    }
    ~PrivateFile() {
#ifdef _WIN32
        if (!created_) return;
        HANDLE current=CreateFileW(path_.c_str(),DELETE|FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_DELETE,
            nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if (current==INVALID_HANDLE_VALUE) return;
        BY_HANDLE_FILE_INFORMATION info{};
        if (GetFileInformationByHandle(current,&info) &&
            info.dwVolumeSerialNumber==identity_.dwVolumeSerialNumber &&
            info.nFileIndexHigh==identity_.nFileIndexHigh && info.nFileIndexLow==identity_.nFileIndexLow) {
            FILE_DISPOSITION_INFO disposition{TRUE};
            SetFileInformationByHandle(current,FileDispositionInfo,&disposition,sizeof(disposition));
        }
        CloseHandle(current);
#else
        if (file_<0) return;
        struct stat a{},b{};
        if (!::fstat(file_,&a) && !::lstat(path_.c_str(),&b) && a.st_dev==b.st_dev && a.st_ino==b.st_ino)
            ::unlink(path_.c_str());
        ::close(file_);
#endif
    }
};

std::string TicketFilename() {
    std::random_device random;
    std::string name="worldloom-author-";
    for (unsigned i=0;i<24;++i) name+="0123456789abcdef"[random()%16];
    return name+".json";
}


std::atomic<bool> g_stop_requested{false};

void OnSignal(int) {
    g_stop_requested.store(true);
}

void PrintUsage() {
    std::cout
        << "WorldLoom Platform Host (worldloom_host)\n"
        << "Domain-neutral world creation, evolution, branching, perspective, and MCP daemon.\n\n"
        << "Options:\n"
        << "  --help, -h                  Show this help message and exit\n"
        << "  --host <addr>               HTTP/WS bind address (default: 127.0.0.1)\n"
        << "  --port <port>               HTTP/WS port, 0 for ephemeral (default: 18090)\n"
        << "  --authority <id>            Default service authority ID (default: worldloom.local)\n"
        << "  --studio-root <dir>         Static directory for WorldLoom Studio web assets\n"
        << "  --game-runtime <file>       Player binary for exported desktop games\n"
        << "  --alternate-game-runtime <file>  Player binary for the other operating system\n"
        << "  --web-runtime <file>        Also ship a server binary built for another OS\n"
        << "  --client-root <dir>         Static directory for generic manifest-driven Web client (/play)\n"
        << "  --extensions-dir <dir>      Installed native extension releases\n"
        << "  --packages-dir <dir>        Directory scanned by WorldPackageLoader for pure-data world packages\n"
        << "  --auto-instantiate-packages  Instantiate installed world packages at startup\n"
        << "  --data-dir <dir>            Workspace and persistent world storage\n"
        << "  --bootstrap-token-file <f>  Create a private author credential file\n"
        << "  --role-token-file <role> <f> Create one private file for agent, reviewer or observer\n"
        << "  --stdio-mcp                 Serve the authoring MCP transport over stdio\n"
        << "  --creation-role <id>        Bind stdio to one creation role (default: credential role)\n"
        << "  --auth-stdin                Read the stdio principal credential from the first line\n"
        << "  --task-workers <count>      Concurrent background programs (default: half the logical CPUs)\n"
        << "  --manual-world-clock        Advance worlds only through explicit steps\n"
        << "  --once-check                Run one health check and exit cleanly\n";
}

std::filesystem::path DetectDefaultDir(const char* argv0, std::initializer_list<std::filesystem::path> rel_candidates) {
    const auto cwd = std::filesystem::current_path();
    const auto bin_dir = std::filesystem::path(argv0 ? argv0 : "").parent_path();
    std::error_code ec;
    for (const auto& rel : rel_candidates) {
        const auto c1 = cwd / rel;
        if (std::filesystem::is_directory(c1, ec)) return std::filesystem::weakly_canonical(c1, ec);
        if (!bin_dir.empty()) {
            const auto c2 = bin_dir / rel;
            if (std::filesystem::is_directory(c2, ec)) return std::filesystem::weakly_canonical(c2, ec);
        }
    }
    return {};
}

} // namespace

int main(int argc, char** argv) {
    worldloom::apps::WorldLoomHostConfig cfg;
    const char* argv0 = argc > 0 ? argv[0] : nullptr;
    cfg.studio_root = DetectDefaultDir(argv0, {
        std::filesystem::path("apps") / "worldloom-host" / "studio",
        std::filesystem::path("studio"),
        std::filesystem::path("..") / "share" / "WorldLoom" / "studio",
    });
    cfg.client_root = DetectDefaultDir(argv0, {
        std::filesystem::path("apps") / "worldloom-client",
        std::filesystem::path("..") / "share" / "WorldLoom" / "client",
    });
    cfg.extensions_dir = worldloom::package::native::DefaultRoot();
    cfg.packages_dir = DetectDefaultDir(argv0, {
        std::filesystem::path("worlds"),
        std::filesystem::path("..") / "share" / "WorldLoom" / "worlds",
    });

    const auto bin = std::filesystem::absolute(std::filesystem::path(argv0 ? argv0 : "worldloom_host")).parent_path();
#ifdef _WIN32
    cfg.game_runtime = bin / "worldloom_game.exe";
#else
    cfg.game_runtime = bin / "worldloom_game";
#endif
    std::map<std::string,std::filesystem::path> outputs;
    bool from_input=false;
    bool stdio_mcp = false;
    bool once_check = false;
    std::optional<std::string> stdio_auth_token{};

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next_val = [&](std::string& out) -> bool {
            if (i + 1 >= argc) return false;
            out = argv[++i];
            return true;
        };
        std::string val;
        if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return 0;
        } else if (arg == "--host" && next_val(val)) {
            cfg.bind_host = val;
        } else if (arg=="--task-workers" && next_val(val)) {
            const auto end=val.data()+val.size();
            const auto number=std::from_chars(val.data(),end,cfg.task_workers);
            if (number.ec!=std::errc{} || number.ptr!=end || !cfg.task_workers) {
                std::cerr<<"--task-workers requires a positive integer\n";
                return 2;
            }
        } else if (arg == "--manual-world-clock") {
            cfg.manual_world_clock = true;
        } else if (arg == "--port" && next_val(val)) {
            cfg.port = static_cast<std::uint16_t>(std::atoi(val.c_str()));
        } else if (arg == "--authority" && next_val(val)) {
            cfg.authority = val;
        } else if (arg == "--studio-root" && next_val(val)) {
            cfg.studio_root = val;
        } else if (arg == "--client-root" && next_val(val)) {
            cfg.client_root = val;
        } else if (arg == "--game-runtime" && next_val(val)) {
            cfg.game_runtime = val;
        } else if (arg == "--alternate-game-runtime" && next_val(val)) {
            cfg.alternate_game_runtime = val;
        } else if (arg == "--web-runtime" && next_val(val)) {
            cfg.web_runtime = val;
        } else if (arg == "--extensions-dir" && next_val(val)) {
            cfg.extensions_dir = val;
        } else if (arg == "--packages-dir" && next_val(val)) {
            cfg.packages_dir = val;
        } else if (arg == "--auto-instantiate-packages") {
            cfg.auto_instantiate_packages = true;
        } else if (arg == "--data-dir" && next_val(val)) {
            cfg.data_dir = val;
        } else if (arg == "--bootstrap-token-file" && next_val(val)) {
            if (!outputs.emplace("author",val).second) return 2;
        } else if (arg=="--role-token-file" && next_val(val)) {
            std::string file;
            if ((val!="agent" && val!="reviewer" && val!="observer") ||
                !next_val(file) || !outputs.emplace(val,file).second) return 2;
        } else if (arg == "--stdio-mcp") {
            stdio_mcp = true;
        } else if (arg == "--creation-role" && next_val(val)) {
            cfg.stdio_creation_role=val;
            if (!worldloom::apps::creation::Find(val)) {
                std::cerr<<"Unknown creation role. Choose one of";
                for (const auto& role:worldloom::apps::creation::Roles()) std::cerr<<" "<<role.id;
                std::cerr<<"\n";
                return 2;
            }
        } else if (arg=="--auth-stdin") {
            from_input=true;
        } else if (arg == "--once-check") {
            once_check = true;
        } else {
            std::cerr << "Unknown or incomplete argument.\n";
            PrintUsage();
            return 2;
        }
    }

    if (from_input) {
        std::string secret;
        if (!stdio_mcp || !std::getline(std::cin,secret) || secret.empty()) return 2;
        stdio_auth_token=std::move(secret);
    }
    if (!cfg.stdio_creation_role.empty() && !stdio_mcp) {
        std::cerr<<"--creation-role requires --stdio-mcp\n";
        return 2;
    }
    if (!cfg.stdio_creation_role.empty() && cfg.stdio_creation_role!="director" &&
        (!stdio_auth_token || stdio_auth_token->empty())) {
        std::cerr<<"This role needs its own existing workspace credential.\n";
        return 2;
    }
    worldloom::apps::WorldLoomHostApp app(cfg);
    std::string err;
    if (!app.Initialize(&err)) {
        std::cerr << "Failed to initialize WorldLoomHostApp: " << err << "\n";
        return 1;
    }

    std::array<PrivateFile,4> private_files;
    std::string automatic;
    if (!once_check && !stdio_mcp) {
        if (!outputs.contains("author")) {
            automatic=TicketFilename();
            std::error_code ec;
            const auto folder=std::filesystem::temp_directory_path(ec);
            if (ec) return 1;
            outputs.emplace("author",folder/automatic);
        }
        std::size_t index=0;
        for (const auto& [role,path]:outputs) {
            const auto& value=role=="author"?app.BootstrapAuthorToken():
                role=="agent"?app.BootstrapAgentToken():
                role=="observer"?app.BootstrapObserverToken():app.BootstrapReviewerToken();
            if (value.empty() || value.find_first_of("\"\\\r\n")!=std::string::npos ||
                !private_files[index++].Create(path,"{\""+role+"_token\":\""+value+"\"}\n")) {
                std::cerr<<"Cannot create private "<<role<<" credential file. Choose a new writable path.\n";
                return 1;
            }
        }
    }
    if (stdio_mcp) {
        app.ServeAgentStream(std::cin,std::cout,stdio_auth_token.value_or(std::string{}));
        if (!cfg.data_dir.empty()) {
            std::string save_err;
            if (!app.SaveAllToDirectory(cfg.data_dir, &save_err)) {
                std::cerr << "Failed to persist data on exit: " << save_err << "\n";
                return 1;
            }
        }
        return 0;
    }

    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);

    if (!app.Start()) {
        std::cerr << "Failed to bind WorldLoom Host HTTP/WS server on "
                  << cfg.bind_host << ":" << cfg.port << "\n";
        return 1;
    }

    std::cout << "WorldLoom Platform Host listening on http://" << cfg.bind_host << ":" << app.BoundPort() << "/\n"
              << "  Authority: " << cfg.authority << "\n"
              << "  REST API: http://" << cfg.bind_host << ":" << app.BoundPort() << "/api/v1/status\n"
              << "  MCP Endpoint: http://" << cfg.bind_host << ":" << app.BoundPort() << "/mcp (tools/list)\n"
              << "  WebSocket Endpoint: ws://" << cfg.bind_host << ":" << app.BoundPort() << "/ws\n";
    for (const auto& role:worldloom::apps::creation::Roles())
        std::cout<<"  Creation MCP ("<<role.id<<"): http://"<<cfg.bind_host<<":"<<app.BoundPort()<<role.Endpoint()<<"\n";
    if (!once_check) {
        if (automatic.empty()) std::cout<<"  Author credential ready in the requested private file.\n";
        else std::cout<<"  Author credential in system temporary directory: "<<automatic<<"\n";
    }
    std::cout << std::flush;

    if (once_check) {
        std::string health_err;
        const bool ok = app.RunOnceHealthCheck(&health_err);
        app.Stop();
        if (!ok) {
            std::cerr << "Health check failed: " << health_err << "\n";
            return 1;
        }
        return 0;
    }

    while (!g_stop_requested.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!cfg.data_dir.empty()) {
        std::string save_err;
        if (!app.SaveAllToDirectory(cfg.data_dir, &save_err)) {
            std::cerr << "Failed to persist data on exit: " << save_err << "\n";
        }
    }
    app.Stop();
    return 0;
}
