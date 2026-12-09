/// @file    WaterHorizonDomain.cpp
/// @brief   Horizon の水面が覆う local XZ 範囲 (ResolveWaterHorizonRectangle) と四分木パッチ領域の解決。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterHorizonDomain.hpp"
#include <Graphics/Features/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderWaterInput.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <cmath>
namespace fbzz::renderer {
bool ResolveWaterHorizonRectangle(const RenderWaterInput& input, const Camera& camera,
    math::Vector2& outMin, math::Vector2& outMax)
{
    // 遠くの海 (水平線の向こうまで続く海面) を描く範囲を、水面のローカル XZ 座標の矩形として求める。求められたら真を返す。
    // カメラの周囲と、視錐台 (カメラに見える空間) の角を包む範囲が、描く必要のある領域になる。遠方の海が無効・数値が不正なときは偽を返す。
    if (!input.farOceanEnabled || !input.adaptivePatchLod || !std::isfinite(input.farOceanCoverageScale)) {
        return false;
    }
    const auto& world = input.constants.worldMatrix;
    const math::Vector3 origin{world.m[0][3], world.m[1][3], world.m[2][3]};
    const math::Vector3 axisX{world.m[0][0], world.m[1][0], world.m[2][0]};
    const math::Vector3 axisZ{world.m[0][2], world.m[1][2], world.m[2][2]};
    const float axisXSquare = axisX.LengthSq(), axisZSquare = axisZ.LengthSq();
    if (!std::isfinite(axisXSquare) || !std::isfinite(axisZSquare) || axisXSquare <= 0.0f || axisZSquare <= 0.0f) {
        return false;
    }
    // Water は水平 TRS。軸への投影で local XZ を求め、小さい scale の行列式に依存しない。
    // ワールド空間の点を、水面のローカル XZ へ変換する関数。水面の軸への射影で求めるので、スケールが小さくても行列式に頼らず安定する。
    auto localAt = [&](const math::Vector3& point) {
        const auto relative = point - origin;
        return math::Vector2{math::Vector3::Dot(relative, axisX) / axisXSquare,
            math::Vector3::Dot(relative, axisZ) / axisZSquare};
    };
    const auto localCamera = localAt(camera.m_position);
    const auto projection = camera.GetProjectionMatrix();
    const float projectionX = std::abs(projection.m[0][0]), projectionY = std::abs(projection.m[1][1]);
    if (!std::isfinite(localCamera.x) || !std::isfinite(localCamera.y)
        || !std::isfinite(projectionX) || !std::isfinite(projectionY) || projectionX <= 0.0f || projectionY <= 0.0f) {
        return false;
    }
    const auto forward = camera.GetForward(), right = camera.GetRight(), up = camera.GetUp();
    // カメラの周りの余白。水中の媒質の最大距離とカメラの近クリップ距離の大きいほう。カメラの足元の水面が必ず含まれるようにする。
    const float cameraMargin = (std::max)(input.medium.maxDistance, camera.m_near);
    if (!std::isfinite(cameraMargin) || cameraMargin <= 0.0f) {
        return false;
    }
    const math::Vector2 localMargin{cameraMargin / std::sqrt(axisXSquare), cameraMargin / std::sqrt(axisZSquare)};
    math::Vector2 minimum = localCamera - localMargin;
    math::Vector2 maximum = localCamera + localMargin;
    // 遠方の海が覆う範囲の倍率。1 から 2 の範囲に収める。
    const float coverage = (std::clamp)(input.farOceanCoverageScale, 1.0f, 2.0f);
    // 近クリップ面と遠クリップ面の 8 つの角 (視錐台の頂点) をすべて包む。平行投影でも、逆行列の行列式に頼らずに求まる。
    for (float depth : {camera.m_near, camera.m_far}) {
        for (float y : {-1.0f, 1.0f}) {
            for (float x : {-1.0f, 1.0f}) {
                const float perspectiveDepth = IsOrthographicProjection(camera.m_projection) ? 1.0f : depth;
                const auto corner = camera.m_position + forward * depth
                    + right * (x * perspectiveDepth / projectionX) + up * (y * perspectiveDepth / projectionY);
                const auto local = localAt(corner);
                const math::Vector2 covered{localCamera.x + (local.x - localCamera.x) * coverage,
                    localCamera.y + (local.y - localCamera.y) * coverage};
                if (!std::isfinite(covered.x) || !std::isfinite(covered.y)) {
                    return false;
                }
                minimum.x = (std::min)(minimum.x, covered.x);
                minimum.y = (std::min)(minimum.y, covered.y);
                maximum.x = (std::max)(maximum.x, covered.x);
                maximum.y = (std::max)(maximum.y, covered.y);
            }
        }
    }
    outMin = minimum;
    outMax = maximum;
    return true;
}

bool ResolveHorizonPatchDomain(math::Vector2 minimum, math::Vector2 maximum,
    math::Vector2 axisScale, SurfacePatchSurface& surface, math::Vector4& domain)
{
    // 1 つの軸について、範囲の幅を 2 のべき乗の大きさに切り上げ、位置を幅の 1/4 の刻みに丸める。範囲が少しずれても、区画の位置が毎フレーム変わらないようにするため。
    // 遠方の海を描く範囲の矩形を、四分木 (領域を縦横に半分ずつ分けていく構造) の区画の大きさに揃えて、サーフェスの範囲として設定する。設定できたら真を返す。
    const auto snapAxis = [](float low, float high, float scale) {
        const double span = (static_cast<double>(high) - low) * scale;
        const double width = std::exp2(std::ceil(std::log2(span * (4.0 / 3.0))));
        const double step = width * 0.25;
        const double middle = (static_cast<double>(low) + high) * (0.5 * scale);
        const double snapped = std::round(middle / step) * step;
        return math::Vector2{static_cast<float>((snapped - width * 0.5) / scale),
            static_cast<float>(width / scale)};
    };
    // 丸めた後でも、描画が必要な元の矩形をすべて覆えているかを確認する。覆えなければ使わない。
    const auto snappedX = snapAxis(minimum.x, maximum.x, axisScale.x);
    const auto snappedZ = snapAxis(minimum.y, maximum.y, axisScale.y);
    const math::Vector2 low{snappedX.x, snappedZ.x};
    const math::Vector2 high{low.x + snappedX.y, low.y + snappedZ.y};
    const bool finiteCorners = std::isfinite(low.x) && std::isfinite(low.y)
        && std::isfinite(high.x) && std::isfinite(high.y);
    if (!finiteCorners || snappedX.y <= 0.0f || snappedZ.y <= 0.0f) {
        return false;
    }
    const bool missesRequestedDomain = low.x > minimum.x || low.y > minimum.y
        || high.x < maximum.x || high.y < maximum.y;
    if (missesRequestedDomain) {
        return false;
    }

    surface.localMin = low;
    surface.localMax = high;
    domain = {low.x, low.y, high.x - low.x, high.y - low.y};
    return true;
}
}
