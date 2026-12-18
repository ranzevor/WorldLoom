#pragma once
#include "player_runtime.hpp"
#include <filesystem>
#include <iosfwd>
#include <mutex>
#include <stop_token>

namespace worldloom::apps {

struct GameImage {
    core::Value manifest;
    std::vector<core::u8> opening;
    std::filesystem::path root_directory{};

    [[nodiscard]] static bool Build(const RuntimeWorld& fresh, std::string_view mode,
                                    GameImage& image, std::string& error);
    [[nodiscard]] static bool Read(const std::filesystem::path& root, GameImage& image, std::string& error);
    [[nodiscard]] std::string Id() const;
    [[nodiscard]] std::string Mode() const;
    [[nodiscard]] bool Load(const package::WorldPackageLoader& loader, RuntimeWorld& scene,
                            const std::filesystem::path& save, std::string& error) const;
};

struct GameOptions {
    std::string bind{"127.0.0.1"};
    std::uint16_t port{};
    std::filesystem::path client;
    std::filesystem::path packages;
    std::filesystem::path saves;
    std::map<std::string,std::filesystem::path> package_sources;
};

class GameServer final : public PlayerRuntime {
public:
    explicit GameServer(GameOptions options);
    ~GameServer() override;

    [[nodiscard]] bool Start(const GameImage& image, std::string& error);
    [[nodiscard]] bool Save(std::string& error);
    [[nodiscard]] bool ServeCompanion(const std::string& player,std::istream& input,std::ostream& output,
                                      std::ostream& diagnostics,std::string& error);
    void Stop();
    [[nodiscard]] bool QuitRequested() const noexcept {return quit_.load();}
    [[nodiscard]] std::string Title() const {return title_;}
    [[nodiscard]] core::u64 LastActivity() const noexcept { return last_activity_.load(); }
    [[nodiscard]] bool HasSubscribers() const {return ActiveWorldClientCount()!=0;}

private:
    using Headers = std::map<std::string,std::string>;
    using Reply = external::WorldHttpApiResponse;
    RuntimeWorld* LookupWorldLocked(const std::string& key) override;
    void VisitWorldsLocked(const VisitWorld& visit) override;
    bool ResolveSessionToken(const std::string& token, core::CommonPrincipalRef& actor) const override;
    bool CanAccessHostedWorld(const core::CommonPrincipalRef& actor, const RuntimeWorld& world,
                              std::string_view action) override;
    Reply Login(const core::Value& request);
    Reply Route(std::string_view method, std::string_view path, std::string_view query,
                std::string_view body, const Headers& headers);
    external::McpHttpResponse HandlePlayMcp(const external::McpHttpRequest& request);
    bool SaveRolesLocked(std::string& error);

    GameOptions options_;
    external::McpBridgeService play_bridge_;
    external::McpStreamableHttpTransport play_transport_{play_bridge_};
    std::unique_ptr<RuntimeWorld> world_;
    std::string mode_, key_, game_id_, title_, description_;
    mutable std::mutex participants_mutex_;
    std::map<std::string,core::CommonPrincipalRef> players_;
    std::atomic<bool> quit_{false};
    std::atomic<core::u64> last_activity_{0};
    struct SaveLock;
    std::unique_ptr<SaveLock> lock_;
};
} // namespace worldloom::apps
