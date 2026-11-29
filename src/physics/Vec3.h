#pragma once

struct Vec3 {
    double x, y, z;

    Vec3() : x(0), y(0), z(0) {}
    Vec3(double x, double y, double z) : x(x), y(y), z(z) {}

    void addLocal(const Vec3& o) { x += o.x; y += o.y; z += o.z; }
    void sclLocal(double s) { x *= s; y *= s; z *= s; }
};
