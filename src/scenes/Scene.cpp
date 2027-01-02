#include "scenes/Scene.h"
#include "Systems/CameraMath.h"
#include "scenes/MapMovement.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <GLFW/glfw3.h>

namespace {
using mapmove::crossesDoorway;
using mapmove::clampValue;
double clamp(double v, double lo, double hi) { return clampValue(v, lo, hi); }

anim::SkinMatrix identitySkinMatrix() {
    anim::SkinMatrix matrix;
    matrix.elements = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    return matrix;
}

Vec3 axisVector(const std::string& axis) {
    if (axis == "X") return Vec3(1.0, 0.0, 0.0);
    if (axis == "Y") return Vec3(0.0, 1.0, 0.0);
    if (axis == "Z") return Vec3(0.0, 0.0, 1.0);
    return Vec3();
}

std::uint64_t renderGeometryContentFingerprint(
    const MovingTestProp& prop) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    const auto addBytes = [&hash](const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
    };
    const std::size_t vertexCount = prop.meshVertices.size();
    const std::size_t indexCount = prop.meshIndices.size();
    addBytes(&vertexCount, sizeof(vertexCount));
    addBytes(&indexCount, sizeof(indexCount));
    for (const Vec3& vertex : prop.meshVertices) {
        addBytes(&vertex.x, sizeof(vertex.x));
        addBytes(&vertex.y, sizeof(vertex.y));
        addBytes(&vertex.z, sizeof(vertex.z));
    }
    if (!prop.meshIndices.empty()) {
        addBytes(prop.meshIndices.data(),
                 prop.meshIndices.size() * sizeof(prop.meshIndices.front()));
    }
    return hash;
}

std::uint64_t editorObjectFingerprint(const WorldGeometryObject& object,
                                         bool selected) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    const auto addBytes = [&hash](const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
    };
    const auto add = [&addBytes](const auto& value) {
        addBytes(&value, sizeof(value));
    };
    const auto addString = [&addBytes](const std::string& value) {
        addBytes(value.data(), value.size());
    };
    addString(object.type);
    add(object.position.x); add(object.position.y); add(object.position.z);
    add(object.size.x); add(object.size.y); add(object.size.z);
    add(object.color.x); add(object.color.y); add(object.color.z);
    add(object.room); add(object.yaw);
    add(object.roughness); add(object.metallic); add(object.ambientOcclusion);
    add(object.opacity); add(object.transmission); add(object.emissive);
    add(object.energy);
    addString(object.material);
    addString(object.motionAxis);
    add(object.motionAmplitude); add(object.motionFrequency); add(object.motionPhase);
    add(selected);
    return hash;
}

std::uint64_t renderPropFingerprint(const MovingTestProp& prop) noexcept {
    // Hash only the compact render state. Large vertex/index arrays are
    // versioned through geometryRevision and immutable geometry snapshots,
    // avoiding a full mesh scan on every frame.
    std::uint64_t hash = 1469598103934665603ull;
    const auto addBytes = [&hash](const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
    };
    const auto add = [&addBytes](const auto& value) {
        addBytes(&value, sizeof(value));
    };

    add(prop.primitive);
    add(prop.orientation.w);
    add(prop.orientation.x);
    add(prop.orientation.y);
    add(prop.orientation.z);
    add(prop.center.x); add(prop.center.y); add(prop.center.z);
    add(prop.baseCenter.x); add(prop.baseCenter.y); add(prop.baseCenter.z);
    add(prop.size.x); add(prop.size.y); add(prop.size.z);
    add(prop.motionAxis.x); add(prop.motionAxis.y); add(prop.motionAxis.z);
    add(prop.motionAmplitude);
    add(prop.motionFrequency);
    add(prop.motionPhase);
    add(prop.color[0]); add(prop.color[1]); add(prop.color[2]);
    add(prop.room);
    add(prop.geometryRevision);
    add(prop.surfaceMaterial.roughness);
    add(prop.surfaceMaterial.metallic);
    add(prop.surfaceMaterial.ambientOcclusion);
    add(prop.surfaceMaterial.heightScale);
    add(prop.surfaceMaterial.opacity);
    add(prop.surfaceMaterial.transmission);
    add(prop.surfaceMaterial.alphaMasked);
    addBytes(prop.material.data(), prop.material.size());
    return hash;
}

std::filesystem::path projectContentDirectory() {
#ifdef REPHOGE_PROJECT_CONTENT_DIR
    return std::filesystem::path(REPHOGE_PROJECT_CONTENT_DIR);
#else
    return std::filesystem::current_path() / "Project" / "Content";
#endif
}

void addMeshTriangle(std::vector<std::uint32_t>& indices,
                     std::uint32_t a, std::uint32_t b, std::uint32_t c) {
    indices.push_back(a); indices.push_back(b); indices.push_back(c);
}

void buildEditorShapeMesh(const std::string& type,
                          std::vector<Vec3>& vertices,
                          std::vector<std::uint32_t>& indices) {
    constexpr double pi = 3.14159265358979323846;
    vertices.clear();
    indices.clear();
    if (type == "TriangularPrism" || type == "Prism") {
        const int sides = type == "TriangularPrism" ? 3 : 6;
        for (int layer = 0; layer < 2; ++layer) {
            const double y = layer == 0 ? -0.5 : 0.5;
            for (int i = 0; i < sides; ++i) {
                const double angle = 2.0 * pi * i / sides + pi / 6.0;
                vertices.emplace_back(0.5 * std::cos(angle), y,
                                      0.5 * std::sin(angle));
            }
        }
        const auto capCenter = static_cast<std::uint32_t>(vertices.size());
        vertices.emplace_back(0.0, -0.5, 0.0);
        const auto topCenter = static_cast<std::uint32_t>(vertices.size());
        vertices.emplace_back(0.0, 0.5, 0.0);
        for (int i = 0; i < sides; ++i) {
            const int next = (i + 1) % sides;
            addMeshTriangle(indices, capCenter, static_cast<std::uint32_t>(next),
                            static_cast<std::uint32_t>(i));
            addMeshTriangle(indices, topCenter,
                            static_cast<std::uint32_t>(sides + i),
                            static_cast<std::uint32_t>(sides + next));
            addMeshTriangle(indices, static_cast<std::uint32_t>(i),
                            static_cast<std::uint32_t>(next),
                            static_cast<std::uint32_t>(sides + next));
            addMeshTriangle(indices, static_cast<std::uint32_t>(i),
                            static_cast<std::uint32_t>(sides + next),
                            static_cast<std::uint32_t>(sides + i));
        }
    } else if (type == "Pyramid") {
        vertices = {{-0.5,-0.5,-0.5}, {0.5,-0.5,-0.5},
                    {0.5,-0.5,0.5}, {-0.5,-0.5,0.5}, {0.0,0.5,0.0}};
        addMeshTriangle(indices, 0, 2, 1);
        addMeshTriangle(indices, 0, 3, 2);
        for (std::uint32_t i = 0; i < 4; ++i)
            addMeshTriangle(indices, i, (i + 1) % 4, 4);
    } else if (type == "Wedge") {
        vertices = {{-0.5,-0.5,-0.5}, {0.5,-0.5,-0.5},
                    {-0.5,0.5,-0.5}, {-0.5,-0.5,0.5},
                    {0.5,-0.5,0.5}, {-0.5,0.5,0.5}};
        const std::uint32_t faces[][3] = {
            {0,2,1},{3,4,5},{0,1,4},{0,4,3},
            {0,3,5},{0,5,2},{1,2,5},{1,5,4}
        };
        for (const auto& face : faces)
            addMeshTriangle(indices, face[0], face[1], face[2]);
    } else if (type == "Torus") {
        constexpr int majorSegments = 24, minorSegments = 12;
        for (int major = 0; major < majorSegments; ++major) {
            const double u = 2.0 * pi * major / majorSegments;
            for (int minor = 0; minor < minorSegments; ++minor) {
                const double v = 2.0 * pi * minor / minorSegments;
                const double ring = 0.34 + 0.16 * std::cos(v);
                vertices.emplace_back(ring * std::cos(u), 0.16 * std::sin(v),
                                      ring * std::sin(u));
            }
        }
        for (int major = 0; major < majorSegments; ++major) {
            for (int minor = 0; minor < minorSegments; ++minor) {
                const auto a = static_cast<std::uint32_t>(major * minorSegments + minor);
                const auto b = static_cast<std::uint32_t>(
                    ((major + 1) % majorSegments) * minorSegments + minor);
                const auto c = static_cast<std::uint32_t>(
                    ((major + 1) % majorSegments) * minorSegments +
                    (minor + 1) % minorSegments);
                const auto d = static_cast<std::uint32_t>(
                    major * minorSegments + (minor + 1) % minorSegments);
                addMeshTriangle(indices, a, b, c);
                addMeshTriangle(indices, a, c, d);
            }
        }
    } else if (type == "Capsule") {
        constexpr int rings = 20, segments = 16;
        constexpr double radius = 0.25;
        for (int ring = 0; ring <= rings; ++ring) {
            const double y = -0.5 + static_cast<double>(ring) / rings;
            const double capOffset = std::max(0.0, std::abs(y) - 0.25);
            const double r = std::sqrt(std::max(
                0.0, radius * radius - capOffset * capOffset));
            for (int segment = 0; segment < segments; ++segment) {
                const double angle = 2.0 * pi * segment / segments;
                vertices.emplace_back(r * std::cos(angle), y,
                                      r * std::sin(angle));
            }
        }
        for (int ring = 0; ring < rings; ++ring) {
            for (int segment = 0; segment < segments; ++segment) {
                const auto a = static_cast<std::uint32_t>(ring * segments + segment);
                const auto b = static_cast<std::uint32_t>(
                    ring * segments + (segment + 1) % segments);
                const auto c = static_cast<std::uint32_t>(
                    (ring + 1) * segments + (segment + 1) % segments);
                const auto d = static_cast<std::uint32_t>((ring + 1) * segments + segment);
                addMeshTriangle(indices, a, b, c);
                addMeshTriangle(indices, a, c, d);
            }
        }
    } else if (type == "Octahedron") {
        vertices = {{0,0.5,0}, {0,-0.5,0}, {-0.5,0,0},
                    {0.5,0,0}, {0,0,-0.5}, {0,0,0.5}};
        const std::uint32_t faces[][3] = {
            {0,2,4},{0,4,3},{0,3,5},{0,5,2},
            {1,4,2},{1,3,4},{1,5,3},{1,2,5}
        };
        for (const auto& face : faces)
            addMeshTriangle(indices, face[0], face[1], face[2]);
    }
}
}

void Scene::initializeFirstPersonLaboratory() {
    fluidRenderProps_.clear();
    labFluid_ = fluids::SphFluid();
    labAcousticScene_ = acoustics::AcousticScene();
    labAcousticResult_ = {};
    labReverbParams_ = {};
    gameHud_.clear();
    chem = Chemistry();
    firstPersonLabInitialized_ =
        editorWorld_ && editorWorld_->name == "firstpersonenginelab";
    if (!firstPersonLabInitialized_) return;

    // Live SPH liquid in a dedicated, bounded pool in room 8.
    fluids::SphParams params;
    params.h = 0.34f;
    params.restDensity = 1000.0f;
    params.stiffness = 300.0f;
    params.viscosity = 6.0f;
    params.surfaceTension = 0.015f;
    params.gravity = {0.0f, -9.81f, 0.0f};
    params.boundsMin = {83.22f, 0.38f, 8.92f};
    params.boundsMax = {87.78f, 2.28f, 11.78f};
    params.boundDamping = 0.08f;
    params.maxSpeed = 8.0f;
    labFluid_ = fluids::SphFluid(params);
    labFluid_.addBlock({84.0f, 1.05f, 8.95f},
                       {85.2f, 2.25f, 10.15f}, 0.24f);

    fluidRenderProps_.reserve(labFluid_.count());
    for (std::size_t i = 0; i < labFluid_.count(); ++i) {
        const fluids::V3 p = labFluid_.position(i);
        MovingTestProp particle;
        particle.stableId = 0xF100000000000000ull + i;
        particle.instanceRevision = 1;
        particle.primitive = DynamicPrimitive::Sphere;
        particle.center = Vec3(p.x, p.y, p.z);
        particle.baseCenter = particle.center;
        particle.size = Vec3(0.19, 0.19, 0.19);
        particle.color = {0.12f, 0.48f, 0.82f};
        particle.room = 8;
        particle.surfaceMaterial = SurfaceMaterial{
            0.12f, 0.08f, 0.92f, 0.035f, 1.0f, 0.0f, false};
        particle.material = "Water";
        fluidRenderProps_.push_back(std::move(particle));
    }

    // Seed the real mass-action A + B -> C solver for a visible reaction.
    chem.species["A"] = 4.0;
    chem.species["B"] = 4.0;
    chem.species["C"] = 0.0;

    // Acoustic analysis in the audio room: occlusion, rolloff, Doppler, pan,
    // propagation delay, and Sabine reverberation. Playback needs a device backend.
    labAcousticScene_.portals = &portals;
    labAcousticScene_.rooms.push_back({
        6, Vec3(25.0, 0.0, -15.0), Vec3(35.0, 3.0, -5.0), 0.32});
    if (editorWorld_) {
        for (const auto& owned : editorWorld_->geometryObjects()) {
            const WorldGeometryObject& o = *owned;
            if (o.room != 6 || o.type == "MovingLight") continue;
            const Vec3 half(
                std::max(0.05, std::abs(o.size.x) * 0.5),
                std::max(0.05, std::abs(o.size.y) * 0.5),
                std::max(0.05, std::abs(o.size.z) * 0.5));
            labAcousticScene_.occluders.push_back({
                Vec3(o.position.x-half.x,o.position.y-half.y,o.position.z-half.z),
                Vec3(o.position.x+half.x,o.position.y+half.y,o.position.z+half.z),
                0.32, 1150.0});
        }
    }
    labAcousticSource_.position = Vec3(30.0, 2.35, -10.0);
    labAcousticSource_.volume = 1.0;
    labAcousticSource_.refDistance = 1.0;
    labAcousticSource_.maxDistance = 24.0;
    labAcousticSource_.rolloffFactor = 1.15;
    labAcousticSource_.model = acoustics::Rolloff::Inverse;
    labAcousticSource_.dopplerFactor = 1.0;
    updateFirstPersonLaboratoryHud();
}

void Scene::updateFirstPersonLaboratory(double dt) {
    if (!firstPersonLabInitialized_) return;
    const double safeDt = std::min(std::max(dt, 0.0), 0.05);
    if (safeDt > 0.0 && labFluid_.count() > 0) {
        const int steps = std::max(1, static_cast<int>(std::ceil(safeDt / 0.001)));
        const float substep = static_cast<float>(safeDt / steps);
        for (int step = 0; step < steps; ++step) labFluid_.step(substep);
        const std::size_t count = std::min(fluidRenderProps_.size(), labFluid_.count());
        for (std::size_t i = 0; i < count; ++i) {
            const fluids::V3 p = labFluid_.position(i);
            MovingTestProp& particle = fluidRenderProps_[i];
            const Vec3 next(p.x, p.y, p.z);
            if (next.x != particle.center.x || next.y != particle.center.y ||
                next.z != particle.center.z) {
                particle.center = next;
                particle.baseCenter = next;
                ++particle.instanceRevision;
                if (particle.instanceRevision == 0) ++particle.instanceRevision;
            }
        }
    }

    const double phase = simulationTime_ * 0.85;
    labAcousticSource_.position = Vec3(
        30.0, 2.35, -10.0 + std::sin(phase) * 1.2);
    labAcousticSource_.velocity = Vec3(
        0.0, 0.0, std::cos(phase) * 1.02);
    acoustics::Listener listener;
    listener.position = cameraPosition_;
    listener.forward = cameraRotation_.forward();
    listener.up = cameraUp_;
    listener.velocity = Vec3();
    labAcousticResult_ = labAcousticScene_.evaluate(
        listener, labAcousticSource_);
    labReverbParams_ = labAcousticScene_.reverbAt(cameraPosition_);
    updateFirstPersonLaboratoryHud();
}

void Scene::updateFirstPersonLaboratoryHud() {
    if (!firstPersonLabInitialized_) return;
    gameHud_.clear();
    if (cameraPosition_.x >= 25.0 && cameraPosition_.x < 35.0 &&
        cameraPosition_.z >= -15.0 && cameraPosition_.z < -5.0) {
        std::ostringstream audio;
        audio << std::fixed << std::setprecision(2)
              << "ACOUSTICS | GAIN " << labAcousticResult_.gain
              << " | PAN " << labAcousticResult_.pan
              << " | DOPPLER " << labAcousticResult_.dopplerPitch
              << " | DELAY " << labAcousticResult_.delaySeconds * 1000.0 << " MS";
        gameHud_.push_back(audio.str());
        std::ostringstream room;
        room << std::fixed << std::setprecision(2)
             << "ROOM RT60 " << labReverbParams_.rt60
             << " S | WET " << labReverbParams_.wet
             << " | LOWPASS " << labAcousticResult_.lowpassHz << " HZ"
             << (labAcousticResult_.occluded ? " | OCCLUDED" : " | CLEAR");
        gameHud_.push_back(room.str());
    } else if (cameraPosition_.x >= 80.0 && cameraPosition_.x < 100.0 &&
               cameraPosition_.z > 6.0) {
        std::ostringstream liquid;
        liquid << std::fixed << std::setprecision(0)
               << "SPH LIQUID | PARTICLES " << labFluid_.count()
               << " | MEAN DENSITY " << labFluid_.averageDensity() << " KG/M3";
        gameHud_.push_back(liquid.str());
        std::ostringstream energy;
        energy << std::fixed << std::setprecision(2)
               << "KINETIC ENERGY " << labFluid_.kineticEnergy()
               << " | SUBSTEP <= 1 MS | WALL DAMPING ENABLED";
        gameHud_.push_back(energy.str());
    } else if (cameraPosition_.x >= 25.0 && cameraPosition_.x < 35.0 &&
               cameraPosition_.z >= -5.0 && cameraPosition_.z <= 5.0) {
        gameHud_.push_back(
            "PHYSX | XPBD CLOTH | RAYCAST VEHICLE | FRACTURE SHARDS " +
            std::to_string(editorPhysicsShowcase_.shardCount()));
    } else if (cameraPosition_.x >= 100.0) {
        std::ostringstream chemistry;
        chemistry << std::fixed << std::setprecision(2)
                  << "REACTION A + B -> C | A " << chem.species["A"]
                  << " | B " << chem.species["B"]
                  << " | C " << chem.species["C"];
        gameHud_.push_back(chemistry.str());
        gameHud_.push_back("MASS-ACTION KINETICS | ACTIVE LAB CHEMISTRY");
    }
}

Scene::Scene(bool editorMode) {
    gravityConfig.load(TFFSEL_GRAVITY_CONFIG);
    cameraUp_ = gravityConfig.up();
    cameraRotation_ = cameraOrientation(0.0, 0.0, cameraUp_);
    if (!editorMode) buildEnvironments();
    else map_ = TestMap::EditorWorld;
    physics.gravity = gravityConfig.acceleration();

    anim::Transform childBind;
    childBind.t = Vec3(0.0, 0.5, 0.0);
    skinningSkeleton_.addJoint("root", -1, anim::Transform{});
    skinningSkeleton_.addJoint("upper", 0, childBind);
    skinningPose_ = skinningSkeleton_.bindPose();
    inverseBind_ = {identitySkinMatrix(), identitySkinMatrix()};
    inverseBind_[1].elements[13] = -0.5f;

    const auto addFace = [&](const std::array<Vec3, 4>& corners,
                             const Vec3& normal) {
        const std::size_t indices[] = {0, 1, 2, 0, 2, 3};
        for (std::size_t index : indices) {
            const Vec3& position = corners[index];
            anim::SkinVertex vertex;
            vertex.position = {
                static_cast<float>(position.x),
                static_cast<float>(position.y),
                static_cast<float>(position.z),
                1.0f
            };
            vertex.normal = {
                static_cast<float>(normal.x),
                static_cast<float>(normal.y),
                static_cast<float>(normal.z),
                0.0f
            };
            vertex.uv = {
                static_cast<float>(position.x + 0.5),
                static_cast<float>(position.y),
                0.0f,
                0.0f
            };
            const std::uint32_t joint = position.y > 0.5 ? 1u : 0u;
            vertex.joints = {joint, 0, 0, 0};
            vertex.weights = {1.0f, 0.0f, 0.0f, 0.0f};
            skinningVertices_.push_back(vertex);
        }
    };
    const double x0 = -0.45, x1 = 0.45, y0 = 0.0, y1 = 1.0;
    const double z0 = -0.45, z1 = 0.45;
    addFace({Vec3(x0,y0,z1), Vec3(x1,y0,z1), Vec3(x1,y1,z1), Vec3(x0,y1,z1)}, Vec3(0,0,1));
    addFace({Vec3(x1,y0,z0), Vec3(x0,y0,z0), Vec3(x0,y1,z0), Vec3(x1,y1,z0)}, Vec3(0,0,-1));
    addFace({Vec3(x0,y0,z0), Vec3(x0,y0,z1), Vec3(x0,y1,z1), Vec3(x0,y1,z0)}, Vec3(-1,0,0));
    addFace({Vec3(x1,y0,z1), Vec3(x1,y0,z0), Vec3(x1,y1,z0), Vec3(x1,y1,z1)}, Vec3(1,0,0));
    addFace({Vec3(x0,y1,z1), Vec3(x1,y1,z1), Vec3(x1,y1,z0), Vec3(x0,y1,z0)}, Vec3(0,1,0));
    addFace({Vec3(x0,y0,z0), Vec3(x1,y0,z0), Vec3(x1,y0,z1), Vec3(x0,y0,z1)}, Vec3(0,-1,0));
    skinningPose_[0].t = Vec3(2.1, 0.0, -2.5);
    if (!anim::buildSkinningPalette(
            skinningSkeleton_, skinningPose_, inverseBind_,
            skinningPalette_)) {
        throw std::runtime_error("Could not build the demo skinning palette.");
    }
    previousSkinningPalette_ = skinningPalette_;

    particleEmitTemplate_.origin[0] = 0.0f;
    particleEmitTemplate_.origin[1] = 0.2f;
    particleEmitTemplate_.origin[2] = -2.5f;
    particleEmitTemplate_.origin[3] = 0.28f;
    particleEmitTemplate_.velocity[1] = 1.0f;
    particleEmitTemplate_.velocity[3] = 0.25f;
    particleEmitTemplate_.lifeSpeed[0] = 0.9f;
    particleEmitTemplate_.lifeSpeed[1] = 1.5f;
    particleEmitTemplate_.lifeSpeed[2] = 1.8f;
    particleEmitTemplate_.lifeSpeed[3] = 17.0f;
    particleEmitTemplate_.colorStart[0] = 1.0f;
    particleEmitTemplate_.colorStart[1] = 0.46f;
    particleEmitTemplate_.colorStart[2] = 0.12f;
    particleEmitTemplate_.colorStart[3] = 0.75f;
    particleEmitTemplate_.sizes[0] = 0.065f;
    particleEmitTemplate_.sizes[1] = 0.012f;
    particleEmitTemplate_.shape = 2;
    particleUpdateTemplate_.gravity[1] = -0.8f;
    particleUpdateTemplate_.gravity[3] = 0.08f;

    bodyA.pos.x = -1;
    bodyB.pos.x = 1;
    bodyA.radius = 0.3;
    bodyB.radius = 0.3;
    bodyA.vel.x = 1;
    bodyB.vel.x = -1;

    bodyA.setMaterial(Material("metal", 7800.0, 0.2, 0.6));
    bodyB.setMaterial(Material("rubber", 1200.0, 0.8, 0.9));
}

void Scene::buildEnvironments() {
    const std::filesystem::path levels = projectContentDirectory() / "Levels";
    if (!portalWorld_.load((levels / "FirstPersonMap.world").string()) ||
        !lightingWorld_.load((levels / "ThirdPersonMap.world").string())) {
        throw std::runtime_error(
            "Could not load runtime test worlds from " + levels.string());
    }

    const auto collectWorldObjects = [&](const World& world) {
        for (const auto& object : world.geometryObjects()) {
            if (object->type == "MovingCube") {
                MovingTestProp prop;
                prop.center = object->position;
                prop.baseCenter = object->position;
                prop.size = object->size;
                prop.color = {
                    static_cast<float>(object->color.x),
                    static_cast<float>(object->color.y),
                    static_cast<float>(object->color.z)
                };
                prop.room = object->room;
                prop.surfaceMaterial = SurfaceMaterial{
                    static_cast<float>(object->roughness),
                    static_cast<float>(object->metallic),
                    static_cast<float>(object->ambientOcclusion),
                    0.035f,
                    static_cast<float>(object->opacity),
                    static_cast<float>(object->transmission),
                    object->opacity < 0.999
                };
                prop.motionAxis = axisVector(object->motionAxis);
                prop.motionAmplitude = object->motionAmplitude;
                prop.motionFrequency = object->motionFrequency;
                prop.motionPhase = object->motionPhase;
                prop.material = object->material;
                prop.stableId = nextStablePropId_++;
                movingProps_.push_back(prop);
            } else if (object->type == "MovingLight") {
                MovingTestLight light;
                light.position = object->position;
                light.basePosition = object->position;
                light.color = object->color;
                light.energy = object->energy;
                light.room = object->room;
                light.motionAxis = axisVector(object->motionAxis);
                light.motionAmplitude = object->motionAmplitude;
                light.motionFrequency = object->motionFrequency;
                light.motionPhase = object->motionPhase;
                light.stableId = nextStableLightId_++;
                movingLights_.push_back(light);
            }
        }
    };
    collectWorldObjects(portalWorld_);
    collectWorldObjects(lightingWorld_);

    chamberFog_ = lightingWorld_.environment.fogForRoom(9);
}

bool Scene::loadEditorWorld(const std::string& path) {
    auto candidate = std::make_unique<World>();
    if (!candidate->load(path)) return false;

    editorWorld_ = std::move(candidate);
    editorWorldPath_ = path;
    editorEnvironment_ = &editorWorld_->environment;
    selectedEditorObject_.clear();
    editorPropStableIds_.clear();
    editorPropRevisions_.clear();
    editorPropFingerprints_.clear();
    editorLightStableIds_.clear();
    map_ = TestMap::EditorWorld;

    // Frame the actual loaded world instead of assuming that every level is
    // authored around the origin. This also makes newly created empty-ish
    // scenes usable immediately in the native editor viewport.
    Vec3 minimum(std::numeric_limits<double>::max(),
                 std::numeric_limits<double>::max(),
                 std::numeric_limits<double>::max());
    Vec3 maximum(-std::numeric_limits<double>::max(),
                 -std::numeric_limits<double>::max(),
                 -std::numeric_limits<double>::max());
    bool hasBounds = false;
    const auto includeBounds = [&](const Vec3& center, const Vec3& halfExtent) {
        minimum.x = std::min(minimum.x, center.x - halfExtent.x);
        minimum.y = std::min(minimum.y, center.y - halfExtent.y);
        minimum.z = std::min(minimum.z, center.z - halfExtent.z);
        maximum.x = std::max(maximum.x, center.x + halfExtent.x);
        maximum.y = std::max(maximum.y, center.y + halfExtent.y);
        maximum.z = std::max(maximum.z, center.z + halfExtent.z);
        hasBounds = true;
    };
    for (const auto& object : editorWorld_->geometryObjects()) {
        const Vec3 halfExtent(
            std::max(0.5, std::abs(object->size.x) * 0.5),
            std::max(0.5, std::abs(object->size.y) * 0.5),
            std::max(0.5, std::abs(object->size.z) * 0.5));
        includeBounds(object->position, halfExtent);
    }
    for (const auto& light : editorWorld_->environment.gatherLights()) {
        includeBounds(light.position, Vec3(0.5, 0.5, 0.5));
    }
    if (hasBounds) {
        const Vec3 center(
            (minimum.x + maximum.x) * 0.5,
            (minimum.y + maximum.y) * 0.5,
            (minimum.z + maximum.z) * 0.5);
        const double radius = std::max({
            (maximum.x - minimum.x) * 0.5,
            (maximum.y - minimum.y) * 0.5,
            (maximum.z - minimum.z) * 0.5,
            1.0});
        // The native renderer uses a finite far plane. Do not place the
        // initial camera beyond it for large showcase maps; frame a useful
        // local overview and let the editor camera dolly/orbit through the rest.
        const double distance = std::min(45.0, std::max(6.0, radius * 0.70));
        cameraPosition_ = Vec3(center.x, center.y + radius * 0.12,
                               maximum.z + distance);
        const Vec3 forward(
            center.x - cameraPosition_.x,
            center.y - cameraPosition_.y,
            center.z - cameraPosition_.z);
        const auto angles = cameraAnglesFromForward(forward, cameraUp_);
        cameraRotation_ = cameraOrientation(angles.first, angles.second, cameraUp_);
    } else {
        cameraPosition_ = Vec3(0.0, 2.2, 8.0);
        cameraRotation_ = cameraOrientation(0.0, 0.0, cameraUp_);
    }
    firstMouseSample_ = true;
    pendingMouseDeltaX_ = pendingMouseDeltaY_ = 0.0;
    rebuildEditorSceneView();
    initializeFirstPersonLaboratory();
    return true;
}

bool Scene::unloadEditorWorld() {
    if (!editorWorld_) return true;
    editorWorld_.reset();
    editorWorldPath_.clear();
    selectedEditorObject_.clear();
    editorEnvironment_ = nullptr;
    editorWorldRevision_ = 0;
    editorPropStableIds_.clear();
    editorPropRevisions_.clear();
    editorPropFingerprints_.clear();
    editorLightStableIds_.clear();
    movingProps_.clear();
    movingLights_.clear();
    fluidRenderProps_.clear();
    labFluid_ = fluids::SphFluid();
    labAcousticScene_ = acoustics::AcousticScene();
    labAcousticResult_ = {};
    labReverbParams_ = {};
    gameHud_.clear();
    firstPersonLabInitialized_ = false;
    map_ = TestMap::PortalRooms;
    cameraPosition_ = Vec3(0.0, 1.6, 3.0);
    cameraRotation_ = cameraOrientation(0.0, 0.0, cameraUp_);
    firstMouseSample_ = true;
    return true;
}

bool Scene::saveEditorWorld() const {
    return editorWorld_ && !editorWorldPath_.empty() &&
        const_cast<World&>(*editorWorld_).save(editorWorldPath_);
}

std::string Scene::editorVisualScriptPath() const {
    if (!editorWorld_ || editorWorldPath_.empty() ||
        editorWorld_->visualScript.empty())
        return {};
    const std::filesystem::path relative =
        std::filesystem::u8path(editorWorld_->visualScript);
    if (relative.is_absolute()) return {};
    return (std::filesystem::u8path(editorWorldPath_).parent_path() /
            relative).lexically_normal().string();
}

std::size_t Scene::editorObjectCount() const {
    return editorWorld_ ? editorWorld_->objects().size() : 0;
}

std::string Scene::editorObjectNameAt(std::size_t index) const {
    if (!editorWorld_) return {};
    const auto objects = editorWorld_->objects();
    return index < objects.size() ? objects[index].name : std::string();
}

bool Scene::setEditorObjectProperty(const std::string& objectName,
                                    const std::string& property,
                                    const std::string& value) {
    if (!editorWorld_ ||
        !editorWorld_->setObjectProperty(objectName, property, value,
                                         MutationContext::Runtime)) {
        return false;
    }
    rebuildEditorSceneView();
    return true;
}

bool Scene::addEditorObject(const std::string& className,
                            const std::string& objectName) {
    if (!editorWorld_ || !editorWorld_->addObject(className, objectName))
        return false;
    rebuildEditorSceneView();
    return true;
}

bool Scene::removeEditorObject(const std::string& objectName) {
    if (!editorWorld_ || !editorWorld_->removeObject(objectName)) return false;
    if (selectedEditorObject_ == objectName) selectedEditorObject_.clear();
    rebuildEditorSceneView();
    return true;
}

void Scene::setEditorSelection(const std::string& objectName) {
    if (selectedEditorObject_ == objectName) return;
    selectedEditorObject_ = objectName;
    // Force a rebuild so the selected geometry receives the viewport highlight.
    editorWorldRevision_ = 0;
    rebuildEditorSceneView();
}

void Scene::rebuildEditorSceneView() {
    if (!editorWorld_) return;
    const std::uint64_t revision = editorWorld_->revision();
    if (revision == editorWorldRevision_) return;

    movingProps_.clear();
    movingLights_.clear();
    std::unordered_set<std::string> activePropNames;
    std::unordered_set<std::string> activeLightNames;
    for (const auto& owned : editorWorld_->geometryObjects()) {
        const WorldGeometryObject& object = *owned;
        if (object.type == "MovingLight") {
            activeLightNames.insert(object.name);
            auto stable = editorLightStableIds_.find(object.name);
            if (stable == editorLightStableIds_.end()) {
                stable = editorLightStableIds_.emplace(
                    object.name, nextStableLightId_++).first;
            }
            MovingTestLight light;
            light.position = light.basePosition = object.position;
            light.color = object.color;
            light.energy = object.energy;
            light.room = object.room;
            light.motionAxis = axisVector(object.motionAxis);
            light.motionAmplitude = object.motionAmplitude;
            light.motionFrequency = object.motionFrequency;
            light.motionPhase = object.motionPhase;
            light.stableId = stable->second;
            movingLights_.push_back(light);
            continue;
        }

        activePropNames.insert(object.name);
        auto stable = editorPropStableIds_.find(object.name);
        if (stable == editorPropStableIds_.end()) {
            stable = editorPropStableIds_.emplace(
                object.name, nextStablePropId_++).first;
        }

        const bool selected = object.name == selectedEditorObject_;
        const std::uint64_t fingerprint =
            editorObjectFingerprint(object, selected);
        auto revision = editorPropRevisions_.find(object.name);
        auto previousFingerprint = editorPropFingerprints_.find(object.name);
        if (revision == editorPropRevisions_.end()) {
            revision = editorPropRevisions_.emplace(object.name, 1).first;
            editorPropFingerprints_[object.name] = fingerprint;
        } else if (previousFingerprint == editorPropFingerprints_.end() ||
                   previousFingerprint->second != fingerprint) {
            ++revision->second;
            if (revision->second == 0) ++revision->second;
            editorPropFingerprints_[object.name] = fingerprint;
        }

        MovingTestProp prop;
        prop.stableId = stable->second;
        prop.instanceRevision = revision->second;
        prop.center = prop.baseCenter = object.position;
        prop.size = object.size;
        if (object.type == "Plane" && prop.size.y > 0.05)
            prop.size.y = 0.05;
        const Vec3 tint = selected
            ? Vec3(1.0, 0.62, 0.12) : object.color;
        prop.color = {static_cast<float>(tint.x),
                      static_cast<float>(tint.y),
                      static_cast<float>(tint.z)};
        prop.room = object.room;
        if (object.type == "Sphere") {
            prop.primitive = DynamicPrimitive::Sphere;
        } else if (object.type == "Cylinder") {
            prop.primitive = DynamicPrimitive::Cylinder;
        } else if (object.type == "Cone") {
            prop.primitive = DynamicPrimitive::Cone;
        } else if (object.type == "Prism" || object.type == "TriangularPrism" ||
                   object.type == "Pyramid" || object.type == "Wedge" ||
                   object.type == "Torus" || object.type == "Capsule" ||
                   object.type == "Octahedron") {
            prop.primitive = DynamicPrimitive::Mesh;
            auto geometry = editorGeometryTemplates_.find(object.type);
            if (geometry == editorGeometryTemplates_.end()) {
                std::vector<Vec3> vertices;
                std::vector<std::uint32_t> indices;
                buildEditorShapeMesh(object.type, vertices, indices);
                auto immutable = std::make_shared<rpge::render::RenderGeometrySnapshot>();
                immutable->revision = 1;
                immutable->vertices = std::move(vertices);
                immutable->indices = std::move(indices);
                geometry = editorGeometryTemplates_.emplace(
                    object.type, std::move(immutable)).first;
            }
            prop.geometryRevision = 1;
            prop.geometrySnapshot = geometry->second;
        }
        prop.orientation = Quat::fromAxisAngle(
            Vec3(0.0, 1.0, 0.0),
            object.yaw * 3.14159265358979323846 / 180.0);
        prop.surfaceMaterial = SurfaceMaterial{
            static_cast<float>(object.roughness),
            static_cast<float>(object.metallic),
            static_cast<float>(object.ambientOcclusion),
            0.035f,
            static_cast<float>(object.opacity),
            static_cast<float>(object.transmission),
            object.opacity < 0.999 || object.transmission > 0.001
        };
        prop.motionAxis = axisVector(object.motionAxis);
        prop.motionAmplitude = object.motionAmplitude;
        prop.motionFrequency = object.motionFrequency;
        prop.motionPhase = object.motionPhase;
        prop.material = object.material;
        movingProps_.push_back(std::move(prop));
    }

    // Drop identities only for objects that were actually removed. Selection
    // changes and edits to unrelated objects therefore keep temporal history.
    for (auto it = editorPropStableIds_.begin(); it != editorPropStableIds_.end();) {
        if (activePropNames.find(it->first) == activePropNames.end())
            it = editorPropStableIds_.erase(it);
        else
            ++it;
    }
    for (auto it = editorLightStableIds_.begin(); it != editorLightStableIds_.end();) {
        if (activeLightNames.find(it->first) == activeLightNames.end())
            it = editorLightStableIds_.erase(it);
        else
            ++it;
    }
    for (auto it = editorPropRevisions_.begin(); it != editorPropRevisions_.end();) {
        if (activePropNames.find(it->first) == activePropNames.end())
            it = editorPropRevisions_.erase(it);
        else
            ++it;
    }
    for (auto it = editorPropFingerprints_.begin(); it != editorPropFingerprints_.end();) {
        if (activePropNames.find(it->first) == activePropNames.end())
            it = editorPropFingerprints_.erase(it);
        else
            ++it;
    }
    editorWorldRevision_ = revision;
}
namespace {
void markVersionedRenderPropDirty(MovingTestProp& prop) {
    ++prop.instanceRevision;
    if (prop.instanceRevision == 0) ++prop.instanceRevision;
    prop.renderStateFingerprint = renderPropFingerprint(prop);
    prop.hasRenderStateFingerprint = true;
}
}

std::uint64_t Scene::addMovingProp(MovingTestProp prop) {
    if (prop.stableId == 0) {
        if (nextStablePropId_ == 0 ||
            nextStablePropId_ == std::numeric_limits<std::uint64_t>::max()) {
            return 0;
        }
        prop.stableId = nextStablePropId_++;
    } else {
        if (prop.stableId == std::numeric_limits<std::uint64_t>::max())
            return 0;
        for (const MovingTestProp& existing : movingProps_) {
            if (existing.stableId == prop.stableId) return 0;
        }
        nextStablePropId_ = std::max(nextStablePropId_, prop.stableId + 1);
    }

    if (prop.room < 0 || prop.room >= 10) return 0;
    if (prop.motionAmplitude == 0.0) prop.baseCenter = prop.center;

    // Prefer a supplied immutable payload. Otherwise move the vectors into a
    // new snapshot rather than retaining two full copies in Scene state.
    if (prop.geometrySnapshot) {
        if (prop.geometrySnapshot->revision != prop.geometryRevision)
            return 0;
        const auto& vertices = prop.geometrySnapshot->vertices;
        const auto& indices = prop.geometrySnapshot->indices;
        if ((!vertices.empty() || !indices.empty()) &&
            (vertices.size() < 3 || indices.size() < 3 ||
             indices.size() % 3 != 0)) return 0;
        for (const std::uint32_t index : indices)
            if (index >= vertices.size()) return 0;
        prop.meshVertices.clear();
        prop.meshIndices.clear();
    } else if (!prop.meshVertices.empty() || !prop.meshIndices.empty()) {
        if (prop.meshVertices.size() < 3 || prop.meshIndices.size() < 3 ||
            prop.meshIndices.size() % 3 != 0) return 0;
        for (const std::uint32_t index : prop.meshIndices)
            if (index >= prop.meshVertices.size()) return 0;
        if (prop.geometryRevision == 0) prop.geometryRevision = 1;
        auto geometry = std::make_shared<rpge::render::RenderGeometrySnapshot>();
        geometry->revision = prop.geometryRevision;
        geometry->vertices = std::move(prop.meshVertices);
        geometry->indices = std::move(prop.meshIndices);
        prop.geometrySnapshot = std::move(geometry);
    }

    prop.hasLegacyMutableAccess = false;
    prop.hasGeometryContentFingerprint = false;
    prop.renderStateFingerprint = renderPropFingerprint(prop);
    prop.hasRenderStateFingerprint = true;
    const std::uint64_t stableId = prop.stableId;
    movingProps_.push_back(std::move(prop));
    return stableId;
}

bool Scene::setMovingPropTransform(
    std::uint64_t stableId, const Vec3& center, const Vec3& size,
    const Quat& orientation) {
    if (stableId == 0 ||
        !std::isfinite(center.x) || !std::isfinite(center.y) ||
        !std::isfinite(center.z) || !std::isfinite(size.x) ||
        !std::isfinite(size.y) || !std::isfinite(size.z) ||
        !std::isfinite(orientation.w) || !std::isfinite(orientation.x) ||
        !std::isfinite(orientation.y) || !std::isfinite(orientation.z)) {
        return false;
    }
    for (MovingTestProp& prop : movingProps_) {
        if (prop.stableId != stableId) continue;
        const Quat normalized = orientation.normalized();
        if (prop.center.x == center.x && prop.center.y == center.y &&
            prop.center.z == center.z && prop.size.x == size.x &&
            prop.size.y == size.y && prop.size.z == size.z &&
            prop.orientation.w == normalized.w &&
            prop.orientation.x == normalized.x &&
            prop.orientation.y == normalized.y &&
            prop.orientation.z == normalized.z) {
            return true;
        }
        prop.center = center;
        prop.size = size;
        prop.orientation = normalized;
        const double motionOffset = std::sin(
            simulationTime_ * prop.motionFrequency + prop.motionPhase) *
            prop.motionAmplitude;
        prop.baseCenter = Vec3(
            center.x - prop.motionAxis.x * motionOffset,
            center.y - prop.motionAxis.y * motionOffset,
            center.z - prop.motionAxis.z * motionOffset);
        markVersionedRenderPropDirty(prop);
        return true;
    }
    return false;
}

bool Scene::setMovingPropAppearance(
    std::uint64_t stableId, const std::array<float, 3>& color,
    const SurfaceMaterial& surfaceMaterial, std::string material) {
    if (stableId == 0 ||
        !std::isfinite(color[0]) || !std::isfinite(color[1]) ||
        !std::isfinite(color[2]) ||
        !std::isfinite(surfaceMaterial.roughness) ||
        !std::isfinite(surfaceMaterial.metallic) ||
        !std::isfinite(surfaceMaterial.ambientOcclusion) ||
        !std::isfinite(surfaceMaterial.heightScale) ||
        !std::isfinite(surfaceMaterial.opacity) ||
        !std::isfinite(surfaceMaterial.transmission)) {
        return false;
    }
    for (MovingTestProp& prop : movingProps_) {
        if (prop.stableId != stableId) continue;
        const bool changed =
            prop.color != color ||
            prop.surfaceMaterial.roughness != surfaceMaterial.roughness ||
            prop.surfaceMaterial.metallic != surfaceMaterial.metallic ||
            prop.surfaceMaterial.ambientOcclusion != surfaceMaterial.ambientOcclusion ||
            prop.surfaceMaterial.heightScale != surfaceMaterial.heightScale ||
            prop.surfaceMaterial.opacity != surfaceMaterial.opacity ||
            prop.surfaceMaterial.transmission != surfaceMaterial.transmission ||
            prop.surfaceMaterial.alphaMasked != surfaceMaterial.alphaMasked ||
            prop.material != material;
        if (!changed) return true;
        prop.color = color;
        prop.surfaceMaterial = surfaceMaterial;
        prop.material = std::move(material);
        markVersionedRenderPropDirty(prop);
        return true;
    }
    return false;
}

bool Scene::setMovingPropRoom(std::uint64_t stableId, int room) {
    if (stableId == 0 || room < 0 || room >= 10) return false;
    for (MovingTestProp& prop : movingProps_) {
        if (prop.stableId != stableId) continue;
        if (prop.room != room) {
            prop.room = room;
            markVersionedRenderPropDirty(prop);
        }
        return true;
    }
    return false;
}

bool Scene::setMovingPropGeometry(
    std::uint64_t stableId,
    std::vector<Vec3> vertices,
    std::vector<std::uint32_t> indices) {
    if (stableId == 0 || vertices.size() < 3 ||
        indices.size() < 3 || indices.size() % 3 != 0) return false;
    for (std::uint32_t index : indices)
        if (index >= vertices.size()) return false;
    for (MovingTestProp& prop : movingProps_) {
        if (prop.stableId != stableId) continue;
        if (prop.geometryRevision ==
            std::numeric_limits<std::uint64_t>::max()) {
            return false;
        }
        // Build the immutable payload before mutating Scene state.
        // Versioned props move their payload into the snapshot and retain no
        // duplicate CPU vectors; legacy mutable props keep a writable copy.
        const std::uint64_t nextGeometryRevision = prop.geometryRevision + 1;
        auto geometry = std::make_shared<rpge::render::RenderGeometrySnapshot>();
        geometry->revision = nextGeometryRevision;
        if (prop.hasLegacyMutableAccess) {
            geometry->vertices = vertices;
            geometry->indices = indices;
        } else {
            geometry->vertices = std::move(vertices);
            geometry->indices = std::move(indices);
        }

        if (prop.hasLegacyMutableAccess) {
            prop.meshVertices = std::move(vertices);
            prop.meshIndices = std::move(indices);
            prop.geometryContentFingerprint =
                renderGeometryContentFingerprint(prop);
            prop.hasGeometryContentFingerprint = true;
        } else {
            prop.meshVertices.clear();
            prop.meshIndices.clear();
            prop.hasGeometryContentFingerprint = false;
        }
        prop.geometryRevision = nextGeometryRevision;
        prop.geometrySnapshot = std::move(geometry);
        markVersionedRenderPropDirty(prop);
        return true;
    }
    return false;
}

void Scene::cycleChamberFog() {
    lighting::Environment* target = editorEnvironment_
        ? editorEnvironment_
        : &lightingWorld_.environment;
    lighting::FogVolume* fog = editorEnvironment_
        ? editorEnvironment_->fogForRoom(8)
        : chamberFog_;
    if (!fog) return;
    using lighting::FogDensityType;
    static const FogDensityType order[] = {
        FogDensityType::Exponential, FogDensityType::ExponentialSquared,
        FogDensityType::Linear, FogDensityType::Height, FogDensityType::Layer,
        FogDensityType::None};
    std::size_t index = 0;
    for (std::size_t i = 0; i < 6; ++i) if (order[i] == fog->type) index = i;
    lighting::FogVolume next =
        lighting::FogVolume::preset(order[(index + 1) % 6], fog->room);
    next.name = fog->name;
    next.albedo = fog->albedo;
    next.anisotropy = fog->anisotropy;
    next.absorption = fog->absorption;
    next.enabled = true;
    *fog = next;
    target->markDirty();
}

rpge::render::RenderSnapshot Scene::buildRenderSnapshot(std::uint64_t frameId) {
    rpge::render::RenderSnapshot snapshot;
    snapshot.frameId = frameId;
    snapshot.sceneRevision = editorWorldRevision_;
    snapshot.cameraRevision = frameId;

    const Vec3& position = cameraPosition_;
    snapshot.cameraPosition = {position.x, position.y, position.z};
    const CameraFrame frame = cameraFrame();
    snapshot.cameraForward = {frame.forward.x, frame.forward.y, frame.forward.z};
    snapshot.cameraRight = {frame.right.x, frame.right.y, frame.right.z};
    snapshot.cameraUp = {frame.up.x, frame.up.y, frame.up.z};

    snapshot.props.reserve(movingProps_.size());
    snapshot.movingObjects.reserve(movingProps_.size());
    for (MovingTestProp& prop : movingProps_) {
        if (prop.hasLegacyMutableAccess) {
            const std::uint64_t geometryFingerprint =
                renderGeometryContentFingerprint(prop);
            if (!prop.hasGeometryContentFingerprint) {
                prop.geometryContentFingerprint = geometryFingerprint;
                prop.hasGeometryContentFingerprint = true;
            } else if (prop.geometryContentFingerprint != geometryFingerprint) {
                ++prop.geometryRevision;
                if (prop.geometryRevision == 0) ++prop.geometryRevision;
                ++prop.instanceRevision;
                if (prop.instanceRevision == 0) ++prop.instanceRevision;
                prop.geometryContentFingerprint = geometryFingerprint;
                prop.geometrySnapshot.reset();
                // Geometry revision is also part of the compact render-state
                // fingerprint. Synchronize it here so one mesh edit advances
                // instanceRevision exactly once during snapshot publication.
                prop.renderStateFingerprint = renderPropFingerprint(prop);
                prop.hasRenderStateFingerprint = true;
            }
        }

        if (!prop.geometrySnapshot &&
            (!prop.meshVertices.empty() || !prop.meshIndices.empty())) {
            auto geometry = std::make_shared<rpge::render::RenderGeometrySnapshot>();
            geometry->revision = prop.geometryRevision;
            geometry->vertices = prop.meshVertices;
            geometry->indices = prop.meshIndices;
            prop.geometrySnapshot = std::move(geometry);
        }
        // Mutable accessors are retained for source compatibility. Compare
        // compact render-state values at snapshot publication so a caller that
        // kept a mutable reference cannot leave the GPU revision stale.
        const std::uint64_t fingerprint = renderPropFingerprint(prop);
        if (!prop.hasRenderStateFingerprint) {
            prop.renderStateFingerprint = fingerprint;
            prop.hasRenderStateFingerprint = true;
        } else if (prop.renderStateFingerprint != fingerprint) {
            ++prop.instanceRevision;
            if (prop.instanceRevision == 0) ++prop.instanceRevision;
            prop.renderStateFingerprint = fingerprint;
        }

        rpge::render::RenderPropSnapshot copy;
        copy.stableId = prop.stableId;
        copy.instanceRevision = prop.instanceRevision;
        copy.primitive = static_cast<std::uint8_t>(prop.primitive);
        copy.orientation = prop.orientation;
        copy.geometryRevision = prop.geometryRevision;
        copy.geometry = prop.geometrySnapshot;
        if (!copy.geometry) copy.geometry = prop.geometrySnapshot;
        copy.center = prop.center;
        copy.size = prop.size;
        copy.color = prop.color;
        copy.room = prop.room;
        copy.surfaceMaterial = prop.surfaceMaterial;
        copy.motionAxis = prop.motionAxis;
        copy.motionAmplitude = prop.motionAmplitude;
        copy.motionFrequency = prop.motionFrequency;
        copy.motionPhase = prop.motionPhase;
        copy.material = prop.material;
        snapshot.props.push_back(std::move(copy));
        if (prop.stableId != 0) {
            snapshot.movingObjects.push_back({
                prop.stableId, {prop.center.x, prop.center.y, prop.center.z}});
        }
    }

    // SPH particles are dynamic, independently identified render props.
    snapshot.props.reserve(snapshot.props.size() + fluidRenderProps_.size());
    snapshot.movingObjects.reserve(snapshot.movingObjects.size() + fluidRenderProps_.size());
    for (const MovingTestProp& prop : fluidRenderProps_) {
        rpge::render::RenderPropSnapshot copy;
        copy.stableId = prop.stableId;
        copy.instanceRevision = prop.instanceRevision;
        copy.primitive = static_cast<std::uint8_t>(prop.primitive);
        copy.orientation = prop.orientation;
        copy.geometryRevision = prop.geometryRevision;
        copy.geometry = prop.geometrySnapshot;
        copy.center = prop.center;
        copy.size = prop.size;
        copy.color = prop.color;
        copy.room = prop.room;
        copy.surfaceMaterial = prop.surfaceMaterial;
        copy.material = prop.material;
        snapshot.props.push_back(std::move(copy));
        snapshot.movingObjects.push_back({
            prop.stableId, {prop.center.x, prop.center.y, prop.center.z}});
    }

    snapshot.movingLightData.reserve(movingLights_.size());
    snapshot.movingLights.reserve(movingLights_.size());
    for (const MovingTestLight& light : movingLights_) {
        rpge::render::RenderMovingLightSnapshot copy;
        copy.stableId = light.stableId;
        copy.position = light.position;
        copy.basePosition = light.basePosition;
        copy.color = light.color;
        copy.energy = light.energy;
        copy.room = light.room;
        copy.motionAxis = light.motionAxis;
        copy.motionAmplitude = light.motionAmplitude;
        copy.motionFrequency = light.motionFrequency;
        copy.motionPhase = light.motionPhase;
        snapshot.movingLightData.push_back(std::move(copy));
        if (light.stableId != 0) {
            snapshot.movingLights.push_back({
                light.stableId, {light.position.x, light.position.y, light.position.z}});
        }
    }

    const auto copyEnvironment = [](const lighting::Environment& source) {
        rpge::render::RenderEnvironmentSnapshot result;
        result.lights = source.gatherLights();
        result.skyRoomMask = source.skyRoomMask();
        result.revision = source.revision();
        result.skyRevision = source.skyRevision();
        if (source.skyLight()) {
            auto clone = source.skyLight()->clone();
            result.sky = std::shared_ptr<const lighting::SkyLight>(clone.release());
        }
        for (const auto& fog : source.fogVolumes()) {
            if (fog) result.fogVolumes.push_back(*fog);
        }
        return result;
    };
    snapshot.activeEnvironment = copyEnvironment(environment(map_));
    snapshot.openLightingEnvironment = copyEnvironment(environment(TestMap::OpenLighting));
    // The active world is authoritative for editor preview and standalone maps.
    snapshot.environmentLights = snapshot.activeEnvironment.lights;
    snapshot.portalSystem = portals;
    snapshot.mirrorSurface = mirrorSurface();
    snapshot.mapId = static_cast<std::uint32_t>(map_);
    snapshot.debugViewId = static_cast<std::uint32_t>(debugView_);
    snapshot.cameraRotation = cameraRotation_;
    snapshot.exposure = exposure_;
    snapshot.chamberFogType = static_cast<int>(chamberFogType());
    snapshot.hudLines = gameHud_;
    snapshot.zoneName = zoneName();
    snapshot.debugViewName = debugViewName();
    snapshot.helpVisible = helpVisible_;
    snapshot.skinningVertices = skinningVertices();
    snapshot.skinningPalette = skinningPalette_;
    snapshot.previousSkinningPalette = previousSkinningPalette_;
    const bool editorLaboratory =
        editorWorld_ && editorWorld_->name == "firstpersonenginelab";
    const bool showPhysicsShowcase =
        editorLaboratory ||
        (!editorWorld_ && map_ == TestMap::OpenLighting);
    if (showPhysicsShowcase) {
        const physicsx::PhysicsShowcase& showcase = editorLaboratory
            ? editorPhysicsShowcase_ : physicsShowcase_;
        snapshot.physicsShowcaseMesh = showcase.mesh();
        snapshot.physicsShowcaseRoom = showcase.room();
    } else {
        snapshot.physicsShowcaseRoom = -1;
    }

    consumeGpuParticleFrameInput(snapshot.particleEmit, snapshot.particleUpdate);
    snapshot.hasParticleInput = true;
    return snapshot;
}


void Scene::updateGravityFieldFromWorld() {
    const World* world = map_ == TestMap::EditorWorld ? editorWorld_.get()
        : map_ == TestMap::OpenLighting ? &lightingWorld_ : &portalWorld_;
    if(!world) { physics.clearGravityField(); return; }
    std::vector<rpge::physics::GravitySourceAabb> sources;
    sources.reserve(world->geometryObjects().size());
    std::uint64_t fingerprint=1469598103934665603ull;
    const auto mix=[&](std::uint64_t value){ fingerprint^=value; fingerprint*=1099511628211ull; };
    const auto mixDouble=[&](double value){ std::uint64_t bits=0; std::memcpy(&bits,&value,sizeof(bits)); mix(bits); };
    for(const auto& owned:world->geometryObjects()) {
        if(!owned) continue;
        const WorldGeometryObject& object=*owned;
        const double yaw=object.yaw*3.14159265358979323846/180.0;
        rpge::physics::GravitySourceAabb source;
        source.center=object.position;
        source.halfExtent=Vec3(std::max(0.01,std::abs(object.size.x)*0.5),
            std::max(0.01,std::abs(object.size.y)*0.5),
            std::max(0.01,std::abs(object.size.z)*0.5));
        source.massKg=object.type=="MovingLight"?0.0:object.massKg;
        source.orientation=Quat::fromAxisAngle(Vec3(0,1,0),yaw);
        if(object.type=="Sphere") source.shape=rpge::physics::GravitySourceShape::Sphere;
        else if(object.type=="Cylinder") source.shape=rpge::physics::GravitySourceShape::Cylinder;
        else if(object.type=="Cone") source.shape=rpge::physics::GravitySourceShape::Cone;
        sources.push_back(source);
        mix(static_cast<std::uint64_t>(std::hash<std::string>{}(object.name)));
        mixDouble(object.position.x);mixDouble(object.position.y);mixDouble(object.position.z);
        mixDouble(object.size.x);mixDouble(object.size.y);mixDouble(object.size.z);
        mixDouble(object.yaw);mixDouble(source.massKg);
    }
    for(const Portal& portal:portals.portals()) {
        mix(portal.stableId);mix(portal.linkedPortalId);
        mixDouble(portal.center.x);mixDouble(portal.center.y);mixDouble(portal.center.z);
        mixDouble(portal.halfWidth);mixDouble(portal.halfHeight);mixDouble(portal.uniformScale);
        const Quat q=portal.rotation();mixDouble(q.w);mixDouble(q.x);mixDouble(q.y);mixDouble(q.z);
    }
    mixDouble(physics.gravity.x);mixDouble(physics.gravity.y);mixDouble(physics.gravity.z);
    mix(world->revision());
    if(fingerprint==gravitySourceFingerprint_&&gravityFieldMesh_&&gravityFieldResult_) {
        physics.setGravityField(gravityFieldMesh_,gravityFieldResult_);return;
    }
    gravityFieldBuildConfig_.uniformGravity=physics.gravity;
    auto mesh=std::make_shared<rpge::physics::GravityFieldMesh>(
        rpge::physics::GravityFieldMeshBuilder::buildFromAabbs(sources,portals,gravityFieldBuildConfig_));
    if(mesh->nodes.empty()||mesh->tetrahedra.empty()) {
        gravityFieldMesh_.reset();gravityFieldResult_.reset();physics.clearGravityField();
        gravitySourceFingerprint_=fingerprint;return;
    }
    auto result=std::make_shared<rpge::physics::GravityFieldResult>(gravityFieldSolver_.solve(*mesh));
    if(!*result) {
        gravityFieldMesh_.reset();gravityFieldResult_.reset();physics.clearGravityField();
        gravitySourceFingerprint_=fingerprint;return;
    }
    gravityFieldMesh_=std::move(mesh);gravityFieldResult_=std::move(result);
    gravitySourceFingerprint_=fingerprint;
    physics.setGravityField(gravityFieldMesh_,gravityFieldResult_);
}

void Scene::update(double dt) {
    rebuildEditorSceneView();
    simulationTime_ += dt;
    updateGravityFieldFromWorld();
    const bool editorLaboratory =
        editorWorld_ && editorWorld_->name == "firstpersonenginelab";
    const bool showcaseEnabled =
        (map_ == TestMap::OpenLighting && !editorWorld_) || editorLaboratory;
    if (editorLaboratory) {
        editorPhysicsShowcase_.step(dt);
        updateFirstPersonLaboratory(dt);
    } else if (showcaseEnabled) {
        physicsShowcase_.step(dt);
    }

    const bool emitParticles =
        particlesEnabled_ && ((!previewOnly_ && !editorWorld_) || editorLaboratory);
    if (emitParticles)
        particlePendingDelta_ = std::min(particlePendingDelta_ + dt, 0.25);
    else
        particlePendingDelta_ = 0.0;
    if (editorLaboratory) {
        // Keep GPU particles inside the VFX room in the FirstPerson laboratory.
        particleEmitTemplate_.origin[0] = 50.0f;
        particleEmitTemplate_.origin[1] = 2.2f;
        particleEmitTemplate_.origin[2] = 1.5f;
    } else {
        particleEmitTemplate_.origin[0] =
            map_ == TestMap::OpenLighting ? 82.0f : 0.0f;
        particleEmitTemplate_.origin[1] = 0.2f;
        particleEmitTemplate_.origin[2] =
            map_ == TestMap::OpenLighting ? -1.0f : -2.5f;
    }
    particleEmitTemplate_.lifeSpeed[3] = static_cast<float>(simulationTime_);
    if (emitParticles)
        particleSpawnAccumulator_ += 36.0 * dt;
    else
        particleSpawnAccumulator_ = 0.0;

    if (!skinningPalette_.empty()) {
        previousSkinningPalette_ = skinningPalette_;
    }
    skinningPose_[0].t = Vec3(
        editorLaboratory ? 40.0 : map_ == TestMap::OpenLighting ? 82.0 : 2.1,
        0.0,
        editorLaboratory ? 0.0 : map_ == TestMap::OpenLighting ? -1.0 : -2.5);
    skinningPose_[1].r = Quat::fromAxisAngle(
        Vec3(0.0, 0.0, 1.0), std::sin(simulationTime_ * 1.2) * 0.35);
    if (!anim::buildSkinningPalette(
            skinningSkeleton_, skinningPose_, inverseBind_,
            skinningPalette_)) {
        throw std::runtime_error("Could not update the demo skinning palette.");
    }
    if (previousSkinningPalette_.empty()) {
        previousSkinningPalette_ = skinningPalette_;
    }

    for (MovingTestProp& prop : movingProps_) {
        if (prop.stableId == 0) prop.stableId = nextStablePropId_++;
        const double offset = std::sin(
            simulationTime_ * prop.motionFrequency + prop.motionPhase) *
            prop.motionAmplitude;
        const Vec3 nextCenter(
            prop.baseCenter.x + prop.motionAxis.x * offset,
            prop.baseCenter.y + prop.motionAxis.y * offset,
            prop.baseCenter.z + prop.motionAxis.z * offset);
        if (nextCenter.x != prop.center.x ||
            nextCenter.y != prop.center.y ||
            nextCenter.z != prop.center.z) {
            prop.center = nextCenter;
            ++prop.instanceRevision;
            if (prop.instanceRevision == 0) ++prop.instanceRevision;
            // Keep the compact render-state fingerprint synchronized with
            // engine-driven animation so snapshot publication does not bump
            // the same transform revision a second time.
            prop.renderStateFingerprint = renderPropFingerprint(prop);
            prop.hasRenderStateFingerprint = true;
        }
    }
    for (MovingTestLight& light : movingLights_) {
        if (light.stableId == 0) light.stableId = nextStableLightId_++;
        const double offset = std::sin(
            simulationTime_ * light.motionFrequency + light.motionPhase) *
            light.motionAmplitude;
        light.position = Vec3(
            light.basePosition.x + light.motionAxis.x * offset,
            light.basePosition.y + light.motionAxis.y * offset,
            light.basePosition.z + light.motionAxis.z * offset);
    }

    // Run chemistry for the dedicated lab both in editor preview and play;
    // ordinary preview worlds still do not advance gameplay chemistry.
    if (editorLaboratory) chem.step(dt);

    // Preview advances authored motion, physicsx, SPH and the lab reaction.
    if (previewOnly_) return;

    std::vector<RigidBody*> bodies = {&bodyA, &bodyB};
    physics.step(bodies, dt);
    if (!editorLaboratory) chem.step(dt);
    tffsel.update(bodies, dt);
    if (fixedUpdateHook_) fixedUpdateHook_(*this, dt);
}

void Scene::consumeGpuParticleFrameInput(
    particles::GpuEmitParams& emit,
    particles::GpuUpdateParams& update) {
    emit = particleEmitTemplate_;
    const double wholeParticles = std::floor(particleSpawnAccumulator_);
    emit.count = static_cast<std::uint32_t>(
        std::min(wholeParticles, 4096.0));
    particleSpawnAccumulator_ -= emit.count;
    update = particleUpdateTemplate_;
    update.dt = static_cast<float>(particlePendingDelta_);
    update.curl[2] = static_cast<float>(simulationTime_);
    particlePendingDelta_ = 0.0;
}

Portal Scene::mirrorSurface() const {
    // EditorWorld has its own geometry and does not participate in the
    // PortalRooms demo's mirror/reflection pass.
    if (map_ == TestMap::EditorWorld) {
        Portal absent;
        absent.halfWidth = 0.0;
        absent.halfHeight = 0.0;
        return absent;
    }

    for (const auto& object : portalWorld_.geometryObjects()) {
        if (object->type != "Mirror") continue;
        Portal mirror;
        mirror.center = object->position;
        mirror.yaw = object->yaw * lighting::kDegToRad;
        mirror.halfWidth = object->size.x * 0.5;
        mirror.halfHeight = object->size.y * 0.5;
        return mirror;
    }

    throw std::runtime_error("Portal-room world has no Mirror object.");
}

void Scene::processInput(GLFWwindow* window, double dt, const InputState* inputState) {
    if (inputHook_ && dt > 0.0) inputHook_(window, dt);
    const auto keyDown = [&](int key) { return inputState ? inputState->isKeyDown(key) : glfwGetKey(window, key) == GLFW_PRESS; };
    // Gameplay/debug toggles are intentionally controlled by the editor now.
    // This input path is limited to viewport navigation and camera look.

    constexpr double mouseSensitivity = 0.0025;
    cameraRotation_ = cameraApplyLook(
        cameraRotation_, cameraUp_,
        -pendingMouseDeltaX_ * mouseSensitivity,
        -pendingMouseDeltaY_ * mouseSensitivity);
    pendingMouseDeltaX_ = 0.0;
    pendingMouseDeltaY_ = 0.0;

    const double speed = 4.0 * std::min(std::max(dt, 0.0), 0.05);
    const Vec3 previousPosition = cameraPosition_;
    // Horizontal (pitch-free) movement basis derived from the quaternion.
    const Vec3 worldUp = cameraNormalize(cameraUp_);
    const Vec3 lookForward = cameraRotation_.forward();
    Vec3 flatForward = cameraNormalize(Vec3(
        lookForward.x - worldUp.x * cameraDot(lookForward, worldUp),
        lookForward.y - worldUp.y * cameraDot(lookForward, worldUp),
        lookForward.z - worldUp.z * cameraDot(lookForward, worldUp)));
    if (cameraDot(flatForward, flatForward) < 0.5) {
        flatForward = cameraRotation_.up();
    }
    const CameraFrame basis{
        flatForward, cameraNormalize(cameraCross(flatForward, worldUp)),
        worldUp};
    double forwardInput =
        (keyDown(GLFW_KEY_W) ? 1.0 : 0.0) -
        (keyDown(GLFW_KEY_S) ? 1.0 : 0.0);
    double rightInput =
        (keyDown(GLFW_KEY_D) ? 1.0 : 0.0) -
        (keyDown(GLFW_KEY_A) ? 1.0 : 0.0);
    double verticalInput =
        (keyDown(GLFW_KEY_SPACE) ? 1.0 : 0.0) -
        (keyDown(GLFW_KEY_LEFT_CONTROL) ? 1.0 : 0.0);

    const double inputLength = std::sqrt(
        forwardInput * forwardInput +
        rightInput * rightInput +
        verticalInput * verticalInput);
    if (inputLength > 1.0) {
        forwardInput /= inputLength;
        rightInput /= inputLength;
        verticalInput /= inputLength;
    }

    cameraPosition_.x +=
        (basis.forward.x * forwardInput + basis.right.x * rightInput +
         gravityConfig.up().x * verticalInput) * speed;
    cameraPosition_.y +=
        (basis.forward.y * forwardInput + basis.right.y * rightInput +
         gravityConfig.up().y * verticalInput) * speed;
    cameraPosition_.z +=
        (basis.forward.z * forwardInput + basis.right.z * rightInput +
         gravityConfig.up().z * verticalInput) * speed;

    if (map_ == TestMap::EditorWorld) {
        // The viewport owns navigation; preview worlds are never clamped to demo rooms.
        return;
    }
    if (map_ == TestMap::OpenLighting) {
        cameraPosition_ = mapmove::constrainOpenLighting(
            previousPosition, cameraPosition_);
        return;
    }

    Vec3 movedPosition;
    std::size_t entryIndex = 0;
    const bool teleported = portals.tryTeleport(
        previousPosition, cameraPosition_, movedPosition,
        cameraRotation_, cameraUp_, entryIndex);
    cameraPosition_ = movedPosition;

    if (!teleported) {
        cameraPosition_.y = std::max(0.2, std::min(2.8, cameraPosition_.y));
        const double xBoundaries[] = {
            5.0, 10.0, 15.0, 20.0, 25.0, 35.0, 45.0, 55.0,
            60.0, 100.0};
        for (double boundary : xBoundaries) {
            const double doorCenter =
                boundary == 10.0 || boundary == 15.0 || boundary == 35.0
                ? 2.0
                : (boundary == 20.0 || boundary == 25.0 ||
                   boundary == 45.0
                    ? -2.0
                    : 0.0);
            if (previousPosition.x < boundary && cameraPosition_.x >= boundary) {
                const bool openDoor = boundary > 5.0 && boundary < 110.0 &&
                    crossesDoorway(
                        previousPosition.x, cameraPosition_.x, boundary,
                        previousPosition.z, cameraPosition_.z,
                        previousPosition.y, cameraPosition_.y, 1.3,
                        doorCenter);
                if (!openDoor) cameraPosition_.x = boundary - 0.05;
            } else if (previousPosition.x > boundary &&
                       cameraPosition_.x <= boundary) {
                const bool openDoor = boundary > 5.0 && boundary < 110.0 &&
                    crossesDoorway(
                        previousPosition.x, cameraPosition_.x, boundary,
                        previousPosition.z, cameraPosition_.z,
                        previousPosition.y, cameraPosition_.y, 1.3,
                        doorCenter);
                if (!openDoor) cameraPosition_.x = boundary + 0.05;
            }
        }

        const bool previousInNorthRoute = previousPosition.z < -5.0;
        const bool previousInSouthRoute = previousPosition.z > 5.0;
        if (previousInNorthRoute) {
            cameraPosition_.x = clamp(cameraPosition_.x, 25.05, 34.95);
            if (cameraPosition_.z > -5.0 &&
                !crossesDoorway(
                    previousPosition.z, cameraPosition_.z, -5.0,
                    previousPosition.x, cameraPosition_.x,
                    previousPosition.y, cameraPosition_.y, 1.3, 30.0)) {
                cameraPosition_.z = -5.05;
            } else if (cameraPosition_.z > -5.0) {
                cameraPosition_.z = clamp(cameraPosition_.z, -4.95, 4.95);
            } else {
                cameraPosition_.z = clamp(cameraPosition_.z, -14.95, -5.05);
            }
        } else if (previousInSouthRoute) {
            cameraPosition_.x = clamp(cameraPosition_.x, 25.05, 34.95);
            if (cameraPosition_.z < 5.0 &&
                !crossesDoorway(
                    previousPosition.z, cameraPosition_.z, 5.0,
                    previousPosition.x, cameraPosition_.x,
                    previousPosition.y, cameraPosition_.y, 1.3, 30.0)) {
                cameraPosition_.z = 5.05;
            } else if (cameraPosition_.z < 5.0) {
                cameraPosition_.z = clamp(cameraPosition_.z, -4.95, 4.95);
            } else {
                cameraPosition_.z = clamp(cameraPosition_.z, 5.05, 14.95);
            }
        } else {
            const bool entersNorthRoute =
                previousPosition.z >= -5.0 && cameraPosition_.z < -5.0;
            const bool entersSouthRoute =
                previousPosition.z <= 5.0 && cameraPosition_.z > 5.0;
            const double middleX =
                (previousPosition.x + cameraPosition_.x) * 0.5;
            const bool atHub = middleX >= 25.0 && middleX <= 35.0;
            if (entersNorthRoute &&
                (!atHub ||
                 !crossesDoorway(
                     previousPosition.z, cameraPosition_.z, -5.0,
                     previousPosition.x, cameraPosition_.x,
                     previousPosition.y, cameraPosition_.y, 1.3, 30.0))) {
                cameraPosition_.z = -4.95;
            } else if (entersSouthRoute &&
                       (!atHub ||
                        !crossesDoorway(
                            previousPosition.z, cameraPosition_.z, 5.0,
                            previousPosition.x, cameraPosition_.x,
                            previousPosition.y, cameraPosition_.y, 1.3, 30.0))) {
                cameraPosition_.z = 4.95;
            } else if (!entersNorthRoute && !entersSouthRoute) {
                cameraPosition_.z = clamp(cameraPosition_.z, -4.95, 4.95);
            }
        }
        cameraPosition_.x = clamp(cameraPosition_.x, -4.95, 109.95);
    }
}

const char* Scene::zoneName() const {
    if (map_ == TestMap::EditorWorld) {
        if (!editorWorld_) return "EMPTY PREVIEW";
        if (editorWorld_->name != "firstpersonenginelab") return "EDITOR SCENE";
        if (cameraPosition_.x >= 25.0 && cameraPosition_.x < 35.0 &&
            cameraPosition_.z < -5.0) return "AUDIO INPUT";
        if (cameraPosition_.x >= 25.0 && cameraPosition_.x < 35.0 &&
            cameraPosition_.z > 5.0) return "ECS GAMEPLAY";
        if (cameraPosition_.x < 5.0) return "GEOMETRY RENDERING";
        if (cameraPosition_.x < 15.0) return "MATERIALS PBR";
        if (cameraPosition_.x < 25.0) return "LIGHTING TFFSEL";
        if (cameraPosition_.x < 35.0) return "PHYSICS COLLISION";
        if (cameraPosition_.x < 45.0) return "ANIMATION SKINNING";
        if (cameraPosition_.x < 55.0) return "PARTICLES VFX";
        if (cameraPosition_.x < 100.0) return "AI NAV PROCEDURAL";
        return "INTEGRATED SYSTEMS";
    }
    if (map_ == TestMap::OpenLighting) {
        if (editorEnvironment_) {
            return cameraPosition_.x >= 100.0 ? "DREAMCORE FOG" : "DREAMCORE";
        }
        return cameraPosition_.x >= 100.0
            ? "FOG CHAMBER"
            : "OPEN LIGHTING LAB";
    }
    if (cameraPosition_.z < -5.0 && cameraPosition_.x >= 25.0 &&
        cameraPosition_.x < 35.0) {
        return "NORTH ROUTE";
    }
    if (cameraPosition_.z > 5.0 && cameraPosition_.x >= 25.0 &&
        cameraPosition_.x < 35.0) {
        return "SOUTH ROUTE";
    }
    if (cameraPosition_.x < 5.0) return "PORTAL A";
    if (cameraPosition_.x < 15.0) return "PORTAL B";
    if (cameraPosition_.x < 25.0) return "TFF SHADOWS";
    if (cameraPosition_.x < 35.0) return "TEST HUB";
    if (cameraPosition_.x < 45.0) return "RED + BLUE MIX";
    if (cameraPosition_.x < 55.0) return "MOVING SHADOWS";
    return "PATH TRACING";
}

const char* Scene::debugViewName() const {
    switch (debugView_) {
    case RenderDebugView::Lit: return "LIT";
    case RenderDebugView::TffIndirect: return "TFF INDIRECT";
    case RenderDebugView::SelDirect: return "SEL DIRECT";
    case RenderDebugView::Normals: return "NORMALS";
    case RenderDebugView::Depth: return "DISTANCE LOG";
    case RenderDebugView::Material: return "MATERIAL INPUTS";
    case RenderDebugView::Albedo: return "ALBEDO";
    case RenderDebugView::Unlit: return "UNLIT";
    }
    return "LIT";
}

void Scene::setMap(TestMap map) {
    if (map_ == map) return;
    map_ = map;
    if (map_ == TestMap::EditorWorld && !editorWorld_) {
        movingProps_.clear();
        movingLights_.clear();
        editorEnvironment_ = nullptr;
    }
    cameraPosition_ = map_ == TestMap::OpenLighting
        ? Vec3(80.0, 1.6, 8.0)
        : map_ == TestMap::EditorWorld
            ? Vec3(0.0, 2.2, 8.0)
            : Vec3(0.0, 1.6, 3.0);
    cameraRotation_ = cameraOrientation(0.0, 0.0, cameraUp_);
    firstMouseSample_ = true;
    pendingMouseDeltaX_ = 0.0;
    pendingMouseDeltaY_ = 0.0;
}

void Scene::onScroll(double yOffset) {
    if (!cameraMouseLookEnabled_ || !std::isfinite(yOffset)) return;
    const Vec3 forward = cameraRotation_.forward();
    const double distance = std::clamp(yOffset, -10.0, 10.0) * 0.75;
    cameraPosition_ = Vec3(
        cameraPosition_.x + forward.x * distance,
        cameraPosition_.y + forward.y * distance,
        cameraPosition_.z + forward.z * distance);
}

void Scene::onMouseMove(double x, double y) {
    if (!cameraMouseLookEnabled_) return;
    if (firstMouseSample_) {
        lastMouseX_ = x;
        lastMouseY_ = y;
        firstMouseSample_ = false;
        return;
    }

    pendingMouseDeltaX_ += x - lastMouseX_;
    pendingMouseDeltaY_ += y - lastMouseY_;
    lastMouseX_ = x;
    lastMouseY_ = y;
}
