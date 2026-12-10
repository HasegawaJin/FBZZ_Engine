/// @file    RenderDecalMaterials.hpp
/// @brief   デカールの材質解決と描画資源を設定する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Features/Geometry/Effects/DecalResources.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderDecalInput.hpp>

namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::scene { struct DecalComponent; }

namespace fbzz::scene::decal_extraction_detail {

struct DecalMaterialBinding;
void BeginDecalMaterialPass();
DecalMaterialBinding* ResolveDecalMaterial(renderer::ResourceManager& resources,
                                           const DecalComponent& decal);
void BindCustomDecalMaterial(renderer::ResourceManager& resources, DecalMaterialBinding& binding,
    const DecalComponent& decal, renderer::RenderDecalInput& input);
void BindBuiltInDecalMaterial(renderer::ResourceManager& resources, const renderer::DecalResources& decalResources,
    const DecalComponent& decal, renderer::RenderDecalInput& input);

} // namespace fbzz::scene::decal_extraction_detail
