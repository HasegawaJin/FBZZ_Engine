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
    const float cameraMargin = (std::max)(input.medium.maxDistance, camera.m_near);
    if (!std::isfinite(cameraMargin) || cameraMargin <= 0.0f) {
        return false;
    }
    const math::Vector2 localMargin{cameraMargin / std::sqrt(axisXSquare), cameraMargin / std::sqrt(axisZSquare)};
    math::Vector2 minimum = localCamera - localMargin;
    math::Vector2 maximum = localCamera + localMargin;
    const float coverage = (std::clamp)(input.farOceanCoverageScale, 1.0f, 2.0f);
    // near/far の全 corner を包む。大きな平行投影でも逆行列の行列式下限を踏まない。
    for (float depth : {camera.m_near, camera.m_far}) {
        for (float y : {-1.0f, 1.0f}) {
            for (float x : {-1.0f, 1.0f}) {
                const float perspectiveDepth = camera.m_projection == ProjectionMode::Orthographic ? 1.0f : depth;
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
    const auto snapAxis = [](float low, float high, float scale) {
        const double span = (static_cast<double>(high) - low) * scale;
        const double width = std::exp2(std::ceil(std::log2(span * (4.0 / 3.0))));
        const double step = width * 0.25;
        const double middle = (static_cast<double>(low) + high) * (0.5 * scale);
        const double snapped = std::round(middle / step) * step;
        return math::Vector2{static_cast<float>((snapped - width * 0.5) / scale),
            static_cast<float>(width / scale)};
    };
    // 四分木の起点を丸めても、描画が必要な元の矩形を全体で覆うことを確認する。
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
