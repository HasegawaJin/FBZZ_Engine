/// @file    RayRenderPayloads.hpp
/// @brief   RayTracing 拡張が描画入力 (材質・光源・環境・エフェクト) のペイロードの箱へ載せる値と、その出し入れ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 書き手は Engine の RayTracing 抽出拡張 (IRenderExtractionExtension)、読み手は Graphics の RayTracing 拡張とそのパス。
/// @note 通常経路の入力構造体 (RenderMaterial など) は RT の型を持たず、RenderExtensionPayloads の箱だけを持つ。
/// @note 拡張を登録していない、または抽出していない入力では、読み出しは空の値 (既定値) を返す。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <Graphics/Features/RayTracing/RayTracingExtensionId.hpp>
#include <Graphics/Features/RayTracing/Scene/RayEnvironment.hpp>
#include <Graphics/Features/RayTracing/Scene/RayLightInput.hpp>
#include <Graphics/Features/RayTracing/Scene/RayMaterialCapabilities.hpp>
#include <Graphics/Features/RayTracing/Scene/SurfaceMaterialData.hpp>
#include <Graphics/Frame/RenderData/EffectRenderInputs.hpp>
#include <Graphics/Frame/RenderData/MeshRenderInputs.hpp>
#include <Graphics/RHI/Materials/RenderMaterial.hpp>
#include <Graphics/Frame/View/Lighting/RenderEnvironment.hpp>
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

enum class RenderRayUnsupportedEffect : uint8_t {
    PARTICLE, ///< レイで未対応のパーティクル。
    FIBER, ///< レイで未対応のファイバー。
};

/// @brief レイで描けないエフェクトの診断に使う発生元。
struct RenderRayEffectSource {
    uint32_t sourceIndex = 0; ///< 抽出元 Entity の添字。
    uint32_t sourceGeneration = 0; ///< Entity の添字を再利用した別個体と区別する世代。
    uint32_t layerMask = 0; ///< 発生元を含む描画レイヤーのビット集合。
    RenderRayUnsupportedEffect kind = RenderRayUnsupportedEffect::PARTICLE; ///< 診断に表示するエフェクトの種別。
};

/// @brief レイ用の LOD0 を解決できなかった LODGroup の発生元と対象レイヤー。
struct RenderRayLodDiagnostic {
    uint32_t sourceIndex = 0; ///< 抽出元 Entity の添字。
    uint32_t sourceGeneration = 0; ///< Entity の添字を再利用した別個体と区別する世代。
    uint32_t layerMask = UINT32_MAX; ///< 発生元を含む描画レイヤーのビット集合。
};

/// @brief メッシュのビュー入力の RT 入力。MeshViewInputs のペイロードの箱に載る。
struct RayMeshViewPayload {
    std::vector<RenderRayLodDiagnostic> lodDiagnostics; ///< レイ用 LOD0 を取得できなかった候補の一覧。
};

/// @brief 材質 1 つの RT 入力。RenderMaterial のペイロードの箱に載る。
struct RayMaterialPayload {
    RayMaterialCapabilities capabilities; ///< 静的形状・被覆の追跡対応能力。
    SurfaceMaterialData surface; ///< レイ照明で評価する、正規化した表面。
};

/// @brief 光源の RT 入力。RenderLightingInput のペイロードの箱に載る。
struct RayLightingPayload {
    /// @note Raster の上限と atlas 準備状態に依存しない全光源。
    std::vector<RayLightInput> lights;
    bool complete = false; ///< lights が全光源を含むと証明できるか。false は供給の完全性を証明できない。
};

/// @brief エフェクトの RT 入力。EffectRenderInputs のペイロードの箱に載る。
struct RayEffectPayload {
    std::vector<RenderRayEffectSource> unsupportedEffects; ///< レイで描けないエフェクトの発生元。
};

/// @param[in] view 読み出すメッシュのビュー入力。
/// @return レイ用 LOD0 を取得できなかった候補の一覧。抽出されていなければ空。
[[nodiscard]] inline const std::vector<RenderRayLodDiagnostic>& RayLodDiagnosticsOf(const MeshViewInputs& view)
{
    static const std::vector<RenderRayLodDiagnostic> EMPTY;
    const auto* payload = view.meshExtensionPayloads.Find<RayMeshViewPayload>(RAY_TRACING_EXTENSION_ID);
    return payload ? payload->lodDiagnostics : EMPTY;
}

/// @param[in] material 読み出す材質。
/// @return 材質の RT 入力。抽出されていなければ既定値 (形状未対応・表面未対応)。
[[nodiscard]] inline const RayMaterialPayload& RayMaterialOf(const RenderMaterial& material)
{
    static const RayMaterialPayload EMPTY;
    const auto* payload = material.extensionPayloads.Find<RayMaterialPayload>(RAY_TRACING_EXTENSION_ID);
    return payload ? *payload : EMPTY;
}

/// @param[in,out] material 書き込む材質。
/// @return 材質の RT 入力への参照。無ければ既定値で作る。
[[nodiscard]] inline RayMaterialPayload& EditRayMaterial(RenderMaterial& material)
{
    if (auto* payload = material.extensionPayloads.Find<RayMaterialPayload>(RAY_TRACING_EXTENSION_ID)) {
        return *payload;
    }
    material.extensionPayloads.Set(RAY_TRACING_EXTENSION_ID, RayMaterialPayload{});
    return *material.extensionPayloads.Find<RayMaterialPayload>(RAY_TRACING_EXTENSION_ID);
}

/// @param[in] lighting 読み出す光源入力。
/// @return 光源の RT 入力。抽出されていなければ空 (complete=false)。
[[nodiscard]] inline const RayLightingPayload& RayLightingOf(const RenderLightingInput& lighting)
{
    static const RayLightingPayload EMPTY;
    const auto* payload = lighting.extensionPayloads.Find<RayLightingPayload>(RAY_TRACING_EXTENSION_ID);
    return payload ? *payload : EMPTY;
}

/// @param[in,out] lighting 書き込む光源入力。
/// @return 光源の RT 入力への参照。無ければ既定値で作る。
[[nodiscard]] inline RayLightingPayload& EditRayLighting(RenderLightingInput& lighting)
{
    if (auto* payload = lighting.extensionPayloads.Find<RayLightingPayload>(RAY_TRACING_EXTENSION_ID)) {
        return *payload;
    }
    lighting.extensionPayloads.Set(RAY_TRACING_EXTENSION_ID, RayLightingPayload{});
    return *lighting.extensionPayloads.Find<RayLightingPayload>(RAY_TRACING_EXTENSION_ID);
}

/// @param[in] environment 読み出す環境入力。
/// @return レイが場面外へ抜けたときに参照する環境光の入力。抽出されていなければ既定値 (requested=false)。
[[nodiscard]] inline const RayEnvironmentInput& RayEnvironmentOf(const RenderEnvironmentInput& environment)
{
    static const RayEnvironmentInput EMPTY;
    const auto* payload = environment.extensionPayloads.Find<RayEnvironmentInput>(RAY_TRACING_EXTENSION_ID);
    return payload ? *payload : EMPTY;
}

/// @param[in,out] environment 書き込む環境入力。
/// @return 環境光の RT 入力への参照。無ければ既定値で作る。
[[nodiscard]] inline RayEnvironmentInput& EditRayEnvironment(RenderEnvironmentInput& environment)
{
    if (auto* payload = environment.extensionPayloads.Find<RayEnvironmentInput>(RAY_TRACING_EXTENSION_ID)) {
        return *payload;
    }
    environment.extensionPayloads.Set(RAY_TRACING_EXTENSION_ID, RayEnvironmentInput{});
    return *environment.extensionPayloads.Find<RayEnvironmentInput>(RAY_TRACING_EXTENSION_ID);
}

/// @param[in] effects 読み出すエフェクト入力。
/// @return レイで描けないエフェクトの発生元。抽出されていなければ空。
[[nodiscard]] inline const std::vector<RenderRayEffectSource>& RayUnsupportedEffectsOf(const EffectRenderInputs& effects)
{
    static const std::vector<RenderRayEffectSource> EMPTY;
    const auto* payload = effects.extensionPayloads.Find<RayEffectPayload>(RAY_TRACING_EXTENSION_ID);
    return payload ? payload->unsupportedEffects : EMPTY;
}

/// @param[in,out] effects 書き込むエフェクト入力。
/// @return エフェクトの RT 入力への参照。無ければ既定値で作る。
[[nodiscard]] inline RayEffectPayload& EditRayEffects(EffectRenderInputs& effects)
{
    if (auto* payload = effects.extensionPayloads.Find<RayEffectPayload>(RAY_TRACING_EXTENSION_ID)) {
        return *payload;
    }
    effects.extensionPayloads.Set(RAY_TRACING_EXTENSION_ID, RayEffectPayload{});
    return *effects.extensionPayloads.Find<RayEffectPayload>(RAY_TRACING_EXTENSION_ID);
}

} // namespace fbzz::renderer
