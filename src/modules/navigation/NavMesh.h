#pragma once
// ============================================================================
// NavMesh: malla de navegación generada automáticamente desde una sopa de
// triángulos (estilo Recast simplificado, un único "tile").
//
//  1. Rasterizado por celdas (multi-capa): los triángulos con pendiente
//     <= maxSlopeDeg y normal hacia arriba (cross(b-a, c-a).y > 0, es decir
//     CCW visto desde arriba) son superficie caminable; el resto son obstáculos
//     (se muestrean densamente para no dejar huecos en paredes verticales).
//  2. Holgura vertical: una superficie solo es válida si no hay otra
//     superficie/obstáculo entre (y+maxStep, y+agentHeight].
//  3. Erosión por radio del agente (distancia BFS al borde, en celdas).
//  4. Fusión greedy de celdas planas en polígonos rectangulares con
//     adyacencia (los bordes compartidos son los "portales" del funnel).
//  5. A* sobre polígonos + string-pulling (funnel) -> camino con esquinas.
//  6. Obstáculos dinámicos con "carving" reversible (re-fusión de polígonos
//     sin volver a rasterizar).
//
// findPath() usa buffers internos reutilizados (sin asignaciones tras el
// calentamiento) => NO es thread-safe sobre la misma instancia.
// ============================================================================
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nav {

struct Vec {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

struct Triangle {
    Vec a, b, c;
};

struct Params {
    float cellSize = 0.25f;
    float agentHeight = 1.8f;
    float agentRadius = 0.4f;
    float maxSlopeDeg = 45.0f;
    float maxStep = 0.4f;
};

class NavMesh {
public:
    struct Poly {
        int cx0 = 0, cz0 = 0, cx1 = 0, cz1 = 0;  // celdas [cx0,cx1) x [cz0,cz1)
        float y = 0.0f;
        Vec center;
        std::uint32_t edgeBegin = 0, edgeEnd = 0;
    };
    struct Edge {
        std::uint32_t to = 0;
        float ax = 0, az = 0, bx = 0, bz = 0;  // extremos del borde compartido
        float y = 0;
    };

    bool build(const Triangle* triangles, std::size_t count, const Params& params);
    bool built() const { return width_ > 0; }
    const Params& params() const { return params_; }

    // Camino start->end (incluye ambos extremos, ya ajustados a la malla).
    bool findPath(const Vec& start, const Vec& end, std::vector<Vec>& outPath) const;
    // Punto de la malla más cercano a p (y polígono). false si no hay ninguno cerca.
    bool project(const Vec& p, Vec& snapped, int* polygon = nullptr) const;
    // ¿Hay suelo caminable en (x,z) a una altura cercana a refY?
    bool isWalkable(float x, float z, float refY, float* outY = nullptr) const;

    // Obstáculos dinámicos. Devuelven un id (>=0) para removeObstacle().
    int addBoxObstacle(const Vec& minimum, const Vec& maximum);
    int addCircleObstacle(float x, float z, float radius,
                          float minY = -1e9f, float maxY = 1e9f);
    bool removeObstacle(int id);

    std::size_t polygonCount() const { return polys_.size(); }
    std::size_t walkableCellCount() const;
    const std::vector<Poly>& polygons() const { return polys_; }
    const Edge* edgesBegin(const Poly& p) const { return edges_.data() + p.edgeBegin; }
    const Edge* edgesEnd(const Poly& p) const { return edges_.data() + p.edgeEnd; }

private:
    struct Obstacle {
        bool active = false, circle = false;
        float minX = 0, minZ = 0, maxX = 0, maxZ = 0;  // caja, o bbox del círculo
        float cx = 0, cz = 0, r = 0;
        float minY = -1e9f, maxY = 1e9f;
    };

    void clear();
    int pickNeighbor(float refY, int cx, int cz, bool aliveOnly) const;
    void rebuildPolys();
    void applyObstacle(const Obstacle& o, int delta);
    bool locate(const Vec& p, Vec& snapped, int& poly) const;
    bool usable(int node) const { return alive_[node] && blocked_[node] == 0; }

    Params params_;
    float ox_ = 0, oz_ = 0, cs_ = 1;
    int width_ = 0, height_ = 0;

    // Nodos (superficies caminables) ordenados por celda (CSR).
    std::vector<std::uint32_t> cellStart_;
    std::vector<std::uint32_t> nodeCell_;
    std::vector<float> nodeY_;
    std::vector<std::uint8_t> alive_;
    std::vector<std::int16_t> blocked_;
    std::vector<std::int32_t> nodePoly_;

    std::vector<Poly> polys_;
    std::vector<Edge> edges_;
    std::vector<Obstacle> obstacles_;

    // Scratch de búsqueda (reutilizado entre llamadas).
    struct Portal { float lx, lz, rx, rz, y; };
    mutable std::vector<float> g_, entryX_, entryY_, entryZ_;
    mutable std::vector<std::int32_t> parent_;
    mutable std::vector<std::uint32_t> seen_, closed_;
    mutable std::vector<std::pair<float, std::uint32_t>> heap_;
    mutable std::vector<std::uint32_t> polyPath_;
    mutable std::vector<Portal> portals_;
    mutable std::uint32_t stamp_ = 0;
};

}  // namespace nav
