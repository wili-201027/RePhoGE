#include "GravityConfig.h"

#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

void GravityConfig::load(const std::string& path) {
    std::ifstream file(path);
    if (!file) {
        throw std::runtime_error("Could not open gravity configuration: " + path);
    }

    Vec3 direction;
    double strength = 0.0;
    bool hasDirection = false;
    bool hasStrength = false;
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream input(line);
        std::string key;
        if (!(input >> key) || key[0] == '#') continue;

        if (key == "direction") {
            if (hasDirection ||
                !(input >> direction.x >> direction.y >> direction.z)) {
                throw std::runtime_error("Invalid gravity direction in " + path);
            }
            hasDirection = true;
        } else if (key == "strength") {
            if (hasStrength || !(input >> strength)) {
                throw std::runtime_error("Invalid gravity strength in " + path);
            }
            hasStrength = true;
        } else {
            throw std::runtime_error("Unknown gravity setting '" + key + "' in " + path);
        }

        std::string extra;
        if (input >> extra && extra[0] != '#') {
            throw std::runtime_error("Unexpected value in gravity configuration: " + path);
        }
    }

    const double length = std::sqrt(
        direction.x * direction.x +
        direction.y * direction.y +
        direction.z * direction.z);
    if (!hasDirection || !hasStrength || length < 1e-8 ||
        !std::isfinite(length) || strength < 0.0 || !std::isfinite(strength)) {
        throw std::runtime_error("Gravity configuration is incomplete or invalid: " + path);
    }

    direction_ = Vec3(
        direction.x / length, direction.y / length, direction.z / length);
    strength_ = strength;
}

Vec3 GravityConfig::up() const {
    return Vec3(-direction_.x, -direction_.y, -direction_.z);
}

Vec3 GravityConfig::acceleration() const {
    return Vec3(
        direction_.x * strength_,
        direction_.y * strength_,
        direction_.z * strength_);
}
