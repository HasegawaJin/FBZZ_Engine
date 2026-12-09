/// @file    DirectionalShadowBake.hpp
/// @brief   ワールド空間に固定した方向ライトの静的影ベイクと再利用。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>

namespace fbzz::renderer {

struct RenderMeshItem;
struct RenderObject;
struct RenderTerrainInput;

/// @note 通常 Z の float 深度を行優先 RGBA バイト列として格納する。R が最下位バイト。
struct DirectionalShadowBakeData {
    math::Vector3 lightDirection{}; ///< ベイク時の平行光源の向き。実行時の投影との照合に使う。
    ShadowBounds coverage; ///< ベイクした深度が覆うワールド空間の境界。
    uint32_t resolution = 0; ///< ベイクした深度画像の一辺の画素数。
    uint32_t cullingMask = 0; ///< ベイクに含める描画レイヤーのビットマスク。
    std::vector<uint8_t> depthRgba; ///< ベイクした深度を格納する RGBA 画素列。
};

[[nodiscard]] FBZZ_GRAPHICS_API bool IsDirectionalShadowBakeMesh(
    const RenderObject& object, const RenderMeshItem& item);
[[nodiscard]] FBZZ_GRAPHICS_API bool IsDirectionalShadowBakeTerrain(const RenderTerrainInput& terrain);
/// @note 粗い広域ベイクでは小さなメッシュキャスターを常にリアルタイム描画する。
[[nodiscard]] FBZZ_GRAPHICS_API bool DirectionalShadowBakeIncludesMeshes(const ShadowBounds& coverage, uint32_t resolution);

/// @brief 静的影をベイクする条件。
struct DirectionalShadowBakeRequest {
    ShadowBounds coverage; ///< ベイクする範囲 (中心と半径の球)。
    math::Vector3 direction{}; ///< 平行光源の向き。
    uint32_t resolution = 0; ///< 深度画像の一辺の画素数。
    uint32_t cullingMask = 0; ///< ベイクに含める描画レイヤーのビットマスク。
};

/// @brief 今のフレームの影の条件。ベイク済みデータを重ねて使えるかの判定に使う。
struct DirectionalShadowBakeCurrent {
    ShadowBounds bounds; ///< 今の影の範囲。
    math::Vector3 direction{}; ///< 今の平行光源の向き。
    uint32_t cullingMask = 0; ///< 今のカリングマスク。
    float shadowBias = 0.0f; ///< 影のバイアス。
};

/// @pre ネイティブ描画フレーム外。呼び出し中、抽出済みの全静的資源を保持する。
/// @return 失敗時は出力を変更しない。
[[nodiscard]] FBZZ_GRAPHICS_API bool BakeDirectionalStaticShadow(IRenderer& renderer, ResourceManager& resources,
    const RenderInputs& scene, const DirectionalShadowBakeRequest& request, DirectionalShadowBakeData& out);

/// @return 成功時は呼び出し側が Release する。
[[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<TextureTag> UploadDirectionalShadowBake(
    ResourceManager& resources, const DirectionalShadowBakeData& data);

/// @pre ホストが現在の静的キャスターと保存データの版の一致を確認済みであること。
/// @return 最遠カスケードへの深度復元が可能なら true。失敗時に出力は未変更。
[[nodiscard]] FBZZ_GRAPHICS_API bool PrepareDirectionalShadowBakeView(ResourceManager& resources,
    const DirectionalShadowBakeData& data, ResourceHandle<TextureTag> texture,
    const DirectionalShadowBakeCurrent& current, const PreparedShadows& shadows, DirectionalShadowBakeView& out);

} // namespace fbzz::renderer
