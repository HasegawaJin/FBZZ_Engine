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

/// @brief この描画環境で準備し、ファイルの更新時刻が一致する文書を検証中だけ借りる。
/// @param[in] resources 現在のシーンの描画資源。
/// @param[in] diskPath 生成要求から解決したプレハブのパス。
/// @return 未準備、変更、削除の場合は nullptr。呼び出し側は通常のファイル検証に戻る。
const toml::table* FindWarmPrefab(const renderer::ResourceManager* resources, const std::string& diskPath);

}
