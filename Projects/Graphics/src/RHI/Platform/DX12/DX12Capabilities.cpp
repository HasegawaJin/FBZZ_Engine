/// @file    DX12Capabilities.cpp
/// @brief   DX12 の能力照会を公開 GraphicsCapabilities へ変換する。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include "DX12Renderer.hpp"

namespace fbzz::renderer {

GraphicsCapabilities DX12Renderer::GetCapabilities() const
{
    // この GPU / ドライバーで使える機能 (bindless・レイトレーシング・ビューインスタンシングなど) を
    // 描画側へ伝える。上位のコードはこの値を見て、使えない機能の経路を選ばないようにする。
    // DX12 固有の問い合わせ結果を、API に依存しない GraphicsCapabilities へ詰め替えている。
    // デバイスがまだ作られていない (初期化前・失敗後) ときは、問い合わせ先が無いので全機能なしの既定値を返す。
    if (!m_context.GetDevice()) {
        return {};
    }

    // コンピュートキューは初期化のときに作れたか (と環境変数で止めていないか) で決まる。描画グラフはこの値と設定から、パスを別のキューへ渡すかを決める。
    /// @see https://devblogs.microsoft.com/directx/dxr-1-1/ Inline Raytracing と DXR Tier 1.1。
    return { m_context.GetFeatures().SupportsBindless(), m_context.GetFeatures().SupportsInlineRaytracing(),
             m_context.GetFeatures().SupportsRaytracingPipeline(), true, static_cast<uint8_t>(m_context.GetFeatures().GetViewInstancingTier()),
             m_context.GetFrameSync().SupportsAsyncCompute() };
}

}
