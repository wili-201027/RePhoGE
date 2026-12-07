#include "scenes/Scene.h"
#include "Systems/CameraMath.h"
#include "scenes/MapMovement.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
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
}

Scene::Scene() {
    gravityConfig.load(TFFSEL_GRAVITY_CONFIG);
    cameraUp_ = gravityConfig.up();
    cameraRotation_ = cameraOrientation(0.0, 0.0, cameraUp_);
    buildEnvironments();
    physics.gravity = gravityConfig.acceleration();
    movingProps_ = {
        // Keep the translucent test cube above room B's y=0 floor plane.
        {Vec3(8.2, 0.73, -2.0), Vec3(1.2, 1.4, 1.2), {0.18f, 0.56f, 0.72f}, 1, SurfaceMaterial{0.8f, 0.0f, 1.0f, 0.035f, 0.62f, 0.55f, true}},
        {Vec3(30.0, 0.8, 0.0), Vec3(1.0, 1.6, 1.0), {0.78f, 0.55f, 0.16f}, 3, SurfaceMaterial{1.0f, 0.0f, 1.0f}},
        {Vec3(40.0, 0.8, 0.0), Vec3(1.0, 1.6, 1.0), {0.62f, 0.62f, 0.66f}, 4},
        {Vec3(50.0, 0.7, 0.0), Vec3(1.2, 1.4, 1.2), {0.34f, 0.58f, 0.82f}, 5, SurfaceMaterial{0.0f, 1.0f, 1.0f}}
    };
    movingLights_ = {
        {Vec3(30.0, 2.5, 0.0), Vec3(0.55, 0.75, 1.0), 2.8, 3},
        {Vec3(50.0, 2.5, 0.0), Vec3(1.0, 0.72, 0.36), 2.8, 5}
    };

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
    using namespace lighting;
    // Portal rooms: deliberately NO sky light. Ambient is zero there; the rooms
    // are lit only by their own lights.

    // Open lighting lab (room 8) + fog chamber (room 9).
    SunLight* sun = labEnvironment_.create<SunLight>("Sun");
    sun->room = 8;
    sun->position = Vec3(80.0, 0.0, 0.0);
    sun->intensity = 2.4;
    sun->color = Vec3(1.0, 0.93, 0.82);
    sun->setAzimuthElevation(40.0, 42.0);

    auto sky = std::make_unique<SkyDomeLight>();
    sky->name = "Sky";
    sky->intensity = 0.6;
    labEnvironment_.setSkyLight(std::move(sky), 1u << 8);  // only the open lab sees the sky
    labEnvironment_.syncSkyWithSun();

    PointLight* beacon = labEnvironment_.create<PointLight>("LabBeacon");
    beacon->room = 8;
    beacon->role = 2;
    beacon->position = Vec3(82.0, 2.0, -1.0);
    beacon->color = Vec3(0.08, 0.72, 1.0);
    beacon->intensity = 4.5;
    beacon->radius = 18.0;
    beacon->sourceRadius = 0.22;

    PointLight* lamp = labEnvironment_.create<PointLight>("ChamberLamp");
    lamp->room = 9;
    lamp->role = 2;
    lamp->position = Vec3(105.0, 2.35, 0.0);
    lamp->color = Vec3(0.10, 0.72, 1.0);
    lamp->intensity = 3.2;
    lamp->radius = 14.0;
    lamp->sourceRadius = 0.75;

    SpotLight* spot = labEnvironment_.create<SpotLight>("ChamberSpot");
    spot->room = 9;
    spot->position = Vec3(105.0, 2.9, 0.0);
    spot->rotation = Quat::lookRotation(Vec3(0.0, -1.0, 0.0), Vec3(1.0, 0.0, 0.0));
    spot->color = Vec3(1.0, 0.86, 0.62);
    spot->intensity = 9.0;
    spot->radius = 16.0;
    spot->innerAngleDeg = 16.0;
    spot->outerAngleDeg = 30.0;

    chamberSweep_ = labEnvironment_.create<SpotLight>("ChamberSweep");
    chamberSweep_->room = 9;
    chamberSweep_->position = Vec3(109.4, 2.6, 0.0);
    chamberSweepBase_ = Quat::lookRotation(Vec3(-1.0, -0.22, 0.0), Vec3(0.0, 1.0, 0.0));
    chamberSweep_->rotation = chamberSweepBase_;
    chamberSweep_->color = Vec3(0.88, 0.95, 1.0);
    chamberSweep_->intensity = 7.0;
    chamberSweep_->radius = 18.0;
    chamberSweep_->innerAngleDeg = 7.0;
    chamberSweep_->outerAngleDeg = 15.0;

    FogVolume chamber = FogVolume::preset(FogDensityType::Exponential, 9);
    chamber.name = "ChamberFog";
    chamberFog_ = labEnvironment_.addFog(chamber);

    FogVolume mist = FogVolume::preset(FogDensityType::Layer, 8);
    mist.name = "LabMist";
    mist.baseHeight = 0.3;
    mist.thickness = 0.9;
    mist.density = 0.09;
    mist.albedo = Vec3(0.85, 0.88, 0.95);
    labEnvironment_.addFog(mist);
}

void Scene::cycleChamberFog() {
    if (!chamberFog_) return;
    using lighting::FogDensityType;
    static const FogDensityType order[] = {
        FogDensityType::Exponential, FogDensityType::ExponentialSquared,
        FogDensityType::Linear, FogDensityType::Height, FogDensityType::Layer,
        FogDensityType::None};
    std::size_t index = 0;
    for (std::size_t i = 0; i < 6; ++i) if (order[i] == chamberFog_->type) index = i;
    lighting::FogVolume next = lighting::FogVolume::preset(order[(index + 1) % 6], chamberFog_->room);
    next.name = chamberFog_->name;
    next.albedo = chamberFog_->albedo;
    next.anisotropy = chamberFog_->anisotropy;
    next.absorption = chamberFog_->absorption;
    next.enabled = true;
    *chamberFog_ = next;
    labEnvironment_.markDirty();
}

void Scene::update(double dt) {
    simulationTime_ += dt;
    particlePendingDelta_ = std::min(particlePendingDelta_ + dt, 0.25);
    particleEmitTemplate_.origin[0] =
        map_ == TestMap::OpenLighting ? 82.0f : 0.0f;
    particleEmitTemplate_.origin[2] =
        map_ == TestMap::OpenLighting ? -1.0f : -2.5f;
    particleEmitTemplate_.lifeSpeed[3] = static_cast<float>(simulationTime_);
    if (particlesEnabled_) particleSpawnAccumulator_ += 36.0 * dt;

    if (!skinningPalette_.empty()) {
        previousSkinningPalette_ = skinningPalette_;
    }
    skinningPose_[0].t = Vec3(
        map_ == TestMap::OpenLighting ? 82.0 : 2.1,
        0.0,
        map_ == TestMap::OpenLighting ? -1.0 : -2.5);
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

    if (chamberSweep_) {
        // Sweep the spot with a quaternion yaw about the world up axis.
        chamberSweep_->rotation = (Quat::fromAxisAngle(
            Vec3(0.0, 1.0, 0.0), std::sin(simulationTime_ * 0.6) * 0.9) *
            chamberSweepBase_).normalized();
    }
    movingProps_[0].center.z = -2.0 + std::sin(simulationTime_ * 0.8) * 1.3;
    movingProps_[1].center.z = std::sin(simulationTime_ * 0.65) * 2.2;
    movingProps_[2].center.z = std::sin(simulationTime_ * 0.9) * 2.0;
    movingProps_[3].center.z = std::sin(simulationTime_ * 0.55) * 2.3;
    movingLights_[0].position.z = std::sin(simulationTime_ * 0.45) * 2.4;
    movingLights_[1].position.z = std::sin(simulationTime_ * 0.7 + 1.0) * 2.2;

    std::vector<RigidBody*> bodies = {&bodyA, &bodyB};
    physics.step(bodies, dt);
    chem.step(dt);
    tffsel.update(bodies, dt);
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

void Scene::processInput(GLFWwindow* window, double dt) {
    const bool helpKeyDown = glfwGetKey(window, GLFW_KEY_F1) == GLFW_PRESS;
    if (helpKeyDown && !helpKeyWasDown_) {
        helpVisible_ = !helpVisible_;
    }
    helpKeyWasDown_ = helpKeyDown;
    const bool mapOneKeyDown = glfwGetKey(window, GLFW_KEY_1) == GLFW_PRESS;
    if (mapOneKeyDown && !mapOneKeyWasDown_) {
        setMap(TestMap::PortalRooms);
    }
    mapOneKeyWasDown_ = mapOneKeyDown;
    const bool particlesKeyDown = glfwGetKey(window, GLFW_KEY_P) == GLFW_PRESS;
    if (particlesKeyDown && !particlesKeyWasDown_) {
        particlesEnabled_ = !particlesEnabled_;
    }
    particlesKeyWasDown_ = particlesKeyDown;
    const bool mapTwoKeyDown = glfwGetKey(window, GLFW_KEY_2) == GLFW_PRESS;
    if (mapTwoKeyDown && !mapTwoKeyWasDown_) {
        setMap(TestMap::OpenLighting);
    }
    mapTwoKeyWasDown_ = mapTwoKeyDown;
    const bool fogKeyDown = glfwGetKey(window, GLFW_KEY_F) == GLFW_PRESS;
    if (fogKeyDown && !fogKeyWasDown_) {
        cycleChamberFog();
    }
    fogKeyWasDown_ = fogKeyDown;
    const double exposureStep = std::min(std::max(dt, 0.0), 0.05) * 0.75;
    if (glfwGetKey(window, GLFW_KEY_LEFT_BRACKET) == GLFW_PRESS) {
        exposure_ = std::max(0.1, exposure_ - exposureStep);
    }
    if (glfwGetKey(window, GLFW_KEY_RIGHT_BRACKET) == GLFW_PRESS) {
        exposure_ = std::min(4.0, exposure_ + exposureStep);
    }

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
        (glfwGetKey(window, GLFW_KEY_W) == GLFW_PRESS ? 1.0 : 0.0) -
        (glfwGetKey(window, GLFW_KEY_S) == GLFW_PRESS ? 1.0 : 0.0);
    double rightInput =
        (glfwGetKey(window, GLFW_KEY_D) == GLFW_PRESS ? 1.0 : 0.0) -
        (glfwGetKey(window, GLFW_KEY_A) == GLFW_PRESS ? 1.0 : 0.0);
    double verticalInput =
        (glfwGetKey(window, GLFW_KEY_SPACE) == GLFW_PRESS ? 1.0 : 0.0) -
        (glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ? 1.0 : 0.0);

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

    if (map_ == TestMap::OpenLighting) {
        cameraPosition_ = mapmove::constrainOpenLighting(
            previousPosition, cameraPosition_);
        return;
    }

    Vec3 movedPosition;
    CameraFrame orientation = cameraFrame();
    std::size_t entryIndex = 0;
    const bool teleported = portals.tryTeleport(
        previousPosition, cameraPosition_, movedPosition,
        cameraRotation_, cameraUp_, entryIndex);
    cameraPosition_ = movedPosition;

    if (!teleported) {
        cameraPosition_.y = std::max(0.2, std::min(2.8, cameraPosition_.y));
        const double xBoundaries[] = {
            5.0, 10.0, 15.0, 20.0, 25.0, 35.0, 45.0, 55.0};
        for (double boundary : xBoundaries) {
            const double doorCenter =
                boundary == 10.0 || boundary == 15.0 || boundary == 35.0
                ? 2.0
                : (boundary == 20.0 || boundary == 25.0 ||
                   boundary == 45.0
                    ? -2.0
                    : 0.0);
            if (previousPosition.x < boundary && cameraPosition_.x >= boundary) {
                const bool openDoor = boundary > 5.0 && boundary < 55.0 &&
                    crossesDoorway(
                        previousPosition.x, cameraPosition_.x, boundary,
                        previousPosition.z, cameraPosition_.z,
                        previousPosition.y, cameraPosition_.y, 1.3,
                        doorCenter);
                if (!openDoor) cameraPosition_.x = boundary - 0.05;
            } else if (previousPosition.x > boundary &&
                       cameraPosition_.x <= boundary) {
                const bool openDoor = boundary > 5.0 && boundary < 55.0 &&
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
        cameraPosition_.x = clamp(cameraPosition_.x, -4.95, 54.95);
    }
}

const char* Scene::zoneName() const {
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
    }
    return "LIT";
}

void Scene::setMap(TestMap map) {
    if (map_ == map) return;
    map_ = map;
    cameraPosition_ = map_ == TestMap::OpenLighting
        ? Vec3(80.0, 1.6, 8.0)
        : Vec3(0.0, 1.6, 3.0);
    cameraRotation_ = cameraOrientation(0.0, 0.0, cameraUp_);
    firstMouseSample_ = true;
    pendingMouseDeltaX_ = 0.0;
    pendingMouseDeltaY_ = 0.0;
}

void Scene::onScroll(double yOffset) {
    if (!cameraMouseLookEnabled_) return;
    scrollRemainder_ += yOffset;
    constexpr int viewCount = 7;
    int current = static_cast<int>(debugView_);
    while (scrollRemainder_ >= 1.0) {
        current = (current + 1) % viewCount;
        scrollRemainder_ -= 1.0;
    }
    while (scrollRemainder_ <= -1.0) {
        current = (current + viewCount - 1) % viewCount;
        scrollRemainder_ += 1.0;
    }
    debugView_ = static_cast<RenderDebugView>(current);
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
