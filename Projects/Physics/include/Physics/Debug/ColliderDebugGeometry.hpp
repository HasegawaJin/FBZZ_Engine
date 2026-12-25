/// @file    ColliderDebugGeometry.hpp
/// @brief   コライダー可視化用のワイヤージオメトリ生成。
/// @author  Hasegawa Jin
/// @date    2026-05-24
#pragma once
#include <Physics/Api.hpp>

#include <Math/LinearAlgebra/Vector3.hpp>
#include <Physics/Collision/Shapes/Collider.hpp>
#include <cstddef>
#include <vector>

namespace fbzz::math { struct Frustum; }

namespace fbzz::physics
{
    /// @note Renderer へ直接依存しないよう、Physics は線分リストだけを返す。
    struct DebugLine
    {
        math::Vector3 from; ///< デバッグ線分の始点のワールド座標 [m]。
        math::Vector3 to; ///< デバッグ線分の終点のワールド座標 [m]。
    };

    /// @brief 可視化の視点。面の格子をどこへ、どの細かさで出すかを決める。
    /// @note メッシュと地形は 1 個で 10 万三角形を超える。限られた本数を、見ている場所の近くへ使う。
    struct ColliderDebugView
    {
        math::Vector3 cameraPosition{}; ///< カメラのワールド位置 [m]。
        float surfaceRadius = 80.0f; ///< 三角形メッシュの面の格子を出す距離 [m]。輪郭は距離に関係なく出す。
        bool enabled = false; ///< false なら視点を使わず、形の全体を同じ細かさで返す。
        const math::Frustum* frustum = nullptr; ///< 非 null なら、この視錐台の外にある面の格子を省く。呼び出しの間だけ借りる。
    };

    struct ColliderDebugGeometry
    {
        std::vector<DebugLine> lines; ///< コライダーのデバッグ表示に使うワールド線分。

        /// @note lines の先頭 outlineLineCount 本が形の輪郭 (箱の辺・メッシュの角)、残りが面の内側の格子。
        /// @note 並び順で表す理由: 線ごとに種別を持たせると、本数の多いメッシュで線分リストが倍近く太る。
        std::size_t outlineLineCount = 0; ///< 先頭から、形の輪郭を表す線分の数。
    };

    /// @brief 表示の前に、形から一度だけ求めればよいデータを作っておく。作成済みなら何もしない。
    /// @param[in,out] collider 表示するコライダー。衝突の判定に使うデータは変えない。
    /// @note 三角形メッシュの輪郭の稜線が対象。準備していないメッシュは、面の格子だけを返す。
    /// @warning collider を読む処理と同時に呼ばないこと。描画の前の同期段で呼ぶ。
    FBZZ_PHYSICS_API void PrepareColliderDebugGeometry(Collider& collider);

    /// @brief 視点を使わずに、コライダーの形を表す線分を作る。
    /// @param[in] collider ワールド姿勢を反映済みのコライダー。
    FBZZ_PHYSICS_API ColliderDebugGeometry BuildColliderDebugGeometry(const Collider& collider);

    /// @brief カメラに合わせて、メッシュと地形の格子の範囲と細かさを決める。
    /// @param[in] collider ワールド姿勢を反映済みのコライダー。
    /// @param[in] view カメラの位置と、格子を出す範囲。
    FBZZ_PHYSICS_API ColliderDebugGeometry BuildColliderDebugGeometry(const Collider& collider,
                                                     const ColliderDebugView& view);

} // namespace fbzz::physics
