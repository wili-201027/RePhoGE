#include "modules/animation/Animation.h"

#include <algorithm>
#include <cmath>

namespace anim {

void Clip::sample(double time, Pose& pose) const {
    if (duration > 0.0) {
        if (loop) { time = std::fmod(time, duration); if (time < 0.0) time += duration; }
        else time = std::max(0.0, std::min(time, duration));
    }
    for (const Track& tr : tracks) {
        if (tr.keys.empty() || tr.joint < 0 || tr.joint >= static_cast<int>(pose.size())) continue;
        const auto& k = tr.keys;
        if (time <= k.front().time) { pose[tr.joint] = k.front().value; continue; }
        if (time >= k.back().time) { pose[tr.joint] = k.back().value; continue; }
        size_t hi = 1;
        while (hi < k.size() && k[hi].time < time) ++hi;   // pocas claves: lineal es suficiente
        const Keyframe &a = k[hi - 1], &b = k[hi];
        pose[tr.joint] = Transform::lerp(a.value, b.value, (time - a.time) / std::max(1e-12, b.time - a.time));
    }
}

static void blendPoses(const Pose& a, const Pose& b, double w, Pose& out) {
    out.resize(a.size());
    for (size_t i = 0; i < a.size(); ++i) out[i] = Transform::lerp(a[i], b[i], w);
}

void BlendTree1D::evaluate(double p, double t01, const Pose& bind, Pose& out) const {
    out = bind;
    if (entries.empty()) return;
    if (p <= entries.front().threshold) { entries.front().clip->sample(t01 * entries.front().clip->duration, out); return; }
    if (p >= entries.back().threshold) { entries.back().clip->sample(t01 * entries.back().clip->duration, out); return; }
    size_t hi = 1;
    while (entries[hi].threshold < p) ++hi;
    const Entry &a = entries[hi - 1], &b = entries[hi];
    Pose pa = bind, pb = bind;
    a.clip->sample(t01 * a.clip->duration, pa);   // tiempo normalizado: pasos sincronizados
    b.clip->sample(t01 * b.clip->duration, pb);
    blendPoses(pa, pb, (p - a.threshold) / (b.threshold - a.threshold), out);
}

void BlendTree2D::evaluate(double px, double py, double t01, const Pose& bind, Pose& out) const {
    out = bind;
    if (entries.empty()) return;
    // 3 más cercanos con pesos 1/d²
    std::vector<std::pair<double, size_t>> order;
    for (size_t i = 0; i < entries.size(); ++i) {
        const double dx = entries[i].x - px, dy = entries[i].y - py;
        order.push_back({dx * dx + dy * dy, i});
    }
    std::sort(order.begin(), order.end());
    const size_t n = std::min<size_t>(3, order.size());
    if (order[0].first < 1e-12) { entries[order[0].second].clip->sample(t01 * entries[order[0].second].clip->duration, out); return; }
    double total = 0.0;
    for (size_t i = 0; i < n; ++i) total += 1.0 / order[i].first;
    Pose acc, tmp;
    double accW = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const Entry& e = entries[order[i].second];
        const double w = (1.0 / order[i].first) / total;
        tmp = bind;
        e.clip->sample(t01 * e.clip->duration, tmp);
        if (i == 0) { acc = tmp; accW = w; }
        else { blendPoses(acc, tmp, w / (accW + w), acc); accW += w; }
    }
    out = acc;
}

void applyAdditive(Pose& base, const Pose& add, const Pose& ref, double weight) {
    for (size_t i = 0; i < base.size() && i < add.size() && i < ref.size(); ++i) {
        base[i].t = qmath::add(base[i].t, qmath::scale(qmath::sub(add[i].t, ref[i].t), weight));
        const Quat delta = (add[i].r * ref[i].r.inverse()).normalized();
        base[i].r = (Quat::nlerp(Quat(), delta, weight) * base[i].r).normalized();
    }
}

int StateMachine::addState(const std::string& n, std::function<void(double, Pose&)> e, double d) {
    states_.push_back({n, std::move(e), d});
    return static_cast<int>(states_.size()) - 1;
}
void StateMachine::addTransition(int f, int t, std::function<bool()> c, double fade) {
    transitions_.push_back({f, t, std::move(c), fade});
}
void StateMachine::start(int s) { current_ = s; target_ = -1; time_ = 0.0; }

void StateMachine::update(double dt, const Pose& bind, Pose& out) {
    out = bind;
    if (current_ < 0) return;
    time_ += dt;
    if (target_ < 0) {
        for (const Transition& tr : transitions_) {
            if (tr.from == current_ && tr.condition && tr.condition()) {
                target_ = tr.to; targetTime_ = 0.0; fade_ = 0.0; fadeTotal_ = std::max(1e-4, tr.fade);
                break;
            }
        }
    }
    const State& cur = states_[current_];
    Pose a = bind;
    cur.evaluate(time_ / std::max(1e-6, cur.duration), a);
    if (target_ < 0) { out = a; return; }
    targetTime_ += dt; fade_ += dt;
    const State& nxt = states_[target_];
    Pose b = bind;
    nxt.evaluate(targetTime_ / std::max(1e-6, nxt.duration), b);
    const double w = std::min(1.0, fade_ / fadeTotal_);
    const double smooth = w * w * (3.0 - 2.0 * w);
    blendPoses(a, b, smooth, out);
    if (w >= 1.0) { current_ = target_; time_ = targetTime_; target_ = -1; }
}

TwoBoneResult solveTwoBone(const Vec3& root, const Vec3& mid, const Vec3& end, const Vec3& target, const Vec3& pole) {
    return solveTwoBoneLengths(root, qmath::length(qmath::sub(mid, root)), qmath::length(qmath::sub(end, mid)),
                               target, pole);
}

TwoBoneResult solveTwoBoneLengths(const Vec3& root, double l1, double l2, const Vec3& target, const Vec3& pole) {
    Vec3 toT = qmath::sub(target, root);
    double d = qmath::length(toT);
    const bool reachable = d <= l1 + l2 - 1e-9 && d >= std::abs(l1 - l2) + 1e-9;
    const double dc = std::max(std::abs(l1 - l2) + 1e-6, std::min(l1 + l2 - 1e-6, d));
    const Vec3 dir = qmath::normalize(toT, Vec3(0, -1, 0));
    // Ley de cosenos: distancia a lo largo del eje y altura del codo.
    const double a = (l1 * l1 - l2 * l2 + dc * dc) / (2.0 * dc);
    const double h = std::sqrt(std::max(0.0, l1 * l1 - a * a));
    // Dirección perpendicular hacia el polo.
    Vec3 toPole = qmath::sub(pole, root);
    Vec3 perp = qmath::sub(toPole, qmath::scale(dir, qmath::dot(toPole, dir)));
    perp = qmath::normalize(perp, qmath::normalize(qmath::cross(dir, Vec3(1, 0, 0)), Vec3(0, 0, 1)));
    TwoBoneResult r;
    r.mid = qmath::add(qmath::add(root, qmath::scale(dir, a)), qmath::scale(perp, h));
    r.end = qmath::add(root, qmath::scale(dir, dc));
    r.reached = reachable;
    return r;
}

bool solveFabrik(std::vector<Vec3>& p, const Vec3& target, int iterations, double tol) {
    const size_t n = p.size();
    if (n < 2) return false;
    std::vector<double> len(n - 1);
    double total = 0.0;
    for (size_t i = 0; i + 1 < n; ++i) { len[i] = qmath::length(qmath::sub(p[i + 1], p[i])); total += len[i]; }
    const Vec3 root = p[0];
    if (qmath::length(qmath::sub(target, root)) > total) {          // fuera de alcance: estira hacia el objetivo
        const Vec3 dir = qmath::normalize(qmath::sub(target, root));
        for (size_t i = 1; i < n; ++i) p[i] = qmath::add(p[i - 1], qmath::scale(dir, len[i - 1]));
        return false;
    }
    for (int it = 0; it < iterations; ++it) {
        if (qmath::length(qmath::sub(p[n - 1], target)) < tol) return true;
        p[n - 1] = target;
        for (size_t i = n - 1; i-- > 0;)
            p[i] = qmath::add(p[i + 1], qmath::scale(qmath::normalize(qmath::sub(p[i], p[i + 1])), len[i]));
        p[0] = root;
        for (size_t i = 1; i < n; ++i)
            p[i] = qmath::add(p[i - 1], qmath::scale(qmath::normalize(qmath::sub(p[i], p[i - 1])), len[i - 1]));
    }
    return qmath::length(qmath::sub(p[n - 1], target)) < tol * 10;
}

FootIK::Output FootIK::update(const Vec3& hips, const std::vector<Vec3>& planned, const std::vector<Vec3>& poles,
                              double legLength, double dt, const ProceduralFootPlacement::Raycast& ray) {
    Output out;
    std::vector<FootPlacement> placed(planned.size());
    double lowestDrop = 0.0;   // cuánto hay que bajar la cadera (negativo) para que el pie más bajo llegue
    for (size_t i = 0; i < planned.size() && i < placers_.size(); ++i) {
        placed[i] = placers_[i].update(hips, planned[i], dt, ray);
        if (placed[i].hasGround) lowestDrop = std::min(lowestDrop, placed[i].position.y - planned[i].y);
    }
    // La cadera sigue al pie más bajo; se suaviza para evitar saltos en cada peldaño.
    const double alpha = 1.0 - std::exp(-hipResponse * std::max(0.0, std::min(dt, 0.25)));
    hipOffset_ += (lowestDrop - hipOffset_) * alpha;
    out.hipOffsetY = hipOffset_;
    const Vec3 hip(hips.x, hips.y + hipOffset_, hips.z);
    for (size_t i = 0; i < planned.size() && i < placers_.size(); ++i) {
        TwoBoneResult r = solveTwoBoneLengths(hip, legLength * 0.5, legLength * 0.5, placed[i].position,
                                              i < poles.size() ? poles[i] : Vec3(0, 0, -1));
        out.feet.push_back({r.end, r.mid, placed[i].normal, placed[i].hasGround});
    }
    return out;
}

}  // namespace anim
