/// @file    OcclusionCullerInternal.hpp
/// @brief   OcclusionCuller の投影・深度検査・ラスタライズ・内接球の各 .cpp が共有する、src 内部だけの型と宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>

namespace fbzz::renderer::occlusion_detail {

struct ProjectedPoint {
    double x, y, z;  ///< 投影した点の座標と深度。
};
struct ProjectedBounds {
    double minX, minY, maxX, maxY, nearest;  ///< 投影後の画面矩形と、最も手前の深度。
};

/// 頂点の投影に使うカメラの値 (ビュー行列・射影行列・ニアクリップ距離)。
struct ProjectionCamera {
    const math::Matrix4& view;        ///< ビュー行列。
    const math::Matrix4& projection;  ///< 射影行列。
    float nearZ;                      ///< ニアクリップ距離。
};

/// 深度画像へ書き込む先と、深度を 0〜1 へ直すための範囲。
struct DepthTarget {
    float nearZ;      ///< ニアクリップ距離。
    float farZ;       ///< ファークリップ距離。
    float* depths;    ///< 書き込み先の深度画像。
    bool& hasDepth;   ///< 何か書いたら真にする印。
};

bool ProjectPoint(const math::Vector3& vertex, const math::Matrix4& view, const math::Matrix4& projection,
    float nearZ, ProjectedPoint& point);

/// @note 4 頂点をレーンへ並べ、各成分の積・加算順は Matrix4::operator* と揃える。
/// @see Docs/design/math-simd.md SSE4.1 と非 FMA の演算順。
unsigned ProjectBoxPlane(const math::Vector3& low, const math::Vector3& high, float planeZ,
    const ProjectionCamera& camera, ProjectedPoint* points);

/// @note float のセルが double の閾値に届くのは、閾値を float へ切り上げた値に届くときに限る。
/// @note 非正規化数の閾値は、flush-to-zero (極小値を 0 扱いする CPU 設定) で結果が変わらないようスカラー比較にする。
/// @see Docs/design/math-simd.md SSE4.1 と非整列ロード。
bool HasVisibleDepthCell(const float* depths, int x0, int y0, int x1, int y1, double depth);

/// @note 画面内の頂点を含むセルは、外接矩形を使う深度検査の範囲にも含まれる。
float ReadCornerDepth(const ProjectedPoint& point, const float* depths);

/// @note 最近頂点の深度閾値は、既に投影した頂点だけで求めた閾値以下。
bool HasVisibleAabbCorner(const ProjectedPoint& point, float nearZ, float farZ, const float* depths);

bool TestProjectedBounds(const ProjectedBounds& bounds, float nearZ, float farZ, const float* depths);

} // namespace fbzz::renderer::occlusion_detail
