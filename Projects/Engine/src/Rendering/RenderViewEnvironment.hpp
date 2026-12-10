/// @file    RenderViewEnvironment.hpp
/// @brief   ビューの環境照明とプローブを準備する。
/// @author  Hasegawa Jin
/// @date    2026-12-05
#pragma once
#include <Engine/Scene/Components/Environment/EnvironmentLightComponent.hpp>

namespace fbzz::renderer {
class ResourceManager;
struct RenderSettings;
struct RenderEnvironmentState;
struct RenderViewResources;
}
namespace fbzz::scene { struct RenderViewInputs; }


namespace fbzz::scene::render_view_detail {

void ResolveViewIblTextures(renderer::ResourceManager& resources, const renderer::RenderSettings& settings,
    renderer::RenderEnvironmentState& environment);
void PrepareViewEnvironment(RenderViewInputs& context, renderer::RenderViewResources& view,
    IblSource iblSource, float screenAoStrength, float screenContactShadowStrength);

}
