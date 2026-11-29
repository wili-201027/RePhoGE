#include "core/Engine.h"
#include <GLFW/glfw3.h>

int main() {
    Engine engine;
    if (!engine.init()) {
        return -1;
    }

    double previousTime = glfwGetTime();
    while (engine.isRunning()) {
        const double currentTime = glfwGetTime();
        const double deltaTime = currentTime - previousTime;
        previousTime = currentTime;

        engine.processInput(deltaTime);
        engine.update(deltaTime);
        engine.render();
    }

    return 0;
}
