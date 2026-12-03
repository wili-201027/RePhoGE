#include "core/ErrorReporter.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

namespace {
std::tm localTime(std::time_t value) {
    std::tm result = {};
#ifdef _WIN32
    localtime_s(&result, &value);
#else
    localtime_r(&value, &result);
#endif
    return result;
}

std::string timestamp(const char* format) {
    const std::time_t now = std::chrono::system_clock::to_time_t(
        std::chrono::system_clock::now());
    const std::tm local = localTime(now);
    std::ostringstream result;
    result << std::put_time(&local, format);
    return result.str();
}

std::filesystem::path logDirectory() {
    std::error_code error;
    std::filesystem::path directory;
#ifdef _WIN32
    const char* localAppData = std::getenv("LOCALAPPDATA");
    if (localAppData && *localAppData) {
        directory = std::filesystem::path(localAppData) / "RePhoGE" / "Logs";
    }
#endif
    if (directory.empty()) {
        directory = std::filesystem::current_path(error) / "Logs";
        if (error) {
            error.clear();
            directory = std::filesystem::temp_directory_path(error) / "RePhoGE" / "Logs";
        }
    }
    std::filesystem::create_directories(directory, error);
    if (error) {
        std::cerr << "Could not create log directory " << directory.string()
                  << ": " << error.message() << '\n';
        error.clear();
        directory = std::filesystem::temp_directory_path(error) / "RePhoGE" / "Logs";
        if (!error) std::filesystem::create_directories(directory, error);
    }
    if (error) {
        std::cerr << "Could not create fallback log directory: "
                  << error.message() << '\n';
        return {};
    }
    return directory;
}

void appendLog(const std::string& entry) {
    const std::filesystem::path directory = logDirectory();
    if (directory.empty()) return;
    std::ofstream log(directory / "RePhoGE.log", std::ios::app);
    if (!log) {
        std::cerr << "Could not open RePhoGE.log in "
                  << directory.string() << '\n';
        return;
    }
    log << timestamp("%Y-%m-%d %H:%M:%S") << " " << entry << '\n';
}

#ifdef _WIN32
std::wstring toWide(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, nullptr, 0);
    if (size <= 0) {
        const int fallbackSize = MultiByteToWideChar(
            CP_ACP, 0, text.c_str(), -1, nullptr, 0);
        if (fallbackSize <= 0) return L"";
        std::wstring result(static_cast<std::size_t>(fallbackSize), L'\0');
        MultiByteToWideChar(
            CP_ACP, 0, text.c_str(), -1, &result[0], fallbackSize);
        result.resize(static_cast<std::size_t>(fallbackSize - 1));
        return result;
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, &result[0], size);
    result.resize(static_cast<std::size_t>(size - 1));
    return result;
}
#endif
}

namespace ErrorReporter {

void logInfo(const std::string& message) {
    appendLog("INFO " + message);
}

std::string writeFailureReport(
    const std::string& stage,
    const std::string& message) {
    std::ostringstream contents;
    contents << "RePhoGE error report\n"
             << "Time: " << timestamp("%Y-%m-%d %H:%M:%S") << '\n'
             << "Stage: " << stage << "\n\n"
             << message << '\n';
    const std::string report = contents.str();
    appendLog("ERROR [" + stage + "] " + message);

    const std::filesystem::path directory = logDirectory();
    if (directory.empty()) return {};
    const std::filesystem::path reportPath =
        directory / ("RePhoGE-error-" + timestamp("%Y%m%d-%H%M%S") + ".txt");
    std::ofstream file(reportPath);
    if (!file) {
        std::cerr << "Could not write error report to "
                  << reportPath.string() << '\n';
        return (directory / "RePhoGE.log").string();
    }
    file << report;
    return reportPath.string();
}

Choice showFailureDialog(
    const std::string& stage,
    const std::string& message,
    const std::string& reportPath) {
#ifdef _WIN32
    std::ostringstream text;
    text << "RePhoGE encontró un error durante " << stage << ":\n\n"
         << message << "\n\n";
    if (!reportPath.empty()) {
        text << "El informe de diagnóstico se guardó en:\n"
             << reportPath << "\n\n";
    } else {
        text << "No se pudo guardar el informe de diagnóstico.\n\n";
    }
    text << "Sí: reiniciar RePhoGE\n"
         << "No: abrir el informe\n"
         << "Cancelar: cerrar la aplicación";

    const std::wstring wideText = toWide(text.str());
    const int answer = MessageBoxW(
        nullptr,
        wideText.c_str(),
        L"RePhoGE - Error de aplicación",
        MB_YESNOCANCEL | MB_ICONERROR | MB_SETFOREGROUND | MB_TASKMODAL);
    if (answer == IDYES) return Choice::Restart;
    if (answer == IDNO) return Choice::OpenReport;
#else
    std::cerr << "RePhoGE error during " << stage << ":\n"
              << message << "\nReport: " << reportPath << '\n';
#endif
    return Choice::Exit;
}

bool restartApplication() {
#ifdef _WIN32
    std::wstring executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(
        nullptr, &executable[0], static_cast<DWORD>(executable.size()));
    if (length == 0 || length >= executable.size()) return false;
    executable.resize(length);

    std::wstring commandLine = L"\"" + executable + L"\"";
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    if (!CreateProcessW(
            executable.c_str(),
            &commandLine[0],
            nullptr,
            nullptr,
            FALSE,
            0,
            nullptr,
            nullptr,
            &startup,
            &process)) {
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
#else
    return false;
#endif
}

void openReport(const std::string& path) {
#ifdef _WIN32
    if (path.empty()) return;
    const std::wstring widePath = std::filesystem::path(path).wstring();
    const HINSTANCE result = ShellExecuteW(
        nullptr, L"open", widePath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<std::intptr_t>(result) <= 32) {
        MessageBoxW(
            nullptr,
            L"Windows no pudo abrir el informe de diagnóstico.",
            L"RePhoGE - Informe",
            MB_OK | MB_ICONWARNING | MB_TASKMODAL);
    }
#else
    (void)path;
#endif
}

}
