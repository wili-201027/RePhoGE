#pragma once

struct GLFWwindow;
class EditorSession;
class Scene;

class EditorInput {
public:
    bool process(GLFWwindow* window, Scene& scene, EditorSession& session);
    bool active() const { return active_; }

private:
    void updateCursorMode(GLFWwindow* window, Scene& scene);

    bool active_ = true;
    bool bound_ = false;
    bool cursorModeConfigured_ = false;
    bool cursorModeEditorActive_ = false;
    bool leftMouseWasDown_ = false;
    bool toggleWasDown_ = false;
    bool upWasDown_ = false;
    bool downWasDown_ = false;
    bool addWasDown_ = false;
    bool removeWasDown_ = false;
    bool leftWasDown_ = false;
    bool rightWasDown_ = false;
    bool saveWasDown_ = false;
};
