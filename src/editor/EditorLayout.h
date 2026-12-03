#pragma once

#include <algorithm>
#include <cmath>

struct EditorRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

struct EditorLayout {
    EditorRect toolbar;
    EditorRect hierarchy;
    EditorRect viewportPanel;
    EditorRect viewport;
    EditorRect inspector;
    EditorRect footer;
    EditorRect addLightButton;
    EditorRect removeButton;
    EditorRect saveButton;
    float scale = 1.0f;
    bool actionButtonsVisible = false;

    static EditorLayout compute(int width, int height) {
        const int safeWidth = std::max(width, 1);
        const int safeHeight = std::max(height, 1);
        EditorLayout layout;
        layout.scale = static_cast<float>(std::clamp(
            std::min(
                static_cast<double>(safeWidth) / 1280.0,
                static_cast<double>(safeHeight) / 720.0),
            0.75,
            2.0));
        if (safeWidth < 16 || safeHeight < 16) {
            layout.toolbar = {0, 0, safeWidth, safeHeight};
            layout.viewportPanel = {0, 0, safeWidth, safeHeight};
            layout.viewport = {0, 0, safeWidth, safeHeight};
            layout.inspector = {safeWidth, 0, 0, safeHeight};
            layout.footer = {0, safeHeight, safeWidth, 0};
            return layout;
        }

        const auto scaled = [scale = layout.scale](int value) {
            return std::max(1, static_cast<int>(std::lround(value * scale)));
        };
        const int margin = std::min(
            scaled(8), std::max(0, (safeWidth - 3) / 4));
        const int toolbarHeight = std::min(scaled(48), safeHeight);
        const int footerHeight = std::min(scaled(32), safeHeight);
        const int panelY = std::min(toolbarHeight + margin, safeHeight);
        const int panelHeight = std::max(1, safeHeight - panelY - footerHeight - margin);
        const int availablePanelWidth = std::max(0, safeWidth - 4 * margin - 1);
        const int sideWidth = std::min(
            scaled(280), std::max(1, availablePanelWidth / 4));
        const int leftX = margin;
        const int rightX = std::max(leftX, safeWidth - sideWidth - margin);
        const int leftWidth = std::min(sideWidth, std::max(1, rightX - leftX - margin));
        const int centerX = leftX + leftWidth + margin;
        const int centerRight = std::max(centerX + 1, rightX - margin);
        const int centerWidth = std::max(1, centerRight - centerX);
        const int viewportHeader = std::min(scaled(24), panelHeight);
        const int border = scaled(2);
        const int viewportX = centerX + border;
        const int viewportY = panelY + viewportHeader;
        const int viewportWidth = std::max(1, centerWidth - 2 * border);
        const int viewportHeight = std::max(
            1, panelHeight - viewportHeader - border);

        layout.toolbar = {0, 0, safeWidth, toolbarHeight};
        layout.hierarchy = {leftX, panelY, leftWidth, panelHeight};
        layout.viewportPanel = {centerX, panelY, centerWidth, panelHeight};
        layout.viewport = {viewportX, viewportY, viewportWidth, viewportHeight};
        layout.inspector = {rightX, panelY, sideWidth, panelHeight};
        layout.footer = {0, safeHeight - footerHeight, safeWidth, footerHeight};
        const int buttonWidth = scaled(96);
        const int buttonHeight = scaled(32);
        const int buttonGap = scaled(8);
        const int rightHintWidth = scaled(220);
        const int buttonGroupWidth = 3 * buttonWidth + 2 * buttonGap;
        layout.actionButtonsVisible =
            safeWidth >= scaled(920) &&
            safeWidth >= buttonGroupWidth + rightHintWidth + scaled(320);
        if (layout.actionButtonsVisible) {
            const int startX =
                safeWidth - margin - rightHintWidth - buttonGroupWidth;
            const int buttonY = std::max(0, (toolbarHeight - buttonHeight) / 2);
            layout.addLightButton = {
                startX, buttonY, buttonWidth, buttonHeight};
            layout.removeButton = {
                startX + buttonWidth + buttonGap,
                buttonY, buttonWidth, buttonHeight};
            layout.saveButton = {
                startX + 2 * (buttonWidth + buttonGap),
                buttonY, buttonWidth, buttonHeight};
        }
        return layout;
    }
};
