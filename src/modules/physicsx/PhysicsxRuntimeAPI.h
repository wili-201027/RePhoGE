#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PhysicsxRuntimeMetricsV1 {
    uint32_t structSize;
    uint64_t updateCount;
    uint64_t lastUpdateNanoseconds;
    uint64_t totalUpdateNanoseconds;
    uint64_t maxUpdateNanoseconds;
    uint64_t fractureCount;
    uint64_t lastFractureNanoseconds;
    uint64_t fragmentStepCount;
    uint32_t clothParticleCount;
    uint32_t activeFragments;
    int32_t groundedWheels;
    double clothCenterY;
    double vehiclePosition[3];
    double vehicleForwardSpeed;
} PhysicsxRuntimeMetricsV1;

typedef struct PhysicsxRuntimeServiceV1 {
    uint32_t structSize;
    int (*setVehicleInput)(double throttle, double brake, double steer);
    int (*fractureBox)(const double center[3], const double halfExtents[3],
                       const double impactPoint[3], uint32_t pieces,
                       uint32_t resolution, uint32_t seed);
    int (*getMetrics)(PhysicsxRuntimeMetricsV1* metrics);
} PhysicsxRuntimeServiceV1;

#ifdef __cplusplus
}
#endif
