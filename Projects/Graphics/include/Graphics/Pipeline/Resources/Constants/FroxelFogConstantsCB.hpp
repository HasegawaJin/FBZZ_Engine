/// @file    FroxelFogConstantsCB.hpp
/// @brief   フロクセル霧の定数バッファ (b13) と、ビューごとの履歴状態。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>


namespace fbzz::renderer {


/// @note FroxelFogCB — FroxelFogConstants.hlsli の FroxelFogConstants (b13) と一致させること。
struct FroxelFogCB {
    math::Matrix4 invViewProj; ///< フロクセルの位置をワールド空間に復元する逆ビュー射影行列。

    math::Vector3 cameraPos; ///< フロクセル格子を構築するカメラのワールド位置。
    float nearDistance = 0.1f; ///< フロクセル格子の手前端までのビュー空間距離（m）。
    math::Vector3 albedo; ///< 霧の散乱色。RGB ごとの成分。
    float farDistance = 64.0f; ///< フロクセル格子の奥端までのビュー空間距離（m）。
    math::Vector3 emissive; ///< 霧が自ら加える放射光の RGB 成分。
    float density = 0.02f; ///< 一様な媒体の消散係数（1/m）。

    float    anisotropy    = 0.4f; ///< Henyey–Greenstein 位相関数の g。正値は前方散乱。
    float    heightFalloff = 0.0f; ///< 基準高度を超えたときの密度の減衰係数（1/m）。
    float    heightStart   = 0.0f; ///< 密度の高度減衰を計算する基準のワールド Y 座標。
    /// @note スライス内のサンプル位置ずらし [0,1)。グリッドが粗いことによる
    /// @note 「霧の中の板」をフレーム間のちらつきへ散らすためのディザ。
    /// @note 単独で使うとちらつきがそのまま残る。必ず historyBlend の蓄積と対で使う。
    float    jitter        = 0.0f;

    uint32_t gridX = 0; ///< フロクセル格子の横方向のセル数。
    uint32_t gridY = 0; ///< フロクセル格子の縦方向のセル数。
    uint32_t gridZ = 0; ///< ビュー深度方向のスライス数。
    float    ambient = 1.0f; ///< 霧の散乱光に加える環境光の寄与。

    /// @note 前フレームのビュー射影。フロクセルのワールド座標を前フレームのグリッドへ
    /// @note 投影し直して履歴を引くのに使う (カメラが動いても履歴が付いてくる)。
    math::Matrix4 prevViewProj;
    /// @note 今フレームの寄与率。0 で履歴のみ、1 で蓄積なし (= 生のちらつき)。
    float    historyBlend = 1.0f;
    /// @note 履歴が使えないフレーム (初回 / 解像度変更 / 霧の再有効化) の印。
    uint32_t historyValid = 0;
    float    lightScattering = 1.0f; ///< 光源からの光を霧の散乱に反映する倍率。
    float    _pad         = 0.0f; ///< HLSL 側の定数配置に合わせて確保する予約領域。
};
static_assert(sizeof(FroxelFogCB) == 224,
    "FroxelFogCB must match FroxelFogConstants in Common/FroxelFogConstants.hlsli (224 bytes)");

/// @note フロクセル霧がフレームをまたいで持ち越す状態。実体はビュー単位で確保する。
/// @note グリッドは視錐台に貼り付くので、共有すると互いのボリュームを上書きし合い、
/// @note 相手のカメラ行列で履歴を引き直して霧が明滅する (prevViewProjection と同じ理由)。
struct FroxelFogViewState {
    /// @note 履歴の引き直しに使う前フレームのビュー射影。
    math::Matrix4 prevViewProjection = math::Matrix4::Identity(); ///< 現フレームのワールド位置を履歴画像上の位置へ投影する前フレームの行列。
    /// @note 前フレームのグリッド寸法。変わったフレームは履歴を捨てる (0 は「無効」の印)。
    uint32_t      grid[3]     = { 0u, 0u, 0u };
    /// @note スライス内サンプル位置のディザ列の位置。
    uint32_t      jitterIndex = 0u;
    /// @note 散乱ボリューム 2 枚のどちらへ書くか。毎フレーム反転する。
    bool          ping        = false;
};

}
