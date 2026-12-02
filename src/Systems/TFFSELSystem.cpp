#include "TFFSELSystem.h"
#include "core/WorkerPool.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <utility>

#if (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__x86_64__) || defined(__i386__))
#include <immintrin.h>
#define TFFSEL_HAS_RUNTIME_AVX2 1
#else
#define TFFSEL_HAS_RUNTIME_AVX2 0
#endif

namespace {

double clamp01(double value) {
    return std::max(0.0, std::min(1.0, value));
}

double length(const Vec3& value) {
    return std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
}

Vec3 normalized(const Vec3& value) {
    const double size = length(value);
    if (size < 1e-8) return Vec3(0.0, 1.0, 0.0);
    return Vec3(value.x / size, value.y / size, value.z / size);
}

Vec3 albedoFor(const RigidBody& body) {
    if (body.material.name == "metal") return Vec3(0.72, 0.74, 0.78);
    if (body.material.name == "rubber") return Vec3(0.18, 0.55, 0.22);
    return Vec3(0.55, 0.55, 0.55);
}

Vec3 lerp(const Vec3& a, const Vec3& b, double alpha) {
    return Vec3(
        a.x + (b.x - a.x) * alpha,
        a.y + (b.y - a.y) * alpha,
        a.z + (b.z - a.z) * alpha);
}

double dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

struct DirectGeometry {
    Vec3 direction;
    double distance = 0.0;
    double diffuse = 0.0;
};

struct DirectGeometryInput {
    const double* positionX;
    const double* positionY;
    const double* positionZ;
    const double* normalX;
    const double* normalY;
    const double* normalZ;
};

bool cpuSupportsAvx2() {
#if TFFSEL_HAS_RUNTIME_AVX2
    static const bool supported = []() {
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2");
    }();
    return supported;
#else
    return false;
#endif
}

bool cpuSupportsFma() {
#if TFFSEL_HAS_RUNTIME_AVX2
    static const bool supported = []() {
        __builtin_cpu_init();
        return __builtin_cpu_supports("fma");
    }();
    return supported;
#else
    return false;
#endif
}

#if TFFSEL_HAS_RUNTIME_AVX2
__attribute__((target("avx2")))
void computeDirectGeometryAvx2(
    const DirectGeometryInput& input,
    const Vec3& lightPosition,
    DirectGeometry* output) {
    const __m256d dx = _mm256_sub_pd(
        _mm256_set1_pd(lightPosition.x), _mm256_loadu_pd(input.positionX));
    const __m256d dy = _mm256_sub_pd(
        _mm256_set1_pd(lightPosition.y), _mm256_loadu_pd(input.positionY));
    const __m256d dz = _mm256_sub_pd(
        _mm256_set1_pd(lightPosition.z), _mm256_loadu_pd(input.positionZ));
    const __m256d distanceSquared = _mm256_add_pd(
        _mm256_add_pd(_mm256_mul_pd(dx, dx), _mm256_mul_pd(dy, dy)),
        _mm256_mul_pd(dz, dz));
    const __m256d distances = _mm256_sqrt_pd(distanceSquared);
    const __m256d safeDistances = _mm256_max_pd(
        distances, _mm256_set1_pd(1e-12));
    const __m256d directionX = _mm256_div_pd(dx, safeDistances);
    const __m256d directionY = _mm256_div_pd(dy, safeDistances);
    const __m256d directionZ = _mm256_div_pd(dz, safeDistances);
    const __m256d diffuse = _mm256_max_pd(
        _mm256_add_pd(
            _mm256_add_pd(
                _mm256_mul_pd(_mm256_loadu_pd(input.normalX), directionX),
                _mm256_mul_pd(_mm256_loadu_pd(input.normalY), directionY)),
            _mm256_mul_pd(_mm256_loadu_pd(input.normalZ), directionZ)),
        _mm256_setzero_pd());

    alignas(32) double distanceValues[4];
    alignas(32) double directionXValues[4];
    alignas(32) double directionYValues[4];
    alignas(32) double directionZValues[4];
    alignas(32) double diffuseValues[4];
    _mm256_store_pd(distanceValues, distances);
    _mm256_store_pd(directionXValues, directionX);
    _mm256_store_pd(directionYValues, directionY);
    _mm256_store_pd(directionZValues, directionZ);
    _mm256_store_pd(diffuseValues, diffuse);
    for (std::size_t lane = 0; lane < 4; ++lane) {
        output[lane].distance = distanceValues[lane];
        output[lane].direction = Vec3(
            directionXValues[lane],
            directionYValues[lane],
            directionZValues[lane]);
        output[lane].diffuse = diffuseValues[lane];
    }
}

__attribute__((target("avx2,fma")))
void computeDirectGeometryFma(
    const DirectGeometryInput& input,
    const Vec3& lightPosition,
    DirectGeometry* output) {
    const __m256d dx = _mm256_sub_pd(
        _mm256_set1_pd(lightPosition.x), _mm256_loadu_pd(input.positionX));
    const __m256d dy = _mm256_sub_pd(
        _mm256_set1_pd(lightPosition.y), _mm256_loadu_pd(input.positionY));
    const __m256d dz = _mm256_sub_pd(
        _mm256_set1_pd(lightPosition.z), _mm256_loadu_pd(input.positionZ));
    const __m256d distanceSquared = _mm256_fmadd_pd(
        dx, dx, _mm256_fmadd_pd(dy, dy, _mm256_mul_pd(dz, dz)));
    const __m256d distances = _mm256_sqrt_pd(distanceSquared);
    const __m256d safeDistances = _mm256_max_pd(
        distances, _mm256_set1_pd(1e-12));
    const __m256d directionX = _mm256_div_pd(dx, safeDistances);
    const __m256d directionY = _mm256_div_pd(dy, safeDistances);
    const __m256d directionZ = _mm256_div_pd(dz, safeDistances);
    const __m256d diffuse = _mm256_max_pd(
        _mm256_fmadd_pd(
            _mm256_loadu_pd(input.normalX), directionX,
            _mm256_fmadd_pd(
                _mm256_loadu_pd(input.normalY), directionY,
                _mm256_mul_pd(
                    _mm256_loadu_pd(input.normalZ), directionZ))),
        _mm256_setzero_pd());

    alignas(32) double distanceValues[4];
    alignas(32) double directionXValues[4];
    alignas(32) double directionYValues[4];
    alignas(32) double directionZValues[4];
    alignas(32) double diffuseValues[4];
    _mm256_store_pd(distanceValues, distances);
    _mm256_store_pd(directionXValues, directionX);
    _mm256_store_pd(directionYValues, directionY);
    _mm256_store_pd(directionZValues, directionZ);
    _mm256_store_pd(diffuseValues, diffuse);
    for (std::size_t lane = 0; lane < 4; ++lane) {
        output[lane].distance = distanceValues[lane];
        output[lane].direction = Vec3(
            directionXValues[lane],
            directionYValues[lane],
            directionZValues[lane]);
        output[lane].diffuse = diffuseValues[lane];
    }
}
#endif

void computeDirectGeometry(
    const DirectGeometryInput& input,
    const Vec3& lightPosition,
    std::array<DirectGeometry, 4>& output,
    bool useAvx2,
    bool useFma) {
#if TFFSEL_HAS_RUNTIME_AVX2
    if (useAvx2) {
        if (useFma) {
            computeDirectGeometryFma(
                input, lightPosition, output.data());
        } else {
            computeDirectGeometryAvx2(
                input, lightPosition, output.data());
        }
        return;
    }
#else
    (void)useAvx2;
    (void)useFma;
#endif
    for (std::size_t lane = 0; lane < output.size(); ++lane) {
        const Vec3 toLight(
            lightPosition.x - input.positionX[lane],
            lightPosition.y - input.positionY[lane],
            lightPosition.z - input.positionZ[lane]);
        const double distanceToLight = length(toLight);
        output[lane].distance = distanceToLight;
        if (distanceToLight < 1e-4) {
            output[lane].direction = Vec3();
            output[lane].diffuse = 0.0;
            continue;
        }
        output[lane].direction = Vec3(
            toLight.x / distanceToLight,
            toLight.y / distanceToLight,
            toLight.z / distanceToLight);
        output[lane].diffuse = std::max(
            0.0,
            input.normalX[lane] * output[lane].direction.x +
                input.normalY[lane] * output[lane].direction.y +
                input.normalZ[lane] * output[lane].direction.z);
    }
}

struct SurfaceCell {
    int x;
    int y;
    int z;
    int room;

    bool operator==(const SurfaceCell& other) const {
        return x == other.x && y == other.y &&
            z == other.z && room == other.room;
    }
};

struct SurfaceCellHash {
    std::size_t operator()(const SurfaceCell& cell) const {
        std::size_t value = std::hash<int>{}(cell.x);
        value ^= std::hash<int>{}(cell.y) + 0x9e3779b9u + (value << 6) + (value >> 2);
        value ^= std::hash<int>{}(cell.z) + 0x9e3779b9u + (value << 6) + (value >> 2);
        value ^= std::hash<int>{}(cell.room) + 0x9e3779b9u + (value << 6) + (value >> 2);
        return value;
    }
};

} // namespace

void TFFSELSystem::reset() {
    anchors_.clear();
    surfaceAnchors_.clear();
    surfaceAnchorSoA_ = {};
}

void TFFSELSystem::setSurfaceAnchors(std::vector<TFFSELAnchor> anchors) {
    surfaceAnchors_ = std::move(anchors);
    buildSurfaceNeighborGraph();
    rebuildSurfaceAnchorSoA();
}

void TFFSELSystem::rebuildSurfaceAnchorSoA() {
    const std::size_t paddedSize =
        (surfaceAnchors_.size() + 3u) / 4u * 4u;
    surfaceAnchorSoA_.positionX.assign(paddedSize, 0.0);
    surfaceAnchorSoA_.positionY.assign(paddedSize, 0.0);
    surfaceAnchorSoA_.positionZ.assign(paddedSize, 0.0);
    surfaceAnchorSoA_.normalX.assign(paddedSize, 0.0);
    surfaceAnchorSoA_.normalY.assign(paddedSize, 0.0);
    surfaceAnchorSoA_.normalZ.assign(paddedSize, 0.0);
    for (std::size_t i = 0; i < surfaceAnchors_.size(); ++i) {
        const TFFSELAnchor& anchor = surfaceAnchors_[i];
        surfaceAnchorSoA_.positionX[i] = anchor.position.x;
        surfaceAnchorSoA_.positionY[i] = anchor.position.y;
        surfaceAnchorSoA_.positionZ[i] = anchor.position.z;
        surfaceAnchorSoA_.normalX[i] = anchor.normal.x;
        surfaceAnchorSoA_.normalY[i] = anchor.normal.y;
        surfaceAnchorSoA_.normalZ[i] = anchor.normal.z;
    }
}

void TFFSELSystem::buildSurfaceNeighborGraph() {
    constexpr double cellSize = 4.0;
    constexpr double maxDistanceSquared = 36.0;
    std::unordered_map<SurfaceCell, std::vector<std::size_t>, SurfaceCellHash> cells;
    cells.reserve(surfaceAnchors_.size());

    const auto toCell = [cellSize](const TFFSELAnchor& anchor) {
        return SurfaceCell{
            static_cast<int>(std::floor(anchor.position.x / cellSize)),
            static_cast<int>(std::floor(anchor.position.y / cellSize)),
            static_cast<int>(std::floor(anchor.position.z / cellSize)),
            anchor.room
        };
    };

    for (std::size_t i = 0; i < surfaceAnchors_.size(); ++i) {
        TFFSELAnchor& anchor = surfaceAnchors_[i];
        anchor.neighbors.fill(-1);
        anchor.neighborCount = 0;
        if (anchor.confidence > 0.0f) {
            cells[toCell(anchor)].push_back(i);
        }
    }

    for (std::size_t i = 0; i < surfaceAnchors_.size(); ++i) {
        TFFSELAnchor& anchor = surfaceAnchors_[i];
        if (anchor.confidence <= 0.0f) continue;

        const SurfaceCell base = toCell(anchor);
        std::vector<std::pair<double, std::size_t>> candidates;
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dz = -2; dz <= 2; ++dz) {
                    const SurfaceCell neighborCell{
                        base.x + dx, base.y + dy, base.z + dz, base.room
                    };
                    const auto found = cells.find(neighborCell);
                    if (found == cells.end()) continue;

                    for (std::size_t j : found->second) {
                        if (j == i) continue;
                        const TFFSELAnchor& neighbor = surfaceAnchors_[j];
                        const double x = neighbor.position.x - anchor.position.x;
                        const double y = neighbor.position.y - anchor.position.y;
                        const double z = neighbor.position.z - anchor.position.z;
                        const double distanceSquared = x * x + y * y + z * z;
                        if (distanceSquared < 1e-4 ||
                            distanceSquared > maxDistanceSquared) {
                            continue;
                        }
                        const double inverseDistance =
                            1.0 / std::sqrt(distanceSquared);
                        const double receiverCosine = std::max(
                            0.0,
                            (anchor.normal.x * x +
                             anchor.normal.y * y +
                             anchor.normal.z * z) * inverseDistance);
                        const double emitterCosine = std::max(
                            0.0,
                            -(neighbor.normal.x * x +
                              neighbor.normal.y * y +
                              neighbor.normal.z * z) * inverseDistance);
                        if (receiverCosine <= 0.0 ||
                            emitterCosine <= 0.0) {
                            continue;
                        }
                        candidates.emplace_back(distanceSquared, j);
                    }
                }
            }
        }

        std::sort(candidates.begin(), candidates.end());
        for (const auto& candidate : candidates) {
            if (anchor.neighborCount >= static_cast<int>(anchor.neighbors.size())) break;
            anchor.neighbors[anchor.neighborCount++] =
                static_cast<int>(candidate.second);
        }
    }
}

void TFFSELSystem::updateSurfaceLighting(
    const std::vector<TFFSELDirectLight>& lights,
    double dt,
    TFFSELSmoothVisibilityQuery smoothVisibilityQuery,
    TFFSELVisibilityQuery exactVisibilityQuery,
    void* visibilityContext,
    const std::vector<int>* activeRooms) {
    const auto roomIsActive = [activeRooms](int room) {
        return activeRooms == nullptr ||
            std::find(activeRooms->begin(), activeRooms->end(), room) !=
                activeRooms->end();
    };
    const double alpha = dt > 0.0
        ? 1.0 - std::exp(-dt / std::max(parameters.relaxTime, 0.001f))
        : 0.0;
    constexpr std::size_t SIMD_WIDTH = 4;
    const bool useAvx2 = cpuSupportsAvx2();
    const bool useFma = useAvx2 && cpuSupportsFma();
    const std::size_t batchCount =
        (surfaceAnchors_.size() + SIMD_WIDTH - 1) / SIMD_WIDTH;
    engine::parallelFor(batchCount, 8, [&](std::size_t batch) {
        const std::size_t first = batch * SIMD_WIDTH;
        std::array<TFFSELAnchor*, SIMD_WIDTH> anchors = {};
        std::array<bool, SIMD_WIDTH> active = {};
        const DirectGeometryInput input{
            surfaceAnchorSoA_.positionX.data() + first,
            surfaceAnchorSoA_.positionY.data() + first,
            surfaceAnchorSoA_.positionZ.data() + first,
            surfaceAnchorSoA_.normalX.data() + first,
            surfaceAnchorSoA_.normalY.data() + first,
            surfaceAnchorSoA_.normalZ.data() + first
        };
        for (std::size_t lane = 0; lane < SIMD_WIDTH; ++lane) {
            const std::size_t index = first + lane;
            if (index >= surfaceAnchors_.size()) continue;
            TFFSELAnchor& anchor = surfaceAnchors_[index];
            anchors[lane] = &anchor;
            active[lane] = roomIsActive(anchor.room);
            if (active[lane]) {
                anchor.directDiffuse = Vec3();
                anchor.oracleShadow = 0.0f;
            }
        }

        for (const TFFSELDirectLight& light : lights) {
            std::array<bool, SIMD_WIDTH> receivesLight = {};
            bool batchReceivesLight = false;
            for (std::size_t lane = 0; lane < SIMD_WIDTH; ++lane) {
                receivesLight[lane] = anchors[lane] && active[lane] &&
                    anchors[lane]->confidence > 0.0f &&
                    anchors[lane]->room == light.targetRoom;
                batchReceivesLight =
                    batchReceivesLight || receivesLight[lane];
            }
            if (!batchReceivesLight) continue;

            std::array<DirectGeometry, SIMD_WIDTH> geometry = {};
            computeDirectGeometry(
                input, light.position, geometry, useAvx2, useFma);
            for (std::size_t lane = 0; lane < SIMD_WIDTH; ++lane) {
                if (!receivesLight[lane]) continue;
                TFFSELAnchor& anchor = *anchors[lane];
                const double distance = geometry[lane].distance;
                if (distance < 1e-4) continue;
                const Vec3& direction = geometry[lane].direction;
                const double diffuse = geometry[lane].diffuse;
                if (diffuse <= 0.0) continue;

                const Vec3 rayOrigin(
                    anchor.position.x + anchor.normal.x * 0.015,
                    anchor.position.y + anchor.normal.y * 0.015,
                    anchor.position.z + anchor.normal.z * 0.015);
                double visibility = smoothVisibilityQuery
                    ? smoothVisibilityQuery(
                        rayOrigin, light.position, light.portalIndex,
                        visibilityContext)
                    : 1.0;
                visibility = clamp01(visibility);
                const double smoothEstimate = visibility;
                const bool fullyOccludedEstimate = visibility <= 0.02;
                const bool ambiguous =
                    visibility > 0.02 && visibility < 0.98;
                if (exactVisibilityQuery &&
                    (ambiguous || fullyOccludedEstimate)) {
                    const bool centerVisible = exactVisibilityQuery(
                        rayOrigin, light.position, light.portalIndex,
                        visibilityContext);
                    const double centerVisibility =
                        centerVisible ? 1.0 : 0.0;
                    if (fullyOccludedEstimate && !centerVisible) {
                        visibility = 0.0;
                    } else if (light.sourceRadius > 1e-5) {
                        constexpr int sampleCount = 8;
                        constexpr double goldenAngle =
                            2.39996322972865332;
                        const std::array<Vec3, 3> candidateAxes = {{
                            std::abs(direction.y) < 0.9
                                ? Vec3(0.0, 1.0, 0.0)
                                : Vec3(1.0, 0.0, 0.0),
                            Vec3(1.0, 0.0, 0.0),
                            Vec3(0.0, 0.0, 1.0)
                        }};
                        Vec3 tangent(1.0, 0.0, 0.0);
                        for (const Vec3& axis : candidateAxes) {
                            const Vec3 candidate(
                                direction.y * axis.z - direction.z * axis.y,
                                direction.z * axis.x - direction.x * axis.z,
                                direction.x * axis.y - direction.y * axis.x);
                            const double tangentLength = length(candidate);
                            if (tangentLength >= 1e-8) {
                                tangent = Vec3(
                                    candidate.x / tangentLength,
                                    candidate.y / tangentLength,
                                    candidate.z / tangentLength);
                                break;
                            }
                        }
                        const Vec3 bitangent(
                            direction.y * tangent.z -
                                direction.z * tangent.y,
                            direction.z * tangent.x -
                                direction.x * tangent.z,
                            direction.x * tangent.y -
                                direction.y * tangent.x);
                        double exactCoverage = centerVisibility;
                        for (int sample = 1; sample < sampleCount; ++sample) {
                            const double diskRadius = std::sqrt(
                                static_cast<double>(sample) /
                                (sampleCount - 1));
                            const double angle = sample * goldenAngle;
                            const double offsetX = diskRadius * std::cos(angle);
                            const double offsetY = diskRadius * std::sin(angle);
                            const Vec3 lightSample(
                                light.position.x +
                                    light.sourceRadius *
                                        (tangent.x * offsetX +
                                         bitangent.x * offsetY),
                                light.position.y +
                                    light.sourceRadius *
                                        (tangent.y * offsetX +
                                         bitangent.y * offsetY),
                                light.position.z +
                                    light.sourceRadius *
                                        (tangent.z * offsetX +
                                         bitangent.z * offsetY));
                            exactCoverage += exactVisibilityQuery(
                                rayOrigin, lightSample, light.portalIndex,
                                visibilityContext) ? 1.0 : 0.0;
                        }
                        visibility =
                            exactCoverage / sampleCount;
                    } else {
                        visibility = centerVisibility;
                    }
                    anchor.oracleShadow = std::max(
                        anchor.oracleShadow,
                        static_cast<float>(
                            std::abs(visibility - smoothEstimate)));
                }

                double attenuation = light.energy;
                if (light.type != 1) {
                    const double cutoffRadius =
                        std::max(light.cutoffRadius, 0.1);
                    const double cutoffRatio = distance / cutoffRadius;
                    const double fade =
                        clamp01((cutoffRatio - 0.45) / 0.80);
                    const double smoothFade =
                        fade * fade * (3.0 - 2.0 * fade);
                    const double cutoff = 1.0 - smoothFade;
                    const double sourceRadius =
                        std::max(light.sourceRadius, 0.05);
                    attenuation =
                        light.energy * 0.55 *
                        (4.0 * 3.14159265358979323846) *
                        cutoff * cutoff /
                        std::max(
                            distance * distance +
                                sourceRadius * sourceRadius,
                            0.25);
                    if (light.type == 2) {
                        const double cosAngle = -(
                            direction.x * light.direction.x +
                            direction.y * light.direction.y +
                            direction.z * light.direction.z);
                        const double cone = clamp01(
                            (cosAngle - light.outerCos) /
                            std::max(light.innerCos - light.outerCos, 1e-6));
                        attenuation *= cone * cone * (3.0 - 2.0 * cone);
                    }
                }
                if (mediumTransmittance) {
                    attenuation *= clamp01(mediumTransmittance(
                        anchor.position, light, mediumContext));
                }
                const double strength =
                    diffuse * attenuation * visibility /
                    3.14159265358979323846;
                anchor.directDiffuse.x +=
                    anchor.albedo.x * light.color.x * strength;
                anchor.directDiffuse.y +=
                    anchor.albedo.y * light.color.y * strength;
                anchor.directDiffuse.z +=
                    anchor.albedo.z * light.color.z * strength;
            }
        }
    });

    const double pi = 3.14159265358979323846;
    const int pathSamples = 8;
    std::vector<Vec3> outgoing(surfaceAnchors_.size());
    std::vector<Vec3> accumulatedIndirect(surfaceAnchors_.size());
    for (std::size_t i = 0; i < surfaceAnchors_.size(); ++i) {
        outgoing[i] = surfaceAnchors_[i].directDiffuse;
    }

    for (int bounce = 0; bounce < 2; ++bounce) {
        std::vector<Vec3> nextOutgoing(surfaceAnchors_.size());
        std::vector<Vec3> nextIndirect(surfaceAnchors_.size());
        engine::parallelFor(surfaceAnchors_.size(), 32, [&](std::size_t i) {
            const TFFSELAnchor& anchor = surfaceAnchors_[i];
            nextOutgoing[i] = anchor.directDiffuse;
            if (!roomIsActive(anchor.room)) {
                nextOutgoing[i] = outgoing[i];
                return;
            }
            if (anchor.confidence <= 0.0f || anchor.neighborCount == 0) return;

            const int samples = std::min(pathSamples, anchor.neighborCount);
            for (int sample = 0; sample < samples; ++sample) {
                const std::uint64_t hash =
                    static_cast<std::uint64_t>(i) * 7046029254386353131ull +
                    static_cast<std::uint64_t>(bounce * pathSamples + sample);
                const int neighborSlot = static_cast<int>(
                    hash % static_cast<std::uint64_t>(anchor.neighborCount));
                const int neighborIndex = anchor.neighbors[neighborSlot];
                if (neighborIndex < 0 ||
                    neighborIndex >= static_cast<int>(surfaceAnchors_.size())) {
                    continue;
                }

                const TFFSELAnchor& neighbor = surfaceAnchors_[neighborIndex];
                const Vec3 delta(
                    neighbor.position.x - anchor.position.x,
                    neighbor.position.y - anchor.position.y,
                    neighbor.position.z - anchor.position.z);
                const double distanceSquared = dot(delta, delta);
                if (distanceSquared < 1e-4) continue;
                const double distance = std::sqrt(distanceSquared);
                const Vec3 direction(
                    delta.x / distance, delta.y / distance, delta.z / distance);
                const double receiverCosine =
                    std::max(0.0, dot(anchor.normal, direction));
                const double emitterCosine =
                    std::max(0.0, -dot(neighbor.normal, direction));
                if (receiverCosine <= 0.0 || emitterCosine <= 0.0) continue;

                const Vec3 start(
                    anchor.position.x + anchor.normal.x * 0.015,
                    anchor.position.y + anchor.normal.y * 0.015,
                    anchor.position.z + anchor.normal.z * 0.015);
                const Vec3 end(
                    neighbor.position.x + neighbor.normal.x * 0.015,
                    neighbor.position.y + neighbor.normal.y * 0.015,
                    neighbor.position.z + neighbor.normal.z * 0.015);
                if (exactVisibilityQuery &&
                    !exactVisibilityQuery(
                        start, end, -1, visibilityContext)) {
                    continue;
                }

                const double geometry = receiverCosine * emitterCosine /
                    (pi * std::max(0.25, distanceSquared));
                const double sampleWeight =
                    geometry * parameters.bounceGain *
                    anchor.neighborCount / samples;
                nextIndirect[i].x += outgoing[neighborIndex].x *
                    anchor.albedo.x * sampleWeight;
                nextIndirect[i].y += outgoing[neighborIndex].y *
                    anchor.albedo.y * sampleWeight;
                nextIndirect[i].z += outgoing[neighborIndex].z *
                    anchor.albedo.z * sampleWeight;
            }

            nextOutgoing[i].x += nextIndirect[i].x;
            nextOutgoing[i].y += nextIndirect[i].y;
            nextOutgoing[i].z += nextIndirect[i].z;
            accumulatedIndirect[i].x += nextIndirect[i].x;
            accumulatedIndirect[i].y += nextIndirect[i].y;
            accumulatedIndirect[i].z += nextIndirect[i].z;
        });
        outgoing.swap(nextOutgoing);
    }

    engine::parallelFor(surfaceAnchors_.size(), 64, [&](std::size_t i) {
        TFFSELAnchor& anchor = surfaceAnchors_[i];
        if (roomIsActive(anchor.room) && anchor.confidence > 0.0f) {
            anchor.indirectRadiance = lerp(
                anchor.indirectRadiance, accumulatedIndirect[i], alpha);
        }
    });
}

void TFFSELSystem::buildNeighborGraph(const std::vector<RigidBody*>& bodies) {
    for (size_t i = 0; i < bodies.size(); ++i) {
        RigidBody* body = bodies[i];
        if (!body) continue;

        TFFSELAnchor& anchor = anchors_[i];
        anchor.neighborCount = 0;

        for (size_t j = 0; j < bodies.size(); ++j) {
            if (i == j || !bodies[j]) continue;
            if (anchor.neighborCount >= static_cast<int>(anchor.neighbors.size())) break;

            const double dx = bodies[j]->pos.x - body->pos.x;
            const double dy = bodies[j]->pos.y - body->pos.y;
            const double dz = bodies[j]->pos.z - body->pos.z;
            const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (distance <= 3.0) {
                anchor.neighbors[anchor.neighborCount++] = static_cast<int>(j);
            }
        }
    }
}

void TFFSELSystem::transport(double dt) {
    if (dt <= 0.0) return;

    const double alpha = 1.0 -
        std::exp(-dt / std::max(parameters.relaxTime, 0.001f));

    for (size_t i = 0; i < anchors_.size(); ++i) {
        TFFSELAnchor& anchor = anchors_[i];

        Vec3 gathered(0.0, 0.0, 0.0);
        double totalWeight = 0.0;
        for (int j = 0; j < anchor.neighborCount; ++j) {
            const int neighborIndex = anchor.neighbors[j];
            if (neighborIndex < 0 ||
                neighborIndex >= static_cast<int>(anchors_.size())) {
                continue;
            }

            const TFFSELAnchor& neighbor = anchors_[neighborIndex];
            const double dx = neighbor.position.x - anchor.position.x;
            const double dy = neighbor.position.y - anchor.position.y;
            const double dz = neighbor.position.z - anchor.position.z;
            const double distance = length(Vec3(dx, dy, dz));
            const double weight = 1.0 / (1.0 + distance);

            gathered.x += (neighbor.directDiffuse.x + neighbor.indirectRadiance.x) * weight;
            gathered.y += (neighbor.directDiffuse.y + neighbor.indirectRadiance.y) * weight;
            gathered.z += (neighbor.directDiffuse.z + neighbor.indirectRadiance.z) * weight;
            totalWeight += weight;
        }

        if (totalWeight > 1e-6) {
            gathered.x /= totalWeight;
            gathered.y /= totalWeight;
            gathered.z /= totalWeight;
        } else {
            gathered = anchor.directDiffuse;
        }

        const Vec3 target(
            anchor.albedo.x * gathered.x * parameters.bounceGain,
            anchor.albedo.y * gathered.y * parameters.bounceGain,
            anchor.albedo.z * gathered.z * parameters.bounceGain);
        anchor.indirectRadiance = lerp(anchor.indirectRadiance, target, alpha);

        const double speed = length(anchor.normal);
        const double roughness = anchor.confidence;
        const double shadowScore =
            clamp01(roughness * 0.25 + speed * 0.02);
        anchor.oracleShadow = shadowScore > parameters.shadowResidualThreshold
            ? clamp01((shadowScore - parameters.shadowResidualThreshold) / 0.25)
            : 0.0f;
        anchor.oracleSpecular =
            anchor.albedo.x > 0.70 &&
            roughness <= parameters.specularRoughnessThreshold
                ? 1.0f
                : 0.0f;
    }
}

void TFFSELSystem::update(
    const std::vector<RigidBody*>& bodies,
    double dt) {
    anchors_.resize(bodies.size());

    for (size_t i = 0; i < bodies.size(); ++i) {
        RigidBody* body = bodies[i];
        if (!body) continue;

        TFFSELAnchor& anchor = anchors_[i];
        anchor.position = body->pos;
        anchor.normal = normalized(body->vel);
        anchor.albedo = albedoFor(*body);
        anchor.confidence = body->material.name == "metal"
            ? 0.08f
            : (body->material.name == "rubber" ? 0.65f : 0.35f);
        anchor.neighbors.fill(-1);

        const double illumination = 0.25 +
            std::min(1.0, length(body->vel) * 0.08);
        anchor.directDiffuse = Vec3(
            anchor.albedo.x * illumination,
            anchor.albedo.y * illumination,
            anchor.albedo.z * illumination);

        if (anchor.neighbors.size() != 8) {
            anchor.neighbors.fill(-1);
        }
    }

    buildNeighborGraph(bodies);
    transport(dt);
}
