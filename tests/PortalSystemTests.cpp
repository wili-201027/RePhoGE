#include "Systems/PortalSystem.h"
#include "Systems/CameraMath.h"

#include <cassert>
#include <cmath>
#include <stdexcept>

namespace {
bool close(double a, double b) { return std::abs(a - b) < 1e-8; }
bool closeVec(const Vec3& a, const Vec3& b) {
    return close(a.x,b.x) && close(a.y,b.y) && close(a.z,b.z);
}
}

int main() {
    PortalSystem portals;
    assert(portals.count() == 2);
    assert(portals.portal(0).stableId == 1);
    assert(portals.portal(1).stableId == 2);
    const Vec3 point(0.25, 1.7, -4.4);
    const Vec3 mapped = portals.mapPosition(point, 0);
    const Vec3 restored = portals.mapPosition(mapped, 1);
    assert(closeVec(restored, point));

    const Vec3 nextPosition(0.0, 1.6, -5.1);
    Vec3 position;
    double yaw = 0.0;
    assert(portals.tryTeleport(Vec3(0.0,1.6,-4.9),nextPosition,position,yaw));
    assert(close(position.x,5.14));
    assert(close(position.y,1.6));
    assert(close(position.z,0.0));
    assert(close(yaw,-1.5707963267948966));
    const Vec3 mappedForward = portals.mapDirection(Vec3(0.0,0.0,-1.0),0);
    assert(close(mappedForward.x,1.0) && close(mappedForward.z,0.0));
    const CameraBasis exitView = cameraBasis(yaw);
    assert(close(exitView.forwardX,mappedForward.x));
    assert(close(exitView.forwardZ,mappedForward.z));

    Vec3 spatialPosition;
    Vec3 spatialForward(0.0,0.0,-1.0), spatialUp(0.0,1.0,0.0);
    std::size_t entryIndex = 99;
    assert(portals.tryTeleport(Vec3(0.0,1.6,-4.9),nextPosition,spatialPosition,
        spatialForward,spatialUp,entryIndex));
    assert(entryIndex == 0 && close(spatialPosition.x,5.14));
    assert(close(spatialForward.x,1.0) && close(spatialForward.z,0.0));
    assert(close(spatialUp.y,1.0));

    const Vec3 outsideNext(1.2,1.6,-5.1);
    Vec3 outsidePosition;
    double outsideYaw = 0.0;
    assert(!portals.tryTeleport(Vec3(1.2,1.6,-4.9),outsideNext,
        outsidePosition,outsideYaw));
    assert(closeVec(outsidePosition,outsideNext));
    assert(!portals.tryTeleport(Vec3(0.0,1.6,-5.1),Vec3(0.0,1.6,-4.9),
        outsidePosition,outsideYaw));

    const Quat entryView = cameraOrientation(0.3,0.2,Vec3(0.0,1.0,0.0));
    const Quat mappedView = portals.mapRotation(entryView,0);
    const Vec3 expectedForward = portals.mapDirection(entryView.forward(),0);
    assert(closeVec(mappedView.forward(),expectedForward));
    const Quat roundTrip = portals.mapRotation(mappedView,1);
    assert(Quat::angleBetween(roundTrip,entryView) < 1e-9);
    Quat teleportRotation = entryView;
    Vec3 teleportPosition, teleportUp(0.0,1.0,0.0);
    std::size_t teleportEntry = 99;
    assert(portals.tryTeleport(Vec3(0.0,1.6,-4.9),Vec3(0.0,1.6,-5.1),
        teleportPosition,teleportRotation,teleportUp,teleportEntry));
    assert(teleportEntry == 0);
    assert(Quat::angleBetween(teleportRotation,mappedView) < 1e-9);

    // Additional portal pairs are stored by stable ID rather than array slot.
    Portal c;
    c.center = Vec3(20.0,0.0,0.0);
    c.yaw = 0.0;
    PortalId cId = portals.addPortal(c);
    Portal d;
    d.center = Vec3(30.0,0.0,0.0);
    d.yaw = 0.5;
    PortalId dId = portals.addPortal(d);
    assert(cId != dId && portals.count() == 4);
    assert(portals.linkPortals(cId,dId));
    const Vec3 cPoint(20.25,0.1,0.3);
    const Vec3 dPoint = portals.mapPositionById(cPoint,cId);
    assert(closeVec(portals.mapPositionById(dPoint,dId),cPoint));
    assert(portals.findPortal(cId) && portals.indexOf(dId) != PortalSystem::InvalidIndex);
    assert(!portals.linkPortals(cId,cId));

    // Uniform portal scale is symmetric and round-trips exactly.
    assert(portals.setPortalScale(cId,2.0));
    assert(portals.setPortalScale(dId,1.0));
    const Vec3 scaled = portals.mapPositionById(Vec3(20.5,0.0,0.0),cId);
    assert(closeVec(portals.mapPositionById(scaled,dId),Vec3(20.5,0.0,0.0)));
    // A one metre offset at a 2:1 exit ratio becomes two metres, not
    // one-half metre or one-quarter metre.
    assert(close(qmath::length(qmath::sub(scaled,portals.portal(portals.indexOf(dId)).center)),0.25));
    const Vec3 scaledVelocity = portals.mapVelocity(Vec3(2.0,0.0,0.0),portals.indexOf(cId));
    assert(close(qmath::length(scaledVelocity),1.0));

    // Elliptical aperture rejects points outside its implicit conic.
    Portal ellipse;
    ellipse.apertureShape = PortalApertureShape::Ellipse;
    ellipse.halfWidth = 2.0;
    ellipse.halfHeight = 1.0;
    ellipse.center = Vec3(50.0,0.0,0.0);
    Portal ellipseExit;
    ellipseExit.center = Vec3(60.0,0.0,0.0);
    const PortalId ellipseId = portals.addPortal(ellipse);
    const PortalId ellipseExitId = portals.addPortal(ellipseExit);
    assert(portals.linkPortals(ellipseId,ellipseExitId));
    Vec3 ellipsePosition;
    double ellipseYaw = 0.0;
    assert(!portals.tryTeleport(Vec3(52.1,0.0,0.1),Vec3(52.1,0.0,-0.1),
        ellipsePosition,ellipseYaw));

    // A concave polygon is also supported as a planar aperture.
    Portal polygon;
    polygon.apertureShape = PortalApertureShape::Polygon;
    polygon.center = Vec3(70.0,0.0,0.0);
    polygon.apertureVertices = {
        Vec3(-1.0,-1.0,0.0), Vec3(1.0,-1.0,0.0),
        Vec3(0.0,0.0,0.0), Vec3(1.0,1.0,0.0),
        Vec3(-1.0,1.0,0.0)};
    Portal polygonExit;
    polygonExit.center = Vec3(80.0,0.0,0.0);
    const PortalId polygonId = portals.addPortal(polygon);
    const PortalId polygonExitId = portals.addPortal(polygonExit);
    assert(portals.linkPortals(polygonId,polygonExitId));
    assert(portals.tryTeleport(Vec3(70.0,0.5,0.1),Vec3(70.0,0.5,-0.1),
        ellipsePosition,ellipseYaw));

    // Triangle-mesh apertures support custom/faceted curved boundaries.
    Portal mesh;
    mesh.apertureShape = PortalApertureShape::TriangleMesh;
    mesh.center = Vec3(90.0,0.0,0.0);
    mesh.apertureVertices = {
        Vec3(-1.0,-1.0,0.0), Vec3(1.0,-1.0,0.2),
        Vec3(0.0,1.0,0.1)};
    mesh.apertureIndices = {0,1,2};
    Portal meshExit;
    meshExit.center = Vec3(100.0,0.0,0.0);
    const PortalId meshId = portals.addPortal(mesh);
    const PortalId meshExitId = portals.addPortal(meshExit);
    assert(portals.linkPortals(meshId,meshExitId));
    assert(portals.tryTeleport(Vec3(90.0,0.0,0.5),Vec3(90.0,0.0,-0.5),
        ellipsePosition,ellipseYaw));

    assert(portals.removePortal(meshId));
    assert(!portals.findPortal(meshId));
    assert(!portals.tryTeleport(Vec3(90.0,0.0,0.5),Vec3(90.0,0.0,-0.5),
        ellipsePosition,ellipseYaw));

    bool outOfRange = false;
    try { (void)portals.portal(999); } catch (const std::out_of_range&) { outOfRange = true; }
    assert(outOfRange);
}
