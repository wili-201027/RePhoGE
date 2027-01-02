#pragma once

#include "render/VulkanRendererTypes.h"
#include "render/RenderSnapshot.h"

#include <cstdint>
#include <string>
#include <vector>

struct EditorOverlayModel;

namespace VulkanRendererInternal {

std::vector<Vertex> buildOverlayMesh(
    const rpge::render::RenderSnapshot& snapshot,
    int fps,
    std::uint32_t width,
    std::uint32_t height,
    const std::string& extraStatus,
    const EditorOverlayModel* editorOverlay,
    bool showFps = true);

}
