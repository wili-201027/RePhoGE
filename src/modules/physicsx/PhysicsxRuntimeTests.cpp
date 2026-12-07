#include "modules/host/ModuleHost.h"
#include "modules/physicsx/PhysicsxRuntimeAPI.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>

int main() {
    rpge::ModuleHost host;
    host.setLogSink([](int, const char*) {});
    assert(host.load(PHYSICSX_PLUGIN) == "physicsx");
    assert(host.moduleVersion("physicsx") == 2);

    auto* runtime = static_cast<PhysicsxRuntimeServiceV1*>(
        host.queryService("physicsx.runtime", 1));
    assert(runtime && runtime->structSize >= sizeof(*runtime));
    assert(host.queryService("physicsx.runtime", 2) == nullptr);
    assert(runtime->setVehicleInput(0.0, 0.0, 0.0) == 1);
    assert(runtime->setVehicleInput(NAN, 0.0, 0.0) == 0);

    PhysicsxRuntimeMetricsV1 before{};
    before.structSize = sizeof(before);
    assert(runtime->getMetrics(&before) == 1);
    assert(before.updateCount == 0);
    assert(before.clothParticleCount == 144);
    PhysicsxRuntimeMetricsV1 undersized{};
    assert(runtime->getMetrics(&undersized) == 0);

    for (int i = 0; i < 240; ++i) host.update(1.0 / 60.0);
    host.update(0.0);
    PhysicsxRuntimeMetricsV1 idle{};
    idle.structSize = sizeof(idle);
    assert(runtime->getMetrics(&idle) == 1);
    assert(idle.updateCount == 240);
    assert(idle.clothCenterY < 3.0);
    assert(idle.groundedWheels == 4);
    assert(idle.lastUpdateNanoseconds > 0);
    assert(idle.maxUpdateNanoseconds >= idle.lastUpdateNanoseconds);
    assert(idle.totalUpdateNanoseconds >= idle.maxUpdateNanoseconds);
    assert(std::isfinite(idle.vehicleForwardSpeed));

    assert(runtime->setVehicleInput(1.0, 0.0, 0.0) == 1);
    for (int i = 0; i < 120; ++i) host.update(1.0 / 60.0);
    PhysicsxRuntimeMetricsV1 driving{};
    driving.structSize = sizeof(driving);
    assert(runtime->getMetrics(&driving) == 1);
    assert(driving.vehicleForwardSpeed > 1.0);

    const double center[3] = {0.0, 2.0, 0.0};
    const double halfExtents[3] = {0.5, 0.5, 0.5};
    const double impact[3] = {0.0, 2.0, 0.0};
    assert(runtime->fractureBox(center, halfExtents, impact, 8, 12, 42) == 1);
    PhysicsxRuntimeMetricsV1 fractured{};
    fractured.structSize = sizeof(fractured);
    assert(runtime->getMetrics(&fractured) == 1);
    assert(fractured.fractureCount == 1);
    assert(fractured.activeFragments > 0);
    assert(fractured.lastFractureNanoseconds > 0);
    assert(runtime->fractureBox(center, halfExtents, impact, 100, 12, 42) == 0);

    host.update(1.0 / 60.0);
    PhysicsxRuntimeMetricsV1 stepped{};
    stepped.structSize = sizeof(stepped);
    assert(runtime->getMetrics(&stepped) == 1);
    assert(stepped.fragmentStepCount >= fractured.activeFragments);

    assert(host.unload("physicsx"));
    assert(host.queryService("physicsx.runtime", 1) == nullptr);
    std::cout << "PhysicsxRuntimeTests OK\n";
    return 0;
}
