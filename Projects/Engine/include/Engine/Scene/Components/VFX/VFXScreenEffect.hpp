/// @file    VFXScreenEffect.hpp
/// @brief   VFX グラフの ScreenEffect ノードが生成する、画面演出の一時的な「上乗せ」成分。
/// @author  Hasegawa Jin
/// @date    2026-08-12
///
/// @note 爆発の白フラッシュ等は一瞬だけ足すもので、丸ごと差し替える先勝ち仕様の
/// @note PostProcessVolumeComponent (RenderSystem) では複数エフェクトの同時合成ができない。
/// @note 加算専用の軽量コンポーネントとして分け、解決済み設定へ後段で足し込む。
/// @note VFXGraphSystem が生成・破棄する内部コンポーネントで、シーンには保存されない。
#pragma once

#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::scene {

/// @brief VFX グラフの ScreenEffect ノードが生成する、画面演出の一時的な「上乗せ」成分。
struct VFXScreenEffect {
    bool enabled = true; ///< この演出の有効な成分をビューのポストプロセス設定に加える。

    /// @note 0..1 のエンベロープ。VFXGraphSystem がノードの生存時間に沿って毎フレーム更新する。
    /// @note 全ての加算量にこの重みが掛かるため、weight=0 なら実質無効。
    float weight = 0.0f; ///< 各画面効果に掛ける生存窓由来の重み（0〜1）。

    /// @note 窓の進捗 0..1。VFXSystem が VFXElement からそのまま配る (weight と違い単調)。
    /// @note weight は weightCurve で山なりに上下するため、輪の進み具合にそれを使うと
    /// @note 衝撃波が外へ出てから中心へ戻ってしまう。
    float progress = 0.0f; ///< 衝撃波リングの半径を進める生存窓内の進捗（0〜1）。

    math::Vector3 flashColor = { 1.0f, 1.0f, 1.0f }; ///< 画面全体に合成するフラッシュの RGB 色。
    float flashIntensity = 0.0f; ///< 最終合成の screenFadeAlpha へ加算
    float bloomBoost = 0.0f; ///< bloom.intensity へ加算
    float chromaticAberration = 0.0f; ///< lens.chromaticAberration へ加算
    float lensDistortion = 0.0f; ///< lens.distortion へ加算
    float vignette = 0.0f; ///< vignette.intensity へ加算
    float radialBlur = 0.0f; ///< 画面中心から外へ引き伸ばす量 [0,1]

    /// @name 衝撃波リング
    /// @{
    /// @note 同心円の «輪» が中心から外へ走り、輪の上だけ色を読む座標を半径方向へずらす。
    /// @note lensDistortion (r^2 の樽型、画面全体が一様に膨らむ) では «縁が前を通り過ぎる» 効いた
    /// @note 感が出せない。半径は progress から割り出す —— .vfx に焼く以上、書き手が毎フレーム
    /// @note 半径を書き替える経路は前提にできない。
    float shockRingAmplitude = 0.0f; ///< 輪の上での UV ずらし量。0 (既定) で完全に無効
    float shockRingRadius = 0.9f; ///< progress=1 で輪が到達する半径 [画面 UV 距離]
    float shockRingWidth = 0.12f; ///< 輪の太さ [画面 UV 距離]
    math::Vector2 shockRingCenter = { 0.5f, 0.5f }; ///< 輪の中心 (画面 UV)
    /// @}

    /// @name 露出・彩度・コントラストの一時押し
    /// @{
    /// @note 止めの瞬間だけ露出を落とす演出を、ランタイムの描画後処理設定を丸ごと組み直す破壊的な書き込みで作ると、
    /// @note «唯一の書き手» が他のボリュームや .vfx を踏み潰す。そのため加算オフセットで重ねる。
    float exposureOffset = 0.0f; ///< postProcess.exposure へ加算 (下限 0)
    float saturationOffset = 0.0f; ///< colorGrading.saturation へ加算 (1=素、0=無彩色)
    float contrastOffset = 0.0f; ///< colorGrading.contrast へ加算 (0=素)

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "VFX Screen Effect"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.ColorField("flashColor", flashColor);
        r.Field("flashIntensity", flashIntensity);
        r.Field("bloomBoost", bloomBoost);
        r.Field("chromaticAberration", chromaticAberration);
        r.Field("lensDistortion", lensDistortion);
        r.Field("vignette", vignette);
        r.Field("radialBlur", radialBlur);
        r.Field("shockRingAmplitude", shockRingAmplitude);
        r.Field("shockRingRadius", shockRingRadius);
        r.Field("shockRingWidth", shockRingWidth);
        r.Field("shockRingCenter", shockRingCenter);
        r.Field("exposureOffset", exposureOffset);
        r.Field("saturationOffset", saturationOffset);
        r.Field("contrastOffset", contrastOffset);
    }
    /// @}
};

/// @note カメラ揺れ。RenderSystem がビュー行列へ適用する。
/// @note カメラ本体 (renderer::Camera) の position/rotation を直接書くと DebugCamera の yaw/pitch
/// @note と乖離し操作が壊れるため、描画時だけのオフセットとして分離する。
struct VFXCameraShake {
    bool enabled = true; ///< この揺れをビューの描画用のカメラ姿勢へ加える。
    float weight = 0.0f; ///< 0..1。同じ GameObject の VFXElement が更新する
    float elapsed = 0.0f; ///< 位相計算用の経過秒
    float amplitude = 0.12f; ///< カメラ位置に加える揺れの振幅（m）。
    float rotationAmplitude = 1.2f; ///< カメラ回転に加える揺れの振幅（度）。
    float frequency = 22.0f; ///< 揺れの位相を進める周波数（Hz）。
    float radius = 25.0f; ///< 0 以下で距離減衰なし

    float kick = 0.0f; ///< 揺れとは別の、一方向へ弾く成分。着弾の «押し返し» を振動ではなく変位で出す。
    math::Vector3 kickDirection = math::Vector3::ZERO; ///< 振動と別にカメラを押し出すワールド方向。ゼロベクトルでは方向指定なし。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "VFX Camera Shake"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("amplitude", amplitude);
        r.Field("rotationAmplitude", rotationAmplitude);
        r.Field("frequency", frequency);
        r.Field("radius", radius);
        r.Field("kick", kick);
        r.Field("kickDirection", kickDirection);
    }
};

/// @note ヒットストップ。VFXSystem が集計して `Time::vfxTimeScale` へ書き込む。
/// @note ゲーム側の timeScale (スクリプト/Inspector 書込み) とは別枠。こちらは Phase::LateScript
/// @note で集計するため、同じ変数だと .vfx 追加だけでゲーム側の止め・スローを踏み潰す。
/// @note 2 本は Time::Tick が掛け合わせ «両方効く» が既定 (Time.hpp 参照)。
struct VFXTimeScale {
    bool enabled = true; ///< 効果に応じた時間倍率を VFX のヒットストップ合成に含める。
    float weight = 0.0f; ///< 0..1 のブレンド量
    float timeScale = 0.15f; ///< weight=1 のときの目標倍率

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "VFX Time Scale"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("timeScale", timeScale);
    }
};

}
