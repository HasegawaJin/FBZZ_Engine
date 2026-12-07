/// @file    ResourceManager.cpp
/// @brief   Renderer リソース管理の窓口 (ResourceManager) の生成・破棄と、描画状態 (RenderResources) の保持。
/// @author  Hasegawa Jin
/// @date    2026-05-22
/// @note 実装は責務ごとに分かれている: 登録簿 (ResourceRegistry.cpp)、寿命 (ResourceLifetime.cpp)、診断 (ResourceDiagnostics.cpp)、
/// @note       種類ごとの窓口 (TextureStore.cpp・ShaderLibrary.cpp・BufferStore.cpp・RenderTargetStore.cpp・PipelineStateStore.cpp)。
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>

namespace fbzz::renderer {

namespace {
ResourceManager* s_activeResourceManager = nullptr; ///< Application が初期化時に登録する唯一の Manager。
} // namespace

ResourceManager::ResourceManager(IRenderer& renderer)
    : ResourceRegistry(renderer)
{
    s_activeResourceManager = this;
}

ResourceManager::~ResourceManager()
{
    // スキニングの結び付きを切り、CPU フレームを待ち、生存台帳から外れる。
    m_lifetime.BeginDestruction();
    // 解放より先に数える理由: 終了時の解放は台帳ごと畳むため、
    // 後で数えると常に 0 になる (以前はここが逆で、報告が出ることは無かった)。
    m_diagnostics.LogLiveDebugResources();
    m_lifetime.FinishDestruction();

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

void ResourceManager::ReleaseRenderView(uint32_t key)
{
    if (m_renderResources) {
        m_renderResources->ReleaseView(key);
    }
}

ResourceManager* ResourceManager::Active()
{
    return s_activeResourceManager;
}

} // namespace fbzz::renderer
