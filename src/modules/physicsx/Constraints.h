#pragma once
// Articulaciones por impulsos secuenciales (Gauss-Seidel) sobre RigidBody.
// Inercia: esfera maciza (I = 2/5 m r^2). body == nullptr => ancla fija en el mundo;
// un cuerpo con mass <= 0 también se trata como estático.
// El solver SOLO modifica velocidades: integra después con RigidBody::integrate().
#include "math/Quat.h"
#include "physics/RigidBody.h"

#include <memory>
#include <vector>

namespace physicsx {

inline double invMassOf(const RigidBody* b) { return (b && b->mass > 0.0) ? 1.0 / b->mass : 0.0; }
inline double invInertiaOf(const RigidBody* b) {
    return (b && b->mass > 0.0 && b->radius > 0.0) ? 2.5 / (b->mass * b->radius * b->radius) : 0.0;
}

class Constraint {
public:
    virtual ~Constraint() = default;
    virtual void prepare(double dt) = 0;  // calcula errores y aplica warm-starting
    virtual void solve() = 0;             // una iteración de velocidad
    bool enabled = true;
    double baumgarte = 0.2;      // fracción del error de posición corregida por paso
    double warmStarting = 0.9;   // 0 desactiva el warm-starting
    RigidBody* bodyA = nullptr;
    RigidBody* bodyB = nullptr;

protected:
    Vec3 localToWorld(const RigidBody* b, const Vec3& local) const;
    Vec3 offset(const RigidBody* b, const Vec3& local) const;  // R * local (o 0 si estático)
    static Vec3 velocityAt(const RigidBody* b, const Vec3& r);
    static void applyLinear(RigidBody* b, const Vec3& impulse, const Vec3& r, double sign);
    static void applyAngular(RigidBody* b, const Vec3& angularImpulse, double sign);
    // Fila lineal: impulso a lo largo de n; devuelve el impulso incremental.
    double solveLinearRow(const Vec3& n, const Vec3& ra, const Vec3& rb, double bias,
                          double gamma, double& accumulated, double lo, double hi);
    double solveAngularRow(const Vec3& axis, double targetRate, double& accumulated,
                           double lo, double hi);
    double dt_ = 1.0 / 60.0;
};

// Resorte/varilla entre dos anclajes. stiffness == 0 => varilla rígida.
class DistanceJoint : public Constraint {
public:
    DistanceJoint(RigidBody* a, RigidBody* b, const Vec3& worldAnchorA,
                  const Vec3& worldAnchorB, double restLength = -1.0);
    double stiffness = 0.0;  // N/m (resorte blando, estable con cualquier dt: formulación implícita)
    double damping = 0.0;    // N·s/m
    double restLength = 1.0;
    void prepare(double dt) override;
    void solve() override;
    double currentLength() const;
private:
    Vec3 la_, lb_, ra_, rb_, n_;
    double error_ = 0, impulse_ = 0, gamma_ = 0, bias_ = 0;
};

// Junta esférica: los dos anclajes coinciden (3 filas lineales).
class BallSocketJoint : public Constraint {
public:
    BallSocketJoint(RigidBody* a, RigidBody* b, const Vec3& worldAnchor);
    void prepare(double dt) override;
    void solve() override;
    double separation() const;
private:
    Vec3 la_, lb_, ra_, rb_, err_;
    double acc_[3] = {0, 0, 0};
};

// Bisagra: junta esférica + alineación de ejes + límites angulares [lower, upper] (rad).
class HingeJoint : public Constraint {
public:
    HingeJoint(RigidBody* a, RigidBody* b, const Vec3& worldAnchor, const Vec3& worldAxis);
    bool useLimits = false;
    double lowerAngle = 0.0, upperAngle = 0.0;
    double angle() const;  // ángulo relativo actual alrededor del eje
    void prepare(double dt) override;
    void solve() override;
private:
    Vec3 la_, lb_, axisLa_, axisLb_, refLa_, refLb_, ra_, rb_, err_;
    Vec3 t1_, t2_, axisW_, angErr_;
    double acc_[3] = {0, 0, 0};
    double accAng_[2] = {0, 0};
    double accLimit_ = 0, limitC_ = 0;
    int limitState_ = 0;  // 0 libre, -1 límite inferior, +1 superior
};

class ConstraintSolver {
public:
    template <typename T, typename... Args>
    T* add(Args&&... args) {
        auto c = std::make_unique<T>(std::forward<Args>(args)...);
        T* raw = c.get();
        constraints_.push_back(std::move(c));
        return raw;
    }
    void clear() { constraints_.clear(); }
    size_t size() const { return constraints_.size(); }
    // Prepara y itera. Modifica solo velocidades.
    void solve(double dt, int iterations = 10);
private:
    std::vector<std::unique_ptr<Constraint>> constraints_;
};

}  // namespace physicsx
