/// @file    SceneDocument.hpp
/// @brief   解析済みの文書から、Scene を復元・追記する内部の入口。
/// @author  Hasegawa Jin
/// @date    2026-12-25
/// @note プレハブは 1 回の生成で同じ文書を 2 度読む (一時 Scene と追記)。文字列を経由すると、書き出しと 2 度の解析が生成のたびに要る。
#pragma once
#include <Engine/Reflection/References/Entity.hpp>
#include <toml++/toml.hpp>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::scene {
class Scene;
}

namespace fbzz::scene::scene_codec {

/// @brief 文書のアセット参照を、guid: の形から "Assets/..." のパスへ戻す。
/// @param[in,out] document 解析した直後の文書。コンポーネントの読み込みは、戻し終えた文書を前提にする。
void DecodeSceneAssetRefs(toml::table& document);

/// @brief アセット参照を戻し終えた文書から、Scene を復元する。
/// @param[in] document DecodeSceneAssetRefs を済ませた文書。
/// @param[in,out] resources 描画資源の管理器。null ならデータだけを復元する。
/// @param[in] sourcePath 文書の出所のパス。相対参照の解決と診断に使う。
/// @return 容量不足や復元の失敗では null。
/// @see SceneSerializer::LoadFromText 文字列から復元する公開の入口。
std::unique_ptr<Scene> RestoreDecodedScene(
    const toml::table& document, renderer::ResourceManager* resources, const std::string& sourcePath);

/// @brief アセット参照を戻し終えた断片の GameObject を、既存の Scene へ追記する。
/// @param[in,out] scene 追記先の Scene。
/// @param[in] document DecodeSceneAssetRefs を済ませた断片。
/// @param[in,out] resources 描画資源の管理器。null ならデータだけを追記する。
/// @param[out] outRoots 追加した階層のルート。
/// @return 容量不足や不正な断片なら false。
/// @see SceneSerializer::AppendObjects 文字列から追記する公開の入口。
bool AppendDecodedObjects(
    Scene& scene, const toml::table& document, renderer::ResourceManager* resources, std::vector<EntityID>& outRoots);

} // namespace fbzz::scene::scene_codec
