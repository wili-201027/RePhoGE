#include "modules/fluids/Fluids.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <utility>

namespace fluids {
namespace {
constexpr float PI = 3.14159265358979f;

float clampFinite(float value,float lo,float hi,float fallback) {
    return std::isfinite(value) ? std::clamp(value,lo,hi) : fallback;
}
V3 add(V3 a,V3 b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
V3 sub(V3 a,V3 b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
V3 scale(V3 a,float s){return {a.x*s,a.y*s,a.z*s};}
float dot(V3 a,V3 b){return a.x*b.x+a.y*b.y+a.z*b.z;}
V3 cross(V3 a,V3 b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
float length(V3 a){return std::sqrt(std::max(0.0f,dot(a,a)));}
V3 normalize(V3 a,V3 fallback={0,1,0}) {
    const float l=length(a); return l>1e-8f?scale(a,1.0f/l):fallback;
}
std::uint64_t pairKey(std::uint32_t a,std::uint32_t b) {
    if(a>b)std::swap(a,b);
    return (static_cast<std::uint64_t>(a)<<32u)|b;
}
}

// ------------------------------------ SPH -----------------------------------
void FluidScalarCurve::setKeys(std::vector<FluidCurveKey> keys) {
    keys.erase(std::remove_if(keys.begin(),keys.end(),[](const FluidCurveKey& k){
        return !std::isfinite(k.x)||!std::isfinite(k.y);
    }),keys.end());
    std::stable_sort(keys.begin(),keys.end(),[](const FluidCurveKey&a,const FluidCurveKey&b){return a.x<b.x;});
    std::vector<FluidCurveKey> unique;
    unique.reserve(keys.size());
    for(const auto& key:keys){
        if(!unique.empty()&&std::abs(unique.back().x-key.x)<1e-6f)unique.back()=key;
        else unique.push_back(key);
    }
    keys_=std::move(unique);
}

float FluidScalarCurve::evaluate(float x,float fallback) const noexcept {
    if(keys_.empty()||!std::isfinite(x))return fallback;
    if(x<=keys_.front().x)return keys_.front().y;
    if(x>=keys_.back().x)return keys_.back().y;
    const auto upper=std::upper_bound(keys_.begin(),keys_.end(),x,
        [](float value,const FluidCurveKey& key){return value<key.x;});
    const auto lower=upper-1;
    const float span=upper->x-lower->x;
    const float t=span>1e-8f?(x-lower->x)/span:0.0f;
    return lower->y+(upper->y-lower->y)*t;
}

SphFluid::SphFluid(const SphParams& p)
    : params(p),
      separationCurve_({{0.0f,1.02f},{5.0f,1.25f},{20.0f,1.55f},{100.0f,1.85f}}),
      transferCurve_({{0.0f,0.0f},{1.0f,0.25f},{5.0f,1.0f},{20.0f,1.75f},{100.0f,2.5f}}) {
    params.h=clampFinite(params.h,1e-3f,100.0f,0.1f);
    params.particleRadius=clampFinite(params.particleRadius,1e-4f,params.h*0.49f,params.h*0.25f);
    params.particleMass=clampFinite(params.particleMass,1e-8f,1e8f,0.125f);
    params.maxSpeed=clampFinite(params.maxSpeed,0.01f,1e5f,15.0f);
}

void SphFluid::calibrateMass(float spacing) {
    if(!std::isfinite(spacing)||spacing<=0.0f)return;
    const float h=params.h,h2=h*h;
    const float poly6=315.0f/(64.0f*PI*std::pow(h,9.0f));
    double sum=0.0;
    const int r=static_cast<int>(std::ceil(h/spacing));
    for(int k=-r;k<=r;++k)for(int j=-r;j<=r;++j)for(int i=-r;i<=r;++i){
        const float r2=(i*i+j*j+k*k)*spacing*spacing;
        if(r2<h2){const float t=h2-r2;sum+=static_cast<double>(poly6)*t*t*t;}
    }
    if(sum>1e-18&&std::isfinite(sum))
        params.particleMass=static_cast<float>(params.restDensity/sum);
}

void SphFluid::addBlock(V3 mn,V3 mx,float spacing) {
    if(!std::isfinite(spacing)||spacing<=0.0f||mn.x>mx.x||mn.y>mx.y||mn.z>mx.z)return;
    if(px_.empty())calibrateMass(spacing);
    const int cx=static_cast<int>(std::floor((mx.x-mn.x)/spacing+1e-4f))+1;
    const int cy=static_cast<int>(std::floor((mx.y-mn.y)/spacing+1e-4f))+1;
    const int cz=static_cast<int>(std::floor((mx.z-mn.z)/spacing+1e-4f))+1;
    const std::size_t addCount=static_cast<std::size_t>(cx)*cy*cz;
    if(addCount>1000000||px_.size()+addCount>1000000)return;
    for(int k=0;k<cz;++k)for(int j=0;j<cy;++j)for(int i=0;i<cx;++i){
        px_.push_back(mn.x+i*spacing);py_.push_back(mn.y+j*spacing);pz_.push_back(mn.z+k*spacing);
        vx_.push_back(0);vy_.push_back(0);vz_.push_back(0);
    }
    const std::size_t n=px_.size();
    rho_.assign(n,params.restDensity);press_.assign(n,0.0f);
    ax_.assign(n,0.0f);ay_.assign(n,0.0f);az_.assign(n,0.0f);
    particleCell_.assign(n,0);cellEntries_.assign(n,0);
    surfaceMesh_={};
}

void SphFluid::buildGrid() {
    const SphParams& p=params;
    const float h=clampFinite(p.h,1e-3f,100.0f,0.1f);
    gx_=std::max(1,std::min(512,static_cast<int>(std::ceil((p.boundsMax.x-p.boundsMin.x)/h))));
    gy_=std::max(1,std::min(512,static_cast<int>(std::ceil((p.boundsMax.y-p.boundsMin.y)/h))));
    gz_=std::max(1,std::min(512,static_cast<int>(std::ceil((p.boundsMax.z-p.boundsMin.z)/h))));
    const std::size_t cells=static_cast<std::size_t>(gx_)*static_cast<std::size_t>(gy_)*static_cast<std::size_t>(gz_);
    if(cells>4000000){gx_=gy_=gz_=1;}
    const std::size_t safeCells=static_cast<std::size_t>(gx_)*gy_*gz_;
    cellStart_.assign(safeCells+1,0);
    const std::size_t n=px_.size();
    particleCell_.resize(n);cellEntries_.resize(n);
    for(std::size_t i=0;i<n;++i){
        const int cx=std::clamp(static_cast<int>((px_[i]-p.boundsMin.x)/h),0,gx_-1);
        const int cy=std::clamp(static_cast<int>((py_[i]-p.boundsMin.y)/h),0,gy_-1);
        const int cz=std::clamp(static_cast<int>((pz_[i]-p.boundsMin.z)/h),0,gz_-1);
        const std::uint32_t c=static_cast<std::uint32_t>((cz*gy_+cy)*gx_+cx);
        particleCell_[i]=c;++cellStart_[c+1];
    }
    for(std::size_t c=0;c<safeCells;++c)cellStart_[c+1]+=cellStart_[c];
    static thread_local std::vector<std::uint32_t> cursor;
    cursor.assign(cellStart_.begin(),cellStart_.end()-1);
    for(std::size_t i=0;i<n;++i)cellEntries_[cursor[particleCell_[i]]++]=static_cast<std::uint32_t>(i);
}

void SphFluid::step(float dt) {
    const SphParams& p=params;
    const std::size_t n=px_.size();
    if(!n||!std::isfinite(dt)||dt<=0.0f)return;
    const float h=clampFinite(p.h,1e-3f,100.0f,0.1f),h2=h*h;
    const float particleMass=clampFinite(p.particleMass,1e-8f,1e8f,0.125f);
    const float radius=clampFinite(p.particleRadius,1e-4f,h*0.49f,h*0.25f);
    const float poly6=315.0f/(64.0f*PI*std::pow(h,9.0f));
    const float spikyGrad=-45.0f/(PI*std::pow(h,6.0f));
    const float viscLap=45.0f/(PI*std::pow(h,6.0f));
    auto forNeighbors=[&](std::size_t i,auto&& fn){
        const int cx=static_cast<int>(particleCell_[i]%gx_);
        const int cy=static_cast<int>((particleCell_[i]/gx_)%gy_);
        const int cz=static_cast<int>(particleCell_[i]/(gx_*gy_));
        for(int z=std::max(0,cz-1);z<=std::min(gz_-1,cz+1);++z)
          for(int y=std::max(0,cy-1);y<=std::min(gy_-1,cy+1);++y)
            for(int x=std::max(0,cx-1);x<=std::min(gx_-1,cx+1);++x){
              const std::uint32_t cell=static_cast<std::uint32_t>((z*gy_+y)*gx_+x);
              for(std::uint32_t k=cellStart_[cell];k<cellStart_[cell+1];++k)fn(cellEntries_[k]);
            }
    };

    buildGrid();
    // 1) SPH density and non-negative pressure.
    for(std::size_t i=0;i<n;++i){
        float densityValue=0.0f;
        forNeighbors(i,[&](std::uint32_t j){
            const float dx=px_[i]-px_[j],dy=py_[i]-py_[j],dz=pz_[i]-pz_[j];
            const float r2=dx*dx+dy*dy+dz*dz;
            if(r2<h2){const float t=h2-r2;densityValue+=particleMass*poly6*t*t*t;}
        });
        rho_[i]=std::max(densityValue,1e-3f);
        press_[i]=std::max(0.0f,p.stiffness*(rho_[i]-p.restDensity));
    }

    std::fill(ax_.begin(),ax_.end(),p.gravity.x);
    std::fill(ay_.begin(),ay_.end(),p.gravity.y);
    std::fill(az_.begin(),az_.end(),p.gravity.z);
    // 2) Pressure, physical viscosity and surface tension. There is no
    // pre-contact cohesion term: particles cannot "telepathically" join.
    for(std::size_t i=0;i<n;++i){
        float fx=0,fy=0,fz=0;
        forNeighbors(i,[&](std::uint32_t j){
            if(j==i)return;
            const float dx=px_[i]-px_[j],dy=py_[i]-py_[j],dz=pz_[i]-pz_[j];
            const float r2=dx*dx+dy*dy+dz*dz;
            if(r2>=h2||r2<1e-12f)return;
            const float r=std::sqrt(r2),t=h-r;
            const float pf=-particleMass*(press_[i]/(rho_[i]*rho_[i])+press_[j]/(rho_[j]*rho_[j]))*spikyGrad*t*t/r;
            fx+=pf*dx;fy+=pf*dy;fz+=pf*dz;
            const float vf=std::max(0.0f,p.viscosity)*particleMass/(rho_[j]*rho_[i])*viscLap*t;
            fx+=vf*(vx_[j]-vx_[i]);fy+=vf*(vy_[j]-vy_[i]);fz+=vf*(vz_[j]-vz_[i]);
            if(p.surfaceTension!=0.0f){
                const float c=-p.surfaceTension*(t/h)*(t/h)/rho_[i];
                fx+=c*dx/r;fy+=c*dy/r;fz+=c*dz/r;
            }
        });
        ax_[i]+=fx;ay_[i]+=fy;az_[i]+=fz;
    }

    // 3) Persistent contact bonds transfer motion. Bonds are symmetric,
    // momentum-conserving springs with viscous damping along all axes.
    const float breakMultiplier=std::clamp(
        separationCurve_.evaluate(std::max(0.0f,p.viscosity),p.defaultBondSeparationMultiplier),
        1.0f,4.0f);
    const float maxSeparation=2.0f*radius*breakMultiplier;
    bonds_.erase(std::remove_if(bonds_.begin(),bonds_.end(),[&](const SphBond& b){
        if(b.first>=n||b.second>=n)return true;
        const float dx=px_[b.second]-px_[b.first],dy=py_[b.second]-py_[b.first],dz=pz_[b.second]-pz_[b.first];
        return dx*dx+dy*dy+dz*dz>maxSeparation*maxSeparation;
    }),bonds_.end());
    const float transfer=std::clamp(transferCurve_.evaluate(std::max(0.0f,p.viscosity),1.0f),0.0f,10.0f);
    const float bondDamping=std::max(0.0f,p.bondDamping)*transfer;
    for(const SphBond& bond:bonds_){
        const std::size_t a=bond.first,b=bond.second;
        const V3 delta{px_[b]-px_[a],py_[b]-py_[a],pz_[b]-pz_[a]};
        const float distance=length(delta);
        if(distance<1e-7f)continue;
        const V3 normal=scale(delta,1.0f/distance);
        const V3 relative{vx_[b]-vx_[a],vy_[b]-vy_[a],vz_[b]-vz_[a]};
        const float extension=distance-bond.restDistance;
        const float relativeNormal=dot(relative,normal);
        const float spring=std::max(0.0f,p.bondStiffness)*extension;
        const float damping=bondDamping*relativeNormal;
        const V3 force=scale(normal,spring+damping);
        const float invMass=1.0f/particleMass;
        ax_[a]+=force.x*invMass;ay_[a]+=force.y*invMass;az_[a]+=force.z*invMass;
        ax_[b]-=force.x*invMass;ay_[b]-=force.y*invMass;az_[b]-=force.z*invMass;
        // Tangential transfer reduces relative sliding without adding net momentum.
        const V3 tangent=sub(relative,scale(normal,relativeNormal));
        const V3 drag=scale(tangent,bondDamping*0.25f);
        ax_[a]+=drag.x*invMass;ay_[a]+=drag.y*invMass;az_[a]+=drag.z*invMass;
        ax_[b]-=drag.x*invMass;ay_[b]-=drag.y*invMass;az_[b]-=drag.z*invMass;
    }

    // 4) Semi-implicit integration and container collisions.
    const float restitution=std::clamp(p.boundDamping,0.0f,1.0f);
    for(std::size_t i=0;i<n;++i){
        vx_[i]+=ax_[i]*dt;vy_[i]+=ay_[i]*dt;vz_[i]+=az_[i]*dt;
        const float speed=std::sqrt(vx_[i]*vx_[i]+vy_[i]*vy_[i]+vz_[i]*vz_[i]);
        if(speed>p.maxSpeed&&speed>1e-8f){const float factor=p.maxSpeed/speed;vx_[i]*=factor;vy_[i]*=factor;vz_[i]*=factor;}
        px_[i]+=vx_[i]*dt;py_[i]+=vy_[i]*dt;pz_[i]+=vz_[i]*dt;
        auto wall=[&](float& position,float& velocity,float lo,float hi){
            const float safeLo=lo+radius,safeHi=hi-radius;
            if(position<safeLo){position=safeLo;if(velocity<0)velocity=-velocity*restitution;}
            else if(position>safeHi){position=safeHi;if(velocity>0)velocity=-velocity*restitution;}
        };
        wall(px_[i],vx_[i],p.boundsMin.x,p.boundsMax.x);
        wall(py_[i],vy_[i],p.boundsMin.y,p.boundsMax.y);
        wall(pz_[i],vz_[i],p.boundsMin.z,p.boundsMax.z);
    }

    // 5) Rebuild the spatial hash at post-integration positions. Resolve
    // sphere contacts, then create a persistent bond only at actual contact.
    buildGrid();
    std::vector<std::uint64_t> existing;
    existing.reserve(bonds_.size()*2+1);
    for(const auto& b:bonds_)existing.push_back(pairKey(b.first,b.second));
    std::sort(existing.begin(),existing.end());
    const float diameter=2.0f*radius;
    const float contactLimit=diameter+std::max(0.0f,p.bondContactSlop);
    const float restitutionContact=std::clamp(p.contactRestitution,0.0f,1.0f);
    std::vector<SphBond> newContacts;
    for(std::size_t i=0;i<n;++i){
        forNeighbors(i,[&](std::uint32_t j){
            if(j<=i)return;
            float dx=px_[j]-px_[i],dy=py_[j]-py_[i],dz=pz_[j]-pz_[i];
            float distance=std::sqrt(dx*dx+dy*dy+dz*dz);
            if(!std::isfinite(distance)||distance>contactLimit)return;
            V3 normal=distance>1e-7f?V3{dx/distance,dy/distance,dz/distance}:V3{1,0,0};
            const float penetration=diameter-distance;
            if(penetration>0.0f){
                const float correction=0.5f*(penetration+1e-5f);
                px_[i]-=normal.x*correction;py_[i]-=normal.y*correction;pz_[i]-=normal.z*correction;
                px_[j]+=normal.x*correction;py_[j]+=normal.y*correction;pz_[j]+=normal.z*correction;
            }
            const V3 relative{vx_[j]-vx_[i],vy_[j]-vy_[i],vz_[j]-vz_[i]};
            const float normalVelocity=dot(relative,normal);
            if(normalVelocity<0.0f){
                const float impulse=-(1.0f+restitutionContact)*normalVelocity*0.5f;
                vx_[i]-=normal.x*impulse;vy_[i]-=normal.y*impulse;vz_[i]-=normal.z*impulse;
                vx_[j]+=normal.x*impulse;vy_[j]+=normal.y*impulse;vz_[j]+=normal.z*impulse;
            }
            const std::uint64_t key=pairKey(static_cast<std::uint32_t>(i),j);
            if(!std::binary_search(existing.begin(),existing.end(),key))
                newContacts.push_back({static_cast<std::uint32_t>(i),j,diameter});
        });
    }
    bonds_.insert(bonds_.end(),newContacts.begin(),newContacts.end());
    std::sort(bonds_.begin(),bonds_.end(),[](const SphBond&a,const SphBond&b){
        return a.first==b.first?a.second<b.second:a.first<b.first;
    });
    bonds_.erase(std::unique(bonds_.begin(),bonds_.end(),[](const SphBond&a,const SphBond&b){
        return a.first==b.first&&a.second==b.second;
    }),bonds_.end());
}

std::vector<std::uint32_t> SphFluid::clusterLabels() const {
    const std::size_t n=px_.size();
    std::vector<std::uint32_t> parent(n);
    std::iota(parent.begin(),parent.end(),0u);
    const auto findRoot=[&parent](std::uint32_t value){
        std::uint32_t root=value;
        while(parent[root]!=root)root=parent[root];
        while(parent[value]!=value){const std::uint32_t next=parent[value];parent[value]=root;value=next;}
        return root;
    };
    for(const auto& bond:bonds_)if(bond.first<n&&bond.second<n){
        const std::uint32_t a=findRoot(bond.first),b=findRoot(bond.second);
        if(a!=b)parent[std::max(a,b)]=std::min(a,b);
    }
    for(std::uint32_t i=0;i<n;++i)parent[i]=findRoot(i);
    return parent;
}

std::size_t SphFluid::clusterCount() const {
    const auto labels=clusterLabels();
    std::vector<std::uint32_t> roots=labels;
    std::sort(roots.begin(),roots.end());
    roots.erase(std::unique(roots.begin(),roots.end()),roots.end());
    return roots.size();
}

void SphFluid::rebuildSurface(float cellSize,float isoDensity) {
    surfaceMesh_={};
    if(px_.empty())return;
    if(!std::isfinite(cellSize)||cellSize<=0.0f)cellSize=std::max(params.h*0.5f,params.particleRadius);
    if(!std::isfinite(isoDensity)||isoDensity<=0.0f)isoDensity=params.restDensity*0.5f;
    buildGrid();
    const float h=std::max(params.h,1e-3f),h2=h*h;
    const float poly6=315.0f/(64.0f*PI*std::pow(h,9.0f));
    const auto sampleDensity=[&](V3 point){
        const int cx=std::clamp(static_cast<int>((point.x-params.boundsMin.x)/h),0,gx_-1);
        const int cy=std::clamp(static_cast<int>((point.y-params.boundsMin.y)/h),0,gy_-1);
        const int cz=std::clamp(static_cast<int>((point.z-params.boundsMin.z)/h),0,gz_-1);
        float densityValue=0.0f;
        for(int z=std::max(0,cz-1);z<=std::min(gz_-1,cz+1);++z)
         for(int y=std::max(0,cy-1);y<=std::min(gy_-1,cy+1);++y)
          for(int x=std::max(0,cx-1);x<=std::min(gx_-1,cx+1);++x){
           const std::uint32_t cell=static_cast<std::uint32_t>((z*gy_+y)*gx_+x);
           for(std::uint32_t k=cellStart_[cell];k<cellStart_[cell+1];++k){
            const std::uint32_t j=cellEntries_[k];
            const float dx=point.x-px_[j],dy=point.y-py_[j],dz=point.z-pz_[j];
            const float r2=dx*dx+dy*dy+dz*dz;
            if(r2<h2){const float t=h2-r2;densityValue+=params.particleMass*poly6*t*t*t;}
           }
          }
        return densityValue;
    };
    const auto gridCount=[&](float lo,float hi){
        return std::max(1,std::min(128,static_cast<int>(std::ceil((hi-lo)/cellSize))));
    };
    int nx=gridCount(params.boundsMin.x,params.boundsMax.x);
    int ny=gridCount(params.boundsMin.y,params.boundsMax.y);
    int nz=gridCount(params.boundsMin.z,params.boundsMax.z);
    while(static_cast<std::uint64_t>(nx+1)*(ny+1)*(nz+1)>200000ull){
        cellSize*=1.25f;
        nx=gridCount(params.boundsMin.x,params.boundsMax.x);
        ny=gridCount(params.boundsMin.y,params.boundsMax.y);
        nz=gridCount(params.boundsMin.z,params.boundsMax.z);
    }
    const V3 lo=params.boundsMin,span{
        (params.boundsMax.x-lo.x)/nx,(params.boundsMax.y-lo.y)/ny,(params.boundsMax.z-lo.z)/nz};
    const std::size_t nodeCount=static_cast<std::size_t>(nx+1)*(ny+1)*(nz+1);
    std::vector<float> field(nodeCount);
    const auto index=[&](int x,int y,int z){return static_cast<std::size_t>((z*(ny+1)+y)*(nx+1)+x);};
    for(int z=0;z<=nz;++z)for(int y=0;y<=ny;++y)for(int x=0;x<=nx;++x){
        const V3 point{lo.x+span.x*x,lo.y+span.y*y,lo.z+span.z*z};
        field[index(x,y,z)]=sampleDensity(point);
    }
    const std::array<std::array<int,4>,6> tetra={{{0,5,1,7},{0,1,3,7},{0,3,2,7},{0,2,6,7},{0,6,4,7},{0,4,5,7}}};
    const std::array<std::array<int,2>,6> edges={{{0,1},{0,2},{0,3},{1,2},{1,3},{2,3}}};
    const std::array<std::array<int,3>,8> corner={{{0,0,0},{1,0,0},{0,1,0},{1,1,0},{0,0,1},{1,0,1},{0,1,1},{1,1,1}}};
    auto emitTriangle=[&](V3 a,V3 b,V3 c,V3 outward){
        V3 normal=normalize(cross(sub(b,a),sub(c,a)),outward);
        if(dot(normal,outward)<0.0f){std::swap(b,c);normal=scale(normal,-1.0f);}
        const std::uint32_t base=static_cast<std::uint32_t>(surfaceMesh_.vertices.size());
        surfaceMesh_.vertices.push_back(a);surfaceMesh_.vertices.push_back(b);surfaceMesh_.vertices.push_back(c);
        surfaceMesh_.normals.push_back(normal);surfaceMesh_.normals.push_back(normal);surfaceMesh_.normals.push_back(normal);
        surfaceMesh_.indices.push_back(base);surfaceMesh_.indices.push_back(base+1);surfaceMesh_.indices.push_back(base+2);
    };
    for(int z=0;z<nz;++z)for(int y=0;y<ny;++y)for(int x=0;x<nx;++x){
        std::array<V3,8> positions{};std::array<float,8> values{};
        for(int c=0;c<8;++c){const int gx=x+corner[c][0],gy=y+corner[c][1],gz=z+corner[c][2];
            positions[c]={lo.x+span.x*gx,lo.y+span.y*gy,lo.z+span.z*gz};values[c]=field[index(gx,gy,gz)];}
        for(const auto& t:tetra){
            std::array<V3,4> crossings{};int crossingCount=0;V3 insideCenter{},outsideCenter{};int insideCount=0,outsideCount=0;
            for(int q=0;q<4;++q){const int c=t[q];if(values[c]>=isoDensity){insideCenter=add(insideCenter,positions[c]);++insideCount;}else{outsideCenter=add(outsideCenter,positions[c]);++outsideCount;}}
            if(insideCount==0||outsideCount==0)continue;
            insideCenter=scale(insideCenter,1.0f/insideCount);outsideCenter=scale(outsideCenter,1.0f/outsideCount);
            const V3 outward=normalize(sub(outsideCenter,insideCenter),{0,1,0});
            for(const auto& edge:edges){
                const int ca=t[edge[0]],cb=t[edge[1]];
                const bool ia=values[ca]>=isoDensity,ib=values[cb]>=isoDensity;
                if(ia==ib)continue;
                const float denom=values[cb]-values[ca];
                const float alpha=std::clamp((isoDensity-values[ca])/(std::abs(denom)>1e-8f?denom:1e-8f),0.0f,1.0f);
                crossings[crossingCount++]=add(positions[ca],scale(sub(positions[cb],positions[ca]),alpha));
            }
            if(crossingCount<3)continue;
            if(crossingCount==3){emitTriangle(crossings[0],crossings[1],crossings[2],outward);continue;}
            V3 center{};for(int q=0;q<4;++q)center=add(center,crossings[q]);center=scale(center,0.25f);
            V3 axis=normalize(sub(crossings[0],center),{1,0,0});
            V3 tangent=normalize(cross(outward,axis),{0,0,1});
            std::array<int,4> order={0,1,2,3};
            std::sort(order.begin(),order.end(),[&](int a,int b){
                const V3 va=sub(crossings[a],center),vb=sub(crossings[b],center);
                return std::atan2(dot(va,tangent),dot(va,axis))<
                       std::atan2(dot(vb,tangent),dot(vb,axis));
            });
            emitTriangle(crossings[order[0]],crossings[order[1]],crossings[order[2]],outward);
            emitTriangle(crossings[order[0]],crossings[order[2]],crossings[order[3]],outward);
        }
    }
    surfaceMesh_.revision=++surfaceRevision_;
}

float SphFluid::kineticEnergy() const {
    double energy=0.0;
    for(std::size_t i=0;i<px_.size();++i)
        energy+=0.5*params.particleMass*(vx_[i]*vx_[i]+vy_[i]*vy_[i]+vz_[i]*vz_[i]);
    return static_cast<float>(energy);
}
float SphFluid::averageDensity() const {
    double sum=0.0;for(float value:rho_)sum+=value;
    return rho_.empty()?0.0f:static_cast<float>(sum/rho_.size());
}

// ----------------------------- Rejilla (humo) -------------------------------
SmokeGrid::SmokeGrid(int nx, int ny, int nz, float cell) : nx_(nx), ny_(ny), nz_(nz), h_(cell) {
    const std::size_t n = static_cast<std::size_t>(nx) * ny * nz;
    for (auto* f : {&u_, &v_, &w_, &d_, &t_, &p_, &div_, &tmp0_, &tmp1_, &tmp2_, &tmp3_}) f->assign(n, 0.0f);
}

void SmokeGrid::addSource(int x, int y, int z, float d, float t) {
    if (x < 0 || y < 0 || z < 0 || x >= nx_ || y >= ny_ || z >= nz_) return;
    d_[idx(x, y, z)] += d; t_[idx(x, y, z)] += t;
}
void SmokeGrid::addVelocity(int x, int y, int z, V3 v) {
    if (x < 0 || y < 0 || z < 0 || x >= nx_ || y >= ny_ || z >= nz_) return;
    const int i = idx(x, y, z); u_[i] += v.x; v_[i] += v.y; w_[i] += v.z;
}

float SmokeGrid::sample(const std::vector<float>& f, float x, float y, float z) const {
    x = std::max(0.5f, std::min(nx_ - 1.5f, x)); y = std::max(0.5f, std::min(ny_ - 1.5f, y)); z = std::max(0.5f, std::min(nz_ - 1.5f, z));
    const int i = static_cast<int>(x), j = static_cast<int>(y), k = static_cast<int>(z);
    const float fx = x - i, fy = y - j, fz = z - k;
    auto L = [](float a, float b, float t) { return a + (b - a) * t; };
    return L(L(L(f[idx(i, j, k)], f[idx(i + 1, j, k)], fx), L(f[idx(i, j + 1, k)], f[idx(i + 1, j + 1, k)], fx), fy),
             L(L(f[idx(i, j, k + 1)], f[idx(i + 1, j, k + 1)], fx), L(f[idx(i, j + 1, k + 1)], f[idx(i + 1, j + 1, k + 1)], fx), fy), fz);
}

void SmokeGrid::advect(const std::vector<float>& src, std::vector<float>& dst, float dt) {
    const float s = dt / h_;
    for (int z = 0; z < nz_; ++z) for (int y = 0; y < ny_; ++y) for (int x = 0; x < nx_; ++x) {
        const int i = idx(x, y, z);
        dst[i] = sample(src, x - u_[i] * s, y - v_[i] * s, z - w_[i] * s);   // semi-lagrangiana hacia atrás
    }
}

void SmokeGrid::enforceBounds() {   // paredes sólidas: velocidad normal nula
    for (int z = 0; z < nz_; ++z) for (int y = 0; y < ny_; ++y) { u_[idx(0, y, z)] = 0; u_[idx(nx_ - 1, y, z)] = 0; }
    for (int z = 0; z < nz_; ++z) for (int x = 0; x < nx_; ++x) { v_[idx(x, 0, z)] = 0; v_[idx(x, ny_ - 1, z)] = 0; }
    for (int y = 0; y < ny_; ++y) for (int x = 0; x < nx_; ++x) { w_[idx(x, y, 0)] = 0; w_[idx(x, y, nz_ - 1)] = 0; }
}

void SmokeGrid::project() {
    enforceBounds();
    std::fill(p_.begin(), p_.end(), 0.0f);
    for (int z = 1; z < nz_ - 1; ++z) for (int y = 1; y < ny_ - 1; ++y) for (int x = 1; x < nx_ - 1; ++x)
        div_[idx(x, y, z)] = -0.5f * h_ * ((u_[idx(x + 1, y, z)] - u_[idx(x - 1, y, z)]) + (v_[idx(x, y + 1, z)] - v_[idx(x, y - 1, z)]) +
                                           (w_[idx(x, y, z + 1)] - w_[idx(x, y, z - 1)]));
    for (int it = 0; it < pressureIterations; ++it)   // Gauss-Seidel
        for (int z = 1; z < nz_ - 1; ++z) for (int y = 1; y < ny_ - 1; ++y) for (int x = 1; x < nx_ - 1; ++x)
            p_[idx(x, y, z)] = (div_[idx(x, y, z)] + p_[idx(x - 1, y, z)] + p_[idx(x + 1, y, z)] + p_[idx(x, y - 1, z)] +
                                p_[idx(x, y + 1, z)] + p_[idx(x, y, z - 1)] + p_[idx(x, y, z + 1)]) / 6.0f;
    for (int z = 1; z < nz_ - 1; ++z) for (int y = 1; y < ny_ - 1; ++y) for (int x = 1; x < nx_ - 1; ++x) {
        u_[idx(x, y, z)] -= 0.5f * (p_[idx(x + 1, y, z)] - p_[idx(x - 1, y, z)]) / h_;
        v_[idx(x, y, z)] -= 0.5f * (p_[idx(x, y + 1, z)] - p_[idx(x, y - 1, z)]) / h_;
        w_[idx(x, y, z)] -= 0.5f * (p_[idx(x, y, z + 1)] - p_[idx(x, y, z - 1)]) / h_;
    }
    enforceBounds();
}

void SmokeGrid::step(float dt) {
    // boyancia: temperatura sube, densidad pesa
    for (std::size_t i = 0; i < d_.size(); ++i) v_[i] += dt * (buoyancy * (t_[i] - ambientTemperature) - smokeWeight * d_[i]);
    if (vorticity > 0.0f) {   // confinamiento de vorticidad (Fedkiw 2001)
        std::vector<float>& wx = tmp0_; std::vector<float>& wy = tmp1_; std::vector<float>& wz = tmp2_;
        std::vector<float>& wm = tmp3_;
        for (int z = 1; z < nz_ - 1; ++z) for (int y = 1; y < ny_ - 1; ++y) for (int x = 1; x < nx_ - 1; ++x) {
            const int i = idx(x, y, z);
            wx[i] = (w_[idx(x, y + 1, z)] - w_[idx(x, y - 1, z)] - v_[idx(x, y, z + 1)] + v_[idx(x, y, z - 1)]) * 0.5f / h_;
            wy[i] = (u_[idx(x, y, z + 1)] - u_[idx(x, y, z - 1)] - w_[idx(x + 1, y, z)] + w_[idx(x - 1, y, z)]) * 0.5f / h_;
            wz[i] = (v_[idx(x + 1, y, z)] - v_[idx(x - 1, y, z)] - u_[idx(x, y + 1, z)] + u_[idx(x, y - 1, z)]) * 0.5f / h_;
            wm[i] = std::sqrt(wx[i] * wx[i] + wy[i] * wy[i] + wz[i] * wz[i]);
        }
        for (int z = 2; z < nz_ - 2; ++z) for (int y = 2; y < ny_ - 2; ++y) for (int x = 2; x < nx_ - 2; ++x) {
            const int i = idx(x, y, z);
            float gx = (wm[idx(x + 1, y, z)] - wm[idx(x - 1, y, z)]) * 0.5f, gy = (wm[idx(x, y + 1, z)] - wm[idx(x, y - 1, z)]) * 0.5f,
                  gz = (wm[idx(x, y, z + 1)] - wm[idx(x, y, z - 1)]) * 0.5f;
            const float gl = std::sqrt(gx * gx + gy * gy + gz * gz) + 1e-6f;
            gx /= gl; gy /= gl; gz /= gl;
            u_[i] += dt * vorticity * h_ * (gy * wz[i] - gz * wy[i]);
            v_[i] += dt * vorticity * h_ * (gz * wx[i] - gx * wz[i]);
            w_[i] += dt * vorticity * h_ * (gx * wy[i] - gy * wx[i]);
        }
    }
    project();
    // advección: velocidad primero (copias), luego escalares con la velocidad nueva
    std::vector<float> u0 = u_, v0 = v_, w0 = w_;
    advect(u0, tmp0_, dt); advect(v0, tmp1_, dt); advect(w0, tmp2_, dt);
    u_.swap(tmp0_); v_.swap(tmp1_); w_.swap(tmp2_);
    project();
    advect(d_, tmp0_, dt); d_.swap(tmp0_);
    advect(t_, tmp1_, dt); t_.swap(tmp1_);
    for (std::size_t i = 0; i < d_.size(); ++i) { d_[i] *= dissipation; t_[i] *= dissipation; }
}

float SmokeGrid::maxDivergence() const {
    float worst = 0.0f;
    for (int z = 1; z < nz_ - 1; ++z) for (int y = 1; y < ny_ - 1; ++y) for (int x = 1; x < nx_ - 1; ++x) {
        const float div = 0.5f * ((u_[idx(x + 1, y, z)] - u_[idx(x - 1, y, z)]) + (v_[idx(x, y + 1, z)] - v_[idx(x, y - 1, z)]) +
                                  (w_[idx(x, y, z + 1)] - w_[idx(x, y, z - 1)]));
        worst = std::max(worst, std::abs(div));
    }
    return worst;
}
float SmokeGrid::totalDensity() const { double s = 0; for (float d : d_) s += d; return static_cast<float>(s); }
V3 SmokeGrid::densityCentroid() const {
    double sx = 0, sy = 0, sz = 0, m = 0;
    for (int z = 0; z < nz_; ++z) for (int y = 0; y < ny_; ++y) for (int x = 0; x < nx_; ++x) {
        const double d = d_[idx(x, y, z)]; sx += d * x; sy += d * y; sz += d * z; m += d;
    }
    return m > 0 ? V3{static_cast<float>(sx / m), static_cast<float>(sy / m), static_cast<float>(sz / m)} : V3{};
}

}  // namespace fluids
