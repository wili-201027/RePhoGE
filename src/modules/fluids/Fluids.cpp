#include "modules/fluids/Fluids.h"

#include <algorithm>
#include <cmath>

namespace fluids {
namespace {
constexpr float PI = 3.14159265358979f;
}

// ------------------------------------ SPH -----------------------------------
SphFluid::SphFluid(const SphParams& p) : params(p) {}

void SphFluid::calibrateMass(float spacing) {
    // masa tal que una partícula interior de una retícula cúbica tenga exactamente restDensity.
    const float h = params.h, h2 = h * h;
    const float poly6 = 315.0f / (64.0f * PI * std::pow(h, 9.0f));
    double sum = 0.0;
    const int r = static_cast<int>(std::ceil(h / spacing));
    for (int k = -r; k <= r; ++k) for (int j = -r; j <= r; ++j) for (int i = -r; i <= r; ++i) {
        const float r2 = (i * i + j * j + k * k) * spacing * spacing;
        if (r2 < h2) { const float t = h2 - r2; sum += static_cast<double>(poly6) * t * t * t; }
    }
    params.particleMass = static_cast<float>(params.restDensity / sum);
}

void SphFluid::addBlock(V3 mn, V3 mx, float s) {
    if (px_.empty()) calibrateMass(s);
    const int cx = static_cast<int>(std::floor((mx.x - mn.x) / s + 1e-4f)) + 1;
    const int cy = static_cast<int>(std::floor((mx.y - mn.y) / s + 1e-4f)) + 1;
    const int cz = static_cast<int>(std::floor((mx.z - mn.z) / s + 1e-4f)) + 1;
    for (int k = 0; k < cz; ++k) for (int j = 0; j < cy; ++j) for (int i = 0; i < cx; ++i) {
        px_.push_back(mn.x + i * s); py_.push_back(mn.y + j * s); pz_.push_back(mn.z + k * s);
        vx_.push_back(0); vy_.push_back(0); vz_.push_back(0);
    }
    const std::size_t n = px_.size();
    rho_.assign(n, params.restDensity); press_.assign(n, 0.0f);
    ax_.assign(n, 0.0f); ay_.assign(n, 0.0f); az_.assign(n, 0.0f);
    particleCell_.assign(n, 0);
    cellEntries_.assign(n, 0);
}

void SphFluid::buildGrid() {
    const SphParams& p = params;
    gx_ = std::max(1, static_cast<int>(std::ceil((p.boundsMax.x - p.boundsMin.x) / p.h)));
    gy_ = std::max(1, static_cast<int>(std::ceil((p.boundsMax.y - p.boundsMin.y) / p.h)));
    gz_ = std::max(1, static_cast<int>(std::ceil((p.boundsMax.z - p.boundsMin.z) / p.h)));
    const std::size_t cells = static_cast<std::size_t>(gx_) * gy_ * gz_;
    cellStart_.assign(cells + 1, 0);
    const std::size_t n = px_.size();
    for (std::size_t i = 0; i < n; ++i) {
        const int cx = std::max(0, std::min(gx_ - 1, static_cast<int>((px_[i] - p.boundsMin.x) / p.h)));
        const int cy = std::max(0, std::min(gy_ - 1, static_cast<int>((py_[i] - p.boundsMin.y) / p.h)));
        const int cz = std::max(0, std::min(gz_ - 1, static_cast<int>((pz_[i] - p.boundsMin.z) / p.h)));
        const std::uint32_t c = static_cast<std::uint32_t>((cz * gy_ + cy) * gx_ + cx);
        particleCell_[i] = c;
        ++cellStart_[c + 1];
    }
    for (std::size_t c = 0; c < cells; ++c) cellStart_[c + 1] += cellStart_[c];
    std::vector<std::uint32_t>& fill = cellEntries_;
    static thread_local std::vector<std::uint32_t> cursor;
    cursor.assign(cellStart_.begin(), cellStart_.end() - 1);
    for (std::size_t i = 0; i < n; ++i) fill[cursor[particleCell_[i]]++] = static_cast<std::uint32_t>(i);
}

void SphFluid::step(float dt) {
    const SphParams& p = params;
    const std::size_t n = px_.size();
    if (!n) return;
    buildGrid();
    const float h = p.h, h2 = h * h;
    const float poly6 = 315.0f / (64.0f * PI * std::pow(h, 9.0f));
    const float spikyGrad = -45.0f / (PI * std::pow(h, 6.0f));
    const float viscLap = 45.0f / (PI * std::pow(h, 6.0f));
    auto forNeighbors = [&](std::size_t i, auto&& fn) {
        const int cx = static_cast<int>(particleCell_[i] % gx_);
        const int cy = static_cast<int>((particleCell_[i] / gx_) % gy_);
        const int cz = static_cast<int>(particleCell_[i] / (gx_ * gy_));
        for (int z = std::max(0, cz - 1); z <= std::min(gz_ - 1, cz + 1); ++z)
            for (int y = std::max(0, cy - 1); y <= std::min(gy_ - 1, cy + 1); ++y)
                for (int x = std::max(0, cx - 1); x <= std::min(gx_ - 1, cx + 1); ++x) {
                    const std::uint32_t c = static_cast<std::uint32_t>((z * gy_ + y) * gx_ + x);
                    for (std::uint32_t k = cellStart_[c]; k < cellStart_[c + 1]; ++k) fn(cellEntries_[k]);
                }
    };
    // 1) densidad y presión
    for (std::size_t i = 0; i < n; ++i) {
        float rho = 0.0f;
        forNeighbors(i, [&](std::uint32_t j) {
            const float dx = px_[i] - px_[j], dy = py_[i] - py_[j], dz = pz_[i] - pz_[j];
            const float r2 = dx * dx + dy * dy + dz * dz;
            if (r2 < h2) { const float t = h2 - r2; rho += p.particleMass * poly6 * t * t * t; }
        });
        rho_[i] = std::max(rho, 1e-3f);
        press_[i] = std::max(0.0f, p.stiffness * (rho_[i] - p.restDensity));   // sin presión negativa: evita agrupación
    }
    // 2) fuerzas
    for (std::size_t i = 0; i < n; ++i) {
        float fx = 0, fy = 0, fz = 0;
        forNeighbors(i, [&](std::uint32_t j) {
            if (j == i) return;
            const float dx = px_[i] - px_[j], dy = py_[i] - py_[j], dz = pz_[i] - pz_[j];
            const float r2 = dx * dx + dy * dy + dz * dz;
            if (r2 >= h2 || r2 < 1e-12f) return;
            const float r = std::sqrt(r2), t = h - r;
            // aceleración simétrica: -m (p_i/rho_i^2 + p_j/rho_j^2) grad W
            const float pf = -p.particleMass * (press_[i] / (rho_[i] * rho_[i]) + press_[j] / (rho_[j] * rho_[j])) * spikyGrad * t * t / r;
            fx += pf * dx; fy += pf * dy; fz += pf * dz;
            const float vf = p.viscosity * p.particleMass / (rho_[j] * rho_[i]) * viscLap * t;
            fx += vf * (vx_[j] - vx_[i]); fy += vf * (vy_[j] - vy_[i]); fz += vf * (vz_[j] - vz_[i]);
            if (p.surfaceTension != 0.0f) {
                const float c = -p.surfaceTension * (t / h) * (t / h) / rho_[i];
                fx += c * dx / r; fy += c * dy / r; fz += c * dz / r;
            }
            if (p.cohesionStrength > 0.0f && p.cohesionRadius > 0.0f && r < p.cohesionRadius) {
                const float q = 1.0f-r/p.cohesionRadius;
                const float c = -p.cohesionStrength*q*q;
                fx += c*dx/r; fy += c*dy/r; fz += c*dz/r;
            }
        });
        ax_[i] = fx + p.gravity.x; ay_[i] = fy + p.gravity.y; az_[i] = fz + p.gravity.z;
    }
    // 3) integración semi-implícita y paredes
    const float restitution = p.boundDamping;
    for (std::size_t i = 0; i < n; ++i) {
        vx_[i] += ax_[i] * dt; vy_[i] += ay_[i] * dt; vz_[i] += az_[i] * dt;
        const float sp = std::sqrt(vx_[i] * vx_[i] + vy_[i] * vy_[i] + vz_[i] * vz_[i]);
        if (sp > p.maxSpeed) { const float k = p.maxSpeed / sp; vx_[i] *= k; vy_[i] *= k; vz_[i] *= k; }
        px_[i] += vx_[i] * dt; py_[i] += vy_[i] * dt; pz_[i] += vz_[i] * dt;
        auto wall = [&](float& pos, float& vel, float lo, float hi) {
            if (pos < lo) { pos = lo; if (vel < 0) vel = -vel * restitution; }
            else if (pos > hi) { pos = hi; if (vel > 0) vel = -vel * restitution; }
        };
        wall(px_[i], vx_[i], p.boundsMin.x, p.boundsMax.x);
        wall(py_[i], vy_[i], p.boundsMin.y, p.boundsMax.y);
        wall(pz_[i], vz_[i], p.boundsMin.z, p.boundsMax.z);
    }
}

float SphFluid::kineticEnergy() const {
    double e = 0;
    for (std::size_t i = 0; i < px_.size(); ++i)
        e += 0.5 * params.particleMass * (vx_[i] * vx_[i] + vy_[i] * vy_[i] + vz_[i] * vz_[i]);
    return static_cast<float>(e);
}
float SphFluid::averageDensity() const {
    double s = 0; for (float r : rho_) s += r;
    return rho_.empty() ? 0.0f : static_cast<float>(s / rho_.size());
}

// ----------------------------- Rejilla (humo) -------------------------------
SmokeGrid::SmokeGrid(int nx, int ny, int nz, float cell) : nx_(nx), ny_(ny), nz_(nz), h_(cell) {
    const std::size_t n = static_cast<std::size_t>(nx) * ny * nz;
    for (auto* f : {&u_, &v_, &w_, &d_, &t_, &p_, &div_, &tmp0_, &tmp1_, &tmp2_, &tmp3_}) f->assign(n, 0.0f);
}

void SmokeGrid::addSource(int x, int y, int z, float d, float t) {
    if (x < 0 || y < 0 || z < 0 || x >= nx_ || y >= ny_ || z >= nz_) return;
    d_[idx(x, y, z)] += d; t_[idx(x, y, z)] += t;
}
void SmokeGrid::addVelocity(int x, int y, int z, V3 v) {
    if (x < 0 || y < 0 || z < 0 || x >= nx_ || y >= ny_ || z >= nz_) return;
    const int i = idx(x, y, z); u_[i] += v.x; v_[i] += v.y; w_[i] += v.z;
}

float SmokeGrid::sample(const std::vector<float>& f, float x, float y, float z) const {
    x = std::max(0.5f, std::min(nx_ - 1.5f, x)); y = std::max(0.5f, std::min(ny_ - 1.5f, y)); z = std::max(0.5f, std::min(nz_ - 1.5f, z));
    const int i = static_cast<int>(x), j = static_cast<int>(y), k = static_cast<int>(z);
    const float fx = x - i, fy = y - j, fz = z - k;
    auto L = [](float a, float b, float t) { return a + (b - a) * t; };
    return L(L(L(f[idx(i, j, k)], f[idx(i + 1, j, k)], fx), L(f[idx(i, j + 1, k)], f[idx(i + 1, j + 1, k)], fx), fy),
             L(L(f[idx(i, j, k + 1)], f[idx(i + 1, j, k + 1)], fx), L(f[idx(i, j + 1, k + 1)], f[idx(i + 1, j + 1, k + 1)], fx), fy), fz);
}

void SmokeGrid::advect(const std::vector<float>& src, std::vector<float>& dst, float dt) {
    const float s = dt / h_;
    for (int z = 0; z < nz_; ++z) for (int y = 0; y < ny_; ++y) for (int x = 0; x < nx_; ++x) {
        const int i = idx(x, y, z);
        dst[i] = sample(src, x - u_[i] * s, y - v_[i] * s, z - w_[i] * s);   // semi-lagrangiana hacia atrás
    }
}

void SmokeGrid::enforceBounds() {   // paredes sólidas: velocidad normal nula
    for (int z = 0; z < nz_; ++z) for (int y = 0; y < ny_; ++y) { u_[idx(0, y, z)] = 0; u_[idx(nx_ - 1, y, z)] = 0; }
    for (int z = 0; z < nz_; ++z) for (int x = 0; x < nx_; ++x) { v_[idx(x, 0, z)] = 0; v_[idx(x, ny_ - 1, z)] = 0; }
    for (int y = 0; y < ny_; ++y) for (int x = 0; x < nx_; ++x) { w_[idx(x, y, 0)] = 0; w_[idx(x, y, nz_ - 1)] = 0; }
}

void SmokeGrid::project() {
    enforceBounds();
    std::fill(p_.begin(), p_.end(), 0.0f);
    for (int z = 1; z < nz_ - 1; ++z) for (int y = 1; y < ny_ - 1; ++y) for (int x = 1; x < nx_ - 1; ++x)
        div_[idx(x, y, z)] = -0.5f * h_ * ((u_[idx(x + 1, y, z)] - u_[idx(x - 1, y, z)]) + (v_[idx(x, y + 1, z)] - v_[idx(x, y - 1, z)]) +
                                           (w_[idx(x, y, z + 1)] - w_[idx(x, y, z - 1)]));
    for (int it = 0; it < pressureIterations; ++it)   // Gauss-Seidel
        for (int z = 1; z < nz_ - 1; ++z) for (int y = 1; y < ny_ - 1; ++y) for (int x = 1; x < nx_ - 1; ++x)
            p_[idx(x, y, z)] = (div_[idx(x, y, z)] + p_[idx(x - 1, y, z)] + p_[idx(x + 1, y, z)] + p_[idx(x, y - 1, z)] +
                                p_[idx(x, y + 1, z)] + p_[idx(x, y, z - 1)] + p_[idx(x, y, z + 1)]) / 6.0f;
    for (int z = 1; z < nz_ - 1; ++z) for (int y = 1; y < ny_ - 1; ++y) for (int x = 1; x < nx_ - 1; ++x) {
        u_[idx(x, y, z)] -= 0.5f * (p_[idx(x + 1, y, z)] - p_[idx(x - 1, y, z)]) / h_;
        v_[idx(x, y, z)] -= 0.5f * (p_[idx(x, y + 1, z)] - p_[idx(x, y - 1, z)]) / h_;
        w_[idx(x, y, z)] -= 0.5f * (p_[idx(x, y, z + 1)] - p_[idx(x, y, z - 1)]) / h_;
    }
    enforceBounds();
}

void SmokeGrid::step(float dt) {
    // boyancia: temperatura sube, densidad pesa
    for (std::size_t i = 0; i < d_.size(); ++i) v_[i] += dt * (buoyancy * (t_[i] - ambientTemperature) - smokeWeight * d_[i]);
    if (vorticity > 0.0f) {   // confinamiento de vorticidad (Fedkiw 2001)
        std::vector<float>& wx = tmp0_; std::vector<float>& wy = tmp1_; std::vector<float>& wz = tmp2_;
        std::vector<float>& wm = tmp3_;
        for (int z = 1; z < nz_ - 1; ++z) for (int y = 1; y < ny_ - 1; ++y) for (int x = 1; x < nx_ - 1; ++x) {
            const int i = idx(x, y, z);
            wx[i] = (w_[idx(x, y + 1, z)] - w_[idx(x, y - 1, z)] - v_[idx(x, y, z + 1)] + v_[idx(x, y, z - 1)]) * 0.5f / h_;
            wy[i] = (u_[idx(x, y, z + 1)] - u_[idx(x, y, z - 1)] - w_[idx(x + 1, y, z)] + w_[idx(x - 1, y, z)]) * 0.5f / h_;
            wz[i] = (v_[idx(x + 1, y, z)] - v_[idx(x - 1, y, z)] - u_[idx(x, y + 1, z)] + u_[idx(x, y - 1, z)]) * 0.5f / h_;
            wm[i] = std::sqrt(wx[i] * wx[i] + wy[i] * wy[i] + wz[i] * wz[i]);
        }
        for (int z = 2; z < nz_ - 2; ++z) for (int y = 2; y < ny_ - 2; ++y) for (int x = 2; x < nx_ - 2; ++x) {
            const int i = idx(x, y, z);
            float gx = (wm[idx(x + 1, y, z)] - wm[idx(x - 1, y, z)]) * 0.5f, gy = (wm[idx(x, y + 1, z)] - wm[idx(x, y - 1, z)]) * 0.5f,
                  gz = (wm[idx(x, y, z + 1)] - wm[idx(x, y, z - 1)]) * 0.5f;
            const float gl = std::sqrt(gx * gx + gy * gy + gz * gz) + 1e-6f;
            gx /= gl; gy /= gl; gz /= gl;
            u_[i] += dt * vorticity * h_ * (gy * wz[i] - gz * wy[i]);
            v_[i] += dt * vorticity * h_ * (gz * wx[i] - gx * wz[i]);
            w_[i] += dt * vorticity * h_ * (gx * wy[i] - gy * wx[i]);
        }
    }
    project();
    // advección: velocidad primero (copias), luego escalares con la velocidad nueva
    std::vector<float> u0 = u_, v0 = v_, w0 = w_;
    advect(u0, tmp0_, dt); advect(v0, tmp1_, dt); advect(w0, tmp2_, dt);
    u_.swap(tmp0_); v_.swap(tmp1_); w_.swap(tmp2_);
    project();
    advect(d_, tmp0_, dt); d_.swap(tmp0_);
    advect(t_, tmp1_, dt); t_.swap(tmp1_);
    for (std::size_t i = 0; i < d_.size(); ++i) { d_[i] *= dissipation; t_[i] *= dissipation; }
}

float SmokeGrid::maxDivergence() const {
    float worst = 0.0f;
    for (int z = 1; z < nz_ - 1; ++z) for (int y = 1; y < ny_ - 1; ++y) for (int x = 1; x < nx_ - 1; ++x) {
        const float div = 0.5f * ((u_[idx(x + 1, y, z)] - u_[idx(x - 1, y, z)]) + (v_[idx(x, y + 1, z)] - v_[idx(x, y - 1, z)]) +
                                  (w_[idx(x, y, z + 1)] - w_[idx(x, y, z - 1)]));
        worst = std::max(worst, std::abs(div));
    }
    return worst;
}
float SmokeGrid::totalDensity() const { double s = 0; for (float d : d_) s += d; return static_cast<float>(s); }
V3 SmokeGrid::densityCentroid() const {
    double sx = 0, sy = 0, sz = 0, m = 0;
    for (int z = 0; z < nz_; ++z) for (int y = 0; y < ny_; ++y) for (int x = 0; x < nx_; ++x) {
        const double d = d_[idx(x, y, z)]; sx += d * x; sy += d * y; sz += d * z; m += d;
    }
    return m > 0 ? V3{static_cast<float>(sx / m), static_cast<float>(sy / m), static_cast<float>(sz / m)} : V3{};
}

}  // namespace fluids
