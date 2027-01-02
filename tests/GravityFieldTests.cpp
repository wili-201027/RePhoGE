#include "physics/GravityField.h"
#include "Systems/PortalSystem.h"
#include <cassert>
#include <cmath>

using namespace rpge::physics;
int main(){
 GravityFieldMesh mesh;
 mesh.nodes={{0,0,1},{0,0,0},{1,0,0},{0,1,0},
             {2,0,1},{2,0,0},{3,0,0},{2,1,0}};
 mesh.tetrahedra={{{0,1,2,3},1000.0},{{4,5,6,7},0.0}};
 mesh.fixedPotentialNodes={0,0,1,1,0,0,1,1};
 // With no portal link, mass in the first component cannot affect the second.
 GravityFieldSolver solver;
 const auto isolated=solver.solve(mesh);
 assert(isolated);
 assert(isolated.sourceMassKg>0.0);
 assert(std::abs(isolated.potential[4])<1e-20);
 // A portal is a domain connection, not a source. The remote potential now
 // becomes non-zero but the integrated mass is exactly unchanged.
 mesh.portalLinks.push_back({1,5,1e3});
 const auto connected=solver.solve(mesh);
 assert(connected);
 assert(connected.sourceMassKg==isolated.sourceMassKg);
 assert(connected.potential[4]<0.0);
 assert(std::isfinite(connected.residualNorm));
 const Vec3 acceleration=GravityFieldSolver::sampleAcceleration(mesh,connected,{2.1,0.1,0.1});
 assert(std::isfinite(acceleration.x)&&std::isfinite(acceleration.y)&&std::isfinite(acceleration.z));
 // Portal links cannot create gravity from a zero-source field.
 mesh.tetrahedra[0].massDensityKgPerM3=0.0;
 const auto empty=solver.solve(mesh);
 assert(empty);
 for(double value:empty.potential)assert(std::abs(value)<1e-20);
 // Invalid and degenerate meshes are rejected rather than destabilizing CG.
 mesh.tetrahedra[0].massDensityKgPerM3=-1.0;
 assert(!solver.solve(mesh));
 PortalSystem portals;
 portals.portal(0); // the legacy pair remains available
 // Geometry-derived mesh conserves authored source mass and pairs portal
 // mouths as topology only.
 PortalSystem pair;
 std::vector<GravitySourceAabb> sources = {
     {Vec3(0,0,0), Vec3(0.5,0.5,0.5), 12.0},
     {Vec3(4,0,0), Vec3(0.5,0.5,0.5), 3.0}
 };
 GravityFieldBuildConfig buildConfig;
 buildConfig.cellSize = 0.5;
 buildConfig.maximumNodes = 16000;
 const GravityFieldMesh generated =
     GravityFieldMeshBuilder::buildFromAabbs(sources,pair,buildConfig);
 assert(generated.nodes.size() >= 64);
 assert(generated.fixedPotentialValues.size()==generated.nodes.size());
 assert(!generated.tetrahedra.empty());
 double generatedMass = 0.0;
 for(const auto& element : generated.tetrahedra) {
     const auto& a=generated.nodes[element.nodes[0]];
     const auto& b=generated.nodes[element.nodes[1]];
     const auto& c=generated.nodes[element.nodes[2]];
     const auto& d=generated.nodes[element.nodes[3]];
     const Vec3 ab(b.x-a.x,b.y-a.y,b.z-a.z);
     const Vec3 ac(c.x-a.x,c.y-a.y,c.z-a.z);
     const Vec3 ad(d.x-a.x,d.y-a.y,d.z-a.z);
     const Vec3 cross(ac.y*ad.z-ac.z*ad.y,
                      ac.z*ad.x-ac.x*ad.z,
                      ac.x*ad.y-ac.y*ad.x);
     const double volume=std::abs(ab.x*cross.x+ab.y*cross.y+ab.z*cross.z)/6.0;
     generatedMass += element.massDensityKgPerM3 * volume;
 }
 assert(std::abs(generatedMass - 15.0) < 1e-6);
 assert(!generated.portalLinks.empty());

 // A linear Dirichlet potential represents the ambient gravitational field.
 GravityFieldMesh ambient;
 ambient.nodes={{0,0,0},{1,0,0},{0,1,0},{0,0,1}};
 ambient.tetrahedra={{{0,1,2,3},0.0}};
 ambient.fixedPotentialNodes={1,1,1,1};
 ambient.fixedPotentialValues={0.0,0.0,9.81,0.0};
 ambient.fallbackAcceleration=Vec3(0.0,-9.81,0.0);
 const auto ambientField=solver.solve(ambient);
 assert(ambientField);
 const Vec3 acceleration=GravityFieldSolver::sampleAcceleration(
     ambient,ambientField,{0.1,0.1,0.1});
 assert(acceleration.y < -1.0);

}
