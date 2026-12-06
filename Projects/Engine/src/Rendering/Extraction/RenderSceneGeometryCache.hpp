/// @file    RenderSceneGeometryCache.hpp
/// @brief   抽出スレッド内で共有する静的メッシュの入力値と寿命情報。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Extraction/ViewRenderInputs.hpp>
#include <Engine/Scene/References/Entity.hpp>
#include <array>

namespace fbzz::renderer { struct Mesh; }

namespace fbzz::scene::render_extraction_detail {

/// @brief 描画中に形状が変わり得るビューでは、共有キャッシュを退役させる。
[[nodiscard]] RenderFrameGeometryCache* ResolveSharedFrameGeometry(Scene& scene, RenderFrameGeometryCache* cache);

/// @note Scene 世代とコンポーネントの寿命を照合し、メッシュは非所有の識別子として保持する。
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/mesh-drawing-pipeline-in-unreal-engine キャッシュした入力と資源の寿命。
struct StaticGeometryEntry {
    EntityID entity;
    uint64_t lifetime = 0;
    uint64_t lastExtractFrame = UINT64_MAX, lastPoseChangeFrame = UINT64_MAX;
    const renderer::Mesh* mesh = nullptr;
    std::array<uint32_t, 10> pose{};
    std::array<uint32_t, 14> meshInputs{};
    math::Matrix4 world, inverseTranspose;
    math::Vector3 center{};
    float radius = 0;
    float windPadding = 0, occluderRadius = 0;
    bool reliable = false, valid = false;
};

struct SpatialObjectIdentity {
    EntityID entity;
    uint64_t lifetime = 0;
    bool skinned = false;
    bool operator==(const SpatialObjectIdentity&) const = default;
};

/// @brief Scene 順の候補を ComponentArray の描画スロットへ対応づける登録データ。
struct StaticSceneGeometry {
    const Scene* scene = nullptr;
    uint64_t generation = 0, revision = 0;
    bool primed = false;
    bool highChangeLastBuild = false;
    uint32_t denseBuildsRemaining = 0;
    std::vector<StaticGeometryEntry> entries;
    std::shared_ptr<const std::vector<Scene::RegisteredMeshRenderer>> registrations; ///< 形状を作った Scene 登録の版。
    uint64_t spatialVersion = 0;
    std::vector<SpatialObjectIdentity> spatialObjects;
};

/// @note マテリアルなどのコールバックをまたいで戻り値を保持しない。再入した抽出がスロットを更新し得る。
[[nodiscard]] StaticSceneGeometry* FindStaticGeometry(Scene& scene, bool create);

/// @brief 登録・削除・並び替え後の初回に、描画候補の格納位置と寿命を確定する。
/// @note Component のポインターは保持しない。抽出の間は Scene の構造を変更しない。

}
