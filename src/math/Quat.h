#pragma once

#include "physics/Vec3.h"

#include <algorithm>
#include <cmath>

// Small vector helpers living in their own namespace so they never clash with
// the file-local dot()/cross() helpers used by the renderer.
namespace qmath {
inline Vec3 add(const Vec3& a, const Vec3& b) { return Vec3(a.x + b.x, a.y + b.y, a.z + b.z); }
inline Vec3 sub(const Vec3& a, const Vec3& b) { return Vec3(a.x - b.x, a.y - b.y, a.z - b.z); }
inline Vec3 scale(const Vec3& a, double s) { return Vec3(a.x * s, a.y * s, a.z * s); }
inline double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return Vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
inline double length(const Vec3& a) { return std::sqrt(dot(a, a)); }
inline Vec3 normalize(const Vec3& a, const Vec3& fallback = Vec3(0.0, 1.0, 0.0)) {
    const double l = length(a);
    return l < 1e-12 ? fallback : scale(a, 1.0 / l);
}
}  // namespace qmath

// Unit quaternion (Hamilton convention, right handed, active rotations).
// Engine convention: +X right, +Y up, -Z forward.
struct Quat {
    double w = 1.0, x = 0.0, y = 0.0, z = 0.0;

    Quat() = default;
    Quat(double w_, double x_, double y_, double z_) : w(w_), x(x_), y(y_), z(z_) {}

    static Quat identity() { return Quat(); }

    static Quat fromAxisAngle(const Vec3& axis, double angle) {
        const Vec3 n = qmath::normalize(axis, Vec3(0.0, 1.0, 0.0));
        const double h = angle * 0.5, s = std::sin(h);
        return Quat(std::cos(h), n.x * s, n.y * s, n.z * s);
    }

    // Exponential map: rotation vector (axis * angle) -> quaternion. Stable for
    // tiny angles, which is what angular-velocity integration needs.
    static Quat expMap(const Vec3& rotationVector) {
        const double angle = qmath::length(rotationVector);
        if (angle < 1e-12) {
            return Quat(1.0, rotationVector.x * 0.5, rotationVector.y * 0.5,
                        rotationVector.z * 0.5).normalized();
        }
        return fromAxisAngle(rotationVector, angle);
    }

    // Builds a rotation from an orthonormal right-handed basis (columns).
    static Quat fromBasis(const Vec3& xAxis, const Vec3& yAxis, const Vec3& zAxis) {
        const double m00 = xAxis.x, m10 = xAxis.y, m20 = xAxis.z;
        const double m01 = yAxis.x, m11 = yAxis.y, m21 = yAxis.z;
        const double m02 = zAxis.x, m12 = zAxis.y, m22 = zAxis.z;
        const double trace = m00 + m11 + m22;
        Quat q;
        if (trace > 0.0) {
            const double s = std::sqrt(trace + 1.0) * 2.0;
            q = Quat(0.25 * s, (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s);
        } else if (m00 > m11 && m00 > m22) {
            const double s = std::sqrt(1.0 + m00 - m11 - m22) * 2.0;
            q = Quat((m21 - m12) / s, 0.25 * s, (m01 + m10) / s, (m02 + m20) / s);
        } else if (m11 > m22) {
            const double s = std::sqrt(1.0 + m11 - m00 - m22) * 2.0;
            q = Quat((m02 - m20) / s, (m01 + m10) / s, 0.25 * s, (m12 + m21) / s);
        } else {
            const double s = std::sqrt(1.0 + m22 - m00 - m11) * 2.0;
            q = Quat((m10 - m01) / s, (m02 + m20) / s, (m12 + m21) / s, 0.25 * s);
        }
        return q.normalized();
    }

    // Camera/object looking along `forward` (-Z local) with the given up hint.
    static Quat lookRotation(const Vec3& forward, const Vec3& upHint) {
        const Vec3 f = qmath::normalize(forward, Vec3(0.0, 0.0, -1.0));
        Vec3 r = qmath::cross(f, upHint);
        if (qmath::dot(r, r) < 1e-12) r = qmath::cross(f, Vec3(1.0, 0.0, 0.0));
        r = qmath::normalize(r, Vec3(1.0, 0.0, 0.0));
        const Vec3 u = qmath::cross(r, f);
        return fromBasis(r, u, qmath::scale(f, -1.0));
    }

    // Shortest-arc rotation taking direction `from` onto `to`.
    static Quat fromTo(const Vec3& from, const Vec3& to) {
        const Vec3 a = qmath::normalize(from), b = qmath::normalize(to);
        const double d = qmath::dot(a, b);
        if (d > 1.0 - 1e-12) return Quat();
        if (d < -1.0 + 1e-12) {
            Vec3 axis = qmath::cross(Vec3(1.0, 0.0, 0.0), a);
            if (qmath::dot(axis, axis) < 1e-8) axis = qmath::cross(Vec3(0.0, 1.0, 0.0), a);
            return fromAxisAngle(axis, 3.14159265358979323846);
        }
        const Vec3 c = qmath::cross(a, b);
        return Quat(1.0 + d, c.x, c.y, c.z).normalized();
    }

    // Euler angles in radians, applied in YXZ order (yaw, then pitch, then roll)
    // like most editors: q = Ry(yaw) * Rx(pitch) * Rz(roll).
    static Quat fromEulerYXZ(double pitch, double yaw, double roll) {
        return (fromAxisAngle(Vec3(0, 1, 0), yaw) *
                fromAxisAngle(Vec3(1, 0, 0), pitch) *
                fromAxisAngle(Vec3(0, 0, 1), roll)).normalized();
    }
    // Returns (pitch, yaw, roll) in radians.
    Vec3 toEulerYXZ() const {
        const Vec3 r = right(), u = up(), b = qmath::scale(forward(), -1.0);
        // Rotation matrix columns r,u,b.  m[row][col]
        const double m12 = u.z, m02 = b.x, m22 = b.z, m10 = r.y, m11 = u.y;
        const double pitch = std::asin(std::max(-1.0, std::min(1.0, -m12)));
        double yaw, roll;
        if (std::abs(m12) < 0.999999) {
            yaw = std::atan2(m02, m22);
            roll = std::atan2(m10, m11);
        } else {
            yaw = std::atan2(-r.z, r.x);
            roll = 0.0;
        }
        return Vec3(pitch, yaw, roll);
    }

    double lengthSquared() const { return w * w + x * x + y * y + z * z; }
    Quat normalized() const {
        const double l = std::sqrt(lengthSquared());
        return l < 1e-12 ? Quat() : Quat(w / l, x / l, y / l, z / l);
    }
    Quat conjugate() const { return Quat(w, -x, -y, -z); }
    Quat inverse() const {
        const double l2 = lengthSquared();
        return l2 < 1e-12 ? Quat() : Quat(w / l2, -x / l2, -y / l2, -z / l2);
    }

    Quat operator*(const Quat& o) const {
        return Quat(
            w * o.w - x * o.x - y * o.y - z * o.z,
            w * o.x + x * o.w + y * o.z - z * o.y,
            w * o.y - x * o.z + y * o.w + z * o.x,
            w * o.z + x * o.y - y * o.x + z * o.w);
    }

    Vec3 rotate(const Vec3& v) const {
        const Vec3 u(x, y, z);
        const Vec3 t = qmath::scale(qmath::cross(u, v), 2.0);
        return qmath::add(qmath::add(v, qmath::scale(t, w)), qmath::cross(u, t));
    }

    Vec3 right() const { return rotate(Vec3(1.0, 0.0, 0.0)); }
    Vec3 up() const { return rotate(Vec3(0.0, 1.0, 0.0)); }
    Vec3 forward() const { return rotate(Vec3(0.0, 0.0, -1.0)); }

    static double dot(const Quat& a, const Quat& b) {
        return a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z;
    }
    // Angle (radians) of the shortest rotation between two orientations.
    static double angleBetween(const Quat& a, const Quat& b) {
        const double d = std::min(1.0, std::abs(dot(a.normalized(), b.normalized())));
        return 2.0 * std::acos(d);
    }

    static Quat nlerp(const Quat& a, const Quat& b, double t) {
        const double s = dot(a, b) < 0.0 ? -1.0 : 1.0;
        return Quat(a.w + (b.w * s - a.w) * t, a.x + (b.x * s - a.x) * t,
                    a.y + (b.y * s - a.y) * t, a.z + (b.z * s - a.z) * t).normalized();
    }

    static Quat slerp(const Quat& a, const Quat& b, double t) {
        double d = dot(a, b);
        Quat end = b;
        if (d < 0.0) { d = -d; end = Quat(-b.w, -b.x, -b.y, -b.z); }
        if (d > 0.9995) return nlerp(a, end, t);
        const double theta = std::acos(d), sinTheta = std::sin(theta);
        const double wa = std::sin((1.0 - t) * theta) / sinTheta;
        const double wb = std::sin(t * theta) / sinTheta;
        return Quat(a.w * wa + end.w * wb, a.x * wa + end.x * wb,
                    a.y * wa + end.y * wb, a.z * wa + end.z * wb).normalized();
    }

    // Column-major 4x4 (Vulkan/GLSL layout) with optional translation.
    void toMatrix4(float out[16], const Vec3& translation = Vec3()) const {
        const Vec3 r = right(), u = up(), b = qmath::scale(forward(), -1.0);
        const float m[16] = {
            float(r.x), float(r.y), float(r.z), 0.f,
            float(u.x), float(u.y), float(u.z), 0.f,
            float(b.x), float(b.y), float(b.z), 0.f,
            float(translation.x), float(translation.y), float(translation.z), 1.f};
        for (int i = 0; i < 16; ++i) out[i] = m[i];
    }
};
