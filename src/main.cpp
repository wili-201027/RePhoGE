#include "core/Engine.h"
#include "core/ErrorReporter.h"

#include <GLFW/glfw3.h>

#include <exception>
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

int main() {
    try {
        Engine engine;
        if (!engine.init()) {
            return reportFailure("initialization", "Engine initialization failed.");
        }
        ErrorReporter::logInfo("Application started");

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
        return reportFailure("runtime", error.what());
    } catch (...) {
        return reportFailure("runtime", "Unknown non-standard exception.");
    }
    return 0;
}
