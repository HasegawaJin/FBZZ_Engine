/// @file    ForwardPasses.cpp
/// @brief   抽出済み RenderInputs の不透明・透明メッシュを前方描画する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "RenderScenePassHelpers.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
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
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/Lighting/LightAtlasReads.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterOpticsReads.hpp>

namespace fbzz::renderer {
namespace {
/// @brief 描画待ちのメッシュ 1 項目の記録。描画順の整列に使う。
struct Entry {
    const renderer::RenderObject* object;  ///< 描画するオブジェクト。
    const renderer::RenderMeshItem* item;  ///< 描画するメッシュ項目。
    float distanceSquared;  ///< カメラからの距離の 2 乗。描画順の整列に使う。
};
/// @brief 詳細計測の段階ごとの累計時間 [ms]。
struct ForwardTimings {
    double cullingMs = 0; ///< 可視判定にかかった時間。
    double objectUploadMs = 0; ///< オブジェクト定数の書き込みにかかった時間。
    double drawPreparationMs = 0; ///< 描画コールの組み立てにかかった時間。
    double submitCallMs = 0; ///< 提出にかかった時間。
};

/// @brief 不透明メッシュの描画待ち一覧 (静的とスキンド)。
struct ForwardLists {
    std::vector<Entry> staticOpaque; ///< 静的なメッシュ。
    std::vector<Entry> skinnedOpaque; ///< スキンド (骨で変形する) メッシュ。
};

/// @brief 1 つの時刻から現在までの経過時間 [ms]。
double ElapsedMs(std::chrono::steady_clock::time_point begin)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
}

/// @brief 見えるオブジェクトの不透明なメッシュ項目を、静的かスキンドの一覧へ入れる。
void GatherObjectItems(const RenderInputs& input, const RenderObject& object, float distance, ForwardLists& lists)
{
    for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
        const auto& item = input.items[i];
        if (!HasColorGeometry(item)) {
            continue;
        }
        // 透明な材質はここでは描かず (別の透明パスで描く)、不透明だけを一覧へ入れる。
        if (renderer::ResolveGeometryRoute(item.material.capabilities, false)
            == renderer::GeometryRoute::ForwardTransparent) {
            continue;
        }
        (object.skinned ? lists.skinnedOpaque : lists.staticOpaque).push_back({&object, &item, distance});
    }
}

/// @brief 描くメッシュ項目を集める。見えない物体は除く。DETAILED なら可視判定の時間を測る。
template<bool DETAILED>
void GatherForwardOpaque(const ViewVisibility& visibility, RenderPassOutputs& out, const RenderInputs& input, ForwardLists& lists, ForwardTimings& timings)
{
    const ViewCore& core = visibility.core;
    // 同じ距離のときの順序が以前と変わらないよう、静的な物を先に、スキンドを後に集める。
    for (bool skinned : { false, true }) {
        for (const auto& object : input.Objects()) {
            if (object.skinned != skinned || !object.colorEligible || !MatchesView(core.CullingMask(), object)) {
                continue;
            }
            if (!skinned && !HasColorGeometry(input.items[object.firstItem])) {
                continue;
            }
            ++out.stats.totalObjects;
            std::chrono::steady_clock::time_point visibilityBegin;
            if constexpr (DETAILED) {
                visibilityBegin = std::chrono::steady_clock::now();
            }
            // 物体が見えるか (視錐台・距離・遮蔽による判定) を調べる。遮蔽の GPU 判定が視錐台も見る物は、CPU では視錐台で落とさない。
            const bool visible = IsRenderObjectVisible(visibility, out, object, CullsFrustumOnGpu(visibility, object));
            if constexpr (DETAILED) {
                timings.cullingMs += ElapsedMs(visibilityBegin);
            }
            if (visible) {
                GatherObjectItems(input, object, (object.sortPosition - core.GetCamera().m_position).LengthSq(), lists);
            }
        }
    }
}

/// @brief 一覧を提出するときの共通の入力。
struct ForwardSubmitScope {
    const GeometryDrawParts& parts; ///< 描画先・設定・環境・資源を読む部品の束。
    RenderPassOutputs& out; ///< 統計と提出数の書き込み先。
    const RenderInputs& input; ///< 描画データ。
    ResourceHandle<StructuredBufferTag> arguments; ///< GPU 遮蔽の描画引数。無効なら使わない。
    std::optional<DrawCall> bindings; ///< 全メッシュ共通の結び付け。最初の 1 回だけ作る。
    ForwardTimings timings; ///< 詳細計測の累計。
};

/// @brief メッシュ項目 1 つを描く。オブジェクト定数を書き込み、描画コールを組み立て、GPU 遮蔽の結果があれば結び付けて提出する。
template<bool DETAILED>
void SubmitForwardEntry(ForwardSubmitScope& scope, const Entry& entry)
{
    const ViewVisibility& visibility = scope.parts.visibility;
    const ViewCore& core = visibility.core;
    auto& out = scope.out;
    if (!entry.item->material.valid || !entry.item->material.shader.IsValid()) {
        return;
    }
    if (!scope.bindings) {
        scope.bindings = ForwardPassBindings(scope.parts);
    }
    std::chrono::steady_clock::time_point begin;
    if constexpr (DETAILED) {
        begin = std::chrono::steady_clock::now();
    }
    const auto constants = ObjectConstants(*entry.object);
    core.Resources().Update(core.Owner<CommonRenderResources>().objectCB, &constants, sizeof(constants));
    std::chrono::steady_clock::time_point uploaded;
    if constexpr (DETAILED) {
        uploaded = std::chrono::steady_clock::now();
    }
    auto draw = ForwardDrawWithBindings(visibility, *entry.object, *entry.item, *scope.bindings);
    (void)BindMeshOcclusionArguments(visibility, out, scope.input, entry.item - scope.input.items.data(), scope.arguments, draw);
    std::chrono::steady_clock::time_point prepared;
    if constexpr (DETAILED) {
        prepared = std::chrono::steady_clock::now();
    }
    SubmitCounted(core, out, draw);
    if constexpr (DETAILED) {
        const auto submitted = std::chrono::steady_clock::now();
        scope.timings.objectUploadMs += std::chrono::duration<double, std::milli>(uploaded - begin).count();
        scope.timings.drawPreparationMs += std::chrono::duration<double, std::milli>(prepared - uploaded).count();
        scope.timings.submitCallMs += std::chrono::duration<double, std::milli>(submitted - prepared).count();
    }
}

/// @brief 一覧の順に提出する。
template<bool DETAILED>
void SubmitForwardEntries(ForwardSubmitScope& scope, const std::vector<Entry>& entries)
{
    for (const auto& entry : entries) {
        SubmitForwardEntry<DETAILED>(scope, entry);
    }
}

}

void ForwardOpaquePass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // Forward 描画 (材質のシェーダーが、ライティングまで 1 回で計算して色を描く方式) の不透明パス。HDR バッファへ直接、不透明な物を描く。
    // 見えるメッシュを集めて、描画キューと距離で並べ、順に提出する。Forward 方式のフレームでは、描画の中心となるパス。
    // 資源の読み込み中にコールバックが renderInputs を差し替えることがある。この関数で作る一覧が壊れないよう、描画データの持ち主を手元で握っておく。
    const GeometryDrawParts parts{in.core, in.view, in.environment, in.access, in.screenSpace};
    const ViewVisibility& visibility = parts.visibility;
    const ViewCore& core = in.core;
    ResourceManager& resources = core.Resources();
    const auto& common = core.Owner<CommonRenderResources>();
    const auto sceneOwner = core.PassInputs().renderInputs;
    const auto& input = sceneOwner ? *sceneOwner : SceneInput(core.PassInputs());
    const auto arguments = visibility.occlusion.gpuOcclusionEnabled
        ? core.Res().Blackboard(bbkey::OCCLUSION_ARGUMENTS_BUFFER) : ResourceHandle<StructuredBufferTag>{};
    // 描き込み先を HDR バッファにして、カメラの設定どおりに消去する。続いて、カメラ・ライト・影の定数を GPU へ書き込む。
    core.Commands().SetRenderTarget(core.Res().Target(resname::HDR), resources);
    ClearForCamera(core.Commands(), core.GetCamera());
    const auto frame = MakeCameraFrameCB(core.GetCamera(), core.Layout().taaJitterNdcX, core.Layout().taaJitterNdcY);
    resources.Update(common.frameCB, &frame, sizeof(frame));
    resources.Update(common.lightCB, &core.PassInputs().Lighting().lightData, sizeof(renderer::LightConstantsCB));
    UpdateShadowConstants(core, in.shadow);
    UpdatePunctualShadowConstants(core, in.shadow);
    // 静的なメッシュとスキンド (骨で変形する) メッシュを、別々の一覧に集める。
    ForwardLists lists;
    ForwardSubmitScope scope{parts, out, input, arguments, std::nullopt, {}};
    // 詳細な計測が要求されているときだけ、段階ごとの時間も測る。DETAILED というテンプレート引数で、計測しないときは時計を呼ぶコードが丸ごと無くなる。
    const bool detailed = profiler::Profiler::IsEnabled()
        && profiler::Profiler::GetRequestedCaptureFilter().scope == "ForwardOpaque";
    const auto gatherProfile = profiler::Profiler::BeginScope({"ForwardOpaque::Gather", "Rendering"});
    if (detailed) {
        GatherForwardOpaque<true>(visibility, out, input, lists, scope.timings);
    }
    else {
        GatherForwardOpaque<false>(visibility, out, input, lists, scope.timings);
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
        std::sort(lists.staticOpaque.begin(), lists.staticOpaque.end(), frontToBack);
        std::sort(lists.skinnedOpaque.begin(), lists.skinnedOpaque.end(), frontToBack);
    }
    // 静的な物を先に、スキンドな物を後に提出する。
    if (detailed) {
        SubmitForwardEntries<true>(scope, lists.staticOpaque);
        SubmitForwardEntries<true>(scope, lists.skinnedOpaque);
    }
    else {
        SubmitForwardEntries<false>(scope, lists.staticOpaque);
        SubmitForwardEntries<false>(scope, lists.skinnedOpaque);
    }
    // 最後に、インスタンシングで描く物と、繊維 (風で揺れる細い物) を描く。Hi-Z (遮蔽判定用の深度の階層) があれば、隠れたインスタンスを省くために渡す。
    const auto hierarchy = ReadViewGpuHiZ(visibility);
    if (hierarchy.depths.IsValid()) {
        ExecuteInstanceForward(parts, out, hierarchy);
    }
    else {
        ExecuteInstanceForward(parts, out);
    }
    ExecuteFiberPass(parts, out);
    if (detailed) {
        // これらの合計値は、診断用の集計。段階の時間は重なり合っており (可視判定は収集の中に含まれる)、描画ごとの時計の呼び出しが、この実行の時間に影響する。
        profiler::Profiler::PushSample({"ForwardOpaque::CullingAggregate", "Rendering"}, scope.timings.cullingMs);
        profiler::Profiler::PushSample({"ForwardOpaque::ObjectUploadAggregate", "Rendering"}, scope.timings.objectUploadMs);
        profiler::Profiler::PushSample({"ForwardOpaque::DrawPreparationAggregate", "Rendering"}, scope.timings.drawPreparationMs);
        profiler::Profiler::PushSample({"ForwardOpaque::SubmitCallAggregate", "Rendering"}, scope.timings.submitCallMs);
    }
}

void ForwardOpaquePass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // 影・ライトクッキーを読み、HDR へ書くことを宣言する。GPU 遮蔽を使うときは Hi-Z と間接引数も読む。
    DeclareLightAtlasReads(builder);
    builder.Write(resname::HDR);
    if (plan.gpuOcclusion.gpuOcclusionEnabled) {
        builder.Read(OCCLUSION_HIZ, PassBuilder::Purpose::SHADER_READ).Read(OCCLUSION_DRAW_ARGUMENTS)
               .ReadBlackboardIfWritten(bbkey::OCCLUSION_HIZ_BUFFER).ReadBlackboardIfWritten(bbkey::OCCLUSION_ARGUMENTS_BUFFER);
        bbkey::DeclareOcclusionWorkspaceUse(builder);
    }
    // GBuffer プリパスが走ったフレームだけ画面空間の遮蔽が存在する。
    // 走っていないのに申告すると、誰も書かない名前を読むことになり Plan が落ちる。
    if (plan.screenSpace.gbufferDepthReady) {
        DeclareScreenSpaceOcclusionReads(builder, plan.screenSpace, plan.contactShadow);
    }
    if (plan.water.waterMediumPlanned) {
        DeclareWaterMediumRead(builder);
    }
}

FBZZ_DEFINE_PASS_WITH(ForwardOpaquePass, FBZZ_GRAPHICS_API);
}
