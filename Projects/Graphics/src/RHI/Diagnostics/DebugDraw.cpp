/// @file    DebugDraw.cpp
/// @brief   ワイヤーフレームのデバッグ描画実装。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Graphics/RHI/Diagnostics/DebugDrawBatch.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <array>
#include <utility>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

namespace {

// シェーダーへ渡すカメラの定数。頂点をワールド座標から画面上の位置へ変える行列 1 つだけ。
struct DebugCamCB {
    math::Matrix4 viewProjection;  ///< ビュー射影行列。
};

/// 隠れた部分を薄くする描き方の定数。DebugDrawOccluded.hlsl の並びと一致させる。
struct DebugOcclusionCB {
    math::Matrix4 viewProjection;  ///< ビュー射影行列。
    math::Vector4 occlusion;  ///< xy = 描き先の大きさの逆数、z = 隠れた部分の不透明度の倍率。
};

// 1 回に GPU へ送る頂点数の上限。超えそうになったら、いったん描画して (Flush) から続きを溜める。
// 円は 24 本の線分で近似する (CIRCLE_SEGMENTS)。細かすぎると頂点が増え、粗すぎると円が角ばる。
constexpr uint32_t MAX_DEBUG_VERTICES = 65536;
constexpr int      CIRCLE_SEGMENTS    = 24;
constexpr float    PI                 = 3.14159265358979f;
/// @brief 破線 1 周期のうち実線の割合。狭いと下の線が見えず、広いと破線側の形が読めない。
constexpr float    DASH_DUTY          = 0.55f;

} // namespace

/// @brief 線・三角形の描画に使うシェーダー・定数バッファ・パイプライン状態を持つ持ち主。
/// @note ResourceManager ごとに 1 つで、寿命は IGpuResourceOwner のフックが持つ。DebugDraw の実体はこれを借りるだけで所有しない。
/// @note 頂点バッファのプールも持ち主が持ち、ReleaseResources で返す。
struct DebugDrawGpu final : IGpuResourceOwner {
    ResourceHandle<ShaderTag>         shader;  ///< デバッグ描画のシェーダー。
    ResourceHandle<ShaderTag>         occludedShader;  ///< 隠れた部分を薄くするシェーダー。読み込めないときは無効のまま使わない。
    ResourceHandle<ConstantBufferTag> cameraCB;  ///< カメラの定数バッファ。
    ResourceHandle<ConstantBufferTag> occlusionCB;  ///< occludedShader の定数バッファ。
    ResourceHandle<PipelineStateTag>  pso;  ///< 深度テストなしで線を描くパイプライン状態。
    ResourceHandle<PipelineStateTag>  depthPso;  ///< 深度テストありで線を描くパイプライン状態。
    ResourceHandle<PipelineStateTag>  triPso;  ///< 三角形を描くパイプライン状態。
    /// @brief Flush 1 回ぶんの頂点バッファを貸し出すプール。バッチ種別ごとに 1 つ。
    /// @see DynamicBufferPool.hpp
    DynamicVertexBufferPool           linePool;      ///< 深度テストしない線のプール。
    DynamicVertexBufferPool           depthLinePool; ///< 深度テストする線のプール。
    DynamicVertexBufferPool           triPool;       ///< 三角形のプール。

    /// シェーダーを読み込み、カメラ用の定数バッファーと、3 種類の PSO (線: 深度なし / 線: 深度あり / 三角形) を作る。
    /// PSO はシェーダーや描画設定をひとまとめにして GPU に渡す設定の束。ここでは、塗りつぶし・カリングなし・深度の使い方だけが違う。
    /// 線も半透明で合成する。色のアルファで選択していない物を薄くする表示が多く、不透明で描くと指定が無視されるうえ、描き先のアルファまで書き換わる。
    void CreateResources(ResourceManager& resources) override
    {
        shader   = resources.Shaders().Load("Assets/Shaders/Debug/DebugDraw.hlsl");
        occludedShader = resources.Shaders().Load("Assets/Shaders/Debug/DebugDrawOccluded.hlsl");
        cameraCB = resources.Buffers().CreateConstant(sizeof(DebugCamCB));
        occlusionCB = resources.Buffers().CreateConstant(sizeof(DebugOcclusionCB));
        pso      = resources.Pipelines().Create({RasterizerMode::SOLID, BlendMode::ALPHA_BLEND, DepthMode::DEPTH_OFF});
        // 深度は読むだけ。書くと後続の半透明パスを乱す。
        depthPso = resources.Pipelines().Create({RasterizerMode::SOLID, BlendMode::ALPHA_BLEND, DepthMode::DEPTH_READ});
        triPso   = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::ALPHA_BLEND, DepthMode::DEPTH_READ});

        assert(shader.IsValid() &&
               cameraCB.IsValid() && pso.IsValid() && depthPso.IsValid() && triPso.IsValid() &&
               "DebugDraw initialization failed");
    }

    // 作ったリソースをすべて返し、ハンドルを空にする。頂点バッファーのプールも返す。
    void ReleaseResources(ResourceManager& resources) override
    {
        resources.Release(cameraCB);
        resources.Release(occlusionCB);
        resources.Release(pso);
        resources.Release(depthPso);
        resources.Release(triPso);
        linePool.ReleaseAll(resources);
        depthLinePool.ReleaseAll(resources);
        triPool.ReleaseAll(resources);
        shader   = {};
        occludedShader = {};
        cameraCB = {};
        occlusionCB = {};
        pso      = {};
        depthPso = {};
        triPso   = {};
    }
};

namespace {

/// SubmitBatch が送る 1 種類の頂点の溜まりと、その描画設定。
struct DebugDrawBatch {
    std::vector<DebugDrawVertex>& vertices; ///< 溜めた頂点。送ったら空にする。
    DynamicVertexBufferPool& pool; ///< 頂点バッファーを借りるプール。
    ResourceHandle<PipelineStateTag> pipelineState; ///< 描画に使う PSO。
    PrimitiveTopology topology; ///< 頂点のつなぎ方 (線の組か三角形の組か)。
    ResourceHandle<TextureTag> sceneDepth{}; ///< 有効なら、この深度と比べて隠れた部分を薄くするシェーダーで描く。
};

// 溜めた頂点を 1 つの頂点バッファーに書き込み、1 回の描画命令で送る。頂点がなければ何もしない。
// 頂点バッファーはプールから借りる。GPU がまだ前のフレームで使っているバッファーを上書きしないため。送ったら溜めた頂点は空にする。
void SubmitBatch(IRenderContext& renderer, ResourceManager& resources, const DebugDrawGpu& gpu, const DebugDrawBatch& target)
{
    auto& batch = target.vertices;
    auto& pool = target.pool;
    const auto pipelineState = target.pipelineState;
    const auto topology = target.topology;
    if (batch.empty()) {
        return;
    }

    const ResourceHandle<BufferTag> vb =
        pool.Acquire(resources, batch.size(), sizeof(DebugDrawVertex));
    if (vb.IsValid()) {
        resources.Update(vb, batch.data(), batch.size() * sizeof(DebugDrawVertex));

        // 描画の指定: 頂点・シェーダー・PSO・カメラの定数・頂点数・つなぎ方 (線の組か三角形の組か) を詰めて送る。
        DrawCall call;
        call.vertexBuffer       = vb;
        const bool occluded     = target.sceneDepth.IsValid();
        call.shader             = occluded ? gpu.occludedShader : gpu.shader;
        call.pipelineState      = pipelineState;
        call.constantBuffers[cb::CAMERA] = occluded ? gpu.occlusionCB : gpu.cameraCB;
        call.textures[srv::DEPTH] = target.sceneDepth;
        call.vertexCount        = static_cast<uint32_t>(batch.size());
        call.topology           = topology;

        renderer.Submit(call, resources);
    }
    batch.clear();
}

/// @note AddArcと同じstep * indexを保ち、25点はthread-safeなlocal-static初期化後に不変となる。
/// @see Microsoft Learn, Thread-safe local static initialization, https://learn.microsoft.com/en-us/cpp/build/reference/zc-threadsafeinit-thread-safe-local-static-initialization?view=msvc-170
// 円の頂点の cos / sin を、起動後に 1 回だけ計算して使い回す (円は何度も描くため)。25 個 = 24 分割の端点 + 閉じるための先頭の再掲。
const std::array<std::pair<float, float>, CIRCLE_SEGMENTS + 1>& CircleTrigonometry()
{
    static const std::array<std::pair<float, float>, CIRCLE_SEGMENTS + 1> points = [] {
        std::array<std::pair<float, float>, CIRCLE_SEGMENTS + 1> result{};
        const float step = (2.0f * PI) / static_cast<float>(CIRCLE_SEGMENTS);
        for (int i = 0; i <= CIRCLE_SEGMENTS; ++i) {
            const float angle = step * static_cast<float>(i);
            result[static_cast<size_t>(i)] = { std::cos(angle), std::sin(angle) };
        }
        return result;
    }();
    return points;
}

/// @brief n に直交する正規直交 2 軸。n は正規化済みであること。
// 法線 n と直角な 2 本の軸 (右と上) を作る。円を描く平面の向きを決める。補助軸は、n が真上に近いとき X 軸へ切り替えて、外積が 0 に潰れるのを避ける。
void BuildBasis(const math::Vector3& n, math::Vector3& outRight, math::Vector3& outUp)
{
    outRight = (std::abs(n.y) < 0.99f)
        ? math::Vector3::Cross(n, { 0, 1, 0 }).Normalized()
        : math::Vector3::Cross(n, { 1, 0, 0 }).Normalized();
    outUp = math::Vector3::Cross(outRight, n).Normalized();
}

} // namespace

// 線・三角形 1 つぶんの頂点を、溜め場所 (batch) に追加する。上限を超えるなら、先に Flush して描画してから追加する。
// 描画先が無く Flush できない場合 (記録だけの状態) は、警告を出して捨てる。
void DebugDraw::PushPrimitive(std::vector<DebugDrawVertex>& batch, const DebugDrawVertex* vertices, size_t count)
{
    const bool appended = AppendDebugPrimitive(batch, MAX_DEBUG_VERTICES, vertices, count,
                                               m_capture != nullptr, [this] { Flush(); });
    if (!appended) {
        FBZZ_LOG_WARN("DebugDraw: dropped a primitive of %zu vertices (no renderer to flush)", count);
    }
}

// 線分 1 本を、深度テストの有無に合わせた溜め場所へ追加する。キャプチャ中なら、描画せず記録用の入れ物へ入れる。
void DebugDraw::AddSegmentTo(bool depthTested, const math::Vector3& a, const math::Vector3& b, const math::Vector4& color)
{
    const DebugDrawVertex vertices[2] = { { a, color }, { b, color } };
    if (m_capture) {
        PushPrimitive(depthTested ? m_capture->depthLines : m_capture->overlayLines, vertices, 2);
    }
    else {
        PushPrimitive(depthTested ? m_depthBatch : m_batch, vertices, 2);
    }
}

// 線分 1 本を、現在の深度テスト設定で追加する。
void DebugDraw::AddSegment(const math::Vector3& a, const math::Vector3& b, const math::Vector4& color)
{
    AddSegmentTo(m_depthTest, a, b, color);
}

/// @brief axis1 / axis2 が張る平面に円弧を積む。
// 円弧 (円の一部) を、短い線分の並びで描く。fromAngle から toAngle (ラジアン) まで segments 本に等分する。
void DebugDraw::AddArc(const ArcShape& arc, const math::Vector4& color)
{
    const auto& [center, axis1, axis2, radius, fromAngle, toAngle, segments] = arc;
    const float step = (toAngle - fromAngle) / static_cast<float>(segments);
    for (int i = 0; i < segments; ++i) {
        const float a0 = fromAngle + step * static_cast<float>(i);
        const float a1 = fromAngle + step * static_cast<float>(i + 1);
        const math::Vector3 p0 = center + axis1 * (radius * std::cos(a0)) + axis2 * (radius * std::sin(a0));
        const math::Vector3 p1 = center + axis1 * (radius * std::cos(a1)) + axis2 * (radius * std::sin(a1));
        AddSegment(p0, p1, color);
    }
}

// 円を 24 本の線分で描く。cos/sin は計算済みの表から引く。
void DebugDraw::AddCircle(const math::Vector3& center,
                          const math::Vector3& axis1,
                          const math::Vector3& axis2,
                          float radius, const math::Vector4& color)
{
    const auto& points = CircleTrigonometry();
    const auto pointAt = [&](size_t index) {
        return center + axis1 * (radius * points[index].first) + axis2 * (radius * points[index].second);
    };
    math::Vector3 previous = pointAt(0);
    for (int i = 0; i < CIRCLE_SEGMENTS; ++i) {
        const math::Vector3 next = pointAt(static_cast<size_t>(i + 1));
        AddSegment(previous, next, color);
        previous = next;
    }
}

// 塗りつぶし三角形を 1 枚追加する。
void DebugDraw::AddFilledTriangle(const math::Vector3& a, const math::Vector3& b, const math::Vector3& c,
                                  const math::Vector4& color)
{
    const DebugDrawVertex vertices[3] = { { a, color }, { b, color }, { c, color } };
    PushPrimitive(m_capture ? m_capture->triangles : m_triBatch, vertices, 3);
}

// 記録した頂点を、stride 個 (線 2 個・三角形 3 個) ずつ区切って溜め場所へ再投入する。
// 記録した内容を、指定したレイヤー (深度あり / 重ね描き) だけ溜め場所へ戻す。BeginFrame と Flush の間で呼ぶ。
void DebugDraw::ReplayInto(std::vector<DebugDrawVertex>& batch, const std::vector<DebugDrawVertex>& source,
                           size_t stride)
{
    for (size_t i = 0; i + stride <= source.size(); i += stride) {
        PushPrimitive(batch, source.data() + i, stride);
    }
}

// フレームの開始。描画先・リソース管理と GPU 側の持ち物を設定し、ビュー射影行列を定数バッファーへ書く。溜め場所は空にする。
void DebugDraw::BeginFrame(IRenderContext& renderer, ResourceManager& resources, const math::Matrix4& viewProjection)
{
    m_renderer  = &renderer;
    m_resources = &resources;
    m_gpu = &resources.Lifetime().AcquireOwnedSystem<DebugDrawGpu>();

    DebugCamCB cb{ viewProjection };
    resources.Update(m_gpu->cameraCB, &cb, sizeof(cb));
    m_viewProjection = viewProjection;
    m_occlusion = {};

    m_batch.clear();
    m_depthBatch.clear();
    m_triBatch.clear();
    m_depthTest = false;
}

// 溜めた線・三角形を GPU へ描かせる。深度ありの線 → 深度なしの線 (ギズモ) → 三角形の順。描画先が無ければ捨てる。
void DebugDraw::Flush()
{
    if (!m_renderer) {
        m_batch.clear();
        m_depthBatch.clear();
        m_triBatch.clear();
        return;
    }

    // 深度ありを先に描く。後に描く深度なしの線 (ギズモ) が重なりで勝つ。
    SubmitBatch(*m_renderer, *m_resources, *m_gpu, {m_depthBatch, m_gpu->depthLinePool, m_gpu->depthPso, PrimitiveTopology::LINE_LIST});
    SubmitBatch(*m_renderer, *m_resources, *m_gpu,
        {m_batch, m_gpu->linePool, m_gpu->pso, PrimitiveTopology::LINE_LIST, m_occlusion.sceneDepth});
    SubmitBatch(*m_renderer, *m_resources, *m_gpu, {m_triBatch, m_gpu->triPool, m_gpu->triPso, PrimitiveTopology::TRIANGLE_LIST});
}

/// 深度なしの線を、シーンの深度と比べて描くように切り替える。使えない条件なら、ふつうの線のままにする。
void DebugDraw::SetOcclusion(const DebugDrawOcclusion& occlusion)
{
    assert(m_renderer && "DebugDraw::SetOcclusion must be called after BeginFrame");
    const bool usable = occlusion.sceneDepth.IsValid() && occlusion.targetWidth > 0.0f && occlusion.targetHeight > 0.0f
        && m_gpu && m_gpu->occludedShader.IsValid() && m_gpu->occlusionCB.IsValid();
    if (!usable) {
        m_occlusion = {};
        return;
    }

    m_occlusion = occlusion;
    const DebugOcclusionCB constants{m_viewProjection,
        {1.0f / occlusion.targetWidth, 1.0f / occlusion.targetHeight, occlusion.hiddenOpacity, 0.0f}};
    m_resources->Update(m_gpu->occlusionCB, &constants, sizeof(constants));
}

// 描画せずに、以降の線・三角形を out へ記録する状態にする。入れ子にはできない。後で Replay で再生する。
void DebugDraw::BeginCapture(DebugDrawCapture& out)
{
    assert(!m_capture && "DebugDraw::BeginCapture does not nest");
    m_capture   = &out;
    m_depthTest = false;
}

// 記録を終える。
void DebugDraw::EndCapture()
{
    m_capture   = nullptr;
    m_depthTest = false;
}

void DebugDraw::Replay(const DebugDrawCapture& capture, DebugDrawLayer layers)
{
    assert(m_renderer && !m_capture && "DebugDraw::Replay must be called between BeginFrame and Flush");
    const auto has = [layers](DebugDrawLayer layer) {
        return (static_cast<uint8_t>(layers) & static_cast<uint8_t>(layer)) != 0;
    };
    if (has(DebugDrawLayer::DepthTested)) {
        ReplayInto(m_depthBatch, capture.depthLines, 2);
        ReplayInto(m_triBatch,   capture.triangles,  3);
    }
    if (has(DebugDrawLayer::Overlay)) {
        ReplayInto(m_batch, capture.overlayLines, 2);
    }
}

// 以降の線を、深度テストする (物の後ろで隠れる) かを切り替える。
void DebugDraw::SetDepthTest(bool enabled)
{
    m_depthTest = enabled;
}

// 深度テストが有効かを返す。
bool DebugDraw::IsDepthTest() const
{
    return m_depthTest;
}

// 溜まっている線の頂点数を返す。
size_t DebugDraw::PendingLineVertices() const
{
    return m_batch.size();
}

// 溜まっている三角形の頂点数を返す。
size_t DebugDraw::PendingTriangleVertices() const
{
    return m_triBatch.size();
}

// 1 回に溜められる頂点数の上限を返す。
size_t DebugDraw::MaxBatchVertices()
{
    return MAX_DEBUG_VERTICES;
}

// 線を 1 本描く。以下の描画関数はどれも BeginFrame の後で呼ぶ必要がある。
void DebugDraw::Line(const math::Vector3& from, const math::Vector3& to,
                     const math::Vector4& color)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");
    AddSegment(from, to, color);
}

// 深度テストあり (手前の物に隠れる) の線を描く。
void DebugDraw::LineDepthTested(const math::Vector3& from, const math::Vector3& to,
                                const math::Vector4& color)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");
    AddSegmentTo(true, from, to, color);
}

/// 破線を描く。1 周期を「実線の部分 (DASH_DUTY = 55%) + すき間」とし、周期の数は線の長さと希望の長さから決める (最大 maxDashes)。
/// 2 本以上に分けるときは両端を実線にする。片方の端がすき間だと、箱の角や折れ線の継ぎ目が欠けて形を読み違える。
void DebugDraw::LineDashed(const math::Vector3& from, const math::Vector3& to,
                           const math::Vector4& color,
                           float dashLength, int maxDashes)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");

    const math::Vector3 delta = to - from;
    const float length = delta.Length();
    if (length <= math::EPSILON || dashLength <= 0.0f || maxDashes <= 1) {
        AddSegment(from, to, color);
        return;
    }

    const int period = std::clamp(
        static_cast<int>(std::lround(length / (dashLength * (1.0f / DASH_DUTY)))),
        1, maxDashes);
    const float step = period > 1 ? 1.0f / (static_cast<float>(period - 1) + DASH_DUTY) : 1.0f;
    for (int i = 0; i < period; ++i) {
        const float t0 = step * static_cast<float>(i);
        AddSegment(from + delta * t0, from + delta * (t0 + step * DASH_DUTY), color);
    }
}

// 破線が使う頂点数の最大値 (1 本あたり 2 頂点)。
size_t DebugDraw::DashedLineMaxVertices(int maxDashes)
{
    return static_cast<size_t>((std::max)(maxDashes, 1)) * 2u;
}

// 点の並びを順に線で結ぶ。closed が true なら、最後の点から最初の点へも結ぶ。
void DebugDraw::Polyline(std::span<const math::Vector3> points, bool closed,
                         const math::Vector4& color)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");
    if (points.size() < 2) {
        return;
    }
    for (size_t i = 0; i + 1 < points.size(); ++i) {
        AddSegment(points[i], points[i + 1], color);
    }
    if (closed && points.size() > 2) {
        AddSegment(points.back(), points.front(), color);
    }
}

// 軸に平行な箱 (半分の大きさ h) を描く。回転つきの版に、回転なしで渡す。
void DebugDraw::Box(const math::Vector3& center, const math::Vector3& h,
                    const math::Vector4& color)
{
    Box(center, h, math::Quaternion::Identity(), color);
}

// 回転した箱を描く。8 つの角を求め、底面・上面の 4 辺ずつと、上下をつなぐ 4 辺の、合計 12 本の線で描く。
void DebugDraw::Box(const math::Vector3& center, const math::Vector3& h,
                    const math::Quaternion& rotation,
                    const math::Vector4& color)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");

    const math::Vector3 c[8] = {
        center + rotation * math::Vector3{-h.x, -h.y, -h.z},
        center + rotation * math::Vector3{+h.x, -h.y, -h.z},
        center + rotation * math::Vector3{+h.x, +h.y, -h.z},
        center + rotation * math::Vector3{-h.x, +h.y, -h.z},
        center + rotation * math::Vector3{-h.x, -h.y, +h.z},
        center + rotation * math::Vector3{+h.x, -h.y, +h.z},
        center + rotation * math::Vector3{+h.x, +h.y, +h.z},
        center + rotation * math::Vector3{-h.x, +h.y, +h.z},
    };

    AddSegment(c[0], c[1], color);
    AddSegment(c[1], c[2], color);
    AddSegment(c[2], c[3], color);
    AddSegment(c[3], c[0], color);
    AddSegment(c[4], c[5], color);
    AddSegment(c[5], c[6], color);
    AddSegment(c[6], c[7], color);
    AddSegment(c[7], c[4], color);
    AddSegment(c[0], c[4], color);
    AddSegment(c[1], c[5], color);
    AddSegment(c[2], c[6], color);
    AddSegment(c[3], c[7], color);
}

// 球を、直交する 3 枚の円 (XY・XZ・YZ) で描く。
void DebugDraw::Sphere(const math::Vector3& center, float radius,
                       const math::Vector4& color)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");

    const math::Vector3 X{1,0,0}, Y{0,1,0}, Z{0,0,1};
    AddCircle(center, X, Y, radius, color);
    AddCircle(center, X, Z, radius, color);
    AddCircle(center, Y, Z, radius, color);
}

// カプセル (円柱の両端が半球) を描く。回転なしで、回転つきの版に渡す。
void DebugDraw::Capsule(const math::Vector3& center, float radius, float halfHeight,
                        const math::Vector4& color)
{
    Capsule(center, radius, halfHeight, math::Quaternion::Identity(), color);
}

// 回転したカプセルを描く。上端と下端に円、それぞれの外側に半円 2 本ずつ、上下をつなぐ縦線 4 本で表す。
void DebugDraw::Capsule(const math::Vector3& center, float radius, float halfHeight,
                        const math::Quaternion& rotation,
                        const math::Vector4& color)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");

    const math::Vector3 X = rotation * math::Vector3{1,0,0};
    const math::Vector3 Y = rotation * math::Vector3{0,1,0};
    const math::Vector3 Z = rotation * math::Vector3{0,0,1};
    const math::Vector3 top    = center + Y * halfHeight;
    const math::Vector3 bottom = center - Y * halfHeight;
    const int half             = CIRCLE_SEGMENTS / 2;

    AddCircle(top,    X, Z, radius, color);
    AddCircle(bottom, X, Z, radius, color);

    AddArc({top,    X, Y, radius, 0.0f, PI,        half}, color);
    AddArc({top,    Z, Y, radius, 0.0f, PI,        half}, color);
    AddArc({bottom, X, Y, radius, PI,   2.0f * PI, half}, color);
    AddArc({bottom, Z, Y, radius, PI,   2.0f * PI, half}, color);

    AddSegment(top + X *  radius, bottom + X *  radius, color);
    AddSegment(top + X * -radius, bottom + X * -radius, color);
    AddSegment(top + Z *  radius, bottom + Z *  radius, color);
    AddSegment(top + Z * -radius, bottom + Z * -radius, color);
}

// 法線の向きを持つ平面上に円を描く。法線がほぼ 0、または半径が 0 以下なら何もしない。
void DebugDraw::Circle(const math::Vector3& center, const math::Vector3& normal,
                       float radius, const math::Vector4& color)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");
    const float length = normal.Length();
    if (length < 1e-6f || radius <= 0.0f) {
        return;
    }
    math::Vector3 right, up;
    BuildBasis(normal * (1.0f / length), right, up);
    AddCircle(center, right, up, radius, color);
}

// 公転の表示。円 (軌道)・中心から対象への線・対象の位置の球を描く。
void DebugDraw::Orbit(const DebugOrbit& orbit)
{
    Circle(orbit.center, orbit.normal, orbit.radius, orbit.guideColor);
    Line(orbit.center, orbit.target, orbit.targetColor);
    if (orbit.markerRadius > 0.0f) {
        Sphere(orbit.target, orbit.markerRadius, orbit.targetColor);
    }
}

// 平面上に、fromDirection から angleRadians だけ回した円弧を描く。向きを平面へ射影して軸にする。角度が大きいほど線分を増やす (最大 24)。
void DebugDraw::Arc(const math::Vector3& center, const math::Vector3& normal,
                    const math::Vector3& fromDirection, float radius, float angleRadians,
                    const math::Vector4& color)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");
    const float normalLength = normal.Length();
    if (normalLength < 1e-6f || radius <= 0.0f) {
        return;
    }
    const math::Vector3 n = normal * (1.0f / normalLength);
    const math::Vector3 planar = fromDirection - n * math::Vector3::Dot(fromDirection, n);
    const float planarLength = planar.Length();
    if (planarLength < 1e-6f) {
        return;
    }
    const math::Vector3 axis1 = planar * (1.0f / planarLength);
    const math::Vector3 axis2 = math::Vector3::Cross(n, axis1);
    const int segments = std::clamp(
        static_cast<int>(std::ceil(std::abs(angleRadians) / (2.0f * PI) * CIRCLE_SEGMENTS)),
        1, CIRCLE_SEGMENTS);
    AddArc({center, axis1, axis2, radius, 0.0f, angleRadians, segments}, color);
}

// 矢印を描く。軸線、矢じりの付け根の円、矢じり先端から付け根の 4 点への線で表す。
void DebugDraw::Arrow(const math::Vector3& from, const math::Vector3& to,
                      float headLength, float headRadius,
                      const math::Vector4& color)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");

    const math::Vector3 diff = to - from;
    const float length = diff.Length();
    if (length < 1e-6f) {
        return;
    }

    const math::Vector3 n = diff * (1.0f / length);
    const float clampedHead = std::min(headLength, length);
    const math::Vector3 shaftTip = to - n * clampedHead;

    AddSegment(from, shaftTip, color);

    math::Vector3 right, up;
    BuildBasis(n, right, up);
    AddCircle(shaftTip, right, up, headRadius, color);
    AddSegment(to, shaftTip + right * headRadius, color);
    AddSegment(to, shaftTip - right * headRadius, color);
    AddSegment(to, shaftTip + up    * headRadius, color);
    AddSegment(to, shaftTip - up    * headRadius, color);
}

// 円錐を描く。底面の円と、頂点から底面の 4 点への線で表す。
void DebugDraw::Cone(const math::Vector3& apex, const math::Vector3& direction,
                     float height, float baseRadius,
                     const math::Vector4& color)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");

    const float len = direction.Length();
    if (len < 1e-6f || height < 1e-6f) {
        return;
    }

    const math::Vector3 n = direction * (1.0f / len);
    const math::Vector3 baseCenter = apex + n * height;

    math::Vector3 right, up;
    BuildBasis(n, right, up);
    AddCircle(baseCenter, right, up, baseRadius, color);
    AddSegment(apex, baseCenter + right * baseRadius, color);
    AddSegment(apex, baseCenter - right * baseRadius, color);
    AddSegment(apex, baseCenter + up    * baseRadius, color);
    AddSegment(apex, baseCenter - up    * baseRadius, color);
}

// 凸な多角形を塗りつぶす。先頭の頂点を共有する三角形の扇に分けて描く。
void DebugDraw::FilledPolygon(const math::Vector3* verts, size_t count,
                              const math::Vector4& color)
{
    assert(CanDraw() && "DebugDraw::BeginFrame must be called first");
    if (count < 3) {
        return;
    }
    for (size_t i = 1; i + 1 < count; ++i) {
        AddFilledTriangle(verts[0], verts[i], verts[i + 1], color);
    }
}

} // namespace fbzz::renderer
