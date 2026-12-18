#pragma once

#include "worldloom/driver/spherical_geometry.hpp"
#include <compare>
#include <complex>
#include <optional>
#include <string_view>

namespace worldloom::driver::chart {

// Coordinates are normalized in the projection. Distances and areas use the
// metric of the layer, independent of the size and shape of a view.
struct Point {
    double u{},v{};
    auto operator<=>(const Point&) const=default;
};
struct Rectangle {double left{},top{},right{},bottom{};};
enum class Metric {Plane,Torus,Sphere,Poincare};

inline std::optional<Metric> Geometry(std::string_view projection) {
    if (projection=="plane") return Metric::Plane;
    if (projection=="torus") return Metric::Torus;
    if (projection=="sphere") return Metric::Sphere;
    if (projection=="poincare") return Metric::Poincare;
    return {};
}

inline std::complex<double> Disc(Point value) {return {2*value.u-1,1-2*value.v};}
inline sphere::Position Globe(Point point) {
    return {(.5-point.v)*std::numbers::pi,(2*point.u-1)*std::numbers::pi};
}
inline bool Inside(Metric metric,Point p) {
    return p.u>=0 && p.u<=1 && p.v>=0 && p.v<=1 &&
        (metric!=Metric::Poincare || std::norm(Disc(p))<1);
}


struct Course {
    Point point;
    double bearing{};
};

inline double Wrap(double n) noexcept {return n-std::floor(n);}

// Bearing is in radians, positive clockwise from local north. A projected
// unit on the plane and torus spans two radii, as in Segment and Area.
inline std::optional<Course> Travel(Metric metric,Point from,double bearing,double distance,double radius) {
    if (!Inside(metric,from) || !std::isfinite(bearing) || !std::isfinite(distance) ||
        !std::isfinite(radius) || radius<=0) return {};
    const auto angle=distance/radius;
    if (!std::isfinite(angle)) return {};
    if (distance==0) return Course{from,bearing};
    if (metric==Metric::Sphere) {
        const auto final=sphere::Travel({Globe(from),bearing},angle);
        return Course{{Wrap(.5+final.position.longitude/(2*std::numbers::pi)),
                       std::clamp(.5-final.position.latitude/std::numbers::pi,0.,1.)},final.bearing};
    }
    Point to{};
    if (metric==Metric::Poincare) {
        const auto z=Disc(from);
        const auto direction=std::complex<double>{std::sin(bearing),std::cos(bearing)};
        const auto step=std::tanh(.5*angle)*direction;
        const auto denominator=1.+std::conj(z)*step;
        if (std::abs(step)>=1. || std::norm(denominator)==0) return {};
        const auto point=(z+step)/denominator;
        to={.5+.5*point.real(),.5-.5*point.imag()};
        // The inverse disc translation rotates a tangent by -2 arg(denominator).
        bearing+=2*std::arg(denominator);
    } else {
        to={from.u+.5*angle*std::sin(bearing),from.v-.5*angle*std::cos(bearing)};
        if (metric==Metric::Torus) to={Wrap(to.u),Wrap(to.v)};
    }
    if (!Inside(metric,to)) return {};
    return Course{to,bearing};
}

inline std::optional<double> InitialCourse(Metric metric,Point from,Point to) {
    if (!Inside(metric,from) || !Inside(metric,to)) return {};
    double east=to.u-from.u,north=from.v-to.v;
    if (metric==Metric::Sphere) {
        const auto a=Globe(from),b=Globe(to);
        const auto meridian=std::remainder(b.longitude-a.longitude,2*std::numbers::pi);
        east=std::sin(meridian)*std::cos(b.latitude);
        north=std::cos(a.latitude)*std::sin(b.latitude)-
            std::sin(a.latitude)*std::cos(b.latitude)*std::cos(meridian);
        if (std::hypot(east,north)<1e-15) return {};
    } else if (metric==Metric::Poincare) {
        const auto a=Disc(from),b=Disc(to);
        const auto delta=(b-a)/(1.-std::conj(a)*b);
        east=delta.real();
        north=delta.imag();
    } else if (metric==Metric::Torus) {
        east=std::remainder(east,1.);
        north=std::remainder(north,1.);
    }
    if (east==0 && north==0) return {};
    return std::atan2(east,north);
}

class Segment {
    Metric metric_;
    Point a_,b_;
    double du_{},dv_{},arc_{},bearing_{};
    static Point Hyperbolic(Point a,Point b,double scalar) {
        const auto start=Disc(a),end=Disc(b);
        const auto direction=(end-start)/(1.-std::conj(start)*end);
        if (std::abs(direction)==0) return a;
        const auto delta=direction*(std::tanh(scalar)/std::abs(direction));
        const auto result=(start+delta)/(1.+std::conj(start)*delta);
        return {(.5+.5*result.real()),(.5-.5*result.imag())};
    }
public:
    Segment(Metric metric,Point a,Point b):metric_(metric),a_(a),b_(b) {
        if (metric==Metric::Sphere) {
            const auto start=Globe(a),end=Globe(b);
            const auto lon=end.longitude-start.longitude;
            const double east=std::sin(lon)*std::cos(end.latitude);
            const double north=std::cos(start.latitude)*std::sin(end.latitude)
                -std::sin(start.latitude)*std::cos(end.latitude)*std::cos(lon);
            const double dot=std::sin(start.latitude)*std::sin(end.latitude)
                +std::cos(start.latitude)*std::cos(end.latitude)*std::cos(lon);
            bearing_=std::atan2(east,north);
            const double sine=std::hypot(east,north);
            arc_=sine<1.e-15?(dot<0?std::numbers::pi:0.):std::atan2(sine,dot);
        } else if (metric==Metric::Poincare) {
            const auto start=Disc(a),end=Disc(b);
            arc_=2*std::asinh(std::abs(end-start)/std::sqrt((1-std::norm(start))*(1-std::norm(end))));
        } else {
            du_=b.u-a.u;
            dv_=b.v-a.v;
            if (metric==Metric::Torus) {
                du_=std::remainder(du_,1.);
                dv_=std::remainder(dv_,1.);
            }
            arc_=2*std::hypot(du_,dv_);
        }
    }
    [[nodiscard]] bool Ambiguous() const {return metric_==Metric::Sphere && arc_==std::numbers::pi;}
    [[nodiscard]] double Length(double radius) const {return radius*arc_;}
    [[nodiscard]] Point At(double fraction) const {
        if (fraction<=0) return a_;
        if (fraction>=1) return b_;
        if (metric_==Metric::Sphere) {
            const auto p=sphere::Travel({Globe(a_),bearing_},fraction*arc_).position;
            return {.5+p.longitude/(2*std::numbers::pi),std::clamp(.5-p.latitude/std::numbers::pi,0.,1.)};
        }
        if (metric_==Metric::Poincare)
            return fraction<.5?Hyperbolic(a_,b_,fraction*arc_/2):Hyperbolic(b_,a_,(1-fraction)*arc_/2);
        Point p{a_.u+fraction*du_,a_.v+fraction*dv_};
        if (metric_==Metric::Torus) {p.u-=std::floor(p.u);p.v-=std::floor(p.v);}
        return p;
    }
};

inline bool Bounded(Metric metric,const Rectangle& box) {
    return box.left<box.right && box.top<box.bottom &&
        Inside(metric,{box.left,box.top}) && Inside(metric,{box.right,box.bottom}) &&
        Inside(metric,{box.right,box.top}) && Inside(metric,{box.left,box.bottom});
}

inline double Area(Metric metric,double radius,const Rectangle& r) {
    const auto width=r.right-r.left,height=r.bottom-r.top;
    if (metric==Metric::Sphere)
        return 4*std::numbers::pi*radius*radius*width*std::sin((r.bottom+r.top)*std::numbers::pi/2)*
            std::sin(height*std::numbers::pi/2);
    if (metric!=Metric::Poincare) return 4*radius*radius*width*height;
    // The area form of the Poincare disc is 4R²/(1-|z|²)². Its integral
    // is the outward flux of 2R² z/(1-|z|²) across the rectangle.
    const double x0=2*r.left-1,x1=2*r.right-1,y0=2*r.top-1,y1=2*r.bottom-1;
    const auto primitive=[](double normal,double start,double end) {
        const auto rim=std::sqrt((1-normal)*(1+normal));
        const double t=(end-start)*rim/(rim*rim-start*end);
        if (t<1.) return normal/rim*std::atanh(t);
        // Near a pair of opposite boundary points t may round to one.
        const auto at=[rim](double x) {
            return std::asinh(x/std::sqrt((rim-x)*(rim+x)));
        };
        return normal*(at(end)-at(start))/rim;
    };
    const double flux=primitive(x1,y0,y1)-primitive(x0,y0,y1)+primitive(y1,x0,x1)-primitive(y0,x0,x1);
    if (flux>0 && std::isfinite(flux)) return 2*radius*radius*flux;
    const auto gap=1-std::norm(Disc({(r.left+r.right)/2,(r.top+r.bottom)/2}));
    return 16*radius*radius*width*height/(gap*gap);
}

} // namespace worldloom::driver::chart
