/// @file    ReflectionProbeCapturePass.cpp
/// @brief   ReflectionProbe の空のみ／周辺メッシュ込み動的キャプチャと IBL 畳み込み。
/// @author  Hasegawa Jin
/// @date    2026-08-12
/// @note プローブごとに 6 面を毎フレーム描くとゲーム本体の描画より高価になり得るため、更新間隔と
/// @note 明示リクエストで間引く。昼夜変化だけを追う用途には DynamicSky、室内・配置物の反射には
/// @note DynamicScene を使う。
#include "CubemapCapture.hpp"
#include <Core/Util/Fnv1a.hpp>
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/Pipeline/View/AuxiliaryViews.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/Features/Pipeline/PipelineRequestSubmission.hpp>
#include <Graphics/Frame/Capture/RenderProbeCapture.hpp>
#include <Graphics/Features/Pipeline/Resources/ReflectionProbeResources.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
namespace fbzz::renderer {
namespace {
constexpr float CAPTURE_NEAR = 0.1f;
constexpr float CAPTURE_FAR = 500.0f;

struct CaptureCandidate {
    const RenderObject* object; ///< 借用した描画オブジェクト。シーン入力と同じ期間だけ有効。
    const RenderMeshItem* mesh; ///< このオブジェクトの描画範囲とジオメトリ。
    const RenderMaterial* material; ///< 補助ビューでバインドする Forward 材質。
};

struct VisibleCaptureItem {
    const CaptureCandidate* candidate; ///< 共有候補列の要素への参照。
    float depth; ///< 当該カメラの前方に沿った境界球中心の距離 [m]。
};

struct PreparedCaptureDraw {
    DrawCall draw; ///< 同じ描画入力を使う撮影ビューに共通する資源束縛。
    PerObjectCB constants; ///< カメラの行列を含まないオブジェクト定数。
};

/// @brief 1 回の撮影パス内で、実際に可視になった候補のコマンドを共有する。
/// @note 公開済み描画入力とパスの照明・定数バッファが同じ間だけ保持する。
struct CaptureCommandCache {
    explicit CaptureCommandCache(size_t candidateCount) : rows(candidateCount, SIZE_MAX) {}

    std::vector<size_t> rows; ///< 候補番号からコマンド番号への対応。SIZE_MAX は未準備。
    std::vector<PreparedCaptureDraw> commands; ///< 最初の可視ビューで作ったコマンド。
};

std::vector<CaptureCandidate> CollectCaptureCandidates(const RenderPassContext& context, bool auxiliary)
{
    const auto& scene = SceneInput(context);
    std::vector<CaptureCandidate> candidates;
    for (const auto& object : scene.Objects()) {
        if ((!auxiliary && object.skinned) || !object.colorEligible || !MatchesView(context, object)) {
            continue;
        }
        for (uint32_t index = object.firstItem; index < object.firstItem + object.itemCount; ++index) {
            const auto& item = scene.items[index];
            const auto& material = item.material;
            if (!item.slotVisible || !HasColorGeometry(item) || !material.valid || !material.shader.IsValid()) {
                continue;
            }
            if (object.skinned && !item.Geometry().skinningVertexBuffer.IsValid()) {
                continue;
            }
            candidates.push_back({&object, &item, &material});
        }
    }
    return candidates;
}

/// @brief 候補の材質メッシュが引く PSO (PrepareCaptureDrawBindings と同じ PSO 記述) を要求に足す。
/// @param[in,out] sink 撮影の入口で集める要求の受け取り口。
/// @param[in] context 材質の PSO を引く資源管理器を持つ文脈。
/// @param[in] target 撮影先。作成済みであること。
/// @param[in] candidates 全面で描き得る候補。面ごとの視錐台では絞らず、上位集合を要求する。
void RequestCaptureScenePipelines(PipelineRequestSink& sink, const RenderPassContext& context,
                                  ResourceHandle<RenderTargetTag> target, std::span<const CaptureCandidate> candidates)
{
    for (const auto& candidate : candidates) {
        const auto& material = *candidate.material;
        PipelineRequest request;
        request.shader = material.shader;
        request.pipelineState = GetOrCreateMaterialPSO(context.resources, material.capabilities.blend,
            material.doubleSided, material.depthBias, material.depthBiasSlope, false);
        request.target = target;
        sink.Add(request);
    }
    // 6 面ごとのインスタンス描画 (ExecuteInstanceCapture) も同じ撮影先へ描く。
    RequestInstanceCapturePipelines(sink, context, target);
}

void SelectVisibleCaptureItems(std::span<const CaptureCandidate> candidates, const RenderReflectionProbeInput& owner,
    const PerFrameCB& frame, const CubemapFaceBasis& basis, bool useFrustum,
    std::span<const uint32_t> excludedIndices, std::vector<VisibleCaptureItem>& visible)
{
    visible.clear();
    const auto frustum = math::Frustum::FromViewProjection(frame.viewProjection);
    for (const auto& candidate : candidates) {
        const auto& object = *candidate.object;
        if (object.sourceIndex == owner.sourceIndex && object.sourceGeneration == owner.sourceGeneration) {
            continue;
        }
        if (std::binary_search(excludedIndices.begin(), excludedIndices.end(), object.sourceIndex)) {
            continue;
        }
        const auto& item = *candidate.mesh;
        if (useFrustum && !object.skinned && item.Geometry().boundsRadius > 0.0f
            && !frustum.IntersectsSphere(item.Geometry().boundsCenter, item.Geometry().boundsRadius)) {
            continue;
        }
        const auto offset = item.Geometry().boundsCenter - frame.cameraPos;
        const auto& forward = basis.forward;
        visible.push_back({&candidate, offset.x * forward.x + offset.y * forward.y + offset.z * forward.z});
    }

    // 各カメラの視線で透明物を奥から並べる。同値の順序は実体とスロット番号で固定する。
    std::stable_sort(visible.begin(), visible.end(), [](const VisibleCaptureItem& first, const VisibleCaptureItem& second) {
        const auto& a = *first.candidate;
        const auto& b = *second.candidate;
        const bool aTransparent = !IsOpaqueBlend(a.material->capabilities.blend);
        const bool bTransparent = !IsOpaqueBlend(b.material->capabilities.blend);
        if (aTransparent != bTransparent) {
            return !aTransparent;
        }
        if (a.material->renderQueue != b.material->renderQueue) {
            return a.material->renderQueue < b.material->renderQueue;
        }
        if (first.depth != second.depth) {
            return aTransparent ? first.depth > second.depth : first.depth < second.depth;
        }
        if (a.object->sourceIndex != b.object->sourceIndex) {
            return a.object->sourceIndex < b.object->sourceIndex;
        }
        if (a.object->sourceGeneration != b.object->sourceGeneration) {
            return a.object->sourceGeneration < b.object->sourceGeneration;
        }
        return a.mesh->Geometry().materialSlot < b.mesh->Geometry().materialSlot;
    });
}

/// @brief 候補が最初に可視になったときに、ビューに依存しない描画コマンドを作る。
struct CaptureDrawInputs {
    ResourceHandle<BufferTag> vertices; ///< 撮影用の頂点。
    ResourceHandle<BufferTag> indices; ///< 撮影用のインデックス。
    uint32_t vertexCount; ///< 使用する頂点数。
    uint32_t indexCount; ///< 使用するインデックス数。
    ResourceHandle<ShaderTag> shader; ///< 使用する描画シェーダー。
    ResourceHandle<ConstantBufferTag> material; ///< GPU 材質定数。
    std::array<ResourceHandle<TextureTag>, 8> textures; ///< 材質に割り当てたテクスチャ。
    BlendMode blend; ///< パイプラインの合成方式。
    bool doubleSided; ///< 両面を描画するか。
    int32_t depthBias; ///< パイプラインの深度バイアス。
    float depthBiasSlope; ///< パイプラインの傾き依存バイアス。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const CaptureDrawInputs&) const = default;
};

struct CachedCaptureDraw {
    CaptureDrawInputs inputs; ///< キャッシュしたコマンドの作成に使った入力。
    DrawCall draw; ///< ビューに依存しないコマンドの部分。
};

DrawCall PrepareCaptureDrawBindings(RenderPassContext& context, const CaptureDrawInputs& input)
{
    DrawCall draw;
    draw.vertexBuffer = input.vertices;
    draw.indexBuffer = input.indices;
    draw.vertexCount = input.vertexCount;
    draw.indexCount = input.indexCount;
    draw.shader = input.shader;
    draw.pipelineState = GetOrCreateMaterialPSO(context.resources, input.blend,
        input.doubleSided, input.depthBias, input.depthBiasSlope, false);
    draw.constantBuffers[cb::MATERIAL] = input.material;
    std::copy(input.textures.begin(), input.textures.end(), draw.textures.begin());
    return draw;
}

/// @brief 撮影コマンドの記録済み入力を ResourceManager ごとに 1 つ持つ持ち主。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理する。コマンドは PSO などのハンドルを含むため、Reset の解放通知で捨てる。
struct CaptureDrawCache final : IGpuResourceOwner {
    std::array<uint64_t, 2> revisions{}; ///< シェーダー、シーンの版。変わったら記録済み入力を捨てる。
    std::unordered_map<uint64_t, CachedCaptureDraw> draws; ///< 個体とサブメッシュごとの記録済み入力。

    void CreateResources(ResourceManager& /*resources*/) override {}

    void ReleaseResources(ResourceManager& /*resources*/) override
    {
        draws.clear();
        revisions = {};
    }
};

DrawCall ResolveStaticCaptureDraw(RenderPassContext& context, const CaptureDrawInputs& input,
    const RenderObject& object, const RenderMeshGeometry& geometry)
{
    auto& cache = context.resources.Lifetime().AcquireOwnedSystem<CaptureDrawCache>();
    const std::array revisions{context.resources.Shaders().Version(), SceneInput(context).sceneGeneration};
    if (cache.revisions != revisions) {
        cache.draws.clear();
        cache.revisions = revisions;
    }

    // Entity の世代を含める。キー衝突時も、入力が一致したコマンドだけを再利用する。
    const uint64_t entity = (static_cast<uint64_t>(object.sourceGeneration) << 32u) | object.sourceIndex;
    const uint64_t key = (entity * ::fbzz::util::FNV1A_64_PRIME) ^ geometry.sourceSubmesh;
    const auto found = cache.draws.find(key);
    if (found != cache.draws.end() && found->second.inputs == input
        && context.resources.Get(found->second.draw.pipelineState)) {
        return found->second.draw;
    }

    auto draw = PrepareCaptureDrawBindings(context, input);
    constexpr size_t MAX_CACHED_DRAWS = 8192;
    if (found != cache.draws.end() || cache.draws.size() < MAX_CACHED_DRAWS) {
        cache.draws.insert_or_assign(key, CachedCaptureDraw{input, draw});
    }
    return draw;
}

PreparedCaptureDraw PrepareCaptureDraw(RenderPassContext& ctx, const CaptureCandidate& candidate)
{
    const auto& object = *candidate.object;
    const auto& item = *candidate.mesh;
    const auto& material = *candidate.material;
    const auto& h = ctx.handles;

    PreparedCaptureDraw prepared{};
    prepared.constants = ObjectConstants(object);
    prepared.constants.objectParams = {};

    const auto& geometry = item.Geometry();
    const CaptureDrawInputs input{object.skinned ? geometry.skinningVertexBuffer : geometry.vertexBuffer,
        geometry.indexBuffer, geometry.vertexCount, geometry.indexCount, material.shader,
        material.paramsBuffer, material.textures, material.capabilities.blend, material.doubleSided,
        material.depthBias, material.depthBiasSlope};
    auto& draw = prepared.draw;
    draw = object.skinned ? PrepareCaptureDrawBindings(ctx, input) : ResolveStaticCaptureDraw(ctx, input, object, geometry);

    draw.constantBuffers[cb::CAMERA] = h.frameCB;
    draw.constantBuffers[cb::OBJECT] = h.objectCB;
    draw.constantBuffers[cb::LIGHT] = h.lightCB;
    if (object.skinned) {
        draw.constantBuffers[cb::SKINNING] = object.skinningPalette;
        BindGpuBonePalette(draw, object);
    }
    BindProbeCaptureLightingResources(draw, ctx);
    return prepared;
}

void RenderSceneFace(RenderPassContext& ctx, const RenderReflectionProbeInput& probeObject,
                     const PerFrameCB& frame, const CubemapFaceBasis& faceBasis,
                     std::span<const CaptureCandidate> candidates, std::vector<VisibleCaptureItem>& items,
                     CaptureCommandCache* cache, const Camera* surfaceCamera = nullptr,
                     std::span<const uint32_t> excludedIndices = {})
{
    auto& h = ctx.handles;
    auto& resources = ctx.resources;
    const auto& position = frame.cameraPos;
    resources.Update(h.frameCB, &frame, sizeof(frame));
    SelectVisibleCaptureItems(candidates, probeObject, frame, faceBasis, surfaceCamera != nullptr, excludedIndices, items);
    if (cache && cache->commands.empty()) {
        cache->commands.reserve(items.size());
    }
    bool instancesDrawn = false;
    const auto captureInstances = [&] {
        Camera camera;
        camera.m_position = position;
        camera.m_fovY = CUBEMAP_FACE_FOV_DEGREES;
        camera.m_aspect = 1.0f;
        camera.m_near = CAPTURE_NEAR;
        camera.m_far = CAPTURE_FAR;
        camera.m_rotation = math::Quaternion::LookRotation(faceBasis.forward, faceBasis.up);
        ExecuteInstanceCapture(ctx, surfaceCamera ? *surfaceCamera : camera, probeObject.resolution,
            probeObject.sourceIndex, probeObject.sourceGeneration, excludedIndices);
        resources.Update(h.frameCB, &frame, sizeof(frame));
        instancesDrawn = true;
    };
    for (const auto& entry : items) {
        const auto& material = *entry.candidate->material;
        if (!instancesDrawn && !IsOpaqueBlend(material.capabilities.blend)) {
            captureInstances();
        }
        if (!cache) {
            const auto prepared = PrepareCaptureDraw(ctx, *entry.candidate);
            resources.Update(h.objectCB, &prepared.constants, sizeof(prepared.constants));
            ctx.commands.Submit(prepared.draw, resources);
            continue;
        }

        // 可視選別とソートは各カメラで行い、同じ候補の束縛だけ再利用する。
        auto& row = cache->rows[static_cast<size_t>(entry.candidate - candidates.data())];
        if (row == SIZE_MAX) {
            row = cache->commands.size();
            cache->commands.push_back(PrepareCaptureDraw(ctx, *entry.candidate));
        }
        const auto& prepared = cache->commands[row];
        resources.Update(h.objectCB, &prepared.constants, sizeof(prepared.constants));
        ctx.commands.Submit(prepared.draw, resources);
    }
    if (!instancesDrawn) {
        captureInstances();
    }
}

}
bool PrepareProbeCaptureShadowConstants(RenderPassContext& ctx)
{
    const auto& h = ctx.handles;
    auto& resources = ctx.resources;
    const auto* shadowBuffer = resources.Get(h.reflectionProbeCaptureShadowCB);
    if (!shadowBuffer || shadowBuffer->GetSize() < sizeof(ShadowConstantsCB)) {
        return false;
    }
    const auto* punctualBuffer = resources.Get(h.reflectionProbeCapturePunctualCB);
    if (!punctualBuffer || punctualBuffer->GetSize() < sizeof(PunctualShadowConstantsCB)) {
        return false;
    }

    // ワールド空間の雲影と光源の形状を保持し、メインビューのアトラスを参照する設定を外す。
    auto shadow = MakeShadowConstants(ctx);
    shadow.shadowStrength = 0.0f;
    shadow.cascadeDebugView = 0;
    auto punctual = MakePunctualShadowConstants(ctx);
    punctual.punctualShadowCount = 0;
    punctual.lightCookieCount = 0;
    for (auto& slots : punctual.legacyPunctualSlots) {
        slots.x = -1.0f;
        slots.y = -1.0f;
    }
    for (int i = 0; i < punctual.legacyShapedLightCount; ++i) {
        punctual.legacyShapedLight[i * kLegacyShapedLightStride + 5].z = -1.0f;
    }

    resources.Update(h.reflectionProbeCaptureShadowCB, &shadow, sizeof(shadow));
    resources.Update(h.reflectionProbeCapturePunctualCB, &punctual, sizeof(punctual));
    return true;
}

bool CaptureReflectionProbe(RenderPassContext& ctx, const RenderReflectionProbeInput& input, RenderReflectionProbeResult& output)
{
    auto& h = ctx.handles;
    auto& resources = ctx.resources;
    if (input.captureScene && !PrepareProbeCaptureShadowConstants(ctx)) {
        return false;
    }
    resources.Update(h.lightCB, &ctx.Lighting().lightData, sizeof(ctx.Lighting().lightData));
    PostProcCB post{};
    post.exposure = 1;
    post.time = ctx.time;
    resources.Update(h.postprocCB, &post, sizeof(post));
    resources.Update(h.atmosphereCB, &input.atmosphere, sizeof(input.atmosphere));
    const auto projection = math::Matrix4::Perspective(
        math::ToRad(CUBEMAP_FACE_FOV_DEGREES), 1.0f, CAPTURE_NEAR, CAPTURE_FAR);
    std::vector<CaptureCandidate> candidates;
    std::vector<VisibleCaptureItem> visible;
    if (input.captureScene) {
        candidates = CollectCaptureCandidates(ctx, false);
    }
    CaptureCommandCache cache(candidates.size());

    // 撮影の入口で、6 面の描画が引く PSO (空のドームと周辺メッシュ) を作らせる。
    PipelineRequestSink requests;
    RequestCaptureSkyPipeline(requests, h, input.target);
    RequestCaptureScenePipelines(requests, ctx, input.target, candidates);
    SubmitPipelineRequests(ctx.commands, resources, requests);
    for (uint32_t face = 0; face < CUBEMAP_FACE_BASES.size(); ++face) {
        const auto frame = MakeCubemapFaceFrame(input.position, face, projection, CAPTURE_NEAR, CAPTURE_FAR);
        DrawSkyCubemapFace(ctx, input.target, face, frame);
        if (input.captureScene) {
            RenderSceneFace(ctx, input, frame, CUBEMAP_FACE_BASES[face], candidates, visible, &cache);
        }
    }
    ctx.commands.SetRenderTarget({}, resources);
    std::unique_ptr<ITexture> irradiance, prefilter;
    if (!ctx.resourceOps.BakeSkyLight(input.target, resources, 32, input.resolution, 5, 128, irradiance, prefilter)
        || !irradiance || !prefilter) {
        return false;
    }
    OwnedResource<TextureTag> diffuse(resources.Textures().Register(std::move(irradiance)));
    OwnedResource<TextureTag> specular(resources.Textures().Register(std::move(prefilter)));
    if (!resources.Get(diffuse.Get()) || !resources.Get(specular.Get())) {
        return false;
    }
    output = {diffuse.Release(), specular.Release(), 5, true};
    return true;
}

namespace {

bool PrepareSurfaceCaptureLighting(RenderPassContext& context, const AtmosphereCB& atmosphere)
{
    if (!context.renderInputs || !PrepareProbeCaptureShadowConstants(context)) {
        return false;
    }

    const auto& handles = context.handles;
    auto& resources = context.resources;
    resources.Update(handles.lightCB, &context.Lighting().lightData, sizeof(context.Lighting().lightData));
    PostProcCB post{};
    post.exposure = 1.0f;
    post.time = context.time;
    resources.Update(handles.postprocCB, &post, sizeof(post));
    resources.Update(handles.atmosphereCB, &atmosphere, sizeof(atmosphere));
    return true;
}

void DrawSurfaceCapture(RenderPassContext& context, const RenderReflectionProbeInput& input, const Camera& camera,
    std::span<const uint32_t> excludedIndices, std::span<const CaptureCandidate> candidates,
    std::vector<VisibleCaptureItem>& visible, CaptureCommandCache* cache)
{
    // 各描画先に通常 Z 用の行列を渡し、色と深度をそのビューだけで初期化する。
    PerFrameCB frame{};
    frame.view = camera.GetViewMatrix();
    frame.projection = camera.GetProjectionMatrix();
    frame.viewProjection = frame.projection * frame.view;
    frame.invViewProjection = math::Matrix4::Inverse(frame.viewProjection);
    frame.cameraPos = camera.m_position;
    frame.nearZ = camera.m_near;
    frame.farZ = camera.m_far;
    context.commands.SetRenderTarget(input.target, context.resources);
    context.commands.Clear(camera.m_backgroundColor);
    context.commands.ClearDepth();
    const auto& handles = context.handles;
    const bool skyReady = handles.skyShader.IsValid() && handles.skyVB.IsValid() && handles.skyIB.IsValid();
    if (context.Environment().sky && skyReady) {
        DrawCaptureSky(context, frame);
    }
    RenderSceneFace(context, input, frame, {camera.GetForward(), camera.GetUp()}, candidates, visible, cache, &camera,
        excludedIndices);
}

class AuxiliaryViewPass final : public IRenderPass {
public:
    AuxiliaryViewPass(std::string name, std::vector<AuxiliaryRenderView> views,
        const AtmosphereCB& atmosphere, bool allowCulling)
        : m_name(std::move(name)), m_views(std::move(views)), m_atmosphere(atmosphere), m_allowCulling(allowCulling) {}

    std::string_view Name() const override { return m_name; }
    bool AllowCulling() const override { return m_allowCulling; }
    bool IsEnabled(const RenderPassContext& context) const override { return context.renderInputs != nullptr; }

    void Setup(PassBuilder& builder, const RenderPassContext&) const override
    {
        for (const auto& view : m_views) {
            builder.Write(view.targetName);
        }
    }

    void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& context) const override
    {
        const auto candidates = CollectCaptureCandidates(context, true);
        const auto& handles = context.handles;
        const bool skyReady = handles.skyVB.IsValid() && handles.skyIB.IsValid();
        for (const auto& view : m_views) {
            const auto target = context.resourceRegistry.Target(view.targetName);
            if (!target.IsValid()) {
                continue;
            }
            if (context.Environment().sky && skyReady) {
                RequestCaptureSkyPipeline(sink, handles, target);
            }
            RequestCaptureScenePipelines(sink, context, target, candidates);
        }
    }

    void Execute(PassResources& resources, RenderPassContext& context) override
    {
        if (!PrepareSurfaceCaptureLighting(context, m_atmosphere)) {
            return;
        }
        const auto candidates = CollectCaptureCandidates(context, true);
        std::vector<VisibleCaptureItem> visible;
        std::optional<CaptureCommandCache> cache;
        if (m_views.size() > 1) {
            cache.emplace(candidates.size());
        }
        for (const auto& view : m_views) {
            const auto targetHandle = resources.Target(view.targetName);
            const auto* target = context.resources.Get(targetHandle);
            if (!target) {
                continue;
            }

            RenderReflectionProbeInput input;
            input.sourceIndex = UINT32_MAX;
            input.target = targetHandle;
            input.resolution = target->GetHeight();
            DrawSurfaceCapture(context, input, view.camera, view.excludedIndices, candidates, visible,
                cache ? &*cache : nullptr);
        }
        context.commands.SetRenderTarget({}, context.resources);
    }

private:
    std::string m_name; ///< グラフと GPU プロファイラーで使うパス名。
    std::vector<AuxiliaryRenderView> m_views; ///< このフレームの独立した投影と出力先。
    AtmosphereCB m_atmosphere; ///< 各ビューの空と照明に共通する大気設定。
    bool m_allowCulling; ///< すべての描画先が未使用の場合にグラフから省くか。
};

} // namespace

bool CaptureSurfaceView(RenderPassContext& context, const RenderReflectionProbeInput& input,
                        const Camera& camera, std::span<const uint32_t> excludedIndices)
{
    if (!context.resources.Get(input.target) || !PrepareSurfaceCaptureLighting(context, input.atmosphere)) {
        return false;
    }
    const auto candidates = CollectCaptureCandidates(context, false);

    // 撮影の入口で、空のドーム (描くとき) と周辺メッシュが引く PSO を作らせる。
    PipelineRequestSink requests;
    if (context.Environment().sky && context.handles.skyVB.IsValid() && context.handles.skyIB.IsValid()) {
        RequestCaptureSkyPipeline(requests, context.handles, input.target);
    }
    RequestCaptureScenePipelines(requests, context, input.target, candidates);
    SubmitPipelineRequests(context.commands, context.resources, requests);

    std::vector<VisibleCaptureItem> visible;
    DrawSurfaceCapture(context, input, camera, excludedIndices, candidates, visible, nullptr);
    context.commands.SetRenderTarget({}, context.resources);
    return true;
}

bool PrepareSurfaceCaptureShading(RenderPassContext& context, const AdvancedGraphicsCB* viewShading)
{
    context.surfaceCaptureAdvancedCB = {};
    if (!viewShading) {
        return false;
    }
    const auto& handles = context.handles;
    auto& resources = context.resources;
    const auto* buffer = resources.Get(handles.surfaceCaptureAdvancedCB);
    if (!buffer || buffer->GetSize() < sizeof(AdvancedGraphicsCB)) {
        return false;
    }

    // IBL・天候・Light Probe Volume は主ビューの値を引き継ぐ。AO と接触影は主カメラの画素の値なので、撮影では受けない。
    AdvancedGraphicsCB shading = *viewShading;
    shading.screenAoStrength = 0.0f;
    shading.screenContactShadowStrength = 0.0f;
    // 撮影の時点でキューブが揃っていなければ、未束縛の SRV を引かせず環境光の代替へ戻す。
    const bool iblBound = handles.iblIrradiance.IsValid() && handles.iblPrefilter.IsValid() && handles.iblBrdfLut.IsValid();
    if (!iblBound) {
        shading.iblIntensity = 0.0f;
    }

    resources.Update(handles.surfaceCaptureAdvancedCB, &shading, sizeof(shading));
    context.surfaceCaptureAdvancedCB = handles.surfaceCaptureAdvancedCB;
    return true;
}

bool AddAuxiliaryViewPass(RenderPipeline& pipeline, ResourceManager& resources, std::string passName,
    std::vector<AuxiliaryRenderView> views, const AtmosphereCB& atmosphere, bool allowCulling)
{
    if (passName.empty() || views.empty()) {
        return false;
    }
    std::unordered_set<std::string_view> names;
    std::unordered_set<uint32_t> targets;
    std::vector<RenderGraphResourceDesc> descriptions;
    descriptions.reserve(views.size());

    // すべての入力を確かめてから宣言する。無効なビューがあっても名前の一部を登録しない。
    for (auto& view : views) {
        const auto* target = resources.Get(view.target);
        if (!target || target->IsReversedZ() || target->GetColorCount() != 1
            || !resources.RenderTargets().GetDepthTexture(view.target).IsValid()) {
            return false;
        }
        if (view.targetName.empty() || !names.insert(view.targetName).second || !targets.insert(view.target.id).second) {
            return false;
        }
        const auto& camera = view.camera;
        const bool validClipRange = std::isfinite(camera.m_near) && std::isfinite(camera.m_far)
            && camera.m_near > 0.0f && camera.m_far > camera.m_near;
        if (!validClipRange || !std::isfinite(camera.m_aspect) || camera.m_aspect <= 0.0f) {
            return false;
        }
        const bool validProjection = IsOrthographicProjection(camera.m_projection)
            ? std::isfinite(camera.m_orthoHeight) && camera.m_orthoHeight > 0.0f
            : std::isfinite(camera.m_fovY) && camera.m_fovY > 0.0f && camera.m_fovY < 180.0f;
        if (!validProjection) {
            return false;
        }
        std::sort(view.excludedIndices.begin(), view.excludedIndices.end());

        RenderGraphResourceDesc description;
        description.format = Format::RGBA16F;
        description.width = target->GetWidth();
        description.height = target->GetHeight();
        description.colorCount = 1;
        description.withDepth = true;
        description.transient = false;
        description.allowAliasing = false;
        descriptions.push_back(description);
    }

    for (size_t index = 0; index < views.size(); ++index) {
        pipeline.DeclareTarget(views[index].targetName, views[index].target, descriptions[index]);
    }
    pipeline.AddPass<AuxiliaryViewPass>(std::move(passName), std::move(views), atmosphere, allowCulling);
    return true;
}

bool ReflectionProbeResources::Update(RenderPassContext& context, RenderReflectionProbeInput input)
{
    // 解像度や所有者が変わったら候補を仮確保し、失敗時はこのスコープで返す。
    OwnedResource<RenderTargetTag> replacement;
    input.target = runtimeCubeRT.Get();
    if (runtimeResolution != input.resolution || !context.resources.Get(input.target)) {
        replacement.Reset(context.resources.RenderTargets().CreateCubemap(input.resolution, 1));
        input.target = replacement.Get();
    }
    if (!input.target.IsValid()) {
        return false;
    }

    RenderReflectionProbeResult result;
    if (!CaptureReflectionProbe(context, input, result)) {
        return false;
    }

    // すべて揃った後に旧テクスチャを各作成元に返し、同じ取得結果の世代を公開する。
    if (replacement.IsValid()) {
        runtimeCubeRT = std::move(replacement);
    }
    runtimeResolution = input.resolution;
    runtimeIrradiance.Reset(result.irradiance);
    runtimePrefilter.Reset(result.prefilter);
    runtimePrefilterMipCount = result.prefilterMipCount;
    runtimePublicationOwner = &context.resources;
    runtimePublicationEpoch = context.resources.Lifetime().CurrentEpoch();
    runtimePublishedIrradiance = result.irradiance;
    runtimePublishedPrefilter = result.prefilter;
    runtimeImmutablePublished = result.immutablePublished;
    return true;
}
}
