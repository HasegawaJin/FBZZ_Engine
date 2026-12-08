/// @file    AdvancedGraphicsConstantsCB.hpp
/// @brief   IBL・SSR・TAA・GTAO などの詳細設定の定数バッファ (b8) と、Light Probe Volume の配置。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>


namespace fbzz::renderer {


/// @brief Light Probe Volume 1 つぶんの配置。intensity <= 0 で無効。
/// @note LAYOUT: AdvancedGraphicsConstants.hlsli の ProbeVolumeParams と一致させること (48 bytes)。
struct ProbeVolumeParamsCB {
    math::Vector3 boxMin{};                     ///< 箱の最小角 [world]
    float         intensity = 0.0f;             ///< 拡散 GI の倍率
    math::Vector3 invSize{ 1.0f, 1.0f, 1.0f };  ///< 1 / 箱の大きさ [1/m]
    float         fade = 0.0f;                  ///< 箱の縁で外側へ戻していく幅 [m]
    uint32_t      grid[3] = { 1u, 1u, 1u };  ///< フロクセルのグリッド分割数 (X, Y, Z)。
    float         normalBias = 0.0f;            ///< 法線方向へずらして引く距離 [m]
};
static_assert(sizeof(ProbeVolumeParamsCB) == 48, "ProbeVolumeParamsCB must match ProbeVolumeParams (48 bytes)");

/// @note AdvancedGraphicsCB — IBL・SSR・TAA・GTAO・Contact Shadow 等の詳細設定。
/// @note LAYOUT: Constants.hlsli の AdvancedGraphicsConstants cbuffer と完全に一致させること。
/// @note 16-byte アライメント制約のため、各グループを 4 要素単位でまとめる。
struct AdvancedGraphicsCB {
    /// @note IBL
    float iblIntensity; ///< 環境光をシーンの照明に加える強さ。
    float iblDiffuseScale; ///< IBL による拡散光の倍率。
    float iblSpecularScale; ///< IBL による鏡面反射の倍率。
    int iblMaxMipLevel; ///< 鏡面 IBL の粗さに対応する最も粗いミップレベル。
    /// @note SSR
    float ssrMaxDistance; ///< スクリーン空間反射の光線を追跡する最大距離。
    float ssrThickness; ///< 深度画像で反射光線と面の交差を認める厚み。
    int ssrSteps; ///< スクリーン空間の反射光線を追跡するステップ数。
    float ssrIntensity; ///< スクリーン空間反射の合成強度。
    /// @note ボリューム照明。
    float volLightIntensity; ///< 体積光の散乱結果に掛ける倍率。
    float volScattering; ///< 体積光の散乱を評価する係数。
    int volSteps; ///< 体積光を視線に沿って積分するステップ数。
    float volMaxDist; ///< 体積光を評価する視線上の最大距離。
    /// @note TAA
    float taaFeedback; ///< TAA 合成で過去の色を残す割合。
    float taaJitterX; ///< TAA の射影を横方向へずらす量。
    float taaJitterY; ///< TAA の射影を縦方向へずらす量。
    float taaPreviousOrthographic = 0.0f; ///< TAA の履歴が正射影で記録されたことを示す値。
    /// @note モーションブラー。
    /// @note screenWidth/screenHeight は MotionBlur CS が b5 非バインド下で screenSize の代替として参照する
    float motionBlurStrength; ///< 画面上の速度をブラーの長さに反映する倍率。
    int motionBlurSamples; ///< 速度方向に参照するカラー画像のサンプル数。
    float screenWidth; ///< 参照する描画面の横方向の画素数。
    float screenHeight; ///< 参照する描画面の縦方向の画素数。
    /// @note GTAO
    float gtaoIntensity; ///< GTAO の遮蔽結果を合成する強さ。
    float gtaoRadius; ///< GTAO で面の周囲を調べる半径。
    int gtaoSlices; ///< GTAO の遮蔽を調べる断面の数。
    int gtaoStepsPerSlice; ///< 一つの断面で深度を調べるステップ数。
    /// @note 接触影。
    float contactShadowStrength; ///< 接触影による暗化の強さ。
    float contactShadowRayLen; ///< 接触影を調べる光線の長さ。
    int contactShadowSteps; ///< 接触影の深度を調べるステップ数。
    float contactShadowThick; ///< 画面深度との交差を接触影として扱う厚み。
    /// @note レンズフレア。
    float lensFlareIntensity; ///< レンズフレアをシーンに加える強さ。
    int lensFlareGhostCount; ///< フレアに含めるゴースト像の数。
    float lensFlareHaloWidth; ///< フレアの光輪の幅。
    float lensFlareDistort; ///< レンズフレアの各色のずれ量。
    /// @note PCSS
    float pcssLightRadius; ///< PCSS の半影幅の計算に使う光源半径。
    int pcssEnabled; ///< 接触部と遠方で半影幅を変える PCSS を使用するか。
    float taaPreviousNearZ = 0.1f; ///< 履歴を記録したカメラの近クリップ距離。
    float taaPreviousFarZ = 1000.0f; ///< 履歴を記録したカメラの遠クリップ距離。
    /// @note LUT / 天候 (weather* は LUT ブロックの空き 3 枠を流用。Constants.hlsli 側も同じ)
    float lutBlend; ///< カラーグレーディング LUT の適用率。
    float weatherWetness; ///< 天候が材質の濡れに与える寄与。
    float weatherDarkening; ///< 濡れた面を暗くする強さ。
    float weatherPuddle; ///< 天候による水たまりの寄与。
    /// @note Reprojection 行列 (TAA / Motion Blur 共用)
    math::Matrix4 prevViewProjection; ///< 現フレームのワールド位置を履歴画像上の位置へ投影する前フレームの行列。
    math::Matrix4 invPrevViewProjection; ///< 前フレームのクリップ座標をワールド座標に戻す逆変換。
    /// @note Volumetric Lighting (拡張分)
    float volMinDist; ///< 体積光の積分を開始する距離。
    float volDensity; ///< 体積光を散乱させる媒体の密度。
    float volHeightFalloff; ///< 高度による体積媒体の減衰率。
    float volHeightStart; ///< 体積媒体の高度減衰の基準となる高さ。
    float volTintR; ///< 体積光の色補正に使う赤成分。
    float volTintG; ///< 体積光の色補正に使う緑成分。
    float volTintB; ///< 体積光の色補正に使う青成分。
    float volEdgeFade; ///< 体積光の輪郭をなじませる減衰量。
    /// @note 自動露出。autoExposureKey <= 0 で無効 (Composite が b5 の exposure をそのまま使う)。
    float autoExposureKey = 0.0f; ///< 自動露出が基準にする明るさ。正値のとき有効。
    float autoExposureCompensation = 0.0f; ///< 自動露出の目標値に加える補正（段）。
    float autoExposureMinEV = -8.0f; ///< 自動露出の許容範囲の下端。
    float autoExposureMaxEV =  8.0f; ///< 自動露出の許容範囲の上端。
    /// @note Forward のマテリアルが画面空間 AO / 接触影をどれだけ受けるか。0 で引かない。
    /// @note Deferred では DeferredLighting が適用するので 0 を入れる (二重適用の防止)。
    float screenAoStrength = 0.0f; ///< 記録済みの画面空間 AO を照明に反映する強さ。
    float screenContactShadowStrength = 0.0f; ///< 記録済みの画面空間の接触影を照明に反映する強さ。
    /// @note バッファ解像度 / 描画解像度。AO と接触影は半解像度で焼かれるので 0.5。
    float screenAoScale = 1.0f; ///< 描画解像度に対する画面空間 AO バッファの解像度比。
    float screenContactShadowScale = 1.0f; ///< 描画解像度に対する接触影バッファの解像度比。
    /// @note Light Probe Volume。[0] が内側 (t22)、[1] が外側 (t21)。
    /// @see Assets/Shaders/Rendering/LightProbeGI.hlsli
    ProbeVolumeParamsCB probeVolumes[2]{}; ///< ビューに採用した照明プローブ領域の配置と強度。
    float probeSpecularOcclusion = 0.0f;     ///< プローブの暗さを鏡面 IBL へ移す強さ [0,1]
    uint32_t probeVisibilityIndices[2] = { renderer::INVALID_BINDLESS_INDEX, renderer::INVALID_BINDLESS_INDEX }; ///< プローブの可視性を参照するテクスチャの識別番号。
    float _probePad = 0.0f; ///< HLSL 側の定数配置に合わせて確保する予約領域。
};
static_assert(sizeof(AdvancedGraphicsCB) == 464,
    "AdvancedGraphicsCB must match AdvancedGraphicsConstants in AdvancedGraphicsConstants.hlsli (464 bytes)");

}
