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
struct DebugDrawGpu;

/// @brief デバッグ描画 1 頂点。DebugDraw.hlsl の頂点入力と一致させること。
struct DebugDrawVertex {
    math::Vector3 position;  ///< 頂点位置 (ワールド空間 [m])。
    math::Vector4 color;  ///< 頂点色 (RGBA)。
};

/// @brief Replay で流し直す層。
enum class DebugDrawLayer : uint8_t {
    Overlay     = 1, ///< 深度なしの線
    DepthTested = 2, ///< 深度テストありの線と塗りつぶし三角形
    All         = 3,
};

/// @brief BeginCapture〜EndCapture の間に積まれた頂点。GPU へは出していない。
struct DebugDrawCapture {
    std::vector<DebugDrawVertex> overlayLines;  ///< 深度テストなしで手前に描く線の頂点。
    std::vector<DebugDrawVertex> depthLines;  ///< 深度テストありの線の頂点。
    std::vector<DebugDrawVertex> triangles;  ///< 三角形の頂点。

    /// @brief 取り込んだ頂点をすべて消す。
    void Clear()
    {
        overlayLines.clear();
        depthLines.clear();
        triangles.clear();
    }
    /// @brief 取り込んだ頂点が無いかを返す。
    [[nodiscard]] bool Empty() const
    {
        return overlayLines.empty() && depthLines.empty() && triangles.empty();
    }
};

/// @brief 深度なしの線のうち、シーンの物に隠れた部分だけを薄く描く指定。
/// @note 線は隠れても消えない。壁の向こうにある物も位置を読めて、手前にある物とは濃さで見分けられる。
struct DebugDrawOcclusion {
    ResourceHandle<TextureTag> sceneDepth{}; ///< 比べるカメラの深度 (Reversed-Z)。無効なら、すべて同じ濃さで描く。
    float targetWidth = 0.0f; ///< 描き先の幅 [px]。深度と大きさが違うときに位置を合わせる。
    float targetHeight = 0.0f; ///< 描き先の高さ [px]。
    float hiddenOpacity = 0.25f; ///< 隠れた部分の不透明度に掛ける倍率 (0〜1)。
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

/// @brief 線分・箱・球などをバッチへ集め、Flush で LINE_LIST としてまとめて描くビュー単位の記録器。
/// @note 持ち主はビューの資源 (RenderViewResources::debugDraw) で、文脈 (RenderViewInputs::debugDraw) はそれを借りる。ビュー 1 つにつき 1 つで、バッチの容量はフレームをまたいで残り、BeginFrame は容量を手放さず空にする。ビュー同士はバッチも記録先も共有しない。
/// @note 描画命令は BeginFrame〜Flush の区間 (または BeginCapture〜EndCapture) でだけ有効。
/// @note バッチが満杯になると自動で Flush してから積む。呼び出し側の見積もりは不要。
/// @note シェーダー・パイプライン・頂点バッファのプールは ResourceManager ごとの持ち主 (DebugDrawGpu) が持ち、この型は借りるだけ。
/// @note 別スレッドから同じ実体を同時に呼ばないこと。
class DebugDraw {
public:
    /// @brief リソースを遅延初期化し、VP 行列を設定してバッチを空にする。深度テストは off に戻る。
    FBZZ_GRAPHICS_API void BeginFrame(IRenderContext& renderer, ResourceManager& resources, const math::Matrix4& viewProjection);
    /// @brief 蓄積した頂点を Submit してバッチを空にする。1 フレームに何度呼んでもよい。
    /// @note Flush ごとに別の頂点バッファを借りる (DX12 は Submit が記録なので上書きすると壊れる)。
    FBZZ_GRAPHICS_API void Flush();

    /// @brief 以降の描画命令を GPU へ出さず out へ記録する。上限なし。
    /// @note 入れ子にできない。記録中は BeginFrame の区間でなくても描画命令を受け付ける。
    FBZZ_GRAPHICS_API void BeginCapture(DebugDrawCapture& out);
    FBZZ_GRAPHICS_API void EndCapture();
    /// @brief 記録した頂点のうち layers をバッチへ積み直す。BeginFrame の区間内で呼ぶ。
    FBZZ_GRAPHICS_API void Replay(const DebugDrawCapture& capture, DebugDrawLayer layers);

    /// @brief 深度なしの線に、隠れた部分を薄くする描き方を使う。次の BeginFrame で解除される。
    /// @param[in] occlusion 比べる深度と、隠れた部分の濃さ。
    /// @pre BeginFrame の後、Flush の前に呼ぶ。sceneDepth は、このパスが読むと申告した資源であること。
    /// @note 深度が無効か、専用のシェーダーを読み込めないときは、ふつうの線で描く。
    FBZZ_GRAPHICS_API void SetOcclusion(const DebugDrawOcclusion& occlusion);

    /// @brief true の間、線を深度テストありのバッチへ積む。
    FBZZ_GRAPHICS_API void SetDepthTest(bool enabled);
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsDepthTest() const;

    [[nodiscard]] FBZZ_GRAPHICS_API size_t PendingLineVertices() const;
    [[nodiscard]] FBZZ_GRAPHICS_API size_t PendingTriangleVertices() const;
    [[nodiscard]] FBZZ_GRAPHICS_API static size_t MaxBatchVertices();

    FBZZ_GRAPHICS_API void Line(const math::Vector3& from, const math::Vector3& to,
                     const math::Vector4& color = {1,1,1,1});
    /// @brief 深度テストありの線分。グリッドのような «世界に置かれた線» 用。
    FBZZ_GRAPHICS_API void LineDepthTested(const math::Vector3& from, const math::Vector3& to,
                                const math::Vector4& color = {1,1,1,1});

    /// @brief 破線。同じ形の実線と重なっても両方読めるようにする線種。
    /// @param[in] dashLength 実線 1 本ぶんのワールド長の目安 [m]。
    /// @param[in] maxDashes 1 線分あたりの分割上限。
    FBZZ_GRAPHICS_API void LineDashed(const math::Vector3& from, const math::Vector3& to,
                           const math::Vector4& color = {1,1,1,1},
                           float dashLength = 0.06f, int maxDashes = 8);
    [[nodiscard]] FBZZ_GRAPHICS_API static size_t DashedLineMaxVertices(int maxDashes = 8);

    /// @brief 折れ線。closed で末尾→先頭も結ぶ。
    FBZZ_GRAPHICS_API void Polyline(std::span<const math::Vector3> points, bool closed = false,
                         const math::Vector4& color = {1,1,1,1});

    FBZZ_GRAPHICS_API void Box(const math::Vector3& center, const math::Vector3& halfExtents,
                    const math::Vector4& color = {0,1,0,1});
    FBZZ_GRAPHICS_API void Box(const math::Vector3& center, const math::Vector3& halfExtents,
                    const math::Quaternion& rotation, const math::Vector4& color = {0,1,0,1});
    FBZZ_GRAPHICS_API void Sphere(const math::Vector3& center, float radius,
                       const math::Vector4& color = {0,1,0,1});
    /// @param[in] halfHeight 両端の半球中心までの距離 (半球は含まない)。軸はローカル Y。
    FBZZ_GRAPHICS_API void Capsule(const math::Vector3& center, float radius, float halfHeight,
                        const math::Vector4& color = {0,1,0,1});
    FBZZ_GRAPHICS_API void Capsule(const math::Vector3& center, float radius, float halfHeight,
                        const math::Quaternion& rotation, const math::Vector4& color = {0,1,0,1});

    /// @brief normal に直交する平面上の円。
    /// @param[in] normal 長さ 0 のときは描かない。
    FBZZ_GRAPHICS_API void Circle(const math::Vector3& center, const math::Vector3& normal,
                       float radius, const math::Vector4& color = {1,1,1,1});
    /// @brief 円軌道のガイド、中心から現在位置への線と目印を積む。
    /// @param[in] orbit 円の位置と対象の現在位置。座標・法線・半径には有限値を渡す。
    /// @note 法線の長さがほぼ 0 ならガイド円を省略する。現在位置はワールド座標のまま線の終点に使う。
    FBZZ_GRAPHICS_API void Orbit(const DebugOrbit& orbit);
    /// @brief normal まわりに fromDirection から angleRadians だけ回る円弧 (右手系で正方向)。
    /// @param[in] fromDirection normal に射影して使う。平行なら描かない。
    FBZZ_GRAPHICS_API void Arc(const math::Vector3& center, const math::Vector3& normal,
                    const math::Vector3& fromDirection, float radius, float angleRadians,
                    const math::Vector4& color = {1,1,1,1});

    /// @param[in] headLength ヘッドのワールド長。シャフトを超えるとクランプする。
    FBZZ_GRAPHICS_API void Arrow(const math::Vector3& from, const math::Vector3& to,
                      float headLength = 0.2f, float headRadius = 0.05f,
                      const math::Vector4& color = {1,1,0,1});

    /// @param[in] direction 頂点から底面への向き。正規化不要、長さ 0 なら描かない。
    FBZZ_GRAPHICS_API void Cone(const math::Vector3& apex, const math::Vector3& direction,
                     float height, float baseRadius,
                     const math::Vector4& color = {1,1,0,1});

    /// @brief 凸ポリゴンを半透明で塗る (fan 分割・深度テストあり)。
    FBZZ_GRAPHICS_API void FilledPolygon(const math::Vector3* vertices, size_t count,
                              const math::Vector4& color = {0.12f, 0.35f, 0.90f, 0.30f});

private:
    [[nodiscard]] bool CanDraw() const { return m_renderer != nullptr || m_capture != nullptr; }
    void PushPrimitive(std::vector<DebugDrawVertex>& batch, const DebugDrawVertex* vertices, size_t count);
    void AddSegmentTo(bool depthTested, const math::Vector3& a, const math::Vector3& b, const math::Vector4& color);
    void AddSegment(const math::Vector3& a, const math::Vector3& b, const math::Vector4& color);
    /// @brief 円弧の形 (axis1 / axis2 が張る平面上、fromAngle から toAngle [rad] を segments 本の線分に分ける)。
    struct ArcShape {
        math::Vector3 center; ///< 円の中心。
        math::Vector3 axis1; ///< 角度 0 の方向の単位ベクトル。
        math::Vector3 axis2; ///< 角度 π/2 の方向の単位ベクトル。
        float radius = 0.0f; ///< 半径。
        float fromAngle = 0.0f; ///< 開始角 [rad]。
        float toAngle = 0.0f; ///< 終了角 [rad]。
        int segments = 1; ///< 線分の本数。
    };
    void AddArc(const ArcShape& arc, const math::Vector4& color);
    void AddCircle(const math::Vector3& center, const math::Vector3& axis1, const math::Vector3& axis2,
                   float radius, const math::Vector4& color);
    void AddFilledTriangle(const math::Vector3& a, const math::Vector3& b, const math::Vector3& c,
                           const math::Vector4& color);
    void ReplayInto(std::vector<DebugDrawVertex>& batch, const std::vector<DebugDrawVertex>& source, size_t stride);

    IRenderContext*                m_renderer  = nullptr; ///< BeginFrame で借りた記録先。非所有。Flush を呼ぶ間は生きていること。
    ResourceManager*               m_resources = nullptr; ///< BeginFrame で借りた資源管理器。非所有。
    DebugDrawGpu*                  m_gpu       = nullptr; ///< m_resources の寿命フックが持つ GPU 資源。非所有。
    std::vector<DebugDrawVertex>   m_batch;               ///< 深度テストなしの線。
    std::vector<DebugDrawVertex>   m_depthBatch;          ///< 深度テストありの線。
    std::vector<DebugDrawVertex>   m_triBatch;            ///< 塗りつぶし三角形。
    bool                           m_depthTest = false;   ///< true の間、線は m_depthBatch へ積む。
    math::Matrix4                  m_viewProjection;      ///< BeginFrame で受け取ったビュー射影行列。描き方を切り替えるときに定数へ書く。
    DebugDrawOcclusion             m_occlusion;           ///< 深度なしの線を、シーンの深度と比べて描く指定。sceneDepth が無効なら比べない。
    DebugDrawCapture*              m_capture   = nullptr; ///< 記録中の出力先。非所有。null なら GPU へ出す経路。
};

} // namespace fbzz::renderer
