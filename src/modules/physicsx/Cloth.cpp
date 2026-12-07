#include "modules/physicsx/Cloth.h"

#include <algorithm>
#include <cmath>

namespace physicsx {

Cloth::Cloth(int width, int height, double spacing, const Vec3& origin, double mass)
    : w_(std::max(2, width)), h_(std::max(2, height)) {
    const std::size_t n = static_cast<std::size_t>(w_) * h_;
    pos_.resize(n); prev_.resize(n); vel_.assign(n, Vec3()); invMass_.assign(n, 1.0 / mass);
    for (int y = 0; y < h_; ++y)
        for (int x = 0; x < w_; ++x)
            pos_[index(x, y)] = prev_[index(x, y)] =
                Vec3(origin.x + x * spacing, origin.y, origin.z + y * spacing);
    auto add = [&](int a, int b, bool bend) {
        links_.push_back({a, b, qmath::length(qmath::sub(pos_[a], pos_[b])), bend});
    };
    for (int y = 0; y < h_; ++y)
        for (int x = 0; x < w_; ++x) {
            if (x + 1 < w_) add(index(x, y), index(x + 1, y), false);
            if (y + 1 < h_) add(index(x, y), index(x, y + 1), false);
            if (x + 1 < w_ && y + 1 < h_) {          // cizalla
                add(index(x, y), index(x + 1, y + 1), false);
                add(index(x + 1, y), index(x, y + 1), false);
            }
            if (x + 2 < w_) add(index(x, y), index(x + 2, y), true);   // flexión
            if (y + 2 < h_) add(index(x, y), index(x, y + 2), true);
        }
}

void Cloth::step(double dt, int substeps, int iterations) {
    const double h = dt / std::max(1, substeps);
    for (int s = 0; s < substeps; ++s) {
        for (std::size_t i = 0; i < pos_.size(); ++i) {
            prev_[i] = pos_[i];
            if (invMass_[i] == 0.0) continue;
            Vec3 a = gravity;
            if (windDrag > 0.0) {
                const Vec3 rel = qmath::sub(wind, vel_[i]);
                a = qmath::add(a, qmath::scale(rel, windDrag * invMass_[i]));
            }
            vel_[i] = qmath::add(vel_[i], qmath::scale(a, h));
            vel_[i] = qmath::scale(vel_[i], 1.0 - damping * h);
            pos_[i] = qmath::add(pos_[i], qmath::scale(vel_[i], h));
        }
        for (int it = 0; it < iterations; ++it) {
            for (const Link& l : links_) {
                const double wsum = invMass_[l.a] + invMass_[l.b];
                if (wsum == 0.0) continue;
                const Vec3 d = qmath::sub(pos_[l.a], pos_[l.b]);
                const double len = qmath::length(d);
                if (len < 1e-12) continue;
                const double alpha = (l.bend ? bendCompliance : stretchCompliance) / (h * h);
                // Flexión: solo resiste compresión (no estira la tela plana).
                const double c = len - l.rest;
                const double lambda = -c / (wsum + alpha);
                const Vec3 corr = qmath::scale(d, lambda / len);
                pos_[l.a] = qmath::add(pos_[l.a], qmath::scale(corr, invMass_[l.a]));
                pos_[l.b] = qmath::sub(pos_[l.b], qmath::scale(corr, invMass_[l.b]));
            }
            for (std::size_t i = 0; i < pos_.size(); ++i) {
                if (invMass_[i] == 0.0) continue;
                for (const Sphere& sp : spheres) {
                    const Vec3 d = qmath::sub(pos_[i], sp.center);
                    const double len = qmath::length(d);
                    if (len < sp.radius && len > 1e-12)
                        pos_[i] = qmath::add(sp.center, qmath::scale(d, sp.radius / len));
                }
                if (hasFloor && pos_[i].y < floorY) pos_[i].y = floorY;
            }
        }
        for (std::size_t i = 0; i < pos_.size(); ++i) {
            if (invMass_[i] == 0.0) { vel_[i] = Vec3(); continue; }
            vel_[i] = qmath::scale(qmath::sub(pos_[i], prev_[i]), 1.0 / h);
            if (hasFloor && pos_[i].y <= floorY + 1e-9) {   // fricción de suelo
                vel_[i].x *= 1.0 - friction; vel_[i].z *= 1.0 - friction;
            }
        }
    }
}

double Cloth::maxStretchRatio() const {
    double worst = 0.0;
    for (const Link& l : links_) {
        if (l.bend) continue;
        worst = std::max(worst, qmath::length(qmath::sub(pos_[l.a], pos_[l.b])) / l.rest);
    }
    return worst;
}

}  // namespace physicsx
