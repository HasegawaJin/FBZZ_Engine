/// @file    SceneTerrainWaterCodec.hpp
/// @brief   シーンの保存形式から TerrainComponent / TerrainGridComponent / WaterComponent を復元するコーデック。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include "SceneCodecSupport.hpp"
#include <cstddef>
#include <string>
#include <toml++/toml.hpp>

namespace fbzz::scene {

class GameObject;
struct WaterComponent;

namespace scene_codec {

/// @brief シーンの読み込みとオブジェクトの追加で共通の水面形式を読む。
WaterComponent ReadWaterComponent(const toml::table& waterTable);

/// @brief 1 個体分の TerrainComponent / TerrainGridComponent / WaterComponent を読んで go へ追加する。
/// @param[in] playTerrains 非 null のとき、地形の高さ配列は objectIndex の表から取り、外部ファイルは読まない。
/// @param[in] pump 通常の読込中に外部地形ファイルの進捗を進める関数。複製（passiveScripts）では使わない。
/// @return 複製が元と同じ地形を再現できないとき false。通常の読込は失敗しても平地で続行し true を返す。
bool ReadTerrainAndWaterComponents(GameObject& go, const toml::table& object, const std::string& sourcePath,
    bool passiveScripts, PlayTerrainSnapshots* playTerrains, size_t objectIndex, void (*pump)());

/// @brief 1 個体分の TerrainGridComponent を goTbl へ書く。書く前に、格子セルの instanceId を Scene と同期する。
void WriteTerrainGridComponent(GameObject& go, toml::table& goTbl, Scene& scene);

/// @brief 1 個体分の WaterComponent を goTbl へ書く。解決済みの波・水深・GPU 資源は保存しない。
void WriteWaterComponent(GameObject& go, toml::table& goTbl, Scene& scene);

} // namespace scene_codec
} // namespace fbzz::scene
