#include "modules/streaming/Streaming.h"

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

int main() {
    testStreamer(); testCommitBudget(); testPrefab();
    std::cout << "StreamingTests OK\n";
}
