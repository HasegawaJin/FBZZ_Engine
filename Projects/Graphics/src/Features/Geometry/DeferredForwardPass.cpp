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
/// @param[in] core 描画の記録・資源・申告した資源を読む共通部分。
/// @param[in,out] view このビューの資源。粒子が後段で使う退避先 (particleSceneColorRT) を確保して書く。
/// @return 退避した色。ターゲットまたはコピー用シェーダーが使えない場合は無効。
ResourceHandle<TextureTag> CaptureForwardRefractionSource(const ViewCore& core, RenderViewResources& view)
{
    // 透明な物が屈折 (背後の景色を歪めて見せる効果) で背後の色を読めるように、今の HDR の内容を別のテクスチャへ複写して返す。
    // 複写先が作れない・シェーダーが無いときは、空のハンドルを返す。
    ResourceManager& resources = core.Resources();
    IRenderContext& commands = core.Commands();
    // パーティクルが後段で使用するビュー単位の退避先を再利用する。
    const auto hdrTarget = core.Res().Target(resname::HDR);
    const auto source = resources.RenderTargets().GetColorTexture(hdrTarget, 0);
    if (!source.IsValid()) {
        return {};
    }
    const auto& common = core.Owner<CommonRenderResources>();
    const auto shader = common.copyColorShader;
    if (!shader.IsValid() || !common.postprocPSO.IsValid()) {
        return {};
    }
    auto& target = view.particleSceneColorRT;
    (void)target.Ensure(resources, core.Layout().width, core.Layout().height, 1);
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
    commands.SetRenderTarget(target, resources);
    commands.Submit(copy, resources);
    commands.SetRenderTarget(hdrTarget, resources);
    return resources.RenderTargets().GetColorTexture(target, 0);
}

/// @brief 一つのビューの透明描画で、屈折元の退避を一度だけ行う。
class ForwardRefractionSource {
public:
    /// @param[in,out] view 退避先を確保する、このビューの資源。nullptr なら退避しない (屈折を使わない経路)。
    explicit ForwardRefractionSource(RenderViewResources* view) : m_view(view) {}

    /// @brief 屈折を要求した透明シェーダーに退避色を渡す。
    /// @param[in] core 描画の記録・資源・申告した資源を読む共通部分。
    /// @param[in] screenSpace GBuffer の深度が書き終わっているか (gbufferDepthReady) を持つ、画面空間の状態。
    /// @param[in,out] draw 対応材質なら POST_COLOR と利用可能なシーン深度を更新するドロー。
    void Bind(const ViewCore& core, const RenderScreenSpaceState& screenSpace, DrawCall& draw)
    {
        // 屈折を使うシェーダー (surfaceRefractionPixels という変数を持つもの) の描画コールに、複写した色と不透明物の深度を渡す。
        const auto* shader = core.Resources().Get(draw.shader);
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
            m_color = m_view ? CaptureForwardRefractionSource(core, *m_view) : ResourceHandle<TextureTag>{};
            if (screenSpace.gbufferDepthReady) {
                // GBuffer の深度だけを渡すと、Forward で描いた物を通り抜けて、その奥の物に当たる。
                const auto depthSource = screenSpace.forwardOpaqueFirst ? resname::OPAQUE_DEPTH : resname::GBUFFER;
                m_depth = core.Resources().RenderTargets().GetDepthTexture(core.Res().Target(depthSource));
            }
        }
        draw.textures[srv::POST_COLOR] = m_color;
        draw.textures[srv::DEPTH] = m_depth;
    }

private:
    RenderViewResources* m_view; ///< 退避先を持つビューの資源。屈折を使わない経路では null。
    ResourceHandle<TextureTag> m_color; ///< 遅延で退避したビューの HDR 色。寿命はビューが管理する。
    ResourceHandle<TextureTag> m_depth; ///< このビューの不透明物の深度。輪郭をまたぐ屈折や、水面の反射の当たりを判定する。
    bool m_captureAttempted = false; ///< 退避失敗時もこのパスの残りの面では取り直さない。
};

/// 描画物の可視判定。Forward の前段で既に数えた統計を二重に数えないよう、必要な場合は統計を巻き戻して判定する。
bool IsForwardObjectVisible(const ViewVisibility& visibility, RenderPassOutputs& out, renderer::GeometryRoute route, const RenderObject& object)
{
    // 遮蔽の GPU 判定が視錐台も見る物は、CPU では視錐台で落とさない。
    const bool gpuFrustum = CullsFrustumOnGpu(visibility, object);
    if (route == renderer::GeometryRoute::ForwardTransparent && (!visibility.core.Layout().isDeferred || object.skinned)) {
        CullStatsRollback rollback(out);
        return IsRenderObjectVisible(visibility, out, object, gpuFrustum);
    }
    return IsRenderObjectVisible(visibility, out, object, gpuFrustum);
}

/// Forward の描画物を集めるときの条件。経路 (不透明か透明か) と、滝だけを集めるかどうか。
struct ForwardQueueFilter {
    renderer::GeometryRoute route; ///< 集める経路。
    bool waterfalls; ///< 滝の物だけを集めるなら true。false なら滝以外を集める。
};

/// 描画物 1 つぶんを、可視判定を通ったら queue へ追加する。滝かどうか、色の描画対象か、現在のビューか、経路が合うかを確かめる。
void AppendForwardObject(const ViewVisibility& visibility, RenderPassOutputs& out, const RenderInputs& input, const ForwardQueueFilter& filter,
    const RenderObject& object, std::vector<MeshEntry>& queue)
{
    const ViewCore& core = visibility.core;
    const bool isDeferred = core.Layout().isDeferred;
    const renderer::GeometryRoute route = filter.route;
    const bool waterfalls = filter.waterfalls;
    if ((object.waterfallFarIndexStart != 0) != waterfalls || !object.colorEligible || !MatchesView(core.CullingMask(), object)) {
        return;
    }
    if (route == renderer::GeometryRoute::ForwardOpaque && object.skinned) {
        ++out.stats.totalObjects;
    }
    const auto first = input.items.begin() + object.firstItem;
    const auto last = first + object.itemCount;
    if (std::none_of(first, last, [&](const auto& item) {
        return HasColorGeometry(item) && renderer::ResolveGeometryRoute(item.material.capabilities, isDeferred) == route;
    })) {
        return;
    }
    if (isDeferred && !object.skinned) {
        ++out.stats.totalObjects;
    }
    if (!IsForwardObjectVisible(visibility, out, route, object)) {
        return;
    }
    for (auto it = first; it != last; ++it) {
        const auto& item = *it;
        if (!HasColorGeometry(item) || !item.material.valid || !item.material.shader.IsValid()
            || renderer::ResolveGeometryRoute(item.material.capabilities, isDeferred) != route) {
            continue;
        }
        queue.push_back({&object, &item, (object.sortPosition - core.GetCamera().m_position).LengthSq()});
    }
}

/// 指定の経路 (不透明か透明か) で描くメッシュ項目を集める。滝だけを描くときは、滝の物のリストだけを調べる。
std::vector<MeshEntry> CollectForwardQueue(const ViewVisibility& visibility, RenderPassOutputs& out, const RenderInputs& input, renderer::GeometryRoute route, bool waterfalls)
{
    std::vector<MeshEntry> queue;
    const auto objects = input.Objects();
    const ForwardQueueFilter filter{route, waterfalls};
    if (waterfalls) {
        for (const auto index : input.View().waterfallObjects) {
            if (index < objects.size()) {
                AppendForwardObject(visibility, out, input, filter, objects[index], queue);
            }
        }
        return queue;
    }
    for (const auto& object : objects) {
        AppendForwardObject(visibility, out, input, filter, object, queue);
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

/// @brief 描画物が画面に写る大きさを測るための、このビューの値。描画物ごとに行列を作り直さない。
class ScreenSizeView {
public:
    /// @param[in] core カメラと、描く解像度を読むビュー。
    explicit ScreenSizeView(const ViewCore& core)
        : m_camera(core.GetCamera()), m_forward(m_camera.GetForward()),
          m_scale(std::abs(m_camera.GetProjectionMatrix().m[1][1]) * static_cast<float>(core.Layout().height))
    {
    }

    /// @return 境界球の画面での直径 (px)。球がカメラに掛かるときは、近い面の所にあるとみなした大きな値。
    float DiameterPx(const RenderObject& object) const
    {
        if (IsOrthographicProjection(m_camera.m_projection)) {
            return object.boundsRadius * m_scale;
        }
        const float frontDepth = math::Vector3::Dot(object.boundsCenter - m_camera.m_position, m_forward) - object.boundsRadius;
        return object.boundsRadius * m_scale / (std::max)(frontDepth, m_camera.m_near);
    }

private:
    const Camera& m_camera; ///< 描くカメラ。
    math::Vector3 m_forward; ///< カメラの向き。
    float m_scale; ///< 奥行き 1 の所にある半径を、画面での直径 (px) へ直す倍率。
};

/// 滝は、遠くから見る用の粗い形と、近くで見る用の細かい形が、インデックスバッファの途中で分かれている。
/// 画面上の直径が約 170 ピクセルより小さければ遠景用だけ、大きければ近景用だけを描くように、描画範囲を狭める。
void SelectWaterfallLodRange(const ScreenSizeView& screen, const RenderObject& object, DrawCall& draw)
{
    const auto farStart = object.waterfallFarIndexStart;
    if (farStart >= draw.indexCount) {
        return;
    }
    if (screen.DiameterPx(object) < 170.0f) {
        draw.startIndex = farStart;
        draw.indexCount -= farStart;
    } else {
        draw.indexCount = farStart;
    }
}

/// @brief 色より先に、深度だけを描く描画物か。
/// @param[in] visibility 表示モードを読む、このビューの可視性の束。
/// @param[in] screen 画面での大きさを測るこのビューの値。
/// @param[in] entry 調べる描画項目。
/// @note Forward の不透明物は、1 つのメッシュの中でも面が何枚も重なる。深度が先にあれば、奥の面は照明を計算する前に落ちる。
/// @note 画素を捨てる材質の深度を先に書くと、穴の奥にある物まで消える。画素を捨てないと宣言したシェーダー (opaque_v1) だけを選ぶ。
/// @see Docs/design/graphics-library.md §5.4
bool DrawsDepthFirst(const ViewVisibility& visibility, const ScreenSizeView& screen, const MeshEntry& entry)
{
    // 提出 1 回の費用に見合うだけの画素を覆う大きさ。
    constexpr float MIN_DIAMETER_PX = 160.0f;
    // 三角形 1 枚が受け持つ画素の数 (直径の 2 乗で数える)。形が細かすぎると、頂点を 2 回処理する費用のほうが大きい。
    constexpr float MIN_PIXELS_PER_TRIANGLE = 2.5f;

    const RenderMaterial& material = entry.item->material;
    if (visibility.plan.IsWireframe() || !material.shaderCapabilities.HasOpaqueOutput() || entry.object->lodDither != 0.0f) {
        return false;
    }
    const float diameter = screen.DiameterPx(*entry.object);
    const float triangles = static_cast<float>(entry.item->Geometry().indexCount) / 3.0f;
    return diameter >= MIN_DIAMETER_PX && diameter * diameter >= MIN_PIXELS_PER_TRIANGLE * triangles;
}

/// @brief Forward 描画の経路 (不透明か透明か) と、滝だけを描くかどうか。
struct ForwardRouteRequest {
    renderer::GeometryRoute route; ///< 描く経路。
    bool waterfalls = false; ///< true なら滝だけを描く。
};

void SubmitForwardRoute(const GeometryDrawParts& parts, RenderPassOutputs& out, const ForwardRouteRequest& request,
    ForwardRefractionSource& refractionSource)
{
    // Forward 描画の指定の経路 (不透明か透明か) のメッシュを集め、並べ替えて提出する。
    // Deferred で描けない材質 (透明・特殊なシェーダー) は、GBuffer ではなくこの経路で、ライティングを材質のシェーダーが直接行う。
    const ViewVisibility& visibility = parts.visibility;
    const ViewCore& core = visibility.core;
    const GeometryRoute route = request.route;
    const bool waterfalls = request.waterfalls;
    const auto sceneOwner = core.PassInputs().renderInputs;
    const auto& input = sceneOwner ? *sceneOwner : SceneInput(core.PassInputs());
    // GPU の遮蔽判定の結果は、不透明の経路でだけ使う。
    const auto arguments = route == GeometryRoute::ForwardOpaque && visibility.occlusion.gpuOcclusionEnabled
        ? core.Res().Blackboard(bbkey::OCCLUSION_ARGUMENTS_BUFFER) : ResourceHandle<StructuredBufferTag>{};
    auto queue = CollectForwardQueue(visibility, out, input, route, waterfalls);
    SortForwardQueue(queue, route);
    std::optional<DrawCall> bindings;
    const ScreenSizeView screen{core};
    const auto objectCB = core.Owner<CommonRenderResources>().objectCB;
    const auto submit = [&](const MeshEntry& entry, bool depthOnly) {
        if (!bindings) {
            bindings = ForwardPassBindings(parts);
        }
        const auto constants = ObjectConstants(*entry.object);
        core.Resources().Update(objectCB, &constants, sizeof(constants));
        auto draw = ForwardDrawWithBindings(visibility, *entry.object, *entry.item, *bindings);
        if (depthOnly) {
            // 頂点シェーダーと、それが読む定数・テクスチャ・骨は色の描画と同じにして、同じ形を同じ位置に描く。
            const auto& material = entry.item->material;
            draw.pipelineState = GetOrCreateDepthPrepassPSO(core.Resources(), material.doubleSided,
                material.depthBias, material.depthBiasSlope);
        }
        if (route == GeometryRoute::ForwardTransparent && !waterfalls) {
            refractionSource.Bind(core, parts.screenSpace, draw);
        }
        (void)BindMeshOcclusionArguments(visibility, out, input, entry.item - input.items.data(), arguments, draw);
        if (waterfalls) {
            SelectWaterfallLodRange(screen, *entry.object, draw);
        }
        SubmitCounted(core, out, draw);
    };

    // 選んだ物の深度を、どの物の色よりも先に描く。描く順は物ごとの距離で決めるので、車体とタイヤのように入り組んだ物は、
    // 後に描く物が先に描く物の手前へ出る所がある。
    if (route == GeometryRoute::ForwardOpaque) {
        for (const auto& entry : queue) {
            if (DrawsDepthFirst(visibility, screen, entry)) {
                submit(entry, true);
            }
        }
    }
    for (const auto& entry : queue) {
        submit(entry, false);
    }
}
}

void RecordDeferredForwardOpaque(const GeometryDrawParts& parts, RenderPassOutputs& out)
{
    // Deferred の流れの中で、GBuffer では描けない不透明物を HDR へ Forward 描画する。インスタンシングの物もここで描く。
    const ViewCore& core = parts.visibility.core;
    core.Commands().SetRenderTarget(core.Res().Target(resname::HDR), core.Resources());

    // 画面空間の AO と接触影は、これから描く物が入っていない深度から作られる。掛けると、奥の物の影と輪郭が表面に写る。
    // 材質のシェーダーは b8 の強さが正なら必ず読むので、遮蔽なし (白) を渡して効果だけを消す。
    RenderScreenSpaceState unoccluded = parts.screenSpace;
    unoccluded.screenAoTexture = core.Resources().Textures().GetWhite();
    unoccluded.screenContactShadowTexture = unoccluded.screenAoTexture;
    const GeometryDrawParts opaqueParts{core, parts.view, parts.environment, parts.access, unoccluded};

    ForwardRefractionSource noRefraction{nullptr};
    SubmitForwardRoute(opaqueParts, out, {renderer::GeometryRoute::ForwardOpaque, false}, noRefraction);
    ExecuteInstanceForward(opaqueParts, out);
}

void RecordForwardTransparency(const ForwardTransparentInputs& in, RenderPassOutputs& out, bool waterfalls)
{
    // 透明な物を HDR へ描く。毎回、カメラ・ライト・影の定数を最新にしてから提出する。滝を描くときは、滝があるときだけ実行する。
    const GeometryDrawParts parts{in.core, in.view, in.environment, in.access, in.screenSpace};
    const ViewCore& core = in.core;
    if (waterfalls && SceneInput(core.PassInputs()).View().waterfallObjects.empty()) {
        return;
    }
    ResourceManager& resources = core.Resources();
    const auto& common = core.Owner<CommonRenderResources>();
    core.Commands().SetRenderTarget(core.Res().Target(resname::HDR), resources);
    const auto frame = MakeCameraFrameCB(core.GetCamera(), core.Layout().taaJitterNdcX, core.Layout().taaJitterNdcY);
    resources.Update(common.frameCB, &frame, sizeof(frame));
    resources.Update(common.lightCB, &core.PassInputs().Lighting().lightData, sizeof(renderer::LightConstantsCB));
    UpdateShadowConstants(core, in.shadow);
    UpdatePunctualShadowConstants(core, in.shadow);
    ForwardRefractionSource refractionSource{&in.view};
    SubmitForwardRoute(parts, out, {renderer::GeometryRoute::ForwardTransparent, waterfalls}, refractionSource);
}

} // namespace fbzz::renderer
