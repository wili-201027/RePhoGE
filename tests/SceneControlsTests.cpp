#include "scenes/Scene.h"

#include <cassert>
#include <cstring>

int main() {
    Scene scene;
    assert(scene.map() == TestMap::PortalRooms);
    assert(std::strcmp(scene.zoneName(), "PORTAL A") == 0);

    scene.setMap(TestMap::OpenLighting);
    assert(scene.map() == TestMap::OpenLighting);
    assert(std::strcmp(scene.zoneName(), "OPEN LIGHTING LAB") == 0);
    assert(scene.cameraPosition().x == 80.0);

    scene.setMap(TestMap::PortalRooms);
    assert(scene.map() == TestMap::PortalRooms);
    assert(scene.cameraPosition().x == 0.0);

    scene.onScroll(0.5);
    assert(scene.debugView() == RenderDebugView::Lit);
    scene.onScroll(0.5);
    assert(scene.debugView() == RenderDebugView::TffIndirect);
    scene.onScroll(1.0);
    assert(scene.debugView() == RenderDebugView::SelDirect);
    scene.onScroll(-1.0);
    assert(scene.debugView() == RenderDebugView::TffIndirect);

    scene.onScroll(6.0);
    assert(scene.debugView() == RenderDebugView::Albedo);
    scene.onScroll(1.0);
    assert(scene.debugView() == RenderDebugView::Lit);
    scene.onScroll(4.0);
    assert(scene.debugView() == RenderDebugView::Depth);
    assert(std::strcmp(scene.debugViewName(), "DISTANCE LOG") == 0);
}
