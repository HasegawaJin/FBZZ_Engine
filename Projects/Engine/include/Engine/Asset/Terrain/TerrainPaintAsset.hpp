/// @file    TerrainPaintAsset.hpp
/// @brief   地形へ塗るメッシュ素材と配置規則を保存する専用アセット。
/// @author  Hasegawa Jin
/// @date    2026-11-05
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/Import/IAssetImporter.hpp>
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <string>
#include <string_view>

namespace fbzz::asset {

enum class TerrainPaintCategory { GRASS, TREE, ROCK, OTHER };

/// @note 距離は world m、角度は度、大きさはモデル原寸への一様倍率。
struct TerrainPaintPlacement {
    float spacing = 6.0f; ///< 配置の間隔 [m]。
    float density = 1.0f; ///< 密度の倍率。
    float minScale = 0.8f, maxScale = 1.2f; ///< 配置する大きさの倍率の下限と上限。
    float minYaw = 0.0f, maxYaw = 360.0f; ///< ヨー回転の下限と上限 [度]。
    float minSlope = 0.0f, maxSlope = 40.0f; ///< 配置を許す斜面の傾きの下限と上限 [度]。
    bool alignToNormal = false; ///< true なら地面の法線へ向きを合わせる。
    bool alignDownslope = false; ///< true なら斜面の下り方向へ向きを合わせる。
    float downslopeJitter = 0.0f; ///< 下り方向からの向きのばらつき [度]。
    float embedDepth = 0.0f; ///< 地面へ埋める深さ [m]。
    float waterClearance = 0.0f; ///< 水面から離す距離 [m]。
    float pathClearance = 0.0f; ///< 道から離す距離 [m]。
    bool operator==(const TerrainPaintPlacement&) const = default;
};

/// @note InstanceSetAsset の検証と snapshot を共用するが、.terrainpaint は DataAssetRegistry の型登録を使わない。
struct TerrainPaintAsset {
    std::string name; ///< ペイントの名前。
    TerrainPaintCategory category = TerrainPaintCategory::OTHER; ///< 分類。
    InstanceSetAsset definition; ///< 配置するインスタンスの定義。
    TerrainPaintPlacement placement; ///< 配置の規則。
};

[[nodiscard]] FBZZ_ENGINE_API bool ValidateTerrainPaintAsset(const TerrainPaintAsset& asset);
[[nodiscard]] FBZZ_ENGINE_API bool TerrainPaintAssetsEqual(const TerrainPaintAsset& first, const TerrainPaintAsset& second);
/// @return 不正形式・未知バージョン・非有限値・I/O 失敗時は false。out は未変更。
[[nodiscard]] FBZZ_ENGINE_API bool LoadTerrainPaintAsset(std::string_view path, TerrainPaintAsset& out);
[[nodiscard]] FBZZ_ENGINE_API bool SaveTerrainPaintAsset(std::string_view path, const TerrainPaintAsset& asset);

class TerrainPaintImporter final : public IAssetImporter<TerrainPaintAsset> {
public:
    std::unique_ptr<TerrainPaintAsset> Import(const std::string& path, renderer::ResourceManager*) override
    {
        auto result = std::make_unique<TerrainPaintAsset>();
        return LoadTerrainPaintAsset(path, *result) ? std::move(result) : nullptr;
    }
};
} // namespace fbzz::asset
