#pragma once
// Acústica 3D: atenuación, Doppler, reverb por tamaño de sala (Sabine),
// oclusión por AABBs y PROPAGACIÓN A TRAVÉS DE PORTALES (el sonido de la sala
// remota se oye por el portal como una fuente virtual). Incluye DSP real
// (Freeverb y lowpass de un polo) y una interfaz de backend de audio.
#include "Systems/PortalSystem.h"
#include "math/Quat.h"

#include <cstddef>
#include <vector>

namespace acoustics {

enum class Rolloff { Inverse, Linear, Exponential };

struct Listener { Vec3 position; Vec3 forward{0, 0, -1}; Vec3 up{0, 1, 0}; Vec3 velocity; };
struct Source {
    Vec3 position, velocity;
    double volume = 1.0;
    double refDistance = 1.0, maxDistance = 60.0, rolloffFactor = 1.0;
    Rolloff model = Rolloff::Inverse;
    double dopplerFactor = 1.0;
};
struct Room { int id = 0; Vec3 min, max; double absorption = 0.2; };   // absorción media 0..1
struct Occluder { Vec3 min, max; double transmission = 0.15; double lowpassHz = 900.0; };

struct ReverbParams { double rt60 = 0.0, decay = 0.0, wet = 0.0, preDelay = 0.0; };

struct Result {
    double gain = 0.0;          // ganancia lineal total
    double lowpassHz = 22000.0; // corte por oclusión
    double dopplerPitch = 1.0;
    double reverbSend = 0.0;    // 0..1 (lo que se manda a la reverb de la sala del oyente)
    double pan = 0.0;           // -1 izquierda .. +1 derecha
    double delaySeconds = 0.0;  // retardo de propagación
    bool occluded = false;
    bool viaPortal = false;
};

class AcousticScene {
public:
    double speedOfSound = 343.0;
    std::vector<Room> rooms;
    std::vector<Occluder> occluders;
    const PortalSystem* portals = nullptr;   // opcional: activa la propagación por portales

    Result evaluate(const Listener& listener, const Source& source) const;
    ReverbParams reverbAt(const Vec3& position) const;   // según la sala que contiene el punto
    static double attenuation(const Source& s, double distance);
    static double sabineRt60(const Vec3& size, double absorption, double speed = 343.0);

private:
    Result evaluatePath(const Listener& l, const Vec3& sourcePos, const Vec3& sourceVel, const Source& s) const;
    bool segmentBlocked(const Vec3& a, const Vec3& b, double& transmission, double& lowpass) const;
};

// ------------------------------ DSP ----------------------------------------
class OnePoleLowpass {
public:
    void setCutoff(double hz, double sampleRate);
    float process(float x) { z_ += a_ * (x - z_); return z_; }
    void reset() { z_ = 0.0f; }
private:
    float a_ = 1.0f, z_ = 0.0f;
};

class Reverb {
public:
    explicit Reverb(double sampleRate = 48000.0);
    void configure(const ReverbParams& p);   // rt60 -> feedback de los combs
    void process(float* data, std::size_t count);   // mono, in-place (mezcla dry/wet)
    void reset();
private:
    struct Comb { std::vector<float> buf; std::size_t idx = 0; float store = 0.0f; };
    struct AllPass { std::vector<float> buf; std::size_t idx = 0; };
    std::vector<Comb> combs_;
    std::vector<AllPass> allpass_;
    std::vector<float> preDelay_;
    std::size_t preIdx_ = 0;
    double sampleRate_;
    float feedback_ = 0.8f, damp_ = 0.3f, wet_ = 0.3f;
};

// Backend de dispositivo (miniaudio/WASAPI/ALSA...) implementado fuera del motor.
class IAudioBackend {
public:
    virtual ~IAudioBackend() = default;
    virtual bool open(int sampleRate, int channels) = 0;
    virtual void submit(const float* interleaved, std::size_t frames) = 0;
    virtual void close() = 0;
};

}  // namespace acoustics
