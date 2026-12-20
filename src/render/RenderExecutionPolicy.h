#pragma once

#include <cstdint>

namespace rephoge::render {

enum class ExecutionPath : std::uint8_t { Cpu, GpuCompute };

struct DeviceCapabilities {
    bool graphicsQueue = false;
    bool computeQueue = false;
    bool discreteGpu = false;
    std::uint64_t deviceLocalBytes = 0;
    std::uint32_t maxComputeInvocations = 0;
};

struct ExecutionPlan {
    ExecutionPath geometryBuild = ExecutionPath::Cpu;
    ExecutionPath virtualGeometrySelect = ExecutionPath::Cpu;
    ExecutionPath tffSelLighting = ExecutionPath::Cpu;
    ExecutionPath skinning = ExecutionPath::Cpu;
    ExecutionPath particleSimulation = ExecutionPath::Cpu;
    ExecutionPath postProcessing = ExecutionPath::Cpu;
    bool gpuAvailable = false;
    bool computeAvailable = false;
};

// CPU is the reference path for simulation, TFF+SEL and geometry preparation.
// GPU compute is an acceleration choice, never a quality preset. A weak device
// may move work to CPU without changing sampling counts or visual parameters.
inline ExecutionPlan makeExecutionPlan(const DeviceCapabilities& caps) noexcept {
    ExecutionPlan plan;
    plan.gpuAvailable = caps.graphicsQueue;
    plan.computeAvailable = caps.graphicsQueue && caps.computeQueue &&
        caps.maxComputeInvocations >= 64;
    if (plan.computeAvailable && caps.deviceLocalBytes >= (512ull << 20)) {
        plan.skinning = ExecutionPath::GpuCompute;
        plan.particleSimulation = ExecutionPath::GpuCompute;
        plan.postProcessing = ExecutionPath::GpuCompute;
    }
    // TFF+SEL and deterministic simulation stay on their validated CPU path.
    // Virtual geometry's CPU implementation remains available on every device.
    return plan;
}

} // namespace rephoge::render
