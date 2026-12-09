/// @file    ShadowPipelineRequests.cpp
/// @brief   影パスが使うパイプラインの事前要求 (固定の組み合わせ・地形・配置物・繊維・メッシュ影の材質別の変種)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ShadowCaster.hpp"
#include "../RenderScenePassHelpers.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowPass.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <cstdint>
#include <set>
#include <tuple>
#include <vector>

namespace fbzz::renderer {

namespace {

/// 両面・深度バイアス・深度バイアス傾き・切り抜き・スキンの組み合わせ。
using VariantKey = std::tuple<bool, int32_t, float, bool, bool>;

/// @brief 全物体を見て、必要なメッシュ影の変種を集める。set に入れて重複を消す。
std::set<VariantKey> CollectShadowVariants(const RenderViewInputs& ctx)
{
    std::set<VariantKey> variants;
    const auto& input = *ctx.renderInputs;
    for (const auto& object : input.Objects()) {
        // 影を落とさない物体は対象外。
        if (!MatchesView(ctx, object) || !object.castShadows || !object.colorEligible) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!HasColorGeometry(item) || !IsOpaqueBlend(item.material.capabilities.blend)) {
                continue;
            }
            const bool masked = item.material.alphaCutoff > 0.0f || shadow_detail::ReadShadowWindStrength(item.material) > 0.0f;
            variants.emplace(item.material.doubleSided, item.material.depthBias, item.material.depthBiasSlope,
                             masked, object.skinned);
        }
    }
    return variants;
}

} // namespace

void ShadowPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 影パスで使う PSO (描画設定の一式) を、実際に描く前にまとめて作らせる関数。初めて描く瞬間の PSO 生成による処理落ちを避けるため。
    using namespace shadow_detail;
    if (!ctx.settings.shadowEnabled) {
        return;
    }
    const auto& h = ctx.handles;
    const auto& registry = ctx.resourceRegistry;
    // 影を描く可能性のある描画先 (シャドウマップと静的キャッシュのアトラス) を集める。PSO は描画先の形式と組み合わせて作るので、描画先ごとに依頼する。
    std::vector<ResourceHandle<RenderTargetTag>> targets;
    for (const auto name : {resname::SHADOW_MAP, resname::PUNCTUAL_SHADOW_MAP, resname::STATIC_SHADOW_MAP,
                            resname::STATIC_PUNCTUAL_SHADOW_MAP}) {
        const auto target = registry.Target(name);
        if (target.IsValid()) {
            targets.push_back(target);
        }
    }
    // (シェーダー, PSO) の組を、すべての描画先に対して依頼する小さな関数 (ラムダ)。
    const auto request = [&](ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state) {
        for (const auto target : targets) {
            RequestDrawPipeline(sink, shader, state, target);
        }
    };
    // 地形の影・静的深度の復元・ベイク深度の復元は、メッシュと無関係の固定の組み合わせ。
    request(h.shadowShader, h.defaultPSO);
    request(h.depthCopyShader, h.defaultPSO);
    const auto& baked = ctx.directionalShadowBake;
    RequestDrawPipeline(sink, baked.restoreShader, baked.restorePipeline, registry.Target(resname::SHADOW_MAP));
    if (!ctx.renderInputs) {
        return;
    }
    // 地形・配置物の影は、それぞれの描画関数が引く固有のシェーダーを持つ。
    RequestTerrainShadowPipelines(sink, ctx, h.defaultPSO, targets);
    RequestInstanceShadowPipelines(sink, ctx, targets);
    RequestFiberShadowPipelines(sink, ctx, targets);
    const bool meshlets = ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && ctx.info.SupportsMeshShaders();

    // メッシュ影は材質の PSO 記述 (両面・深度バイアス) と、切り抜き・スキンの別で組み合わせが決まる。
    // 集計してから 1 種類ずつ要求し、物体数に比例して要求を出さない。
    const auto variants = CollectShadowVariants(ctx);
    // 集めた変種ごとに、必要な PSO を依頼する。
    for (const auto& [doubleSided, depthBias, depthBiasSlope, masked, skinned] : variants) {
        const auto materialState = GetOrCreateMaterialPSO(ctx.resources, BlendMode::OPAQUE_BLEND, doubleSided,
            depthBias, depthBiasSlope, renderer::MaterialFillMode::SOLID);
        if (meshlets) {
            // メッシュシェーダー経路は TryPrepareMeshletDraw が元の描画命令の PSO 記述を引き継ぐ。
            for (const auto target : targets) {
                RequestMeshletPipeline(sink, ctx.resources, masked ? MeshletDrawPass::SHADOW_MASKED : MeshletDrawPass::SHADOW,
                                       materialState, target);
            }
        }
        // 切り抜き・風の材質は、専用シェーダー (通常・インスタンス・スキン) で描く。
        if (masked) {
            const auto& maskedShadow = MaskedShadows(ctx.resources);
            request(skinned ? maskedShadow.shaders[2] : maskedShadow.shaders[0], materialState);
            if (ctx.settings.gpuInstancing && !skinned) {
                request(maskedShadow.shaders[1], materialState);
            }
            continue;
        }
        if (skinned) {
            request(h.shadowSkinnedShader, materialState);
            continue;
        }
        // 深度だけの高速な PSO は CPU 描画の静的メッシュだけが引く。それ以外は材質の PSO 記述で描く。
        request(h.shadowShader, GetOrCreateOpaqueShadowPSO(ctx.resources, doubleSided, depthBias, depthBiasSlope));
        request(h.shadowShader, materialState);
        if (ctx.settings.gpuInstancing) {
            request(h.shadowInstancedShader, materialState);
            request(h.shadowInstancedShader, GetOrCreateOpaqueShadowPSO(ctx.resources, doubleSided, depthBias, depthBiasSlope));
        }
    }
}

} // namespace fbzz::renderer
