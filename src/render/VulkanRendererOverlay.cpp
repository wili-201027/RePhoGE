#include "render/VulkanRendererOverlay.h"

#include "editor/EditorLayout.h"
#include "editor/EditorOverlay.h"


#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace VulkanRendererInternal {
namespace {
std::array<std::uint8_t, 7> glyphPattern(char character) {
    character = static_cast<char>(
        std::toupper(static_cast<unsigned char>(character)));
    switch (character) {
    case 'A': return {14,17,17,31,17,17,17};
    case 'B': return {30,17,17,30,17,17,30};
    case 'C': return {14,17,16,16,16,17,14};
    case 'D': return {30,17,17,17,17,17,30};
    case 'E': return {31,16,16,30,16,16,31};
    case 'F': return {31,16,16,30,16,16,16};
    case 'G': return {14,17,16,23,17,17,15};
    case 'H': return {17,17,17,31,17,17,17};
    case 'I': return {14,4,4,4,4,4,14};
    case 'J': return {7,2,2,2,18,18,12};
    case 'K': return {17,18,20,24,20,18,17};
    case 'L': return {16,16,16,16,16,16,31};
    case 'M': return {17,27,21,21,17,17,17};
    case 'N': return {17,25,21,19,17,17,17};
    case 'O': return {14,17,17,17,17,17,14};
    case 'P': return {30,17,17,30,16,16,16};
    case 'Q': return {14,17,17,17,21,18,13};
    case 'R': return {30,17,17,30,20,18,17};
    case 'S': return {15,16,16,14,1,1,30};
    case 'T': return {31,4,4,4,4,4,4};
    case 'U': return {17,17,17,17,17,17,14};
    case 'V': return {17,17,17,17,17,10,4};
    case 'W': return {17,17,17,21,21,21,10};
    case 'X': return {17,17,10,4,10,17,17};
    case 'Y': return {17,17,10,4,4,4,4};
    case 'Z': return {31,1,2,4,8,16,31};
    case '0': return {14,17,19,21,25,17,14};
    case '1': return {4,12,4,4,4,4,14};
    case '2': return {14,17,1,2,4,8,31};
    case '3': return {30,1,1,14,1,1,30};
    case '4': return {2,6,10,18,31,2,2};
    case '5': return {31,16,16,30,1,1,30};
    case '6': return {14,16,16,30,17,17,14};
    case '7': return {31,1,2,4,8,8,8};
    case '8': return {14,17,17,14,17,17,14};
    case '9': return {14,17,17,15,1,1,14};
    case ':': return {0,4,4,0,4,4,0};
    case '.': return {0,0,0,0,0,12,12};
    case '>': return {16,8,4,2,4,8,16};
    case '+': return {0,4,4,31,4,4,0};
    case '|': return {4,4,4,4,4,4,4};
    case '-': return {0,0,0,31,0,0,0};
    default: return {0,0,0,0,0,0,0};
    }
}

void appendScreenQuad(
    std::vector<Vertex>& output,
    double x0,
    double y0,
    double x1,
    double y1,
    std::uint32_t width,
    std::uint32_t height,
    const std::array<float, 3>& color) {
    const float left = static_cast<float>(2.0 * x0 / width - 1.0);
    const float right = static_cast<float>(2.0 * x1 / width - 1.0);
    const float top = static_cast<float>(2.0 * y0 / height - 1.0);
    const float bottom = static_cast<float>(2.0 * y1 / height - 1.0);
    const auto vertex = [&](float x, float y) {
        Vertex result = {};
        result.position[0] = x;
        result.position[1] = y;
        result.position[2] = 0.0f;
        result.normal[1] = 1.0f;
        result.color[0] = color[0];
        result.color[1] = color[1];
        result.color[2] = color[2];
        result.emissive = 1.0f;
        result.alpha = 1.0f;
        result.roomId = -1.0f;
        output.push_back(result);
    };
    vertex(left, top);
    vertex(right, top);
    vertex(right, bottom);
    vertex(left, top);
    vertex(right, bottom);
    vertex(left, bottom);
}

void appendScreenText(
    std::vector<Vertex>& output,
    const std::string& text,
    double x,
    double y,
    double pixelSize,
    std::uint32_t width,
    std::uint32_t height,
    const std::array<float, 3>& color,
    double maxX = std::numeric_limits<double>::infinity()) {
    double cursor = x;
    for (char character : text) {
        if (cursor + pixelSize * 5.0 > maxX) break;
        const auto pattern = glyphPattern(character);
        for (int row = 0; row < 7; ++row) {
            for (int column = 0; column < 5; ++column) {
                if ((pattern[row] & (1u << (4 - column))) == 0) continue;
                const double left = cursor + column * pixelSize;
                const double top = y + row * pixelSize;
                appendScreenQuad(
                    output, left, top, left + pixelSize, top + pixelSize,
                    width, height, color);
            }
        }
        cursor += pixelSize * 6.0;
    }
}


} // namespace

std::vector<Vertex> buildOverlayMesh(
    const rpge::render::RenderSnapshot& snapshot,
    int fps,
    std::uint32_t width,
    std::uint32_t height,
    const std::string& extraStatus,
    const EditorOverlayModel* editorOverlay,
    bool showFps) {
    std::vector<Vertex> vertices;
    const std::array<float, 3> textColor = {0.91f, 0.95f, 0.99f};
    if (editorOverlay && editorOverlay->visible) {
        const EditorLayout layout = EditorLayout::compute(
            static_cast<int>(width), static_cast<int>(height));
        const double scale = layout.scale;
        const double fontSize = 1.5 * scale;
        const double padding = 8.0 * scale;
        const double panelHeaderHeight = 22.0 * scale;
        const double rowHeight = 17.0 * scale;
        const std::array<float, 3> panel = {0.060f, 0.075f, 0.098f};
        const std::array<float, 3> toolbar = {0.035f, 0.050f, 0.073f};
        const std::array<float, 3> accent = {0.105f, 0.36f, 0.51f};
        const std::array<float, 3> selectedRow = {0.075f, 0.17f, 0.24f};
        const std::array<float, 3> button = {0.075f, 0.15f, 0.21f};
        const std::array<float, 3> viewportHeader = {0.047f, 0.067f, 0.091f};

        appendScreenQuad(
            vertices, layout.toolbar.x, layout.toolbar.y,
            layout.toolbar.x + layout.toolbar.width,
            layout.toolbar.y + layout.toolbar.height,
            width, height, toolbar);
        appendScreenQuad(
            vertices, layout.hierarchy.x, layout.hierarchy.y,
            layout.hierarchy.x + layout.hierarchy.width,
            layout.hierarchy.y + layout.hierarchy.height,
            width, height, panel);
        appendScreenQuad(
            vertices, layout.inspector.x, layout.inspector.y,
            layout.inspector.x + layout.inspector.width,
            layout.inspector.y + layout.inspector.height,
            width, height, panel);
        appendScreenQuad(
            vertices, layout.footer.x, layout.footer.y,
            layout.footer.x + layout.footer.width,
            layout.footer.y + layout.footer.height,
            width, height, toolbar);
        appendScreenQuad(
            vertices, layout.hierarchy.x, layout.hierarchy.y,
            layout.hierarchy.x + layout.hierarchy.width,
            layout.hierarchy.y + panelHeaderHeight,
            width, height, accent);
        appendScreenQuad(
            vertices, layout.inspector.x, layout.inspector.y,
            layout.inspector.x + layout.inspector.width,
            layout.inspector.y + panelHeaderHeight,
            width, height, accent);
        appendScreenQuad(
            vertices, layout.viewportPanel.x, layout.viewportPanel.y,
            layout.viewportPanel.x + layout.viewportPanel.width,
            layout.viewport.y,
            width, height, viewportHeader);

        appendScreenText(
            vertices, "REPHOGE  /  DREAMCORE",
            12.0 * scale, 11.0 * scale, 1.8 * scale,
            width, height, textColor,
            layout.actionButtonsVisible
                ? layout.addLightButton.x - 12.0 * scale
                : layout.toolbar.width - 236.0 * scale);
        if (layout.actionButtonsVisible) {
            const auto drawButton = [&](const EditorRect& rectangle,
                                        const std::string& label) {
                appendScreenQuad(
                    vertices, rectangle.x, rectangle.y,
                    rectangle.x + rectangle.width,
                    rectangle.y + rectangle.height,
                    width, height, button);
                const double labelWidth = label.size() * 6.0 * 1.25 * scale;
                appendScreenText(
                    vertices, label,
                    rectangle.x + (rectangle.width - labelWidth) * 0.5,
                    rectangle.y + (rectangle.height - 7.0 * 1.25 * scale) * 0.5,
                    1.25 * scale, width, height, textColor,
                    rectangle.x + rectangle.width - 4.0 * scale);
            };
            drawButton(layout.addLightButton, "ADD LIGHT");
            drawButton(layout.removeButton, "DELETE");
            drawButton(layout.saveButton, "SAVE");
        }
        appendScreenText(
            vertices, "ESC EXIT",
            std::max(8.0 * scale,
                     layout.toolbar.width - 228.0 * scale),
            11.0 * scale, 1.5 * scale, width, height, textColor,
            layout.toolbar.width - 8.0 * scale);
        appendScreenText(
            vertices,
            "WORLD HIERARCHY (" +
                std::to_string(editorOverlay->hierarchy.size()) + ")",
            layout.hierarchy.x + padding,
            layout.hierarchy.y + 6.0 * scale,
            fontSize, width, height, textColor,
            layout.hierarchy.x + layout.hierarchy.width - padding);
        appendScreenText(
            vertices,
            showFps ? "VIEWPORT | " + std::to_string(fps) + " FPS" : "VIEWPORT",
            layout.viewportPanel.x + padding,
            layout.viewportPanel.y + 7.0 * scale,
            fontSize, width, height, textColor,
            layout.viewportPanel.x + layout.viewportPanel.width - padding);
        appendScreenText(
            vertices, "INSPECTOR",
            layout.inspector.x + padding,
            layout.inspector.y + 6.0 * scale,
            fontSize, width, height, textColor,
            layout.inspector.x + layout.inspector.width - padding);

        const double rowStart = layout.hierarchy.y + 30.0 * scale;
        const std::size_t visibleObjects = std::min(
            editorOverlay->hierarchy.size(),
            static_cast<std::size_t>(std::max(
                0, static_cast<int>(
                    (layout.hierarchy.height - 38.0 * scale) / rowHeight))));
        for (std::size_t index = 0; index < visibleObjects; ++index) {
            const double rowY = rowStart + index * rowHeight;
            const bool selected = index == editorOverlay->selectedIndex;
            if (selected) {
                appendScreenQuad(
                    vertices,
                    layout.hierarchy.x + 4.0 * scale,
                    rowY - 2.0 * scale,
                    layout.hierarchy.x + layout.hierarchy.width - 4.0 * scale,
                    rowY + rowHeight - 1.0 * scale,
                    width, height, selectedRow);
            }
            appendScreenText(
                vertices, editorOverlay->hierarchy[index],
                layout.hierarchy.x + padding, rowY,
                fontSize, width, height, textColor,
                layout.hierarchy.x + layout.hierarchy.width - padding);
        }

        const double inspectorStart = layout.inspector.y + 30.0 * scale;
        const double inspectorRowHeight = 18.0 * scale;
        const std::size_t visibleProperties = std::min(
            editorOverlay->inspector.size(),
            static_cast<std::size_t>(std::max(
                0, static_cast<int>(
                    (layout.inspector.height - 38.0 * scale) /
                    inspectorRowHeight))));
        for (std::size_t index = 0; index < visibleProperties; ++index) {
            appendScreenText(
                vertices, editorOverlay->inspector[index],
                layout.inspector.x + padding,
                inspectorStart + index * inspectorRowHeight,
                fontSize, width, height, textColor,
                layout.inspector.x + layout.inspector.width - padding);
        }

        {
            const double border = 2.0 * scale;
            const EditorRect& view = layout.viewport;
            appendScreenQuad(
                vertices,
                view.x - border, view.y - border,
                view.x + view.width + border, view.y,
                width, height, accent);
            appendScreenQuad(
                vertices,
                view.x - border, view.y + view.height,
                view.x + view.width + border,
                view.y + view.height + border,
                width, height, accent);
            appendScreenQuad(
                vertices, view.x - border, view.y,
                view.x, view.y + view.height,
                width, height, accent);
            appendScreenQuad(
                vertices, view.x + view.width, view.y,
                view.x + view.width + border, view.y + view.height,
                width, height, accent);
        }
        appendScreenText(
            vertices, editorOverlay->status,
            12.0 * scale, layout.footer.y + 9.0 * scale,
            1.35 * scale, width, height, textColor,
            layout.footer.width - 8.0 * scale);
    } else {
        const std::array<float, 3> panel = {0.025f, 0.035f, 0.055f};
        const std::uint32_t panelWidth = std::min<std::uint32_t>(width - 16, 1040);
        const std::uint32_t panelHeight = snapshot.helpVisible ? 110 : 25;
        appendScreenQuad(
            vertices, 8, 8, 8 + panelWidth, 8 + panelHeight,
            width, height, panel);

        const std::string status =
            (showFps ? "FPS " + std::to_string(fps) + " | " : std::string()) +
            "MAP " + snapshot.zoneName + " | VIEW " +
            snapshot.debugViewName + extraStatus;
        appendScreenText(
            vertices, status, 14, 12, 1.5, width, height, textColor);
    }
    if (!(editorOverlay && editorOverlay->visible)) {
        double hudY = snapshot.helpVisible ? 120.0 : 40.0;
        for (const std::string& line : snapshot.hudLines) {
            appendScreenText(
                vertices, line, 14, hudY, 2.5, width, height, textColor);
            hudY += 26.0;
        }
    }
    if (!(editorOverlay && editorOverlay->visible) && snapshot.helpVisible) {
        appendScreenText(
            vertices, "F1 HIDE | WASD MOVE | MOUSE LOOK",
            14, 34, 1.5, width, height, textColor);
        appendScreenText(
            vertices, "SPACE UP | CTRL DOWN | BRACKETS EXPOSURE | ESC EXIT",
            14, 50, 1.5, width, height, textColor);
        appendScreenText(
            vertices,
            "PBR: ROUGHNESS / METAL | HEIGHT / MASK / TRANSMISSION | HDR + ACES",
            14, 66, 1.5, width, height, textColor);
        appendScreenText(
            vertices, "1 PORTALS | 2 OPEN | F FOG | F7 TAAU | F8 FXAA",
            14, 82, 1.5, width, height, textColor);
        appendScreenText(
            vertices, "TAAU SPLIT: INPUT LEFT | RESOLVED RIGHT | MOTION MAGENTA = INVALID",
            14, 98, 1.5, width, height, textColor);
    }
    return vertices;
}


} // namespace VulkanRendererInternal
