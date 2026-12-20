#pragma once

// Uniform-grid broadphase with generation-safe handles. Exact narrow-phase
// tests are retained here, so ray/overlap work scales with nearby colliders.
// Large colliders and unusually large queries use bounded fallback lists.
#include "physics/CollisionQueries.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rpge::physics {

class SpatialCollisionWorld {
    struct Slot {
        Collider collider;
        std::uint32_t generation=1;
        std::uint32_t nextFree=ColliderHandle::Invalid;
        bool alive=false;
    };
    struct CellKey {
        std::int32_t x=0,y=0,z=0;
        friend bool operator==(const CellKey& a,const CellKey& b) noexcept {
            return a.x==b.x&&a.y==b.y&&a.z==b.z;
        }
    };
    struct CellHash {
        std::size_t operator()(const CellKey& k) const noexcept {
            std::uint64_t h=static_cast<std::uint32_t>(k.x)*0x9E3779B185EBCA87ull;
            h^=static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.y))*0xC2B2AE3D27D4EB4Full;
            h^=static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.z))*0x165667B19E3779F9ull;
            h^=h>>29; return static_cast<std::size_t>(h);
        }
    };
    static constexpr double CellSize=4.0;
    static constexpr std::uint64_t MaxCellsPerCollider=512;
    static constexpr std::uint64_t MaxCellsPerQuery=8192;

public:
    ColliderHandle addSphere(const Vec3& center,double radius,
                             std::uint32_t layer=1,bool trigger=false) {
        Collider c;c.kind=ColliderKind::Sphere;c.center=center;
        c.radius=std::max(0.0,std::abs(radius));c.layer=layer;c.trigger=trigger;
        return add(c);
    }
    ColliderHandle addAABB(const Vec3& center,const Vec3& halfExtents,
                           std::uint32_t layer=1,bool trigger=false) {
        Collider c;c.kind=ColliderKind::AABB;c.center=center;
        c.halfExtents=absVector(halfExtents);c.layer=layer;c.trigger=trigger;
        return add(c);
    }
    ColliderHandle addOBB(const Vec3& center,const Vec3& halfExtents,
                          const Quat& orientation,std::uint32_t layer=1,
                          bool trigger=false) {
        Collider c;c.kind=ColliderKind::OBB;c.center=center;
        c.halfExtents=absVector(halfExtents);c.orientation=orientation.normalized();
        c.layer=layer;c.trigger=trigger;return add(c);
    }
    ColliderHandle add(const Collider& collider) {
        if(!isFiniteVector(collider.center)||!isFiniteVector(collider.halfExtents)||
           !std::isfinite(collider.radius))return {};
        std::uint32_t index;
        if(freeHead_!=ColliderHandle::Invalid){
            index=freeHead_;freeHead_=slots_[index].nextFree;
        }else{
            if(slots_.size()>=ColliderHandle::Invalid)return {};
            index=static_cast<std::uint32_t>(slots_.size());slots_.emplace_back();
        }
        Slot& slot=slots_[index];slot.collider=collider;slot.alive=true;
        slot.nextFree=ColliderHandle::Invalid;dirty_=true;++count_;
        return {index,slot.generation};
    }
    bool remove(ColliderHandle handle) {
        if(!valid(handle))return false;
        Slot& slot=slots_[handle.index];slot.alive=false;slot.collider.enabled=false;
        ++slot.generation;if(slot.generation==0)++slot.generation;
        slot.nextFree=freeHead_;freeHead_=handle.index;dirty_=true;--count_;return true;
    }
    bool update(ColliderHandle handle,const Collider& collider) {
        if(!valid(handle)||!isFiniteVector(collider.center)||!isFiniteVector(collider.halfExtents)||
           !std::isfinite(collider.radius))return false;
        slots_[handle.index].collider=collider;dirty_=true;return true;
    }
    bool valid(ColliderHandle h)const noexcept {
        return h.index<slots_.size()&&slots_[h.index].alive&&
               slots_[h.index].generation==h.generation;
    }
    Collider* get(ColliderHandle h) noexcept {
        if(!valid(h)) return nullptr;
        dirty_=true;
        return &slots_[h.index].collider;
    }
    const Collider* get(ColliderHandle h)const noexcept {
        return valid(h)?&slots_[h.index].collider:nullptr;
    }
    std::size_t size()const noexcept{return count_;}
    void rebuildSpatialIndex()const{rebuild();}

    bool raycast(const Ray& ray,RaycastHit& hit,
                 const QueryFilter& filter=QueryFilter{})const {
        if(!isFiniteVector(ray.origin)||!isFiniteVector(ray.direction)||!std::isfinite(ray.maxDistance)||
           ray.maxDistance<0)return false;
        const Vec3 direction=normalized(ray.direction);
        if(length(direction)<0.5)return false;
        const Vec3 end=rpge::physics::add(ray.origin,scale(direction,ray.maxDistance));
        const Vec3 lo(std::min(ray.origin.x,end.x),std::min(ray.origin.y,end.y),std::min(ray.origin.z,end.z));
        const Vec3 hi(std::max(ray.origin.x,end.x),std::max(ray.origin.y,end.y),std::max(ray.origin.z,end.z));
        bool found=false;double nearest=ray.maxDistance;
        for(const auto index:candidates(lo,hi)){
            const Slot& s=slots_[index];
            if(!eligible(s,filter))continue;
            RaycastHit candidate;
            if(rayCollider(ray.origin,direction,s.collider,nearest,candidate)){
                candidate.collider={index,s.generation};
                nearest=candidate.distance;hit=candidate;found=true;
            }
        }
        return found;
    }

    std::vector<ColliderHandle> overlapSphere(const Vec3& center,double radius,
        const QueryFilter& filter=QueryFilter{})const {
        std::vector<ColliderHandle> result;
        if(!isFiniteVector(center)||!std::isfinite(radius)||radius<0)return result;
        const Vec3 e(radius,radius,radius);
        for(const auto i:candidates(sub(center,e),rpge::physics::add(center,e))){
            const Slot& s=slots_[i];if(!eligible(s,filter))continue;
            if(sphereOverlap(center,radius,s.collider))result.push_back({i,s.generation});
        }
        return result;
    }

    std::vector<ColliderHandle> overlapAABB(const Vec3& center,const Vec3& halfExtents,
        const QueryFilter& filter=QueryFilter{})const {
        std::vector<ColliderHandle> result;
        if(!isFiniteVector(center)||!isFiniteVector(halfExtents))return result;
        const Vec3 h=absVector(halfExtents);
        for(const auto i:candidates(sub(center,h),rpge::physics::add(center,h))){
            const Slot& s=slots_[i];if(!eligible(s,filter))continue;
            if(aabbOverlap(center,h,s.collider))result.push_back({i,s.generation});
        }
        return result;
    }

    template<class Function>
    void forEachInAABB(const Vec3& center,const Vec3& halfExtents,
                       const QueryFilter& filter,Function&& function)const {
        if(!isFiniteVector(center)||!isFiniteVector(halfExtents))return;
        const Vec3 h=absVector(halfExtents);
        for(const auto i:candidates(sub(center,h),rpge::physics::add(center,h))){
            const Slot& s=slots_[i];if(eligible(s,filter))
                function(ColliderHandle{i,s.generation},s.collider);
        }
    }

    std::size_t cellCount()const{rebuild();return cells_.size();}
    std::size_t overflowCount()const{rebuild();return overflow_.size();}

private:
    static bool isFiniteVector(const Vec3& v)noexcept{
        return std::isfinite(v.x)&&std::isfinite(v.y)&&std::isfinite(v.z);
    }
    static Vec3 absVector(const Vec3& v){return Vec3(std::abs(v.x),std::abs(v.y),std::abs(v.z));}
    static bool eligible(const Slot& s,const QueryFilter& f)noexcept{
        return s.alive&&s.collider.enabled&&(s.collider.layer&f.layerMask)!=0&&
               (f.includeTriggers||!s.collider.trigger);
    }
    static double component(const Vec3& v,int a){return a==0?v.x:(a==1?v.y:v.z);}
    static void setComponent(Vec3& v,int a,double x){if(a==0)v.x=x;else if(a==1)v.y=x;else v.z=x;}
    static std::int32_t coordinate(double x)noexcept{
        const double v=std::floor(x/CellSize);
        return static_cast<std::int32_t>(std::clamp(v,
            static_cast<double>(std::numeric_limits<std::int32_t>::min()),
            static_cast<double>(std::numeric_limits<std::int32_t>::max())));
    }
    static Vec3 closest(const Vec3& p,const Vec3& lo,const Vec3& hi){
        return Vec3(std::clamp(p.x,lo.x,hi.x),std::clamp(p.y,lo.y,hi.y),
                    std::clamp(p.z,lo.z,hi.z));
    }
    static void worldBounds(const Collider& c,Vec3& lo,Vec3& hi){
        Vec3 h;
        if(c.kind==ColliderKind::Sphere)h=Vec3(c.radius,c.radius,c.radius);
        else if(c.kind==ColliderKind::OBB){
            const Vec3 x=c.orientation.rotate(Vec3(1,0,0));
            const Vec3 y=c.orientation.rotate(Vec3(0,1,0));
            const Vec3 z=c.orientation.rotate(Vec3(0,0,1));
            h=Vec3(std::abs(x.x)*c.halfExtents.x+std::abs(y.x)*c.halfExtents.y+std::abs(z.x)*c.halfExtents.z,
                   std::abs(x.y)*c.halfExtents.x+std::abs(y.y)*c.halfExtents.y+std::abs(z.y)*c.halfExtents.z,
                   std::abs(x.z)*c.halfExtents.x+std::abs(y.z)*c.halfExtents.y+std::abs(z.z)*c.halfExtents.z);
        }else h=c.halfExtents;
        lo=sub(c.center,h);hi=rpge::physics::add(c.center,h);
    }
    static bool overlapBounds(const Vec3& alo,const Vec3& ahi,
                              const Vec3& blo,const Vec3& bhi){
        return alo.x<=bhi.x&&ahi.x>=blo.x&&alo.y<=bhi.y&&ahi.y>=blo.y&&
               alo.z<=bhi.z&&ahi.z>=blo.z;
    }
    void rebuild()const{
        if(!dirty_) return;
        cells_.clear();
        overflow_.clear();
        for(std::uint32_t i=0;i<slots_.size();++i){
            const Slot& s=slots_[i];if(!s.alive||!s.collider.enabled)continue;
            Vec3 lo,hi;worldBounds(s.collider,lo,hi);
            const CellKey a{coordinate(lo.x),coordinate(lo.y),coordinate(lo.z)};
            const CellKey b{coordinate(hi.x),coordinate(hi.y),coordinate(hi.z)};
            const std::uint64_t nx=static_cast<std::uint64_t>(static_cast<std::int64_t>(b.x)-a.x+1);
            const std::uint64_t ny=static_cast<std::uint64_t>(static_cast<std::int64_t>(b.y)-a.y+1);
            const std::uint64_t nz=static_cast<std::uint64_t>(static_cast<std::int64_t>(b.z)-a.z+1);
            if(nx==0||ny==0||nz==0||nx>MaxCellsPerCollider||ny>MaxCellsPerCollider||
               nz>MaxCellsPerCollider||nx*ny>MaxCellsPerCollider||nx*ny*nz>MaxCellsPerCollider){
                overflow_.push_back(i);continue;
            }
            for(std::int64_t z=a.z;z<=b.z;++z)
                for(std::int64_t y=a.y;y<=b.y;++y)
                    for(std::int64_t x=a.x;x<=b.x;++x)
                        cells_[CellKey{static_cast<std::int32_t>(x),static_cast<std::int32_t>(y),
                            static_cast<std::int32_t>(z)}].push_back(i);
        }
        dirty_=false;
    }
    std::vector<std::uint32_t> candidates(const Vec3& lo,const Vec3& hi)const{
        rebuild();
        const CellKey a{coordinate(lo.x),coordinate(lo.y),coordinate(lo.z)};
        const CellKey b{coordinate(hi.x),coordinate(hi.y),coordinate(hi.z)};
        const std::uint64_t nx=static_cast<std::uint64_t>(static_cast<std::int64_t>(b.x)-a.x+1);
        const std::uint64_t ny=static_cast<std::uint64_t>(static_cast<std::int64_t>(b.y)-a.y+1);
        const std::uint64_t nz=static_cast<std::uint64_t>(static_cast<std::int64_t>(b.z)-a.z+1);
        if(nx==0||ny==0||nz==0||nx>MaxCellsPerQuery||ny>MaxCellsPerQuery||
           nx*ny>MaxCellsPerQuery||nx*ny*nz>MaxCellsPerQuery){
            std::vector<std::uint32_t> all;all.reserve(count_);
            for(std::uint32_t i=0;i<slots_.size();++i)if(slots_[i].alive)all.push_back(i);
            return all;
        }
        std::unordered_set<std::uint32_t> seen;seen.reserve(overflow_.size()+64);
        for(auto i:overflow_)seen.insert(i);
        for(std::int64_t z=a.z;z<=b.z;++z)
            for(std::int64_t y=a.y;y<=b.y;++y)
                for(std::int64_t x=a.x;x<=b.x;++x){
                    auto it=cells_.find(CellKey{static_cast<std::int32_t>(x),static_cast<std::int32_t>(y),static_cast<std::int32_t>(z)});
                    if(it!=cells_.end())for(auto i:it->second)seen.insert(i);
                }
        std::vector<std::uint32_t> out;out.reserve(seen.size());
        for(auto i:seen){Vec3 clo,chi;worldBounds(slots_[i].collider,clo,chi);
            if(overlapBounds(lo,hi,clo,chi))out.push_back(i);}
        return out;
    }
    static bool rayAABB(const Vec3& origin,const Vec3& direction,const Vec3& half,
                        double maxDistance,double& t,Vec3& normal){
        double low=0,high=maxDistance;int hit=-1;double sign=0;
        for(int axis=0;axis<3;++axis){
            const double o=component(origin,axis),d=component(direction,axis),h=component(half,axis);
            if(std::abs(d)<1e-12){if(o < -h||o>h)return false;continue;}
            double a=(-h-o)/d,b=(h-o)/d,s=-1;
            if(a>b){std::swap(a,b);s=1;}
            if(a>low){low=a;hit=axis;sign=s;}high=std::min(high,b);if(low>high)return false;
        }
        if(low<0||low>maxDistance) return false;
        t=low;
        normal=Vec3();
        if(hit>=0)setComponent(normal,hit,sign);else normal=scale(direction,-1);
        return true;
    }
    static bool rayCollider(const Vec3& o,const Vec3& d,const Collider& c,
                            double maxDistance,RaycastHit& hit){
        double t=0;Vec3 normal;
        if(c.kind==ColliderKind::Sphere){
            const Vec3 m=sub(o,c.center);const double b=dot(m,d),q=dot(m,m)-c.radius*c.radius;
            const double disc=b*b-q;if(disc<0)return false;
            t=-b-std::sqrt(disc);if(t<0)t=-b+std::sqrt(disc);
            if(t<0||t>maxDistance)return false;
            normal=normalized(sub(rpge::physics::add(o,scale(d,t)),c.center));
        }else{
            const bool obb=c.kind==ColliderKind::OBB;const Quat inv=obb?c.orientation.inverse():Quat();
            const Vec3 lo=obb?inv.rotate(sub(o,c.center)):sub(o,c.center);
            const Vec3 ld=obb?inv.rotate(d):d;
            if(!rayAABB(lo,ld,c.halfExtents,maxDistance,t,normal))return false;
            if(obb)normal=c.orientation.rotate(normal);
        }
        hit.distance=t;hit.point=rpge::physics::add(o,scale(d,t));hit.normal=normalized(normal);return true;
    }
    static bool sphereOverlap(const Vec3& center,double radius,const Collider& c){
        if(c.kind==ColliderKind::Sphere){const double r=radius+c.radius;const Vec3 d=sub(center,c.center);return dot(d,d)<=r*r;}
        const bool obb=c.kind==ColliderKind::OBB;const Quat inv=obb?c.orientation.inverse():Quat();
        const Vec3 local=obb?inv.rotate(sub(center,c.center)):sub(center,c.center);
        const Vec3 p=closest(local,scale(c.halfExtents,-1),c.halfExtents);
        const Vec3 d=sub(local,p);return dot(d,d)<=radius*radius;
    }
    static bool aabbOverlap(const Vec3& center,const Vec3& half,const Collider& c){
        if(c.kind==ColliderKind::Sphere){
            const Vec3 p=closest(c.center,sub(center,half),rpge::physics::add(center,half));
            const Vec3 d=sub(c.center,p);return dot(d,d)<=c.radius*c.radius;
        }
        const Vec3 a[3]={Vec3(1,0,0),Vec3(0,1,0),Vec3(0,0,1)};
        Vec3 b[3];if(c.kind==ColliderKind::OBB){for(int i=0;i<3;++i)b[i]=c.orientation.rotate(a[i]);}
        else {for(int i=0;i<3;++i)b[i]=a[i];}
        const Vec3 delta=sub(c.center,center);
        const auto separated=[&](const Vec3& raw){
            const double n=length(raw);if(n<1e-10)return false;const Vec3 axis=scale(raw,1.0/n);
            double ra=0,rb=0;for(int k=0;k<3;++k){ra+=std::abs(dot(a[k],axis))*component(half,k);rb+=std::abs(dot(b[k],axis))*component(c.halfExtents,k);}
            return std::abs(dot(delta,axis))>ra+rb;
        };
        for(int i=0;i<3;++i)if(separated(a[i])||separated(b[i]))return false;
        for(int i=0;i<3;++i)for(int j=0;j<3;++j)if(separated(Vec3(
            a[i].y*b[j].z-a[i].z*b[j].y,a[i].z*b[j].x-a[i].x*b[j].z,a[i].x*b[j].y-a[i].y*b[j].x)))return false;
        return true;
    }
    std::vector<Slot> slots_;
    std::uint32_t freeHead_=ColliderHandle::Invalid;
    std::size_t count_=0;
    mutable bool dirty_=true;
    mutable std::unordered_map<CellKey,std::vector<std::uint32_t>,CellHash> cells_;
    mutable std::vector<std::uint32_t> overflow_;
};

} // namespace rpge::physics
