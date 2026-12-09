/// @file    GizmoProxy.hpp
/// @brief   OnDrawGizmos / OnDrawGizmosSelected の中から Gizmo / DebugDraw を呼ぶプロキシ。
/// @author  Hasegawa Jin
/// @date    2026-06-02
#pragma once
#include <Engine/Api.hpp>

#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <span>

namespace fbzz::renderer {
class DebugDraw;
}

namespace fbzz::scene {

/// @brief ギズモ描画の即時 API。座標はすべてワールド空間。
/// @pre OnDrawGizmos / OnDrawGizmosSelected の中でだけ呼ぶ (それ以外は assert)。
/// @note 深度テストの指定はコールバック 1 回ごとに既定 (off) へ戻る。
struct GizmoProxy {
    renderer::DebugDraw* debugDraw = nullptr; ///< 描き先のビューの記録器。エンジンがコールバックの前に注入し、後で nullptr へ戻す。非所有でスクリプトは触らない。

    /// @note 以降の線をシーン深度で遮蔽させるか。
    FBZZ_ENGINE_API void SetDepthTest(bool enabled) const;

    /// @brief 線を描く。
    /// @param[in] from 始点 (ワールド空間 [m])。
    /// @param[in] to 終点 (ワールド空間 [m])。
    /// @param[in] color 色 (RGBA)。
    FBZZ_ENGINE_API void DrawLine(const math::Vector3& from, const math::Vector3& to,
                  const math::Vector4& color = { 1.0f, 1.0f, 1.0f, 1.0f }) const;

    /// @brief 球のワイヤーを描く。
    /// @param[in] center 中心 (ワールド空間 [m])。
    /// @param[in] radius 半径 [m]。
    /// @param[in] color 色 (RGBA)。
    FBZZ_ENGINE_API void DrawSphere(const math::Vector3& center, float radius,
                    const math::Vector4& color = { 0.0f, 1.0f, 0.0f, 1.0f }) const;

    /// @brief ボックスのワイヤーを描く。
    /// @param[in] center 中心 (ワールド空間 [m])。
    /// @param[in] halfExtents 各軸の半サイズ [m]。
    /// @param[in] color 色 (RGBA)。
    FBZZ_ENGINE_API void DrawBox(const math::Vector3& center, const math::Vector3& halfExtents,
                 const math::Vector4& color = { 0.0f, 1.0f, 0.0f, 1.0f }) const;
};

} // namespace fbzz::scene
