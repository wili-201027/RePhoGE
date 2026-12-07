#pragma once
// Level streaming asíncrono + Prefabs.
//
// LevelStreamer: el mundo se divide en chunks. La carga pesada (disco, parseo)
// corre en hilos de trabajo; el hilo principal solo hace el "commit" barato
// con un presupuesto de milisegundos por frame, así nunca se bloquea.
// Histéresis: se carga a loadRadius y se descarga a unloadRadius > loadRadius.
//
// Prefab: plantilla de entidad compuesta (varios objetos del World con sus
// propiedades) instanciable con nombre único y overrides, y serializable a texto.
#include "physics/Vec3.h"
#include "world/world.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace streaming {

enum class ChunkState { Unloaded, Loading, Ready, Loaded };

class LevelStreamer {
public:
    using ChunkId = int;
    using LoadFn = std::function<std::shared_ptr<void>(ChunkId)>;           // hilo de trabajo
    using LoadedFn = std::function<void(ChunkId, std::shared_ptr<void>)>;   // hilo principal
    using UnloadedFn = std::function<void(ChunkId)>;                        // hilo principal

    explicit LevelStreamer(int workerThreads = 2);
    ~LevelStreamer();
    LevelStreamer(const LevelStreamer&) = delete;
    LevelStreamer& operator=(const LevelStreamer&) = delete;

    double loadRadius = 100.0;
    double unloadRadius = 130.0;   // debe ser >= loadRadius
    int maxInFlight = 4;           // cargas simultáneas

    void setCallbacks(LoadFn load, LoadedFn onLoaded, UnloadedFn onUnloaded);
    void addChunk(ChunkId id, const Vec3& center);
    // Llamar cada frame desde el hilo principal. Devuelve los commits realizados.
    int update(const Vec3& focus, double commitBudgetMs = 2.0);
    ChunkState state(ChunkId id) const;
    int countIn(ChunkState s) const;
    // Espera (con timeout) a que no haya cargas pendientes; útil en tests/cargas iniciales.
    bool waitIdle(double timeoutSeconds);

private:
    struct Chunk {
        Vec3 center;
        ChunkState state = ChunkState::Unloaded;
        std::shared_ptr<void> payload;
        std::uint64_t ticket = 0;     // invalida resultados de cargas canceladas
    };
    struct Job { ChunkId id; std::uint64_t ticket; };

    void workerLoop();

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable idleCv_;
    std::map<ChunkId, Chunk> chunks_;
    std::deque<Job> queue_;
    std::vector<std::thread> workers_;
    bool stop_ = false;
    int inFlight_ = 0;
    std::uint64_t nextTicket_ = 1;
    LoadFn load_;
    LoadedFn onLoaded_;
    UnloadedFn onUnloaded_;
};

// --------------------------------- Prefabs ----------------------------------
struct PrefabObject {
    std::string className;   // "PointLight", "SpotLight", "FogVolume"...
    std::string name;        // nombre local dentro del prefab
    std::vector<std::pair<std::string, std::string>> properties;   // texto, como en el .world
};

class Prefab {
public:
    std::string name = "Prefab";
    std::vector<PrefabObject> objects;

    std::string serialize() const;
    static bool parse(const std::string& text, Prefab& out, std::string& error);

    // Crea los objetos como "<instancia>_<local>" (con sufijo numérico si hay colisión).
    // overrides: "<local>.<propiedad>" -> valor. Si algo falla se revierte todo y devuelve {}.
    std::vector<std::string> instantiate(
        World& world, const std::string& instanceName,
        const std::map<std::string, std::string>& overrides = {}) const;
};

}  // namespace streaming
