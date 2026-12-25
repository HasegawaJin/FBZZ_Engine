/// @file    PrefabWarmup.hpp
/// @brief   単体実行で指定したプレハブの描画資産を実体化前に準備する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once

#include <toml++/toml.hpp>
#include <string>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::scene::prefab_detail {

/// @brief オブジェクトやスクリプトを生成せず、静的メッシュと材質だけをロードする。
/// @param[in] resources 単体実行の描画資源。
/// @param[in] reference プロジェクト内のプレハブの相対パス。
void WarmPrefabResources(renderer::ResourceManager& resources, const std::string& reference);

/// @brief 生成と同じ取り置きから、解析済みの文書を検証中だけ借りる。更新時刻が変わっていれば読み直す。
/// @note 検証と生成が別々にファイルを読むと、走行中の生成のたびに同じファイルを 2 回開いて解析することになる。
/// @param[in] diskPath 生成要求から解決したプレハブのパス。
/// @return 読めないか解析できない場合は nullptr。呼び出し側は通常のファイル検証に戻って原因を分ける。
const toml::table* FindPrefabDocument(const std::string& diskPath);

}
