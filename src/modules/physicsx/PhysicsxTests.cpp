#include "modules/physicsx/CCD.h"
#include "modules/physicsx/Cloth.h"
#include "modules/physicsx/Constraints.h"
#include "modules/physicsx/Fracture.h"
#include "modules/physicsx/Vehicle.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>

using namespace physicsx;

static double dist(const Vec3& a, const Vec3& b) { return qmath::length(qmath::sub(a, b)); }

static void testJoints() {
    // Péndulo con varilla rígida: la longitud se conserva.
    RigidBody ball; ball.pos = Vec3(1, 2, 0); ball.radius = 0.1; ball.mass = 1.0;
    ConstraintSolver solver;
    const Vec3 pivot(0, 2, 0);
    solver.add<DistanceJoint>(&ball, nullptr, ball.pos, pivot, 1.0);
    double worst = 0.0;
    for (int i = 0; i < 240; ++i) {
        ball.vel.y -= 9.81 / 60.0;
        solver.solve(1.0 / 60.0, 12);
        ball.integrate(1.0 / 60.0);
        worst = std::max(worst, std::abs(dist(ball.pos, pivot) - 1.0));
    }
    assert(worst < 0.03);
    assert(ball.pos.y < 2.0);  // ha caído oscilando

    // Resorte blando: oscila alrededor de rest + mg/k.
    RigidBody m; m.pos = Vec3(0, 0, 0); m.mass = 1.0; m.radius = 0.1;
    ConstraintSolver s2;
    auto* sp = s2.add<DistanceJoint>(&m, nullptr, m.pos, Vec3(0, 3, 0), 2.0);
    sp->stiffness = 100.0; sp->damping = 4.0;
    for (int i = 0; i < 600; ++i) {
        m.vel.y -= 9.81 / 60.0; s2.solve(1.0 / 60.0, 8); m.integrate(1.0 / 60.0);
    }
    assert(std::abs((3.0 - m.pos.y) - (2.0 + 9.81 / 100.0)) < 0.05);

    // Bisagra con límite: el ángulo no excede el máximo.
    RigidBody door; door.pos = Vec3(1, 0, 0); door.mass = 2.0; door.radius = 0.2;
    ConstraintSolver s3;
    auto* hinge = s3.add<HingeJoint>(&door, nullptr, Vec3(0, 0, 0), Vec3(0, 1, 0));
    hinge->useLimits = true; hinge->lowerAngle = -0.5; hinge->upperAngle = 0.5;
    door.angularVelocity = Vec3(0, 5, 0);
    for (int i = 0; i < 120; ++i) { s3.solve(1.0 / 60.0, 12); door.integrate(1.0 / 60.0); }
    assert(std::abs(hinge->angle()) < 0.6);
}

static void testCcd() {
    RigidBody bullet; bullet.radius = 0.05; bullet.mass = 0.01;
    bullet.pos = Vec3(-5, 1, 0); bullet.vel = Vec3(500, 0, 0);
    CcdWorld world;
    world.boxes.push_back({Vec3(0, 0, -2), Vec3(0.1, 3, 2)});   // pared de 10 cm
    world.restitution = 0.0;
    // Sin CCD atraviesa la pared (8,3 m por paso).
    RigidBody naive = bullet;
    for (int i = 0; i < 3; ++i) naive.integrate(1.0 / 60.0);
    assert(naive.pos.x > 0.2);
    for (int i = 0; i < 3; ++i) stepWithCCD(bullet, world, 1.0 / 60.0);
    assert(bullet.pos.x < 0.0);          // se queda en el lado de entrada
    assert(bullet.pos.x > -0.2);
    assert(world.boxes.size() == 1);

    SweepHit h = sweepSphereSphere(Vec3(-10, 0, 0), Vec3(20, 0, 0), 0.5, Vec3(0, 0, 0), 1.0);
    assert(h.hit && std::abs(h.t - (10.0 - 1.5) / 20.0) < 1e-9);
    SweepHit p = sweepSpherePlane(Vec3(0, 5, 0), Vec3(0, -10, 0), 0.5, Vec3(0, 1, 0), 0.0);
    assert(p.hit && std::abs(p.t - 0.45) < 1e-9);
    assert(!sweepSpherePlane(Vec3(0, 5, 0), Vec3(0, 10, 0), 0.5, Vec3(0, 1, 0), 0.0).hit);
}

static void testCloth() {
    Cloth cloth(16, 16, 0.1, Vec3(0, 3, 0));
    cloth.pin(cloth.index(0, 0)); cloth.pin(cloth.index(15, 0));
    for (int i = 0; i < 180; ++i) cloth.step(1.0 / 60.0);
    assert(cloth.maxStretchRatio() < 1.08);
    const Vec3& mid = cloth.positions()[cloth.index(8, 15)];
    assert(mid.y < 3.0 - 0.5);   // cuelga

    Cloth sheet(20, 20, 0.1, Vec3(-1, 1.0, -1));
    sheet.spheres.push_back({Vec3(0, 0.3, 0), 0.5});
    sheet.hasFloor = true; sheet.floorY = -2.0;
    for (int i = 0; i < 240; ++i) sheet.step(1.0 / 60.0);
    for (const Vec3& p : sheet.positions())
        assert(dist(p, Vec3(0, 0.3, 0)) >= 0.5 - 1e-6);   // no atraviesa la esfera
}

static void testFracture() {
    FractureParams fp; fp.pieces = 10; fp.impactPoint = Vec3(1.0, 0.5, 0.2); fp.resolution = 28;
    const Vec3 center(1, 2, 3), half(0.5, 0.5, 0.5);
    auto frags = fractureBox(center, half, fp);
    assert(frags.size() >= 6 && frags.size() <= 10);
    double volume = 0.0;
    for (const Fragment& f : frags) {
        volume += f.volume;
        assert(f.mass > 0.0);
        assert(f.vertices.size() >= 4);
        for (const Vec3& v : f.vertices)
            assert(std::abs(v.x - center.x) <= half.x + 1e-6 && std::abs(v.y - center.y) <= half.y + 1e-6 &&
                   std::abs(v.z - center.z) <= half.z + 1e-6);
    }
    assert(std::abs(volume - 1.0) < 0.01);   // suma = volumen de la caja
    // Determinista por semilla.
    assert(fractureBox(center, half, fp).size() == frags.size());
}

static void testVehicle() {
    RaycastVehicle car = RaycastVehicle::makeCar();
    car.position = Vec3(0, 0.9, 0);
    auto ground = [](const Vec3& o, const Vec3& d, double maxDist, double& distance, Vec3& n) {
        if (d.y >= -1e-9) return false;
        const double t = -o.y / d.y;
        if (t < 0.0 || t > maxDist) return false;
        distance = t; n = Vec3(0, 1, 0); return true;
    };
    VehicleInput idle;
    for (int i = 0; i < 240; ++i) car.step(1.0 / 60.0, idle, ground);
    assert(car.groundedWheels() == 4);
    assert(std::abs(car.velocity.y) < 0.2);
    assert(car.position.y > 0.3 && car.position.y < 0.9);

    VehicleInput gas; gas.throttle = 1.0;
    for (int i = 0; i < 240; ++i) car.step(1.0 / 60.0, gas, ground);
    assert(car.forwardSpeed() > 5.0);
    VehicleInput turn = gas; turn.steer = 1.0;
    const Vec3 f0 = car.orientation.forward();
    for (int i = 0; i < 120; ++i) car.step(1.0 / 60.0, turn, ground);
    const Vec3 f1 = car.orientation.forward();
    assert(qmath::dot(f0, f1) < 0.98);   // ha girado
    assert(car.position.y > 0.2 && car.position.y < 1.2);  // no vuelca ni se hunde
}

int main() {
    testJoints(); testCcd(); testCloth(); testFracture(); testVehicle();
    std::cout << "PhysicsxTests OK\n";
    return 0;
}
