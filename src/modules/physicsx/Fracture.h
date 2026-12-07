#pragma once
// Destrucción: fragmenta una caja en celdas de Voronoi alrededor de semillas
// (más densas cerca del impacto) y reparte impulsos radiales.
#include "math/Quat.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace physicsx {

struct Fragment {
    Vec3 seed;
    Vec3 centroid;
    double volume = 0.0;
    double mass = 0.0;
    std::vector<Vec3> vertices;   // vértices del casco convexo de la celda
    Vec3 velocity;                // velocidad inicial tras el impacto
};

struct FractureParams {
    int pieces = 8;               // 2..24
    std::uint32_t seed = 1234;
    double density = 2400.0;
    Vec3 impactPoint;             // en coordenadas del mundo
    double impactImpulse = 40.0;  // N·s: velocidad = impulso / masa del fragmento (acotada)
    double impactBias = 0.6;      // 0 = semillas uniformes, 1 = muy concentradas en el impacto
    int resolution = 20;          // muestras por eje para volumen/centroide
};

inline std::vector<Fragment> fractureBox(const Vec3& center, const Vec3& half, const FractureParams& p) {
    const int n = std::max(2, std::min(24, p.pieces));
    std::uint32_t s = p.seed ? p.seed : 1u;
    auto rnd = [&]() { s = s * 1664525u + 1013904223u; return (s >> 8) / 16777216.0; };
    std::vector<Fragment> out(n);
    const Vec3 local = qmath::sub(p.impactPoint, center);
    for (int i = 0; i < n; ++i) {
        Vec3 u(rnd() * 2 - 1, rnd() * 2 - 1, rnd() * 2 - 1);
        const double k = 1.0 - p.impactBias * rnd();     // acerca hacia el impacto
        Vec3 c(std::max(-half.x, std::min(half.x, local.x)), std::max(-half.y, std::min(half.y, local.y)),
               std::max(-half.z, std::min(half.z, local.z)));
        out[i].seed = Vec3(c.x + (u.x * half.x - c.x) * k, c.y + (u.y * half.y - c.y) * k,
                           c.z + (u.z * half.z - c.z) * k);
    }
    auto nearest = [&](const Vec3& q) {
        int best = 0; double bd = 1e300;
        for (int i = 0; i < n; ++i) {
            const Vec3 d = qmath::sub(q, out[i].seed);
            const double dd = qmath::dot(d, d);
            if (dd < bd) { bd = dd; best = i; }
        }
        return best;
    };
    // Volumen y centroide por muestreo estratificado (robusto, independiente de la topología).
    const int r = std::max(4, p.resolution);
    const double cell = 8.0 * half.x * half.y * half.z / (static_cast<double>(r) * r * r);
    std::vector<Vec3> sum(n);
    std::vector<int> count(n, 0);
    for (int z = 0; z < r; ++z) for (int y = 0; y < r; ++y) for (int x = 0; x < r; ++x) {
        const Vec3 q(-half.x + (x + 0.5) * 2 * half.x / r, -half.y + (y + 0.5) * 2 * half.y / r,
                     -half.z + (z + 0.5) * 2 * half.z / r);
        const int i = nearest(q);
        sum[i] = qmath::add(sum[i], q); ++count[i];
    }
    // Vértices: intersección de tríos de planos (caja + bisectrices) que cumplen todos los semiespacios.
    for (int i = 0; i < n; ++i) {
        struct Plane { Vec3 n; double d; };      // n·x <= d es el interior
        std::vector<Plane> planes = {
            {{1, 0, 0}, half.x}, {{-1, 0, 0}, half.x}, {{0, 1, 0}, half.y},
            {{0, -1, 0}, half.y}, {{0, 0, 1}, half.z}, {{0, 0, -1}, half.z}};
        for (int j = 0; j < n; ++j) {
            if (j == i) continue;
            const Vec3 nrm = qmath::sub(out[j].seed, out[i].seed);
            const Vec3 mid = qmath::scale(qmath::add(out[j].seed, out[i].seed), 0.5);
            planes.push_back({nrm, qmath::dot(nrm, mid)});
        }
        const std::size_t m = planes.size();
        for (std::size_t a = 0; a < m; ++a) for (std::size_t b = a + 1; b < m; ++b) for (std::size_t c = b + 1; c < m; ++c) {
            const Vec3 &n1 = planes[a].n, &n2 = planes[b].n, &n3 = planes[c].n;
            const double det = qmath::dot(n1, qmath::cross(n2, n3));
            if (std::abs(det) < 1e-9) continue;
            Vec3 v = qmath::scale(qmath::add(qmath::add(
                qmath::scale(qmath::cross(n2, n3), planes[a].d),
                qmath::scale(qmath::cross(n3, n1), planes[b].d)),
                qmath::scale(qmath::cross(n1, n2), planes[c].d)), 1.0 / det);
            bool inside = true;
            for (const Plane& pl : planes)
                if (qmath::dot(pl.n, v) > pl.d + 1e-7 * (1.0 + std::abs(pl.d))) { inside = false; break; }
            if (!inside) continue;
            bool dup = false;
            for (const Vec3& e : out[i].vertices)
                if (qmath::length(qmath::sub(e, v)) < 1e-7) { dup = true; break; }
            if (!dup) out[i].vertices.push_back(v);
        }
    }
    for (int i = 0; i < n; ++i) {
        Fragment& f = out[i];
        f.volume = count[i] * cell;
        f.mass = f.volume * p.density;
        f.centroid = count[i] ? qmath::scale(sum[i], 1.0 / count[i]) : f.seed;
        const Vec3 dir = qmath::normalize(qmath::sub(f.centroid, local), Vec3(0, 1, 0));
        const double speed = f.mass > 1e-9 ? std::min(p.impactImpulse / f.mass, 60.0) : 0.0;
        f.velocity = qmath::scale(dir, speed / std::sqrt(static_cast<double>(n)));
        // A coordenadas del mundo.
        f.seed = qmath::add(f.seed, center);
        f.centroid = qmath::add(f.centroid, center);
        for (Vec3& v : f.vertices) v = qmath::add(v, center);
    }
    out.erase(std::remove_if(out.begin(), out.end(), [](const Fragment& f) { return f.volume <= 0.0; }), out.end());
    return out;
}

}  // namespace physicsx
