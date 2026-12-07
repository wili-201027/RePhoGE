#include "modules/acoustics/Acoustics.h"

#include <algorithm>
#include <cmath>

namespace acoustics {
namespace {
constexpr double PI = 3.14159265358979323846;

// Segmento contra AABB (slabs). Devuelve true si intersecta.
bool segmentAabb(const Vec3& a, const Vec3& b, const Vec3& mn, const Vec3& mx) {
    const double o[3] = {a.x, a.y, a.z}, d[3] = {b.x - a.x, b.y - a.y, b.z - a.z};
    const double lo[3] = {mn.x, mn.y, mn.z}, hi[3] = {mx.x, mx.y, mx.z};
    double t0 = 0.0, t1 = 1.0;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) < 1e-12) { if (o[i] < lo[i] || o[i] > hi[i]) return false; continue; }
        double ta = (lo[i] - o[i]) / d[i], tb = (hi[i] - o[i]) / d[i];
        if (ta > tb) std::swap(ta, tb);
        t0 = std::max(t0, ta); t1 = std::min(t1, tb);
        if (t0 > t1) return false;
    }
    return true;
}
}  // namespace

double AcousticScene::attenuation(const Source& s, double distance) {
    const double ref = std::max(1e-6, s.refDistance);
    const double d = std::max(ref, std::min(distance, s.maxDistance));
    switch (s.model) {
    case Rolloff::Linear:
        return std::max(0.0, 1.0 - s.rolloffFactor * (d - ref) / std::max(1e-6, s.maxDistance - ref));
    case Rolloff::Exponential: return std::pow(d / ref, -s.rolloffFactor);
    default: return ref / (ref + s.rolloffFactor * (d - ref));
    }
}

double AcousticScene::sabineRt60(const Vec3& size, double absorption, double) {
    const double v = size.x * size.y * size.z;
    const double area = 2.0 * (size.x * size.y + size.y * size.z + size.x * size.z);
    return 0.161 * v / std::max(1e-6, area * std::max(1e-3, absorption));
}

ReverbParams AcousticScene::reverbAt(const Vec3& p) const {
    for (const Room& r : rooms) {
        if (p.x < r.min.x || p.x > r.max.x || p.y < r.min.y || p.y > r.max.y || p.z < r.min.z || p.z > r.max.z) continue;
        const Vec3 size(r.max.x - r.min.x, r.max.y - r.min.y, r.max.z - r.min.z);
        ReverbParams out;
        out.rt60 = std::min(8.0, sabineRt60(size, r.absorption));
        out.decay = out.rt60;
        // Salas grandes y poco absorbentes: más húmedas; preDelay ~ distancia a la pared media.
        out.wet = std::max(0.05, std::min(0.6, 0.15 + 0.08 * out.rt60));
        out.preDelay = std::min(0.08, 0.5 * std::cbrt(size.x * size.y * size.z) / speedOfSound);
        return out;
    }
    return {};
}

bool AcousticScene::segmentBlocked(const Vec3& a, const Vec3& b, double& transmission, double& lowpass) const {
    bool blocked = false;
    transmission = 1.0; lowpass = 22000.0;
    for (const Occluder& o : occluders) {
        if (!segmentAabb(a, b, o.min, o.max)) continue;
        blocked = true;
        transmission *= o.transmission;
        lowpass = std::min(lowpass, o.lowpassHz);
    }
    return blocked;
}

Result AcousticScene::evaluatePath(const Listener& l, const Vec3& pos, const Vec3& vel, const Source& s) const {
    Result r;
    const Vec3 sl = qmath::sub(l.position, pos);     // fuente -> oyente
    const double dist = qmath::length(sl);
    r.gain = s.volume * attenuation(s, dist);
    r.delaySeconds = dist / speedOfSound;
    if (dist > 1e-9) {
        const double vls = qmath::dot(sl, l.velocity) / dist, vss = qmath::dot(sl, vel) / dist;
        const double c = speedOfSound, f = s.dopplerFactor;
        const double num = c - std::max(-c * 0.99, std::min(c * 0.99, f * vls));
        const double den = c - std::max(-c * 0.99, std::min(c * 0.99, f * vss));
        r.dopplerPitch = num / den;
        const Vec3 right = qmath::normalize(qmath::cross(l.forward, l.up), Vec3(1, 0, 0));
        r.pan = std::max(-1.0, std::min(1.0, -qmath::dot(sl, right) / dist));   // la fuente a la derecha => +1
    }
    return r;
}

Result AcousticScene::evaluate(const Listener& l, const Source& s) const {
    Result best = evaluatePath(l, s.position, s.velocity, s);
    double trans = 1.0, lp = 22000.0;
    best.occluded = segmentBlocked(l.position, s.position, trans, lp);
    if (best.occluded) { best.gain *= trans; best.lowpassHz = lp; }

    // Reverb: más húmeda cuanto más lejos y cuanto más tapada está la fuente.
    const ReverbParams rv = reverbAt(l.position);
    auto send = [&](const Result& r, double dist) {
        const double d = std::min(1.0, dist / std::max(1.0, s.maxDistance));
        return std::min(1.0, rv.wet * (0.4 + 0.6 * d) + (r.occluded ? 0.15 : 0.0));
    };
    best.reverbSend = rv.wet > 0.0 ? send(best, qmath::length(qmath::sub(l.position, s.position))) : 0.0;

    if (!portals) return best;
    // Caminos por portal: el oyente delante del portal i oye el mundo delante del portal j = i^1.
    for (std::size_t i = 0; i < 2; ++i) {
        const std::size_t j = i ^ 1u;
        const Portal& entry = portals->portal(i);
        const double c = std::cos(entry.yaw), sn = std::sin(entry.yaw);
        auto local = [&](const Vec3& p) {
            const double dx = p.x - entry.center.x, dz = p.z - entry.center.z;
            return Vec3(c * dx - sn * dz, p.y - entry.center.y, sn * dx + c * dz);
        };
        const Vec3 virt = portals->mapPosition(s.position, j);           // posición aparente de la fuente
        const Vec3 la = local(l.position), lb = local(virt);
        if (la.z <= 0.0 || lb.z > 0.0 || std::abs(la.z - lb.z) < 1e-9) continue;    // debe cruzar el plano
        const double f = la.z / (la.z - lb.z);
        if (std::abs(la.x + (lb.x - la.x) * f) > entry.halfWidth ||
            std::abs(la.y + (lb.y - la.y) * f) > entry.halfHeight) continue;       // fuera de la abertura
        const Vec3 virtVel = portals->mapDirection(s.velocity, j);
        Result via = evaluatePath(l, virt, virtVel, s);
        via.viaPortal = true;
        via.reverbSend = rv.wet > 0.0 ? send(via, qmath::length(qmath::sub(l.position, virt))) : 0.0;
        // Tramo oyente->portal puede estar tapado también.
        double t2 = 1.0, lp2 = 22000.0;
        const Vec3 hit(l.position.x + (virt.x - l.position.x) * f, l.position.y + (virt.y - l.position.y) * f,
                       l.position.z + (virt.z - l.position.z) * f);
        if (segmentBlocked(l.position, hit, t2, lp2)) { via.gain *= t2; via.lowpassHz = lp2; via.occluded = true; }
        if (via.gain > best.gain) best = via;
    }
    return best;
}

// ------------------------------ DSP ----------------------------------------
void OnePoleLowpass::setCutoff(double hz, double sr) {
    const double x = 1.0 - std::exp(-2.0 * PI * std::max(1.0, std::min(hz, sr * 0.49)) / sr);
    a_ = static_cast<float>(x);
}

Reverb::Reverb(double sampleRate) : sampleRate_(sampleRate) {
    static const int combTune[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
    static const int apTune[4] = {556, 441, 341, 225};
    const double k = sampleRate / 44100.0;
    for (int t : combTune) { Comb c; c.buf.assign(static_cast<std::size_t>(t * k) + 1, 0.0f); combs_.push_back(c); }
    for (int t : apTune) { AllPass a; a.buf.assign(static_cast<std::size_t>(t * k) + 1, 0.0f); allpass_.push_back(a); }
    preDelay_.assign(static_cast<std::size_t>(sampleRate * 0.1) + 1, 0.0f);
}

void Reverb::configure(const ReverbParams& p) {
    // feedback para que un comb de ~30 ms decaiga 60 dB en rt60: g = 10^(-3*T/rt60).
    const double T = 0.0253;   // retardo medio de los combs (s)
    feedback_ = p.rt60 > 0.05 ? static_cast<float>(std::pow(10.0, -3.0 * T / p.rt60)) : 0.0f;
    feedback_ = std::min(feedback_, 0.985f);
    wet_ = static_cast<float>(std::max(0.0, std::min(1.0, p.wet)));
    damp_ = 0.25f;
    const std::size_t pd = static_cast<std::size_t>(std::max(0.0, std::min(0.099, p.preDelay)) * sampleRate_);
    preIdx_ = 0;
    std::fill(preDelay_.begin(), preDelay_.end(), 0.0f);
    preDelay_.resize(std::max<std::size_t>(pd + 1, 1), 0.0f);
}

void Reverb::reset() {
    for (Comb& c : combs_) { std::fill(c.buf.begin(), c.buf.end(), 0.0f); c.store = 0.0f; }
    for (AllPass& a : allpass_) std::fill(a.buf.begin(), a.buf.end(), 0.0f);
    std::fill(preDelay_.begin(), preDelay_.end(), 0.0f);
}

void Reverb::process(float* data, std::size_t count) {
    for (std::size_t n = 0; n < count; ++n) {
        const float dry = data[n];
        float in = preDelay_[preIdx_];
        preDelay_[preIdx_] = dry * 0.015f;
        preIdx_ = (preIdx_ + 1) % preDelay_.size();
        float acc = 0.0f;
        for (Comb& c : combs_) {
            const float out = c.buf[c.idx];
            c.store = out * (1.0f - damp_) + c.store * damp_;
            c.buf[c.idx] = in + c.store * feedback_;
            c.idx = (c.idx + 1) % c.buf.size();
            acc += out;
        }
        for (AllPass& a : allpass_) {
            const float buffered = a.buf[a.idx];
            const float out = -acc + buffered;
            a.buf[a.idx] = acc + buffered * 0.5f;
            a.idx = (a.idx + 1) % a.buf.size();
            acc = out;
        }
        data[n] = dry * (1.0f - wet_ * 0.5f) + acc * wet_ * 20.0f;   // 0.015 de entrada compensado
    }
}

}  // namespace acoustics
