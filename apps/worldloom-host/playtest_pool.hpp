#pragma once

#include "../worldloom-runtime/game_server.hpp"
#include <condition_variable>
#include <thread>

namespace worldloom::apps {

// Each preview owns a game server and an in-memory world. The only link back
// to the editor is the identity allowed to close the preview.
class PlaytestPool {
public:
    [[nodiscard]] ServiceResult Open(const core::CommonPrincipalRef& owner,
                                     const GameImage& image,GameOptions options);
    [[nodiscard]] ServiceResult Close(const core::CommonPrincipalRef& owner,const std::string& id);

private:
    struct TrialGame {
        core::CommonPrincipalRef owner;
        std::unique_ptr<GameServer> server;
    };
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::map<std::string,TrialGame> sessions_;
    void Collect(std::stop_token stop);
    std::jthread collector_;
};
} // namespace worldloom::apps
