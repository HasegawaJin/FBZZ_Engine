/// @file    MeshReference.hpp
/// @brief   解決済みのメッシュ参照を、文字列なしで引き直せる形で受け渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#pragma once
#include <Engine/Asset/AssetHandle.hpp>
#include <string>

namespace fbzz::asset { struct Model; }
namespace fbzz::renderer { struct Mesh; }

namespace fbzz::scene {

/// @brief 解決済みのメッシュ参照。モデルを所有しないので、アンロードを妨げない。
struct ResolvedMeshReference {
    asset::AssetHandle<asset::Model> model; ///< 現在値を読み出すモデルの非所有ハンドル。
    int meshIndex = 0; ///< モデル内のメッシュ番号。
};

/// @brief ResolveMeshPath が覚えている解決結果を返す。
/// @param[in] path 同じスレッドで ResolveMeshPath へ渡したばかりの参照文字列。
/// @return 解決に失敗した参照と、覚えない種類の参照 (組み込み形状など) では、モデルが無効な値。
/// @note 持ち越してよいのは AssetCacheStamp が変わるまで。変わったら ResolveMeshPath で解決し直すこと。
[[nodiscard]] ResolvedMeshReference FindMeshReference(const std::string& path);

/// @brief 解決済みの参照から、今のメッシュを引く。
/// @return モデルがアンロードされたか、番号が範囲の外なら nullptr。読み直されたモデルでは新しいメッシュ。
[[nodiscard]] renderer::Mesh* FindResolvedMesh(const ResolvedMeshReference& reference);

} // namespace fbzz::scene
