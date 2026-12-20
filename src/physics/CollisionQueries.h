#pragma once

#include "math/Quat.h"
#include "physics/Vec3.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace rpge::physics {

inline double dot(const Vec3& a, const Vec3& b) noexcept {
    return a.x*b.x + a.y*b.y + a.z*b.z;
}
inline Vec3 add(const Vec3& a, const Vec3& b) noexcept {
    return Vec3(a.x+b.x, a.y+b.y, a.z+b.z);
}
inline Vec3 sub(const Vec3& a, const Vec3& b) noexcept {
    return Vec3(a.x-b.x, a.y-b.y, a.z-b.z);
}
inline Vec3 scale(const Vec3& v, double s) noexcept {
    return Vec3(v.x*s, v.y*s, v.z*s);
}
inline double length(const Vec3& v) noexcept { return std::sqrt(dot(v,v)); }
inline Vec3 normalized(const Vec3& v) noexcept {
    const double n = length(v);
    return n > 1e-12 && std::isfinite(n) ? scale(v,1.0/n) : Vec3();
}
inline double component(const Vec3& v, int axis) noexcept {
    return axis==0 ? v.x : (axis==1 ? v.y : v.z);
}
inline void setComponent(Vec3& v, int axis, double value) noexcept {
    if (axis==0) v.x=value; else if(axis==1) v.y=value; else v.z=value;
}

struct ColliderHandle {
    static constexpr std::uint32_t Invalid = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t index = Invalid;
    std::uint32_t generation = 0;
    explicit operator bool() const noexcept { return index != Invalid; }
    friend bool operator==(ColliderHandle a, ColliderHandle b) noexcept {
        return a.index==b.index && a.generation==b.generation;
    }
};

enum class ColliderKind : std::uint8_t { Sphere, AABB, OBB };

struct Collider {
    ColliderKind kind = ColliderKind::AABB;
    Vec3 center;
    Vec3 halfExtents{0.5,0.5,0.5};
    double radius = 0.5;
    Quat orientation;
    std::uint32_t layer = 1;
    std::uint32_t mask = 0xFFFFFFFFu;
    bool trigger = false;
    bool enabled = true;
};

struct Ray {
    Vec3 origin;
    Vec3 direction{0.0,0.0,-1.0};
    double maxDistance = 1000.0;
};

struct QueryFilter {
    std::uint32_t layerMask = 0xFFFFFFFFu;
    bool includeTriggers = true;
};

struct RaycastHit {
    ColliderHandle collider;
    Vec3 point;
    Vec3 normal;
    double distance = 0.0;
};

class CollisionWorld {
    struct Slot {
        Collider value;
        std::uint32_t generation = 1;
        std::uint32_t nextFree = ColliderHandle::Invalid;
        bool alive = false;
    };
public:
    ColliderHandle addSphere(const Vec3& center, double radius,
                             std::uint32_t layer=1, bool trigger=false) {
        Collider c; c.kind=ColliderKind::Sphere; c.center=center;
        c.radius=std::abs(radius); c.layer=layer; c.trigger=trigger;
        return add(c);
    }
    ColliderHandle addAABB(const Vec3& center, const Vec3& halfExtents,
                           std::uint32_t layer=1, bool trigger=false) {
        Collider c; c.kind=ColliderKind::AABB; c.center=center;
        c.halfExtents=Vec3(std::abs(halfExtents.x),std::abs(halfExtents.y),
                           std::abs(halfExtents.z));
        c.layer=layer; c.trigger=trigger;
        return add(c);
    }
    ColliderHandle addOBB(const Vec3& center, const Vec3& halfExtents,
                          const Quat& orientation, std::uint32_t layer=1,
                          bool trigger=false) {
        Collider c; c.kind=ColliderKind::OBB; c.center=center;
        c.halfExtents=Vec3(std::abs(halfExtents.x),std::abs(halfExtents.y),
                           std::abs(halfExtents.z));
        c.orientation=orientation.normalized(); c.layer=layer; c.trigger=trigger;
        return add(c);
    }
    ColliderHandle add(const Collider& collider) {
        std::uint32_t index;
        if (freeHead_ != ColliderHandle::Invalid) {
            index=freeHead_; freeHead_=slots_[index].nextFree;
        } else {
            if (slots_.size() >= ColliderHandle::Invalid) return {};
            index=static_cast<std::uint32_t>(slots_.size());
            slots_.emplace_back();
        }
        Slot& slot=slots_[index];
        slot.value=collider; slot.alive=true; slot.nextFree=ColliderHandle::Invalid;
        ++count_;
        return {index,slot.generation};
    }
    bool remove(ColliderHandle handle) {
        if (!valid(handle)) return false;
        Slot& slot=slots_[handle.index];
        slot.alive=false; slot.value.enabled=false;
        ++slot.generation; if (slot.generation==0) ++slot.generation;
        slot.nextFree=freeHead_; freeHead_=handle.index; --count_;
        return true;
    }
    bool valid(ColliderHandle handle) const noexcept {
        return handle.index<slots_.size() && slots_[handle.index].alive &&
               slots_[handle.index].generation==handle.generation;
    }
    Collider* get(ColliderHandle handle) noexcept {
        return valid(handle) ? &slots_[handle.index].value : nullptr;
    }
    const Collider* get(ColliderHandle handle) const noexcept {
        return valid(handle) ? &slots_[handle.index].value : nullptr;
    }
    std::size_t size() const noexcept { return count_; }

    bool raycast(const Ray& ray, RaycastHit& hit,
                 const QueryFilter& filter=QueryFilter{}) const {
        const Vec3 direction=normalized(ray.direction);
        if (length(direction)<0.5 || !std::isfinite(ray.maxDistance) ||
            ray.maxDistance<0.0) return false;
        bool found=false; double nearest=ray.maxDistance;
        for (std::uint32_t i=0;i<slots_.size();++i) {
            const Slot& slot=slots_[i];
            if (!slot.alive || !slot.value.enabled ||
                (slot.value.layer & filter.layerMask)==0 ||
                (!filter.includeTriggers && slot.value.trigger)) continue;
            RaycastHit candidate;
            if (rayCollider(ray.origin,direction,slot.value,nearest,candidate)) {
                candidate.collider={i,slot.generation};
                nearest=candidate.distance; hit=candidate; found=true;
            }
        }
        return found;
    }

    std::vector<ColliderHandle> overlapSphere(
        const Vec3& center, double radius,
        const QueryFilter& filter=QueryFilter{}) const {
        std::vector<ColliderHandle> result;
        if (!finite(center) || !std::isfinite(radius) || radius<0.0) return result;
        const double r=radius;
        for (std::uint32_t i=0;i<slots_.size();++i) {
            const Slot& s=slots_[i];
            if (!eligible(s,filter)) continue;
            if (sphereColliderOverlap(center,r,s.value))
                result.push_back({i,s.generation});
        }
        return result;
    }

    std::vector<ColliderHandle> overlapAABB(
        const Vec3& center, const Vec3& halfExtents,
        const QueryFilter& filter=QueryFilter{}) const {
        std::vector<ColliderHandle> result;
        if (!finite(center) || !finite(halfExtents)) return result;
        const Vec3 half(std::abs(halfExtents.x),std::abs(halfExtents.y),
                        std::abs(halfExtents.z));
        for (std::uint32_t i=0;i<slots_.size();++i) {
            const Slot& s=slots_[i];
            if (!eligible(s,filter)) continue;
            if (aabbColliderOverlap(center,half,s.value))
                result.push_back({i,s.generation});
        }
        return result;
    }

    template <typename Function>
    void forEach(const QueryFilter& filter, Function&& function) const {
        for (std::uint32_t i=0;i<slots_.size();++i) {
            const Slot& s=slots_[i];
            if (eligible(s,filter)) function(ColliderHandle{i,s.generation},s.value);
        }
    }

private:
    static bool finite(const Vec3& v) noexcept {
        return std::isfinite(v.x)&&std::isfinite(v.y)&&std::isfinite(v.z);
    }
    static bool eligible(const Slot& s,const QueryFilter& f) noexcept {
        return s.alive && s.value.enabled && (s.value.layer&f.layerMask)!=0 &&
               (f.includeTriggers || !s.value.trigger);
    }
    static Vec3 clampPoint(const Vec3& p,const Vec3& lo,const Vec3& hi) noexcept {
        return Vec3(std::clamp(p.x,lo.x,hi.x),std::clamp(p.y,lo.y,hi.y),
                    std::clamp(p.z,lo.z,hi.z));
    }
    static bool rayAABB(const Vec3& origin,const Vec3& direction,
                        const Vec3& center,const Vec3& half,double maxDistance,
                        double& distance,Vec3& normal) {
        double tMin=0.0,tMax=maxDistance; int hitAxis=-1; double hitSign=0.0;
        for(int axis=0;axis<3;++axis) {
            const double o=component(origin,axis)-component(center,axis);
            const double d=component(direction,axis);
            const double h=component(half,axis);
            if(std::abs(d)<1e-12) { if(o < -h || o > h) return false; continue; }
            double a=(-h-o)/d,b=(h-o)/d,sign=-1.0;
            if(a>b){std::swap(a,b);sign=1.0;}
            if(a>tMin){tMin=a;hitAxis=axis;hitSign=sign;}
            tMax=std::min(tMax,b);
            if(tMin>tMax)return false;
        }
        if(tMin<0.0 || tMin>maxDistance)return false;
        distance=tMin; normal=Vec3();
        if(hitAxis>=0)setComponent(normal,hitAxis,hitSign);
        else normal=scale(direction,-1.0);
        return true;
    }
    static bool rayCollider(const Vec3& origin,const Vec3& direction,
                            const Collider& c,double maxDistance,RaycastHit& hit) {
        double t=0.0; Vec3 normal;
        if(c.kind==ColliderKind::Sphere) {
            const Vec3 m=sub(origin,c.center);
            const double b=dot(m,direction),q=dot(m,m)-c.radius*c.radius;
            const double discriminant=b*b-q;
            if(discriminant<0.0)return false;
            t=-b-std::sqrt(discriminant);
            if(t<0.0)t=-b+std::sqrt(discriminant);
            if(t<0.0||t>maxDistance)return false;
            normal=normalized(sub(rpge::physics::add(origin,scale(direction,t)),c.center));
        } else {
            const bool oriented=c.kind==ColliderKind::OBB;
            const Quat inverse=oriented?c.orientation.inverse():Quat();
            const Vec3 localOrigin=oriented?inverse.rotate(sub(origin,c.center)):sub(origin,c.center);
            const Vec3 localDirection=oriented?inverse.rotate(direction):direction;
            if(!rayAABB(localOrigin,localDirection,Vec3(),c.halfExtents,
                        maxDistance,t,normal))return false;
            if(oriented)normal=c.orientation.rotate(normal);
        }
        hit.distance=t;hit.point=rpge::physics::add(origin,scale(direction,t));hit.normal=normalized(normal);
        return true;
    }
    static bool sphereColliderOverlap(const Vec3& center,double radius,const Collider& c) {
        if(c.kind==ColliderKind::Sphere) {
            const double r=radius+c.radius;
            return dot(sub(center,c.center),sub(center,c.center))<=r*r;
        }
        const bool oriented=c.kind==ColliderKind::OBB;
        const Quat inverse=oriented?c.orientation.inverse():Quat();
        const Vec3 local=oriented?inverse.rotate(sub(center,c.center)):sub(center,c.center);
        const Vec3 closest=clampPoint(local,scale(c.halfExtents,-1.0),c.halfExtents);
        const Vec3 delta=sub(local,closest);
        return dot(delta,delta)<=radius*radius;
    }
    static bool aabbColliderOverlap(const Vec3& center,const Vec3& half,const Collider& c) {
        if(c.kind==ColliderKind::Sphere) {
            const Vec3 closest=clampPoint(c.center,sub(center,half),rpge::physics::add(center,half));
            const Vec3 d=sub(c.center,closest);
            return dot(d,d)<=c.radius*c.radius;
        }
        const Vec3 aAxes[3]={Vec3(1,0,0),Vec3(0,1,0),Vec3(0,0,1)};
        Vec3 bAxes[3];
        if(c.kind==ColliderKind::OBB) {
            bAxes[0]=c.orientation.rotate(aAxes[0]);
            bAxes[1]=c.orientation.rotate(aAxes[1]);
            bAxes[2]=c.orientation.rotate(aAxes[2]);
        } else {bAxes[0]=aAxes[0];bAxes[1]=aAxes[1];bAxes[2]=aAxes[2];}
        const Vec3 delta=sub(c.center,center);
        const auto separated=[&](const Vec3& rawAxis) {
            const double n=length(rawAxis);
            if(n<1e-10)return false;
            const Vec3 axis=scale(rawAxis,1.0/n);
            double ra=0.0,rb=0.0;
            for(int k=0;k<3;++k) {
                ra+=std::abs(dot(aAxes[k],axis))*component(half,k);
                rb+=std::abs(dot(bAxes[k],axis))*component(c.halfExtents,k);
            }
            return std::abs(dot(delta,axis))>ra+rb;
        };
        for(int i=0;i<3;++i)if(separated(aAxes[i]))return false;
        for(int j=0;j<3;++j)if(separated(bAxes[j]))return false;
        for(int i=0;i<3;++i)for(int j=0;j<3;++j) {
            const Vec3 axis(
                aAxes[i].y*bAxes[j].z-aAxes[i].z*bAxes[j].y,
                aAxes[i].z*bAxes[j].x-aAxes[i].x*bAxes[j].z,
                aAxes[i].x*bAxes[j].y-aAxes[i].y*bAxes[j].x);
            if(separated(axis))return false;
        }
        return true;
    }


    std::vector<Slot> slots_;
    std::uint32_t freeHead_=ColliderHandle::Invalid;
    std::size_t count_=0;
};

struct CharacterControllerConfig {
    double radius=0.35;
    double height=1.8;
    double skinWidth=0.02;
    double maxStepDistance=0.18;
    double maxSlopeDegrees=50.0;
    std::uint32_t maxDepenetrationIterations=4;
    std::uint32_t maxSubsteps=64;
};
struct CharacterMoveResult {
    Vec3 position;
    Vec3 lastBlockingNormal;
    bool collided=false;
    bool grounded=false;
    std::uint32_t contacts=0;
};

// Kinematic vertical capsule controller. It performs bounded substeps,
// depenetration and tangential sliding; it does not inject forces into rigid
// bodies, matching the predictable CharacterController model used by games.
class CharacterController {
public:
    explicit CharacterController(CharacterControllerConfig config={}) : config_(config) {}
    const CharacterControllerConfig& config() const noexcept { return config_; }
    void setConfig(const CharacterControllerConfig& config) noexcept { config_=config; }

    template<class CollisionWorldType>
    CharacterMoveResult move(const CollisionWorldType& world,const Vec3& start,
                             const Vec3& displacement,
                             const QueryFilter& filter=QueryFilter{}) const {
        CharacterMoveResult result; result.position=start;
        if(!finite(start)||!finite(displacement)||config_.radius<=0.0||
           config_.height<2.0*config_.radius)return result;
        const double distance=length(displacement);
        const double stepLength=std::max(config_.maxStepDistance,0.01);
        const std::uint32_t steps=static_cast<std::uint32_t>(
            std::clamp(std::ceil(distance/stepLength),1.0,
                       static_cast<double>(std::max(config_.maxSubsteps,1u))));
        const Vec3 increment=scale(displacement,1.0/steps);
        for(std::uint32_t step=0;step<steps;++step) {
            result.position=add(result.position,increment);
            for(std::uint32_t iteration=0;iteration<config_.maxDepenetrationIterations;++iteration) {
                bool corrected=false;
                const Vec3 queryHalf(config_.radius+config_.skinWidth,
                    config_.height*0.5+config_.skinWidth,
                    config_.radius+config_.skinWidth);
                const auto candidates=world.overlapAABB(
                    result.position,queryHalf,filter);
                for(const ColliderHandle handle:candidates) {
                    const Collider* collider=world.get(handle);
                    if(!collider)continue;
                    Vec3 normal; double penetration=0.0;
                    if(capsuleContact(result.position,*collider,normal,penetration) &&
                       penetration>0.0) {
                        result.position=add(result.position,
                            scale(normal,penetration+std::max(config_.skinWidth,0.0)));
                        result.lastBlockingNormal=normal;
                        result.collided=true;++result.contacts;corrected=true;
                        const double upDot=dot(normal,Vec3(0,1,0));
                        const double minUp=std::cos(config_.maxSlopeDegrees*3.14159265358979323846/180.0);
                        if(upDot>=minUp)result.grounded=true;
                    }
                }
                if(!corrected)break;
            }
            // Remove velocity into the last contact normal to slide along walls.
            if(result.collided) {
                const double into=dot(increment,result.lastBlockingNormal);
                if(into<0.0) {
                    result.position=add(result.position,
                        scale(result.lastBlockingNormal,-into));
                }
            }
        }
        return result;
    }

private:
    static bool finite(const Vec3& v) noexcept {
        return std::isfinite(v.x)&&std::isfinite(v.y)&&std::isfinite(v.z);
    }
    static Vec3 clampPointLocal(const Vec3& p,const Vec3& lo,const Vec3& hi) noexcept {
        return Vec3(std::clamp(p.x,lo.x,hi.x),std::clamp(p.y,lo.y,hi.y),std::clamp(p.z,lo.z,hi.z));
    }
    bool capsuleContact(const Vec3& center,const Collider& c,
                        Vec3& worldNormal,double& penetration) const {
        const double radius=std::max(config_.radius,0.001);
        const double halfSegment=std::max(0.0,config_.height*0.5-radius);
        if(c.kind==ColliderKind::Sphere) {
            const Vec3 axisPoint=Vec3(center.x,
                std::clamp(c.center.y,center.y-halfSegment,center.y+halfSegment),center.z);
            Vec3 delta=sub(axisPoint,c.center);
            const double distance=length(delta);
            const double total=radius+c.radius;
            if(distance>=total)return false;
            worldNormal=distance>1e-9?scale(delta,1.0/distance):Vec3(0,1,0);
            penetration=total-distance;return true;
        }
        const bool oriented=c.kind==ColliderKind::OBB;
        const Quat inverse=oriented?c.orientation.inverse():Quat();
        Vec3 local=oriented?inverse.rotate(sub(center,c.center)):sub(center,c.center);
        const double segmentLow=local.y-halfSegment,segmentHigh=local.y+halfSegment;
        const double boxLow=-c.halfExtents.y,boxHigh=c.halfExtents.y;
        double axisY=local.y;
        if(segmentHigh<boxLow)axisY=segmentHigh;
        else if(segmentLow>boxHigh)axisY=segmentLow;
        else axisY=std::clamp(local.y,boxLow,boxHigh);
        const Vec3 axisPoint(local.x,axisY,local.z);
        const Vec3 closest=clampPointLocal(
            axisPoint,scale(c.halfExtents,-1.0),c.halfExtents);
        Vec3 delta=sub(axisPoint,closest);
        double distance=length(delta);
        if(distance>=radius)return false;
        if(distance>1e-9) {
            worldNormal=normalized(delta);
            penetration=radius-distance;
        } else {
            // The capsule centreline lies inside the box. Push through the
            // shallowest expanded face, choosing a deterministic axis.
            const double dx=c.halfExtents.x+radius-std::abs(local.x);
            const double dz=c.halfExtents.z+radius-std::abs(local.z);
            const double dy=c.halfExtents.y+halfSegment+radius-std::abs(local.y);
            int axis=dx<=dy&&dx<=dz?0:(dy<=dz?1:2);
            const double sign=component(local,axis)>=0.0?1.0:-1.0;
            delta=Vec3();setComponent(delta,axis,sign);
            worldNormal=normalized(oriented?c.orientation.rotate(delta):delta);
            penetration=std::max(0.0,std::min(dx,std::min(dy,dz)));
        }
        return penetration>0.0;
    }
    CharacterControllerConfig config_;
};

} // namespace rpge::physics
