#pragma once

class Scene;
class InputState;

// Implement this interface in a project-specific C++ class. The Engine owns
// the layer and guarantees one onInit/onShutdown pair for a successfully
// initialized layer. Simulation callbacks run on the engine thread.
class IGameLayer {
public:
    virtual ~IGameLayer() = default;
    virtual void onInit(Scene&) {}
    virtual void onInput(const InputState&) {}
    virtual void onUpdate(Scene&, double /*frameDelta*/) {}
    virtual void onFixedUpdate(Scene&, double /*fixedDelta*/) {}
    virtual void onRender(Scene&) {}
    virtual void onShutdown() noexcept {}
};
