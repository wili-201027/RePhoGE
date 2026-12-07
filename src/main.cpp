#include "core/Engine.h"
#include "core/ErrorReporter.h"

#include <GLFW/glfw3.h>

#include <exception>
#include <iostream>
#include <string>

namespace {
int reportFailure(const std::string& stage, const std::string& message) {
    const std::string reportPath =
        ErrorReporter::writeFailureReport(stage, message);
    const ErrorReporter::Choice choice =
        ErrorReporter::showFailureDialog(stage, message, reportPath);
    if (choice == ErrorReporter::Choice::Restart) {
        if (ErrorReporter::restartApplication()) return 0;
        ErrorReporter::showFailureDialog(
            "reinicio",
            "Windows no pudo reiniciar RePhoGE. El informe original sigue "
            "disponible en:\n" + reportPath,
            reportPath);
    } else if (choice == ErrorReporter::Choice::OpenReport) {
        ErrorReporter::openReport(reportPath);
    }
    return 1;
}
}

int main(int argc, char** argv) {
    const bool smokeTest =
        argc > 1 && std::string(argv[1]) == "--smoke-test";
    try {
        Engine engine;
        if (!engine.init()) {
            if (smokeTest) return 1;
            return reportFailure("initialization", "Engine initialization failed.");
        }
        ErrorReporter::logInfo("Application started");

        if (smokeTest) {
            constexpr double frameDelta = 1.0 / 60.0;
            for (int frame = 0; frame < 3; ++frame) {
                engine.processInput(frameDelta);
                engine.update(frameDelta);
                engine.render();
            }
            return 0;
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
        ErrorReporter::logInfo("Application closed normally");
    } catch (const std::exception& error) {
        if (smokeTest) {
            std::cerr << "Vulkan smoke test failed: " << error.what()
                      << std::endl;
            return 1;
        }
        return reportFailure("runtime", error.what());
    } catch (...) {
        if (smokeTest) {
            std::cerr << "Vulkan smoke test failed with an unknown exception."
                      << std::endl;
            return 1;
        }
        return reportFailure("runtime", "Unknown non-standard exception.");
    }
    return 0;
}
