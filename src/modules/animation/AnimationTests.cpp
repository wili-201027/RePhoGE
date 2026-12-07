#include "modules/animation/Animation.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>

using namespace anim;
static double dist(const Vec3& a, const Vec3& b) { return qmath::length(qmath::sub(a, b)); }

static Clip moveClip(int joint, const Vec3& from, const Vec3& to) {
    Clip c; c.duration = 1.0;
    Transform a, b; a.t = from; b.t = to;
    c.tracks.push_back({joint, {{0.0, a}, {1.0, b}}});
    return c;
}

int main() {
    Skeleton sk;
    int root = sk.addJoint("root", -1, Transform{});
    Transform ct; ct.t = Vec3(0, 1, 0);
    int child = sk.addJoint("child", root, ct);
    Pose local = sk.bindPose(), world;
    local[root].t = Vec3(5, 0, 0);
    local[root].r = Quat::fromAxisAngle(Vec3(0, 0, 1), 3.14159265358979 / 2);  // 90° sobre Z: +Y -> -X
    sk.toWorld(local, world);
    assert(dist(world[child].t, Vec3(4, 0, 0)) < 1e-9);

    // Clip y blend trees
    Clip walk = moveClip(root, Vec3(0, 0, 0), Vec3(0, 0, 2)), run = moveClip(root, Vec3(0, 0, 0), Vec3(0, 0, 6));
    Pose out;
    walk.sample(0.5, out = sk.bindPose());
    out = sk.bindPose(); walk.sample(0.5, out);
    assert(dist(out[root].t, Vec3(0, 0, 1)) < 1e-9);
    BlendTree1D bt; bt.entries = {{0.0, &walk}, {1.0, &run}};
    bt.evaluate(0.5, 0.5, sk.bindPose(), out);
    assert(dist(out[root].t, Vec3(0, 0, 2.0)) < 1e-9);   // media de 1 y 3
    bt.evaluate(5.0, 0.5, sk.bindPose(), out);            // se satura en el último clip
    assert(dist(out[root].t, Vec3(0, 0, 3.0)) < 1e-9);
    BlendTree2D b2; b2.entries = {{0, 0, &walk}, {1, 0, &run}, {0, 1, &walk}};
    b2.evaluate(1.0, 0.0, 0.5, sk.bindPose(), out);   // exactamente sobre el clip `run`
    assert(dist(out[root].t, Vec3(0, 0, 3)) < 1e-9);

    // Aditivo
    Pose base = sk.bindPose(), add = sk.bindPose(), ref = sk.bindPose();
    add[child].r = Quat::fromAxisAngle(Vec3(1, 0, 0), 0.4);
    applyAdditive(base, add, ref, 1.0);
    assert(std::abs(base[child].r.x - std::sin(0.2)) < 1e-6);

    // Máquina de estados con crossfade
    StateMachine sm;
    bool go = false;
    int idle = sm.addState("idle", [&](double, Pose& p) { p[root].t = Vec3(0, 0, 0); });
    int move = sm.addState("move", [&](double, Pose& p) { p[root].t = Vec3(0, 0, 10); });
    sm.addTransition(idle, move, [&]() { return go; }, 0.5);
    sm.start(idle);
    sm.update(0.1, sk.bindPose(), out);
    assert(out[root].t.z == 0.0 && !sm.transitioning());
    go = true;
    sm.update(0.25, sk.bindPose(), out);
    assert(sm.transitioning() && out[root].t.z > 0.0 && out[root].t.z < 10.0);
    sm.update(0.5, sk.bindPose(), out);
    assert(!sm.transitioning() && sm.current() == move && std::abs(out[root].t.z - 10.0) < 1e-9);

    // Two-bone: alcanza el objetivo con longitudes conservadas y respeta el polo
    Vec3 hip(0, 2, 0), knee(0, 1, 0.1), foot(0, 0, 0);
    Vec3 target(0.3, 0.5, 0.0);
    TwoBoneResult r = solveTwoBone(hip, knee, foot, target, Vec3(0, 1.5, 5));
    assert(r.reached && dist(r.end, target) < 1e-9);
    assert(std::abs(dist(hip, r.mid) - dist(hip, knee)) < 1e-9);
    assert(std::abs(dist(r.mid, r.end) - dist(knee, foot)) < 1e-9);
    assert(r.mid.z > 0.0);                                   // rodilla hacia el polo (+Z)
    r = solveTwoBone(hip, knee, foot, Vec3(0, -10, 0), Vec3(0, 1.5, 5));
    assert(!r.reached && std::abs(dist(hip, r.end) - (dist(hip, knee) + dist(knee, foot))) < 1e-4);

    // FABRIK
    std::vector<Vec3> chain = {Vec3(0, 0, 0), Vec3(1, 0, 0), Vec3(2, 0, 0), Vec3(3, 0, 0)};
    assert(solveFabrik(chain, Vec3(1.5, 1.5, 0.5)));
    assert(dist(chain.back(), Vec3(1.5, 1.5, 0.5)) < 1e-3);
    for (size_t i = 0; i + 1 < chain.size(); ++i) assert(std::abs(dist(chain[i], chain[i + 1]) - 1.0) < 1e-6);
    assert(!solveFabrik(chain, Vec3(20, 0, 0)));

    // FootIK en escalera: peldaños de 0.2 m cada 0.5 m en X
    auto stairs = [](const Vec3& o, const Vec3&, double maxDist, GroundHit& hit) {
        const double h = std::floor(o.x / 0.5) * 0.2;
        if (o.y - h > maxDist) return false;
        hit.position = Vec3(o.x, h, o.z); hit.normal = Vec3(0, 1, 0); return true;
    };
    FootIK ik(2);
    FootIK::Output o;
    const Vec3 hips(0.0, 1.0, 0.0);
    for (int i = 0; i < 120; ++i)
        o = ik.update(hips, {Vec3(-0.1, 0.0, 0.0), Vec3(0.6, 0.0, 0.0)}, {Vec3(0, 1, -3), Vec3(0, 1, -3)}, 1.0, 1.0 / 60, stairs);
    assert(o.feet[0].grounded && o.feet[1].grounded);
    assert(std::abs(o.feet[1].foot.y - (0.2 + 0.025)) < 0.01);   // pie derecho sobre el peldaño
    assert(std::abs(o.feet[0].foot.y - (-0.2 + 0.025)) < 0.01);  // pie izquierdo en el escalón de abajo
    assert(o.hipOffsetY < -0.1);                                  // la cadera baja con el pie más bajo
    std::cout << "AnimationTests OK\n";
}
