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
            rhs[ni]+=sourceScale*element.massDensityKgPerM3*geometry.volume*0.25;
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
            rhs[i]+=sourceScale*mass;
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
    if(std::none_of(fixed.begin(),fixed.end(),[](std::uint8_t v){return v!=0;}))
        fixed[0]=1; // remove the constant-potential nullspace
    for(std::size_t i=0;i<count;++i) if(fixed[i]){
        for(std::size_t row=0;row<count;++row){
            if(row==i) continue;
            matrix[row].erase(i); // Dirichlet potential is zero
        }
        matrix[i].clear();
        matrix[i][i]=1.0;
        rhs[i]=0.0;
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
        for(std::size_t i=0;i<entry.gravityBoundaryNodes.size();++i)
            if(entry.gravityBoundaryNodes[i]!=exit->gravityBoundaryNodes[i])
                links.push_back({entry.gravityBoundaryNodes[i],
                                 exit->gravityBoundaryNodes[i],conductance});
    }
    return links;
}

Vec3 GravityFieldSolver::sampleAcceleration(
    const GravityFieldMesh& mesh,const GravityFieldResult& field,
    const Vec3& position) noexcept {
    if(!field||field.nodalAcceleration.size()!=mesh.nodes.size()||!finite(position))
        return Vec3();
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
    return Vec3();
}
} // namespace rpge::physics
