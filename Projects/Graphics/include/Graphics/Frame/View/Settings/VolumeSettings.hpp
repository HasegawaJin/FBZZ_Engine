/// @file    VolumeSettings.hpp
/// @brief   PostProcessVolume が上書きできる「シーンのルック」設定の全体。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
#include <Graphics/Frame/View/Settings/PostProcessSettings.hpp>

namespace fbzz::renderer {

/// @note VolumeSettings — PostProcessVolume が上書きできる「シーンのルック」設定の全体。
/// @note ポストプロセスも高度グラフィクスも「この場所ではどう見えるか」を決める設定なので、
/// @note ブレンドできる単位を 1 つの型へ集約する。
/// @note RenderSettings をそのまま使わないのは、pipeline / shadow / デバッグ表示が
/// @note 「プロジェクトの構成」で、場所ごとに切り替えるものではないため。
/// @note IBL も含めない ─ EnvironmentLightComponent が既に唯一の所有者になっている。
struct VolumeSettings {
    PostProcessSettings     post;  ///< ポストプロセスの設定。
    SSRSettings             ssr;  ///< SSR の設定。
    GTAOSettings            gtao;  ///< GTAO の設定。
    ContactShadowSettings   contactShadow;  ///< コンタクトシャドウの設定。
    TAASettings             taa;  ///< TAA の設定。
    MotionBlurSettings      motionBlur;  ///< モーションブラーの設定。
    VolumetricLightSettings volumetricLight;  ///< 体積光の設定。
    /// @note グリッド寸法は Volume でブレンドしない。ApplyVolumeSettings が
    /// @note       RenderSettings 側の寸法を残す (解像度が変わるとボリュームの再確保が走る)。
    FroxelFogSettings       froxelFog;
    AutoExposureSettings    autoExposure;  ///< 自動露出の設定。
    LensFlareSettings       lensFlare;  ///< レンズフレアの設定。
    LUTColorGradingSettings lutColorGrading;  ///< LUT カラーグレーディングの設定。

    /// @note 既定は「全効果 OFF」。ルックの供給源は VolumeOverride のリストで、
    /// @note 「リストに入っている効果だけが効く」のが唯一の規則。
    /// @note 個々の XxxSettings の既定値は他の経路 (旧シーン・単体テスト) が期待しているので触らない。
    VolumeSettings()
    {
        post.fxaaEnabled                       = false;
        post.bloom.enabled                     = false;
        post.ambientOcclusion.enabled          = false;
        post.colorGrading.enabled              = false;
        post.imageQuality.clarityEnabled       = false;
        post.imageQuality.shadowHighlightEnabled = false;
        post.imageQuality.colorFilterEnabled   = false;
        // 残りのセクション (fog / vignette / filmGrain / sharpen / dof / lens /
        // stylized / ssr / gtao / …) は構造体側の既定が既に false。
    }

    /// @note 排他的な論理スロット (AA: FXAA/TAA, AO: SSAO/GTAO) を正規化する。
    /// @note 両方をリストへ入れることは操作として可能なので、履歴バッファを必要としない
    /// @note 既存パス (FXAA / SSAO) を優先する。
    void NormalizeExclusiveSlots()
    {
        if (taa.enabled && post.fxaaEnabled) {
            taa.enabled  = false;
        }
        if (gtao.enabled && post.ambientOcclusion.enabled) {
            gtao.enabled = false;
        }
    }
};

} // namespace fbzz::renderer
