#include "modules/navigation/NavAgent.h"
#include "modules/navigation/NavMesh.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>

using namespace nav;

namespace {
// Suelo plano visible desde arriba (normal +Y).
void quadUp(std::vector<Triangle>& t, float x0, float z0, float x1, float z1, float y) {
    t.push_back({{x0, y, z0}, {x0, y, z1}, {x1, y, z0}});
    t.push_back({{x1, y, z0}, {x0, y, z1}, {x1, y, z1}});
}
void box(std::vector<Triangle>& t, float x0, float y0, float z0, float x1, float y1, float z1) {
    const Vec p[8] = {{x0,y0,z0},{x1,y0,z0},{x1,y0,z1},{x0,y0,z1},{x0,y1,z0},{x1,y1,z0},{x1,y1,z1},{x0,y1,z1}};
    const int f[12][3] = {{0,1,2},{0,2,3},{4,6,5},{4,7,6},{0,4,5},{0,5,1},{1,5,6},{1,6,2},{2,6,7},{2,7,3},{3,7,4},{3,4,0}};
    for (const auto& q : f) t.push_back({p[q[0]], p[q[1]], p[q[2]]});
}
float pathLength(const std::vector<Vec>& p) {
    float l = 0;
    for (size_t i = 1; i < p.size(); ++i)
        l += std::sqrt((p[i].x - p[i-1].x) * (p[i].x - p[i-1].x) + (p[i].z - p[i-1].z) * (p[i].z - p[i-1].z));
    return l;
}
bool pathWalkable(const NavMesh& m, const std::vector<Vec>& p) {
    for (size_t i = 1; i < p.size(); ++i) {
        const int steps = 40;
        for (int s = 0; s <= steps; ++s) {
            const float t = static_cast<float>(s) / steps;
            if (!m.isWalkable(p[i-1].x + (p[i].x - p[i-1].x) * t, p[i-1].z + (p[i].z - p[i-1].z) * t, p[i].y))
                return false;
        }
    }
    return true;
}
}  // namespace

int main() {
    Params prm;  // 0.25 / 1.8 / 0.4 / 45° / 0.4

    // --- Suelo abierto: un único polígono, camino recto -------------------
    {
        std::vector<Triangle> t;
        quadUp(t, 0, 0, 20, 20, 0);
        NavMesh m;
        assert(m.build(t.data(), t.size(), prm));
        assert(m.polygonCount() == 1);
        std::vector<Vec> path;
        assert(m.findPath({2, 0, 2}, {18, 0, 18}, path));
        assert(path.size() == 2);
    }

    // --- Muro con hueco: el camino lo rodea y es caminable -------------------
    std::vector<Triangle> world;
    quadUp(world, 0, 0, 20, 20, 0);
    box(world, 9.5f, 0, 0, 10.5f, 3, 16);  // muro con hueco en z in [16,20]
    NavMesh mesh;
    assert(mesh.build(world.data(), world.size(), prm));
    assert(mesh.polygonCount() > 1);                              // hay fusión en polígonos...
    assert(mesh.polygonCount() < mesh.walkableCellCount() / 10);  // ...y es mucho menor que las celdas
    assert(!mesh.isWalkable(10.0f, 8.0f, 0.0f));                  // dentro del muro
    assert(!mesh.isWalkable(9.3f, 8.0f, 0.0f));                   // erosión: pegado al muro
    assert(mesh.isWalkable(8.0f, 8.0f, 0.0f));

    std::vector<Vec> path;
    assert(mesh.findPath({2, 0, 2}, {18, 0, 2}, path));
    const float len = pathLength(path);
    assert(len > 30.0f && len < 40.0f);       // ~33.9 rodeando la esquina (recto serían 16)
    assert(path.size() >= 3 && path.size() <= 6);  // string-pulling: pocas esquinas
    assert(pathWalkable(mesh, path));
    for (size_t i = 1; i < path.size(); ++i) {  // nunca cruza el muro
        for (int s = 0; s <= 50; ++s) {
            const float tt = s / 50.0f;
            const float x = path[i-1].x + (path[i].x - path[i-1].x) * tt;
            const float z = path[i-1].z + (path[i].z - path[i-1].z) * tt;
            assert(!(x > 9.5f && x < 10.5f && z < 16.0f));
        }
    }

    // --- Carving reversible: tapar el hueco corta la ruta ----------------------
    const int plug = mesh.addBoxObstacle({9, 0, 15.5f}, {11, 2, 20});
    assert(plug >= 0);
    assert(!mesh.findPath({2, 0, 2}, {18, 0, 2}, path));
    assert(mesh.removeObstacle(plug));
    assert(mesh.findPath({2, 0, 2}, {18, 0, 2}, path));
    const int circle = mesh.addCircleObstacle(5.0f, 2.0f, 1.0f);  // obstáculo en medio del camino recto
    assert(mesh.findPath({2, 0, 2}, {8, 0, 2}, path));
    assert(pathLength(path) > 6.0f + 0.3f);  // rodea el círculo
    assert(mesh.removeObstacle(circle));
    assert(mesh.findPath({2, 0, 2}, {8, 0, 2}, path));
    assert(std::abs(pathLength(path) - 6.0f) < 0.01f);

    // --- Escalón: <= maxStep se sube, un salto de 1 m no ----------------------
    {
        std::vector<Triangle> t;
        quadUp(t, 0, 0, 10, 6, 0);
        quadUp(t, 10, 0, 20, 6, 0.3f);
        NavMesh m;
        assert(m.build(t.data(), t.size(), prm));
        assert(m.findPath({2, 0, 3}, {18, 0.3f, 3}, path));
        std::vector<Triangle> t2;
        quadUp(t2, 0, 0, 10, 6, 0);
        quadUp(t2, 10, 0, 20, 6, 1.0f);
        NavMesh m2;
        assert(m2.build(t2.data(), t2.size(), prm));
        assert(!m2.findPath({2, 0, 3}, {18, 1.0f, 3}, path));
    }

    // --- Pendiente: rampa suave sí, pared a 70° no ------------------------------
    {
        std::vector<Triangle> t;  // rampa de 20° (z de 0 a 10, y de 0 a 3.64)
        t.push_back({{0, 0, 0}, {0, 3.64f, 10}, {6, 0, 0}});
        t.push_back({{6, 0, 0}, {0, 3.64f, 10}, {6, 3.64f, 10}});
        NavMesh m;
        assert(m.build(t.data(), t.size(), prm));
        assert(m.findPath({3, 0, 1}, {3, 3.4f, 9}, path));
        std::vector<Triangle> steep;  // 70°: y de 0 a 27.5 en 10 m
        steep.push_back({{0, 0, 0}, {0, 27.5f, 10}, {6, 0, 0}});
        steep.push_back({{6, 0, 0}, {0, 27.5f, 10}, {6, 27.5f, 10}});
        NavMesh m2;
        assert(!m2.build(steep.data(), steep.size(), prm));  // nada caminable
    }

    // --- Multi-capa: un puente a 3 m deja pasar por debajo (holgura 1.8) -------
    {
        std::vector<Triangle> t;
        quadUp(t, 0, 0, 20, 10, 0);
        quadUp(t, 5, 0, 15, 10, 3.0f);
        NavMesh m;
        assert(m.build(t.data(), t.size(), prm));
        assert(m.findPath({2, 0, 5}, {18, 0, 5}, path));      // por debajo del puente
        assert(std::abs(pathLength(path) - 16.0f) < 0.05f);
        assert(m.isWalkable(10, 5, 3.0f) && m.isWalkable(10, 5, 0.0f));
        assert(!m.findPath({10, 3.0f, 5}, {10, 0, 5}, path)); // capas no conectadas
        // Puente bajo (1 m): el suelo de debajo deja de ser caminable.
        std::vector<Triangle> low;
        quadUp(low, 0, 0, 20, 10, 0);
        quadUp(low, 5, 0, 15, 10, 1.0f);
        NavMesh m2;
        assert(m2.build(low.data(), low.size(), prm));
        assert(!m2.isWalkable(10, 5, 0.0f));
    }

    // --- Agentes: se cruzan sin atravesar el muro ni solaparse del todo ---------
    {
        NavCrowd crowd;
        NavAgent a, b;
        a.position = {2, 0, 18}; b.position = {18, 0, 18};
        std::vector<Vec> pa, pb;
        assert(mesh.findPath(a.position, b.position, pa));
        assert(mesh.findPath(b.position, a.position, pb));
        a.setPath(pa); b.setPath(pb);
        crowd.add(&a); crowd.add(&b);
        float minDist = 1e9f;
        for (int i = 0; i < 1500 && !(a.hasArrived() && b.hasArrived()); ++i) {
            crowd.update(1.0f / 60.0f, mesh);
            const float dx = a.position.x - b.position.x, dz = a.position.z - b.position.z;
            minDist = std::min(minDist, std::sqrt(dx * dx + dz * dz));
            for (const NavAgent* ag : {&a, &b})
                assert(mesh.isWalkable(ag->position.x, ag->position.z, 0.0f));  // nunca fuera de la malla
        }
        assert(a.hasArrived() && b.hasArrived());
        assert(minDist > 0.3f);
        assert(std::abs(a.position.x - 18.0f) < 0.6f && std::abs(b.position.x - 2.0f) < 0.6f);
    }

    // --- Agente empujado contra el muro: se desliza y no lo atraviesa ----------
    {
        NavCrowd crowd;
        NavAgent a;
        a.position = {8.0f, 0, 8.0f};
        a.setPath({{8, 0, 8}, {12, 0, 8}});  // ruta directa a través del muro (sin planificar)
        crowd.add(&a);
        for (int i = 0; i < 600; ++i) {
            crowd.update(1.0f / 60.0f, mesh);
            assert(!(a.position.x > 9.3f && a.position.z < 16.0f));
        }
    }

    std::cout << "NavigationTests OK\n";
    return 0;
}
