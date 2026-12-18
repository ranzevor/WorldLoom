#include <worldloom/package/native_workload.hpp>
#include <worldloom/core/json.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <set>
#include <thread>
#include <tuple>
#include <utility>

namespace worldloom::package::native {
thread_local const WorkScope* WorkScope::current_=nullptr;
WorkScope::WorkScope(const std::atomic_bool* stop,const std::atomic_bool* cancel,WorkPriority priority) noexcept
    :prior_(current_),stop_(stop),cancel_(cancel),priority_(prior_ && !cancel?prior_->priority_:priority) {
    current_=this;
}
WorkScope::~WorkScope() {current_=prior_;}
bool WorkScope::Interrupted() noexcept {
    for (auto* scope=current_;scope;scope=scope->prior_) {
        if ((scope->stop_ && scope->stop_->load(std::memory_order_relaxed)) ||
            (scope->cancel_ && scope->cancel_->load(std::memory_order_relaxed))) return true;
    }
    return false;
}
WorkPriority WorkScope::Priority() noexcept {
    return current_?current_->priority_:WorkPriority::Normal;
}

namespace {
using Clock=std::chrono::steady_clock;
using Id=std::uint64_t;
using Address=std::tuple<std::string,std::string,std::string>;
using WeakTarget=std::weak_ptr<const Module>;
using core::Value;
using namespace std::chrono_literals;
std::string_view Text(const Value& row,std::string_view key) {
    const auto* field=core::Member(row,key);
    const auto* value=field?std::get_if<std::string>(&field->data):nullptr;
    return value?std::string_view(*value):std::string_view{};
}
bool Invalid(std::string& error,const char* message) {error=message;return false;}

struct Task {
    WorkPriority priority{};
    std::atomic_bool cancelled{};
    Clock::time_point entered=Clock::now();
    bool running{};
};
struct Client {
    std::map<Id,Task*> tasks;
    std::set<Id> cancelled;
    std::vector<WeakTarget> targets;
    Clock::time_point last{};
    WorkActivity state=WorkActivity::Active;
    Id sequence{};
    bool released{};
};
struct Event {
    WorkTarget target;
    WorkActivity state;
    Id serial;
};
class Changes {
    std::vector<Event> events_;
public:
    void Add(const WorkTarget& target,WorkActivity phase,Id order) {
        events_.push_back({target,phase,order});
    }
    void Send() {
        for (const auto& change:events_) NotifyWork(change.target,change.serial,change.state);
        events_.clear();
    }
};

class Coordinator {
    std::mutex mutex_;
    std::condition_variable available_;
    std::map<Address,Client> clients_;
    std::vector<Task*> queue_;
    const unsigned capacity_=std::clamp(std::thread::hardware_concurrency()/2,2u,8u);
    unsigned active_{},background_{};
    Id serial_{};
    std::condition_variable expiry_;
    bool stopping_{};
    std::jthread reaper_;

    void Changed(const Client& client,Changes& pending) {
        for (const auto& weak:client.targets) {
            const auto target=weak.lock();
            if (!target) continue;
            auto effective=WorkActivity::Released;
            for (const auto& entry:clients_) {
                const auto& use=entry.second;
                if (use.released) continue;
                if (std::any_of(use.targets.begin(),use.targets.end(),
                        [&](const auto& other){return other.lock()==target;})) {
                    effective=std::min(effective,use.tasks.empty()?use.state:WorkActivity::Active);
                    if (effective==WorkActivity::Active) break;
                }
            }
            pending.Add(target,effective,++serial_);
        }
    }
    void Collect(Clock::time_point now,Changes& pending) {
        for (auto it=clients_.begin();it!=clients_.end();) {
            auto& client=it->second;
            if (now-client.last<(client.released?45s:90s)) {++it;continue;}
            if (!client.released) {
                client.released=true;
                client.state=WorkActivity::Released;
                for (auto& item:client.tasks) item.second->cancelled.store(true,std::memory_order_relaxed);
                Changed(client,pending);
                client.last=now;
                ++it;
                continue;
            }
            if (!client.tasks.empty()) {++it;continue;}
            it=clients_.erase(it);
        }
    }
    void Reap() {
        std::unique_lock lock(mutex_);
        while (!stopping_) {
            expiry_.wait(lock,[this]{return stopping_ || !clients_.empty();});
            if (stopping_ || expiry_.wait_for(lock,5s,[this]{return stopping_;})) return;
            Changes pending;
            Collect(Clock::now(),pending);
            lock.unlock();
            available_.notify_all();
            pending.Send();
            lock.lock();
        }
    }
    bool Next(const Task& requested) const {
        if (active_>=capacity_) return false;
        const auto now=Clock::now();
        const Task* best=nullptr;
        int top=3;
        for (const auto* task:queue_) {
            if (task->cancelled.load(std::memory_order_relaxed)) continue;
            if (task->priority==WorkPriority::Background && background_) continue;
            const int rank=now-task->entered>450ms?0:static_cast<int>(task->priority);
            if (rank<top) {top=rank;best=task;}
            if (rank==0) break;
        }
        return best==&requested;
    }
    void Done(const Address& key,Id number,Task& task) {
        Changes pending;
        {
            std::lock_guard lock(mutex_);
            std::erase(queue_,&task);
            if (task.running) {
                --active_;
                if (task.priority==WorkPriority::Background) --background_;
            }
            auto& client=clients_.at(key);
            client.tasks.erase(number);
            if (client.tasks.empty() && client.state!=WorkActivity::Active) Changed(client,pending);
        }
        available_.notify_all();
        pending.Send();
    }
public:
    Coordinator():reaper_([this]{Reap();}) {}
    ~Coordinator() {
        {
            std::lock_guard lock(mutex_);
            stopping_=true;
        }
        expiry_.notify_all();
        reaper_.join();
    }
    bool Control(const Address& key,Id number,std::string_view op,std::string& error) {
        if (op!="cancel" && op!="promote" && op!="idle" && op!="compact" && op!="release" && op!="renew")
            return Invalid(error,"未知的任务控制操作");
        Changes pending;
        {
            std::lock_guard lock(mutex_);
            const auto now=Clock::now();
            if (op=="renew") {
                const auto found=clients_.find(key);
                if (found!=clients_.end() && !found->second.released) found->second.last=now;
                return true;
            }
            if (clients_.empty()) expiry_.notify_one();
            auto& client=clients_[key];
            client.last=now;
            if (!client.released) {
                if (op=="cancel" || op=="promote") {
                    auto it=client.tasks.find(number);
                    if (it!=client.tasks.end()) {
                        if (op=="cancel") it->second->cancelled.store(true,std::memory_order_relaxed);
                        else if (!it->second->running) it->second->priority=WorkPriority::Interactive;
                    } else if (op=="cancel") {
                        client.cancelled.insert(number);
                        while (client.cancelled.size()>256) client.cancelled.erase(client.cancelled.begin());
                    }
                } else if (number>client.sequence || op=="release") {
                    client.sequence=number;
                    client.released=op=="release";
                    client.state=client.released?WorkActivity::Released:
                        op=="compact"?WorkActivity::Compact:WorkActivity::Idle;
                    if (client.released) {
                        for (auto& item:client.tasks) item.second->cancelled.store(true,std::memory_order_relaxed);
                        client.cancelled.clear();
                    }
                    Changed(client,pending);
                }
            }
        }
        available_.notify_all();
        pending.Send();
        return true;
    }

    bool Read(const Address& key,Id number,WorkPriority priority,const WorkTargets& targets,
              const std::atomic_bool* stop,const Value& body,const WorkBody& run,std::string& error) {
        Task task;
        task.priority=priority;
        Changes pending;
        {
            std::lock_guard lock(mutex_);
            const auto now=Clock::now();
            if (clients_.empty()) expiry_.notify_one();
            auto& client=clients_[key];
            if (client.released) return Invalid(error,"workload_expired");
            if (client.cancelled.erase(number) || client.tasks.contains(number))
                return Invalid(error,"读取任务已取消或已注册");
            client.last=now;
            bool changed=client.state!=WorkActivity::Active;
            if (number>client.sequence) {
                client.sequence=number;
                client.state=WorkActivity::Active;
            }
            for (const auto& target:targets) {
                if (std::none_of(client.targets.begin(),client.targets.end(),[&](const auto& w){return w.lock()==target;})) {
                    client.targets.push_back(target);
                    changed=true;
                }
            }
            client.tasks.emplace(number,&task);
            queue_.push_back(&task);
            if (changed) Changed(client,pending);
        }
        struct Lease {
            Coordinator& scheduler;
            const Address& key;
            Id number;
            Task& task;
            ~Lease(){scheduler.Done(key,number,task);}
        } lease{*this,key,number,task};
        pending.Send();
        {
            std::unique_lock lock(mutex_);
            while (!task.cancelled.load() && !(stop && stop->load()) && !Next(task))
                available_.wait_for(lock,12ms);
            std::erase(queue_,&task);
            if (task.cancelled.load() || (stop && stop->load())) return Invalid(error,"读取任务已取消");
            task.running=true;
            ++active_;
            if (task.priority==WorkPriority::Background) ++background_;
        }
        WorkScope scope(stop,&task.cancelled,task.priority);
        return run(body);
    }
};
} // namespace

bool ExecuteWork(std::string_view owner,std::string_view scope,const Value& envelope,
                 const WorkTargets& targets,const std::atomic_bool* stop,
                 Value& result,std::string& error,const WorkBody& execute) {
    const auto* header=core::Member(envelope,"workload");
    if (!header) return execute(envelope);
    const auto group=Text(*header,"group"),op=Text(*header,"op"),seq=Text(*header,"sequence");
    if (group.size()!=36 || group.find_first_not_of("0123456789abcdef-")!=group.npos ||
        seq.empty() || seq.size()>19 || owner.empty() || scope.empty())
        return Invalid(error,"任务标识无效");
    Id number{};
    const auto parsed=std::from_chars(seq.data(),seq.data()+seq.size(),number);
    if (parsed.ec!=std::errc{} || parsed.ptr!=seq.data()+seq.size() || !number)
        return Invalid(error,"任务序号无效");
    const Address key{owner,scope,group};
    static Coordinator queue;
    if (op!="read") {
        if (!queue.Control(key,number,op,error)) return false;
        result=Value(Value::Object{{"ok",Value(true)}});
        return true;
    }
    const auto* body=core::Member(envelope,"read");
    const auto tier=Text(*header,"priority");
    if (!body || core::Member(*body,"workload") ||
        (tier!="interactive" && tier!="normal" && tier!="background"))
        return Invalid(error,"请指定读取内容与优先级");
    return queue.Read(key,number,tier=="background"?WorkPriority::Background:
        tier=="interactive"?WorkPriority::Interactive:WorkPriority::Normal,targets,stop,*body,execute,error);
}
} // namespace worldloom::package::native
