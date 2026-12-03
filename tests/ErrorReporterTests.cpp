#include "core/ErrorReporter.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

int main() {
    const std::filesystem::path originalDirectory =
        std::filesystem::current_path();
    const std::filesystem::path temporaryDirectory =
        std::filesystem::temp_directory_path() /
        ("RePhoGE-ErrorReporterTests-" +
         std::to_string(std::chrono::steady_clock::now()
                            .time_since_epoch()
                            .count()));
    std::filesystem::create_directories(temporaryDirectory);

#ifdef _WIN32
    const char* oldValue = std::getenv("LOCALAPPDATA");
    const std::string originalLocalAppData = oldValue ? oldValue : "";
    _putenv_s("LOCALAPPDATA", temporaryDirectory.string().c_str());
#else
    std::filesystem::current_path(temporaryDirectory);
#endif

    ErrorReporter::logInfo("test startup");
    const std::string reportPath = ErrorReporter::writeFailureReport(
        "unit test", "expected diagnostic detail");

#ifdef _WIN32
    _putenv_s("LOCALAPPDATA", originalLocalAppData.c_str());
#else
    std::filesystem::current_path(originalDirectory);
#endif

    std::ifstream reportFile(reportPath);
    const std::string report(
        (std::istreambuf_iterator<char>(reportFile)),
        std::istreambuf_iterator<char>());
#ifdef _WIN32
    const std::filesystem::path logPath =
        temporaryDirectory / "RePhoGE" / "Logs" / "RePhoGE.log";
#else
    const std::filesystem::path logPath =
        temporaryDirectory / "Logs" / "RePhoGE.log";
#endif
    std::ifstream logFile(logPath);
    const std::string log(
        (std::istreambuf_iterator<char>(logFile)),
        std::istreambuf_iterator<char>());
    const bool reportWritten =
        std::filesystem::exists(reportPath) &&
        report.find("expected diagnostic detail") != std::string::npos;
    const bool logWritten =
        log.find("INFO test startup") != std::string::npos &&
        log.find("ERROR [unit test] expected diagnostic detail") !=
            std::string::npos;

    reportFile.close();
    logFile.close();
    std::error_code cleanupError;
    std::filesystem::remove_all(temporaryDirectory, cleanupError);
    assert(!cleanupError);
    assert(reportWritten);
    assert(logWritten);
}
