#pragma once
// Animación esquelética: esqueleto, clips con keyframes, blend trees 1D/2D,
// capa aditiva, máquina de estados con crossfade e IK (two-bone, FABRIK) con
// ajuste de pies al terreno (FootIK sobre ProceduralFootPlacement).
#include "animation/ProceduralFootPlacement.h"
#include "math/Quat.h"

#include <functional>
#include <string>
#include <vector>

namespace anim {

struct Transform {
    Vec3 t;
    Quat r;
    Vec3 s{1.0, 1.0, 1.0};
    static Transform lerp(const Transform& a, const Transform& b, double w) {
        Transform o;
        o.t = Vec3(a.t.x + (b.t.x - a.t.x) * w, a.t.y + (b.t.y - a.t.y) * w, a.t.z + (b.t.z - a.t.z) * w);
        // Camino corto: invierte b si el producto escalar es negativo.
        Quat bb = b.r;
        if (a.r.w * bb.w + a.r.x * bb.x + a.r.y * bb.y + a.r.z * bb.z < 0.0) bb = Quat(-bb.w, -bb.x, -bb.y, -bb.z);
        o.r = Quat::nlerp(a.r, bb, w);
        o.s = Vec3(a.s.x + (b.s.x - a.s.x) * w, a.s.y + (b.s.y - a.s.y) * w, a.s.z + (b.s.z - a.s.z) * w);
        return o;
    }
    // parent * local
    static Transform combine(const Transform& p, const Transform& l) {
        Transform o;
        o.t = qmath::add(p.t, p.r.rotate(Vec3(l.t.x * p.s.x, l.t.y * p.s.y, l.t.z * p.s.z)));
        o.r = (p.r * l.r).normalized();
        o.s = Vec3(p.s.x * l.s.x, p.s.y * l.s.y, p.s.z * l.s.z);
        return o;
    }
};
using Pose = std::vector<Transform>;

struct Joint { std::string name; int parent = -1; Transform bind; };

class Skeleton {
public:
    int addJoint(const std::string& name, int parent, const Transform& bind) {
        joints_.push_back({name, parent, bind});
        return static_cast<int>(joints_.size()) - 1;
    }
    int find(const std::string& name) const {
        for (size_t i = 0; i < joints_.size(); ++i) if (joints_[i].name == name) return static_cast<int>(i);
        return -1;
    }
    size_t size() const { return joints_.size(); }
    const Joint& joint(int i) const { return joints_[i]; }
    Pose bindPose() const { Pose p; for (auto& j : joints_) p.push_back(j.bind); return p; }
    // Requiere padres antes que hijos (garantizado por addJoint con parent < índice).
    void toWorld(const Pose& local, Pose& world) const {
        world.resize(joints_.size());
        for (size_t i = 0; i < joints_.size(); ++i)
            world[i] = joints_[i].parent < 0 ? local[i] : Transform::combine(world[joints_[i].parent], local[i]);
    }
private:
    std::vector<Joint> joints_;
};

struct Keyframe { double time; Transform value; };
struct Track { int joint; std::vector<Keyframe> keys; };

class Clip {
public:
    std::string name;
    double duration = 1.0;
    bool loop = true;
    std::vector<Track> tracks;
    // Escribe en `pose` solo los huesos animados (el resto conserva su valor).
    void sample(double time, Pose& pose) const;
};

// Mezcla 1D por umbral del parámetro.
class BlendTree1D {
public:
    struct Entry { double threshold; const Clip* clip; };
    std::vector<Entry> entries;   // ordenadas por threshold
    void evaluate(double param, double time01, const Pose& bind, Pose& out) const;
};

// Mezcla 2D por pesos de distancia inversa (los 3 clips más cercanos).
class BlendTree2D {
public:
    struct Entry { double x, y; const Clip* clip; };
    std::vector<Entry> entries;
    void evaluate(double px, double py, double time01, const Pose& bind, Pose& out) const;
};

// out = base + weight * (additive - reference)  (rotaciones con delta de quaternion).
void applyAdditive(Pose& base, const Pose& additive, const Pose& reference, double weight);

class StateMachine {
public:
    struct State {
        std::string name;
        std::function<void(double time, Pose&)> evaluate;  // escribe la pose del estado
        double duration = 1.0;                              // para normalizar el tiempo
    };
    struct Transition { int from, to; std::function<bool()> condition; double fade = 0.2; };

    int addState(const std::string& name, std::function<void(double, Pose&)> eval, double duration = 1.0);
    void addTransition(int from, int to, std::function<bool()> cond, double fade = 0.2);
    void start(int state);
    void update(double dt, const Pose& bind, Pose& out);
    int current() const { return current_; }
    bool transitioning() const { return target_ >= 0; }
private:
    std::vector<State> states_;
    std::vector<Transition> transitions_;
    int current_ = -1, target_ = -1;
    double time_ = 0.0, targetTime_ = 0.0, fade_ = 0.0, fadeTotal_ = 0.0;
};

// ---------------------------- IK ------------------------------------------
struct TwoBoneResult { Vec3 mid, end; bool reached; };
// root fijo; longitudes l1,l2 derivadas de las posiciones iniciales. `pole` indica hacia dónde apunta el codo/rodilla.
TwoBoneResult solveTwoBone(const Vec3& root, const Vec3& mid, const Vec3& end, const Vec3& target, const Vec3& pole);
TwoBoneResult solveTwoBoneLengths(const Vec3& root, double l1, double l2, const Vec3& target, const Vec3& pole);
// Cadena arbitraria; positions[0] fija. Devuelve true si alcanza el objetivo (tolerancia en metros).
bool solveFabrik(std::vector<Vec3>& positions, const Vec3& target, int iterations = 16, double tolerance = 1e-4);

// Ajuste de pies a escaleras/terreno: baja la cadera lo necesario y coloca cada pie sobre el suelo.
class FootIK {
public:
    struct FootResult { Vec3 foot, knee; Vec3 normal; bool grounded; };
    struct Output { double hipOffsetY; std::vector<FootResult> feet; };
    explicit FootIK(size_t footCount) : placers_(footCount) {}
    // hips: posición de la cadera animada. hipJointToFoot: pose animada de cada pie (mundo).
    Output update(const Vec3& hips, const std::vector<Vec3>& plannedFeet, const std::vector<Vec3>& kneePoles,
                  double legLength, double dt, const ProceduralFootPlacement::Raycast& ray);
    double hipResponse = 10.0;
private:
    std::vector<ProceduralFootPlacement> placers_;
    double hipOffset_ = 0.0;
};

}  // namespace anim
