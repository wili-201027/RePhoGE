#pragma once

#include "physics/Vec3.h"

#include <string>

class GravityConfig {
public:
    void load(const std::string& path);

    const Vec3& direction() const { return direction_; }
    double strength() const { return strength_; }
    Vec3 up() const;
    Vec3 acceleration() const;

private:
    Vec3 direction_ = Vec3(0.0, -1.0, 0.0);
    double strength_ = 9.81;
};
