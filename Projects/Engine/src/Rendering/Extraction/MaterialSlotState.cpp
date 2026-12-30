/// @file    MaterialSlotState.cpp
/// @brief   スロットの設定と材質アセットだけで決まる描画状態を求め、どちらかが変わるまで使い回す。
/// @author  Hasegawa Jin
/// @date    2026-12-26
#include "MaterialSlotCache.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Rendering/Passes/GeometryRoute.hpp>
#include <Graphics/RHI/Materials/RenderMaterial.hpp>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

namespace fbzz::scene {

namespace {

/// @note 状態を求めるたびに引くので、キーの文字列を呼び出しのたびに作らない。
const std::string LEAF_WIND_STRENGTH = "leafWindStrength"; ///< 葉の風の強さのパラメーター名。

/// @brief 材質の風強度を読み、設定がない場合と無効な値を区別せず空値に戻す。
/// @param[in] parameters 材質原本またはスロット上書きのパラメーター。
template<class ParameterMap>
std::optional<float> ReadLeafWindStrength(const ParameterMap& parameters)
{
    const auto found = parameters.find(LEAF_WIND_STRENGTH);
    if (found == parameters.end() || found->second.size() != 1) {
        return std::nullopt;
    }
    const float strength = static_cast<float>(found->second.front());
    if (!std::isfinite(strength)) {
        return std::nullopt;
    }
    return strength;
}

/// @brief 葉の風の強さを、スロットの上書き・描画用の既定値・材質アセットの順に選ぶ。
/// @param[in] slot スロットの設定。
/// @param[in] material 材質アセットの値。未解決なら null。
/// @return 材質アセットが読み込み待ちで、スロットにも値が無ければ空。
std::optional<float> SelectLeafWindStrength(const MaterialSlotAuthoring& slot, const asset::MaterialAssetAuthoring* material)
{
    if (const auto strength = ReadLeafWindStrength(slot.integerParamOverrides)) {
        return strength;
    }
    if (const auto strength = ReadLeafWindStrength(slot.paramOverrides)) {
        return strength;
    }
    if (const auto strength = ReadLeafWindStrength(slot.presentationParamDefaults)) {
        return strength;
    }
    if (material) {
        const auto strength = material->integerParams.contains(LEAF_WIND_STRENGTH)
            ? ReadLeafWindStrength(material->integerParams) : ReadLeafWindStrength(material->params);
        return strength.value_or(0.0f);
    }

    // 材質アセットを割り当てていなければ揺れない。割り当てがあるのに値が無い間は、強さが決まらない。
    const bool assigned = !slot.materialPath.empty() || slot.materialAsset.IsValid();
    if (assigned) {
        return std::nullopt;
    }
    return 0.0f;
}

/// @brief 描画キューを、スロットの上書き・描画用の既定値・材質アセットの順に選ぶ。
int32_t SelectRenderQueue(const MaterialSlotAuthoring& slot, const asset::MaterialAssetAuthoring* material)
{
    if (slot.hasRenderQueueOverride) {
        return slot.renderQueueOverride;
    }
    if (slot.hasPresentationDefaults) {
        return slot.presentationRenderQueue;
    }
    return material ? material->renderQueue : renderer::RenderQueue::GEOMETRY;
}

/// @brief 両面を描くかを、スロットの上書き・描画用の既定値・材質アセットの順に選ぶ。
bool SelectDoubleSided(const MaterialSlotAuthoring& slot, const asset::MaterialAssetAuthoring* material)
{
    if (slot.hasDoubleSidedOverride) {
        return slot.doubleSidedOverride;
    }
    if (slot.hasPresentationDefaults) {
        return slot.presentationDoubleSided;
    }
    return material && material->doubleSided;
}

/// @brief スロットの設定と材質アセットだけで決まる描画状態を求める。
/// @param[in] slot 設定を読むスロット。
/// @param[in] asset 材質アセットの原本。未解決なら null。
/// @return シェーダーの能力 (supportsGBuffer) を除く描画状態。能力はシェーダーの読み直しでも変わるので、別に求める。
material_detail::SlotRenderState EvaluateSlotState(const MaterialSlot& slot, const asset::MaterialAsset::AuthoringSnapshotPtr& asset)
{
    FBZZ_PROFILE_SCOPE("RenderSceneExtractor::MaterialStateEvaluate");
    const auto& values = slot.Authoring();
    const auto* material = asset ? &asset->Data() : nullptr;
    const auto geometry = ExtractGeometryMaterial(values, material, false);

    material_detail::SlotRenderState state;
    state.slot = slot.ReadAuthoring();
    state.asset = asset;
    state.blend = geometry.blend;
    state.advancedLobe = geometry.advancedLobe;
    state.renderQueue = SelectRenderQueue(values, material);
    state.doubleSided = SelectDoubleSided(values, material);
    state.leafWindStrength = SelectLeafWindStrength(values, material);
    if (material) {
        state.depthBias = material->depthBias;
        state.depthBiasSlope = material->depthBiasSlope;
    }
    return state;
}

} // namespace

material_detail::SlotRenderState& material_detail::CurrentSlotState(MaterialSlot& slot)
{
    // 2 つの原本は番地で比べる。中身を読まないので、変わっていない物体の設定はメモリから読み出さずに済む。
    static const asset::MaterialAsset::AuthoringSnapshotPtr UNRESOLVED;
    const auto* material = asset::AssetManager::Get<asset::MaterialAsset>(slot.GetMaterialAsset());
    const auto& source = material ? material->BorrowAuthoring() : UNRESOLVED;
    auto& state = EffectiveMaterialCache::RenderCache(slot).state;
    if (state.slot != slot.BorrowAuthoring() || state.asset != source) {
        state = EvaluateSlotState(slot, source);
    }
    return state;
}

} // namespace fbzz::scene
