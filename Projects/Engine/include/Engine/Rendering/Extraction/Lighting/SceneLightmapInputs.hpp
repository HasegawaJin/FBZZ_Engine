/// @file    SceneLightmapInputs.hpp
/// @brief   静的ライトマップが参照するシーン入力の取得と照合。
/// @author  Hasegawa Jin
/// @date    2026-12-02
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/Model/LightmapBaker.hpp>

namespace fbzz::scene {
class GameObject;

/// @brief 固定 Point / Spot のワールド位置と有効な色・減衰・遮蔽設定を抽出する。
/// @param[in] owner ワールド姿勢を同期済みの、有効な光源ノード。
/// @param[out] output ベイク用光源。未対応または無効の場合は未変更。
/// @return ライトマップへベイクできる場合に true。
[[nodiscard]] FBZZ_ENGINE_API bool CaptureLightmapLight(GameObject& owner, asset::LightmapLight& output);

/// @brief 静的受光面を UV2 とともにワールド空間へ写す。
/// @param[in] owner ワールド姿勢を同期済みの MeshRenderer ノード。
/// @param[out] vertices UV2 付きワールド頂点。未対応または無効の場合は未変更。
/// @param[out] indices 頂点を参照する三角形索引。未対応または無効の場合は未変更。
/// @return 静的メッシュと UV2 を取得できた場合に true。
[[nodiscard]] FBZZ_ENGINE_API bool CaptureLightmapReceiver(GameObject& owner,
    std::vector<asset::LightmapVertex>& vertices, std::vector<uint32_t>& indices);

/// @brief 静的遮蔽物をワールド空間の三角形として追加する。
/// @param[in] owner ワールド姿勢を同期済みで、静的シャドウを有効にした MeshRenderer ノード。
/// @param[in,out] triangles 追加先。無効な遮蔽物の場合は未変更。
/// @return 遮蔽物を取得できた場合に true。
[[nodiscard]] FBZZ_ENGINE_API bool AppendLightmapOccluder(GameObject& owner,
    std::vector<asset::LightmapTriangle>& triangles);

/// @brief ベイク元の受光形状・姿勢・UV2 を保存済み照度と照合するための識別値を得る。
/// @param[in] vertices 受光ワールド頂点。
/// @param[in] indices 頂点を参照する三角形索引。
/// @return 符号付整数で保存できる決定論的なハッシュ値。
[[nodiscard]] FBZZ_ENGINE_API int64_t LightmapReceiverSignature(
    std::span<const asset::LightmapVertex> vertices, std::span<const uint32_t> indices);

/// @brief 入射照度に影響する固定光源の値を照合するための識別値を得る。
/// @param[in] light ワールド座標系へ変換済みの光源。
/// @return 符号付整数で保存できる決定論的なハッシュ値。
[[nodiscard]] FBZZ_ENGINE_API int64_t LightmapLightSignature(const asset::LightmapLight& light);

/// @brief 保存と再読込による姿勢の丸めだけを許し、照度設定と光源の移動を照合する。
/// @param[in] current 現在のシーンで評価したワールド空間の光源。
/// @param[in] bakedPosition ベイク時に保存したワールド位置 [m]。
/// @param[in] bakedDirection ベイク時に保存したワールド空間の単位照射方向。
/// @param[in] bakedSignature ベイク時の光源の識別値。
/// @return 同じライトマップを引き続き使用できる場合に true。
[[nodiscard]] FBZZ_ENGINE_API bool MatchesLightmapLightSource(const asset::LightmapLight& current,
    const math::Vector3& bakedPosition, const math::Vector3& bakedDirection, int64_t bakedSignature);

/// @brief 静的遮蔽物の位置と三角形の変化を照合するための識別値を得る。
/// @param[in] triangles ベイクと同じ順序で収集したワールド三角形。
/// @return 符号付整数で保存できる決定論的なハッシュ値。
[[nodiscard]] FBZZ_ENGINE_API int64_t LightmapOccluderSignature(std::span<const asset::LightmapTriangle> triangles);

} // namespace fbzz::scene
