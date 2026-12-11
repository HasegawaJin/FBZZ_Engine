/// @file    WaterMediumScreenTiles.cpp
/// @brief   水域の光学計算が及ぶ範囲の画面タイルへの投影 (水が見えない画素のスキップ用)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterMediumPlan.hpp"
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
namespace fbzz::renderer::water_medium {
namespace {
/// @brief 余裕を持たせた箱 (視線が通りうる範囲) が、画面のどのタイル (区画) に重なるかを求める。前方の半空間にある部分だけを使う。
/// @note 光を進める計算は近クリップ面より手前から始まることがあるので、クリップは W=0 の面でだけ行う。
[[nodiscard]] std::array<uint16_t, 2> ProjectScreenTiles(const Bounds3& bounds,
                                                         const math::Matrix4& viewProjection)
{
    // 箱の 8 つの角をクリップ空間へ変換して、画面上の X・Y の範囲 (NDC: -1 から 1 に正規化した画面座標) を求め、重なるタイルを、軸ごとのビットの集合 (masks) として返す。
    constexpr double infinity = std::numeric_limits<double>::infinity();
    std::array<double, 2> minimum{infinity, infinity}, maximum{-infinity, -infinity};
    // 1 つの点の画面上の位置を、範囲へ含める。W が 0 以下 (カメラの後ろか真横) のときは有限に決まらないので、その方向は無限まで広げる。
    const auto include = [&](uint32_t axis, double numerator, double w) {
        if (w > 0.0) {
            const double ndc = numerator / w;
            minimum[axis] = (std::min)(minimum[axis], ndc);
            maximum[axis] = (std::max)(maximum[axis], ndc);
        } else {
            // A box edge reaching the camera plane can project without a finite bound on either side.
            if (numerator <= 1.0e-6) {
                minimum[axis] = -infinity;
            }
            if (numerator >= -1.0e-6) {
                maximum[axis] = infinity;
            }
        }
    };
    struct ClipCorner {
        double x, y, w;
    };
    std::array<ClipCorner, 8> corners;
    // 箱の 8 つの角を、行列で変換する。
    for (uint32_t i = 0; i < corners.size(); ++i) {
        const double x = (i & 1u) ? bounds.maximum.x : bounds.minimum.x;
        const double y = (i & 2u) ? bounds.maximum.y : bounds.minimum.y;
        const double z = (i & 4u) ? bounds.maximum.z : bounds.minimum.z;
        const auto project = [&](uint32_t row) {
            const auto& m = viewProjection.m[row];
            return m[0] * x + m[1] * y + m[2] * z + m[3];
        };
        auto& corner = corners[i];
        corner = {project(0u), project(1u), project(3u)};
        if (corner.w >= 0.0) {
            include(0u, corner.x, corner.w);
            include(1u, corner.y, corner.w);
        }
    }
    for (uint32_t i = 0; i < corners.size(); ++i) {
        // 箱の 12 本の辺のうち、W=0 の面をまたぐものについて、面との交点を求め、範囲へ含める。
        for (uint32_t edge : {1u, 2u, 4u}) {
            if (i & edge) {
                continue;
            }
            const auto& a = corners[i];
            const auto& b = corners[i | edge];
            if ((a.w < 0.0) == (b.w < 0.0)) {
                continue;
            }
            const double t = a.w / (a.w - b.w);
            include(0u, std::lerp(a.x, b.x, t), 0.0);
            include(1u, std::lerp(a.y, b.y, t), 0.0);
        }
    }
    std::array<uint16_t, 2> masks{};
    // 画面 (-1 から 1) を SCREEN_TILE_COUNT 個に分けたタイルの幅。重なりの判定では、投影や逆投影の丸め誤差を吸収するため、範囲を半タイルぶん広げる。
    constexpr double tileStep = 2.0 / SCREEN_TILE_COUNT;
    // Expand by half a tile to cover projection and inverse-projection roundoff.
    for (uint32_t axis = 0; axis < masks.size(); ++axis) {
        for (uint32_t tile = 0; tile < SCREEN_TILE_COUNT; ++tile) {
            const double lower = -1.0 + tileStep * (tile - 0.5);
            const double upper = -1.0 + tileStep * (tile + 1.5);
            if (minimum[axis] <= upper && maximum[axis] >= lower) {
                masks[axis] |= static_cast<uint16_t>(1u << tile);
            }
        }
    }
    return masks;
}
}

bool BuildScreenTileRows(const Camera& camera, const RenderViewLayout& layout, const std::vector<BodyCandidate>& bodies,
    ScreenTileRows& rows)
{
    // 水中の媒質が影響する画面上のタイルを、行ごとのビットの集合 (rows) として作る。後のシェーダーが、影響の無いタイルでは媒質の計算を省くために使う。作れなかったときは偽を返す。
    const auto viewProjection = MakeJitteredViewProjection(camera, layout.taaJitterNdcX, layout.taaJitterNdcY);
    if (!IsFinite(viewProjection) || !IsFinite(camera.m_position)
        || !(camera.m_near > 0.0f && camera.m_far > camera.m_near)) {
        return false;
    }
    // 光学的な計算 (水中の光の通り方) を行う水域のうち、最も長い距離を求める。シェーダーは、全水域のうち最長の距離を使うため。
    float reach = 0.0f;
    for (const auto& body : bodies) {
        if (body.medium->opticalEnabled) {
            reach = (std::max)(reach, body.medium->maxDistance);
        }
    }
    if (reach <= 0.0f) {
        return false;
    }
    // カメラの位置の大きさと距離に応じた余白 (padding) を作る。数値の誤差で範囲が足りなくならないようにするため。
    const auto& origin = camera.m_position;
    const float padding = 0.1f + 2.0e-5f * (std::max)({
        std::abs(origin.x), std::abs(origin.y), std::abs(origin.z), reach});
    const math::Vector3 guard{padding, padding, padding};
    for (const auto& body : bodies) {
        if (!body.medium->opticalEnabled) {
            continue;
        }
        // 水域ごとに、物理的な範囲の箱を余白つきで作る。透視投影なら、カメラから届く距離の範囲にも絞る。
        Bounds3 bounds{{body.bounds.x, body.physicalMinimumY, body.bounds.y},
                       {body.bounds.z, body.physicalMaximumY, body.bounds.w}};
        if (!(bounds.minimum.y < bounds.maximum.y)) {
            return false;
        }
        bounds.minimum -= guard;
        bounds.maximum += guard;
        if (!IsOrthographicProjection(camera.m_projection)) {
            const float limit = reach + padding;
            bounds.minimum = {(std::max)(bounds.minimum.x, origin.x - limit),
                              (std::max)(bounds.minimum.y, origin.y - limit),
                              (std::max)(bounds.minimum.z, origin.z - limit)};
            bounds.maximum = {(std::min)(bounds.maximum.x, origin.x + limit),
                              (std::min)(bounds.maximum.y, origin.y + limit),
                              (std::min)(bounds.maximum.z, origin.z + limit)};
        }
        if (!IsFinite(bounds.minimum) || !IsFinite(bounds.maximum)) {
            return false;
        }
        if (bounds.minimum.x > bounds.maximum.x || bounds.minimum.y > bounds.maximum.y
            || bounds.minimum.z > bounds.maximum.z) {
            continue;
        }
        // 箱が重なるタイルを求め、行ごとの集合へ足し込む。画面の Y は上が大きいので、行番号の向きを反転する。
        const auto [horizontal, vertical] = ProjectScreenTiles(bounds, viewProjection);
        for (uint32_t y = 0; y < SCREEN_TILE_COUNT; ++y) {
            if ((vertical & (1u << y)) != 0u) {
                rows[SCREEN_TILE_COUNT - 1u - y] |= horizontal;
            }
        }
    }
    return true;
}
}
