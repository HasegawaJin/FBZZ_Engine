/// @file    MeshResolver.hpp
/// @brief   メッシュ参照文字列から renderer::Mesh を引く共通処理
/// @author  Hasegawa Jin
/// @date    2026-08-26
#pragma once
#include <Engine/Api.hpp>

#include <string>

namespace fbzz::renderer {
struct Mesh;
class ResourceManager;
} // namespace fbzz::renderer

namespace fbzz::scene {

/// @brief メッシュ参照文字列を解決する。見つからなければ nullptr。
/// @note 形式: `"primitive:sphere"` → PrimitiveMesh::Sphere / `"models/foo.fbx"` → `AssetManager::Load<Model>` の mesh[0] / `"models/foo.fbx:2"` → mesh[2]
/// @note 返すのは生ポインタ。primitive は PrimitiveMesh の static キャッシュ、モデルは AssetManager が所有し続けるので呼び出し側は解放しない。
/// @note シーン読み込みに限らず、実行中の meshPath の書き換え (ScriptMeshProxy::SetMeshPath) からも解決できるよう、独立した関数にしてある。
FBZZ_ENGINE_API renderer::Mesh* ResolveMeshPath(const std::string& path, renderer::ResourceManager& resources);

} // namespace fbzz::scene
