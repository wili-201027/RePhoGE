#pragma once
// Agente de navegación: sigue un camino del NavMesh y se separa de otros
// agentes (RVO-lite: repulsión + sesgo lateral "por la derecha" para romper
// simetrías en cruces frontales). Nunca sale del área caminable de la malla.
#include "modules/navigation/NavMesh.h"

#include <vector>

namespace nav {

struct AgentParams {
    float radius = 0.3f;
    float maxSpeed = 3.0f;
    float acceleration = 14.0f;
    float reachDistance = 0.2f;
    float separationRadius = 1.0f;
    float separationWeight = 1.5f;
};

class NavAgent {
public:
    Vec position;
    Vec velocity;
    AgentParams params;

    void setPath(const std::vector<Vec>& path) {
        path_ = path;
        cursor_ = path_.size() > 1 ? 1 : path_.size();
    }
    bool hasArrived() const { return cursor_ >= path_.size(); }
    const std::vector<Vec>& path() const { return path_; }

private:
    friend class NavCrowd;
    std::vector<Vec> path_;
    std::size_t cursor_ = 0;
};

class NavCrowd {
public:
    void add(NavAgent* agent) { agents_.push_back(agent); desired_.resize(agents_.size()); }
    void remove(NavAgent* agent);
    // O(n^2) con descarte por radio: pensado para decenas de agentes.
    void update(float dt, const NavMesh& mesh);

private:
    std::vector<NavAgent*> agents_;
    std::vector<Vec> desired_;  // scratch
};

}  // namespace nav
