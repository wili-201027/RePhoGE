#pragma once

#include "core/JsonValue.h"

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
    // Called on the engine thread for authenticated editor/widget/AI commands.
    // The returned JSON object is sent back to that client as a response payload.
    virtual rpge::json::Value onBridgeMessage(const rpge::json::Value&) {
        return rpge::json::Value::Object{{"type","error"},{"error","No game-layer bridge handler registered"}};
    }
    virtual void onShutdown() noexcept {}
};
