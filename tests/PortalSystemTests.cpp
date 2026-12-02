#include "Systems/PortalSystem.h"
#include "Systems/CameraMath.h"

#include <cassert>
#include <cmath>

namespace {
bool close(double a, double b) {
    return std::abs(a - b) < 1e-8;
}
}

int main() {
    PortalSystem portals;
    const Vec3 point(0.25, 1.7, -4.4);
    const Vec3 mapped = portals.mapPosition(point, 0);
    const Vec3 restored = portals.mapPosition(mapped, 1);
    assert(close(restored.x, point.x));
    assert(close(restored.y, point.y));
    assert(close(restored.z, point.z));

    const Vec3 nextPosition(0.0, 1.6, -5.1);
    Vec3 position;
    double yaw = 0.0;
    assert(portals.tryTeleport(
        Vec3(0.0, 1.6, -4.9), nextPosition, position, yaw));
    assert(close(position.x, 5.14));
    assert(close(position.y, 1.6));
    assert(close(position.z, 0.0));
    assert(close(yaw, -1.5707963267948966));
    const Vec3 mappedForward = portals.mapDirection(Vec3(0.0, 0.0, -1.0), 0);
    assert(close(mappedForward.x, 1.0));
    assert(close(mappedForward.z, 0.0));
    const CameraBasis exitView = cameraBasis(yaw);
    assert(close(exitView.forwardX, mappedForward.x));
    assert(close(exitView.forwardZ, mappedForward.z));
    const Vec3 reverseForward = portals.mapDirection(Vec3(-1.0, 0.0, 0.0), 1);
    assert(close(reverseForward.x, 0.0));
    assert(close(reverseForward.z, 1.0));
    const double reverseYaw = portals.mapYaw(1.5707963267948966, 1);
    const CameraBasis reverseExitView = cameraBasis(reverseYaw);
    assert(close(reverseExitView.forwardX, reverseForward.x));
    assert(close(reverseExitView.forwardZ, reverseForward.z));

    Vec3 spatialPosition;
    Vec3 spatialForward(0.0, 0.0, -1.0);
    Vec3 spatialUp(0.0, 1.0, 0.0);
    std::size_t entryIndex = 99;
    assert(portals.tryTeleport(
        Vec3(0.0, 1.6, -4.9), nextPosition, spatialPosition,
        spatialForward, spatialUp, entryIndex));
    assert(entryIndex == 0);
    assert(close(spatialPosition.x, 5.14));
    assert(close(spatialForward.x, 1.0));
    assert(close(spatialForward.z, 0.0));
    assert(close(spatialUp.y, 1.0));

    Vec3 reversePosition;
    Vec3 reverseSpatialForward(-1.0, 0.0, 0.0);
    Vec3 reverseSpatialUp(0.0, 1.0, 0.0);
    std::size_t reverseEntry = 99;
    assert(portals.tryTeleport(
        Vec3(5.1, 1.6, 0.0), Vec3(4.9, 1.6, 0.0), reversePosition,
        reverseSpatialForward, reverseSpatialUp, reverseEntry));
    assert(reverseEntry == 1);
    assert(close(reversePosition.z, -4.86));
    assert(close(reverseSpatialForward.z, 1.0));
    assert(close(reverseSpatialUp.y, 1.0));

    const Vec3 outsideNext(1.2, 1.6, -5.1);
    Vec3 outsidePosition;
    double outsideYaw = 0.0;
    assert(!portals.tryTeleport(
        Vec3(1.2, 1.6, -4.9), outsideNext, outsidePosition, outsideYaw));
    assert(close(outsidePosition.x, outsideNext.x));
    assert(close(outsidePosition.z, outsideNext.z));
    assert(close(outsideYaw, 0.0));

    const Vec3 backSideNext(0.0, 1.6, -4.9);
    Vec3 backSidePosition;
    double backSideYaw = 0.0;
    assert(!portals.tryTeleport(
        Vec3(0.0, 1.6, -5.1), backSideNext, backSidePosition, backSideYaw));
    assert(close(backSidePosition.z, backSideNext.z));

    // Quaternion orientation mapping must agree with the direction mapping.
    const Quat entryView = cameraOrientation(0.3, 0.2, Vec3(0.0, 1.0, 0.0));
    const Quat mappedView = portals.mapRotation(entryView, 0);
    const Vec3 expectedForward = portals.mapDirection(entryView.forward(), 0);
    assert(close(mappedView.forward().x, expectedForward.x));
    assert(close(mappedView.forward().y, expectedForward.y));
    assert(close(mappedView.forward().z, expectedForward.z));
    // Going through and back is the identity.
    const Quat roundTrip = portals.mapRotation(mappedView, 1);
    assert(Quat::angleBetween(roundTrip, entryView) < 1e-9);
    // Quaternion teleport overload.
    Quat teleportRotation = entryView;
    Vec3 teleportPosition, teleportUp(0.0, 1.0, 0.0);
    std::size_t teleportEntry = 99;
    assert(portals.tryTeleport(
        Vec3(0.0, 1.6, -4.9), Vec3(0.0, 1.6, -5.1), teleportPosition,
        teleportRotation, teleportUp, teleportEntry));
    assert(teleportEntry == 0);
    assert(Quat::angleBetween(teleportRotation, mappedView) < 1e-9);
}
