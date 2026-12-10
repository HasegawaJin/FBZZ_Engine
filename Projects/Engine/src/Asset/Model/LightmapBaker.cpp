/// @file    LightmapBaker.cpp
/// @brief   UV2 の検査、静的遮蔽の評価、照度テクセルの余白生成。
/// @author  Hasegawa Jin
/// @date    2026-12-02
#include <Engine/Asset/Model/LightmapBaker.hpp>
#include <Math/Geometry/Ray.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Physics/Collision/BroadPhase/BVHNode.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>

namespace fbzz::asset {
namespace {

using math::Vector2;
using math::Vector3;
using math::Vector4;

constexpr uint32_t MIN_RESOLUTION = 16;
constexpr uint32_t MAX_RESOLUTION = 2048;
constexpr uint32_t MAX_PADDING = 16;
constexpr size_t MAX_LAYER_TEXELS = 16 * 1024 * 1024;
constexpr uint32_t EMPTY_TEXEL = std::numeric_limits<uint32_t>::max();
constexpr float UV_TOLERANCE = 1e-7f;
constexpr float SHADOW_RAY_OFFSET = 0.002f;

struct UvTriangle {
    std::array<uint32_t, 3> vertices; ///< 入力頂点配列の添字。
    std::array<Vector2, 3> uv; ///< 受光三角形の正規化 UV2。
    Vector2 minUv; ///< UV2 境界矩形の左上。
    Vector2 maxUv; ///< UV2 境界矩形の右下。
    float signedArea; ///< 表裏を維持した UV2 三角形面積の 2 倍。
};

struct Texel {
    Vector3 position; ///< UV2 テクセル中心に対応するワールド座標 [m]。
    Vector3 normal; ///< UV2 テクセル中心に対応する正規化済みベース法線。
    uint32_t chart = EMPTY_TEXEL; ///< 所属する UV 島。未使用は EMPTY_TEXEL。
    uint32_t source = EMPTY_TEXEL; ///< 照度を読む元テクセルの配列添字。島内では自身。
    uint32_t distance = 0; ///< 島の端から余白へ複製した距離 [texel]。
};

float Cross(const Vector2& first, const Vector2& second)
{
    return first.x * second.y - first.y * second.x;
}

uint32_t ChartRoot(std::vector<uint32_t>& parents, uint32_t triangle)
{
    while (parents[triangle] != triangle) {
        parents[triangle] = parents[parents[triangle]];
        triangle = parents[triangle];
    }
    return triangle;
}

bool HasSeparatingEdge(const UvTriangle& first, const UvTriangle& second)
{
    for (size_t edge = 0; edge < first.uv.size(); ++edge) {
        const Vector2 start = first.uv[edge];
        const Vector2 direction = first.uv[(edge + 1) % first.uv.size()] - start;
        const float orientation = std::copysign(1.0f, first.signedArea);
        const float tolerance = UV_TOLERANCE * direction.Length();
        const auto outside = [&](const Vector2& point) {
            return orientation * Cross(direction, point - start) <= tolerance;
        };
        if (std::all_of(second.uv.begin(), second.uv.end(), outside)) {
            return true;
        }
    }
    return false;
}

bool IsValid(const LightmapLight& light)
{
    const bool validEnergy = math::IsFinite(light.color) && light.color.x >= 0.0f
        && light.color.y >= 0.0f && light.color.z >= 0.0f
        && std::isfinite(light.intensity) && light.intensity >= 0.0f;
    const bool validRangeAndShadow = std::isfinite(light.range) && light.range > 0.0f
        && light.shadowStrength >= 0.0f && light.shadowStrength <= 1.0f;
    const bool validCone = !light.spot || (math::IsFinite(light.direction)
        && std::abs(light.direction.LengthSq() - 1.0f) < 0.001f
        && light.outerCos >= -1.0f && light.innerCos <= 1.0f && light.outerCos < light.innerCos);
    return math::IsFinite(light.position) && validEnergy && validRangeAndShadow && validCone;
}

/// @brief 三角形 1 つの 3 頂点を読み、頂点の有効性・UV2 の範囲・余白を検査して triangle へ書く。
/// @param[in] input ベイク入力。
/// @param[in] margin UV の端から空ける余白 (0..1)。
/// @param[in] triangleIndex 三角形の添字。
/// @param[out] triangle 頂点の添字と UV を書く三角形。
/// @return 有効なら COMPLETE、そうでなければ失敗の種類。
LightmapBakeStatus ReadTriangleCorners(const LightmapBakeInput& input, float margin, uint32_t triangleIndex,
    UvTriangle& triangle)
{
    for (size_t corner = 0; corner < triangle.vertices.size(); ++corner) {
        const uint32_t vertexIndex = input.indices[triangleIndex * 3 + corner];
        if (vertexIndex >= input.vertices.size()) {
            return LightmapBakeStatus::INVALID_INPUT;
        }
        const auto& vertex = input.vertices[vertexIndex];
        if (!math::IsFinite(vertex.position) || !math::IsFinite(vertex.normal) || vertex.normal.LengthSq() <= 0.0f) {
            return LightmapBakeStatus::INVALID_INPUT;
        }
        const auto uv = vertex.uv2;
        if (!(uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f)) {
            return LightmapBakeStatus::INVALID_UV2;
        }
        if (uv.x < margin || uv.y < margin || uv.x > 1.0f - margin || uv.y > 1.0f - margin) {
            return LightmapBakeStatus::INSUFFICIENT_PADDING;
        }
        triangle.vertices[corner] = vertexIndex;
        triangle.uv[corner] = uv;
    }
    return LightmapBakeStatus::COMPLETE;
}

/// @brief 辺を共有する既出の三角形と同じ島 (チャート) にまとめる。
/// @param[in] triangle 登録する三角形。
/// @param[in] triangleIndex 三角形の添字。
/// @param[in,out] edgeOwners 辺 (頂点番号の組) から最初にその辺を持った三角形への対応。
/// @param[in,out] charts 三角形ごとの島の親 (union-find)。
void MergeChartsAcrossEdges(const UvTriangle& triangle, uint32_t triangleIndex,
    std::unordered_map<uint64_t, uint32_t>& edgeOwners, std::vector<uint32_t>& charts)
{
    for (size_t corner = 0; corner < triangle.vertices.size(); ++corner) {
        const auto [low, high] = std::minmax(triangle.vertices[corner], triangle.vertices[(corner + 1) % 3]);
        const uint64_t key = (uint64_t{low} << 32) | high;
        const auto [owner, inserted] = edgeOwners.try_emplace(key, triangleIndex);
        if (!inserted) {
            const uint32_t root = ChartRoot(charts, triangleIndex);
            charts[root] = ChartRoot(charts, owner->second);
        }
    }
}

/// @brief テクセル中心に現れない細い重なりも、UV2 の辺を比較して検出する。
/// @param[in] triangles 全三角形。
/// @return 重なる三角形の組があれば true。
bool HasOverlappingUv(const std::vector<UvTriangle>& triangles)
{
    std::vector<uint32_t> sorted(triangles.size());
    std::iota(sorted.begin(), sorted.end(), 0u);
    std::sort(sorted.begin(), sorted.end(), [&](uint32_t first, uint32_t second) {
        return triangles[first].minUv.x < triangles[second].minUv.x;
    });
    for (size_t index = 0; index < sorted.size(); ++index) {
        const auto& first = triangles[sorted[index]];
        for (size_t candidate = index + 1; candidate < sorted.size(); ++candidate) {
            const auto& second = triangles[sorted[candidate]];
            if (second.minUv.x >= first.maxUv.x) {
                break;
            }
            if (second.minUv.y >= first.maxUv.y || first.minUv.y >= second.maxUv.y) {
                continue;
            }
            if (!HasSeparatingEdge(first, second) && !HasSeparatingEdge(second, first)) {
                return true;
            }
        }
    }
    return false;
}

LightmapBakeStatus ReadUvTriangles(const LightmapBakeInput& input, std::vector<UvTriangle>& triangles,
    std::vector<uint32_t>& charts, float& density)
{
    const float resolution = static_cast<float>(input.resolution);
    const float margin = static_cast<float>(input.padding) / resolution;
    double totalWorldArea = 0.0;
    double totalUvArea = 0.0;
    std::unordered_map<uint64_t, uint32_t> edgeOwners;
    charts.resize(input.indices.size() / 3);
    std::iota(charts.begin(), charts.end(), 0u);
    triangles.reserve(charts.size());

    // UV2 と面積を照合し、辺を共有する三角形を同じ島にまとめる。
    for (uint32_t triangleIndex = 0; triangleIndex < charts.size(); ++triangleIndex) {
        UvTriangle triangle{};
        if (const auto status = ReadTriangleCorners(input, margin, triangleIndex, triangle);
            status != LightmapBakeStatus::COMPLETE) {
            return status;
        }
        const auto& [firstUv, secondUv, thirdUv] = triangle.uv;
        triangle.minUv = {std::min({firstUv.x, secondUv.x, thirdUv.x}), std::min({firstUv.y, secondUv.y, thirdUv.y})};
        triangle.maxUv = {std::max({firstUv.x, secondUv.x, thirdUv.x}), std::max({firstUv.y, secondUv.y, thirdUv.y})};
        triangle.signedArea = Cross(secondUv - firstUv, thirdUv - firstUv);
        if (std::abs(triangle.signedArea) <= UV_TOLERANCE * UV_TOLERANCE) {
            return LightmapBakeStatus::INVALID_UV2;
        }
        const auto& [first, second, third] = triangle.vertices;
        const auto& origin = input.vertices[first].position;
        const float worldArea = Vector3::Cross(input.vertices[second].position - origin,
            input.vertices[third].position - origin).Length();
        if (!(worldArea > 0.0f && std::isfinite(worldArea))) {
            return LightmapBakeStatus::INVALID_INPUT;
        }
        totalWorldArea += worldArea;
        totalUvArea += std::abs(triangle.signedArea);
        MergeChartsAcrossEdges(triangle, triangleIndex, edgeOwners, charts);
        triangles.push_back(triangle);
    }
    density = resolution * static_cast<float>(std::sqrt(totalUvArea / totalWorldArea));

    if (HasOverlappingUv(triangles)) {
        return LightmapBakeStatus::OVERLAPPING_UV2;
    }
    return LightmapBakeStatus::COMPLETE;
}

void Rasterize(const LightmapBakeInput& input, const std::vector<UvTriangle>& triangles,
    std::vector<uint32_t>& charts, std::vector<Texel>& texels, std::vector<uint32_t>& filled)
{
    const float resolution = static_cast<float>(input.resolution);
    for (uint32_t index = 0; index < triangles.size(); ++index) {
        const auto& triangle = triangles[index];
        const auto& [firstUv, secondUv, thirdUv] = triangle.uv;
        const auto& first = input.vertices[triangle.vertices[0]];
        const auto& second = input.vertices[triangle.vertices[1]];
        const auto& third = input.vertices[triangle.vertices[2]];
        const uint32_t chart = ChartRoot(charts, index);
        const uint32_t firstX = static_cast<uint32_t>(triangle.minUv.x * resolution);
        const uint32_t firstY = static_cast<uint32_t>(triangle.minUv.y * resolution);
        const uint32_t endX = static_cast<uint32_t>(std::ceil(triangle.maxUv.x * resolution));
        const uint32_t endY = static_cast<uint32_t>(std::ceil(triangle.maxUv.y * resolution));
        for (uint32_t y = firstY; y < endY; ++y) {
            for (uint32_t x = firstX; x < endX; ++x) {
                const uint32_t pixel = y * input.resolution + x;
                if (texels[pixel].source != EMPTY_TEXEL) {
                    continue;
                }
                const Vector2 uv{(static_cast<float>(x) + 0.5f) / resolution, (static_cast<float>(y) + 0.5f) / resolution};
                const float secondWeight = Cross(uv - firstUv, thirdUv - firstUv) / triangle.signedArea;
                const float thirdWeight = Cross(secondUv - firstUv, uv - firstUv) / triangle.signedArea;
                const float firstWeight = 1.0f - secondWeight - thirdWeight;
                if (firstWeight < -UV_TOLERANCE || secondWeight < -UV_TOLERANCE || thirdWeight < -UV_TOLERANCE) {
                    continue;
                }
                const auto position = first.position * firstWeight + second.position * secondWeight + third.position * thirdWeight;
                const auto normal = first.normal * firstWeight + second.normal * secondWeight + third.normal * thirdWeight;
                texels[pixel] = {position, normal.NormalizedOr(first.normal.Normalized()), chart, pixel, 0};
                filled.push_back(pixel);
            }
        }
    }
}

bool FillPadding(uint32_t resolution, uint32_t padding, std::vector<Texel>& texels, std::vector<uint32_t>& filled)
{
    const auto distanceSquared = [resolution](uint32_t pixel, int x, int y) {
        const int deltaX = static_cast<int>(pixel % resolution) - x;
        const int deltaY = static_cast<int>(pixel / resolution) - y;
        return deltaX * deltaX + deltaY * deltaY;
    };
    // 全 UV 島の境界から同時に伸ばし、島間で余白を共有する配置を拒否する。
    for (size_t index = 0; index < filled.size(); ++index) {
        const uint32_t pixel = filled[index];
        const Texel& source = texels[pixel];
        if (source.distance >= padding) {
            continue;
        }
        const int x = static_cast<int>(pixel % resolution);
        const int y = static_cast<int>(pixel / resolution);
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int nextX = x + dx;
                const int nextY = y + dy;
                if (nextX < 0 || nextY < 0 || nextX >= static_cast<int>(resolution) || nextY >= static_cast<int>(resolution)) {
                    continue;
                }
                const uint32_t nextPixel = static_cast<uint32_t>(nextY) * resolution + static_cast<uint32_t>(nextX);
                Texel& neighbour = texels[nextPixel];
                if (neighbour.source == EMPTY_TEXEL) {
                    neighbour.chart = source.chart;
                    neighbour.source = source.source;
                    neighbour.distance = source.distance + 1;
                    filled.push_back(nextPixel);
                } else if (neighbour.chart != source.chart) {
                    return false;
                } else if (neighbour.distance == source.distance + 1
                    && distanceSquared(source.source, nextX, nextY) < distanceSquared(neighbour.source, nextX, nextY)) {
                    // 同じ距離の候補では、斜めからの複製よりも中心が近い元テクセルを使う。
                    neighbour.source = source.source;
                }
            }
        }
    }
    return true;
}

bool Blocked(const physics::BVHTree& blockers, const math::Ray& ray, float length)
{
    const auto end = ray.At(length);
    physics::AABB segment{ray.origin, ray.origin};
    physics::mesh_bvh_detail::IncludePoint(segment, end);
    bool blocked = false;
    blockers.Query(segment, [&](const physics::Triangle& triangle) {
        if (!blocked) {
            float distance = 0.0f;
            blocked = ray.IntersectTriangle(triangle.v[0], triangle.v[1], triangle.v[2], distance)
                && distance > 0.0f && distance < length;
        }
    });
    return blocked;
}

/// @see Assets/Shaders/Rendering/Lighting.hlsli LightAttenuation / SpotConeWeight / LIGHT_UNIT_SCALE
Vector4 Irradiance(const LightmapLight& light, const Texel& texel, const physics::BVHTree& blockers)
{
    // ライトの分布とベース法線の余弦を適用し、静的遮蔽を同じ光源の照度へ掛ける。
    const Vector3 toLight = light.position - texel.position;
    const float distanceSquared = toLight.LengthSq();
    const float distance = std::sqrt(distanceSquared);
    if (distance >= light.range || light.intensity <= 0.0f) {
        return {0, 0, 0, 1};
    }
    const Vector3 lightDirection = toLight.NormalizedOr(texel.normal);
    const float cosine = (std::max)(Vector3::Dot(texel.normal, lightDirection), 0.0f);
    const float relativeDistance = distance / (std::max)(light.range, 1e-4f);
    const float distanceRatioSquared = relativeDistance * relativeDistance;
    const float window = 1.0f - distanceRatioSquared * distanceRatioSquared;
    float intensity = math::PI * light.intensity * cosine * window * window / (std::max)(distanceSquared, 0.01f);
    if (light.spot) {
        const float cone = std::clamp((Vector3::Dot(lightDirection, -light.direction) - light.outerCos)
            / (light.innerCos - light.outerCos), 0.0f, 1.0f);
        intensity *= cone * cone * (3.0f - 2.0f * cone);
    }
    float staticVisibility = 1.0f;
    if (intensity > 0.0f && light.shadowStrength > 0.0f && distance > SHADOW_RAY_OFFSET) {
        const Vector3 origin = texel.position + texel.normal * SHADOW_RAY_OFFSET;
        const Vector3 segment = light.position - origin;
        if (Blocked(blockers, {origin, segment.NormalizedOr(lightDirection)}, segment.Length())) {
            staticVisibility -= light.shadowStrength;
        }
    }
    return Vector4{light.color * (intensity * staticVisibility), staticVisibility};
}

/// @brief ベイク入力の解像度・余白・メッシュ・ライトが受け付けられる範囲か調べる。
/// @param[in] input ベイク入力。
/// @return 有効なら true。
bool IsValidBakeInput(const LightmapBakeInput& input)
{
    const uint32_t resolution = input.resolution;
    const bool validResolution = resolution >= MIN_RESOLUTION && resolution <= MAX_RESOLUTION
        && (resolution & (resolution - 1u)) == 0u;
    if (!validResolution || input.padding > MAX_PADDING || input.padding * 2 >= resolution) {
        return false;
    }
    const size_t texelCount = static_cast<size_t>(resolution) * resolution;
    return !(input.vertices.empty() || input.indices.empty() || input.indices.size() % 3 != 0
        || input.indices.size() > std::numeric_limits<uint32_t>::max() || input.lights.empty()
        || input.lights.size() > MAX_LAYER_TEXELS / texelCount
        || !std::all_of(input.lights.begin(), input.lights.end(), IsValid));
}

/// @brief 遮蔽する三角形を検証して BVH を作る。
/// @param[in] input ベイク入力。
/// @param[out] blockers 構築する BVH。
/// @return すべての三角形の頂点が有限なら true。
bool BuildOccluderBvh(const LightmapBakeInput& input, physics::BVHTree& blockers)
{
    std::vector<physics::Triangle> occluders;
    occluders.reserve(input.occluders.size());
    for (const auto& triangle : input.occluders) {
        if (!std::all_of(triangle.positions.begin(), triangle.positions.end(), [](const math::Vector3& position) { return math::IsFinite(position); })) {
            return false;
        }
        const auto& [first, second, third] = triangle.positions;
        occluders.push_back({{first, second, third}, {}, 0});
    }
    blockers.Build(std::move(occluders));
    return true;
}

/// @brief ライト 1 灯ぶんのレイヤーを作る際に参照するテクセル一式。
struct LightmapTexelSet {
    const std::vector<Texel>& texels; ///< 全テクセル (受光点と埋め元)。
    const std::vector<uint32_t>& filled; ///< 島内のテクセルの後に余白のテクセルを並べた画素番号の列。
    uint32_t coveredTexels = 0; ///< filled の先頭にある島内のテクセル数。
};

/// @brief ライトごとのレイヤーを計算する。島内を先に計算し、余白へ複製する。進行を通知し、中止されたら止める。
/// @param[in] input ベイク入力。
/// @param[in] texelSet テクセル一式。
/// @param[in] blockers 遮蔽 BVH。
/// @param[in] continueBake 進行率を受け取り、続けるなら true を返す関数。空なら通知しない。
/// @param[out] layers ライトごとのレイヤー。
/// @return 最後まで計算できたら true、中止されたら false。
bool BakeLightLayers(const LightmapBakeInput& input, const LightmapTexelSet& texelSet,
    const physics::BVHTree& blockers, const std::function<bool(float)>& continueBake,
    std::vector<std::vector<Vector4>>& layers)
{
    const size_t texelCount = static_cast<size_t>(input.resolution) * input.resolution;
    const size_t totalSamples = static_cast<size_t>(texelSet.coveredTexels) * input.lights.size();
    size_t completedSamples = 0;
    constexpr size_t PROGRESS_INTERVAL = 256;
    for (const auto& light : input.lights) {
        auto& layer = layers.emplace_back(texelCount);
        for (size_t index = 0; index < texelSet.coveredTexels; ++index) {
            if (continueBake && completedSamples % PROGRESS_INTERVAL == 0
                && !continueBake(static_cast<float>(completedSamples) / static_cast<float>(totalSamples))) {
                return false;
            }
            const uint32_t pixel = texelSet.filled[index];
            layer[pixel] = Irradiance(light, texelSet.texels[pixel], blockers);
            ++completedSamples;
        }
        for (size_t index = texelSet.coveredTexels; index < texelSet.filled.size(); ++index) {
            const uint32_t pixel = texelSet.filled[index];
            layer[pixel] = layer[texelSet.texels[pixel].source];
        }
    }
    return true;
}

} // namespace

LightmapBakeResult BakeDirectLightmap(const LightmapBakeInput& input, const std::function<bool(float)>& continueBake)
{
    LightmapBakeResult result;
    const uint32_t resolution = input.resolution;
    if (!IsValidBakeInput(input)) {
        return result;
    }
    const size_t texelCount = static_cast<size_t>(resolution) * resolution;
    if (continueBake && !continueBake(0.0f)) {
        result.status = LightmapBakeStatus::CANCELLED;
        return result;
    }

    // UV2 の検査がすべて通ってから、照度の計算に必要な受光点と遮蔽 BVH を作る。
    std::vector<UvTriangle> triangles;
    std::vector<uint32_t> charts;
    result.status = ReadUvTriangles(input, triangles, charts, result.texelsPerMeter);
    if (result.status != LightmapBakeStatus::COMPLETE) {
        return result;
    }
    std::vector<Texel> texels(texelCount);
    std::vector<uint32_t> filled;
    Rasterize(input, triangles, charts, texels, filled);
    if (filled.empty()) {
        result.status = LightmapBakeStatus::INVALID_UV2;
        return result;
    }
    result.coveredTexels = static_cast<uint32_t>(filled.size());
    if (!FillPadding(resolution, input.padding, texels, filled)) {
        result.status = LightmapBakeStatus::INSUFFICIENT_PADDING;
        return result;
    }
    physics::BVHTree blockers;
    if (!BuildOccluderBvh(input, blockers)) {
        result.status = LightmapBakeStatus::INVALID_INPUT;
        return result;
    }

    // 先に島内のテクセルを計算し、余白へ複製してからライトのレイヤーを公開する。
    std::vector<std::vector<Vector4>> layers;
    layers.reserve(input.lights.size());
    const LightmapTexelSet texelSet{ texels, filled, result.coveredTexels };
    if (!BakeLightLayers(input, texelSet, blockers, continueBake, layers)) {
        result.status = LightmapBakeStatus::CANCELLED;
        return result;
    }
    if (continueBake && !continueBake(1.0f)) {
        result.status = LightmapBakeStatus::CANCELLED;
        return result;
    }
    result.layers = std::move(layers);
    return result;
}

} // namespace fbzz::asset
