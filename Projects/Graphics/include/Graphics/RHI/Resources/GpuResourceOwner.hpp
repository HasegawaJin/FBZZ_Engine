/// @file    GpuResourceOwner.hpp
/// @brief   GPU 資源の持ち主が作成と解放を明示する契約と、ResourceManager のリセット通知の受け口。
/// @author  Hasegawa Jin
/// @date    2026-12-07

/// @note 持ち主 (パス・システム) は資源を «使う直前» に自分で検査して作らず、この 2 つのフックで寿命を持つ。
/// @note ResourceManager が登録された持ち主へ、作成・解放・リセットの各時点で通知する。
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>

namespace fbzz::renderer {

class ResourceManager;

/// @brief GPU 資源の持ち主が実装する作成・解放のフック。
/// @note 呼ばれる順序: 登録時に CreateResources。Reset では ReleaseResources (登録の逆順) →
/// @note ResourceManager の全資源破棄と世代の更新 → CreateResources (登録順)。
/// @note 登録解除・PrepareRendererShutdown・ResourceManager の破棄では ReleaseResources だけが呼ばれる。
/// @note どれも ResourceManager を操作するスレッド (描画フレームの外) で呼ばれる。Execute 中には呼ばれない。
/// @note 実体の確保・解放は ResourceManager の API が描画スレッドへ同期するので、フック内で
/// @note Buffers().CreateConstant / Release などを直接呼んでよい。
class IGpuResourceOwner {
public:
    virtual ~IGpuResourceOwner() = default;

    /// @brief 持ち主が必要とする GPU 資源をすべて作る。
    /// @param[in] resources 資源の作成先。持ち主は参照を保持せず、呼び出しごとに受け取る。
    /// @note 呼び出し前は ReleaseResources 済み (または初回) で、ハンドルは空である。
    virtual void CreateResources(ResourceManager& resources) = 0;

    /// @brief 持ち主が持つ GPU ハンドルをすべて返し、空に戻す。
    /// @param[in] resources 資源の返却先。
    /// @note 何度呼んでも安全 (2 回目以降は何もしない) にすること。
    virtual void ReleaseResources(ResourceManager& resources) = 0;

    /// @brief レンダーターゲットが返却される直前に呼ばれ、それを参照している持ち主の資源を手放させる。
    /// @param[in] target 返却されるレンダーターゲットのハンドル。まだ有効で、このフックの後に実体が消える。
    /// @note 既定では何もしない。ビューの出力先のように、他者のレンダーターゲットを指して持つ持ち主だけが上書きする。
    /// @note 描画スレッドで、ResourceManager::Release(target) の中から呼ばれる。登録済みの全持ち主へ登録順に通知する。
    /// @note フックの中で持ち主の登録・解除はしない。自分が持つ資源の Release は呼んでよい (再び通知されるので再入に耐えること)。
    virtual void OnRenderTargetReleased([[maybe_unused]] ResourceHandle<RenderTargetTag> target) {}
};

} // namespace fbzz::renderer
