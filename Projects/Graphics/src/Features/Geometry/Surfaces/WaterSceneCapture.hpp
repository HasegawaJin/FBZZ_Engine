/// @file    WaterSceneCapture.hpp
/// @brief   水面の屈折・水深判定用に、描画前の HDR のシーン色と深度を水面専用の作業 RT へ写し取る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "WaterDrawResources.hpp"
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
namespace fbzz::renderer {

/// @brief 水面を描く前のシーン色と深度を、ビューが持つ作業 RT へコピーして読めるようにする。
/// @note HDR を RTV/DSV として束縛したまま同じ色と深度を SRV で読むと、DX11 の read/write 競合で SRV が解除される。
/// @note そのため水面の描画前に別 RT へ写し、ピクセルシェーダーはそのコピーを読む。
/// @note 作業 RT はビューが持つ (理由は RenderViewResources::waterSceneColorRT を参照)。
class WaterSceneCapture {
public:
    /// @brief HDR の色と深度を作業 RT へ写し、その SRV を保持する。
    /// @param[in,out] ctx 描画パスの文脈。作業 RT・HDR・描画器を使う。
    /// @param[in] handles コピーに使うシェーダーを持つ水面描画資源。
    /// @return ビューの資源 (viewResources) が無いなど、写せなければ false。
    /// @note 呼び出し後は描画先が深度作業 RT のままなので、呼び出し側が HDR へ戻す。
    [[nodiscard]] bool Capture(const RenderViewInputs& ctx, const WaterDrawResources& handles);

    /// @brief 写したシーン色。コピーのシェーダーが無いと無効。
    [[nodiscard]] ResourceHandle<TextureTag> Color() const { return m_color; }

    /// @brief 写したシーン深度。
    [[nodiscard]] ResourceHandle<TextureTag> Depth() const { return m_depth; }

private:
    ResourceHandle<TextureTag> m_color; ///< 写したシーン色の SRV。
    ResourceHandle<TextureTag> m_depth; ///< 写したシーン深度の SRV。
};
}
