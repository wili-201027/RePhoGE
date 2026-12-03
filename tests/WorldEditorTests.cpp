#include "editor/EditorOverlay.h"
#include "editor/EditorLayout.h"
#include "editor/EditorSession.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

#include <chrono>
#include <filesystem>
#include <string>

int main() {
    const std::filesystem::path originalDirectory =
        std::filesystem::current_path();
    const std::filesystem::path unrelatedDirectory =
        std::filesystem::temp_directory_path() /
        ("RePhoGE-EditorCwd-" +
         std::to_string(std::chrono::steady_clock::now()
                            .time_since_epoch()
                            .count()));
    std::filesystem::create_directories(unrelatedDirectory);
    std::filesystem::current_path(unrelatedDirectory);

    EditorSession editor;
    const bool demoLoadedFromExecutableDirectory = editor.loadDemo();
    std::filesystem::current_path(originalDirectory);
    std::error_code cleanupError;
    std::filesystem::remove_all(unrelatedDirectory, cleanupError);
    assert(!cleanupError);
    assert(demoLoadedFromExecutableDirectory);
    assert(editor.ready());
    assert(editor.objects().size() == 5);
    assert(editor.selectedObject().name == "DreamcoreSun");

    const EditorOverlayModel initialOverlay = EditorOverlay::build(editor, true);
    assert(initialOverlay.visible);
    assert(initialOverlay.hierarchy.size() == 5);
    assert(!initialOverlay.inspector.empty());
    assert(initialOverlay.selectedIndex == 0);
    assert(initialOverlay.status.find("CTRL+S SAVE") != std::string::npos);
    const EditorLayout layout = EditorLayout::compute(1280, 720);
    assert(layout.viewport.width > 0 && layout.viewport.height > 0);
    assert(layout.viewport.x >= layout.hierarchy.x + layout.hierarchy.width);
    assert(layout.viewport.x + layout.viewport.width <= layout.inspector.x);
    assert(layout.viewport.y + layout.viewport.height <= layout.footer.y);
    const EditorLayout compactLayout = EditorLayout::compute(640, 480);
    assert(compactLayout.viewport.x >=
           compactLayout.hierarchy.x + compactLayout.hierarchy.width);
    assert(compactLayout.viewport.x + compactLayout.viewport.width <=
           compactLayout.inspector.x);
    assert(compactLayout.viewport.y + compactLayout.viewport.height <=
           compactLayout.footer.y);
    const EditorLayout highDpiLayout = EditorLayout::compute(2560, 1440);
    assert(highDpiLayout.scale == 2.0f);
    assert(highDpiLayout.actionButtonsVisible);
    assert(highDpiLayout.viewport.width > layout.viewport.width);

    assert(editor.select(1));
    assert(editor.selectedIndex() == 1);
    assert(editor.selectedObject().name == "ImpactLaneLight");
    assert(!editor.select(100));
    assert(editor.select(0));

    assert(editor.selectNext(1));
    assert(editor.selectedObject().name == "ImpactLaneLight");
    assert(editor.adjustSelected(1.0));
    std::string intensity;
    assert(editor.world().find("ImpactLaneLight")->getProperty("intensity", intensity));
    double adjustedIntensity = 0.0;
    assert(reflect::parseDouble(intensity, adjustedIntensity));
    assert(adjustedIntensity == 12.25);

    assert(editor.addPointLight());
    assert(editor.selectedObject().name == "EditorPointLight1");
    const std::size_t countWithAddedLight = editor.objects().size();
    assert(editor.removeSelected());
    assert(editor.objects().size() + 1 == countWithAddedLight);

    const EditorOverlayModel hiddenOverlay = EditorOverlay::build(editor, false);
    assert(!hiddenOverlay.visible);
}
