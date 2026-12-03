#include "editor/EditorInput.h"

#include "editor/EditorLayout.h"
#include "editor/EditorSession.h"
#include "scenes/Scene.h"

#include <GLFW/glfw3.h>

#include <cstddef>

namespace {
bool pressedEdge(GLFWwindow* window, int key, bool& wasDown) {
    const bool down = glfwGetKey(window, key) == GLFW_PRESS;
    const bool edge = down && !wasDown;
    wasDown = down;
    return edge;
}

bool contains(const EditorRect& rectangle, int x, int y) {
    return x >= rectangle.x && y >= rectangle.y &&
        x < rectangle.x + rectangle.width &&
        y < rectangle.y + rectangle.height;
}
}

void EditorInput::updateCursorMode(GLFWwindow* window, Scene& scene) {
    if (cursorModeConfigured_ && cursorModeEditorActive_ == active_) return;

    glfwSetInputMode(
        window, GLFW_CURSOR,
        active_ ? GLFW_CURSOR_NORMAL : GLFW_CURSOR_DISABLED);
    if (glfwRawMouseMotionSupported()) {
        glfwSetInputMode(
            window, GLFW_RAW_MOUSE_MOTION,
            active_ ? GLFW_FALSE : GLFW_TRUE);
    }
    scene.setCameraMouseLookEnabled(!active_);
    cursorModeEditorActive_ = active_;
    cursorModeConfigured_ = true;
}

bool EditorInput::process(GLFWwindow* window, Scene& scene, EditorSession& session) {
    if (!window) return false;
    if (active_ && !bound_) {
        if (session.ready() || session.loadDemo()) {
            scene.setMap(TestMap::OpenLighting);
            scene.setEditorEnvironment(&session.world().environment);
        } else {
            scene.setEditorEnvironment(nullptr);
        }
        bound_ = true;
        glfwSetWindowTitle(window, "RePhoGE | DREAMCORE World Editor");
    }

    if (pressedEdge(window, GLFW_KEY_F2, toggleWasDown_)) {
        active_ = !active_;
        if (active_) {
            if (session.ready() || session.loadDemo()) {
                scene.setMap(TestMap::OpenLighting);
                scene.setEditorEnvironment(&session.world().environment);
            } else {
                scene.setEditorEnvironment(nullptr);
            }
            bound_ = true;
        } else {
            scene.setEditorEnvironment(nullptr);
            bound_ = false;
        }
        glfwSetWindowTitle(
            window, active_ ? "RePhoGE | DREAMCORE Editor"
                            : "RePhoGE | Game View");
    }

    updateCursorMode(window, scene);
    if (!active_) return false;
    if (!session.ready()) return true;

    const bool mouseDown =
        glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    const bool mousePressed = mouseDown && !leftMouseWasDown_;
    leftMouseWasDown_ = mouseDown;
    if (mousePressed) {
        int windowWidth = 0;
        int windowHeight = 0;
        int framebufferWidth = 0;
        int framebufferHeight = 0;
        glfwGetWindowSize(window, &windowWidth, &windowHeight);
        glfwGetFramebufferSize(window, &framebufferWidth, &framebufferHeight);
        if (windowWidth > 0 && windowHeight > 0 &&
            framebufferWidth > 0 && framebufferHeight > 0) {
            double cursorX = 0.0;
            double cursorY = 0.0;
            glfwGetCursorPos(window, &cursorX, &cursorY);
            const int framebufferX = static_cast<int>(
                cursorX * framebufferWidth / windowWidth);
            const int framebufferY = static_cast<int>(
                cursorY * framebufferHeight / windowHeight);
            const EditorLayout layout =
                EditorLayout::compute(framebufferWidth, framebufferHeight);
            if (layout.actionButtonsVisible &&
                contains(layout.addLightButton, framebufferX, framebufferY)) {
                session.addPointLight();
            } else if (layout.actionButtonsVisible &&
                       contains(layout.removeButton, framebufferX, framebufferY)) {
                session.removeSelected();
            } else if (layout.actionButtonsVisible &&
                       contains(layout.saveButton, framebufferX, framebufferY)) {
                session.save();
            } else if (contains(
                           layout.hierarchy, framebufferX, framebufferY)) {
                const double rowStart =
                    layout.hierarchy.y + 30.0 * layout.scale;
                const double rowHeight = 17.0 * layout.scale;
                if (framebufferY >= rowStart) {
                    const std::size_t row = static_cast<std::size_t>(
                        (framebufferY - rowStart) / rowHeight);
                    session.select(row);
                }
            }
        }
    }

    if (pressedEdge(window, GLFW_KEY_UP, upWasDown_)) session.selectNext(-1);
    if (pressedEdge(window, GLFW_KEY_DOWN, downWasDown_)) session.selectNext(1);
    if (pressedEdge(window, GLFW_KEY_A, addWasDown_)) session.addPointLight();
    if (pressedEdge(window, GLFW_KEY_X, removeWasDown_)) session.removeSelected();
    if (pressedEdge(window, GLFW_KEY_LEFT, leftWasDown_)) session.adjustSelected(-1.0);
    if (pressedEdge(window, GLFW_KEY_RIGHT, rightWasDown_)) session.adjustSelected(1.0);

    const bool controlDown =
        glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
        glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS;
    const bool saveDown = controlDown && glfwGetKey(window, GLFW_KEY_S) == GLFW_PRESS;
    if (saveDown && !saveWasDown_) session.save();
    saveWasDown_ = saveDown;
    return true;
}
