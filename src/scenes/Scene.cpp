#include "scenes/Scene.h"
#include "Systems/CameraMath.h"
#include "scenes/MapMovement.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <GLFW/glfw3.h>

namespace {
using mapmove::crossesDoorway;
using mapmove::clampValue;
double clamp(double v, double lo, double hi) { return clampValue(v, lo, hi); }

Vec3 axisVector(const std::string& axis) {
    if (axis == "X") return Vec3(1.0, 0.0, 0.0);
    if (axis == "Y") return Vec3(0.0, 1.0, 0.0);
    if (axis == "Z") return Vec3(0.0, 0.0, 1.0);
    return Vec3();
}

std::filesystem::path projectContentDirectory() {
#ifdef REPHOGE_PROJECT_CONTENT_DIR
    return std::filesystem::path(REPHOGE_PROJECT_CONTENT_DIR);
#else
    return std::filesystem::current_path() / "Project" / "Content";
#endif
}
}

Scene::Scene() {
    gravityConfig.load(TFFSEL_GRAVITY_CONFIG);
    cameraUp_ = gravityConfig.up();
    cameraRotation_ = cameraOrientation(0.0, 0.0, cameraUp_);
    buildEnvironments();
    physics.gravity = gravityConfig.acceleration();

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
                movingLights_.push_back(light);
            }
        }
    };
    collectWorldObjects(portalWorld_);
    collectWorldObjects(lightingWorld_);

    chamberFog_ = lightingWorld_.environment.fogForRoom(9);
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

void Scene::update(double dt) {
    simulationTime_ += dt;
    for (MovingTestProp& prop : movingProps_) {
        const double offset = std::sin(
            simulationTime_ * prop.motionFrequency + prop.motionPhase) *
            prop.motionAmplitude;
        prop.center = Vec3(
            prop.baseCenter.x + prop.motionAxis.x * offset,
            prop.baseCenter.y + prop.motionAxis.y * offset,
            prop.baseCenter.z + prop.motionAxis.z * offset);
    }
    for (MovingTestLight& light : movingLights_) {
        const double offset = std::sin(
            simulationTime_ * light.motionFrequency + light.motionPhase) *
            light.motionAmplitude;
        light.position = Vec3(
            light.basePosition.x + light.motionAxis.x * offset,
            light.basePosition.y + light.motionAxis.y * offset,
            light.basePosition.z + light.motionAxis.z * offset);
    }

    std::vector<RigidBody*> bodies = {&bodyA, &bodyB};
    physics.step(bodies, dt);
    chem.step(dt);
    tffsel.update(bodies, dt);
}

Portal Scene::mirrorSurface() const {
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
