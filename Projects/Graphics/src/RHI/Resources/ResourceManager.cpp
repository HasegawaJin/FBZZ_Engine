/// @file    ResourceManager.cpp
/// @brief   Renderer リソース管理の窓口 (ResourceManager) の生成・破棄。
/// @author  Hasegawa Jin
/// @date    2026-05-22
/// @note 実装は責務ごとに分かれている: 登録簿 (ResourceRegistry.cpp)、寿命 (ResourceLifetime.cpp)、診断 (ResourceDiagnostics.cpp)、
/// @note       種類ごとの窓口 (TextureStore.cpp・ShaderLibrary.cpp・BufferStore.cpp・RenderTargetStore.cpp・PipelineStateStore.cpp)。
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::renderer {

namespace {
ResourceManager* s_activeResourceManager = nullptr; ///< Application が初期化時に登録する唯一の Manager。
} // namespace

// リソース管理を作る。描画器 (IRenderer) を覚え、自分を「現在有効な管理」として登録する。
// 登録しておくと、Active() でどこからでも現在の管理を取り出せる。
ResourceManager::ResourceManager(IRenderer& renderer)
    : ResourceRegistry(renderer)
{
    s_activeResourceManager = this;
}

// リソース管理を壊す。GPU がまだ使っているものを解放しないよう、順番を守って片付ける。
ResourceManager::~ResourceManager()
{
    // 1. 後片付けの前段。他の処理との結び付きを外し、GPU が使い終わるのを待つ。
    // スキニングの結び付きを切り、CPU フレームを待ち、生存台帳から外れる。
    m_lifetime.BeginDestruction();
    // 2. まだ解放されていないリソースがあれば、ログで報告する (リーク検出)。
    // 解放より先に数える理由: 終了時の解放は台帳ごと畳むため、
    // 後で数えると常に 0 になる (以前はここが逆で、報告が出ることは無かった)。
    m_diagnostics.LogLiveDebugResources();
    // 3. 実際の解放を行う。
    m_lifetime.FinishDestruction();

    // 自分が現在有効な管理として登録されたままなら、ぶら下がりポインターにならないよう登録を外す。
    if (s_activeResourceManager == this) {
        s_activeResourceManager = nullptr;
    }
}

// 現在有効なリソース管理を返す。まだ作られていない、または破棄済みなら nullptr。
ResourceManager* ResourceManager::Active()
{
    return s_activeResourceManager;
}

} // namespace fbzz::renderer
