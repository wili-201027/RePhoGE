#include "physics/PhysicsEngine.h"
#include "physics/GravityField.h"
#include <memory>

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <limits>
#include <vector>

int main() {
    PhysicsEngine physics;
    physics.gravity = Vec3();

    // Sweep-and-prune rejects widely separated bodies.
    std::vector<RigidBody> separatedBodies(400);
    std::vector<RigidBody*> separatedPointers;
    separatedPointers.reserve(separatedBodies.size());
    for (std::size_t i = 0; i < separatedBodies.size(); ++i) {
        separatedBodies[i].pos.x = static_cast<double>(i) * 4.0;
        separatedPointers.push_back(&separatedBodies[i]);
    }
    physics.step(separatedPointers, 0.0);
    assert(physics.lastBroadPhaseCandidateCount() == 0);

    rpge::physics::FrictionVolume air;
    air.boundsMin = Vec3(-2,-2,-2); air.boundsMax = Vec3(2,2,2);
    air.linearDrag = 2.0; air.airVelocity = Vec3(1,0,0);
    physics.setFrictionVolumes({air});
    RigidBody inAir; inAir.vel = Vec3(3,0,0);
    std::vector<RigidBody*> airBodies = {&inAir};
    physics.gravity = Vec3();
    physics.step(airBodies, 0.1);
    assert(inAir.vel.x < 3.0 && inAir.vel.x > 1.0);
    physics.setFrictionVolumes({});

    // The FEM potential already represents ambient gravity. It replaces the
    // old constant acceleration instead of adding it a second time.
    auto gravityMesh=std::make_shared<rpge::physics::GravityFieldMesh>();
    gravityMesh->nodes={Vec3(0,0,0),Vec3(1,0,0),Vec3(0,1,0),Vec3(0,0,1)};
    gravityMesh->tetrahedra.push_back({{0,1,2,3},0.0});
    auto gravityResult=std::make_shared<rpge::physics::GravityFieldResult>();
    gravityResult->converged=true;
    gravityResult->nodalAcceleration.assign(4,Vec3(0,-9.81,0));
    physics.gravity=Vec3(0,-9.81,0);
    physics.setGravityField(gravityMesh,gravityResult);
    RigidBody fieldBody;
    std::vector<RigidBody*> fieldBodies={&fieldBody};
    physics.step(fieldBodies,0.1);
    assert(std::abs(fieldBody.vel.y+0.981)<1e-8);
    physics.clearGravityField();

 
    // A FEM field may already contain the ambient acceleration in its
    // Dirichlet boundary values. The default replaces, rather than doubles,
    // the uniform gravity input.
    auto gravityMesh = std::make_shared<rpge::physics::GravityFieldMesh>();
    gravityMesh->nodes = {Vec3(0,0,0),Vec3(1,0,0),Vec3(0,1,0),Vec3(0,0,1)};
    gravityMesh->tetrahedra.push_back({{0,1,2,3},0.0});
    auto gravityResult = std::make_shared<rpge::physics::GravityFieldResult>();
    gravityResult->converged = true;
    gravityResult->nodalAcceleration.assign(4,Vec3(0.0,-9.81,0.0));
    physics.gravity = Vec3(0.0,-9.81,0.0);
    physics.setGravityField(gravityMesh,gravityResult);
    RigidBody fieldBody;
    std::vector<RigidBody*> fieldBodies={&fieldBody};
    physics.step(fieldBodies,0.1);
    assert(std::abs(fieldBody.vel.y + 0.981) < 1e-8);
    physics.clearGravityField();

    // FEM acceleration is sampled into the exact rigid-body integration path.
    auto gravityMesh = std::make_shared<rpge::physics::GravityFieldMesh>();
    gravityMesh->nodes = {
        Vec3(0,0,0), Vec3(1,0,0), Vec3(0,1,0), Vec3(0,0,1)
    };
    gravityMesh->tetrahedra.push_back({{0,1,2,3}, 0.0});
    auto gravityField = std::make_shared<rpge::physics::GravityFieldResult>();
    gravityField->converged = true;
    gravityField->nodalAcceleration.assign(4, Vec3(4.0, 0.0, 0.0));
    physics.setGravityField(gravityMesh, gravityField);
    RigidBody fieldBody;
    fieldBody.pos = Vec3(0.1,0.1,0.1);
    std::vector<RigidBody*> fieldBodies = {&fieldBody};
    physics.gravity = Vec3();
    physics.step(fieldBodies, 0.1);
    assert(std::abs(fieldBody.vel.x - 0.4) < 1e-8);
    physics.clearGravityField();


    // Dynamic sphere collision along X.
    RigidBody first;
    RigidBody second;
    first.radius = 0.5;
    second.radius = 0.5;
    first.pos = Vec3(0.0, 0.0, 0.0);
    second.pos = Vec3(0.75, 0.0, 0.0);
    first.vel = Vec3(1.0, 0.0, 0.0);
    second.vel = Vec3(-1.0, 0.0, 0.0);
    std::vector<RigidBody*> collidingBodies = {&first, &second};
    physics.step(collidingBodies, 0.0);
    assert(physics.lastBroadPhaseCandidateCount() == 1);
    assert(first.vel.x < 0.0);
    assert(second.vel.x > 0.0);
    assert(second.pos.x - first.pos.x > 0.75);

    // Collisions along Y use the same contact solver.
    RigidBody lower;
    RigidBody upper;
    lower.radius = 0.5;
    upper.radius = 0.5;
    lower.pos = Vec3(0.0, 0.0, 0.0);
    upper.pos = Vec3(0.0, 0.75, 0.0);
    lower.vel = Vec3(0.0, 1.0, 0.0);
    upper.vel = Vec3(0.0, -1.0, 0.0);
    std::vector<RigidBody*> verticalBodies = {&lower, &upper};
    physics.step(verticalBodies, 0.0);
    assert(lower.vel.y < 0.0);
    assert(upper.vel.y > 0.0);

    // Bodies that are already separating are left alone.
    RigidBody left;
    RigidBody right;
    left.radius = 0.5;
    right.radius = 0.5;
    left.pos = Vec3(0.0, 0.0, 0.0);
    right.pos = Vec3(0.75, 0.0, 0.0);
    left.vel = Vec3(-1.0, 0.0, 0.0);
    right.vel = Vec3(1.0, 0.0, 0.0);
    Collision::resolve(left, right);
    assert(left.vel.x == -1.0 && right.vel.x == 1.0);

    // A static body remains fixed under gravity and ignores stored velocity.
    physics.gravity = Vec3(0.0, -9.81, 0.0);
    RigidBody staticBody;
    staticBody.mass = 0.0;
    staticBody.pos = Vec3(3.0, 5.0, 7.0);
    staticBody.vel = Vec3(4.0, 5.0, 6.0);
    staticBody.angularVelocity = Vec3(1.0, 2.0, 3.0);
    std::vector<RigidBody*> staticBodies = {&staticBody};
    physics.step(staticBodies, 0.25);
    assert(staticBody.pos.x == 3.0 && staticBody.pos.y == 5.0 &&
           staticBody.pos.z == 7.0);
    assert(staticBody.vel.x == 0.0 && staticBody.vel.y == 0.0 &&
           staticBody.vel.z == 0.0);
    assert(staticBody.angularVelocity.x == 0.0 &&
           staticBody.angularVelocity.y == 0.0 &&
           staticBody.angularVelocity.z == 0.0);

    // A dynamic body colliding with a static body transfers all response to
    // the dynamic body; the static body's transform and velocity stay fixed.
    physics.gravity = Vec3();
    RigidBody wall;
    RigidBody ball;
    wall.mass = 0.0;
    wall.radius = 0.5;
    ball.mass = 1.0;
    ball.radius = 0.5;
    wall.pos = Vec3(0.0, 0.0, 0.0);
    wall.vel = Vec3(10.0, 0.0, 0.0); // stale motion must not affect a static collider.
    ball.pos = Vec3(0.75, 0.0, 0.0);
    ball.vel = Vec3(-1.0, 0.0, 0.0);
    std::vector<RigidBody*> staticContact = {&wall, &ball};
    physics.step(staticContact, 0.0);
    assert(wall.pos.x == 0.0 && wall.vel.x == 0.0);
    assert(ball.vel.x > 0.0);
    assert(ball.pos.x > 0.75);

    // Material friction now reduces tangential speed during an impact.
    RigidBody floor;
    RigidBody slider;
    floor.mass = 0.0;
    floor.radius = 0.5;
    slider.mass = 1.0;
    slider.radius = 0.5;
    floor.pos = Vec3(0.0, 0.0, 0.0);
    slider.pos = Vec3(0.0, 0.9, 0.0);
    slider.vel = Vec3(2.0, -1.0, 0.0);
    const double initialTangentSpeed = std::abs(slider.vel.x);
    std::vector<RigidBody*> frictionContact = {&floor, &slider};
    physics.step(frictionContact, 0.0);
    assert(std::abs(slider.vel.x) < initialTangentSpeed);
    assert(floor.vel.x == 0.0 && floor.vel.y == 0.0);

    // The same integration path advances angular orientation for dynamic bodies.
    RigidBody rotatingBody;
    rotatingBody.angularVelocity = Vec3(0.0, 1.0, 0.0);
    std::vector<RigidBody*> rotatingBodies = {&rotatingBody};
    physics.step(rotatingBodies, 0.5);
    assert(std::abs(rotatingBody.orientation.w - 1.0) > 1e-6);

    // The standalone Collision API uses the same inverse-mass rules.
    RigidBody staticCollider;
    RigidBody dynamicCollider;
    staticCollider.mass = 0.0;
    staticCollider.radius = 0.5;
    dynamicCollider.radius = 0.5;
    staticCollider.pos = Vec3(0.0, 0.0, 0.0);
    dynamicCollider.pos = Vec3(0.75, 0.0, 0.0);
    dynamicCollider.vel = Vec3(-1.0, 0.0, 0.0);
    Collision::resolve(staticCollider, dynamicCollider);
    assert(staticCollider.vel.x == 0.0);
    assert(dynamicCollider.vel.x > 0.0);

    // Negative radii are interpreted consistently as magnitudes.
    RigidBody negativeRadiusA;
    RigidBody negativeRadiusB;
    negativeRadiusA.radius = -0.5;
    negativeRadiusB.radius = 0.5;
    negativeRadiusB.pos = Vec3(0.75, 0.0, 0.0);
    assert(Collision::sphereSphere(negativeRadiusA, negativeRadiusB));

    // Invalid time steps and non-finite bodies cannot poison simulation state
    // or the sweep comparator.
    RigidBody untouched;
    untouched.pos = Vec3(1.0, 2.0, 3.0);
    untouched.vel = Vec3(4.0, 5.0, 6.0);
    std::vector<RigidBody*> invalidDeltaBodies = {&untouched};
    physics.step(invalidDeltaBodies, std::numeric_limits<double>::quiet_NaN());
    assert(untouched.pos.x == 1.0 && untouched.pos.y == 2.0 &&
           untouched.pos.z == 3.0);
    assert(physics.lastBroadPhaseCandidateCount() == 0);

    RigidBody invalidPosition;
    invalidPosition.pos.x = std::numeric_limits<double>::quiet_NaN();
    RigidBody validPosition;
    validPosition.pos.x = 0.0;
    std::vector<RigidBody*> invalidBodies = {&invalidPosition, &validPosition};
    physics.step(invalidBodies, 0.0);
    assert(physics.lastBroadPhaseCandidateCount() == 0);
}
