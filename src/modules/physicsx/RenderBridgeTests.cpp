#include "modules/physicsx/RenderBridge.h"
#include "render/VulkanRendererTypes.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>

using namespace physicsx;

// El puente debe ser bit-compatible con el vértice del renderer.
static_assert(sizeof(RenderVertex) == sizeof(VulkanRendererInternal::Vertex), "layout");
static_assert(offsetof(RenderVertex, positionDelta) == offsetof(VulkanRendererInternal::Vertex, positionDelta), "delta");
static_assert(offsetof(RenderVertex, pbrProperties) == offsetof(VulkanRendererInternal::Vertex, pbrProperties), "pbr");
static_assert(offsetof(RenderVertex, textureOrigin) == offsetof(VulkanRendererInternal::Vertex, textureOrigin), "origin");

static double signedVolume(const std::vector<RenderVertex>& v) {
    double vol = 0;
    for (std::size_t i = 0; i + 2 < v.size(); i += 3) {
        const Vec3 a(v[i].position[0], v[i].position[1], v[i].position[2]), b(v[i + 1].position[0], v[i + 1].position[1], v[i + 1].position[2]),
            c(v[i + 2].position[0], v[i + 2].position[1], v[i + 2].position[2]);
        vol += qmath::dot(a, qmath::cross(b, c)) / 6.0;
    }
    return vol;
}

int main() {
    RenderMaterial mat;

    // Tela: nº de vértices, normales unitarias, velocidad = posición - previa.
    Cloth cloth(6, 5, 0.2, Vec3(0, 2, 0));
    for (int x = 0; x < 6; ++x) cloth.pin(cloth.index(x, 0));
    const std::vector<Vec3> before = cloth.positions();
    for (int i = 0; i < 20; ++i) cloth.step(1.0 / 60.0);
    std::vector<RenderVertex> out;
    appendCloth(out, cloth, before, mat);
    assert(out.size() == std::size_t(5 * 4 * 12));
    float maxDelta = 0;
    for (const RenderVertex& v : out) {
        const float len = std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]);
        assert(std::abs(len - 1.0f) < 1e-3f);
        maxDelta = std::max(maxDelta, std::abs(v.positionDelta[1]));
    }
    assert(maxDelta > 0.01f);                       // la tela cayó
    std::vector<RenderVertex> still;
    appendCloth(still, cloth, {}, mat);             // sin historial -> estático
    for (const RenderVertex& v : still) assert(v.positionDelta[0] == 0 && v.positionDelta[1] == 0 && v.positionDelta[2] == 0);
    // Doble cara: la 2ª mitad de cada celda tiene la normal opuesta.
    assert(std::abs(out[0].normal[1] + out[6].normal[1]) < 1e-3f);

    // Fractura: cada fragmento produce un sólido cerrado cuyo volumen coincide con el muestreado.
    FractureParams fp; fp.pieces = 8; fp.impactPoint = Vec3(0.5, 0.2, 0.0);
    const Vec3 center(0, 1, 0), half(0.5, 0.4, 0.3);
    const std::vector<Fragment> frags = fractureBox(center, half, fp);
    assert(!frags.empty());
    double hullVolume = 0, sampled = 0;
    for (const Fragment& f : frags) {
        std::vector<RenderVertex> hull;
        appendConvexHull(hull, f.vertices, Vec3(0, 0, 0), Vec3(0, 0, 0), mat);
        assert(hull.size() >= 12 && hull.size() % 3 == 0);
        const double vol = signedVolume(hull);
        assert(vol > 0.0);                          // orientación hacia fuera
        hullVolume += vol; sampled += f.volume;
    }
    assert(std::abs(hullVolume - 8 * half.x * half.y * half.z) / (8 * half.x * half.y * half.z) < 0.01);   // las celdas rellenan la caja
    assert(std::abs(sampled - hullVolume) / hullVolume < 0.15);                                           // muestreo ~ casco
    std::vector<RenderVertex> moved;                // traslación -> velocidad por vértice
    appendConvexHull(moved, frags[0].vertices, Vec3(0, 0.1, 0), Vec3(0, 0, 0), mat);
    for (const RenderVertex& v : moved) assert(std::abs(v.positionDelta[1] - 0.1f) < 1e-5f);

    // Caja orientada: volumen exacto y delta por rotación.
    std::vector<RenderVertex> box;
    const Quat rot = Quat::fromAxisAngle(Vec3(0, 1, 0), 0.7);
    appendOrientedBox(box, Vec3(1, 1, 1), rot, Vec3(0.5, 0.25, 1.0), Vec3(1, 1, 1), rot, mat);
    assert(box.size() == 36);
    assert(std::abs(signedVolume(box) - 8 * 0.5 * 0.25 * 1.0) < 1e-4);
    for (const RenderVertex& v : box) assert(std::abs(v.positionDelta[0]) < 1e-6f);
    std::vector<RenderVertex> spin;
    appendOrientedBox(spin, Vec3(0, 0, 0), Quat::fromAxisAngle(Vec3(0, 1, 0), 0.1), Vec3(1, 1, 1), Vec3(0, 0, 0), Quat(), mat);
    float spinSum = 0;
    for (const RenderVertex& v : spin) spinSum += std::abs(v.positionDelta[0]) + std::abs(v.positionDelta[2]);
    assert(spinSum > 0.5f);

    // Vehículo: chasis + 4 ruedas.
    RaycastVehicle car = RaycastVehicle::makeCar();
    std::vector<RenderVertex> carMesh;
    appendVehicle(carMesh, car, {car.position, car.orientation}, mat, mat);
    assert(carMesh.size() == 5 * 36);

    std::cout << "RenderBridgeTests OK (cloth " << out.size() << " v, hull volume " << hullVolume << ")\n";
}