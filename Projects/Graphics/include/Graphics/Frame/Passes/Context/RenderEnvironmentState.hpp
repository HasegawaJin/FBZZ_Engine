/// @file    RenderEnvironmentState.hpp
/// @brief   環境 (IBL・体積霧) のビュー単位の状態。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Graphics/Frame/Constants/FroxelFogConstantsCB.hpp>
#include <Graphics/Frame/Resources/EnvironmentResources.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <cstdint>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @note 成功したベイクだけが、その後書き換えないテクスチャを公開できる。資源管理者・世代と正確なハンドルを照合する。
struct RenderTexturePublication {
    ResourceHandle<TextureTag> texture;  ///< 公開したテクスチャ。
    const ResourceManager* owner = nullptr; ///< 公開テクスチャを所有する ResourceManager への借用ポインター。
    ResourceEpoch resourceEpoch; ///< 公開時の ResourceManager の世代。
    [[nodiscard]] bool Matches(ResourceHandle<TextureTag> handle, const ResourceManager* resources) const
    {
        return texture.IsValid() && texture == handle && resources && owner == resources && resourceEpoch.IsCurrent(*resources);
    }
};

/// @brief 空連動 IBL の公開記録と永続状態、体積霧の履歴状態への参照。
/// @note RenderViewInputs が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderEnvironmentState {
    RenderTexturePublication iblIrradiancePublication, iblPrefilterPublication;  ///< IBL の放射照度マップとプリフィルターマップを公開した記録。
    /// @note フロクセル霧のフレーム間状態。実体は描画中のビューが持つ。
    /// @note 霧を走らせないフレームは null のことがある。
    FroxelFogViewState*           froxelFogState = nullptr; ///< ビューが所有する体積霧の履歴状態。未使用時は null。
    /// @note 空連動 IBL の永続状態 (フレームをまたぐ。RenderSystem が static 実体を指す)。
    EnvironmentResources* environmentResources = nullptr; ///< 空に連動する IBL のビュー間・フレーム間状態への借用参照。
    /// @note 鏡などの面撮影 (SURFACE_CAMERA) を記録する間だけ有効。空ならキューブ撮影と同じく、材質は IBL を使わずに照らされる。
    ResourceHandle<ConstantBufferTag> surfaceCaptureAdvancedCB; ///< 面撮影の材質が読む b8。主ビューの写しから画面空間の項を切ったもの。
    /// @note 画像ベース照明 (IBL)。ビューの環境の準備 (PrepareViewEnvironment) が、空の捕捉・反射プローブ・設定のパスから決めて書く。
    /// @note テクスチャは ResourceManager から取得した静的リソースで、シーンのスカイドームが変わるまで再ロード不要。
    ResourceHandle<TextureTag> iblIrradiance;  ///< 拡散の放射照度キューブマップ (Diffuse irradiance cubemap)。無効なら環境光の代替で照らす。
    ResourceHandle<TextureTag> iblPrefilter;   ///< 鏡面のプリフィルターキューブマップ (Specular prefiltered cubemap)。無効なら環境光の代替で照らす。
    /// @note 照明プローブボリューム。[0] = 内側 (t22)、[1] = 外側 (t21)。無効ハンドルなら束縛しない。
    ResourceHandle<TextureTag> lightProbeSH[2];  ///< このフレームのライティングが引く SH ボリューム。
    ResourceHandle<TextureTag> lightProbeVisibility[2];  ///< ライトプローブ可視性テクスチャ (2 枚)。
    /// @note 濡れ・水たまりのある天候は、材質を決まった式で照らすだけの経路 (レイトレーシングの参照パスなど) では再現できない。
    /// @note ビューの描画の準備 (PrepareAdvancedConstants) が、拡張グラフィックスの定数を作るときに天候の入力から決めて書く。
    bool weatherAltersSurfaces = false; ///< 天候 (濡れ・水たまり) が材質の見え方を変えるビューかどうか。変えるなら true。

    /// @brief 別のビューの IBL とライトプローブのテクスチャ (上の 4 項目) を、そのまま引き継ぐ。
    /// @note 撮影用の文脈 (MakeCaptureInputs) と、テストが文脈へ環境を渡すときに使う。公開記録や面撮影の定数バッファーは引き継がない。
    void InheritLightingTextures(const RenderEnvironmentState& source)
    {
        iblIrradiance = source.iblIrradiance;
        iblPrefilter = source.iblPrefilter;
        for (int slot = 0; slot < 2; ++slot) {
            lightProbeSH[slot] = source.lightProbeSH[slot];
            lightProbeVisibility[slot] = source.lightProbeVisibility[slot];
        }
    }
};

}
