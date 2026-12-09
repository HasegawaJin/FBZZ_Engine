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

/// @brief 拡張ペイロードの箱から RT のペイロードを読む。無ければ既定値を返す。
/// @tparam Payload 読むペイロードの型。
/// @tparam Payloads 拡張ペイロードの箱の型 (extensionPayloads / meshExtensionPayloads)。
/// @param[in] payloads 読み出す箱。
/// @return 箱にあるペイロード。抽出されていなければ既定値の共有インスタンス。
template<class Payload, class Payloads>
[[nodiscard]] const Payload& FindRayPayloadOrEmpty(const Payloads& payloads)
{
    static const Payload EMPTY;
    const auto* payload = payloads.template Find<Payload>(RAY_TRACING_EXTENSION_ID);
    return payload ? *payload : EMPTY;
}

/// @brief 拡張ペイロードの箱の RT のペイロードを返す。無ければ既定値で作る。
/// @tparam Payload 書くペイロードの型。
/// @tparam Payloads 拡張ペイロードの箱の型。
/// @param[in,out] payloads 書き込む箱。
/// @return 箱にあるペイロードへの参照。
template<class Payload, class Payloads>
[[nodiscard]] Payload& EditRayPayload(Payloads& payloads)
{
    if (auto* payload = payloads.template Find<Payload>(RAY_TRACING_EXTENSION_ID)) {
        return *payload;
    }
    payloads.Set(RAY_TRACING_EXTENSION_ID, Payload{});
    return *payloads.template Find<Payload>(RAY_TRACING_EXTENSION_ID);
}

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
    return FindRayPayloadOrEmpty<RayMaterialPayload>(material.extensionPayloads);
}

/// @param[in,out] material 書き込む材質。
/// @return 材質の RT 入力への参照。無ければ既定値で作る。
[[nodiscard]] inline RayMaterialPayload& EditRayMaterial(RenderMaterial& material)
{
    return EditRayPayload<RayMaterialPayload>(material.extensionPayloads);
}

/// @param[in] lighting 読み出す光源入力。
/// @return 光源の RT 入力。抽出されていなければ空 (complete=false)。
[[nodiscard]] inline const RayLightingPayload& RayLightingOf(const RenderLightingInput& lighting)
{
    return FindRayPayloadOrEmpty<RayLightingPayload>(lighting.extensionPayloads);
}

/// @param[in,out] lighting 書き込む光源入力。
/// @return 光源の RT 入力への参照。無ければ既定値で作る。
[[nodiscard]] inline RayLightingPayload& EditRayLighting(RenderLightingInput& lighting)
{
    return EditRayPayload<RayLightingPayload>(lighting.extensionPayloads);
}

/// @param[in] environment 読み出す環境入力。
/// @return レイが場面外へ抜けたときに参照する環境光の入力。抽出されていなければ既定値 (requested=false)。
[[nodiscard]] inline const RayEnvironmentInput& RayEnvironmentOf(const RenderEnvironmentInput& environment)
{
    return FindRayPayloadOrEmpty<RayEnvironmentInput>(environment.extensionPayloads);
}

/// @param[in,out] environment 書き込む環境入力。
/// @return 環境光の RT 入力への参照。無ければ既定値で作る。
[[nodiscard]] inline RayEnvironmentInput& EditRayEnvironment(RenderEnvironmentInput& environment)
{
    return EditRayPayload<RayEnvironmentInput>(environment.extensionPayloads);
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
    return EditRayPayload<RayEffectPayload>(effects.extensionPayloads);
}

} // namespace fbzz::renderer
