/// @file    ResourceManager.cpp
/// @brief   Renderer リソース管理の窓口 (ResourceManager) の生成・破棄と、生存中の Manager の台帳。
/// @author  Hasegawa Jin
/// @date    2026-05-22
/// @note 実装は責務ごとに分かれている: 登録簿 (ResourceManagerRegistry.cpp)、生成と読み込み (ResourceManagerCreation.cpp)、
/// @note       寿命 (ResourceManagerLifetime.cpp)、組み込み資源 (ResourceManagerBuiltins.cpp)、診断 (ResourceManagerDiagnostics.cpp)。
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

namespace {
ResourceManager* s_activeResourceManager = nullptr;
std::atomic<uint64_t> s_resourceManagerInstanceId{0};
bool s_managerRegistryAlive = true;
struct ManagerRegistry {
    std::unordered_map<uint64_t, ResourceManager*> instances;
    ~ManagerRegistry() { s_managerRegistryAlive = false; }
};
/// @note GPU ハンドルを保持せず、終了した Manager の非所有参照を引かないための描画スレッド専用台帳。
std::unordered_map<uint64_t, ResourceManager*>& LiveResourceManagers()
{
    static ManagerRegistry registry;
    return registry.instances;
}
} // namespace

/// @note テクスチャが占めるバイト数の概算。
/// @note ITexture が公開するのは寸法だけでフォーマット/ミップ数はバックエンドの内側にあるため、
/// @note       RGBA8 換算で近似する。Analysis パネルが知りたいのは «どの用途が増え続けているか» で
/// @note       GPU 実測値ではない。ブロック圧縮 DDS は過大に、HDR/ミップ付きは過小に出る。
std::size_t ResourceManager::EstimateTextureBytes(const ITexture& texture, std::size_t bytesPerTexel)
{
    return static_cast<std::size_t>(texture.GetWidth())
         * static_cast<std::size_t>(texture.GetHeight())
         * static_cast<std::size_t>(texture.GetDepth())
         * bytesPerTexel;
}

ResourceManager::ResourceManager(IRenderer& renderer)
    : m_renderer(renderer)
{
    m_instanceId = s_resourceManagerInstanceId.fetch_add(1, std::memory_order_relaxed) + 1;
    assert(m_instanceId != 0 && "Resource manager identity exhausted");
    m_shaders.m_owner = m_instanceId;
    m_textures.m_owner = m_instanceId;
    m_skyLightingTextures.m_owner = m_instanceId;
    m_buffers.m_owner = m_instanceId;
    m_constantBuffers.m_owner = m_instanceId;
    m_pipelineStates.m_owner = m_instanceId;
    m_renderTargets.m_owner = m_instanceId;
    m_structuredBuffers.m_owner = m_instanceId;
    m_accelerationStructures.m_owner = m_instanceId;
    LiveResourceManagers().emplace(m_instanceId, this);
    s_activeResourceManager = this;
}

ResourceManager::~ResourceManager()
{
    prepared_skinning_detail::InvalidateResourceOwner(m_instanceId);
    if (!m_rendererDetached) {
        m_renderer.WaitForCpuFrame();
    }
    LiveResourceManagers().erase(m_instanceId);
    // 解放より先に数える理由: ReleaseOwnedResourcesForShutdown() は台帳ごと畳むため、
    // 後で数えると常に 0 になる (以前はここが逆で、報告が出ることは無かった)。
    LogLiveDebugResources();
    if (!m_rendererDetached) {
        ReleaseAllResourceOwners();
        ReleaseOwnedResourcesForShutdown();
    }

    if (s_activeResourceManager == this) {
        s_activeResourceManager = nullptr;
    }
}

RenderResources& ResourceManager::Rendering()
{
    if (!m_renderResources) {
        m_renderResources = std::make_unique<RenderResources>(*this);
    }
    return *m_renderResources;
}

ResourceManager* ResourceManager::Active()
{
    return s_activeResourceManager;
}

ResourceManager* ResourceManager::FindOwner(uint64_t owner)
{
    // 関数 static の GPU キャッシュは台帳より遅く破棄され得る。終了済みの台帳へ触れない。
    if (!s_managerRegistryAlive || owner == 0) {
        return nullptr;
    }
    const auto& instances = LiveResourceManagers();
    const auto found = instances.find(owner);
    return found == instances.end() ? nullptr : found->second;
}

ResourceManager* FindLiveResourceManager(uint64_t instanceId)
{
    return ResourceManager::FindOwner(instanceId);
}

} // namespace fbzz::renderer
