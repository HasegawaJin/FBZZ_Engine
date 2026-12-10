/// @file    WaterMediumViewState.hpp
/// @brief   ビューごとの水中媒質の状態 (無効化した水域の一覧・水中アトラスの失敗記録) と、水中資源の束縛可否の解決。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/RenderData/Effects/RenderWaterInput.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
namespace fbzz::renderer {

/// @brief 1 ビュー分の水中媒質の状態 (RenderViewResources::waterMedium) を読み書きする窓口。
/// @note 準備 (PrepareWaterMediumResources) が決めた水域の無効化を、カラー・選択・水面境界の各パスが同じ規則で読む。
/// @note ctx への参照を借りるだけで、状態は ctx.viewResources が指す RenderViewResources::waterMedium が持つ。
class WaterMediumViewState {
public:
    explicit WaterMediumViewState(const RenderViewInputs& ctx) : m_ctx(ctx) {}

    /// @brief 資源の準備のあとで、このビューがこの水域を無効にしたか。
    [[nodiscard]] bool IsOwnerDisabled(uint64_t ownerKey) const;

    /// @brief ビューの fail-closed な水域一覧へ、キーを重複なしで加える。
    void DisableOwner(uint64_t ownerKey);

    /// @brief 乾燥領域のクリップを評価できない水域をすべて無効にする。
    void DisableExclusionOwners();

    /// @brief ビュー内のアトラスタイルを作れなかった入力 1 つを無効にする。
    /// @param[in] waterInputIndex RenderInputs の水面入力の番号。範囲外なら全水域を対象にする。
    void DisableExclusionOwner(uint32_t waterInputIndex);

    /// @brief 古いアトラスの受け取りを消し、アトラスの撮影に失敗したときに除外つきの水域を隠す。
    void Invalidate();

    /// @brief 海に接続した川の水中アトラス番号 (1 始まり、4 つまで) を返す。
    /// @note カラーと水面境界は、このビューで不変なアトラスの水域番号を共有する。
    [[nodiscard]] math::Vector4 ResolveHorizonRiverMedia(const RenderWaterInput& ocean, const RenderInputs& scene) const;

private:
    const RenderViewInputs& m_ctx; ///< 状態を持つ描画パスの文脈 (借用)。
};

/// @brief 水中テーブルと水中アトラスを、このビューの描画へ束縛できるかと、束縛するアトラスのテクスチャ。
struct WaterMediumBindings {
    bool ready = false; ///< 水中テーブルとアトラスのテクスチャがどちらも有効なら true。
    ResourceHandle<TextureTag> atlasTexture; ///< ready のときの水中アトラスの色テクスチャ。

    /// @brief ctx のビューについて束縛できるかを調べる。
    [[nodiscard]] static WaterMediumBindings Resolve(const RenderViewInputs& ctx);
};
}
