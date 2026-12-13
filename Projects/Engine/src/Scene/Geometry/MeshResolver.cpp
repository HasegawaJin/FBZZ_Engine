/// @file    MeshResolver.cpp
/// @brief   メッシュ参照文字列の解決
/// @author  Hasegawa Jin
/// @date    2026-08-26
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include "../../Asset/AssetDatabaseState.hpp"

#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <unordered_map>
#include <Engine/Asset/Model/Model.hpp>
#include <Graphics/RHI/Geometry/PrimitiveMesh.hpp>
#include <Core/Profiler/ProfileScope.hpp>

#include <cctype>
#include <cstdlib>
#include <string_view>

namespace fbzz::scene {
namespace {
/// @brief 同じ資源と索引の世代で解決したメッシュ参照を再利用する。
struct MeshResolutionCache {
    struct Entry {
        asset::AssetHandle<asset::Model> model; ///< 現在値を読み出すモデルの非所有ハンドル。
        int meshIndex = 0; ///< モデル内のメッシュ添字。
    };
    uint64_t resourceOwner = 0; ///< このキャッシュを作成した資源管理者の識別子。
    renderer::ResourceEpoch resourceEpoch; ///< このキャッシュを作成した時点の資源の世代。
    uint64_t indexRevision = 0; ///< パスの解決に使ったアセット索引の版。
    int assetGeneration = -1; ///< アセットストアの世代。負値は未初期化。
    std::unordered_map<std::string, Entry> entries; ///< 参照文字列ごとの解決結果。失敗は格納しない。
    bool Matches(const renderer::ResourceManager& resources, uint64_t revision) const
    {
        return resourceOwner == resources.GetInstanceId() && resourceEpoch.IsCurrent(resources)
            && assetGeneration == asset::AssetManager::GetAssetGeneration()
            && indexRevision == revision;
    }
    void Refresh(const renderer::ResourceManager& resources, uint64_t revision)
    {
        if (Matches(resources, revision)) {
            return;
        }
        entries.clear();
        resourceOwner = resources.GetInstanceId();
        resourceEpoch = resources.Lifetime().CurrentEpoch();
        assetGeneration = asset::AssetManager::GetAssetGeneration();
        indexRevision = revision;
    }
};
/// @note GUID の移動追従と直接パスの探索先では索引の有効期間が異なる。
thread_local MeshResolutionCache s_guidMeshCache;
thread_local MeshResolutionCache s_directMeshCache;
}


namespace {

/// @brief "primitive:" で始まる組み込み形状の名前から、メッシュを返す。未知の名前は null。
renderer::Mesh* ResolvePrimitiveMesh(const std::string& path, renderer::ResourceManager& resources)
{
    if (path == "primitive:cube") {
        return renderer::PrimitiveMesh::Cube(resources);
    }
    if (path == "primitive:sphere") {
        return renderer::PrimitiveMesh::Sphere(resources, 32);
    }
    if (path == "primitive:plane") {
        return renderer::PrimitiveMesh::Plane(resources);
    }
    if (path == "primitive:quad") {
        return renderer::PrimitiveMesh::Quad(resources);
    }
    if (path == "primitive:cylinder") {
        return renderer::PrimitiveMesh::Cylinder(resources);
    }
    if (path == "primitive:cone") {
        return renderer::PrimitiveMesh::Cone(resources);
    }
    if (path == "primitive:torus") {
        return renderer::PrimitiveMesh::Torus(resources);
    }
    if (path == "primitive:capsule") {
        return renderer::PrimitiveMesh::Capsule(resources);
    }
    return nullptr;
}

/// @brief 直接 .mesh を指すパスのキャッシュを使うか。環境変数 FBZZ_MESH_PATH_CACHE=0 で無効にできる。
bool IsDirectMeshCacheEnabled()
{
    // 配置セットは .mesh を通常のプロジェクト相対パスで参照する。初回だけ正規のローダーで解決する。
    static const bool DIRECT_MESH_CACHE_ENABLED = [] {
        const char* mode = std::getenv("FBZZ_MESH_PATH_CACHE");
        return !mode || std::string_view{mode} != "0";
    }();
    return DIRECT_MESH_CACHE_ENABLED;
}

/// @brief キャッシュから、まだ有効なメッシュを引く。モデルが失効していたらそのエントリーを消す。
renderer::Mesh* FindCachedMesh(MeshResolutionCache& cache, const std::string& path)
{
    const auto found = cache.entries.find(path);
    if (found == cache.entries.end()) {
        return nullptr;
    }
    const auto entry = found->second;
    // アンロードは無効なハンドルになり、同じハンドルへの再読込は新しいメッシュを返す。
    if (auto* model = asset::AssetManager::Get(entry.model)) {
        if (entry.meshIndex >= 0 && entry.meshIndex < static_cast<int>(model->meshes.size())) {
            return model->meshes[entry.meshIndex].get();
        }
    }
    cache.entries.erase(found);
    return nullptr;
}

/// @brief パスを、ファイルのパスとメッシュ番号に分ける。
struct MeshReference {
    std::string filePath; ///< モデルのファイルのパス。
    int meshIndex = 0; ///< モデル内のメッシュ番号。
};

/// @brief "path:N" の末尾の ":N" (数字だけ) をメッシュ番号として切り出す。
MeshReference ParseMeshReference(const std::string& path)
{
    MeshReference reference{path, 0};

    // Windows のドライブ文字を誤判定しないように、最後の '/' より後ろの ':' を探す
    const size_t slashPos   = path.find_last_of('/');
    const size_t searchFrom = (slashPos != std::string::npos) ? slashPos : 0;
    const size_t colonPos   = path.find(':', searchFrom);

    if (colonPos != std::string::npos) {
        const std::string_view suffix(path.data() + colonPos + 1, path.size() - colonPos - 1);
        bool allDigits = !suffix.empty();
        for (char c : suffix) {
            if (!std::isdigit(static_cast<unsigned char>(c))) {
                allDigits = false;
                break;
            }
        }
        if (allDigits) {
            reference.filePath = path.substr(0, colonPos);
            for (char c : suffix) {
                reference.meshIndex = reference.meshIndex * 10 + (c - '0');
            }
        }
    }
    return reference;
}

} // namespace

renderer::Mesh* ResolveMeshPath(const std::string& path, renderer::ResourceManager& resources)
{
    if (path.empty()) {
        return nullptr;
    }

    if (path.starts_with("primitive:")) {
        return ResolvePrimitiveMesh(path, resources);
    }

    const bool directProjectMesh = path.starts_with("Assets/") && path.ends_with(".mesh");
    const bool cacheReference = asset::AssetDatabase::IsGuidRef(path)
        || (IsDirectMeshCacheEnabled() && directProjectMesh);
    auto& cache = directProjectMesh ? s_directMeshCache : s_guidMeshCache;
    const auto revision = [directProjectMesh] {
        return directProjectMesh ? asset::detail::DirectMeshPathRevision() : asset::AssetDatabase::Revision();
    };
    if (cacheReference) {
        cache.Refresh(resources, revision());
        if (auto* cached = FindCachedMesh(cache, path)) {
            return cached;
        }
    }

    FBZZ_PROFILE_SCOPE("ResolveMeshPath::ResolveReference");
    const MeshReference reference = ParseMeshReference(path);
    const int meshIndex = reference.meshIndex;

    const auto handle = asset::AssetManager::Load<asset::Model>(reference.filePath);
    auto* model = asset::AssetManager::Get(handle);
    if (!model) {
        return nullptr;
    }
    if (meshIndex < 0 || meshIndex >= static_cast<int>(model->meshes.size())) {
        return nullptr;
    }
    // 保持するキー数には上限を設ける。Load 中の資源コールバックで検索世代が変わる可能性がある。
    constexpr size_t MAX_CACHED_REFERENCES = 4096;
    if (cacheReference && cache.Matches(resources, revision()) && cache.entries.size() < MAX_CACHED_REFERENCES) {
        cache.entries.insert_or_assign(path, MeshResolutionCache::Entry{handle, meshIndex});
    }
    return model->meshes[meshIndex].get();
}

}
