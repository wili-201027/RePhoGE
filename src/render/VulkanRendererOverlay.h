#pragma once

#include "render/VulkanRendererTypes.h"

#include <cstdint>
#include <string>
#include <vector>

class Scene;
struct EditorOverlayModel;

namespace VulkanRendererInternal {

std::vector<Vertex> buildOverlayMesh(
    const Scene& scene,
    int fps,
    std::uint32_t width,
    std::uint32_t height,
    const std::string& extraStatus,
    const EditorOverlayModel* editorOverlay);

}
