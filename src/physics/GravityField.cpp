#include "physics/GravityField.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rpge::physics {
namespace {
constexpr double PI = 3.1415926535897932384626433832795;

bool finite(const Vec3& v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
Vec3 add(const Vec3& a,const Vec3& b) noexcept {
    return Vec3(a.x+b.x,a.y+b.y,a.z+b.z);
}
Vec3 sub(const Vec3& a,const Vec3& b) noexcept {
    return Vec3(a.x-b.x,a.y-b.y,a.z-b.z);
}
Vec3 mul(const Vec3& a,double s) noexcept {
    return Vec3(a.x*s,a.y*s,a.z*s);
}
double dot(const Vec3& a,const Vec3& b) noexcept {
    return a.x*b.x+a.y*b.y+a.z*b.z;
}
Vec3 cross(const Vec3& a,const Vec3& b) noexcept {
    return Vec3(a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x);
}
double length(const Vec3& a) noexcept { return std::sqrt(dot(a,a)); }

struct ElementGeometry {
    double volume = 0.0;
    std::array<Vec3,4> shapeGradients{};
};

bool elementGeometry(
    const GravityFieldMesh& mesh,const GravityTetrahedron& element,
    ElementGeometry& out) {
    for(std::uint32_t id:element.nodes) if(id>=mesh.nodes.size()) return false;
    const Vec3& p0=mesh.nodes[element.nodes[0]];
    const Vec3 e1=sub(mesh.nodes[element.nodes[1]],p0);
    const Vec3 e2=sub(mesh.nodes[element.nodes[2]],p0);
    const Vec3 e3=sub(mesh.nodes[element.nodes[3]],p0);
    const double determinant=dot(e1,cross(e2,e3));
    if(!std::isfinite(determinant)||std::abs(determinant)<1e-14) return false;
    out.volume=std::abs(determinant)/6.0;
    const double inverse=1.0/determinant;
    out.shapeGradients[1]=mul(cross(e2,e3),inverse);
    out.shapeGradients[2]=mul(cross(e3,e1),inverse);
    out.shapeGradients[3]=mul(cross(e1,e2),inverse);
    out.shapeGradients[0]=mul(add(add(out.shapeGradients[1],
        out.shapeGradients[2]),out.shapeGradients[3]),-1.0);
    return true;
}

double norm2(const std::vector<double>& v) {
    double sum=0.0;
    for(double x:v) sum+=x*x;
    return sum;
}

void multiply(
    const std::vector<std::unordered_map<std::size_t,double>>& rows,
    const std::vector<double>& x,std::vector<double>& y) {
    y.assign(rows.size(),0.0);
    for(std::size_t row=0;row<rows.size();++row)
        for(const auto& item:rows[row]) y[row]+=item.second*x[item.first];
}
}

GravityFieldSolver::GravityFieldSolver(GravityFieldConfig config)
    :config_(sanitize(config)) {}
void GravityFieldSolver::setConfig(GravityFieldConfig config) {
    config_=sanitize(config);
}
GravityFieldConfig GravityFieldSolver::sanitize(GravityFieldConfig c) noexcept {
    if(!std::isfinite(c.gravitationalConstant)||c.gravitationalConstant<=0.0)
        c.gravitationalConstant=6.67430e-11;
    if(!std::isfinite(c.relativeTolerance)||c.relativeTolerance<=0.0||c.relativeTolerance>=1.0)
        c.relativeTolerance=1e-9;
    c.maximumIterations=std::clamp(c.maximumIterations,1u,100000u);
    if(!std::isfinite(c.defaultPortalConductance)||c.defaultPortalConductance<=0.0)
        c.defaultPortalConductance=100.0;
    return c;
}

GravityFieldResult GravityFieldSolver::solve(const GravityFieldMesh& mesh) const {
    GravityFieldResult result;
    const std::size_t count=mesh.nodes.size();
    if(count<4){result.error="Gravity FEM requires at least four nodes.";return result;}
    for(const Vec3& p:mesh.nodes) if(!finite(p)){
        result.error="Gravity FEM mesh contains a non-finite node.";return result;
    }
    if(!mesh.nodalMassKg.empty()&&mesh.nodalMassKg.size()!=count){
        result.error="Nodal mass count must match FEM node count.";return result;
    }
    if(!mesh.fixedPotentialNodes.empty()&&mesh.fixedPotentialNodes.size()!=count){
        result.error="Fixed-potential mask must match FEM node count.";return result;
    }
    if(!mesh.fixedPotentialValues.empty()&&mesh.fixedPotentialValues.size()!=count){
        result.error="Fixed-potential values must match FEM node count.";return result;
    }
    if(!finite(mesh.fallbackAcceleration)){
        result.error="Gravity FEM fallback acceleration is non-finite.";return result;
    }

    std::vector<std::unordered_map<std::size_t,double>> matrix(count);
    std::vector<double> rhs(count,0.0);
    std::vector<Vec3> gradientSums(count,Vec3());
    std::vector<double> gradientWeights(count,0.0);
    const double sourceScale=4.0*PI*config_.gravitationalConstant;

    for(const GravityTetrahedron& element:mesh.tetrahedra){
        if(!std::isfinite(element.massDensityKgPerM3)||element.massDensityKgPerM3<0.0){
            result.error="Gravity FEM element has invalid mass density.";return result;
        }
        ElementGeometry geometry;
        if(!elementGeometry(mesh,element,geometry)){
            result.error="Gravity FEM contains a degenerate or invalid tetrahedron.";return result;
        }
        const double mass=element.massDensityKgPerM3*geometry.volume;
        result.sourceMassKg+=mass;
        for(std::size_t i=0;i<4;++i){
            const std::size_t ni=element.nodes[i];
            rhs[ni]-=sourceScale*element.massDensityKgPerM3*geometry.volume*0.25;
            for(std::size_t j=0;j<4;++j){
                const std::size_t nj=element.nodes[j];
                matrix[ni][nj]+=geometry.volume*
                    dot(geometry.shapeGradients[i],geometry.shapeGradients[j]);
            }
        }
    }

    if(!mesh.nodalMassKg.empty()){
        for(std::size_t i=0;i<count;++i){
            const double mass=mesh.nodalMassKg[i];
            if(!std::isfinite(mass)||mass<0.0){
                result.error="Gravity FEM contains invalid nodal mass.";return result;
            }
            result.sourceMassKg+=mass;
            rhs[i]-=sourceScale*mass;
        }
    }

    for(const GravityPortalLink& link:mesh.portalLinks){
        if(link.firstNode>=count||link.secondNode>=count||
           !std::isfinite(link.conductance)||link.conductance<=0.0){
            result.error="Gravity portal coupling contains an invalid node or conductance.";
            return result;
        }
        if(link.firstNode==link.secondNode) continue;
        const std::size_t a=link.firstNode,b=link.secondNode;
        const double k=link.conductance;
        // Symmetric penalty term k*(Phi_a-Phi_b)^2/2. It conserves
        // source mass and cannot create a non-zero field by itself.
        matrix[a][a]+=k; matrix[b][b]+=k;
        matrix[a][b]-=k; matrix[b][a]-=k;
    }

    std::vector<std::uint8_t> fixed(count,0);
    if(!mesh.fixedPotentialNodes.empty()) fixed=mesh.fixedPotentialNodes;
    std::vector<double> boundaryValues(count,0.0);
    if(!mesh.fixedPotentialValues.empty()) {
        boundaryValues=mesh.fixedPotentialValues;
        for(double value:boundaryValues) if(!std::isfinite(value)){
            result.error="Gravity FEM boundary contains a non-finite potential.";return result;
        }
    }
    if(std::none_of(fixed.begin(),fixed.end(),[](std::uint8_t v){return v!=0;}))
        fixed[0]=1;
    // Eliminate Dirichlet columns and move their known terms to the RHS.
    for(std::size_t i=0;i<count;++i) if(fixed[i]){
        for(std::size_t row=0;row<count;++row){
            if(row==i) continue;
            const auto coefficient=matrix[row].find(i);
            if(coefficient!=matrix[row].end()){
                rhs[row]-=coefficient->second*boundaryValues[i];
                matrix[row].erase(coefficient);
            }
        }
        matrix[i].clear(); matrix[i][i]=1.0; rhs[i]=boundaryValues[i];
    }

    std::vector<double> diagonal(count,0.0);
    for(std::size_t i=0;i<count;++i){
        const auto it=matrix[i].find(i);
        if(it==matrix[i].end()||!std::isfinite(it->second)||it->second<=0.0){
            result.error="Gravity FEM matrix is singular or has an invalid diagonal.";
            return result;
        }
        diagonal[i]=it->second;
    }

    std::vector<double> x(count,0.0),r=rhs,z(count),p(count),ap;
    const double rhsNorm=std::sqrt(norm2(rhs));
    if(rhsNorm<=1e-30){
        result.potential=std::move(x);
        result.nodalAcceleration.assign(count,Vec3());
        result.residualNorm=0.0;result.converged=true;
        return result;
    }
    for(std::size_t i=0;i<count;++i) z[i]=r[i]/diagonal[i];
    p=z;
    double rz=0.0;for(std::size_t i=0;i<count;++i)rz+=r[i]*z[i];
    const double tolerance=std::max(1e-24,rhsNorm*config_.relativeTolerance);
    for(std::uint32_t iteration=0;iteration<config_.maximumIterations;++iteration){
        multiply(matrix,p,ap);
        double denominator=0.0;
        for(std::size_t i=0;i<count;++i) denominator+=p[i]*ap[i];
        if(!std::isfinite(denominator)||denominator<=1e-40) break;
        const double alpha=rz/denominator;
        for(std::size_t i=0;i<count;++i){x[i]+=alpha*p[i];r[i]-=alpha*ap[i];}
        result.iterations=iteration+1;
        result.residualNorm=std::sqrt(norm2(r));
        if(result.residualNorm<=tolerance){result.converged=true;break;}
        double nextRz=0.0;
        for(std::size_t i=0;i<count;++i){z[i]=r[i]/diagonal[i];nextRz+=r[i]*z[i];}
        if(!std::isfinite(nextRz)||std::abs(rz)<=1e-40) break;
        const double beta=nextRz/rz;
        for(std::size_t i=0;i<count;++i)p[i]=z[i]+beta*p[i];
        rz=nextRz;
    }
    if(!result.converged){
        result.error="Gravity FEM conjugate-gradient solve did not converge.";
        return result;
    }

    result.potential=std::move(x);
    result.nodalAcceleration.assign(count,Vec3());
    for(const GravityTetrahedron& element:mesh.tetrahedra){
        ElementGeometry geometry;
        if(!elementGeometry(mesh,element,geometry)) continue;
        Vec3 gradient;
        for(std::size_t i=0;i<4;++i)
            gradient=add(gradient,mul(geometry.shapeGradients[i],
                result.potential[element.nodes[i]]));
        const Vec3 acceleration=mul(gradient,-1.0);
        for(std::uint32_t node:element.nodes){
            result.nodalAcceleration[node]=add(
                result.nodalAcceleration[node],mul(acceleration,geometry.volume));
            gradientWeights[node]+=geometry.volume;
        }
    }
    for(std::size_t i=0;i<count;++i)
        if(gradientWeights[i]>0.0)
            result.nodalAcceleration[i]=mul(result.nodalAcceleration[i],
                1.0/gradientWeights[i]);
    return result;
}

std::vector<GravityPortalLink> GravityFieldSolver::portalLinksFrom(
    const PortalSystem& portals,double conductance) {
    std::vector<GravityPortalLink> links;
    if(!std::isfinite(conductance)||conductance<=0.0)return links;
    for(const Portal& entry:portals.portals()){
        const Portal* exit=portals.findPortal(entry.linkedPortalId);
        if(!exit||entry.stableId>=exit->stableId||
           entry.gravityBoundaryNodes.empty()||
           entry.gravityBoundaryNodes.size()!=exit->gravityBoundaryNodes.size())continue;
        const std::size_t n=entry.gravityBoundaryNodes.size();
        // Portal traversal contains a 180-degree local-Y flip.
        const bool regularNinePointGrid=n==9;
        for(std::size_t i=0;i<n;++i) {
            const std::size_t paired=regularNinePointGrid
                ? (i/3u)*3u+(2u-(i%3u)) : i;
            if(entry.gravityBoundaryNodes[i]!=exit->gravityBoundaryNodes[paired])
                links.push_back({entry.gravityBoundaryNodes[i],
                                 exit->gravityBoundaryNodes[paired],conductance});
        }
    }
    return links;
}

Vec3 GravityFieldSolver::sampleAcceleration(
    const GravityFieldMesh& mesh,const GravityFieldResult& field,
    const Vec3& position) noexcept {
    if(!finite(position)) return Vec3();
    if(!field||field.nodalAcceleration.size()!=mesh.nodes.size())
        return mesh.fallbackAcceleration;
    // Interpolate the nodal field within the first containing tetrahedron.
    for(const GravityTetrahedron& element:mesh.tetrahedra){
        ElementGeometry g;
        if(!elementGeometry(mesh,element,g))continue;
        const Vec3& p0=mesh.nodes[element.nodes[0]];
        const Vec3 d=sub(position,p0);
        const Vec3 e1=sub(mesh.nodes[element.nodes[1]],p0);
        const Vec3 e2=sub(mesh.nodes[element.nodes[2]],p0);
        const Vec3 e3=sub(mesh.nodes[element.nodes[3]],p0);
        const double det=dot(e1,cross(e2,e3));
        const double w1=dot(d,cross(e2,e3))/det;
        const double w2=dot(e1,cross(d,e3))/det;
        const double w3=dot(e1,cross(e2,d))/det;
        const double w0=1.0-w1-w2-w3;
        constexpr double epsilon=1e-8;
        if(w0>=-epsilon&&w1>=-epsilon&&w2>=-epsilon&&w3>=-epsilon&&
           w0<=1.0+epsilon&&w1<=1.0+epsilon&&w2<=1.0+epsilon&&w3<=1.0+epsilon){
            Vec3 value;
            value=add(value,mul(field.nodalAcceleration[element.nodes[0]],w0));
            value=add(value,mul(field.nodalAcceleration[element.nodes[1]],w1));
            value=add(value,mul(field.nodalAcceleration[element.nodes[2]],w2));
            value=add(value,mul(field.nodalAcceleration[element.nodes[3]],w3));
            return value;
        }
    }
    return mesh.fallbackAcceleration;
}
GravityFieldMesh GravityFieldMeshBuilder::buildFromAabbs(
    const std::vector<GravitySourceAabb>& sources,
    PortalSystem& portals,
    GravityFieldBuildConfig config) {
    GravityFieldMesh mesh;
    const auto validVector=[](const Vec3& value) {
        return finite(value);
    };
    if(sources.empty()) return mesh;
    if(!std::isfinite(config.cellSize)||config.cellSize<=0.0)
        config.cellSize=1.0;
    if(!std::isfinite(config.paddingCells)||config.paddingCells<0.5)
        config.paddingCells=1.5;
    config.maximumNodes=std::clamp(config.maximumNodes,64u,1000000u);
    config.maximumCells=std::clamp(config.maximumCells,8u,500000u);
    if(!std::isfinite(config.portalConductance)||config.portalConductance<=0.0)
        config.portalConductance=100.0;
    if(!finite(config.uniformGravity)) config.uniformGravity=Vec3(0.0,-9.81,0.0);
    mesh.fallbackAcceleration=config.uniformGravity;

    Vec3 minimum(std::numeric_limits<double>::max(),
                 std::numeric_limits<double>::max(),
                 std::numeric_limits<double>::max());
    Vec3 maximum(-std::numeric_limits<double>::max(),
                 -std::numeric_limits<double>::max(),
                 -std::numeric_limits<double>::max());
    bool hasValidSource=false;
    for(const GravitySourceAabb& source:sources) {
        if(!validVector(source.center)||!validVector(source.halfExtent)||
           !std::isfinite(source.massKg)||source.massKg<0.0||
           source.halfExtent.x<=0.0||source.halfExtent.y<=0.0||
           source.halfExtent.z<=0.0) continue;
        const Quat rotation=source.orientation.normalized();
        const Vec3 ax=rotation.rotate(Vec3(1,0,0));
        const Vec3 ay=rotation.rotate(Vec3(0,1,0));
        const Vec3 az=rotation.rotate(Vec3(0,0,1));
        const Vec3 wh(
            std::abs(ax.x)*source.halfExtent.x+std::abs(ay.x)*source.halfExtent.y+std::abs(az.x)*source.halfExtent.z,
            std::abs(ax.y)*source.halfExtent.x+std::abs(ay.y)*source.halfExtent.y+std::abs(az.y)*source.halfExtent.z,
            std::abs(ax.z)*source.halfExtent.x+std::abs(ay.z)*source.halfExtent.y+std::abs(az.z)*source.halfExtent.z);
        minimum.x=std::min(minimum.x,source.center.x-wh.x);
        minimum.y=std::min(minimum.y,source.center.y-wh.y);
        minimum.z=std::min(minimum.z,source.center.z-wh.z);
        maximum.x=std::max(maximum.x,source.center.x+wh.x);
        maximum.y=std::max(maximum.y,source.center.y+wh.y);
        maximum.z=std::max(maximum.z,source.center.z+wh.z);
        hasValidSource=true;
    }
    if(!hasValidSource) return mesh;

    // Include all portal mouths in the computational domain. A portal only
    // influences topology; no source term is created at the mouth.
    for(const Portal& portal:portals.portals()) {
        const double radius=std::sqrt(portal.halfWidth*portal.halfWidth+
                                      portal.halfHeight*portal.halfHeight);
        if(!validVector(portal.center)||!std::isfinite(radius)) continue;
        minimum.x=std::min(minimum.x,portal.center.x-radius);
        minimum.y=std::min(minimum.y,portal.center.y-radius);
        minimum.z=std::min(minimum.z,portal.center.z-radius);
        maximum.x=std::max(maximum.x,portal.center.x+radius);
        maximum.y=std::max(maximum.y,portal.center.y+radius);
        maximum.z=std::max(maximum.z,portal.center.z+radius);
    }

    double cell=config.cellSize;
    std::uint32_t nx=0,ny=0,nz=0;
    // Estimate before mutating bounds; then increase cell size until bounded.
    for(int attempt=0;attempt<24;++attempt) {
        const double padding=cell*config.paddingCells;
        const double sx=std::max(cell*2.0,maximum.x-minimum.x+2.0*padding);
        const double sy=std::max(cell*2.0,maximum.y-minimum.y+2.0*padding);
        const double sz=std::max(cell*2.0,maximum.z-minimum.z+2.0*padding);
        nx=std::clamp(static_cast<std::uint32_t>(std::ceil(sx/cell)),2u,256u);
        ny=std::clamp(static_cast<std::uint32_t>(std::ceil(sy/cell)),2u,256u);
        nz=std::clamp(static_cast<std::uint32_t>(std::ceil(sz/cell)),2u,256u);
        const std::uint64_t nodes=static_cast<std::uint64_t>(nx+1)*(ny+1)*(nz+1);
        const std::uint64_t cells=static_cast<std::uint64_t>(nx)*ny*nz;
        if(nodes<=config.maximumNodes&&cells<=config.maximumCells) break;
        cell*=1.35;
    }
    const std::uint64_t nodeCount64=static_cast<std::uint64_t>(nx+1)*(ny+1)*(nz+1);
    const std::uint64_t cellCount64=static_cast<std::uint64_t>(nx)*ny*nz;
    if(nodeCount64>config.maximumNodes||cellCount64>config.maximumCells||
       nodeCount64>std::numeric_limits<std::uint32_t>::max()) return {};

    const double padding=cell*config.paddingCells;
    minimum.x-=padding; minimum.y-=padding; minimum.z-=padding;
    const Vec3 extent(maximum.x-minimum.x+padding,
                     maximum.y-minimum.y+padding,
                     maximum.z-minimum.z+padding);
    const Vec3 step(extent.x/nx,extent.y/ny,extent.z/nz);
    // Keep cells approximately isotropic after integer dimension rounding.
    // The true per-axis step is used by both node positions and FEM elements.
    const std::size_t nodeCount=static_cast<std::size_t>(nodeCount64);
    mesh.nodes.resize(nodeCount);
    mesh.fixedPotentialNodes.assign(nodeCount,0);
    mesh.fixedPotentialValues.assign(nodeCount,0.0);
    const auto nodeIndex=[&](std::uint32_t x,std::uint32_t y,std::uint32_t z) {
        return static_cast<std::uint32_t>((z*(ny+1)+y)*(nx+1)+x);
    };
    for(std::uint32_t z=0;z<=nz;++z)
      for(std::uint32_t y=0;y<=ny;++y)
       for(std::uint32_t x=0;x<=nx;++x) {
        const std::uint32_t id=nodeIndex(x,y,z);
        mesh.nodes[id]=Vec3(minimum.x+step.x*x,
                            minimum.y+step.y*y,
                            minimum.z+step.z*z);
        if(x==0||y==0||z==0||x==nx||y==ny||z==nz) {
            mesh.fixedPotentialNodes[id]=1;
            const Vec3& p=mesh.nodes[id];
            mesh.fixedPotentialValues[id]=-(config.uniformGravity.x*p.x+
                config.uniformGravity.y*p.y+config.uniformGravity.z*p.z);
        }
    }

    constexpr std::array<std::array<std::uint32_t,4>,6> decomposition={{
        {{0,5,1,7}},{{0,1,3,7}},{{0,3,2,7}},
        {{0,2,6,7}},{{0,6,4,7}},{{0,4,5,7}}
    }};
    constexpr std::array<std::array<std::uint32_t,3>,8> corner={{
        {{0,0,0}},{{1,0,0}},{{0,1,0}},{{1,1,0}},
        {{0,0,1}},{{1,0,1}},{{0,1,1}},{{1,1,1}}
    }};
    mesh.tetrahedra.reserve(static_cast<std::size_t>(cellCount64)*6u);
    std::vector<Vec3> centroids;
    centroids.reserve(static_cast<std::size_t>(cellCount64)*6u);
    for(std::uint32_t z=0;z<nz;++z)
      for(std::uint32_t y=0;y<ny;++y)
       for(std::uint32_t x=0;x<nx;++x) {
        std::array<std::uint32_t,8> cube{};
        for(std::size_t c=0;c<8;++c)
            cube[c]=nodeIndex(x+corner[c][0],y+corner[c][1],z+corner[c][2]);
        for(const auto& tetra:decomposition) {
            GravityTetrahedron element;
            Vec3 centroid;
            for(std::size_t n=0;n<4;++n) {
                element.nodes[n]=cube[tetra[n]];
                centroid=add(centroid,mesh.nodes[element.nodes[n]]);
            }
            centroids.push_back(mul(centroid,0.25));
            mesh.tetrahedra.push_back(element);
        }
    }

    // Conserve the authored mass exactly. Each source contributes a uniform
    // density over the tetrahedra whose centroids lie inside its world AABB.
    for(const GravitySourceAabb& source:sources) {
        if(!validVector(source.center)||!validVector(source.halfExtent)||
           !std::isfinite(source.massKg)||source.massKg<=0.0||
           source.halfExtent.x<=0.0||source.halfExtent.y<=0.0||
           source.halfExtent.z<=0.0) continue;
        std::vector<std::size_t> occupied;
        occupied.reserve(32);
        double nearestDistance=std::numeric_limits<double>::max();
        std::size_t nearest=0;
        for(std::size_t i=0;i<centroids.size();++i) {
            const Vec3 delta=source.orientation.normalized().conjugate().rotate(
                sub(centroids[i],source.center));
            const double distance=dot(delta,delta);
            if(distance<nearestDistance){nearestDistance=distance;nearest=i;}
            const double x=delta.x/source.halfExtent.x;
            const double y=delta.y/source.halfExtent.y;
            const double z=delta.z/source.halfExtent.z;
            bool inside=false;
            switch(source.shape) {
            case GravitySourceShape::Box:
                inside=std::abs(x)<=1.0&&std::abs(y)<=1.0&&std::abs(z)<=1.0; break;
            case GravitySourceShape::Sphere:
                inside=x*x+y*y+z*z<=1.0; break;
            case GravitySourceShape::Cylinder:
                inside=std::abs(y)<=1.0&&x*x+z*z<=1.0; break;
            case GravitySourceShape::Cone: {
                const double r=1.0-std::clamp((y+1.0)*0.5,0.0,1.0);
                inside=y>=-1.0&&y<=1.0&&x*x+z*z<=r*r; break;
            }
            }
            if(inside) occupied.push_back(i);
        }
        if(occupied.empty()) occupied.push_back(nearest);
        const double tetraVolume=std::abs(step.x*step.y*step.z)/6.0;
        const double elementDensity=source.massKg/
            (static_cast<double>(occupied.size())*tetraVolume);
        for(std::size_t index:occupied)
            mesh.tetrahedra[index].massDensityKgPerM3+=elementDensity;
    }

    // Pair matching samples in corresponding local aperture coordinates.
    // A nearest-grid mapping preserves a stable, deterministic FEM boundary.
    for(const Portal& portal:portals.portals()) {
        std::vector<std::uint32_t> boundary;
        boundary.reserve(9);
        const Quat orientation=portal.rotation();
        for(int v=-1;v<=1;++v)for(int u=-1;u<=1;++u) {
            const Vec3 local(portal.halfWidth*0.75*u,
                             portal.halfHeight*0.75*v,0.0);
            const Vec3 world=add(portal.center,orientation.rotate(local));
            const auto nearestAxis=[](double value,double origin,double delta,
                                      std::uint32_t count) {
                const double coordinate=(value-origin)/delta;
                return static_cast<std::uint32_t>(std::clamp(
                    static_cast<int>(std::llround(coordinate)),0,
                    static_cast<int>(count)));
            };
            const std::uint32_t x=nearestAxis(world.x,minimum.x,step.x,nx);
            const std::uint32_t y=nearestAxis(world.y,minimum.y,step.y,ny);
            const std::uint32_t z=nearestAxis(world.z,minimum.z,step.z,nz);
            boundary.push_back(nodeIndex(x,y,z));
        }
        portals.setGravityBoundaryNodes(portal.stableId,std::move(boundary));
    }
    mesh.portalLinks=GravityFieldSolver::portalLinksFrom(
        portals,config.portalConductance);
    return mesh;
}

} // namespace rpge::physics
