/// @file    ForwardPasses.cpp
/// @brief   抽出済み RenderInputs の不透明・透明メッシュを前方描画する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "RenderScenePassHelpers.hpp"
#include "GeometryPipelineRequests.hpp"
#include <Graphics/Frame/Passes/Blackboard/OcclusionBlackboardKeys.hpp>
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/CameraClear.hpp>
#include <Graphics/Features/Geometry/ForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/Features/Geometry/ScreenSpaceOcclusionReads.hpp>
#include <algorithm>
#include <vector>
#include <optional>
#include <chrono>
#include <Core/Profiler/ProfileScope.hpp>

namespace fbzz::renderer {
namespace {
/// @brief 描画待ちのメッシュ 1 項目の記録。描画順の整列に使う。
struct Entry {
    const renderer::RenderObject* object;  ///< 描画するオブジェクト。
    const renderer::RenderMeshItem* item;  ///< 描画するメッシュ項目。
    float distanceSquared;  ///< カメラからの距離の 2 乗。描画順の整列に使う。
};
}

void ExecuteForwardPasses(RenderPassContext& ctx)
{
    // Forward 描画 (材質のシェーダーが、ライティングまで 1 回で計算して色を描く方式) の不透明パス。HDR バッファへ直接、不透明な物を描く。
    // 見えるメッシュを集めて、描画キューと距離で並べ、順に提出する。Forward 方式のフレームでは、描画の中心となるパス。
    // 資源の読み込み中にコールバックが ctx.renderInputs を差し替えることがある。この関数で作る一覧が壊れないよう、描画データの持ち主を手元で握っておく。
    const auto sceneOwner = ctx.renderInputs;
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    const auto& input = sceneOwner ? *sceneOwner : SceneInput(ctx);
    const auto arguments = ctx.gpuOcclusionEnabled
        ? ctx.Res().StructuredBuffer(OCCLUSION_DRAW_ARGUMENTS) : ResourceHandle<StructuredBufferTag>{};
    // 描き込み先を HDR バッファにして、カメラの設定どおりに消去する。続いて、カメラ・ライト・影の定数を GPU へ書き込む。
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    ClearForCamera(ctx.commands, ctx.camera);
    const auto frame = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    resources.Update(h.frameCB, &frame, sizeof(frame));
    resources.Update(h.lightCB, &ctx.Lighting().lightData, sizeof(renderer::LightConstantsCB));
    UpdateShadowConstants(ctx);
    UpdatePunctualShadowConstants(ctx);
    // 静的なメッシュとスキンド (骨で変形する) メッシュを、別々の一覧に集める。
    std::vector<Entry> staticOpaque, skinnedOpaque;
    // 詳細な計測が要求されているときだけ、段階ごとの時間も測る。DETAILED というテンプレート引数で、計測しないときは時計を呼ぶコードが丸ごと無くなる。
    const bool detailed = profiler::Profiler::IsEnabled()
        && profiler::Profiler::GetRequestedCaptureFilter().scope == "ForwardOpaque";
    double cullingMs = 0, objectUploadMs = 0, drawPreparationMs = 0, submitCallMs = 0;
    // 描くメッシュ項目を集める処理。見えない物体は除く。
    const auto gather = [&]<bool DETAILED>() {
        // 同じ距離のときの順序が以前と変わらないよう、静的な物を先に、スキンドを後に集める。
        for (bool skinned : { false, true }) {
            for (const auto& object : input.Objects()) {
                if (object.skinned != skinned || !object.colorEligible || !MatchesView(ctx, object)) {
                    continue;
                }
                if (!skinned && !HasColorGeometry(input.items[object.firstItem])) {
                    continue;
                }
                ++ctx.statsTotalObjects;
                std::chrono::steady_clock::time_point visibilityBegin;
                if constexpr (DETAILED) {
                    visibilityBegin = std::chrono::steady_clock::now();
                }
                // 物体が見えるか (視錐台・距離・遮蔽による判定) を調べる。
                const bool visible = IsRenderObjectVisible(ctx, object);
                if constexpr (DETAILED) {
                    cullingMs += std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - visibilityBegin).count();
                }
                if (!visible) {
                    continue;
                }
                const float distance = (object.sortPosition - ctx.camera.m_position).LengthSq();
                for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
                    const auto& item = input.items[i];
                    if (!HasColorGeometry(item)) {
                        continue;
                    }
                    Entry entry{ &object, &item, distance };
                    // 透明な材質はここでは描かず (別の透明パスで描く)、不透明だけを一覧へ入れる。
                    if (renderer::ResolveGeometryRoute(item.material.capabilities, false)
                        == renderer::GeometryRoute::ForwardTransparent) {
                        continue;
                    }
                    else if (skinned) {
                        skinnedOpaque.push_back(entry);
                    }
                    else {
                        staticOpaque.push_back(entry);
                    }
                }
            }
        }
    };
    const auto gatherProfile = profiler::Profiler::BeginScope({"ForwardOpaque::Gather", "Rendering"});
    if (detailed) {
        gather.template operator()<true>();
    }
    else {
        gather.template operator()<false>();
    }
    profiler::Profiler::EndScope(gatherProfile);
    // 描画キューの番号順に並べ、同じ番号の中では手前 (カメラに近い) から奥へ並べる。手前を先に描くと、奥の画素が深度テストで省かれ、塗りつぶしの無駄が減る。
    const auto frontToBack = [](const Entry& a, const Entry& b) {
        if (a.item->material.renderQueue != b.item->material.renderQueue) {
            return a.item->material.renderQueue < b.item->material.renderQueue;
        }
        return a.distanceSquared < b.distanceSquared;
    };
    {
        FBZZ_PROFILE_SCOPE("ForwardOpaque::SortOpaque");
        std::sort(staticOpaque.begin(), staticOpaque.end(), frontToBack);
        std::sort(skinnedOpaque.begin(), skinnedOpaque.end(), frontToBack);
    }
    // 全メッシュで共通の結び付け (ライト・影・IBL など) を、最初の 1 回だけ作り、以後の描画コールで使い回す。
    std::optional<DrawCall> bindings;
    // メッシュ項目 1 つを描く。オブジェクト定数を書き込み、描画コールを組み立て、GPU 遮蔽の結果があれば結び付けて提出する。
    auto submit = [&]<bool DETAILED>(const Entry& entry) {
        if (!entry.item->material.valid || !entry.item->material.shader.IsValid()) {
            return;
        }
        if (!bindings) {
            bindings = ForwardPassBindings(ctx);
        }
        if constexpr (DETAILED) {
            const auto begin = std::chrono::steady_clock::now();
            const auto constants = ObjectConstants(*entry.object);
            resources.Update(h.objectCB, &constants, sizeof(constants));
            const auto uploaded = std::chrono::steady_clock::now();
            auto draw = ForwardDrawWithBindings(ctx, *entry.object, *entry.item, *bindings);
            (void)BindMeshOcclusionArguments(ctx, input, entry.item - input.items.data(), arguments, draw);
            const auto prepared = std::chrono::steady_clock::now();
            SubmitCounted(ctx, draw);
            const auto submitted = std::chrono::steady_clock::now();
            objectUploadMs += std::chrono::duration<double, std::milli>(uploaded - begin).count();
            drawPreparationMs += std::chrono::duration<double, std::milli>(prepared - uploaded).count();
            submitCallMs += std::chrono::duration<double, std::milli>(submitted - prepared).count();
        } else {
            const auto constants = ObjectConstants(*entry.object);
            resources.Update(h.objectCB, &constants, sizeof(constants));
            auto draw = ForwardDrawWithBindings(ctx, *entry.object, *entry.item, *bindings);
            (void)BindMeshOcclusionArguments(ctx, input, entry.item - input.items.data(), arguments, draw);
            SubmitCounted(ctx, draw);
        }
    };
    // 静的な物を先に、スキンドな物を後に提出する。
    for (const auto& entry : staticOpaque) {
        if (!entry.item->material.valid || !entry.item->material.shader.IsValid()) {
            continue;
        }
        if (detailed) {
            submit.template operator()<true>(entry);
        }
        else {
            submit.template operator()<false>(entry);
        }
    }
    for (const auto& entry : skinnedOpaque) {
        if (detailed) {
            submit.template operator()<true>(entry);
        }
        else {
            submit.template operator()<false>(entry);
        }
    }
    // 最後に、インスタンシングで描く物と、繊維 (風で揺れる細い物) を描く。Hi-Z (遮蔽判定用の深度の階層) があれば、隠れたインスタンスを省くために渡す。
    const auto hierarchy = ReadViewGpuHiZ(ctx);
    if (hierarchy.depths.IsValid()) {
        ExecuteInstanceForward(ctx, hierarchy);
    }
    else {
        ExecuteInstanceForward(ctx);
    }
    ExecuteFiberPass(ctx);
    if (detailed) {
        // これらの合計値は、診断用の集計。段階の時間は重なり合っており (可視判定は収集の中に含まれる)、描画ごとの時計の呼び出しが、この実行の時間に影響する。
        profiler::Profiler::PushSample({"ForwardOpaque::CullingAggregate", "Rendering"}, cullingMs);
        profiler::Profiler::PushSample({"ForwardOpaque::ObjectUploadAggregate", "Rendering"}, objectUploadMs);
        profiler::Profiler::PushSample({"ForwardOpaque::DrawPreparationAggregate", "Rendering"}, drawPreparationMs);
        profiler::Profiler::PushSample({"ForwardOpaque::SubmitCallAggregate", "Rendering"}, submitCallMs);
    }
}

void ForwardOpaquePass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    // 影・ライトクッキーを読み、HDR へ書くことを宣言する。GPU 遮蔽を使うときは Hi-Z と間接引数も読む。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS).Write(resname::HDR);
    if (ctx.gpuOcclusionEnabled) {
        builder.Read(OCCLUSION_HIZ, PassBuilder::Purpose::SHADER_READ).Read(OCCLUSION_DRAW_ARGUMENTS);
        bbkey::DeclareOcclusionWorkspaceUse(builder);
    }
    // GBuffer プリパスが走ったフレームだけ画面空間の遮蔽が存在する。
    // 走っていないのに申告すると、誰も書かない名前を読むことになり Plan が落ちる。
    if (ctx.gbufferDepthReady) {
        DeclareScreenSpaceOcclusionReads(builder, ctx);
    }
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

void ForwardOpaquePass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    // 不透明メッシュ・インスタンシング・繊維の描画で使う PSO を要求する。
    RequestForwardOpaquePipelines(sink, ctx);
    RequestInstanceForwardPipelines(sink, ctx);
    RequestFiberColorPipelines(sink, ctx);
}

void ForwardOpaquePass::Execute(PassResources&, RenderPassContext& ctx)
{
    // Forward の不透明描画を実行する。
    ExecuteForwardPasses(ctx);
}
}
