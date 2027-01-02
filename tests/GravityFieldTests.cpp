#include "physics/GravityField.h"
#include <cassert>
#include <cmath>

using namespace rpge::physics;
int main(){
 GravityFieldMesh mesh;
 mesh.nodes={{0,0,1},{0,0,0},{1,0,0},{0,1,0},
             {2,0,1},{2,0,0},{3,0,0},{2,1,0}};
 mesh.tetrahedra={{{0,1,2,3},1000.0},{{4,5,6,7},0.0}};
 mesh.fixedPotentialNodes={0,1,1,1,0,1,1,1};
 // With no portal link, mass in the first component cannot affect the second.
 GravityFieldSolver solver;
 const auto isolated=solver.solve(mesh);
 assert(isolated);
 assert(isolated.sourceMassKg>0.0);
 assert(std::abs(isolated.potential[4])<1e-20);
 // A portal is a domain connection, not a source. The remote potential now
 // becomes non-zero but the integrated mass is exactly unchanged.
 mesh.portalLinks.push_back({0,4,1e3});
 const auto connected=solver.solve(mesh);
 assert(connected);
 assert(connected.sourceMassKg==isolated.sourceMassKg);
 assert(connected.potential[4]>0.0);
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
}
