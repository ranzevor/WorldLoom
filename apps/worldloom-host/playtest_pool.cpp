#include "playtest_pool.hpp"
#include "../worldloom-runtime/runtime_support.hpp"

namespace worldloom::apps {
using namespace runtime_detail;

ServiceResult PlaytestPool::Open(const CommonPrincipalRef& owner,const GameImage& image,GameOptions options) {
    auto server=std::make_unique<GameServer>(std::move(options));
    std::string error;
    if (!server->Start(image,error)) return {422,{},std::move(error),"playtest_failed"};
    const auto url="http://127.0.0.1:"+std::to_string(server->BoundPort())+"/play/";
    const auto id=GenerateBootstrapToken("trial").substr(10);
    {
        std::lock_guard lock(mutex_);
        sessions_.emplace(id,TrialGame{owner,std::move(server)});
        if (!collector_.joinable()) collector_=std::jthread([this](std::stop_token stop){Collect(stop);});
    }
    return {200,Value(Value::Object{{"ok",Value(true)},{"id",Value(id)},{"url",Value(url)}}),{},{}};
}

ServiceResult PlaytestPool::Close(const CommonPrincipalRef& owner,const std::string& id) {
    if (id.empty()) return {400,{},"请提供试玩编号","missing_playtest"};
    std::unique_ptr<GameServer> closing;
    {
        std::lock_guard lock(mutex_);
        const auto it=sessions_.find(id);
        if (it!=sessions_.end()) {
            if (it->second.owner!=owner) return {403,{},"此试玩由另一位作者开启","forbidden"};
            closing=std::move(it->second.server);
            sessions_.erase(it);
        }
    }
    closing.reset();
    return {200,Value(Value::Object{{"ok",Value(true)}}),{},{}};
}

void PlaytestPool::Collect(std::stop_token stop) {
    using namespace std::chrono_literals;
    std::unique_lock guard(mutex_);
    while (!stop.stop_requested()) {
        wake_.wait_for(guard,stop,30s,[]{return false;});
        if (stop.stop_requested()) return;
        const auto now=NowMonotonicMs();
        std::vector<std::unique_ptr<GameServer>> expired;
        for (auto it=sessions_.begin();it!=sessions_.end();) {
            auto& server=it->second.server;
            if (server->HasSubscribers() || now<=server->LastActivity()+120000) {++it;continue;}
            expired.push_back(std::move(server));
            it=sessions_.erase(it);
        }
        guard.unlock();
        expired.clear();
        guard.lock();
    }
}
} // namespace worldloom::apps
