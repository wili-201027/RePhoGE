#pragma once

#include "world/world.h"

#include <cstddef>
#include <string>
#include <vector>

class EditorSession {
public:
    bool load(const std::string& path);
    bool loadDemo();
    bool save();

    bool selectNext(int direction);
    bool select(std::size_t index);
    bool addPointLight();
    bool removeSelected();
    bool adjustSelected(double direction);

    World& world() { return world_; }
    bool ready() const { return !loadedPath_.empty(); }
    const std::string& status() const { return status_; }
    const std::string& loadedPath() const { return loadedPath_; }
    std::vector<World::ObjectInfo> objects() const { return world_.objects(); }
    World::ObjectInfo selectedObject() const;
    std::vector<Property> selectedProperties();
    std::size_t selectedIndex() const { return selectedIndex_; }

private:
    World world_;
    std::string loadedPath_;
    std::string status_ = "READY";
    std::size_t selectedIndex_ = 0;
};
