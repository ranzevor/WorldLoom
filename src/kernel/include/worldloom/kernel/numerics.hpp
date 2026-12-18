#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace worldloom::kernel::numerics {

struct Tolerance {
    double absolute{};
    double relative{};

    [[nodiscard]] bool Valid() const {
        return std::isfinite(absolute) && absolute>0. && relative>=0. && relative<1.;
    }
    [[nodiscard]] double Bound(double left,double right) const {
        return std::fma(relative,(std::max)(std::abs(left),std::abs(right)),absolute);
    }
};

enum class Status { Finished, InvalidSettings, InvalidReading, LostResolution, Exhausted };

struct Report {
    std::uint32_t accepted{};
    std::uint32_t rejected{};
    std::uint32_t evaluations{};
    std::vector<double> errors;
    double ratio{};
    double shortest{},longest{};
};

inline bool Finite(std::span<const double> values) {
    return std::all_of(values.begin(),values.end(),[](double v){return std::isfinite(v);});
}

inline bool Inputs(std::span<const double> state,std::span<const Tolerance> accuracy) {
    return !state.empty() && Finite(state) && accuracy.size()==state.size() &&
        std::all_of(accuracy.begin(),accuracy.end(),[](const auto& entry){return entry.Valid();});
}

// Test the residual at the actual proposed solution. A small damped step
// can still have a large residual, particularly near an unstable point.
template<class Evaluate,class Observe>
Status FixedPoint(std::vector<double>& state,std::span<const Tolerance> accuracy,std::uint32_t limit,
                  double relaxation,Evaluate&& evaluate,Observe&& observe,Report& report) {
    report={};
    if (!Inputs(state,accuracy) || !limit || !(relaxation>0. && relaxation<=1.)) return Status::InvalidSettings;
    auto current=state;
    std::vector<double> image(state.size());
    report.errors.resize(state.size());
    ++report.evaluations;
    if (!evaluate(0.,current,image) || !Finite(image)) return Status::InvalidReading;
    for (std::uint32_t n=0;n<limit;++n) {
        for (std::size_t i=0;i<current.size();++i) current[i]=std::lerp(current[i],image[i],relaxation);
        if (!Finite(current) || !observe(std::span<const double>(current))) return Status::InvalidReading;
        ++report.accepted;
        ++report.evaluations;
        if (!evaluate(0.,current,image) || !Finite(image)) return Status::InvalidReading;
        double ratio{};
        for (std::size_t i=0;i<current.size();++i) {
            const auto error=std::abs(image[i]-current[i]);
            const auto bound=accuracy[i].Bound(current[i],image[i]);
            if (!std::isfinite(error) || !std::isfinite(bound)) return Status::InvalidReading;
            report.errors[i]=error;
            ratio=(std::max)(ratio,error/bound);
        }
        report.ratio=ratio;
        if (ratio<=1.) {
            state.swap(current);
            return Status::Finished;
        }
    }
    return Status::Exhausted;
}

// Dormand–Prince embedded 5(4) pair. A trial reuses the first derivative
// while refining, and the last derivative becomes the first on acceptance.
template<class Evaluate>
Status Integrate(std::vector<double>& state,double start,double duration,double maximum_step,
                 std::span<const Tolerance> accuracy,std::uint32_t attempts,Evaluate&& evaluate,Report& report) {
    report={};
    if (!Inputs(state,accuracy) || !std::isfinite(start) || !std::isfinite(duration) || duration<=0. ||
        !std::isfinite(maximum_step) || maximum_step<=0. || !attempts) return Status::InvalidSettings;
    const double end=start+duration;
    if (!std::isfinite(end) || !(end>start)) return Status::LostResolution;
    constexpr std::array<double,7> times{0.,1./5.,3./10.,4./5.,8./9.,1.,1.};
    constexpr std::array<std::array<double,7>,7> coefficients{{
        {},
        {1./5.},
        {3./40.,9./40.},
        {44./45.,-56./15.,32./9.},
        {19372./6561.,-25360./2187.,64448./6561.,-212./729.},
        {9017./3168.,-355./33.,46732./5247.,49./176.,-5103./18656.},
        {35./384.,0.,500./1113.,125./192.,-2187./6784.,11./84.}
    }};
    constexpr std::array<double,7> lower{5179./57600.,0.,7571./16695.,393./640.,
        -92097./339200.,187./2100.,1./40.};
    const auto count=state.size();
    auto current=state;
    std::array<std::vector<double>,7> k;
    for (auto& stage:k) stage.resize(count);
    std::vector<double> candidate(count),local(count);
    report.errors.resize(count);
    auto sample=[&](double instant,const std::vector<double>& values,std::vector<double>& derivative) {
        ++report.evaluations;
        return Finite(values) && evaluate(instant,values,derivative) && Finite(derivative);
    };
    if (!sample(start,current,k[0])) return Status::InvalidReading;
    double offset{},step=(std::min)(duration,maximum_step);
    for (std::uint32_t n=0;n<attempts;++n) {
        const auto distance=duration-offset;
        const bool last=step>=distance;
        if (last) step=distance;
        const auto t0=start+offset,t1=last?end:start+(offset+step);
        if (!(step>0.) || offset+step<=offset || !(t1>t0)) return Status::LostResolution;
        for (std::size_t stage=1;stage<times.size();++stage) {
            for (std::size_t i=0;i<count;++i) {
                double rate{};
                for (std::size_t j=0;j<stage;++j) rate=std::fma(coefficients[stage][j],k[j][i],rate);
                candidate[i]=std::fma(step,rate,current[i]);
            }
            const auto instant=times[stage]==1.?t1:std::lerp(t0,t1,times[stage]);
            if (!sample(instant,candidate,k[stage])) return Status::InvalidReading;
        }
        double ratio{};
        for (std::size_t i=0;i<count;++i) {
            double difference{};
            for (std::size_t j=0;j<times.size();++j)
                difference=std::fma(coefficients[6][j]-lower[j],k[j][i],difference);
            local[i]=std::abs(step*difference);
            const auto bound=accuracy[i].Bound(current[i],candidate[i]);
            if (!std::isfinite(local[i]) || !std::isfinite(bound)) return Status::InvalidReading;
            ratio=(std::max)(ratio,local[i]/bound);
        }
        if (ratio<=1.) {
            if (!report.accepted || step<report.shortest) report.shortest=step;
            report.longest=(std::max)(report.longest,step);
            ++report.accepted;
            report.ratio=(std::max)(report.ratio,ratio);
            for (std::size_t i=0;i<count;++i) report.errors[i]=(std::max)(report.errors[i],local[i]);
            current.swap(candidate);
            if (last || offset+step>=duration) {
                state.swap(current);
                return Status::Finished;
            }
            k.front().swap(k.back());
            offset+=step;
        } else ++report.rejected;
        const double factor=ratio>0.?std::clamp(.9*std::pow(ratio,-.2),.1,4.):4.;
        step=(std::min)(maximum_step,step*factor);
    }
    return Status::Exhausted;
}

} // namespace worldloom::kernel::numerics
