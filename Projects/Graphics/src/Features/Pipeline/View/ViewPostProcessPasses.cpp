/// @file    ViewPostProcessPasses.cpp
/// @brief   ビューのカスタム効果 (HDR・LDR) とポストプロセスの連なりを、描画パスとして登録する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include "ViewPipelineInternal.hpp"
#include <Graphics/Frame/Capture/RenderPassCapture.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Features/Pipeline/Geometry/GeometryPipeline.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Features/Geometry/Effects/DecalDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/Effects/DecalPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleOverdrawPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleReactivePass.hpp>
#include <Graphics/Features/Geometry/ObjectMaskPass.hpp>
#include <Graphics/Features/Geometry/VelocityPass.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterMediumResources.hpp>
#include <Graphics/Features/Geometry/Effects/MeshTrailRenderPass.hpp>
#include <Graphics/Features/Geometry/Effects/TrailRenderPass.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/RenderPassInjectionPoint.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Logger/Logger.hpp>
#include "../../PostProcess/PostProcessGraphPasses.hpp"
#include "../../../RHI/Resources/Buffers/BufferStateReadScope.hpp"
#include "TaaDepthWitness.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string_view>
#include <utility>
namespace fbzz::renderer::view_pipeline_detail {

namespace {

/// @brief カスタム効果 1 つぶんのパスの、名前・入出力・追加で読む資源の指定。
struct CustomColorPassSpec {
    std::string_view name; ///< パス名。
    std::string_view input; ///< 読む色の資源名。
    std::string_view output; ///< 書く色の資源名。
    bool readsObjectMask = false; ///< 物体マスクを読むか。
    bool readsVelocity = false; ///< 速度の更新済み印を読むか。
    bool chainsPostProcessInput = false; ///< LDR の鎖 (後段の入力) に繋ぐか。
    bool usesScratch = false; ///< 中間の作業用ターゲット (CustomPostProcess0/1) を使う可能性があるか。HDR の効果は置き換えや縮小の指定で使う。
    bool readsSceneDepth = false; ///< LDR 効果が HDR 描画先の深度を参照するか。
};

template<typename Execute>
void AddCustomColorPass(RenderPipeline& pipeline, const CustomColorPassSpec& spec, Execute&& execute)
{
    const auto [name, input, output, readsObjectMask, readsVelocity, chainsPostProcessInput, usesScratch, readsSceneDepth] = spec;
    // カスタム効果 1 つぶんのパス (生のパス) を、読む資源と書く資源を指定して登録する。
    // 物体マスクや速度を読む効果は、それらの生成が済んだあとに実行されるよう、読む資源として申告する。
    using Usage = RenderResourceUsage;
    std::vector<RenderResourceAccess> accesses;
    accesses.reserve(7u);
    accesses.push_back({std::string(input), Usage::Read});
    if (readsSceneDepth) {
        accesses.push_back({std::string(resname::HDR), Usage::Read});
    }
    if (readsObjectMask) {
        accesses.push_back({std::string(resname::OBJECT_MASK), Usage::Read});
    }
    if (readsVelocity) {
        // 速度の生成より後に走る段だけが、更新済みかどうかを読める。
        accesses.push_back({BlackboardResourceName(bbkey::VELOCITY_WRITTEN.name), Usage::Read,
            RenderResourceAccessPurpose::OPTIONAL_READ});
    }
    if (chainsPostProcessInput) {
        // LDR の効果は、直前の結果を読んで、自分の結果を後段へ公開する。登録順に並ぶので、LDR の鎖と同じ順序になる。
        accesses.push_back({BlackboardResourceName(bbkey::POST_PROCESS_INPUT.name), Usage::ReadWrite});
        accesses.push_back({BlackboardResourceName(bbkey::FXAA_INPUT.name), Usage::Write});
    }
    if (usesScratch) {
        // 作業用ターゲットは一時資源。使うと申告しないと、効果の途中でメモリを他へ譲ってしまう。
        for (const auto scratch : resname::CUSTOM_POST_TARGETS) {
            accesses.push_back({std::string(scratch), Usage::Write});
        }
    }
    accesses.push_back({std::string(output), Usage::Write});
    pipeline.AddRawPass(name, std::move(accesses), std::forward<Execute>(execute));
}

} // namespace

void AddCustomHdrPasses(RenderPipeline& pipeline, const RenderViewInputs& context, std::string_view prefix,
    const std::vector<uint32_t>& indices)
{
    // HDR (トーンマップ前) のカスタム効果を、設定の順にパスとして登録する。物体マスクを使う効果は、マスクの生成の後に実行される。
    // オブジェクトマスクを使う段は、マスクの生成が終わってから HDR の効果を描く。
    for (size_t position = 0; position < indices.size(); ++position) {
        const auto name = std::string(prefix) + std::to_string(position);
        AddCustomColorPass(pipeline, {name, resname::HDR, resname::HDR, context.objectMaskEnabled, false, false, true},
            [&context, effectIndex = indices[position]] { ExecuteCustomHdrPass(context, effectIndex); });
    }
}

namespace {

struct CustomLdrEffect {
    std::string name; ///< 無効にした効果があっても変わらないパス上書き用の名前。
    uint32_t index; ///< ビューのカスタム効果リストと描画入力に共通する添字。
};

std::vector<CustomLdrEffect> CollectCustomLdrEffects(const RenderViewInputs& context, const std::vector<uint32_t>& indices)
{
    // LDR (トーンマップ後) のカスタム効果のうち、パスの上書きで無効にされていないものを集める。
    // 中間の描画先 (CustomPostProcess0/1) はグラフが所有する一時資源なので、ここで用意を確かめる必要はない。
    std::vector<CustomLdrEffect> effects;
    effects.reserve(indices.size());
    for (size_t position = 0; position < indices.size(); ++position) {
        std::string name = "CustomPostProcess" + std::to_string(position);
        if (context.settings.IsPassEnabled(name)) {
            effects.push_back({std::move(name), indices[position]});
        }
    }
    return effects;
}

std::string_view AddCustomLdrPasses(RenderPipeline& pipeline, const RenderViewInputs& context,
    const std::vector<CustomLdrEffect>& effects, std::string_view current, std::string_view output, bool hasNextEffect)
{
    // LDR のカスタム効果を、設定の順にパスとして登録する。中間の 2 枚の描画先を交互に使い、最後の効果だけ、チェーンの出力へ直接書く。
    // 戻り値は、最後の効果の出力の名前 (次のパスの入力になる)。
    // 残った効果だけで中間ターゲットを交互に使う。末尾の効果はチェーン終端へ直接描く。
    constexpr uint32_t OUTPUT_SLOT = static_cast<uint32_t>(resname::CUSTOM_POST_TARGETS.size());
    for (size_t position = 0; position < effects.size(); ++position) {
        const auto& effect = effects[position];
        const bool writesOutput = position + 1u == effects.size() && !hasNextEffect;
        const auto outputSlot = writesOutput ? OUTPUT_SLOT : static_cast<uint32_t>(position % resname::CUSTOM_POST_TARGETS.size());
        const auto next = writesOutput ? output : resname::CUSTOM_POST_TARGETS[outputSlot];
        CustomColorPassSpec spec{effect.name, current, next, context.objectMaskEnabled, true, true};
        const auto& custom = context.settings.postProcess.customEffects[effect.index];
        spec.readsSceneDepth = (custom.inputs & CUSTOM_PASS_INPUT_SCENE_DEPTH) != 0u;
        AddCustomColorPass(pipeline, spec,
            [&context, effectIndex = effect.index, outputSlot] {
                ExecuteCustomPostProcessPass(context, effectIndex, outputSlot);
            });
        current = next;
    }
    return current;
}

} // namespace

void AddPostProcessPasses(RenderPipeline& pipeline, const RenderViewInputs& context, RenderViewResources& view,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions,
    const PostProcessChainTarget& chain)
{
    const std::string_view output = chain.output;
    const bool phaseHistoryRegistered = chain.phaseHistoryRegistered;
    // ポストプロセスのパスを、実行順に登録する。
    // 順序: 速度 -> モーションブラー -> レンズフレア -> ブルーム -> 合成 (Composite) -> TAA -> カスタム効果 (LDR) -> 選択の輪郭 -> FXAA またはコピー。
    // 合成の出力を LDR の中継先にするか、最終出力にするかは、TAA・カスタム効果・輪郭・FXAA のどれが有効かで決まる。
    const auto& settings = context.settings;
    const bool taaEnabled = settings.IsTaaActive();
    const bool motionBlurEnabled = settings.motionBlur.enabled;
    // 速度 (画素ごとの動き) は、モーションブラーか TAA が使うときだけ作る。
    const bool velocityNeeded = settings.IsPassEnabled("Velocity")
        && (motionBlurEnabled || taaEnabled);
    if (velocityNeeded) {
        pipeline.AddPass<VelocityPass>();
    }
    if (motionBlurEnabled) {
        pipeline.AddPass<MotionBlurPass>(velocityNeeded);
    }
    // レンズフレアを足した HDR から、ブルームを作る (フレアも光ってにじむように、この順にしている)。
    // レンズフレアを足した HDR から Bloom を生成する。
    pipeline.AddPass<LensFlarePass>();
    // ブルームは設定が有効なときだけ登録する (PostProcessSettings は Plan に置けないため、ここで判断する)。
    if (settings.postProcess.bloom.enabled) {
        pipeline.AddPass<BloomPass>();
    }

    // 上書きで外れたパスを除いてから Composite の出力と中継先を決める。
    // 後段のどれが有効かを調べ、合成の出力先 (LDR の中継か、最終出力か) を決める。
    const auto customEffects = CollectCustomLdrEffects(context, options.customPostProcessIndices);
    const bool fxaaEnabled = settings.postProcess.fxaaEnabled && settings.IsPassEnabled("FXAA");
    const bool outlineEnabled = context.selectionOutlineEnabled && extensions.selectionOutline
        && settings.IsPassEnabled("SelectionOutline");
    const bool needsLdr = taaEnabled || !customEffects.empty() || outlineEnabled || fxaaEnabled;
    std::string_view current = needsLdr ? resname::LDR : output;
    pipeline.AddPass<CompositePass>(current);

    if (taaEnabled) {
        pipeline.AddPass<TaaPass>(velocityNeeded, phaseHistoryRegistered);
    }
    current = AddCustomLdrPasses(pipeline, context, customEffects, current, output, outlineEnabled || fxaaEnabled);
    // 選択された物の輪郭 (アウトライン) は、FXAA の有無で出力先が変わる。
    if (outlineEnabled) {
        const std::string_view outlineOutput = fxaaEnabled ? resname::OUTLINE : output;
        // 輪郭は直前の結果を読み (FXAA の入力へ書く)、チェーンの鎖の一員として登録順に並ぶ。
        pipeline.AddRawPass("SelectionOutline", std::vector<RenderResourceAccess>{
                {std::string(current), RenderResourceUsage::Read},
                {std::string(resname::SELECTION_MASK), RenderResourceUsage::Read},
                {std::string(resname::HDR), RenderResourceUsage::Read},
                {BlackboardResourceName(bbkey::POST_PROCESS_INPUT.name), RenderResourceUsage::Read,
                    RenderResourceAccessPurpose::OPTIONAL_READ},
                {BlackboardResourceName(bbkey::FXAA_INPUT.name), RenderResourceUsage::Write},
                {std::string(outlineOutput), RenderResourceUsage::Write}},
            extensions.selectionOutline);
        current = outlineOutput;
    }

    // TAA が最後なら、履歴に残した最新 LDR を等倍で終端へ届ける。
    if (fxaaEnabled) {
        pipeline.AddPass<PostProcessOutputPass>(current, output, PostProcessOutputPass::Filter::FXAA);
    } else if (current != output) {
        pipeline.AddPass<PostProcessOutputPass>(current, output, PostProcessOutputPass::Filter::COPY);
    }
}

} // namespace fbzz::renderer::view_pipeline_detail
