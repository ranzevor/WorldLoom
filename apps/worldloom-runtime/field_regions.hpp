#pragma once

#include "typed_expression.hpp"
#include "population.hpp"
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include <type_traits>
#include <utility>

namespace worldloom::apps::computation {

class FieldRegions {
    using Scalar=typed::Scalar;
    using Value=core::Value;
    using Point=std::array<double,3>;
    using Index=std::size_t;
    struct Reference {
        kernel::PersistentIdentity entity;
        core::u32 field{};
    };
    enum class Geometry {Plane,Sphere,Torus,Disc};
    enum class Blend {Set,Add,Scale,Min,Max};
    struct Region {
        std::string id,category;
        Blend blend{};
        Point point{};
        double radius{},value{},feather{};
        Reference first{},second{},strength{},extent{};
        std::optional<kernel::WorldTime> start,end;
    };
    struct Influence {
        Index index{};
        Point center{};
        double radius{};
    };
    struct Node {
        Point minimum{},maximum{};
        Index begin{},end{},left{},right{};
    };

    Geometry geometry_{};
    double radius_{1};
    std::vector<Region> regions_;
    bool population_{};

    static std::string Text(const Value& obj,std::string_view key) {
        const auto* p=core::Member(obj,key);
        const auto* text=p ? std::get_if<std::string>(&p->data) : nullptr;
        return text ? *text : "";
    }
    static bool Integer(const Value& obj,std::string_view key,auto& out) {
        const auto* field=core::Member(obj,key);
        const auto* d=field ? std::get_if<core::Decimal>(&field->data) : nullptr;
        using T=std::remove_cvref_t<decltype(out)>;
        std::conditional_t<std::is_signed_v<T>,core::i64,core::u64> parsed{};
        if (!d || !core::ParseJsonInteger(d->text,parsed) || !std::in_range<T>(parsed)) return false;
        out=static_cast<T>(parsed);
        return true;
    }
    static bool Read(const Value& obj,std::string_view key,double& out) {
        const auto* field=core::Member(obj,key);
        Scalar scalar;
        if (!field || !typed::FromJson(*field,scalar) || !scalar.IsNumeric()) return false;
        out=typed::Real(scalar);
        return true;
    }
    static bool Allowed(const Value& obj,std::initializer_list<std::string_view> keys) {
        const auto* fields=std::get_if<Value::Object>(&obj.data);
        return fields && std::all_of(fields->begin(),fields->end(),[&](const auto& item) {
            return std::find(keys.begin(),keys.end(),item.first)!=keys.end();
        });
    }

    bool Position(double u,double v,Point& out) const {
        if (!std::isfinite(u) || !std::isfinite(v)) return false;
        if (geometry_==Geometry::Sphere || geometry_==Geometry::Torus) u-=std::floor(u);
        if (geometry_==Geometry::Torus) v-=std::floor(v);
        if (u<0 || u>1 || v<0 || v>1) return false;
        if (geometry_==Geometry::Sphere) {
            const double lon=(2*u-1)*std::numbers::pi,lat=(.5-v)*std::numbers::pi;
            const auto ring=v==0 || v==1 ? 0.0 : std::cos(lat);
            out={ring*std::cos(lon),std::sin(lat),ring*std::sin(lon)};
        } else {
            out={2*u-1,1-2*v,0};
            if (geometry_==Geometry::Disc && std::hypot(out[0],out[1])>=1) return false;
        }
        return true;
    }

    double Distance(const Point& a,const Point& b) const {
        const auto d=std::hypot(a[0]-b[0],a[1]-b[1],a[2]-b[2]);
        if (geometry_==Geometry::Sphere) return 2*std::asin((std::min)(1.0,d*.5));
        if (geometry_!=Geometry::Disc) return d;
        const auto norm=[](const Point& p){return (std::max)(1-p[0]*p[0]-p[1]*p[1],std::numeric_limits<double>::min());};
        return 2*std::asinh(d/(std::sqrt(norm(a))*std::sqrt(norm(b))));
    }

public:
    [[nodiscard]] bool Population() const noexcept {return population_;}
    [[nodiscard]] bool Configure(const Value& row,const std::string& projection,double radius,
                                  std::set<core::u32>& required,std::set<core::u64>& objects,std::string& error) {
        radius_=radius;
        geometry_=projection=="sphere" ? Geometry::Sphere : projection=="torus" ? Geometry::Torus :
            projection=="poincare" ? Geometry::Disc : Geometry::Plane;
        const auto* raw=core::Member(row,"regions");
        if (!raw) return true;
        const auto* list=std::get_if<Value::Array>(&raw->data);
        if (!list || list->size()>4096) return typed::Fail(error,"每个图层至多支持 4096 个局部区域");
        std::set<std::string> names;
        for (const auto& item:*list) {
            auto& region=regions_.emplace_back();
            region.id=Text(item,"id");
            const auto op=Text(item,"op");
            const auto* center=core::Member(item,"center");
            const auto* value=core::Member(item,"value");
            if (!Allowed(item,{"id","op","center","extent","value","feather","start","end"}) ||
                region.id.empty() || !core::ValidUtf8(region.id,96) || !names.insert(region.id).second ||
                !center || !value || !core::Member(item,"extent") ||
                (core::Member(item,"feather") && (!Read(item,"feather",region.feather) || region.feather<0 || region.feather>1)))
                return typed::Fail(error,"区域需要独立标识、中心、正半径和 0 至 1 的羽化比例");
            if (op=="set") region.blend=Blend::Set;
            else if (op=="add") region.blend=Blend::Add;
            else if (op=="scale") region.blend=Blend::Scale;
            else if (op=="min") region.blend=Blend::Min;
            else if (op=="max") region.blend=Blend::Max;
            else return typed::Fail(error,"区域处理支持 set、add、scale、min 和 max");
            if ((core::Member(item,"start") && !Integer(item,"start",region.start.emplace())) ||
                (core::Member(item,"end") && !Integer(item,"end",region.end.emplace())) ||
                (region.start && region.end && *region.end<=*region.start))
                return typed::Fail(error,"请按先后顺序指定生效时刻与失效时刻");
            if (Allowed(*center,{"u","v"})) {
                double u{},v{};
                if (!Read(*center,"u",u) || !Read(*center,"v",v) || !Position(u,v,region.point))
                    return typed::Fail(error,"区域中心在图层空间以外");
            } else {
                if (core::Member(*center,"population")) {
                    region.category=Text(*center,"population");
                    if (!Allowed(*center,{"population","x_field","y_field"}) || region.category.empty() ||
                        !core::ValidUtf8(region.category,96)) return typed::Fail(error,"区域需要指定新生对象的类别");
                    population_=true;
                } else {
                    if (!Allowed(*center,{"entity","x_field","y_field"}) ||
                        !Integer(*center,"entity",region.first.entity.value) || !region.first.entity.IsValid())
                        return typed::Fail(error,"跟随的对象无效");
                    region.second.entity=region.first.entity;
                    objects.insert(region.first.entity.value);
                }
                if (!Integer(*center,"x_field",region.first.field) || !Integer(*center,"y_field",region.second.field) ||
                    !region.first.field || !region.second.field) return typed::Fail(error,"请指定两个坐标属性");
                required.insert(region.first.field);
                required.insert(region.second.field);
            }
            const auto bind=[&](const Value& raw_ref,Reference& ref) {
                if (!Allowed(raw_ref,{"entity","field"}) || !Integer(raw_ref,"field",ref.field) || !ref.field) return false;
                if (core::Member(raw_ref,"entity")) {
                    if (!Integer(raw_ref,"entity",ref.entity.value) || !ref.entity.IsValid()) return false;
                    objects.insert(ref.entity.value);
                } else if (!region.first.field) return false;
                required.insert(ref.field);
                return true;
            };
            if (Read(item,"extent",region.radius)) {
                region.radius/=radius_;
                if (!std::isfinite(region.radius) || region.radius<=0) return typed::Fail(error,"区域半径需要为正数");
            } else if (!bind(*core::Member(item,"extent"),region.extent)) return typed::Fail(error,"区域半径引用无效");
            if (!Read(item,"value",region.value) && !bind(*value,region.strength))
                return typed::Fail(error,"区域值需要数值或对象数值属性");
        }
        return true;
    }

    [[nodiscard]] bool References(const std::map<core::u32,std::string>& fields,const std::set<core::u64>& entities,
                                   std::string& error) const {
        for (const auto& region:regions_) for (const auto& ref:{region.first,region.second,region.strength,region.extent}) {
            if (!ref.field) continue;
            const auto found=fields.find(ref.field);
            if ((ref.entity.IsValid() && !entities.contains(ref.entity.value)) || found==fields.end() || (found->second!="real" && found->second!="int"))
                return typed::Fail(error,"区域「"+region.id+"」的坐标或强度需要现有对象的数值属性");
        }
        return true;
    }

    // Conservative bounds in the embedding space. Exact metric distance is
    // evaluated only at leaves. The ordered blend is independent of tree shape.
    class Frame {
        const FieldRegions* source_{};
        std::vector<Influence> points_;
        std::vector<Node> nodes_;
        std::vector<std::pair<Index,double>> hits_;
        struct Instance {Index region; core::u64 entity; double strength,reach;};
        std::vector<Instance> instances_;
        Index Build(Index begin,Index end) {
            const Index index=nodes_.size();
            Node node;
            node.begin=begin;
            node.end=end;
            node.minimum.fill((std::numeric_limits<double>::max)());
            node.maximum.fill((std::numeric_limits<double>::lowest)());
            for (Index i=begin;i<end;++i) for (Index j=0;j<3;++j) {
                const auto& p=points_[i];
                node.minimum[j]=(std::min)(node.minimum[j],p.center[j]-p.radius);
                node.maximum[j]=(std::max)(node.maximum[j],p.center[j]+p.radius);
            }
            nodes_.push_back(node);
            if (end-begin>8) {
                Index axis{};
                for (Index j=1;j<3;++j)
                    if (node.maximum[j]-node.minimum[j]>node.maximum[axis]-node.minimum[axis]) axis=j;
                const auto middle=begin+(end-begin)/2;
                using Offset=std::vector<Influence>::difference_type;
                std::nth_element(points_.begin()+static_cast<Offset>(begin),points_.begin()+static_cast<Offset>(middle),
                    points_.begin()+static_cast<Offset>(end),[axis](const auto& a,const auto& b){return a.center[axis]<b.center[axis];});
                const auto left=Build(begin,middle),right=Build(middle,end);
                nodes_[index].left=left;
                nodes_[index].right=right;
            }
            return index;
        }
        void Visit(Index index,const Point& location) {
            const auto& node=nodes_[index];
            for (Index j=0;j<3;++j) if (location[j]<node.minimum[j] || location[j]>node.maximum[j]) return;
            if (node.left) {Visit(node.left,location);Visit(node.right,location);return;}
            for (Index i=node.begin;i<node.end;++i) {
                const auto& item=points_[i];
                const auto distance=source_->Distance(item.center,location);
                if (distance<=item.radius) hits_.emplace_back(item.index,distance/item.radius);
            }
        }
    public:
        bool Prepare(const FieldRegions& source,const kernel::WorldSnapshot& snapshot,std::string& error) {
            source_=&source;
            points_.clear();
            nodes_.clear();
            instances_.clear();
            using Identity=kernel::PersistentIdentity;
            const auto read=[&](const Reference& ref,Identity subject,double& number) {
                const auto value=snapshot.ReadField(ref.entity.IsValid()?ref.entity:subject,ref.field);
                if (!value || !value->IsNumeric() || !typed::Valid(*value)) return false;
                number=typed::Real(*value);
                return true;
            };
            std::map<std::string,std::vector<Identity>,std::less<>> occupied;
            if (source.population_) {
                for (auto it=snapshot.entities.lower_bound(Identity{population::first_identity});
                     it!=snapshot.entities.end();++it) {
                    const auto& entity=it->second;
                    if (population::Generated(entity) && !population::Retired(entity))
                        occupied[population::Text(entity,population::category_field)].push_back(it->first);
                }
            }
            for (Index i=0;i<source.regions_.size();++i) {
                const auto& region=source.regions_[i];
                if ((region.start && snapshot.time<*region.start) || (region.end && snapshot.time>=*region.end)) continue;
                const auto add=[&](Identity subject) {
                    const auto fail=[&](const std::string& cause) {
                        return typed::Fail(error,"区域「"+region.id+"」"+
                            (subject.IsValid()?"对象 "+std::to_string(subject.value)+" ":std::string{})+cause);
                    };
                    double reach=region.radius;
                    if (region.extent.field) {
                        if (!read(region.extent,subject,reach) || reach<0) return fail("缺少有效的作用半径");
                        if (reach==0) return true;
                        reach/=source.radius_;
                        if (!std::isfinite(reach) || reach==0) return fail("作用半径超出可表示范围");
                    }
                    auto center=region.point;
                    if (region.first.field) {
                        double x{},y{};
                        const bool sphere=source.geometry_==Geometry::Sphere;
                        if (!read(region.first,subject,x) || !read(region.second,subject,y) ||
                            !source.Position(.5+x/(sphere?360000:source.radius_*2),
                                             .5-y/(sphere?180000:source.radius_*2),center))
                            return fail("无法定位中心");
                    }
                    double value=region.value;
                    if (region.strength.field && !read(region.strength,subject,value)) return fail("无法读取作用值");
                    const auto slot=instances_.size();
                    instances_.push_back({i,subject.value,value,reach});
                    const int wrap=source.geometry_==Geometry::Torus ? 1 : 0;
                    for (int dx=-wrap;dx<=wrap;++dx) for (int dy=-wrap;dy<=wrap;++dy) {
                        Point at{center[0]+2*dx,center[1]+2*dy,center[2]};
                        if (std::abs(at[0])>1+reach || std::abs(at[1])>1+reach) continue;
                        points_.push_back({slot,at,reach});
                    }
                    return true;
                };
                if (region.category.empty()) {
                    if (!add(region.first.entity)) return false;
                } else if (const auto it=occupied.find(region.category);it!=occupied.end()) {
                    for (const auto subject:it->second) if (!add(subject)) return false;
                }
            }
            if (!points_.empty()) Build(0,points_.size());
            return true;
        }

        bool Apply(double u,double v,Scalar& scalar,std::string& error,Value::Array* trace=nullptr) {
            if (nodes_.empty()) return true;
            Point point{};
            if (!source_->Position(u,v,point)) return typed::Fail(error,"采样位置不在图层范围内");
            hits_.clear();
            Visit(0,point);
            std::sort(hits_.begin(),hits_.end());
            Index last=instances_.size();
            for (const auto& [index,distance]:hits_) {
                if (index==last) continue;
                last=index;
                const auto& instance=instances_[index];
                const auto& region=source_->regions_[instance.region];
                double weight=1;
                if (region.feather>0 && distance>1-region.feather) {
                    const auto x=std::clamp((1-distance)/region.feather,0.0,1.0);
                    weight=x*x*(3-2*x);
                }
                const auto initial=typed::Real(scalar);
                const auto target=region.blend==Blend::Set ? instance.strength : region.blend==Blend::Add ?
                    initial+instance.strength : region.blend==Blend::Min ? (std::min)(initial,instance.strength) :
                    region.blend==Blend::Max ? (std::max)(initial,instance.strength) : initial*instance.strength;
                scalar=Scalar(std::lerp(initial,target,weight));
                if (!typed::Valid(scalar)) return typed::Fail(error,"区域「"+region.id+"」的计算值超出有限数值范围");
                if (trace) trace->emplace_back(Value::Object{{"region",Value(region.id)},
                    {"source",instance.entity ? Value(std::to_string(instance.entity)) : Value{}},
                    {"extent",typed::ToJson(Scalar(instance.reach*source_->radius_))},{"strength",typed::ToJson(Scalar(instance.strength))},
                    {"weight",typed::ToJson(Scalar(weight))},{"before",typed::ToJson(Scalar(initial))},
                    {"after",typed::ToJson(scalar)}});
            }
            return true;
        }
    };
};

} // namespace worldloom::apps::computation
