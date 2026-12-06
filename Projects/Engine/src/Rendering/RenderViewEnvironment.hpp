/// @file    RenderViewEnvironment.hpp
/// @brief   ビューの環境照明とプローブを準備する。
/// @author  Hasegawa Jin
/// @date    2026-12-05
#pragma once
#include <Engine/Scene/Components/Environment/EnvironmentLightComponent.hpp>

namespace fbzz::renderer {
class ResourceManager;
struct RenderSettings;
struct RenderPassHandles;
struct RenderViewResources;
}
namespace fbzz::scene { struct RenderPassContext; }


namespace fbzz::scene::render_view_detail {

void ResolveViewIblTextures(renderer::ResourceManager& resources, const renderer::RenderSettings& settings,
    renderer::RenderPassHandles& handles);
void PrepareViewEnvironment(RenderPassContext& context, renderer::RenderViewResources& view,
    IblSource iblSource, float screenAoStrength, float screenContactShadowStrength);

}
