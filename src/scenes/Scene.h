#pragma once

#include "physics/RigidBody.h"
#include "physics/Material.h"
#include "physics/Collision.h"
#include "Systems/Chemistry.h"
#include "physics/PhysicsEngine.h"
#include "Systems/TFFSELSystem.h"
#include "Systems/PortalSystem.h"
#include "Systems/GravityConfig.h"
#include "Systems/CameraMath.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct GLFWwindow;

enum class TestMap : std::uint32_t {
    PortalRooms = 0,
    OpenLighting = 1
};

enum class RenderDebugView : std::uint32_t {
    Lit = 0,
    TffIndirect = 1,
    SelDirect = 2,
    Normals = 3,
    Depth = 4,
    Material = 5,
    Albedo = 6
};

struct MovingTestProp {
    Vec3 center;
    Vec3 size;
    std::array<float, 3> color;
    int room = 0;
    SurfaceMaterial surfaceMaterial;
};

struct MovingTestLight {
    Vec3 position;
    Vec3 color;
    double energy = 1.0;
    int room = 0;
};

class Scene {
public:
    RigidBody bodyA;
    RigidBody bodyB;

    Chemistry chem;
    PhysicsEngine physics;
    TFFSELSystem tffsel;
    PortalSystem portals;
    GravityConfig gravityConfig;

    Scene();
    void update(double dt);
    void processInput(GLFWwindow* window, double dt);
    void onMouseMove(double x, double y);
    void onScroll(double yOffset);
    void setMap(TestMap map);

    const Vec3& cameraPosition() const { return cameraPosition_; }
    double cameraYaw() const { return cameraYaw_; }
    double cameraPitch() const { return cameraPitch_; }
    const std::vector<MovingTestProp>& movingProps() const {
        return movingProps_;
    }
    const std::vector<MovingTestLight>& movingLights() const {
        return movingLights_;
    }
    const char* zoneName() const;
    bool helpVisible() const { return helpVisible_; }
    double exposure() const { return exposure_; }
    TestMap map() const { return map_; }
    RenderDebugView debugView() const { return debugView_; }
    const char* debugViewName() const;
    CameraFrame cameraFrame() const {
        return ::cameraFrame(cameraYaw_, cameraPitch_, cameraUp_);
    }

private:
    Vec3 cameraPosition_ = Vec3(0.0, 1.6, 3.0);
    double cameraYaw_ = 0.0;
    double cameraPitch_ = 0.0;
    double lastMouseX_ = 0.0;
    double lastMouseY_ = 0.0;
    bool firstMouseSample_ = true;
    double pendingMouseDeltaX_ = 0.0;
    double pendingMouseDeltaY_ = 0.0;
    double exposure_ = 1.0;
    Vec3 cameraUp_ = Vec3(0.0, 1.0, 0.0);
    double simulationTime_ = 0.0;
    bool helpVisible_ = false;
    bool helpKeyWasDown_ = false;
    bool mapOneKeyWasDown_ = false;
    bool mapTwoKeyWasDown_ = false;
    double scrollRemainder_ = 0.0;
    TestMap map_ = TestMap::PortalRooms;
    RenderDebugView debugView_ = RenderDebugView::Lit;
    std::vector<MovingTestProp> movingProps_;
    std::vector<MovingTestLight> movingLights_;
};
