#include "math/Quat.h"
#include "Systems/CameraMath.h"
#include "physics/RigidBody.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>

namespace {
bool close(double a, double b, double e = 1e-9) { return std::abs(a - b) < e; }
bool closeV(const Vec3& a, const Vec3& b, double e = 1e-9) {
    return close(a.x, b.x, e) && close(a.y, b.y, e) && close(a.z, b.z, e);
}

// Reference copy of the original (pre-quaternion) trigonometric camera basis.
CameraFrame legacyFrame(double yaw, double pitch, const Vec3& upValue) {
    const Vec3 worldUp = cameraNormalize(upValue);
    Vec3 rf(worldUp.x * worldUp.z, worldUp.y * worldUp.z, worldUp.z * worldUp.z - 1.0);
    if (cameraDot(rf, rf) < 1e-8) {
        rf = Vec3(1.0 - worldUp.x * worldUp.x, -worldUp.x * worldUp.y, -worldUp.x * worldUp.z);
    }
    rf = cameraNormalize(rf);
    const Vec3 rr = cameraNormalize(cameraCross(rf, worldUp));
    const Vec3 hf = cameraNormalize(Vec3(
        rf.x * std::cos(yaw) - rr.x * std::sin(yaw),
        rf.y * std::cos(yaw) - rr.y * std::sin(yaw),
        rf.z * std::cos(yaw) - rr.z * std::sin(yaw)));
    const Vec3 right = cameraNormalize(Vec3(
        rr.x * std::cos(yaw) + rf.x * std::sin(yaw),
        rr.y * std::cos(yaw) + rf.y * std::sin(yaw),
        rr.z * std::cos(yaw) + rf.z * std::sin(yaw)));
    const double pc = std::cos(pitch);
    const Vec3 forward = cameraNormalize(Vec3(
        hf.x * pc + worldUp.x * std::sin(pitch),
        hf.y * pc + worldUp.y * std::sin(pitch),
        hf.z * pc + worldUp.z * std::sin(pitch)));
    return {forward, right, cameraNormalize(cameraCross(right, forward))};
}
}

int main() {
    // Basic algebra.
    const Quat q = Quat::fromAxisAngle(Vec3(0, 1, 0), std::acos(-1.0) / 2);
    assert(closeV(q.rotate(Vec3(1, 0, 0)), Vec3(0, 0, -1)));
    assert(close(q.lengthSquared(), 1.0));
    assert(closeV((q * q.inverse()).rotate(Vec3(1, 2, 3)), Vec3(1, 2, 3)));

    // Composition order matches sequential rotation.
    const Quat a = Quat::fromAxisAngle(Vec3(1, 0, 0), 0.4);
    const Quat b = Quat::fromAxisAngle(Vec3(0, 0, 1), 0.9);
    assert(closeV((b * a).rotate(Vec3(0.3, -1, 2)), b.rotate(a.rotate(Vec3(0.3, -1, 2)))));

    // Basis round trip, lookRotation, fromTo.
    const Quat r = Quat::fromAxisAngle(Vec3(1, 2, 3), 1.1);
    const Quat r2 = Quat::fromBasis(r.right(), r.up(), qmath::scale(r.forward(), -1));
    assert(Quat::angleBetween(r, r2) < 1e-9);
    assert(closeV(Quat::lookRotation(Vec3(1, 0, 0), Vec3(0, 1, 0)).forward(), Vec3(1, 0, 0)));
    assert(closeV(Quat::fromTo(Vec3(0, 0, 1), Vec3(0, 1, 0)).rotate(Vec3(0, 0, 1)), Vec3(0, 1, 0)));
    assert(closeV(Quat::fromTo(Vec3(1, 0, 0), Vec3(-1, 0, 0)).rotate(Vec3(1, 0, 0)), Vec3(-1, 0, 0)));

    // slerp endpoints and midpoint angle.
    const Quat s0 = Quat::identity(), s1 = Quat::fromAxisAngle(Vec3(0, 1, 0), 1.0);
    assert(Quat::angleBetween(Quat::slerp(s0, s1, 0.0), s0) < 1e-9);
    assert(Quat::angleBetween(Quat::slerp(s0, s1, 1.0), s1) < 1e-9);
    assert(close(Quat::angleBetween(Quat::slerp(s0, s1, 0.5), s0), 0.5, 1e-9));
    // Shortest path with negated quaternion.
    assert(close(Quat::angleBetween(Quat::slerp(s0, Quat(-s1.w, -s1.x, -s1.y, -s1.z), 0.5), s0), 0.5, 1e-9));

    // Quaternion camera == legacy trigonometric camera (several up axes).
    const Vec3 ups[] = {Vec3(0, 1, 0), Vec3(0, -1, 0), Vec3(0, 0, 1), Vec3(1, 0, 0), Vec3(0.3, 0.8, -0.5)};
    for (const Vec3& up : ups) {
        for (double yaw = -3.0; yaw <= 3.0; yaw += 0.7) {
            for (double pitch = -1.4; pitch <= 1.4; pitch += 0.7) {
                const CameraFrame n = cameraFrame(yaw, pitch, up);
                const CameraFrame o = legacyFrame(yaw, pitch, up);
                assert(closeV(n.forward, o.forward, 1e-7));
                assert(closeV(n.right, o.right, 1e-7));
                assert(closeV(n.up, o.up, 1e-7));
            }
        }
    }

    // Incremental mouse look matches absolute yaw/pitch, and clamps pitch.
    Quat look = cameraOrientation(0, 0, Vec3(0, 1, 0));
    look = cameraApplyLook(look, Vec3(0, 1, 0), 0.3, 0.2);
    look = cameraApplyLook(look, Vec3(0, 1, 0), 0.1, 0.1);
    assert(Quat::angleBetween(look, cameraOrientation(0.4, 0.3, Vec3(0, 1, 0))) < 1e-9);
    look = cameraApplyLook(look, Vec3(0, 1, 0), 0.0, 10.0);
    assert(close(std::asin(look.forward().y), 1.45, 1e-9));
    assert(close(look.right().y, 0.0, 1e-9));  // never rolls

    // Rigid body angular integration keeps a unit quaternion and rotates.
    RigidBody body;
    body.angularVelocity = Vec3(0, 1, 0);
    for (int i = 0; i < 1000; ++i) body.integrate(0.001);
    assert(close(body.orientation.lengthSquared(), 1.0, 1e-12));
    assert(Quat::angleBetween(body.orientation, Quat::fromAxisAngle(Vec3(0, 1, 0), 1.0)) < 1e-9);
}