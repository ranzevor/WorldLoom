#pragma once

#include "worldloom/driver/chart_geometry.hpp"

#include <array>
#include <cstddef>
#include <limits>
#include <numeric>
#include <queue>
#include <span>
#include <tuple>
#include <vector>

namespace worldloom::driver::chart {

enum class Resolution { Complete, Depth, Budget, Precision, Ambiguous, Empty, Interrupted };

struct Statistics {
    double minimum=std::numeric_limits<double>::infinity();
    double maximum=-std::numeric_limits<double>::infinity();
    double mean{},weight{},second{};
    std::size_t evaluations{};

    void Observe(double value) {
        minimum=(std::min)(minimum,value);
        maximum=(std::max)(maximum,value);
        ++evaluations;
    }

    void Include(double value,double mass) {
        const auto delta=value-mean;
        weight+=mass;
        mean+=delta*(mass/weight);
        second+=delta*(value-mean)*mass;
    }

    [[nodiscard]] double Deviation() const {return std::sqrt((std::max)(0.,second/weight));}
};

struct Traverse {
    struct Sample {Point location;double distance,value;};
    double length{};
    Statistics stats;
    std::vector<Sample> values;
    std::vector<double> stations;

    template<class Reader>
    Resolution Along(Metric metric,double radius,std::span<const Point> stops,std::size_t samples,Reader&& read) {
        if (samples<2 || stops.size()<2) return Resolution::Empty;
        std::vector<Segment> route;
        std::vector<double> ends;
        stations.push_back(0);
        for (std::size_t i=1;i<stops.size();++i) {
            const Segment segment(metric,stops[i-1],stops[i]);
            if (segment.Ambiguous()) return Resolution::Ambiguous;
            if (const double arc=segment.Length(radius); arc>0) {
                if (arc+length<=length || !std::isfinite(arc+length)) return Resolution::Precision;
                route.push_back(segment);
                length+=arc;
                ends.push_back(length);
            }
            stations.push_back(length);
        }
        if (route.empty()) return Resolution::Empty;
        values.reserve(samples);
        std::size_t segment{};
        for (std::size_t i=0;i<samples;++i) {
            const double distance=length*(static_cast<double>(i)/static_cast<double>(samples-1));
            while (ends[segment]<distance && segment+1<route.size()) ++segment;
            const auto start=segment?ends[segment-1]:0.;
            const auto point=route[segment].At((distance-start)/(ends[segment]-start));
            double value{};
            if (!read(point,value)) return Resolution::Interrupted;
            stats.Observe(value);
            // Equal arc-length intervals. Endpoints contribute half of one interval.
            stats.Include(value,i==0 || i+1==samples?.5:1.);
            values.push_back({point,distance,value});
        }
        return Resolution::Complete;
    }
};

struct Survey {
    struct Settings {
        unsigned min_depth{3},max_depth{12};
        std::size_t budget{16384};
        double tolerance{};
    };
    Statistics stats;
    unsigned deepest{};
    std::size_t cells{},unresolved{};
    double area{},discrepancy{},unresolved_area{};

    template<class Reader>
    Resolution Integrate(Metric metric,double radius,const Rectangle& box,const Settings& limits,Reader&& read) {
        struct Sample {Rectangle cell;double value{},mass{};};
        struct Partition {
            std::array<Sample,4> children;
            unsigned depth{};
            double delta{},mass{};
            std::size_t sequence{};
            [[nodiscard]] auto Rank(unsigned minimum) const {
                return std::tuple{depth<minimum?minimum-depth:0u,delta*mass,
                    std::numeric_limits<std::size_t>::max()-sequence};
            }
        };
        const auto before=[&](const Partition& a,const Partition& b) {
            return a.Rank(limits.min_depth)<b.Rank(limits.min_depth);
        };
        std::priority_queue<Partition,std::vector<Partition>,decltype(before)> work(before);
        const auto center=[](const Rectangle& r) {
            return Point{std::midpoint(r.left,r.right),std::midpoint(r.top,r.bottom)};
        };
        const auto finish=[&](const Partition& leaf,bool limited) {
            for (const auto& cell:leaf.children) stats.Include(cell.value,cell.mass);
            cells+=4;
            discrepancy+=leaf.delta*leaf.mass;
            if (limited) {unresolved_area+=leaf.mass;++unresolved;}
        };
        area=Area(metric,radius,box);
        if (!(area>0) || !std::isfinite(area)) return Resolution::Precision;
        const auto split=[&](const Sample& parent,unsigned depth) {
            const auto [left,top,right,bottom]=parent.cell;
            const auto [x,y]=center(parent.cell);
            if (x<=left || x>=right || y<=top || y>=bottom) return Resolution::Precision;
            Partition leaf{};
            leaf.mass=parent.mass;
            leaf.depth=depth;
            leaf.sequence=stats.evaluations;
            leaf.children[0].cell={left,top,x,y};
            leaf.children[1].cell={x,top,right,y};
            leaf.children[2].cell={left,y,x,bottom};
            leaf.children[3].cell={x,y,right,bottom};
            double mass{};
            for (auto& next:leaf.children) {
                next.mass=Area(metric,radius,next.cell);
                if (!(next.mass>0) || !std::isfinite(next.mass)) return Resolution::Precision;
                mass+=next.mass;
                if (!read(center(next.cell),next.value)) return Resolution::Interrupted;
                stats.Observe(next.value);
            }
            // Integrate with local metric weights while conserving the mass of every parent.
            for (auto& next:leaf.children) {
                next.mass=parent.mass*(next.mass/mass);
                if (!(next.mass>0)) return Resolution::Precision;
                leaf.delta+=std::abs(next.value-parent.value)*(next.mass/parent.mass);
            }
            deepest=(std::max)(depth,deepest);
            if (depth>=limits.min_depth && leaf.delta<=limits.tolerance) finish(leaf,false);
            else if (depth>=limits.max_depth) finish(leaf,true);
            else work.push(leaf);
            return Resolution::Complete;
        };
        Sample root{box,0,area};
        if (!read(center(box),root.value)) return Resolution::Interrupted;
        stats.Observe(root.value);
        if (const auto status=split(root,1);status!=Resolution::Complete) return status;
        while (!work.empty() && stats.evaluations+16<=limits.budget) {
            const auto next=work.top();
            work.pop();
            for (const auto& part:next.children) {
                const auto status=split(part,next.depth+1);
                if (status!=Resolution::Complete) return status;
            }
        }
        const bool exhausted=!work.empty();
        while (!work.empty()) {finish(work.top(),true);work.pop();}
        discrepancy/=area;
        return exhausted?Resolution::Budget:unresolved?Resolution::Depth:Resolution::Complete;
    }
};

} // namespace worldloom::driver::chart
