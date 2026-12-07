#pragma once
// Vehículo de raycast: chasis rígido (inercia de caja) + suspensión por rayos
// (muelle-amortiguador), fricción lateral/longitudinal, dirección, motor y freno.
#include "math/Quat.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

namespace physicsx {

struct VehicleWheel {
    Vec3 anchor;                 // punto de anclaje en el chasis (local)
    double radius = 0.35;
    double suspensionRest = 0.35;
    double stiffness = 35000.0;  // N/m
    double damping = 4500.0;     // N·s/m
    double friction = 0.8;       // coef. de neumático (< límite de vuelco: pista/altura del CM)
    bool steered = false;
    bool driven = false;
    // Estado
    double compression = 0.0;
    bool grounded = false;
    double steerAngle = 0.0;
    double suspensionForce = 0.0;
};

struct VehicleInput { double throttle = 0.0, brake = 0.0, steer = 0.0; };  // [-1..1]

class RaycastVehicle {
public:
    using Raycast = std::function<bool(const Vec3& origin, const Vec3& dir, double maxDist,
                                       double& distance, Vec3& normal)>;
    Vec3 position{0, 1, 0};
    Quat orientation;
    Vec3 velocity, angularVelocity;   // mundo
    double mass = 1200.0;
    Vec3 halfExtents{0.9, 0.35, 2.0};
    double engineForce = 2500.0;       // N por rueda motriz a aceleración completa
    double brakeForce = 12000.0;
    double maxSteer = 0.5;             // rad a baja velocidad
    double steerSpeedFalloff = 12.0;   // m/s: a esta velocidad la dirección se reduce a la mitad
    double dragCoefficient = 0.5;      // N/(m/s)^2, resistencia aerodinámica
    std::vector<VehicleWheel> wheels;

    static RaycastVehicle makeCar();
    void step(double dt, const VehicleInput& in, const Raycast& ray, const Vec3& gravity = Vec3(0, -9.81, 0));
    double forwardSpeed() const { return qmath::dot(velocity, orientation.forward()); }
    int groundedWheels() const { int n = 0; for (auto& w : wheels) n += w.grounded; return n; }
};

inline RaycastVehicle RaycastVehicle::makeCar() {
    RaycastVehicle v;
    const double x = 0.8, z = 1.3, y = -0.1;
    for (int i = 0; i < 4; ++i) {
        VehicleWheel w;
        w.anchor = Vec3((i & 1) ? x : -x, y, (i & 2) ? z : -z);   // z<0 = delante (forward = -Z)
        w.steered = !(i & 2);
        w.driven = !!(i & 2);
        v.wheels.push_back(w);
    }
    return v;
}

inline void RaycastVehicle::step(double dt, const VehicleInput& in, const Raycast& ray, const Vec3& g) {
    const Vec3 fwd = orientation.forward(), up = orientation.up(), rightV = orientation.right();
    const double Ixx = mass / 3.0 * (halfExtents.y * halfExtents.y + halfExtents.z * halfExtents.z);
    const double Iyy = mass / 3.0 * (halfExtents.x * halfExtents.x + halfExtents.z * halfExtents.z);
    const double Izz = mass / 3.0 * (halfExtents.x * halfExtents.x + halfExtents.y * halfExtents.y);
    Vec3 force = qmath::scale(g, mass), torque;
    force = qmath::sub(force, qmath::scale(velocity, dragCoefficient * qmath::length(velocity)));
    for (VehicleWheel& w : wheels) {
        w.steerAngle = w.steered
            ? in.steer * maxSteer / (1.0 + std::abs(forwardSpeed()) / steerSpeedFalloff) : 0.0;
        const Vec3 r = orientation.rotate(w.anchor);
        const Vec3 origin = qmath::add(position, r);
        const Vec3 down = qmath::scale(up, -1.0);
        double dist = 0.0; Vec3 n(0, 1, 0);
        const double reach = w.suspensionRest + w.radius;
        w.grounded = ray && ray(origin, down, reach, dist, n);
        if (!w.grounded) { w.compression = 0.0; w.suspensionForce = 0.0; continue; }
        const double newCompression = std::max(0.0, reach - dist);
        const double compRate = (newCompression - w.compression) / dt;
        w.compression = newCompression;
        const Vec3 contact = qmath::add(origin, qmath::scale(down, dist));
        const Vec3 rc = qmath::sub(contact, position);
        const Vec3 vContact = qmath::add(velocity, qmath::cross(angularVelocity, rc));
        double fN = w.stiffness * w.compression + w.damping * compRate;
        fN = std::max(0.0, fN);
        w.suspensionForce = fN;
        Vec3 f = qmath::scale(n, fN);
        // Base del neumático proyectada al plano de contacto.
        const double cs = std::cos(w.steerAngle), sn = std::sin(w.steerAngle);
        Vec3 wf = qmath::add(qmath::scale(fwd, cs), qmath::scale(rightV, -sn));
        wf = qmath::normalize(qmath::sub(wf, qmath::scale(n, qmath::dot(wf, n))), fwd);
        const Vec3 wr = qmath::normalize(qmath::cross(wf, n), rightV);
        const double maxFriction = w.friction * fN;
        // Lateral: cancela la velocidad lateral en un paso (limitada por el cono de fricción).
        const double vLat = qmath::dot(vContact, wr), vLong = qmath::dot(vContact, wf);
        double fLat = std::max(-maxFriction, std::min(maxFriction, -vLat * mass / (4.0 * dt)));
        double fLong = 0.0;
        if (w.driven) fLong += in.throttle * engineForce;
        const double brake = in.brake * brakeForce / 4.0;
        if (brake > 0.0) fLong += -std::max(-brake, std::min(brake, vLong * mass / (4.0 * dt)));
        fLong = std::max(-maxFriction, std::min(maxFriction, fLong));
        f = qmath::add(f, qmath::add(qmath::scale(wr, fLat), qmath::scale(wf, fLong)));
        force = qmath::add(force, f);
        torque = qmath::add(torque, qmath::cross(rc, f));
    }
    velocity = qmath::add(velocity, qmath::scale(force, dt / mass));
    // Dinámica de rotación en ejes locales: w' = I^-1 (tau - w x I w).
    const Quat inv = orientation.conjugate();
    Vec3 wl = inv.rotate(angularVelocity), tl = inv.rotate(torque);
    const Vec3 Iw(Ixx * wl.x, Iyy * wl.y, Izz * wl.z);
    const Vec3 gyro = qmath::cross(wl, Iw);
    wl = Vec3(wl.x + (tl.x - gyro.x) / Ixx * dt, wl.y + (tl.y - gyro.y) / Iyy * dt,
              wl.z + (tl.z - gyro.z) / Izz * dt);
    angularVelocity = qmath::scale(orientation.rotate(wl), 1.0 - 0.1 * dt);
    position = qmath::add(position, qmath::scale(velocity, dt));
    orientation = (Quat::expMap(qmath::scale(angularVelocity, dt)) * orientation).normalized();
}

}  // namespace physicsx
