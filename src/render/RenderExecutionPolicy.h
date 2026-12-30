#pragma once

#include <algorithm>
#include <cstdint>

namespace rephoge::render {

enum class ExecutionPath : std::uint8_t { Cpu, GpuGraphics, GpuCompute };
enum class MaterialBindingPath : std::uint8_t { PerMaterialSets, Bindless };

struct DeviceCapabilities {
    bool graphicsQueue = false;
    bool computeQueue = false;
    bool dedicatedComputeQueue = false;
    bool discreteGpu = false;
    bool storageBuffers = false;
    bool multiDrawIndirect = false;
    bool descriptorIndexing = false;
    bool timelineSemaphore = false;
    std::uint64_t deviceLocalBytes = 0;
    std::uint64_t availableDeviceLocalBytes = 0;
    std::uint32_t maxComputeInvocations = 0;
    std::uint32_t maxStorageBufferRange = 0;
    std::uint32_t maxDrawIndirectCount = 1;
    std::uint32_t maxDescriptorSampledImages = 0;
    std::uint32_t logicalCpuCores = 0;
};

struct RuntimeBudgets {
    std::uint64_t reserveGpuBytes = 256ull << 20;
    std::uint64_t minimumComputeBytes = 128ull << 20;
    std::uint32_t requestedCpuWorkers = 0; // 0 = automatic
    std::uint32_t maximumCpuWorkers = 15;
    bool allowGpuDrivenCulling = true;
    bool allowBindlessMaterials = true;
};

struct ExecutionPlan {
    ExecutionPath geometryBuild = ExecutionPath::Cpu;
    ExecutionPath virtualGeometrySelect = ExecutionPath::Cpu;
    ExecutionPath tffSelLighting = ExecutionPath::Cpu;
    ExecutionPath skinning = ExecutionPath::Cpu;
    ExecutionPath particleSimulation = ExecutionPath::Cpu;
    ExecutionPath postProcessing = ExecutionPath::Cpu;
    ExecutionPath gpuCulling = ExecutionPath::Cpu;
    MaterialBindingPath materialBinding = MaterialBindingPath::PerMaterialSets;

    std::uint32_t cpuWorkerCount = 0;
    std::uint32_t maxGpuCullDraws = 0;
    std::uint32_t maxResidentMaterialDescriptors = 0;
    std::uint64_t gpuWorkBudgetBytes = 0;

    bool gpuAvailable = false;
    bool computeAvailable = false;
    bool dedicatedComputeAvailable = false;
    bool gpuDrivenCullingAvailable = false;
    bool bindlessMaterialsAvailable = false;
    bool timelineSynchronizationAvailable = false;
};

inline ExecutionPlan makeExecutionPlan(
    const DeviceCapabilities& caps,
    const RuntimeBudgets& budgets = {}) noexcept {
    ExecutionPlan plan;
    plan.gpuAvailable = caps.graphicsQueue;
    plan.computeAvailable = caps.graphicsQueue && caps.computeQueue &&
        caps.storageBuffers && caps.maxComputeInvocations >= 64;
    plan.dedicatedComputeAvailable = caps.computeQueue &&
        caps.dedicatedComputeQueue;
    plan.timelineSynchronizationAvailable = caps.timelineSemaphore;

    const std::uint32_t cores = caps.logicalCpuCores;
    const std::uint32_t automaticWorkers = cores > 1 ? cores - 1 : 0;
    const std::uint32_t desiredWorkers =
        budgets.requestedCpuWorkers != 0
            ? budgets.requestedCpuWorkers : automaticWorkers;
    plan.cpuWorkerCount = std::min(
        desiredWorkers, budgets.maximumCpuWorkers);

    const std::uint64_t reportedAvailable =
        caps.availableDeviceLocalBytes != 0
            ? caps.availableDeviceLocalBytes : caps.deviceLocalBytes;
    plan.gpuWorkBudgetBytes =
        reportedAvailable > budgets.reserveGpuBytes
            ? reportedAvailable - budgets.reserveGpuBytes : 0;

    const bool enoughComputeMemory =
        plan.gpuWorkBudgetBytes >= budgets.minimumComputeBytes;
    const bool computeUsable =
        plan.computeAvailable && enoughComputeMemory;

    // GPU compute is an acceleration policy, not a feature-quality switch.
    // The CPU path remains valid on integrated, low-memory and CPU-only systems.
    if (computeUsable) {
        plan.skinning = ExecutionPath::GpuCompute;
        plan.particleSimulation = ExecutionPath::GpuCompute;
    }
    if (caps.graphicsQueue) {
        // Postprocess effects are fragment graphics passes in the current
        // renderer, not compute shaders.
        plan.postProcessing = ExecutionPath::GpuGraphics;
    }

    plan.gpuDrivenCullingAvailable =
        budgets.allowGpuDrivenCulling && computeUsable &&
        caps.maxStorageBufferRange >= 4096 &&
        caps.maxDrawIndirectCount >= 1;
    if (plan.gpuDrivenCullingAvailable) {
        plan.gpuCulling = ExecutionPath::GpuCompute;
        plan.maxGpuCullDraws = caps.maxDrawIndirectCount;
    }

    plan.bindlessMaterialsAvailable =
        budgets.allowBindlessMaterials && caps.descriptorIndexing &&
        caps.maxDescriptorSampledImages >= 256;
    if (plan.bindlessMaterialsAvailable) {
        plan.materialBinding = MaterialBindingPath::Bindless;
        plan.maxResidentMaterialDescriptors =
            caps.maxDescriptorSampledImages;
    }

    // Geometry construction and virtual cluster selection stay on the
    // validated CPU implementation until their GPU algorithms are complete.
    return plan;
}

} // namespace rephoge::render
