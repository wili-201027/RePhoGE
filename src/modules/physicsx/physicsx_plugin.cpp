#include "modules/ModuleAPI.h"
#include "modules/physicsx/CCD.h"
#include "modules/physicsx/Cloth.h"
#include "modules/physicsx/Fracture.h"
#include "modules/physicsx/PhysicsxRuntimeAPI.h"
#include "modules/physicsx/Vehicle.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;

struct PhysicsxService {
    int (*sweepSphereAabb)(const double p0[3], const double d[3], double r, const double mn[3],
                           const double mx[3], double* tOut);
};
int svcSweep(const double p0[3], const double d[3], double r, const double mn[3], const double mx[3], double* t) {
    physicsx::SweepHit h = physicsx::sweepSphereAabb(Vec3(p0[0], p0[1], p0[2]), Vec3(d[0], d[1], d[2]), r,
                                                     Vec3(mn[0], mn[1], mn[2]), Vec3(mx[0], mx[1], mx[2]));
    if (t) *t = h.t;
    return h.hit ? 1 : 0;
}
PhysicsxService g_service = {svcSweep};
const RpgeHostApi* g_host = nullptr;

struct RuntimeState {
    RuntimeState() : cloth(12, 12, 0.12, Vec3(-0.66, 3.0, -0.66)) {
        cloth.pin(cloth.index(0, 0));
        cloth.pin(cloth.index(11, 0));
        cloth.hasFloor = true;
        cloth.floorY = 0.0;
        vehicle = physicsx::RaycastVehicle::makeCar();
        vehicle.position = Vec3(0.0, 0.9, 0.0);
        metrics.structSize = sizeof(metrics);
        metrics.clothParticleCount = static_cast<uint32_t>(cloth.particleCount());
        metrics.clothCenterY = cloth.positions()[cloth.index(6, 6)].y;
        metrics.vehiclePosition[0] = vehicle.position.x;
        metrics.vehiclePosition[1] = vehicle.position.y;
        metrics.vehiclePosition[2] = vehicle.position.z;
        metrics.vehicleForwardSpeed = vehicle.forwardSpeed();
    }

    physicsx::Cloth cloth;
    physicsx::RaycastVehicle vehicle;
    physicsx::VehicleInput vehicleInput;
    std::vector<physicsx::Fragment> fragments;
    PhysicsxRuntimeMetricsV1 metrics{};
};

std::unique_ptr<RuntimeState> g_runtime;
std::mutex g_runtimeMutex;

bool groundRaycast(const Vec3& origin, const Vec3& direction, double maxDistance,
                   double& distance, Vec3& normal) {
    if (direction.y >= -1e-9) return false;
    const double t = -origin.y / direction.y;
    if (t < 0.0 || t > maxDistance) return false;
    distance = t;
    normal = Vec3(0.0, 1.0, 0.0);
    return true;
}

bool finiteVec(const double value[3]) {
    return value && std::isfinite(value[0]) && std::isfinite(value[1]) &&
           std::isfinite(value[2]);
}

int setVehicleInput(double throttle, double brake, double steer) {
    if (!std::isfinite(throttle) || !std::isfinite(brake) || !std::isfinite(steer))
        return 0;
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (!g_runtime) return 0;
    g_runtime->vehicleInput.throttle = std::max(-1.0, std::min(1.0, throttle));
    g_runtime->vehicleInput.brake = std::max(0.0, std::min(1.0, brake));
    g_runtime->vehicleInput.steer = std::max(-1.0, std::min(1.0, steer));
    return 1;
}

int fractureBox(const double center[3], const double halfExtents[3],
                const double impactPoint[3], uint32_t pieces,
                uint32_t resolution, uint32_t seed) {
    if (!finiteVec(center) || !finiteVec(halfExtents) || !finiteVec(impactPoint) ||
        pieces < 2 || pieces > 24 || resolution < 4 || resolution > 64 ||
        halfExtents[0] <= 0.0 || halfExtents[1] <= 0.0 || halfExtents[2] <= 0.0)
        return 0;

    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (!g_runtime) return 0;
    physicsx::FractureParams params;
    params.pieces = static_cast<int>(pieces);
    params.resolution = static_cast<int>(resolution);
    params.seed = seed;
    params.impactPoint = Vec3(impactPoint[0], impactPoint[1], impactPoint[2]);
    const auto start = Clock::now();
    std::vector<physicsx::Fragment> fragments = physicsx::fractureBox(
        Vec3(center[0], center[1], center[2]),
        Vec3(halfExtents[0], halfExtents[1], halfExtents[2]), params);
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now() - start).count();
    if (fragments.empty()) return 0;
    g_runtime->fragments = std::move(fragments);
    g_runtime->metrics.lastFractureNanoseconds =
        static_cast<uint64_t>(std::max<int64_t>(0, elapsed));
    ++g_runtime->metrics.fractureCount;
    g_runtime->metrics.activeFragments =
        static_cast<uint32_t>(g_runtime->fragments.size());
    return g_runtime->fragments.empty() ? 0 : 1;
}

int getMetrics(PhysicsxRuntimeMetricsV1* metrics) {
    if (!metrics || metrics->structSize < sizeof(PhysicsxRuntimeMetricsV1))
        return 0;
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (!g_runtime) return 0;
    *metrics = g_runtime->metrics;
    return 1;
}

PhysicsxRuntimeServiceV1 g_runtimeService = {
    sizeof(PhysicsxRuntimeServiceV1), setVehicleInput, fractureBox, getMetrics};

int onLoad(const RpgeHostApi* host, const void*, uint64_t) {
    if (!host) return 1;
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    g_runtime = std::make_unique<RuntimeState>();
    if (!host->registerService("physicsx", 1, &g_service)) {
        g_runtime.reset();
        return 1;
    }
    if (!host->registerService("physicsx.runtime", 1, &g_runtimeService)) {
        host->unregisterService("physicsx", &g_service);
        g_runtime.reset();
        return 1;
    }
    g_host = host;
    return 0;
}

void onUpdate(double dt) {
    if (!std::isfinite(dt) || dt <= 0.0) return;
    const double step = std::min(dt, 0.25);
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (!g_runtime) return;
    const auto start = Clock::now();
    g_runtime->cloth.step(step);
    g_runtime->vehicle.step(step, g_runtime->vehicleInput, groundRaycast);
    for (physicsx::Fragment& fragment : g_runtime->fragments) {
        fragment.velocity.y -= 9.81 * step;
        const Vec3 delta = qmath::scale(fragment.velocity, step);
        fragment.centroid = qmath::add(fragment.centroid, delta);
        for (Vec3& vertex : fragment.vertices)
            vertex = qmath::add(vertex, delta);
        ++g_runtime->metrics.fragmentStepCount;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now() - start).count();
    const uint64_t duration = static_cast<uint64_t>(std::max<int64_t>(0, elapsed));
    auto& metrics = g_runtime->metrics;
    ++metrics.updateCount;
    metrics.lastUpdateNanoseconds = duration;
    metrics.totalUpdateNanoseconds += duration;
    metrics.maxUpdateNanoseconds = std::max(metrics.maxUpdateNanoseconds, duration);
    metrics.activeFragments = static_cast<uint32_t>(g_runtime->fragments.size());
    const Vec3& clothCenter =
        g_runtime->cloth.positions()[g_runtime->cloth.index(6, 6)];
    metrics.clothCenterY = clothCenter.y;
    metrics.groundedWheels = g_runtime->vehicle.groundedWheels();
    metrics.vehiclePosition[0] = g_runtime->vehicle.position.x;
    metrics.vehiclePosition[1] = g_runtime->vehicle.position.y;
    metrics.vehiclePosition[2] = g_runtime->vehicle.position.z;
    metrics.vehicleForwardSpeed = g_runtime->vehicle.forwardSpeed();
}

void onUnload() {
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (g_host) {
        g_host->unregisterService("physicsx.runtime", &g_runtimeService);
        g_host->unregisterService("physicsx", &g_service);
    }
    g_host = nullptr;
    g_runtime.reset();
}

const RpgeModuleDesc desc = {
    RPGE_ABI_VERSION, "physicsx", 2, onLoad, onUpdate, nullptr, onUnload};
}  // namespace

extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
