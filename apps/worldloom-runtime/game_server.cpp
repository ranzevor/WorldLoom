#include "indexed_pages.hpp"
#include "runtime_services.hpp"
#include "presentation_assets.hpp"
#include "game_server.hpp"
#include "runtime_support.hpp"
#include "blueprint_play.hpp"

#include <worldloom/core/file_persistence.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/external/mcp_bridge_service.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace worldloom::apps {
using namespace runtime_detail;
namespace fs = std::filesystem;

// The lock belongs to the save directory, not to the listener port.
struct GameServer::SaveLock {
#ifdef _WIN32
    HANDLE instance{};
    bool Acquire(const fs::path& path) {
        auto name=fs::weakly_canonical(path).wstring();
        CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
        const auto digest=Sha256::HashPrefixedHex(std::string_view(
            reinterpret_cast<const char*>(name.data()), name.size()*sizeof(wchar_t)));
        const auto label=std::string("Local\\WorldLoom.")+digest.substr(7);
        instance=CreateMutexA(nullptr,FALSE,label.c_str());
        return instance && GetLastError()!=ERROR_ALREADY_EXISTS;
    }
    ~SaveLock() { if (instance) CloseHandle(instance); }
#else
    int directory=-1;
    bool Acquire(const fs::path& path) {
        directory=::open(path.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        return directory!=-1 && ::flock(directory,LOCK_EX|LOCK_NB)==0;
    }
    ~SaveLock() { if (directory!=-1) ::close(directory); }
#endif
};

GameServer::GameServer(GameOptions options)
    : PlayerRuntime({"worldloom.game",options.saves,false}),
      options_(std::move(options)) {}

GameServer::~GameServer() { Stop(); }

RuntimeWorld* GameServer::LookupWorldLocked(const std::string& key) {
    return key==key_ ? world_.get() : nullptr;
}

void GameServer::VisitWorldsLocked(const VisitWorld& visit) {
    if (world_) visit(*world_);
}

bool GameServer::Start(const GameImage& image,std::string& error) {
    if (server_.IsRunning() || world_) {error="游戏已经启动";return false;}
    mode_=image.Mode();
    game_id_=image.Id();
    if ((mode_!="desktop" && mode_!="web" && mode_!="preview") ||
        (mode_!="web" && options_.bind!="127.0.0.1")) {error="游戏启动方式无效";return false;}
    if ((mode_=="preview")!=options_.saves.empty()) {error="游戏的存档位置与启动方式不匹配";return false;}
    if (!fs::is_regular_file(options_.client/"index.html")) {error="缺少游玩客户端";return false;}
    if (!image.root_directory.empty()) {
        package_loader_.UseExtensions(std::make_shared<package::native::Catalog>(
            image.root_directory/"extensions",false,std::vector{sdk::RuntimeService(),pages::Service()}));
    }
    if (Member(image.manifest,"package_id")) {
        std::map<std::string,std::string> pins;
        std::string primary,digest;
        if (!common_detail::ReadString(image.manifest,"package_id",primary) ||
            !common_detail::ReadString(image.manifest,"package_content_id",digest)) {
            error="缺少游戏主包";return false;
        }
        pins.emplace(primary,digest);
        const auto* raw=Member(image.manifest,"dependencies");
        const auto* dependencies=raw?std::get_if<Value::Object>(&raw->data):nullptr;
        if (!dependencies) {error="缺少游戏依赖锁";return false;}
        for (const auto& [name,pin]:*dependencies) {
            const auto* value=std::get_if<std::string>(&pin.data);
            if (!value || !pins.emplace(name,*value).second) {error="无效的游戏依赖";return false;}
        }
        for (const auto& [name,pin]:pins) {
            if (name.empty() || name=="." || name==".." || name.find_first_of("/\\:")!=name.npos ||
                name.find('\0')!=name.npos) {error="无效的世界包标识";return false;}
            const auto local=options_.package_sources.find(name);
            if (image.root_directory.empty() && local==options_.package_sources.end()) {
                error="没有指定作品包来源 "+name;return false;
            }
            const auto folder=image.root_directory.empty()?local->second:options_.packages/name;
            package::LoadedWorldPackage loaded;
            if (package_loader_.LoadPackageDirectory(folder,&loaded,&error)!=ErrorCode::SUCCESS ||
                loaded.package_id!=name || loaded.content_digest!=pin) {
                if (error.empty()) error="游戏世界包与锁定内容不一致 "+name;
                return false;
            }
        }
        if (package_loader_.ResolveDependenciesAndMountVfs(nullptr,&error)!=ErrorCode::SUCCESS) return false;
    }
    fs::path save;
    if (!options_.saves.empty()) {
        save=options_.saves/game_id_;
        fs::create_directories(save);
        lock_=std::make_unique<SaveLock>();
        if (!lock_->Acquire(save)) {error="存档已被另一局游戏占用，或存档目录无法打开";return false;}
    }
    if (!image.root_directory.empty())
        pages::Open(save.empty()?fs::path{}:save/"resources",image.root_directory/"resources");
    auto instance=std::make_unique<RuntimeWorld>();
    if (!image.Load(package_loader_,*instance,save,error)) return false;
    key_=instance->world_key;
    title_=instance->title;
    description_=instance->summary;
    world_=std::move(instance);
    {
        std::lock_guard guard(participants_mutex_);
        players_.clear();
        if (mode_=="web") for (const auto& [subject,binding]:world_->player_history.web_profiles)
            players_.emplace(binding,CommonPrincipalRef{runtime_config_.authority,subject});
    }

    server_.SetWebRoot(options_.client);
    presentation::Mount(server_,options_.client,false,package_loader_.Extensions(),world_->native_extensions);
    server_.SetApiHandlerWithHeaders([this](std::string_view method,std::string_view path,
            std::string_view query,std::string_view body,const Headers& headers) {
        last_activity_.store(NowMonotonicMs());
        try {
            return Route(method,path,query,body,headers);
        } catch (const HostPersistenceError& e) {
            return ErrorResponse(503,e.what(),"persistence_failed");
        } catch (const std::exception&) {
            return ErrorResponse(500,"当前游戏请求未能完成","game_error");
        }
    });
    play_bridge_.BindTools([this]{return PlayMcpTools();});
    play_bridge_.BindSession("worldloom-game",[this](std::string_view credential,CommonPrincipalRef& actor){
        return ResolveSessionToken(std::string(credential),actor);
    });
    server_.SetMcpHandler([this](const external::McpHttpRequest& request){
        last_activity_.store(NowMonotonicMs());
        try { return HandlePlayMcp(request); }
        catch (const std::exception&) {
            return external::McpHttpResponse{500,"Internal Server Error",{{"Content-Type","application/json"}},
                R"({"ok":false,"error":"Game request failed"})"};
        }
    });
    if (!BindSimulation(&error)) return false;
    if (!server_.Start(options_.bind,options_.port)) {error="无法打开游戏端口";return false;}
    const auto listening=std::to_string(server_.BoundPort());
    play_transport_.SetAllowedOrigins({"http://127.0.0.1:"+listening,"http://localhost:"+listening,
        "http://"+options_.bind+":"+listening});
    last_activity_.store(NowMonotonicMs());
    StartSimulation();
    return true;
}

void GameServer::Stop() {
    StopSimulation();
    std::lock_guard guard(worlds_mutex_);
    world_.reset();
    lock_.reset();
}

bool GameServer::SaveRolesLocked(std::string& error) {
    const auto& session=*world_;
    Value::Object data;
    if (session.UsesRoleActions()) blueprint_play::Save(session,data);
    std::erase_if(data,[](const auto& entry){return entry.first!="play_seats" && entry.first!="turns" && entry.first!="role_activity";});
    session.player_history.Save(data);
    if (session.UsesRoleActions() && session.subsystems && (!session.subsystems->actor_beliefs.empty() || !session.subsystems->actor_memories.empty() ||
        !session.subsystems->role_cognition.empty()))
        data.emplace_back("cognition",session.subsystems->SerializeCognitionPersistence(false));
    if (!op_detail::WriteJsonFileAtomically((options_.saves/game_id_/"participants.json").string(),Value(std::move(data)))) {
        error="未能保存游戏角色";
        return false;
    }
    return true;
}

bool GameServer::Save(std::string& error) {
    std::lock_guard guard(worlds_mutex_);
    if (mode_=="preview" || !world_) {error="当前没有可保存的正式游戏";return false;}
    if (persistence_failed_.load()) {error="存档写入失败";return false;}
    try {
        auto& session=*world_;
        FlushAllDirtyPosesLocked(NowMonotonicMs());
        if (!session.durable_store || session.durable_store->WaitForBoundaries(&error)!=ErrorCode::SUCCESS ||
            session.durable_store->RotateCheckpoint(session.ActiveRuntime()->ExportCheckpoint(),&error)!=ErrorCode::SUCCESS ||
            !SaveRolesLocked(error)) return false;
        return true;
    } catch (const std::exception&) {
        error="无法写入存档";
        return false;
    }
}

bool GameServer::ResolveSessionToken(const std::string& token,CommonPrincipalRef& actor) const {
    std::lock_guard guard(participants_mutex_);
    if (token.starts_with("seat/")) return false;
    const auto it=players_.find(token.starts_with("wlp1-")?core::AuthorizationService::PlayerBinding(token):token);
    if (it==players_.end()) return false;
    actor=it->second;
    return true;
}

bool GameServer::CanAccessHostedWorld(const CommonPrincipalRef& actor,const RuntimeWorld& world,
                                      std::string_view action) {
    return world.world_key==key_ && actor.authority==runtime_config_.authority &&
           actor.subject.starts_with("player:") && (action=="world:query" || action=="world:interact");
}

bool GameServer::ServeCompanion(const std::string& player,std::istream& input,std::ostream& output,
                                std::ostream& diagnostics,std::string& error) {
    if (!ValidPlayerName(player)) {error="请用有效的玩家昵称启动队友连接";return false;}
    const auto identity=CommonPrincipalRef{runtime_config_.authority,"player:"+player};
    const auto credential=GenerateBootstrapToken("ply");
    {
        std::lock_guard held(participants_mutex_);
        if (!players_.emplace(credential,identity).second) {error="无法建立游玩会话";return false;}
    }
    const auto disconnect=[&]() {
        std::lock_guard held(participants_mutex_);
        players_.erase(credential);
    };
    external::McpStdioTransport transport(play_bridge_);
    try {
        (void)transport.ServeStream(input,output,diagnostics,credential);
    } catch (...) {
        disconnect();
        throw;
    }
    disconnect();
    return true;
}

GameServer::Reply GameServer::Login(const Value& doc) {
    std::string name,role="player";
    (void)common_detail::ReadString(doc,"username",name);
    (void)common_detail::ReadString(doc,"role",role);
    if (role!="player" || Member(doc,"token") || Member(doc,"principal_token"))
        return ErrorResponse(403,"本游戏仅提供玩家入口","forbidden");
    if (!ValidPlayerName(name)) return ErrorResponse(400,"请填写有效的玩家昵称","invalid_player_name");
    const CommonPrincipalRef player{runtime_config_.authority,"player:"+name};
    std::string token;
    if (mode_=="web") {
        if (Member(doc,"player_key")) {
            if (!common_detail::ReadString(doc,"player_key",token)) return ErrorResponse(400,"玩家密钥格式无效","invalid_player_key");
        } else token=NewPlayerCredential();
        const auto binding=core::AuthorizationService::PlayerBinding(token);
        if (binding.empty()) return ErrorResponse(400,"玩家密钥格式无效","invalid_player_key");
        std::lock_guard state(worlds_mutex_);
        if (!world_) return ErrorResponse(503,"世界暂不可用","world_unavailable");
        std::lock_guard guard(participants_mutex_);
        auto& profiles=world_->player_history.web_profiles;
        const auto it=profiles.find(player.subject);
        if ((it!=profiles.end() && it->second!=binding) ||
            (players_.contains(binding) && players_.at(binding)!=player))
            return ErrorResponse(409,"昵称已登记，请输入对应的玩家密钥或使用其他昵称","player_key_required");
        if (it==profiles.end()) {
            profiles.emplace(player.subject,binding);
            std::string error;
            if (!SaveRolesLocked(error)) {
                profiles.erase(player.subject);
                return ErrorResponse(503,error,"save_failed");
            }
        }
        players_.insert_or_assign(binding,player);
    } else {
        std::lock_guard guard(participants_mutex_);
        token=GenerateBootstrapToken("ply");
        players_.emplace(token,player);
    }
    return JsonResponse(200,Value(Value::Object{{"ok",Value(true)},{"role",Value("player")},
        {"principal",player.ToValue()},{"token",Value(token)}}));
}

GameServer::Reply GameServer::Route(std::string_view method,std::string_view path,std::string_view,
                                     std::string_view body,const Headers& headers) {
    if (path=="/api/v1/game" && method=="GET")
        return JsonResponse(200,Value(Value::Object{{"ok",Value(true)},{"mode",Value(mode_)},{"game_id",Value(game_id_)},{"world_key",Value(key_)},
            {"title",Value(title_)},{"description",Value(description_)},{"saving",Value(!options_.saves.empty())}}));
    const auto missing=[] {return ErrorResponse(404,"没有此游戏入口","not_found");};
    const bool post=method=="POST";
    if (!post && method!="GET") return missing();
    Value doc;
    if (post && !ParseBodyJson(body,doc)) return ErrorResponse(400,"请求内容格式无效","invalid_json");
    if (post && path=="/api/v1/auth/session") return Login(doc);
    std::string world;
    const bool manifest=!post && MatchWorldSubpath(path,"/manifest",world);
    const bool command=post && (path=="/api/v1/play/blueprint" || path=="/api/v1/play/control" ||
                                 MatchWorldSubpath(path,"/actions",world));
    const bool quit=post && mode_=="desktop" && path=="/api/v1/game/quit";
    const bool save=post && mode_!="preview" && path=="/api/v1/game/save";
    if (!manifest && !command && !save && !quit) return missing();
    CommonPrincipalRef actor;
    if (!ResolveSessionToken(ExtractRequestToken(headers,nullptr,{}),actor))
        return ErrorResponse(401,"请用玩家昵称进入游戏","unauthorized");
    if (manifest) return GameManifest(actor,world);
    if (persistence_failed_.load()) return ErrorResponse(503,"存档写入失败","persistence_failed");
    if (command) return PlayerCommand(actor,path,doc);
    std::string error;
    if (!Save(error)) return ErrorResponse(503,error,"save_failed");
    if (quit) quit_.store(true);
    return JsonResponse(200,Value(Value::Object{{"ok",Value(true)},{"saved",Value(true)}}));
}

} // namespace worldloom::apps
