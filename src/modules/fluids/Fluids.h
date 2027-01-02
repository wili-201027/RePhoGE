#pragma once
// Fluidos: SPH 3D (Müller 2003, hash espacial uniforme) y rejilla volumétrica
// Stable Fluids (humo/fuego) con boyancia, vorticity confinement y proyección.
#include <cmath>
#include <cstdint>
#include <vector>
#include <utility>

namespace fluids {

struct V3 { float x = 0, y = 0, z = 0; };

// ------------------------------------ SPH -----------------------------------
struct FluidCurveKey { float x = 0.0f, y = 0.0f; };

// Piecewise-linear scalar graph. Keys are sorted and duplicate abscissae are
// collapsed deterministically. It is used to tune bond separation/transfer
// from viscosity without hard-coding one response for every liquid.
class FluidScalarCurve {
public:
    FluidScalarCurve() = default;
    explicit FluidScalarCurve(std::vector<FluidCurveKey> keys) { setKeys(std::move(keys)); }
    void setKeys(std::vector<FluidCurveKey> keys);
    float evaluate(float x, float fallback = 1.0f) const noexcept;
    const std::vector<FluidCurveKey>& keys() const noexcept { return keys_; }
private:
    std::vector<FluidCurveKey> keys_;
};

struct SphParams {
    float h = 0.1f;
    float restDensity = 1000.0f;
    float particleMass = 0.125f;
    float stiffness = 300.0f;
    float viscosity = 10.0f;
    float surfaceTension = 0.0f;
    // Legacy values retained for project-file/API compatibility. Attraction
    // is deliberately no longer applied before physical contact.
    float cohesionRadius = 0.0f;
    float cohesionStrength = 0.0f;
    float particleRadius = 0.025f;
    float contactRestitution = 0.0f;
    float bondStiffness = 180.0f;
    float bondDamping = 8.0f;
    float bondContactSlop = 0.001f;
    float defaultBondSeparationMultiplier = 1.35f;
    V3 gravity{0, -9.81f, 0};
    V3 boundsMin{-1, 0, -1}, boundsMax{1, 2, 1};
    float boundDamping = 0.0f;
    float maxSpeed = 15.0f;
};

struct SphBond {
    std::uint32_t first = 0, second = 0;
    float restDistance = 0.0f;
};

struct SphSurfaceMesh {
    std::vector<V3> vertices;
    std::vector<V3> normals;
    std::vector<std::uint32_t> indices;
    std::uint64_t revision = 0;
};

class SphFluid {
public:
    explicit SphFluid(const SphParams& p = SphParams());
    SphParams params;
    void calibrateMass(float spacing);
    void addBlock(V3 min, V3 max, float spacing);
    void step(float dt);
    std::size_t count() const { return px_.size(); }
    V3 position(std::size_t i) const { return {px_[i], py_[i], pz_[i]}; }
    V3 velocity(std::size_t i) const { return {vx_[i], vy_[i], vz_[i]}; }
    float density(std::size_t i) const { return rho_[i]; }
    float kineticEnergy() const;
    float averageDensity() const;

    // A bond is created only by a resolved sphere contact. It persists while
    // the separation remains within the viscosity-controlled break distance.
    void setBondSeparationCurve(FluidScalarCurve curve) { separationCurve_ = std::move(curve); }
    void setMotionTransferCurve(FluidScalarCurve curve) { transferCurve_ = std::move(curve); }
    const std::vector<SphBond>& bonds() const noexcept { return bonds_; }
    std::size_t bondCount() const noexcept { return bonds_.size(); }
    std::size_t clusterCount() const;
    std::vector<std::uint32_t> clusterLabels() const;

    // Reconstruct a continuous isosurface with marching tetrahedra over the
    // SPH density field. The mesh remains CPU-side and immutable to readers
    // until the next rebuild.
    void rebuildSurface(float cellSize = 0.0f, float isoDensity = 0.0f);
    const SphSurfaceMesh& surfaceMesh() const noexcept { return surfaceMesh_; }

private:
    void buildGrid();
    std::vector<float> px_, py_, pz_, vx_, vy_, vz_, rho_, press_, ax_, ay_, az_;
    std::vector<std::uint32_t> cellStart_, cellEntries_, particleCell_;
    std::vector<SphBond> bonds_;
    FluidScalarCurve separationCurve_;
    FluidScalarCurve transferCurve_;
    SphSurfaceMesh surfaceMesh_;
    std::uint64_t surfaceRevision_ = 0;
    int gx_ = 1, gy_ = 1, gz_ = 1;
};

// ----------------------------- Rejilla (humo) -------------------------------
class SmokeGrid {
public:
    SmokeGrid(int nx, int ny, int nz, float cellSize = 0.1f);
    float buoyancy = 2.0f;       // empuje por temperatura
    float smokeWeight = 0.1f;    // peso por densidad
    float vorticity = 3.0f;      // confinamiento
    float ambientTemperature = 0.0f;
    int pressureIterations = 40;
    float dissipation = 0.998f;
    void addSource(int x, int y, int z, float density, float temperature);
    void addVelocity(int x, int y, int z, V3 v);
    void step(float dt);
    // Divergencia máxima (|div u| * cell) de las celdas interiores.
    float maxDivergence() const;
    float totalDensity() const;
    V3 densityCentroid() const;
    int nx() const { return nx_; } int ny() const { return ny_; } int nz() const { return nz_; }
    float density(int x, int y, int z) const { return d_[idx(x, y, z)]; }
    V3 velocity(int x, int y, int z) const { const int i = idx(x, y, z); return {u_[i], v_[i], w_[i]}; }
    void setVelocity(int x, int y, int z, V3 vel) { const int i = idx(x, y, z); u_[i] = vel.x; v_[i] = vel.y; w_[i] = vel.z; }
    void project();
private:
    int idx(int x, int y, int z) const { return (z * ny_ + y) * nx_ + x; }
    float sample(const std::vector<float>& f, float x, float y, float z) const;
    void advect(const std::vector<float>& src, std::vector<float>& dst, float dt);
    void enforceBounds();
    int nx_, ny_, nz_;
    float h_;
    std::vector<float> u_, v_, w_, d_, t_, p_, div_, tmp0_, tmp1_, tmp2_, tmp3_;
};

}  // namespace fluids
