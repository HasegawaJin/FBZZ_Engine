/// @file    TrailRenderPass.cpp
/// @brief   RenderTrailInput のリングバッファ更新、Catmull-Rom 補間、リボン頂点生成、DrawCall 発行 (IRenderPass 実装)。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Effects/TrailRenderPass.hpp>
#include <Graphics/Features/Geometry/Effects/RibbonGeometry.hpp>
#include <Graphics/Features/Geometry/Effects/TrailResources.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderTrailInput.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <Graphics/Frame/Constants/TrailConstantsCB.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <cmath>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
namespace fbzz::renderer {
namespace {
/// @note TrailDrawItem — Trail の透明描画をカメラから遠い順へ並べるための一時データ。
struct TrailDrawItem {
    renderer::DrawCall drawCall;  ///< トレイルの描画コール。
    float distanceSq = 0.0f;  ///< カメラからの距離の 2 乗。描画順の整列に使う。
};

/// @brief 軌跡の描画が ResourceManager ごとに 1 つ持つ帯の頂点バッファプールの持ち主。
/// @note Component に 1 本持たせず、描くたびに借りる。ビュー依存で形が変わるため 1 本共有だと DX12 で他 View の形を読み、
/// @note       GPU 使用中の実体も上書きする (`DynamicBufferPool.hpp`)。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、Reset では ReleaseResources でプールを返す。
struct TrailDrawResources final : renderer::IGpuResourceOwner {
    renderer::DynamicVertexBufferPool vertexPool; ///< 帯の頂点バッファの貸出元。

    void CreateResources(renderer::ResourceManager&) override {}
    void ReleaseResources(renderer::ResourceManager& resources) override { vertexPool.ReleaseAll(resources); }
};
float NearestTrailDistanceSq(const RenderTrailInput& trail, const math::Vector3& cameraPos)
{
    // 軌跡の点のうち、カメラに最も近い点までの距離の 2 乗を返す。描画順 (奥から) の並べ替えに使う。
    float nearest = 0.0f;
    for (int i = 0; i < static_cast<int>(trail.points.size()); ++i) {
        const float d = DistanceSq(trail.points[static_cast<size_t>(i)].position, cameraPos);
        nearest = (i == 0) ? d : (std::min)(nearest, d);
    }
    return nearest;
}

math::Vector3 SafeNormalize(const math::Vector3& v, const math::Vector3& fallback)
{
    // ベクトルを正規化する。長さがほぼ 0 で正規化できない場合は、代わりの向き (fallback) を返す。
    return v.LengthSq() > math::EPSILON * math::EPSILON ? v.Normalized() : fallback;
}

math::Vector3 ComputeRibbonNormal(
    const math::Vector3& segmentDir,
    TrailAlignment alignment,
    const math::Vector3& cameraPos,
    const math::Vector3& pointPos)
{
    // 帯の幅方向 (線分の向きに直交する向き) を求める。カメラ向きの設定なら、カメラの方へ向く向きを基準にして、帯が常にカメラへ正面を向くようにする。
    // 線分の向きと基準の向きがほぼ同じ (内積の絶対値が 0.99 より大きい) と外積が不安定になるので、別の基準へ切り替える。
    math::Vector3 up = math::Vector3::UP;
    if (alignment == TrailAlignment::CameraFacing) {
        up = SafeNormalize(cameraPos - pointPos, math::Vector3::UP);
        if (std::abs(math::Vector3::Dot(segmentDir, up)) > 0.99f) {
            up = math::Vector3::UP;
        }
    } else if (std::abs(math::Vector3::Dot(segmentDir, up)) > 0.99f) {
        up = math::Vector3::RIGHT;
    }

    return SafeNormalize(math::Vector3::Cross(segmentDir, up), math::Vector3::RIGHT);
}

float ApplyWidthEasing(TrailWidthEasing easing, float t)
{
    // 幅の変化のしかたを決める関数 (イージング)。t は 0 から 1 の値で、設定に応じて、緩やかに始まる・緩やかに終わる・両方、のいずれかの曲線に変換する。
    t = math::Clamp01(t);
    switch (easing) {
    case TrailWidthEasing::EaseIn:
        return t * t;
    case TrailWidthEasing::EaseOut:
        return t * (2.0f - t);
    case TrailWidthEasing::EaseInOut:
        return t < 0.5f ? 2.0f * t * t : -1.0f + (4.0f - 2.0f * t) * t;
    case TrailWidthEasing::Linear:
    default:
        return t;
    }
}

TrailPoint CatmullRom(const TrailPoint& p0, const TrailPoint& p1, const TrailPoint& p2, const TrailPoint& p3, float t)
{
    // 4 つの点 p0 から p3 を通る滑らかな曲線 (Catmull-Rom スプライン) のうち、p1 と p2 の間の位置を、t (0 から 1) で求める。位置も時刻も補間する。
    const float t2 = t * t;
    const float t3 = t2 * t;

    TrailPoint out;
    out.position =
        (p1.position * 2.0f +
         (p2.position - p0.position) * t +
         (p0.position * 2.0f - p1.position * 5.0f + p2.position * 4.0f - p3.position) * t2 +
         (-p0.position + p1.position * 3.0f - p2.position * 3.0f + p3.position) * t3) * 0.5f;
    out.timestamp = math::Lerp(p1.timestamp, p2.timestamp, t);
    return out;
}

std::vector<TrailPoint> BuildRenderPoints(const RenderTrailInput& trail)
{
    // 軌跡の点を滑らかにつなぐ関数。設定の分割数だけ、隣り合う点の間に Catmull-Rom で補間した点を足す。分割数が 0、または点が 2 つ未満ならそのまま返す。
    std::vector<TrailPoint> points;
    points.reserve(static_cast<size_t>(static_cast<int>(trail.points.size())));
    for (int i = 0; i < static_cast<int>(trail.points.size()); ++i) {
        points.push_back(trail.points[static_cast<size_t>(i)]);
    }

    const int subdivisions = (std::max)(trail.smoothSubdivisions, 0);
    if (subdivisions == 0 || points.size() < 2) {
        return points;
    }

    std::vector<TrailPoint> smooth;
    smooth.reserve((points.size() - 1u) * static_cast<size_t>(subdivisions + 1) + 1u);

    // 隣り合う 2 点 (p1, p2) ごとに補間する。両端は、前後の点が無いので、直線上に延ばした仮の点 (p0, p3) を使う。
    for (size_t i = 0; i + 1u < points.size(); ++i) {
        const TrailPoint& p1 = points[i];
        const TrailPoint& p2 = points[i + 1u];

        TrailPoint p0 = (i > 0) ? points[i - 1u] : TrailPoint{ p1.position * 2.0f - p2.position, p1.timestamp - (p2.timestamp - p1.timestamp) };
        TrailPoint p3 = (i + 2u < points.size()) ? points[i + 2u] : TrailPoint{ p2.position * 2.0f - p1.position, p2.timestamp + (p2.timestamp - p1.timestamp) };

        smooth.push_back(p1);
        for (int s = 1; s <= subdivisions; ++s) {
            const float t = static_cast<float>(s) / static_cast<float>(subdivisions + 1);
            smooth.push_back(CatmullRom(p0, p1, p2, p3, t));
        }
    }
    smooth.push_back(points.back());
    return smooth;
}

void BuildTrailVertices(
    const RenderTrailInput& trail,
    const std::vector<TrailPoint>& points,
    const math::Vector3& cameraPos,
    float currentTime,
    std::vector<TrailVertex>& outVertices)
{
    // 軌跡の点列から、帯を描く頂点の並び (三角形のリスト) を作る関数。
    outVertices.clear();
    if (points.size() < 2) {
        return;
    }

    // 各点の幅方向はマイター接合が粒子リボンと共通、alignment (View/Local/Velocity) だけ Trail 固有。
    // 長さ 0 の線分は前後の向きだけで決まる (minVertexDist で間引かれ実データでは出ない)。
    // 各点の幅方向を求める。つなぎ目 (マイター接合) の計算は粒子のリボンと共通で、向きの決め方 (alignment) だけがトレイル固有。
    std::vector<math::Vector3> positions;
    positions.reserve(points.size());
    for (const TrailPoint& point : points) {
        positions.push_back(point.position);
    }

    std::vector<math::Vector3> normals;
    BuildRibbonMiterNormals(positions,
        [&](const math::Vector3& direction, const math::Vector3& point) {
            return ComputeRibbonNormal(direction, trail.alignment, cameraPos, point);
        },
        normals);

    // 軌跡の寿命。age (0 は寿命が尽きた点、1 は最新の点) を、点の時刻から求めるのに使う。
    const float duration = (std::max)(trail.duration, math::EPSILON);
    const float birthTime = currentTime - duration;
    const float segmentDenom = static_cast<float>(points.size() - 1u);
    // UV をタイル方式にする場合は、各点までの累積の長さを求める (長さ方向へテクスチャを繰り返すため)。
    std::vector<float> cumulativeLengths(points.size(), 0.0f);
    if (trail.uvMode == TrailUVMode::Tile) {
        for (size_t i = 1; i < points.size(); ++i) {
            cumulativeLengths[i] = cumulativeLengths[i - 1u] + (points[i].position - points[i - 1u].position).Length();
        }
    }
    outVertices.reserve((points.size() - 1u) * 6u);

    auto ageOf = [&](const TrailPoint& p) {
        return math::Clamp01((p.timestamp - birthTime) / duration);
    };

    // 線分ごとに、四角形 (三角形 2 つ) を作る。両端の点の age から幅を決め、幅方向に ±半分ずつ広げた 4 頂点を作る。
    for (size_t i = 0; i + 1u < points.size(); ++i) {
        const TrailPoint& p0 = points[i];
        const TrailPoint& p1 = points[i + 1u];
        const float age0 = ageOf(p0);
        const float age1 = ageOf(p1);
        const float widthAge0 = ApplyWidthEasing(trail.widthEasing, age0);
        const float widthAge1 = ApplyWidthEasing(trail.widthEasing, age1);
        const float halfWidth0 = TrailWidthAt(trail, age0, widthAge0) * 0.5f;
        const float halfWidth1 = TrailWidthAt(trail, age1, widthAge1) * 0.5f;
        const float u0 = trail.uvMode == TrailUVMode::Tile ? cumulativeLengths[i] : static_cast<float>(i) / segmentDenom;
        const float u1 = trail.uvMode == TrailUVMode::Tile ? cumulativeLengths[i + 1u] : static_cast<float>(i + 1u) / segmentDenom;

        const TrailVertex tl{ p0.position + normals[i] * halfWidth0, age0, 0.0f, u0 };
        const TrailVertex bl{ p0.position - normals[i] * halfWidth0, age0, 1.0f, u0 };
        const TrailVertex tr{ p1.position + normals[i + 1u] * halfWidth1, age1, 0.0f, u1 };
        const TrailVertex br{ p1.position - normals[i + 1u] * halfWidth1, age1, 1.0f, u1 };

        outVertices.insert(outVertices.end(), { tl, tr, bl, bl, tr, br });
    }
}

/// @note 多キー色を CB へ詰める。キーが足りなければ何も書かず、シェーダーは
/// @note colorStart / colorEnd の 2 点へ落ちる (既存シーンの見た目を変えないため)。
void FillTrailGradient(const RenderTrailInput& trail, TrailCB& cb)
{
    // 複数のキーを持つ色のグラデーションを、定数バッファーへ詰める関数。キーが足りなければ何もしない。
    if (!TrailUsesColorGradient(trail)) {
        return;
    }

    const uint32_t count = (std::min)(trail.colorGradient.keyCount, kMaxParticleCurveKeys);
    for (uint32_t i = 0; i < count; ++i) {
        const ParticleGradientKey& key = trail.colorGradient.keys[i];
        cb.gradientColors[i] = ParticleSrgbToLinear(key.color);
        // 時刻は float4 × 2 に詰めてある (HLSL の float 配列は 1 要素 16 バイトを食う)。
        math::Vector4& slot = cb.gradientTimes[i / 4];
        switch (i % 4) {
        case 0:
            slot.x = key.time;
            break;
        case 1:
            slot.y = key.time;
            break;
        case 2:
            slot.z = key.time;
            break;
        default:
            slot.w = key.time;
            break;
        }
    }
    cb.gradientKeyCount = count;
    cb.gradientInterpolation = static_cast<uint32_t>(trail.colorGradient.interpolation);
}
}
std::string_view TrailRenderPass::Name() const
{
    // パスの名前。レンダーグラフとプロファイラーの表示に使われる。
    return "Trail";
}

void TrailRenderPass::Setup(PassBuilder& builder) const
{
    // 軌跡のパスが、HDR バッファーを読み書き (重ねて描く) することを宣言する。
    builder.ReadWrite(resname::HDR).SetAutoTarget(resname::HDR);
}

void TrailRenderPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 軌跡 (トレイル) を HDR バッファーへ描くパス。軌跡ごとに頂点を作ってバッファーへ転送し、遠い順に並べ替えてから、まとめて提出する。透明物は奥から描かないと色が正しく混ざらないため。
    const ViewCore& core = in.core;
    auto& renderer = core.Commands();
    auto& resources = core.Resources();
    const auto& common = in.common;
    const auto& trailResources = in.trail;
    const math::Vector3& cameraPosition = core.GetCamera().m_position;

    if (!trailResources.trailShader.IsValid() || !trailResources.trailPSO.IsValid()) {
        return;
    }

    renderer.SetRenderTarget(core.Res().Target(resname::HDR), resources);

    const float currentTime = in.passInputs.time;
    std::vector<TrailVertex> vertices;
    std::vector<TrailDrawItem> drawItems;

    if (!core.PassInputs().renderInputs) {
        return;
    }
    const ViewVisibility visibility = core.Visibility();
    // 軌跡を 1 つずつ処理する。カリングマスクに無いレイヤーのものは飛ばす。
    for (const auto& input : core.PassInputs().renderInputs->View().trails) {
        if (input.layer >= 32 || (core.CullingMask() & (1u << input.layer)) == 0) {
            continue;
        }
        const auto* trail = &input;
        const std::vector<TrailPoint> renderPoints = BuildRenderPoints(*trail);
        BuildTrailVertices(*trail, renderPoints, cameraPosition, currentTime, vertices);
        if (vertices.empty()) {
            continue;
        }

        // 頂点をすべて含む箱 (AABB) を求め、他の物体に隠れていれば描かない。
        math::Vector3 low = vertices.front().position, high = low;
        for (const auto& vertex : vertices) {
            low = {std::min(low.x, vertex.position.x), std::min(low.y, vertex.position.y), std::min(low.z, vertex.position.z)};
            high = {std::max(high.x, vertex.position.x), std::max(high.y, vertex.position.y), std::max(high.z, vertex.position.z)};
        }
        ++out.stats.totalObjects;
        if (IsViewAabbOccluded(visibility, math::Matrix4::Identity(), low, high)) {
            ++out.stats.occlusionCulled;
            continue;
        }

        // バッファーに書き込む頂点数の上限。点の数と分割数から計算した最大数を超えないようにする。
        const size_t maxVertices =
            static_cast<size_t>(trail->points.size() - 1) *
            static_cast<size_t>(trail->smoothSubdivisions + 1) * 6u;
        const size_t uploadVertices = (std::min)(vertices.size(), maxVertices);
        // 頂点バッファーをプールから借りて、頂点を書き込む。
        const auto vertexBuffer = resources.Lifetime().AcquireOwnedSystem<TrailDrawResources>().vertexPool.Acquire(
            resources, uploadVertices, static_cast<uint32_t>(sizeof(TrailVertex)));
        if (!vertexBuffer.IsValid()) {
            continue;
        }
        resources.Update(vertexBuffer, vertices.data(), uploadVertices * sizeof(TrailVertex));

        // 軌跡の色・UV のスクロール・タイリング・時間などの定数を作り、GPU へ書き込む。
        TrailCB cb{};
        // オーサリング値 (sRGB) → リニア。素材のリニア化はシェーダー側が行う。
        cb.colorStart = ParticleSrgbToLinear(trail->colorStart);
        cb.colorEnd = ParticleSrgbToLinear(trail->colorEnd);
        FillTrailGradient(*trail, cb);
        cb.uvScrollSpeed = trail->uvScrollSpeed;
        cb.uvTiling = trail->uvTiling;
        cb.time = currentTime;
        cb.flags = trail->srgbTexture ? kTrailFlagSrgbTexture : 0u;
        resources.Update(trail->trailCB, &cb, sizeof(cb));

        renderer::DrawCall dc;
        dc.vertexBuffer = vertexBuffer;
        dc.shader = trailResources.trailShader;
        dc.pipelineState = trailResources.trailPSO;
        dc.constantBuffers[cb::CAMERA] = common.frameCB;
        dc.constantBuffers[cb::MATERIAL] = trail->trailCB;
        dc.textures[srv::ALBEDO] = trail->texture;
        dc.vertexCount = static_cast<uint32_t>(uploadVertices);
        dc.layer = renderer::RenderLayer::TRANSPARENT_LAYER;
        dc.topology = renderer::PrimitiveTopology::TRIANGLE_LIST;
        drawItems.push_back({ dc, NearestTrailDistanceSq(*trail, cameraPosition) });
    }

    // カメラからの距離の 2 乗が大きい (遠い) 順に並べる。
    std::sort(drawItems.begin(), drawItems.end(), [](const TrailDrawItem& a, const TrailDrawItem& b) {
        return a.distanceSq > b.distanceSq;
    });

    for (const auto& item : drawItems) {
        SubmitCounted(core, out, item.drawCall);
    }
}

FBZZ_DEFINE_PASS_WITH(TrailRenderPass, FBZZ_GRAPHICS_API);

}
