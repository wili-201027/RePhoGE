#include "modules/streaming/Streaming.h"
#include "modules/navigation/NavAgent.h"
#include "modules/navigation/NavMesh.h"
#include "Systems/PortalSystem.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <atomic>
#include <cassert>
#include <chrono>
#include <iostream>
#include <set>
#include <thread>

using namespace streaming;
using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point a) { return std::chrono::duration<double, std::milli>(Clock::now() - a).count(); }

static void testStreamer() {
    LevelStreamer st(2);
    st.loadRadius = 60.0; st.unloadRadius = 90.0; st.maxInFlight = 3;
    std::set<int> loaded;
    std::atomic<int> loadCalls{0};
    st.setCallbacks(
        [&](int id) { ++loadCalls; std::this_thread::sleep_for(std::chrono::milliseconds(25)); return std::make_shared<int>(id); },
        [&](int id, std::shared_ptr<void> p) { assert(*static_cast<int*>(p.get()) == id); loaded.insert(id); },
        [&](int id) { loaded.erase(id); });
    for (int i = 0; i < 10; ++i) st.addChunk(i, Vec3(i * 20.0, 0, 0));   // 0,20,...,180

    // update() nunca se bloquea aunque cada carga tarde 25 ms.
    double worst = 0.0;
    const auto t0 = Clock::now();
    while (ms(t0) < 2000 && !(loaded.count(0) && loaded.count(1) && loaded.count(2) && loaded.count(3))) {
        const auto a = Clock::now();
        st.update(Vec3(0, 0, 0));
        worst = std::max(worst, ms(a));
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    assert(worst < 15.0);
    assert(loaded.count(0) && loaded.count(3));          // hasta 60 m
    assert(!loaded.count(4));                            // 80 m: fuera del radio de carga

    // Histéresis: a 80 m (entre 60 y 90) un chunk cargado NO se descarga.
    st.update(Vec3(0, 0, 0));
    assert(loaded.count(3));
    st.update(Vec3(-35, 0, 0));    // chunk 3 (x=60) a 95 m > 90: se descarga
    assert(!loaded.count(3));
    assert(st.state(3) == ChunkState::Unloaded);
    assert(st.state(2) == ChunkState::Loaded);           // 75 m: dentro de la histéresis

    // Cancelación: salir del radio mientras carga descarta el resultado.
    LevelStreamer st2(1);
    st2.loadRadius = 10.0; st2.unloadRadius = 20.0;
    std::atomic<bool> committed{false};
    st2.setCallbacks([](int) { std::this_thread::sleep_for(std::chrono::milliseconds(60)); return std::shared_ptr<void>(std::make_shared<int>(1)); },
                     [&](int, std::shared_ptr<void>) { committed = true; }, nullptr);
    st2.addChunk(0, Vec3(0, 0, 0));
    st2.update(Vec3(0, 0, 0));
    assert(st2.state(0) == ChunkState::Loading);
    st2.update(Vec3(500, 0, 0));          // se aleja: cancela
    assert(st2.waitIdle(2.0));
    st2.update(Vec3(500, 0, 0));
    assert(!committed && st2.state(0) == ChunkState::Unloaded);
}

static void testCommitBudget() {
    LevelStreamer st(4);
    st.loadRadius = 100; st.unloadRadius = 120; st.maxInFlight = 8;
    int commits = 0;
    st.setCallbacks([](int id) { return std::make_shared<int>(id); },
                    [&](int, std::shared_ptr<void>) { ++commits; std::this_thread::sleep_for(std::chrono::milliseconds(5)); }, nullptr);
    for (int i = 0; i < 6; ++i) st.addChunk(i, Vec3(i, 0, 0));
    st.update(Vec3(0, 0, 0));
    assert(st.waitIdle(2.0));
    const int n = st.update(Vec3(0, 0, 0), 6.0);     // cada commit cuesta 5 ms, presupuesto 6 ms
    assert(n >= 1 && n <= 2);
    int total = n;
    for (int i = 0; i < 10; ++i) total += st.update(Vec3(0, 0, 0), 6.0);
    assert(total == 6 && commits == 6);              // el resto llega en los frames siguientes
}

static void testPrefab() {
    Prefab p;
    p.name = "StreetLamp";
    p.objects.push_back({"PointLight", "Bulb", {{"intensity", "7.5"}, {"position", "0 4 0"}, {"color", "1 0.9 0.6"}}});
    p.objects.push_back({"FogVolume", "Haze", {{"room", "3"}}});
    Prefab q; std::string err;
    assert(Prefab::parse(p.serialize(), q, err));
    assert(q.name == "StreetLamp" && q.objects.size() == 2 && q.objects[0].properties.size() == 3);

    World world;
    auto made = q.instantiate(world, "LampA", {{"Bulb.intensity", "12"}, {"Bulb.position", "5 4 5"}});
    assert(made.size() == 2 && made[0] == "LampA_Bulb");
    bool found = false;
    for (auto& prop : world.objectProperties("LampA_Bulb"))
        if (prop.name == "intensity") { found = true; assert(std::stod(prop.get()) == 12.0); }   // override aplicado
    assert(found);
    auto second = q.instantiate(world, "LampA");            // colisión: sufijo numérico
    assert(second.size() == 2 && second[0] != made[0]);
    assert(world.objects().size() == 4);

    // Fallo => rollback completo
    Prefab broken = q;
    broken.objects.push_back({"PointLight", "Bad", {{"noSuchProperty", "1"}}});
    const size_t before = world.objects().size();
    assert(broken.instantiate(world, "LampB").empty());
    assert(world.objects().size() == before);
    Prefab unknown; unknown.objects.push_back({"Banana", "X", {}});
    assert(unknown.instantiate(world, "C").empty());
    Prefab bad;
    assert(!Prefab::parse("nonsense", bad, err));
}

static void testNavigationStreamerIntegration() {
    auto quadRoom = [](std::vector<nav::Triangle>& triangles,
                       float x0, float z0, float x1, float z1) {
        triangles.push_back({{x0, 0, z0}, {x0, 0, z1}, {x1, 0, z0}});
        triangles.push_back({{x1, 0, z0}, {x0, 0, z1}, {x1, 0, z1}});
    };

    // Dos salas separadas, enlazadas por el par de portales existente.
    std::vector<nav::Triangle> roomATriangles;
    quadRoom(roomATriangles, -5.0f, -10.0f, 5.0f, -4.0f);
    nav::NavMesh roomA;
    assert(roomA.build(roomATriangles.data(), roomATriangles.size(), nav::Params()));

    std::vector<nav::Triangle> roomBTriangles;
    quadRoom(roomBTriangles, 5.0f, -5.0f, 15.0f, 5.0f);
    nav::NavMesh roomB;
    assert(roomB.build(roomBTriangles.data(), roomBTriangles.size(), nav::Params()));

    nav::NavCrowd crowdRoomA;
    nav::NavCrowd crowdRoomB;
    nav::NavAgent agentToPortal;
    nav::NavAgent agentRoomB1;
    nav::NavAgent agentRoomB2;

    agentToPortal.position = {-3.0f, 0.0f, -8.0f};
    agentRoomB1.position = {12.0f, 0.0f, 2.0f};
    agentRoomB2.position = {8.0f, 0.0f, -2.0f};

    std::vector<nav::Vec> path;
    assert(roomA.findPath(agentToPortal.position, {0.0f, 0.0f, -5.1f}, path));
    agentToPortal.setPath(path);
    crowdRoomA.add(&agentToPortal);

    assert(roomB.findPath(agentRoomB1.position, {7.0f, 0.0f, 2.0f}, path));
    agentRoomB1.setPath(path);
    assert(roomB.findPath(agentRoomB2.position, {12.0f, 0.0f, -2.0f}, path));
    agentRoomB2.setPath(path);
    crowdRoomB.add(&agentRoomB1);
    crowdRoomB.add(&agentRoomB2);

    LevelStreamer streamer(2);
    streamer.loadRadius = 10.0;
    streamer.unloadRadius = 12.0;
    streamer.maxInFlight = 4;
    std::set<int> loaded;
    std::atomic<int> loadCalls{0};
    streamer.setCallbacks(
        [&](int id) {
            ++loadCalls;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return std::make_shared<int>(id);
        },
        [&](int id, std::shared_ptr<void> payload) {
            assert(*static_cast<int*>(payload.get()) == id);
            loaded.insert(id);
        },
        [&](int id) { loaded.erase(id); });

    streamer.addChunk(0, Vec3(0.0, 0.0, -7.0));   // Centro de Sala A
    streamer.addChunk(1, Vec3(1.0, 0.0, -5.0));   // Portal / transición
    streamer.addChunk(2, Vec3(10.0, 0.0, 0.0));   // Sala B

    auto updateStreamingForAgents = [&]() {
        const Vec3 midpoint(
            (agentToPortal.position.x + agentRoomB1.position.x + agentRoomB2.position.x) / 3.0,
            (agentToPortal.position.y + agentRoomB1.position.y + agentRoomB2.position.y) / 3.0,
            (agentToPortal.position.z + agentRoomB1.position.z + agentRoomB2.position.z) / 3.0);
        streamer.update(midpoint);
    };

    updateStreamingForAgents();
    assert(streamer.waitIdle(2.0));
    for (int frame = 0; frame < 100 &&
         !(loaded.count(0) && loaded.count(2)); ++frame) {
        updateStreamingForAgents();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    assert(loaded.count(0) && loaded.count(2));
    const bool roomALoadedInitially = loaded.count(0) != 0;
    const bool roomBLoadedInitially = loaded.count(2) != 0;

    PortalSystem portals;
    int portalCrossings = 0;
    for (int frame = 0; frame < 1500; ++frame) {
        crowdRoomA.update(1.0f / 60.0f, roomA);
        if (agentToPortal.position.z <= -4.95f &&
            std::abs(agentToPortal.position.x) <= 1.0f &&
            portalCrossings == 0) {
            const Vec3 previous(agentToPortal.position.x, 1.5, -4.94);
            const Vec3 next(agentToPortal.position.x, 1.5, -5.06);
            Vec3 mapped;
            double yaw = 0.0;
            assert(portals.tryTeleport(previous, next, mapped, yaw));
            const nav::Vec mappedNavPosition = {
                static_cast<float>(mapped.x),
                static_cast<float>(mapped.y),
                static_cast<float>(mapped.z)};
            nav::Vec projectedNavPosition;
            assert(roomB.project(mappedNavPosition, projectedNavPosition));
            agentToPortal.position = projectedNavPosition;
            crowdRoomA.remove(&agentToPortal);
            assert(roomB.findPath(agentToPortal.position,
                                  {12.0f, 0.0f, 0.0f}, path));
            agentToPortal.setPath(path);
            crowdRoomB.add(&agentToPortal);
            ++portalCrossings;
        }
        crowdRoomB.update(1.0f / 60.0f, roomB);

        updateStreamingForAgents();
        if ((frame + 1) % 20 == 0)
            streamer.waitIdle(0.05);

        if (portalCrossings == 1 &&
            agentToPortal.hasArrived() &&
            agentRoomB1.hasArrived() &&
            agentRoomB2.hasArrived())
            break;
    }

    assert(portalCrossings == 1);
    assert(agentToPortal.hasArrived());
    assert(agentRoomB1.hasArrived());
    assert(agentRoomB2.hasArrived());
    assert(std::abs(agentToPortal.position.x - 12.0f) < 0.6f);
    assert(std::abs(agentRoomB1.position.x - 7.0f) < 0.6f);
    assert(std::abs(agentRoomB2.position.x - 12.0f) < 0.6f);

    assert(roomALoadedInitially && roomBLoadedInitially);
    assert(streamer.waitIdle(2.0));
    updateStreamingForAgents();
    assert(streamer.waitIdle(2.0));
    updateStreamingForAgents();

    assert(streamer.state(0) == ChunkState::Unloaded);
    assert(streamer.state(2) == ChunkState::Loaded);
    assert(loadCalls.load() >= 3);
}

int main() {
    testStreamer(); testCommitBudget(); testPrefab(); testNavigationStreamerIntegration();
    std::cout << "StreamingTests OK\n";
}
