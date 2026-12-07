#include "modules/navigation/NavAgent.h"

#include <algorithm>
#include <cmath>

namespace nav {

void NavCrowd::remove(NavAgent* agent) {
    agents_.erase(std::remove(agents_.begin(), agents_.end(), agent), agents_.end());
    desired_.resize(agents_.size());
}

void NavCrowd::update(float dt, const NavMesh& mesh) {
    const std::size_t n = agents_.size();
    // 1. Velocidad deseada: hacia el siguiente waypoint + separación.
    for (std::size_t i = 0; i < n; ++i) {
        NavAgent& a = *agents_[i];
        const AgentParams& pr = a.params;
        Vec dir;
        float speed = 0.0f;
        while (a.cursor_ < a.path_.size()) {
            const Vec& t = a.path_[a.cursor_];
            const float dx = t.x - a.position.x, dz = t.z - a.position.z;
            const float d = std::sqrt(dx * dx + dz * dz);
            const bool last = a.cursor_ + 1 == a.path_.size();
            if (d < (last ? pr.reachDistance * 0.5f : pr.reachDistance)) { ++a.cursor_; continue; }
            dir = {dx / d, 0.0f, dz / d};
            speed = last ? std::min(pr.maxSpeed, d * 4.0f) : pr.maxSpeed;  // frena al llegar
            break;
        }
        Vec want = {dir.x * speed, 0.0f, dir.z * speed};
        for (std::size_t j = 0; j < n; ++j) {
            if (j == i) continue;
            const NavAgent& b = *agents_[j];
            float dx = a.position.x - b.position.x, dz = a.position.z - b.position.z;
            const float d2 = dx * dx + dz * dz;
            const float rad = pr.separationRadius;
            if (d2 >= rad * rad) continue;
            float d = std::sqrt(d2);
            if (d < 1e-4f) { dx = (i < j) ? 1.0f : -1.0f; dz = 0.0f; d = 1.0f; }
            const float push = (1.0f - std::min(1.0f, d / rad)) * pr.separationWeight * pr.maxSpeed;
            const float ux = dx / d, uz = dz / d;
            want.x += ux * push;
            want.z += uz * push;
            // Sesgo lateral a la derecha del rumbo propio (rompe la simetría).
            if (speed > 0.0f) {
                want.x += dir.z * push * 0.6f;
                want.z += -dir.x * push * 0.6f;
            }
        }
        const float wl = std::sqrt(want.x * want.x + want.z * want.z);
        const float cap = pr.maxSpeed * 1.2f;
        if (wl > cap) { want.x *= cap / wl; want.z *= cap / wl; }
        desired_[i] = want;
    }
    // 2. Integración con restricción a la malla (deslizamiento por ejes).
    for (std::size_t i = 0; i < n; ++i) {
        NavAgent& a = *agents_[i];
        const float maxDv = a.params.acceleration * dt;
        float dvx = desired_[i].x - a.velocity.x, dvz = desired_[i].z - a.velocity.z;
        const float dl = std::sqrt(dvx * dvx + dvz * dvz);
        if (dl > maxDv && dl > 0.0f) { dvx *= maxDv / dl; dvz *= maxDv / dl; }
        a.velocity.x += dvx; a.velocity.z += dvz;
        const float nx = a.position.x + a.velocity.x * dt;
        const float nz = a.position.z + a.velocity.z * dt;
        float y = a.position.y;
        if (mesh.isWalkable(nx, nz, a.position.y, &y)) {
            a.position = {nx, y, nz};
        } else if (mesh.isWalkable(nx, a.position.z, a.position.y, &y)) {
            a.position = {nx, y, a.position.z};
            a.velocity.z = 0.0f;
        } else if (mesh.isWalkable(a.position.x, nz, a.position.y, &y)) {
            a.position = {a.position.x, y, nz};
            a.velocity.x = 0.0f;
        } else {
            a.velocity.x = a.velocity.z = 0.0f;
        }
    }
}

}  // namespace nav
