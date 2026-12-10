/// @file    RenderSceneGeometry.cpp
/// @brief   Scene 順にメッシュと境界を抽出し、空間更新履歴とともに公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "RenderSceneExtraction.hpp"
#include "RenderSceneGeometryCache.hpp"
#include "RenderSceneSkinningGeometry.hpp"
#include "../Passes/Geometry/SceneGeometryPasses.hpp"

#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Rendering/Extension/RenderExtensionRegistry.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Water/WaterfallComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/RHI/Geometry/MeshletGeometry.hpp>
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <utility>


namespace fbzz::scene {

namespace render_extraction_detail {

namespace {

/// 空間更新 (境界の変更記録) の版番号の発行元。複数の抽出スレッドが同時に静的キャッシュを作り直しうるので atomic にしている。
/// 用語: atomic は、複数スレッドが同時に触っても途中の値が見えず、更新が取りこぼされない変数。
/// 番号は互いに区別できれば足り、ほかのデータの可視性を担わないので、メモリオーダーは relaxed (その変数自体の原子性だけを保証する最も軽い指定) で足りる。
/// @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
std::atomic<uint64_t> s_spatialUpdateVersion{0};

uint64_t NextSpatialUpdateVersion()
{
    // 呼ばれるスレッド: 静的キャッシュを作り直す抽出スレッド (複数同時に来うる)。
    // 版を 1 つ進めて返すが、上限 (UINT64_MAX) に達したら 0 を返して「版なし」と扱う。fetch_add だと上限を超えて 0 へ巻き戻り、古い版と衝突しかねないので、上限で止まる CAS のループにしている。
    // 用語: compare_exchange_weak は「いまの値が version のままなら version+1 に置き換える。違えば version を最新値に直して失敗を返す」不可分な操作。失敗したら読み直しからやり直す。
    // weak 版は理由なく失敗することがあるが、ループで再試行するので問題ない。値は増える一方なので、A→B→A と戻って変化に気付けない ABA 問題も起きない。
    // @see https://en.cppreference.com/w/cpp/atomic/atomic/compare_exchange std::atomic::compare_exchange_weak
    auto version = s_spatialUpdateVersion.load(std::memory_order_relaxed);
    while (version != UINT64_MAX) {
        if (s_spatialUpdateVersion.compare_exchange_weak(version, version + 1, std::memory_order_relaxed)) {
            return version + 1;
        }
    }
    return 0;
}

/// @note 静的キャッシュの再構築時に境界変更を記録し、スキン付きとキャッシュ外の境界は常に変更扱いとする。
/// @note 個体の追加順で寿命を照合するため、公開後に境界を再走査する必要がない。
class SpatialUpdateBuilder {
public:
    explicit SpatialUpdateBuilder(StaticSceneGeometry& cache) : m_cache(cache)
    {
        const char* mode = std::getenv("FBZZ_MESH_SPATIAL_PRODUCER");
        if (!mode || std::strcmp(mode, "journal") != 0) {
            m_cache.spatialVersion = 0;
            m_cache.spatialObjects.clear();
            return;
        }
        const uint64_t version = NextSpatialUpdateVersion();
        if (version == 0) {
            m_cache.spatialVersion = 0;
            m_cache.spatialObjects.clear();
            return;
        }
        m_update.emplace();
        m_update->version = version;
        m_update->baseVersion = m_cache.spatialVersion;
        m_update->fullReplacement = m_cache.spatialVersion == 0;
    }

    bool Enabled() const { return m_update.has_value(); }

    void Append(EntityID entity, uint64_t lifetime, bool skinned, bool boundsChanged)
    {
        if (!m_update) {
            return;
        }
        const size_t ordinal = m_update->objectCount++;
        const SpatialObjectIdentity identity{entity, lifetime, skinned};
        if (ordinal == m_cache.spatialObjects.size()) {
            m_cache.spatialObjects.push_back(identity);
            m_update->fullReplacement = true;
        } else if (m_cache.spatialObjects[ordinal] != identity) {
            m_cache.spatialObjects[ordinal] = identity;
            m_update->fullReplacement = true;
        }
        if (boundsChanged && ordinal <= UINT32_MAX) {
            m_update->changedObjectOrdinals.push_back(static_cast<uint32_t>(ordinal));
        }
    }

    std::optional<renderer::RenderSpatialUpdate> Finish()
    {
        if (!m_update) {
            return std::nullopt;
        }
        if (m_update->objectCount != m_cache.spatialObjects.size()) {
            m_cache.spatialObjects.resize(m_update->objectCount);
            m_update->fullReplacement = true;
        }
        if (m_update->objectCount > UINT32_MAX) {
            m_cache.spatialVersion = 0;
            return std::nullopt;
        }
        if (m_update->fullReplacement) {
            m_update->baseVersion = 0;
        }
        m_cache.spatialVersion = m_update->version;
        return std::move(m_update);
    }
private:
    StaticSceneGeometry& m_cache;
    std::optional<renderer::RenderSpatialUpdate> m_update;
};

std::array<uint32_t, 10> StaticPoseInputs(const Transform& transform)
{
    const auto& worldPosition = transform.worldPosition;
    const auto& worldRotation = transform.worldRotation;
    const auto& worldScale = transform.worldScale;
    const std::array<float, 10> pose{ worldPosition.x, worldPosition.y, worldPosition.z,
        worldRotation.x, worldRotation.y, worldRotation.z, worldRotation.w, worldScale.x, worldScale.y, worldScale.z };
    return std::bit_cast<std::array<uint32_t, 10>>(pose);
}

std::array<uint32_t, 14> StaticMeshInputs(const renderer::Mesh& mesh)
{
    const auto& boundsCenter = mesh.boundsCenter;
    const auto& boundsExtents = mesh.boundsExtents;
    return {mesh.vertexBuffer.id, mesh.vertexBuffer.gen, mesh.indexBuffer.id, mesh.indexBuffer.gen,
        mesh.vertexCount, mesh.indexCount, std::bit_cast<uint32_t>(boundsCenter.x), std::bit_cast<uint32_t>(boundsCenter.y),
        std::bit_cast<uint32_t>(boundsCenter.z), std::bit_cast<uint32_t>(mesh.boundsRadius),
        std::bit_cast<uint32_t>(boundsExtents.x), std::bit_cast<uint32_t>(boundsExtents.y), std::bit_cast<uint32_t>(boundsExtents.z),
        std::bit_cast<uint32_t>(mesh.occlusionRadius)};
}

uint64_t EntityKey(EntityID id)
{
    return (static_cast<uint64_t>(id.index) << 32) | id.generation;
}

struct RayLodSelection {
    bool visible = false;
    bool ambiguous = false;
    uint64_t group = 0;
};

/// @note LOD0 は全ビュー共通の正本。GUID fallback は Raster と同じで、カメラ・crossfade は参照しない。
std::unordered_map<uint64_t, RayLodSelection> CollectRayLodRenderers(Scene& scene,
    std::vector<UnresolvedLodSource>& diagnostics)
{
    std::unordered_map<uint64_t, RayLodSelection> result;
    for (EntityID id : scene.GetEntities<LODGroupComponent>()) {
        const auto* group = scene.GetComponent<LODGroupComponent>(id);
        const auto* owner = scene.GetGameObject(id);
        if (!group || !group->enabled || !owner || !owner->activeInHierarchy()) {
            continue;
        }
        bool canonicalMissing = false;
        for (size_t levelIndex = 0; levelIndex < group->levels.size(); ++levelIndex) {
            const auto& level = group->levels[levelIndex];
            for (const auto& reference : level.renderers) {
                EntityID renderer = reference.entity;
                if (!scene.IsValid(renderer) && !reference.instanceId.empty()) {
                    if (const auto* resolved = scene.FindByGuid(reference.instanceId)) {
                        renderer = resolved->GetID();
                    }
                }
                if (!scene.IsValid(renderer)) {
                    canonicalMissing |= levelIndex == 0;
                    continue;
                }
                const auto* target = scene.GetGameObject(renderer);
                canonicalMissing |= levelIndex == 0 && (!target
                    || (!scene.GetComponent<MeshRenderer>(renderer) && !scene.GetComponent<SkinnedMeshRenderer>(renderer)));
                const auto [found, inserted] = result.emplace(EntityKey(renderer),
                    RayLodSelection{levelIndex == 0, false, EntityKey(id)});
                if (!inserted) {
                    found->second.visible |= levelIndex == 0;
                    found->second.ambiguous |= found->second.group != EntityKey(id);
                }
            }
        }
        // 未解決の canonical renderer の layer は証明できず、下位 LOD の layer で除外しない。
        if (canonicalMissing) {
            diagnostics.push_back({id.index, id.generation, UINT32_MAX});
        }
    }
    return result;
}

template<typename T>
math::Matrix4 AdvanceWorld(T& component, const math::Matrix4& world, uint64_t frameStamp)
{
    if (component.prevWorldFrame != frameStamp) {
        component.prevWorldMatrix = frameStamp > 0 && component.prevWorldFrame == frameStamp - 1
            ? component.worldMatrixSnapshot : world;
        component.worldMatrixSnapshot = world;
        component.prevWorldFrame = frameStamp;
    }
    return component.prevWorldMatrix;
}

template<typename T>
renderer::RenderObject ExtractObject(GameObject& owner, T& component, uint64_t frameStamp,
    const math::Matrix4& world, const math::Matrix4& inverseTranspose)
{
    renderer::RenderObject object;
    object.sourceIndex = owner.GetID().index;
    object.sourceGeneration = owner.GetID().generation;
    object.layer = static_cast<uint32_t>(owner.layer);
    object.world = world;
    object.worldInvTranspose = inverseTranspose;
    object.previousWorld = AdvanceWorld(component, object.world, frameStamp);
    object.sortPosition = owner.transform.position;
    object.castShadows = component.castShadows;
    object.lodVisible = component.lodVisible;
    object.lodDither = component.lodDither;
    if constexpr (std::is_same_v<T, MeshRenderer>) {
        if (const auto* part = owner.GetComponent<WaterfallPart>()) {
            object.waterfallFarIndexStart = part->farIndexStart;
            object.sortPosition = owner.transform.worldPosition;
        }
    }
    return object;
}

template<typename T>
renderer::RenderObject ExtractObject(GameObject& owner, T& component, uint64_t frameStamp)
{
    const auto world = owner.transform.GetWorldMatrix();
    return ExtractObject(owner, component, frameStamp, world, math::Matrix4::InverseTransposeAffine(world));
}

float WorldOccluderRadius(const math::Matrix4& world, float localRadius)
{
    // TRS の最小軸長を掛けると、負や不均一なスケールでも内接球を形状内に保てる。
    const float sx = math::Vector3{world.m[0][0], world.m[1][0], world.m[2][0]}.Length();
    const float sy = math::Vector3{world.m[0][1], world.m[1][1], world.m[2][1]}.Length();
    const float sz = math::Vector3{world.m[0][2], world.m[1][2], world.m[2][2]}.Length();
    return localRadius > 0.0f ? localRadius * (std::min)({sx, sy, sz}) : 0.0f;
}


}

renderer::RenderMeshItem ExtractMesh(const math::Matrix4& world, float maximumScale, const renderer::Mesh& mesh)
{
    renderer::RenderMeshItem output;
    auto& item = output.EditGeometry();
    item.vertexBuffer = mesh.vertexBuffer;
    item.skinningVertexBuffer = mesh.vertexBuffer;
    item.indexBuffer = mesh.indexBuffer;
    item.indexCount = mesh.indexCount;
    item.vertexCount = mesh.vertexCount;
    item.clusterLod = mesh.ClusterLod();
    item.vertexStride = mesh.isSkinned ? sizeof(renderer::SkinnedVertex) : sizeof(renderer::Vertex);
    item.reliableOccluder = IsReliableOccluder(mesh);
    const auto bounds = ComputeWorldBounds(world, maximumScale, mesh);
    item.boundsCenter = bounds.center;
    item.boundsRadius = mesh.boundsRadius > 0.0f ? bounds.radius : 0.0f;
    item.occluderRadius = WorldOccluderRadius(world, mesh.occlusionRadius);
    return output;
}

/// @note メッシュ解決のコールバックが姿勢を書き換え得るため、解決後に現在の姿勢を読む。
renderer::RenderMeshItem ExtractMesh(GameObject& owner, const renderer::Mesh& mesh)
{
    const math::Matrix4 world = owner.transform.GetWorldMatrix();
    return ExtractMesh(world, ComputeWorldBoundsScale(world), mesh);
}

namespace {

/// @brief 共有メッシュ入力から中間の個体配列を経由せず描画項目を追加する。
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/overview-of-mass-entity-in-unreal-engine Shared Fragments
class DenseGeometryBatch {
public:
    DenseGeometryBatch(renderer::RenderInputs& output, size_t hint) : m_output(output)
    {
        m_output.geometry.EditObjects().reserve(hint);
        m_output.items.reserve(hint);
        m_meshes.reserve(32);
    }
    void MarkMovingGeometry()
    {
        if (m_movingSeen) {
            return;
        }
        m_movingSeen = true;
        FBZZ_PROFILE_MARKER("RenderSceneExtractor::MovingGeometry");
    }
    void MarkExistingChange() { ++m_existingChanges; }
    size_t ExistingChanges() const { return m_existingChanges; }
    renderer::RenderMeshGeometry& Append(const renderer::Mesh& mesh, const math::Matrix4& world, float maximumScale)
    {
        if (m_lastMesh != &mesh) {
            auto [found, inserted] = m_meshIndices.try_emplace(&mesh, m_meshes.size());
            if (inserted) m_meshes.push_back({mesh.vertexBuffer, mesh.indexBuffer, mesh.vertexCount, mesh.indexCount,
                mesh.isSkinned ? sizeof(renderer::SkinnedVertex) : sizeof(renderer::Vertex),
                mesh.boundsCenter, mesh.boundsRadius, mesh.occlusionRadius, IsReliableOccluder(mesh), mesh.ClusterLod()});
            m_lastMesh = &mesh;
            m_lastIndex = found->second;
        }
        const auto& shared = m_meshes[m_lastIndex];
        auto& item = AppendGeometry();
        item.vertexBuffer = shared.vertices;
        item.indexBuffer = shared.indices;
        item.skinningVertexBuffer = shared.vertices;
        item.vertexCount = shared.vertexCount;
        item.indexCount = shared.indexCount;
        item.clusterLod = shared.clusterLod;
        item.vertexStride = static_cast<uint32_t>(shared.stride);
        item.reliableOccluder = shared.reliable;
        const auto& c = shared.center;
        item.boundsCenter = {
            world.m[0][0]*c.x + world.m[0][1]*c.y + world.m[0][2]*c.z + world.m[0][3],
            world.m[1][0]*c.x + world.m[1][1]*c.y + world.m[1][2]*c.z + world.m[1][3],
            world.m[2][0]*c.x + world.m[2][1]*c.y + world.m[2][2]*c.z + world.m[2][3]};
        item.boundsRadius = shared.radius > 0.0f ? shared.radius * maximumScale + 0.0f : 0.0f;
        item.occluderRadius = WorldOccluderRadius(world, shared.occlusionRadius);
        return item;
    }

    renderer::RenderMeshGeometry& AppendGeometry()
    {
        // 呼ばれるスレッド: 抽出を実行するスレッド 1 本だけ (このバッチは 1 回の抽出ごとに作る一時オブジェクトで、スレッドをまたいで共有しない。ロックは無い)。
        // 形状を 128 件ずつの共有ブロックへまとめて確保する。1 件ずつ new するより確保回数が減る。ブロックが埋まったら新しいブロックへ移る。
        // 寿命: 下の SetGeometry へ渡す {m_geometry, &geometry} は、ブロック全体の所有権を共有しつつ中の 1 要素を指す shared_ptr (別名コンストラクター)。
        // 描画側の別スレッドが最後の項目を手放すまでブロックは生き続けるので、抽出側がバッチを破棄しても、参照しているスレッドの読み取りは安全。
        // ブロックの要素は、このあと項目へ渡して公開するまで、このスレッドだけが書く。公開後は書き換えない約束。
        // @see https://en.cppreference.com/w/cpp/memory/shared_ptr/shared_ptr std::shared_ptr のエイリアシングコンストラクター
        if (!m_geometry || m_geometry->used == m_geometry->items.size()) {
            m_geometry = std::make_shared<GeometryBlock>();
        }
        auto& geometry = m_geometry->items[m_geometry->used++];
        m_output.items.emplace_back().SetGeometry({m_geometry, &geometry});
        return geometry;
    }
private:
    struct SharedMeshFragment {
        renderer::ResourceHandle<renderer::BufferTag> vertices, indices;
        uint32_t vertexCount, indexCount;
        size_t stride;
        math::Vector3 center;
        float radius;
        float occlusionRadius;
        bool reliable;
        std::shared_ptr<const renderer::MeshletClusterData> clusterLod;
    };
    renderer::RenderInputs& m_output;
    struct GeometryBlock {
        std::array<renderer::RenderMeshGeometry, 128> items; ///< 同じ確保領域にまとめるメッシュ形状。
        size_t used = 0; ///< 使用済みの行数。
    };
    std::shared_ptr<GeometryBlock> m_geometry; ///< 追加先の共有ブロック。
    std::vector<SharedMeshFragment> m_meshes;
    std::unordered_map<const renderer::Mesh*, size_t> m_meshIndices;
    const renderer::Mesh* m_lastMesh = nullptr;
    size_t m_lastIndex = 0;
    bool m_movingSeen = false;
    size_t m_existingChanges = 0;
};

/// @brief 静的メッシュの抽出先。出力・形状バッチ・収集フレームをまとめる。
struct StaticExtractionSink {
    renderer::RenderInputs& output;        ///< 描画項目と物体の追加先。
    DenseGeometryBatch& denseGeometry;     ///< 形状を共有ブロックへ追加するバッチ。
    uint64_t frameStamp;                   ///< 収集フレームの識別子。
};

/// @note 初回や連続移動時は、行列を永続キャッシュへ書き戻さない。
/// @see https://learn.microsoft.com/en-us/cpp/cpp/inline-functions-cpp 構造体を値で返す補助処理のインライン化に使う __forceinline。
__forceinline renderer::RenderObject ExtractUncachedStaticObject(GameObject& owner, MeshRenderer& component,
    const StaticExtractionSink& sink)
{
    auto& output = sink.output;
    auto object = ExtractObject(owner, component, sink.frameStamp);
    object.firstItem = static_cast<uint32_t>(output.items.size());
    auto& item = sink.denseGeometry.Append(*component.mesh, object.world, ComputeWorldBoundsScale(object.world));
    const float windPadding = ComputeLeafWindBoundsPadding(owner, 1);
    object.leafWindBoundsPadding = windPadding;
    if (windPadding < 0.0f) {
        item.boundsRadius = 0.0f;
    } else if (item.boundsRadius > 0.0f) {
        item.boundsRadius += windPadding;
    }
    if (windPadding != 0.0f) {
        item.occluderRadius = 0.0f;
    }
    object.boundsCenter = item.boundsCenter;
    object.boundsRadius = item.boundsRadius;
    object.itemCount = 1;
    item.objectIndex = static_cast<uint32_t>(output.Objects().size());
    return object;
}

/// @brief 静的キャッシュ 1 行を作り直す入力。
struct StaticEntryKey {
    EntityID entity;                          ///< 所有する個体。
    uint64_t lifetime;                        ///< メッシュコンポーネントの寿命番号。
    std::array<uint32_t, 10> pose;            ///< ワールド姿勢のビット列。
    std::array<uint32_t, 14> meshInputs;      ///< メッシュ境界・バッファのビット列。
    float windPadding;                        ///< 葉の風による境界の余白。
};

/// @brief 姿勢が連続して変わっているメッシュか。次の抽出から行列を永続キャッシュへ書き戻さない。
bool IsContinuousPoseChange(const StaticGeometryEntry& cached, bool sameMeshComponent, bool poseChanged,
    bool firstExtractionThisFrame, uint64_t frameStamp)
{
    return sameMeshComponent && poseChanged && firstExtractionThisFrame && frameStamp > 0
        && cached.lastPoseChangeFrame == frameStamp - 1;
}

/// @brief 静的キャッシュ 1 行を現在の姿勢・メッシュから作り直す。
void RebuildStaticGeometryEntry(StaticGeometryEntry& cachedGeometry, GameObject& owner, const MeshRenderer& component,
    const StaticEntryKey& key)
{
    cachedGeometry.entity = key.entity;
    cachedGeometry.lifetime = key.lifetime;
    cachedGeometry.mesh = component.mesh;
    cachedGeometry.pose = key.pose;
    cachedGeometry.meshInputs = key.meshInputs;
    cachedGeometry.windPadding = key.windPadding;
    cachedGeometry.world = owner.transform.GetWorldMatrix();
    cachedGeometry.inverseTranspose = math::Matrix4::InverseTransposeAffine(cachedGeometry.world);
    const auto bounds = ComputeWorldBounds(cachedGeometry.world, ComputeWorldBoundsScale(cachedGeometry.world), *component.mesh);
    cachedGeometry.center = bounds.center;
    cachedGeometry.radius = component.mesh->boundsRadius > 0.0f && key.windPadding >= 0.0f ? bounds.radius + key.windPadding : 0.0f;
    cachedGeometry.occluderRadius = key.windPadding == 0.0f ? WorldOccluderRadius(cachedGeometry.world, component.mesh->occlusionRadius) : 0.0f;
    cachedGeometry.reliable = IsReliableOccluder(*component.mesh);
    cachedGeometry.valid = true;
}

/// @brief 有効なキャッシュ行から、物体と描画項目を 1 つ追加する。
renderer::RenderObject AppendCachedStaticObject(const StaticGeometryEntry& cachedGeometry, GameObject& owner,
    MeshRenderer& component, const StaticExtractionSink& sink)
{
    auto& output = sink.output;
    auto object = ExtractObject(owner, component, sink.frameStamp, cachedGeometry.world, cachedGeometry.inverseTranspose);
    object.firstItem = static_cast<uint32_t>(output.items.size());
    object.itemCount = 1;
    object.boundsCenter = cachedGeometry.center;
    object.boundsRadius = cachedGeometry.radius;
    object.leafWindBoundsPadding = cachedGeometry.windPadding;
    auto& item = sink.denseGeometry.AppendGeometry();
    item.objectIndex = static_cast<uint32_t>(output.Objects().size());
    item.vertexBuffer = item.skinningVertexBuffer = component.mesh->vertexBuffer;
    item.indexBuffer = component.mesh->indexBuffer;
    item.vertexCount = component.mesh->vertexCount;
    item.indexCount = component.mesh->indexCount;
    item.clusterLod = component.mesh->ClusterLod();
    item.vertexStride = sizeof(renderer::Vertex);
    item.boundsCenter = cachedGeometry.center;
    item.boundsRadius = cachedGeometry.radius;
    item.reliableOccluder = cachedGeometry.reliable;
    item.occluderRadius = cachedGeometry.occluderRadius;
    return object;
}

/// @note 通知は同フレームの共有を失効させ、行列と境界の再計算は現在の入力値で決める。
/// @see https://github.com/godotengine/godot/blob/master/servers/rendering/renderer_scene_cull.h インスタンス依存の変更通知。
renderer::RenderObject ExtractStaticObject(const Scene::RegisteredMeshRenderer& registration, StaticSceneGeometry& cache,
    GameObject& owner, MeshRenderer& component, const StaticExtractionSink& sink, bool& boundsChanged)
{
    boundsChanged = false;
    const auto entity = owner.GetID();
    const uint64_t frameStamp = sink.frameStamp;
    auto& denseGeometry = sink.denseGeometry;
    // Component の格納位置は有効状態や Scene の表示順で変わらない。
    const size_t denseComponentIndex = registration.meshIndex;
    if (denseComponentIndex >= cache.entries.size()) {
        cache.entries.resize(denseComponentIndex + 1);
    }
    auto& cachedGeometry = cache.entries[denseComponentIndex];
    const auto componentLifetime = registration.meshLifetime;
    const auto poseInputs = StaticPoseInputs(owner.transform);
    const bool sameMeshComponent = cachedGeometry.entity == entity && cachedGeometry.lifetime == componentLifetime && cachedGeometry.mesh == component.mesh;
    const bool poseChanged = cachedGeometry.pose != poseInputs;
    const bool firstExtractionThisFrame = cachedGeometry.lastExtractFrame != frameStamp;
    cachedGeometry.lastExtractFrame = frameStamp;
    if (IsContinuousPoseChange(cachedGeometry, sameMeshComponent, poseChanged, firstExtractionThisFrame, frameStamp)) {
        boundsChanged = true;
        cachedGeometry.pose = poseInputs;
        cachedGeometry.lastPoseChangeFrame = frameStamp;
        cachedGeometry.valid = false;
        denseGeometry.MarkExistingChange();
        denseGeometry.MarkMovingGeometry();
        return ExtractUncachedStaticObject(owner, component, sink);
    }
    if (!sameMeshComponent) {
        cachedGeometry.lastPoseChangeFrame = UINT64_MAX;
    } else if (poseChanged) {
        cachedGeometry.lastPoseChangeFrame = frameStamp;
    }
    const auto meshInputs = StaticMeshInputs(*component.mesh);
    const float windPadding = ComputeLeafWindBoundsPadding(owner, 1);
    const bool reusableBounds = cachedGeometry.valid && sameMeshComponent && !poseChanged
        && cachedGeometry.meshInputs == meshInputs && cachedGeometry.windPadding == windPadding;
    if (!reusableBounds) {
        boundsChanged = true;
        if (cachedGeometry.entity.IsValid()) {
            denseGeometry.MarkExistingChange();
        }
        std::optional<profiler::ProfileScope> rebuildProfile;
        if (profiler::Profiler::IsEnabled()) rebuildProfile.emplace(
            profiler::ProfilerMarker("RenderSceneExtractor::StaticGeometryRebuild"));
        RebuildStaticGeometryEntry(cachedGeometry, owner, component,
            { entity, componentLifetime, poseInputs, meshInputs, windPadding });
    }
    return AppendCachedStaticObject(cachedGeometry, owner, component, sink);
}

/// @brief 色の適格判定 (MaterialComponent が無いか有効) を物体へ書く。1 つの所有者で 1 回だけ読む。
class ColorEligibility {
public:
    ColorEligibility(bool fuse, GameObject& owner) : m_fuse(fuse), m_owner(owner) {}

    /// @brief 融合が有効なら、所有者の材質コンポーネントの有効状態を物体へ書く。
    void Apply(renderer::RenderObject& object)
    {
        if (!m_fuse) {
            return;
        }
        if (!m_value.has_value()) {
            const auto* material = m_owner.GetComponent<MaterialComponent>();
            m_value = !material || material->enabled;
        }
        object.colorEligible = *m_value;
    }

private:
    bool m_fuse;                    ///< 色の適格判定を走査へ融合するか。
    GameObject& m_owner;            ///< 判定の元になる所有者。
    std::optional<bool> m_value;    ///< 読み取り済みの判定結果。
};

using RayLodMap = std::unordered_map<uint64_t, RayLodSelection>;
using StaticMeshSpan = decltype(detail::ComponentStorageAccess<MeshRenderer>::Get(std::declval<Scene&>()).Data());
using SkinnedMeshSpan = decltype(detail::ComponentStorageAccess<SkinnedMeshRenderer>::Get(std::declval<Scene&>()).Data());

/// @brief Scene 順に登録された物体を走査し、静的メッシュとスキンメッシュを RenderObject へ変換する。
class MeshInputCollector {
public:
    MeshInputCollector(renderer::RenderInputs& output, Scene& scene, uint64_t frameStamp,
        const GeometryBuildOptions& options, const RayLodMap& rayLodRenderers)
        : m_output(output), m_scene(scene), m_frameStamp(frameStamp), m_options(options),
          m_fuseColorEligibility(options.fuseColorEligibility && !options.extractItemMaterialState),
          m_rayLodRenderers(rayLodRenderers),
          m_staticGeometry(*FindStaticGeometry(scene, true)),
          m_registrations(scene.AcquireMeshRegistrations()),
          m_denseGeometry(output, m_registrations->size()),
          m_objects(output.geometry.EditObjects()),
          m_spatialUpdates(m_staticGeometry),
          m_staticMeshes(detail::ComponentStorageAccess<MeshRenderer>::Get(scene).Data()),
          m_skinnedMeshes(detail::ComponentStorageAccess<SkinnedMeshRenderer>::Get(scene).Data())
    {
        // 静的形状の再利用方針: 初回と密な再構築の間は全件を作り直し、準備済みなら前回のキャッシュを使う。
        // 再利用するときはキャッシュの大きさをメッシュ数へそろえる。
        const bool useDenseFallback = m_staticGeometry.primed && m_staticGeometry.denseBuildsRemaining > 0;
        if (useDenseFallback) {
            --m_staticGeometry.denseBuildsRemaining;
            FBZZ_PROFILE_MARKER("RenderSceneExtractor::DenseGeometryFallback");
        } else if (!m_staticGeometry.primed) {
            FBZZ_PROFILE_MARKER("RenderSceneExtractor::ColdGeometry");
        }
        m_reuseStaticGeometry = m_staticGeometry.primed && !useDenseFallback;
        if (m_reuseStaticGeometry) {
            FitStaticEntries(m_staticMeshes.size());
        }
    }

    /// @brief 登録された物体ごとに、非アクティブを除いて静的メッシュとスキンメッシュを変換する。
    void Collect(SkinnedObjectRange* skinnedObjects)
    {
        for (const auto& registration : *m_registrations) {
            auto* source = m_scene.GetGameObject(registration.entity);
            if (!source) {
                continue;
            }
            auto& owner = *source;
            if (!owner.activeInHierarchy()) {
                continue;
            }
            ColorEligibility color(m_fuseColorEligibility, owner);
            CollectStaticObject(registration, owner, color);
            CollectSkinnedObject(registration, owner, color, skinnedObjects);
        }
    }

    /// @brief 走査後の更新: 静的形状を準備済みにし、空間更新と登録の写しを確定してリビジョンを返す。
    std::optional<renderer::RenderSpatialUpdate> Finish(uint64_t* staticGeometryRevision)
    {
        if (m_reuseStaticGeometry) {
            // 単発のテレポートを除外するため、変更が多い抽出が連続したときだけ一時的に追跡を省く。
            const bool highChange = m_staticObjectCount >= 64
                && m_denseGeometry.ExistingChanges() >= m_staticObjectCount - m_staticObjectCount / 4;
            if (highChange && m_staticGeometry.highChangeLastBuild) {
                m_staticGeometry.denseBuildsRemaining = 16;
                m_staticGeometry.highChangeLastBuild = false;
            } else {
                m_staticGeometry.highChangeLastBuild = highChange;
            }
        }
        m_staticGeometry.primed = true;
        auto update = m_spatialUpdates.Finish();
        m_staticGeometry.registrations = m_registrations;
        if (staticGeometryRevision) {
            *staticGeometryRevision = m_staticGeometry.revision;
        }
        return update;
    }

private:
    void FitStaticEntries(size_t meshCount)
    {
        auto& entries = m_staticGeometry.entries;
        if (entries.size() > meshCount) {
            entries.resize(meshCount);
        }
        if (entries.capacity() < meshCount) {
            entries.reserve(meshCount);
        }
    }

    /// @brief レイトレーシング用の LOD 選択結果を物体へ写す。
    void ApplyRayLod(renderer::RenderObject& object, const GameObject& owner) const
    {
        if (const auto lod = m_rayLodRenderers.find(EntityKey(owner.GetID())); lod != m_rayLodRenderers.end()) {
            object.lodZeroVisible = lod->second.visible;
            object.lodSelectionCameraIndependent = lod->second.ambiguous;
        }
    }

    /// @brief 静的影のベイク対象か判定し、対象なら物体番号を記録する。
    void MarkShadowBakeStatic(renderer::RenderObject& object, const GameObject& owner)
    {
        if (!m_options.rayTracingInputs && !m_rasterShadowBakeLodRenderers) {
            std::vector<UnresolvedLodSource> unusedDiagnostics;
            m_rasterShadowBakeLodRenderers = CollectRayLodRenderers(m_scene, unusedDiagnostics);
        }
        const auto& shadowBakeLodRenderers = m_options.rayTracingInputs ? m_rayLodRenderers : *m_rasterShadowBakeLodRenderers;
        object.shadowBakeStatic = !shadowBakeLodRenderers.contains(EntityKey(owner.GetID()));
        if (object.shadowBakeStatic) {
            m_output.EditView().shadowBakeMeshObjects.push_back(static_cast<uint32_t>(m_objects.size()));
        }
    }

    void CollectStaticObject(const Scene::RegisteredMeshRenderer& registration, GameObject& owner, ColorEligibility& color)
    {
        auto* meshRenderer = registration.meshIndex != UINT32_MAX ? &m_staticMeshes[registration.meshIndex] : nullptr;
        if (meshRenderer && meshRenderer->enabled && meshRenderer->mesh && !meshRenderer->mesh->isSkinned) {
            AppendStaticObject(registration, owner, *meshRenderer, color);
        } else if (m_reuseStaticGeometry && meshRenderer && meshRenderer->enabled) {
            // メッシュの解除やスキン付きへの切り替えを観測したら、静的形状の再利用を打ち切る。
            const size_t slot = registration.meshIndex;
            if (slot < m_staticGeometry.entries.size()) {
                m_staticGeometry.entries[slot].entity = EntityID::INVALID;
            }
        }
    }

    void AppendStaticObject(const Scene::RegisteredMeshRenderer& registration, GameObject& owner,
        MeshRenderer& meshRenderer, ColorEligibility& color)
    {
        const StaticExtractionSink sink{ m_output, m_denseGeometry, m_frameStamp };
        bool boundsChanged = true;
        auto object = m_reuseStaticGeometry
            ? ExtractStaticObject(registration, m_staticGeometry, owner, meshRenderer, sink, boundsChanged)
            : ExtractUncachedStaticObject(owner, meshRenderer, sink);
        ++m_staticObjectCount;
        ApplyRayLod(object, owner);
        if (meshRenderer.bakeStaticShadow) {
            MarkShadowBakeStatic(object, owner);
        }
        if (m_spatialUpdates.Enabled()) {
            m_spatialUpdates.Append(registration.entity, registration.meshLifetime, false, boundsChanged);
        }
        color.Apply(object);
        m_objects.push_back(object);
    }

    /// @brief スキンメッシュの全サブメッシュで共有する姿勢を使い、描画項目を追加する。
    void AppendSkinnedItems(SkinnedMeshRenderer& skinnedRenderer, const renderer::RenderObject& object, float maximumScale)
    {
        for (size_t slot = 0; slot < skinnedRenderer.SubmeshCount(); ++slot) {
            const auto* mesh = skinnedRenderer.SubmeshMesh(slot);
            if (!mesh) {
                continue;
            }
            auto& item = m_denseGeometry.Append(*mesh, object.world, maximumScale);
            item.objectIndex = static_cast<uint32_t>(m_objects.size());
            item.materialSlot = static_cast<uint32_t>(slot);
            item.sourceSubmesh = skinnedRenderer.SubmeshAt(slot);
            item.skinningVertexBuffer = skinnedRenderer.ResolveSlotVertexBuffer(slot, mesh->vertexBuffer);
            // 古いフレームやモーフ対象に残った GPU 出力を再利用しない。
            if (skinnedRenderer.gpuSkinningFrame == m_frameStamp && skinnedRenderer.skinnedBufferModel == skinnedRenderer.model) {
                item.deformedVertexBuffer = skinnedRenderer.ResolveSlotSkinnedVertexBuffer(slot);
            }
        }
    }

    /// @brief スキンメッシュ: 姿勢を 1 度だけ評価し、全サブメッシュで共有して描画項目を追加する。
    void CollectSkinnedObject(const Scene::RegisteredMeshRenderer& registration, GameObject& owner,
        ColorEligibility& color, SkinnedObjectRange* skinnedObjects)
    {
        auto* skinnedRenderer = registration.skinIndex != UINT32_MAX ? &m_skinnedMeshes[registration.skinIndex] : nullptr;
        if (!skinnedRenderer || !skinnedRenderer->enabled || !skinnedRenderer->model) {
            return;
        }
        auto object = ExtractObject(owner, *skinnedRenderer, m_frameStamp);
        ApplyRayLod(object, owner);
        object.skinned = true;
        object.leafWindBoundsPadding = ComputeLeafWindBoundsPadding(owner, skinnedRenderer->SubmeshCount());
        object.firstItem = static_cast<uint32_t>(m_output.items.size());
        // この走査ではコールバックを呼ばないため、全サブメッシュが同じ姿勢を使える。
        const float maximumScale = ComputeWorldBoundsScale(object.world);
        ExtractSkinnedPose(owner, *skinnedRenderer, m_options.identityPalette, m_options.resources, object);
        AppendSkinnedItems(*skinnedRenderer, object, maximumScale);
        object.itemCount = static_cast<uint32_t>(m_output.items.size()) - object.firstItem;
        if (m_spatialUpdates.Enabled()) {
            m_spatialUpdates.Append(registration.entity, registration.skinLifetime, true, true);
        }
        color.Apply(object);
        if (skinnedObjects) {
            if (skinnedObjects->begin == skinnedObjects->end) {
                skinnedObjects->begin = m_objects.size();
            }
            skinnedObjects->end = m_objects.size() + 1;
        }
        m_objects.push_back(object);
    }

    renderer::RenderInputs& m_output;                                                 ///< 描画入力の書き込み先。
    Scene& m_scene;                                                                   ///< 走査する Scene。
    uint64_t m_frameStamp;                                                            ///< 収集フレームの識別子。
    const GeometryBuildOptions& m_options;                                            ///< 構築オプション。
    bool m_fuseColorEligibility;                                                      ///< 色の適格判定を走査へ融合するか。
    const RayLodMap& m_rayLodRenderers;                                               ///< レイトレーシング用の LOD 選択結果。
    StaticSceneGeometry& m_staticGeometry;                                            ///< 静的形状の永続キャッシュ。
    std::shared_ptr<const std::vector<Scene::RegisteredMeshRenderer>> m_registrations; ///< 走査する描画登録の版。
    DenseGeometryBatch m_denseGeometry;                                               ///< 形状を共有ブロックへ追加するバッチ。
    std::vector<renderer::RenderObject>& m_objects;                                   ///< 物体の追加先。
    SpatialUpdateBuilder m_spatialUpdates;                                            ///< 空間更新の記録。
    bool m_reuseStaticGeometry = false;                                               ///< 前回の静的キャッシュを使うか。
    StaticMeshSpan m_staticMeshes;                                                    ///< 静的メッシュコンポーネントの格納領域。
    SkinnedMeshSpan m_skinnedMeshes;                                                  ///< スキンメッシュコンポーネントの格納領域。
    size_t m_staticObjectCount = 0;                                                   ///< 今回の走査で変換した静的物体数。
    std::optional<RayLodMap> m_rasterShadowBakeLodRenderers;                          ///< ラスタの影ベイク判定用の LOD 選択結果 (必要になった時に作る)。
};

}

void BuildSceneMeshInputs(renderer::RenderInputs& output, Scene& scene, uint64_t frameStamp,
    const GeometryBuildOptions& options, uint64_t* staticGeometryRevision, SkinnedObjectRange* skinnedObjects)
{
    // 呼ばれるスレッド: ビューの抽出を実行するスレッド。output は呼び出し元のスレッドが書き込み中の出力で、この関数の間は他スレッドへ公開されていない。
    // 静的形状のキャッシュ (StaticSceneGeometry) は抽出スレッドごとの thread_local で、このスレッドだけが触るため、ロックは無い。
    // 通し番号 (NextRenderSnapshotSerial) だけは複数スレッドが共有する atomic で、同じ番号が 2 回出ることは無い。
    FBZZ_PROFILE_SCOPE("RenderSceneExtractor::Geometry");
    if (skinnedObjects) {
        *skinnedObjects = {};
    }
    // オプションの解決: 色の適格判定を同じ走査へ融合するか、レイトレーシング用の入力を作るかを決める。
    const bool fuseColorEligibility = options.fuseColorEligibility && !options.extractItemMaterialState;
    const bool rayTracingInputs = options.rayTracingInputs;
    if (fuseColorEligibility && profiler::Profiler::IsEnabled())
        FBZZ_PROFILE_MARKER("RenderSceneExtractor::FusedColorEligibility");
    output.snapshotSerial = NextRenderSnapshotSerial();
    output.sceneGeneration = scene.GetRenderSceneGeneration();
    output.frameStamp = frameStamp;
    // レイトレーシング用の LOD 選択: 対象のレンダラーを集め、未解決の LOD0 を拡張の診断へ渡す。
    std::vector<UnresolvedLodSource> unresolvedLodSources;
    const auto rayLodRenderers = rayTracingInputs ? CollectRayLodRenderers(scene, unresolvedLodSources)
        : RayLodMap{};
    if (rayTracingInputs) {
        // 拡張固有の入力を作るビューだけが LOD0 の未解決を診断する。診断はビューのペイロードの箱に載せる。
        const ExtractionExtensionContext extension{scene, nullptr, nullptr, true, frameStamp};
        RenderExtensionRegistry::Instance().ExtractMeshView(extension, unresolvedLodSources, output.EditView().meshExtensionPayloads);
    }
    const auto objectsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSceneExtractor::GeometryObjects", "Rendering"));
    MeshInputCollector collector(output, scene, frameStamp, options, rayLodRenderers);
    collector.Collect(skinnedObjects);
    auto update = collector.Finish(staticGeometryRevision);
    profiler::Profiler::EndScope(objectsProfile);
    const auto materialCapabilitiesProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSceneExtractor::GeometryMaterialCapabilities", "Rendering"));
    if (!fuseColorEligibility) {
        // 色の適格判定を走査へ融合しなかった場合だけ、材質フラグを別に読む。
        ReadMeshMaterialFlags(scene, output, options.extractItemMaterialState);
    }
    output.geometry.SetSpatialUpdate(std::move(update));
    profiler::Profiler::EndScope(materialCapabilitiesProfile);
}

}

}
