/// @file    ResourceManagerLifetime.cpp
/// @brief   ResourceManager の寿命: 持ち主の登録、Reset、描画先の切り離しと終了時の解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 持ち主 (IGpuResourceOwner) への通知は「逆順で解放 → 全資源の破棄と世代の更新 → 登録順で作成」。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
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

void ResourceManager::PrepareRendererShutdown()
{
    if (m_rendererDetached) {
        return;
    }
    prepared_skinning_detail::InvalidateResourceOwner(m_instanceId);
    m_renderer.WaitForCpuFrame();
    ReleaseAllResourceOwners();
    ReleaseOwnedResourcesForShutdown();
    m_rendererDetached = true;
}

void ResourceManager::ReleaseRenderView(uint32_t key)
{
    if (m_renderResources) {
        m_renderResources->ReleaseView(key);
    }
}

bool ResourceEpoch::IsCurrent(const ResourceManager& resources) const
{
    return *this == resources.CurrentEpoch();
}

void ResourceManager::Reset()
{
    prepared_skinning_detail::InvalidateResourceOwner(m_instanceId);
    // 持ち主へ先に解放を通知する。ハンドルが有効なうちに返させ、旧い実体を持ち越させない。
    ReleaseAllResourceOwners();
    // 所有リソースを全て手放し、ResourceHandle の gen を進めて旧ハンドルを無効化する。
    // 描画状態も破棄し、旧デバイスのハンドルやビュー履歴を次の描画へ持ち越さない。
    ReleaseOwnedResourcesForShutdown();
    ++m_resetVersion;
    FBZZ_LOG_INFO("ResourceManager: reset renderer resources (version=%llu)",
                  static_cast<unsigned long long>(m_resetVersion));
    // 新しい世代の資源を登録順に作り直す。通知中に持ち主が増えても今回の対象には含めない。
    const std::vector<IGpuResourceOwner*> owners = m_resourceOwners;
    for (IGpuResourceOwner* owner : owners) {
        owner->CreateResources(*this);
    }
}

void ResourceManager::RegisterResourceOwner(IGpuResourceOwner& owner)
{
    if (std::find(m_resourceOwners.begin(), m_resourceOwners.end(), &owner) != m_resourceOwners.end()) {
        return;
    }
    m_resourceOwners.push_back(&owner);
    owner.CreateResources(*this);
}

void ResourceManager::UnregisterResourceOwner(IGpuResourceOwner& owner)
{
    const auto found = std::find(m_resourceOwners.begin(), m_resourceOwners.end(), &owner);
    if (found == m_resourceOwners.end()) {
        return;
    }
    m_resourceOwners.erase(found);
    owner.ReleaseResources(*this);
}

IGpuResourceOwner* ResourceManager::FindOwnedSystem(std::type_index key) const
{
    const auto found = m_ownedSystems.find(key);
    return found == m_ownedSystems.end() ? nullptr : found->second.get();
}

void ResourceManager::AdoptOwnedSystem(std::type_index key, std::unique_ptr<IGpuResourceOwner> system)
{
    IGpuResourceOwner& owner = *system;
    m_ownedSystems[key] = std::move(system);
    RegisterResourceOwner(owner);
}

void ResourceManager::ReleaseAllResourceOwners()
{
    // 登録の逆順で返す。後から作った持ち主が先に作った持ち主の資源を使っていても壊れない。
    const std::vector<IGpuResourceOwner*> owners = m_resourceOwners;
    for (auto it = owners.rbegin(); it != owners.rend(); ++it) {
        (*it)->ReleaseResources(*this);
    }
}

void ResourceManager::ReleaseOwnedResourcesForShutdown()
{
    if (!m_renderer.IsRenderThread()) {
        m_renderer.ExecuteResourceOperation([&] { ReleaseOwnedResourcesForShutdown(); });
        return;
    }
    if (m_meshletGeometryCache) {
        m_meshletGeometryCache->Release(*this);
        m_meshletGeometryCache.reset();
    }
    m_renderResources.reset();
    // RenderTarget 由来の TextureTag は RT の SRV を参照するラッパーなので、
    // マップを先に消して shutdown 時の重複解放経路を断つ。
    m_renderTargetColors.clear();
    m_renderTargetDepths.clear();
    m_shaderCache.clear();
    m_shaderCapabilities.clear();
    m_textureCache.Clear();

    m_renderTargets.ReleaseOwnedForShutdown();
    m_accelerationStructures.ReleaseOwnedForShutdown();
    m_textures.ReleaseOwnedForShutdown();
    {
        std::lock_guard lock(m_skyLightingMutex);
        m_skyLightingTextures.ReleaseOwnedForShutdown();
    }
    m_buffers.ReleaseOwnedForShutdown();
    m_constantBuffers.ReleaseOwnedForShutdown();
    m_pipelineStates.ReleaseOwnedForShutdown();
    m_structuredBuffers.ReleaseOwnedForShutdown();
    m_shaders.ReleaseOwnedForShutdown();
    {
        std::lock_guard lock(m_bufferMetadataMutex);
        m_bufferMetadata.clear();
        m_bufferMetadata.resize(1);
    }
}

} // namespace fbzz::renderer
