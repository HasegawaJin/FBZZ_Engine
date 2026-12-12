/// @file    RayTracingExtractionExtension.cpp
/// @brief   RayTracing / PathTracing の抽出側の拡張と、Graphics 側の拡張との組の生成。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RayTracingExtraction.hpp"
#include <Engine/Rendering/Extension/RayTracingExtensionSet.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionId.hpp>
#include <Graphics/Features/RayTracing/RayProjectScene.hpp>
#include <Graphics/Features/RayTracing/RayTracingRenderExtension.hpp>
#include <utility>

namespace fbzz::scene {
namespace {

/// @brief RT・PathTracing の抽出側の拡張。
/// @note 材質・光源・環境・エフェクトの RT 入力を抽出し、描画入力のペイロードの箱 (拡張 ID は RayTracing) へ載せる。
/// @note 実験機能の許可がない呼び出しでは、光源・環境・エフェクトは何も載せない (材質は NeedsSceneInputs が呼び出しを止める)。
class RayTracingExtractionExtension final : public IRenderExtractionExtension {
public:
    [[nodiscard]] std::string_view Name() const override { return renderer::RAY_TRACING_EXTENSION_ID; }

    [[nodiscard]] bool NeedsSceneInputs(const renderer::RenderViewInputs& context) const override
    {
        return renderer::NeedsRaySceneInputs(context.experimentalFeaturesEnabled, context.settings.modeRequest,
            context.settings.plan, context.info.GetCapabilities());
    }

    void ExtractMaterial(const MaterialExtractionSource& source, renderer::RenderMaterial& material) const override
    {
        ray_tracing_extraction_detail::ExtractRayMaterial(source, material);
    }

    void ExtractMeshView(const ExtractionExtensionContext& context, std::span<const UnresolvedLodSource> unresolvedLodSources,
        renderer::RenderExtensionPayloads& payloads) const override
    {
        // 未解決が無いビューは箱を空のままにし、レイ用の診断が無いことを空の一覧で表す。
        if (!context.experimentalFeaturesEnabled || unresolvedLodSources.empty()) {
            return;
        }
        renderer::RayMeshViewPayload payload;
        for (const auto& source : unresolvedLodSources) {
            payload.lodDiagnostics.push_back({source.sourceIndex, source.sourceGeneration, source.layerMask});
        }
        payloads.Set(renderer::RAY_TRACING_EXTENSION_ID, std::move(payload));
    }

    void ExtractLights(const ExtractionExtensionContext& context, renderer::RenderExtensionPayloads& payloads) const override
    {
        if (!context.experimentalFeaturesEnabled) {
            return;
        }
        renderer::RayLightingPayload lighting;
        ray_tracing_extraction_detail::ExtractRayLights(context, lighting);
        payloads.Set(renderer::RAY_TRACING_EXTENSION_ID, std::move(lighting));
    }

    void ExtractEnvironment(const ExtractionExtensionContext& context, renderer::RenderExtensionPayloads& payloads) const override
    {
        if (!context.experimentalFeaturesEnabled) {
            ray_tracing_extraction_detail::ResetRayEnvironmentCache();
            return;
        }
        renderer::RayEnvironmentInput environment;
        ray_tracing_extraction_detail::ExtractRayEnvironment(context, environment);
        payloads.Set(renderer::RAY_TRACING_EXTENSION_ID, std::move(environment));
    }

    void ExtractEffects(const ExtractionExtensionContext& context, const renderer::EffectRenderInputs& extracted,
        renderer::RenderExtensionPayloads& payloads) const override
    {
        if (!context.experimentalFeaturesEnabled) {
            return;
        }
        // 繊維、粒子の順に集める。診断の並びは通常経路の抽出順 (繊維の後に粒子) と同じにする。
        renderer::RayEffectPayload effects;
        // 繊維の幾何キャッシュは GPU 資源の管理器が要る。管理器を持たない文脈では繊維を集めない。
        if (context.resources) {
            ray_tracing_extraction_detail::ExtractRayFiberSources(context.scene, *context.resources, extracted, effects,
                context.frameCount);
        }
        ray_tracing_extraction_detail::ExtractRayParticleSources(context.scene, effects);
        payloads.Set(renderer::RAY_TRACING_EXTENSION_ID, std::move(effects));
    }
};

} // namespace

RenderExtensionSet MakeRayTracingExtensionSet()
{
    return RenderExtensionSet{renderer::MakeRayTracingRenderExtension(), std::make_shared<RayTracingExtractionExtension>()};
}

void RegisterRayTracingRenderExtensions()
{
    RenderExtensionRegistry::Instance().Register(MakeRayTracingExtensionSet());
}

} // namespace fbzz::scene
