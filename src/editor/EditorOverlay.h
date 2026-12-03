#pragma once

#include <cstddef>
#include <string>
#include <vector>

class EditorSession;

struct EditorOverlayModel {
    bool visible = false;
    std::size_t selectedIndex = 0;
    std::vector<std::string> hierarchy;
    std::vector<std::string> inspector;
    std::string status;
};

class EditorOverlay {
public:
    static EditorOverlayModel build(EditorSession& session, bool active);
};
