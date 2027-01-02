#pragma once

#include "physics/Vec3.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace rpge::physics {

struct ScalarCurvePoint { double input=0.0, output=1.0; };

class ScalarCurve {
public:
    ScalarCurve() = default;
    explicit ScalarCurve(std::vector<ScalarCurvePoint> points) { setPoints(std::move(points)); }

    bool setPoints(std::vector<ScalarCurvePoint> points) {
        for(const auto& p:points)
            if(!std::isfinite(p.input)||!std::isfinite(p.output))return false;
        std::stable_sort(points.begin(),points.end(),
            [](const auto&a,const auto&b){return a.input<b.input;});
        for(std::size_t i=1;i<points.size();++i)
            if(points[i-1].input==points[i].input)return false;
        points_=std::move(points);return true;
    }
    const std::vector<ScalarCurvePoint>& points()const noexcept{return points_;}
    bool empty()const noexcept{return points_.empty();}
    double evaluate(double input)const noexcept{
        if(points_.empty())return 1.0;
        if(!std::isfinite(input))return 1.0;
        if(input<=points_.front().input)return points_.front().output;
        if(input>=points_.back().input)return points_.back().output;
        const auto upper=std::upper_bound(points_.begin(),points_.end(),input,
            [](double v,const ScalarCurvePoint&p){return v<p.input;});
        const auto& b=*upper;const auto& a=*(upper-1);
        const double t=(input-a.input)/(b.input-a.input);
        return a.output+(b.output-a.output)*t;
    }
private:
    std::vector<ScalarCurvePoint> points_;
};

enum class FrictionCurveInput : std::uint8_t { RelativeSpeed, Height };

struct FrictionVolume {
    std::uint64_t stableId=0;
    Vec3 boundsMin{-1.0,-1.0,-1.0};
    Vec3 boundsMax{1.0,1.0,1.0};
    Vec3 airVelocity{};
    // Linear coefficient has units 1/s; quadratic has units 1/m.
    // The acceleration is -(linear + quadratic*speed)*relativeVelocity.
    double linearDrag=0.0;
    double quadraticDrag=0.0;
    double featherDistance=0.0;
    FrictionCurveInput curveInput=FrictionCurveInput::RelativeSpeed;
    ScalarCurve magnitudeCurve;

    double influence(const Vec3& position)const noexcept{
        if(!std::isfinite(position.x)||!std::isfinite(position.y)||
           !std::isfinite(position.z)||boundsMin.x>boundsMax.x||
           boundsMin.y>boundsMax.y||boundsMin.z>boundsMax.z)return 0.0;
        if(position.x<boundsMin.x||position.x>boundsMax.x||
           position.y<boundsMin.y||position.y>boundsMax.y||
           position.z<boundsMin.z||position.z>boundsMax.z)return 0.0;
        const double edge=std::min({
            position.x-boundsMin.x,boundsMax.x-position.x,
            position.y-boundsMin.y,boundsMax.y-position.y,
            position.z-boundsMin.z,boundsMax.z-position.z});
        if(!std::isfinite(featherDistance)||featherDistance<=0.0)return 1.0;
        return std::clamp(edge/featherDistance,0.0,1.0);
    }

    double multiplier(const Vec3& position,const Vec3& relativeVelocity)const noexcept{
        const double input=curveInput==FrictionCurveInput::Height
            ?position.y:std::sqrt(relativeVelocity.x*relativeVelocity.x+
                                  relativeVelocity.y*relativeVelocity.y+
                                  relativeVelocity.z*relativeVelocity.z);
        return std::max(0.0,magnitudeCurve.evaluate(input));
    }
};

} // namespace rpge::physics
