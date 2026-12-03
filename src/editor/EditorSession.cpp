#include "editor/EditorSession.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace {
std::filesystem::path executableDirectory() {
#ifdef _WIN32
    std::wstring executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(
        nullptr, &executable[0], static_cast<DWORD>(executable.size()));
    if (length == 0 || length >= executable.size()) return {};
    executable.resize(length);
    return std::filesystem::path(executable).parent_path();
#elif defined(__linux__)
    std::string executable(4096, '\0');
    const ssize_t length = readlink(
        "/proc/self/exe", &executable[0], executable.size());
    if (length <= 0 ||
        static_cast<std::size_t>(length) >= executable.size()) {
        return {};
    }
    executable.resize(static_cast<std::size_t>(length));
    return std::filesystem::path(executable).parent_path();
#else
    return {};
#endif
}
}

bool EditorSession::load(const std::string& path) {
    if (!world_.load(path)) {
        status_ = "LOAD FAILED";
        return false;
    }
    loadedPath_ = path;
    selectedIndex_ = 0;
    status_ = "WORLD LOADED";
    return true;
}

bool EditorSession::loadDemo() {
    std::vector<std::filesystem::path> candidates;
    const std::filesystem::path binaryDirectory = executableDirectory();
    if (!binaryDirectory.empty()) {
        candidates.push_back(
            binaryDirectory / "Project" / "Content" / "Demo" / "DREAMCORE.world");
    }
    candidates.emplace_back("Project/Content/Demo/DREAMCORE.world");
    candidates.emplace_back("../Project/Content/Demo/DREAMCORE.world");
    candidates.emplace_back("../../Project/Content/Demo/DREAMCORE.world");

    for (const std::filesystem::path& path : candidates) {
        std::ifstream file(path);
        if (file.good()) return load(path.string());
    }
    status_ = "DREAMCORE WORLD NOT FOUND";
    return false;
}

bool EditorSession::save() {
    if (loadedPath_.empty() || !world_.save(loadedPath_)) {
        status_ = "SAVE FAILED";
        return false;
    }
    status_ = "WORLD SAVED";
    return true;
}

bool EditorSession::selectNext(int direction) {
    const std::vector<World::ObjectInfo> entries = objects();
    if (entries.empty() || direction == 0) return false;
    const std::size_t count = entries.size();
    const std::size_t next = direction > 0
        ? (selectedIndex_ + 1) % count
        : (selectedIndex_ + count - 1) % count;
    return select(next);
}

bool EditorSession::select(std::size_t index) {
    const std::vector<World::ObjectInfo> entries = objects();
    if (index >= entries.size()) return false;
    selectedIndex_ = index;
    status_ = "SELECTED " + entries[index].name;
    return true;
}

bool EditorSession::addPointLight() {
    std::string objectName;
    for (unsigned int index = 1; index < 10000; ++index) {
        objectName = "EditorPointLight" + std::to_string(index);
        if (world_.addObject("PointLight", objectName)) {
            const bool configured =
                world_.setObjectProperty(objectName, "position", "82 2 0") &&
                world_.setObjectProperty(objectName, "room", "8") &&
                world_.setObjectProperty(objectName, "intensity", "5");
            if (!configured) {
                world_.removeObject(objectName);
                status_ = "POINT LIGHT SETUP FAILED";
                return false;
            }
            const std::vector<World::ObjectInfo> entries = world_.objects();
            for (std::size_t index = 0; index < entries.size(); ++index) {
                if (entries[index].name == objectName) {
                    selectedIndex_ = index;
                    break;
                }
            }
            status_ = "POINT LIGHT ADDED";
            return true;
        }
    }
    status_ = "POINT LIGHT LIMIT REACHED";
    return false;
}

bool EditorSession::removeSelected() {
    const World::ObjectInfo selected = selectedObject();
    if (selected.name.empty() || !world_.removeObject(selected.name)) {
        status_ = "NOTHING TO REMOVE";
        return false;
    }
    const std::size_t count = world_.objects().size();
    selectedIndex_ = count == 0 ? 0 : selectedIndex_ % count;
    status_ = "OBJECT REMOVED";
    return true;
}

bool EditorSession::adjustSelected(double direction) {
    const World::ObjectInfo selected = selectedObject();
    if (selected.name.empty() || direction == 0.0) return false;
    const std::string propertyName =
        selected.kind == World::ObjectKind::Fog ? "density" : "intensity";
    const std::vector<Property> properties = world_.objectProperties(selected.name);
    for (const Property& property : properties) {
        if (property.name != propertyName) continue;
        double current = 0.0;
        if (!reflect::parseDouble(property.get(), current)) break;
        const double step = selected.kind == World::ObjectKind::Fog ? 0.05 : 0.25;
        if (world_.setObjectProperty(
                selected.name, propertyName, reflect::fmt(current + step * direction))) {
            status_ = propertyName == "density" ? "FOG DENSITY UPDATED"
                                                 : "LIGHT INTENSITY UPDATED";
            return true;
        }
        break;
    }
    status_ = "SELECTED OBJECT HAS NO ADJUSTABLE VALUE";
    return false;
}

World::ObjectInfo EditorSession::selectedObject() const {
    const std::vector<World::ObjectInfo> entries = objects();
    if (selectedIndex_ >= entries.size()) return {};
    return entries[selectedIndex_];
}

std::vector<Property> EditorSession::selectedProperties() {
    const World::ObjectInfo selected = selectedObject();
    return selected.name.empty() ? std::vector<Property>()
                                 : world_.objectProperties(selected.name);
}
