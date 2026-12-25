/// @file    MeshResolver.cpp
/// @brief   メッシュ参照文字列の解決
/// @author  Hasegawa Jin
/// @date    2026-08-26
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include "MeshReference.hpp"
#include "../../Asset/AssetDatabaseState.hpp"

#include <Engine/Asset/AssetCacheStamp.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <unordered_map>
#include <Engine/Asset/Model/Model.hpp>
#include <Graphics/RHI/Geometry/PrimitiveMesh.hpp>
#include <Core/Profiler/ProfileScope.hpp>

#include <cctype>
#include <string_view>

namespace fbzz::scene {
namespace {
/// @brief 同じ資源と索引の世代で解決したメッシュ参照を再利用する。
struct MeshResolutionCache {
    asset::AssetCacheStamp stamp; ///< entries を作った時点の版。indexRevision には、参照の種類に合う索引の版を入れる。
    std::unordered_map<std::string, ResolvedMeshReference> entries; ///< 参照文字列ごとの解決結果。失敗は格納しない。
};
/// @note GUID の移動追従と直接パスの探索先では索引の有効期間が異なる。
thread_local MeshResolutionCache s_guidMeshCache;
thread_local MeshResolutionCache s_directMeshCache;

/// @brief GUID を使わず、プロジェクト相対パスで .mesh を直接指す参照か。
bool IsDirectProjectMesh(const std::string& path)
{
    return path.starts_with("Assets/") && path.ends_with(".mesh");
}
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

/// @brief キャッシュから、まだ有効なメッシュを引く。モデルが失効していたらそのエントリーを消す。
renderer::Mesh* FindCachedMesh(MeshResolutionCache& cache, const std::string& path)
{
    const auto found = cache.entries.find(path);
    if (found == cache.entries.end()) {
        return nullptr;
    }
    if (auto* mesh = FindResolvedMesh(found->second)) {
        return mesh;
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

ResolvedMeshReference FindMeshReference(const std::string& path)
{
    const auto& entries = (IsDirectProjectMesh(path) ? s_directMeshCache : s_guidMeshCache).entries;
    const auto found = entries.find(path);
    return found != entries.end() ? found->second : ResolvedMeshReference{};
}

renderer::Mesh* FindResolvedMesh(const ResolvedMeshReference& reference)
{
    // アンロードは無効なハンドルになり、同じハンドルへの再読込は新しいメッシュを返す。
    const auto* model = asset::AssetManager::Get(reference.model);
    if (!model || reference.meshIndex < 0 || reference.meshIndex >= static_cast<int>(model->meshes.size())) {
        return nullptr;
    }
    return model->meshes[reference.meshIndex].get();
}

renderer::Mesh* ResolveMeshPath(const std::string& path, renderer::ResourceManager& resources)
{
    if (path.empty()) {
        return nullptr;
    }

    if (path.starts_with("primitive:")) {
        return ResolvePrimitiveMesh(path, resources);
    }

    const bool directProjectMesh = IsDirectProjectMesh(path);
    // 配置セットは .mesh を通常のプロジェクト相対パスで参照する。GUID 参照と同じように、解決結果を再利用する。
    const bool cacheReference = directProjectMesh || asset::AssetDatabase::IsGuidRef(path);
    auto& cache = directProjectMesh ? s_directMeshCache : s_guidMeshCache;
    const auto currentStamp = [&resources, directProjectMesh] {
        auto stamp = asset::AssetCacheStamp::Current(resources);
        if (directProjectMesh) {
            stamp.indexRevision = asset::detail::DirectMeshPathRevision();
        }
        return stamp;
    };
    if (cacheReference) {
        if (cache.stamp.Advance(currentStamp())) {
            cache.entries.clear();
        }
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
    if (cacheReference && cache.stamp == currentStamp() && cache.entries.size() < MAX_CACHED_REFERENCES) {
        cache.entries.insert_or_assign(path, ResolvedMeshReference{handle, meshIndex});
    }
    return model->meshes[meshIndex].get();
}

}
