#pragma once

#include "population.hpp"
#include "typed_expression.hpp"
#include <worldloom/core/common_schema.hpp>
#include <worldloom/driver/spherical_geometry.hpp>
#include <worldloom/package/objective.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <limits>
#include <numbers>
#include <queue>
#include <functional>

namespace worldloom::apps::spatial {

using core::Value;
using core::u32;
using core::u64;
using kernel::PersistentIdentity;
using kernel::WorldSnapshot;
namespace typed=worldloom::apps::computation::typed;

struct Neighborhood {
    enum class Metric {Plane,Torus,Sphere,Disc};
    Metric metric{};
    u32 x{},y{},z{},maximum{},where{};
    double reach{},radius{1},width{},height{};
    bool include_self{},generated_only{};
    std::string comparison;
    Value condition;
    std::string id;

    static bool ReadPositive(const Value& value,std::string_view key,double& out) {
        const auto* raw=core::Member(value,key);
        typed::Scalar number;
        if (!raw || !typed::FromJson(*raw,number) || !number.IsNumeric()) return false;
        out=typed::Real(number);
        return std::isfinite(out) && out>0;
    }
    static bool Number(const Value& value,std::string_view key,u32& out) {
        const auto* raw=core::Member(value,key);
        if (!raw) return false;
        const auto* encoded=std::get_if<core::Decimal>(&raw->data);
        const auto* text=std::get_if<std::string>(&raw->data);
        u64 n{};
        if ((!encoded && !text) || !core::ParseJsonInteger(encoded?encoded->text:*text,n) || !n ||
            !std::in_range<u32>(n)) return false;
        out=static_cast<u32>(n);
        return true;
    }
    bool Read(const Value& value,std::string& error) {
        std::string type;
        if (!core::common_detail::ReadString(value,"metric",type) || !Number(value,"x_field",x) ||
            !Number(value,"y_field",y) || x==y || !ReadPositive(value,"distance",reach) ||
            (core::Member(value,"z_field") && (type!="plane" || !Number(value,"z_field",z) || x==z || y==z)) ||
            (core::Member(value,"limit") && !Number(value,"limit",maximum)) ||
            (core::Member(value,"include_self") && !core::common_detail::ReadBool(value,"include_self",include_self)) ||
            (core::Member(value,"generated_only") && !core::common_detail::ReadBool(value,"generated_only",generated_only)))
            return typed::Fail(error,"请填写不同的坐标属性、正距离和可选的最近对象数量");
        for (const auto& [key,_]:std::get<Value::Object>(value.data))
            if (key!="id" && key!="metric" && key!="x_field" && key!="y_field" && key!="z_field" &&
                key!="distance" && key!="limit" && key!="include_self" && key!="generated_only" && key!="where" &&
                !(key=="radius" && (type=="sphere" || type=="poincare")) &&
                !((key=="width" || key=="height") && type=="torus"))
                return typed::Fail(error,"当前空间邻域不使用参数 "+key);
        if (type=="sphere" || type=="poincare") {
            metric=type=="sphere"?Metric::Sphere:Metric::Disc;
            if (!ReadPositive(value,"radius",radius)) return typed::Fail(error,"球面和庞加莱圆盘需要正半径");
        } else if (type=="torus") {
            metric=Metric::Torus;
            if (!ReadPositive(value,"width",width) || !ReadPositive(value,"height",height))
                return typed::Fail(error,"环面需要正的横向和纵向周期");
        } else if (type!="plane") return typed::Fail(error,"未知的空间距离度量");
        if (const auto* rule=core::Member(value,"where")) {
            if (!Number(*rule,"field",where) || !core::Member(*rule,"value") ||
                !core::common_detail::ReadString(*rule,"op",comparison) ||
                (comparison!="eq" && comparison!="ne" && comparison!="lt" && comparison!="gt" &&
                 comparison!="lte" && comparison!="gte"))
                return typed::Fail(error,"空间筛选需要属性、比较方式和目标值");
            condition=*rule;
        }
        return true;
    }
    bool References(const std::map<u32,std::string>& types,std::string& error) const {
        for (const auto field:{x,y,z}) if (field) {
            const auto it=types.find(field);
            if (it==types.end() || (it->second!="int" && it->second!="real"))
                return typed::Fail(error,"邻域坐标必须是可见的数值属性");
        }
        if (where && !types.contains(where)) return typed::Fail(error,"找不到邻域筛选属性");
        return true;
    }
};

struct Match {
    double distance{};
    u64 entity{};
    bool operator<(const Match& other) const noexcept {
        return distance!=other.distance?distance<other.distance:entity<other.entity;
    }
};

// A vantage point tree indexes the metric itself. Seam wrapping and curvature
// are properties of the distance function, including during branch pruning.
class SpatialIndex {
    using Metric=Neighborhood::Metric;
    struct Point {
        u64 id{};
        double x{},y{},z{},split{};
    };
    std::vector<Point> points_;
    Neighborhood spec_;

    bool Locate(const kernel::EntityState& item,Point& point) const {
        const auto read=[&](u32 field,double& number) {
            const auto at=item.fields.find(field);
            if (at==item.fields.end() || !at->second.IsNumeric() || !typed::Valid(at->second)) return false;
            number=typed::Real(at->second);
            return std::isfinite(number);
        };
        point.id=item.identity.value;
        if (!read(spec_.x,point.x) || !read(spec_.y,point.y) || (spec_.z && !read(spec_.z,point.z))) return false;
        if (spec_.metric==Metric::Sphere) {
            if (std::abs(point.y)>90000.) return false;
            point.x=std::remainder(point.x,360000.)*std::numbers::pi/180000.;
            point.y*=std::numbers::pi/180000.;
        } else if (spec_.metric==Metric::Disc) {
            if (std::hypot(point.x,point.y)>=1.) return false;
        } else if (spec_.metric==Metric::Torus) {
            point.x=std::remainder(point.x,spec_.width);
            point.y=std::remainder(point.y,spec_.height);
        }
        return true;
    }
    double Distance(const Point& a,const Point& b) const noexcept {
        const double dx=a.x-b.x,dy=a.y-b.y;
        if (spec_.metric==Metric::Sphere)
            return spec_.radius*driver::sphere::Separation({a.y,a.x},{b.y,b.x});
        if (spec_.metric==Metric::Torus)
            return std::hypot(std::remainder(dx,spec_.width),std::remainder(dy,spec_.height));
        if (spec_.metric==Metric::Disc) {
            const auto scale=[](const Point& p){const auto r=std::hypot(p.x,p.y);return (1-r)*(1+r);};
            return 2*spec_.radius*std::asinh(std::hypot(dx,dy)/std::sqrt(scale(a)*scale(b)));
        }
        return std::hypot(dx,dy,a.z-b.z);
    }
    bool Partition(std::size_t begin,std::size_t end) {
        if (end-begin<2) return true;
        const auto middle=begin+(end-begin)/2;
        auto& pivot=points_[begin];
        std::swap(pivot,points_[middle]);
        for (auto i=begin+1;i<end;++i) {
            points_[i].split=Distance(pivot,points_[i]);
            if (!std::isfinite(points_[i].split)) return false;
        }
        using Offset=std::vector<Point>::difference_type;
        std::nth_element(points_.begin()+static_cast<Offset>(begin+1),points_.begin()+static_cast<Offset>(middle),
            points_.begin()+static_cast<Offset>(end),[](const auto& a,const auto& b) {
                return a.split!=b.split?a.split<b.split:a.id<b.id;
            });
        pivot.split=points_[middle].split;
        return Partition(begin+1,middle) && Partition(middle,end);
    }
public:
    bool Build(const Neighborhood& spec,const WorldSnapshot& snapshot,std::string& error,
               const std::function<bool(u64)>& visible={}) {
        spec_=spec;
        points_.clear();
        for (const auto& [_,entity]:snapshot.entities) {
            if (visible && !visible(entity.identity.value)) continue;
            if (population::Retired(entity) || (spec.generated_only && !population::Generated(entity))) continue;
            if (spec.where) {
                const auto at=entity.fields.find(spec.where);
                if (at==entity.fields.end()) continue;
                const auto matched=package::Objective::Compare(at->second,spec.condition,spec.comparison);
                if (!matched) return typed::Fail(error,"空间筛选条件与对象值的类型不符");
                if (!matched->satisfied) continue;
            }
            Point p;
            if (!entity.fields.contains(spec.x) || !entity.fields.contains(spec.y) ||
                (spec.z && !entity.fields.contains(spec.z))) continue;
            if (!Locate(entity,p)) return typed::Fail(error,"对象 "+std::to_string(entity.identity.value)+" 的坐标不属于当前空间");
            points_.push_back(p);
        }
        if (!Partition(0,points_.size())) return typed::Fail(error,"空间尺度超出计算范围");
        return true;
    }

    bool Find(const WorldSnapshot& state,PersistentIdentity id,std::vector<Match>& output,std::string& error) const {
        output.clear();
        Point origin;
        const auto at=state.entities.find(id);
        if (at==state.entities.end() || population::Retired(at->second) || !Locate(at->second,origin))
            return typed::Fail(error,"无法读取邻域中心的对象坐标");
        std::priority_queue<Match> nearest;
        const auto limit=[&](){return spec_.maximum && nearest.size()>=spec_.maximum?
            (std::min)(nearest.top().distance,spec_.reach):spec_.reach;};
        const auto visit=[&](auto&& self,std::size_t first,std::size_t end)->bool {
            if (first==end) return true;
            const auto& p=points_[first];
            const double d=Distance(origin,p);
            if (!std::isfinite(d)) return false;
            if (d<=limit() && (spec_.include_self || p.id!=id.value)) {
                nearest.push({d,p.id});
                if (spec_.maximum && nearest.size()>spec_.maximum) nearest.pop();
            }
            if (end-first==1) return true;
            const auto mid=first+(end-first)/2;
            const double delta=d-p.split;
            const double margin=32*std::numeric_limits<double>::epsilon()*(std::max)({1.,d,p.split});
            const auto inside=[&](){return delta>limit()+margin || self(self,first+1,mid);};
            const auto outside=[&](){return -delta>limit()+margin || self(self,mid,end);};
            return delta<0?inside() && outside():outside() && inside();
        };
        if (!visit(visit,0,points_.size())) return typed::Fail(error,"邻域距离超出数值范围");
        output.resize(nearest.size());
        for (std::size_t i=output.size();i;--i) {output[i-1]=nearest.top();nearest.pop();}
        return true;
    }
};

} // namespace worldloom::apps::spatial
