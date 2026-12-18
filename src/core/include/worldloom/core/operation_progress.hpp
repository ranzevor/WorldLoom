#pragma once

#include <cstdint>
#include <functional>
#include <string_view>
#include <utility>

namespace worldloom::core {

// Short-lived call context. Background jobs retain their own task state and
// never keep a reference to the connection which submitted the request.
class OperationProgress {
public:
    using Sink=std::function<void(std::string_view,std::uint64_t,std::uint64_t)>;
    explicit OperationProgress(Sink sink) noexcept : previous_(current_),sink_(std::move(sink)) {
        current_=this;
    }
    OperationProgress(const OperationProgress&)=delete;
    OperationProgress& operator=(const OperationProgress&)=delete;
    ~OperationProgress() {current_=previous_;}

    static void Report(std::string_view phase,std::uint64_t processed,std::uint64_t limit) noexcept {
        if (!current_ || !current_->sink_ || !processed) return;
        if (limit>32 && processed>1 && processed<limit && processed%((limit+31)/32)!=0) return;
        try {current_->sink_(phase,processed,limit);}
        catch (...) {
            // A notification transport cannot change the decision on a world action.
        }
    }

private:
    inline static thread_local OperationProgress* current_{};
    OperationProgress* previous_;
    Sink sink_;
};

} // namespace worldloom::core
