/// @file    ResourceManagerBuiltins.cpp
/// @brief   ResourceManager の組み込み資源: 白テクスチャとエラー材質。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note どちらも使う時に作り、Reset でスロットの世代が進んだら次の取得で作り直す。
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include "../Geometry/PreparedSkinningBackend.hpp"
#include <Graphics/Renderer/Diagnostics/RenderCpuTrace.hpp>
#include "ResourceManagerLifetime.hpp"
#include "../Materials/MaterialTransferPayload.hpp"
#include "Buffers/BufferStateReadScope.hpp"
#include <Graphics/Renderer/Shaders/BuiltinShader.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Renderer/Resources/AssetPathService.hpp>
#include <cstdint>
#include <functional>
#include <Graphics/Renderer/Geometry/Mesh.hpp>
#include <Graphics/Renderer/Resources/Buffers/IBuffer.hpp>
#include <Graphics/Renderer/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/Renderer/State/IPipelineState.hpp>
#include <Graphics/Renderer/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/RendererFactory.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <Core/Logger/Logger.hpp>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstring>
#include <tuple>
#include <utility>

namespace fbzz::renderer {

Material* ResourceManager::GetErrorMaterial(bool skinned)
{
    auto& material = skinned ? m_skinnedErrorMaterial : m_surfaceErrorMaterial;
    if (!material) {
        material = std::make_unique<Material>();
    }
    material->shaderPath = skinned ? ERROR_SKINNED_SHADER : ERROR_SURFACE_SHADER;
    material->shader = LoadShader(material->shaderPath);
    return Get(material->shader) ? material.get() : nullptr;
}

ResourceHandle<TextureTag> ResourceManager::GetWhiteTexture()
{
    // Reset() はスロットの世代を進めるため、控えたハンドルの生死で作り直しを判断する。
    if (Get(m_whiteTexture) == nullptr) {
        static constexpr uint8_t kWhite[4] = { 255, 255, 255, 255 };
        m_whiteTexture = CreateTexture(kWhite, 1, 1);
    }
    return m_whiteTexture;
}

} // namespace fbzz::renderer
