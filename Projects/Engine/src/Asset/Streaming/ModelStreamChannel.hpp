/// @file    ModelStreamChannel.hpp
/// @brief   Model / ModelAsset / MaterialAsset の非同期経路 (ワーカーで解析、メインで頂点バッファを作る)。
/// @author  Hasegawa Jin
/// @date    2026-09-19
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/Streaming/AssetStreaming.hpp>
#include <memory>

namespace fbzz::renderer {
class ResourceManager;
struct Mesh;
}

namespace fbzz::asset {

/// @brief Model (シーンが描く LOD0 の束) の経路。
/// @note 公開中の Model は差し替えない。MeshRenderer が Mesh* を raw pointer で持つため、中身を
/// @note 入れ替えると描画側が解放済みのメッシュを指す。読み直しは同期の ReloadPath / 再インポートに任せる。
[[nodiscard]] FBZZ_ENGINE_API std::shared_ptr<IAssetStreamChannel> CreateModelStreamChannel(renderer::ResourceManager& resources);

/// @brief ModelAsset (LOD 付き) の経路。品質段 n は LOD n より高品質なメッシュを常駐させない。
[[nodiscard]] FBZZ_ENGINE_API std::shared_ptr<IAssetStreamChannel> CreateModelAssetStreamChannel(renderer::ResourceManager& resources);

/// @brief MaterialAsset (.mat) の経路。参照するテクスチャを任意依存として一緒に要求する。
/// @note 任意依存なので、テクスチャが欠けても .mat 自体は完成する (描画側はテクスチャ無しで描く)。
[[nodiscard]] FBZZ_ENGINE_API std::shared_ptr<IAssetStreamChannel> CreateMaterialStreamChannel();

namespace detail {

/// @brief CPU で読み終えたメッシュの頂点と添字から、GPU バッファを作る。
/// @note 同期の .mesh の読み込みと、非同期の経路が同じ作り方を使う。
void CreateMeshBuffers(renderer::ResourceManager& resources, renderer::Mesh& mesh);

} // namespace detail

} // namespace fbzz::asset
