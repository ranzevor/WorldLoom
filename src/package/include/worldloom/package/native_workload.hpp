#pragma once
#include <worldloom/package/native_extensions.hpp>
#include <worldloom/sdk/v1/workload.hpp>
#include <atomic>

namespace worldloom::package::native {
using WorkTarget=std::shared_ptr<const Module>;
using WorkTargets=std::vector<WorkTarget>;
using WorkBody=std::function<bool(const core::Value&)>;
using WorkActivity=apps::sdk::WorkActivity;
using WorkPriority=apps::sdk::WorkPriority;

class WorkScope {
    const WorkScope* prior_;
    const std::atomic_bool* stop_;
    const std::atomic_bool* cancel_;
    WorkPriority priority_;
    static thread_local const WorkScope* current_;
public:
    explicit WorkScope(const std::atomic_bool* stop,const std::atomic_bool* cancel=nullptr,
                       WorkPriority priority=WorkPriority::Normal) noexcept;
    WorkScope(const WorkScope&)=delete;
    WorkScope& operator=(const WorkScope&)=delete;
    ~WorkScope();
    static bool Interrupted() noexcept;
    static WorkPriority Priority() noexcept;
};
void NotifyWork(const WorkTarget& target,std::uint64_t serial,WorkActivity state);
[[nodiscard]] bool ExecuteWork(std::string_view owner,std::string_view scope,
    const core::Value& envelope,const WorkTargets& targets,const std::atomic_bool* stop,
    core::Value& result,std::string& error,const WorkBody& execute);
} // namespace worldloom::package::native
