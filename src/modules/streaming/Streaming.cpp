#include "modules/streaming/Streaming.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <sstream>

namespace streaming {
using Clock = std::chrono::steady_clock;

LevelStreamer::LevelStreamer(int workerThreads) {
    for (int i = 0; i < std::max(1, workerThreads); ++i)
        workers_.emplace_back([this] { workerLoop(); });
}

LevelStreamer::~LevelStreamer() {
    { std::lock_guard<std::mutex> lock(mutex_); stop_ = true; }
    cv_.notify_all();
    for (auto& t : workers_) t.join();
}

void LevelStreamer::setCallbacks(LoadFn l, LoadedFn a, UnloadedFn b) {
    std::lock_guard<std::mutex> lock(mutex_);
    load_ = std::move(l); onLoaded_ = std::move(a); onUnloaded_ = std::move(b);
}

void LevelStreamer::addChunk(ChunkId id, const Vec3& center) {
    std::lock_guard<std::mutex> lock(mutex_);
    chunks_[id].center = center;
}

void LevelStreamer::workerLoop() {
    for (;;) {
        Job job{};
        LoadFn fn;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
            if (stop_) return;
            job = queue_.front(); queue_.pop_front();
            fn = load_;
        }
        std::shared_ptr<void> payload;
        if (fn) payload = fn(job.id);   // trabajo pesado SIN el mutex tomado
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = chunks_.find(job.id);
            if (it != chunks_.end() && it->second.ticket == job.ticket && it->second.state == ChunkState::Loading) {
                it->second.payload = std::move(payload);
                it->second.state = ChunkState::Ready;   // espera al commit del hilo principal
            }
            --inFlight_;
        }
        idleCv_.notify_all();
    }
}

int LevelStreamer::update(const Vec3& focus, double budgetMs) {
    struct Wish { double dist; ChunkId id; };
    std::vector<Wish> toLoad;
    std::vector<ChunkId> toUnload;
    std::vector<std::pair<double, ChunkId>> ready;
    LoadedFn onLoaded; UnloadedFn onUnloaded;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        onLoaded = onLoaded_; onUnloaded = onUnloaded_;
        for (auto& kv : chunks_) {
            Chunk& c = kv.second;
            const double d = qmath::length(qmath::sub(c.center, focus));
            switch (c.state) {
            case ChunkState::Unloaded:
                if (d <= loadRadius) toLoad.push_back({d, kv.first});
                break;
            case ChunkState::Loading:
                if (d > unloadRadius) { c.state = ChunkState::Unloaded; ++c.ticket; }   // cancela: el resultado se descarta
                break;
            case ChunkState::Ready:
                if (d > unloadRadius) { c.state = ChunkState::Unloaded; c.payload.reset(); ++c.ticket; }
                else ready.push_back({d, kv.first});
                break;
            case ChunkState::Loaded:
                if (d > unloadRadius) { toUnload.push_back(kv.first); }
                break;
            }
        }
        // Encola las más cercanas primero, respetando maxInFlight.
        std::sort(toLoad.begin(), toLoad.end(), [](const Wish& a, const Wish& b) { return a.dist < b.dist; });
        bool queued = false;
        for (const Wish& w : toLoad) {
            if (inFlight_ >= maxInFlight) break;
            Chunk& c = chunks_[w.id];
            c.state = ChunkState::Loading; c.ticket = nextTicket_++;
            queue_.push_back({w.id, c.ticket});
            ++inFlight_; queued = true;
        }
        if (queued) cv_.notify_all();
        for (ChunkId id : toUnload) chunks_[id].state = ChunkState::Unloaded;
    }
    for (ChunkId id : toUnload) {
        if (onUnloaded) onUnloaded(id);
        std::lock_guard<std::mutex> lock(mutex_);
        chunks_[id].payload.reset();
    }
    // Commit con presupuesto de tiempo, los más cercanos primero.
    std::sort(ready.begin(), ready.end());
    const auto start = Clock::now();
    int committed = 0;
    for (const auto& r : ready) {
        if (committed > 0 &&
            std::chrono::duration<double, std::milli>(Clock::now() - start).count() >= budgetMs) break;
        std::shared_ptr<void> payload;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            Chunk& c = chunks_[r.second];
            if (c.state != ChunkState::Ready) continue;
            c.state = ChunkState::Loaded;
            payload = c.payload;
        }
        if (onLoaded) onLoaded(r.second, std::move(payload));
        ++committed;
    }
    return committed;
}

ChunkState LevelStreamer::state(ChunkId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = chunks_.find(id);
    return it == chunks_.end() ? ChunkState::Unloaded : it->second.state;
}

int LevelStreamer::countIn(ChunkState s) const {
    std::lock_guard<std::mutex> lock(mutex_);
    int n = 0;
    for (const auto& kv : chunks_) n += kv.second.state == s;
    return n;
}

bool LevelStreamer::waitIdle(double timeoutSeconds) {
    std::unique_lock<std::mutex> lock(mutex_);
    return idleCv_.wait_for(lock, std::chrono::duration<double>(timeoutSeconds),
                            [this] { return inFlight_ == 0 && queue_.empty(); });
}

// --------------------------------- Prefabs ----------------------------------
std::string Prefab::serialize() const {
    std::ostringstream os;
    os << "RePhoGE-Prefab 1\nname=" << name << "\n";
    for (const PrefabObject& o : objects) {
        os << "\n[" << o.className << "]\nname=" << o.name << "\n";
        for (const auto& kv : o.properties) os << kv.first << "=" << kv.second << "\n";
    }
    return os.str();
}

bool Prefab::parse(const std::string& text, Prefab& out, std::string& error) {
    out = Prefab();
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line.rfind("RePhoGE-Prefab", 0) != 0) { error = "missing header"; return false; }
    PrefabObject* current = nullptr;
    int lineNo = 1;
    while (std::getline(in, line)) {
        ++lineNo;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']') {
            out.objects.push_back({line.substr(1, line.size() - 2), "", {}});
            current = &out.objects.back();
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) { error = "line " + std::to_string(lineNo) + ": expected key=value"; return false; }
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (!current) { if (key == "name") out.name = value; continue; }
        if (key == "name") current->name = value;
        else current->properties.push_back({key, value});
    }
    for (const PrefabObject& o : out.objects)
        if (o.name.empty()) { error = "object of class " + o.className + " has no name"; return false; }
    return true;
}

std::vector<std::string> Prefab::instantiate(World& world, const std::string& instance,
                                             const std::map<std::string, std::string>& overrides) const {
    std::vector<std::string> created;
    auto rollback = [&]() { for (const auto& n : created) world.removeObject(n); created.clear(); };
    for (const PrefabObject& o : objects) {
        const auto classes = World::creatableClasses();
        if (std::find(classes.begin(), classes.end(), o.className) == classes.end()) { rollback(); return {}; }
        std::string unique = instance + "_" + o.name;
        for (int i = 2; !world.addObject(o.className, unique); ++i) {   // colisión de nombre: sufijo numérico
            if (i > 10000) { rollback(); return {}; }
            unique = instance + "_" + o.name + std::to_string(i);
        }
        created.push_back(unique);
        std::map<std::string, std::string> values(o.properties.begin(), o.properties.end());
        for (const auto& ov : overrides) {
            const size_t dot = ov.first.find('.');
            if (dot != std::string::npos && ov.first.substr(0, dot) == o.name) values[ov.first.substr(dot + 1)] = ov.second;
        }
        for (const auto& kv : values) {
            if (kv.first == "name") continue;
            if (!world.setObjectProperty(unique, kv.first, kv.second)) { rollback(); return {}; }
        }
    }
    return created;
}

}  // namespace streaming
