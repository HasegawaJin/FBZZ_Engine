/// @file    OcclusionCullerSphere.cpp
/// @brief   内接球 (形状の内側にぴったり収まる球) の被覆を使った、遮蔽判定と深度画像への書き込み。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "OcclusionCullerInternal.hpp"
#include <Math/Simd/Simd.hpp>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>


namespace fbzz::renderer {

using occlusion_detail::DepthTarget;
using occlusion_detail::HasVisibleAabbCorner;
using occlusion_detail::HasVisibleDepthCell;
using occlusion_detail::ProjectBoxPlane;
using occlusion_detail::ProjectPoint;
using occlusion_detail::ProjectedBounds;
using occlusion_detail::ProjectedPoint;
using occlusion_detail::ProjectionCamera;
using occlusion_detail::ReadCornerDepth;
using occlusion_detail::TestProjectedBounds;

namespace {
/// 外接矩形を広げる量 (画素)。誤差で端のセルを見落とさないための余裕。検査の範囲は広いほど安全側 (隠れていると誤判定しにくい)。
constexpr double SPHERE_PIXEL_MARGIN = 0.001;

/// ビュー空間の球 (中心の横・縦・奥行きと、誤差の余裕を含む半径)。
struct ViewSphere {
    double cx, cy, cz;  ///< 中心。cx, cy = 横・縦、cz = カメラからの奥行き。
    double radius;      ///< 半径 (float の丸め誤差ぶんの余裕を含む)。
};

/// 深度画像上の矩形 (画素)。
struct PixelRect {
    double minX, minY, maxX, maxY;  ///< 矩形の範囲。
};

/// ビュー空間の点を画素座標に変換する (射影行列を掛けて w で割り、画素へ)。投影できなければ false。
bool ProjectViewPoint(const math::Matrix4& proj, double x, double y, double z, double& sx, double& sy)
{
    const double w = double(proj.m[3][0])*x + double(proj.m[3][1])*y + double(proj.m[3][2])*z + proj.m[3][3];
    if (!std::isfinite(w) || w <= 0) {
        return false;
    }
    sx = ((double(proj.m[0][0])*x + double(proj.m[0][1])*y + double(proj.m[0][2])*z + proj.m[0][3])/w + 1)*0.5*OcclusionCuller::kWidth;
    sy = (1 - (double(proj.m[1][0])*x + double(proj.m[1][1])*y + double(proj.m[1][2])*z + proj.m[1][3])/w)*0.5*OcclusionCuller::kHeight;
    return std::isfinite(sx) && std::isfinite(sy);
}

/// 標準の透視・正投影 (x/y が分離する射影) で、球を包む箱の外接矩形を求める。
/// 同じ箱の全頂点の極値を 2 深度 (箱の手前面・奥面) で厳密に求める。SIMD で x と y を同時に計算する。
/// 投影できない場合は false。testOnly で左上の画素がまだ遮られていない (深度 1 = 最も遠い) なら、隠れていないので visible を真にして false を返す。
bool ProjectSphereRectSeparable(const math::Matrix4& proj, const ViewSphere& sphere, const float* depths, bool testOnly,
    PixelRect& rect, bool& visible)
{
    constexpr double kWidth = OcclusionCuller::kWidth, kHeight = OcclusionCuller::kHeight;
    const auto pixel = [](__m128d clip, __m128d w) {
        const auto shifted = _mm_addsub_pd(_mm_set1_pd(1.0), _mm_div_pd(clip, w));
        return _mm_mul_pd(_mm_mul_pd(shifted, _mm_set1_pd(0.5)), _mm_set_pd(kWidth, kHeight));
    };
    const auto scale = _mm_set_pd(proj.m[0][0], proj.m[1][1]);
    const auto low = _mm_set_pd(sphere.cx - sphere.radius, sphere.cy + sphere.radius);
    const auto high = _mm_set_pd(sphere.cx + sphere.radius, sphere.cy - sphere.radius);
    for (int side = 0; side < 2; ++side) {
        const double z = sphere.cz + (side ? sphere.radius : -sphere.radius);
        const double w = double(proj.m[3][2]) * z + proj.m[3][3];
        if (!std::isfinite(w) || w <= 0) {
            return false;
        }
        const auto offset = _mm_add_pd(_mm_mul_pd(_mm_set_pd(proj.m[0][2], proj.m[1][2]), _mm_set1_pd(z)),
            _mm_set_pd(proj.m[0][3], proj.m[1][3]));
        const auto leftTop = pixel(_mm_add_pd(_mm_mul_pd(scale, low), offset), _mm_set1_pd(w));
        const double a = _mm_cvtsd_f64(_mm_unpackhi_pd(leftTop, leftTop)), d = _mm_cvtsd_f64(leftTop);
        if (!std::isfinite(a) || !std::isfinite(d)) {
            return false;
        }
        // 検査だけのとき、左上の画素がまだ何も遮られていない (深度 1 = 最も遠い) なら、隠れていないのでここで可視と返せる。
        if (testOnly && ReadCornerDepth({a,d,z}, depths) == 1.0f) {
            return false;
        }
        const auto rightBottom = pixel(_mm_add_pd(_mm_mul_pd(scale, high), offset), _mm_set1_pd(w));
        const double b = _mm_cvtsd_f64(_mm_unpackhi_pd(rightBottom, rightBottom)), c = _mm_cvtsd_f64(rightBottom);
        if (!std::isfinite(b) || !std::isfinite(c)) {
            return false;
        }
        rect.minX = std::min({rect.minX, a, b});
        rect.maxX = std::max({rect.maxX, a, b});
        rect.minY = std::min({rect.minY, c, d});
        rect.maxY = std::max({rect.maxY, c, d});
    }
    visible = false;
    return true;
}

/// 球を包むビュー空間の箱 (8 頂点) を投影し、その外接矩形を求める。
/// 戻り値が false のときは、判定できない (または隠れていないと分かった) ので、呼び出し側は「可視」として返す。
/// r/z は透視投影の球を過小評価する。球を包むビュー空間の箱を全頂点で投影する。
/// @see https://www.pbr-book.org/4ed/Shapes/Basic_Shape_Interface Bounds must enclose every surface point.
bool ProjectSphereRect(const math::Matrix4& proj, const ViewSphere& sphere, const float* depths, bool testOnly, PixelRect& rect)
{
    rect.minX = std::numeric_limits<double>::infinity();
    rect.minY = rect.minX;
    rect.maxX = -rect.minX;
    rect.maxY = -rect.minX;
    if (proj.m[0][1] == 0 && proj.m[1][0] == 0 && proj.m[3][0] == 0 && proj.m[3][1] == 0) {
        bool visible = false;
        return ProjectSphereRectSeparable(proj, sphere, depths, testOnly, rect, visible);
    }
    // 特殊な射影行列 (x, y が分離しない) のときは、8 頂点を 1 つずつ投影して外接矩形を求める。
    for (int corner = 0; corner < 8; ++corner) {
        double sx, sy;
        if (!ProjectViewPoint(proj, sphere.cx + ((corner & 1) ? sphere.radius : -sphere.radius),
            sphere.cy + ((corner & 2) ? sphere.radius : -sphere.radius),
            sphere.cz + ((corner & 4) ? sphere.radius : -sphere.radius), sx, sy)) {
            return false;
        }
        rect.minX = (std::min)(rect.minX, sx);
        rect.maxX = (std::max)(rect.maxX, sx);
        rect.minY = (std::min)(rect.minY, sy);
        rect.maxY = (std::max)(rect.maxY, sy);
    }
    return true;
}

/// 内接球の中心深度にある円盤は実形状内部。円盤の内接正方形でセル全体が覆われる範囲だけ、球の背面深度を書く。
/// カメラが球の中にある・投影できない・範囲が画面外のときは何も書かない。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/conservative-rasterization Underestimated coverage for occluders.
void RasterInteriorDisc(const math::Matrix4& proj, bool orthographic, const ViewSphere& sphere, double interiorRadius,
    const DepthTarget& target)
{
    constexpr int kWidth = OcclusionCuller::kWidth, kHeight = OcclusionCuller::kHeight;
    // 球の中心を画素へ投影する。
    double sx, sy;
    if (!ProjectViewPoint(proj, sphere.cx, sphere.cy, sphere.cz, sx, sy)) {
        return;
    }
    // 球の画面上の大きさ。透視投影では奥行きで割る (遠いほど小さい)、正射影では割らない。
    const double scale = orthographic ? 1 : 1/sphere.cz;
    // 円に内接する正方形の半辺は、半径の 1/√2 倍。正方形なら矩形のセルで確実に覆える範囲が分かる。
    constexpr double INSCRIBED_SCALE = 0.7071067811865475;
    const double rx = interiorRadius*scale*std::abs(proj.m[0][0])*kWidth*0.5*INSCRIBED_SCALE;
    const double ry = interiorRadius*scale*std::abs(proj.m[1][1])*kHeight*0.5*INSCRIBED_SCALE;
    // 正方形の範囲を、少し内側に寄せて取る。
    const double left = sx - rx + SPHERE_PIXEL_MARGIN, right = sx + rx - SPHERE_PIXEL_MARGIN;
    const double top = sy - ry + SPHERE_PIXEL_MARGIN, bottom = sy + ry - SPHERE_PIXEL_MARGIN;
    if (left >= kWidth || top >= kHeight || right <= 0 || bottom <= 0) {
        return;
    }
    // 完全に覆われるセルの範囲 (外側へ出るセルは含めない)。
    const int ox0 = static_cast<int>(std::ceil(std::clamp(left, 0.0, double(kWidth))));
    const int oy0 = static_cast<int>(std::ceil(std::clamp(top, 0.0, double(kHeight))));
    const int ox1 = static_cast<int>(std::floor(std::clamp(right, 0.0, double(kWidth)))) - 1;
    const int oy1 = static_cast<int>(std::floor(std::clamp(bottom, 0.0, double(kHeight)))) - 1;
    // 実表面の出口は外接球の背面より手前。深度は遠方へ丸め、誤った手前判定を防ぐ。
    const float farDepth = std::nextafter(static_cast<float>(std::clamp(
        (sphere.cz + sphere.radius - target.nearZ)/(double(target.farZ) - target.nearZ), 0.0, 1.0)), std::numeric_limits<float>::infinity());
    // 範囲のセルに深度を書く。すでに手前の値があればそれを残す。
    for (int y = oy0; y <= oy1; ++y) {
        for (int x = ox0; x <= ox1; ++x) {
            target.depths[y * kWidth + x] = (std::min)(target.depths[y * kWidth + x], farDepth);
            target.hasDepth = true;
        }
    }
}
} // namespace

bool OcclusionCuller::TestAndRaster(const math::Vector3& worldCenter, float worldRadius,
    float opaqueInteriorRadius)
{
    // 球 (オブジェクトの外接球) を検査し、隠れていなければ、必要なら内接球を遮蔽物として登録する。
    // worldCenter/worldRadius: 外接球 (オブジェクトを完全に包む球)。検査に使う。
    // opaqueInteriorRadius: オブジェクトの内側に必ず収まる球の半径。0 以下なら遮蔽物としては登録しない (検査だけ)。
    // 戻り値: false = 外接球全体が既存の遮蔽物に隠れている (描画を省ける)。true = 見える、または判定できない。

    // 遮蔽物がまだ無く、登録もしないなら、検査しても必ず「見える」なので何もしない。
    if (!m_hasDepth && !(opaqueInteriorRadius > 0)) {
        return true;
    }
    // 無効なビューや不正な球 (NaN、半径 0 以下) は判定できないので「見える」にする。
    if (!m_valid || !std::isfinite(worldRadius) || worldRadius <= 0
        || !std::isfinite(worldCenter.x) || !std::isfinite(worldCenter.y) || !std::isfinite(worldCenter.z)) {
        return true;
    }
    // 球の中心をビュー空間へ変換する (double で計算して丸め誤差を減らす)。
    const auto transform = [&](int row) {
        return double(m_view.m[row][0])*worldCenter.x + double(m_view.m[row][1])*worldCenter.y
            + double(m_view.m[row][2])*worldCenter.z + m_view.m[row][3];
    };
    // 球の半径に、float の丸め誤差ぶんの余裕を足す。メッシュの外接球の証明で許容している誤差と同じ大きさで、検査にも背面深度にも使う。
    const ViewSphere sphere{transform(0), transform(1), transform(2),
        double(worldRadius) + (std::max)(1.0, double(worldRadius))*1.0e-5};
    if (!std::isfinite(sphere.cx) || !std::isfinite(sphere.cy) || !std::isfinite(sphere.cz) || sphere.cz - sphere.radius <= m_nearZ) {
        return true;
    }
    // 球を包むビュー空間の箱 (8 頂点) を投影し、その外接矩形を求める。
    PixelRect rect;
    if (!ProjectSphereRect(m_proj, sphere, m_depth, !(opaqueInteriorRadius > 0), rect)) {
        return true;
    }
    // 外接矩形を広げる (誤差で端のセルを見落とさないため)。
    rect.minX -= SPHERE_PIXEL_MARGIN;
    rect.minY -= SPHERE_PIXEL_MARGIN;
    rect.maxX += SPHERE_PIXEL_MARGIN;
    rect.maxY += SPHERE_PIXEL_MARGIN;
    if (rect.minX >= kWidth || rect.minY >= kHeight || rect.maxX < 0 || rect.maxY < 0) {
        return true;
    }
    // 画面内に切り詰めてセル番号にする。矩形が画面外なら、ここでは判定できないので可視にする (上の if)。
    const int x0 = static_cast<int>(std::clamp(rect.minX, 0.0, double(kWidth - 1)));
    const int y0 = static_cast<int>(std::clamp(rect.minY, 0.0, double(kHeight - 1)));
    const int x1 = static_cast<int>(std::clamp(rect.maxX, 0.0, double(kWidth - 1)));
    const int y1 = static_cast<int>(std::clamp(rect.maxY, 0.0, double(kHeight - 1)));
    // 球の最前面の深度 (0〜1)。この範囲のセルがすべてこれより手前の値なら、球は隠れている。
    const double nearDepth = std::clamp((sphere.cz - sphere.radius - m_nearZ)/(double(m_farZ) - m_nearZ), 0.0, 1.0);
    // 隠れていれば false (登録は不要)。
    if (!HasVisibleDepthCell(m_depth, x0, y0, x1, y1, nearDepth)) {
        return false;
    }
    // ここからは遮蔽物としての登録。内接球が無い・不正、またはカメラが球の中にある場合は登録せず、可視として返す。
    if (!std::isfinite(opaqueInteriorRadius) || opaqueInteriorRadius <= 0 || opaqueInteriorRadius > worldRadius
        || sphere.cx*sphere.cx + sphere.cy*sphere.cy + sphere.cz*sphere.cz <= sphere.radius*sphere.radius) {
        return true;
    }
    RasterInteriorDisc(m_proj, m_orthographic, sphere, opaqueInteriorRadius, DepthTarget{m_nearZ, m_farZ, m_depth, m_hasDepth});
    return true;
}

} // namespace fbzz::renderer
