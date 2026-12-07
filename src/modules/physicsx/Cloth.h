#pragma once
// Tela XPBD (Macklin 2016): distancia + flexión, colisión con esferas/plano,
// pines y viento. Estructura contigua, sin asignaciones por paso.
#include "physics/Vec3.h"
#include "math/Quat.h"

#include <cstddef>
#include <vector>

namespace physicsx {

class Cloth {
public:
    struct Sphere { Vec3 center; double radius; };

    // Rejilla width x height de partículas en el plano XZ, y = origin.y.
    Cloth(int width, int height, double spacing, const Vec3& origin, double massPerParticle = 0.05);

    double stretchCompliance = 1e-7;   // m/N; 0 = rígido
    double bendCompliance = 1e-3;
    double damping = 0.01;
    double friction = 0.4;
    Vec3 gravity{0.0, -9.81, 0.0};
    Vec3 wind{0.0, 0.0, 0.0};          // velocidad del aire (m/s)
    double windDrag = 0.0;             // 0 = sin viento
    bool hasFloor = false;
    double floorY = 0.0;
    std::vector<Sphere> spheres;

    void pin(int index) { invMass_[index] = 0.0; }
    void unpin(int index, double mass) { invMass_[index] = 1.0 / mass; }
    void setPosition(int index, const Vec3& p) { pos_[index] = p; prev_[index] = p; }

    void step(double dt, int substeps = 4, int iterations = 4);

    int width() const { return w_; }
    int height() const { return h_; }
    int particleCount() const { return w_ * h_; }
    const std::vector<Vec3>& positions() const { return pos_; }
    int index(int x, int y) const { return y * w_ + x; }
    double maxStretchRatio() const;  // longitud actual / en reposo (máximo)

private:
    struct Link { int a, b; double rest; bool bend; };
    int w_, h_;
    std::vector<Vec3> pos_, prev_, vel_;
    std::vector<double> invMass_;
    std::vector<Link> links_;
};

}  // namespace physicsx
