/// @file    DeferredForwardPass.cpp
/// @brief   Deferred 描画の中の Forward 描画 (GBuffer で描けない不透明物・透明物・屈折元の退避)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "DeferredPassInternal.hpp"
#include "RenderScenePassHelpers.hpp"
#include "Lighting/StencilShadowVolume.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <Graphics/Frame/Passes/Blackboard/OcclusionBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/CameraClear.hpp>
#include <Graphics/Features/Geometry/CullStatsRollback.hpp>
#include <Graphics/Features/Geometry/DeferredDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/DeferredForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/DeferredLightingPass.hpp>
#include <Graphics/Features/Geometry/ForwardTransparentPass.hpp>
#include <Graphics/Features/Geometry/GBufferPass.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/Features/Geometry/ScreenSpaceOcclusionReads.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <optional>
#include <tuple>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
namespace fbzz::renderer {

using deferred_detail::MeshEntry;

/// @name Deferred 内の Forward 描画
namespace {
/// @brief 透明な屈折面を描く直前の HDR を、ビュー内で読み出せる別のターゲットへ退避する。
/// @param[in,out] ctx 現在のビューと描画コマンドの状態。
/// @return 退避した色。ターゲットまたはコピー用シェーダーが使えない場合は無効。
ResourceHandle<TextureTag> CaptureForwardRefractionSource(const RenderViewInputs& ctx)
{
    // 透明な物が屈折 (背後の景色を歪めて見せる効果) で背後の色を読めるように、今の HDR の内容を別のテクスチャへ複写して返す。
    // 複写先が作れない・シェーダーが無いときは、空のハンドルを返す。
    if (!ctx.viewResources) {
        return {};
    }

    // パーティクルが後段で使用するビュー単位の退避先を再利用する。
    const auto hdrTarget = ctx.Res().Target(resname::HDR);
    const auto source = ctx.resources.RenderTargets().GetColorTexture(hdrTarget, 0);
    if (!source.IsValid()) {
        return {};
    }
    const auto& common = ctx.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>();
    const auto shader = common.copyColorShader;
    if (!shader.IsValid() || !common.postprocPSO.IsValid()) {
        return {};
    }
    auto& target = ctx.viewResources->particleSceneColorRT;
    (void)target.Ensure(ctx.resources, ctx.width, ctx.height, 1);
    if (!target.IsValid()) {
        return {};
    }

    // 全画面の三角形で色を写すだけの描画コールを組み立てて実行し、描き込み先を HDR へ戻す。読み取りと書き込みを同じテクスチャにしないため、複写が必要になる。
    DrawCall copy;
    copy.shader = shader;
    copy.pipelineState = common.postprocPSO;
    constexpr uint32_t FULLSCREEN_TRIANGLE_VERTICES = 3u;
    copy.vertexCount = FULLSCREEN_TRIANGLE_VERTICES;
    copy.textures[srv::POST_COLOR] = source;
    ctx.commands.SetRenderTarget(target, ctx.resources);
    ctx.commands.Submit(copy, ctx.resources);
    ctx.commands.SetRenderTarget(hdrTarget, ctx.resources);
    return ctx.resources.RenderTargets().GetColorTexture(target, 0);
}

/// @brief 一つのビューの透明描画で、屈折元の退避を一度だけ行う。
class ForwardRefractionSource {
public:
    /// @brief 屈折を要求した透明シェーダーに退避色を渡す。
    /// @param[in,out] ctx 現在のビューと描画コマンドの状態。
    /// @param[in,out] draw 対応材質なら POST_COLOR と利用可能なシーン深度を更新するドロー。
    void Bind(const RenderViewInputs& ctx, DrawCall& draw)
    {
        // 屈折を使うシェーダー (surfaceRefractionPixels という変数を持つもの) の描画コールに、複写した色と GBuffer の深度を渡す。
        const auto* shader = ctx.resources.Get(draw.shader);
        if (!shader) {
            return;
        }
        const auto* refraction = shader->GetDescriptor().FindVar("surfaceRefractionPixels");
        if (!refraction || refraction->varType != ShaderVarType::Float || refraction->ValueCount() != 1u) {
            return;
        }

        // 屈折面が複数あっても同じ色を使い、ほかの屈折面の結果を読み戻さない。
        if (!m_captureAttempted) {
            m_captureAttempted = true;
            m_color = CaptureForwardRefractionSource(ctx);
            if (ctx.gbufferDepthReady) {
                m_depth = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::GBUFFER));
            }
        }
        draw.textures[srv::POST_COLOR] = m_color;
        draw.textures[srv::DEPTH] = m_depth;
    }

private:
    ResourceHandle<TextureTag> m_color; ///< 遅延で退避したビューの HDR 色。寿命はビューが管理する。
    ResourceHandle<TextureTag> m_depth; ///< このビューの GBuffer 深度。輪郭をまたぐ屈折を判定する。
    bool m_captureAttempted = false; ///< 退避失敗時もこのパスの残りの面では取り直さない。
};

/// 描画物の可視判定。Forward の前段で既に数えた統計を二重に数えないよう、必要な場合は統計を巻き戻して判定する。
bool IsForwardObjectVisible(const RenderViewInputs& ctx, RenderPassOutputs& out, renderer::GeometryRoute route, const RenderObject& object)
{
    // 遮蔽の GPU 判定が視錐台も見る物は、CPU では視錐台で落とさない。
    const bool gpuFrustum = CullsFrustumOnGpu(ctx, object);
    if (route == renderer::GeometryRoute::ForwardTransparent && (!ctx.isDeferred || object.skinned)) {
        CullStatsRollback rollback(out);
        return IsRenderObjectVisible(ViewVisibility{ctx}, out, object, gpuFrustum);
    }
    return IsRenderObjectVisible(ViewVisibility{ctx}, out, object, gpuFrustum);
}

/// Forward の描画物を集めるときの条件。経路 (不透明か透明か) と、滝だけを集めるかどうか。
struct ForwardQueueFilter {
    renderer::GeometryRoute route; ///< 集める経路。
    bool waterfalls; ///< 滝の物だけを集めるなら true。false なら滝以外を集める。
};

/// 描画物 1 つぶんを、可視判定を通ったら queue へ追加する。滝かどうか、色の描画対象か、現在のビューか、経路が合うかを確かめる。
void AppendForwardObject(const RenderViewInputs& ctx, RenderPassOutputs& out, const RenderInputs& input, const ForwardQueueFilter& filter,
    const RenderObject& object, std::vector<MeshEntry>& queue)
{
    const renderer::GeometryRoute route = filter.route;
    const bool waterfalls = filter.waterfalls;
    if ((object.waterfallFarIndexStart != 0) != waterfalls || !object.colorEligible || !MatchesView(ctx.cullingMask, object)) {
        return;
    }
    if (route == renderer::GeometryRoute::ForwardOpaque && object.skinned) {
        ++out.statsTotalObjects;
    }
    const auto first = input.items.begin() + object.firstItem;
    const auto last = first + object.itemCount;
    if (std::none_of(first, last, [&](const auto& item) {
        return HasColorGeometry(item) && renderer::ResolveGeometryRoute(item.material.capabilities, ctx.isDeferred) == route;
    })) {
        return;
    }
    if (ctx.isDeferred && !object.skinned) {
        ++out.statsTotalObjects;
    }
    if (!IsForwardObjectVisible(ctx, out, route, object)) {
        return;
    }
    for (auto it = first; it != last; ++it) {
        const auto& item = *it;
        if (!HasColorGeometry(item) || !item.material.valid || !item.material.shader.IsValid()
            || renderer::ResolveGeometryRoute(item.material.capabilities, ctx.isDeferred) != route) {
            continue;
        }
        queue.push_back({&object, &item, (object.sortPosition - ctx.camera.m_position).LengthSq()});
    }
}

/// 指定の経路 (不透明か透明か) で描くメッシュ項目を集める。滝だけを描くときは、滝の物のリストだけを調べる。
std::vector<MeshEntry> CollectForwardQueue(const RenderViewInputs& ctx, RenderPassOutputs& out, const RenderInputs& input, renderer::GeometryRoute route, bool waterfalls)
{
    std::vector<MeshEntry> queue;
    const auto objects = input.Objects();
    const ForwardQueueFilter filter{route, waterfalls};
    if (waterfalls) {
        for (const auto index : input.View().waterfallObjects) {
            if (index < objects.size()) {
                AppendForwardObject(ctx, out, input, filter, objects[index], queue);
            }
        }
        return queue;
    }
    for (const auto& object : objects) {
        AppendForwardObject(ctx, out, input, filter, object, queue);
    }
    return queue;
}

/// 描画順を決める。まず材質の描画キュー (renderQueue) の番号の小さい順。同じキューでは、透明は奥から手前 (後ろの物を先に描かないと、合成結果が正しくならない)、不透明は手前から奥へ並べる。距離も同じなら、決まった順になるように識別子で並べる。
void SortForwardQueue(std::vector<MeshEntry>& queue, renderer::GeometryRoute route)
{
    std::sort(queue.begin(), queue.end(), [route](const MeshEntry& a, const MeshEntry& b) {
        if (a.item->material.renderQueue != b.item->material.renderQueue) {
            return a.item->material.renderQueue < b.item->material.renderQueue;
        }
        if (a.distanceSquared != b.distanceSquared) {
            return route == renderer::GeometryRoute::ForwardTransparent
                ? a.distanceSquared > b.distanceSquared : a.distanceSquared < b.distanceSquared;
        }
        return std::tie(a.object->sourceIndex, a.object->sourceGeneration, a.item->Geometry().materialSlot, a.item->Geometry().sourceSubmesh)
            < std::tie(b.object->sourceIndex, b.object->sourceGeneration, b.item->Geometry().materialSlot, b.item->Geometry().sourceSubmesh);
    });
}

/// 滝は、遠くから見る用の粗い形と、近くで見る用の細かい形が、インデックスバッファの途中で分かれている。
/// 画面上の直径が約 170 ピクセルより小さければ遠景用だけ、大きければ近景用だけを描くように、描画範囲を狭める。
void SelectWaterfallLodRange(const RenderViewInputs& ctx, const RenderObject& object, float projectionY,
    const math::Vector3& viewForward, DrawCall& draw)
{
    const auto farStart = object.waterfallFarIndexStart;
    if (farStart >= draw.indexCount) {
        return;
    }
    const float frontDepth = math::Vector3::Dot(object.boundsCenter - ctx.camera.m_position, viewForward)
        - object.boundsRadius;
    const float divisor = IsOrthographicProjection(ctx.camera.m_projection) ? 1.0f
        : (std::max)(frontDepth, ctx.camera.m_near);
    const float diameterPx = object.boundsRadius * projectionY * static_cast<float>(ctx.height) / divisor;
    if (diameterPx < 170.0f) {
        draw.startIndex = farStart;
        draw.indexCount -= farStart;
    } else {
        draw.indexCount = farStart;
    }
}

void SubmitForwardRoute(const RenderViewInputs& ctx, RenderPassOutputs& out, renderer::GeometryRoute route, bool waterfalls = false)
{
    // Forward 描画の指定の経路 (不透明か透明か) のメッシュを集め、並べ替えて提出する。
    // Deferred で描けない材質 (透明・特殊なシェーダー) は、GBuffer ではなくこの経路で、ライティングを材質のシェーダーが直接行う。
    const auto sceneOwner = ctx.renderInputs;
    const auto& input = sceneOwner ? *sceneOwner : SceneInput(ctx);
    // GPU の遮蔽判定の結果は、不透明の経路でだけ使う。
    const auto arguments = route == GeometryRoute::ForwardOpaque && ctx.gpuOcclusionEnabled
        ? ctx.Res().Blackboard(bbkey::OCCLUSION_ARGUMENTS_BUFFER) : ResourceHandle<StructuredBufferTag>{};
    auto queue = CollectForwardQueue(ctx, out, input, route, waterfalls);
    SortForwardQueue(queue, route);
    std::optional<DrawCall> bindings;
    ForwardRefractionSource refractionSource;
    const float projectionY = waterfalls ? std::abs(ctx.camera.GetProjectionMatrix().m[1][1]) : 0.0f;
    const auto viewForward = waterfalls ? ctx.camera.GetForward() : math::Vector3{};
    for (const auto& entry : queue) {
        if (!bindings) {
            bindings = ForwardPassBindings(GeometryDrawParts{ctx});
        }
        const auto constants = ObjectConstants(*entry.object);
        ctx.resources.Update(ReadPart<CommonRenderResources>(ctx).objectCB, &constants, sizeof(constants));
        auto draw = ForwardDrawWithBindings(ViewVisibility{ctx}, *entry.object, *entry.item, *bindings);
        if (route == GeometryRoute::ForwardTransparent && !waterfalls) {
            refractionSource.Bind(ctx, draw);
        }
        (void)BindMeshOcclusionArguments(ctx, out, input, entry.item - input.items.data(), arguments, draw);
        if (waterfalls) {
            SelectWaterfallLodRange(ctx, *entry.object, projectionY, viewForward, draw);
        }
        SubmitCounted(ViewCore{ctx}, out, draw);
    }
}
}

void ExecuteDeferredForwardOpaquePass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // Deferred の流れの中で、GBuffer では描けない不透明物を HDR へ Forward 描画する。ライティング後に実行され、インスタンシングの物もここで描く。
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), ctx.resources);
    SubmitForwardRoute(ctx, out, renderer::GeometryRoute::ForwardOpaque);
    ExecuteInstanceForward(GeometryDrawParts{ctx}, out);
}

void ExecuteForwardTransparency(const RenderViewInputs& ctx, RenderPassOutputs& out, bool waterfalls)
{
    // 透明な物を HDR へ描く。毎回、カメラ・ライト・影の定数を最新にしてから提出する。滝を描くときは、滝があるときだけ実行する。
    if (waterfalls && SceneInput(ctx).View().waterfallObjects.empty()) {
        return;
    }
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), ctx.resources);
    const auto frame = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    ctx.resources.Update(ReadPart<CommonRenderResources>(ctx).frameCB, &frame, sizeof(frame));
    ctx.resources.Update(ReadPart<CommonRenderResources>(ctx).lightCB, &ctx.Lighting().lightData, sizeof(renderer::LightConstantsCB));
    UpdateShadowConstants(ViewCore{ctx}, ctx.settings.shadow);
    UpdatePunctualShadowConstants(ViewCore{ctx}, ctx.settings.shadow);
    SubmitForwardRoute(ctx, out, renderer::GeometryRoute::ForwardTransparent, waterfalls);
}

void ExecuteForwardTransparentPass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 透明な物の Forward 描画パスの入口。滝以外を描く。
    ExecuteForwardTransparency(ctx, out, false);
}

void ExecuteDeferredForwardTransparentPass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // Deferred 描画での透明パスの入口。Forward と同じ処理を呼ぶ。
    ExecuteForwardTransparentPass(ctx, out);
}

} // namespace fbzz::renderer
