#include "editor/EditorOverlay.h"

#include "editor/EditorSession.h"

#include <algorithm>
#include <cctype>
#include <string>

namespace {
std::string displayText(std::string text, std::size_t limit = 42) {
    for (char& character : text) {
        const unsigned char value = static_cast<unsigned char>(character);
        character = character == '_' ? ' '
                                     : static_cast<char>(std::toupper(value));
    }
    if (text.size() > limit) {
        text.resize(limit > 3 ? limit - 3 : limit);
        text += "...";
    }
    return text;
}
}

EditorOverlayModel EditorOverlay::build(EditorSession& session, bool active) {
    EditorOverlayModel model;
    model.visible = active;
    if (!active) return model;

    const std::vector<World::ObjectInfo> objects = session.objects();
    const std::size_t selectedIndex = session.selectedIndex();
    model.selectedIndex = selectedIndex;
    for (std::size_t index = 0; index < objects.size(); ++index) {
        const char* marker = index == selectedIndex ? "> " : "  ";
        model.hierarchy.push_back(
            std::string(marker) + displayText(objects[index].name, 27));
    }

    const World::ObjectInfo selected = session.selectedObject();
    if (!selected.name.empty()) {
        model.inspector.push_back("SELECTED " + displayText(selected.name, 18));
        model.inspector.push_back("TYPE " + displayText(selected.className, 22));
        const std::vector<Property> properties = session.selectedProperties();
        const char* preferred[] = {"position", "intensity", "density", "color", "room"};
        int shown = 0;
        for (const char* name : preferred) {
            for (const Property& property : properties) {
                if (property.name != name) continue;
                model.inspector.push_back(
                    displayText(property.name, 10) + " " +
                    displayText(property.get(), 16));
                ++shown;
                break;
            }
            if (shown >= 4) break;
        }
    }

    model.status = "STATUS " + displayText(session.status(), 34) +
        " | UP/DOWN SELECT  A ADD LIGHT  X REMOVE  LEFT/RIGHT EDIT  CTRL+S SAVE";
    return model;
}
