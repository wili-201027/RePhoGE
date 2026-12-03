#pragma once

#include <string>

namespace ErrorReporter {

enum class Choice {
    Exit,
    Restart,
    OpenReport
};

void logInfo(const std::string& message);
std::string writeFailureReport(
    const std::string& stage,
    const std::string& message);
Choice showFailureDialog(
    const std::string& stage,
    const std::string& message,
    const std::string& reportPath);
bool restartApplication();
void openReport(const std::string& path);

}
