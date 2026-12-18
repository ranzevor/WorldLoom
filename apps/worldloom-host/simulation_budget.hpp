#pragma once

#include <worldloom/core/service_operations.hpp>
#include <algorithm>
#include <random>
#include <utility>

namespace worldloom::apps {

class SimulationBudget {
    core::BudgetService& service_;
    core::CommonScope scope_;
    std::optional<core::CommonResourceRef> operation_;
    bool active_{};
public:
    std::string reservation;
    core::u64 advanced{};

    explicit SimulationBudget(core::BudgetService& service,const core::CommonScope& scope,
                              std::optional<core::CommonResourceRef> operation=std::nullopt)
        :service_(service),scope_(scope),operation_(std::move(operation)) {}
    SimulationBudget(const SimulationBudget&)=delete;
    SimulationBudget& operator=(const SimulationBudget&)=delete;

    bool Begin(const core::CommonResourceRef& budget,core::u64 steps,std::string& error) {
        const auto record=service_.GetBudget(budget);
        if (active_ || !reservation.empty() || budget.authority!=scope_.project.authority ||
            budget.kind!="budget" || !record || !record->active || record->closed ||
            (record->unit!="simulation_steps" && record->unit!="compute_units")) {
            error="请选择可用的演化步数或计算单位预算";
            return false;
        }
        if (!record->Covers(scope_)) {
            error="此预算不适用于当前作用范围";
            return false;
        }
        if (!steps) return true;
        if (operation_) reservation="advance-"+operation_->id;
        else {
            std::random_device entropy;
            reservation="preview-"+std::to_string(entropy())+"-"+std::to_string(entropy());
            operation_=core::CommonResourceRef{budget.authority,"operation",reservation};
        }
        core::CommonServiceError issue;
        if (!service_.ReserveBudget(reservation,budget,*operation_,steps,
                core::AdmissionShortfallPolicy::REJECT_IMMEDIATELY,std::nullopt,nullptr,&issue)) {
            error=issue.reason.empty() ? "剩余额度不足" : issue.reason;
            return false;
        }
        if (!service_.MarkReservationInFlight(reservation,reservation)) {
            (void)service_.CancelReservation(reservation);
            error="预算预约已失效";
            return false;
        }
        active_=true;
        return true;
    }

    bool Finish() {
        if (!active_) return true;
        const auto settled=service_.SettleReservation(reservation,advanced,
            {scope_.project.authority,"metering_receipt","meter-"+reservation},"settle-"+reservation);
        if (!settled) (void)service_.MarkMeteringUnknown(reservation);
        active_=false;
        return settled;
    }

    ~SimulationBudget() {
        if (active_) {
            try {(void)Finish();} catch (...) {}
        }
    }
};

} // namespace worldloom::apps
