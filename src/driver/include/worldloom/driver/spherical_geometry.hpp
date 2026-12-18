#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

namespace worldloom::driver::sphere {

// Angular arguments are radians. Longitude is east-positive and course is
// clockwise from local north. The distance travelled is central angle times radius.
struct Position { double latitude, longitude; };
struct Course { Position position; double bearing; };

[[nodiscard]] inline Course Travel(Course origin, double angle) noexcept {
    const auto [lat,lon]=origin.position;
    angle=std::remainder(angle,2*std::numbers::pi);
    if (angle==0) return {{lat,std::remainder(lon,2*std::numbers::pi)},origin.bearing};
    const double c=std::cos(lat), s=std::sin(lat);
    const double north=std::cos(origin.bearing), east=std::sin(origin.bearing);
    const double u=std::cos(angle), v=std::sin(angle);
    // Rotate both the position and its tangent in the great-circle plane.
    // Work in a frame whose zero meridian passes through the departure point.
    const double x=c*u-s*north*v, y=east*v, z=s*u+c*north*v;
    const double dx=-c*v-s*north*u, dy=east*u, dz=-s*v+c*north*u;
    const double h=std::hypot(x,y);
    const double delta=h<1e-14 ? std::atan2(-dy,-dx) : std::atan2(y,x);
    const double a=std::cos(delta), b=std::sin(delta);
    return {{std::atan2(z,h),std::remainder(lon+delta,2*std::numbers::pi)},
            std::atan2(dy*a-dx*b,dz*h-(dx*a+dy*b)*z)};
}

[[nodiscard]] inline double Separation(Position a, Position b) noexcept {
    const auto lon=std::remainder(b.longitude-a.longitude,2*std::numbers::pi);
    const auto x=std::cos(b.latitude)*std::sin(lon);
    const auto y=std::cos(a.latitude)*std::sin(b.latitude)-std::sin(a.latitude)*std::cos(b.latitude)*std::cos(lon);
    const auto z=std::sin(a.latitude)*std::sin(b.latitude)+std::cos(a.latitude)*std::cos(b.latitude)*std::cos(lon);
    return std::atan2(std::hypot(x,y),z);
}

// Circular orbit, phase measured from the ascending equinox. Each light
// source has its own orbital phase, tilt and substellar meridian.
[[nodiscard]] inline double Declination(double tilt, double phase) noexcept {
    return std::asin(std::sin(tilt)*std::sin(phase));
}

[[nodiscard]] inline double Elevation(Position observer, double declination, double hour_at_zero) noexcept {
    const double height=std::sin(observer.latitude)*std::sin(declination)+
        std::cos(observer.latitude)*std::cos(declination)*std::cos(hour_at_zero+observer.longitude);
    return std::asin(std::clamp(height,-1.,1.));
}

} // namespace worldloom::driver::sphere
