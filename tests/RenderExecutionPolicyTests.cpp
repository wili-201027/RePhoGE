#include "render/RenderExecutionPolicy.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>

using namespace rephoge::render;

int main() {
    DeviceCapabilities weak;
    weak.graphicsQueue = true;
    weak.logicalCpuCores = 2;
    weak.deviceLocalBytes = 256ull << 20;
    auto low = makeExecutionPlan(weak);
    assert(low.gpuAvailable && !low.computeAvailable);
    assert(low.cpuWorkerCount == 1);
    assert(low.skinning == ExecutionPath::Cpu);
    assert(low.postProcessing == ExecutionPath::GpuGraphics);
    assert(low.gpuCulling == ExecutionPath::Cpu);

    DeviceCapabilities strong;
    strong.graphicsQueue = true;
    strong.computeQueue = true;
    strong.dedicatedComputeQueue = true;
    strong.discreteGpu = true;
    strong.storageBuffers = true;
    strong.multiDrawIndirect = true;
    strong.descriptorIndexing = true;
    strong.timelineSemaphore = true;
    strong.deviceLocalBytes = 8ull << 30;
    strong.availableDeviceLocalBytes = 6ull << 30;
    strong.maxComputeInvocations = 256;
    strong.maxStorageBufferRange = 1u << 27;
    strong.maxDrawIndirectCount = 4096;
    strong.maxDescriptorSampledImages = 4096;
    strong.logicalCpuCores = 16;
    auto high = makeExecutionPlan(strong);
    assert(high.computeAvailable && high.dedicatedComputeAvailable);
    assert(high.cpuWorkerCount == 15);
    assert(high.skinning == ExecutionPath::GpuCompute);
    assert(high.gpuCulling == ExecutionPath::GpuCompute);
    assert(high.materialBinding == MaterialBindingPath::Bindless);
    assert(high.timelineSynchronizationAvailable);

    RuntimeBudgets constrained;
    constrained.reserveGpuBytes = 5ull << 30;
    constrained.minimumComputeBytes = 2ull << 30;
    constrained.maximumCpuWorkers = 3;
    auto hybrid = makeExecutionPlan(strong, constrained);
    assert(hybrid.cpuWorkerCount == 3);
    assert(!hybrid.computeAvailable || hybrid.gpuWorkBudgetBytes < constrained.minimumComputeBytes);
    assert(hybrid.skinning == ExecutionPath::Cpu);
    assert(hybrid.gpuCulling == ExecutionPath::Cpu);

    DeviceCapabilities cpuOnly;
    cpuOnly.logicalCpuCores = 1;
    const auto cpu = makeExecutionPlan(cpuOnly);
    assert(cpu.cpuWorkerCount == 0);
    assert(cpu.geometryBuild == ExecutionPath::Cpu);
    std::cout << "RenderExecutionPolicyTests OK\n";
}
