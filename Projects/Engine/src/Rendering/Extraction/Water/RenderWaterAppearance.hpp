/// @file    RenderWaterAppearance.hpp
/// @brief   水面・水中用の描画定数、シェーダーと材質の受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderWaterInput.hpp>
#include <span>

namespace fbzz::renderer {
class ResourceManager;
struct WaterDetailNoise;
}

namespace fbzz::scene {
class Scene;
struct Transform;
struct WaterComponent;
struct WaterSplineSnapshot;

namespace water_render_detail {
class WaterRenderCache;
struct WaterCacheKey;
struct WaterMesh;

struct HorizonMaterialLink {
    std::size_t inputIndex;
    uint64_t receiverKey;
    math::Vector4 mouth;
};

[[nodiscard]] asset::MaterialAsset::AuthoringSnapshotPtr LoadWaterMaterial(const std::string& materialPath);
[[nodiscard]] float ReadWaterMaterialFloat(const asset::MaterialAssetAuthoring* material, const char* name, float fallback);
/// @brief 水の描画定数を作るための、フレームごとの入力。
struct WaterConstantsContext {
    math::Matrix4 viewProjection; ///< ビュー射影行列。TAA ジッター込みで渡す。
    float time; ///< 水面の時刻 [s]。
    float skyReflection; ///< 空の反射の強さ。
    const renderer::WaterDetailNoise& detailNoise; ///< さざ波タイルのベイク結果。
    renderer::ResourceManager& resources; ///< 焼いた速度場を常駐させる資源の確保先。
};

[[nodiscard]] renderer::WaterCB BuildWaterConstants(const WaterComponent& water,
    const asset::MaterialAssetAuthoring* material, const Transform& transform, const WaterConstantsContext& context);
void ApplySplineWaterConstants(const WaterComponent& water, const WaterSplineSnapshot& spline,
    renderer::WaterCB& constants);
/// @brief 水中の媒質を作るための、水面ごとの入力。
struct WaterMediumContext {
    EntityID owner; ///< 水面の所有者。安定したキーの元にする。
    const asset::MaterialAssetAuthoring* material; ///< 光学設定を読む材質。null なら既定値。
    const WaterMesh& mesh; ///< AABB を読むメッシュ。
    renderer::WaterWaveMargin margin; ///< 波の変位が AABB からはみ出す量。
};

[[nodiscard]] renderer::WaterMediumInput BuildMediumInput(const WaterComponent& water, const Transform& transform,
    const WaterMediumContext& context, renderer::WaterCB& constants);
[[nodiscard]] renderer::WaterEffectParams BuildWaterEffectParams(const asset::MaterialAssetAuthoring* material);
void ResolveZoneWaterMaterials(Scene& scene, EntityID owner, const WaterComponent& water, const Transform& transform,
    renderer::RenderWaterInput& input, const WaterConstantsContext& context);
void BindWaterAppearance(const asset::MaterialAssetAuthoring* material, WaterRenderCache& cache,
    const WaterCacheKey& key, renderer::RenderWaterInput& input, renderer::ResourceManager& resources);
void LinkHorizonWaterMaterials(std::vector<renderer::RenderWaterInput>& waterInputs,
    std::span<const HorizonMaterialLink> materialLinks);

} // namespace water_render_detail
} // namespace fbzz::scene
