/// @file    ShadowConstantsCB.hpp
/// @brief   平行光源の影 (カスケード) の定数バッファ (b4) と、カスケード 1 枚ぶんの描画情報。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>


namespace fbzz::renderer {


/// @note ShadowConstantsCB — HLSL の ShadowConstants (b4) と 1 対 1 で対応する。
/// @note LAYOUT: Assets/Shaders/Common/ShadowConstants.hlsli と完全に一致させること。
/// @note あちらが唯一の HLSL 側定義 (Constants / Terrain / Water が include する)。
struct ShadowConstantsCB {
    /// @note 単一のライト行列で足りるパス向け (= cascadeViewProjection[0] と同じ内容)。
    /// @note パーティクル自己影・体積光など、カスケードの概念を持たない経路が使う。
    math::Matrix4 lightViewProjection;
    /// @note カスケードごとのライト viewProjection。有効なのは先頭 cascadeCount 本。
    math::Matrix4 cascadeViewProjection[renderer::kMaxShadowCascades];
    /// @note カスケードごとのアトラス矩形。xy = UV オフセット, zw = UV スケール。
    math::Vector4 cascadeAtlasRect[renderer::kMaxShadowCascades];
    /// @note カスケードごとの NDC 深度バイアス (x=cascade0 .. w=cascade3)。
    /// @note カスケードごとに正射影の深度レンジが違うため、同じワールド距離のオフセットでも
    /// @note NDC 換算値が変わる。1 つの値を共有すると必ずどこかで破綻する。
    math::Vector4 cascadeBias;

    float         shadowMapTexelSize[2]; ///< 1.0 / アトラス全体の解像度
    float         shadowBias;            ///< 単一カスケード時のバイアス (= cascadeBias.x)
    float         shadowStrength;        ///< 0=影なし, 1=完全な影

    int           shadowPcfRadius;  ///< PCF カーネル半径: 0=ハード, 1=3x3, 2=5x5, 3=7x7
    int           cascadeCount;     ///< 1 = 単一シャドウマップ (従来), 2〜4 = CSM
    float         cascadeBlend;     ///< カスケード境界のクロスフェード幅 [0,1]
    int           cascadeDebugView; ///< 1 = カスケード番号を色で可視化

    /// @note 雲シャドウ (Phase C)
    float         cloudShadowStrength; ///< 0=無効
    float         cloudShadowCoverage;  ///< 雲の被覆率。
    float         cloudShadowScale;  ///< 雲パターンの空間スケール。
    float         cloudShadowSpeed;  ///< 雲パターンが流れる速さ。

    float         cloudShadowTime;  ///< 雲パターンを動かす時刻 [s]。
    float         cloudShadowWindX;  ///< 雲パターンの風向き X 成分。
    float         cloudShadowWindZ;  ///< 雲パターンの風向き Z 成分。
    float         _shadowPad0 = 0.0f; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    /// @note CSM の選択はライト空間の重なりでなく、このビューの前方距離で行う。
    math::Vector4 cascadeSplitFar;
    math::Vector4 shadowCameraPosition;  ///< カスケード選択に使うカメラのワールド位置 (xyz)。
    math::Vector4 shadowCameraForward;  ///< カスケード選択に使うカメラの前方向 (xyz)。
};
static_assert(sizeof(ShadowConstantsCB) == 512,
    "ShadowConstantsCB must match ShadowConstants in Common/ShadowConstants.hlsli (512 bytes)");

/// @note ShadowCascade — カスケード 1 枚ぶんの描画情報。RenderSystem が毎フレーム組み立て、
/// @note ShadowPass がアトラスのタイルへ描き、各ライティングパスが CB へ転送する。
/// @note 行列・カリング錐台・書き込み先タイル・バイアスを束ねてあるので、ShadowPass 側は
/// @note 「タイルを選んで既存の caster 提出を回す」だけで済む。
struct ShadowCascade {
    math::Matrix4 viewProjection; ///< ワールド座標をこのビューのクリップ座標に変換する行列。
    /// @note ライトビュー単体。第 3 行がライト前方への射影なので、caster を光源に近い順へ
    /// @note 並べ替えるための深度キー算出に使う (Hi-Z を効かせるための描画順)。
    math::Matrix4 view;
    /// @note ライト視点のワールド位置。
    math::Vector3 eyePos; ///< 光源ビューの原点のワールド座標。
    /// @note このカスケードの caster カリング用錐台 (viewProjection から抽出済み)。
    math::Frustum frustum;
    /// @note アトラス上の位置。xy = UV オフセット, zw = UV スケール (HLSL cascadeAtlasRect と同値)。
    math::Vector4 atlasRect; ///< アトラス上の描画矩形。xy が UV オフセット、zw が UV スケール。
    /// @note アトラス上のピクセル矩形。ShadowPass が IRenderer::SetViewport へ渡す。
    uint32_t      viewportX    = 0; ///< アトラス上の描画領域の左端（画素）。
    uint32_t      viewportY    = 0; ///< アトラス上の描画領域の上端（画素）。
    uint32_t      viewportSize = 0; ///< アトラス上の正方形の描画領域の一辺（画素）。
    /// @note このカスケードの正射影深度レンジで正規化した NDC バイアス。
    float         biasNDC = 0.0f; ///< 投影後の深度に加えるバイアス（NDC 単位）。
    /// @note このカスケードの 1 テクセルが覆うワールド距離 [m]。caster の極小カリングに使う。
    float         texelWorldSize = 0.0f;
    float         splitFar = 0.0f;  ///< このカスケードが担当する範囲の遠端 (カメラ前方距離 [m])。
};

}
