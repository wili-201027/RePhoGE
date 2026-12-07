#include "modules/navigation/NavMesh.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace nav {
namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kInf = std::numeric_limits<float>::infinity();

struct Span {
    std::uint32_t cell;
    float y;
    std::uint8_t floor;  // 1 = superficie caminable, 0 = obstáculo
};

inline float len3(float x, float y, float z) { return std::sqrt(x * x + y * y + z * z); }

// >0 si c está a la derecha (sentido horario) de a->b ... convención de Mikko
// Mononen (simple stupid funnel algorithm).
inline float tri2(float ax, float az, float bx, float bz, float cx, float cz) {
    const float abx = bx - ax, abz = bz - az, acx = cx - ax, acz = cz - az;
    return acx * abz - abx * acz;
}
}  // namespace

void NavMesh::clear() {
    width_ = height_ = 0;
    cellStart_.clear(); nodeCell_.clear(); nodeY_.clear();
    alive_.clear(); blocked_.clear(); nodePoly_.clear();
    polys_.clear(); edges_.clear(); obstacles_.clear();
    stamp_ = 0;
    g_.clear(); seen_.clear(); closed_.clear();
}

bool NavMesh::build(const Triangle* tris, std::size_t n, const Params& p) {
    clear();
    params_ = p;
    if (!tris || n == 0 || p.cellSize <= 1e-4f) return false;

    float minX = kInf, minZ = kInf, maxX = -kInf, maxZ = -kInf;
    for (std::size_t i = 0; i < n; ++i) {
        const Vec* v[3] = {&tris[i].a, &tris[i].b, &tris[i].c};
        for (const Vec* q : v) {
            minX = std::min(minX, q->x); maxX = std::max(maxX, q->x);
            minZ = std::min(minZ, q->z); maxZ = std::max(maxZ, q->z);
        }
    }
    cs_ = p.cellSize;
    ox_ = minX; oz_ = minZ;
    const int W = static_cast<int>(std::floor((maxX - minX) / cs_)) + 1;
    const int H = static_cast<int>(std::floor((maxZ - minZ) / cs_)) + 1;
    if (static_cast<long long>(W) * H > 25000000LL) return false;

    const auto cellOf = [&](float x, float z) {
        const int cx = std::min(W - 1, std::max(0, static_cast<int>(std::floor((x - ox_) / cs_))));
        const int cz = std::min(H - 1, std::max(0, static_cast<int>(std::floor((z - oz_) / cs_))));
        return static_cast<std::uint32_t>(cz * W + cx);
    };

    // ---- 1. Rasterizado ---------------------------------------------------
    std::vector<Span> spans;
    spans.reserve(n * 16);
    const float cosSlope = std::cos(p.maxSlopeDeg * kPi / 180.0f);
    for (std::size_t i = 0; i < n; ++i) {
        const Vec &a = tris[i].a, &b = tris[i].b, &c = tris[i].c;
        const float e1x = b.x - a.x, e1y = b.y - a.y, e1z = b.z - a.z;
        const float e2x = c.x - a.x, e2y = c.y - a.y, e2z = c.z - a.z;
        const float nx = e1y * e2z - e1z * e2y;
        const float ny = e1z * e2x - e1x * e2z;
        const float nz = e1x * e2y - e1y * e2x;
        const float nl = len3(nx, ny, nz);
        if (nl < 1e-12f) continue;
        if (ny / nl >= cosSlope) {
            const float det = (b.z - c.z) * (a.x - c.x) + (c.x - b.x) * (a.z - c.z);
            if (std::abs(det) < 1e-12f) continue;
            const float tMinX = std::min({a.x, b.x, c.x}), tMaxX = std::max({a.x, b.x, c.x});
            const float tMinZ = std::min({a.z, b.z, c.z}), tMaxZ = std::max({a.z, b.z, c.z});
            const int cx0 = std::max(0, static_cast<int>(std::floor((tMinX - ox_) / cs_)));
            const int cx1 = std::min(W - 1, static_cast<int>(std::floor((tMaxX - ox_) / cs_)));
            const int cz0 = std::max(0, static_cast<int>(std::floor((tMinZ - oz_) / cs_)));
            const int cz1 = std::min(H - 1, static_cast<int>(std::floor((tMaxZ - oz_) / cs_)));
            for (int cz = cz0; cz <= cz1; ++cz) {
                for (int cx = cx0; cx <= cx1; ++cx) {
                    const float px = ox_ + (cx + 0.5f) * cs_;
                    const float pz = oz_ + (cz + 0.5f) * cs_;
                    const float l1 = ((b.z - c.z) * (px - c.x) + (c.x - b.x) * (pz - c.z)) / det;
                    const float l2 = ((c.z - a.z) * (px - c.x) + (a.x - c.x) * (pz - c.z)) / det;
                    const float l3 = 1.0f - l1 - l2;
                    constexpr float eps = -1e-4f;
                    if (l1 < eps || l2 < eps || l3 < eps) continue;
                    spans.push_back({static_cast<std::uint32_t>(cz * W + cx),
                                     l1 * a.y + l2 * b.y + l3 * c.y, 1});
                }
            }
        } else {
            // Obstáculo: muestreo baricéntrico denso (separación cs/2).
            const float longest = std::max({len3(e1x, e1y, e1z), len3(e2x, e2y, e2z),
                                            len3(c.x - b.x, c.y - b.y, c.z - b.z)});
            const int steps = std::max(1, static_cast<int>(std::ceil(longest / (0.5f * cs_))));
            for (int s = 0; s <= steps; ++s) {
                for (int t = 0; t <= steps - s; ++t) {
                    const float u = static_cast<float>(s) / steps;
                    const float v = static_cast<float>(t) / steps;
                    spans.push_back({cellOf(a.x + u * e1x + v * e2x, a.z + u * e1z + v * e2z),
                                     a.y + u * e1y + v * e2y, 0});
                }
            }
        }
    }

    // Ordenación por celda (counting sort).
    const std::size_t cells = static_cast<std::size_t>(W) * H;
    std::vector<std::uint32_t> start(cells + 1, 0);
    for (const Span& s : spans) ++start[s.cell + 1];
    for (std::size_t c = 0; c < cells; ++c) start[c + 1] += start[c];
    std::vector<Span> sorted(spans.size());
    {
        std::vector<std::uint32_t> fill(start.begin(), start.end() - 1);
        for (const Span& s : spans) sorted[fill[s.cell]++] = s;
    }
    spans.clear(); spans.shrink_to_fit();

    // ---- 2. Nodos con holgura vertical -------------------------------------
    width_ = W; height_ = H;
    cellStart_.assign(cells + 1, 0);
    for (std::size_t c = 0; c < cells; ++c) {
        cellStart_[c] = static_cast<std::uint32_t>(nodeY_.size());
        Span* b = sorted.data() + start[c];
        Span* e = sorted.data() + start[c + 1];
        if (b == e) continue;
        std::sort(b, e, [](const Span& l, const Span& r) { return l.y < r.y; });
        float lastFloor = -kInf;
        for (Span* it = b; it != e; ++it) {
            if (!it->floor || it->y - lastFloor < 0.03f) continue;
            lastFloor = it->y;
            bool ok = true;
            for (Span* jt = it + 1; jt != e; ++jt) {
                if (jt->y > it->y + p.agentHeight) break;
                if (jt->y > it->y + p.maxStep + 1e-4f) { ok = false; break; }
            }
            if (!ok) continue;
            nodeY_.push_back(it->y);
            nodeCell_.push_back(static_cast<std::uint32_t>(c));
        }
    }
    cellStart_[cells] = static_cast<std::uint32_t>(nodeY_.size());
    const std::size_t N = nodeY_.size();
    if (N == 0) { width_ = height_ = 0; return false; }
    alive_.assign(N, 1);
    blocked_.assign(N, 0);
    nodePoly_.assign(N, -1);

    // ---- 3. Erosión por radio del agente ----------------------------------
    const int erode = static_cast<int>(std::ceil(p.agentRadius / cs_ - 1e-4f));
    if (erode > 0) {
        std::vector<int> dist(N, std::numeric_limits<int>::max());
        std::vector<std::uint32_t> queue;
        queue.reserve(N);
        for (std::size_t node = 0; node < N; ++node) {
            const int cx = static_cast<int>(nodeCell_[node] % W);
            const int cz = static_cast<int>(nodeCell_[node] / W);
            bool boundary = false;
            for (int dz = -1; dz <= 1 && !boundary; ++dz)
                for (int dx = -1; dx <= 1; ++dx)
                    if ((dx || dz) && pickNeighbor(nodeY_[node], cx + dx, cz + dz, false) < 0) {
                        boundary = true;
                        break;
                    }
            if (boundary) { dist[node] = 0; queue.push_back(static_cast<std::uint32_t>(node)); }
        }
        static const int D4[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        for (std::size_t qi = 0; qi < queue.size(); ++qi) {
            const std::uint32_t u = queue[qi];
            const int cx = static_cast<int>(nodeCell_[u] % W);
            const int cz = static_cast<int>(nodeCell_[u] / W);
            for (const auto& d : D4) {
                const int v = pickNeighbor(nodeY_[u], cx + d[0], cz + d[1], false);
                if (v >= 0 && dist[v] > dist[u] + 1) {
                    dist[v] = dist[u] + 1;
                    queue.push_back(static_cast<std::uint32_t>(v));
                }
            }
        }
        for (std::size_t node = 0; node < N; ++node) alive_[node] = dist[node] >= erode ? 1 : 0;
    }

    rebuildPolys();
    return true;
}

int NavMesh::pickNeighbor(float refY, int cx, int cz, bool aliveOnly) const {
    if (cx < 0 || cz < 0 || cx >= width_ || cz >= height_) return -1;
    const std::size_t c = static_cast<std::size_t>(cz) * width_ + cx;
    int best = -1;
    float bestD = params_.maxStep + 1e-3f;
    for (std::uint32_t n = cellStart_[c]; n < cellStart_[c + 1]; ++n) {
        if (aliveOnly && !usable(static_cast<int>(n))) continue;
        const float d = std::abs(nodeY_[n] - refY);
        if (d <= bestD) { bestD = d; best = static_cast<int>(n); }
    }
    return best;
}

std::size_t NavMesh::walkableCellCount() const {
    std::size_t count = 0;
    for (std::size_t i = 0; i < alive_.size(); ++i) count += usable(static_cast<int>(i)) ? 1 : 0;
    return count;
}

// ---- 4. Fusión greedy en rectángulos + adyacencia --------------------------
void NavMesh::rebuildPolys() {
    polys_.clear();
    edges_.clear();
    const std::size_t N = nodeY_.size();
    nodePoly_.assign(N, -1);
    const float tol = 0.04f;
    const std::size_t cells = static_cast<std::size_t>(width_) * height_;

    for (std::size_t c = 0; c < cells; ++c) {
        for (std::uint32_t n = cellStart_[c]; n < cellStart_[c + 1]; ++n) {
            if (!usable(static_cast<int>(n)) || nodePoly_[n] >= 0) continue;
            const int cx = static_cast<int>(c % width_), cz = static_cast<int>(c / width_);
            const float y0 = nodeY_[n];
            const auto pick = [&](int x, int z) -> int {
                if (x >= width_ || z >= height_) return -1;
                const std::size_t cc = static_cast<std::size_t>(z) * width_ + x;
                int best = -1;
                float bestD = tol + 1e-6f;
                for (std::uint32_t m = cellStart_[cc]; m < cellStart_[cc + 1]; ++m) {
                    if (!usable(static_cast<int>(m)) || nodePoly_[m] >= 0) continue;
                    const float d = std::abs(nodeY_[m] - y0);
                    if (d <= bestD) { bestD = d; best = static_cast<int>(m); }
                }
                return best;
            };
            int len = 1;
            while (pick(cx + len, cz) >= 0) ++len;
            int rows = 1;
            for (;;) {
                bool ok = true;
                for (int i = 0; i < len; ++i)
                    if (pick(cx + i, cz + rows) < 0) { ok = false; break; }
                if (!ok) break;
                ++rows;
            }
            const std::int32_t id = static_cast<std::int32_t>(polys_.size());
            for (int r = 0; r < rows; ++r)
                for (int i = 0; i < len; ++i) nodePoly_[pick(cx + i, cz + r)] = id;
            Poly poly;
            poly.cx0 = cx; poly.cz0 = cz; poly.cx1 = cx + len; poly.cz1 = cz + rows;
            poly.y = y0;
            poly.center = {ox_ + (poly.cx0 + poly.cx1) * 0.5f * cs_, y0,
                           oz_ + (poly.cz0 + poly.cz1) * 0.5f * cs_};
            polys_.push_back(poly);
        }
    }

    // Adyacencia: acumula el borde compartido por cada par (a, b, eje).
    struct Acc { std::uint32_t a, b; float lo, hi, c, y; };
    std::unordered_map<std::uint64_t, std::size_t> index;
    std::vector<Acc> accs;
    for (std::size_t node = 0; node < N; ++node) {
        if (!usable(static_cast<int>(node)) || nodePoly_[node] < 0) continue;
        const int cx = static_cast<int>(nodeCell_[node] % width_);
        const int cz = static_cast<int>(nodeCell_[node] / width_);
        for (int axis = 0; axis < 2; ++axis) {
            const int dx = axis == 0 ? 1 : 0, dz = axis == 0 ? 0 : 1;
            const int m = pickNeighbor(nodeY_[node], cx + dx, cz + dz, true);
            if (m < 0 || nodePoly_[m] < 0) continue;
            const std::uint32_t pa = static_cast<std::uint32_t>(nodePoly_[node]);
            const std::uint32_t pb = static_cast<std::uint32_t>(nodePoly_[m]);
            if (pa == pb) continue;
            const std::uint32_t lo = std::min(pa, pb), hi = std::max(pa, pb);
            const std::uint64_t key = (static_cast<std::uint64_t>(lo) << 33) |
                                      (static_cast<std::uint64_t>(hi) << 1) | axis;
            const float along = axis == 0 ? oz_ + cz * cs_ : ox_ + cx * cs_;
            const float constant = axis == 0 ? ox_ + (cx + 1) * cs_ : oz_ + (cz + 1) * cs_;
            auto it = index.find(key);
            if (it == index.end()) {
                index[key] = accs.size();
                accs.push_back({lo, hi, along, along + cs_, constant,
                                0.5f * (nodeY_[node] + nodeY_[m])});
            } else {
                Acc& acc = accs[it->second];
                acc.lo = std::min(acc.lo, along);
                acc.hi = std::max(acc.hi, along + cs_);
            }
        }
    }
    std::vector<std::pair<std::uint32_t, Edge>> directed;
    directed.reserve(accs.size() * 2);
    for (const auto& key : index) {
        const Acc& acc = accs[key.second];
        const bool axisX = (key.first & 1u) == 0;  // eje 0: borde x=const, recorre z
        Edge e;
        e.y = acc.y;
        if (axisX) { e.ax = acc.c; e.bx = acc.c; e.az = acc.lo; e.bz = acc.hi; }
        else       { e.az = acc.c; e.bz = acc.c; e.ax = acc.lo; e.bx = acc.hi; }
        e.to = acc.b; directed.push_back({acc.a, e});
        e.to = acc.a; directed.push_back({acc.b, e});
    }
    std::sort(directed.begin(), directed.end(),
              [](const auto& l, const auto& r) {
                  return l.first != r.first ? l.first < r.first : l.second.to < r.second.to;
              });
    edges_.reserve(directed.size());
    std::size_t k = 0;
    for (std::uint32_t pi = 0; pi < polys_.size(); ++pi) {
        polys_[pi].edgeBegin = static_cast<std::uint32_t>(edges_.size());
        while (k < directed.size() && directed[k].first == pi) edges_.push_back(directed[k++].second);
        polys_[pi].edgeEnd = static_cast<std::uint32_t>(edges_.size());
    }
}

// ---- Consultas --------------------------------------------------------------
bool NavMesh::isWalkable(float x, float z, float refY, float* outY) const {
    if (width_ == 0) return false;
    const int cx = static_cast<int>(std::floor((x - ox_) / cs_));
    const int cz = static_cast<int>(std::floor((z - oz_) / cs_));
    if (cx < 0 || cz < 0 || cx >= width_ || cz >= height_) return false;
    const std::size_t c = static_cast<std::size_t>(cz) * width_ + cx;
    const float tolY = params_.maxStep * 2.0f + 0.1f;
    int best = -1;
    float bestD = tolY;
    for (std::uint32_t n = cellStart_[c]; n < cellStart_[c + 1]; ++n) {
        if (!usable(static_cast<int>(n))) continue;
        const float d = std::abs(nodeY_[n] - refY);
        if (d <= bestD) { bestD = d; best = static_cast<int>(n); }
    }
    if (best < 0) return false;
    if (outY) *outY = nodeY_[best];
    return true;
}

bool NavMesh::locate(const Vec& p, Vec& snapped, int& poly) const {
    if (width_ == 0) return false;
    const int bx = static_cast<int>(std::floor((p.x - ox_) / cs_));
    const int bz = static_cast<int>(std::floor((p.z - oz_) / cs_));
    const float tolY = std::max(params_.agentHeight, params_.maxStep * 2.0f);
    const int maxR = 8 + static_cast<int>(params_.agentRadius / cs_);
    for (int r = 0; r <= maxR; ++r) {
        float bestScore = kInf;
        for (int cz = bz - r; cz <= bz + r; ++cz) {
            for (int cx = bx - r; cx <= bx + r; ++cx) {
                if (std::max(std::abs(cx - bx), std::abs(cz - bz)) != r) continue;
                if (cx < 0 || cz < 0 || cx >= width_ || cz >= height_) continue;
                const std::size_t c = static_cast<std::size_t>(cz) * width_ + cx;
                for (std::uint32_t n = cellStart_[c]; n < cellStart_[c + 1]; ++n) {
                    if (!usable(static_cast<int>(n)) || nodePoly_[n] < 0) continue;
                    const float dy = std::abs(nodeY_[n] - p.y);
                    if (dy > tolY) continue;
                    const float qx = std::min(std::max(p.x, ox_ + cx * cs_), ox_ + (cx + 1) * cs_);
                    const float qz = std::min(std::max(p.z, oz_ + cz * cs_), oz_ + (cz + 1) * cs_);
                    const float score = (qx - p.x) * (qx - p.x) + (qz - p.z) * (qz - p.z) + dy * 0.01f;
                    if (score < bestScore) {
                        bestScore = score;
                        snapped = {qx, nodeY_[n], qz};
                        poly = nodePoly_[n];
                    }
                }
            }
        }
        if (bestScore < kInf) return true;
    }
    return false;
}

bool NavMesh::project(const Vec& p, Vec& snapped, int* polygon) const {
    int poly = -1;
    if (!locate(p, snapped, poly)) return false;
    if (polygon) *polygon = poly;
    return true;
}

bool NavMesh::findPath(const Vec& s, const Vec& e, std::vector<Vec>& out) const {
    out.clear();
    Vec ss, ee;
    int ps = -1, pe = -1;
    if (!locate(s, ss, ps) || !locate(e, ee, pe)) return false;
    if (ps == pe) { out.push_back(ss); out.push_back(ee); return true; }

    // ---- A* sobre polígonos (posición de entrada = punto medio del portal) --
    const std::size_t P = polys_.size();
    if (g_.size() != P) {
        g_.assign(P, 0); entryX_.assign(P, 0); entryY_.assign(P, 0); entryZ_.assign(P, 0);
        parent_.assign(P, -1); seen_.assign(P, 0); closed_.assign(P, 0);
        stamp_ = 0;
    }
    if (++stamp_ == 0) { std::fill(seen_.begin(), seen_.end(), 0); std::fill(closed_.begin(), closed_.end(), 0); stamp_ = 1; }
    const auto cmp = [](const std::pair<float, std::uint32_t>& l,
                        const std::pair<float, std::uint32_t>& r) { return l.first > r.first; };
    heap_.clear();
    const auto uPs = static_cast<std::uint32_t>(ps), uPe = static_cast<std::uint32_t>(pe);
    seen_[uPs] = stamp_; g_[uPs] = 0; parent_[uPs] = -1;
    entryX_[uPs] = ss.x; entryY_[uPs] = ss.y; entryZ_[uPs] = ss.z;
    heap_.push_back({len3(ee.x - ss.x, ee.y - ss.y, ee.z - ss.z), uPs});
    bool found = false;
    while (!heap_.empty()) {
        std::pop_heap(heap_.begin(), heap_.end(), cmp);
        const std::uint32_t u = heap_.back().second;
        heap_.pop_back();
        if (closed_[u] == stamp_) continue;
        closed_[u] = stamp_;
        if (u == uPe) { found = true; break; }
        for (const Edge* ed = edgesBegin(polys_[u]); ed != edgesEnd(polys_[u]); ++ed) {
            const std::uint32_t v = ed->to;
            if (closed_[v] == stamp_) continue;
            const float mx = 0.5f * (ed->ax + ed->bx), mz = 0.5f * (ed->az + ed->bz);
            const float ng = g_[u] + len3(mx - entryX_[u], ed->y - entryY_[u], mz - entryZ_[u]);
            if (seen_[v] != stamp_ || ng < g_[v]) {
                seen_[v] = stamp_; g_[v] = ng; parent_[v] = static_cast<std::int32_t>(u);
                entryX_[v] = mx; entryY_[v] = ed->y; entryZ_[v] = mz;
                heap_.push_back({ng + len3(ee.x - mx, ee.y - ed->y, ee.z - mz), v});
                std::push_heap(heap_.begin(), heap_.end(), cmp);
            }
        }
    }
    if (!found) return false;
    polyPath_.clear();
    for (std::int32_t u = static_cast<std::int32_t>(uPe); u >= 0; u = parent_[u])
        polyPath_.push_back(static_cast<std::uint32_t>(u));
    std::reverse(polyPath_.begin(), polyPath_.end());

    // ---- Portales (izquierda/derecha según el sentido de avance) -------------
    portals_.clear();
    portals_.push_back({ss.x, ss.z, ss.x, ss.z, ss.y});
    for (std::size_t i = 0; i + 1 < polyPath_.size(); ++i) {
        const Poly& a = polys_[polyPath_[i]];
        const Poly& b = polys_[polyPath_[i + 1]];
        const Edge* edge = nullptr;
        for (const Edge* ed = edgesBegin(a); ed != edgesEnd(a); ++ed)
            if (ed->to == polyPath_[i + 1]) { edge = ed; break; }
        if (!edge) return false;
        const float dx = b.center.x - a.center.x, dz = b.center.z - a.center.z;
        const float cross = dx * (edge->bz - edge->az) - dz * (edge->bx - edge->ax);
        if (cross >= 0) portals_.push_back({edge->bx, edge->bz, edge->ax, edge->az, edge->y});
        else            portals_.push_back({edge->ax, edge->az, edge->bx, edge->bz, edge->y});
    }
    portals_.push_back({ee.x, ee.z, ee.x, ee.z, ee.y});

    // ---- Funnel (string pulling) ----------------------------------------------
    float apexX = ss.x, apexZ = ss.z, lx = ss.x, lz = ss.z, rx = ss.x, rz = ss.z;
    std::size_t apexIdx = 0, leftIdx = 0, rightIdx = 0;
    out.push_back(ss);
    const std::size_t np = portals_.size();
    std::size_t guard = 4 * np + 16;
    for (std::size_t i = 1; i < np && guard > 0; ++i, --guard) {
        const Portal& pt = portals_[i];
        if (tri2(apexX, apexZ, rx, rz, pt.rx, pt.rz) <= 0.0f) {
            if ((apexX == rx && apexZ == rz) || tri2(apexX, apexZ, lx, lz, pt.rx, pt.rz) > 0.0f) {
                rx = pt.rx; rz = pt.rz; rightIdx = i;
            } else {
                out.push_back({lx, portals_[leftIdx].y, lz});
                apexX = lx; apexZ = lz; apexIdx = leftIdx;
                lx = rx = apexX; lz = rz = apexZ; leftIdx = rightIdx = apexIdx;
                i = apexIdx;
                continue;
            }
        }
        if (tri2(apexX, apexZ, lx, lz, pt.lx, pt.lz) >= 0.0f) {
            if ((apexX == lx && apexZ == lz) || tri2(apexX, apexZ, rx, rz, pt.lx, pt.lz) < 0.0f) {
                lx = pt.lx; lz = pt.lz; leftIdx = i;
            } else {
                out.push_back({rx, portals_[rightIdx].y, rz});
                apexX = rx; apexZ = rz; apexIdx = rightIdx;
                lx = rx = apexX; lz = rz = apexZ; leftIdx = rightIdx = apexIdx;
                i = apexIdx;
                continue;
            }
        }
    }
    if (out.back().x != ee.x || out.back().z != ee.z) out.push_back(ee);
    return true;
}

// ---- Obstáculos dinámicos ---------------------------------------------------
void NavMesh::applyObstacle(const Obstacle& o, int delta) {
    const float margin = params_.agentRadius + 0.5f * cs_;
    const int cx0 = std::max(0, static_cast<int>(std::floor((o.minX - margin - ox_) / cs_)));
    const int cx1 = std::min(width_ - 1, static_cast<int>(std::floor((o.maxX + margin - ox_) / cs_)));
    const int cz0 = std::max(0, static_cast<int>(std::floor((o.minZ - margin - oz_) / cs_)));
    const int cz1 = std::min(height_ - 1, static_cast<int>(std::floor((o.maxZ + margin - oz_) / cs_)));
    for (int cz = cz0; cz <= cz1; ++cz) {
        for (int cx = cx0; cx <= cx1; ++cx) {
            const float px = ox_ + (cx + 0.5f) * cs_, pz = oz_ + (cz + 0.5f) * cs_;
            const bool inside = o.circle
                ? (px - o.cx) * (px - o.cx) + (pz - o.cz) * (pz - o.cz) <= (o.r + margin) * (o.r + margin)
                : px >= o.minX - margin && px <= o.maxX + margin &&
                  pz >= o.minZ - margin && pz <= o.maxZ + margin;
            if (!inside) continue;
            const std::size_t c = static_cast<std::size_t>(cz) * width_ + cx;
            for (std::uint32_t n = cellStart_[c]; n < cellStart_[c + 1]; ++n) {
                if (nodeY_[n] + params_.agentHeight > o.minY && nodeY_[n] < o.maxY)
                    blocked_[n] = static_cast<std::int16_t>(blocked_[n] + delta);
            }
        }
    }
}

int NavMesh::addBoxObstacle(const Vec& mn, const Vec& mx) {
    if (width_ == 0) return -1;
    Obstacle o;
    o.active = true; o.circle = false;
    o.minX = std::min(mn.x, mx.x); o.maxX = std::max(mn.x, mx.x);
    o.minZ = std::min(mn.z, mx.z); o.maxZ = std::max(mn.z, mx.z);
    o.minY = std::min(mn.y, mx.y); o.maxY = std::max(mn.y, mx.y);
    int id = -1;
    for (std::size_t i = 0; i < obstacles_.size(); ++i) if (!obstacles_[i].active) { id = static_cast<int>(i); break; }
    if (id < 0) { id = static_cast<int>(obstacles_.size()); obstacles_.push_back(o); } else obstacles_[id] = o;
    applyObstacle(o, +1);
    rebuildPolys();
    return id;
}

int NavMesh::addCircleObstacle(float x, float z, float r, float minY, float maxY) {
    if (width_ == 0) return -1;
    Obstacle o;
    o.active = true; o.circle = true;
    o.cx = x; o.cz = z; o.r = r;
    o.minX = x - r; o.maxX = x + r; o.minZ = z - r; o.maxZ = z + r;
    o.minY = minY; o.maxY = maxY;
    int id = -1;
    for (std::size_t i = 0; i < obstacles_.size(); ++i) if (!obstacles_[i].active) { id = static_cast<int>(i); break; }
    if (id < 0) { id = static_cast<int>(obstacles_.size()); obstacles_.push_back(o); } else obstacles_[id] = o;
    applyObstacle(o, +1);
    rebuildPolys();
    return id;
}

bool NavMesh::removeObstacle(int id) {
    if (id < 0 || id >= static_cast<int>(obstacles_.size()) || !obstacles_[id].active) return false;
    applyObstacle(obstacles_[id], -1);
    obstacles_[id].active = false;
    rebuildPolys();
    return true;
}

}  // namespace nav
