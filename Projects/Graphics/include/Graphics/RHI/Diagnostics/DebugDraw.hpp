/// @file    DebugDraw.hpp
/// @brief   ワイヤーフレームのデバッグ描画ユーティリティ。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Graphics/Api.hpp>

#include "Graphics/RHI/IRenderContext.hpp"
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace fbzz::renderer {

class ResourceManager;

/// @brief デバッグ描画 1 頂点。DebugDraw.hlsl の頂点入力と一致させること。
struct DebugDrawVertex {
    math::Vector3 position;
    math::Vector4 color;
};

/// @brief Replay で流し直す層。
enum class DebugDrawLayer : uint8_t {
    Overlay     = 1, ///< 深度なしの線
    DepthTested = 2, ///< 深度テストありの線と塗りつぶし三角形
    All         = 3,
};

/// @brief BeginCapture〜EndCapture の間に積まれた頂点。GPU へは出していない。
struct DebugDrawCapture {
    std::vector<DebugDrawVertex> overlayLines;
    std::vector<DebugDrawVertex> depthLines;
    std::vector<DebugDrawVertex> triangles;

    void Clear() { overlayLines.clear(); depthLines.clear(); triangles.clear(); }
    [[nodiscard]] bool Empty() const
    {
        return overlayLines.empty() && depthLines.empty() && triangles.empty();
    }
};

/// @brief 円軌道のガイドと、軌道を調べる対象の現在位置。
struct DebugOrbit {
    math::Vector3 center{}; ///< ガイド円の中心のワールド座標 [m]。
    math::Vector3 target{}; ///< 対象の現在のワールド座標 [m]。
    math::Vector3 normal{0, 1, 0}; ///< 軌道面のワールド法線。正規化不要。
    float radius = 1.0f; ///< ガイド円の半径 [m]。0 以下なら円を省略する。
    math::Vector4 guideColor{1, 1, 1, 1}; ///< ガイド円の色。
    math::Vector4 targetColor{1, 1, 1, 1}; ///< 対象への線と目印の色。
    float markerRadius = 0.0f; ///< 対象位置を示すワイヤー球の半径 [m]。0 以下なら省略する。
};

/// @brief 線分・箱・球などをフレーム内バッチへ集め、Flush で LINE_LIST としてまとめて描く。
/// @note 描画命令は BeginFrame〜Flush の区間 (または BeginCapture〜EndCapture) でだけ有効。
/// @note バッチが満杯になると自動で Flush してから積む。呼び出し側の見積もりは不要。
class DebugDraw {
public:
    /// @brief リソースを遅延初期化し、VP 行列を設定してバッチを空にする。深度テストは off に戻る。
    FBZZ_GRAPHICS_API static void BeginFrame(IRenderContext& r, ResourceManager& resources, const math::Matrix4& viewProjection);
    /// @brief 蓄積した頂点を Submit してバッチを空にする。1 フレームに何度呼んでもよい。
    /// @note Flush ごとに別の頂点バッファを借りる (DX12 は Submit が記録なので上書きすると壊れる)。
    FBZZ_GRAPHICS_API static void Flush();

    /// @brief 以降の描画命令を GPU へ出さず out へ記録する。上限なし。
    /// @note 別ビューのパス実行中に呼ばないこと (バッチ先が差し替わる)。
    FBZZ_GRAPHICS_API static void BeginCapture(DebugDrawCapture& out);
    FBZZ_GRAPHICS_API static void EndCapture();
    /// @brief 記録した頂点のうち layers をバッチへ積み直す。BeginFrame の区間内で呼ぶ。
    FBZZ_GRAPHICS_API static void Replay(IRenderContext& r, const DebugDrawCapture& capture, DebugDrawLayer layers);

    /// @brief true の間、線を深度テストありのバッチへ積む。
    FBZZ_GRAPHICS_API static void SetDepthTest(bool enabled);
    [[nodiscard]] FBZZ_GRAPHICS_API static bool IsDepthTest();

    [[nodiscard]] FBZZ_GRAPHICS_API static size_t PendingLineVertices();
    [[nodiscard]] FBZZ_GRAPHICS_API static size_t PendingTriangleVertices();
    [[nodiscard]] FBZZ_GRAPHICS_API static size_t MaxBatchVertices();

    FBZZ_GRAPHICS_API static void Line(IRenderContext& r, const math::Vector3& from, const math::Vector3& to,
                     const math::Vector4& color = {1,1,1,1});
    /// @brief 深度テストありの線分。グリッドのような «世界に置かれた線» 用。
    FBZZ_GRAPHICS_API static void LineDepthTested(IRenderContext& r, const math::Vector3& from, const math::Vector3& to,
                                const math::Vector4& color = {1,1,1,1});

    /// @brief 破線。同じ形の実線と重なっても両方読めるようにする線種。
    /// @param[in] dashLength 実線 1 本ぶんのワールド長の目安 [m]。
    /// @param[in] maxDashes 1 線分あたりの分割上限。
    FBZZ_GRAPHICS_API static void LineDashed(IRenderContext& r, const math::Vector3& from, const math::Vector3& to,
                           const math::Vector4& color = {1,1,1,1},
                           float dashLength = 0.06f, int maxDashes = 8);
    [[nodiscard]] FBZZ_GRAPHICS_API static size_t DashedLineMaxVertices(int maxDashes = 8);

    /// @brief 折れ線。closed で末尾→先頭も結ぶ。
    FBZZ_GRAPHICS_API static void Polyline(IRenderContext& r, std::span<const math::Vector3> points, bool closed = false,
                         const math::Vector4& color = {1,1,1,1});

    FBZZ_GRAPHICS_API static void Box(IRenderContext& r, const math::Vector3& center, const math::Vector3& halfExtents,
                    const math::Vector4& color = {0,1,0,1});
    FBZZ_GRAPHICS_API static void Box(IRenderContext& r, const math::Vector3& center, const math::Vector3& halfExtents,
                    const math::Quaternion& rotation, const math::Vector4& color = {0,1,0,1});
    FBZZ_GRAPHICS_API static void Sphere(IRenderContext& r, const math::Vector3& center, float radius,
                       const math::Vector4& color = {0,1,0,1});
    /// @param[in] halfHeight 両端の半球中心までの距離 (半球は含まない)。軸はローカル Y。
    FBZZ_GRAPHICS_API static void Capsule(IRenderContext& r, const math::Vector3& center, float radius, float halfHeight,
                        const math::Vector4& color = {0,1,0,1});
    FBZZ_GRAPHICS_API static void Capsule(IRenderContext& r, const math::Vector3& center, float radius, float halfHeight,
                        const math::Quaternion& rotation, const math::Vector4& color = {0,1,0,1});

    /// @brief normal に直交する平面上の円。
    /// @param[in] normal 長さ 0 のときは描かない。
    FBZZ_GRAPHICS_API static void Circle(IRenderContext& r, const math::Vector3& center, const math::Vector3& normal,
                       float radius, const math::Vector4& color = {1,1,1,1});
    /// @brief 円軌道のガイド、中心から現在位置への線と目印を積む。
    /// @param[in,out] renderer 描画に使うレンダラーへの借用。
    /// @param[in] orbit 円の位置と対象の現在位置。座標・法線・半径には有限値を渡す。
    /// @note 法線の長さがほぼ 0 ならガイド円を省略する。現在位置はワールド座標のまま線の終点に使う。
    FBZZ_GRAPHICS_API static void Orbit(IRenderContext& renderer, const DebugOrbit& orbit);
    /// @brief normal まわりに fromDirection から angleRadians だけ回る円弧 (右手系で正方向)。
    /// @param[in] fromDirection normal に射影して使う。平行なら描かない。
    FBZZ_GRAPHICS_API static void Arc(IRenderContext& r, const math::Vector3& center, const math::Vector3& normal,
                    const math::Vector3& fromDirection, float radius, float angleRadians,
                    const math::Vector4& color = {1,1,1,1});

    /// @param[in] headLength ヘッドのワールド長。シャフトを超えるとクランプする。
    FBZZ_GRAPHICS_API static void Arrow(IRenderContext& r,
                      const math::Vector3& from, const math::Vector3& to,
                      float headLength = 0.2f, float headRadius = 0.05f,
                      const math::Vector4& color = {1,1,0,1});

    /// @param[in] direction 頂点から底面への向き。正規化不要、長さ 0 なら描かない。
    FBZZ_GRAPHICS_API static void Cone(IRenderContext& r,
                     const math::Vector3& apex, const math::Vector3& direction,
                     float height, float baseRadius,
                     const math::Vector4& color = {1,1,0,1});

    /// @brief 凸ポリゴンを半透明で塗る (fan 分割・深度テストあり)。
    FBZZ_GRAPHICS_API static void FilledPolygon(IRenderContext& r, const math::Vector3* vertices, size_t count,
                              const math::Vector4& color = {0.12f, 0.35f, 0.90f, 0.30f});
};

} // namespace fbzz::renderer
