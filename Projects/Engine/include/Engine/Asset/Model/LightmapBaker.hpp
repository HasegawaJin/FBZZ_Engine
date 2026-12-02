/// @file    LightmapBaker.hpp
/// @brief   静的メッシュの UV2 に Point / Spot の直接入射照度を記録する。
/// @author  Hasegawa Jin
/// @date    2026-12-02
#pragma once
#include <Engine/Api.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace fbzz::asset {

struct LightmapVertex {
    math::Vector3 position; ///< ワールド空間の受光点 [m]。
    math::Vector3 normal; ///< ワールド空間のベース頂点法線。
    math::Vector2 uv2; ///< マテリアルの UV から独立した、左上原点の正規化ライトマップ座標。
};

struct LightmapTriangle {
    std::array<math::Vector3, 3> positions; ///< 静的遮蔽物のワールド空間の三角形 [m]。
};

struct LightmapLight {
    math::Vector3 position; ///< ワールド空間の光源位置 [m]。
    math::Vector3 direction; ///< スポットのワールド空間の単位照射方向。
    math::Vector3 color; ///< 色温度を適用済みの線形光源色。
    float intensity = 0.0f; ///< リアルタイム PBR と同じ光源強度。
    float range = 0.0f; ///< 光源からの最大到達距離 [m]。
    float innerCos = 1.0f; ///< スポットの内側半角の余弦。
    float outerCos = 0.0f; ///< スポットの外側半角の余弦。
    float shadowStrength = 0.0f; ///< 完全遮蔽時の減光率 [0, 1]。
    bool spot = false; ///< true は Spot、false は Point。
};

struct LightmapBakeInput {
    std::span<const LightmapVertex> vertices; ///< 受光メッシュの UV2 付きワールド頂点。
    std::span<const uint32_t> indices; ///< vertices を参照する三角形リスト。
    std::span<const LightmapLight> lights; ///< 照度を別々に出力する Point / Spot。
    std::span<const LightmapTriangle> occluders; ///< ベイク中に遮光する静的な不透明三角形。
    uint32_t resolution = 256; ///< 1 ライトぶんの正方形の一辺 [texel]。
    uint32_t padding = 2; ///< UV 島の周囲に複製するテクセル数。
};

enum class LightmapBakeStatus {
    COMPLETE, INVALID_INPUT, INVALID_UV2, OVERLAPPING_UV2, INSUFFICIENT_PADDING, CANCELLED
};

struct LightmapBakeResult {
    LightmapBakeStatus status = LightmapBakeStatus::INVALID_INPUT; ///< 生成結果または検査で見つかった不備。
    std::vector<std::vector<math::Vector4>> layers; ///< ライト順、行優先の線形 HDR 入射照度。A は静的遮蔽後の透過率。
    uint32_t coveredTexels = 0; ///< 余白を含まない受光テクセル数。
    float texelsPerMeter = 0.0f; ///< UV とワールド面積から求めた平均テクセル密度 [texel/m]。
};

struct LightmapAtlasLayout {
    uint32_t columns = 0; ///< テクスチャの横方向のライトタイル数。
    uint32_t rows = 0; ///< テクスチャの縦方向のライトタイル数。
    uint32_t resolution = 0; ///< 1 タイルの一辺 [texel]。
    uint32_t mipCount = 0; ///< 島の余白から安全に参照できるミップの数。
    uint64_t gpuBytes = 0; ///< 全ミップの RGBA16F データ量。GPU 固有の配置の丸めを除く。
};

/// @brief ベース法線と静的遮蔽物に対する、マテリアル適用前の直接入射照度を UV2 に焼く。
/// @param[in] input 呼び出しが終わるまで有効なメッシュ・ライト・遮蔽物・解像度。
/// @param[in] continueBake 進捗 [0,1] を受け取る同期コールバック。false で中止、省略時は常に続行。
/// @return 結果。失敗または中止では照度レイヤーを返さない。
[[nodiscard]] FBZZ_ENGINE_API LightmapBakeResult BakeDirectLightmap(
    const LightmapBakeInput& input, const std::function<bool(float)>& continueBake = {});

/// @brief 各ライトを独立した矩形タイルに置いた、線形 RGBA16F DDS を書き出す。
/// @param[in] input 解像度と余白を決めたときに使ったベイク入力。
/// @param[in] bake 完了済みの照度レイヤー。ライトの並びが input と一致すること。
/// @param[in] outputPath 出力する DDS の絶対パス。親ディレクトリを作成済みにすること。
/// @param[out] layout 成功時のタイル割当、ミップ数、使用バイト数。失敗時は未変更。
/// @return 画像を書き出せた場合に true。
[[nodiscard]] FBZZ_ENGINE_API bool SaveLightmapAtlas(const LightmapBakeInput& input,
    const LightmapBakeResult& bake, const std::string& outputPath, LightmapAtlasLayout& layout);

} // namespace fbzz::asset
