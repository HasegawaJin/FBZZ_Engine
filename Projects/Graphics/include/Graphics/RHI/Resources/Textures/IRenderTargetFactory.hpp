/// @file    IRenderTargetFactory.hpp
/// @brief   描画先 (通常・キューブマップ) の生成を表すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を資源の種類ごとに分けた 1 つ。生成の入口 (CreateNative*) は RenderTargetStore だけが呼べるよう非公開にしてある。
#pragma once
#include "Graphics/RHI/Resources/ResourceHeap.hpp"
#include "Graphics/RHI/Resources/Textures/IRenderTarget.hpp"
#include <cstdint>
#include <memory>

namespace fbzz::renderer {

class IRenderTargetFactory {
public:
    virtual ~IRenderTargetFactory() = default;

private:
    /// @note 生成の入口は、実体を作って登録簿へ載せる RenderTargetStore だけが呼べる。
    friend class RenderTargetStore;
    friend class ThreadedRendererResources;
    friend struct RendererInterfaceProbe; ///< 表の各行がこのインターフェースの宣言であることを確かめるテスト用。

    virtual std::unique_ptr<IRenderTarget> CreateNativeRenderTarget(uint32_t width, uint32_t height,
                                                                    const RenderTargetDesc& desc) = 0;
    /// @note 6 面キューブマップ描画先。未対応バックエンドは nullptr を返してよい。
    virtual std::unique_ptr<IRenderTarget> CreateNativeCubemapRenderTarget(uint32_t, uint32_t) { return nullptr; }

    /// @name ヒープと配置リソース
    /// 寿命の重ならない一時資源どうしが同じ GPU メモリを使い回すための入口 (レンダーグラフが使う)。
    /// 既定は «ヒープを持たない» 実装で、配置リソースは通常の描画先に倒れる (確保は節約されないが動く)。
    /// @{
    /// @note 資源を置くヒープを作る。サイズは問い合わせ結果 (QueryNative*Allocation) の合計から決める。
    virtual std::unique_ptr<IResourceHeap> CreateNativeResourceHeap(const ResourceHeapDesc& desc)
    {
        return std::make_unique<NullResourceHeap>(desc);
    }
    /// @note ヒープの offset へ描画先を置く。作った直後は «未活性» で、最初に使う前に領域の切り替え (IRenderGraphCommands::SubmitGraphBarriers の ALIASING) が要る。offset は QueryNativeRenderTargetAllocation の alignment の倍数。
    virtual std::unique_ptr<IRenderTarget> CreateNativePlacedRenderTarget(uint32_t width, uint32_t height,
                                                                           const RenderTargetDesc& desc,
                                                                           IResourceHeap&, uint64_t)
    {
        return CreateNativeRenderTarget(width, height, desc);
    }
    /// @note 描画先をヒープへ置くのに要る大きさと位置の単位を答える。sizeBytes が 0 なら答えられない (呼び出し側は GPU を使わない見積もりを使う)。
    [[nodiscard]] virtual PlacedAllocationInfo QueryNativeRenderTargetAllocation(uint32_t, uint32_t,
                                                                                 const RenderTargetDesc&) const
    {
        return {};
    }
    /// @}
};

} // namespace fbzz::renderer
