#include "modules/acoustics/Acoustics.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>

using namespace acoustics;

int main() {
    AcousticScene scene;
    Listener ls; ls.position = Vec3(0, 1.5, 0);
    Source src; src.position = Vec3(0, 1.5, -10);   // delante (forward = -Z)

    // Atenuación inversa: 1/d
    Result r = scene.evaluate(ls, src);
    assert(std::abs(r.gain - 0.1) < 1e-9);
    assert(std::abs(r.delaySeconds - 10.0 / 343.0) < 1e-9);
    assert(std::abs(r.pan) < 1e-9);
    Source lin = src; lin.model = Rolloff::Linear; lin.maxDistance = 20.0;
    assert(std::abs(scene.evaluate(ls, lin).gain - (1.0 - 9.0 / 19.0)) < 1e-9);
    Source farAway = src; farAway.position = Vec3(0, 1.5, -500); farAway.model = Rolloff::Linear;
    assert(scene.evaluate(ls, farAway).gain == 0.0);

    // Pan: fuente a la derecha
    Source right = src; right.position = Vec3(5, 1.5, 0);
    assert(scene.evaluate(ls, right).pan > 0.99);

    // Doppler: la fuente se acerca a 34.3 m/s => c/(c-34.3) = 1.1111
    Source mover = src; mover.velocity = Vec3(0, 0, 34.3);
    assert(std::abs(scene.evaluate(ls, mover).dopplerPitch - 1.0 / 0.9) < 1e-9);
    mover.velocity = Vec3(0, 0, -34.3);
    assert(scene.evaluate(ls, mover).dopplerPitch < 1.0);

    // Sabine: 10x4x8, alpha=0.2 -> 0.161*320/(304*0.2)
    assert(std::abs(AcousticScene::sabineRt60(Vec3(10, 4, 8), 0.2) - 0.161 * 320.0 / (304.0 * 0.2)) < 1e-9);
    Room small{0, Vec3(-2, 0, -2), Vec3(2, 3, 2), 0.5};
    Room hall{1, Vec3(-20, 0, -40), Vec3(20, 12, -3), 0.1};
    scene.rooms = {small, hall};
    assert(scene.reverbAt(Vec3(0, 1, 0)).rt60 < scene.reverbAt(Vec3(0, 1, -20)).rt60);
    assert(scene.reverbAt(Vec3(100, 0, 0)).rt60 == 0.0);

    // Oclusión: una pared entre ambos baja la ganancia y el corte.
    scene.rooms.clear();
    Result clear = scene.evaluate(ls, src);
    scene.occluders.push_back({Vec3(-5, 0, -6), Vec3(5, 4, -5), 0.1, 700.0});
    Result blocked = scene.evaluate(ls, src);
    assert(blocked.occluded && std::abs(blocked.gain - clear.gain * 0.1) < 1e-9);
    assert(blocked.lowpassHz == 700.0);

    // Portales: oyente delante del portal 0 (z=-5), fuente delante del portal 1 (x=5, mirando +X).
    PortalSystem portals;
    scene.occluders.clear();
    Listener pl; pl.position = Vec3(0, 1.5, -3); pl.forward = Vec3(0, 0, -1);
    Source far; far.position = Vec3(8, 1.5, 0);
    scene.occluders.push_back({Vec3(3, 0, -30), Vec3(4, 6, 30), 0.02, 500.0});   // pared entre ambos
    Result wall = scene.evaluate(pl, far);
    assert(wall.occluded && !wall.viaPortal);
    scene.portals = &portals;
    Result viaPortal = scene.evaluate(pl, far);
    assert(viaPortal.viaPortal);
    assert(viaPortal.gain > wall.gain * 5.0);                 // se oye mucho mejor por el portal
    assert(std::abs(viaPortal.pan) < 0.2);                   // aparece justo delante, a través del portal
    // Si el oyente no ve la abertura (lateral al portal), no hay camino.
    Listener off = pl; off.position = Vec3(20, 1.5, -3);
    assert(!scene.evaluate(off, far).viaPortal);

    // DSP: lowpass atenúa alternancia Nyquist; reverb deja cola tras un impulso y decae.
    OnePoleLowpass lp; lp.setCutoff(500.0, 48000.0);
    float peak = 0.0f;
    for (int i = 0; i < 2000; ++i) peak = std::max(peak, std::abs(lp.process(i & 1 ? 1.0f : -1.0f)));
    assert(peak < 0.1f);
    Reverb rev(48000.0);
    ReverbParams rp{1.5, 1.5, 0.5, 0.01};
    rev.configure(rp);
    std::vector<float> buf(48000 * 3, 0.0f);
    buf[0] = 1.0f;
    rev.process(buf.data(), buf.size());
    double early = 0.0, mid = 0.0, late = 0.0;
    for (int i = 2000; i < 6000; ++i) early += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
    for (int i = 48000; i < 52000; ++i) mid += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
    for (int i = 140000; i < 144000; ++i) late += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
    assert(early > 0.0 && mid > 0.0);
    assert(late < mid && mid < early);
    for (float v : buf) assert(std::isfinite(v));
    std::cout << "AcousticsTests OK\n";
}
