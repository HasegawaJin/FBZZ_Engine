/// @file    PresentationGeometry.cpp
/// @brief   Line の色付き帯・筒と Sprite の atlas 内 nine-slice を生成する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Systems/Geometry/PresentationGeometry.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace fbzz::scene {
namespace {
void Append(std::vector<float>& output, const math::Vector3& value) { output.insert(output.end(), {value.x, value.y, value.z}); }
void Append(std::vector<float>& output, const math::Vector4& value) { output.insert(output.end(), {value.x, value.y, value.z, value.w}); }
math::Vector3 Divide(const math::Vector3& a, const math::Vector3& b) { return {a.x / b.x, a.y / b.y, a.z / b.z}; }
math::Vector3 CrossSide(const math::Vector3& direction, const math::Vector3& view)
{
    auto side = math::Vector3::Cross(direction, view);
    if (side.LengthSq() <= 0.000001f) {
        side = math::Vector3::Cross(direction, std::abs(direction.y) < 0.9f ? math::Vector3::UP : math::Vector3::RIGHT);
    }
    return side.NormalizedOr(math::Vector3::RIGHT);
}
/// Quad の矩形と UV。座標は左上から右下へ、UV は (u0, v0) から (u1, v1) へ。
struct QuadRect {
    float left = 0, top = 0, right = 0, bottom = 0; ///< 矩形の各辺の座標。
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0; ///< 左上と右下の UV。
};
/// 1 軸ぶんの nine-slice の区間。座標と UV は start から end へ。
struct AxisSpan {
    float start = 0, end = 0; ///< 軸方向の座標の始点と終点。
    float uvStart = 0, uvEnd = 0; ///< 始点と終点の UV。
};
/// nine-slice の 1 軸ぶんの 4 本の境界線。
struct AxisSlice {
    std::array<float, 4> coordinates{}; ///< 境界線の座標。
    std::array<float, 4> uv{}; ///< 境界線の UV。
};
void Quad(std::vector<renderer::Vertex>& vertices, std::vector<uint32_t>& indices, const QuadRect& rect)
{
    const auto base = static_cast<uint32_t>(vertices.size());
    vertices.insert(vertices.end(), {
        {{rect.left, rect.top, 0}, math::Vector3::FORWARD, math::Vector3::RIGHT, {rect.u0, rect.v0}},
        {{rect.right, rect.top, 0}, math::Vector3::FORWARD, math::Vector3::RIGHT, {rect.u1, rect.v0}},
        {{rect.right, rect.bottom, 0}, math::Vector3::FORWARD, math::Vector3::RIGHT, {rect.u1, rect.v1}},
        {{rect.left, rect.bottom, 0}, math::Vector3::FORWARD, math::Vector3::RIGHT, {rect.u0, rect.v1}}
    });
    indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
}
AxisSlice SliceAxis(const AxisSpan& span, float sourcePixels, float lowBorder, float highBorder, float pixelsPerUnit)
{
    const float lowPixels = std::clamp(lowBorder, 0.0f, sourcePixels);
    const float highPixels = std::clamp(highBorder, 0.0f, sourcePixels - lowPixels);
    float low = lowPixels / pixelsPerUnit;
    float high = highPixels / pixelsPerUnit;
    const float extent = std::abs(span.end - span.start);
    if (low + high > extent && low + high > 0) {
        const float scale = extent / (low + high);
        low *= scale;
        high *= scale;
    }
    const float direction = span.end >= span.start ? 1.0f : -1.0f;
    AxisSlice slice;
    slice.coordinates = {span.start, span.start + direction * low, span.end - direction * high, span.end};
    slice.uv = {span.uvStart, span.uvStart + (span.uvEnd - span.uvStart) * lowPixels / sourcePixels,
        span.uvEnd - (span.uvEnd - span.uvStart) * highPixels / sourcePixels, span.uvEnd};
    return slice;
}
} // namespace

void CaptureLineGeometryInputs(const LineRendererComponent& line, const Transform& transform,
    const math::Vector3* cameraWorldPosition, std::vector<float>& output)
{
    CaptureLineGeometryInputs(LineGeometryView{line, line.points, line.space},
        transform, cameraWorldPosition, output);
}

void CaptureLineGeometryInputs(const LineGeometryView& geometry, const Transform& transform,
    const math::Vector3* cameraWorldPosition, std::vector<float>& output)
{
    const LineRendererComponent& line = geometry.settings;
    output.clear();
    output.insert(output.end(), {line.startWidth, line.endWidth, static_cast<float>(geometry.space),
        static_cast<float>(line.loop), static_cast<float>(line.billboard), static_cast<float>(line.shape),
        static_cast<float>(line.radialSegments)});
    Append(output, line.startColor);
    Append(output, line.endColor);
    for (const auto& point : geometry.points) {
        Append(output, point);
    }
    const bool cameraFacing = line.shape == LineShape::Ribbon && line.billboard && cameraWorldPosition;
    output.push_back(cameraFacing ? 1.0f : 0.0f);
    if (geometry.space == LineSpace::World || cameraFacing) {
        Append(output, transform.worldPosition);
        Append(output, transform.worldScale);
        output.insert(output.end(), {transform.worldRotation.x, transform.worldRotation.y, transform.worldRotation.z, transform.worldRotation.w});
    }
    if (cameraFacing) {
        Append(output, *cameraWorldPosition);
    }
}

void CaptureSpriteGeometryInputs(const SpriteRendererComponent& sprite, const asset::ResolvedSprite& resolved,
    std::vector<float>& output)
{
    output = {sprite.size.x, sprite.size.y, sprite.pivot.x, sprite.pivot.y, static_cast<float>(sprite.drawMode),
        static_cast<float>(sprite.flipX), static_cast<float>(sprite.flipY), resolved.uvMin.x, resolved.uvMin.y,
        resolved.uvMax.x, resolved.uvMax.y, resolved.sizePixels.x, resolved.sizePixels.y, resolved.pixelsPerUnit};
    Append(output, resolved.border);
}

bool BuildLineGeometry(const LineRendererComponent& line, const Transform& transform,
    const math::Vector3* cameraWorldPosition, std::vector<renderer::Vertex>& vertices, std::vector<uint32_t>& indices)
{
    return BuildLineGeometry(LineGeometryView{line, line.points, line.space},
        transform, cameraWorldPosition, vertices, indices);
}

namespace {
/// @brief 生成に必要な制御点の数と、断面を決める色・幅が有効で、全座標が有限かを調べる。
bool ValidLineSettings(const LineRendererComponent& line, std::span<const math::Vector3> points)
{
    if (points.size() < 2) {
        return false;
    }
    if (!math::IsFinite(line.startColor) || !math::IsFinite(line.endColor)) {
        return false;
    }
    if (!std::isfinite(line.startWidth) || !std::isfinite(line.endWidth) || line.startWidth < 0 || line.endWidth < 0) {
        return false;
    }
    return std::all_of(points.begin(), points.end(), [](const auto& value) { return math::IsFinite(value); });
}

/// @brief ワールド座標への変換やビルボードに使う姿勢とカメラ位置が有限で、逆変換できるかを調べる。
bool ValidLineTransform(bool worldSpace, bool cameraFacing, const Transform& transform,
    const math::Vector3* cameraWorldPosition)
{
    const auto& scale = transform.worldScale;
    const auto& rotation = transform.worldRotation;
    if ((worldSpace || cameraFacing) && (!math::IsFinite(scale) || !math::IsFinite(transform.worldPosition)
        || std::abs(scale.x) <= 0.000001f || std::abs(scale.y) <= 0.000001f || std::abs(scale.z) <= 0.000001f
        || !std::isfinite(rotation.x) || !std::isfinite(rotation.y) || !std::isfinite(rotation.z) || !std::isfinite(rotation.w)
        || rotation.x * rotation.x + rotation.y * rotation.y + rotation.z * rotation.z + rotation.w * rotation.w <= 0.000001f)) {
        return false;
    }
    return !(cameraFacing && !math::IsFinite(*cameraWorldPosition));
}

/// ワールド座標の点・法線・方向をローカルへ写す補助と、ローカル空間でのカメラ位置。
struct LineFrame {
    bool worldSpace; ///< 点がワールド座標で与えられているか。
    bool cameraFacing; ///< 帯をカメラへ向けるか。
    math::Quaternion inverse; ///< オブジェクトの回転の逆。ワールド座標かビルボードのときだけ使う。
    math::Vector3 scale; ///< オブジェクトのワールド拡大。
    math::Vector3 position; ///< オブジェクトのワールド位置。
    math::Vector3 camera = math::Vector3::ZERO; ///< 点の座標系に直したカメラ位置。ビルボードのときだけ使う。

    LineFrame(bool world, bool facing, const Transform& transform, const math::Vector3* cameraWorldPosition)
        : worldSpace(world), cameraFacing(facing),
          inverse((world || facing) ? transform.worldRotation.Inverse() : math::Quaternion::Identity()),
          scale(transform.worldScale), position(transform.worldPosition)
    {
        if (cameraFacing) {
            camera = worldSpace ? *cameraWorldPosition : Divide(inverse * (*cameraWorldPosition - position), scale);
        }
    }
    math::Vector3 ToLocal(const math::Vector3& point) const
    {
        return worldSpace ? Divide(inverse * (point - position), scale) : point;
    }
    math::Vector3 LocalNormal(const math::Vector3& normal) const
    {
        if (!worldSpace) {
            return normal;
        }
        const auto rotated = inverse * normal;
        return math::Vector3{rotated.x * scale.x, rotated.y * scale.y, rotated.z * scale.z}.NormalizedOr(math::Vector3::FORWARD);
    }
    math::Vector3 LocalDirection(const math::Vector3& direction) const
    {
        return worldSpace ? Divide(inverse * direction, scale).NormalizedOr(math::Vector3::RIGHT) : direction;
    }
};

/// Line の頂点と添字を作るときの作業状態。
struct LineBuild {
    const LineRendererComponent& line; ///< 帯・筒の設定。
    std::span<const math::Vector3> points; ///< 制御点。
    const LineFrame& frame; ///< 座標の変換。
    std::vector<renderer::Vertex>& vertices; ///< 出力する頂点。
    std::vector<uint32_t>& indices; ///< 出力する添字。
    size_t count = 0; ///< 制御点の数。
    size_t spans = 0; ///< 区間の数。ループなら点の数、そうでなければ点の数 - 1。
    std::vector<float> distances; ///< 各点までの累積距離。
    float total = 0; ///< 全長。

    LineBuild(const LineRendererComponent& settings, std::span<const math::Vector3> controlPoints, const LineFrame& lineFrame,
        std::vector<renderer::Vertex>& outVertices, std::vector<uint32_t>& outIndices)
        : line(settings), points(controlPoints), frame(lineFrame), vertices(outVertices), indices(outIndices) {}

    /// @brief 各点までの累積距離を求め、全長を 0 から 1 の位置に直せるようにする。全長が使えない値なら false。
    bool MeasureDistances()
    {
        count = points.size();
        spans = line.loop ? count : count - 1;
        distances.assign(spans + 1, 0.0f);
        for (size_t span = 0; span < spans; ++span) {
            distances[span + 1] = distances[span] + (points[(span + 1) % count] - points[span]).Length();
        }
        total = distances.back();
        return std::isfinite(total) && total > 0.000001f;
    }
    /// @brief 色は位置に沿って補間する。
    math::Vector4 ColorAt(float t) const
    {
        return math::Vector4{std::lerp(line.startColor.x, line.endColor.x, t), std::lerp(line.startColor.y, line.endColor.y, t),
            std::lerp(line.startColor.z, line.endColor.z, t), std::lerp(line.startColor.w, line.endColor.w, t)};
    }
    void BuildTube();
    void BuildTubeIndices(int radial);
    void BuildRibbon();
};

/// @brief 点ごとに円周上の頂点を置いて筒にする。法線の基準は前の点から引き継ぎ、ねじれを抑える。
void LineBuild::BuildTube()
{
    const int radial = std::clamp(line.radialSegments, 3, 32);
    const auto firstAxis = (points[1] - points[0]).NormalizedOr(math::Vector3::FORWARD);
    auto normalRef = CrossSide(firstAxis, std::abs(firstAxis.y) > 0.9f ? math::Vector3::FORWARD : math::Vector3::UP);
    auto initialNormal = normalRef;
    for (size_t ring = 0; ring <= spans; ++ring) {
        const size_t index = ring % count;
        const auto back = (index > 0 || line.loop) ? points[index] - points[(index + count - 1) % count] : math::Vector3::ZERO;
        const auto forward = (index + 1 < count || line.loop) ? points[(index + 1) % count] - points[index] : math::Vector3::ZERO;
        const auto axis = (back + forward).NormalizedOr(firstAxis);
        normalRef = (normalRef - axis * math::Vector3::Dot(normalRef, axis)).NormalizedOr(CrossSide(axis, math::Vector3::UP));
        if (ring == 0) {
            initialNormal = normalRef;
        }
        if (line.loop && ring == spans) {
            normalRef = initialNormal;
        }
        const auto binormal = math::Vector3::Cross(axis, normalRef).NormalizedOr(math::Vector3::UP);
        const float t = distances[ring] / total;
        const float radius = (line.startWidth + (line.endWidth - line.startWidth) * t) * 0.5f;
        for (int step = 0; step <= radial; ++step) {
            const float angle = static_cast<float>(step) / static_cast<float>(radial) * 6.28318530718f;
            const auto outward = normalRef * std::cos(angle) + binormal * std::sin(angle);
            vertices.push_back({frame.ToLocal(points[index] + outward * radius), frame.LocalNormal(outward),
                frame.LocalDirection(axis), {t, static_cast<float>(step) / static_cast<float>(radial)}, ColorAt(t)});
        }
    }
    BuildTubeIndices(radial);
}

/// @brief 隣り合う輪の頂点をつないで三角形の添字を作る。
void LineBuild::BuildTubeIndices(int radial)
{
    const uint32_t stride = static_cast<uint32_t>(radial + 1);
    for (size_t span = 0; span < spans; ++span) {
        if (distances[span + 1] == distances[span]) {
            continue;
        }
        const auto a = static_cast<uint32_t>(span) * stride;
        const auto b = a + stride;
        for (int step = 0; step < radial; ++step) {
            const auto offset = static_cast<uint32_t>(step);
            indices.insert(indices.end(), {a + offset, b + offset, b + offset + 1, a + offset, b + offset + 1, a + offset + 1});
        }
    }
}

/// @brief 区間ごとに帯の四角形を作る。ビルボードならカメラへ向ける。
void LineBuild::BuildRibbon()
{
    for (size_t span = 0; span < spans; ++span) {
        const auto& a = points[span];
        const auto& b = points[(span + 1) % count];
        if (distances[span + 1] == distances[span]) {
            continue;
        }
        const auto direction = (b - a).NormalizedOr(math::Vector3::FORWARD);
        const auto view = frame.cameraFacing ? (frame.camera - (a + b) * 0.5f).NormalizedOr(math::Vector3::FORWARD) : math::Vector3::FORWARD;
        const auto side = CrossSide(direction, view);
        const auto normal = frame.LocalNormal(math::Vector3::Cross(side, direction).NormalizedOr(math::Vector3::FORWARD));
        const float t0 = distances[span] / total, t1 = distances[span + 1] / total;
        const float w0 = (line.startWidth + (line.endWidth - line.startWidth) * t0) * 0.5f;
        const float w1 = (line.startWidth + (line.endWidth - line.startWidth) * t1) * 0.5f;
        const auto base = static_cast<uint32_t>(vertices.size());
        vertices.insert(vertices.end(), {
            {frame.ToLocal(a - side * w0), normal, frame.LocalDirection(direction), {t0, 0}, ColorAt(t0)},
            {frame.ToLocal(a + side * w0), normal, frame.LocalDirection(direction), {t0, 1}, ColorAt(t0)},
            {frame.ToLocal(b + side * w1), normal, frame.LocalDirection(direction), {t1, 1}, ColorAt(t1)},
            {frame.ToLocal(b - side * w1), normal, frame.LocalDirection(direction), {t1, 0}, ColorAt(t1)}
        });
        indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }
}
} // namespace

bool BuildLineGeometry(const LineGeometryView& geometry, const Transform& transform,
    const math::Vector3* cameraWorldPosition, std::vector<renderer::Vertex>& vertices, std::vector<uint32_t>& indices)
{
    const LineRendererComponent& line = geometry.settings;
    const std::span<const math::Vector3> points = geometry.points;
    vertices.clear();
    indices.clear();
    // 生成に必要な制御点の数と、断面を決める色・幅を確認してから全座標を調べる。
    if (!ValidLineSettings(line, points)) {
        return false;
    }

    // 座標系 (ワールドかローカルか) とビルボードの有無を決め、変換に必要な姿勢が有限であることを確かめる。
    const bool worldSpace = geometry.space == LineSpace::World;
    const bool cameraFacing = line.shape == LineShape::Ribbon && line.billboard && cameraWorldPosition;
    if (!ValidLineTransform(worldSpace, cameraFacing, transform, cameraWorldPosition)) {
        return false;
    }
    // ワールド座標の点・法線・方向をローカルへ写す補助を用意し、各点までの累積距離を求める。
    const LineFrame frame(worldSpace, cameraFacing, transform, cameraWorldPosition);
    LineBuild build(line, points, frame, vertices, indices);
    if (!build.MeasureDistances()) {
        return false;
    }
    if (line.shape == LineShape::Tube) {
        build.BuildTube();
    } else {
        build.BuildRibbon();
    }
    // 生成した頂点がすべて有限であることを確かめる。そうでなければ出力を空にして失敗にする。
    if (!std::all_of(vertices.begin(), vertices.end(), [](const auto& vertex) {
            return math::IsFinite(vertex.position) && math::IsFinite(vertex.normal) && math::IsFinite(vertex.tangent) && math::IsFinite(vertex.color);
        })) {
        vertices.clear();
        indices.clear();
        return false;
    }
    return !indices.empty();
}

namespace {
/// @brief スプライトの面積と基準点が有限で、面積が正かを調べる。
bool ValidSpriteSize(const SpriteRendererComponent& sprite)
{
    if (!std::isfinite(sprite.size.x) || !std::isfinite(sprite.size.y) || sprite.size.x <= 0 || sprite.size.y <= 0) {
        return false;
    }
    return std::isfinite(sprite.pivot.x) && std::isfinite(sprite.pivot.y);
}

/// @brief テクスチャ上の切り出しに使う border と UV が有限かを調べる。
bool ValidResolvedSprite(const asset::ResolvedSprite& resolved)
{
    return math::IsFinite(resolved.border) && std::isfinite(resolved.uvMin.x) && std::isfinite(resolved.uvMin.y)
        && std::isfinite(resolved.uvMax.x) && std::isfinite(resolved.uvMax.y);
}

/// @brief nine-slice で分割できるか (Sliced 指定で、ピクセル数と単位あたりのピクセルが有効)。
bool CanSliceSprite(const SpriteRendererComponent& sprite, const asset::ResolvedSprite& resolved)
{
    return !(sprite.drawMode != SpriteDrawMode::Sliced || !std::isfinite(resolved.pixelsPerUnit) || resolved.pixelsPerUnit <= 0
        || !std::isfinite(resolved.sizePixels.x) || !std::isfinite(resolved.sizePixels.y)
        || resolved.sizePixels.x <= 0 || resolved.sizePixels.y <= 0);
}
}

bool BuildSpriteGeometry(const SpriteRendererComponent& sprite, const asset::ResolvedSprite& resolved,
    std::vector<renderer::Vertex>& vertices, std::vector<uint32_t>& indices)
{
    vertices.clear();
    indices.clear();
    // スプライトの面積と基準点を確認し、テクスチャ上の切り出しに使う値を検証する。
    if (!ValidSpriteSize(sprite) || !ValidResolvedSprite(resolved)) {
        return false;
    }

    const float left = -sprite.pivot.x * sprite.size.x, top = (1 - sprite.pivot.y) * sprite.size.y;
    const float right = left + sprite.size.x, bottom = top - sprite.size.y;
    if (!std::isfinite(left) || !std::isfinite(right) || !std::isfinite(top) || !std::isfinite(bottom)) {
        return false;
    }
    const float u0 = sprite.flipX ? resolved.uvMax.x : resolved.uvMin.x;
    const float u1 = sprite.flipX ? resolved.uvMin.x : resolved.uvMax.x;
    const float v0 = sprite.flipY ? resolved.uvMax.y : resolved.uvMin.y;
    const float v1 = sprite.flipY ? resolved.uvMin.y : resolved.uvMax.y;
    if (!CanSliceSprite(sprite, resolved)) {
        Quad(vertices, indices, {left, top, right, bottom, u0, v0, u1, v1});
        return true;
    }
    const AxisSlice horizontal = SliceAxis({left, right, u0, u1}, resolved.sizePixels.x,
        sprite.flipX ? resolved.border.z : resolved.border.x, sprite.flipX ? resolved.border.x : resolved.border.z,
        resolved.pixelsPerUnit);
    const AxisSlice vertical = SliceAxis({top, bottom, v0, v1}, resolved.sizePixels.y,
        sprite.flipY ? resolved.border.w : resolved.border.y, sprite.flipY ? resolved.border.y : resolved.border.w,
        resolved.pixelsPerUnit);
    const auto& x = horizontal.coordinates;
    const auto& u = horizontal.uv;
    const auto& y = vertical.coordinates;
    const auto& v = vertical.uv;
    for (size_t row = 0; row < 3; ++row)
        for (size_t column = 0; column < 3; ++column)
            if (x[column + 1] > x[column] && y[row] > y[row + 1]) {
                Quad(vertices, indices, {x[column], y[row], x[column + 1], y[row + 1], u[column], v[row], u[column + 1], v[row + 1]});
            }
    return !indices.empty();
}
} // namespace fbzz::scene
